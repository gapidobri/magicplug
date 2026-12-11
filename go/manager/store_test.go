package main

import (
	"archive/zip"
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

type zipFile struct {
	name, body string
	mode       os.FileMode
}

func makeZip(t *testing.T, files ...zipFile) []byte {
	t.Helper()
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	for _, f := range files {
		h := &zip.FileHeader{Name: f.name, Method: zip.Deflate}
		h.SetMode(f.mode)
		w, err := zw.CreateHeader(h)
		if err != nil {
			t.Fatal(err)
		}
		_, _ = w.Write([]byte(f.body))
	}
	zw.Close()
	return buf.Bytes()
}

func pluginZip(t *testing.T, version string, perms ...string) []byte {
	p, _ := json.Marshal(perms)
	return makeZip(t,
		zipFile{"hello/manifest.json", fmt.Sprintf(`{"id":"hello","name":"Hello","version":%q,"author":"t","exec":"hello","permissions":%s}`, version, p), 0o644},
		zipFile{"hello/hello", "#!/bin/sh\nexit 0\n", 0o755},
	)
}

// fakeGitHub serves one repo "someone/hello" whose latest release can be swapped.
type fakeGitHub struct {
	srv     *httptest.Server
	tag     string
	zip     []byte
	sums    string // SHA256SUMS content; "" = none
	noAsset bool
}

func newFakeGitHub(t *testing.T) *fakeGitHub {
	g := &fakeGitHub{}
	g.srv = httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("User-Agent") != userAgent {
			http.Error(w, "ua", 400)
			return
		}
		switch r.URL.Path {
		case "/repos/someone/hello":
			fmt.Fprintf(w, `{"full_name":"someone/hello","html_url":"https://github.com/someone/hello","description":"d","stargazers_count":3,"license":{"spdx_id":"MIT"}}`)
		case "/repos/someone/hello/releases/latest":
			assets := []map[string]any{}
			if !g.noAsset {
				assets = append(assets, map[string]any{"name": "hello-" + g.tag + "-darwin-universal.zip", "size": len(g.zip), "browser_download_url": g.srv.URL + "/dl/hello.zip"},
					map[string]any{"name": "hello-" + g.tag + "-linux-amd64.zip", "browser_download_url": g.srv.URL + "/dl/nope"})
			}
			if g.sums != "" {
				assets = append(assets, map[string]any{"name": "SHA256SUMS", "browser_download_url": g.srv.URL + "/dl/sums"})
			}
			_ = json.NewEncoder(w).Encode(map[string]any{"tag_name": g.tag, "body": "notes " + g.tag, "html_url": "https://github.com/someone/hello/releases/" + g.tag, "assets": assets})
		case "/dl/hello.zip":
			w.Write(g.zip)
		case "/dl/sums":
			w.Write([]byte(g.sums))
		default:
			http.NotFound(w, r)
		}
	}))
	t.Cleanup(g.srv.Close)
	t.Setenv("MAGICPLUG_GITHUB_API", g.srv.URL)
	return g
}

func (g *fakeGitHub) release(t *testing.T, tag string, zip []byte, withSums bool) {
	g.tag, g.zip, g.sums = tag, zip, ""
	if withSums {
		s := sha256.Sum256(zip)
		g.sums = hex.EncodeToString(s[:]) + "  hello-" + tag + "-darwin-universal.zip\n"
	}
}

func testApp(t *testing.T) *App {
	dir := t.TempDir()
	return &App{ctx: context.Background(), headless: true, p: paths{support: dir, plugins: filepath.Join(dir, "plugins"), settings: filepath.Join(dir, "settings")}}
}

func pluginVersion(t *testing.T, dir string) string {
	m, err := readManifest(dir)
	if err != nil {
		t.Fatalf("%s: %v", dir, err)
	}
	return m.Version
}

func TestParseRepo(t *testing.T) {
	for in, want := range map[string]string{
		"someone/hello": "someone/hello", "https://github.com/someone/hello": "someone/hello",
		"github.com/someone/hello.git": "someone/hello", "https://github.com/someone/hello/releases/tag/v1": "someone/hello",
	} {
		if got, err := parseRepo(in); err != nil || got != want {
			t.Errorf("%s -> %q %v", in, got, err)
		}
	}
	for _, bad := range []string{"hello", "someone/../x", "a/b c"} {
		if _, err := parseRepo(bad); err == nil {
			t.Errorf("%q accepted", bad)
		}
	}
}

