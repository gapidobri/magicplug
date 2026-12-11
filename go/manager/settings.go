package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"time"

	"github.com/wailsapp/wails/v2/pkg/runtime"

	"github.com/gapidobri/magicplug/go/coremidi"
)

// SettingsView is a plugin's settings schema (manifest) with the current values.
type SettingsView struct {
	ID     string            `json:"id"`
	Name   string            `json:"name"`
	Schema []json.RawMessage `json:"schema"`
	Values map[string]any    `json:"values"`
	Live   bool              `json:"live"` // changes reach the running plugin right away
}

type settingSchema struct {
	Key     string          `json:"key"`
	Type    string          `json:"type"`
	Default any             `json:"default"`
	Min     *float64        `json:"min"`
	Max     *float64        `json:"max"`
	Options json.RawMessage `json:"options"`
}

func (a *App) settingsFile(id string) string { return filepath.Join(a.p.settings, id+".json") }

func (a *App) schemaOf(id string) ([]json.RawMessage, string, error) {
	if !validID.MatchString(id) {
		return nil, "", errors.New("invalid plugin id")
	}
	m, err := readManifest(filepath.Join(a.p.plugins, id))
	if err != nil {
		return nil, "", err
	}
	return m.Settings, m.Name, nil
}

// PluginSettings returns the schema and values (defaults filled in) of a plugin's settings.
func (a *App) PluginSettings(id string) (SettingsView, error) {
	schema, name, err := a.schemaOf(id)
	if err != nil {
		return SettingsView{}, err
	}
	v := SettingsView{ID: id, Name: name, Schema: schema, Values: map[string]any{}}
	if a.client() != nil {
		var r struct {
			Values map[string]any `json:"values"`
		}
		if err := a.call("settings.get", map[string]any{"plugin": id}, &r); err == nil {
			v.Values, v.Live = r.Values, true
			return v, nil
		}
	}
	stored := map[string]any{}
	if b, err := os.ReadFile(a.settingsFile(id)); err == nil {
		_ = json.Unmarshal(b, &stored)
	}
	for _, raw := range schema {
		var s settingSchema
		_ = json.Unmarshal(raw, &s)
		val, ok := stored[s.Key]
		if ok {
			if _, err := validateSetting(s, val); err != nil {
				ok = false
			}
		}
		if !ok {
			val = s.Default
		}
		v.Values[s.Key] = val
	}
	return v, nil
}

// SetPluginSettings saves changed values (nil = back to default). With MagicQ running the core
// validates, saves and tells the plugin; otherwise the file is written for the next start.
func (a *App) SetPluginSettings(id string, values map[string]any) (SettingsView, error) {
	schema, _, err := a.schemaOf(id)
	if err != nil {
		return SettingsView{}, err
	}
	if a.client() != nil {
		if err := a.call("settings.set", map[string]any{"plugin": id, "values": values}, nil); err != nil {
			return SettingsView{}, err
		}
		return a.PluginSettings(id)
	}
	byKey := map[string]settingSchema{}
	for _, raw := range schema {
		var s settingSchema
		_ = json.Unmarshal(raw, &s)
		byKey[s.Key] = s
	}
	stored := map[string]any{}
	if b, err := os.ReadFile(a.settingsFile(id)); err == nil {
		_ = json.Unmarshal(b, &stored)
	}
	for k, val := range values {
		s, ok := byKey[k]
		if !ok {
			return SettingsView{}, fmt.Errorf("%s: no such setting", k)
		}
		if val == nil {
			delete(stored, k)
			continue
		}
		if _, err := validateSetting(s, val); err != nil {
			return SettingsView{}, err
		}
		stored[k] = val
	}
	b, _ := json.MarshalIndent(stored, "", "    ")
	if err := os.MkdirAll(a.p.settings, 0o755); err != nil {
		return SettingsView{}, err
	}
	tmp := a.settingsFile(id) + ".tmp"
	if err := os.WriteFile(tmp, b, 0o644); err != nil {
		return SettingsView{}, err
	}
	if err := os.Rename(tmp, a.settingsFile(id)); err != nil {
		return SettingsView{}, err
	}
	return a.PluginSettings(id)
}

