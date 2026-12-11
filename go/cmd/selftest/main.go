// selftest: end-to-end check of the magicplug API against MagicQ, using the test show.
//
// Expected show (see docs/SELFTEST.md):
//
//	heads 1-4 dimmers, 5-6 moving heads; group 1 = heads 1-4
//	PB1: 3 cues, Text "one" / "two" / "three"
//	PB2: 1 cue,  Text "@pulse 1 3"
//	layout "Full" (on-screen faders visible)
//
// It changes selection, programmer and playbacks 1-2 / fader 1, and restores them at the end.
// Exit code 0 = all passed. Screenshots go to MagicQ's magicplug/screenshots folder.
package main

import (
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"sync"
	"time"

	"github.com/gapidobri/magicplug/go/magicplug"
)

var (
	c              *magicplug.Client
	passed, failed int
	only           = flag.String("only", "", "run only sections whose name contains this")
	verbose        = flag.Bool("v", false, "print passing checks too")
)

func check(name string, ok bool, detail string, args ...any) {
	if ok {
		passed++
		if *verbose {
			fmt.Printf("  PASS %s\n", name)
		}
		return
	}
	failed++
	fmt.Printf("  FAIL %s: %s\n", name, fmt.Sprintf(detail, args...))
}

func noErr(name string, err error) bool {
	check(name, err == nil, "%v", err)
	return err == nil
}

func errCode(err error) int {
	var e *magicplug.Error
	if errors.As(err, &e) {
		return e.Code
	}
	return 0
}

// pace keeps us under the 20 actions/s budget.
func pace() { time.Sleep(70 * time.Millisecond) }

// MagicQ processes some inputs on its next main-loop pass.
func settle() { time.Sleep(250 * time.Millisecond) }

func playback(n int) magicplug.Playback {
	ps, err := c.Playbacks()
	if err != nil {
		return magicplug.Playback{Playback: n}
	}
	for _, p := range ps {
		if p.Playback == n {
			return p
		}
	}
	return magicplug.Playback{Playback: n}
}

// events collects cue.go / playback.released / selection.changed.
type events struct {
	mu       sync.Mutex
	cues     []magicplug.CueGo
	released []int
	sels     [][]int
	levels   [][2]float64 // playback, level
	stacks   [][2]int     // playback, cues
	store    []magicplug.CuesChanged
	progs    [][2]int // heads, values
}

func (e *events) reset() {
	e.mu.Lock()
	e.cues, e.released, e.sels, e.levels, e.stacks, e.store, e.progs = nil, nil, nil, nil, nil, nil, nil
	e.mu.Unlock()
}

// waitFor polls cond (under the lock) for up to timeout.
func (e *events) waitFor(timeout time.Duration, cond func() bool) bool {
	deadline := time.Now().Add(timeout)
	for {
		e.mu.Lock()
		ok := cond()
		e.mu.Unlock()
		if ok || time.Now().After(deadline) {
			return ok
		}
		time.Sleep(20 * time.Millisecond)
	}
}

func (e *events) waitCue(timeout time.Duration, n int) []magicplug.CueGo {
	deadline := time.Now().Add(timeout)
	for {
		e.mu.Lock()
		got := append([]magicplug.CueGo(nil), e.cues...)
		e.mu.Unlock()
		if len(got) >= n || time.Now().After(deadline) {
			return got
		}
		time.Sleep(20 * time.Millisecond)
	}
}

// progHas reports whether head has attr in the programmer with value (-1 = any value).
func progHas(head, attr, value int) bool {
	ph, err := c.Programmer()
	if err != nil {
		return false
	}
	for _, h := range ph {
		if h.Head != head {
			continue
		}
		for _, v := range h.Values {
			if v.Attr == attr && (value < 0 || v.Value == value) {
				return true
			}
		}
	}
	return false
}

func progCount(head, attr int) int {
	n := 0
	ph, _ := c.Programmer()
	for _, h := range ph {
		for _, v := range h.Values {
			if h.Head == head && v.Attr == attr {
				n++
			}
		}
	}
	return n
}

func progFine(head, attr int) bool {
	ph, _ := c.Programmer()
	for _, h := range ph {
		for _, v := range h.Values {
			if h.Head == head && v.Attr == attr && v.Fine != nil {
				return true
			}
		}
	}
	return false
}

// cueHas: head/attr in the cue with value (and fine, -1 = don't care).
func cueHas(pb int, cue float64, head, attr, value, fine int) bool {
	ph, err := c.Cue(pb, cue)
	if err != nil {
		return false
	}
	for _, h := range ph {
		for _, v := range h.Values {
			if h.Head == head && v.Attr == attr && v.Value == value && (fine < 0 || (v.Fine != nil && *v.Fine == fine)) {
				return true
			}
		}
	}
	return false
}

func cueDump(pb int, cue float64) []magicplug.ProgHead {
	ph, _ := c.Cue(pb, cue)
	return ph
}

func progDump() []magicplug.ProgHead {
	ph, _ := c.Programmer()
	return ph
}

