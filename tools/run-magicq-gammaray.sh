#!/bin/bash
# Launch MagicQ with the GammaRay probe injected, then open the GammaRay client.
set -euo pipefail

PROBE_DIR="${PROBE_DIR:-$HOME/opt/gammaray-magicq-probe/Contents/PlugIns/gammaray/3.4/qt6_11-arm64}"
MAGICQ="${MAGICQ:-/Applications/MagicQ/MagicQ.app/Contents/MacOS/MagicQ}"
GAMMARAY="${GAMMARAY:-$HOME/opt/gammaray-qt6.11/GammaRay.app/Contents/MacOS/gammaray}"
ADDR="tcp://127.0.0.1:11732"

DYLD_INSERT_LIBRARIES="$PROBE_DIR/gammaray_probe.dylib" \
GAMMARAY_ProbePath="$PROBE_DIR" \
GAMMARAY_ServerAddress="$ADDR" \
GAMMARAY_UNSET_DYLD=1 \
  "$MAGICQ" "$@" &
echo "MagicQ pid $!"

# Wait for the probe's server, then connect the client UI.
until nc -z 127.0.0.1 11732 2>/dev/null; do sleep 1; done
exec "$GAMMARAY" --connect "$ADDR"
