package main

import (
	"bufio"
	"bytes"
	"context"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/netip"
	"strconv"
	"strings"
	"sync/atomic"
	"testing"
	"testing/iotest"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/derp/derpserver"
	"tailscale.com/net/stun"
	"tailscale.com/tailcfg"
	"tailscale.com/types/key"
	"tailscale.com/types/logger"
)

func TestKey(t *testing.T) {
	seed := strings.Repeat("a1", 32)
	link := func(key string) string {
		port, secret, _, k, err := parse("7444 SECRET " + key + "\n")
		if err != nil || port != 7444 || secret != "SECRET" || k.Public.PresharedKey.IsZero() {
			t.Fatal(key, port, secret, err)
		}
		return string(k.Public.Addr())
	}
	if link(seed+":7") != link(seed+":7") {
		t.Error("the link changed")
	}
	if link(seed+":7") == link(strings.Repeat("a2", 32)+":7") || link(seed) == link(seed+":7") {
		t.Error("the seed or the region is not part of the link")
	}
	for _, bad := range []string{"", "7444\n", "7444 SECRET\n", "7444 SECRET a1\n", "7444 SECRET " + seed + ":\n"} {
		if _, _, _, _, err := parse(bad); err == nil {
			t.Errorf("%q was accepted", bad)
		}
	}
}

func TestProxyHeaders(t *testing.T) {
	var got *http.Request
	host := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		got = r
	}))
	defer host.Close()
	addr := host.Listener.Addr().(*net.TCPAddr)
	r := httptest.NewRequest("POST", "http://host/api/x", nil)
	r.Header.Set("Origin", "https://evil.example")
	r.Header["X-Tailremote-Tailcat"] = []string{"guess", "again"}
	r.Header.Set("X-Forwarded-For", "100.64.0.1")
	r.Header.Set("X-TailRemote-Viewer", "fd7a::2")
	r.RemoteAddr = "[fd7a::1]:5000"
	w := httptest.NewRecorder()
	proxy := newProxy(uint16(addr.Port), "SECRET", nil)
	proxy.ServeHTTP(w, r)
	if got.Host != addr.String() || got.Header.Get("Origin") != "http://"+addr.String() ||
		strings.Join(got.Header["X-Tailremote-Tailcat"], ",") != "SECRET" || got.Header.Get("X-Forwarded-For") != "" ||
		strings.Join(got.Header["X-Tailremote-Viewer"], ",") != "fd7a::1" {
		t.Error(got.Host, got.Header)
	}

	// The app shows the "error" of a JSON answer.
	for _, body := range []io.Reader{iotest.ErrReader(io.ErrUnexpectedEOF), strings.NewReader("{}")} {
		w = httptest.NewRecorder()
		proxy.ServeHTTP(w, httptest.NewRequest("POST", "http://host/api/offer", body))
		if w.Code == http.StatusOK || !strings.HasPrefix(w.Body.String(), `{"error":"`) {
			t.Error(w.Code, w.Body)
		}
		host.Close()
	}
}

type lastRead func()

func (f lastRead) Read([]byte) (int, error) { f(); return 0, io.EOF }

func TestEndedLinkOnlyTellsWhy(t *testing.T) {
	asked, cut := make(chan bool, 9), make(chan bool)
	host := httptest.NewServer(http.HandlerFunc(func(http.ResponseWriter, *http.Request) {
		asked <- true
		<-cut
		panic(http.ErrAbortHandler)
	}))
	defer host.Close()
	proxy := newProxy(uint16(host.Listener.Addr().(*net.TCPAddr).Port), "SECRET", nil)
	defer func() { ended = atomic.Value{} }()
	request := func(method, path string, body io.Reader) {
		w := httptest.NewRecorder()
		proxy.ServeHTTP(w, httptest.NewRequest(method, "http://host"+path, body))
		if w.Code != http.StatusBadGateway || w.Header().Get("Tailcat-Ended") != "expired" || !strings.Contains(w.Body.String(), "TailRemote is not responding") {
			t.Error(method, path, w.Code, w.Header(), w.Body)
		}
	}
	go func() { <-asked; ended.Store("expired"); close(cut) }()
	request("POST", "/api/clipboard", strings.NewReader("{}")) // on its way when the link ends
	for _, r := range [][2]string{{"GET", "/"}, {"GET", "/api/status"}, {"POST", "/api/offer"}, {"POST", "/tailcat/relay"}} {
		request(r[0], r[1], strings.NewReader("{}"))
	}
	for _, path := range []string{"/api/offer", "/tailcat/relay"} { // the end of the request comes after the end of the link
		ended = atomic.Value{}
		sdp := strings.NewReader(`{"sdp": "a=rtpmap:96 H264/90000\r\n"}`)
		request("POST", path, io.MultiReader(sdp, lastRead(func() { ended.Store("expired") })))
	}
	if len(asked) > 0 {
		t.Error("the host got a request after the end")
	}
}

