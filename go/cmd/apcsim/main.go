// apcsim: a virtual "APC mini mk2 (sim)" MIDI device for testing the apcmini plugin without
// hardware. Reads commands from stdin, one per line:
//
//	fader <1-9> <0-127>   move a fader
//	pad <col 1-8> <row 1-8, top = 1>     press and release
//	hold <col> <row> / up <col> <row>   press / release separately
//	track <1-8>           track button;  shift-track <1-8> holds Shift while pressing
//	scene <1-8>
//	show                  print the LEDs
//	sleep <ms>
package main

import (
	"bufio"
	"fmt"
	"log"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/gapidobri/magicplug/go/coremidi"
)

var (
	mu   sync.Mutex
	pads [128][2]byte // note -> status, velocity as last received
)

func main() {
	v, err := coremidi.NewVirtual("APC mini mk2 (sim)", func(b []byte) {
		coremidi.Parse(b, func(st, n, vel byte) {
			if st&0xF0 == 0x90 {
				mu.Lock()
				pads[n] = [2]byte{st, vel}
				mu.Unlock()
			}
		})
	})
	if err != nil {
		log.Fatal(err)
	}
	defer v.Close()
	press := func(n byte) {
		_ = v.Send([]byte{0x90, n, 127})
		time.Sleep(20 * time.Millisecond)
		_ = v.Send([]byte{0x80, n, 127})
	}
	sc := bufio.NewScanner(os.Stdin)
	for sc.Scan() {
		f := strings.Fields(sc.Text())
		if len(f) == 0 {
			continue
		}
		num := func(i int) int {
			if i >= len(f) {
				return 0
			}
			n, _ := strconv.Atoi(f[i])
			return n
		}
		switch f[0] {
		case "fader":
			_ = v.Send([]byte{0xB0, byte(0x30 + num(1) - 1), byte(num(2))})
		case "pad":
			press(byte((8-num(2))*8 + num(1) - 1))
		case "hold":
			_ = v.Send([]byte{0x90, byte((8-num(2))*8 + num(1) - 1), 127})
		case "up":
			_ = v.Send([]byte{0x80, byte((8-num(2))*8 + num(1) - 1), 127})
		case "track":
			press(byte(0x64 + num(1) - 1))
		case "shift-track":
			_ = v.Send([]byte{0x90, 0x7A, 127})
			press(byte(0x64 + num(1) - 1))
			_ = v.Send([]byte{0x80, 0x7A, 127})
		case "scene":
			press(byte(0x70 + num(1) - 1))
		case "sleep":
			time.Sleep(time.Duration(num(1)) * time.Millisecond)
		case "show":
			show()
		default:
			fmt.Println("unknown:", sc.Text())
		}
	}
}

// show prints the pads as <colour velocity><brightness> ("." off; F full, h half, d dim), then the
// scene LEDs to the right and the track LEDs below.
func show() {
	mu.Lock()
	defer mu.Unlock()
	cell := func(p [2]byte) string {
		if p[1] == 0 {
			return "  . "
		}
		b := map[byte]string{0x96: "F", 0x92: "h", 0x91: "d"}[p[0]]
		if b == "" {
			b = "?"
		}
		return fmt.Sprintf("%3d%s", p[1], b)
	}
	for r := 0; r < 8; r++ {
		var b strings.Builder
		for c := 0; c < 8; c++ {
			b.WriteString(cell(pads[(7-r)*8+c]))
		}
		fmt.Printf("  %s | %s\n", b.String(), onOff(pads[0x70+r][1]))
	}
	var t strings.Builder
	for c := 0; c < 8; c++ {
		t.WriteString("   " + onOff(pads[0x64+c][1]))
	}
	fmt.Printf("  %s  (track)\n", t.String())
}

func onOff(v byte) string {
	if v > 0 {
		return "*"
	}
	return "-"
}
