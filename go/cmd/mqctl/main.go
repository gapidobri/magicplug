// mqctl: command-line client for magicplug (handy for testing the API).
//
//	mqctl heads            list heads (number, name, personality, channels)
//	mqctl sel              print the current selection
//	mqctl prog             print the programmer contents
//	mqctl cue 3 50         print the values recorded in PB3 cue 50
//	mqctl cueset 3 50 1 intensity 200 [fine]   set a value in a recorded cue (no programmer)
//	mqctl newcue [name]    create an empty cue in the cue store (prints its Q)
//	mqctl addcue 3 19 [cue]  put cue store cue Q19 on playback 3 (as cue id, or the next one)
//	mqctl rmcue 3 60       remove cue 60 from playback 3 (the cue stays in the cue store)
//	mqctl delcue 19        delete cue store cue Q19 (refused while a stack uses it)
//	mqctl watch            print the selection whenever it changes
//	mqctl pb               playback states
//	mqctl tc               print the timecode (main + playbacks on internal timecode)
//	mqctl tcplay 1 / tcpause 1   play / pause playback 1's internal timecode
//	mqctl tcset 1 00:01:30.00    set playback 1's internal timecode
//	mqctl tcsim on|off         Timecode Simulator on/off;  mqctl tcstart / tcstop   run / stop it
//	mqctl tcmain 00:01:00      set the main timecode (simulator / free-running generation)
//	mqctl tcgen off|on|pb 1|00:01:00   timecode generation (W0, W1, W2 from playback 1, Q<time>)
//	mqctl steps 1              playback 1's steps (halt, timecode)
//	mqctl steptc 1 0=0:05 2=0:12.5 3=none   set steps (0-based) to Tc at those times (none: off Tc), in one edit
//	mqctl steptimes 1 0 delay=0.5 fade=2   set step 0's cue delay/fade (seconds)
//	mqctl tracks 1                       list the cue stack's TC Tracks and their steps
//	mqctl stacktc 1 [offset=1:00] [loop=on|off] [in=10] [out=20]   playback 1's stack timecode options
//	mqctl tcwatch [pb...]  print every timecode change live (only those playbacks if given)
//	mqctl cues             print every cue Go / release live
//	mqctl go 1             Go on playback 1 (1..10)
//	mqctl rel 1            release playback 1
//	mqctl level 1 50       playback 1 level to 50% (fader stays)
//	mqctl fader 1 50       move on-screen fader 1 to 50% (the level follows)
//	mqctl jump 1 3         playback 1 to cue 3
//	mqctl rec 1 [cue] [mode]  record the programmer into playback 1 (mode new|replace|merge|remove)
//	mqctl upd 1            merge the programmer into playback 1's current cue
//	mqctl shot             screenshot of MagicQ, prints the PNG path
//	mqctl plugins          list plugins
//	mqctl plugin restart pulse   start|stop|restart|enable|disable a plugin (by id)
//	mqctl stopall          stop all plugins
//	mqctl settings apcmini [grid=2 ...]  show / change a plugin's settings (JSON values; key= resets)
//	mqctl quit             quit MagicQ (confirms its dialog)
//	mqctl reload           re-scan the plugins folder (after installing/updating a plugin)
//	mqctl select 1 4       select heads 1..4 (head numbers as in Patch)
//	mqctl deselect 2       deselect head 2
//	mqctl group 3          select group 3
//	mqctl none             clear selection
//	mqctl int 50 [fade]    intensity 50% of selected heads (optional fade seconds)
//	mqctl attrs            list attribute names
//	mqctl attr pan 128 [fade] attribute (name or number) = value on selected heads
//	mqctl clear            clear programmer
//	mqctl cmd 1A           ChamSys Remote Protocol command (needs MagicQ's remote protocol)
package main

