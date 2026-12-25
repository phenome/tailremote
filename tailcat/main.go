// tailremote-tailcat makes the TailRemote host reachable over Tailcat.
// The host starts it, writes "PORT TOKEN KEY\n" to stdin and keeps stdin open.
// PORT is a loopback listener with the rights of a LAN link viewer.
// KEY is a random 256-bit seed in hex, then ":" and the relay region once known.
// Every line on stdout is the current link and its KEY, or "!" and an error.
package main

import (
	"bufio"
	"context"
	"crypto/hkdf"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/http/httputil"
	"net/url"
	"os"
	"strings"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/types/logger"
)

// page is where the static viewer is published.
var page = "https://phenome.github.io/tailremote/"

func main() {
	in := bufio.NewReader(os.Stdin)
	line, _ := in.ReadString('\n')
	port, token, seed, k, err := parse(line)
	if err != nil {
		fmt.Fprintln(os.Stderr, "tailremote-tailcat is started by tailremote")
		os.Exit(2)
	}
	go func() { io.Copy(io.Discard, in); os.Exit(0) }()
	for {
		fmt.Printf("!%v\n", serve(k, seed, port, token))
		time.Sleep(5 * time.Second)
	}
}

func parse(line string) (port uint16, token, seed string, k *tailcat.PrivateKey, err error) {
	var saved string
	if _, err = fmt.Sscan(line, &port, &token, &saved); err != nil {
		return
	}
	seed, region, known := strings.Cut(saved, ":")
	raw, err := hex.DecodeString(seed)
	if err == nil && len(raw) != 32 {
		err = errors.New("the seed must have 256 bits")
	}
	k = &tailcat.PrivateKey{}
	k.Public.RegionID = -1 // the nearest
	if err == nil && known {
		_, err = fmt.Sscan(region, &k.Public.RegionID)
	}
	if err != nil {
		return
	}
	derive := func(use string) []byte {
		b, err := hkdf.Key(sha256.New, raw, nil, use, 32)
		if err != nil {
			panic(err)
		}
		return b
	}
	private := derive("tailremote key")
	private[0] &= 248 // a valid Curve25519 key
	private[31] = private[31]&127 | 64
	if err = k.Private.UnmarshalText(fmt.Appendf(nil, "privkey:%x", private)); err != nil {
		return
	}
	k.Public.ServerPublic = tailcat.NodePublic{NodePublic: k.Private.Public()}
	k.Public.ServerDiscoPublic = tailcat.DiscoPublicForNode(k.Private)
	k.Public.PresharedKey = tailcat.PresharedKey(derive("tailremote psk"))
	return
}

func serve(k *tailcat.PrivateKey, seed string, port uint16, token string) error {
	info, unreachable := k.Public, errors.New("Tailcat relay unreachable")
	if err := info.Expand(context.Background(), tailcat.ExpandForServer); err != nil || len(info.Region) == 0 {
		return unreachable
	}
	region := info.Region[0]
	res, err := (&http.Client{Timeout: 10 * time.Second}).Get("https://" + region.Nodes[0].HostName + "/derp/probe")
	if err != nil {
		return unreachable
	}
	res.Body.Close()
	if res.StatusCode != http.StatusOK {
		return unreachable
	}
	k.Public.RegionID = region.RegionID
	s := &tailcat.Server{Key: k.Private, PresharedKey: k.Public.PresharedKey, Region: region, Logf: logger.Discard}
	defer s.Close()
	ln, err := s.Listen(context.Background(), "tcp", ":80")
	if err != nil {
		return unreachable
	}
	fmt.Printf("%s#%s %s:%d\n", page, k.Public.Addr(), seed, region.RegionID)
	return (&http.Server{Handler: newProxy(port, token), ReadHeaderTimeout: 20 * time.Second}).Serve(ln)
}

// newProxy forwards to one fixed loopback listener. The tunnel's key is the
// credential, so the host token stays on this machine.
func newProxy(port uint16, token string) http.Handler {
	target := &url.URL{Scheme: "http", Host: fmt.Sprintf("127.0.0.1:%d", port)}
	p := &httputil.ReverseProxy{
		Rewrite: func(r *httputil.ProxyRequest) {
			r.SetURL(target)
			r.Out.Host = target.Host
			r.Out.Header.Set("Origin", target.String())
			r.Out.Header.Set("Cookie", "tr_auth="+token)
		},
		ModifyResponse: func(r *http.Response) error { r.Header.Del("Set-Cookie"); return nil },
		ErrorHandler: func(w http.ResponseWriter, _ *http.Request, _ error) {
			w.Header().Set("Content-Type", "application/json")
			w.WriteHeader(http.StatusBadGateway)
			io.WriteString(w, `{"error":"TailRemote is not responding on this computer."}`)
		},
	}
	m := http.NewServeMux()
	m.Handle("/", p)
	m.HandleFunc("POST /api/offer", func(w http.ResponseWriter, r *http.Request) { offer(w, r, p) })
	return m
}
