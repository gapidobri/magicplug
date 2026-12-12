// Package magicplug is the Go client for the magicplug plugin server running inside MagicQ.
//
//	c, err := magicplug.Dial("my-plugin")
//	c.AddMenuItem("clr", "Clear Programmer", func() { c.ClearProgrammer() })
//	c.On("window.front", func(d json.RawMessage) { ... })
//	c.Wait()
//
// Protocol: docs/PROTOCOL.md (Unix socket, one JSON object per line).
package magicplug

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
)

const APIVersion = 1

// Error is an error returned by the server.
type Error struct {
	Code    int    `json:"code"`
	Message string `json:"message"`
}

func (e *Error) Error() string { return fmt.Sprintf("magicplug error %d: %s", e.Code, e.Message) }

// Server error codes.
const (
	ErrUnavailable      = 10 // binding not available on this MagicQ build
	ErrDisabledByMagicQ = 11 // MagicQ's remote protocol is off (e.g. no Wing on MagicQ PC)
	ErrRateLimited      = 12
	ErrNotPermitted     = 13
)

// Hello is the server's handshake reply.
type Hello struct {
	API       int      `json:"api"`
	Magicplug string   `json:"magicplug"`
	MagicQ    string   `json:"magicq"`
	Native    string   `json:"native"`
	Methods   []string `json:"methods"`
	Events    []string `json:"events"`
	// Plugin is the name the server knows this client by: the manifest id when MagicQ started
	// this program as a plugin (Launched), else the name passed to Dial.
	Plugin   string `json:"plugin"`
	Launched bool   `json:"launched"`
	// Permissions: the manifest's permissions when Launched; the string "all" for tools run by hand.
	Permissions json.RawMessage `json:"permissions"`
	SafeMode    bool            `json:"safeMode"`
}

type message struct {
	ID     *uint64         `json:"id,omitempty"`
	Result json.RawMessage `json:"result,omitempty"`
	Error  *Error          `json:"error,omitempty"`
	Event  string          `json:"event,omitempty"`
	Data   json.RawMessage `json:"data,omitempty"`
}

type Client struct {
	Hello Hello

	conn    net.Conn
	wmu     sync.Mutex
	mu      sync.Mutex
	nextID  uint64
	pending map[uint64]chan message
	on      map[string][]func(json.RawMessage)
	menu    map[string]func()
	done    chan struct{}
	err     error
}

// SocketPath returns $MAGICPLUG_SOCKET or the default socket location.
func SocketPath() string {
	if p := os.Getenv("MAGICPLUG_SOCKET"); p != "" {
		return p
	}
	home, _ := os.UserHomeDir()
	return filepath.Join(home, "Library", "Application Support", "magicplug", "magicplug.sock")
}

// Dial connects to MagicQ and performs the hello handshake as plugin `name`.
func Dial(name string) (*Client, error) {
	conn, err := net.Dial("unix", SocketPath())
	if err != nil {
		return nil, fmt.Errorf("connect to MagicQ (is it running with magicplug?): %w", err)
	}
	c := &Client{
		conn:    conn,
		pending: map[uint64]chan message{},
		on:      map[string][]func(json.RawMessage){},
		menu:    map[string]func(){},
		done:    make(chan struct{}),
	}
	go c.readLoop()
	if err := c.Call("hello", map[string]any{"plugin": name, "api": APIVersion}, &c.Hello); err != nil {
		conn.Close()
		return nil, err
	}
	return c, nil
}

// Call sends a request and waits for its result (decoded into result if non-nil).
func (c *Client) Call(method string, params any, result any) error {
	c.mu.Lock()
	if c.err != nil {
		c.mu.Unlock()
		return c.err
	}
	c.nextID++
	id := c.nextID
	ch := make(chan message, 1)
	c.pending[id] = ch
	c.mu.Unlock()

	line, err := json.Marshal(map[string]any{"id": id, "method": method, "params": params})
	if err != nil {
		return err
	}
	c.wmu.Lock()
	_, err = c.conn.Write(append(line, '\n'))
	c.wmu.Unlock()
	if err != nil {
		return err
	}
	select {
	case m := <-ch:
		if m.Error != nil {
			return m.Error
		}
		if result != nil && len(m.Result) > 0 {
			return json.Unmarshal(m.Result, result)
		}
		return nil
	case <-c.done:
		return c.err
	}
}

// Command runs a ChamSys Remote Protocol string (e.g. "1A", "4,50I").
// Returns an *Error with code ErrDisabledByMagicQ when MagicQ doesn't allow it.
func (c *Client) Command(cmd string) error { return c.Call("command", map[string]any{"cmd": cmd}, nil) }

// ClearProgrammer clears MagicQ's programmer (undoable, like the CLEAR key).
func (c *Client) ClearProgrammer() error { return c.Call("programmer.clear", nil, nil) }

// Head is a patched head.
type Head struct {
	Number      int    `json:"number"`      // head number as shown in Patch
	Name        string `json:"name"`        // e.g. "Arri"
	Personality string `json:"personality"` // e.g. "Delight_SBW400CMY_23ch"
	Channels    int    `json:"channels"`
}

