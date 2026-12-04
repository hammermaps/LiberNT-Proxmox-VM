# LiberNT update repository

This .NET 10 solution contains a package repository server and a package creation tool. The server publishes the complete system image format currently consumed by `lntupdate.exe` and a signed catalog that can describe architecture-specific component packages.

## Build

```sh
dotnet build LiberNT.Update.sln -c Release
```

## Create the signing key

Keep the private key outside the web server and source tree. Protect it with the release signing process. Generate an RSA key pair on the release workstation:

```sh
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out libernt-update-private.pem
```

The package tool writes `update-public.pem` into the repository directory. Install that public key on the server. The catalog is signed with RSA-PSS and SHA-256. The public key must also be pinned by any client that consumes the v2 catalog.

## Create a full-system package

The existing OS updater expects a ZIP containing a file named exactly `LiberNT.iso`:

```sh
dotnet run --project src/LiberNT.Update.Pack -- system \
  --id libernt-2026.12-amd64 --arch amd64 --version 2026.12 --build 26200 \
  --iso /path/to/LiberNT.iso --repository /srv/libernt-updates \
  --key /secure/release/libernt-update-private.pem --notes "December system image"
```

Use a unique package ID for each published image. `--minimum-build` and `--maximum-build` optionally constrain which installed builds can receive the package. The legacy updater only receives a package when its build is greater than the installed build.

## Create a component package

Create a JSON file list whose `source` paths are relative to a component root and whose `path` values are destinations below the installed system root. See `component-files.example.json`.

```sh
dotnet run --project src/LiberNT.Update.Pack -- component \
  --id libernt-shell-2026.12-amd64 --component shell --arch amd64 \
  --version 2026.12.1 --build 26201 --root /path/to/staging \
  --files /path/to/component-files.json --repository /srv/libernt-updates \
  --key /secure/release/libernt-update-private.pem
```

The resulting ZIP stores files under `payload/`; its signed catalog record lists each destination, size and SHA-256. The package builder rejects absolute paths, parent traversal, duplicate destinations and source paths outside the staging root.

## Run the server

Set these environment variables for the server process:

```sh
export LIBERNT_UPDATE_REPOSITORY=/srv/libernt-updates
export LIBERNT_UPDATE_PUBLIC_KEY=/srv/libernt-updates/update-public.pem
export LIBERNT_UPDATE_PUBLIC_URL=https://update.hammermaps.de
export ASPNETCORE_URLS=http://10.8.0.22:5080
dotnet run --project src/LiberNT.Update.Server -c Release
```

The update server listens on `10.8.0.22:5080` over HTTP on the VPN interface. The root path serves the static LiberNT project page from `wwwroot/index.html`. The server reads the signed catalog on each request, verifies it against the configured public key and verifies the package's size and SHA-256 before sending it.

For a persistent systemd deployment, create the system account `libernt-update`, publish the server to `/opt/libernt-update-server`, install `deploy/libernt-update-server.service` as `/etc/systemd/system/libernt-update-server.service`, and create `/etc/libernt-update-server.env` from `deploy/server.env.example`. The unit uses the .NET 10 host at `/opt/dotnet-10/dotnet`; adjust `ExecStart` if .NET 10 is installed elsewhere. Keep the release private key outside the web root and source tree. The service account needs read access to the repository and public key; the repository may contain an empty signed catalog before the first package is published.

## NGINX Proxy Manager

The current DNS A record for `update.hammermaps.de` resolves to `138.201.62.68`. The NGINX Proxy Manager configuration is expected to terminate TLS, force HTTPS, allow HTTP/2 to clients, and forward these headers: `X-Forwarded-Proto`, `X-Forwarded-Host`, `X-Forwarded-For`, and `X-Real-IP`. Use a 600-second read timeout and a 10-second connect timeout. Forward internally over the VPN with scheme `http`, host `10.8.0.22`, and port `5080`. Allow inbound TCP port `5080` only from the proxy's VPN address or its VPN subnet. Do not expose port `5080` on the public interface.

The update service is running as `libernt-update-server.service` on `10.8.0.22:5080`. The HTTPS health endpoint and legacy update API return HTTP 200 through OpenResty. The signed catalog currently contains the amd64 Proxmox Debug ISO from the 2026-12-04 build in the `test` channel. The legacy API reports `available: false` for this entry because it only serves stable packages. The package was downloaded and verified through public HTTPS; the ISO has not been booted. See [TEST-REPORT.md](TEST-REPORT.md) for hashes and live checks.

For host-side validation without booting LiberNT, run `scripts/test-local.sh`. It creates a temporary signing key, synthetic system-image and component packages, a temporary repository, and a loopback server; it checks catalog signature, endpoint responses, downloads, archive contents, hashes, and rejection of a tampered package. The synthetic ISO is only test data and must never be published. See [TEST-REPORT.md](TEST-REPORT.md) for the latest results.

## HTTP API

| Route | Purpose |
|---|---|
| `GET /` | Static LiberNT project page |
| `GET /healthz` | Liveness check |
| `GET /api/update/?arch=amd64&build=26100` | Legacy `lntupdate.exe` response for the newest applicable full-system ZIP |
| `GET /api/v2/catalog` | Catalog JSON bytes; detached signature is in `X-LiberNT-Catalog-Signature` |
| `GET /api/v2/packages/{id}/download` | Package ZIP, checked against the signed catalog before transfer |

The v2 catalog contains both `system-image` and `component` entries. Component entries are not returned by the legacy route. The current LiberNT updater consumes only complete ISO packages; installing component packages requires a matching OS-side client and a transactional reboot-time file replacement path. Do not publish component packages as installable until that client path verifies the pinned catalog signature, package contents, destination policy, rollback state and reboot result.

The legacy updater does not currently verify the v2 catalog signature. It checks the package hash supplied by the same HTTPS API. The server and TLS endpoint therefore remain part of the trust boundary until `lntupdate.exe` is extended to verify a pinned signing key.

## Repository layout

```text
repository/
  catalog.json
  update-public.pem
  packages/
    <package-id>.zip
```

`catalog.json` is atomically replaced with the signed catalog envelope after each package is built. Keep the private signing key out of this directory and out of GitHub Actions logs and artifacts.
