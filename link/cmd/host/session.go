package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"time"

	strict "github.com/go-json-experiment/json"
	"github.com/phenome/tailremote/link/internal/direct"
	"github.com/phenome/tailremote/link/internal/wire"
)

// stream is owned exclusively by desktop after the paired response.
// One reader and one writer may run concurrently. Close interrupts both.
type stream interface {
	Read() ([]byte, error)
	Send(wire.Record) error
	SendTerminal(wire.Record) error
	Close() error
}

func session(parent context.Context, c net.Conn, display string, control bool) error {
	ctx, cancel := context.WithTimeout(parent, time.Hour)
	defer cancel()
	ends, _ := ctx.Deadline()
	c.SetWriteDeadline(time.Now().Add(5 * time.Second))
	if wire.Control(fmt.Sprintf(`{"t":"paired","ends":%d}`, ends.Unix())).Write(c) != nil {
		return errors.New("Pairing response write failed.")
	}
	return desktop(ctx, direct.Open(ctx, c, control, protocol.bridge), display, control)
}

func desktop(parent context.Context, path stream, display string, control bool) error {
	ctx, cancel := context.WithCancel(parent)
	defer cancel()

	incoming := make(chan string)
	go func() {
		defer close(incoming)
		for {
			b, err := path.Read()
			if err != nil {
				return
			}
			select {
			case incoming <- string(b):
			case <-ctx.Done():
				return
			}
		}
	}()
	report := func(code string) error {
		body, _ := json.Marshal(map[string]string{"t": "error", "code": code})
		// Input has already been revoked. Bound notification even if the
		// transport is blocked, then let Close interrupt the writer.
		result := make(chan error, 1)
		go func() { result <- path.SendTerminal(wire.Control(string(body))) }()
		select {
		case err := <-result:
			if err != nil {
				return fmt.Errorf("Desktop error (%s). Error response write failed.", code)
			}
		case <-ctx.Done():
			return fmt.Errorf("Desktop error (%s).", code)
		case <-time.After(1500 * time.Millisecond):
			return fmt.Errorf("Desktop error (%s). Error response write failed.", code)
		}
		// Give the browser time to receive the terminal error and close.
		// Closing Tailcat immediately can discard a successful final write.
		deadline := time.After(time.Second)
		for {
			select {
			case _, ok := <-incoming:
				if ok {
					continue
				}
			case <-ctx.Done():
			case <-deadline:
			}
			return fmt.Errorf("Desktop error (%s).", code)
		}
	}
	w, err := launch(ctx, display, control)
	if err != nil {
		defer path.Close()
		return report("worker_failed")
	}
	defer func() {
		cancel()
		w.input.Close()
		path.Close()
		w.stop()
	}()
	// Exactly one write in flight. Never wait on a video send in the input loop.
	sent := make(chan error, 1)
	busy := false
	write := func(r wire.Record) {
		busy = true
		go func() {
			if ctx.Err() == nil && !w.revoked.Load() {
				sent <- path.Send(r)
			} else {
				sent <- nil
			}
		}()
	}
	fail := func(code string) error {
		w.input.Close()
		if busy && !protocol.bridge {
			return fmt.Errorf("Desktop error (%s).", code)
		}
		if busy {
			// Only the current record may finish. Never drain queued video
			// or append a control record after a failed or partial write.
			select {
			case err := <-sent:
				if err == nil {
					return report(code)
				}
			case <-ctx.Done():
			case <-time.After(200 * time.Millisecond):
			}
			return fmt.Errorf("Desktop error (%s).", code)
		}
		return report(code)
	}
	tick := time.NewTicker(5 * time.Second)
	defer tick.Stop()
	timeout := time.NewTimer(20 * time.Second)
	defer timeout.Stop()
	startup := time.NewTimer(12 * time.Second)
	defer startup.Stop()
	started := w.started
	ready, ping := false, false
	var lastID uint32
	var pending bool
	var count int
	window := time.Now()
	for {
		select {
		case code := <-w.failed:
			return fail(code)
		default:
		}
		if ctx.Err() != nil {
			return nil
		}
		var frames <-chan wire.Record
		var needIDR <-chan struct{}
		if ready && !busy && ping {
			write(wire.Control(`{"t":"ping"}`))
			ping = false
		}
		if ready && !busy {
			frames = w.frames
			needIDR = w.needIDR
		}
		select {
		case <-ctx.Done():
			return nil
		case code := <-w.failed:
			return fail(code)
		case <-startup.C:
			return fail("startup_timeout")
		case hello := <-started:
			startup.Stop()
			started = nil
			ready = true
			write(hello)
		case <-needIDR:
			// Wait for the previous write before asking for a recovery frame.
			w.input.SetWriteDeadline(time.Now().Add(time.Second))
			if wire.Control(`{"t":"idr"}`).Write(w.input) != nil {
				return fail("write_failed")
			}
		case r := <-frames:
			if protocol.bridge && r.Kind == wire.JSON {
				var result struct {
					ID uint32 `json:"id"`
					T  string `json:"t"`
				}
				if strict.Unmarshal(r.Body, &result) != nil {
					return fail("protocol_failed")
				}
				if result.T == "result" {
					if !pending || result.ID != lastID {
						return fail("protocol_failed")
					}
					pending = false
				}
			}
			write(r)
		case err := <-sent:
			if err != nil {
				return errors.New("Connection write failed.")
			}
			busy = false
		case <-tick.C:
			ping = true
		case <-timeout.C:
			return errors.New("Connection timed out.")
		case msg, ok := <-incoming:
			if !ok {
				return errors.New("Connection read failed.")
			}
			if time.Since(window) >= time.Second {
				window = time.Now()
				count = 0
			}
			count++
			if count > 500 {
				return fail("protocol_failed")
			}
			switch msg {
			case "":
				if !protocol.bridge {
					return fail("protocol_failed")
				}
				w.input.SetWriteDeadline(time.Now().Add(time.Second))
				if wire.Control(`{"t":"reset"}`).Write(w.input) != nil {
					return fail("write_failed")
				}
			case `{"t":"bye"}`:
				return nil
			case `{"t":"pong"}`:
				timeout.Reset(20 * time.Second)
			default:
				if !ready {
					return fail("protocol_failed")
				}
				if w.revoked.Load() {
					return fail(<-w.failed)
				}
				if protocol.bridge {
					body, id, code := bridgeCommand(msg, control)
					if code != "" {
						return fail(code)
					}
					if id != 0 {
						if pending || id <= lastID {
							return fail("protocol_failed")
						}
						lastID, pending = id, true
					}
					msg = body
				} else if code := validate(msg, control); code != "" {
					return fail(code)
				}
				w.input.SetWriteDeadline(time.Now().Add(time.Second))
				if wire.WriteControl(w.input, []byte(msg)) != nil {
					return fail("write_failed")
				}
			}
		}
	}
}
