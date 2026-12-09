// Package magicplug is the Go client for the magicplug plugin server running inside MagicQ.
//
//	c, err := magicplug.Dial("my-plugin")
//	c.AddMenuItem("clr", "Clear Programmer", func() { c.ClearProgrammer() })
//	c.On("window.front", func(d json.RawMessage) { ... })
//	c.Wait()
//
// Protocol: docs/PROTOCOL.md (Unix socket, one JSON object per line).
package magicplug

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"os"
	"path/filepath"
	"sync"
)

const APIVersion = 1

// Error is an error returned by the server.
type Error struct {
	Code    int    `json:"code"`
	Message string `json:"message"`
}

func (e *Error) Error() string { return fmt.Sprintf("magicplug error %d: %s", e.Code, e.Message) }

// Server error codes.
const (
	ErrUnavailable      = 10 // binding not available on this MagicQ build
	ErrDisabledByMagicQ = 11 // MagicQ's remote protocol is off (e.g. no Wing on MagicQ PC)
	ErrRateLimited      = 12
	ErrNotPermitted     = 13
)

// Hello is the server's handshake reply.
type Hello struct {
	API       int      `json:"api"`
	Magicplug string   `json:"magicplug"`
	MagicQ    string   `json:"magicq"`
	Native    string   `json:"native"`
	Methods   []string `json:"methods"`
	Events    []string `json:"events"`
}

type message struct {
	ID     *uint64         `json:"id,omitempty"`
	Result json.RawMessage `json:"result,omitempty"`
	Error  *Error          `json:"error,omitempty"`
	Event  string          `json:"event,omitempty"`
	Data   json.RawMessage `json:"data,omitempty"`
}

type Client struct {
	Hello Hello

	conn    net.Conn
	wmu     sync.Mutex
	mu      sync.Mutex
	nextID  uint64
	pending map[uint64]chan message
	on      map[string][]func(json.RawMessage)
	menu    map[string]func()
	done    chan struct{}
	err     error
}

// SocketPath returns $MAGICPLUG_SOCKET or the default socket location.
func SocketPath() string {
	if p := os.Getenv("MAGICPLUG_SOCKET"); p != "" {
		return p
	}
	home, _ := os.UserHomeDir()
	return filepath.Join(home, "Library", "Application Support", "magicplug", "magicplug.sock")
}

// Dial connects to MagicQ and performs the hello handshake as plugin `name`.
func Dial(name string) (*Client, error) {
	conn, err := net.Dial("unix", SocketPath())
	if err != nil {
		return nil, fmt.Errorf("connect to MagicQ (is it running with magicplug?): %w", err)
	}
	c := &Client{
		conn:    conn,
		pending: map[uint64]chan message{},
		on:      map[string][]func(json.RawMessage){},
		menu:    map[string]func(){},
		done:    make(chan struct{}),
	}
	go c.readLoop()
	if err := c.Call("hello", map[string]any{"plugin": name, "api": APIVersion}, &c.Hello); err != nil {
		conn.Close()
		return nil, err
	}
	return c, nil
}

// Call sends a request and waits for its result (decoded into result if non-nil).
func (c *Client) Call(method string, params any, result any) error {
	c.mu.Lock()
	if c.err != nil {
		c.mu.Unlock()
		return c.err
	}
	c.nextID++
	id := c.nextID
	ch := make(chan message, 1)
	c.pending[id] = ch
	c.mu.Unlock()

	line, err := json.Marshal(map[string]any{"id": id, "method": method, "params": params})
	if err != nil {
		return err
	}
	c.wmu.Lock()
	_, err = c.conn.Write(append(line, '\n'))
	c.wmu.Unlock()
	if err != nil {
		return err
	}
	select {
	case m := <-ch:
		if m.Error != nil {
			return m.Error
		}
		if result != nil && len(m.Result) > 0 {
			return json.Unmarshal(m.Result, result)
		}
		return nil
	case <-c.done:
		return c.err
	}
}

// Command runs a ChamSys Remote Protocol string (e.g. "1A", "4,50I").
// Returns an *Error with code ErrDisabledByMagicQ when MagicQ doesn't allow it.
func (c *Client) Command(cmd string) error { return c.Call("command", map[string]any{"cmd": cmd}, nil) }

// ClearProgrammer clears MagicQ's programmer (undoable, like the CLEAR key).
func (c *Client) ClearProgrammer() error { return c.Call("programmer.clear", nil, nil) }

