#!/bin/bash
# Package a Go plugin for a GitHub release:
#   dist/<id>-<version>-darwin-universal.zip   (manifest.json + universal binary + extra files)
#   dist/SHA256SUMS
# usage: tools/package-plugin.sh <plugin dir with manifest.json and main package> [out dir]
# Extra files: anything listed in the manifest's optional "files" array is copied too.
set -euo pipefail
SRC="$(cd "${1:?plugin dir}" && pwd)"
OUT="${2:-$PWD/dist}"
M="$SRC/manifest.json"
read -r ID VERSION EXEC < <(python3 -I -c 'import json,sys; m=json.load(open(sys.argv[1])); print(m.get("id") or m["name"], m["version"], m["exec"])' "$M")
TMP="$(mktemp -d)"; trap 'rm -rf "$TMP"' EXIT
PKG="$TMP/$ID"; mkdir -p "$PKG"
(cd "$SRC" && CGO_ENABLED=1 GOOS=darwin GOARCH=arm64 go build -trimpath -o "$TMP/arm64" . \
            && CGO_ENABLED=1 GOOS=darwin GOARCH=amd64 go build -trimpath -o "$TMP/amd64" .)
lipo -create -output "$PKG/$EXEC" "$TMP/arm64" "$TMP/amd64"
codesign --force --sign "${MAGICPLUG_SIGN_ID:--}" "$PKG/$EXEC" >/dev/null 2>&1
cp "$M" "$PKG/"
python3 -I -c 'import json,sys; print("\n".join(json.load(open(sys.argv[1])).get("files", [])))' "$M" | while read -r f; do
  if [[ -n "$f" ]]; then mkdir -p "$PKG/$(dirname "$f")"; cp -R "$SRC/$f" "$PKG/$f"; fi
done
mkdir -p "$OUT"
ZIP="$ID-$VERSION-darwin-universal.zip"
rm -f "$OUT/$ZIP"
(cd "$TMP" && zip -qr -X "$OUT/$ZIP" "$ID")
(cd "$OUT" && shasum -a 256 "$ZIP" > SHA256SUMS)
echo "$OUT/$ZIP"
cat "$OUT/SHA256SUMS"
