#!/usr/bin/env bash
# Linux twin of tools/dlss/get_dlss_sdk.ps1: fetches NVIDIA's DLSS SDK parts the engine needs
# into src/3rd party/nvngx_dlss (git-ignored). Without it dlss.cpp builds with DLSS off.
set -euo pipefail
VERSION="${1:-310.9.16}"
SHA256="${2:-418d6c685b062855f970d55d1e172eff834658a17b3483aaffddf44d5b0cb026}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
DEST="$ROOT/src/3rd party/nvngx_dlss"
ZIP="${TMPDIR:-/tmp}/DLSS-$VERSION.zip"

if [ ! -f "$ZIP" ] || ! echo "$SHA256  $ZIP" | sha256sum -c --status; then
    echo "Downloading DLSS SDK $VERSION (about 700 MB)..."
    curl -fL --retry 3 -o "$ZIP" "https://github.com/NVIDIA/DLSS/archive/refs/tags/v$VERSION.zip"
fi
echo "$SHA256  $ZIP" | sha256sum -c --status || { echo "SHA-256 mismatch for $ZIP" >&2; exit 1; }

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
P="DLSS-$VERSION"
unzip -q "$ZIP" "$P/include/*" "$P/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib" "$P/lib/Windows_x86_64/rel/nvngx_dlss.dll" "$P/LICENSE.txt" -d "$TMP"
mkdir -p "$DEST/include" "$DEST/lib" "$DEST/bin"
find "$TMP/$P/include" -name "*.h" -exec cp {} "$DEST/include/" \;
cp "$TMP/$P/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib" "$DEST/lib/"
cp "$TMP/$P/lib/Windows_x86_64/rel/nvngx_dlss.dll" "$DEST/bin/"
cp "$TMP/$P/LICENSE.txt" "$DEST/"
echo "DLSS SDK $VERSION -> $DEST"
