package main

import (
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/netip"
	"strconv"
	"strings"
	"testing"
	"testing/iotest"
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
	w := httptest.NewRecorder()
	proxy := newProxy(uint16(addr.Port), "SECRET")
	proxy.ServeHTTP(w, r)
	if got.Host != addr.String() || got.Header.Get("Origin") != "http://"+addr.String() ||
		strings.Join(got.Header["X-Tailremote-Tailcat"], ",") != "SECRET" || got.Header.Get("X-Forwarded-For") != "" {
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

func TestRewriteSDP(t *testing.T) {
	pub, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	f := &forwarder{pub: []*net.UDPConn{pub}, local: netip.MustParseAddr("127.0.0.1"), mapped: make(chan netip.AddrPort, 1), flows: map[netip.AddrPort]*net.UDPConn{}}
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

	f.mapped <- netip.MustParseAddrPort("198.51.100.7:7000")
	answer := f.rewriteAnswer("v=0\r\n" + private)
	if f.host != netip.MustParseAddrPort("127.0.0.1:5000") || !strings.HasSuffix(answer, private) ||
		!strings.Contains(answer, " 198.51.100.7 7000 typ srflx ") {
		t.Error(f.host, answer)
	}

	f.close()
	if f.flow(netip.MustParseAddrPort("203.0.113.9:6001")) != nil {
		t.Error("a closed forwarder opened a socket")
	}
}
