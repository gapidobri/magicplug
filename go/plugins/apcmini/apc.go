package main

import (
	"strconv"
	"strings"
)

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
	padFull  = 0x96 // 100 %: active
	colOff   = 0
	colWhite = 3
	ledOn    = 1 // track/scene buttons: velocity 0 off, 1 on, 2 blink
	ledOff   = 0
	cols     = 8
	rows     = 8
	pbCount  = 8 // track buttons = playbacks 1..8
	faderCnt = 9 // faders 1..9 (MagicQ allows plugins faders 1..10)
)

// cell is what one pad shows and triggers.
type cell struct {
	item   int // exec item (1-based), 0 = empty
	active bool
	color  int // RGB (item's colour when active)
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

// gridCells lays the top-left 8x8 of an exec grid onto the pads; tall items (faders) fill the
// cells under them.
func gridCells(gridCols int, items []execItem) [rows][cols]cell {
	var out [rows][cols]cell
	for _, it := range items {
		c, r := it.col-1, it.row-1
		for h := 0; h < max(it.height, 1); h++ {
			if c >= 0 && c < cols && r+h >= 0 && r+h < rows {
				out[r+h][c] = cell{item: it.item, active: it.active, color: it.color}
			}
		}
	}
	return out
}

type execItem struct {
	item, row, col, height int
	active                 bool
	color                  int
}

// parseColor turns "#RRGGBB" into an int (-1 if invalid).
func parseColor(s string) int {
	v, err := strconv.ParseUint(strings.TrimPrefix(s, "#"), 16, 32)
	if err != nil {
		return -1
	}
	return int(v)
}

// apcPalette: saturated colours of the APC mini mk2 velocity palette (velocity -> RGB).
var apcPalette = []struct {
	vel byte
	rgb int
}{
	{3, 0xFFFFFF}, {5, 0xFF0000}, {60, 0xFF1500}, {9, 0xFF5400}, {13, 0xFFFF00}, {17, 0x54FF00},
	{21, 0x00FF00}, {29, 0x00FF55}, {33, 0x00FF99}, {37, 0x00A9FF}, {41, 0x0055FF}, {45, 0x0000FF},
	{49, 0x5400FF}, {53, 0xFF00FF}, {57, 0xFF0054},
}

// nearestVelocity picks the palette colour closest in hue to rgb (brightness comes from the channel).
func nearestVelocity(rgb int) byte {
	r, g, b := float64(rgb>>16&255), float64(rgb>>8&255), float64(rgb&255)
	m := max(r, g, b)
	if m == 0 {
		return colWhite
	}
	r, g, b = r*255/m, g*255/m, b*255/m // full brightness, keep the hue
	best, bestD := byte(colWhite), -1.0
	for _, p := range apcPalette {
		pr, pg, pb := float64(p.rgb>>16&255), float64(p.rgb>>8&255), float64(p.rgb&255)
		d := (r-pr)*(r-pr) + (g-pg)*(g-pg) + (b-pb)*(b-pb)
		if bestD < 0 || d < bestD {
			best, bestD = p.vel, d
		}
	}
	return best
}

// dimChannel maps the -dim percentage to the Note On channel for inactive pads.
func dimChannel(pct int) byte {
	switch {
	case pct <= 10:
		return 0x90
	case pct <= 25:
		return 0x91
	case pct <= 50:
		return 0x92
	default:
		return 0x93 // 65 %
	}
}

// leds returns what every button shows: pads = the exec grid (colour of the item, full when
// active, dim (channel) when not); track buttons lit while their playback is active; scene buttons off.
func leds(cells [rows][cols]cell, pbActive [pbCount]bool, dim byte) map[byte]led {
	out := make(map[byte]led, rows*cols+16)
	for r := 0; r < rows; r++ {
		for c := 0; c < cols; c++ {
			x := cells[r][c]
			l := led{noteOn, colOff}
			if x.item != 0 {
				l = led{dim, nearestVelocity(x.color)}
				if x.active {
					l.status = padFull
				}
			}
			out[padNote(c, r)] = l
		}
	}
	for i := 0; i < pbCount; i++ {
		v := byte(ledOff)
		if pbActive[i] {
			v = ledOn
		}
		out[byte(trackFirst+i)] = led{noteOn, v}
	}
	for s := 0; s < 8; s++ {
		out[byte(sceneFirst+s)] = led{noteOn, ledOff}
	}
	return out
}

// allOff is every LED switched off.
func allOff() map[byte]led {
	out := leds([rows][cols]cell{}, [pbCount]bool{}, 0x90)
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
