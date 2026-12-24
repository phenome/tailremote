package main

import (
	"regexp"
	"slices"
	"strings"

	"github.com/go-json-experiment/json"
	"github.com/go-json-experiment/json/jsontext"
)

// Keep the named codes in sync with linux/src/tr_input_keyboard.c.
var keyPattern = regexp.MustCompile(`^(Key[A-Z]|(Digit|Numpad)[0-9]|F([1-9]|1[0-9]|2[0-4]))$`)
var namedKeys = strings.Fields(`
Escape Minus Equal Backspace Tab BracketLeft
BracketRight Enter ControlLeft Semicolon Quote Backquote
ShiftLeft Backslash IntlHash Comma Period Slash
ShiftRight NumpadMultiply AltLeft Space CapsLock NumLock
ScrollLock NumpadSubtract NumpadAdd NumpadDecimal IntlBackslash IntlRo
Convert KanaMode NonConvert NumpadEnter ControlRight NumpadDivide
PrintScreen AltRight Home ArrowUp PageUp ArrowLeft
ArrowRight End ArrowDown PageDown Insert Delete
AudioVolumeMute AudioVolumeDown AudioVolumeUp NumpadEqual Pause NumpadComma
Lang1 Lang2 IntlYen MetaLeft MetaRight ContextMenu
MediaTrackNext MediaPlayPause MediaTrackPrevious MediaStop
`)

func validate(msg string, control bool) string {
	const bad = "protocol_failed"
	var m map[string]jsontext.Value
	if len(msg) > 512 || json.Unmarshal([]byte(msg), &m) != nil {
		return bad
	}
	var t string
	if json.Unmarshal(m["t"], &t) != nil {
		return bad
	}
	integer := func(k string, min, max int) bool {
		var n int
		return m[k].Kind() == '0' && json.Unmarshal(m[k], &n) == nil && min <= n && n <= max
	}
	number := func(k string, min, max float64) bool {
		var n float64
		return m[k].Kind() == '0' && json.Unmarshal(m[k], &n) == nil && min <= n && n <= max
	}
	down := string(m["down"]) == "true" || string(m["down"]) == "false"
	switch t {
	case "idr":
		if len(m) == 1 {
			return ""
		}
	case "quality":
		if len(m) == 3 && integer("fps", 1, 60) && integer("bps", 100000, 50000000) {
			return ""
		}
	case "move", "wheel", "button", "key", "release":
		if !control {
			return "control_denied"
		}
		switch t {
		case "move":
			if len(m) == 3 && number("x", 0, 1) && number("y", 0, 1) {
				return ""
			}
		case "wheel":
			if len(m) == 3 && number("dx", -1000, 1000) && number("dy", -1000, 1000) {
				return ""
			}
		case "button":
			if len(m) == 3 && down && integer("button", 0, 4) {
				return ""
			}
		case "release":
			if len(m) == 1 {
				return ""
			}
		case "key":
			var key string
			if len(m) == 4 && down && integer("mods", 0, 15) && json.Unmarshal(m["code"], &key) == nil {
				if keyPattern.MatchString(key) || slices.Contains(namedKeys, key) {
					return ""
				}
			}
		}
	}
	return bad
}
