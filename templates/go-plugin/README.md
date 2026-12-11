# myplugin

A plugin for ChamSys MagicQ (macOS) using [magicplug](https://github.com/gapidobri/magicplug).

## Start from this template
1. Set `id`, `name`, `exec` and `permissions` in `manifest.json`, the module path in `go.mod`, and
   `go get github.com/gapidobri/magicplug/go@latest`.
2. Try it: `go build -o myplugin . && mkdir -p ~/Library/Application\ Support/magicplug/plugins/myplugin &&
   cp myplugin manifest.json ~/Library/Application\ Support/magicplug/plugins/myplugin/`, then
   magicplug → Plugins → Reload Plugins in MagicQ. Output: `~/Library/Logs/magicplug/plugins/myplugin.log`.
3. Release: bump `version` in manifest.json, commit, `git tag v<version> && git push --tags`. Users install it in
   the MagicQ Plugin Manager with "Install from GitHub…" and your repository name.

Manifest, permissions and settings: [docs/PLUGINS.md](https://github.com/gapidobri/magicplug/blob/master/docs/PLUGINS.md).
