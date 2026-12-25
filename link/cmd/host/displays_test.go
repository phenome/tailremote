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

func TestMalformedDisplayCommands(t *testing.T) {
	for _, body := range []string{
		`"create","body":{"width":640,"height":480,"hiDPI":false,"displayID":null}`,
		`"create","body":{"width":640,"height":480,"hiDPI":1}`,
		`"create","body":{"width":640,"height":480,"hiDPI":false,"control":true}`,
		`"mode","body":{"displayID":"owned","width":640.5,"height":480,"hiDPI":false}`,
		`"remove","body":{"displayID":"owned\u0000other"}`,
		`"remove","body":{"displayID":"one","displayID":"two"}`,
	} {
		if _, _, code := bridgeCommand(`{"t":"rpc","id":2,"op":`+body+"}", true); code != "protocol_failed" {
			t.Fatalf("malformed display operation accepted: %s", body)
		}
	}
}
