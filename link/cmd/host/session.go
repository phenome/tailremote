package main

import (
	"context"
	"errors"
	"fmt"
	"net"
	"time"

	"github.com/phenome/tailremote/link/internal/wire"
)

// session owns the single authenticated bootstrap stream. A future desktop
// transport must tie its own lifetime to this context and the local grant.
func session(parent context.Context, c net.Conn, display string, control bool) error {
	ctx, cancel := context.WithTimeout(parent, time.Hour)
	defer cancel()
	ends, _ := ctx.Deadline()
	send := func(s string) error {
		c.SetWriteDeadline(time.Now().Add(5 * time.Second))
		return wire.WriteControl(c, []byte(s))
	}
	lost := errors.New("Connection lost.")
	if send(fmt.Sprintf(`{"t":"paired","ends":%d}`, ends.Unix())) != nil {
		return lost
	}
	incoming := make(chan string)
	go func() {
		defer close(incoming)
		for {
			b, err := wire.ReadControl(c, wire.MaxJSON)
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
	tick := time.NewTicker(5 * time.Second)
	defer tick.Stop()
	timeout := time.NewTimer(20 * time.Second)
	defer timeout.Stop()
	for {
		select {
		case <-ctx.Done():
			return nil
		case <-tick.C:
			if send(`{"t":"ping"}`) != nil {
				return lost
			}
		case <-timeout.C:
			return lost
		case msg := <-incoming:
			switch msg {
			case `{"t":"bye"}`:
				return nil
			case `{"t":"pong"}`:
				timeout.Reset(20 * time.Second)
			default:
				return lost
			}
		}
	}
}
