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
	cmd := exec.Command(filepath.Join(filepath.Dir(exe), "tailremote-host"), "--tailcat-stdio")
	if preview == "true" {
		cmd = exec.Command(filepath.Join(filepath.Dir(exe), "tailremote-capture"))
	}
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
	capacity := 1
	if preview != "true" {
		capacity = 6
	}
	w := &worker{
		cmd: cmd, input: in.(*os.File),
		frames: make(chan wire.Record, capacity), needIDR: make(chan struct{}, 1),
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
					if preview != "true" && m.T == "bridge" && !ready && string(r.Body) == fmt.Sprintf(`{"t":"bridge","v":2,"control":%t,"pinned":%t}`, control, display != "") {
						ready = true
						w.started <- r
						continue
					}
					if preview != "true" && ready && (m.T == "result" || m.T == "sync" || m.T == "display_lost") {
						select {
						case w.frames <- r:
						default:
							w.revoke("protocol_failed")
							return
						}
						continue
					}
					if preview == "true" && m.T == "started" && !ready {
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
			if !ready || (preview != "true" && len(r.Body) <= 17) {
				w.revoke("protocol_failed")
				return
			}
			// Never block the reader behind a send. Once a frame is lost,
			// discard its dependent deltas until a new IDR arrives.
			if preview != "true" {
				// Reserve room for RPC replies, even behind a stalled video write.
				key := r.Body[16]&1 != 0
				if waiting && !key {
					continue
				}
				if len(w.frames) >= 2 {
					waiting = true
					select {
					case w.needIDR <- struct{}{}:
					default:
					}
					continue
				}
				w.frames <- r
				waiting = false
				continue
			}
			key := r.Body[12]&1 != 0
			if waiting && !key {
				continue
			}
			select {
			case w.frames <- r:
				waiting = false
			default:
				// The writer may have just taken the queued frame.
				select {
				case <-w.frames:
				default:
				}
				if key {
					w.frames <- r
					waiting = false
					continue
				}
				waiting = true
				select {
				case w.needIDR <- struct{}{}:
				default:
				}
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
		if w.cmd.Process.Kill() == nil && preview != "true" {
			fmt.Fprintln(os.Stderr, "Could not remove virtual display. Host cleanup timed out.")
		}
	})
	w.cmd.Wait()
	timer.Stop()
}