// Heads returns all heads patched in the loaded show, ascending by number.
func (c *Client) Heads() ([]Head, error) {
	var r struct{ Heads []Head }
	err := c.Call("patch.heads", nil, &r)
	return r.Heads, err
}

// Selection returns the selected head numbers, in selection order.
func (c *Client) Selection() ([]int, error) {
	var r struct{ Heads []int }
	err := c.Call("selection.get", nil, &r)
	return r.Heads, err
}

// OnSelectionChanged calls fn with the new selection whenever it changes in MagicQ.
func (c *Client) OnSelectionChanged(fn func(heads []int)) error {
	return c.On("selection.changed", func(raw json.RawMessage) {
		var d struct{ Heads []int }
		if json.Unmarshal(raw, &d) == nil {
			fn(d.Heads)
		}
	})
}

// Playback is a playback's state. Cue/Text/Index are only set while it is active.
type Playback struct {
	Playback int     `json:"playback"` // 1..202
	Active   bool    `json:"active"`
	Level    int     `json:"level"` // 0..100 %
	Index    int     `json:"index"` // current cue, 0-based position in the stack
	Cue      float64 `json:"cue"`   // cue id as shown, e.g. 1 or 1.5
	Text     string  `json:"text"`  // the cue's Text column
	Cues     int     `json:"cues"`  // cues in the stack
}

// Playbacks returns all playbacks that have a cue stack or are active.
func (c *Client) Playbacks() ([]Playback, error) {
	var r struct{ Playbacks []Playback }
	err := c.Call("playback.get", nil, &r)
	return r.Playbacks, err
}

// PlaybackGo presses Go on playback pb (1..10); activates it if it is off.
func (c *Client) PlaybackGo(pb int) error {
	return c.Call("playback.go", map[string]any{"playback": pb}, nil)
}

// PlaybackRelease releases playback pb (1..10).
func (c *Client) PlaybackRelease(pb int) error {
	return c.Call("playback.release", map[string]any{"playback": pb}, nil)
}

// PlaybackLevel sets the level (0..100 %) of playback pb (1..10) directly. The on-screen fader
// does not move (MagicQ PC treats it as non-motorised); use it for effects driven by a plugin.
// Up to 100 updates/s are allowed (shared with FaderMove).
func (c *Client) PlaybackLevel(pb int, percent float64) error {
	return c.Call("playback.level", map[string]any{"playback": pb, "level": percent}, nil)
}

// FaderMove moves on-screen fader 1..10 to percent (0..100), like a physical fader, e.g. from
// a MIDI controller: the playback level follows straight away. MagicQ's own pick-up compares with
// the on-screen fader, not your hardware, so a controller plugin needs its own pick-up (see
// plugins/apcmini/pickup.go). Returns the fader position afterwards (0..100).
func (c *Client) FaderMove(fader int, percent float64) (int, error) {
	var r struct{ Position int }
	err := c.Call("fader.move", map[string]any{"fader": fader, "level": percent}, &r)
	return r.Position, err
}

// PlaybackJump goes to the cue with the given id (as shown, e.g. 2 or 2.5) on playback pb (1..10).
func (c *Client) PlaybackJump(pb int, cue float64) error {
	return c.Call("playback.jump", map[string]any{"playback": pb, "cue": cue}, nil)
}

// PlaybackJumpIndex goes to the cue at 0-based position index in playback pb's stack (1..10).
func (c *Client) PlaybackJumpIndex(pb, index int) error {
	return c.Call("playback.jump", map[string]any{"playback": pb, "index": index}, nil)
}

// ExecItem is one item of an exec grid (a page of MagicQ's Execute window).
type ExecItem struct {
	Item      int    `json:"item"`   // 1-based cell number, row by row
	Row       int    `json:"row"`    // 1-based
	Col       int    `json:"col"`    // 1-based
	Height    int    `json:"height"` // rows it covers (tall faders)
	Type      int    `json:"type"`
	Label     string `json:"label"` // what MagicQ shows in the corner: CS, C, P, B, G, ...
	Target    int    `json:"target"`
	Name      string `json:"name"`
	Text      string `json:"text"`
	Active    bool   `json:"active"`
	Flash     bool   `json:"flash"`
	Solo      bool   `json:"solo"`
	Color     string `json:"color"`     // "#RRGGBB" as View Execute draws it now (dimmed when inactive)
	BaseColor string `json:"baseColor"` // "#RRGGBB" when active
	Bitmap    bool   `json:"bitmap"`    // MagicQ shows a picture instead of the colour
}

// ExecGrid is an exec grid (Execute window page) and the cells that hold items.
type ExecGrid struct {
	Grid   int        `json:"grid"`
	Exists bool       `json:"exists"`
	Name   string     `json:"name"`
	Cols   int        `json:"cols"`
	Rows   int        `json:"rows"`
	Items  []ExecItem `json:"items"`
}

// Exec returns exec grid (page) 1..100.
func (c *Client) Exec(grid int) (ExecGrid, error) {
	var g ExecGrid
	err := c.Call("exec.get", map[string]any{"grid": grid}, &g)
	return g, err
}

// ExecPress is a touch on an exec item: down=true then down=false, like a finger on View Execute.
// Normal items toggle on down; flash items are on while held.
func (c *Client) ExecPress(grid, item int, down bool) error {
	return c.Call("exec.press", map[string]any{"grid": grid, "item": item, "down": down}, nil)
}

