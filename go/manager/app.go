package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"

	"github.com/wailsapp/wails/v2/pkg/options"
	"github.com/wailsapp/wails/v2/pkg/runtime"

	"github.com/gapidobri/magicplug/go/magicplug"
)

const callTimeout = 3 * time.Second

// App is bound to the frontend (window.go.main.App.*).
type App struct {
	ctx context.Context
	p   paths

	mu            sync.Mutex
	conn          *magicplug.Client // live connection to magicplug inside MagicQ, nil when not running
	safe          bool
	cfg           managerConfig
	status        string // last status fingerprint, to emit "status" only on change
	stop          chan struct{}
	headless      bool          // tests: no window, no Wails runtime
	launch        LaunchRequest // from the command line, until the UI takes it
	managerUpdate ManagerUpdate
}

func (a *App) emit(name string, data ...any) {
	if !a.headless {
		runtime.EventsEmit(a.ctx, name, data...)
	}
}

type managerConfig struct {
	MagicQApp string `json:"magicqApp"`
}

func NewApp() *App {
	return &App{p: appPaths(), stop: make(chan struct{}), launch: parseLaunchArgs(os.Args[1:])}
}

// LaunchRequest is what MagicQ's magicplug menu asked the Manager to show.
type LaunchRequest struct {
	Settings string `json:"settings"` // plugin id: open its settings
}

func parseLaunchArgs(args []string) LaunchRequest {
	var r LaunchRequest
	for i := 0; i+1 < len(args); i++ {
		if args[i] == "--settings" && validID.MatchString(args[i+1]) {
			r.Settings = args[i+1]
		}
	}
	return r
}

// TakeLaunchRequest returns (once) what the Manager was opened for.
func (a *App) TakeLaunchRequest() LaunchRequest {
	a.mu.Lock()
	defer a.mu.Unlock()
	r := a.launch
	a.launch = LaunchRequest{}
	return r
}

// secondInstance: the Manager was opened again (e.g. from MagicQ's menu) while running.
func (a *App) secondInstance(d options.SecondInstanceData) {
	runtime.WindowUnminimise(a.ctx)
	runtime.WindowShow(a.ctx)
	a.emit("open", parseLaunchArgs(d.Args))
}

func (a *App) configPath() string { return filepath.Join(a.p.support, "manager.json") }

func (a *App) startup(ctx context.Context) {
	a.ctx = ctx
	if b, err := os.ReadFile(a.configPath()); err == nil {
		_ = json.Unmarshal(b, &a.cfg)
	}
	go a.watch()
	a.startBackground()
}

func (a *App) startBackground() {
	go func() { // check plugin and Manager updates once at start
		time.Sleep(3 * time.Second)
		_, _ = a.CheckUpdates()
		if version != "dev" {
			_, _ = a.CheckManagerUpdate()
		}
	}()
	// Leftover downloads from a previous run.
	if ds, _ := filepath.Glob(filepath.Join(a.p.plugins, ".staging-*")); len(ds) > 0 {
		for _, d := range ds {
			os.RemoveAll(d)
		}
	}
}

// OpenURL opens a GitHub page in the browser (only github.com links).
func (a *App) OpenURL(url string) error {
	if !strings.HasPrefix(url, "https://github.com/") {
		return errors.New("only GitHub links are opened")
	}
	runtime.BrowserOpenURL(a.ctx, url)
	return nil
}

func (a *App) shutdown(context.Context) {
	close(a.stop)
	a.mu.Lock()
	if a.conn != nil {
		a.conn.Close()
	}
	a.mu.Unlock()
}

func (a *App) saveConfig() {
	b, _ := json.MarshalIndent(a.cfg, "", "  ")
	_ = os.MkdirAll(a.p.support, 0o755)
	_ = os.WriteFile(a.configPath(), b, 0o644)
}

// watch keeps a connection to MagicQ while it runs and tells the UI when things change.
func (a *App) watch() {
	tick := time.NewTicker(2 * time.Second)
	defer tick.Stop()
	for {
		a.mu.Lock()
		connected := a.conn != nil
		a.mu.Unlock()
		if !connected && magicqRunning() {
			a.connect()
		}
		st := a.Status()
		fp := fmt.Sprintf("%v%v%v%v%v%v", st.Running, st.Connected, st.Installed, st.CoreCurrent, st.MagicQ.Version, st.SafeMode)
		if fp != a.status {
			a.status = fp
			a.emit("status", st)
			a.emit("plugins")
		}
		select {
		case <-a.stop:
			return
		case <-tick.C:
		}
	}
}

