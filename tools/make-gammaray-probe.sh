#!/bin/bash
# Build a GammaRay probe that can be injected into MagicQ.
#
# GammaRay (built against the Qt 6.11.1 SDK in ~/Qt) links Qt via
# @rpath/QtXxx.framework. MagicQ ships its own Qt as
# @executable_path/../Frameworks/libQt6Xxx.6.11.1.dylib. Injecting the stock
# probe would load a second Qt into the process, so this script copies the
# probe side of GammaRay and rewrites every Qt reference to MagicQ's dylibs.
set -euo pipefail

GR_APP="${GR_APP:-$HOME/opt/gammaray-qt6.11/GammaRay.app}"
OUT="${OUT:-$HOME/opt/gammaray-magicq-probe}"
MQ_FW="${MQ_FW:-/Applications/MagicQ/MagicQ.app/Contents/Frameworks}"
ABI_DIR="PlugIns/gammaray/3.4/qt6_11-arm64"

rm -rf "$OUT"
mkdir -p "$OUT/Contents/Frameworks" "$OUT/Contents/PlugIns/gammaray/3.4"
cp -R "$GR_APP/Contents/$ABI_DIR" "$OUT/Contents/PlugIns/gammaray/3.4/"
# Probe-side shared libs only (client/launcher/ui libs are not needed in-process)
for lib in core common kitemmodels; do
  cp -a "$GR_APP"/Contents/Frameworks/libgammaray_${lib}-qt6_11-arm64*.dylib "$OUT/Contents/Frameworks/"
done

# Map a Qt framework name to MagicQ's dylib, or empty if MagicQ doesn't ship it.
mq_lib() {
  local mod="$1" f
  for f in "$MQ_FW/libQt6${mod}.6.11.1.dylib" "$MQ_FW/libQt6${mod}.dylib"; do
    if [[ -e "$f" ]]; then echo "@executable_path/../Frameworks/$(basename "$f")"; return 0; fi
  done
  return 0
}

removed=()
while IFS= read -r -d '' f; do
  file "$f" | grep -q "Mach-O" || continue
  args=()
  missing=""
  while read -r dep; do
    mod="${dep#@rpath/Qt}"; mod="${mod%%.framework*}"
    tgt="$(mq_lib "$mod")"
    if [[ -z "$tgt" ]]; then missing+=" Qt$mod"; else args+=(-change "$dep" "$tgt"); fi
  done < <(otool -L "$f" | awk 'NR>1 && $1 ~ /^@rpath\/Qt[A-Za-z0-9]+\.framework/ {print $1}')

  if [[ -n "$missing" ]]; then
    # Needs a Qt module MagicQ doesn't have (Qml/Quick/...): drop it.
    rm -f "$f"; removed+=("$(basename "$f"):$missing"); continue
  fi
  # Remove absolute rpaths into the Qt SDK so nothing can pull in a 2nd Qt.
  while read -r rp; do args+=(-delete_rpath "$rp"); done < <(
    otool -l "$f" | awk '/LC_RPATH/{getline; getline; print $2}' | grep "^$HOME/Qt" || true)
  ((${#args[@]})) && install_name_tool "${args[@]}" "$f" 2>/dev/null
  codesign --force --sign - "$f" >/dev/null 2>&1
done < <(find "$OUT/Contents" -type f \( -name "*.dylib" -o -name "*.so" \) -print0)

echo "Probe written to: $OUT/Contents/$ABI_DIR/gammaray_probe.dylib"
if ((${#removed[@]})); then
  echo "Dropped plugins needing Qt modules MagicQ lacks:"; printf '  %s\n' "${removed[@]}"
fi
# Sanity check: nothing may still reference a Qt framework.
if find "$OUT/Contents" -type f \( -name "*.dylib" -o -name "*.so" \) -exec otool -L {} \; |
   grep -q "Qt[A-Za-z0-9]*\.framework"; then
  echo "ERROR: leftover Qt framework references" >&2; exit 1
fi
