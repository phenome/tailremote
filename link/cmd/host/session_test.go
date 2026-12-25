package main

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/phenome/tailremote/link/internal/wire"
)

// The relay accepts ready, then stalls on its first frame.
type slowRelay struct {
	frames   chan wire.Record
	closed   chan struct{}
	resume   chan struct{}
	commands chan []byte
	terminal chan struct{}
}

func (s *slowRelay) Read() ([]byte, error) {
	select {
	case <-s.closed:
		return nil, io.EOF
	case b := <-s.commands:
		return b, nil
	}
}
func (s *slowRelay) Close() error { close(s.closed); return nil }
func (s *slowRelay) SendTerminal(r wire.Record) error {
	if r.Kind == wire.JSON {
		var m struct{ T, Code string }
		if json.Unmarshal(r.Body, &m) == nil && m.T == "error" && m.Code == "session_locked" {
			s.terminal <- struct{}{}
		}
	}
	return nil
}
func (s *slowRelay) Send(r wire.Record) error {
	if r.Kind == wire.Video {
		select {
		case s.frames <- r:
		case <-s.closed:
			return io.ErrClosedPipe
		}
		select {
		case <-s.resume:
		case <-s.closed:
			return io.ErrClosedPipe
		}
	}
	return nil
}

// Re-execute the test binary at the public adjacent-worker boundary.
func TestMain(m *testing.M) {
	if len(os.Args) != 3 || os.Args[1] != "--display" {
		os.Exit(m.Run())
	}
	frame := func(sequence uint32, key byte) {
		body := make([]byte, 14)
		binary.BigEndian.PutUint32(body, sequence)
		body[12] = key
		if (wire.Record{Kind: wire.Video, Body: body}).Write(os.Stdout) != nil {
			os.Exit(1)
		}
	}
	expect := func(want string) {
		b, err := wire.ReadControl(os.Stdin, 512)
		if err != nil || string(b) != want {
			os.Exit(1)
		}
	}
	wire.Control(`{"t":"started"}`).Write(os.Stdout)
	frame(1, 1)
	// The test sends this only once frame 1 is in flight.
	expect(`{"t":"quality","fps":8,"bps":500000}`)
	for seq := uint32(2); seq <= 5; seq++ {
		frame(seq, 0)
	}
	if os.Args[2] != "resume" {
		wire.Control(`{"t":"error","code":"session_locked"}`).Write(os.Stdout)
		os.Exit(1)
	}
	expect(`{"t":"idr"}`)
	frame(6, 0)
	frame(7, 1)
	io.Copy(io.Discard, os.Stdin)
	os.Exit(0)
}

func TestSlowRelay(t *testing.T) {
	preview = "true"
	defer func() { preview = "" }()
	exe, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(filepath.Dir(exe), "tailremote-capture")
	if err := os.Link(exe, path); err != nil {
		t.Fatal(err)
	}
	defer os.Remove(path)
	for _, mode := range []string{"resume", "revoke", "draining"} {
		t.Run(mode, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(t.Context(), 3*time.Second)
			defer cancel()
			relay := &slowRelay{
				frames: make(chan wire.Record), closed: make(chan struct{}),
				resume: make(chan struct{}), commands: make(chan []byte, 1),
				terminal: make(chan struct{}, 1),
			}
			done := make(chan error, 1)
			go func() { done <- desktop(ctx, relay, mode, false) }()
			frame := func(seq uint32) {
				t.Helper()
				select {
				case r := <-relay.frames:
					if binary.BigEndian.Uint32(r.Body) != seq || r.Body[12] != 1 {
						t.Fatalf("expected IDR %d, got %v", seq, r.Body)
					}
				case err := <-done:
					t.Fatalf("early shutdown: %v", err)
				case <-ctx.Done():
					t.Fatal("frame timed out")
				}
			}
			frame(1)
			relay.commands <- []byte(`{"t":"quality","fps":8,"bps":500000}`)
			if mode == "draining" {
				// Finish the in-flight record just after the worker revokes.
				time.AfterFunc(50*time.Millisecond, func() { close(relay.resume) })
				select {
				case <-relay.terminal:
					cancel()
					<-done
				case err := <-done:
					t.Fatalf("no terminal record after video drained: %v", err)
				case <-ctx.Done():
					t.Fatal("missing terminal record")
				}
				return
			}
			if mode == "revoke" {
				select {
				case err := <-done:
					if err == nil || err.Error() != "Desktop error (session_locked)." {
						t.Fatalf("lost revocation: %v", err)
					}
				case <-time.After(time.Second):
					t.Fatal("blocked on relay during revocation")
				}
				return
			}
			time.Sleep(600 * time.Millisecond)
			close(relay.resume)
			frame(7)
			cancel()
			<-done
		})
	}
}
