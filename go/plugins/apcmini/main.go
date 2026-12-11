// apcmini: the Akai APC mini mk2 as a MagicQ controller.
//
//	Pads                 -> exec grid (Execute window page) 1, top-left 8x8, in the colours View
//	                        Execute shows: full brightness when active, 10 % (-dim) when not. A pad works
//	                        like a finger on View Execute: items toggle, flash items act while held.
//	Faders 1-8 + master  -> MagicQ faders 1-9 (moves the on-screen fader). Pick-up: a fader only
//	                        takes over once it reaches the playback's level, and lets go when the
//	                        level is changed elsewhere (screen, cue, another plugin).
//	Track buttons        -> Go on playbacks 1-8; Shift + track button = Release. Lit while active.
//
// The plugin finds the controller by name ("APC mini mk2"), so it can be plugged in or out at
// any time. Turn off MagicQ's own APC support (Setup -> MIDI) so the two don't both react.
package main

import (
	"errors"
	"flag"
	"log"
	"os"
	"os/signal"
	"sync"
	"syscall"
	"time"

	"encoding/json"

	"github.com/gapidobri/magicplug/go/coremidi"
	"github.com/gapidobri/magicplug/go/magicplug"
)

// Settings come from the Manager (manifest.json "settings"); the flags override them when testing
// by hand, e.g. -device "(sim)" for apcsim next to a real APC.
var (
	deviceFlag = flag.String("device", "", "MIDI port name to look for (case-insensitive substring); overrides the setting")
	gridFlag   = flag.Int("grid", 0, "exec grid shown on the pads; overrides the setting")
	dimFlag    = flag.Int("dim", 0, "inactive pad brightness in percent (10, 25, 50, 65); overrides the setting")
)

type config struct {
	Device string `json:"device"`
	Grid   int    `json:"grid"`
	Dim    int    `json:"dim"`
}

func defaultConfig() config { return config{Device: "apc mini mk2", Grid: 1, Dim: 10} }

// applyFlags puts flags given on the command line over the settings.
func applyFlags(c config) config {
	if *deviceFlag != "" {
		c.Device = *deviceFlag
	}
	if *gridFlag != 0 {
		c.Grid = *gridFlag
	}
	if *dimFlag != 0 {
		c.Dim = *dimFlag
	}
	return c
}

type device struct {
	in, out coremidi.Endpoint
	stop    func()
}

type plugin struct {
	c       *magicplug.Client
	actions chan func() // MagicQ calls, run in order off the MIDI thread

	mu     sync.Mutex
	active [pbCount]bool    // playback 1..8 active (track button LEDs)
	cells  [rows][cols]cell // exec grid on the pads
	held   map[byte]int     // pad note -> exec item pressed down
	shift  bool
	dev    *device
	cfg    config
	shown  map[byte]led // LEDs as last sent
	dirty  bool
	fader  [faderCnt]float64
	fdirty [faderCnt]bool
	pick   [faderCnt]pickup
}

func main() {
	flag.Parse()
	log.SetFlags(0)
	log.SetPrefix("apcmini: ")
	name := "apcmini"
	if *deviceFlag != "" {
		name += " (" + *deviceFlag + ")"
	}
	c, err := magicplug.Dial(name)
	if err != nil {
		log.Fatal(err)
	}
	cfg := defaultConfig()
	if err := c.Settings(&cfg); err != nil {
		log.Printf("settings: %v (using defaults)", err)
	}
	p := &plugin{c: c, actions: make(chan func(), 64), shown: map[byte]led{}, held: map[byte]int{}, cfg: applyFlags(cfg)}
	go func() {
		for f := range p.actions {
			f()
		}
	}()
	p.subscribe()
	p.resync()

	go p.deviceLoop()
	go p.outputLoop()

	sig := make(chan os.Signal, 1)
	signal.Notify(sig, syscall.SIGINT, syscall.SIGTERM)
	done := make(chan struct{})
	go func() { _ = c.Wait(); close(done) }()
	select {
	case <-sig:
	case <-done:
	}
	p.lightsOut()
}

func (p *plugin) logf(format string, args ...any) {
	log.Printf(format, args...)
	_ = p.c.Log(format, args...)
}

// ---- MagicQ state ---------------------------------------------------------------------------

