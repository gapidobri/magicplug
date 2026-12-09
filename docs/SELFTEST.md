# Self-test

`build/selftest` (built from `go/cmd/selftest`) runs every API feature against MagicQ and checks the results by
reading state back. It needs a dedicated test show, never a real one, because it changes the selection, the
programmer, playbacks 1–2 and fader 1. It restores them at the end.

## Test show
- Patch: heads 1–4 generic dimmers, heads 5–6 any moving head
- Group 1 = heads 1–4
- Playback 1: 3 cues, Cue text `one`, `two`, `three`
- Playback 2: 1 cue, Cue text `@pulse 1 3`
- Layout **Full** (on-screen faders visible); `pulse` plugin installed

## Run
```
(cd go && go build -o ../build/selftest ./cmd/selftest)
build/selftest            # all sections, prints only failures
build/selftest -v         # also passes
build/selftest -only fader
```
Exit code 0 = all passed. Screenshots taken during the run are in
`~/Library/Application Support/magicplug/screenshots/`.

After a core change: `tools/install.sh`, relaunch MagicQ via `~/Applications/MagicQ (magicplug).app`, then run it.
After a plugin change: `tools/install-go-plugins.sh && build/mqctl reload`, then run it.

## Recording
The `record` section writes to the test show: it records into **PB3 cue 100** (created on the first run;
later runs check that creating it again is refused, then replace / update / merge / remove it). PB3's stack
therefore grows by at most that one cue. **PB10 must stay empty** (used for the "no cue stack" check).
The `cuecreate` section builds **PB3 cue 200** from the cue store and removes/deletes it again, leaving the show unchanged. The `cueedit` section edits PB3 cue 100.

The `events` section builds and removes **PB3 cue 300** and moves **PB1** to 30 % and back, leaving the show unchanged.

The `exec` section needs exec grid 1 of the test show: item 46 "yellow" (cue stack, colour yellow) and item 43
"flash" (flash cue stack). It toggles them and leaves both off.

The `permissions` section installs a throwaway plugin `selftest-perm` (Python), reloads plugins twice (other
plugins restart) and removes it again.
