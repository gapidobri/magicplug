#!/bin/bash
# Install magicplug for everyday use:
#   1. copy the built dylib to ~/Library/Application Support/magicplug/
#   2. create "~/Applications/MagicQ (magicplug).app", a tiny launcher that starts
#      the ORIGINAL, untouched MagicQ with the dylib injected.
#
# No binary patching or re-signing: MagicQ's own entitlements allow
# DYLD_INSERT_LIBRARIES and unsigned libraries, so the real app keeps its
# signature, auto-update and permissions. Remove the launcher to uninstall.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SUPPORT="$HOME/Library/Application Support/magicplug"
LAUNCHER="$HOME/Applications/MagicQ (magicplug).app"
MAGICQ_APP="${MAGICQ_APP:-/Applications/MagicQ/MagicQ.app}"

cmake --build "$ROOT/build"
mkdir -p "$SUPPORT/plugins"
cp "$ROOT/build/libmagicplug.dylib" "$SUPPORT/libmagicplug.dylib"
codesign --force --sign - "$SUPPORT/libmagicplug.dylib" >/dev/null

rm -rf "$LAUNCHER"
mkdir -p "$LAUNCHER/Contents/MacOS" "$LAUNCHER/Contents/Resources"
cp "$MAGICQ_APP/Contents/Resources/MagicQ.icns" "$LAUNCHER/Contents/Resources/" 2>/dev/null || true
cat > "$LAUNCHER/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleExecutable</key><string>launch</string>
  <key>CFBundleIdentifier</key><string>local.magicplug.launcher</string>
  <key>CFBundleName</key><string>MagicQ (magicplug)</string>
  <key>CFBundleIconFile</key><string>MagicQ.icns</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>LSUIElement</key><true/>
</dict></plist>
EOF
cat > "$LAUNCHER/Contents/MacOS/launch" <<EOF
#!/bin/bash
# Start stock MagicQ with magicplug. Falls back to plain MagicQ if the dylib is missing.
DYLIB="$SUPPORT/libmagicplug.dylib"
MQ="$MAGICQ_APP/Contents/MacOS/MagicQ"
if [[ -f "\$DYLIB" ]]; then export DYLD_INSERT_LIBRARIES="\$DYLIB"; fi
exec "\$MQ" "\$@"
EOF
chmod +x "$LAUNCHER/Contents/MacOS/launch"
codesign --force --sign - "$LAUNCHER" >/dev/null

echo "Installed:"
echo "  dylib    $SUPPORT/libmagicplug.dylib"
echo "  launcher $LAUNCHER"
echo "  logs     ~/Library/Logs/magicplug/magicplug.log"
