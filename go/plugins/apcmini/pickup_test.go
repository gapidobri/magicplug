package main

import (
	"testing"
	"time"
)

func TestPickup(t *testing.T) {
	t0 := time.Unix(0, 0)
	at := func(ms int) time.Time { return t0.Add(time.Duration(ms) * time.Millisecond) }
	var p pickup
	p.reset(50)
	if p.moved(10, at(0)) || p.moved(30, at(10)) {
		t.Fatal("followed below the level")
	}
	if !p.moved(60, at(20)) { // passed 50
		t.Fatal("did not catch when passing the level")
	}
	p.levelChanged(30, at(100)) // our own echo (old value) while moving
	if !p.caught {
		t.Fatal("dropped on own echo")
	}
	p.levelChanged(60, at(200))
	p.levelChanged(90, at(1000)) // moved on screen
	if p.caught || p.moved(62, at(1100)) {
		t.Fatal("still following after an outside change")
	}
	if !p.moved(89, at(1200)) { // within tolerance of 90
		t.Fatal("did not catch near the level")
	}

	var q pickup
	q.reset(0)
	if !q.moved(1, at(0)) {
		t.Fatal("level 0, fader at bottom: should follow")
	}
	var r pickup
	r.reset(40)
	if r.moved(80, at(0)) { // first report, far away, no previous position
		t.Fatal("caught on first far report")
	}
	if !r.moved(20, at(10)) {
		t.Fatal("did not catch when passing downward")
	}
}
