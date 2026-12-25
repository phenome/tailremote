package main

import (
	"errors"
	"flag"
	"fmt"
	"strconv"
)

type grants uint8

const (
	controlGrant grants = 1 << iota
	audioGrant
	clipGrant
	fileGrant
	fullAccess = controlGrant | audioGrant | clipGrant | fileGrant
)

func (g grants) has(bit grants) bool { return g&bit == bit }

func registerGrants(f *flag.FlagSet, bridge bool) *grants {
	var enabled, disabled grants
	add := func(name, help string, bits grants) {
		f.BoolFunc(name, help, func(raw string) error {
			yes, err := strconv.ParseBool(raw)
			if err != nil {
				return err
			}
			if yes {
				enabled |= bits
			} else {
				disabled |= bits
			}
			if enabled&disabled != 0 {
				return errors.New("conflicting permissions")
			}
			return nil
		})
	}
	add("control", "allow keyboard and pointer across the login", controlGrant)
	if bridge {
		add("audio", "share system sound across the login, including other apps even with --display", audioGrant)
		add("clipboard", "read and replace the login clipboard, including passwords and secrets even with --display", clipGrant)
		add("files", "receive persistent files and share explicitly offered files", fileGrant)
		add("full-access", "enable control, audio, clipboard and files", fullAccess)
	}
	return &enabled
}

func (g grants) description() string {
	state := func(bit grants) string {
		if g.has(bit) {
			return "on"
		}
		return "off"
	}
	return fmt.Sprintf("Keyboard and pointer %s · Sound %s · Clipboard %s · Files %s\nA display pin limits the picture only. Control, sound and clipboard apply across the login. Sound includes other apps. Clipboard may contain passwords. Files can persist.", state(controlGrant), state(audioGrant), state(clipGrant), state(fileGrant))
}
