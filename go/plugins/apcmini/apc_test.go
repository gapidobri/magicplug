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

func TestLeds(t *testing.T) {
	pbs := []pbState{{active: true, cues: 3, index: 1}, {cues: 10}}
	l := leds(pbs, 0)
	want := map[byte]led{
		padNote(0, 0):  {padDim, colWhite},
		padNote(0, 1):  {padFull, colGreen},
		padNote(0, 2):  {padMid, colAmber},
		padNote(0, 3):  {noteOn, colOff},
		padNote(1, 7):  {padDim, colWhite},
		trackFirst:     {noteOn, ledOn},
		trackFirst + 1: {noteOn, ledOff},
		scrollUp:       {noteOn, ledOff},
		scrollDwn:      {noteOn, ledOn},
	}
	for n, w := range want {
		if l[n] != w {
			t.Errorf("note %#x = %+v, want %+v", n, l[n], w)
		}
	}
	if len(l) != 64+8+8 {
		t.Errorf("%d LEDs", len(l))
	}
	l = leds(pbs, 8)
	if l[padNote(1, 1)] != (led{padDim, colWhite}) || l[padNote(1, 2)] != (led{noteOn, colOff}) || l[scrollUp].vel != ledOn || l[scrollDwn].vel != ledOff {
		t.Errorf("page 2 wrong")
	}
}

func TestDiff(t *testing.T) {
	have := map[byte]led{}
	want := leds([]pbState{{cues: 1}}, 0)
	if b := diff(have, want); len(b) != 3*len(want) {
		t.Fatalf("first diff %d bytes", len(b))
	}
	if b := diff(have, want); len(b) != 0 {
		t.Fatalf("second diff %d bytes", len(b))
	}
	want2 := leds([]pbState{{cues: 2}}, 0)
	if b := diff(have, want2); len(b) != 3 || b[1] != padNote(0, 1) {
		t.Fatalf("one-pad diff % x", b)
	}
}

func TestMaxScroll(t *testing.T) {
	for _, tc := range []struct{ cues, want int }{{0, 0}, {8, 0}, {9, 8}, {16, 8}, {17, 16}} {
		if got := maxScroll([]pbState{{cues: tc.cues}}); got != tc.want {
			t.Errorf("cues %d: %d, want %d", tc.cues, got, tc.want)
		}
	}
}
