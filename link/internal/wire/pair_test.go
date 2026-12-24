package wire_test

import (
	"bytes"
	"io"
	"testing"

	"github.com/phenome/tailremote/link/internal/wire"
)

func TestPair(t *testing.T) {
	for _, tc := range []struct{ reply, reason string }{
		{"", "pair_read_failed"},
		{"bad", "pair_invalid"},
		{`{"t":"error","code":"denied"}`, "denied"},
		{`{"t":"error","code":"expired"}`, "expired"},
		{`{"t":"unknown"}`, "pair_invalid"},
		{`{"t":"error","code":"other"}`, "pair_invalid"},
		{`{"t":"error","code":"bad","code":"denied"}`, "pair_invalid"},
		{`{"t":"paired"}`, "pair_invalid"},
		{`{"t":"paired","ends":0}`, "pair_invalid"},
		{`{"t":"paired","ends":1893456789}`, ""},
	} {
		var buf bytes.Buffer
		if tc.reply == "bad" {
			buf.WriteString("\x00\x00\x00\x02\x01{")
		} else if tc.reply != "" {
			wire.Control(tc.reply).Write(&buf)
		}
		reply, reason := wire.Pair(struct {
			io.Reader
			io.Writer
		}{&buf, io.Discard}, "secret")
		if reason != tc.reason || reason == "" && string(reply) != tc.reply {
			t.Errorf("%s: got %q, want %q", tc.reply, reason, tc.reason)
		}
	}
	r, w := io.Pipe()
	r.Close()
	if _, reason := wire.Pair(struct {
		io.Reader
		io.Writer
	}{r, w}, "secret"); reason != "pair_write_failed" {
		t.Errorf("closed pipe: %q", reason)
	}
}
