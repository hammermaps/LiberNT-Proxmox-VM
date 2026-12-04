#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
update_root="$(cd "$script_dir/.." && pwd)"
temporary_root="$(mktemp -d)"
server_pid=""
port="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1]); s.close()')"
base_url="http://127.0.0.1:$port"
repository="$temporary_root/repository"
private_key="$temporary_root/update-private.pem"
system_iso="$temporary_root/LiberNT.iso"
component_root="$temporary_root/component"
component_files="$temporary_root/component-files.json"

cleanup() {
    if [[ -n "$server_pid" ]]; then
        kill "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true
    fi
    rm -rf "$temporary_root"
}
trap cleanup EXIT

openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out "$private_key" >/dev/null 2>&1
printf 'Synthetic package payload; not an operating-system image.\n' > "$system_iso"
mkdir -p "$component_root/reactos/system32"
printf 'Synthetic component payload.\n' > "$component_root/reactos/system32/qemuga.exe"
printf '{"files":[{"source":"reactos/system32/qemuga.exe","path":"reactos/system32/qemuga.exe"}]}\n' > "$component_files"

dotnet build "$update_root/LiberNT.Update.sln" -c Release --nologo
dotnet run --project "$update_root/src/LiberNT.Update.Pack" -c Release --no-build --no-restore -- system \
    --id libernt-test-system --arch amd64 --version test --build 26200 \
    --iso "$system_iso" --repository "$repository" --key "$private_key" --notes "Local synthetic test"
dotnet run --project "$update_root/src/LiberNT.Update.Pack" -c Release --no-build --no-restore -- component \
    --id libernt-test-component --component guest-agent --arch amd64 --version test --build 26201 \
    --root "$component_root" --files "$component_files" --repository "$repository" --key "$private_key"

LIBERNT_UPDATE_REPOSITORY="$repository" \
LIBERNT_UPDATE_PUBLIC_KEY="$repository/update-public.pem" \
LIBERNT_UPDATE_PUBLIC_URL="$base_url" \
ASPNETCORE_URLS="$base_url" \
    dotnet run --project "$update_root/src/LiberNT.Update.Server" -c Release --no-build --no-restore > "$temporary_root/server.log" 2>&1 &
server_pid=$!

ready=0
for attempt in $(seq 1 60); do
    if curl --silent --fail "$base_url/healthz" -o "$temporary_root/health.json"; then
        ready=1
        break
    fi
    sleep 0.5
done
if [[ "$ready" != 1 ]]; then
    cat "$temporary_root/server.log"
    exit 1
fi

curl --silent --show-error --fail "$base_url/api/update/?arch=amd64&build=26100" -o "$temporary_root/legacy.json"
curl --silent --show-error --fail "$base_url/api/update/?arch=i386&build=26200" -o "$temporary_root/no-update.json"
invalid_status="$(curl --silent --output "$temporary_root/invalid.json" --write-out '%{http_code}' "$base_url/api/update/?arch=unknown&build=1")"
curl --silent --show-error --fail --dump-header "$temporary_root/catalog.headers" \
    "$base_url/api/v2/catalog" -o "$temporary_root/catalog.payload.json"
curl --silent --show-error --fail "$base_url/api/v2/packages/libernt-test-system/download" \
    --dump-header "$temporary_root/system.headers" -o "$temporary_root/system.zip"
curl --silent --show-error --fail "$base_url/api/v2/packages/libernt-test-component/download" \
    --dump-header "$temporary_root/component.headers" -o "$temporary_root/component.zip"

python3 - "$temporary_root" "$invalid_status" <<'PY'
import base64
import hashlib
import json
import pathlib
import sys
import zipfile

root = pathlib.Path(sys.argv[1])
assert sys.argv[2] == "400", sys.argv[2]
assert json.loads((root / "health.json").read_text()) == {"status": "ok"}
legacy = json.loads((root / "legacy.json").read_text())
assert legacy["available"] is True and legacy["build"] == 26200
assert legacy["tag_id"] == 26200 and legacy["url"].endswith("/libernt-test-system/download")
assert json.loads((root / "no-update.json").read_text())["available"] is False
payload = (root / "catalog.payload.json").read_bytes()
header_lines = (root / "catalog.headers").read_text().splitlines()
signature_header = next(line.split(":", 1)[1].strip() for line in header_lines if line.lower().startswith("x-libernt-catalog-signature:"))
signature = base64.b64decode(signature_header, validate=True)
(root / "catalog.signed-payload").write_bytes(payload)
(root / "catalog.signature").write_bytes(signature)
catalog = json.loads(payload)
assert {item["id"] for item in catalog["packages"]} == {"libernt-test-system", "libernt-test-component"}
with zipfile.ZipFile(root / "system.zip") as package:
    assert package.namelist() == ["LiberNT.iso"]
    assert package.read("LiberNT.iso") == b"Synthetic package payload; not an operating-system image.\n"
with zipfile.ZipFile(root / "component.zip") as package:
    assert package.namelist() == ["payload/reactos/system32/qemuga.exe"]
    assert package.read("payload/reactos/system32/qemuga.exe") == b"Synthetic component payload.\n"
for name in ("system", "component"):
    headers = (root / f"{name}.headers").read_text().lower()
    digest = hashlib.sha256((root / f"{name}.zip").read_bytes()).hexdigest()
    assert f"x-libernt-package-sha256: {digest}" in headers
    record = next(item for item in catalog["packages"] if item["id"] == f"libernt-test-{name}")
    assert record["sha256"] == digest and record["size"] == (root / f"{name}.zip").stat().st_size
print("PASS: health, update selection, no-update response, input validation, catalog, package creation, downloads, hashes and ZIP contents")
PY

openssl dgst -sha256 -verify "$repository/update-public.pem" \
    -signature "$temporary_root/catalog.signature" \
    -sigopt rsa_padding_mode:pss -sigopt rsa_pss_saltlen:digest \
    "$temporary_root/catalog.signed-payload"

printf 'Tampering with the synthetic package must make the download fail integrity verification.\n' >> "$repository/packages/libernt-test-system.zip"
tamper_status="$(curl --silent --output "$temporary_root/tampered.json" --write-out '%{http_code}' \
    "$base_url/api/v2/packages/libernt-test-system/download")"
if [[ "$tamper_status" != 500 ]]; then
    printf 'Expected integrity failure HTTP 500, received %s\n' "$tamper_status" >&2
    exit 1
fi
printf 'PASS: tampered package rejected with HTTP 500\n'
