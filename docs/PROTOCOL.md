# magicplug plugin protocol (api 1)

- **Transport:** Unix domain socket `~/Library/Application Support/magicplug/magicplug.sock`
  (`$MAGICPLUG_SOCKET` overrides on the client side). Mode `0700`. Same-user connections only (checked with `getpeereid`).
- **Framing:** one JSON object per line (`\n`). Max request line 64 KiB.
- **Threading:** requests run on MagicQ's GUI thread, in order per connection.

## Messages
```
request   {"id": <any>, "method": "<name>", "params": {…}}
response  {"id": <same>, "result": {…}}   or   {"id": <same>, "error": {"code": n, "message": "…"}}
event     {"event": "<name>", "data": {…}}
```
`hello` must be the first request.

## Methods
| method | params | result / notes |
|---|---|---|
| `hello` | `plugin` (string), `api` (1) | `{api, magicplug, magicq, native, methods[], events[], plugin, launched, permissions, safeMode}`. For a plugin MagicQ started, `plugin` is its manifest id whatever was sent, `launched` is true and `permissions` lists what it may do; tools run by hand get `launched: false`, `permissions: "all"` |
| `settings.get` | `plugin` (outside tools only) | `{plugin, values, schema}`: the plugin's settings, manifest defaults filled in |
| `settings.set` | `values` {key: value; `null` resets}, `plugin` (outside tools only) | `{values}`; validated against the manifest schema, saved to `settings/<id>.json` |
| `ping` | none | `{pong:true}` |
| `log` | `msg` | writes `[plugin] msg` to magicplug.log |
| `programmer.clear` | none | clears the programmer (undoable, same internals as CLEAR / `9H`) |
| `patch.heads` | none | `{heads: [{number, name, personality, channels}, …]}`: all patched heads, by head number (as in Patch) |
| `playback.get` | `playback` (optional, 1..202) | `{playbacks: [{playback, active, level (0..100 %), cues, index, cue, text}, …]}`: playbacks with a cue stack or active; `index`/`cue`/`text` only while active |
| `playback.go` | `playback` (1..10) | Go; activates the playback if it is off |
| `playback.release` | `playback` (1..10) | release |
| `playback.level` | `playback` (1..10), `level` (0..100 %) | sets the playback level directly; the on-screen fader does **not** move (for plugin-driven effects). Own rate limit: 100/s, burst 120 (shared with `fader.move`) |
| `cue.record` | `playback` (1..10), `cue?` (id, e.g. 2.5), `mode?` (`new` default, `replace`, `merge`, `remove`) | `{cues, added: [ids], cue?, message?}`. Records the programmer into the playback, same as Remote Protocol 200..203H. `new` without `cue` = next free cue; other modes without `cue` use the playback's current cue (must be active). Errors: cue exists (`new`), missing cue, MagicQ refusal (its status text) |
| `cue.update` | `playback` (1..10) | merges the programmer into the playback's current cue (= picking the cue in MagicQ's Update window). Playback must be active, programmer non-empty |
| `cue.get` | `q`, or `playback` (1..202) + `cue` (id) | `{q, heads: [...]}`, same shape as `programmer.get`: the values recorded in that cue (not values tracking in from earlier cues, not group-cue values) |
| `cue.set` | `q`, or `playback` (1..10) + `cue` (id); `values: [{head, attr (name or number), value 0..255, fine?}]` (≤4096) | `{written}` (channel values; 16-bit attributes count twice). Adds or changes values in a recorded cue the way MagicQ's Cue window does: **the programmer is not used or changed**, running playbacks pick the change up. All values are checked first, nothing is written if any is invalid. `fine` defaults to `value` for intensity (255 = FULL) and 0 otherwise. Respects MagicQ user permissions |
| `cue.create` | `name?` (≤15 ASCII chars) | `{q}`: creates an empty cue in the cue store (default cue times from Setup), not on any playback. Fill it with `cue.set {q}`, then `stack.add`. The programmer is not used |
| `stack.add` | `playback` (1..10), `q`, `cue?` (id; omit for the next free id) | `{cue, cues}`: puts cue store cue `q` on the playback as that cue id (MagicQ creates the cue stack if the playback has none). Error if the id exists |
| `stack.remove` | `playback` (1..10), `cue` (id) | `{q, cues}`: removes the cue from the playback as the Cue Stack window does; the cue stays in the cue store as `q` |
| `cue.delete` | `q` | deletes the cue from the cue store; refused while a cue stack step or FX uses it (`stack.remove` first) |
| `exec.get` | `grid` (1..100, default 1) | `{grid, exists, name, cols, rows, items: [{item, row, col, height, type, label, target, name, text, active, flash, solo, color, baseColor, bitmap?}]}`: an exec grid = a page of the Execute window. `item` is the 1-based cell (row by row), `label` the letters MagicQ shows (CS, C, P, B, G, Q, F, M, I, ...), `color` the colour View Execute draws now (`#RRGGBB`, 51 % when inactive), `baseColor` the colour when active |
| `exec.press` | `grid`, `item`, `down` (default true) | a finger on View Execute: send `down: true` then `down: false`. Items toggle on down; flash items are on while held. Same internals as the Execute window |
| `exec.activate` / `exec.release` | `grid`, `item` | activate (no toggle) / release an item, as MagicQ's exec-grid playback buttons and the 74H remote code do |
| `fader.move` | `fader` (1..10), `level` (0..100 %) | `{position}`: moves the on-screen fader exactly like a drag (or a MIDI controller): the level follows straight away. MagicQ's pick-up compares with the on-screen fader, which this call moves, so a hardware controller plugin needs its own pick-up (see `go/plugins/apcmini/pickup.go`). Error 13 if the console is locked |
| `playback.jump` | `playback` (1..10), `cue` (id as shown) or `index` (0-based) | go to that cue |
| `programmer.get` | none | `{heads: [{head, values: [{attr, name, value (0..255), fine?}, …]}, …]}`: the programmer contents, grouped by head, in programmer order. 16-bit attributes appear once, with `fine` holding the fine byte |
| `selection.get` | none | `{heads: [101, 103, …]}`: selected head numbers in selection order |
| `selection.add` / `selection.remove` | `from`, `to` (head numbers as in Patch, inclusive, ≤4096 per call) | `{matched}`: how many of those heads exist (same internals as `1H`/`2H`) |
| `selection.clear` | none | deselect all (`3H`) |
| `selection.group` | `group` (1..5000) | select group (`4H`) |
| `programmer.intensity` | `level` (0..100 %, whole percent), `fade` (s, optional) | intensity of selected heads (`5H`), via MagicQ's percent table |
| `programmer.attribute` | `attr` (name like `"pan"`, `"gobo1"`, `"col mix"`, or number 0..63), `value` (0..255), `fade` (s, optional) | attribute of selected heads (`6H`) |
| `attributes.list` | none | `{attributes: [{name, num}, …]}`: the 50 attribute numbers documented in the MagicQ manual |
| `command` | `cmd` (ChamSys Remote Protocol, ≤900 chars) | error 11 if MagicQ's remote protocol is disabled (MagicQ PC without Wing). `90–94H` and `≥200H` refused (13) |
| `subscribe` / `unsubscribe` | `events` (string[]) | `{events: [current subscriptions]}` |
| `menu.add` | `id`, `title` | adds an item to the magicplug menu (replaces same id). Removed on disconnect |
| `menu.remove` | `id` | none |

