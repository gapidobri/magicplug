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
- Folders whose names start with `.` or end in `.prev` are ignored (Manager staging and rollback).