func (a *App) connect() {
	type res struct {
		c   *magicplug.Client
		err error
	}
	ch := make(chan res, 1)
	go func() { c, err := magicplug.Dial("magicplug-manager"); ch <- res{c, err} }()
	var r res
	select {
	case r = <-ch:
	case <-time.After(callTimeout):
		return
	}
	if r.err != nil {
		return
	}
	_ = r.c.On("plugins.changed", func(json.RawMessage) { a.emit("plugins") })
	a.mu.Lock()
	a.conn, a.safe = r.c, r.c.Hello.SafeMode
	a.mu.Unlock()
	go func() {
		_ = r.c.Wait()
		a.mu.Lock()
		if a.conn == r.c {
			a.conn = nil
		}
		a.mu.Unlock()
	}()
}

func (a *App) client() *magicplug.Client {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.conn
}

// call is Client.Call with a timeout (MagicQ may be busy or hung).
func (a *App) call(method string, params, result any) error {
	c := a.client()
	if c == nil {
		return errors.New("MagicQ with magicplug is not running")
	}
	done := make(chan error, 1)
	go func() { done <- c.Call(method, params, result) }()
	select {
	case err := <-done:
		return err
	case <-time.After(callTimeout):
		return errors.New("MagicQ did not answer in time")
	}
}

// ---- setup ----------------------------------------------------------------------------------

// Status reports MagicQ, the core, the launcher and whether MagicQ runs with plugins.
func (a *App) Status() SetupStatus {
	mq := findMagicQ(a.cfg.MagicQApp)
	core := bundledCore()
	st := SetupStatus{
		MagicQ:          mq,
		CoreInstalled:   fileExists(a.p.dylib),
		CoreAvailable:   core != "",
		LauncherOK:      launcherOK(a.p, mq),
		Running:         magicqRunning(),
		SupportedMagicQ: supportedMagicQ,
		Launcher:        a.p.launcher,
		SupportDir:      a.p.support,
	}
	st.CoreCurrent = st.CoreInstalled && core != "" && fileHash(core) == fileHash(a.p.dylib)
	st.Installed = st.CoreInstalled && st.LauncherOK
	if c := a.client(); c != nil {
		st.Connected = true
		st.CoreVersion = c.Hello.Magicplug
		a.mu.Lock()
		st.SafeMode = a.safe
		a.mu.Unlock()
	}
	return st
}

// ChooseMagicQ lets the user pick MagicQ.app when it isn't in /Applications.
func (a *App) ChooseMagicQ() (SetupStatus, error) {
	path, err := runtime.OpenFileDialog(a.ctx, runtime.OpenDialogOptions{
		Title:                      "Choose MagicQ.app",
		DefaultDirectory:           "/Applications",
		Filters:                    []runtime.FileFilter{{DisplayName: "Applications", Pattern: "*.app"}},
		TreatPackagesAsDirectories: false,
	})
	if err != nil || path == "" {
		return a.Status(), err
	}
	if !readMagicQ(path).Found {
		return a.Status(), fmt.Errorf("%s is not MagicQ", filepath.Base(path))
	}
	a.cfg.MagicQApp = path
	a.saveConfig()
	return a.Status(), nil
}

// Install puts the core and the launcher in place (also used to repair or update the core).
// MagicQ itself is not touched. A running MagicQ keeps the core it loaded until it restarts.
func (a *App) Install() (SetupStatus, error) {
	mq := findMagicQ(a.cfg.MagicQApp)
	if !mq.Found {
		return a.Status(), errors.New("MagicQ was not found; choose MagicQ.app first")
	}
	for _, d := range []string{a.p.plugins, a.p.settings} {
		if err := os.MkdirAll(d, 0o755); err != nil {
			return a.Status(), err
		}
	}
	if err := installCore(a.p); err != nil {
		return a.Status(), err
	}
	if err := writeLauncher(a.p, mq); err != nil {
		return a.Status(), fmt.Errorf("create launcher: %w", err)
	}
	a.emit("status", a.Status())
	return a.Status(), nil
}

// Uninstall removes the launcher and the core; with removeData also plugins, settings and logs.
func (a *App) Uninstall(removeData bool) (SetupStatus, error) {
	var errs []error
	if err := os.RemoveAll(a.p.launcher); err != nil {
		errs = append(errs, err)
	}
	if err := os.Remove(a.p.dylib); err != nil && !os.IsNotExist(err) {
		errs = append(errs, err)
	}
	if removeData {
		for _, d := range []string{a.p.support, a.p.logs} {
			if err := os.RemoveAll(d); err != nil {
				errs = append(errs, err)
			}
		}
	}
	return a.Status(), errors.Join(errs...)
}

