// mqctl: command-line client for magicplug (handy for testing the API).
//
//	mqctl heads            list head numbers in the show
//	mqctl select 1 4       select heads 1..4 (head numbers as in Patch)
//	mqctl deselect 2       deselect head 2
//	mqctl group 3          select group 3
//	mqctl none             clear selection
//	mqctl int 50 [fade]    intensity 50% of selected heads (optional fade seconds)
//	mqctl attr 3 128 [fade] raw attribute 3 = 128 on selected heads
//	mqctl clear            clear programmer
//	mqctl cmd 1A           ChamSys Remote Protocol command (needs MagicQ's remote protocol)
package main

import (
	"fmt"
	"os"
	"strconv"

	"magicplug/magicplug"
)

func num(args []string, i int, def float64) float64 {
	if i >= len(args) {
		return def
	}
	v, err := strconv.ParseFloat(args[i], 64)
	if err != nil {
		fmt.Fprintf(os.Stderr, "not a number: %q\n", args[i])
		os.Exit(2)
	}
	return v
}

func main() {
	a := os.Args[1:]
	if len(a) == 0 {
		fmt.Fprintln(os.Stderr, "usage: mqctl select|deselect|group|none|int|attr|clear|cmd …")
		os.Exit(2)
	}
	c, err := magicplug.Dial("mqctl")
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer c.Close()

	switch a[0] {
	case "select", "deselect":
		from := int(num(a, 1, 0))
		to := int(num(a, 2, float64(from)))
		var n int
		if a[0] == "select" {
			n, err = c.SelectHeads(from, to)
		} else {
			n, err = c.DeselectHeads(from, to)
		}
		if err == nil {
			fmt.Printf("%sed %d head(s)\n", a[0], n)
			if n == 0 {
				fmt.Println("no such heads: use head numbers as shown in Patch (mqctl heads lists them)")
			}
		}
	case "heads":
		var hs []int
		if hs, err = c.PatchedHeads(); err == nil {
			fmt.Println(hs)
		}
	case "group":
		err = c.SelectGroup(int(num(a, 1, 0)))
	case "none":
		err = c.ClearSelection()
	case "int":
		if len(a) > 2 {
			err = c.SetIntensityFade(num(a, 1, 0), num(a, 2, 0))
		} else {
			err = c.SetIntensity(num(a, 1, 0))
		}
	case "attr":
		if len(a) > 3 {
			err = c.SetAttributeFade(int(num(a, 1, 0)), int(num(a, 2, 0)), num(a, 3, 0))
		} else {
			err = c.SetAttribute(int(num(a, 1, 0)), int(num(a, 2, 0)))
		}
	case "clear":
		err = c.ClearProgrammer()
	case "cmd":
		if len(a) < 2 {
			err = fmt.Errorf("cmd needs a command string")
		} else {
			err = c.Command(a[1])
		}
	default:
		err = fmt.Errorf("unknown command %q", a[0])
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
