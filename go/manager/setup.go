package main

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strings"
)

// MagicQ versions the bundled core has bindings for. Others: the core switches off what it
// can't find, so the user may still install.
var supportedMagicQ = []string{"1.9.9.1"}

// version is set at build time (tools/build-manager.sh: -X main.version=<x.y.z>).
var version = "dev"

const launcherName = "MagicQ (magicplug).app"

type paths struct{ home, support, launcher, dylib, plugins, settings, logs string }

func appPaths() paths {
	home, _ := os.UserHomeDir()
	support := filepath.Join(home, "Library", "Application Support", "magicplug")
	return paths{
		home:     home,
		support:  support,
		launcher: filepath.Join(home, "Applications", launcherName),
		dylib:    filepath.Join(support, "libmagicplug.dylib"),
		plugins:  filepath.Join(support, "plugins"),
		settings: filepath.Join(support, "settings"),
		logs:     filepath.Join(home, "Library", "Logs", "magicplug"),
	}
}

// MagicQInfo is the MagicQ installation the Manager works with.
type MagicQInfo struct {
	Found     bool   `json:"found"`
	App       string `json:"app"`
	Version   string `json:"version"`
	Supported bool   `json:"supported"`
}

// SetupStatus is everything the Overview and Setup pages show.
type SetupStatus struct {
	MagicQ          MagicQInfo `json:"magicq"`
	CoreInstalled   bool       `json:"coreInstalled"`
	CoreCurrent     bool       `json:"coreCurrent"`   // installed core = the one inside this Manager
	CoreAvailable   bool       `json:"coreAvailable"` // this Manager carries a core to install
	LauncherOK      bool       `json:"launcherOk"`
	Installed       bool       `json:"installed"` // core + launcher present
	Running         bool       `json:"running"`   // a MagicQ process exists
	Connected       bool       `json:"connected"` // ...and magicplug answers in it
	SafeMode        bool       `json:"safeMode"`
	CoreVersion     string     `json:"coreVersion"`
	SupportedMagicQ []string   `json:"supportedMagicq"`
	Launcher        string     `json:"launcher"`
	SupportDir      string     `json:"supportDir"`
}

var plistVersion = regexp.MustCompile(`<key>CFBundleShortVersionString</key>\s*<string>([^<]+)</string>`)

func readMagicQ(app string) MagicQInfo {
	info := MagicQInfo{App: app}
	b, err := os.ReadFile(filepath.Join(app, "Contents", "Info.plist"))
	if err != nil {
		return info
	}
	if _, err := os.Stat(filepath.Join(app, "Contents", "MacOS", "MagicQ")); err != nil {
		return info
	}
	info.Found = true
	if m := plistVersion.FindSubmatch(b); m != nil {
		info.Version = strings.TrimSpace(string(m[1]))
	}
	for _, v := range supportedMagicQ {
		if strings.HasPrefix(info.Version, v) {
			info.Supported = true
		}
	}
	return info
}

// findMagicQ: the app the user picked (saved), else the usual places.
func findMagicQ(saved string) MagicQInfo {
	home, _ := os.UserHomeDir()
	for _, app := range []string{saved, "/Applications/MagicQ/MagicQ.app", "/Applications/MagicQ.app", filepath.Join(home, "Applications", "MagicQ", "MagicQ.app"), filepath.Join(home, "Applications", "MagicQ.app")} {
		if app == "" {
			continue
		}
		if info := readMagicQ(app); info.Found {
			return info
		}
	}
	return MagicQInfo{}
}

// bundledCore is the core library shipped with the Manager (app Resources), or the developer
// build next to the source tree.
func bundledCore() string {
	exe, err := os.Executable()
	if err != nil {
		return ""
	}
	exe, _ = filepath.EvalSymlinks(exe)
	candidates := []string{
		filepath.Join(filepath.Dir(exe), "..", "Resources", "libmagicplug.dylib"),
		os.Getenv("MAGICPLUG_CORE"),
	}
	// Development: walk up to the repo's build/ folder.
	for dir := filepath.Dir(exe); dir != "/" && dir != "."; dir = filepath.Dir(dir) {
		candidates = append(candidates, filepath.Join(dir, "build", "libmagicplug.dylib"))
	}
	for _, c := range candidates {
		if c == "" {
			continue
		}
		if st, err := os.Stat(c); err == nil && st.Mode().IsRegular() {
			return filepath.Clean(c)
		}
	}
	return ""
}

