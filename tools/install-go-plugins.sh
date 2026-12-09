#!/bin/bash
# Build every Go plugin in go/plugins/<name>/ (must contain manifest.json) and install it to
# ~/Library/Application Support/magicplug/plugins/<name>/. MagicQ picks it up on next launch
# or via magicplug → Plugins → Reload Plugins.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$HOME/Library/Application Support/magicplug/plugins"
cd "$ROOT/go"
for dir in plugins/*/; do
  name="$(basename "$dir")"
  [[ -f "$dir/manifest.json" ]] || { echo "skip $name (no manifest.json)"; continue; }
  exec_name="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["exec"])' "$dir/manifest.json")"
  mkdir -p "$DEST/$name"
  go build -o "$DEST/$name/$exec_name" "./$dir"
  cp "$dir/manifest.json" "$DEST/$name/manifest.json"
  echo "installed $name -> $DEST/$name"
done
