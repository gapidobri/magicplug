// myplugin: a starting point for a magicplug plugin (MagicQ on macOS).
//
// It adds a menu item, logs cues going on one playback and reads its settings, which the user
// edits in the MagicQ Plugin Manager. API: https://github.com/gapidobri/magicplug/blob/master/docs/PROTOCOL.md
package main

import (
	"encoding/json"
	"log"
	"os"
	"os/signal"
	"sync"
	"syscall"

	"github.com/gapidobri/magicplug/go/magicplug"
)

type config struct {
	Greeting string `json:"greeting"`
	Playback int    `json:"playback"`
}

func main() {
	log.SetFlags(0)
	log.SetPrefix("myplugin: ")
	// MagicQ starts the plugin and passes the socket in MAGICPLUG_SOCKET.
	c, err := magicplug.Dial("myplugin")
	if err != nil {
		log.Fatal(err)
	}

	var mu sync.Mutex
	cfg := config{Greeting: "Hello from MagicQ", Playback: 1}
	if err := c.Settings(&cfg); err != nil {
		log.Printf("settings: %v", err)
	}
	if err := c.OnSettingsChanged(func(raw json.RawMessage) {
		mu.Lock()
		defer mu.Unlock()
		if err := json.Unmarshal(raw, &cfg); err == nil {
			log.Printf("settings changed: %+v", cfg)
		}
	}); err != nil {
		log.Fatal(err)
	}

	// Menu item in MagicQ's magicplug menu (needs the "ui" permission).
	if err := c.AddMenuItem("hello", "Say Hello", func() {
		mu.Lock()
		g := cfg.Greeting
		mu.Unlock()
		_ = c.Log("%s", g)
	}); err != nil {
		log.Fatal(err)
	}

	// Events only read the show, so they need no permission.
	if err := c.OnCueGo(func(e magicplug.CueGo) {
		mu.Lock()
		pb := cfg.Playback
		mu.Unlock()
		if e.Playback == pb {
			log.Printf("PB%d went to cue %g %q", e.Playback, e.Cue, e.Text)
		}
	}); err != nil {
		log.Fatal(err)
	}

	sig := make(chan os.Signal, 1)
	signal.Notify(sig, syscall.SIGINT, syscall.SIGTERM)
	done := make(chan struct{})
	go func() { _ = c.Wait(); close(done) }()
	select { // MagicQ stops plugins with SIGTERM; exit 0 so it isn't counted as a crash
	case <-sig:
	case <-done:
	}
}
