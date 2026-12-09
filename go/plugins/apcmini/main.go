// apcmini: the Akai APC mini mk2 as a MagicQ playback controller.
//
//	Faders 1-8 + master  -> MagicQ faders 1-9 (moves the on-screen fader; MagicQ's pick-up applies)
//	Pad columns 1-8      -> playbacks 1-8; each row is a cue (top row = first cue on the page).
//	                        Press a pad to run that cue (starts the playback if it is off).
//	Track buttons        -> Go on that playback; Shift + track button = Release.
//	                        Lit while the playback is active.
//	Scene buttons 1 / 2  -> previous / next page of cues (lit when there is one).
//	Pad colours          -> dim white = cue, green = current cue, amber = next cue.
//
// The plugin finds the controller by name ("APC mini mk2"), so it can be plugged in or out at
// any time. Turn off MagicQ's own APC support (Setup -> MIDI) so the two don't both react.
package main

import (
	"errors"
	"log"
	"os"
	"os/signal"
	"sync"
	"syscall"
	"time"

	"magicplug/coremidi"
	"magicplug/magicplug"
)

const deviceName = "apc mini mk2"

type device struct {
	in, out coremidi.Endpoint
	stop    func()
}

type plugin struct {
	c       *magicplug.Client
	actions chan func() // MagicQ calls, run in order off the MIDI thread

	mu     sync.Mutex
	pbs    [pbCount]pbState
	scroll int
	shift  bool
	dev    *device
	shown  map[byte]led // LEDs as last sent
	dirty  bool
	fader  [faderCnt]float64
	fdirty [faderCnt]bool
}

func main() {
	log.SetFlags(0)
	log.SetPrefix("apcmini: ")
	c, err := magicplug.Dial("apcmini")
	if err != nil {
		log.Fatal(err)
	}
	p := &plugin{c: c, actions: make(chan func(), 64), shown: map[byte]led{}}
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
	must(p.c.OnCueGo(func(e magicplug.CueGo) {
		p.update(e.Playback, func(s *pbState) { s.active, s.index, s.cues = true, e.Index, e.Cues })
	}))
	must(p.c.OnPlaybackReleased(func(pb int) { p.update(pb, func(s *pbState) { s.active = false }) }))
	must(p.c.OnStackChanged(func(pb, cues int) { p.update(pb, func(s *pbState) { s.cues = cues }) }))
}

func (p *plugin) update(pb int, f func(*pbState)) {
	if pb < 1 || pb > pbCount {
		return
	}
	p.mu.Lock()
	f(&p.pbs[pb-1])
	p.clampScroll()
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
	p.pbs = [pbCount]pbState{}
	for _, b := range all {
		if b.Playback >= 1 && b.Playback <= pbCount {
			p.pbs[b.Playback-1] = pbState{active: b.Active, cues: b.Cues, index: b.Index}
		}
	}
	p.clampScroll()
	p.dirty = true
	p.mu.Unlock()
}

func (p *plugin) clampScroll() {
	if m := maxScroll(p.pbs[:]); p.scroll > m {
		p.scroll = m
	}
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
		in, okIn := coremidi.Find(srcs, deviceName, "control")
		out, okOut := coremidi.Find(dsts, deviceName, "control")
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
			p.mu.Lock()
			p.fader[i], p.fdirty[i] = float64(d2)*100/127, true
			p.mu.Unlock()
		case kind == noteOn && d2 > 0:
			p.press(d1)
		case kind == noteOff || kind == noteOn:
			if d1 == shiftNote {
				p.mu.Lock()
				p.shift = false
				p.mu.Unlock()
			}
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
		pb, idx := c+1, p.scroll+r
		if idx < p.pbs[c].cues {
			// On an inactive playback a jump only sets the next cue; Go then starts it there.
			start := !p.pbs[c].active
			p.queue(func() error {
				if err := p.c.PlaybackJumpIndex(pb, idx); err != nil || !start {
					return err
				}
				return p.c.PlaybackGo(pb)
			}, "jump PB%d cue #%d", pb, idx+1)
		}
	case note >= trackFirst && note < trackFirst+pbCount:
		pb := int(note-trackFirst) + 1
		if p.shift {
			p.queue(func() error { return p.c.PlaybackRelease(pb) }, "release PB%d", pb)
		} else {
			p.queue(func() error { return p.c.PlaybackGo(pb) }, "go PB%d", pb)
		}
	case note == scrollUp && p.scroll > 0:
		p.scroll -= rows
		p.dirty = true
	case note == scrollDwn && p.scroll < maxScroll(p.pbs[:]):
		p.scroll += rows
		p.dirty = true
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
			msgs, dst, p.dirty = diff(p.shown, leds(p.pbs[:], p.scroll)), p.dev.out, false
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
