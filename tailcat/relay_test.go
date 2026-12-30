package main

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"encoding/json"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
	"github.com/pion/rtp/codecs"
	"github.com/pion/webrtc/v4"
	"github.com/pion/webrtc/v4/pkg/media"
)

const h264Offer = "v=0\r\na=rtpmap:102 H264/90000\r\na=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f\r\n"

func units(headers ...byte) []byte { // a frame with a picture, and small units before it
	var f []byte
	for i, b := range headers {
		size := 20
		if i == len(headers)-1 {
			size = 3000
		}
		f = append(append(f, 0, 0, 0, 1, b, 1), bytes.Repeat([]byte{7}, size)...)
	}
	return f
}

func TestAssembler(t *testing.T) {
	key, delta := units(0x67, 0x68, 0x65), units(0x41)
	var a assembler
	var pay codecs.H264Payloader
	seq := uint16(65530)
	add := func(frame []byte, lose int) (got []byte) {
		parts := pay.Payload(1200, frame)
		for i, b := range parts {
			seq++
			if i != lose {
				if f := a.add(&rtp.Packet{Header: rtp.Header{SequenceNumber: seq, Marker: i == len(parts)-1}, Payload: b}); f != nil {
					got = f
				}
			}
		}
		return
	}
	if !bytes.Equal(add(key, -1), key) || !bytes.Equal(add(delta, -1), delta) {
		t.Error("whole frames did not pass")
	}
	if add(delta, 1) != nil || add(delta, -1) != nil || !a.broken.Load() {
		t.Error("a frame passed after a gap")
	}
	if add(append(units(0x65), key...), 1) != nil {
		t.Error("a key frame without its first part passed")
	}
	if !bytes.Equal(add(key, -1), key) || !bytes.Equal(add(delta, -1), delta) || a.broken.Load() {
		t.Error("no recovery with a key frame")
	}
	if add(bytes.Repeat(units(0x65), 400), -1) != nil {
		t.Error("a frame above the limit passed")
	}
}

// A viewer is the browser's end of the stream.
type viewer struct {
	net.Conn
	r *bufio.Reader
}

func open(t *testing.T, proxy, body string) (*viewer, *http.Response) {
	c, err := net.Dial("tcp", strings.TrimPrefix(proxy, "http://"))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	c.SetDeadline(time.Now().Add(15 * time.Second))
	req, _ := http.NewRequest("POST", proxy+"/tailcat/relay", strings.NewReader(body))
	req.Header.Set("Connection", "Upgrade")
	req.Header.Set("Upgrade", "tailremote")
	req.Write(c)
	p := &viewer{c, bufio.NewReader(c)}
	res, err := http.ReadResponse(p.r, req)
	if err != nil {
		t.Fatal(err)
	}
	return p, res
}

func (p *viewer) send(kind byte, b string) {
	p.Write(append(append(binary.BigEndian.AppendUint32(nil, uint32(len(b)+1)), kind), b...))
}

// next returns the next message of this kind.
func (p *viewer) next(t *testing.T, kind byte) []byte {
	t.Helper()
	for {
		var n uint32
		if err := binary.Read(p.r, binary.BigEndian, &n); err != nil {
			t.Fatal("no message of kind", kind, err)
		}
		m := make([]byte, n)
		io.ReadFull(p.r, m)
		if m[0] == kind {
			return m[1:]
		}
	}
}

func proxyTo(t *testing.T, host http.HandlerFunc) string {
	h := httptest.NewServer(host)
	t.Cleanup(h.Close)
	u, _ := url.Parse(h.URL)
	port, _ := strconv.Atoi(u.Port())
	p := httptest.NewServer(newProxy(uint16(port), "secret", nil))
	t.Cleanup(p.Close)
	return p.URL
}

