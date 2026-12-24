package main

import (
	"context"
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
	started chan struct{}
	failed  chan string
	revoked atomic.Bool
}

func launch(ctx context.Context, display string, control bool) (*worker, error) {
	exe, err := os.Executable()
	if err != nil {
		return nil, err
	}
	cmd := exec.Command(filepath.Join(filepath.Dir(exe), "tailremote-capture"), "--display", display)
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
	w := &worker{cmd: cmd, input: in.(*os.File), frames: make(chan wire.Record, 2), started: make(chan struct{}), failed: make(chan string, 1)}
	go func() {
		ready := false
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
					if m.T == "started" && !ready {
						ready = true
						close(w.started)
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
			if !ready {
				w.revoke("protocol_failed")
				return
			}
			// Keep the pipe draining to observe revocation even during a blocked send.
			select {
			case w.frames <- r:
			default:
				w.revoke("write_failed")
				return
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
	timer := time.AfterFunc(2*time.Second, func() { w.cmd.Process.Kill() })
	w.cmd.Wait()
	timer.Stop()
}
