# apcmini: Akai APC mini mk2 plugin

| control | does |
|---|---|
| faders 1-8, master | MagicQ faders 1-9: moves the on-screen fader like a drag; MagicQ's pick-up applies |
| pad columns 1-8 | playbacks 1-8, one cue per row (top row = first cue on the page) |
| pad press | runs that cue: jumps on an active playback; on an inactive one sets the cue, then Go |
| track button | Go on that playback (LED on while active) |
| Shift + track button | Release |
| scene 1 / scene 2 | previous / next page of 8 cues (lit when there is one) |

Pad colours: dim white = cue, green = current cue, amber = next cue, off = no cue.

- The controller is found by name ("APC mini mk2", preferring a port with "Control" in its name) and can be
  plugged in or out at any time. The log (`~/Library/Logs/magicplug/magicplug.log`) lists the MIDI inputs
  while it waits.
- Turn off MagicQ's own APC support (Setup -> MIDI) so MagicQ and the plugin don't both react to it.
- Only playbacks/faders 1-9 are used (plugins may control 1-10).

## Testing without hardware
`build/apcsim` creates a virtual "APC mini mk2 (sim)" device and reads commands from stdin:
`fader <1-9> <0-127>`, `pad <col> <row>`, `track <n>`, `shift-track <n>`, `scene <n>`, `show` (prints the
LEDs), `sleep <ms>`. Build: `cd go && go build -o ../build/apcsim ./cmd/apcsim`.
