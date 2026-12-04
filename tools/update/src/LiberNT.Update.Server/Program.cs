using System.Security.Cryptography;
using LiberNT.Update.Core;

string repositoryRoot = Path.GetFullPath(Environment.GetEnvironmentVariable("LIBERNT_UPDATE_REPOSITORY") ?? "repository");
string publicKeyPath = Path.GetFullPath(Environment.GetEnvironmentVariable("LIBERNT_UPDATE_PUBLIC_KEY") ?? "update-public.pem");
string publicBaseUrl = (Environment.GetEnvironmentVariable("LIBERNT_UPDATE_PUBLIC_URL") ?? "").TrimEnd('/');
if (string.IsNullOrWhiteSpace(publicBaseUrl) ||
    !Uri.TryCreate(publicBaseUrl, UriKind.Absolute, out Uri? baseUri) ||
    (baseUri.Scheme != Uri.UriSchemeHttps && baseUri.Host is not ("localhost" or "127.0.0.1" or "::1")))
    throw new InvalidOperationException("LIBERNT_UPDATE_PUBLIC_URL must be an HTTPS URL (HTTP is allowed for localhost only).");

_ = UpdateRepository.Load(repositoryRoot, publicKeyPath);
UpdateCatalog ReadCatalog() => UpdateRepository.Load(repositoryRoot, publicKeyPath);

var builder = WebApplication.CreateBuilder(args);
var app = builder.Build();

app.UseDefaultFiles();
app.UseStaticFiles();

app.MapGet("/healthz", () => Results.Ok(new { status = "ok" }));

app.MapGet("/api/update/", (HttpRequest request) =>
{
    string architecture = request.Query["arch"].ToString();
    if (architecture is not ("amd64" or "i386" or "arm64" or "riscv64"))
        return Results.BadRequest(new { error = "Unsupported architecture." });
    if (!long.TryParse(request.Query["build"], out long currentBuild) || currentBuild < 0 || currentBuild > uint.MaxValue)
        return Results.BadRequest(new { error = "Invalid build number." });

    UpdatePackage? package = ReadCatalog().Packages
        .Where(item => item.Kind == "system-image" && item.Architecture == architecture && item.Build > currentBuild)
        .Where(item => item.Channel == "stable")
        .Where(item => item.MinimumBuild == 0 || currentBuild >= item.MinimumBuild)
        .Where(item => item.MaximumBuild == 0 || currentBuild <= item.MaximumBuild)
        .OrderByDescending(item => item.Build)
        .FirstOrDefault();

    if (package is null)
        return Results.Json(new Dictionary<string, object>
        {
            ["tag_id"] = 0,
            ["build"] = currentBuild,
            ["size"] = 0,
            ["tag_name"] = "",
            ["url"] = "",
            ["sha256"] = "",
            ["notes"] = "",
            ["available"] = false
        });

    return Results.Json(new Dictionary<string, object>
    {
        ["tag_id"] = package.Build,
        ["build"] = package.Build,
        ["size"] = package.Size,
        ["tag_name"] = package.Version,
        ["url"] = $"{publicBaseUrl}/api/v2/packages/{Uri.EscapeDataString(package.Id)}/download",
        ["sha256"] = package.Sha256,
        ["notes"] = package.Notes,
        ["available"] = true
    });
});

app.MapGet("/api/v2/catalog", (HttpContext context) =>
{
    byte[] envelope = File.ReadAllBytes(Path.Combine(repositoryRoot, UpdateRepository.CatalogFileName));
    SignedCatalog signed = System.Text.Json.JsonSerializer.Deserialize<SignedCatalog>(envelope, UpdateJson.Options)
        ?? throw new InvalidDataException("The signed update catalog is empty.");
    UpdateRepository.Load(repositoryRoot, publicKeyPath);
    context.Response.Headers["X-LiberNT-Catalog-Signature"] = signed.Signature;
    context.Response.Headers["Cache-Control"] = "public, max-age=60";
    return Results.Bytes(Convert.FromBase64String(signed.Payload), "application/json; charset=utf-8");
});

app.MapGet("/api/v2/packages/{id}/download", async (string id, HttpContext context) =>
{
    UpdateRepository.ValidateId(id);
    UpdatePackage? package = ReadCatalog().Packages.SingleOrDefault(item => item.Id == id);
    if (package is null)
        return Results.NotFound();
    string path = UpdateRepository.GetPackagePath(repositoryRoot, package);
    FileStream stream = new(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1024 * 1024, FileOptions.Asynchronous | FileOptions.SequentialScan);
    if (stream.Length != package.Size)
    {
        await stream.DisposeAsync();
        return Results.Problem("Stored package size does not match the signed catalog.", statusCode: StatusCodes.Status500InternalServerError);
    }
    byte[] digest = await SHA256.HashDataAsync(stream, context.RequestAborted);
    if (!CryptographicOperations.FixedTimeEquals(digest, Convert.FromHexString(package.Sha256)))
    {
        await stream.DisposeAsync();
        return Results.Problem("Stored package hash does not match the signed catalog.", statusCode: StatusCodes.Status500InternalServerError);
    }
    stream.Position = 0;
    context.Response.Headers["Cache-Control"] = "public, max-age=31536000, immutable";
    context.Response.Headers["X-LiberNT-Package-Sha256"] = package.Sha256;
    return Results.Stream(stream, "application/zip", package.FileName, enableRangeProcessing: false);
});

app.Run();
