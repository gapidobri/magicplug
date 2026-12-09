package main

import (
	"context"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"sync"
	"time"
)

// Install records live in <support>/state.json; the plugin folders are the truth for what's there.
type installRecord struct {
	Repo        string    `json:"repo"` // owner/name
	Tag         string    `json:"tag"`
	Version     string    `json:"version"`
	Asset       string    `json:"asset"`
	SHA256      string    `json:"sha256"`
	Verified    bool      `json:"verified"` // matched the release's checksum file
	InstalledAt time.Time `json:"installedAt"`
}

type pluginState struct {
	installRecord
	Prev    *installRecord `json:"prev,omitempty"`    // in plugins/<id>.prev
	Pending *installRecord `json:"pending,omitempty"` // staged in plugins/.update-<id>, applied at next MagicQ start
}

type storeState struct {
	Plugins map[string]*pluginState `json:"plugins"`
}

var stateMu sync.Mutex

func (a *App) statePath() string { return filepath.Join(a.p.support, "state.json") }

// loadState reads state.json and catches up with what the core did meanwhile (staged updates).
func (a *App) loadState() storeState {
	st := storeState{Plugins: map[string]*pluginState{}}
	if b, err := os.ReadFile(a.statePath()); err == nil {
		_ = json.Unmarshal(b, &st)
	}
	if st.Plugins == nil {
		st.Plugins = map[string]*pluginState{}
	}
	for id, ps := range st.Plugins {
		if ps.Pending != nil && !fileExists(filepath.Join(a.p.plugins, ".update-"+id)) {
			cur := ps.installRecord
			ps.installRecord, ps.Prev, ps.Pending = *ps.Pending, &cur, nil // the core applied it
		}
	}
	return st
}

func (a *App) saveState(st storeState) error {
	b, _ := json.MarshalIndent(st, "", "  ")
	_ = os.MkdirAll(a.p.support, 0o755)
	tmp := a.statePath() + ".tmp"
	if err := os.WriteFile(tmp, b, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, a.statePath())
}

// ---- manifest checks (same rules as the core, src/plugins.cpp) ----

var validID = regexp.MustCompile(`^[a-z0-9][a-z0-9._-]{0,63}$`)

type manifest struct {
	ID          string            `json:"id"`
	Name        string            `json:"name"`
	Version     string            `json:"version"`
	Author      string            `json:"author"`
	Description string            `json:"description"`
	Exec        string            `json:"exec"`
	API         int               `json:"api"`
	MagicQ      string            `json:"magicq"`
	Permissions []string          `json:"permissions"`
	Settings    []json.RawMessage `json:"settings"`
}

func readManifest(dir string) (manifest, error) {
	var m manifest
	b, err := os.ReadFile(filepath.Join(dir, "manifest.json"))
	if err != nil {
		return m, errors.New("no manifest.json")
	}
	if err := json.Unmarshal(b, &m); err != nil {
		return m, fmt.Errorf("manifest.json: %w", err)
	}
	if m.ID == "" {
		m.ID = m.Name
	}
	if !validID.MatchString(m.ID) {
		return m, fmt.Errorf("manifest id %q is invalid (a-z 0-9 . _ -)", m.ID)
	}
	if m.Name == "" {
		m.Name = m.ID
	}
	if m.API == 0 {
		m.API = 1
	}
	root, _ := filepath.EvalSymlinks(dir)
	exe, err := filepath.EvalSymlinks(filepath.Join(dir, m.Exec))
	if m.Exec == "" || err != nil || !strings.HasPrefix(exe, root+string(filepath.Separator)) {
		return m, errors.New(`"exec" must be a file inside the plugin`)
	}
	if st, err := os.Stat(exe); err != nil || !st.Mode().IsRegular() || st.Mode().Perm()&0o111 == 0 {
		return m, fmt.Errorf("%s is not an executable file", m.Exec)
	}
	return m, nil
}

// ---- install preview ----

