// MagicQ Plugin Manager: installs magicplug (core + launcher) for MagicQ and manages plugins.
// Works with MagicQ closed (files) and live while it runs (socket). See docs/MANAGER.md.
package main

import (
	"embed"
	"log"

	"github.com/wailsapp/wails/v2"
	"github.com/wailsapp/wails/v2/pkg/options"
	"github.com/wailsapp/wails/v2/pkg/options/assetserver"
	"github.com/wailsapp/wails/v2/pkg/options/mac"
)

//go:embed all:frontend/dist
var assets embed.FS

func main() {
	app := NewApp()
	err := wails.Run(&options.App{
		Title:            "MagicQ Plugin Manager",
		Width:            1040,
		Height:           720,
		MinWidth:         820,
		MinHeight:        560,
		AssetServer:      &assetserver.Options{Assets: assets},
		BackgroundColour: &options.RGBA{R: 22, G: 23, B: 26, A: 255},
		OnStartup:        app.startup,
		OnShutdown:       app.shutdown,
		Bind:             []interface{}{app},
		// MagicQ's menu runs `open -n -b dev.magicplug.manager --args --settings <id>`: the
		// running Manager gets the args and comes to the front.
		SingleInstanceLock: &options.SingleInstanceLock{
			UniqueId:               "dev.magicplug.manager",
			OnSecondInstanceLaunch: app.secondInstance,
		},
		Mac: &mac.Options{
			TitleBar:   mac.TitleBarHiddenInset(),
			Appearance: mac.NSAppearanceNameDarkAqua,
			About:      &mac.AboutInfo{Title: "MagicQ Plugin Manager", Message: "Plugins for ChamSys MagicQ.\nUnofficial: not made by or affiliated with ChamSys. MagicQ is a trademark of ChamSys Ltd."},
		},
	})
	if err != nil {
		log.Fatal(err)
	}
}