func TestRewriteSDP(t *testing.T) {
	pub, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	f := &forwarder{pub: []*net.UDPConn{pub}, local: netip.MustParseAddr("127.0.0.1"), mapped: make(chan netip.AddrPort, 2), works: make(chan string, 1), flows: map[netip.AddrPort]*net.UDPConn{}, mids: map[netip.AddrPort]string{}}
	defer f.close()
	const private = "a=candidate:1 1 udp 2 192.168.1.2 5000 typ host\r\n"
	offer := f.rewriteOffer("v=0\r\n" + private + "a=candidate:2 1 udp 1 203.0.113.9 6000 typ srflx raddr 0.0.0.0 rport 0\r\n")
	flow := f.flows[netip.MustParseAddrPort("203.0.113.9:6000")]
	if flow == nil {
		t.Fatal("no flow for the public address")
	}
	port := strconv.Itoa(flow.LocalAddr().(*net.UDPAddr).Port)
	// Firefox writes the protocol in upper case.
	if firefox := f.rewriteOffer("a=candidate:0 1 UDP 1 203.0.113.9 6000 typ srflx raddr 0.0.0.0 rport 0\r\n"); !strings.Contains(firefox, " UDP 1 127.0.0.1 "+port+" typ srflx ") {
		t.Error(firefox)
	}
	if want := "v=0\r\n" + private + "a=candidate:2 1 udp 1 127.0.0.1 " + port + " typ srflx raddr 0.0.0.0 rport 0\r\n"; offer != want {
		t.Errorf("offer\n%s\nwant\n%s", offer, want)
	}

	f.mapped <- netip.MustParseAddrPort("10.9.9.9:7000") // of no use to the browser
	f.mapped <- netip.MustParseAddrPort("198.51.100.7:7000")
	answer := f.rewriteAnswer("v=0\r\n" + private)
	if f.host != netip.MustParseAddrPort("127.0.0.1:5000") || !strings.HasSuffix(answer, private) ||
		!strings.Contains(answer, " 198.51.100.7 7000 typ srflx ") || strings.Contains(answer, "10.9.9.9") {
		t.Error(f.host, answer)
	}

	f.close()
	if f.flow(netip.MustParseAddrPort("203.0.113.9:6001")) != nil {
		t.Error("a closed forwarder opened a socket")
	}
}