// validateSetting: the same rules as the core (src/plugins.cpp validate()).
func validateSetting(s settingSchema, v any) (any, error) {
	bad := func(why string) (any, error) { return nil, fmt.Errorf("%s: %s", s.Key, why) }
	switch s.Type {
	case "toggle":
		if _, ok := v.(bool); !ok {
			return bad("must be true or false")
		}
	case "number", "playback", "exec-grid":
		f, ok := v.(float64)
		if !ok {
			return bad("must be a number")
		}
		lo, hi := math.Inf(-1), math.Inf(1)
		if s.Min != nil {
			lo = *s.Min
		}
		if s.Max != nil {
			hi = *s.Max
		}
		if s.Type == "playback" {
			lo, hi = math.Max(lo, 1), math.Min(hi, 10)
		}
		if s.Type == "exec-grid" {
			lo, hi = math.Max(lo, 1), math.Min(hi, 100)
		}
		if s.Type != "number" && f != math.Floor(f) {
			return bad("must be a whole number")
		}
		if f < lo || f > hi {
			return bad(fmt.Sprintf("must be %g..%g", lo, hi))
		}
	case "choice":
		var opts []any
		_ = json.Unmarshal(s.Options, &opts)
		for _, o := range opts {
			if m, ok := o.(map[string]any); ok {
				o = m["value"]
			}
			if o == v {
				return v, nil
			}
		}
		return bad("not one of the options")
	default: // text, file, midi-input, midi-output, audio-input
		str, ok := v.(string)
		if !ok {
			return bad("must be text")
		}
		if len(str) > 4096 {
			return bad("too long")
		}
	}
	return v, nil
}

// Choice is one entry of a picker.
type Choice struct {
	Value any    `json:"value"`
	Label string `json:"label"`
}

// SettingChoices lists what a device/MagicQ picker offers: midi-input, midi-output, audio-input,
// playback, exec-grid.
func (a *App) SettingChoices(kind string) ([]Choice, error) {
	switch kind {
	case "midi-input", "midi-output":
		list := coremidi.Sources
		if kind == "midi-output" {
			list = coremidi.Destinations
		}
		eps, err := list()
		if err != nil {
			return nil, err
		}
		out := []Choice{}
		seen := map[string]bool{}
		for _, e := range eps {
			if !seen[e.Name] {
				seen[e.Name] = true
				out = append(out, Choice{e.Name, e.Name})
			}
		}
		sort.Slice(out, func(i, j int) bool { return out[i].Label < out[j].Label })
		return out, nil
	case "audio-input":
		return audioInputs()
	case "playback":
		out := make([]Choice, 0, 10)
		info := map[int]string{}
		if c := a.client(); c != nil {
			var r struct {
				Playbacks []struct {
					Playback, Cues int
					Text           string
					Active         bool
				}
			}
			if a.call("playback.get", nil, &r) == nil {
				for _, p := range r.Playbacks {
					s := fmt.Sprintf("%d cue", p.Cues)
					if p.Cues != 1 {
						s += "s"
					}
					if p.Text != "" {
						s += ", " + p.Text
					}
					info[p.Playback] = s
				}
			}
		}
		for pb := 1; pb <= 10; pb++ {
			label := fmt.Sprintf("Playback %d", pb)
			if s := info[pb]; s != "" {
				label += " (" + s + ")"
			}
			out = append(out, Choice{pb, label})
		}
		return out, nil
	case "exec-grid":
		out := []Choice{}
		if a.client() != nil {
			for g := 1; g <= 100; g++ {
				var r struct {
					Exists     bool
					Name       string
					Cols, Rows int
					Items      []json.RawMessage
				}
				if a.call("exec.get", map[string]any{"grid": g}, &r) != nil || !r.Exists {
					continue
				}
				label := fmt.Sprintf("Exec page %d", g)
				if r.Name != "" {
					label += " — " + r.Name
				}
				label += fmt.Sprintf(" (%d items)", len(r.Items))
				out = append(out, Choice{g, label})
			}
		}
		return out, nil
	}
	return nil, fmt.Errorf("no list for %q", kind)
}

// audioInputs lists audio devices with inputs (system_profiler: slow-ish, only on demand).
func audioInputs() ([]Choice, error) {
	cmd := exec.Command("/usr/sbin/system_profiler", "-json", "SPAudioDataType")
	done := make(chan struct{})
	var out []byte
	var err error
	go func() { out, err = cmd.Output(); close(done) }()
	select {
	case <-done:
	case <-time.After(15 * time.Second):
		_ = cmd.Process.Kill()
		return nil, errors.New("listing audio devices timed out")
	}
	if err != nil {
		return nil, err
	}
	var r struct {
		SPAudioDataType []struct {
			Items []map[string]any `json:"_items"`
		}
	}
	if err := json.Unmarshal(out, &r); err != nil {
		return nil, err
	}
	res := []Choice{}
	for _, d := range r.SPAudioDataType {
		for _, it := range d.Items {
			name, _ := it["_name"].(string)
			if _, ok := it["coreaudio_device_input"]; ok && name != "" {
				res = append(res, Choice{name, name})
			}
		}
	}
	return res, nil
}

// ChooseFile picks a file for a "file" setting.
func (a *App) ChooseFile(title string) (string, error) {
	return runtime.OpenFileDialog(a.ctx, runtime.OpenDialogOptions{Title: title})
}