func TestUnzipSafety(t *testing.T) {
	for name, z := range map[string][]byte{
		"traversal":  makeZip(t, zipFile{"manifest.json", "{}", 0o644}, zipFile{"../evil", "x", 0o644}),
		"symlink":    makeZip(t, zipFile{"manifest.json", "{}", 0o644}, zipFile{"link", "/etc/passwd", os.ModeSymlink | 0o777}),
		"absolute":   makeZip(t, zipFile{"manifest.json", "{}", 0o644}, zipFile{"/tmp/evil", "x", 0o644}),
		"nomanifest": makeZip(t, zipFile{"a/b/manifest.json", "{}", 0o644}),
	} {
		if err := unzipPlugin(z, filepath.Join(t.TempDir(), "x")); err == nil {
			t.Errorf("%s: accepted", name)
		}
	}
	dest := filepath.Join(t.TempDir(), "x")
	if err := unzipPlugin(pluginZip(t, "1"), dest); err != nil {
		t.Fatal(err)
	}
	if st, err := os.Stat(filepath.Join(dest, "hello")); err != nil || st.Mode().Perm()&0o100 == 0 {
		t.Fatalf("exec bit lost: %v", err)
	}
}

func TestPickAsset(t *testing.T) {
	a, ok := pickAsset([]ghAsset{{Name: "x-linux.zip"}, {Name: "x-darwin-arm64.zip"}, {Name: "x-darwin-universal.zip"}, {Name: "SHA256SUMS"}})
	if !ok || a.Name != "x-darwin-universal.zip" {
		t.Fatalf("%v %v", a, ok)
	}
	if _, ok := pickAsset([]ghAsset{{Name: "x-windows.zip"}, {Name: "src.tar.gz"}}); ok {
		t.Fatal("picked a non-mac asset")
	}
}

func TestInstallUpdateRollbackRemove(t *testing.T) {
	g := newFakeGitHub(t)
	a := testApp(t)
	cur := filepath.Join(a.p.plugins, "hello")

	g.release(t, "v1.0.0", pluginZip(t, "1.0.0", "playback.control"), true)
	pv, err := a.PreparePlugin("https://github.com/someone/hello")
	if err != nil {
		t.Fatal(err)
	}
	if pv.ID != "hello" || pv.Version != "1.0.0" || !pv.Verified || pv.License != "MIT" || pv.Installed != "" || len(pv.Permissions) != 2 {
		t.Fatalf("preview %+v", pv)
	}
	if fileExists(cur) {
		t.Fatal("installed before confirmation")
	}
	if err := a.InstallPrepared(pv.Token, "now"); err != nil {
		t.Fatal(err)
	}
	if pluginVersion(t, cur) != "1.0.0" {
		t.Fatal("v1 not installed")
	}
	if err := a.InstallPrepared(pv.Token, "now"); err == nil {
		t.Fatal("token reused")
	}

	// v2 asks for more permissions.
	g.release(t, "v2.0.0", pluginZip(t, "2.0.0", "playback.control", "cue.edit"), false)
	if ups, err := a.CheckUpdates(); err != nil || len(ups) != 1 || ups[0].Tag != "v2.0.0" {
		t.Fatalf("updates %v %v", ups, err)
	}
	ps, _ := a.Plugins()
	if len(ps) != 1 || ps[0].Update != "v2.0.0" || ps[0].Repo != "someone/hello" {
		t.Fatalf("list %+v", ps)
	}
	pv, err = a.PreparePlugin("someone/hello")
	if err != nil {
		t.Fatal(err)
	}
	if pv.Installed != "1.0.0" || pv.Verified || len(pv.NewPermissions) != 1 || pv.NewPermissions[0] != "cue.edit" || pv.InstalledFrom != "someone/hello" {
		t.Fatalf("update preview %+v", pv)
	}
	if err := a.InstallPrepared(pv.Token, "now"); err != nil {
		t.Fatal(err)
	}
	if pluginVersion(t, cur) != "2.0.0" || pluginVersion(t, cur+".prev") != "1.0.0" {
		t.Fatal("update / prev wrong")
	}
	ps, _ = a.Plugins() // cached check still says v2.0.0: must not show for the installed v2.0.0
	if ps[0].Update != "" || !ps[0].HasPrev || ps[0].PrevVersion != "1.0.0" || ps[0].Tag != "v2.0.0" {
		t.Fatalf("after update %+v", ps[0])
	}

	if err := a.RollbackPlugin("hello"); err != nil {
		t.Fatal(err)
	}
	if pluginVersion(t, cur) != "1.0.0" || pluginVersion(t, cur+".prev") != "2.0.0" {
		t.Fatal("rollback wrong")
	}
	ps, _ = a.Plugins()
	if ps[0].Tag != "v1.0.0" || ps[0].PrevVersion != "2.0.0" || ps[0].Update != "v2.0.0" {
		t.Fatalf("after rollback %+v", ps[0])
	}

	_ = os.MkdirAll(a.p.settings, 0o755)
	_ = os.WriteFile(filepath.Join(a.p.settings, "hello.json"), []byte(`{}`), 0o644)
	if err := a.RemovePlugin("hello", true); err != nil {
		t.Fatal(err)
	}
	if fileExists(cur) || fileExists(cur+".prev") || !fileExists(filepath.Join(a.p.settings, "hello.json")) {
		t.Fatal("remove wrong")
	}
	if ps, _ := a.Plugins(); len(ps) != 0 {
		t.Fatalf("still listed %+v", ps)
	}
	if ds, _ := filepath.Glob(filepath.Join(a.p.plugins, ".*")); len(ds) != 0 {
		t.Fatalf("leftovers %v", ds)
	}
}