// OpenMagicQ starts MagicQ through the launcher (with plugins).
func (a *App) OpenMagicQ() error {
	if magicqRunning() {
		if a.client() != nil {
			return errors.New("MagicQ is already running with plugins")
		}
		return errors.New("MagicQ is already running without plugins: quit it first, then open it from here")
	}
	if !fileExists(a.p.launcher) {
		return errors.New("magicplug is not installed yet")
	}
	return exec.Command("/usr/bin/open", a.p.launcher).Run()
}

// ---- plugins --------------------------------------------------------------------------------

// Plugin is one row of the plugin list.
type Plugin struct {
	ID             string            `json:"id"`
	Name           string            `json:"name"`
	Version        string            `json:"version"`
	Author         string            `json:"author"`
	Description    string            `json:"description"`
	State          string            `json:"state"` // running, stopped, crashing, failed, disabled, incompatible, closed (MagicQ not running)
	Status         string            `json:"status"`
	Enabled        bool              `json:"enabled"`
	DisabledReason string            `json:"disabledReason"`
	Permissions    []string          `json:"permissions"`
	Settings       []json.RawMessage `json:"settings"`
	Problems       []string          `json:"problems"`
	Dir            string            `json:"dir"`
	Live           bool              `json:"live"` // from the running MagicQ
	Repo           string            `json:"repo"` // GitHub owner/name it was installed from
	Tag            string            `json:"tag"`
	Verified       bool              `json:"verified"`
	Update         string            `json:"update"`  // newer release tag, if any
	Pending        string            `json:"pending"` // version staged for the next MagicQ start
	HasPrev        bool              `json:"hasPrev"`
	PrevVersion    string            `json:"prevVersion"`
}

// Plugins lists installed plugins (live from MagicQ, or from disk when it isn't running) with
// their install source, update and rollback info.
func (a *App) Plugins() ([]Plugin, error) {
	ps, err := a.plugins()
	if err != nil {
		return nil, err
	}
	return a.annotate(ps), nil
}

func (a *App) plugins() ([]Plugin, error) {
	if a.client() != nil {
		var r struct{ Plugins []magicplug.PluginInfo }
		if err := a.call("plugins.list", nil, &r); err == nil {
			out := make([]Plugin, 0, len(r.Plugins))
			for _, p := range r.Plugins {
				out = append(out, Plugin{ID: p.ID, Name: p.Name, Version: p.Version, Author: p.Author, Description: p.Description,
					State: p.State, Status: p.Status, Enabled: p.Enabled, DisabledReason: p.DisabledReason, Permissions: p.Permissions,
					Settings: p.Settings, Problems: p.Problems, Dir: p.Dir, Live: true})
			}
			return out, nil
		}
	}
	return a.pluginsOnDisk()
}

