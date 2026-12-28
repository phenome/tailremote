package main

import (
	"bytes"
	"cmp"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httputil"
	"net/netip"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"

	"tailscale.com/net/stun"
	"tailscale.com/tailcfg"
)

// TailRTC only advertises its LAN addresses. Give each session a public UDP
// address and pass its datagrams through unchanged. TailRTC sees one local
// socket per remote address, so its ICE, DTLS and pacing work as usual.
type forwarder struct {
	pub    []*net.UDPConn
	local  netip.Addr          // of this computer, not loopback: Firefox ignores checks seen from there
	mapped chan netip.AddrPort // one for each STUN request, invalid without an answer
	works  chan string         // the first media section whose socket answered a check, empty if none did in time

	mu    sync.Mutex
	asked map[stun.TxID]bool // whether the request still waits for an answer
	host  netip.AddrPort     // TailRTC, once it has answered
	flows map[netip.AddrPort]*net.UDPConn
	mids  map[netip.AddrPort]string // the media section of each public address of the browser
	idle  *time.Timer               // runs once the host has answered
}

// stunServers returns Cloudflare's two, of which the browser asks one, and the relays'.
// A router with two Internet connections picks one for each destination. One
// server shows only one of them, but the video may leave through the other.
func stunServers(relays *tailcfg.DERPMap) []string {
	servers := []string{"stun.cloudflare.com:3478", "turn.cloudflare.com:3478"}
	for _, r := range relays.Regions {
		for _, n := range r.Nodes {
			if n.STUNPort >= 0 {
				servers = append(servers, net.JoinHostPort(n.HostName, strconv.Itoa(cmp.Or(n.STUNPort, 3478))))
			}
		}
	}
	return servers
}

const maxFlows = 32 // twice TailRTC's candidate limit
const idle = 40 * time.Second

func localAddr() netip.Addr {
	c, err := net.Dial("udp4", "192.0.2.1:9") // sends nothing
	if err != nil {
		return netip.AddrFrom4([4]byte{127, 0, 0, 1})
	}
	defer c.Close()
	return c.LocalAddr().(*net.UDPAddr).AddrPort().Addr()
}

func newForwarder(servers []string) (*forwarder, error) {
	f := &forwarder{local: localAddr(), mapped: make(chan netip.AddrPort, 2*len(servers)), works: make(chan string, 1), asked: map[stun.TxID]bool{}, flows: map[netip.AddrPort]*net.UDPConn{}, mids: map[netip.AddrPort]string{}}
	var failure error
	for _, network := range []string{"udp4", "udp6"} {
		c, err := net.ListenUDP(network, nil)
		if err != nil {
			failure = err // no IPv6 on this computer
			for range servers {
				f.mapped <- netip.AddrPort{}
			}
			continue
		}
		c.SetReadBuffer(4 << 20)
		c.SetWriteBuffer(4 << 20)
		f.pub = append(f.pub, c)
		go f.receive(c)
		for _, server := range servers {
			go f.ask(c, network, server)
		}
	}
	if len(f.pub) == 0 {
		return nil, failure
	}
	return f, nil
}

func (f *forwarder) ask(c *net.UDPConn, network, server string) {
	tx := stun.NewTxID()
	f.mu.Lock()
	f.asked[tx] = true
	f.mu.Unlock()
	defer f.answered(tx, netip.AddrPort{})
	to, err := net.ResolveUDPAddr(network, server)
	if err != nil {
		return
	}
	for range 5 { // as long as rewriteAnswer waits
		if _, err := c.WriteToUDP(stun.Request(tx), to); err != nil {
			return // such as without IPv6
		}
		time.Sleep(300 * time.Millisecond)
	}
}

// answered passes on the first answer to a request. It reports whether the
// request was ours and not one of TailRTC's checks.
func (f *forwarder) answered(tx stun.TxID, a netip.AddrPort) bool {
	f.mu.Lock()
	defer f.mu.Unlock()
	waits, ours := f.asked[tx]
	if waits {
		f.asked[tx] = false
		f.mapped <- a
	}
	return ours
}

// keep sets which socket of the browser stays, unless that is decided.
func (f *forwarder) keep(mid string) {
	select {
	case f.works <- mid:
	default:
	}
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
	f.pub = nil // no new flows
}

// receive handles datagrams from the Internet.
func (f *forwarder) receive(c *net.UDPConn) {
	b := make([]byte, 1<<16) // any datagram: Windows fails the read of one that does not fit
	for {
		n, from, err := c.ReadFromUDPAddrPort(b)
		if err != nil || over.Err() != nil {
			return
		}
		from = netip.AddrPortFrom(from.Addr().Unmap(), from.Port())
		if stun.Is(b[:n]) {
			tx, addr, err := stun.ParseResponse(b[:n])
			if err == nil && f.answered(tx, netip.AddrPortFrom(addr.Addr().Unmap(), addr.Port())) {
				continue
			}
		}
		f.mu.Lock()
		host := f.host
		flow := f.flows[from]
		mid := f.mids[from]
		f.mu.Unlock()
		if mid != "" {
			f.keep(mid)
		}
		// The first packet of a new path is always an ICE check.
		if flow == nil && stun.Is(b[:n]) {
			flow = f.flow(from)
		}
		if flow != nil && host.IsValid() {
			flow.WriteToUDPAddrPort(b[:n], host)
		}
	}
}

