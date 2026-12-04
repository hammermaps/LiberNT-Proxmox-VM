using System.Text.Json;
using System.Text.Json.Serialization;
using System.Security.Cryptography;

namespace LiberNT.Update.Core;

public sealed record UpdateFile(string Path, long Size, string Sha256);

public sealed record UpdatePackage(
    string Id,
    string Kind,
    string Architecture,
    string Channel,
    string Version,
    long Build,
    long MinimumBuild,
    long MaximumBuild,
    string? ComponentId,
    string FileName,
    long Size,
    string Sha256,
    string Notes,
    DateTimeOffset CreatedUtc,
    IReadOnlyList<UpdateFile> Files);

public sealed record UpdateCatalog(int SchemaVersion, DateTimeOffset GeneratedUtc, IReadOnlyList<UpdatePackage> Packages);
public sealed record SignedCatalog(string Payload, string Signature);

public static class UpdateJson
{
    public static readonly JsonSerializerOptions Options = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        WriteIndented = false,
        UnmappedMemberHandling = JsonUnmappedMemberHandling.Disallow
    };
}

public static class UpdateRepository
{
    public const string CatalogFileName = "catalog.json";

    public static UpdateCatalog Load(string repositoryRoot, string publicKeyPath)
    {
        string catalogPath = Path.Combine(repositoryRoot, CatalogFileName);
        if (new FileInfo(catalogPath).Length > 16 * 1024 * 1024)
            throw new InvalidDataException("The update catalog exceeds the size limit.");
        SignedCatalog signed = JsonSerializer.Deserialize<SignedCatalog>(File.ReadAllBytes(catalogPath), UpdateJson.Options)
            ?? throw new InvalidDataException("The signed update catalog is empty.");
        byte[] content = Convert.FromBase64String(signed.Payload);
        byte[] signature = Convert.FromBase64String(signed.Signature);
        using RSA rsa = RSA.Create();
        rsa.ImportFromPem(File.ReadAllText(publicKeyPath));
        if (rsa.KeySize < 3072)
            throw new InvalidDataException("The update signing key must be at least 3072 bits.");
        if (!rsa.VerifyData(content, signature, HashAlgorithmName.SHA256, RSASignaturePadding.Pss))
            throw new InvalidDataException("The update catalog signature is invalid.");
        UpdateCatalog catalog = JsonSerializer.Deserialize<UpdateCatalog>(content, UpdateJson.Options)
            ?? throw new InvalidDataException("The update catalog is empty.");
        ValidateCatalog(catalog);
        return catalog;
    }

    public static string GetPackagePath(string repositoryRoot, UpdatePackage package)
    {
        ValidateId(package.Id);
        string root = Path.GetFullPath(Path.Combine(repositoryRoot, "packages"));
        string path = Path.GetFullPath(Path.Combine(root, package.FileName));
        if (!path.StartsWith(root + Path.DirectorySeparatorChar, StringComparison.Ordinal) ||
            !StringComparer.Ordinal.Equals(Path.GetFileName(path), package.FileName))
            throw new InvalidDataException("The package path is outside the package directory.");
        return path;
    }

    public static void ValidateCatalog(UpdateCatalog catalog)
    {
        if (catalog.SchemaVersion != 1)
            throw new InvalidDataException("The update catalog schema is unsupported.");
        if (catalog.Packages.Count > 10000)
            throw new InvalidDataException("The update catalog has too many packages.");
        HashSet<string> ids = new(StringComparer.Ordinal);
        foreach (UpdatePackage package in catalog.Packages)
        {
            ValidateId(package.Id);
            if (!ids.Add(package.Id))
                throw new InvalidDataException($"Duplicate package id: {package.Id}");
            if (package.Kind is not ("system-image" or "component"))
                throw new InvalidDataException($"Unsupported update kind: {package.Kind}");
            if (package.Architecture is not ("amd64" or "i386" or "arm64" or "riscv64"))
                throw new InvalidDataException($"Unsupported architecture: {package.Architecture}");
            if (package.Kind == "component" && string.IsNullOrWhiteSpace(package.ComponentId))
                throw new InvalidDataException($"Component package {package.Id} has no component id.");
            if (package.Build is <= 0 or > uint.MaxValue || package.MinimumBuild < 0 || package.MinimumBuild > uint.MaxValue ||
                package.MaximumBuild < 0 || package.MaximumBuild > uint.MaxValue || package.Size <= 0)
                throw new InvalidDataException($"Package {package.Id} has invalid build or size metadata.");
            if (package.MinimumBuild > 0 && package.MaximumBuild > 0 && package.MinimumBuild > package.MaximumBuild)
                throw new InvalidDataException($"Package {package.Id} has an invalid supported-build range.");
            if (package.Sha256.Length != 64 || !package.Sha256.All(Uri.IsHexDigit))
                throw new InvalidDataException($"Package {package.Id} has an invalid SHA-256 digest.");
            if (!StringComparer.Ordinal.Equals(package.FileName, package.Id + ".zip"))
                throw new InvalidDataException($"Package {package.Id} has an invalid file name.");
            if (package.Files.Count > 10000)
                throw new InvalidDataException($"Package {package.Id} has too many file entries.");
            foreach (UpdateFile file in package.Files)
            {
                ValidateRelativePath(file.Path);
                if (file.Size < 0 || file.Sha256.Length != 64 || !file.Sha256.All(Uri.IsHexDigit))
                    throw new InvalidDataException($"Package {package.Id} has an invalid file entry.");
            }
        }
    }

    public static void ValidateId(string id)
    {
        if (string.IsNullOrWhiteSpace(id) || id.Length > 96 ||
            !id.All(c => char.IsAsciiLetterOrDigit(c) || c is '-' or '_' or '.'))
            throw new InvalidDataException("Package ids may contain only ASCII letters, digits, dot, dash, and underscore.");
    }

    public static void ValidateRelativePath(string path)
    {
        string normalized = path.Replace('\\', '/');
        if (string.IsNullOrWhiteSpace(path) || path.Length > 240 || normalized.StartsWith('/') ||
            normalized.Contains(':') || normalized.Split('/').Any(part => part is "" or "." or ".."))
            throw new InvalidDataException($"Invalid package destination path: {path}");
    }
}
