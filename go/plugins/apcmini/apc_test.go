package main

import "testing"

func TestPadNote(t *testing.T) {
	if n := padNote(0, 7); n != 0x00 {
		t.Fatalf("bottom-left = %#x", n)
	}
	if n := padNote(7, 0); n != 0x3F {
		t.Fatalf("top-right = %#x", n)
	}
	for n := byte(0); n < 64; n++ {
		if c, r := padPos(n); padNote(c, r) != n {
			t.Fatalf("round trip %#x", n)
		}
	}
}

func TestNearestVelocity(t *testing.T) {
	for _, tc := range []struct {
		rgb  int
		want byte
	}{
		{0x0040FF, 41}, {0xCBB212, 13}, {0x246E20, 17}, {0xA10473, 53}, {0xBB0030, 57}, {0xFFFFFF, 3}, {0, 3},
	} {
		if got := nearestVelocity(tc.rgb); got != tc.want {
			t.Errorf("%06X -> %d, want %d", tc.rgb, got, tc.want)
		}
	}
}

func TestGridAndLeds(t *testing.T) {
	cells := gridCells(8, []execItem{
		{item: 1, row: 1, col: 1, height: 1, color: 0x246E20},
		{item: 32, row: 4, col: 8, height: 4, active: true, color: 0x0040FF},
		{item: 99, row: 9, col: 1, height: 1}, // outside the pads
	})
	if cells[0][0].item != 1 || cells[3][7].item != 32 || cells[6][7].item != 32 || cells[7][7].item != 0 {
		t.Fatalf("cells %+v", cells)
	}
	l := leds(cells, [pbCount]bool{true}, 0x90)
	if l[padNote(0, 0)] != (led{0x90, 17}) || l[padNote(7, 5)] != (led{padFull, 41}) || l[padNote(1, 0)] != (led{noteOn, colOff}) {
		t.Fatalf("leds wrong: %+v %+v", l[padNote(0, 0)], l[padNote(7, 5)])
	}
	if l[trackFirst].vel != ledOn || l[trackFirst+1].vel != ledOff || len(l) != 80 {
		t.Fatalf("track/scene wrong")
	}
}

func TestDiff(t *testing.T) {
	have := map[byte]led{}
	want := leds([rows][cols]cell{}, [pbCount]bool{}, 0x90)
	if b := diff(have, want); len(b) != 3*len(want) {
		t.Fatalf("first diff %d bytes", len(b))
	}
	if b := diff(have, want); len(b) != 0 {
		t.Fatalf("second diff %d bytes", len(b))
	}
}