// PatchedHeads returns the head numbers (as shown in Patch) that exist in the loaded show.
func (c *Client) PatchedHeads() ([]int, error) {
	var r struct{ Heads []int }
	err := c.Call("patch.heads", nil, &r)
	return r.Heads, err
}

// SelectHeads adds heads from..to (inclusive) to the selection. Returns how many exist.
func (c *Client) SelectHeads(from, to int) (int, error) {
	var r struct{ Matched int }
	err := c.Call("selection.add", map[string]any{"from": from, "to": to}, &r)
	return r.Matched, err
}

// DeselectHeads removes heads from..to (inclusive) from the selection.
func (c *Client) DeselectHeads(from, to int) (int, error) {
	var r struct{ Matched int }
	err := c.Call("selection.remove", map[string]any{"from": from, "to": to}, &r)
	return r.Matched, err
}

// ClearSelection deselects all heads.
func (c *Client) ClearSelection() error { return c.Call("selection.clear", nil, nil) }

// SelectGroup selects group g (1..5000).
func (c *Client) SelectGroup(g int) error {
	return c.Call("selection.group", map[string]any{"group": g}, nil)
}

// SetIntensity sets the intensity (0..100 %) of the selected heads, using MagicQ's default time.
func (c *Client) SetIntensity(percent float64) error {
	return c.Call("programmer.intensity", map[string]any{"level": percent}, nil)
}

// SetIntensityFade is SetIntensity with an explicit fade time in seconds.
func (c *Client) SetIntensityFade(percent, fadeSec float64) error {
	return c.Call("programmer.intensity", map[string]any{"level": percent, "fade": fadeSec}, nil)
}

// SetAttribute sets raw attribute attr (0..63) to value (0..255) on the selected heads.
func (c *Client) SetAttribute(attr, value int) error {
	return c.Call("programmer.attribute", map[string]any{"attr": attr, "value": value}, nil)
}

// SetAttributeFade is SetAttribute with an explicit fade time in seconds.
func (c *Client) SetAttributeFade(attr, value int, fadeSec float64) error {
	return c.Call("programmer.attribute", map[string]any{"attr": attr, "value": value, "fade": fadeSec}, nil)
}

// Log writes a line to magicplug's log, tagged with this plugin's name.
func (c *Client) Log(format string, args ...any) error {
	return c.Call("log", map[string]any{"msg": fmt.Sprintf(format, args...)}, nil)
}

// On registers a handler for a server event and subscribes to it.
// Handlers run on their own goroutine and may call back into the client.
func (c *Client) On(event string, fn func(json.RawMessage)) error {
	c.mu.Lock()
	c.on[event] = append(c.on[event], fn)
	c.mu.Unlock()
	return c.Call("subscribe", map[string]any{"events": []string{event}}, nil)
}

// AddMenuItem adds an item to MagicQ's "magicplug" menu. It is removed when the plugin disconnects.
func (c *Client) AddMenuItem(id, title string, fn func()) error {
	c.mu.Lock()
	c.menu[id] = fn
	c.mu.Unlock()
	return c.Call("menu.add", map[string]any{"id": id, "title": title}, nil)
}

// Wait blocks until the connection to MagicQ closes (e.g. MagicQ quits).
func (c *Client) Wait() error {
	<-c.done
	return c.err
}

func (c *Client) Close() error { return c.conn.Close() }

func (c *Client) readLoop() {
	sc := bufio.NewScanner(c.conn)
	sc.Buffer(make([]byte, 64*1024), 4*1024*1024)
	for sc.Scan() {
		var m message
		if json.Unmarshal(sc.Bytes(), &m) != nil {
			continue
		}
		switch {
		case m.ID != nil:
			c.mu.Lock()
			ch := c.pending[*m.ID]
			delete(c.pending, *m.ID)
			c.mu.Unlock()
			if ch != nil {
				ch <- m
			}
		case m.Event == "menu.triggered":
			var d struct{ ID string }
			json.Unmarshal(m.Data, &d)
			c.mu.Lock()
			fn := c.menu[d.ID]
			c.mu.Unlock()
			if fn != nil {
				go fn()
			}
		case m.Event != "":
			c.mu.Lock()
			hs := append([]func(json.RawMessage){}, c.on[m.Event]...)
			c.mu.Unlock()
			for _, h := range hs {
				go h(m.Data)
			}
		}
	}
	c.mu.Lock()
	c.err = sc.Err()
	if c.err == nil {
		c.err = errors.New("connection to MagicQ closed")
	}
	c.mu.Unlock()
	close(c.done)
}