Rate limit for every method that changes MagicQ (`command`, `programmer.*`, `selection.*`): 20/s sustained, burst 40 (error 12).

## Events
`hello` lists every event in `events`; `subscribe` refuses unknown names. The per-playback events (`cue.go`,
`playback.released`, `playback.level`, `stack.changed`, `playback.timecode`) can be scoped to one playback by
subscribing to `<event>:<n>`, e.g. `playback.timecode:1` for PB1 only; events still arrive under the plain name. Each check runs only while at least one
plugin is subscribed. The first check after subscribing records a baseline, so read the current state with the
matching `*.get` method.

| event | data | when (checked every) |
|---|---|---|
| `cue.go` | `{playback, index, cue, text, cues}` | a playback went to a cue (10 ms, see below) |
| `playback.released` | `{playback}` | a playback was released (10 ms) |
| `playback.level` | `{playback, level}` | level changed by a whole percent, from any source: fader, MIDI, plugin (10 ms) |
| `stack.changed` | `{playback, cues}` | a playback's cue stack changed: cue recorded, added, removed or edited, stack created/removed (250 ms) |
| `cues.changed` | `{created: [Q], changed: [Q], deleted: [Q]}` | cue store cues created, edited or deleted, batched per check; loading a show reports everything at once (250 ms) |
| `programmer.changed` | `{heads, values}` | programmer contents changed; call `programmer.get` for them (250 ms) |
| `selection.changed` | `{heads: [...]}` | selection changed (250 ms) |
| `exec.changed` | `{grid}` | something View Execute shows in that grid changed: item state, colour, text, layout; call `exec.get` (50 ms) |
| `timecode` | `{value, text, hours, minutes, seconds, frames, simulator, running, generatePlayback?}` | the main timecode (what the Status Display shows: simulator, LTC/MIDI/Art-Net decode or generation) changed, once per frame (10 ms) |
| `playback.timecode` | `{playback, value, text, hours, minutes, seconds, frames, stopped}` | the internal timecode of an active playback (stack not set to External timecode) changed, up to 100/s (10 ms) |
| `window.front` | `{name}` e.g. `"Patch"`, `"Prog"`, `"Output"` | a MagicQ window came to the front |
| `menu.triggered` | `{id}` | always delivered, to the plugin that added the item |
| `settings.changed` | `{values}` | this plugin's settings changed (Manager, `settings.set`, file edit); only sent to that plugin |
| `plugins.changed` | `{}` | a plugin started, stopped, crashed, was enabled/disabled, or plugins were reloaded; call `plugins.list` |