func fileHash(path string) string {
	f, err := os.Open(path)
	if err != nil {
		return ""
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return ""
	}
	return hex.EncodeToString(h.Sum(nil))
}

// copyAtomic writes dst via a temp file + rename, so a MagicQ that has the old file loaded
// keeps its (unchanged) mapping.
func copyAtomic(src, dst string, mode os.FileMode) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(filepath.Dir(dst), ".tmp-*")
	if err != nil {
		return err
	}
	_, err = io.Copy(tmp, in)
	if cerr := tmp.Close(); err == nil {
		err = cerr
	}
	if err == nil {
		err = os.Chmod(tmp.Name(), mode)
	}
	if err == nil {
		err = os.Rename(tmp.Name(), dst)
	}
	if err != nil {
		os.Remove(tmp.Name())
	}
	return err
}

func adhocSign(path string) error {
	out, err := exec.Command("/usr/bin/codesign", "--force", "--sign", "-", path).CombinedOutput()
	if err != nil {
		return fmt.Errorf("codesign %s: %v: %s", filepath.Base(path), err, strings.TrimSpace(string(out)))
	}
	return nil
}

// installCore copies the bundled core into Application Support.
func installCore(p paths) error {
	src := bundledCore()
	if src == "" {
		return errors.New("this Manager has no magicplug core to install (libmagicplug.dylib missing from the app)")
	}
	if err := copyAtomic(src, p.dylib, 0o644); err != nil {
		return fmt.Errorf("copy core: %w", err)
	}
	// Ad-hoc sign the copy unless it already carries a real signature (release builds).
	if exec.Command("/usr/bin/codesign", "--verify", p.dylib).Run() != nil {
		return adhocSign(p.dylib)
	}
	return nil
}

// writeLauncher creates "MagicQ (magicplug).app": starts the untouched MagicQ with the core
// injected (DYLD_INSERT_LIBRARIES, allowed by MagicQ's own entitlements). Shift held while it
// opens = safe start (handled by the core). Falls back to plain MagicQ if the core is missing.
func writeLauncher(p paths, magicq MagicQInfo) error {
	tmp := p.launcher + ".new"
	os.RemoveAll(tmp)
	if err := os.MkdirAll(filepath.Join(tmp, "Contents", "MacOS"), 0o755); err != nil {
		return err
	}
	_ = os.MkdirAll(filepath.Join(tmp, "Contents", "Resources"), 0o755)
	if icns := filepath.Join(magicq.App, "Contents", "Resources", "MagicQ.icns"); fileExists(icns) {
		_ = copyAtomic(icns, filepath.Join(tmp, "Contents", "Resources", "MagicQ.icns"), 0o644)
	}
	plist := `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleExecutable</key><string>launch</string>
  <key>CFBundleIdentifier</key><string>local.magicplug.launcher</string>
  <key>CFBundleName</key><string>MagicQ (magicplug)</string>
  <key>CFBundleIconFile</key><string>MagicQ.icns</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>LSUIElement</key><true/>
</dict></plist>
`
	script := fmt.Sprintf(`#!/bin/bash
# Start the stock MagicQ with magicplug (written by MagicQ Plugin Manager).
DYLIB=%q
MQ=%q
if [[ -f "$DYLIB" ]]; then export DYLD_INSERT_LIBRARIES="$DYLIB"; fi
exec "$MQ" "$@"
`, p.dylib, filepath.Join(magicq.App, "Contents", "MacOS", "MagicQ"))
	if err := os.WriteFile(filepath.Join(tmp, "Contents", "Info.plist"), []byte(plist), 0o644); err != nil {
		return err
	}
	if err := os.WriteFile(filepath.Join(tmp, "Contents", "MacOS", "launch"), []byte(script), 0o755); err != nil {
		return err
	}
	if err := adhocSign(tmp); err != nil {
		return err
	}
	os.RemoveAll(p.launcher)
	return os.Rename(tmp, p.launcher)
}

// launcherOK: the launcher exists and points at this MagicQ and core.
func launcherOK(p paths, magicq MagicQInfo) bool {
	b, err := os.ReadFile(filepath.Join(p.launcher, "Contents", "MacOS", "launch"))
	return err == nil && magicq.Found && strings.Contains(string(b), filepath.Join(magicq.App, "Contents", "MacOS", "MagicQ")) && strings.Contains(string(b), p.dylib)
}

func fileExists(path string) bool { _, err := os.Stat(path); return err == nil }

func magicqRunning() bool { return exec.Command("/usr/bin/pgrep", "-x", "MagicQ").Run() == nil }
