# MagicQ Plugin Manager: install, plugins, settings (spec)

Goal: anyone can install magicplug, add plugins from GitHub, configure and update them, and remove
everything again, without scripts. MagicQ itself is never modified.

## Pieces
| piece | what | where |
|---|---|---|
| **MagicQ Plugin Manager.app** | Go + Wails desktop app: setup, plugins, settings, logs, updates. Works with MagicQ closed. The only piece that uses the network (GitHub). | `/Applications/MagicQ Plugin Manager.app` |
| **core** (`libmagicplug.dylib`) | runs inside MagicQ: socket API, starts/stops plugins, enforces permissions, serves settings. Stays local-only. Shipped inside the Manager bundle and copied out on install. | `~/Library/Application Support/magicplug/` |
| **launcher** | "MagicQ (magicplug).app": starts the stock MagicQ with the core injected. Created by the Manager. | `~/Applications/` |
| **in-MagicQ menu** | magicplug menu: status, quick on/off per plugin, Stop all, Open Manager. | MagicQ menu bar |

Data layout (`~/Library/Application Support/magicplug/`):
```
libmagicplug.dylib
plugins/<id>/            installed version (manifest.json, binary, files)
plugins/<id>.prev/       previous version (rollback)
settings/<id>.json       user settings per plugin (survive updates; optionally kept on remove)
state.json               installs: source repo, release tag, asset SHA-256, enabled, auto-update
crash.json               crash marker (which plugin was starting / last running)
```

