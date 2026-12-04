# Update server host-side test report

## 2026-12-04

No LiberNT image or VM was used. The package contents were synthetic test data, and the signing key and repository were created under a temporary directory and removed when the test finished.

### Local end-to-end run

Command: `tools/update/scripts/test-local.sh`

Environment: Linux x64, .NET SDK 10.0.400, OpenSSL and curl from the host.

- Solution Release build: PASS, zero warnings and errors.
- System-image package creation: PASS. The ZIP contained exactly `LiberNT.iso` with the synthetic test payload.
- Component package creation: PASS. The ZIP contained `payload/reactos/system32/qemuga.exe` with the synthetic component payload.
- Local update server health endpoint: PASS.
- Legacy update lookup: PASS for a newer amd64 build; no-update result returned for i386.
- Invalid architecture: PASS, HTTP 400.
- V2 catalog: PASS. Package records and detached RSA-PSS/SHA-256 signature matched; the signature was independently verified with OpenSSL.
- Downloads: PASS for both packages. ZIP contents, catalog size and SHA-256, and `X-LiberNT-Package-Sha256` response headers matched.
- Integrity rejection: PASS. Appending data to a stored package caused its download to return HTTP 500.

### Configured server and public endpoints

The production signing identity was initialized after confirming the old repository and public key paths were absent. The private RSA key is stored outside the repository with mode `0600`; the public key, signed catalog, and package repository are in `/srv/libernt-updates`.

- `libernt-update-server.service`: active, enabled, runs as the dedicated `libernt-update` system account.
- Listener: `10.8.0.22:5080` only.
- `http://10.8.0.22:5080/healthz`: HTTP 200, `{"status":"ok"}`.
- `http://10.8.0.22:5080/api/update/?arch=amd64&build=26100`: HTTP 200, `available: false`; the published package is in the `test` channel and is intentionally excluded from stable updates.
- `http://10.8.0.22:5080/api/v2/catalog`: HTTP 200; schema version 1 and detached RSA-PSS/SHA-256 signature independently verified with the public key.
- `https://update.hammermaps.de/healthz`: HTTP 200 through OpenResty.
- `https://update.hammermaps.de/api/update/?arch=amd64&build=26100`: HTTP 200, `available: false` because the package is test-channel only.
- `https://update.hammermaps.de/api/v2/packages/libernt-proxmox-amd64-debug-20261204/download`: HTTP 200, 882,110,584 bytes in 182.29 seconds. The downloaded ZIP SHA-256 matched the repository package and the signed catalog; its only entry was `LiberNT.iso`, whose SHA-256 matched the built ISO.
- Built ISO: `output-Clang-amd64-debug/LiberNT-Proxmox-amd64-debug.iso`, 882,110,464 bytes, SHA-256 `10f471c80faef7fa4584dd2db0e1e322fe9ea78dfec8f76abaa6c6c1b33a29d4`. Manifest version `0.4.17-amd64-dev`, build revision `20261204-nt10.0-046-1575-g9f9ddfc`, commit `9f9ddfc41e72285f8cda7bda9a75533ffb7eba60`, amd64 Proxmox Debug, Clang 24.0.0. The manifest says `source_dirty=true`.

The earlier GET check before service startup returned OpenResty HTTP 502 and connection refused on the VPN port. After the systemd service was installed and started, local and proxied requests succeeded. The real build ISO was published only in the `test` channel, then downloaded and verified through public HTTPS. The ISO was not booted, and no OS runtime tests were run.

### Static project page

`GET /` serves `tools/update/src/LiberNT.Update.Server/wwwroot/index.html` through ASP.NET Core static files. The page includes a card linking directly to the signed update catalog. After publishing and restarting `libernt-update-server.service`:

- `http://10.8.0.22:5080/`: HTTP 200, `text/html`, 9,580 bytes.
- `https://update.hammermaps.de/`: HTTP 200 through OpenResty, `text/html`, 9,580 bytes; response contains the Update-Server card and catalog link.
- `https://update.hammermaps.de/healthz`: HTTP 200.
- `https://update.hammermaps.de/api/v2/catalog`: HTTP 200.
