package main

import (
	"io"
	"net/http"
	"strings"
	"syscall/js"
	"testing"
)

type answer struct {
	status int
	body   string
}

func (a answer) RoundTrip(r *http.Request) (*http.Response, error) {
	return &http.Response{StatusCode: a.status, ContentLength: int64(len(a.body)), Body: io.NopCloser(strings.NewReader(a.body)), Request: r}, nil
}

// A host may refuse a stream. The page has to see why, and its handler for
// messages must not get anything else.
func TestRefusedStream(t *testing.T) {
	for _, want := range []answer{{401, `{"authRequired":true}`}, {404, "{}"}, {409, `{"code":"reverse-control"}`}, {502, "{}"}, {503, "{}"}} {
		var loaded int
		onmessage := js.FuncOf(func(_ js.Value, a []js.Value) any { t.Errorf("%d: message %v", want.status, a[0]); return nil })
		onprogress := js.FuncOf(func(_ js.Value, a []js.Value) any { loaded = a[0].Int(); return nil })
		none := js.Undefined()
		result := make(chan js.Value)
		done := js.FuncOf(func(_ js.Value, a []js.Value) any { go func() { result <- a[0] }(); return nil })
		tunnel := &tunnel{http: &http.Client{Transport: want}}
		tunnel.request(none, []js.Value{js.ValueOf("POST"), js.ValueOf("/tailcat/relay"), js.ValueOf([]any{}), none, none, none, onmessage.Value, onprogress.Value}).(js.Value).Call("then", done, done)
		res := <-result
		if status := res.Get("status"); status.IsUndefined() || status.Int() != want.status {
			t.Errorf("%d: %v", want.status, res.Call("toString"))
			continue
		}
		body := make([]byte, res.Get("body").Length())
		js.CopyBytesToGo(body, res.Get("body"))
		if string(body) != want.body || loaded != len(body) {
			t.Errorf("%d: %q, %d loaded", want.status, body, loaded)
		}
	}
}
