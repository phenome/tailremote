package main

import (
	"encoding/base64"
	"fmt"

	"github.com/go-json-experiment/json"
	"github.com/go-json-experiment/json/jsontext"
	"github.com/phenome/tailremote/link/internal/wire"
)

const (
	maxAuxRecord  = 12288
	maxAuxControl = 4096
)

type auxRecord struct {
	T     string                    `json:"t"`
	Epoch uint32                    `json:"epoch"`
	Lane  string                    `json:"lane"`
	ID    uint32                    `json:"id"`
	Op    string                    `json:"op"`
	Body  map[string]jsontext.Value `json:"body"`
}

func (a auxRecord) allowed(g grants) bool {
	switch a.Lane {
	case "audio":
		return g.has(audioGrant)
	case "clip":
		return g.has(clipGrant)
	case "file":
		return g.has(fileGrant)
	case "probe":
		return g.has(controlGrant | fileGrant)
	}
	return false
}

func (a auxRecord) denial() wire.Record {
	message := map[string]string{"audio": "Sound not permitted", "clip": "Clipboard not permitted", "file": "File sharing not permitted", "probe": "Control not permitted"}[a.Lane]
	return wire.Control(fmt.Sprintf(`{"t":"aux","epoch":%d,"lane":%q,"id":%d,"op":"done","body":{"ok":false,"code":"denied","error":%q}}`, a.Epoch, a.Lane, a.ID, message))
}

// The track endpoints validate feature metadata. Both directions share the
// byte bounds and only the host can produce sound, readiness or a receipt.
func parseAux(raw []byte, host bool) (auxRecord, bool) {
	var a auxRecord
	if len(raw) > maxAuxRecord || json.Unmarshal(raw, &a, json.RejectUnknownMembers(true)) != nil ||
		a.T != "aux" || a.Epoch == 0 || a.ID == 0 || a.Body == nil || !a.allowed(fullAccess) ||
		len(raw) > maxAuxControl && a.Op != "chunk" {
		return a, false
	}
	data := a.Lane == "clip" || a.Lane == "file"
	switch a.Op {
	case "start":
		return a, !host && a.Lane == "audio" && len(a.Body) == 0
	case "cancel":
		return a, !host && a.Lane != "probe" && len(a.Body) == 0
	case "get", "put":
		return a, !host && data
	case "offers":
		return a, !host && a.Lane == "file"
	case "target":
		return a, !host && a.Lane == "probe"
	case "check", "finish":
		return a, !host && data && len(a.Body) == 0
	case "end":
		return a, data && len(a.Body) == 0
	case "ack":
		return a, data && len(a.Body) == 1 && number(a.Body["next"], 1<<53-1)
	case "chunk", "packet":
		maxBytes := 8192
		if a.Op == "packet" {
			if !host || a.Lane != "audio" || len(a.Body) != 3 || !number(a.Body["seq"], 1<<32-1) || !number(a.Body["ptsUs"], 1<<53-1) {
				return a, false
			}
			maxBytes = 1200
		} else if !data || len(a.Body) != 2 || !number(a.Body["offset"], 1<<53-1) {
			return a, false
		}
		var encoded string
		if json.Unmarshal(a.Body["data"], &encoded) != nil || len(encoded) > base64.StdEncoding.EncodedLen(maxBytes) {
			return a, false
		}
		b, err := base64.StdEncoding.Strict().DecodeString(encoded)
		return a, err == nil && len(b) > 0 && len(b) <= maxBytes && base64.StdEncoding.EncodeToString(b) == encoded
	case "ready":
		return a, host && (data || a.Lane == "audio")
	case "working":
		return a, host && data
	case "done":
		return a, host
	}
	return a, false
}

func number(v jsontext.Value, max uint64) bool {
	var n uint64
	return v.Kind() == '0' && json.Unmarshal(v, &n) == nil && n <= max
}

func greeting(raw string, pinned bool, g grants) string {
	public := fmt.Sprintf(`{"t":"bridge","v":2,"control":%t,"pinned":%t}`, g.has(controlGrant), pinned)
	expected := public
	if g&^controlGrant != 0 {
		expected = public[:len(public)-1] + fmt.Sprintf(`,"aux":1,"mask":%d}`, g)
	}
	if raw != expected {
		return ""
	}
	return public
}

func validStatus(raw []byte, g grants) bool {
	var m struct {
		Body map[string]jsontext.Value `json:"body"`
	}
	if json.Unmarshal(raw, &m) != nil {
		return false
	}
	v, ok := m.Body["aux"]
	if !ok {
		return g&^controlGrant == 0
	}
	var caps struct {
		V         int   `json:"v"`
		Audio     *bool `json:"audio"`
		Clipboard *bool `json:"clipboard"`
		Files     *bool `json:"files"`
	}
	return json.Unmarshal(v, &caps, json.RejectUnknownMembers(true)) == nil && caps.V == 1 &&
		caps.Audio != nil && *caps.Audio == g.has(audioGrant) && caps.Clipboard != nil && *caps.Clipboard == g.has(clipGrant) && caps.Files != nil && *caps.Files == g.has(fileGrant)
}
