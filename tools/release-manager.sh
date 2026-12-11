#!/bin/bash
# Release build of the MagicQ Plugin Manager: signed with a Developer ID, packed in a DMG, notarised
# by Apple and stapled, so it opens without warnings on any Mac.
#
# One-time setup (stores an app-specific password in the keychain; https://account.apple.com →
# Sign-In and Security → App-Specific Passwords):
#   xcrun notarytool store-credentials magicplug --apple-id <apple id> --team-id <team id>
#
# usage: tools/release-manager.sh [version]      → build/MagicQ-Plugin-Manager-<version>.dmg
# env:   MAGICPLUG_SIGN_ID  (default: the first "Developer ID Application" identity)
#        NOTARY_PROFILE     (default: magicplug)   SKIP_NOTARIZE=1 to stop after signing
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="${1:-$(sed -n 's/^project(magicplug VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")}"
PROFILE="${NOTARY_PROFILE:-magicplug}"
if [[ -z "${MAGICPLUG_SIGN_ID:-}" ]]; then
  MAGICPLUG_SIGN_ID="$(security find-identity -v -p codesigning | sed -n 's/.*"\(Developer ID Application: [^"]*\)".*/\1/p' | head -1)"
fi
[[ -n "$MAGICPLUG_SIGN_ID" ]] || { echo "no Developer ID Application certificate in the keychain" >&2; exit 1; }
if [[ -z "${SKIP_NOTARIZE:-}" ]] && ! xcrun notarytool history --keychain-profile "$PROFILE" >/dev/null 2>&1; then
  echo "notarisation credentials \"$PROFILE\" missing; run once:" >&2
  echo "  xcrun notarytool store-credentials $PROFILE --apple-id <apple id> --team-id <team id>" >&2
  exit 1
fi
[[ -z "$(git -C "$ROOT" status --porcelain --untracked-files=no)" ]] || echo "warning: uncommitted changes are included" >&2

echo "== build + sign ($MAGICPLUG_SIGN_ID)"
MAGICPLUG_SIGN_ID="$MAGICPLUG_SIGN_ID" MAGICPLUG_VERSION="$VERSION" "$ROOT/tools/build-manager.sh"
APP="$ROOT/build/MagicQ Plugin Manager.app"

echo "== dmg"
DMG="$ROOT/build/MagicQ-Plugin-Manager-$VERSION.dmg"
STAGE="$(mktemp -d)"; trap 'rm -rf "$STAGE"' EXIT
cp -R "$APP" "$STAGE/"
ln -s /Applications "$STAGE/Applications"
rm -f "$DMG"
hdiutil create -quiet -volname "MagicQ Plugin Manager $VERSION" -srcfolder "$STAGE" -fs HFS+ -format UDZO "$DMG"
codesign --force --timestamp --sign "$MAGICPLUG_SIGN_ID" "$DMG"

if [[ -n "${SKIP_NOTARIZE:-}" ]]; then
  echo "signed (not notarised): $DMG"
  exit 0
fi
echo "== notarise (a few minutes)"
xcrun notarytool submit "$DMG" --keychain-profile "$PROFILE" --wait | tee "$STAGE/notary.txt"
if ! grep -q "status: Accepted" "$STAGE/notary.txt"; then
  id="$(sed -n 's/^ *id: //p' "$STAGE/notary.txt" | head -1)"
  [[ -n "$id" ]] && xcrun notarytool log "$id" --keychain-profile "$PROFILE" >&2
  exit 1
fi
xcrun stapler staple "$DMG"
xcrun stapler staple "$APP" >/dev/null 2>&1 || true # the build/ copy, for local testing

echo "== check"
spctl --assess --type open --context context:primary-signature -v "$DMG"
(cd "$ROOT/build" && shasum -a 256 "$(basename "$DMG")" > SHA256SUMS)
echo "release: $DMG"
cat "$ROOT/build/SHA256SUMS"
echo
echo "publish (the Manager's self-update needs both files):"
echo "  gh release create v$VERSION \"$DMG\" \"$ROOT/build/SHA256SUMS\" --title \"MagicQ Plugin Manager $VERSION\" --generate-notes"