import (
	"encoding/json"
	"fmt"
	"os"
	"strconv"
	"strings"

	"github.com/gapidobri/magicplug/go/magicplug"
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
		var hs []magicplug.Head
		if hs, err = c.Heads(); err == nil {
			for _, h := range hs {
				fmt.Printf("%5d  %-16s %-32s %3d ch\n", h.Number, h.Name, h.Personality, h.Channels)
			}
		}
	case "prog":
		var ph []magicplug.ProgHead
		if ph, err = c.Programmer(); err == nil {
			if len(ph) == 0 {
				fmt.Println("programmer is empty")
			}
			printHeads(ph)
		}
	case "cue":
		var ph []magicplug.ProgHead
		if ph, err = c.Cue(int(num(a, 1, 0)), num(a, 2, 0)); err == nil {
			if len(ph) == 0 {
				fmt.Println("cue has no values")
			}
			printHeads(ph)
		}
	case "newcue":
		var q int
		name := ""
		if len(a) > 1 {
			name = a[1]
		}
		if q, err = c.CreateCue(name); err == nil {
			fmt.Println("Q", q)
		}
	case "addcue":
		var id float64
		if id, err = c.AddToStack(int(num(a, 1, 0)), int(num(a, 2, 0)), num(a, 3, 0)); err == nil {
			fmt.Println("added as cue", id)
		}
	case "rmcue":
		var q int
		if q, err = c.RemoveFromStack(int(num(a, 1, 0)), num(a, 2, 0)); err == nil {
			fmt.Printf("removed; the cue is still in the cue store as Q%d\n", q)
		}
	case "delcue":
		err = c.DeleteCue(int(num(a, 1, 0)))
	case "cueset":
		if len(a) < 6 {
			err = fmt.Errorf("usage: mqctl cueset <pb> <cue> <head> <attr> <value> [fine]")
			break
		}
		v := magicplug.CueValue{Head: int(num(a, 3, 0)), Attr: attrArg(a[4]), Value: int(num(a, 5, 0))}
		if len(a) > 6 {
			f := int(num(a, 6, 0))
			v.Fine = &f
		}
		var n int
		if n, err = c.SetCueValues(int(num(a, 1, 0)), num(a, 2, 0), []magicplug.CueValue{v}); err == nil {
			fmt.Println("written:", n)
		}
	case "sel":
		var hs []int
		if hs, err = c.Selection(); err == nil {
			fmt.Println(hs)
		}
	case "pb":
		var ps []magicplug.Playback
		if ps, err = c.Playbacks(); err == nil {
			for _, pb := range ps {
				if pb.Active {
					fmt.Printf("PB%-3d active %3d%%  cue %g/%d (index %d) %q\n", pb.Playback, pb.Level, pb.Cue, pb.Cues, pb.Index, pb.Text)
				} else {
					fmt.Printf("PB%-3d off           %d cue(s)\n", pb.Playback, pb.Cues)
				}
			}
		}
	case "tc":
		var m magicplug.Timecode
		var ps []magicplug.PlaybackTimecode
		if m, ps, err = c.Timecodes(); err == nil {
			fmt.Printf("main  %s  (value %d, simulator %v, running %v, generate from PB %d)\n", m.Text, m.Value, m.Simulator, m.Running, m.GeneratePlayback)
			for _, t := range ps {
				fmt.Printf("PB%-3d %s  (value %d, stopped %v)\n", t.Playback, t.Text, t.Value, t.Stopped)
			}
		}
	case "tcplay":
		err = c.PlaybackTimecodePlay(int(num(a, 1, 0)))
	case "tcpause":
		err = c.PlaybackTimecodePause(int(num(a, 1, 0)))
	case "tcset":
		if len(a) < 3 {
			err = fmt.Errorf("usage: mqctl tcset <playback> <time>")
			break
		}
		err = c.PlaybackTimecodeSetText(int(num(a, 1, 0)), a[2])
	case "tcsim":
		err = c.TimecodeSimulator(len(a) > 1 && a[1] == "on")
	case "tcstart":
		err = c.TimecodePlay()
	case "tcstop":
		err = c.TimecodePause()
	case "tcmain":
		if len(a) < 2 {
			err = fmt.Errorf("usage: mqctl tcmain <time>")
			break
		}
		err = c.TimecodeSetText(a[1])
	case "tcgen":
		switch {
		case len(a) < 2:
			err = fmt.Errorf("usage: mqctl tcgen off|on|pb <n>|<time>")
		case a[1] == "off" || a[1] == "on":
			err = c.TimecodeGenerate(a[1] == "on")
		case a[1] == "pb":
			err = c.TimecodeGeneratePlayback(int(num(a, 2, 0)))
		default:
			err = c.Call("timecode.generate", map[string]any{"mode": "on", "text": a[1]}, nil)
		}
	case "stacktc":
		pb := int(num(a, 1, 0))
		p := map[string]any{"playback": pb}
		for _, kv := range a[min(2, len(a)):] {
			k, v, _ := strings.Cut(kv, "=")
			switch k {
			case "loop":
				p["loop"] = v == "on"
			case "in":
				p["loopIn"] = v
			case "out":
				p["loopOut"] = v
			default:
				p[k] = v
			}
		}
		var st magicplug.StackTimecode
		method := "stack.timecode.get"
		if len(p) > 1 {
			method = "stack.timecode.set"
		}
		if err = c.Call(method, p, &st); err == nil {
			fmt.Printf("PB%d external=%v offset=%s loop=%v in=%s out=%s\n", st.Playback, st.External, st.Offset.Text, st.Loop, st.LoopIn.Text, st.LoopOut.Text)
		}
	case "tracks":
		var r struct {
			Tracks []struct {
				Track, Macro, Offset int
				Name                 string
				Muted                bool
				Steps                []struct {
					Step, Time, Type, Action, Playback, Page, Stack int
					Level                                           *int
					Duration                                        float64
					Label                                           string
					Raw                                             []uint32
				}
			}
		}
		err = c.Call("stack.tracks", map[string]any{"playback": int(num(a, 1, 1))}, &r)
		if err == nil && len(r.Tracks) == 0 {
			fmt.Println("no TC Tracks")
		}
		for _, t := range r.Tracks {
			fmt.Printf("Track %d  macro %d %q  offset %d  muted %v  %d steps\n", t.Track, t.Macro, t.Name, t.Offset, t.Muted, len(t.Steps))
			for _, st := range t.Steps {
				lv := ""
				if st.Level != nil {
					lv = fmt.Sprintf("level %d%%", *st.Level)
				}
				fmt.Printf("  S%-3d %8d  type 0x%x  P%d PB%d  %-9s %-10s %5.2fs  raw %v\n", st.Step, st.Time, st.Type, st.Page, st.Playback, st.Label, lv, st.Duration, st.Raw)
			}
		}
	case "steps", "steptc", "steptimes":
		pb := int(num(a, 1, 0))
		var r struct{ Steps []magicplug.Step }
		if a[0] == "steps" {
			err = c.Call("stack.steps", map[string]any{"playback": pb}, &r)
		} else if a[0] == "steptimes" {
			st := map[string]any{"index": int(num(a, 2, 0))}
			for _, kv := range a[min(3, len(a)):] {
				k, v, _ := strings.Cut(kv, "=")
				f, _ := strconv.ParseFloat(v, 64)
				st[k] = f
			}
			err = c.Call("stack.steps.times", map[string]any{"playback": pb, "steps": []any{st}}, &r)
		} else {
			var steps []map[string]any
			for _, kv := range a[min(2, len(a)):] {
				k, v, _ := strings.Cut(kv, "=")
				i, _ := strconv.Atoi(k)
				var tc any = v
				if v == "none" {
					tc = nil
				}
				steps = append(steps, map[string]any{"index": i, "timecode": tc})
			}
			err = c.Call("stack.steps.timecode", map[string]any{"playback": pb, "steps": steps}, &r)
		}
		for _, st := range r.Steps {
			tc := ""
			if st.Timecode != nil {
				tc = st.Timecode.Text
			}
			if st.Follow {
				tc += " (follow)"
			}
			fmt.Printf("%2d  cue %-5g %-16q Q%-4d delay=%-5g fade=%-5g halt=%-8s %s\n", st.Index, st.Cue, st.Text, st.Q, st.Delay, st.Fade, st.Halt, tc)
		}
	case "tcwatch":
		var pbs []int
		for i := 1; i < len(a); i++ {
			pbs = append(pbs, int(num(a, i, 0)))
		}
		if len(pbs) == 0 {
			err = c.OnTimecode(func(t magicplug.Timecode) { fmt.Printf("main  %s sim=%v\n", t.Text, t.Simulator) })
		}
		if err == nil {
			err = c.OnPlaybackTimecode(func(t magicplug.PlaybackTimecode) {
				fmt.Printf("PB%-3d %s stopped=%v\n", t.Playback, t.Text, t.Stopped)
			}, pbs...)
		}
		if err == nil {
			fmt.Println("watching timecode (Ctrl+C to stop)")
			err = c.Wait()
		}
	case "go":
		err = c.PlaybackGo(int(num(a, 1, 0)))
	case "rel":
		err = c.PlaybackRelease(int(num(a, 1, 0)))
	case "level":
		err = c.PlaybackLevel(int(num(a, 1, 0)), num(a, 2, -1))
	case "fader":
		var pos int
		if pos, err = c.FaderMove(int(num(a, 1, 0)), num(a, 2, -1)); err == nil {
			fmt.Printf("fader %d at %d%%\n", int(num(a, 1, 0)), pos)
		}
	case "shot":
		var path string
		if path, err = c.Screenshot(); err == nil {
			fmt.Println(path)
		}
	case "plugins":
		var ps []magicplug.PluginInfo
		if ps, err = c.Plugins(); err == nil {
			for _, p := range ps {
				fmt.Printf("%-14s %-16s %-8s %s\n", p.ID, p.Name, p.Version, p.Status)
				for _, pr := range p.Problems {
					fmt.Printf("%-14s   ! %s\n", "", pr)
				}
			}
		}
	case "plugin":
		if len(a) < 3 {
			err = fmt.Errorf("usage: mqctl plugin start|stop|restart|enable|disable <id>")
		} else {
			err = c.PluginControl(a[2], a[1])
		}
	case "stopall":
		err = c.StopAllPlugins()
	case "settings":
		if len(a) < 2 {
			err = fmt.Errorf("usage: mqctl settings <id> [key=value ...]")
			break
		}
		method, params := "settings.get", map[string]any{"plugin": a[1]}
		if len(a) > 2 {
			values := map[string]any{}
			for _, kv := range a[2:] {
				k, v, _ := strings.Cut(kv, "=")
				var val any
				if v != "" && json.Unmarshal([]byte(v), &val) != nil {
					val = v // not JSON: a string
				}
				values[k] = val
			}
			method, params["values"] = "settings.set", values
		}
		var r struct {
			Values json.RawMessage `json:"values"`
		}
		if err = c.Call(method, params, &r); err == nil {
			fmt.Println(string(r.Values))
		}
	case "quit":
		err = c.Quit()
	case "reload":
		err = c.ReloadPlugins()
	case "rec", "upd":
		var r magicplug.RecordResult
		if a[0] == "upd" {
			r, err = c.UpdateCue(int(num(a, 1, 0)))
		} else {
			mode := magicplug.RecordNew
			if len(a) > 3 {
				mode = magicplug.RecordMode(a[3])
			}
			r, err = c.RecordCue(int(num(a, 1, 0)), num(a, 2, 0), mode)
		}
		if err == nil {
			fmt.Printf("%d cue(s), added %v, cue %g, %q\n", r.Cues, r.Added, r.Cue, r.Message)
		}
	case "jump":
		err = c.PlaybackJump(int(num(a, 1, 0)), num(a, 2, -1))
	case "cues":
		err = c.OnCueGo(func(e magicplug.CueGo) {
			fmt.Printf("PB%d go -> cue %g %q (index %d of %d)\n", e.Playback, e.Cue, e.Text, e.Index, e.Cues)
		})
		if err == nil {
			err = c.OnPlaybackReleased(func(pb int) { fmt.Printf("PB%d released\n", pb) })
		}
		if err == nil {
			fmt.Println("watching cues (Ctrl+C to stop)")
			err = c.Wait()
		}
	case "watch":
		if err = c.OnSelectionChanged(func(hs []int) { fmt.Println("selection:", hs) }); err == nil {
			fmt.Println("watching selection (Ctrl+C to stop)")
			err = c.Wait()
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
		if len(a) < 3 {
			err = fmt.Errorf("usage: mqctl attr <name|number> <value> [fade]")
			break
		}
		var attr any = a[1]
		if n, perr := strconv.Atoi(a[1]); perr == nil {
			attr = n
		}
		if len(a) > 3 {
			err = c.SetAttributeFade(attr, int(num(a, 2, 0)), num(a, 3, 0))
		} else {
			err = c.SetAttribute(attr, int(num(a, 2, 0)))
		}
	case "attrs":
		var as []magicplug.Attribute
		if as, err = c.Attributes(); err == nil {
			for _, at := range as {
				fmt.Printf("%3d  %s\n", at.Num, at.Name)
			}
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

func printHeads(ph []magicplug.ProgHead) {
	for _, h := range ph {
		fmt.Printf("head %d:", h.Head)
		for _, v := range h.Values {
			name := v.Name
			if name == "" {
				name = fmt.Sprintf("attr%d", v.Attr)
			}
			if v.Fine != nil {
				fmt.Printf("  %s=%d.%d", name, v.Value, *v.Fine)
			} else {
				fmt.Printf("  %s=%d", name, v.Value)
			}
		}
		fmt.Println()
	}
}

// attrArg: "pan" stays a name, "4" becomes the number 4.
func attrArg(s string) any {
	if n, err := strconv.Atoi(s); err == nil {
		return n
	}
	return s
}
