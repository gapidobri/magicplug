// clearbutton: first magicplug plugin. Adds "Clear Programmer (Go)" to MagicQ's
// magicplug menu and logs which MagicQ window is in front.
//
//	go run ./plugins/clearbutton      (from the go/ directory, with MagicQ running)
package main

import (
	"encoding/json"
	"log"

	"github.com/gapidobri/magicplug/go/magicplug"
)

func main() {
	c, err := magicplug.Dial("clearbutton")
	if err != nil {
		log.Fatal(err)
	}
	log.Printf("connected: MagicQ %s, magicplug %s, native: %s", c.Hello.MagicQ, c.Hello.Magicplug, c.Hello.Native)

	err = c.AddMenuItem("clear", "Clear Programmer (Go)", func() {
		if err := c.ClearProgrammer(); err != nil {
			log.Printf("clear failed: %v", err)
			return
		}
		log.Print("programmer cleared")
		c.Log("cleared the programmer from Go")
	})
	if err != nil {
		log.Fatal(err)
	}

	c.On("window.front", func(d json.RawMessage) {
		var w struct{ Name string }
		json.Unmarshal(d, &w)
		log.Printf("front window: %s", w.Name)
	})

	log.Print("running; use magicplug → Clear Programmer (Go) in MagicQ. Ctrl+C to quit.")
	log.Println(c.Wait())
}
