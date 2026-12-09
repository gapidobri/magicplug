package main

import "time"

// pickup is soft takeover for one physical fader: it only drives MagicQ once it reaches the
// playback's current level (within tolerance, or by passing it), and lets go again when the
// level is changed from elsewhere (screen, cue, another plugin, …).
type pickup struct {
	level  float64   // MagicQ's level, %
	hw     float64   // physical fader, %
	haveHW bool      // hw is known (the fader has moved since connecting)
	caught bool      // the physical fader is in control
	sent   float64   // last level we sent
	sentAt time.Time // when; level reports shortly after that are our own echo
}

const (
	pickupTolerance = 2.0                    // %
	echoWindow      = 500 * time.Millisecond // level events this soon after a send are ours
)

// moved handles a physical fader move to v %; it returns true if MagicQ should follow.
func (p *pickup) moved(v float64, now time.Time) bool {
	prev, had := p.hw, p.haveHW
	p.hw, p.haveHW = v, true
	if !p.caught {
		near := abs(v-p.level) <= pickupTolerance
		crossed := had && (prev-p.level)*(v-p.level) <= 0
		p.caught = near || crossed
	}
	if p.caught {
		p.sent, p.sentAt = v, now
	}
	return p.caught
}

// levelChanged handles MagicQ reporting the level (whole %).
func (p *pickup) levelChanged(l float64, now time.Time) {
	p.level = l
	if p.caught && now.Sub(p.sentAt) > echoWindow && abs(l-p.sent) > pickupTolerance {
		p.caught = false // someone else moved it
	}
}

// reset forgets the physical position (controller reconnected) and sets MagicQ's level.
func (p *pickup) reset(level float64) { *p = pickup{level: level} }

func abs(x float64) float64 {
	if x < 0 {
		return -x
	}
	return x
}