## 1. Setup (install / uninstall magicplug)
- First start of the Manager runs a short wizard:
  1. Find MagicQ (`/Applications/MagicQ/MagicQ.app`, or let the user pick it) and read its version.
  2. Check support: the core's bindings are per MagicQ version. Unsupported → explain, offer to install anyway
     (the core switches off what doesn't match).
  3. Install: copy the core, create the launcher, optionally put the launcher in the Dock in place of MagicQ.
- **Uninstall**: remove the core, the launcher and the Dock entry; checkbox "also remove plugins and settings".
- **Repair**: reinstall the core and launcher (e.g. after the user deleted something).
- **Launching**: big "Open MagicQ with plugins" button in the Manager. If MagicQ is running *without*
  plugins, the Manager says so ("MagicQ was opened from the Dock: plugins are off; quit it and open it from here").
- **MagicQ updates**: the Manager compares the MagicQ version with the supported list on every start and shows
  "MagicQ x.y isn't supported yet; plugins are paused" instead of failing quietly.

## 2. Plugins from GitHub
- **Install**: paste `github.com/owner/repo` (or `owner/repo`).
  1. Manager fetches the latest release (GitHub REST API, unauthenticated; optional token for rate limits).
  2. Release asset: `<id>-<version>-darwin-universal.zip` (or `-darwin-arm64`), containing `manifest.json` and the binary.
     The manifest is also read from the repo root to show details before downloading.
  3. Install screen: name, author, description, version, repo link, license, supported MagicQ / API versions,
     **permissions** (§4), whether the repo is new to this Mac. "Install" / "Cancel".
  4. Download, verify SHA-256 (against the release's checksum file if present, recorded either way), unzip to
     `plugins/<id>/`, record in `state.json`, start it if MagicQ is running.
- **Updates**: Manager checks releases on start and on demand; shows "update available" with the release notes.
  - Auto-update per plugin, **off by default**.
  - Never replaces a running plugin mid-show: the update is staged and applied on the next MagicQ start
    (or now, if the user says so and confirms).
  - Re-asks if the update requests more permissions.
  - **Roll back** to `<id>.prev` in one click.
- **Remove**: stop, delete the folder and its state; "keep settings" checkbox.
- **Local install** (developers): "Install from folder…" and dev mode (§6).
- **Plugin repo template**: GitHub Actions workflow that builds a universal macOS binary and attaches the zip +
  `SHA256SUMS` to a release when a `v*` tag is pushed.

## 3. Settings
- Declared in the manifest, drawn by the Manager (and readable while the plugin is stopped):
  ```json
  "settings": [
    {"key": "grid", "type": "number", "label": "Exec page on the pads", "min": 1, "max": 100, "default": 1},
    {"key": "dim", "type": "choice", "label": "Inactive pad brightness", "options": ["10", "25", "50", "65"], "default": "10"},
    {"key": "device", "type": "midi-input", "label": "Controller", "default": "APC mini mk2"}
  ]
  ```
  Types: `toggle`, `number`, `text`, `choice`, `midi-input`, `midi-output`, `audio-input`, `playback` (1..10),
  `exec-grid`, `file`.
- Stored in `settings/<id>.json`. Core API: `settings.get` → `{values}`; event `settings.changed`.
  The core watches the file, so changes from the Manager apply live.
- First user: apcmini (`-grid`, `-dim`, `-device` become settings).

## 4. Permissions
- Manifest `permissions`, shown at install, enforced by the core per method:
  | permission | methods |
  |---|---|
  | `show.read` | `patch.heads`, `playback.get`, `cue.get`, `exec.get`, `programmer.get`, `selection.get`, events |
  | `playback.control` | `playback.*`, `fader.move` |
  | `exec.control` | `exec.press/activate/release` |
  | `programmer` | `selection.*`, `programmer.*` |
  | `cue.edit` | `cue.record/update/set/create/delete`, `stack.add/remove` |
  | `remote.command` | `command` (raw Remote Protocol) |
  | `ui` | `menu.add/remove` |
  | `app` | `app.quit`, `plugins.*`, `ui.screenshot` |
  Declared only (not enforceable by us, but shown): `midi`, `audio`, `network`, `files`.
- A call outside the plugin's permissions → error 13. Plugins without a `permissions` list get `show.read` only.

## 5. Status, safety, logs
- Plugin list: status (running / stopped / crashing / disabled / incompatible), version, update badge, last error.
- Log viewer per plugin (live tail), core log, "Copy diagnostics" (versions, manifests, last 500 log lines).
- **Crash marker**: the core records which plugin call was running; if MagicQ dies, that plugin is disabled on
  the next start and the Manager explains why.
- **Safe start**: hold Shift while opening MagicQ with plugins → core loads, plugins don't start.
- **Stop all plugins**: in the MagicQ menu and the Manager.
- **Show lock** (optional): no installs/updates/settings changes while it's on.

## 6. Developers
- Dev mode: point the Manager at a project folder; it builds (`go build`) and restarts the plugin when files change.
- `mqctl manifest check` validates a manifest.
- Template repo: Go plugin skeleton + release workflow + settings example.

## In-MagicQ menu (magicplug) (done)
```
● 3 of 3 plugins running              status (⚠ … with problems / Safe start: plugins not started)
───
Clear Programmer (Go)                 items plugins add (menu.add)
───
Plugins ▸  APC mini mk2 — running ▸   Restart / Stop / Disable / Settings… / Open Log
           ───  Reload Plugins / Open Plugins Folder
Stop All Plugins
Open Plugin Manager…
───
Developer ▸                           MAGICPLUG_DEBUG=1 only: remote command, windows, screenshot, object dump, logs
About magicplug
```
"Settings…" and "Open Plugin Manager…" run `open -n -b dev.magicplug.manager [--args --settings <id>]`; a running
Manager receives the arguments through Wails' single-instance lock and comes to the front.

## Manager ↔ core
- Files (always): plugin folders, `state.json`, `settings/`, logs.
- Socket (when MagicQ runs): the Manager connects as a privileged client (`hello` with `client: "manager"`)
  for `plugins.list/start/stop/restart/reload` and live status events.

## Building
`tools/build-manager.sh` → `build/MagicQ Plugin Manager.app` (universal, core inside `Contents/Resources`, ad-hoc signed;
`MAGICPLUG_SIGN_ID="Developer ID Application: …"` signs for real). UI work: `cd go/manager && ../../build/wails-cli/bin/wails dev`
serves the UI with live Go bindings at http://localhost:34115. The frontend is plain HTML/CSS/JS in
`go/manager/frontend/dist` (no npm build).

Install details: downloads go to `plugins/.staging-*` (removed on cancel and at Manager start); the preview is
built from the downloaded manifest. "Update now" stops only that plugin, swaps folders (`<id>` → `<id>.prev`) and
calls `plugins.refresh`; "On next MagicQ start" stages `plugins/.update-<id>`, which the core applies before loading
plugins. Rollback swaps `<id>` and `<id>.prev`. `state.json` records repo, tag, version, asset, SHA-256 and
whether it was verified. `MAGICPLUG_GITHUB_API` points the Manager at another API (tests); `GITHUB_TOKEN` raises
GitHub's rate limit.

## Releasing the Manager
`tools/release-manager.sh [version]`: build (universal, core inside), sign with the Developer ID (hardened runtime,
timestamp), DMG, notarise (`notarytool`, keychain profile `magicplug`), staple, Gatekeeper check, `build/SHA256SUMS`.
It prints the `gh release create` command; the release needs the DMG and SHA256SUMS.

Self-update: the Manager checks `gapidobri/magicplug`'s latest release at start (and on "Check for updates"). An
update is installed only if the DMG matches SHA256SUMS and the app inside is signed by team 5HDG977737 and accepted
by Gatekeeper; it then replaces the running app and restarts. The core inside MagicQ is updated from the Overview
("Update core"), since MagicQ only loads it at start.

Go module: `github.com/gapidobri/magicplug/go` (tags `go/vX.Y.Z` version it; untagged, `@latest` takes the default
branch).

## Open questions
- Plugins from GitHub are not notarised; they run because the Manager downloads them without the quarantine flag.
  If Apple tightens that, plugin releases need signing too.

## Milestones
1. **Core** (done): manifest v2 (`id`, `permissions`, `settings`, `magicq`/`api` versions), permission enforcement,
   `settings.get` + `settings.changed`, `state.json`, crash marker, safe start, Stop all, manager client.
2. **Manager skeleton** (Wails, done except the Dock entry): setup wizard (install / repair / uninstall, launcher, Dock), plugin list with
   status, start/stop/enable, log viewer.
3. **GitHub** (done; auto-update not yet): install from repo, checksum, updates (staged), rollback, remove.
4. **Settings UI** (done) from the manifest; apcmini switched to settings.
5. **In-MagicQ menu** (done) rework + "Open Manager".
6. **Packaging** (done: signing/notarisation, DMG, self-update, Go module path, plugin template in `templates/go-plugin`;
   open: template as its own GitHub repo, dev mode, Dock entry).
