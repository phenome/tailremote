package main

import (
	"context"
	"encoding/base64"
	"flag"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/phenome/tailremote/link/internal/wire"
	"golang.org/x/sys/unix"
)

func TestPrivateGrants(t *testing.T) {
	for args, want := range map[string]grants{"": 0, "control": controlGrant, "audio": audioGrant, "clipboard": clipGrant, "files": fileGrant, "full-access": 15} {
		f := flag.NewFlagSet("", flag.ContinueOnError)
		g := registerGrants(f, true)
		if args != "" {
			if err := f.Parse([]string{"--" + args}); err != nil {
				t.Fatal(err)
			}
		}
		if *g != want {
			t.Fatalf("%s = %d", args, *g)
		}
	}
	f := flag.NewFlagSet("", flag.ContinueOnError)
	registerGrants(f, false)
	if f.Lookup("audio") != nil || f.Lookup("full-access") != nil {
		t.Fatal("legacy advertised auxiliary grants")
	}
}

func TestAuxBoundary(t *testing.T) {
	const start = `{"t":"aux","epoch":7,"lane":"audio","id":1,"op":"start","body":{}}`
	if a, ok := parseAux([]byte(start), false); !ok || a.allowed(controlGrant) || !a.allowed(audioGrant) {
		t.Fatal("incorrect audio permission")
	}
	for _, s := range []string{
		start[:len(start)-1] + `,"id":2}`,
		`{"t":"aux","epoch":7,"lane":"file","id":1,"op":"commit","body":{}}`,
		`{"t":"aux","epoch":7,"lane":"audio","id":1,"op":"packet","body":{}}`,
		`{"t":"aux","epoch":7,"lane":"clip","id":0,"op":"get","body":{}}`,
		`{"t":"aux","epoch":7,"lane":"clip","id":1,"op":"chunk","body":{"offset":0,"data":"AB=="}}`,
	} {
		if _, ok := parseAux([]byte(s), false); ok {
			t.Fatal("accepted malformed or reversed request")
		}
	}
	if _, ok := parseAux([]byte(start), true); ok {
		t.Fatal("accepted viewer request from worker")
	}
}

func TestWorkerNegotiation(t *testing.T) {
	const old = `{"t":"bridge","v":2,"control":false,"pinned":true}`
	if got := greeting(old, true, 0); got != old {
		t.Fatal("lost legacy bridge")
	}
	if greeting(old, true, audioGrant) != "" {
		t.Fatal("old worker accepted new grant")
	}
	if greeting(old[:len(old)-1]+`,"aux":1,"mask":2}`, true, audioGrant) != old {
		t.Fatal("private handshake leaked")
	}
	if !validStatus([]byte(`{"body":{"aux":{"v":1,"audio":true,"clipboard":false,"files":false}}}`), audioGrant) {
		t.Fatal("wrong grant")
	}
	for _, raw := range []string{`{"body":{}}`, `{"body":{"aux":{"v":1,"audio":true}}}`, `{"body":{"aux":{"v":1,"audio":true,"clipboard":true,"files":false}}}`} {
		if validStatus([]byte(raw), audioGrant) {
			t.Fatal("accepted inconsistent status")
		}
	}
}

type auxRelay struct {
	*slowRelay
	records chan string
}

func (r *auxRelay) Send(m wire.Record) error {
	if string(m.Body) == soundReply {
		// Keep the route live but hold the writer past the packet lifetime.
		time.Sleep(250 * time.Millisecond)
	}
	r.records <- string(m.Body)
	return nil
}

const (
	statusRequest    = `{"t":"rpc","id":1,"op":"status"}`
	selectRequest    = `{"t":"rpc","id":2,"op":"select","body":{"displayID":"test"}}`
	presentedRequest = `{"t":"presented","epoch":7}`
	soundRequest     = `{"t":"aux","lane":"audio","epoch":7,"id":1,"op":"start","body":{}}`
	soundReply       = `{"t":"aux","lane":"audio","epoch":7,"id":1,"op":"ready","body":{}}`
)

func runAuxWorker() {
	wire.Control(`{"t":"bridge","v":2,"control":false,"pinned":false,"aux":1,"mask":2}`).Write(os.Stdout)
	for _, step := range [][2]string{
		{statusRequest, `{"t":"result","id":1,"status":200,"body":{"displays":[],"aux":{"v":1,"audio":true,"clipboard":false,"files":false}}}`},
		{selectRequest, `{"t":"result","id":2,"status":200,"body":{"epoch":7,"displayID":"test","sessionID":"desktop"}}`},
		{presentedRequest, ""},
		{soundRequest, soundReply},
		{`{"t":"reset"}`, ""},
		{`{"t":"sync","nonce":1}`, `{"t":"sync","nonce":1,"epoch":8,"displayID":"test"}`},
	} {
		b, err := wire.ReadControl(os.Stdin, 1024)
		if err != nil || string(b) != step[0] {
			os.Exit(1)
		}
		if step[1] != "" {
			wire.Control(step[1]).Write(os.Stdout)
			if step[1] == soundReply {
				for seq := 1; seq <= 2; seq++ {
					var ts unix.Timespec
					if unix.ClockGettime(unix.CLOCK_MONOTONIC, &ts) != nil {
						os.Exit(1)
					}
					wire.Control(fmt.Sprintf(`{"t":"aux","lane":"audio","epoch":7,"id":1,"op":"packet","body":{"seq":%d,"ptsUs":%d,"data":"AA=="}}`, seq, ts.Nano()/1000)).Write(os.Stdout)
					if seq == 1 {
						time.Sleep(350 * time.Millisecond)
					}
				}
			}
		}
	}
	io.Copy(io.Discard, os.Stdin)
}

