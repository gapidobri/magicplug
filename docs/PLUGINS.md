# Writing a plugin: manifest and lifecycle

A plugin is a folder in `~/Library/Application Support/magicplug/plugins/<id>/` with a `manifest.json` and an
executable. MagicQ (with magicplug) starts it, gives it the socket (`docs/PROTOCOL.md`) and stops it on quit.

## manifest.json
```json
{
  "id": "apcmini",
  "name": "APC mini mk2",
  "version": "0.2.0",
  "author": "you",
  "description": "One line shown in the plugin list",
  "exec": "apcmini",
  "args": [],
  "api": 1,
  "magicq": "1.9.9.1",
  "permissions": ["playback.control", "exec.control", "midi"],
  "settings": [
    {"key": "grid", "type": "exec-grid", "label": "Exec page on the pads", "default": 1},
    {"key": "dim", "type": "choice", "label": "Inactive pad brightness",
     "options": [{"value": 10, "label": "10 %"}, {"value": 50, "label": "50 %"}], "default": 10}
  ]
}
```
| field | |
|---|---|
| `id` | 1-64 chars `a-z 0-9 . _ -`, unique; should equal the folder name. Defaults to `name`, then the folder name (old manifests) |
| `name`, `version`, `author`, `description` | shown to the user |
| `exec`, `args` | the program, inside the plugin folder (no `..`, no PATH lookup) |
| `api` | plugin API version needed (default 1); a plugin needing a newer API is shown as incompatible and not started |
| `magicq` | MagicQ versions it was tested with (informational) |
| `permissions` | see PROTOCOL.md → Permissions. Reading is always allowed; without this list a plugin can only read |
| `settings` | settings schema, below |
| `enabled` | `false` = never started |

## Settings
Each entry: `key`, `type`, `label`, optional `help`, `default`, and per type:

| type | value | extra |
|---|---|---|
| `toggle` | true/false | |
| `number` | number | `min`, `max` |
| `text`, `file` | string | |
| `choice` | one of `options` | `options`: values, or `{value, label}` |
| `midi-input`, `midi-output`, `audio-input` | port / device name (string) | the Manager offers the connected devices |
| `playback` | 1..10 | |
| `exec-grid` | 1..100 | |

The Manager draws a settings dialog from this list (Plugins → Settings…): pickers list the connected MIDI ports
and audio inputs, playbacks 1-10 with their cue counts and the exec pages that exist (MagicQ running); "Other…"
allows any value. With MagicQ running a save reaches the plugin at once (`settings.changed`); otherwise it is
written to the file for the next start.

Values live in `~/Library/Application Support/magicplug/settings/<id>.json`, so they survive updates. Read them with
`settings.get` (Go: `c.Settings(&cfg)`), react to `settings.changed` (Go: `c.OnSettingsChanged`), so changes apply
without a restart. Invalid or missing stored values fall back to the default.

## Lifecycle
- Started with MagicQ when enabled. Environment: `MAGICPLUG_SOCKET`, `MAGICPLUG_PLUGIN` (id), `MAGICPLUG_PLUGIN_DIR`.
  Output goes to `~/Library/Logs/magicplug/plugins/<id>.log`.
- Crash or non-zero exit: restarted with backoff (1 s → 60 s), given up after 10 quick failures. Exit code 0 = done.
- Stopped with SIGTERM (2 s, then SIGKILL) on quit, Stop, Stop All Plugins, Disable.
- A `.disabled` file in the folder keeps it from starting; its text is the reason shown.
- **Crash protection**: if MagicQ dies while handling a request from a plugin, that plugin is disabled on the next
  start, with the method named in the reason.
- **Safe start**: hold Shift while MagicQ opens (until its window appears), or set `MAGICPLUG_SAFE=1`: no plugin
  starts; "Reload Plugins" starts them.
- Folders whose names start with `.` or end in `.prev` are ignored (Manager staging and rollback). At start, a
  staged update `plugins/.update-<id>` replaces `plugins/<id>`, which is kept as `plugins/<id>.prev`.

## Publishing on GitHub
The Manager installs plugins from a repository's **latest release**:
- Release asset `<id>-<version>-darwin-universal.zip` (or `-darwin-arm64.zip`), holding `manifest.json` and the
  executable, at the top or in one folder (`<id>/manifest.json`). Links and `..` paths are refused.
- Optional `SHA256SUMS` asset (`<sha256>  <file name>` lines): the Manager checks the zip against it and shows
  "matches the release's SHA256SUMS"; a mismatch stops the install.
- Users see name, author, version, repository, license, release notes and the permissions before installing; an
  update that asks for more permissions is marked.

`tools/package-plugin.sh <plugin dir> [out]` builds a Go plugin as a universal binary and writes the zip and
`SHA256SUMS`. A GitHub Actions workflow for a plugin repository (`.github/workflows/release.yml`), run when a `v*`
tag is pushed:
```yaml
name: release
on: { push: { tags: ["v*"] } }
permissions: { contents: write }
jobs:
  build:
    runs-on: macos-latest
    steps:
      - uses: actions/checkout@v4
      - uses: actions/setup-go@v5
        with: { go-version: stable }
      - name: package
        run: |
          ID=$(jq -r '.id' manifest.json); VER=$(jq -r '.version' manifest.json); EXE=$(jq -r '.exec' manifest.json)
          mkdir -p pkg/$ID dist
          GOARCH=arm64 CGO_ENABLED=1 go build -trimpath -o arm64 .
          GOARCH=amd64 CGO_ENABLED=1 go build -trimpath -o amd64 .
          lipo -create -output pkg/$ID/$EXE arm64 amd64
          cp manifest.json pkg/$ID/
          (cd pkg && zip -qr ../dist/$ID-$VER-darwin-universal.zip $ID)
          (cd dist && shasum -a 256 *.zip > SHA256SUMS)
      - run: gh release create "$GITHUB_REF_NAME" dist/* --generate-notes
        env: { GH_TOKEN: "${{ github.token }}" }
```
Keep `version` in manifest.json in step with the tag.
