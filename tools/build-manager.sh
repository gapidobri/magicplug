#!/bin/bash
# Build "MagicQ Plugin Manager.app" (go/manager, Wails) with the magicplug core inside
# (Contents/Resources/libmagicplug.dylib). Output: build/MagicQ Plugin Manager.app
#
# Wails 2.10's CLI is built with a golang.org/x/tools too old for current Go ("package ... without
# types"); this script builds its own copy of the CLI with a current x/tools in build/wails-cli.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WAILS_VERSION=v2.10.1
CLI="$ROOT/build/wails-cli"
cmake --build "$ROOT/build"

if [[ ! -x "$CLI/bin/wails" ]]; then
  mkdir -p "$CLI"
  (cd "$CLI" && { [[ -f go.mod ]] || go mod init wailscli >/dev/null 2>&1; } \
    && go get "github.com/wailsapp/wails/v2/cmd/wails@$WAILS_VERSION" golang.org/x/tools@latest >/dev/null 2>&1 \
    && GOBIN="$CLI/bin" go install github.com/wailsapp/wails/v2/cmd/wails)
fi

cd "$ROOT/go/manager"
"$CLI/bin/wails" build -clean -platform darwin/universal -ldflags "-X main.version=${MAGICPLUG_VERSION:-$(sed -n 's/^project(magicplug VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")}" >/dev/null
APP="$ROOT/go/manager/build/bin/MagicQ Plugin Manager.app"
cp "$ROOT/build/libmagicplug.dylib" "$APP/Contents/Resources/libmagicplug.dylib"
/usr/libexec/PlistBuddy -c "Set :CFBundleIdentifier dev.magicplug.manager" "$APP/Contents/Info.plist"
VERSION="${MAGICPLUG_VERSION:-$(sed -n 's/^project(magicplug VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")}"
/usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString $VERSION" -c "Set :CFBundleVersion $VERSION" "$APP/Contents/Info.plist"
if [[ -n "${MAGICPLUG_SIGN_ID:-}" ]]; then
  # Release: inside-out, hardened runtime, secure timestamp (required for notarisation).
  codesign --force --timestamp --sign "$MAGICPLUG_SIGN_ID" "$APP/Contents/Resources/libmagicplug.dylib"
  codesign --force --timestamp --options runtime --sign "$MAGICPLUG_SIGN_ID" "$APP"
  codesign --verify --strict --deep "$APP"
else
  codesign --force --deep --sign - "$APP" >/dev/null # development: ad-hoc
fi
rm -rf "$ROOT/build/MagicQ Plugin Manager.app"
mv "$APP" "$ROOT/build/"
echo "built $ROOT/build/MagicQ Plugin Manager.app"