// flow returns the local socket which stands for remote.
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
	c, err := net.ListenUDP("udp4", net.UDPAddrFromAddrPort(netip.AddrPortFrom(f.local, 0)))
	if err != nil {
		return nil
	}
	c.SetReadBuffer(4 << 20)
	f.flows[remote] = c
	go func() {
		b := make([]byte, 1<<16) // any datagram: Windows fails the read of one that does not fit
		var checked time.Time
		for {
			n, from, err := c.ReadFromUDPAddrPort(b)
			if err != nil {
				return
			}
			f.mu.Lock()
			ok := from == f.host
			if ok {
				f.idle.Reset(idle)
			}
			f.mu.Unlock()
			// TailRTC checks 20 times a second. Chromium answers each with a check
			// of its own on the same path, and has no time left for the others.
			if ok && stun.Is(b[:n]) && b[0] == 0 {
				if ok = time.Since(checked) >= 200*time.Millisecond; ok {
					checked = time.Now()
				}
			}
			if ok {
				out.WriteToUDPAddrPort(b[:n], remote)
			}
		}
	}()
	return c
}

var candidate = regexp.MustCompile(`(?mi)^(a=candidate:\S+ 1 udp \d+ )(\S+) (\d+)( typ (?:host|srflx).*)$`)

var midLine = regexp.MustCompile(`(?m)^a=mid:(\S+)`)

// rewriteOffer points TailRTC's checks for the browser's public addresses at
// the forwarder, which opens this side's NAT towards them. Private addresses
// stay, so a viewer on the same network connects directly.
func (f *forwarder) rewriteOffer(sdp string) string {
	sections := strings.SplitAfter(sdp, "\nm=")
	for i, section := range sections {
		mid := midLine.FindStringSubmatch(section)
		sections[i] = candidate.ReplaceAllStringFunc(section, func(line string) string {
			m := candidate.FindStringSubmatch(line)
			ip, err := netip.ParseAddr(m[2])
			port, _ := strconv.ParseUint(m[3], 10, 16)
			if err != nil || port == 0 || !ip.IsGlobalUnicast() || ip.IsPrivate() {
				return line
			}
			remote := netip.AddrPortFrom(ip.Unmap(), uint16(port))
			flow := f.flow(remote)
			if flow == nil {
				return line
			}
			if mid != nil {
				f.mu.Lock()
				f.mids[remote] = mid[1]
				f.mu.Unlock()
			}
			return m[1] + f.local.String() + " " + strconv.Itoa(flow.LocalAddr().(*net.UDPAddr).Port) + m[4]
		})
	}
	return strings.Join(sections, "")
}

// rewriteAnswer learns TailRTC's port, adds the public addresses and chooses
// the browser's socket. Chromium opens one for each media section and keeps
// that of the first in the answer's group. Some mobile networks send a socket's
// packets to this computer from another address than those to the STUN server,
// and then this side's router drops them. A socket that answered a check works.
func (f *forwarder) rewriteAnswer(sdp string) string {
	m := candidate.FindStringSubmatch(sdp)
	if m == nil {
		return sdp
	}
	port, _ := strconv.ParseUint(m[3], 10, 16)
	f.mu.Lock()
	f.host = netip.AddrPortFrom(f.local, uint16(port))
	f.idle = time.AfterFunc(idle, f.close)
	sections := map[string]bool{}
	for _, mid := range f.mids {
		sections[mid] = true
	}
	f.mu.Unlock()
	time.AfterFunc(250*time.Millisecond, func() { f.keep("") })
	var lines strings.Builder
	have := map[netip.Addr]bool{}
	wait := time.After(1500 * time.Millisecond)
collect:
	for range cap(f.mapped) {
		select {
		case a := <-f.mapped:
			if !a.Addr().IsGlobalUnicast() || a.Addr().IsPrivate() || have[a.Addr()] {
				continue
			}
			if len(have) == 0 {
				wait = time.After(400 * time.Millisecond) // for the other addresses
			}
			have[a.Addr()] = true
			lines.WriteString("a=candidate:tc" + strconv.Itoa(len(have)) + " 1 udp 1677721855 " + a.Addr().String() + " " +
				strconv.Itoa(int(a.Port())) + " typ srflx raddr 0.0.0.0 rport 0 generation 0\r\n")
		case <-wait:
			break collect
		}
	}
	i := strings.Index(sdp, m[0])
	sdp = sdp[:i] + lines.String() + sdp[i:]
	if len(sections) > 1 {
		if mid := <-f.works; mid != "" {
			sdp = regexp.MustCompile(`(a=group:BUNDLE)(.*?)( `+regexp.QuoteMeta(mid)+`)([ \r])`).ReplaceAllString(sdp, "$1$3$2$4")
		}
	}
	return sdp
}

func offer(w http.ResponseWriter, r *http.Request, host httputil.ReverseProxy, stunServers []string) {
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 1<<20))
	if err != nil {
		sendError(w, http.StatusBadRequest, "The request did not arrive completely.")
		return
	}
	f, err := newForwarder(stunServers)
	if err != nil {
		sendError(w, http.StatusInternalServerError, "This computer could not open a UDP port for video: "+err.Error())
		return
	}
	body = editSDP(body, f.rewriteOffer)
	r.Body, r.ContentLength = io.NopCloser(bytes.NewReader(body)), int64(len(body))
	host.ModifyResponse = func(res *http.Response) error {
		if res.StatusCode != http.StatusOK {
			return nil
		}
		body, err := io.ReadAll(res.Body)
		res.Header.Set("Tailcat-Relay", "1") // older helpers have none
		res.Header.Del("Content-Length")
		res.Body = io.NopCloser(bytes.NewReader(editSDP(body, f.rewriteAnswer)))
		return err
	}
	host.ServeHTTP(w, r)
	if !f.host.IsValid() { // no answer
		f.close()
	}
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
