#!/bin/bash
# Rewrite @rpath/QtXxx.framework references in a Mach-O to MagicQ's bundled
# @executable_path/../Frameworks/libQt6Xxx.6.11.1.dylib, then ad-hoc sign it.
set -euo pipefail
f="$1"
MQ_FW="${MQ_FW:-/Applications/MagicQ/MagicQ.app/Contents/Frameworks}"
args=()
while read -r dep; do
  mod="${dep#@rpath/Qt}"; mod="${mod%%.framework*}"
  tgt=""
  for c in "libQt6${mod}.6.11.1.dylib" "libQt6${mod}.dylib"; do
    if [[ -e "$MQ_FW/$c" ]]; then tgt="@executable_path/../Frameworks/$c"; break; fi
  done
  [[ -n "$tgt" ]] || { echo "error: MagicQ does not ship Qt$mod (needed by $f)" >&2; exit 1; }
  args+=(-change "$dep" "$tgt")
done < <(otool -L "$f" | awk 'NR>1 && $1 ~ /^@rpath\/Qt[A-Za-z0-9]+\.framework/ {print $1}' | sort -u)
((${#args[@]})) && install_name_tool "${args[@]}" "$f" 2>/dev/null
codesign --force --sign - "$f" >/dev/null
