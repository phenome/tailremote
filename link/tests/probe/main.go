// Drive the real CLI's virtual port with invalid and incomplete requests.
// Credentials arrive through a pipe and are never printed.
package main

import (
	"bufio"
	"context"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"log"
	"os"
	"time"

	"github.com/tailscale/tailcat"
	"tailscale.com/types/logger"
)

func main() {
	log.SetOutput(io.Discard)
	var invite struct {
		Address tailcat.Addr
		Code    string
	}
	if json.NewDecoder(os.Stdin).Decode(&invite) != nil {
		os.Exit(1)
	}
	cl := &tailcat.Client{Server: invite.Address, Logf: logger.Discard}
	defer cl.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	for {
		p, stop := context.WithTimeout(ctx, time.Second)
		_, err := cl.Ping(p)
		stop()
		if err == nil {
			break
		}
		if ctx.Err() != nil {
			os.Exit(1)
		}
	}
	hello := `{"t":"hello","v":1,"k":"` + invite.Code + `"}`
	denied := func(label string, kind byte, size uint32, body string) {
		c, err := cl.DialTCPPort(ctx, 45900)
		if err != nil {
			panic("dial failed")
		}
		defer c.Close()
		c.SetDeadline(time.Now().Add(7 * time.Second))
		if size == 0 {
			size = uint32(len(body) + 1)
		}
		header := binary.BigEndian.AppendUint32(nil, size)
		if _, err = c.Write(append(append(header, kind), body...)); err != nil {
			panic("write failed")
		}
		r := bufio.NewReader(c)
		var length uint32
		if binary.Read(r, binary.BigEndian, &length) != nil || length > 512 {
			panic(label)
		}
		response := make([]byte, length)
		if _, err = io.ReadFull(r, response); err != nil || string(response) != "\x01"+`{"t":"error","code":"denied"}` {
			panic(label)
		}
	}
	denied("duplicate fields", 1, 0, `{"k":"bad","t":"hello","v":1,"k":"`+invite.Code+`"}`)
	denied("missing code", 1, 0, `{"t":"hello","v":1}`)
	denied("binary", 2, 0, hello)
	denied("oversized", 1, 0xffffffff, "")
	denied("oversized hello", 1, 514, "")
	denied("wrong version", 1, 0, `{"t":"hello","v":2,"k":"`+invite.Code+`"}`)
	denied("throttled", 1, 0, hello)
	fmt.Println("PASS malformed, unauthorized and throttled handshakes")
}
