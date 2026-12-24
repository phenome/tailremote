package main

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"log"
	"net"
	"net/http"
	"strings"
	"syscall/js"
	"time"

	"github.com/phenome/tailremote/link/internal/wire"
	"github.com/tailscale/tailcat"
	"tailscale.com/types/logger"
)

func valid(a tailcat.Addr) bool {
	if len(a) > 512 {
		return false
	}
	ci, err := tailcat.ParseAddr(a)
	return err == nil && !ci.Hybrid && len(ci.Region) == 0 && ci.RegionID > 0 && !ci.PresharedKey.IsZero() && !ci.ServerPublic.IsZero() && !ci.ServerDiscoPublic.IsZero() && ci.Addr() == a
}

// Tailcat gives netcheck only the invitation's region. HTTPS latency
// probes cannot change that choice. Decline them before browser fetch,
// keeping relay access limited to WSS without fabricating a latency.
type viewerTransport struct{ http.RoundTripper }

func (t viewerTransport) RoundTrip(req *http.Request) (*http.Response, error) {
	if req.Method == http.MethodHead && req.URL.Scheme == "https" &&
		strings.HasSuffix(req.URL.Hostname(), ".ipn.dev") && req.URL.Path == "/derp/probe" {
		return nil, errors.New("DERP latency probing disabled in viewer")
	}
	return t.RoundTripper.RoundTrip(req)
}

func main() {
	http.DefaultClient.Transport = viewerTransport{http.DefaultTransport}
	log.SetOutput(io.Discard)
	js.Global().Set("validTailcat", js.FuncOf(func(_ js.Value, args []js.Value) any { return valid(tailcat.Addr(args[0].String())) }))
	js.Global().Set("openTailcat", js.FuncOf(open))
	js.Global().Call("tailcatLoaded")
	select {}
}

// Callbacks never block the JS event loop. Send accepts a JSON object string.
// The owner drops both methods on close, before their Go handles are released.
func open(_ js.Value, args []js.Value) any {
	addr, code, record, closed := tailcat.Addr(args[0].String()), args[1].String(), args[2], args[3]
	ctx, cancel := context.WithCancel(context.Background())
	queue := make(chan string, 32)
	send := js.FuncOf(func(_ js.Value, a []js.Value) any {
		msg := a[0].String()
		if len(msg) > wire.MaxJSON {
			return false
		}
		select {
		case queue <- msg:
			return true
		default:
			cancel()
			return false
		}
	})
	closeFn := js.FuncOf(func(_ js.Value, _ []js.Value) any { cancel(); return nil })
	go func() {
		defer send.Release()
		defer closeFn.Release()
		defer cancel()
		reason := connect(ctx, addr, code, queue, record)
		closed.Invoke(reason)
	}()
	return map[string]any{"send": send, "close": closeFn}
}

func dial(ctx context.Context, cl *tailcat.Client) (net.Conn, error) {
	ctx, cancel := context.WithTimeout(ctx, 12*time.Second)
	defer cancel()
	for {
		probe, stop := context.WithTimeout(ctx, 3*time.Second)
		_, err := cl.Ping(probe)
		stop()
		if err == nil {
			return cl.DialTCPPort(ctx, wire.Port)
		}
		select {
		case <-ctx.Done():
			return nil, ctx.Err()
		case <-time.After(250 * time.Millisecond):
		}
	}
}

func connect(ctx context.Context, addr tailcat.Addr, code string, queue <-chan string, record js.Value) string {
	if !valid(addr) {
		return "invalid"
	}
	cl := &tailcat.Client{Server: addr, Logf: logger.Discard}
	defer cl.Close()
	c, err := dial(ctx, cl)
	if err != nil {
		return "unreachable"
	}
	defer c.Close()
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	defer context.AfterFunc(ctx, func() { c.Close() })()
	hello, _ := json.Marshal(map[string]any{"t": "hello", "v": 1, "k": code})
	c.SetDeadline(time.Now().Add(6 * time.Second))
	if wire.WriteControl(c, hello) != nil {
		return "unreachable"
	}
	first, err := wire.ReadControl(c, 512)
	if err != nil {
		return "unreachable"
	}
	var reply struct{ T, Code string }
	if json.Unmarshal(first, &reply) != nil {
		return "lost"
	}
	if reply.T == "error" && reply.Code == "expired" {
		return "expired"
	}
	if reply.T != "paired" {
		return "denied"
	}
	record.Invoke(string(first))
	writeFailed := make(chan struct{})
	go func() {
		for {
			select {
			case <-ctx.Done():
				return
			case msg := <-queue:
				c.SetWriteDeadline(time.Now().Add(5 * time.Second))
				if wire.WriteControl(c, []byte(msg)) != nil {
					close(writeFailed)
					cancel()
					return
				}
			}
		}
	}()
	for {
		c.SetReadDeadline(time.Now().Add(20 * time.Second))
		msg, err := wire.ReadDesktop(c)
		if err != nil {
			select {
			case <-writeFailed:
				return "write_failed"
			default:
			}
			return "lost"
		}
		if msg.Kind == wire.Video {
			data := js.Global().Get("Uint8Array").New(len(msg.Body))
			js.CopyBytesToJS(data, msg.Body)
			record.Invoke(data)
		} else {
			record.Invoke(string(msg.Body))
		}
	}
}