// ExecActivate activates an exec item (no toggle), as MagicQ's exec-grid playback buttons do.
func (c *Client) ExecActivate(grid, item int) error {
	return c.Call("exec.activate", map[string]any{"grid": grid, "item": item}, nil)
}

// ExecRelease releases an exec item.
func (c *Client) ExecRelease(grid, item int) error {
	return c.Call("exec.release", map[string]any{"grid": grid, "item": item}, nil)
}

// OnExecChanged calls fn with the grid number when anything shown in that exec grid changes
// (item state, colour, text, layout). Checked every 50 ms.
func (c *Client) OnExecChanged(fn func(grid int)) error {
	return c.On("exec.changed", func(raw json.RawMessage) {
		var e struct{ Grid int }
		if json.Unmarshal(raw, &e) == nil {
			fn(e.Grid)
		}
	})
}

// Settings decodes this plugin's settings (manifest "settings", edited in the Manager) into dst,
// e.g. a struct with json tags. Keys the user never changed have the manifest default.
func (c *Client) Settings(dst any) error {
	var r struct {
		Values json.RawMessage `json:"values"`
	}
	if err := c.Call("settings.get", nil, &r); err != nil {
		return err
	}
	return json.Unmarshal(r.Values, dst)
}

// SetSettings changes some of this plugin's settings (validated against the manifest; nil resets
// a key to its default). Saved to disk, so they survive restarts.
func (c *Client) SetSettings(values map[string]any) error {
	return c.Call("settings.set", map[string]any{"values": values}, nil)
}

// OnSettingsChanged calls fn with all current values (JSON object) whenever the user changes this
// plugin's settings, e.g. in the Manager. Decode with json.Unmarshal.
func (c *Client) OnSettingsChanged(fn func(values json.RawMessage)) error {
	return c.On("settings.changed", func(raw json.RawMessage) {
		var e struct {
			Values json.RawMessage `json:"values"`
		}
		if json.Unmarshal(raw, &e) == nil {
			fn(e.Values)
		}
	})
}

// RecordMode says how RecordCue treats an existing cue.
type RecordMode string

const (
	RecordNew     RecordMode = "new"     // next free cue, or the given id (error if it exists)
	RecordReplace RecordMode = "replace" // replace the cue with the programmer
	RecordMerge   RecordMode = "merge"   // merge the programmer into the cue
	RecordRemove  RecordMode = "remove"  // remove the programmer's heads/attributes from the cue
)

// RecordResult is what changed in the playback's cue stack.
type RecordResult struct {
	Cues    int       `json:"cues"`    // cues in the stack afterwards
	Added   []float64 `json:"added"`   // ids of new cues
	Cue     float64   `json:"cue"`     // target cue id (0 if MagicQ picked the next free one)
	Message string    `json:"message"` // MagicQ's status text, if any
}

// RecordCue records the programmer into playback pb (1..10), like the Remote Protocol's
// 200..203H. cue 0 = next free cue (RecordNew) or the playback's current cue (other modes).
func (c *Client) RecordCue(pb int, cue float64, mode RecordMode) (RecordResult, error) {
	params := map[string]any{"playback": pb, "mode": string(mode)}
	if cue > 0 {
		params["cue"] = cue
	}
	var r RecordResult
	err := c.Call("cue.record", params, &r)
	return r, err
}

// UpdateCue merges the programmer into the current cue of playback pb (which must be active).
func (c *Client) UpdateCue(pb int) (RecordResult, error) {
	var r RecordResult
	err := c.Call("cue.update", map[string]any{"playback": pb}, &r)
	return r, err
}

// Cue returns the values recorded in cue id on playback pb (1..202), grouped by head;
// same shape as Programmer(). Values tracking in from earlier cues are not included.
func (c *Client) Cue(pb int, cue float64) ([]ProgHead, error) {
	var r struct{ Heads []ProgHead }
	err := c.Call("cue.get", map[string]any{"playback": pb, "cue": cue}, &r)
	return r.Heads, err
}

// CueValue is one value for SetCueValues. Attr is an attribute name or number.
// Fine (16-bit attributes) defaults to Value for intensity (255 = FULL) and 0 otherwise.
type CueValue struct {
	Head  int  `json:"head"`
	Attr  any  `json:"attr"`
	Value int  `json:"value"`
	Fine  *int `json:"fine,omitempty"`
}

// SetCueValues adds or changes values in an already recorded cue (playbacks 1..10), the way
// MagicQ's Cue window does: the programmer is not used or changed, running playbacks update.
// All values are checked first; nothing is written if any is invalid. Returns the number of
// channel values written (16-bit attributes count twice).
func (c *Client) SetCueValues(pb int, cue float64, values []CueValue) (int, error) {
	var r struct{ Written int }
	err := c.Call("cue.set", map[string]any{"playback": pb, "cue": cue, "values": values}, &r)
	return r.Written, err
}

