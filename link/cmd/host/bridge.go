package main

import (
	"encoding/base64"
	"strings"

	"github.com/go-json-experiment/json"
	"github.com/go-json-experiment/json/jsontext"
)

func validDisplayName(name string) bool {
	return name != "" && len(name) <= 63 && !strings.ContainsRune(name, 0)
}

// The native endpoint receives only scoped commands. Decode input here so
// both the encoded and decoded size limits apply before native dispatch.
func bridgeCommand(msg string, control bool) (string, uint32, string) {
	const bad = "protocol_failed"
	var fields map[string]jsontext.Value
	if len(msg) > 1024 || json.Unmarshal([]byte(msg), &fields) != nil {
		return "", 0, bad
	}
	var kind string
	if json.Unmarshal(fields["t"], &kind) != nil {
		return "", 0, bad
	}
	if kind == "sync" && len(fields) == 2 {
		var nonce uint32
		if json.Unmarshal(fields["nonce"], &nonce) == nil && nonce > 0 {
			return msg, 0, ""
		}
		return "", 0, bad
	}
	if kind == "rpc" {
		var req struct {
			ID   uint32         `json:"id"`
			Op   string         `json:"op"`
			Body jsontext.Value `json:"body"`
			Type string         `json:"t"`
		}
		if json.Unmarshal([]byte(msg), &req, json.RejectUnknownMembers(true)) != nil || req.ID == 0 {
			return "", 0, bad
		}
		switch req.Op {
		case "status":
			if len(fields) != 3 {
				return "", 0, bad
			}
		case "select", "remove":
			var body struct {
				Display string `json:"displayID"`
			}
			if json.Unmarshal(req.Body, &body, json.RejectUnknownMembers(true)) != nil || !validDisplayName(body.Display) {
				return "", 0, bad
			}
		case "create", "mode":
			var body struct {
				Display jsontext.Value `json:"displayID"`
				Width   *int64         `json:"width"`
				Height  *int64         `json:"height"`
				HiDPI   *bool          `json:"hiDPI"`
			}
			var name string
			if json.Unmarshal(req.Body, &body, json.RejectUnknownMembers(true)) != nil ||
				body.Width == nil || body.Height == nil || body.HiDPI == nil ||
				(body.Display != nil) != (req.Op == "mode") ||
				body.Display != nil && (json.Unmarshal(body.Display, &name) != nil || !validDisplayName(name)) {
				return "", 0, bad
			}
		case "stream", "stats", "stop":
			var body struct {
				Session string `json:"sessionID"`
				Epoch   uint32 `json:"epoch"`
				Saver   *bool  `json:"dataSaver"`
			}
			if json.Unmarshal(req.Body, &body, json.RejectUnknownMembers(true)) != nil || body.Session != "desktop" || body.Epoch == 0 || (body.Saver != nil) != (req.Op == "stream") {
				return "", 0, bad
			}
		default:
			return "", 0, "unsupported"
		}
		return msg, req.ID, ""
	}
	var epoch uint32
	if json.Unmarshal(fields["epoch"], &epoch) != nil || epoch == 0 {
		return "", 0, bad
	}
	if (kind == "idr" || kind == "presented") && len(fields) == 2 {
		return msg, 0, ""
	}
	if kind != "input" || len(fields) != 3 {
		return "", 0, bad
	}
	if !control {
		return "", 0, "control_denied"
	}
	var encoded string
	if json.Unmarshal(fields["data"], &encoded) != nil {
		return "", 0, bad
	}
	data, err := base64.StdEncoding.Strict().DecodeString(encoded)
	if err != nil || len(data) < 2 || len(data) > 200 || base64.StdEncoding.EncodeToString(data) != encoded {
		return "", 0, bad
	}
	values := make([]int, len(data))
	for i, v := range data {
		values[i] = int(v)
	}
	body, _ := json.Marshal(map[string]any{"t": "input", "epoch": epoch, "data": values})
	return string(body), 0, ""
}
