package main

import (
	"context"
	"crypto/subtle"
	"encoding/base64"
	"errors"
	"net"
	"sync/atomic"
	"time"

	"github.com/go-json-experiment/json"
	"github.com/phenome/tailremote/link/internal/wire"
	"golang.org/x/time/rate"
)

func authorized(c net.Conn, code [32]byte) bool {
	b, err := wire.ReadControl(c, 512)
	if err != nil {
		return false
	}
	var msg struct {
		T string `json:"t"`
		V int    `json:"v"`
		K string `json:"k"`
	}
	if json.Unmarshal(b, &msg, json.RejectUnknownMembers(true)) != nil || msg.T != "hello" || msg.V != 1 || len(msg.K) != 43 {
		return false
	}
	input, err := base64.RawURLEncoding.Strict().DecodeString(msg.K)
	return err == nil && subtle.ConstantTimeCompare(input, code[:]) == 1
}

func admit(parent context.Context, ln net.Listener, expires time.Time, code [32]byte) (net.Conn, error) {
	ctx, cancel := context.WithDeadline(parent, expires)
	defer cancel()
	defer ln.Close()
	slots := make(chan struct{}, 4)
	attempts := rate.NewLimiter(rate.Every(2*time.Second), 6)
	winner := make(chan net.Conn)
	var claimed atomic.Bool
	failed := make(chan struct{})
	go func() {
		for {
			c, err := ln.Accept()
			if err != nil {
				close(failed)
				return
			}
			select {
			case slots <- struct{}{}:
			default:
				c.Close()
				continue
			}
			go func() {
				defer func() { <-slots }()
				c.SetDeadline(time.Now().Add(5 * time.Second))
				ok := authorized(c, code)
				allowed := attempts.Allow()
				if time.Now().Before(expires) && allowed && ok && claimed.CompareAndSwap(false, true) {
					c.SetDeadline(time.Time{})
					select {
					case winner <- c:
						return
					case <-ctx.Done():
					}
				} else {
					reason := "denied"
					if !time.Now().Before(expires) {
						reason = "expired"
					}
					wire.WriteControl(c, []byte(`{"t":"error","code":"`+reason+`"}`))
				}
				c.Close()
			}()
		}
	}()
	select {
	case c := <-winner:
		return c, nil
	case <-ctx.Done():
		if parent.Err() != nil {
			return nil, parent.Err()
		}
		return nil, errors.New("Link expired. Create a new link.")
	case <-failed:
		return nil, errors.New("Pairing unavailable.")
	}
}
