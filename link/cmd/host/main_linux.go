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

var deliveryFailed = errors.New("Could not display the private link. Sharing stopped.")

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run() error {
	tty, err := os.OpenFile("/dev/tty", os.O_WRONLY, 0)
	if err != nil {
		return deliveryFailed
	}
	defer tty.Close()
	log.SetOutput(io.Discard)
	display := flag.String("display", "", "Wayland output name")
	control := flag.Bool("control", false, "allow control of your entire session")
	flag.Parse()
	if os.Geteuid() == 0 || flag.NArg() != 0 || !regexp.MustCompile(`^[a-zA-Z0-9_.:-]{1,63}$`).MatchString(*display) {
		return errors.New("Run as your desktop user with --display OUTPUT and optional --control.")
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
	if *control {
		rights = "control of the entire session"
	}
	_, err = fmt.Fprintf(tty, "TailRemote · %s · %s · Ctrl+C to stop\nPrivate link (expires %s):\nhttps://phenome.github.io/tailremote/#v=1&a=%s&e=%d\nSend separately. Pairing code: %s\n", *display, rights, expires.Format(time.RFC3339), key.Public.Addr(), expires.Unix(), base64.RawURLEncoding.EncodeToString(code[:]))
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
	return session(ctx, conn, *display, *control)
}
