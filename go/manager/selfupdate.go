package main

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"github.com/wailsapp/wails/v2/pkg/runtime"
)

// The Manager updates itself from magicplug's own GitHub releases. A release must carry
// MagicQ-Plugin-Manager-<version>.dmg and SHA256SUMS; the app inside must be signed by
// managerTeamID and accepted by Gatekeeper (notarised).
const (
	managerRepo   = "gapidobri/magicplug"
	managerTeamID = "5HDG977737"
)

// ManagerUpdate describes the newest Manager release.
type ManagerUpdate struct {
	Current string `json:"current"`
	Latest  string `json:"latest"`
	Newer   bool   `json:"newer"`
	Notes   string `json:"notes"`
	URL     string `json:"url"`
}

// parseVersion: "v1.2.3" / "1.2" -> [1 2 3]; ok=false for "dev" etc.
func parseVersion(s string) ([3]int, bool) {
	var v [3]int
	parts := strings.Split(strings.TrimPrefix(strings.TrimSpace(s), "v"), ".")
	if len(parts) == 0 || len(parts) > 3 {
		return v, false
	}
	for i, p := range parts {
		if j := strings.IndexAny(p, "-+"); j >= 0 { // 1.2.3-beta: compare the numbers only
			p = p[:j]
		}
		n, err := strconv.Atoi(p)
		if err != nil {
			return v, false
		}
		v[i] = n
	}
	return v, true
}

func newerVersion(latest, current string) bool {
	l, ok1 := parseVersion(latest)
	c, ok2 := parseVersion(current)
	if !ok1 || !ok2 {
		return false
	}
	for i := range l {
		if l[i] != c[i] {
			return l[i] > c[i]
		}
	}
	return false
}

// Version is this Manager's version ("dev" for development builds).
func (a *App) Version() string { return version }

// CheckManagerUpdate asks GitHub for the newest Manager release.
func (a *App) CheckManagerUpdate() (ManagerUpdate, error) {
	u := ManagerUpdate{Current: version}
	ctx, cancel := context.WithTimeout(a.ctx, 30*time.Second)
	defer cancel()
	var rel ghRelease
	if err := ghGet(ctx, "/repos/"+managerRepo+"/releases/latest", &rel); err != nil {
		if errors.Is(err, errNotFound) {
			return u, nil // nothing released yet
		}
		return u, err
	}
	u.Latest, u.Notes, u.URL = strings.TrimPrefix(rel.TagName, "v"), rel.Body, rel.HTMLURL
	u.Newer = newerVersion(rel.TagName, version)
	a.mu.Lock()
	a.managerUpdate = u
	a.mu.Unlock()
	if u.Newer {
		a.emit("manager-update", u)
	}
	return u, nil
}

// currentApp is the .app bundle this Manager runs from.
func currentApp() (string, error) {
	exe, err := os.Executable()
	if err != nil {
		return "", err
	}
	exe, _ = filepath.EvalSymlinks(exe)
	app := filepath.Dir(filepath.Dir(filepath.Dir(exe))) // .app/Contents/MacOS/x
	if !strings.HasSuffix(app, ".app") {
		return "", errors.New("not running from an app bundle (development build)")
	}
	return app, nil
}

// verifyApp checks the signature chain, the team and Gatekeeper's verdict.
func verifyApp(app string) error {
	if out, err := exec.Command("/usr/bin/codesign", "--verify", "--deep", "--strict", app).CombinedOutput(); err != nil {
		return fmt.Errorf("signature invalid: %s", strings.TrimSpace(string(out)))
	}
	out, _ := exec.Command("/usr/bin/codesign", "-dv", app).CombinedOutput()
	if !strings.Contains(string(out), "TeamIdentifier="+managerTeamID) {
		return errors.New("not signed by the magicplug developer")
	}
	if out, err := exec.Command("/usr/sbin/spctl", "--assess", "--type", "execute", app).CombinedOutput(); err != nil {
		return fmt.Errorf("rejected by Gatekeeper: %s", strings.TrimSpace(string(out)))
	}
	return nil
}

