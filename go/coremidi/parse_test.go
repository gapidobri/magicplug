package coremidi

import "testing"

func TestParse(t *testing.T) {
	var got [][3]byte
	Parse([]byte{0x90, 1, 127, 2, 0, 0xF8, 0xB0, 0x30, 64, 0xF0, 1, 2, 0xF7, 0xC0, 5}, func(s, a, b byte) {
		got = append(got, [3]byte{s, a, b})
	})
	want := [][3]byte{{0x90, 1, 127}, {0x90, 2, 0}, {0xB0, 0x30, 64}, {0xC0, 5, 5}}
	if len(got) != len(want) {
		t.Fatalf("got %v", got)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("got %v", got)
		}
	}
}
