package main

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
)

// Needs a real release DMG: MANAGER_DMG=build/MagicQ-Plugin-Manager-x.y.z.dmg (notarised) and
// MANAGER_APP=build/MagicQ Plugin Manager.app (stands in for the installed, older app).
func TestSelfUpdate(t *testing.T) {
	dmgPath, appPath := os.Getenv("MANAGER_DMG"), os.Getenv("MANAGER_APP")
	if dmgPath == "" || appPath == "" {
		t.Skip("set MANAGER_DMG and MANAGER_APP")
	}
	good, err := os.ReadFile(dmgPath)
	if err != nil {
		t.Fatal(err)
	}
	// An ad-hoc signed copy of the app in a DMG: must be refused.
	tmp := t.TempDir()
	stage := filepath.Join(tmp, "stage")
	os.MkdirAll(stage, 0o755)
	if out, err := exec.Command("ditto", appPath, filepath.Join(stage, "MagicQ Plugin Manager.app")).CombinedOutput(); err != nil {
		t.Fatal(string(out))
	}
	exec.Command("codesign", "--force", "--deep", "--sign", "-", filepath.Join(stage, "MagicQ Plugin Manager.app")).Run()
	evilPath := filepath.Join(tmp, "evil.dmg")
	if out, err := exec.Command("hdiutil", "create", "-quiet", "-srcfolder", stage, "-format", "UDZO", evilPath).CombinedOutput(); err != nil {
		t.Fatal(string(out))
	}
	evil, _ := os.ReadFile(evilPath)

	var serve []byte
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		name := "MagicQ-Plugin-Manager-0.9.0.dmg"
		switch r.URL.Path {
		case "/repos/" + managerRepo + "/releases/latest":
			base := "http://" + r.Host
			_ = json.NewEncoder(w).Encode(map[string]any{"tag_name": "v0.9.0", "assets": []map[string]any{
				{"name": name, "browser_download_url": base + "/dmg"}, {"name": "SHA256SUMS", "browser_download_url": base + "/sums"}}})
		case "/dmg":
			w.Write(serve)
		case "/sums":
			s := sha256.Sum256(serve)
			fmt.Fprintf(w, "%s  %s\n", hex.EncodeToString(s[:]), name)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()
	t.Setenv("MAGICPLUG_GITHUB_API", srv.URL)

	target := filepath.Join(t.TempDir(), "MagicQ Plugin Manager.app")
	if out, err := exec.Command("ditto", appPath, target).CombinedOutput(); err != nil {
		t.Fatal(string(out))
	}
	exec.Command("codesign", "--force", "--deep", "--sign", "-", target).Run() // mark the "old" one
	cdhash := func(app string) string {
		out, _ := exec.Command("codesign", "-dvvv", app).CombinedOutput()
		for _, l := range strings.Split(string(out), "\n") {
			if strings.HasPrefix(l, "CDHash=") {
				return l
			}
		}
		return ""
	}
	before := cdhash(target)

	serve = evil
	if err := replaceWithLatest(context.Background(), target, "0.1.0"); err == nil || !strings.Contains(err.Error(), "failed its checks") {
		t.Fatalf("ad-hoc build accepted: %v", err)
	}
	if cdhash(target) != before {
		t.Fatal("app changed after a refused update")
	}
	serve = good
	if err := replaceWithLatest(context.Background(), "/nonexistent/X.app", "0.9.0"); err == nil || !strings.Contains(err.Error(), "up to date") {
		t.Fatalf("same version: %v", err)
	}
	if err := replaceWithLatest(context.Background(), target, "0.1.0"); err != nil {
		t.Fatal(err)
	}
	if after := cdhash(target); after == before || verifyApp(target) != nil {
		t.Fatalf("not replaced with the signed release (%s -> %s)", before, after)
	}
	if left, _ := filepath.Glob(filepath.Join(filepath.Dir(target), ".manager-update-*")); len(left) != 0 {
		t.Fatalf("leftovers %v", left)
	}
	if out, _ := exec.Command("hdiutil", "info").CombinedOutput(); strings.Contains(string(out), ".manager-update-") {
		t.Fatal("disk image still mounted")
	}
}
