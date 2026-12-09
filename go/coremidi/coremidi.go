//go:build darwin

// Package coremidi is a minimal CoreMIDI binding: list ports, receive and send raw MIDI bytes,
// and create virtual ports (for testing without hardware). Input handlers run on CoreMIDI's
// thread and must not block.
package coremidi

/*
#cgo CFLAGS: -Wno-deprecated-declarations
#cgo LDFLAGS: -framework CoreMIDI -framework CoreFoundation
#include "coremidi.h"
#include <stdlib.h>
*/
import "C"

import (
	"fmt"
	"runtime"
	"strings"
	"sync"
	"unsafe"
)

// Endpoint is a MIDI source (input) or destination (output).
type Endpoint struct {
	ref  C.MIDIEndpointRef
	Name string
}

var (
	initOnce sync.Once
	initErr  error

	hmu      sync.Mutex
	handlers = map[uintptr]func([]byte){}
	nextID   uintptr
)

func start() error {
	initOnce.Do(func() {
		done := make(chan error)
		go func() {
			runtime.LockOSThread()
			if s := C.mpInit(); s != 0 {
				done <- fmt.Errorf("coremidi: client: OSStatus %d", int(s))
				return
			}
			done <- nil
			C.mpRunLoop()
		}()
		initErr = <-done
	})
	return initErr
}

//export goMIDIInput
func goMIDIInput(id C.uintptr_t, data *C.uchar, n C.int) {
	b := C.GoBytes(unsafe.Pointer(data), n)
	hmu.Lock()
	h := handlers[uintptr(id)]
	hmu.Unlock()
	if h != nil {
		h(b)
	}
}

func addHandler(fn func([]byte)) uintptr {
	hmu.Lock()
	defer hmu.Unlock()
	nextID++
	handlers[nextID] = fn
	return nextID
}

func removeHandler(id uintptr) {
	hmu.Lock()
	delete(handlers, id)
	hmu.Unlock()
}

func endpoint(ref C.MIDIEndpointRef) Endpoint {
	e := Endpoint{ref: ref}
	if s := C.mpName(ref); s != nil {
		e.Name = C.GoString(s)
		C.free(unsafe.Pointer(s))
	}
	return e
}

// Sources lists the online MIDI inputs (devices sending to us).
func Sources() ([]Endpoint, error) {
	if err := start(); err != nil {
		return nil, err
	}
	var out []Endpoint
	for i := C.ItemCount(0); i < C.MIDIGetNumberOfSources(); i++ {
		if r := C.MIDIGetSource(i); r != 0 && C.mpOffline(r) == 0 {
			out = append(out, endpoint(r))
		}
	}
	return out, nil
}

// Destinations lists the online MIDI outputs (devices we can send to).
func Destinations() ([]Endpoint, error) {
	if err := start(); err != nil {
		return nil, err
	}
	var out []Endpoint
	for i := C.ItemCount(0); i < C.MIDIGetNumberOfDestinations(); i++ {
		if r := C.MIDIGetDestination(i); r != 0 && C.mpOffline(r) == 0 {
			out = append(out, endpoint(r))
		}
	}
	return out, nil
}

// Find returns the endpoint whose name contains match (case-insensitive), preferring one that
// also contains prefer.
func Find(list []Endpoint, match, prefer string) (Endpoint, bool) {
	var found []Endpoint
	for _, e := range list {
		if strings.Contains(strings.ToLower(e.Name), strings.ToLower(match)) {
			found = append(found, e)
		}
	}
	for _, e := range found {
		if prefer != "" && strings.Contains(strings.ToLower(e.Name), strings.ToLower(prefer)) {
			return e, true
		}
	}
	if len(found) > 0 {
		return found[0], true
	}
	return Endpoint{}, false
}

// Same reports whether a and b are the same CoreMIDI endpoint.
func (e Endpoint) Same(o Endpoint) bool { return e.ref == o.ref }

// Listen delivers everything source sends to fn until stop is called.
func Listen(source Endpoint, fn func([]byte)) (stop func(), err error) {
	if err := start(); err != nil {
		return nil, err
	}
	id := addHandler(fn)
	if s := C.mpConnect(source.ref, C.uintptr_t(id)); s != 0 {
		removeHandler(id)
		return nil, fmt.Errorf("coremidi: connect %q: OSStatus %d", source.Name, int(s))
	}
	return func() { C.mpDisconnect(source.ref); removeHandler(id) }, nil
}

// Send sends complete MIDI messages (one or more, no running status) to dest.
func Send(dest Endpoint, msgs []byte) error {
	if len(msgs) == 0 {
		return nil
	}
	if err := start(); err != nil {
		return err
	}
	if s := C.mpSend(dest.ref, (*C.uchar)(unsafe.Pointer(&msgs[0])), C.int(len(msgs))); s != 0 {
		return fmt.Errorf("coremidi: send to %q: OSStatus %d", dest.Name, int(s))
	}
	return nil
}

// Virtual is a virtual device other apps see as a MIDI source and destination with the given name.
type Virtual struct {
	src, dst C.MIDIEndpointRef
	id       uintptr
}

// NewVirtual creates a virtual device; fn receives what other apps send to it.
func NewVirtual(name string, fn func([]byte)) (*Virtual, error) {
	if err := start(); err != nil {
		return nil, err
	}
	cs := C.CString(name)
	defer C.free(unsafe.Pointer(cs))
	v := &Virtual{id: addHandler(fn)}
	if s := C.mpVirtualSource(cs, &v.src); s != 0 {
		return nil, fmt.Errorf("coremidi: virtual source: OSStatus %d", int(s))
	}
	if s := C.mpVirtualDestination(cs, C.uintptr_t(v.id), &v.dst); s != 0 {
		C.mpDispose(v.src)
		return nil, fmt.Errorf("coremidi: virtual destination: OSStatus %d", int(s))
	}
	return v, nil
}

// Send makes the virtual device emit msgs to everyone listening to it.
func (v *Virtual) Send(msgs []byte) error {
	if len(msgs) == 0 {
		return nil
	}
	if s := C.mpReceived(v.src, (*C.uchar)(unsafe.Pointer(&msgs[0])), C.int(len(msgs))); s != 0 {
		return fmt.Errorf("coremidi: virtual send: OSStatus %d", int(s))
	}
	return nil
}

// Close removes the virtual device.
func (v *Virtual) Close() {
	C.mpDispose(v.src)
	C.mpDispose(v.dst)
	removeHandler(v.id)
}

// Parse splits raw MIDI bytes into channel messages (running status supported; SysEx and
// realtime bytes are skipped) and calls fn for each.
func Parse(b []byte, fn func(status, d1, d2 byte)) {
	var st byte
	var data [2]byte
	n := 0
	for _, x := range b {
		switch {
		case x >= 0xF8: // realtime, may appear anywhere
			continue
		case x >= 0xF0: // SysEx / system common: ignore until the next status byte
			st, n = 0, 0
		case x&0x80 != 0:
			st, n = x, 0
		case st != 0:
			data[n] = x
			n++
			need := 2
			if k := st & 0xF0; k == 0xC0 || k == 0xD0 {
				need = 1
			}
			if n == need {
				fn(st, data[0], data[need-1])
				n = 0
			}
		}
	}
}
