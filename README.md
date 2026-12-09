# magicplug

Plugin loader for ChamSys MagicQ on macOS. Works at the Qt level: no binary patching.

Target: MagicQ 1.9.9.1, Qt 6.11.1 (bundled as `Contents/Frameworks/libQt6*.6.11.1.dylib`), universal arm64/x86_64.

## How it loads
MagicQ is signed with `allow-dyld-environment-variables` and `disable-library-validation`,
so `DYLD_INSERT_LIBRARIES` works on the original, untouched app. The loader links against
MagicQ's own Qt (`@executable_path/../Frameworks/...`), never a second copy.

## Build / run
```bash
# one-time: Qt SDK matching MagicQ
uvx --from aqtinstall aqt install-qt mac desktop 6.11.1 clang_64 -O ~/Qt -m qt5compat

cmake -S . -B build -G Ninja && cmake --build build
tools/run-magicq.sh          # dev: run MagicQ with build/libmagicplug.dylib
tools/install.sh             # everyday: ~/Applications/MagicQ (magicplug).app launcher
```
- Log: `~/Library/Logs/magicplug/magicplug.log`
- Object-tree dumps: `~/Library/Application Support/magicplug/dumps/`. One is written 10 s after start
  (`MAGICPLUG_DUMP_DELAY` overrides). Press **Ctrl+Alt+Shift+D** for another.
- Uninstall: delete the launcher app and `~/Library/Application Support/magicplug`.

## Exploring
- `docs/objtree-magicq-1.9.9.1-startup.txt`: full object tree + app classes' signals/slots.
- GammaRay: `tools/make-gammaray-probe.sh` once, then `tools/run-magicq-gammaray.sh`
  (GammaRay 3.4.1 built against Qt 6.11.1 in `~/opt/gammaray-qt6.11`).

## What's reachable (from the dump)
- `MQMainWindow : RootWindow : QWidget`: ~100 slots (`file_save`, `edit_undo`, `open_window`,
  `ShowVis`, `setup`, `set_panel_*`, …) and signals (`MPOpened`, `quitRequested`, …).
- `Panel`: holds `SoftButton`s (custom-painted `QPushButton`s), `CommandButton`/`StatusButton`s and one
  `*Boxs : Boxs` widget per MagicQ window (Patch, Output, Programmer, CueStack, Exec, …).
- `Boxs`, `SoftButton` and the dialogs share an invokable `wnd_fn(uint32_t,uint16_t,uint32_t)`.
- Native macOS menu bar: File/Edit/Setup/Window/Layout/View/Tools `QMenu`s with ~166 `QAction`s.

## Plugins
Plugins are separate programs that talk to MagicQ through magicplug's socket API (`docs/PROTOCOL.md`).
- Location: `~/Library/Application Support/magicplug/plugins/<name>/manifest.json` + executable.
  ```json
  { "name": "clearbutton", "version": "0.1.0", "description": "…", "exec": "clearbutton", "args": [], "enabled": true }
  ```
  `exec` must be inside the plugin folder.
- Started when MagicQ starts. Crashes / non-zero exits restart with backoff (1 s → 60 s, gives up after 10 quick failures).
  A clean exit (code 0) stays stopped. All plugins are stopped when MagicQ quits.
- Env: `MAGICPLUG_SOCKET`, `MAGICPLUG_PLUGIN`, `MAGICPLUG_PLUGIN_DIR`. Output: `~/Library/Logs/magicplug/plugins/<name>.log`.
- Menu: magicplug → Plugins (status, start/stop/restart, enable/disable, open log, reload, open folder).
- Go: client package `go/magicplug`, example `go/plugins/clearbutton`. Build + install all: `tools/install-go-plugins.sh`.