func (p *plugin) subscribe() {
	must := func(err error) {
		if err != nil {
			log.Fatal(err)
		}
	}
	must(p.c.OnCueGo(func(e magicplug.CueGo) { p.setActive(e.Playback, true) }))
	must(p.c.OnPlaybackReleased(func(pb int) { p.setActive(pb, false) }))
	must(p.c.OnPlaybackLevel(func(pb int, level float64) {
		if pb >= 1 && pb <= faderCnt {
			p.mu.Lock()
			p.pick[pb-1].levelChanged(level, time.Now())
			p.mu.Unlock()
		}
	}))
	must(p.c.OnExecChanged(func(grid int) {
		if grid == p.config().Grid {
			p.queueRead()
		}
	}))
	must(p.c.OnSettingsChanged(func(raw json.RawMessage) {
		cfg := defaultConfig()
		if err := json.Unmarshal(raw, &cfg); err != nil {
			p.logf("settings: %v", err)
			return
		}
		cfg = applyFlags(cfg)
		p.mu.Lock()
		old := p.cfg
		p.cfg, p.dirty = cfg, true
		p.mu.Unlock()
		p.logf("settings: device %q, exec grid %d, dim %d %%", cfg.Device, cfg.Grid, cfg.Dim)
		if cfg.Grid != old.Grid {
			p.queueRead()
		}
	}))
}

func (p *plugin) config() config {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.cfg
}

func (p *plugin) setActive(pb int, on bool) {
	if pb < 1 || pb > pbCount {
		return
	}
	p.mu.Lock()
	p.active[pb-1] = on
	p.dirty = true
	p.mu.Unlock()
}

// queueRead re-reads the exec grid (off the event goroutine, in order with pad presses).
func (p *plugin) queueRead() {
	select {
	case p.actions <- p.readGrid:
	default:
	}
}

func (p *plugin) readGrid() {
	grid := p.config().Grid
	g, err := p.c.Exec(grid)
	if err != nil {
		p.logf("exec.get %d: %v", grid, err)
		return
	}
	var items []execItem
	for _, it := range g.Items {
		col := parseColor(it.BaseColor)
		if col < 0 {
			col = 0xFFFFFF
		}
		items = append(items, execItem{item: it.Item, row: it.Row, col: it.Col, height: it.Height, active: it.Active, color: col})
	}
	cells := gridCells(g.Cols, items)
	p.mu.Lock()
	p.cells = cells
	p.dirty = true
	p.mu.Unlock()
}

// resync reads all playbacks (at start and whenever the controller is plugged in).
func (p *plugin) resync() {
	all, err := p.c.Playbacks()
	if err != nil {
		p.logf("playback.get: %v", err)
		return
	}
	p.mu.Lock()
	p.active = [pbCount]bool{}
	levels := [faderCnt]float64{}
	for _, b := range all {
		if b.Playback >= 1 && b.Playback <= pbCount {
			p.active[b.Playback-1] = b.Active
		}
		if b.Playback >= 1 && b.Playback <= faderCnt {
			levels[b.Playback-1] = float64(b.Level)
		}
	}
	for i := range p.pick {
		p.pick[i].reset(levels[i])
		p.fdirty[i] = false
	}
	p.dirty = true
	p.mu.Unlock()
	p.readGrid()
}

// ---- controller -----------------------------------------------------------------------------

// deviceLoop connects to the controller when it appears and drops it when it goes away.
func (p *plugin) deviceLoop() {
	logged := false
	for ; ; time.Sleep(time.Second) {
		srcs, err1 := coremidi.Sources()
		dsts, err2 := coremidi.Destinations()
		if err := errors.Join(err1, err2); err != nil {
			p.logf("%v", err)
			return
		}
		want := p.config().Device
		in, okIn := coremidi.Find(srcs, want, "control")
		out, okOut := coremidi.Find(dsts, want, "control")
		p.mu.Lock()
		dev := p.dev
		p.mu.Unlock()
		switch {
		case dev != nil && (!okIn || !okOut || !in.Same(dev.in) || !out.Same(dev.out)):
			dev.stop()
			p.mu.Lock()
			p.dev = nil
			p.mu.Unlock()
			p.logf("APC mini mk2 disconnected")
		case dev == nil && okIn && okOut:
			stop, err := coremidi.Listen(in, p.onMIDI)
			if err != nil {
				p.logf("%v", err)
				continue
			}
			p.mu.Lock()
			p.dev = &device{in: in, out: out, stop: stop}
			p.shown = map[byte]led{}
			p.shift = false
			p.mu.Unlock()
			p.logf("APC mini mk2 connected (%s / %s)", in.Name, out.Name)
			p.actions <- p.resync
		case dev == nil && !logged:
			logged = true
			var names []string
			for _, e := range srcs {
				names = append(names, e.Name)
			}
			p.logf("waiting for an APC mini mk2 (MIDI inputs now: %q)", names)
		}
	}
}