func TestRelay(t *testing.T) {
	m := &webrtc.MediaEngine{}
	m.RegisterDefaultCodecs()
	reg := &interceptor.Registry{}
	webrtc.ConfigureTWCCHeaderExtensionSender(m, reg)
	host, err := webrtc.NewAPI(webrtc.WithMediaEngine(m), webrtc.WithInterceptorRegistry(reg)).NewPeerConnection(webrtc.Configuration{})
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	video, _ := webrtc.NewTrackLocalStaticSample(webrtc.RTPCodecCapability{MimeType: webrtc.MimeTypeH264}, "v", "v")
	audio, _ := webrtc.NewTrackLocalStaticSample(webrtc.RTPCodecCapability{MimeType: webrtc.MimeTypeOpus}, "a", "a")
	sender, _ := host.AddTrack(video)
	reports := make(chan rtcp.Packet, 100)
	go func() {
		for {
			packets, _, err := sender.ReadRTCP()
			if err != nil {
				return
			}
			for _, p := range packets {
				reports <- p
			}
		}
	}()
	host.OnDataChannel(func(d *webrtc.DataChannel) {
		d.OnMessage(func(m webrtc.DataChannelMessage) { // an echo with the channel's name
			if m.IsString {
				d.SendText(d.Label() + string(m.Data))
			} else {
				d.Send(append([]byte(d.Label()), m.Data...))
			}
		})
	})
	proxy := proxyTo(t, func(w http.ResponseWriter, r *http.Request) {
		more := r.URL.Path == "/api/sessions/s/audio"
		if r.Method != "POST" || r.URL.Path != "/api/offer" && !more || r.Header.Get("X-TailRemote-Tailcat") != "secret" || r.Header.Get("Upgrade") != "" {
			t.Error("request", r.Method, r.URL, r.Header)
		}
		var o struct {
			SDP       string
			Audio     bool
			DisplayID string
		}
		json.NewDecoder(r.Body).Decode(&o)
		if !strings.HasSuffix(o.SDP, "\r\n"+relayed) {
			t.Error("the host does not know that the viewer is behind a relay")
		}
		if more { // the viewer has turned the sound on
			host.AddTrack(audio)
		} else if o.Audio || o.DisplayID != "d" || strings.Contains(o.SDP, "m=audio") || !strings.Contains(o.SDP, "a=candidate") {
			t.Errorf("offer %+v", o)
		}
		host.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeOffer, SDP: o.SDP})
		answer, _ := host.CreateAnswer(nil)
		gathered := webrtc.GatheringCompletePromise(host)
		host.SetLocalDescription(answer)
		<-gathered
		json.NewEncoder(w).Encode(map[string]string{"sdp": host.LocalDescription().SDP, "sessionID": "s"})
	})
	body, _ := json.Marshal(map[string]any{"sdp": h264Offer, "displayID": "d", "audio": false})
	p, res := open(t, proxy, string(body))
	if res.StatusCode != http.StatusSwitchingProtocols {
		t.Fatal(res.Status)
	}
	p.send(kindText, "early") // waits for the host
	if b := p.next(t, kindAnswer); !bytes.Contains(b, []byte(`"sessionID":"s"`)) {
		t.Errorf("answer %s", b)
	}
	if b := p.next(t, kindText); string(b) != "inputearly" {
		t.Errorf("text %q", b)
	}
	p.send(kindBytes, "b")
	if b := p.next(t, kindBytes); string(b) != "inputb" {
		t.Errorf("bytes %q", b)
	}

	frame := units(0x65)
	video.WriteSample(media.Sample{Data: frame, Duration: time.Millisecond})
	if b := p.next(t, kindVideo); !bytes.Equal(b, frame) {
		t.Error("frame", len(b))
	}
	select {
	case r := <-reports:
		t.Errorf("reported before the browser had the frame: %v", r)
	case <-time.After(150 * time.Millisecond):
	}
	p.send(kindShown, "")
	select {
	case r := <-reports:
		if cc, ok := r.(*rtcp.TransportLayerCC); !ok || cc.PacketStatusCount != 3 {
			t.Errorf("report %v", r)
		}
	case <-time.After(5 * time.Second):
		t.Error("no report")
	}

	p.send(kindWantAudio, "")
	p.send(kindWantAudio, "") // changes nothing
	done := make(chan struct{})
	go func() {
		for {
			select {
			case <-done:
				return
			case <-time.After(20 * time.Millisecond):
				audio.WriteSample(media.Sample{Data: []byte("sound"), Duration: 20 * time.Millisecond})
			}
		}
	}()
	if b := p.next(t, kindAudio); string(b) != "sound" {
		t.Errorf("sound %q", b)
	}
	close(done)

	// Many large messages: the relay waits for the host and loses none.
	go func() {
		for range 200 {
			p.send(kindBytes, strings.Repeat("x", 60000))
		}
	}()
	for range 200 {
		if b := p.next(t, kindBytes); len(b) != 60005 {
			t.Fatal("message", len(b))
		}
	}

	host.Close()
	if _, err := io.Copy(io.Discard, p.r); err != nil {
		t.Error("the stream did not end with the host's session", err)
	}
	for range 100 { // and its place is free
		if len(sessions) == 0 {
			return
		}
		time.Sleep(50 * time.Millisecond)
	}
	t.Error("the relay still runs")
}

func TestArrival(t *testing.T) {
	var s stream
	start := time.Now()
	for i, x := range []struct{ sent, now, want int }{ // milliseconds
		{0, 30, 30},
		{16, 46, 46},
		{32, 182, 112}, // 120 ms late
		{48, 183, 178},
		{64, 184, 184}, // the whole delay is reported
		{1064, 1094, 1094},
	} {
		ms := func(n int) time.Time { return start.Add(time.Duration(n) * time.Millisecond) }
		if got := s.arrival(ms(x.sent), ms(x.now)); !got.Equal(ms(x.want)) {
			t.Errorf("frame %d: %v, not %d ms", i, got.Sub(start), x.want)
		}
	}
}

func TestRelayRefuses(t *testing.T) {
	proxy := proxyTo(t, func(w http.ResponseWriter, r *http.Request) { sendError(w, http.StatusConflict, "host's own error") })
	valid, _ := json.Marshal(map[string]string{"sdp": h264Offer})
	for body, code := range map[string]int{
		string(valid):  http.StatusConflict,
		`{"sdp": 1}`:   http.StatusInternalServerError,
		`{"sdp": "v=0`: http.StatusBadRequest,
		`"` + strings.Repeat("x", maxMessage) + `"`: http.StatusBadRequest,
	} {
		if _, res := open(t, proxy, body); res.StatusCode != code {
			t.Error(len(body), res.Status, code)
		}
	}
	for range maxRelays {
		sessions <- struct{}{}
	}
	if _, res := open(t, proxy, string(valid)); res.StatusCode != http.StatusServiceUnavailable {
		t.Error("too many", res.Status)
	}
	for range maxRelays {
		<-sessions
	}
	n := 0
	readMessages(bytes.NewReader([]byte{0, 0, 0, 2, 5, 5, 0x7f, 0, 0, 0, 1}), func(byte, []byte) error { n++; return nil })
	if n != 1 {
		t.Error("a message above the limit passed")
	}
}
