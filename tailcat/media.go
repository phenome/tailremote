package main

import (
	"bytes"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/netip"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"

	"tailscale.com/net/stun"
)

// TailRTC only advertises its LAN addresses. Give each session a public UDP
// address and pass its datagrams through unchanged. TailRTC sees one loopback
// address per remote address, so its ICE, DTLS and pacing work as usual.
type forwarder struct {
	pub    []*net.UDPConn
	tx     stun.TxID
	mapped chan netip.AddrPort

	mu    sync.Mutex
	host  netip.AddrPort // TailRTC, once it has answered
	flows map[netip.AddrPort]*net.UDPConn
	seen  time.Time
}

// The relays' own STUN servers only answer Tailscale, not browsers.
const stunServer = "stun.cloudflare.com:3478"

const maxFlows = 32 // twice TailRTC's candidate limit
const idle = 40 * time.Second

func newForwarder() (*forwarder, error) {
	f := &forwarder{tx: stun.NewTxID(), mapped: make(chan netip.AddrPort, 16), flows: map[netip.AddrPort]*net.UDPConn{}, seen: time.Now()}
	for _, network := range []string{"udp4", "udp6"} {
		c, err := net.ListenUDP(network, nil)
		if err != nil {
			continue // no IPv6 on this computer
		}
		c.SetReadBuffer(4 << 20)
		c.SetWriteBuffer(4 << 20)
		f.pub = append(f.pub, c)
		go f.receive(c)
		go func() {
			for try := 0; try < 3; try++ {
				if to, err := net.ResolveUDPAddr(network, stunServer); err == nil {
					c.WriteToUDP(stun.Request(f.tx), to)
				}
				time.Sleep(300 * time.Millisecond)
			}
		}()
	}
	if len(f.pub) == 0 {
		return nil, net.ErrClosed
	}
	go func() {
		for range time.Tick(5 * time.Second) {
			f.mu.Lock()
			stale := time.Since(f.seen) > idle
			f.mu.Unlock()
			if stale {
				f.close()
				return
			}
		}
	}()
	return f, nil
}

func (f *forwarder) close() {
	f.mu.Lock()
	defer f.mu.Unlock()
	for _, c := range f.pub {
		c.Close()
	}
	for _, c := range f.flows {
		c.Close()
	}
}

// receive handles datagrams from the Internet.
func (f *forwarder) receive(c *net.UDPConn) {
	b := make([]byte, 2048)
	for {
		n, from, err := c.ReadFromUDPAddrPort(b)
		if err != nil {
			return
		}
		from = netip.AddrPortFrom(from.Addr().Unmap(), from.Port())
		if stun.Is(b[:n]) {
			if tx, addr, err := stun.ParseResponse(b[:n]); err == nil && tx == f.tx {
				select {
				case f.mapped <- netip.AddrPortFrom(addr.Addr().Unmap(), addr.Port()):
				default:
				}
				continue
			}
		}
		f.mu.Lock()
		host := f.host
		flow := f.flows[from]
		f.mu.Unlock()
		// The first packet of a new path is always an ICE check.
		if flow == nil && stun.Is(b[:n]) {
			flow = f.flow(from)
		}
		if flow != nil && host.IsValid() {
			flow.WriteToUDPAddrPort(b[:n], host)
		}
	}
}

// flow returns the loopback socket which stands for remote.
func (f *forwarder) flow(remote netip.AddrPort) *net.UDPConn {
	f.mu.Lock()
	defer f.mu.Unlock()
	if c := f.flows[remote]; c != nil {
		return c
	}
	var out *net.UDPConn
	for _, p := range f.pub {
		if p.LocalAddr().(*net.UDPAddr).IP.To4() != nil == remote.Addr().Is4() {
			out = p
		}
	}
	if out == nil || len(f.flows) == maxFlows {
		return nil
	}
	c, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		return nil
	}
	c.SetReadBuffer(4 << 20)
	f.flows[remote] = c
	go func() {
		b := make([]byte, 2048)
		for {
			n, from, err := c.ReadFromUDPAddrPort(b)
			if err != nil {
				return
			}
			f.mu.Lock()
			ok := from == f.host
			if ok {
				f.seen = time.Now()
			}
			f.mu.Unlock()
			if ok {
				out.WriteToUDPAddrPort(b[:n], remote)
			}
		}
	}()
	return c
}

