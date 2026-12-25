package main

import "testing"

func TestDisplayCommands(t *testing.T) {
	for _, body := range []string{
		`"create","body":{"width":640,"height":480,"hiDPI":false}`,
		`"mode","body":{"displayID":"owned","width":720,"height":960,"hiDPI":true}`,
		`"remove","body":{"displayID":"owned"}`,
	} {
		msg := `{"t":"rpc","id":2,"op":` + body + "}"
		if got, id, code := bridgeCommand(msg, false); got != msg || id != 2 || code != "" {
			t.Fatalf("view-only display operation rejected: %s (%s)", body, code)
		}
	}
}
