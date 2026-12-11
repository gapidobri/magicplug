// pulse: an example effect plugin driven by cues.
//
// Put a tag in a cue's Text column:   @pulse 2 4
// When that cue runs, playback 2's level pulses (sine, 2 Hz) for 4 seconds, then returns
// to where it was. Seconds default to 4. The target playback must be 1..10 and have a cue stack.
// Releasing the playback that holds the tag stops its pulses early.
package main

import (
	"context"
	"fmt"
	"log"
	"math"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/gapidobri/magicplug/go/magicplug"
)

const (
	fps     = 30
	freqHz  = 2.0
	lowPct  = 20.0 // stay above 0 so the fader never reaches the bottom (which can release it)
	highPct = 100.0
)

// parseTag finds "@pulse <pb> [seconds]" in a cue text.
func parseTag(text string) (pb int, dur time.Duration, ok bool) {
	f := strings.Fields(text)
	for i, w := range f {
		if !strings.EqualFold(w, "@pulse") || i+1 >= len(f) {
			continue
		}
		n, err := strconv.Atoi(f[i+1])
		if err != nil {
			return 0, 0, false
		}
		secs := 4.0
		if i+2 < len(f) {
			if s, err := strconv.ParseFloat(f[i+2], 64); err == nil && s > 0 && s <= 60 {
				secs = s
			}
		}
		return n, time.Duration(secs * float64(time.Second)), true
	}
	return 0, 0, false
}

type run struct {
	cancel  context.CancelFunc
	from    int     // playback whose cue started it
	restore float64 // level to return to when the pulse ends
}

type pulser struct {
	c       *magicplug.Client
	mu      sync.Mutex
	running map[int]*run // target playback -> current pulse
}

func (p *pulser) start(from, target int, dur time.Duration) {
	ctx, cancel := context.WithTimeout(context.Background(), dur)
	r := &run{cancel: cancel, from: from, restore: 100}

	p.mu.Lock()
	if prev := p.running[target]; prev != nil {
		r.restore = prev.restore // replacing a pulse: keep the level from before the first one
		prev.cancel()
	} else if pbs, err := p.c.Playbacks(); err == nil {
		for _, pb := range pbs {
			if pb.Playback == target && pb.Active {
				r.restore = float64(pb.Level)
			}
		}
	}
	p.running[target] = r
	p.mu.Unlock()

	go func() {
		defer cancel()
		t0 := time.Now()
		tick := time.NewTicker(time.Second / fps)
		defer tick.Stop()
		for {
			select {
			case <-ctx.Done():
				p.mu.Lock()
				latest := p.running[target] == r
				if latest {
					delete(p.running, target)
				}
				p.mu.Unlock()
				if latest { // a replaced pulse must not touch the level any more
					if err := p.c.PlaybackLevel(target, r.restore); err != nil {
						p.c.Log(fmt.Sprintf("restore PB%d: %v", target, err))
					}
				}
				return
			case <-tick.C:
				p.mu.Lock()
				latest := p.running[target] == r
				p.mu.Unlock()
				if !latest {
					return
				}
				s := (math.Sin(2*math.Pi*freqHz*time.Since(t0).Seconds()) + 1) / 2
				if err := p.c.PlaybackLevel(target, lowPct+s*(highPct-lowPct)); err != nil {
					p.c.Log(fmt.Sprintf("pulse PB%d: %v", target, err))
					return
				}
			}
		}
	}()
}

// stopFrom ends (and restores) every pulse started by a cue on playback from.
func (p *pulser) stopFrom(from int) {
	p.mu.Lock()
	defer p.mu.Unlock()
	for _, r := range p.running {
		if r.from == from {
			r.cancel()
		}
	}
}

func main() {
	c, err := magicplug.Dial("pulse")
	if err != nil {
		log.Fatal(err)
	}
	p := &pulser{c: c, running: map[int]*run{}}

	if err := c.OnCueGo(func(e magicplug.CueGo) {
		target, dur, ok := parseTag(e.Text)
		if !ok {
			return
		}
		c.Log(fmt.Sprintf("PB%d cue %g %q: pulsing PB%d for %s", e.Playback, e.Cue, e.Text, target, dur))
		p.start(e.Playback, target, dur)
	}); err != nil {
		log.Fatal(err)
	}
	if err := c.OnPlaybackReleased(p.stopFrom); err != nil {
		log.Fatal(err)
	}
	c.Log("pulse ready: tag a cue's Text with \"@pulse <playback> [seconds]\"")
	log.Fatal(c.Wait())
}
