// timeline: an example magicplug plugin with an external UI. It serves a "video editor" style timeline
// for a cue stack on internal timecode at http://127.0.0.1:<port>/ and adds "Open Timeline" to MagicQ's
// magicplug menu.
//
// The browser talks to this process only: GET /api/events is a Server-Sent Events stream of the MagicQ
// events the UI needs, POST /api/call runs one allowlisted magicplug method. MagicQ stays the source of
// truth; the UI re-reads the stack whenever MagicQ reports a change.
package main

import (
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"log"
	"net"
	"net/http"
	"os/exec"
	"strconv"
	"sync"

	"github.com/gapidobri/magicplug/go/magicplug"
)

//go:embed web
var webFS embed.FS

type config struct {
	Port int `json:"port"`
}

// Methods the browser may call. Everything else is refused, so the page can't do more than a timeline needs.
var allowed = map[string]bool{
	"playback.get": true, "timecode.get": true, "stack.steps": true, "stack.timecode.get": true, "stack.tracks": true,
	"stack.steps.timecode": true, "stack.steps.times": true, "stack.timecode.set": true,
	"playback.go": true, "playback.release": true,
	"playback.timecode.play": true, "playback.timecode.pause": true, "playback.timecode.set": true,
}

// Events forwarded to the browser (it filters by playback itself).
var forwarded = []string{"playback.timecode", "cue.go", "playback.released", "stack.changed", "cues.changed"}

type hub struct {
	mu      sync.Mutex
	clients map[chan []byte]bool
}

func (h *hub) add() chan []byte {
	ch := make(chan []byte, 256)
	h.mu.Lock()
	h.clients[ch] = true
	h.mu.Unlock()
	return ch
}

func (h *hub) remove(ch chan []byte) {
	h.mu.Lock()
	delete(h.clients, ch)
	h.mu.Unlock()
}

func (h *hub) send(event string, data json.RawMessage) {
	msg, _ := json.Marshal(map[string]any{"event": event, "data": data})
	h.mu.Lock()
	defer h.mu.Unlock()
	for ch := range h.clients {
		select {
		case ch <- msg:
		default: // a slow tab drops events rather than blocking MagicQ's stream; it resyncs on the next change
		}
	}
}

func main() {
	c, err := magicplug.Dial("timeline")
	if err != nil {
		log.Fatal(err)
	}
	cfg := config{Port: 8470}
	if err := c.Settings(&cfg); err != nil {
		log.Printf("settings: %v (using port %d)", err, cfg.Port)
	}

	h := &hub{clients: map[chan []byte]bool{}}
	for _, ev := range forwarded {
		ev := ev
		if err := c.On(ev, func(d json.RawMessage) { h.send(ev, d) }); err != nil {
			log.Fatalf("subscribe %s: %v", ev, err)
		}
	}

	ln, err := net.Listen("tcp", "127.0.0.1:"+strconv.Itoa(cfg.Port))
	if err != nil {
		c.Log("timeline: can't listen on port %d: %v", cfg.Port, err)
		log.Fatal(err)
	}
	addr := ln.Addr().String()
	url := "http://" + addr + "/"

	if err := c.AddMenuItem("open", "Open Timeline", func() {
		if err := exec.Command("open", url).Run(); err != nil {
			log.Printf("open %s: %v", url, err)
		}
	}); err != nil {
		log.Printf("menu: %v", err)
	}

	static, _ := fs.Sub(webFS, "web")
	mux := http.NewServeMux()
	mux.Handle("/", http.FileServer(http.FS(static)))
	mux.HandleFunc("/api/events", func(w http.ResponseWriter, r *http.Request) {
		fl, ok := w.(http.Flusher)
		if !ok {
			http.Error(w, "streaming unsupported", http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "text/event-stream")
		w.Header().Set("Cache-Control", "no-cache")
		ch := h.add()
		defer h.remove(ch)
		fmt.Fprint(w, ": connected\n\n")
		fl.Flush()
		for {
			select {
			case <-r.Context().Done():
				return
			case msg := <-ch:
				fmt.Fprintf(w, "data: %s\n\n", msg)
				fl.Flush()
			}
		}
	})
	mux.HandleFunc("/api/call", func(w http.ResponseWriter, r *http.Request) {
		// The custom header makes browsers preflight cross-origin requests, which we never approve: only
		// this page (same origin) can call.
		if r.Method != http.MethodPost || r.Header.Get("X-Timeline") != "1" {
			http.Error(w, "forbidden", http.StatusForbidden)
			return
		}
		var req struct {
			Method string          `json:"method"`
			Params json.RawMessage `json:"params"`
		}
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil || !allowed[req.Method] {
			http.Error(w, "method not allowed", http.StatusBadRequest)
			return
		}
		var params any
		if len(req.Params) > 0 {
			params = req.Params
		}
		var result json.RawMessage
		w.Header().Set("Content-Type", "application/json")
		if err := c.Call(req.Method, params, &result); err != nil {
			msg := err.Error()
			var me *magicplug.Error
			if errors.As(err, &me) {
				msg = me.Message
			}
			w.WriteHeader(http.StatusBadRequest)
			json.NewEncoder(w).Encode(map[string]string{"error": msg})
			return
		}
		if len(result) == 0 {
			result = json.RawMessage("{}")
		}
		w.Write(result)
	})

	// Only answer requests addressed to us by IP (no DNS-rebinding through some other host name).
	guard := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Host != addr && r.Host != "localhost:"+strconv.Itoa(cfg.Port) {
			http.Error(w, "forbidden host", http.StatusForbidden)
			return
		}
		mux.ServeHTTP(w, r)
	})

	log.Printf("timeline on %s", url)
	c.Log("timeline: open %s (or magicplug → Open Timeline)", url)
	go func() { log.Fatal(http.Serve(ln, guard)) }()
	log.Println(c.Wait())
}