func (a *App) pluginsOnDisk() ([]Plugin, error) {
	entries, err := os.ReadDir(a.p.plugins)
	if os.IsNotExist(err) {
		return []Plugin{}, nil
	}
	if err != nil {
		return nil, err
	}
	out := []Plugin{}
	for _, e := range entries {
		name := e.Name()
		if !e.IsDir() || strings.HasPrefix(name, ".") || strings.HasSuffix(name, ".prev") || strings.HasSuffix(name, ".swap") {
			continue
		}
		dir := filepath.Join(a.p.plugins, name)
		var m struct {
			ID, Name, Version, Author, Description string
			Permissions                            []string
			Settings                               []json.RawMessage
			Enabled                                *bool
		}
		b, err := os.ReadFile(filepath.Join(dir, "manifest.json"))
		if err != nil || json.Unmarshal(b, &m) != nil {
			out = append(out, Plugin{ID: name, Name: name, State: "incompatible", Status: "manifest.json missing or invalid", Dir: dir})
			continue
		}
		if m.ID == "" {
			m.ID = name
			if m.Name != "" {
				m.ID = m.Name
			}
		}
		if m.Name == "" {
			m.Name = m.ID
		}
		p := Plugin{ID: m.ID, Name: m.Name, Version: m.Version, Author: m.Author, Description: m.Description,
			Permissions: append([]string{"show.read"}, m.Permissions...), Settings: m.Settings, Dir: dir,
			Enabled: m.Enabled == nil || *m.Enabled, State: "closed", Status: "starts with MagicQ"}
		if r, err := os.ReadFile(filepath.Join(dir, ".disabled")); err == nil {
			p.Enabled, p.State = false, "disabled"
			p.DisabledReason = strings.TrimSpace(string(r))
			if p.DisabledReason == "" {
				p.DisabledReason = "disabled"
			}
			p.Status = p.DisabledReason
		} else if !p.Enabled {
			p.State, p.Status = "disabled", "disabled in manifest.json"
		}
		out = append(out, p)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out, nil
}

// PluginAction: start, stop, restart (MagicQ running), enable, disable (always).
func (a *App) PluginAction(id, action string) error {
	if a.client() != nil {
		return a.call("plugins."+action, map[string]any{"id": id}, nil)
	}
	dir, err := a.pluginDir(id)
	if err != nil {
		return err
	}
	switch action {
	case "enable":
		err = os.Remove(filepath.Join(dir, ".disabled"))
		if os.IsNotExist(err) {
			err = nil
		}
	case "disable":
		err = os.WriteFile(filepath.Join(dir, ".disabled"), []byte("disabled by the user\n"), 0o644)
	default:
		return errors.New("MagicQ is not running: plugins start when you open MagicQ")
	}
	a.emit("plugins")
	return err
}

// StopAll stops every plugin in the running MagicQ.
func (a *App) StopAll() error { return a.call("plugins.stopAll", nil, nil) }

// ReloadPlugins re-reads the plugins folder in the running MagicQ.
func (a *App) ReloadPlugins() error { return a.call("plugins.reload", nil, nil) }

func (a *App) pluginDir(id string) (string, error) {
	ps, err := a.Plugins()
	if err != nil {
		return "", err
	}
	for _, p := range ps {
		if p.ID == id {
			return p.Dir, nil
		}
	}
	return "", fmt.Errorf("no plugin %q", id)
}

// RevealPlugin shows the plugin's folder in Finder.
func (a *App) RevealPlugin(id string) error {
	dir, err := a.pluginDir(id)
	if err != nil {
		return err
	}
	return exec.Command("/usr/bin/open", dir).Run()
}

// ---- logs -----------------------------------------------------------------------------------

func (a *App) logPath(source string) (string, error) {
	if source == "core" {
		return filepath.Join(a.p.logs, "magicplug.log"), nil
	}
	if strings.ContainsAny(source, "/\\") || strings.HasPrefix(source, ".") || source == "" {
		return "", errors.New("invalid log source")
	}
	return filepath.Join(a.p.logs, "plugins", source+".log"), nil
}

// LogChunk is new log text since an offset.
type LogChunk struct {
	Text   string `json:"text"`
	Offset int64  `json:"offset"`
	Reset  bool   `json:"reset"` // the file was replaced or truncated: start over
}

// ReadLog returns the log text after offset (the last 256 KB on the first read, offset < 0).
func (a *App) ReadLog(source string, offset int64) (LogChunk, error) {
	path, err := a.logPath(source)
	if err != nil {
		return LogChunk{}, err
	}
	f, err := os.Open(path)
	if os.IsNotExist(err) {
		return LogChunk{Offset: 0, Reset: offset != 0}, nil
	}
	if err != nil {
		return LogChunk{}, err
	}
	defer f.Close()
	st, _ := f.Stat()
	size := st.Size()
	ch := LogChunk{}
	if offset < 0 || offset > size {
		ch.Reset = true
		offset = max(0, size-256*1024)
	}
	n := min(size-offset, 1<<20)
	buf := make([]byte, n)
	if _, err := f.ReadAt(buf, offset); err != nil && n > 0 {
		return LogChunk{}, err
	}
	ch.Text, ch.Offset = string(buf), offset+n
	return ch, nil
}

// RevealLog opens the log in Console.app (or the default app for .log).
func (a *App) RevealLog(source string) error {
	path, err := a.logPath(source)
	if err != nil {
		return err
	}
	return exec.Command("/usr/bin/open", path).Run()
}

// CopyDiagnostics puts versions, plugin states and the end of the core log on the clipboard.
func (a *App) CopyDiagnostics() error {
	st := a.Status()
	ps, _ := a.Plugins()
	var b strings.Builder
	fmt.Fprintf(&b, "magicplug diagnostics %s\n", time.Now().Format(time.RFC3339))
	fmt.Fprintf(&b, "MagicQ: %s %s (supported: %v)\ncore installed: %v, current: %v, version: %s\nlauncher ok: %v\nrunning: %v, connected: %v, safe mode: %v\n\n",
		st.MagicQ.App, st.MagicQ.Version, st.MagicQ.Supported, st.CoreInstalled, st.CoreCurrent, st.CoreVersion, st.LauncherOK, st.Running, st.Connected, st.SafeMode)
	for _, p := range ps {
		fmt.Fprintf(&b, "plugin %s %s: %s (%s) perms=%v problems=%v\n", p.ID, p.Version, p.State, p.Status, p.Permissions, p.Problems)
	}
	if ch, err := a.ReadLog("core", -1); err == nil {
		lines := strings.Split(strings.TrimRight(ch.Text, "\n"), "\n")
		if len(lines) > 300 {
			lines = lines[len(lines)-300:]
		}
		b.WriteString("\n--- core log (end) ---\n" + strings.Join(lines, "\n") + "\n")
	}
	return runtime.ClipboardSetText(a.ctx, b.String())
}