// Chromium's offer has a socket for each media section, and only one may work.
func TestKeepTheSocketThatWorks(t *testing.T) {
	f, err := newForwarder(nil)
	if err != nil {
		t.Fatal(err)
	}
	defer f.close()
	const private = "a=candidate:1 1 udp 2 192.168.1.2 5000 typ host\r\n"
	const answer = "a=group:BUNDLE 0 1 2\r\n" + private
	f.rewriteOffer("v=0\r\nm=video\r\na=candidate:1 1 udp 1 203.0.113.9 6000 typ srflx\r\na=mid:0\r\n")
	if got := f.rewriteAnswer(answer); got != answer {
		t.Error("one socket:", got)
	}
	f.rewriteOffer("v=0\r\nm=video\r\na=mid:0\r\nm=audio\r\n" + private + "a=candidate:1 1 udp 1 203.0.113.9 6001 typ srflx\r\na=mid:1\r\nm=application\r\na=mid:2\r\n")
	if got := f.mids[netip.MustParseAddrPort("203.0.113.9:6001")]; got != "1" || len(f.mids) != 2 {
		t.Error(f.mids)
	}

	port := uint16(f.pub[0].LocalAddr().(*net.UDPAddr).Port)
	browser, err := net.DialUDP("udp4", nil, net.UDPAddrFromAddrPort(netip.AddrPortFrom(netip.MustParseAddr("127.0.0.1"), port)))
	if err != nil {
		t.Fatal(err)
	}
	defer browser.Close()
	remote := netip.MustParseAddrPort(browser.LocalAddr().String())
	f.mu.Lock()
	f.mids[remote] = "1"
	f.mu.Unlock()
	select {
	case <-f.works: // nothing for the first offer
	case <-time.After(2 * time.Second):
		t.Fatal("the first answer waited")
	}
	browser.Write(stun.Response(stun.NewTxID(), remote))
	if got := f.rewriteAnswer(answer); !strings.HasPrefix(got, "a=group:BUNDLE 1 0 2\r\n") {
		t.Error(got)
	}

	// Of TailRTC's checks, one in 200 ms goes on, and everything else.
	host, err := net.ListenUDP("udp4", net.UDPAddrFromAddrPort(netip.AddrPortFrom(f.local, 0)))
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	f.mu.Lock()
	f.host = netip.MustParseAddrPort(host.LocalAddr().String())
	f.mu.Unlock()
	flow := f.flow(remote).LocalAddr()
	for _, b := range [][]byte{stun.Request(stun.NewTxID()), stun.Request(stun.NewTxID()), []byte("media"), []byte("media")} {
		host.WriteTo(b, flow)
	}
	b := make([]byte, 1500)
	browser.SetReadDeadline(time.Now().Add(150 * time.Millisecond))
	var got int
	for ; ; got++ {
		if _, err := browser.Read(b); err != nil {
			break
		}
	}
	if got != 3 {
		t.Error("the browser got", got, "packets")
	}
}

// A router with two Internet connections: each server sees another address.
func TestAllPublicAddresses(t *testing.T) {
	var servers []string
	for _, public := range []string{"198.51.100.7:7000", "203.0.113.8:8000", "198.51.100.7:7001"} {
		c, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
		if err != nil {
			t.Fatal(err)
		}
		defer c.Close()
		servers = append(servers, c.LocalAddr().String())
		go func() {
			b := make([]byte, 1500)
			for {
				n, from, err := c.ReadFromUDP(b)
				if err != nil {
					return
				}
				if tx, err := stun.ParseBindingRequest(b[:n]); err == nil {
					c.WriteToUDP(stun.Response(tx, netip.MustParseAddrPort(public)), from)
				}
			}
		}()
	}
	f, err := newForwarder(servers)
	if err != nil {
		t.Fatal(err)
	}
	defer f.close()
	if f.idle != nil {
		t.Error("the idle time runs while someone allows the connection")
	}
	start := time.Now()
	answer := f.rewriteAnswer("a=candidate:1 1 udp 2 192.168.1.2 5000 typ host\r\n")
	if strings.Count(answer, " 198.51.100.7 ") != 1 || !strings.Contains(answer, " 203.0.113.8 8000 typ srflx ") {
		t.Error(answer)
	}
	if took := time.Since(start); took > 300*time.Millisecond {
		t.Error("waited", took, "after the last answer")
	}

	// The browser's answers to TailRTC's own checks still reach it.
	host, err := net.ListenUDP("udp4", net.UDPAddrFromAddrPort(netip.AddrPortFrom(f.local, 0)))
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	f.mu.Lock()
	f.host = netip.MustParseAddrPort(host.LocalAddr().String())
	f.mu.Unlock()
	check := stun.Response(stun.NewTxID(), netip.MustParseAddrPort("203.0.113.8:8000"))
	browser, err := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: f.pub[0].LocalAddr().(*net.UDPAddr).Port})
	if err != nil {
		t.Fatal(err)
	}
	defer browser.Close()
	browser.Write(check)
	b := make([]byte, 1500)
	host.SetReadDeadline(time.Now().Add(2 * time.Second))
	if n, _, err := host.ReadFrom(b); err != nil || !bytes.Equal(b[:n], check) {
		t.Error("an answer to TailRTC's check got lost", err)
	}
}

