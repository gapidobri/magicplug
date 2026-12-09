#!/bin/bash
# Quit MagicQ (via magicplug's app.quit, which confirms the quit dialog; falls back to a normal
# quit), install the current build, relaunch through the launcher and wait until plugins are up.
# usage: tools/restart-magicq.sh [--no-install] [--debug]
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LOG="$HOME/Library/Logs/magicplug/magicplug.log"
install=1; debug=0
for a in "$@"; do
  case "$a" in --no-install) install=0 ;; --debug) debug=1 ;; esac
done

if pgrep -x MagicQ >/dev/null; then
  "$ROOT/build/mqctl" quit 2>/dev/null || osascript -e 'quit app "MagicQ"' 2>/dev/null
  for _ in $(seq 1 60); do pgrep -x MagicQ >/dev/null || break; sleep 1; done
  if pgrep -x MagicQ >/dev/null; then echo "MagicQ did not quit (dialog still open?)" >&2; exit 1; fi
fi
if [[ $install == 1 ]]; then "$ROOT/tools/install.sh" >/dev/null || exit 1; fi

n0=$(wc -l < "$LOG" 2>/dev/null || echo 0)
if [[ $debug == 1 ]]; then
  MAGICPLUG_DEBUG=1 nohup "$ROOT/tools/run-magicq.sh" >/dev/null 2>&1 &
else
  open "$HOME/Applications/MagicQ (magicplug).app"
fi
for _ in $(seq 1 90); do
  tail -n +$((n0 + 1)) "$LOG" 2>/dev/null | grep -q "plugins: .* plugin(s) found" && break
  sleep 1
done
sleep 1
tail -n +$((n0 + 1)) "$LOG" | grep -E "bindings ok|plugins: .* found" || { echo "MagicQ did not come up" >&2; exit 1; }
