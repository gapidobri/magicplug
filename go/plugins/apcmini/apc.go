package main

// APC mini mk2 MIDI map (Akai "APC mini mk2 Communication Protocol").
const (
	padFirst   = 0x00 // 8x8 pads: 0x00 bottom-left .. 0x3F top-right, rows of 8
	trackFirst = 0x64 // 8 track buttons under the pads (red LED)
	sceneFirst = 0x70 // 8 scene buttons right of the pads, top to bottom (green LED)
	shiftNote  = 0x7A
	faderFirst = 0x30 // CC 0x30..0x38: faders 1..8 and the master fader (9)

	noteOn  = 0x90
	noteOff = 0x80
	cc      = 0xB0

	// Pad LED: Note On, the channel picks brightness/behaviour, the velocity picks the colour.
	padDim    = 0x91 // 25 %
	padMid    = 0x93 // 65 %
	padFull   = 0x96 // 100 %
	padPulse  = 0x99 // pulsing 1/4
	colOff    = 0
	colWhite  = 3
	colGreen  = 21
	colAmber  = 9
	colRed    = 5
	ledOn     = 1 // track/scene buttons: velocity 0 off, 1 on, 2 blink
	ledOff    = 0
	cols      = 8
	rows      = 8
	pbCount   = 8 // pad columns = playbacks 1..8
	faderCnt  = 9 // faders 1..9 (MagicQ allows plugins faders 1..10)
	scrollUp  = sceneFirst
	scrollDwn = sceneFirst + 1
)

type pbState struct {
	active bool
	cues   int // cues in the stack
	index  int // current cue (0-based) while active
}

// led is what a button shows: the Note On status byte and velocity.
type led struct{ status, vel byte }

// padNote is the note of the pad in column c (0 = left) and row r (0 = top).
func padNote(c, r int) byte { return byte(padFirst + (rows-1-r)*cols + c) }

// padPos is the inverse of padNote.
func padPos(note byte) (c, r int) {
	n := int(note - padFirst)
	return n % cols, rows - 1 - n/cols
}

// maxScroll is the largest row offset that still shows cues (pages of 8 rows).
func maxScroll(pbs []pbState) int {
	m := 0
	for _, p := range pbs {
		if p.cues > m {
			m = p.cues
		}
	}
	if m <= rows {
		return 0
	}
	return (m - 1) / rows * rows
}

// leds returns what every button should show. pbs[0] is playback 1.
//
//	pad: no cue = off, cue = dim white, current cue = green, next cue = amber
//	(an inactive playback's current position is not shown)
//	track button: on while the playback is active
//	scene 1/2: on when you can scroll up/down
func leds(pbs []pbState, scroll int) map[byte]led {
	out := make(map[byte]led, rows*cols+16)
	for c := 0; c < cols; c++ {
		var p pbState
		if c < len(pbs) {
			p = pbs[c]
		}
		for r := 0; r < rows; r++ {
			i := scroll + r
			l := led{noteOn, colOff}
			switch {
			case i >= p.cues:
			case p.active && i == p.index:
				l = led{padFull, colGreen}
			case p.active && i == p.index+1:
				l = led{padMid, colAmber}
			default:
				l = led{padDim, colWhite}
			}
			out[padNote(c, r)] = l
		}
		v := byte(ledOff)
		if p.active {
			v = ledOn
		}
		out[byte(trackFirst+c)] = led{noteOn, v}
	}
	for s := 0; s < 8; s++ {
		out[byte(sceneFirst+s)] = led{noteOn, ledOff}
	}
	if scroll > 0 {
		out[scrollUp] = led{noteOn, ledOn}
	}
	if scroll < maxScroll(pbs) {
		out[scrollDwn] = led{noteOn, ledOn}
	}
	return out
}

// allOff is every LED switched off.
func allOff() map[byte]led {
	out := leds(nil, 0)
	for k := range out {
		out[k] = led{noteOn, 0}
	}
	return out
}

// diff returns the MIDI bytes that turn the LEDs from have into want, and updates have.
func diff(have, want map[byte]led) []byte {
	var b []byte
	for n := byte(0); n < 0x80; n++ {
		w, ok := want[n]
		if !ok {
			continue
		}
		if h, seen := have[n]; seen && h == w {
			continue
		}
		b = append(b, w.status, n, w.vel)
		have[n] = w
	}
	return b
}