// onMIDI runs on CoreMIDI's thread: update state, queue MagicQ calls, never block.
func (p *plugin) onMIDI(b []byte) {
	coremidi.Parse(b, func(st, d1, d2 byte) {
		kind := st & 0xF0
		switch {
		case kind == cc && d1 >= faderFirst && d1 < faderFirst+faderCnt:
			i := int(d1 - faderFirst)
			v := float64(d2) * 100 / 127
			p.mu.Lock()
			if p.pick[i].moved(v, time.Now()) {
				p.fader[i], p.fdirty[i] = v, true
			}
			p.mu.Unlock()
		case kind == noteOn && d2 > 0:
			p.press(d1)
		case kind == noteOff || kind == noteOn:
			p.release(d1)
		}
	})
}

func (p *plugin) press(note byte) {
	p.mu.Lock()
	defer p.mu.Unlock()
	switch {
	case note == shiftNote:
		p.shift = true
	case note < padFirst+rows*cols:
		c, r := padPos(note)
		if it := p.cells[r][c].item; it != 0 {
			p.held[note] = it
			grid := p.cfg.Grid
			p.queue(func() error { return p.c.ExecPress(grid, it, true) }, "exec %d/%d", grid, it)
		}
	case note >= trackFirst && note < trackFirst+pbCount:
		pb := int(note-trackFirst) + 1
		if p.shift {
			p.queue(func() error { return p.c.PlaybackRelease(pb) }, "release PB%d", pb)
		} else {
			p.queue(func() error { return p.c.PlaybackGo(pb) }, "go PB%d", pb)
		}
	}
}

func (p *plugin) release(note byte) {
	p.mu.Lock()
	defer p.mu.Unlock()
	switch {
	case note == shiftNote:
		p.shift = false
	case note < padFirst+rows*cols:
		if it, ok := p.held[note]; ok {
			delete(p.held, note)
			grid := p.cfg.Grid
			p.queue(func() error { return p.c.ExecPress(grid, it, false) }, "exec %d/%d up", grid, it)
		}
	}
}

func (p *plugin) queue(f func() error, what string, args ...any) {
	select {
	case p.actions <- func() {
		if err := f(); err != nil {
			p.logf(what+": %v", append(args, err)...)
		}
	}:
	default: // MagicQ is not keeping up; drop rather than block the MIDI thread
	}
}

// outputLoop sends fader moves and LED changes, at most every 30 ms each.
func (p *plugin) outputLoop() {
	for range time.Tick(30 * time.Millisecond) {
		p.mu.Lock()
		var moves [][2]float64
		for i := range p.fdirty {
			if p.fdirty[i] {
				moves = append(moves, [2]float64{float64(i + 1), p.fader[i]})
				p.fdirty[i] = false
			}
		}
		var msgs []byte
		var dst coremidi.Endpoint
		if p.dev != nil && p.dirty {
			msgs, dst, p.dirty = diff(p.shown, leds(p.cells, p.active, dimChannel(p.cfg.Dim))), p.dev.out, false
		}
		p.mu.Unlock()

		for _, m := range moves {
			if _, err := p.c.FaderMove(int(m[0]), m[1]); err != nil {
				var me *magicplug.Error
				if errors.As(err, &me) && me.Code == 12 { // rate limited: send the latest value next tick
					p.mu.Lock()
					if !p.fdirty[int(m[0])-1] {
						p.fader[int(m[0])-1], p.fdirty[int(m[0])-1] = m[1], true
					}
					p.mu.Unlock()
				} else {
					p.logf("fader %d: %v", int(m[0]), err)
				}
			}
		}
		if len(msgs) > 0 {
			if err := coremidi.Send(dst, msgs); err != nil {
				p.logf("%v", err)
			}
		}
	}
}

// lightsOut switches every LED off when the plugin stops.
func (p *plugin) lightsOut() {
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.dev != nil {
		_ = coremidi.Send(p.dev.out, diff(map[byte]led{}, allOff()))
		time.Sleep(50 * time.Millisecond)
	}
}
