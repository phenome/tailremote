// The browser half of the bridge: HTTP requests to one Tailcat address.
package main

import (
	"bufio"
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"io"
	"log"
	"net"
	"net/http"
	"strings"
	"sync"
	"sync/atomic"
	"syscall/js"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/types/key"
	"tailscale.com/types/logger"
)

type tunnel struct {
	addr tailcat.Addr
	key  key.NodePrivate // the host knows this page by it
	http *http.Client
	mu   sync.Mutex
	cl   *tailcat.Client
	sent atomic.Int32 // requests with a large body, such as files
	got  atomic.Int64 // when data last moved, in nanoseconds since start
}

var start = time.Now() // unlike the time of day, this never jumps

// conn notes that the host is there, for other connections which still wait.
type conn struct {
	net.Conn
	t *tunnel
}

func (c conn) Read(b []byte) (int, error) {
	n, err := c.Conn.Read(b)
	if n > 0 {
		c.t.got.Store(int64(time.Since(start)))
	}
	return n, err
}

func (c conn) Write(b []byte) (int, error) { // waits for the host once its buffer is full
	n, err := c.Conn.Write(b)
	if n > 0 {
		c.t.got.Store(int64(time.Since(start)))
	}
	return n, err
}

func (t *tunnel) client() *tailcat.Client {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.cl == nil {
		t.cl = &tailcat.Client{Server: t.addr, Key: t.key, Logf: logger.Discard}
	}
	return t.cl
}

// reset drops a client whose host went away. A restarted helper does not know
// it, so the next request has to register again.
func (t *tunnel) reset(old *tailcat.Client) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.cl == old {
		t.cl = nil
		go old.Close()
	}
}

func (t *tunnel) dial(ctx context.Context, _, _ string) (net.Conn, error) {
	cl := t.client()
	limit := 12 * time.Second
	if t.got.Load() > 0 {
		limit /= 2 // the app gives up after 8 seconds
	}
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	if t.sent.Load() > 0 {
		limit = 30 * time.Second // megabytes may wait in this browser
	}
	// Behind a large file an answer may take longer, but data keeps moving.
	var silent *time.Timer
	silent = time.AfterFunc(limit, func() {
		if left := limit - time.Since(start) + time.Duration(t.got.Load()); left > 0 {
			silent.Reset(left)
		} else {
			cancel()
		}
	})
	defer silent.Stop()
	if _, err := cl.Ping(ctx); err != nil {
		defer t.reset(cl)
		if r := cl.DERPRegion(); r != nil {
			if res, err := http.Get("https://" + r.Nodes[0].HostName + "/derp/probe"); err == nil && res.StatusCode == http.StatusOK {
				return nil, errors.New("offline")
			}
		}
		return nil, errors.New("relay")
	}
	c, err := cl.DialTCPPort(ctx, 80)
	if err != nil {
		t.reset(cl)
		return nil, errors.New("host") // it did answer a ping, maybe long ago
	}
	return conn{c, t}, nil
}

func promise(f func() (any, error)) any {
	var run js.Func
	run = js.FuncOf(func(_ js.Value, a []js.Value) any {
		run.Release()
		go func() {
			if v, err := f(); err != nil {
				a[1].Invoke(js.Global().Get("TypeError").New(err.Error()))
			} else {
				a[0].Invoke(v)
			}
		}()
		return nil
	})
	return js.Global().Get("Promise").New(run)
}

// pull reads a request body from a JS function returning promises of chunks.
type pull struct {
	next js.Value
	rest []byte
}

func (p *pull) Read(b []byte) (int, error) {
	if len(p.rest) == 0 {
		done := make(chan js.Value, 1)
		ok := js.FuncOf(func(_ js.Value, a []js.Value) any { done <- a[0]; return nil })
		defer ok.Release()
		bad := js.FuncOf(func(js.Value, []js.Value) any { done <- js.Null(); return nil })
		defer bad.Release()
		p.next.Invoke().Call("then", ok, bad)
		v := <-done
		if v.IsNull() {
			return 0, errors.New("body")
		}
		if v.IsUndefined() {
			return 0, io.EOF
		}
		p.rest = make([]byte, v.Length())
		js.CopyBytesToGo(p.rest, v)
	}
	n := copy(b, p.rest)
	p.rest = p.rest[n:]
	return n, nil
}
func (p *pull) Close() error { return nil }

