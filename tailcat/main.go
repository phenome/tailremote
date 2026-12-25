// tailremote-tailcat makes the TailRemote host reachable over Tailcat.
// The host starts it with its settings folder as the argument, writes
// "PORT TOKEN\n" to stdin and keeps stdin open.
// PORT is a loopback listener with the rights of a LAN link viewer.
// Every line on stdout is the current link, or "!" and an error.
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"net/http"
	"net/http/httputil"
	"net/url"
	"os"
	"path/filepath"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/types/logger"
)

// page is where the static viewer is published.
var page = "https://phenome.github.io/tailremote/"

func main() {
	in := bufio.NewReader(os.Stdin)
	var port uint16
	var token string
	if _, err := fmt.Fscanln(in, &port, &token); err != nil || len(os.Args) != 2 {
		fmt.Fprintln(os.Stderr, "tailremote-tailcat is started by tailremote")
		os.Exit(2)
	}
	ctx, stop := context.WithCancel(context.Background())
	go func() { io.Copy(io.Discard, in); stop() }()
	for ctx.Err() == nil {
		if err := serve(ctx, os.Args[1], port, token); err != nil && ctx.Err() == nil {
			fmt.Printf("!%v\n", err)
			select {
			case <-ctx.Done():
			case <-time.After(5 * time.Second):
			}
		}
	}
}

// load reads a saved value, or leaves v as it is if there is none.
func load(path string, v any) error {
	b, err := os.ReadFile(path)
	if err == nil {
		err = json.Unmarshal(b, v)
	}
	if err != nil && !errors.Is(err, fs.ErrNotExist) {
		return fmt.Errorf("Could not read %s: %w", path, err)
	}
	return nil
}

func save(path string, v any) error {
	b, err := json.Marshal(v)
	if err == nil {
		err = os.WriteFile(path+".tmp", b, 0600)
	}
	if err == nil {
		err = os.Rename(path+".tmp", path)
	}
	if err != nil {
		return fmt.Errorf("Could not save %s: %w", path, err)
	}
	return nil
}

func serve(ctx context.Context, dir string, port uint16, token string) error {
	// The address is stable. The secret is separate, so the host revokes the
	// link by deleting it, and old links can still tell why they fail.
	address, secret := filepath.Join(dir, "tailcat.key"), filepath.Join(dir, "tailcat.secret")
	k := tailcat.NewPrivateKey()
	k.Public.RegionID = -1 // the nearest
	psk := k.Public.PresharedKey
	if err := load(address, k); err != nil {
		return err
	}
	if err := load(secret, &psk); err != nil {
		return err
	}
	k.Public.PresharedKey = psk
	info := k.Public
	if err := info.Expand(ctx, tailcat.ExpandForServer); err != nil || len(info.Region) == 0 {
		return errors.New("Tailcat relay unreachable")
	}
	region := info.Region[0]
	if res, err := http.Get("https://" + region.Nodes[0].HostName + "/derp/probe"); err != nil || res.StatusCode != http.StatusOK {
		return errors.New("Tailcat relay unreachable")
	}
	k.Public.RegionID = region.RegionID
	if err := save(address, k); err != nil {
		return err
	}
	if err := save(secret, psk); err != nil {
		return err
	}
	s := &tailcat.Server{Key: k.Private, PresharedKey: k.Public.PresharedKey, Region: region, Logf: logger.Discard}
	defer s.Close()
	ln, err := s.Listen(ctx, "tcp", ":80")
	if err != nil {
		return errors.New("Tailcat relay unreachable")
	}
	fmt.Printf("%s#%s\n", page, k.Public.Addr())
	h := &http.Server{Handler: newProxy(port, token), ReadHeaderTimeout: 20 * time.Second}
	defer context.AfterFunc(ctx, func() { h.Close() })()
	return h.Serve(ln)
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
