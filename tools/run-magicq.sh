#!/bin/bash
# Development launcher: start the stock MagicQ with magicplug injected.
# MagicQ's entitlements (allow-dyld-environment-variables, disable-library-validation)
# make this work without touching or re-signing the app.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DYLIB="${MAGICPLUG_DYLIB:-$ROOT/build/libmagicplug.dylib}"
MAGICQ="${MAGICQ:-/Applications/MagicQ/MagicQ.app/Contents/MacOS/MagicQ}"

[[ -f "$DYLIB" ]] || { echo "Build first: cmake -S $ROOT -B $ROOT/build -G Ninja && cmake --build $ROOT/build" >&2; exit 1; }
echo "log:   ~/Library/Logs/magicplug/magicplug.log"
echo "dumps: ~/Library/Application Support/magicplug/dumps/  (Ctrl+Alt+Shift+D for another)"
DYLD_INSERT_LIBRARIES="$DYLIB" exec "$MAGICQ" "$@"