`stack.changed` and `cues.changed` read the change counters MagicQ itself bumps for network sync (`stack_changed`,
`cue_changed`), so they catch changes from the UI, the Remote Protocol, networked consoles and plugins alike.
All events together cost MagicQ about 1 % of one CPU core.

## Permissions
MagicQ starts each plugin itself. When a connection comes in, the core looks at the connecting process and its
parents: if one of them is a plugin it started, the connection is that plugin and only the methods its manifest's
`permissions` allow are accepted (error `13` otherwise). Tools the user runs by hand (`mqctl`, `selftest`, the
Manager) are not plugins and are not restricted; the socket only accepts the user's own processes.

| permission | methods |
|---|---|
| (always) | reading: `hello`, `ping`, `log`, `*.get`, `patch.heads`, `attributes.list`, `plugins.list`, `subscribe`, own `settings.*`, stopping/restarting yourself |
| `playback.control` | `playback.go/release/level/jump`, `playback.timecode.play/pause/set`, `fader.move` |
| `exec.control` | `exec.press/activate/release` |
| `programmer` | `programmer.clear/intensity/attribute`, `selection.add/remove/clear/group` |
| `cue.edit` | `cue.record/update/set/create/delete`, `stack.add/remove`, `stack.timecode.set`, `stack.steps.timecode`, `stack.steps.times` |
| `timecode` | `timecode.simulator/play/pause/set/generate` |
| `remote.command` | `command` |
| `ui` | `menu.add/remove` |
| `app` | `app.quit`, `ui.screenshot`, `plugins.*` on other plugins, `debug.read` |

`midi`, `audio`, `network`, `files` can be declared (shown to the user at install) but are not enforced: plugins are
ordinary programs. A plugin that starts a helper detached from itself (e.g. via `open` or launchd) escapes the
check; permissions keep honest plugins in their lane, they are not a sandbox.

## Error codes
`-32700` invalid JSON · `-32600` invalid request · `-32601` unknown method · `-32602` invalid params ·
`1` hello required · `2` api mismatch · `10` unavailable (binding missing on this MagicQ build) ·
`11` disabled by MagicQ · `12` rate limited · `13` not permitted

## Clients
Go: `github.com/gapidobri/magicplug/go/magicplug` (see `go/plugins/clearbutton`, `templates/go-plugin`). Manual testing: `nc -U ~/Library/Application\ Support/magicplug/magicplug.sock`.

### Event `selection.changed`
`{"event":"selection.changed","data":{"heads":[101,103]}}`: sent when the selection changes, whether from
MagicQ's UI or a plugin. It is checked every 250 ms, and only while at least one plugin is subscribed.
The first poll after subscribing only records a baseline, so call `selection.get` for the current state.

### Debug: `debug.read`
Only when MagicQ was started with `MAGICPLUG_DEBUG=1` (for example `MAGICPLUG_DEBUG=1 tools/run-magicq.sh`).
`{base:"0x…" (unslid address), deref, offset, len ≤ 65536}` → `{hex}`. Read-only, and safe on bad addresses.
Otherwise it fails with error 13.

### Event `cue.go`
`{"event":"cue.go","data":{"playback":1,"index":1,"cue":2,"text":"beta","cues":3}}`: a playback went to a cue
(Go, activation, or a jump), including a Go back to the same cue. `text` is the cue's Text column, so plugins can
react to tags like `@rain start`. Checked every 10 ms while subscribed, because MagicQ's Go flag lasts one frame (~30 ms).

