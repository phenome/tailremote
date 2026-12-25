package main

import (
	"context"
	"crypto/rand"
	"encoding/base64"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"os"
	"os/signal"
	"regexp"
	"strconv"
	"syscall"
	"time"

	"github.com/phenome/tailremote/link/internal/wire"
	"github.com/tailscale/tailcat"
	"tailscale.com/types/logger"
)

// Only the original preview build launches the v1 capture worker.
var preview string
var protocol = desktopProtocol(preview == "true")

type protocolMode struct {
	bridge                          bool
	executable                      string
	args                            []string
	capacity, videoLimit, keyOffset int
}

func desktopProtocol(legacy bool) protocolMode {
	if legacy {
		return protocolMode{executable: "tailremote-capture", capacity: 1, videoLimit: 1, keyOffset: 12}
	}
	// Reserve four entries for bridge replies behind a stalled video send.
	return protocolMode{bridge: true, executable: "tailremote-host", args: []string{"--tailcat-stdio"}, capacity: 6, videoLimit: 2, keyOffset: 16}
}

var deliveryFailed = errors.New("Could not display the private link. Sharing stopped.")

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run() error {
	log.SetOutput(io.Discard)
	var display string
	valid := regexp.MustCompile(`^[a-zA-Z0-9_.:][a-zA-Z0-9_.:-]{0,62}$`)
	flag.Func("display", "restrict sharing to one Wayland output", func(value string) error {
		if display != "" || !valid.MatchString(value) {
			return errors.New("expected one nonempty Wayland output name")
		}
		display = value
		return nil
	})
	g := registerGrants(flag.CommandLine, protocol.bridge)
	if protocol.bridge {
		flag.Func("offer", "offer one regular file (repeat up to eight times, needs --files or --full-access)", selected.add)
		defer selected.close()
		flag.Usage = func() {
			fmt.Fprintln(flag.CommandLine.Output(), "Usage: tailremote [--display OUTPUT] [--control] [--audio] [--clipboard] [--files] [--full-access] [--offer FILE]...")
			fmt.Fprintln(flag.CommandLine.Output(), "Choose any display and manage one temporary display in the browser.")
			fmt.Fprintln(flag.CommandLine.Output(), "With --display, only that output is available and temporary displays are disabled.")
			fmt.Fprintln(flag.CommandLine.Output(), "View only by default. For LAN or Tailscale, see tailremote-host --help.")
			flag.PrintDefaults()
		}
	}
	flag.Parse()
	if len(selected) != 0 && !g.has(fileGrant) {
		return errors.New("--offer requires --files or --full-access")
	}
	tty, err := os.OpenFile("/dev/tty", os.O_WRONLY, 0)
	if err != nil {
		return deliveryFailed
	}
	defer tty.Close()
	if !protocol.bridge && display == "" {
		return errors.New("The preview requires --display OUTPUT.")
	}
	if os.Geteuid() == 0 || flag.NArg() != 0 {
		return errors.New("Run as your desktop user. See --help for supported options.")
	}
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM, syscall.SIGHUP)
	defer stop()
	key := tailcat.NewPrivateKey()
	key.Public.RegionID = -1
	info := key.Public
	unavailable := errors.New("Cannot reach relay. Sharing stopped.")
	if info.Expand(ctx, tailcat.ExpandForServer) != nil || len(info.Region) != 1 || info.Region[0].RegionID <= 0 {
		return unavailable
	}
	region := info.Region[0]
	key.Public.RegionID = region.RegionID
	server := &tailcat.Server{Key: key.Private, PresharedKey: key.Public.PresharedKey, Region: region, Logf: logger.Discard}
	ln, err := server.Listen(ctx, "tcp", ":"+strconv.Itoa(wire.Port))
	if err != nil {
		return unavailable
	}
	defer server.Close()
	defer ln.Close()
	expires := time.Now().Add(5 * time.Minute)
	var code [32]byte
	rand.Read(code[:])
	rights := "view only"
	if g.has(controlGrant) {
		rights = "control of the entire session"
	}
	if protocol.bridge {
		rights = g.description()
		if g.has(fileGrant) {
			rights += fmt.Sprintf("\nUploads to ~/Downloads/TailRemote · %d explicit offers · 64 MiB per file", len(selected))
		}
	}
	scope := "only " + display + " (no temporary display)"
	if display == "" {
		scope = "all displays and permission for one temporary display"
	}
	_, err = fmt.Fprintf(tty, "TailRemote · %s · %s · --control permits keyboard and pointer access to the entire login session · Ctrl+C to stop\nPrivate link (expires %s):\nhttps://phenome.github.io/tailremote/#v=1&a=%s&e=%d\nSend separately. Pairing code: %s\n", scope, rights, expires.Format(time.RFC3339), key.Public.Addr(), expires.Unix(), base64.RawURLEncoding.EncodeToString(code[:]))
	if err != nil {
		return deliveryFailed
	}
	defer fmt.Fprintln(tty, "Sharing stopped.")
	conn, err := admit(ctx, ln, expires, code)
	if err != nil {
		return err
	}
	defer conn.Close()
	defer context.AfterFunc(ctx, func() { conn.Close() })()
	if _, err = fmt.Fprintln(tty, "Paired. Ctrl+C to stop."); err != nil {
		return deliveryFailed
	}
	return session(ctx, conn, display, *g)
}