// Preview describes a downloaded, unpacked plugin release waiting for the user's OK.
type Preview struct {
	Token          string   `json:"token"`
	Repo           string   `json:"repo"`
	RepoURL        string   `json:"repoUrl"`
	RepoDesc       string   `json:"repoDescription"`
	License        string   `json:"license"`
	Stars          int      `json:"stars"`
	Archived       bool     `json:"archived"`
	Tag            string   `json:"tag"`
	ReleaseName    string   `json:"releaseName"`
	ReleaseNotes   string   `json:"releaseNotes"`
	ReleaseURL     string   `json:"releaseUrl"`
	Published      string   `json:"published"`
	Asset          string   `json:"asset"`
	Size           int64    `json:"size"`
	SHA256         string   `json:"sha256"`
	Verified       bool     `json:"verified"`
	ID             string   `json:"id"`
	Name           string   `json:"name"`
	Version        string   `json:"version"`
	Author         string   `json:"author"`
	Description    string   `json:"description"`
	MagicQ         string   `json:"magicq"`
	API            int      `json:"api"`
	APIOk          bool     `json:"apiOk"`
	Permissions    []string `json:"permissions"`
	NewPermissions []string `json:"newPermissions"` // not granted to the installed version
	Settings       int      `json:"settings"`
	Installed      string   `json:"installed"`     // installed version, "" if new
	InstalledFrom  string   `json:"installedFrom"` // repo the installed one came from
	Running        bool     `json:"running"`       // MagicQ runs with plugins: update can be now or later
	dir            string
}

const pluginAPI = 1 // plugin API of the bundled core

var (
	previewsMu sync.Mutex
	previews   = map[string]*Preview{}
)

func randomToken() string {
	b := make([]byte, 8)
	_, _ = rand.Read(b)
	return hex.EncodeToString(b)
}

// PreparePlugin downloads the latest release of a GitHub repository, checks and unpacks it, and
// returns what it is for the user to confirm. Nothing is installed yet.
func (a *App) PreparePlugin(repoText string) (*Preview, error) {
	repo, err := parseRepo(repoText)
	if err != nil {
		return nil, err
	}
	ctx, cancel := context.WithTimeout(a.ctx, 3*time.Minute)
	defer cancel()
	rel, info, err := latestRelease(ctx, repo)
	if err != nil {
		return nil, err
	}
	asset, ok := pickAsset(rel.Assets)
	if !ok {
		return nil, fmt.Errorf("release %s of %s has no macOS plugin zip (expected e.g. <id>-<version>-darwin-universal.zip)", rel.TagName, repo)
	}
	data, err := download(ctx, asset.URL, maxDownload)
	if err != nil {
		return nil, err
	}
	sum := sha256.Sum256(data)
	got := hex.EncodeToString(sum[:])
	want, haveSum, err := checksumFor(ctx, rel.Assets, asset.Name)
	if err != nil {
		return nil, fmt.Errorf("checksum file: %w", err)
	}
	if haveSum && want != got {
		return nil, fmt.Errorf("%s does not match its published SHA-256: the download is damaged or was changed", asset.Name)
	}

	if err := os.MkdirAll(a.p.plugins, 0o755); err != nil {
		return nil, err
	}
	dir, err := os.MkdirTemp(a.p.plugins, ".staging-")
	if err != nil {
		return nil, err
	}
	pkg := filepath.Join(dir, "pkg")
	if err := unzipPlugin(data, pkg); err != nil {
		os.RemoveAll(dir)
		return nil, err
	}
	m, err := readManifest(pkg)
	if err != nil {
		os.RemoveAll(dir)
		return nil, err
	}
	pv := &Preview{
		Token: randomToken(), Repo: repo, RepoURL: info.HTMLURL, RepoDesc: info.Description, Stars: info.Stars, Archived: info.Archived,
		Tag: rel.TagName, ReleaseName: rel.Name, ReleaseNotes: rel.Body, ReleaseURL: rel.HTMLURL,
		Asset: asset.Name, Size: int64(len(data)), SHA256: got, Verified: haveSum,
		ID: m.ID, Name: m.Name, Version: m.Version, Author: m.Author, Description: m.Description, MagicQ: m.MagicQ,
		API: m.API, APIOk: m.API <= pluginAPI, Permissions: append([]string{"show.read"}, m.Permissions...), Settings: len(m.Settings),
		Running: a.client() != nil, dir: dir,
	}
	if !rel.PublishedAt.IsZero() {
		pv.Published = rel.PublishedAt.Local().Format("2006-01-02")
	}
	if info.License != nil && info.License.SPDX != "NOASSERTION" {
		pv.License = info.License.SPDX
	}
	if old, err := readManifest(filepath.Join(a.p.plugins, m.ID)); err == nil {
		pv.Installed = old.Version
		for _, perm := range m.Permissions {
			if !slices.Contains(old.Permissions, perm) {
				pv.NewPermissions = append(pv.NewPermissions, perm)
			}
		}
	} else if fileExists(filepath.Join(a.p.plugins, m.ID)) {
		pv.Installed = "?"
	}
	stateMu.Lock()
	if ps := a.loadState().Plugins[m.ID]; ps != nil {
		pv.InstalledFrom = ps.Repo
	}
	stateMu.Unlock()
	previewsMu.Lock()
	previews[pv.Token] = pv
	previewsMu.Unlock()
	return pv, nil
}