### Timecode: `timecode.get`, events `timecode` and `playback.timecode`
`timecode.get` → `{main: {value, text, hours, minutes, seconds, frames, simulator, running, generatePlayback?}, playbacks: [{playback, value, text, hours, minutes, seconds, frames, stopped}]}`.
`value` is MagicQ's own encoding, a signed count of hundredths: `h*360000 + m*6000 + s*100 + ff`. `frames` is the
frame number for external timecode (0..24 at EBU-25) and hundredths of a second for a cue stack's internal timecode,
which runs at 100 frames per second from 0 when the stack is activated. `text` is as MagicQ shows it, `00/01/02.03`;
negative times get a leading `-` and every part is negative. `main` is the timecode the Status Display shows;
`simulator` is true while the Timecode Simulator is on (Setup, soft button Y), `running` while it
runs (soft button X); `generatePlayback` is set while generation follows a playback (`timecode.generate` mode `playback`). `playbacks` lists the active playbacks
whose cue stack is not set to External timecode (Cue Stack, View Options, Timecode), with the time the Cue Stack
window shows; `stopped` means the stack's timecode is paused.
The events send the same objects, one per change. The main timecode is checked every 10 ms, so a running source
gives one event per frame; a playback's internal timecode changes about every 30 ms while it runs. Subscribe to
`playback.timecode:<n>` to get only playback n's.

### Controlling a playback's internal timecode
| method | params | what |
|---|---|---|
| `playback.timecode.play` | `playback` | start / resume the internal timecode (macro `I1001`, GO on a paused timecode stack) |
| `playback.timecode.pause` | `playback` | pause it where it is (macro `I1000`) |
| `playback.timecode.set` | `playback`, `value` or `text` | jump to a time, like typing it and pressing soft button X in the Cue Stack window: the stack follows to the matching cue, and a paused timecode stays paused |

`value` is hundredths as the events report it; `text` is `"00/01/30.00"`, `"00:01:30.00"`, or a shorter form counted
from the right (`"90"`, `"1:30.5"`), with an optional leading `-`. Playbacks 1..10 only, active, with a cue stack not
set to External timecode (error 10/13, or -32602 with `playback is not active` / `cue stack is set to External
timecode`). Play/pause on a timecode that is already playing/paused does nothing and succeeds. To restart from 0, set
`value: 0` (then `play` if it was paused). Needs the `playback.control` permission; same rate limit as `playback.go`.

### Main timecode: simulator and generation (permission `timecode`)
| method | params | what |
|---|---|---|
| `timecode.simulator` | `on` (bool) | Timecode Simulator on/off (Setup, soft button Y). While on, received timecode is ignored |
| `timecode.play` / `timecode.pause` | none | start / stop the simulator (soft button X); error `the Timecode Simulator is off` otherwise |
| `timecode.set` | `value` or `text` | set the main timecode: the simulator's time, or where free-running generation runs from |
| `timecode.generate` | `mode`: `off` / `on` / `playback`, `playback` (1..10), `value`/`text` (with `on`) | the cue stack macros `W0`, `W1`, `Q<time>` (set the time and generate from it) and `W2` (generate the playback's internal timecode) |

Generation sends whatever Setup, MIDI/Timecode, Timecode Generation selects (LTC, MIDI, Art-Net); with it set to
None these change MagicQ's state but nothing goes out. The simulator has no MagicQ function to call: like its Setup
soft buttons and Execute-grid TC items, magicplug flips the simulator bits atomically and redraws Setup.

### Cue stack timecode options: `stack.timecode.get` / `stack.timecode.set`
`stack.timecode.get {playback}` (1..202) → `{playback, external, offset, loop, loopIn, loopOut}`, times as in
`timecode.get`. `stack.timecode.set {playback (1..10), offset?, loop?, loopIn?, loopOut?}` (permission `cue.edit`)
changes the given options of Cue Stack, View Options, Timecode and returns them. Times are hundredths or text.
`offset` may be negative and goes through MagicQ's own setter (also updates the stack's TC tracks). Loop in/out
are clamped at 0 and kept in order like the options window: setting loop in above loop out moves loop out up, and the
other way round. With `loop` on, the internal timecode jumps back to loop in when it passes loop out (loop out 0 =
no loop). This edits the show.

### Cue stack steps and their timecode: `stack.steps` / `stack.steps.timecode`
`stack.steps {playback}` (1..202) → `{playback, steps: [{index, cue, text, q, halt, follow?, ignoreTimecode?, timecode?, delay, fade}]}`.
`index` is the 0-based position, `cue` the id as shown, `halt` one of `yes`, `no`, `timecode`, `remote`, `schedule`;
`follow` is the Wait column's "Foll"; `timecode` (as in `timecode.get`) is present for `halt: "timecode"` steps;
`delay` / `fade` are the cue's times in seconds as the Delay / Fade columns show them (absent for a step without a cue).