// CreateCue creates an empty cue in MagicQ's cue store (default times, optional name of up to
// 15 characters) and returns its cue store number Q. Fill it with SetCueValuesQ, then put it on
// a playback with AddToStack. The programmer is not used.
func (c *Client) CreateCue(name string) (int, error) {
	var r struct{ Q int }
	params := map[string]any{}
	if name != "" {
		params["name"] = name
	}
	err := c.Call("cue.create", params, &r)
	return r.Q, err
}

// SetCueValuesQ is SetCueValues for a cue store cue (by Q), attached to a playback or not.
func (c *Client) SetCueValuesQ(q int, values []CueValue) (int, error) {
	var r struct{ Written int }
	err := c.Call("cue.set", map[string]any{"q": q, "values": values}, &r)
	return r.Written, err
}

// CueQ returns the values of cue store cue q.
func (c *Client) CueQ(q int) ([]ProgHead, error) {
	var r struct{ Heads []ProgHead }
	err := c.Call("cue.get", map[string]any{"q": q}, &r)
	return r.Heads, err
}

// CueQOf returns the cue store number Q of cue id cue on playback pb.
func (c *Client) CueQOf(pb int, cue float64) (int, error) {
	var r struct{ Q int }
	err := c.Call("cue.get", map[string]any{"playback": pb, "cue": cue}, &r)
	return r.Q, err
}

// RemoveFromStack removes cue id cue from playback pb (1..10), as the Cue Stack window does.
// The cue itself stays in the cue store; its Q is returned (delete it with DeleteCue).
func (c *Client) RemoveFromStack(pb int, cue float64) (int, error) {
	var r struct{ Q int }
	err := c.Call("stack.remove", map[string]any{"playback": pb, "cue": cue}, &r)
	return r.Q, err
}

// DeleteCue deletes cue q from the cue store. MagicQ refuses while a cue stack or FX uses it.
func (c *Client) DeleteCue(q int) error {
	return c.Call("cue.delete", map[string]any{"q": q}, nil)
}

// AddToStack puts cue store cue q on playback pb (1..10) as cue id cue (0 = the next free id),
// creating the playback's cue stack if it has none. Returns the cue id it got.
func (c *Client) AddToStack(pb, q int, cue float64) (float64, error) {
	params := map[string]any{"playback": pb, "q": q}
	if cue > 0 {
		params["cue"] = cue
	}
	var r struct{ Cue float64 }
	err := c.Call("stack.add", params, &r)
	return r.Cue, err
}

// Screenshot saves MagicQ's main window as a PNG and returns the file path.
func (c *Client) Screenshot() (string, error) {
	var r struct{ Path string }
	err := c.Call("ui.screenshot", nil, &r)
	return r.Path, err
}

// Quit quits MagicQ the normal way (it saves as usual) and confirms its "quit?" dialog.
func (c *Client) Quit() error { return c.Call("app.quit", nil, nil) }

// PluginInfo describes an installed plugin.
type PluginInfo struct {
	ID             string            `json:"id"`
	Name           string            `json:"name"` // display name
	Version        string            `json:"version"`
	Author         string            `json:"author"`
	Description    string            `json:"description"`
	State          string            `json:"state"`  // running, stopped, crashing, failed, disabled, incompatible
	Status         string            `json:"status"` // human-readable
	Running        bool              `json:"running"`
	Enabled        bool              `json:"enabled"`
	DisabledReason string            `json:"disabledReason"`
	LastExit       string            `json:"lastExit"`
	Permissions    []string          `json:"permissions"`
	Settings       []json.RawMessage `json:"settings"` // schema from the manifest
	Problems       []string          `json:"problems"`
	Dir            string            `json:"dir"`
	Log            string            `json:"log"`
}

// Plugins lists installed plugins.
func (c *Client) Plugins() ([]PluginInfo, error) {
	var r struct{ Plugins []PluginInfo }
	err := c.Call("plugins.list", nil, &r)
	return r.Plugins, err
}

// PluginControl acts on a plugin by id: "start", "stop", "restart", "enable" or "disable".
// Plugins need the "app" permission except to stop or restart themselves.
func (c *Client) PluginControl(id, action string) error {
	return c.Call("plugins."+action, map[string]any{"id": id}, nil)
}

// StopAllPlugins stops every plugin (they start again with MagicQ or plugins.reload).
func (c *Client) StopAllPlugins() error { return c.Call("plugins.stopAll", nil, nil) }

// ReloadPlugins stops all plugins, re-reads the plugins folder and starts the enabled ones.
func (c *Client) ReloadPlugins() error { return c.Call("plugins.reload", nil, nil) }

// CueGo is sent when a playback goes to a cue (Go, activation, or a jump).
type CueGo struct {
	Playback int     `json:"playback"`
	Index    int     `json:"index"`
	Cue      float64 `json:"cue"`
	Text     string  `json:"text"`
	Cues     int     `json:"cues"`
}

// OnCueGo calls fn every time a playback goes to a cue, including a Go back to the same cue.
func (c *Client) OnCueGo(fn func(CueGo)) error {
	return c.On("cue.go", func(raw json.RawMessage) {
		var e CueGo
		if json.Unmarshal(raw, &e) == nil {
			fn(e)
		}
	})
}

