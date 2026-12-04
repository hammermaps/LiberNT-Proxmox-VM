using System.IO.Compression;
using System.Security.Cryptography;
using System.Text.Json;
using LiberNT.Update.Core;

return PackageTool.Run(args);

static class PackageTool
{
    private sealed record FileSpec(string Source, string Path);
    private sealed record FileList(IReadOnlyList<FileSpec> Files);

    public static int Run(string[] args)
    {
        if (args.Length == 0 || args[0] is not ("system" or "component"))
        {
            Usage();
            return 2;
        }

        try
        {
            Dictionary<string, string> options = ParseOptions(args[1..]);
            string repository = Required(options, "repository");
            string keyPath = Path.GetFullPath(Required(options, "key"));
            string id = Required(options, "id");
            string architecture = Required(options, "arch");
            string version = Required(options, "version");
            string channel = options.GetValueOrDefault("channel", "stable");
            string notes = options.GetValueOrDefault("notes", "");
            long build = Number(Required(options, "build"), "build");
            long minimumBuild = Number(options.GetValueOrDefault("minimum-build", "0"), "minimum-build");
            long maximumBuild = Number(options.GetValueOrDefault("maximum-build", "0"), "maximum-build");
            UpdateRepository.ValidateId(id);
            if (architecture is not ("amd64" or "i386" or "arm64" or "riscv64"))
                throw new InvalidDataException("Architecture must be amd64, i386, arm64, or riscv64.");
            if (build <= 0 || minimumBuild < 0 || maximumBuild < 0 ||
                (minimumBuild > 0 && maximumBuild > 0 && minimumBuild > maximumBuild))
                throw new InvalidDataException("The build range is invalid.");
            if (string.IsNullOrWhiteSpace(version) || version.Length > 128 || channel.Length > 32 || notes.Length > 8192)
                throw new InvalidDataException("Version, channel, or notes exceed their allowed lengths.");

            Directory.CreateDirectory(repository);
            string repositoryPath = Path.GetFullPath(repository);
            string packagesPath = Path.Combine(repositoryPath, "packages");
            Directory.CreateDirectory(packagesPath);
            using FileStream repositoryLock = new(Path.Combine(repositoryPath, ".pack.lock"), FileMode.OpenOrCreate,
                FileAccess.ReadWrite, FileShare.None);
            string publicKeyPath = Path.Combine(repositoryPath, "update-public.pem");
            using RSA rsa = RSA.Create();
            rsa.ImportFromPem(File.ReadAllText(keyPath));
            if (rsa.KeySize < 3072)
                throw new InvalidDataException("The update signing key must be at least 3072 bits.");
            string publicKey = rsa.ExportSubjectPublicKeyInfoPem();
            if (File.Exists(Path.Combine(repositoryPath, UpdateRepository.CatalogFileName)))
            {
                if (!File.Exists(publicKeyPath) ||
                    !StringComparer.Ordinal.Equals(File.ReadAllText(publicKeyPath).Trim(), publicKey.Trim()))
                    throw new InvalidDataException("The signing key does not match the key that signed the existing catalog.");
            }
            else
            {
                WriteAtomic(publicKeyPath, System.Text.Encoding.UTF8.GetBytes(publicKey));
            }

            UpdateCatalog current = File.Exists(Path.Combine(repositoryPath, UpdateRepository.CatalogFileName))
                ? UpdateRepository.Load(repositoryPath, publicKeyPath)
                : new UpdateCatalog(1, DateTimeOffset.UtcNow, Array.Empty<UpdatePackage>());
            if (current.Packages.Any(item => item.Id == id))
                throw new InvalidDataException($"Package id {id} already exists. Use a new id for each published package.");

            List<UpdateFile> packageFiles = new();
            string packagePath = Path.Combine(packagesPath, id + ".zip");
            if (File.Exists(packagePath))
                throw new InvalidDataException($"Package file already exists: {packagePath}");
            string temporaryPackage = packagePath + ".tmp";
            string? componentId = null;
            try
            {
                using (FileStream output = new(temporaryPackage, FileMode.Create, FileAccess.ReadWrite, FileShare.None))
                using (ZipArchive archive = new(output, ZipArchiveMode.Create, leaveOpen: true))
                {
                    if (args[0] == "system")
                    {
                        string iso = Path.GetFullPath(Required(options, "iso"));
                        UpdateFile file = AddFile(archive, iso, "LiberNT.iso");
                        packageFiles.Add(file);
                    }
                    else
                    {
                        componentId = Required(options, "component");
                        UpdateRepository.ValidateId(componentId);
                        string root = Path.GetFullPath(Required(options, "root"));
                        string fileListPath = Path.GetFullPath(Required(options, "files"));
                        FileList fileList = JsonSerializer.Deserialize<FileList>(File.ReadAllBytes(fileListPath), UpdateJson.Options)
                            ?? throw new InvalidDataException("The component file list is empty.");
                        if (fileList.Files.Count is 0 or > 10000)
                            throw new InvalidDataException("A component package must contain between 1 and 10000 files.");
                        HashSet<string> targets = new(StringComparer.OrdinalIgnoreCase);
                        foreach (FileSpec file in fileList.Files.OrderBy(entry => entry.Path, StringComparer.Ordinal))
                        {
                            UpdateRepository.ValidateRelativePath(file.Path);
                            if (!targets.Add(file.Path.Replace('\\', '/')))
                                throw new InvalidDataException($"Duplicate destination path: {file.Path}");
                            string source = Path.GetFullPath(Path.Combine(root, file.Source));
                            if (!source.StartsWith(root + Path.DirectorySeparatorChar, StringComparison.Ordinal) || !File.Exists(source))
                                throw new InvalidDataException($"Source file is missing or outside the component root: {file.Source}");
                            UpdateFile item = AddFile(archive, source, "payload/" + file.Path.Replace('\\', '/'));
                            packageFiles.Add(item with { Path = file.Path.Replace('\\', '/') });
                        }
                    }
                }
                File.Move(temporaryPackage, packagePath);
            }
            finally
            {
                if (File.Exists(temporaryPackage))
                    File.Delete(temporaryPackage);
            }

            FileInfo packageInfo = new(packagePath);
            string packageHash = HashFile(packagePath);
            UpdatePackage package = new(
                id,
                args[0] == "system" ? "system-image" : "component",
                architecture,
                channel,
                version,
                build,
                minimumBuild,
                maximumBuild,
                componentId,
                id + ".zip",
                packageInfo.Length,
                packageHash,
                notes,
                DateTimeOffset.UtcNow,
                packageFiles);

            List<UpdatePackage> updated = current.Packages.Append(package)
                .OrderBy(item => item.Architecture, StringComparer.Ordinal)
                .ThenBy(item => item.Kind, StringComparer.Ordinal)
                .ThenBy(item => item.ComponentId, StringComparer.Ordinal)
                .ThenByDescending(item => item.Build)
                .ToList();
            UpdateCatalog catalog = new(1, DateTimeOffset.UtcNow, updated);
            UpdateRepository.ValidateCatalog(catalog);
            byte[] catalogBytes = JsonSerializer.SerializeToUtf8Bytes(catalog, UpdateJson.Options);
            byte[] signature = rsa.SignData(catalogBytes, HashAlgorithmName.SHA256, RSASignaturePadding.Pss);
            SignedCatalog signed = new(Convert.ToBase64String(catalogBytes), Convert.ToBase64String(signature));
            WriteAtomic(Path.Combine(repositoryPath, UpdateRepository.CatalogFileName),
                JsonSerializer.SerializeToUtf8Bytes(signed, UpdateJson.Options));
            Console.WriteLine($"Created {package.Kind} package {package.Id}: {package.Size} bytes, SHA-256 {package.Sha256}");
            return 0;
        }
        catch (Exception exception) when (exception is IOException or InvalidDataException or ArgumentException or CryptographicException or JsonException)
        {
            Console.Error.WriteLine(exception.Message);
            return 1;
        }
    }