`stack.steps.timecode {playback (1..10), steps: [{index, timecode}]}` (permission `cue.edit`) sets the given steps
to Halt "Tc" at those times (hundredths or text) in one edit, or takes a step off Tc with `timecode: null` (it goes
back to what it was; Wait settings such as Follow are kept either way). It is refused when the stack's Tc steps would
not be in increasing time order, so move several steps in one call (a ripple), in any order. Steps are not reordered.
Afterwards MagicQ re-syncs a running stack, as when its Timeline window adds a cue at a time. Returns the steps.

`stack.steps.times {playback (1..10), steps: [{index, delay?, fade?}]}` (permission `cue.edit`) sets the delay and/or
fade (seconds, 0..1900) of the steps' cues, one value for every attribute group, like the Timeline window's encoders C
and D. MagicQ keeps times in 0.03 s steps, so values are rounded the way MagicQ rounds them (12.34 → 12.35). The cue
is the cue store's Q: every stack using that Q sees the change. Returns the steps.

### Cue stack TC Tracks: `stack.tracks`
`stack.tracks {playback}` (1..202) → `{playback, tracks: [{track, macro, name, offset, muted, steps: [...]}]}`, read-only.
A TC Track (Timeline Editor, "Record new TC Track") is a key macro recorded against the stack's timecode; a stack has
up to 10 (`track` 1..10). `name` is the macro's ("CS1 TRK1"), `offset` (hundredths) is already added to the step
times, `muted` means its steps are not executed. Each step: `{step, time, type, label, raw, action?, playback?, page?,
level?, duration?}`:
- `step` is the 1-based position, the Timeline Editor's "S<n>"; `time` in hundredths (timecode encoding)
- `type` is MagicQ's macro step type: `0x101` (257) playback action, `0x102` cue stack action, `1` key, `2` fader,
  `9`/`10` button, others; `label` is the Timeline Editor's item text ("Level", "Flash", "Go 2.00", "Release",
  "Activate", "Pressed", ...)
- playback actions: `playback` 1..202 and `page` (the Editor shows one row per target, "(P1 PB4)"), `action`
  1 Flash, 2 Go, 3 Stop, 4 Release, 5 Level; `level` 0..100 % for Flash/Level; `duration` in seconds for
  Flash/Release/Level (how long the Editor draws the item)
- `raw` is the step's fields `[u16 +6, u32 +8, u32 +0xc]` for types not decoded here

### Event `playback.released`
`{"event":"playback.released","data":{"playback":1}}`

### Development helpers
| method | params | result |
|---|---|---|
| `ui.screenshot` | none | `{path}`: PNG of MagicQ's main window in `~/Library/Application Support/magicplug/screenshots/` |
| `app.quit` | none | quits MagicQ the normal way and answers its "Stop show and quit to desktop?" prompt with Y (only that prompt) |
| `plugins.list` | none | `{plugins: [{id, name, version, author, description, state, status, running, enabled, disabledReason?, lastExit?, permissions, settings, api, magicq?, problems?, dir, log}]}`; `state`: running, stopped, crashing, failed, disabled, incompatible |
| `plugins.start` / `stop` / `restart` / `enable` / `disable` | `id` (`name` still accepted) | control one plugin (a plugin may stop or restart itself; the reply comes first). `disable` keeps it from starting with MagicQ |
| `plugins.stopAll` | none | stop every plugin (reply comes first) |
| `plugins.refresh` | `id` | re-read one plugin folder after an install/update/removal: stops it, reloads its manifest, starts it if enabled; forgets it if the folder is gone. Other plugins keep running |
| `plugins.reload` | none | stop all plugins, re-read the plugins folder, start the enabled ones (reply comes first) |

Changing a plugin never needs a MagicQ restart: run `tools/install-go-plugins.sh`, then `mqctl reload`.
Only changes to the magicplug core (the injected library) need a restart: `tools/restart-magicq.sh` (quit via `app.quit`, install, relaunch, wait).

### Playback control limits
Only playbacks **1..10** can be controlled (error 13 otherwise). MagicQ makes higher playback numbers available
depending on licence and hardware. magicplug does not call or copy that licence logic, so it stays within the range
MagicQ PC always allows. Reading (`playback.get`, `cue.go`) covers all 202.