// InstallManagerUpdate downloads the newest release, checks it, replaces this app and restarts.
func (a *App) InstallManagerUpdate() error {
	app, err := currentApp()
	if err != nil {
		return err
	}
	ctx, cancel := context.WithTimeout(a.ctx, 5*time.Minute)
	defer cancel()
	if err := replaceWithLatest(ctx, app, version); err != nil {
		return err
	}
	// Relaunch once this process is gone.
	relaunch := exec.Command("/bin/sh", "-c", `while kill -0 "$1" 2>/dev/null; do sleep 0.2; done; open "$2"`, "sh", strconv.Itoa(os.Getpid()), app)
	if err := relaunch.Start(); err != nil {
		return err
	}
	runtime.Quit(a.ctx)
	return nil
}

// replaceWithLatest puts the newest release's app in place of app (version = app's version).
func replaceWithLatest(ctx context.Context, app, version string) error {
	var rel ghRelease
	if err := ghGet(ctx, "/repos/"+managerRepo+"/releases/latest", &rel); err != nil {
		return fmt.Errorf("check for updates: %w", err)
	}
	if !newerVersion(rel.TagName, version) {
		return errors.New("already up to date")
	}
	name := "MagicQ-Plugin-Manager-" + strings.TrimPrefix(rel.TagName, "v") + ".dmg"
	var dmgURL string
	for _, as := range rel.Assets {
		if as.Name == name {
			dmgURL = as.URL
		}
	}
	if dmgURL == "" {
		return fmt.Errorf("release %s has no %s", rel.TagName, name)
	}
	want, ok, err := checksumFor(ctx, rel.Assets, name)
	if err != nil || !ok {
		return fmt.Errorf("release %s has no SHA256SUMS entry for %s; not updating", rel.TagName, name)
	}
	data, err := download(ctx, dmgURL, 300<<20)
	if err != nil {
		return err
	}
	sum := sha256.Sum256(data)
	if hex.EncodeToString(sum[:]) != want {
		return errors.New("the download does not match its SHA-256; not updating")
	}

	work, err := os.MkdirTemp(filepath.Dir(app), ".manager-update-") // same volume: rename works
	if err != nil {
		return fmt.Errorf("cannot write next to %s (%v); download the new version from %s", app, err, rel.HTMLURL)
	}
	defer os.RemoveAll(work)
	dmg := filepath.Join(work, name)
	if err := os.WriteFile(dmg, data, 0o644); err != nil {
		return err
	}
	mnt := filepath.Join(work, "mnt")
	if out, err := exec.Command("/usr/bin/hdiutil", "attach", "-nobrowse", "-readonly", "-noautoopen", "-mountpoint", mnt, dmg).CombinedOutput(); err != nil {
		return fmt.Errorf("open the disk image: %s", strings.TrimSpace(string(out)))
	}
	defer exec.Command("/usr/bin/hdiutil", "detach", "-force", mnt).Run()
	src := filepath.Join(mnt, filepath.Base(app))
	if !fileExists(src) {
		src = filepath.Join(mnt, "MagicQ Plugin Manager.app")
	}
	staged := filepath.Join(work, "new.app")
	if out, err := exec.Command("/usr/bin/ditto", src, staged).CombinedOutput(); err != nil {
		return fmt.Errorf("copy the new version: %s", strings.TrimSpace(string(out)))
	}
	if err := verifyApp(staged); err != nil {
		return fmt.Errorf("the new version failed its checks (%v); not updating", err)
	}
	old := filepath.Join(work, "old.app")
	if err := os.Rename(app, old); err != nil {
		return fmt.Errorf("replace %s: %v", app, err)
	}
	if err := os.Rename(staged, app); err != nil {
		_ = os.Rename(old, app)
		return fmt.Errorf("replace %s: %v", app, err)
	}
	return nil
}
