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
	Video     = 2
)

var ErrRecord = errors.New("invalid record")

type Record struct {
	Kind byte
	Body []byte
}

func Control(s string) Record { return Record{JSON, []byte(s)} }

// ReadControl rejects binary data before allocating a viewer-controlled length.
func ReadControl(r io.Reader, limit int) ([]byte, error) {
	rec, err := read(r, limit, false)
	return rec.Body, err
}

// ReadDesktop accepts both worker output and host-to-viewer traffic.
func ReadDesktop(r io.Reader) (Record, error) { return read(r, MaxJSON, true) }

func read(r io.Reader, limit int, video bool) (Record, error) {
	var h [5]byte
	if _, err := io.ReadFull(r, h[:]); err != nil {
		return Record{}, err
	}
	n := binary.BigEndian.Uint32(h[:4])
	if n < 2 || n > MaxRecord || !(h[4] == JSON && n <= MaxJSON+1 && int(n)-1 <= limit || video && h[4] == Video && n > 14) {
		return Record{}, ErrRecord
	}
	rec := Record{h[4], make([]byte, n-1)}
	if _, err := io.ReadFull(r, rec.Body); err != nil {
		return Record{}, err
	}
	if rec.Kind == JSON && !validJSON(rec.Body) {
		return Record{}, ErrRecord
	}
	return rec, nil
}
func validJSON(b []byte) bool {
	return len(b) > 0 && len(b) <= MaxJSON && b[0] == '{' && utf8.Valid(b) && json.Valid(b)
}

func WriteControl(w io.Writer, body []byte) error { return (Record{JSON, body}).Write(w) }
func (r Record) Write(w io.Writer) error {
	if !(r.Kind == JSON && validJSON(r.Body) || r.Kind == Video && len(r.Body) > 13 && len(r.Body) < MaxRecord) {
		return ErrRecord
	}
	b := make([]byte, 5+len(r.Body))
	binary.BigEndian.PutUint32(b, uint32(1+len(r.Body)))
	b[4] = r.Kind
	copy(b[5:], r.Body)
	n, err := w.Write(b)
	if err == nil && n != len(b) {
		return io.ErrShortWrite
	}
	return err
}
