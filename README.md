# magicplug

*Unofficial: not made by or affiliated with ChamSys. MagicQ is a trademark of ChamSys Ltd.*

Plugin loader for ChamSys MagicQ on macOS. Works at the Qt level: no binary patching.

## Install (users)
1. Download `MagicQ-Plugin-Manager-<version>.dmg` from [Releases](https://github.com/gapidobri/magicplug/releases)
   and drag the app to Applications.
2. Open it and press **Install** on the Setup page. MagicQ itself is not modified.
3. Open MagicQ from the Manager (or with "MagicQ (magicplug)" in Applications). Add plugins with
   **Install from GitHub…**. Hold Shift while MagicQ opens to start without plugins.

## Writing plugins
Start from [`templates/go-plugin`](templates/go-plugin): a working plugin with settings, a menu item, an event and
a release workflow. Client: `go get github.com/gapidobri/magicplug/go@latest`, package
`github.com/gapidobri/magicplug/go/magicplug`. Manifest and permissions: [docs/PLUGINS.md](docs/PLUGINS.md); API:
[docs/PROTOCOL.md](docs/PROTOCOL.md). Plugins in other languages just speak JSON lines over the socket.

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
tools/build-manager.sh       # build/MagicQ Plugin Manager.app: setup, plugins, logs (docs/MANAGER.md)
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
Manifest, settings, permissions and lifecycle: `docs/PLUGINS.md`. The planned Manager app: `docs/MANAGER.md`.
- Location: `~/Library/Application Support/magicplug/plugins/<id>/manifest.json` + executable.
- Menu: magicplug → status line, items plugins add, Plugins ▸ (per plugin: start/stop/restart, enable/disable,
  Settings…, open log; reload, open folder), Stop All Plugins, Open Plugin Manager…, About. Developer tools
  (remote command, screenshot, object dump, open windows) only with `MAGICPLUG_DEBUG=1`.
- Hold Shift while MagicQ opens to start without plugins.
- Go: client package `go/magicplug` (`github.com/gapidobri/magicplug/go/magicplug`), examples in `go/plugins/`. Build + install all: `tools/install-go-plugins.sh`.
- `mqctl plugins`, `mqctl settings <id> [key=value]`, `mqctl plugin enable|disable|restart <id>`, `mqctl stopall`.