// OnPlaybackReleased calls fn with the playback number when a playback is released.
func (c *Client) OnPlaybackReleased(fn func(playback int)) error {
	return c.On("playback.released", func(raw json.RawMessage) {
		var e struct{ Playback int }
		if json.Unmarshal(raw, &e) == nil {
			fn(e.Playback)
		}
	})
}

// OnPlaybackLevel calls fn when a playback's level changes by a whole percent (fader, playback.level, MIDI, …).
func (c *Client) OnPlaybackLevel(fn func(playback int, level float64)) error {
	return c.On("playback.level", func(raw json.RawMessage) {
		var e struct {
			Playback int
			Level    float64
		}
		if json.Unmarshal(raw, &e) == nil {
			fn(e.Playback, e.Level)
		}
	})
}

// OnStackChanged calls fn when a playback's cue stack changes: cues recorded, added, removed or
// edited, or the stack created or removed. cues is the new number of cues.
func (c *Client) OnStackChanged(fn func(playback, cues int)) error {
	return c.On("stack.changed", func(raw json.RawMessage) {
		var e struct{ Playback, Cues int }
		if json.Unmarshal(raw, &e) == nil {
			fn(e.Playback, e.Cues)
		}
	})
}

// CuesChanged lists cue store cues (Q numbers) created, changed or deleted since the last event.
// Loading a show reports every cue at once.
type CuesChanged struct {
	Created []int `json:"created"`
	Changed []int `json:"changed"`
	Deleted []int `json:"deleted"`
}

// OnCuesChanged calls fn when cues in the cue store are created, edited or deleted (checked every 250 ms).
func (c *Client) OnCuesChanged(fn func(CuesChanged)) error {
	return c.On("cues.changed", func(raw json.RawMessage) {
		var e CuesChanged
		if json.Unmarshal(raw, &e) == nil {
			fn(e)
		}
	})
}

// OnProgrammerChanged calls fn when the programmer's contents change (checked every 250 ms),
// with the number of heads and values now in it. Call Programmer for the contents.
func (c *Client) OnProgrammerChanged(fn func(heads, values int)) error {
	return c.On("programmer.changed", func(raw json.RawMessage) {
		var e struct{ Heads, Values int }
		if json.Unmarshal(raw, &e) == nil {
			fn(e.Heads, e.Values)
		}
	})
}

// Timecode is a MagicQ timecode. Value is MagicQ's own count of hundredths
// (h*360000 + m*6000 + s*100 + ff); Frames is the frame number for external timecode and
// hundredths of a second for a cue stack's internal timecode. All parts are negative for a negative time.
type Timecode struct {
	Value     int    `json:"value"`
	Text      string `json:"text"` // as MagicQ shows it, e.g. "00/01/02.03"
	Hours     int    `json:"hours"`
	Minutes   int    `json:"minutes"`
	Seconds   int    `json:"seconds"`
	Frames    int    `json:"frames"`
	Simulator bool   `json:"simulator"` // main timecode only: the Timecode Simulator is on
	Running   bool   `json:"running"`   // main timecode only: ... and running
	// GeneratePlayback is set when timecode generation follows a playback's internal timecode (macro W2).
	GeneratePlayback int `json:"generatePlayback,omitempty"`
}

// PlaybackTimecode is the internal timecode of a playback whose cue stack runs on internal timecode.
type PlaybackTimecode struct {
	Timecode
	Playback int  `json:"playback"`
	Stopped  bool `json:"stopped"` // the stack's timecode is paused
}

// Timecodes returns the main timecode (what the Status Display shows) and the internal timecode
// of every active playback whose cue stack is not set to External timecode.
func (c *Client) Timecodes() (main Timecode, playbacks []PlaybackTimecode, err error) {
	var r struct {
		Main      Timecode
		Playbacks []PlaybackTimecode
	}
	err = c.Call("timecode.get", nil, &r)
	return r.Main, r.Playbacks, err
}

// PlaybackTimecodePlay starts (resumes) the internal timecode of playback pb (1..10). The playback must be
// active and its cue stack not set to External timecode. Same as cue stack macro I1001.
func (c *Client) PlaybackTimecodePlay(pb int) error {
	return c.Call("playback.timecode.play", map[string]any{"playback": pb}, nil)
}

// PlaybackTimecodePause pauses the internal timecode of playback pb (1..10). Same as cue stack macro I1000.
func (c *Client) PlaybackTimecodePause(pb int) error {
	return c.Call("playback.timecode.pause", map[string]any{"playback": pb}, nil)
}

// PlaybackTimecodeSet jumps the internal timecode of playback pb (1..10) to value (MagicQ hundredths, as
// Timecode.Value), like typing a time and pressing soft button X in the Cue Stack window: the stack follows
// to the matching cue, and a paused timecode stays paused at the new time.
func (c *Client) PlaybackTimecodeSet(pb, value int) error {
	return c.Call("playback.timecode.set", map[string]any{"playback": pb, "value": value}, nil)
}

// PlaybackTimecodeSetText is PlaybackTimecodeSet with a time as MagicQ shows it ("00/01/30.00") or
// "hh:mm:ss.ff"; shorter forms count from the right ("90", "1:30.5").
func (c *Client) PlaybackTimecodeSetText(pb int, text string) error {
	return c.Call("playback.timecode.set", map[string]any{"playback": pb, "text": text}, nil)
}

