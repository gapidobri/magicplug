# apcmini: Akai APC mini mk2 plugin

| control | does |
|---|---|
| pads | exec grid 1 (View Execute page 1), top-left 8x8. Each pad shows its item's View Execute colour: full brightness when active, 10 % when not (`-dim 25|50|65` for brighter); tall items (faders) light every pad they cover. Pressing works like a finger on View Execute: items toggle, flash items are on while held |
| faders 1-8, master | MagicQ faders 1-9: moves the on-screen fader like a drag. Pick-up: a fader takes over only once it reaches the playback's level (within 2 %, or by passing it), and lets go when the level is changed elsewhere (screen, cue, another plugin) |
| track button | Go on playback 1-8 (LED on while active) |
| Shift + track button | Release |

`-grid N` (manifest `args`) shows another exec grid. Colours are matched to the nearest colour the APC can show.

- The controller is found by name ("APC mini mk2", preferring a port with "Control" in its name) and can be
  plugged in or out at any time. The log (`~/Library/Logs/magicplug/magicplug.log`) lists the MIDI inputs
  while it waits.
- Turn off MagicQ's own APC support (Setup -> MIDI) so MagicQ and the plugin don't both react to it.
- Only playbacks/faders 1-9 are used (plugins may control 1-10).

## Testing without hardware
`build/apcsim` creates a virtual "APC mini mk2 (sim)" device and reads commands from stdin:
`fader <1-9> <0-127>`, `pad <col> <row>`, `hold`/`up <col> <row>`, `track <n>`, `shift-track <n>`, `scene <n>`,
`show` (prints the LEDs as colour number + F/h brightness), `sleep <ms>`. Run a second plugin copy against it
with `build/apcmini -device "(sim)"` when a real APC is plugged in. Build: `cd go && go build -o ../build/apcsim ./cmd/apcsim`.
