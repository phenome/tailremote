// tailremote-tailcat makes the TailRemote host reachable over Tailcat.
// The host starts it, writes "PORT SECRET KEY\n" to stdin and keeps stdin open.
// PORT is a loopback listener with the rights of a LAN link viewer. It only
// accepts requests with SECRET, so other local users cannot use it.
// KEY is a random 256-bit seed in hex, then ":" and the relay region once known.
// Another line on stdin ends the link. Viewers only get that line, the reason.
// Every line on stdout is the current link and its KEY, or "!" and an error.
package main

import (
	"bufio"
	"context"
	"crypto/hkdf"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/http/httputil"
	"net/url"
	"os"
	"strings"
	"sync/atomic"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/types/logger"
)

// page is where the static viewer is published.
const page = "https://phenome.github.io/tailremote/"

var ended atomic.Value                                             // the reason, once the link leads nowhere
var over, closeSessions = context.WithCancel(context.Background()) // for the sessions which are left then

func main() {
	in := bufio.NewReader(os.Stdin)
	line, _ := in.ReadString('\n')
	port, secret, seed, k, err := parse(line)
	if err != nil {
		fmt.Printf("!Tailcat got invalid input from tailremote: %v\n", err)
		io.Copy(io.Discard, in)
		return
	}
	go func() {
		if reason, err := in.ReadString('\n'); err == nil {
			ended.Store(strings.TrimSpace(reason))
			time.AfterFunc(2*time.Second, closeSessions) // the host first tells its viewer
			io.Copy(io.Discard, in)
		}
		os.Exit(0)
	}()
	for {
		err := serve(k, seed, port, secret)
		fmt.Printf("!%.400s\n", strings.ReplaceAll(err.Error(), "\n", " "))
		time.Sleep(5 * time.Second)
	}
}

func parse(line string) (port uint16, secret, seed string, k *tailcat.PrivateKey, err error) {
	var saved string
	if _, err = fmt.Sscan(line, &port, &secret, &saved); err != nil {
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

func serve(k *tailcat.PrivateKey, seed string, port uint16, secret string) error {
	info := k.Public
	if err := info.Expand(context.Background(), tailcat.ExpandForServer); err != nil {
		if strings.Contains(err.Error(), "no such region exists") {
			return errors.New("The relay of this link no longer exists. Replace the link.")
		}
		return fmt.Errorf("No Tailcat relay found: %w", err)
	}
	region := info.Region[0]
	res, err := (&http.Client{Timeout: 10 * time.Second}).Get("https://" + region.Nodes[0].HostName + "/derp/probe")
	if err != nil {
		return fmt.Errorf("Tailcat relay unreachable: %w", errors.Unwrap(err))
	}
	res.Body.Close()
	if res.StatusCode != http.StatusOK {
		return fmt.Errorf("Tailcat relay unreachable: it answered %s", res.Status)
	}
	relays, err := tailcat.FetchDERPMap(context.Background(), tailcat.ExpandForServer) // Expand has just cached it
	if err != nil {
		return fmt.Errorf("No Tailcat relay found: %w", err)
	}
	k.Public.RegionID = region.RegionID
	s := &tailcat.Server{Key: k.Private, PresharedKey: k.Public.PresharedKey, Region: region, Logf: logger.Discard}
	defer s.Close()
	ln, err := s.Listen(context.Background(), "tcp", ":80")
	if err != nil {
		return fmt.Errorf("Tailcat could not listen: %w", err)
	}
	fmt.Printf("%s#%s %s:%d\n", page, k.Public.Addr(), seed, region.RegionID)
	return (&http.Server{Handler: newProxy(port, secret, stunServers(relays)), ReadHeaderTimeout: 20 * time.Second}).Serve(ln)
}

// newProxy forwards to one fixed loopback listener. The tunnel's key is the
// viewer's credential.
func newProxy(port uint16, secret string, stunServers []string) http.Handler {
	target := &url.URL{Scheme: "http", Host: fmt.Sprintf("127.0.0.1:%d", port)}
	p := &httputil.ReverseProxy{
		Transport: within(150 * time.Second), // someone may have to allow it on the computer, for up to a minute each time
		Rewrite: func(r *httputil.ProxyRequest) {
			r.SetURL(target)
			r.Out.Host = target.Host
			r.Out.Header.Set("Origin", target.String())
			r.Out.Header.Set("X-TailRemote-Tailcat", secret)
			viewer, _, _ := net.SplitHostPort(r.In.RemoteAddr)
			r.Out.Header.Set("X-TailRemote-Viewer", viewer) // each open page has its own address
		},
		ErrorHandler: func(w http.ResponseWriter, _ *http.Request, _ error) {
			sendNoHost(w)
		},
	}
	m := http.NewServeMux()
	m.Handle("/", p)
	get := *p
	get.Transport = within(15 * time.Second)
	m.Handle("GET /", &get)
	m.HandleFunc("POST /api/offer", func(w http.ResponseWriter, r *http.Request) { offer(w, r, *p, stunServers) })
	m.HandleFunc("POST /tailcat/relay", func(w http.ResponseWriter, r *http.Request) { relay(w, r, *p) })
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if ended.Load() != nil {
			sendNoHost(w)
			return
		}
		m.ServeHTTP(w, r)
	})
}

// sendNoHost also says why, if the link has ended. The page looks for the text.
func sendNoHost(w http.ResponseWriter) {
	if reason, _ := ended.Load().(string); reason != "" {
		w.Header().Set("Tailcat-Ended", reason)
	}
	sendError(w, http.StatusBadGateway, "TailRemote is not responding on this computer.")
}

// within limits how long a host which hangs can keep a viewer waiting. Nothing
// connects to the host after the end of the link.
func within(limit time.Duration) http.RoundTripper {
	t := http.DefaultTransport.(*http.Transport).Clone()
	t.ResponseHeaderTimeout = limit
	dial := t.DialContext
	t.DialContext = func(ctx context.Context, network, addr string) (net.Conn, error) {
		if ended.Load() != nil { // the port may be another program's by now
			return nil, errors.New("the link has ended")
		}
		return dial(ctx, network, addr)
	}
	return t
}

func sendError(w http.ResponseWriter, code int, message string) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(code)
	json.NewEncoder(w).Encode(map[string]string{"error": message})
}