// CancelPrepared throws a preview's download away.
func (a *App) CancelPrepared(token string) {
	previewsMu.Lock()
	pv := previews[token]
	delete(previews, token)
	previewsMu.Unlock()
	if pv != nil {
		os.RemoveAll(pv.dir)
	}
}

// InstallPrepared installs a confirmed preview. when: "now" (stop the old version, install, start;
// other plugins keep running) or "later" (staged; MagicQ applies it at its next start). With MagicQ
// closed it is always installed now.
func (a *App) InstallPrepared(token, when string) error {
	previewsMu.Lock()
	pv := previews[token]
	delete(previews, token)
	previewsMu.Unlock()
	if pv == nil {
		return errors.New("this download expired; start again")
	}
	defer os.RemoveAll(pv.dir)
	if !pv.APIOk {
		return fmt.Errorf("%s needs a newer magicplug (plugin API %d)", pv.Name, pv.API)
	}
	rec := installRecord{Repo: pv.Repo, Tag: pv.Tag, Version: pv.Version, Asset: pv.Asset, SHA256: pv.SHA256, Verified: pv.Verified, InstalledAt: time.Now()}
	live := a.client() != nil
	stateMu.Lock()
	defer stateMu.Unlock()
	st := a.loadState()
	ps := st.Plugins[pv.ID]
	cur := filepath.Join(a.p.plugins, pv.ID)

	if live && when == "later" && fileExists(cur) {
		staged := filepath.Join(a.p.plugins, ".update-"+pv.ID)
		os.RemoveAll(staged)
		if err := os.Rename(filepath.Join(pv.dir, "pkg"), staged); err != nil {
			return err
		}
		if ps == nil {
			ps = &pluginState{}
			st.Plugins[pv.ID] = ps
		}
		ps.Pending = &rec
		return a.saveState(st)
	}

	if live {
		_ = a.call("plugins.stop", map[string]any{"id": pv.ID}, nil) // may not exist yet
	}
	hadOld := fileExists(cur)
	if hadOld {
		prev := cur + ".prev"
		os.RemoveAll(prev)
		if err := os.Rename(cur, prev); err != nil {
			return fmt.Errorf("move the old version aside: %w", err)
		}
	}
	if err := os.Rename(filepath.Join(pv.dir, "pkg"), cur); err != nil {
		if hadOld {
			_ = os.Rename(cur+".prev", cur)
		}
		return err
	}
	os.RemoveAll(filepath.Join(a.p.plugins, ".update-"+pv.ID))
	next := &pluginState{installRecord: rec}
	if hadOld && ps != nil {
		old := ps.installRecord
		next.Prev = &old
	} else if hadOld {
		next.Prev = &installRecord{Version: pv.Installed}
	}
	st.Plugins[pv.ID] = next
	if err := a.saveState(st); err != nil {
		return err
	}
	if live {
		return a.refreshPlugin(pv.ID)
	}
	a.emit("plugins")
	return nil
}

// refreshPlugin asks MagicQ to re-read one plugin (older cores: reload all).
func (a *App) refreshPlugin(id string) error {
	err := a.call("plugins.refresh", map[string]any{"id": id}, nil)
	if err != nil && strings.Contains(err.Error(), "unknown method") {
		return a.call("plugins.reload", nil, nil)
	}
	return err
}

// RollbackPlugin swaps the plugin with the version kept from before the last update.
func (a *App) RollbackPlugin(id string) error {
	if !validID.MatchString(id) {
		return errors.New("invalid plugin id")
	}
	cur := filepath.Join(a.p.plugins, id)
	prev := cur + ".prev"
	if !fileExists(prev) {
		return errors.New("there is no previous version to go back to")
	}
	live := a.client() != nil
	if live {
		_ = a.call("plugins.stop", map[string]any{"id": id}, nil)
	}
	tmp := filepath.Join(a.p.plugins, ".swap-"+id) // dot: the core never loads it
	os.RemoveAll(tmp)
	if err := os.Rename(cur, tmp); err != nil {
		return err
	}
	if err := os.Rename(prev, cur); err != nil {
		_ = os.Rename(tmp, cur)
		return err
	}
	if err := os.Rename(tmp, prev); err != nil {
		return err
	}
	stateMu.Lock()
	st := a.loadState()
	if ps := st.Plugins[id]; ps != nil && ps.Prev != nil {
		now := ps.installRecord
		ps.installRecord, ps.Prev = *ps.Prev, &now
		_ = a.saveState(st)
	}
	stateMu.Unlock()
	if live {
		return a.refreshPlugin(id)
	}
	a.emit("plugins")
	return nil
}