// TimecodeSimulator turns the Timecode Simulator on or off (Setup, soft button Y). While it is on,
// received timecode is ignored. Needs the "timecode" permission.
func (c *Client) TimecodeSimulator(on bool) error {
	return c.Call("timecode.simulator", map[string]any{"on": on}, nil)
}

// TimecodePlay starts the Timecode Simulator (it must be on).
func (c *Client) TimecodePlay() error { return c.Call("timecode.play", nil, nil) }

// TimecodePause stops the Timecode Simulator where it is.
func (c *Client) TimecodePause() error { return c.Call("timecode.pause", nil, nil) }

// TimecodeSet sets the main timecode (MagicQ hundredths): the simulator's time, or the free-running
// generation time.
func (c *Client) TimecodeSet(value int) error {
	return c.Call("timecode.set", map[string]any{"value": value}, nil)
}

// TimecodeSetText is TimecodeSet with a time such as "00/01/30.00" or "1:30".
func (c *Client) TimecodeSetText(text string) error {
	return c.Call("timecode.set", map[string]any{"text": text}, nil)
}

// TimecodeGenerate turns timecode generation on or off (cue stack macros W1 / W0). What is sent (LTC,
// MIDI, Art-Net) is MagicQ's Timecode Generation setting.
func (c *Client) TimecodeGenerate(on bool) error {
	mode := "off"
	if on {
		mode = "on"
	}
	return c.Call("timecode.generate", map[string]any{"mode": mode}, nil)
}

// TimecodeGenerateFrom sets the timecode to value and starts generating from there (macro Q).
func (c *Client) TimecodeGenerateFrom(value int) error {
	return c.Call("timecode.generate", map[string]any{"mode": "on", "value": value}, nil)
}

// TimecodeGeneratePlayback generates the internal timecode of playback pb (1..10) (macro W2).
func (c *Client) TimecodeGeneratePlayback(pb int) error {
	return c.Call("timecode.generate", map[string]any{"mode": "playback", "playback": pb}, nil)
}

// StackTimecode is a cue stack's timecode options (Cue Stack, View Options, Timecode).
type StackTimecode struct {
	Playback int      `json:"playback"`
	External bool     `json:"external"`
	Offset   Timecode `json:"offset"`
	Loop     bool     `json:"loop"`
	LoopIn   Timecode `json:"loopIn"`
	LoopOut  Timecode `json:"loopOut"`
}

// StackTimecode returns the timecode options of playback pb's cue stack (1..202).
func (c *Client) StackTimecode(pb int) (StackTimecode, error) {
	var r StackTimecode
	err := c.Call("stack.timecode.get", map[string]any{"playback": pb}, &r)
	return r, err
}

// StackTimecodeChange lists the options to change; nil fields stay as they are. Times are MagicQ
// hundredths. Needs the "cue.edit" permission.
type StackTimecodeChange struct {
	Offset, LoopIn, LoopOut *int
	Loop                    *bool
}

// SetStackTimecode changes the timecode options of playback pb's cue stack (1..10) and returns them.
func (c *Client) SetStackTimecode(pb int, ch StackTimecodeChange) (StackTimecode, error) {
	p := map[string]any{"playback": pb}
	if ch.Offset != nil {
		p["offset"] = *ch.Offset
	}
	if ch.LoopIn != nil {
		p["loopIn"] = *ch.LoopIn
	}
	if ch.LoopOut != nil {
		p["loopOut"] = *ch.LoopOut
	}
	if ch.Loop != nil {
		p["loop"] = *ch.Loop
	}
	var r StackTimecode
	err := c.Call("stack.timecode.set", p, &r)
	return r, err
}

// Step is one step of a cue stack.
type Step struct {
	Index          int       `json:"index"` // 0-based position in the stack
	Cue            float64   `json:"cue"`   // cue id as shown
	Text           string    `json:"text"`
	Q              int       `json:"q"`              // cue store number
	Halt           string    `json:"halt"`           // yes, no, timecode, remote, schedule
	Follow         bool      `json:"follow"`         // Wait column "Foll" (shown when not on Tc)
	IgnoreTimecode bool      `json:"ignoreTimecode"` // "Yes/No (Ignore TC)"
	Timecode       *Timecode `json:"timecode"`       // set when Halt is "timecode"
	Delay          float64   `json:"delay"`          // seconds, as the Delay column (0 for a step without a cue)
	Fade           float64   `json:"fade"`           // seconds, as the Fade column
}

// Steps returns the steps of playback pb's cue stack (1..202).
func (c *Client) Steps(pb int) ([]Step, error) {
	var r struct{ Steps []Step }
	err := c.Call("stack.steps", map[string]any{"playback": pb}, &r)
	return r.Steps, err
}

// StepTimecode sets one step (0-based Index) to Halt "Tc" at Timecode (MagicQ hundredths), or takes it
// off Tc (back to what it was before) when Timecode is nil.
type StepTimecode struct {
	Index    int  `json:"index"`
	Timecode *int `json:"timecode"`
}

