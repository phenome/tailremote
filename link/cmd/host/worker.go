package main

import (
	"context"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"sync/atomic"
	"time"

	"github.com/go-json-experiment/json"
	"github.com/phenome/tailremote/link/internal/wire"
)

type worker struct {
	cmd     *exec.Cmd
	input   *os.File
	frames  chan wire.Record
	needIDR chan struct{}
	started chan wire.Record
	failed  chan string
	revoked atomic.Bool
}

func launch(ctx context.Context, display string, control bool) (*worker, error) {
	exe, err := os.Executable()
	if err != nil {
		return nil, err
	}
	cmd := exec.Command(filepath.Join(filepath.Dir(exe), protocol.executable), protocol.args...)
	if display != "" {
		cmd.Args = append(cmd.Args, "--display", display)
	}
	if control {
		cmd.Args = append(cmd.Args, "--control")
	}
	cmd.Stderr = os.Stderr
	in, err := cmd.StdinPipe()
	if err != nil {
		return nil, err
	}
	out, err := cmd.StdoutPipe()
	if err != nil {
		in.Close()
		return nil, err
	}
	if err = cmd.Start(); err != nil {
		return nil, err
	}
	w := &worker{
		cmd: cmd, input: in.(*os.File),
		frames: make(chan wire.Record, protocol.capacity), needIDR: make(chan struct{}, 1),
		started: make(chan wire.Record, 1), failed: make(chan string, 1),
	}
	go func() {
		ready, waiting := false, false
		for {
			r, err := wire.ReadDesktop(out)
			if err != nil {
				w.revoke("read_failed")
				return
			}
			if ctx.Err() != nil {
				return
			}
			if r.Kind == wire.JSON {
				var m struct {
					T    string `json:"t"`
					Code string `json:"code"`
				}
				if json.Unmarshal(r.Body, &m) == nil {
					if protocol.bridge && m.T == "bridge" && !ready && string(r.Body) == fmt.Sprintf(`{"t":"bridge","v":2,"control":%t,"pinned":%t}`, control, display != "") {
						ready = true
						w.started <- r
						continue
					}
					if protocol.bridge && ready && (m.T == "result" || m.T == "sync" || m.T == "display_lost") {
						select {
						case w.frames <- r:
						default:
							w.revoke("protocol_failed")
							return
						}
						continue
					}
					if !protocol.bridge && m.T == "started" && !ready {
						ready = true
						w.started <- wire.Control(fmt.Sprintf(`{"t":"ready","control":%t}`, control))
						continue
					}
					if m.T == "error" && m.Code != "" {
						w.revoke(m.Code)
						return
					}
				}
				w.revoke("protocol_failed")
				return
			}
			if !ready || len(r.Body) <= protocol.keyOffset+1 {
				w.revoke("protocol_failed")
				return
			}
			// Never block the reader behind a send. Once a frame is lost,
			// discard its dependent deltas until a new IDR arrives.
			key := r.Body[protocol.keyOffset]&1 != 0
			if waiting && !key {
				continue
			}
			if len(w.frames) < protocol.videoLimit {
				w.frames <- r
				waiting = false
				continue
			}
			if !protocol.bridge {
				// Only preview queues contain exclusively video. Replace
				// a stale frame with an IDR if the writer is still busy.
				select {
				case <-w.frames:
				default:
				}
				if key {
					w.frames <- r
					waiting = false
					continue
				}
			}
			waiting = true
			select {
			case w.needIDR <- struct{}{}:
			default:
			}

		}
	}()
	return w, nil
}

func (w *worker) revoke(code string) {
	w.revoked.Store(true)
	w.failed <- code
	w.input.Close()
}

func (w *worker) stop() {
	timer := time.AfterFunc(12*time.Second, func() {
		if w.cmd.Process.Kill() == nil && protocol.bridge {
			fmt.Fprintln(os.Stderr, "Could not remove virtual display. Host cleanup timed out.")
		}
	})
	w.cmd.Wait()
	timer.Stop()
}
