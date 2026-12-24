// Package wire reads and writes complete TailRemote records.
package wire

import (
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"unicode/utf8"
)

const (
	Port      = 45900
	MaxJSON   = 65536
	MaxRecord = 4194304
	JSON      = 1
)

var ErrRecord = errors.New("invalid record")

// ReadControl rejects binary data before allocating a viewer-controlled length.
func ReadControl(r io.Reader, limit int) ([]byte, error) {
	var header [5]byte
	if _, err := io.ReadFull(r, header[:]); err != nil {
		return nil, err
	}
	n := binary.BigEndian.Uint32(header[:4])
	if n < 2 || n > MaxRecord || n > MaxJSON+1 || int(n)-1 > limit || header[4] != JSON {
		return nil, ErrRecord
	}
	body := make([]byte, n-1)
	if _, err := io.ReadFull(r, body); err != nil {
		return nil, err
	}
	if !utf8.Valid(body) || !json.Valid(body) || body[0] != '{' {
		return nil, ErrRecord
	}
	return body, nil
}

func WriteControl(w io.Writer, body []byte) error {
	if len(body) > MaxJSON || !json.Valid(body) || !utf8.Valid(body) || body[0] != '{' {
		return ErrRecord
	}
	b := make([]byte, 5+len(body))
	binary.BigEndian.PutUint32(b, uint32(1+len(body)))
	b[4] = JSON
	copy(b[5:], body)
	n, err := w.Write(b)
	if err == nil && n != len(b) {
		return io.ErrShortWrite
	}
	return err
}
