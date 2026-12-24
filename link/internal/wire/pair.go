package wire

import (
	"errors"
	"io"

	"github.com/go-json-experiment/json"
	"github.com/go-json-experiment/json/jsontext"
)

// Pair returns only a validated paired response or a public close reason.
func Pair(conn io.ReadWriter, code string) ([]byte, string) {
	hello, _ := json.Marshal(map[string]any{"t": "hello", "v": 1, "k": code})
	if WriteControl(conn, hello) != nil {
		return nil, "pair_write_failed"
	}
	first, err := ReadControl(conn, 512)
	if err != nil && !errors.Is(err, ErrRecord) {
		return nil, "pair_read_failed"
	}
	var fields map[string]jsontext.Value
	var kind, reason string
	var ends int64
	if err == nil && json.Unmarshal(first, &fields) == nil && len(fields) == 2 && json.Unmarshal(fields["t"], &kind) == nil {
		switch kind {
		case "paired":
			if json.Unmarshal(fields["ends"], &ends) == nil && ends > 0 {
				return first, ""
			}
		case "error":
			if json.Unmarshal(fields["code"], &reason) == nil && (reason == "expired" || reason == "denied") {
				return nil, reason
			}
		}
	}
	return nil, "pair_invalid"
}