// RemovePlugin stops and deletes a plugin (and its previous version and staged update).
func (a *App) RemovePlugin(id string, keepSettings bool) error {
	if !validID.MatchString(id) {
		return errors.New("invalid plugin id")
	}
	live := a.client() != nil
	if live {
		_ = a.call("plugins.stop", map[string]any{"id": id}, nil)
	}
	var errs []error
	for _, d := range []string{id, id + ".prev", ".update-" + id} {
		if err := os.RemoveAll(filepath.Join(a.p.plugins, d)); err != nil {
			errs = append(errs, err)
		}
	}
	if !keepSettings {
		_ = os.Remove(filepath.Join(a.p.settings, id+".json"))
	}
	stateMu.Lock()
	st := a.loadState()
	delete(st.Plugins, id)
	_ = a.saveState(st)
	stateMu.Unlock()
	if live {
		errs = append(errs, a.refreshPlugin(id))
	}
	a.emit("plugins")
	return errors.Join(errs...)
}

// ---- updates ----

// Update is the latest release of an installed plugin (newer than installed when returned by CheckUpdates).
type Update struct {
	ID    string `json:"id"`
	Repo  string `json:"repo"`
	Tag   string `json:"tag"`
	Notes string `json:"notes"`
}

var (
	updatesMu sync.Mutex
	updates   = map[string]Update{}
	checked   time.Time
)

// CheckUpdates asks GitHub for the latest release of every plugin installed from GitHub.
func (a *App) CheckUpdates() ([]Update, error) {
	stateMu.Lock()
	st := a.loadState()
	stateMu.Unlock()
	ctx, cancel := context.WithTimeout(a.ctx, time.Minute)
	defer cancel()
	found := map[string]Update{}
	var errs []error
	for id, ps := range st.Plugins {
		if ps.Repo == "" {
			continue
		}
		var rel ghRelease
		if err := ghGet(ctx, "/repos/"+ps.Repo+"/releases/latest", &rel); err != nil {
			errs = append(errs, fmt.Errorf("%s: %w", id, err))
			continue
		}
		if rel.TagName != "" { // remember the latest release; annotate compares it with what's installed
			found[id] = Update{ID: id, Repo: ps.Repo, Tag: rel.TagName, Notes: rel.Body}
		}
	}
	updatesMu.Lock()
	updates, checked = found, time.Now()
	updatesMu.Unlock()
	a.emit("plugins")
	out := []Update{}
	for id, u := range found {
		ps := st.Plugins[id]
		if u.Tag != ps.Tag && (ps.Pending == nil || ps.Pending.Tag != u.Tag) {
			out = append(out, u)
		}
	}
	return out, errors.Join(errs...)
}

// annotate adds install source, update and rollback info to the plugin list.
func (a *App) annotate(ps []Plugin) []Plugin {
	stateMu.Lock()
	st := a.loadState()
	stateMu.Unlock()
	updatesMu.Lock()
	defer updatesMu.Unlock()
	for i := range ps {
		p := &ps[i]
		if rec := st.Plugins[p.ID]; rec != nil {
			p.Repo, p.Tag, p.Verified = rec.Repo, rec.Tag, rec.Verified
			if rec.Pending != nil {
				p.Pending = rec.Pending.Version
			}
			if rec.Prev != nil {
				p.PrevVersion = rec.Prev.Version
			}
		}
		if p.PrevVersion == "" && fileExists(filepath.Join(a.p.plugins, p.ID+".prev")) {
			if m, err := readManifest(filepath.Join(a.p.plugins, p.ID+".prev")); err == nil {
				p.PrevVersion = m.Version
			}
		}
		p.HasPrev = fileExists(filepath.Join(a.p.plugins, p.ID+".prev"))
		if !p.HasPrev {
			p.PrevVersion = ""
		}
		if u, ok := updates[p.ID]; ok && u.Tag != p.Tag {
			if rec := st.Plugins[p.ID]; rec == nil || rec.Pending == nil || rec.Pending.Tag != u.Tag {
				p.Update = u.Tag
			}
		}
	}
	return ps
}