func TestAuxSession(t *testing.T) {
	exe, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	host := filepath.Join(filepath.Dir(exe), "tailremote-host")
	if err := os.Link(exe, host); err != nil {
		t.Fatal(err)
	}
	defer os.Remove(host)
	ctx, cancel := context.WithTimeout(t.Context(), 5*time.Second)
	r := &auxRelay{&slowRelay{closed: make(chan struct{}), commands: make(chan []byte, 12)}, make(chan string, 12)}
	done := make(chan error, 1)
	go func() { done <- desktop(ctx, r, "", audioGrant) }()
	defer func() { cancel(); <-done }()
	send := func(s string) { r.commands <- []byte(s) }
	expect := func(want string) {
		t.Helper()
		select {
		case got := <-r.records:
			if !strings.Contains(got, want) {
				t.Fatal("unexpected desktop reply")
			}
		case <-ctx.Done():
			t.Fatal("missing desktop reply")
		}
	}
	expect(`{"t":"bridge","v":2,"control":false,"pinned":false}`)
	send(statusRequest)
	expect(`"audio":true`)
	send(selectRequest)
	expect(`"epoch":7`)
	send(soundRequest) // no presentation yet
	send(presentedRequest)
	send(`{"t":"aux","lane":"clip","epoch":7,"id":1,"op":"get","body":{}}`)
	expect("Clipboard not permitted")
	send(soundRequest)
	expect(soundReply)
	expect(`"seq":2`) // the first queued packet expired on this subscription
	send("")
	send(soundRequest) // stale
	send(`{"t":"sync","nonce":1}`)
	expect(`"epoch":8`)
}

func TestAuxBounds(t *testing.T) {
	for _, n := range []int{8192, 8193} {
		data := base64.StdEncoding.EncodeToString(make([]byte, n))
		raw := `{"t":"aux","epoch":7,"lane":"clip","id":1,"op":"chunk","body":{"offset":0,"data":"` + data + `"}}`
		for _, host := range []bool{false, true} {
			if _, ok := parseAux([]byte(raw), host); ok != (n == 8192) {
				t.Fatal("wrong chunk bound")
			}
		}
		if _, ok := parseAux([]byte(raw+strings.Repeat(" ", 12289-len(raw))), false); ok {
			t.Fatal("oversized aux")
		}
	}
	status := `{"t":"rpc","id":1,"op":"status"}`
	if _, _, code := bridgeCommand(status+strings.Repeat(" ", 1025-len(status)), false); code != "protocol_failed" {
		t.Fatal("RPC limit widened")
	}
	for mask := grants(0); mask <= fullAccess; mask++ {
		f := flag.NewFlagSet("", flag.ContinueOnError)
		got := registerGrants(f, true)
		for i, name := range []string{"control", "audio", "clipboard", "files"} {
			if mask&(1<<i) != 0 {
				if err := f.Set(name, "true"); err != nil {
					t.Fatal(err)
				}
			}
		}
		if *got != mask {
			t.Fatal("independent grants changed")
		}
	}
}

func TestWorkerStartupFailure(t *testing.T) {
	exe, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	host := filepath.Join(filepath.Dir(exe), "tailremote-host")
	if err := os.WriteFile(host, []byte("#!/bin/sh\ncat \"$GREETING\"\n"), 0700); err != nil {
		t.Fatal(err)
	}
	defer os.Remove(host)
	path := filepath.Join(t.TempDir(), "greeting")
	t.Setenv("GREETING", path)
	for _, tc := range []struct{ body, want string }{
		{"", "read_failed"},
		{"truncated", "read_failed"},
		{`{"t":"bridge","v":1}`, "version_mismatch"},
		{`{"t":"error","code":"session_failed"}`, "session_failed"},
	} {
		var buf strings.Builder
		if tc.body == "truncated" {
			buf.WriteString("\x00\x00\x00\x20\x01{")
		} else if tc.body != "" {
			if err := wire.Control(tc.body).Write(&buf); err != nil {
				t.Fatal(err)
			}
		}
		if err := os.WriteFile(path, []byte(buf.String()), 0600); err != nil {
			t.Fatal(err)
		}
		for _, g := range []grants{0, controlGrant, audioGrant, clipGrant, fileGrant, fullAccess} {
			w, err := launch(t.Context(), "", g)
			if err != nil {
				t.Fatal(err)
			}
			got := <-w.failed
			w.stop()
			if got != tc.want {
				t.Errorf("grant %d, startup %q: got %s, want %s", g, tc.body, got, tc.want)
			}
		}
	}
}