func section(name string) bool {
	if *only != "" && !strings.Contains(name, *only) {
		return false
	}
	fmt.Println("==", name)
	return true
}

func restore() {
	_ = c.ClearSelection()
	pace()
	_ = c.ClearProgrammer()
	pace()
	for _, pb := range []int{1, 2, 3} {
		if playback(pb).Active {
			_ = c.PlaybackRelease(pb)
			pace()
		}
	}
	_, _ = c.FaderMove(1, 0)
	settle()
	if playback(1).Active { // moving the fader to 0 may have re-activated nothing; make sure
		_ = c.PlaybackRelease(1)
	}
}

func main() {
	flag.Parse()
	var err error
	if c, err = magicplug.Dial("selftest"); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	defer c.Close()

	ev := &events{}
	must := func(err error) {
		if err != nil {
			fmt.Fprintln(os.Stderr, "subscribe:", err)
			os.Exit(2)
		}
	}
	must(c.OnCueGo(func(e magicplug.CueGo) { ev.mu.Lock(); ev.cues = append(ev.cues, e); ev.mu.Unlock() }))
	must(c.OnPlaybackReleased(func(pb int) { ev.mu.Lock(); ev.released = append(ev.released, pb); ev.mu.Unlock() }))
	must(c.OnSelectionChanged(func(h []int) { ev.mu.Lock(); ev.sels = append(ev.sels, h); ev.mu.Unlock() }))
	must(c.OnPlaybackLevel(func(pb int, l float64) {
		ev.mu.Lock()
		ev.levels = append(ev.levels, [2]float64{float64(pb), l})
		ev.mu.Unlock()
	}))
	must(c.OnStackChanged(func(pb, n int) { ev.mu.Lock(); ev.stacks = append(ev.stacks, [2]int{pb, n}); ev.mu.Unlock() }))
	must(c.OnCuesChanged(func(cc magicplug.CuesChanged) { ev.mu.Lock(); ev.store = append(ev.store, cc); ev.mu.Unlock() }))
	must(c.OnProgrammerChanged(func(h, v int) { ev.mu.Lock(); ev.progs = append(ev.progs, [2]int{h, v}); ev.mu.Unlock() }))

	defer func() {
		restore()
		fmt.Printf("\n%d passed, %d failed\n", passed, failed)
		if failed > 0 {
			os.Exit(1)
		}
	}()
	restore()
	time.Sleep(400 * time.Millisecond) // let the selection poller take its baseline
	ev.reset()

	if section("show") {
		hs, err := c.Heads()
		if noErr("heads", err) {
			nums := []int{}
			for _, h := range hs {
				nums = append(nums, h.Number)
			}
			check("heads 1-6 patched", reflect.DeepEqual(nums, []int{1, 2, 3, 4, 5, 6}), "got %v", nums)
			for _, h := range hs {
				check(fmt.Sprintf("head %d has a personality", h.Number), h.Personality != "" && h.Channels > 0, "%+v", h)
			}
		}
		check("PB1 has 3 cues", playback(1).Cues == 3, "%+v", playback(1))
		check("PB2 has 1 cue", playback(2).Cues == 1, "%+v", playback(2))
		as, err := c.Attributes()
		if noErr("attributes", err) {
			check("50 documented attributes", len(as) == 50, "got %d", len(as))
		}
	}

	if section("selection") {
		n, err := c.SelectHeads(1, 4)
		pace()
		if noErr("select 1-4", err) {
			check("select 1-4 matched 4", n == 4, "got %d", n)
		}
		sel, _ := c.Selection()
		check("selection = 1-4", reflect.DeepEqual(sel, []int{1, 2, 3, 4}), "got %v", sel)
		n, err = c.DeselectHeads(2, 2)
		pace()
		noErr("deselect 2", err)
		check("deselect 2 matched 1", n == 1, "got %d", n)
		sel, _ = c.Selection()
		check("selection = 1,3,4", reflect.DeepEqual(sel, []int{1, 3, 4}), "got %v", sel)
		n, _ = c.SelectHeads(100, 110)
		pace()
		check("unpatched heads match 0", n == 0, "got %d", n)
		noErr("clear selection", c.ClearSelection())
		pace()
		sel, _ = c.Selection()
		check("selection empty", len(sel) == 0, "got %v", sel)
		noErr("select group 1", c.SelectGroup(1))
		pace()
		sel, _ = c.Selection()
		check("group 1 = heads 1-4", reflect.DeepEqual(sel, []int{1, 2, 3, 4}), "got %v", sel)
		time.Sleep(600 * time.Millisecond) // selection.changed is polled every 250 ms
		ev.mu.Lock()
		got := len(ev.sels)
		last := []int{}
		if got > 0 {
			last = ev.sels[got-1]
		}
		ev.mu.Unlock()
		check("selection.changed events", got >= 1, "got none")
		check("last selection.changed = 1-4", reflect.DeepEqual(last, []int{1, 2, 3, 4}), "got %v", last)
	}

	if section("programmer") {
		_ = c.ClearSelection()
		pace()
		_, _ = c.SelectHeads(1, 2)
		pace()
		ph, err := c.Programmer()
		check("programmer empty at start", err == nil && len(ph) == 0, "%v %+v", err, ph)
		noErr("intensity 50", c.SetIntensity(50))
		pace()
		check("programmer: heads 1,2 intensity 127", progHas(1, 0, 127) && progHas(2, 0, 127) && !progHas(3, 0, -1), "%+v", progDump())
		noErr("intensity 0 with fade", c.SetIntensityFade(0, 1))
		pace()
		noErr("clear selection", c.ClearSelection())
		pace()
		_, _ = c.SelectHeads(5, 6)
		pace()
		noErr("pan by name", c.SetAttribute("pan", 128))
		pace()
		noErr("tilt by number", c.SetAttribute(5, 100))
		pace()
		check("programmer: heads 5,6 pan 128, tilt 100", progHas(5, 4, 128) && progHas(6, 4, 128) && progHas(5, 5, 100) && progHas(6, 5, 100), "%+v", progDump())
		check("16-bit pan reported once, with fine", progCount(5, 4) == 1 && progFine(5, 4), "%+v", progDump())
		err = c.SetAttribute("nonsense", 1)
		check("unknown attribute refused", errCode(err) == -32602, "got %v", err)
		if p, err := c.Screenshot(); noErr("screenshot (programmer)", err) {
			_, serr := os.Stat(p)
			check("screenshot file exists", serr == nil, "%v", serr)
		}
		noErr("clear programmer", c.ClearProgrammer())
		pace()
		ph, err = c.Programmer()
		check("programmer empty after clear", err == nil && len(ph) == 0, "%v %+v", err, ph)
		_ = c.ClearSelection()
		pace()
	}

	if section("playback") {
		ev.reset()
		noErr("PB1 go (activate)", c.PlaybackGo(1))
		pace()
		cs := ev.waitCue(time.Second, 1)
		p := playback(1)
		check("PB1 active on cue 1", p.Active && p.Index == 0, "%+v", p)
		check("cue 1 text = one", p.Text == "one", "got %q", p.Text)
		check("cue.go for activation", len(cs) == 1 && cs[0].Playback == 1 && cs[0].Index == 0, "got %+v", cs)
		noErr("PB1 go", c.PlaybackGo(1))
		pace()
		cs = ev.waitCue(time.Second, 2)
		check("cue.go for go → two", len(cs) == 2 && cs[1].Text == "two", "got %+v", cs)
		noErr("PB1 jump 3", c.PlaybackJump(1, 3))
		pace()
		cs = ev.waitCue(time.Second, 3)
		check("cue.go for jump → three", len(cs) == 3 && cs[2].Text == "three" && cs[2].Index == 2, "got %+v", cs)
		noErr("PB1 go (wraps)", c.PlaybackGo(1))
		pace()
		cs = ev.waitCue(time.Second, 4)
		check("cue.go wraps to one", len(cs) == 4 && cs[3].Index == 0, "got %+v", cs)
		noErr("PB1 level 40", c.PlaybackLevel(1, 40))
		pace()
		check("PB1 level 40", playback(1).Level == 40, "%+v", playback(1))
		noErr("PB1 release", c.PlaybackRelease(1))
		time.Sleep(300 * time.Millisecond)
		check("PB1 off", !playback(1).Active, "%+v", playback(1))
		ev.mu.Lock()
		rel := append([]int(nil), ev.released...)
		ev.mu.Unlock()
		check("playback.released for PB1", len(rel) == 1 && rel[0] == 1, "got %v", rel)

		err := c.PlaybackGo(11)
		check("PB11 refused (not permitted)", errCode(err) == magicplug.ErrNotPermitted, "got %v", err)
		err = c.PlaybackLevel(1, 150)
		check("level 150 refused", errCode(err) == -32602, "got %v", err)
		err = c.PlaybackJump(1, 9)
		check("missing cue refused", errCode(err) == -32602, "got %v", err)
		err = c.PlaybackGo(10) // PB3 gets a stack from the record section; PB10 stays empty
		check("PB10 without stack refused", errCode(err) == -32602, "got %v", err)
		err = c.Command("90,1H")
		check("restricted command refused", errCode(err) == magicplug.ErrNotPermitted, "got %v", err)
	}

	// Records into PB3 cue 100 (creates it on the first run; later runs check it's refused).
	if section("record") {
		if playback(3).Active {
			_ = c.PlaybackRelease(3)
		}
		_ = c.ClearSelection()
		_ = c.ClearProgrammer()
		pace()
		_, _ = c.SelectHeads(3, 3)
		noErr("intensity 40 on head 3", c.SetIntensity(40))
		pace()
		before := playback(3).Cues
		r, err := c.RecordCue(3, 100, magicplug.RecordNew)
		created := err == nil
		if created {
			check("record new cue 100", len(r.Added) == 1 && r.Added[0] == 100 && r.Cues == before+1, "%+v", r)
		} else {
			check("record new on existing cue 100 refused", errCode(err) == -32602 && strings.Contains(err.Error(), "exists"), "%v", err)
		}
		r, err = c.RecordCue(3, 100, magicplug.RecordReplace)
		check("replace cue 100", err == nil && len(r.Added) == 0 && r.Cue == 100 && strings.Contains(r.Message, "100"), "%v %+v", err, r)
		_, err = c.UpdateCue(3)
		check("update on inactive PB3 refused", errCode(err) == -32602, "%v", err)
		noErr("PB3 go", c.PlaybackGo(3))
		pace()
		noErr("PB3 jump 100", c.PlaybackJump(3, 100))
		settle()
		check("PB3 on cue 100", playback(3).Cue == 100, "%+v", playback(3))
		_ = c.ClearProgrammer()
		pace()
		_, err = c.UpdateCue(3)
		check("update with empty programmer refused", errCode(err) == -32602, "%v", err)
		_, _ = c.SelectHeads(3, 3)
		noErr("intensity 70 on head 3", c.SetIntensity(70))
		pace()
		r, err = c.UpdateCue(3)
		check("update merges into current cue 100", err == nil && r.Cue == 100 && strings.Contains(r.Message, "Merged"), "%v %+v", err, r)
		r, err = c.RecordCue(3, 100, magicplug.RecordMerge)
		check("merge into cue 100", err == nil && strings.Contains(r.Message, "Merged"), "%v %+v", err, r)
		r, err = c.RecordCue(3, 100, magicplug.RecordRemove)
		check("remove from cue 100", err == nil && strings.Contains(r.Message, "Removed"), "%v %+v", err, r)
		_, err = c.RecordCue(3, 9999, magicplug.RecordMerge)
		check("merge into missing cue refused", errCode(err) == -32602, "%v", err)
		_, err = c.RecordCue(3, 100, "frob")
		check("bad mode refused", errCode(err) == -32602, "%v", err)
		_, err = c.RecordCue(11, 0, magicplug.RecordNew)
		check("PB11 refused", errCode(err) == 13, "%v", err)
		want := before
		if created {
			want++
		}
		check("PB3 stack size only changed by creating cue 100", playback(3).Cues == want, "%+v want %d", playback(3), want)
		_ = c.PlaybackRelease(3)
		_ = c.ClearProgrammer()
		_ = c.ClearSelection()
		settle()
	}

	// Edits PB3 cue 100 directly (created by the record section) and checks the programmer is untouched.
	if section("cueedit") {
		if playback(3).Active {
			_ = c.PlaybackRelease(3)
		}
		_ = c.ClearSelection()
		_ = c.ClearProgrammer()
		pace()
		_, _ = c.SelectHeads(1, 2)
		_ = c.SetIntensity(30)
		pace()
		progBefore := fmt.Sprint(progDump())
		_, err := c.Cue(3, 100)
		check("cue.get PB3 cue 100", err == nil, "%v", err)
		fine := 20
		n, err := c.SetCueValues(3, 100, []magicplug.CueValue{
			{Head: 4, Attr: "intensity", Value: 77},
			{Head: 5, Attr: "pan", Value: 10, Fine: &fine},
			{Head: 6, Attr: 0, Value: 255},
		})
		check("set 3 values (5 channels)", err == nil && n == 5, "%v n=%d", err, n)
		check("cue has head 4 intensity 77", cueHas(3, 100, 4, 0, 77, -1), "%+v", cueDump(3, 100))
		check("cue has head 5 pan 10.20", cueHas(3, 100, 5, 4, 10, 20), "%+v", cueDump(3, 100))
		check("16-bit intensity 255 stored as 255.255", cueHas(3, 100, 6, 0, 255, 255), "%+v", cueDump(3, 100))
		n, err = c.SetCueValues(3, 100, []magicplug.CueValue{{Head: 4, Attr: "intensity", Value: 12}})
		check("change existing value", err == nil && n == 1 && cueHas(3, 100, 4, 0, 12, -1), "%v %+v", err, cueDump(3, 100))
		_, err = c.SetCueValues(3, 100, []magicplug.CueValue{{Head: 2, Attr: 0, Value: 99}, {Head: 1, Attr: "pan", Value: 1}})
		check("dimmer has no pan: refused", errCode(err) == -32602, "%v", err)
		check("refused request wrote nothing", !cueHas(3, 100, 2, 0, 99, -1), "%+v", cueDump(3, 100))
		_, err = c.SetCueValues(3, 100, []magicplug.CueValue{{Head: 999, Attr: 0, Value: 1}})
		check("unpatched head refused", errCode(err) == -32602, "%v", err)
		_, err = c.SetCueValues(3, 9999, []magicplug.CueValue{{Head: 1, Attr: 0, Value: 1}})
		check("missing cue refused", errCode(err) == -32602, "%v", err)
		_, err = c.SetCueValues(11, 1, []magicplug.CueValue{{Head: 1, Attr: 0, Value: 1}})
		check("PB11 refused", errCode(err) == 13, "%v", err)
		noErr("PB3 go + jump 100", c.PlaybackGo(3))
		pace()
		_ = c.PlaybackJump(3, 100)
		settle()
		n, err = c.SetCueValues(3, 100, []magicplug.CueValue{{Head: 4, Attr: "intensity", Value: 200}})
		check("edit the running cue", err == nil && n == 1 && cueHas(3, 100, 4, 0, 200, -1), "%v", err)
		check("programmer untouched", fmt.Sprint(progDump()) == progBefore, "before %s after %v", progBefore, progDump())
		_ = c.PlaybackRelease(3)
		_ = c.ClearProgrammer()
		_ = c.ClearSelection()
		settle()
	}

	// Builds PB3 cue 200 from the cue store and takes it apart again (create, fill, attach, check,
	// remove, delete), so the test show is unchanged afterwards.
	if section("cuecreate") {
		_ = c.ClearSelection()
		_ = c.ClearProgrammer()
		pace()
		_, _ = c.SelectHeads(1, 2)
		_ = c.SetIntensity(30)
		pace()
		progBefore := fmt.Sprint(progDump())
		if old, err := c.CueQOf(3, 200); err == nil { // left over from an older selftest version
			_, _ = c.RemoveFromStack(3, 200)
			_ = c.DeleteCue(old)
		}
		before := playback(3).Cues
		q, err := c.CreateCue("selftest 200")
		check("cue.create", err == nil && q > 0, "%v q=%d", err, q)
		ph, err := c.CueQ(q)
		check("new cue is empty", err == nil && len(ph) == 0, "%v %+v", err, ph)
		n, err := c.SetCueValuesQ(q, []magicplug.CueValue{{Head: 3, Attr: "intensity", Value: 150}, {Head: 6, Attr: "tilt", Value: 60}})
		check("fill it by Q", err == nil && n == 3, "%v n=%d", err, n)
		id, err := c.AddToStack(3, q, 200)
		check("stack.add as PB3 cue 200", err == nil && id == 200, "%v id=%v", err, id)
		qq, err := c.CueQOf(3, 200)
		check("cue.get reports its Q", err == nil && qq == q, "%v %d vs %d", err, qq, q)
		check("PB3 cue 200 has the values", cueHas(3, 200, 3, 0, 150, -1) && cueHas(3, 200, 6, 5, 60, 0), "%+v", cueDump(3, 200))
		noErr("PB3 go + jump 200", c.PlaybackGo(3))
		pace()
		_ = c.PlaybackJump(3, 200)
		settle()
		p := playback(3)
		check("PB3 runs cue 200 \"selftest 200\"", p.Cue == 200 && p.Text == "selftest 200", "%+v", p)
		_ = c.PlaybackRelease(3)
		settle()
		_, err = c.AddToStack(3, q, 200)
		check("adding at an existing cue id refused", errCode(err) == -32602, "%v", err)
		err = c.DeleteCue(q)
		check("deleting a cue in use refused", errCode(err) == -32602, "%v", err)
		rq, err := c.RemoveFromStack(3, 200)
		check("stack.remove cue 200", err == nil && rq == q && playback(3).Cues == before, "%v q=%d %+v", err, rq, playback(3))
		_, err = c.CueQ(q)
		check("removed cue still in the cue store", err == nil, "%v", err)
		noErr("cue.delete", c.DeleteCue(q))
		_, err = c.CueQ(q)
		check("deleted cue is gone", errCode(err) == -32602, "%v", err)
		_, err = c.RemoveFromStack(3, 200)
		check("removing a missing cue refused", errCode(err) == -32602, "%v", err)
		_, err = c.AddToStack(3, 9999, 0)
		check("unknown Q refused", errCode(err) == -32602, "%v", err)
		_, err = c.AddToStack(11, 1, 0)
		check("PB11 refused", errCode(err) == 13, "%v", err)
		_, err = c.CreateCue("this name is far too long")
		check("long name refused", errCode(err) == -32602, "%v", err)
		check("programmer untouched", fmt.Sprint(progDump()) == progBefore, "before %s after %v", progBefore, progDump())
		_ = c.ClearProgrammer()
		_ = c.ClearSelection()
		settle()
	}

	// Events from MagicQ's own change counters: builds and removes a cue (PB3 cue 300), so the show is unchanged.
	if section("events") {
		_ = c.ClearSelection()
		_ = c.ClearProgrammer()
		settle()
		ev.reset()
		_, _ = c.SelectHeads(1, 2)
		_ = c.SetIntensity(40)
		check("programmer.changed", ev.waitFor(time.Second, func() bool {
			return len(ev.progs) > 0 && ev.progs[len(ev.progs)-1] == [2]int{2, 2}
		}), "%v", ev.progs)
		inStore := func(list func(magicplug.CuesChanged) []int, q int) func() bool {
			return func() bool {
				for _, cc := range ev.store {
					for _, x := range list(cc) {
						if x == q {
							return true
						}
					}
				}
				return false
			}
		}
		q, err := c.CreateCue("selftest ev")
		check("cue.create", err == nil && q > 0, "%v", err)
		check("cues.changed: created", ev.waitFor(time.Second, inStore(func(cc magicplug.CuesChanged) []int { return cc.Created }, q)), "%+v", ev.store)
		_, _ = c.SetCueValuesQ(q, []magicplug.CueValue{{Head: 3, Attr: "intensity", Value: 99}})
		check("cues.changed: changed", ev.waitFor(time.Second, inStore(func(cc magicplug.CuesChanged) []int { return cc.Changed }, q)), "%+v", ev.store)
		before := playback(3).Cues
		_, err = c.AddToStack(3, q, 300)
		check("stack.add PB3 cue 300", err == nil, "%v", err)
		check("stack.changed: added", ev.waitFor(time.Second, func() bool {
			return len(ev.stacks) > 0 && ev.stacks[len(ev.stacks)-1] == [2]int{3, before + 1}
		}), "%v", ev.stacks)
		_, err = c.RemoveFromStack(3, 300)
		check("stack.remove", err == nil, "%v", err)
		check("stack.changed: removed", ev.waitFor(time.Second, func() bool {
			return len(ev.stacks) > 0 && ev.stacks[len(ev.stacks)-1] == [2]int{3, before}
		}), "%v", ev.stacks)
		noErr("cue.delete", c.DeleteCue(q))
		check("cues.changed: deleted", ev.waitFor(time.Second, inStore(func(cc magicplug.CuesChanged) []int { return cc.Deleted }, q)), "%+v", ev.store)
		noErr("PB1 level 30", c.PlaybackLevel(1, 30))
		check("playback.level 30", ev.waitFor(time.Second, func() bool {
			return len(ev.levels) > 0 && ev.levels[len(ev.levels)-1] == [2]float64{1, 30}
		}), "%v", ev.levels)
		_ = c.PlaybackLevel(1, 0)
		check("playback.level 0", ev.waitFor(time.Second, func() bool {
			return len(ev.levels) > 0 && ev.levels[len(ev.levels)-1] == [2]float64{1, 0}
		}), "%v", ev.levels)
		_ = c.ClearProgrammer()
		check("programmer.changed: cleared", ev.waitFor(time.Second, func() bool {
			return len(ev.progs) > 0 && ev.progs[len(ev.progs)-1] == [2]int{0, 0}
		}), "%v", ev.progs)
		err = c.Call("subscribe", map[string]any{"events": []string{"no.such.event"}}, nil)
		check("unknown event refused", errCode(err) == -32602, "%v", err)
		_ = c.PlaybackRelease(1)
		_ = c.ClearSelection()
		settle()
	}

	// Exec grid 1 of the test show (View Execute page 1): item 46 "yellow" (cue stack, yellow) and
	// item 43 "flash" (flash cue stack). Both are left off.
	if section("exec") {
		find := func(item int) (magicplug.ExecItem, bool) {
			g, err := c.Exec(1)
			if err != nil {
				return magicplug.ExecItem{}, false
			}
			for _, it := range g.Items {
				if it.Item == item {
					return it, true
				}
			}
			return magicplug.ExecItem{}, false
		}
		g, err := c.Exec(1)
		check("exec.get grid 1", err == nil && g.Exists && g.Cols == 8 && g.Rows == 8, "%v %+v", err, g)
		y, ok := find(46)
		check("item 46 yellow cue stack", ok && y.Label == "CS" && y.Name == "yellow" && y.BaseColor == "#CBB212", "%+v", y)
		if y.Active {
			_ = c.ExecPress(1, 46, true)
			_ = c.ExecPress(1, 46, false)
			settle()
		}
		y, _ = find(46)
		check("inactive colour is dimmed", !y.Active && y.Color == "#675A09", "%+v", y)
		var execEvents int
		var mu sync.Mutex
		_ = c.OnExecChanged(func(grid int) {
			if grid == 1 {
				mu.Lock()
				execEvents++
				mu.Unlock()
			}
		})
		noErr("touch yellow", c.ExecPress(1, 46, true))
		_ = c.ExecPress(1, 46, false)
		settle()
		y, _ = find(46)
		check("yellow active, full colour", y.Active && y.Color == "#CBB212", "%+v", y)
		_ = c.ExecPress(1, 46, true)
		_ = c.ExecPress(1, 46, false)
		settle()
		y, _ = find(46)
		check("second touch toggles off", !y.Active, "%+v", y)
		mu.Lock()
		check("exec.changed events", execEvents >= 2, "%d", execEvents)
		mu.Unlock()
		noErr("hold flash", c.ExecPress(1, 43, true))
		settle()
		f, _ := find(43)
		check("flash on while held", f.Flash && f.Active, "%+v", f)
		_ = c.ExecPress(1, 43, false)
		settle()
		f, _ = find(43)
		check("flash off on release", !f.Active, "%+v", f)
		noErr("exec.activate", c.ExecActivate(1, 46))
		settle()
		y, _ = find(46)
		check("activate", y.Active, "%+v", y)
		noErr("exec.release", c.ExecRelease(1, 46))
		settle()
		y, _ = find(46)
		check("release", !y.Active, "%+v", y)
		check("empty cell refused", errCode(c.ExecPress(1, 5, true)) == -32602, "")
		check("missing grid refused", errCode(c.ExecPress(99, 1, true)) == -32602, "")
	}

	// Installs a throwaway plugin "selftest-perm" (a Python script, permissions: playback.control
	// only), reloads plugins, and checks from inside it that a launched plugin is identified by its
	// manifest id, is refused methods outside its permissions, and gets settings + settings.changed.
	// Removes it and reloads again at the end (other plugins restart).
	if section("permissions") {
		home, _ := os.UserHomeDir()
		base := filepath.Join(home, "Library", "Application Support", "magicplug")
		dir := filepath.Join(base, "plugins", "selftest-perm")
		settingsFile := filepath.Join(base, "settings", "selftest-perm.json")
		cleanup := func() {
			_ = os.RemoveAll(dir)
			_ = os.Remove(settingsFile)
			_ = c.Call("plugins.reload", nil, nil)
			time.Sleep(time.Second)
		}
		_ = os.RemoveAll(dir)
		_ = os.Remove(settingsFile)
		_ = os.MkdirAll(dir, 0o755)
		_ = os.WriteFile(filepath.Join(dir, "manifest.json"), []byte(`{
  "id": "selftest-perm", "name": "selftest permissions", "version": "1", "exec": "run.py", "api": 1,
  "permissions": ["playback.control"],
  "settings": [{"key": "level", "type": "number", "label": "Level", "min": 0, "max": 10, "default": 3},
               {"key": "mode", "type": "choice", "options": ["a", "b"], "default": "a"}]
}`), 0o644)
		_ = os.WriteFile(filepath.Join(dir, "run.py"), []byte(selftestPlugin), 0o755)
		noErr("plugins.reload", c.Call("plugins.reload", nil, nil))
		ready := filepath.Join(dir, "ready")
		for i := 0; i < 50 && !exists(ready); i++ {
			time.Sleep(100 * time.Millisecond)
		}
		check("test plugin started", exists(ready), "no %s; see ~/Library/Logs/magicplug/plugins/selftest-perm.log", ready)

		var list struct {
			Plugins []struct {
				ID          string   `json:"id"`
				State       string   `json:"state"`
				Permissions []string `json:"permissions"`
				Settings    []any    `json:"settings"`
			} `json:"plugins"`
		}
		noErr("plugins.list", c.Call("plugins.list", nil, &list))
		found := false
		for _, pl := range list.Plugins {
			if pl.ID == "selftest-perm" {
				found = true
				check("listed running with permissions + schema", pl.State == "running" && reflect.DeepEqual(pl.Permissions, []string{"show.read", "playback.control"}) && len(pl.Settings) == 2, "%+v", pl)
			}
		}
		check("in plugins.list", found, "")

		check("bad setting refused", errCode(c.Call("settings.set", map[string]any{"plugin": "selftest-perm", "values": map[string]any{"level": 11}}, nil)) == -32602, "")
		check("unknown setting refused", errCode(c.Call("settings.set", map[string]any{"plugin": "selftest-perm", "values": map[string]any{"nope": 1}}, nil)) == -32602, "")
		noErr("settings.set", c.Call("settings.set", map[string]any{"plugin": "selftest-perm", "values": map[string]any{"level": 7}}, nil))

		resFile := filepath.Join(dir, "result.json")
		for i := 0; i < 50 && !exists(resFile); i++ {
			time.Sleep(100 * time.Millisecond)
		}
		var res struct {
			Hello struct {
				Plugin      string   `json:"plugin"`
				Launched    bool     `json:"launched"`
				Permissions []string `json:"permissions"`
			} `json:"hello"`
			ExecGet    bool           `json:"exec_get"`
			ExecPress  int            `json:"exec_press"`
			Command    int            `json:"command"`
			StopOther  int            `json:"stop_other"`
			Settings   map[string]any `json:"settings"`
			Changed    map[string]any `json:"changed"`
			OtherWrite int            `json:"other_write"`
		}
		b, err := os.ReadFile(resFile)
		if check("plugin reported", err == nil && json.Unmarshal(b, &res) == nil, "%v", err); err == nil {
			check("identified by manifest id", res.Hello.Plugin == "selftest-perm" && res.Hello.Launched, "%+v", res.Hello)
			check("read allowed", res.ExecGet, "")
			check("exec.press refused (no exec.control)", res.ExecPress == 13, "%d", res.ExecPress)
			check("command refused (no remote.command)", res.Command == 13, "%d", res.Command)
			check("stopping other plugins refused (no app)", res.StopOther == 13, "%d", res.StopOther)
			check("settings defaults", res.Settings["level"] == 3.0 && res.Settings["mode"] == "a", "%v", res.Settings)
			check("settings.changed delivered", res.Changed["level"] == 7.0 && res.Changed["mode"] == "a", "%v", res.Changed)
			check("own settings.set validated", res.OtherWrite == -32602, "%d", res.OtherWrite)
		}
		var v struct {
			Values map[string]any `json:"values"`
		}
		noErr("settings.get (outside tool)", c.Call("settings.get", map[string]any{"plugin": "selftest-perm"}, &v))
		check("saved value", v.Values["level"] == 7.0, "%v", v.Values)
		cleanup()
	}

	if section("fader") {
		_ = c.PlaybackLevel(1, 0)
		pace()
		if playback(1).Active {
			_ = c.PlaybackRelease(1)
			pace()
		}
		_, err := c.FaderMove(1, 0)
		settle()
		noErr("fader 1 → 0", err)
		var pos int
		pos, err = c.FaderMove(1, 50)
		settle()
		if noErr("fader 1 → 50", err) {
			check("fader position 50", pos == 50, "got %d", pos)
		}
		p := playback(1)
		// Whether raising a fader also activates the playback is a show/playback setting
		// (it doesn't in the test show, for a real drag either), so only the level is checked.
		check("PB1 level follows fader to 50", p.Level == 50, "%+v", p)
		_ = c.PlaybackLevel(1, 100)
		pace()
		pos, _ = c.FaderMove(1, 70)
		settle()
		check("fader at 70", pos == 70, "got %d", pos)
		check("PB1 not picked up (stays 100)", playback(1).Level == 100, "%+v", playback(1))
		_, _ = c.FaderMove(1, 100)
		settle()
		_, _ = c.FaderMove(1, 20)
		settle()
		check("PB1 picked up, follows to 20", playback(1).Level == 20, "%+v", playback(1))
		_, err = c.Screenshot()
		noErr("screenshot (fader at 20)", err)
		_, err = c.FaderMove(11, 50)
		check("fader 11 refused", errCode(err) == magicplug.ErrNotPermitted, "got %v", err)
	}

	if section("pulse") {
		restore()
		ev.reset()
		plugs, _ := c.Plugins()
		running := false
		for _, p := range plugs {
			if p.ID == "pulse" && p.Running {
				running = true
			}
		}
		check("pulse plugin running", running, "%+v", plugs)
		noErr("PB1 activate", c.PlaybackGo(1))
		pace()
		_ = c.PlaybackLevel(1, 80)
		pace()
		base := playback(1).Level
		noErr("PB2 go (@pulse 1 3)", c.PlaybackGo(2))
		lo, hi := 101, -1
		for i := 0; i < 20; i++ {
			time.Sleep(60 * time.Millisecond)
			l := playback(1).Level
			lo, hi = min(lo, l), max(hi, l)
		}
		check("PB1 level pulses", hi-lo >= 30 && lo >= 15, "range %d..%d", lo, hi)
		time.Sleep(2500 * time.Millisecond)
		check("PB1 level restored after pulse", playback(1).Level == base, "want %d, %+v", base, playback(1))
	}

	if section("plugins") {
		restore()
		noErr("restart pulse", c.PluginControl("pulse", "restart"))
		time.Sleep(800 * time.Millisecond)
		ok := false
		if ps, err := c.Plugins(); err == nil {
			for _, p := range ps {
				ok = ok || (p.ID == "pulse" && p.Running)
			}
		}
		check("pulse running after restart", ok, "")
		err := c.PluginControl("nope", "restart")
		check("unknown plugin refused", err != nil, "no error")
		noErr("reload plugins", c.ReloadPlugins())
		time.Sleep(1500 * time.Millisecond)
		n := 0
		if ps, err := c.Plugins(); err == nil {
			for _, p := range ps {
				if p.Running {
					n++
				}
			}
			check("all plugins running after reload", n == len(ps) && n > 0, "%+v", ps)
		}
	}
}