// request(method, path, headers, length, body, signal, onmessage, onprogress)
// onmessage is for a stream, and onprogress gets how much of any other answer has arrived.
func (t *tunnel) request(_ js.Value, a []js.Value) any {
	for len(a) < 8 {
		a = append(a, js.Undefined())
	}
	signal := a[5]
	ctx, cancel := context.WithCancel(context.Background())
	req, err := http.NewRequestWithContext(ctx, a[0].String(), "http://host"+a[1].String(), nil)
	if err == nil {
		for i := range a[2].Length() {
			req.Header.Set(a[2].Index(i).Index(0).String(), a[2].Index(i).Index(1).String())
		}
		if a[4].Truthy() {
			req.Body, req.ContentLength = &pull{next: a[4]}, int64(a[3].Float())
		}
	}
	abort := js.FuncOf(func(js.Value, []js.Value) any { cancel(); return nil })
	if signal.Truthy() {
		signal.Call("addEventListener", "abort", abort)
	}
	return promise(func() (any, error) {
		defer cancel()
		defer func() {
			if signal.Truthy() {
				signal.Call("removeEventListener", "abort", abort)
			}
			abort.Release()
		}()
		if err != nil {
			return nil, err
		}
		if req.ContentLength > 1<<18 {
			t.sent.Add(1)
			defer t.sent.Add(-1)
		}
		res, err := t.http.Do(req)
		if err != nil {
			return nil, errors.Unwrap(err) // without the URL
		}
		if c, ok := res.Body.(io.ReadWriteCloser); ok && res.StatusCode == http.StatusSwitchingProtocols {
			return map[string]any{"send": stream(c, a[6])}, nil
		}
		defer res.Body.Close()
		body, err := toJS(res.Body, res.ContentLength, a[7])
		if err != nil {
			return nil, err
		}
		headers := js.Global().Get("Array").New()
		for k, v := range res.Header {
			headers.Call("push", js.ValueOf([]any{k, strings.Join(v, ", ")}))
		}
		return map[string]any{"status": res.StatusCode, "headers": headers, "body": body}, nil
	})
}

// toJS reads an answer into a Uint8Array. A large file would not fit through
// Go's memory here, which ends the whole page when it is full.
func toJS(r io.Reader, size int64, onprogress js.Value) (v js.Value, err error) {
	if size < 0 {
		b, err := io.ReadAll(r)
		if err != nil {
			return v, err
		}
		r, size = bytes.NewReader(b), int64(len(b))
	}
	if size > 1<<29 { // browsers hold a file up to three times while saving it
		return v, errors.New("large")
	}
	defer func() {
		if recover() != nil { // the browser has no memory left
			err = errors.New("large")
		}
	}()
	v = js.Global().Get("Uint8Array").New(size)
	_, err = io.Copy(&array{v: v, onprogress: onprogress}, r)
	return
}

type array struct {
	v, onprogress js.Value
	at            int
}

func (a *array) Write(b []byte) (int, error) {
	a.at += js.CopyBytesToJS(a.v.Call("subarray", a.at), b)
	if a.onprogress.Truthy() {
		a.onprogress.Invoke(a.at)
	}
	return len(b), nil
}

// stream passes messages between c and the page. Each has a 4 byte length and
// starts with its kind, see relay.go. onmessage gets null at the end. The
// result sends a message, or ends the stream without one.
func stream(c io.ReadWriteCloser, onmessage js.Value) js.Func {
	const ping = 7
	const limit = 4 << 20           // of what waits for the network
	const silence = 7 * time.Second // the host answers pings
	var mu sync.Mutex
	var out []byte
	wake := make(chan struct{}, 1)
	send := func(b []byte) {
		mu.Lock()
		defer mu.Unlock()
		if len(out)+len(b) > limit {
			c.Close() // the app connects again
			return
		}
		out = append(binary.BigEndian.AppendUint32(out, uint32(len(b))), b...)
		select {
		case wake <- struct{}{}:
		default:
		}
	}
	done := make(chan struct{})
	go func() {
		pings := time.NewTicker(2 * time.Second)
		defer pings.Stop()
		for {
			select {
			case <-done:
				return
			case <-pings.C:
				send([]byte{ping})
			case <-wake:
				mu.Lock()
				b := out
				out = nil
				mu.Unlock()
				c.Write(b)
			}
		}
	}()
	go func() {
		silent := time.AfterFunc(silence, func() { c.Close() })
		r := bufio.NewReaderSize(c, 64<<10)
		for {
			var h [4]byte
			if _, err := io.ReadFull(r, h[:]); err != nil {
				break
			}
			b := make([]byte, binary.BigEndian.Uint32(h[:]))
			if _, err := io.ReadFull(r, b); err != nil {
				break
			}
			silent.Reset(silence)
			if b[0] == ping {
				continue
			}
			v := js.Global().Get("Uint8Array").New(len(b))
			js.CopyBytesToJS(v, b)
			onmessage.Invoke(v)
		}
		silent.Stop()
		c.Close()
		close(done)
		onmessage.Invoke(js.Null())
	}()
	return js.FuncOf(func(_ js.Value, a []js.Value) any {
		if len(a) == 0 {
			go c.Close()
			return nil
		}
		b := make([]byte, a[0].Length())
		js.CopyBytesToGo(b, a[0])
		send(b)
		return nil
	})
}

func main() {
	log.SetOutput(io.Discard)
	js.Global().Set("tailcatOpen", js.FuncOf(func(_ js.Value, a []js.Value) any {
		addr := tailcat.Addr(a[0].String())
		if len(addr) > 512 {
			return nil
		}
		if ci, err := tailcat.ParseAddr(addr); err != nil || ci.PresharedKey.IsZero() {
			return nil
		}
		t := &tunnel{addr: addr, key: key.NewNode()}
		t.http = &http.Client{
			Transport:     &http.Transport{DialContext: t.dial, MaxConnsPerHost: 8, IdleConnTimeout: 30 * time.Second},
			CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse },
		}
		return js.FuncOf(t.request)
	}))
	select {}
}