// SetStepTimecodes sets the timecode of several steps of playback pb (1..10) in one edit and returns the
// stack's steps. It is refused when the Tc steps would not be in increasing time order. Needs "cue.edit".
func (c *Client) SetStepTimecodes(pb int, steps []StepTimecode) ([]Step, error) {
	var r struct{ Steps []Step }
	err := c.Call("stack.steps.timecode", map[string]any{"playback": pb, "steps": steps}, &r)
	return r.Steps, err
}

// StepTimes sets the delay and/or fade (seconds) of one step's cue; nil leaves it as it is.
type StepTimes struct {
	Index int      `json:"index"`
	Delay *float64 `json:"delay,omitempty"`
	Fade  *float64 `json:"fade,omitempty"`
}

// SetStepTimes sets the delay/fade of several steps of playback pb (1..10) in one call, one value for every
// attribute group (like the Timeline window's encoders), and returns the steps. The cue is shared by every
// stack using its Q. Needs "cue.edit".
func (c *Client) SetStepTimes(pb int, steps []StepTimes) ([]Step, error) {
	var r struct{ Steps []Step }
	err := c.Call("stack.steps.times", map[string]any{"playback": pb, "steps": steps}, &r)
	return r.Steps, err
}

// TrackStep is one recorded action of a TC Track; see docs/PROTOCOL.md (stack.tracks) for the fields.
type TrackStep struct {
	Step     int       `json:"step"`  // 1-based, the Timeline Editor's "S<n>"
	Time     int       `json:"time"`  // hundredths, track offset applied
	Type     int       `json:"type"`  // 0x101 playback action, 0x102 cue stack action, 1 key, 2 fader, 9/10 button, ...
	Label    string    `json:"label"` // as the Timeline Editor shows it: "Level", "Flash", "Go 2.00", ...
	Action   int       `json:"action"`
	Playback int       `json:"playback"`
	Page     int       `json:"page"`
	Level    *int      `json:"level"`    // 0..100 % for Flash / Level
	Duration float64   `json:"duration"` // seconds, Flash / Release / Level
	Raw      [3]uint32 `json:"raw"`
}

// Track is a cue stack's TC Track (a key macro recorded against its timecode).
type Track struct {
	Track  int         `json:"track"` // 1..10
	Macro  int         `json:"macro"`
	Name   string      `json:"name"`
	Offset int         `json:"offset"` // hundredths, already in the step times
	Muted  bool        `json:"muted"`
	Steps  []TrackStep `json:"steps"`
}

// Tracks returns the TC Tracks of playback pb's cue stack (read-only).
func (c *Client) Tracks(pb int) ([]Track, error) {
	var r struct{ Tracks []Track }
	err := c.Call("stack.tracks", map[string]any{"playback": pb}, &r)
	return r.Tracks, err
}

// OnTimecode calls fn whenever the main timecode changes (simulator, decoded or generated), once per frame.
func (c *Client) OnTimecode(fn func(Timecode)) error {
	return c.On("timecode", func(raw json.RawMessage) {
		var t Timecode
		if json.Unmarshal(raw, &t) == nil {
			fn(t)
		}
	})
}

// OnPlaybackTimecode calls fn whenever a playback's internal timecode changes (about every 30 ms while
// it runs), for active playbacks whose cue stack is not set to External timecode. With playbacks given,
// only those playbacks' timecode is sent; with none, every playback's.
func (c *Client) OnPlaybackTimecode(fn func(PlaybackTimecode), playbacks ...int) error {
	h := func(raw json.RawMessage) {
		var t PlaybackTimecode
		if json.Unmarshal(raw, &t) == nil {
			fn(t)
		}
	}
	if len(playbacks) == 0 {
		return c.On("playback.timecode", h)
	}
	for _, pb := range playbacks {
		if err := c.On(fmt.Sprintf("playback.timecode:%d", pb), h); err != nil {
			return err
		}
	}
	return nil
}

// ProgValue is one attribute value in the programmer.
type ProgValue struct {
	Attr  int    `json:"attr"`  // attribute number
	Name  string `json:"name"`  // documented name ("Intensity", "Pan", …), empty if undocumented
	Value int    `json:"value"` // 0..255 (coarse byte for 16-bit attributes)
	Fine  *int   `json:"fine"`  // fine byte of a 16-bit attribute (nil for 8-bit)
}

// Value16 is the full 16-bit value (Value<<8 | Fine); for 8-bit attributes it is Value<<8.
func (v ProgValue) Value16() int {
	if v.Fine != nil {
		return v.Value<<8 | *v.Fine
	}
	return v.Value << 8
}

// ProgHead is a head with values in the programmer.
type ProgHead struct {
	Head   int         `json:"head"`
	Values []ProgValue `json:"values"`
}

// Programmer returns the programmer contents, grouped by head, in programmer order.
func (c *Client) Programmer() ([]ProgHead, error) {
	var r struct{ Heads []ProgHead }
	err := c.Call("programmer.get", nil, &r)
	return r.Heads, err
}

// SelectHeads adds heads from..to (inclusive) to the selection. Returns how many exist.
func (c *Client) SelectHeads(from, to int) (int, error) {
	var r struct{ Matched int }
	err := c.Call("selection.add", map[string]any{"from": from, "to": to}, &r)
	return r.Matched, err
}