func exists(path string) bool { _, err := os.Stat(path); return err == nil }

// selftestPlugin is the throwaway plugin of the "plugins" section.
const selftestPlugin = `#!/usr/bin/python3 -I
import json, os, socket, sys, time
d = os.environ["MAGICPLUG_PLUGIN_DIR"]
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["MAGICPLUG_SOCKET"]); f = s.makefile("rw")
n = [0]; events = []
def call(m, p=None):
    n[0] += 1; f.write(json.dumps({"id": n[0], "method": m, "params": p or {}}) + "\n"); f.flush()
    while True:
        r = json.loads(f.readline())
        if "event" in r: events.append(r); continue
        if r.get("id") == n[0]: return r
def code(r): return r.get("error", {}).get("code", 0)
res = {}
res["hello"] = call("hello", {"plugin": "pretending-to-be-someone-else", "api": 1})["result"]
res["exec_get"] = "result" in call("exec.get", {"grid": 1})
res["exec_press"] = code(call("exec.press", {"grid": 1, "item": 46}))
res["command"] = code(call("command", {"cmd": "1A"}))
res["stop_other"] = code(call("plugins.stop", {"id": "apcmini"}))
res["settings"] = call("settings.get")["result"]["values"]
res["other_write"] = code(call("settings.set", {"values": {"mode": "c"}}))
call("subscribe", {"events": ["settings.changed"]})
open(os.path.join(d, "ready"), "w").close()
s.settimeout(5)
try:
    while not events: events.append(json.loads(f.readline()))
except Exception as e:
    pass
res["changed"] = events[0]["data"]["values"] if events else None
json.dump(res, open(os.path.join(d, "result.json"), "w"))
`