var candidate = regexp.MustCompile(`(?m)^(a=candidate:\S+ 1 udp \d+ )(\S+) (\d+)( typ (?:host|srflx).*)$`)

// rewriteOffer points TailRTC's checks for the browser's public addresses at
// the forwarder, which opens this side's NAT towards them. Private addresses
// stay, so a viewer on the same network connects directly.
func (f *forwarder) rewriteOffer(sdp string) string {
	return candidate.ReplaceAllStringFunc(sdp, func(line string) string {
		m := candidate.FindStringSubmatch(line)
		ip, err := netip.ParseAddr(m[2])
		port, _ := strconv.ParseUint(m[3], 10, 16)
		if err != nil || port == 0 || !ip.IsGlobalUnicast() || ip.IsPrivate() {
			return line
		}
		flow := f.flow(netip.AddrPortFrom(ip.Unmap(), uint16(port)))
		if flow == nil {
			return line
		}
		return m[1] + "127.0.0.1 " + strconv.Itoa(flow.LocalAddr().(*net.UDPAddr).Port) + m[4]
	})
}

// rewriteAnswer learns TailRTC's port and adds the public addresses.
func (f *forwarder) rewriteAnswer(sdp string) string {
	m := candidate.FindStringSubmatch(sdp)
	if m == nil {
		return sdp
	}
	port, _ := strconv.ParseUint(m[3], 10, 16)
	f.mu.Lock()
	f.host = netip.AddrPortFrom(netip.AddrFrom4([4]byte{127, 0, 0, 1}), uint16(port))
	f.mu.Unlock()
	var lines strings.Builder
	have := map[netip.AddrPort]bool{}
	wait := time.After(1500 * time.Millisecond)
	for len(have) < len(f.pub) {
		select {
		case a := <-f.mapped:
			if !have[a] {
				have[a] = true
				lines.WriteString("a=candidate:tc" + strconv.Itoa(len(have)) + " 1 udp 1677721855 " + a.Addr().String() + " " +
					strconv.Itoa(int(a.Port())) + " typ srflx raddr 0.0.0.0 rport 0 generation 0\r\n")
				// The other address family gets a short grace period.
				wait = time.After(200 * time.Millisecond)
			}
			continue
		case <-wait:
		}
		break
	}
	i := strings.Index(sdp, m[0])
	return sdp[:i] + lines.String() + sdp[i:]
}

func offer(w http.ResponseWriter, r *http.Request, host http.Handler) {
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 1<<20))
	if err != nil {
		http.Error(w, "", http.StatusBadRequest)
		return
	}
	f, err := newForwarder()
	if err == nil {
		body = editSDP(body, f.rewriteOffer)
	}
	r.Body, r.ContentLength = io.NopCloser(bytes.NewReader(body)), int64(len(body))
	rec := httptest.NewRecorder()
	host.ServeHTTP(rec, r)
	body = rec.Body.Bytes()
	if f != nil {
		if rec.Code == http.StatusOK {
			body = editSDP(body, f.rewriteAnswer)
		} else {
			f.close()
		}
	}
	for k, v := range rec.Header() {
		if k != "Content-Length" {
			w.Header()[k] = v
		}
	}
	w.WriteHeader(rec.Code)
	w.Write(body)
}

func editSDP(body []byte, edit func(string) string) []byte {
	var m map[string]json.RawMessage
	var sdp string
	if json.Unmarshal(body, &m) != nil || json.Unmarshal(m["sdp"], &sdp) != nil {
		return body // the host reports invalid requests
	}
	m["sdp"], _ = json.Marshal(edit(sdp))
	b, _ := json.Marshal(m)
	return b
}