// Windows fails the read of a datagram that does not fit, which ended the session.
func TestLargeDatagrams(t *testing.T) {
	f, err := newForwarder(nil)
	if err != nil {
		t.Fatal(err)
	}
	defer f.close()
	host, err := net.ListenUDP("udp4", net.UDPAddrFromAddrPort(netip.AddrPortFrom(f.local, 0)))
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	to := netip.AddrPortFrom(netip.MustParseAddr("127.0.0.1"), uint16(f.pub[0].LocalAddr().(*net.UDPAddr).Port))
	browser, err := net.DialUDP("udp4", nil, net.UDPAddrFromAddrPort(to))
	if err != nil {
		t.Fatal(err)
	}
	defer browser.Close()
	f.rewriteAnswer("a=candidate:1 1 udp 2 " + f.local.String() + " " + strconv.Itoa(host.LocalAddr().(*net.UDPAddr).Port) + " typ host\r\n")
	flow := f.flow(netip.MustParseAddrPort(browser.LocalAddr().String()))
	b := make([]byte, 1<<16)
	for _, size := range []int{3000, 100} {
		browser.Write(make([]byte, size))
		host.SetReadDeadline(time.Now().Add(2 * time.Second))
		if n, _, err := host.ReadFromUDP(b); n != size {
			t.Errorf("to the host: %d of %d bytes, %v", n, size, err)
		}
		host.WriteTo(make([]byte, size), flow.LocalAddr())
		browser.SetReadDeadline(time.Now().Add(2 * time.Second))
		if n, err := browser.Read(b); n != size {
			t.Errorf("to the browser: %d of %d bytes, %v", n, size, err)
		}
	}
}

// The page keeps its key when it has to open the tunnel again, so that the host
// still knows it.
func TestSameKeyAgain(t *testing.T) {
	d := derpserver.New(key.NewNode(), logger.Discard)
	defer d.Close()
	relay := httptest.NewTLSServer(derpserver.Handler(d))
	defer relay.Close()
	region := &tailcfg.DERPRegion{RegionID: 1, Nodes: []*tailcfg.DERPNode{{Name: "1", RegionID: 1, HostName: "127.0.0.1", IPv4: "127.0.0.1",
		DERPPort: relay.Listener.Addr().(*net.TCPAddr).Port, STUNPort: -1, InsecureForTests: true}}}
	s := &tailcat.Server{Region: region, Logf: logger.Discard}
	defer s.Close()
	ln, err := s.Listen(context.Background(), "tcp", ":80")
	if err != nil {
		t.Fatal(err)
	}
	go http.Serve(ln, http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		host, _, _ := net.SplitHostPort(r.RemoteAddr)
		io.WriteString(w, host)
	}))
	viewer := func(k key.NodePrivate) (string, *tailcat.Client) {
		c := &tailcat.Client{Server: s.TailcatAddr(), Key: k, Logf: logger.Discard}
		ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
		defer cancel()
		if _, err := c.Ping(ctx); err != nil {
			t.Fatal(err)
		}
		conn, err := c.DialTCPPort(ctx, 80)
		if err != nil {
			t.Fatal(err)
		}
		io.WriteString(conn, "GET / HTTP/1.0\r\n\r\n")
		res, err := http.ReadResponse(bufio.NewReader(conn), nil)
		if err != nil {
			t.Fatal(err)
		}
		b, _ := io.ReadAll(res.Body)
		return string(b), c
	}
	k := key.NewNode()
	first, old := viewer(k)
	go old.Close() // the page does not wait for it either
	again, c := viewer(k)
	defer c.Close()
	other, c2 := viewer(key.NewNode())
	defer c2.Close()
	if first == "" || again != first || other == first {
		t.Errorf("%q, then %q; another page: %q", first, again, other)
	}
}
