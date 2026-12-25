package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"os"
	"sync/atomic"
	"time"

	strict "github.com/go-json-experiment/json"
	"github.com/phenome/tailremote/link/internal/direct"
	"github.com/phenome/tailremote/link/internal/wire"
	"golang.org/x/sys/unix"
	"golang.org/x/time/rate"
)

// stream is owned exclusively by desktop after the paired response.
// One reader and one writer may run concurrently. Close interrupts both.
type stream interface {
	Read() ([]byte, error)
	Send(wire.Record) error
	SendTerminal(wire.Record) error
	Close() error
}

func session(parent context.Context, c net.Conn, display string, g grants) error {
	control := g.has(controlGrant)
	ctx, cancel := context.WithTimeout(parent, time.Hour)
	defer cancel()
	ends, _ := ctx.Deadline()
	c.SetWriteDeadline(time.Now().Add(5 * time.Second))
	if wire.Control(fmt.Sprintf(`{"t":"paired","ends":%d}`, ends.Unix())).Write(c) != nil {
		return errors.New("Pairing response write failed.")
	}
	return desktop(ctx, direct.Open(ctx, c, control, protocol.bridge), display, g)
}

// The adjacent Linux worker timestamps sound on CLOCK_MONOTONIC. Check at
// dequeue so the 120 ms lifetime includes the native queue and worker pipe.
func freshAudio(ptsUs int64) bool {
	var ts unix.Timespec
	if unix.ClockGettime(unix.CLOCK_MONOTONIC, &ts) != nil {
		return false
	}
	age := ts.Nano()/1000 - ptsUs
	return age >= -40000 && age < 120000
}

func desktop(parent context.Context, path stream, display string, g grants) error {
	control := g.has(controlGrant)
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
	w, err := launch(ctx, display, g)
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
	// Keep the path reader interruptible during large worker pipe writes.
	type command struct {
		body  string
		route uint64
	}
	var route atomic.Uint64
	route.Store(1)
	commands := make(chan command, 32)
	pipeFailed := make(chan struct{})
	go func() {
		for {
			select {
			case <-ctx.Done():
				return
			case cmd := <-commands:
				// Only display RPCs are reconciled across routes. Never replay
				// buffered input or auxiliary commands on a fresh selection.
				if cmd.route != 0 && cmd.route != route.Load() {
					continue
				}
				msg := cmd.body
				w.input.SetWriteDeadline(time.Now().Add(time.Second))
				if wire.WriteControl(w.input, []byte(msg)) != nil {
					close(pipeFailed)
					return
				}
			}
		}
	}()
	queue := func(msg string, scoped bool) bool {
		cmd := command{body: msg}
		if scoped {
			cmd.route = route.Load()
		}
		select {
		case commands <- cmd:
			return true
		default:
			return false
		}
	}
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
		if code == "version_mismatch" {
			fmt.Fprintln(os.Stderr, "Launcher and host versions differ. Use both files from the same package.")
		}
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
	var op string
	var epoch, presented, audioID uint32
	pressure, _ := path.(interface{ AuxReady() bool })
	var negotiated bool
	bulk := rate.NewLimiter(128, 8)
	probes := rate.NewLimiter(10, 4)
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
		var frames, aux <-chan wire.Record
		var retry <-chan time.Time
		var needIDR <-chan struct{}
		if ready && !busy && ping {
			write(wire.Control(`{"t":"ping"}`))
			ping = false
		}
		if ready && !busy {
			frames = w.frames
			if g&^controlGrant != 0 && pressure != nil && !pressure.AuxReady() {
				retry = time.After(10 * time.Millisecond)
			} else {
				aux = w.aux
			}
			needIDR = w.needIDR
		}
		select {
		case <-ctx.Done():
			return nil
		case code := <-w.failed:
			return fail(code)
		case <-pipeFailed:
			return fail("write_failed")
		case <-startup.C:
			return fail("startup_timeout")
		case hello := <-started:
			startup.Stop()
			started = nil
			ready = true
			write(hello)
		case <-needIDR:
			// Wait for the previous write before asking for a recovery frame.
			if !queue(`{"t":"idr"}`, true) {
				return fail("write_failed")
			}
		case <-retry:
			continue
		case r := <-aux:
			var a struct {
				Epoch uint32 `json:"epoch"`
				ID    uint32 `json:"id"`
				Op    string `json:"op"`
				Body  struct {
					PTS int64 `json:"ptsUs"`
				} `json:"body"`
			}
			if strict.Unmarshal(r.Body, &a) != nil {
				return fail("protocol_failed")
			}
			if a.Epoch == presented && (a.Op != "packet" || a.ID == audioID && freshAudio(a.Body.PTS)) {
				write(r)
			}
		case r := <-frames:
			if protocol.bridge && r.Kind == wire.JSON {
				var result struct {
					ID     uint32 `json:"id"`
					T      string `json:"t"`
					Status int    `json:"status"`
					Epoch  uint32 `json:"epoch"`
					Body   struct {
						Epoch uint32 `json:"epoch"`
					} `json:"body"`
				}
				if strict.Unmarshal(r.Body, &result) != nil {
					return fail("protocol_failed")
				}
				if result.T == "result" {
					if !pending || result.ID != lastID {
						return fail("protocol_failed")
					}
					pending = false
					if op == "status" && result.Status == 200 {
						if !validStatus(r.Body, g) {
							return fail("version_mismatch")
						}
						negotiated = true
					}
					if op == "select" && result.Status == 200 {
						epoch = result.Body.Epoch
					}
				} else if result.T == "sync" {
					epoch = result.Epoch
				} else if result.T == "display_lost" {
					epoch, presented = 0, 0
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
				epoch, presented = 0, 0
				route.Add(1)
				if !queue(`{"t":"reset"}`, false) {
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
				scoped := false
				if protocol.bridge {
					var head struct {
						T     string `json:"t"`
						Op    string `json:"op"`
						Epoch uint32 `json:"epoch"`
					}
					if len(msg) > maxAuxRecord || strict.Unmarshal([]byte(msg), &head) != nil {
						return fail("protocol_failed")
					}
					if head.T == "aux" {
						a, ok := parseAux([]byte(msg), false)
						if !ok || !negotiated {
							return fail("protocol_failed")
						}
						if a.Epoch != presented {
							continue
						}
						if !a.allowed(g) {
							select {
							case w.aux <- a.denial():
							default:
								return fail("protocol_failed")
							}
							continue
						}
						if a.Lane == "audio" {
							if a.Op == "start" {
								audioID = a.ID
							} else if a.ID == audioID {
								audioID = 0
							}
						}
						if (a.Op == "chunk" || a.Op == "ack") && !bulk.Allow() || a.Lane == "probe" && !probes.Allow() {
							return fail("protocol_failed")
						}
						if !queue(msg, true) {
							return fail("write_failed")
						}
						continue
					}
					body, id, code := bridgeCommand(msg, control)
					if code != "" {
						return fail(code)
					}
					if head.T == "presented" && head.Epoch == epoch {
						presented = epoch
					}
					if id != 0 {
						op = head.Op
						if op == "select" || op == "stop" {
							epoch, presented = 0, 0
						}
						if pending || id <= lastID {
							return fail("protocol_failed")
						}
						lastID, pending = id, true
					}
					scoped = id == 0
					msg = body
				} else if code := validate(msg, control); code != "" {
					return fail(code)
				}
				if !queue(msg, scoped) {
					return fail("write_failed")
				}
			}
		}
	}
}