// DeselectHeads removes heads from..to (inclusive) from the selection.
func (c *Client) DeselectHeads(from, to int) (int, error) {
	var r struct{ Matched int }
	err := c.Call("selection.remove", map[string]any{"from": from, "to": to}, &r)
	return r.Matched, err
}

// ClearSelection deselects all heads.
func (c *Client) ClearSelection() error { return c.Call("selection.clear", nil, nil) }

// SelectGroup selects group g (1..5000).
func (c *Client) SelectGroup(g int) error {
	return c.Call("selection.group", map[string]any{"group": g}, nil)
}

// SetIntensity sets the intensity (0..100 %) of the selected heads, using MagicQ's default time.
func (c *Client) SetIntensity(percent float64) error {
	return c.Call("programmer.intensity", map[string]any{"level": percent}, nil)
}

// SetIntensityFade is SetIntensity with an explicit fade time in seconds.
func (c *Client) SetIntensityFade(percent, fadeSec float64) error {
	return c.Call("programmer.intensity", map[string]any{"level": percent, "fade": fadeSec}, nil)
}

// Attribute is a MagicQ attribute: its documented name and number.
type Attribute struct {
	Name string `json:"name"`
	Num  int    `json:"num"`
}

// Attributes lists the attribute names MagicQ documents (Intensity, Pan, Tilt, Cyan, Gobo1, …).
func (c *Client) Attributes() ([]Attribute, error) {
	var r struct{ Attributes []Attribute }
	err := c.Call("attributes.list", nil, &r)
	return r.Attributes, err
}

// SetAttribute sets attribute attr to value (0..255) on the selected heads.
// attr is a name ("pan", "tilt", "gobo1", "col mix", …) or a number (0..63).
func (c *Client) SetAttribute(attr any, value int) error {
	return c.Call("programmer.attribute", map[string]any{"attr": attr, "value": value}, nil)
}

// SetAttributeFade is SetAttribute with an explicit fade time in seconds.
func (c *Client) SetAttributeFade(attr any, value int, fadeSec float64) error {
	return c.Call("programmer.attribute", map[string]any{"attr": attr, "value": value, "fade": fadeSec}, nil)
}

// Log writes a line to magicplug's log, tagged with this plugin's name.
func (c *Client) Log(format string, args ...any) error {
	return c.Call("log", map[string]any{"msg": fmt.Sprintf(format, args...)}, nil)
}

// On registers a handler for a server event and subscribes to it.
// Handlers run on their own goroutine and may call back into the client.
//
// Per-playback events (cue.go, playback.released, playback.level, stack.changed, playback.timecode)
// can be scoped to one playback as "<event>:<n>", e.g. "playback.timecode:1": MagicQ then only sends
// that playback's events, and fn only sees them.
func (c *Client) On(event string, fn func(json.RawMessage)) error {
	base := event
	if i := strings.LastIndexByte(event, ':'); i >= 0 {
		if pb, err := strconv.Atoi(event[i+1:]); err == nil {
			base, fn = event[:i], onlyPlayback(pb, fn)
		}
	}
	c.mu.Lock()
	c.on[base] = append(c.on[base], fn)
	c.mu.Unlock()
	return c.Call("subscribe", map[string]any{"events": []string{event}}, nil)
}

func onlyPlayback(pb int, fn func(json.RawMessage)) func(json.RawMessage) {
	return func(raw json.RawMessage) {
		var e struct{ Playback int }
		if json.Unmarshal(raw, &e) == nil && e.Playback == pb {
			fn(raw)
		}
	}
}

// AddMenuItem adds an item to MagicQ's "magicplug" menu. It is removed when the plugin disconnects.
func (c *Client) AddMenuItem(id, title string, fn func()) error {
	c.mu.Lock()
	c.menu[id] = fn
	c.mu.Unlock()
	return c.Call("menu.add", map[string]any{"id": id, "title": title}, nil)
}

// Wait blocks until the connection to MagicQ closes (e.g. MagicQ quits).
func (c *Client) Wait() error {
	<-c.done
	return c.err
}

func (c *Client) Close() error { return c.conn.Close() }

func (c *Client) readLoop() {
	sc := bufio.NewScanner(c.conn)
	sc.Buffer(make([]byte, 64*1024), 4*1024*1024)
	for sc.Scan() {
		var m message
		if json.Unmarshal(sc.Bytes(), &m) != nil {
			continue
		}
		switch {
		case m.ID != nil:
			c.mu.Lock()
			ch := c.pending[*m.ID]
			delete(c.pending, *m.ID)
			c.mu.Unlock()
			if ch != nil {
				ch <- m
			}
		case m.Event == "menu.triggered":
			var d struct{ ID string }
			json.Unmarshal(m.Data, &d)
			c.mu.Lock()
			fn := c.menu[d.ID]
			c.mu.Unlock()
			if fn != nil {
				go fn()
			}
		case m.Event != "":
			c.mu.Lock()
			hs := append([]func(json.RawMessage){}, c.on[m.Event]...)
			c.mu.Unlock()
			for _, h := range hs {
				go h(m.Data)
			}
		}
	}
	c.mu.Lock()
	c.err = sc.Err()
	if c.err == nil {
		c.err = errors.New("connection to MagicQ closed")
	}
	c.mu.Unlock()
	close(c.done)
}