func TestPrepareRejects(t *testing.T) {
	g := newFakeGitHub(t)
	a := testApp(t)
	g.release(t, "v1", pluginZip(t, "1"), true)
	g.sums = strings.Repeat("0", 64) + "  hello-v1-darwin-universal.zip\n"
	if _, err := a.PreparePlugin("someone/hello"); err == nil || !strings.Contains(err.Error(), "SHA-256") {
		t.Fatalf("bad checksum: %v", err)
	}
	g.release(t, "v1", pluginZip(t, "1"), false)
	g.noAsset = true
	if _, err := a.PreparePlugin("someone/hello"); err == nil || !strings.Contains(err.Error(), "no macOS plugin zip") {
		t.Fatalf("no asset: %v", err)
	}
	g.noAsset = false
	g.zip = makeZip(t, zipFile{"manifest.json", `{"id":"Bad Id","exec":"x"}`, 0o644})
	if _, err := a.PreparePlugin("someone/hello"); err == nil || !strings.Contains(err.Error(), "invalid") {
		t.Fatalf("bad id: %v", err)
	}
	if _, err := a.PreparePlugin("someone/missing"); err == nil || !strings.Contains(err.Error(), "not found") {
		t.Fatalf("missing repo: %v", err)
	}
	if ds, _ := filepath.Glob(filepath.Join(a.p.plugins, ".staging-*")); len(ds) != 0 {
		t.Fatalf("staging left behind: %v", ds)
	}
}

func TestSettingsOffline(t *testing.T) {
	a := testApp(t)
	dir := filepath.Join(a.p.plugins, "hello")
	_ = os.MkdirAll(dir, 0o755)
	_ = os.WriteFile(filepath.Join(dir, "hello"), []byte("#!/bin/sh\n"), 0o755)
	_ = os.WriteFile(filepath.Join(dir, "manifest.json"), []byte(`{"id":"hello","exec":"hello","settings":[
		{"key":"grid","type":"exec-grid","default":1},
		{"key":"dim","type":"choice","options":[{"value":10,"label":"10 %"},{"value":50,"label":"50 %"}],"default":10},
		{"key":"on","type":"toggle","default":true},
		{"key":"name","type":"text","default":"x"}]}`), 0o644)
	v, err := a.PluginSettings("hello")
	if err != nil || v.Live || v.Values["grid"] != 1.0 || v.Values["dim"] != 10.0 || v.Values["on"] != true {
		t.Fatalf("defaults %+v %v", v, err)
	}
	for _, bad := range []map[string]any{{"grid": 101.0}, {"grid": 1.5}, {"dim": 25.0}, {"on": "yes"}, {"name": 3.0}, {"nope": 1.0}} {
		if _, err := a.SetPluginSettings("hello", bad); err == nil {
			t.Errorf("accepted %v", bad)
		}
	}
	v, err = a.SetPluginSettings("hello", map[string]any{"grid": 2.0, "dim": 50.0, "on": false})
	if err != nil || v.Values["grid"] != 2.0 || v.Values["dim"] != 50.0 || v.Values["on"] != false || v.Values["name"] != "x" {
		t.Fatalf("set %+v %v", v, err)
	}
	v, _ = a.SetPluginSettings("hello", map[string]any{"grid": nil})
	if v.Values["grid"] != 1.0 {
		t.Fatalf("reset %+v", v.Values)
	}
	// A stored value the schema no longer allows falls back to the default.
	_ = os.WriteFile(a.settingsFile("hello"), []byte(`{"dim": 99}`), 0o644)
	if v, _ := a.PluginSettings("hello"); v.Values["dim"] != 10.0 {
		t.Fatalf("invalid stored value used: %v", v.Values)
	}
}

func TestVersionCompare(t *testing.T) {
	for _, c := range []struct {
		latest, current string
		newer           bool
	}{
		{"v0.2.0", "0.1.0", true}, {"v0.1.0", "0.1.0", false}, {"v0.1.10", "0.1.9", true}, {"v1.0", "0.9.9", true},
		{"v0.1.0", "0.2.0", false}, {"v0.2.0-beta", "0.1.0", true}, {"v0.2.0", "dev", false}, {"latest", "0.1.0", false},
	} {
		if got := newerVersion(c.latest, c.current); got != c.newer {
			t.Errorf("%s vs %s: %v", c.latest, c.current, got)
		}
	}
}