    private static UpdateFile AddFile(ZipArchive archive, string sourcePath, string archivePath)
    {
        ZipArchiveEntry entry = archive.CreateEntry(archivePath, CompressionLevel.NoCompression);
        entry.LastWriteTime = new DateTimeOffset(1980, 1, 1, 0, 0, 0, TimeSpan.Zero);
        using FileStream source = new(sourcePath, FileMode.Open, FileAccess.Read, FileShare.Read);
        using Stream destination = entry.Open();
        using IncrementalHash hash = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
        byte[] buffer = new byte[1024 * 1024];
        long length = 0;
        int read;
        while ((read = source.Read(buffer, 0, buffer.Length)) != 0)
        {
            destination.Write(buffer, 0, read);
            hash.AppendData(buffer, 0, read);
            length += read;
        }
        return new UpdateFile(archivePath, length, Convert.ToHexStringLower(hash.GetHashAndReset()));
    }

    private static string HashFile(string path)
    {
        using FileStream stream = File.OpenRead(path);
        return Convert.ToHexStringLower(SHA256.HashData(stream));
    }

    private static void WriteAtomic(string path, byte[] contents)
    {
        string temporary = path + ".tmp";
        File.WriteAllBytes(temporary, contents);
        File.Move(temporary, path, overwrite: true);
    }

    private static Dictionary<string, string> ParseOptions(string[] args)
    {
        Dictionary<string, string> options = new(StringComparer.Ordinal);
        for (int index = 0; index < args.Length; index++)
        {
            string name = args[index];
            if (!name.StartsWith("--", StringComparison.Ordinal) || index + 1 == args.Length ||
                !options.TryAdd(name[2..], args[++index]))
                throw new ArgumentException($"Invalid or duplicate option: {name}");
        }
        return options;
    }

    private static string Required(Dictionary<string, string> options, string name) =>
        options.TryGetValue(name, out string? value) && !string.IsNullOrWhiteSpace(value)
            ? value
            : throw new ArgumentException($"Missing --{name}.");

    private static long Number(string text, string name) =>
        long.TryParse(text, out long value) ? value : throw new ArgumentException($"Invalid --{name} value.");

    private static void Usage()
    {
        Console.Error.WriteLine("Usage:");
        Console.Error.WriteLine("  LiberNT.Update.Pack system --id ID --arch ARCH --version VERSION --build N --iso FILE --repository DIR --key PEM [--channel stable] [--minimum-build N] [--maximum-build N] [--notes TEXT]");
        Console.Error.WriteLine("  LiberNT.Update.Pack component --id ID --component ID --arch ARCH --version VERSION --build N --root DIR --files FILE --repository DIR --key PEM [--channel stable] [--minimum-build N] [--maximum-build N] [--notes TEXT]");
    }
}
