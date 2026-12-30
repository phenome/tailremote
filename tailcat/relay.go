package main

import (
	"bufio"
	"bytes"
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"net/http/httputil"
	"regexp"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/pion/ice/v4"
	"github.com/pion/interceptor"
	"github.com/pion/interceptor/pkg/twcc"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
	"github.com/pion/rtp/codecs"
	"github.com/pion/webrtc/v4"
)

// Without a direct path this helper is the host's viewer: it ends the WebRTC
// session on this computer and passes whole frames, sound and data channel
// messages through the tunnel, as one stream for each session. Each message is
// a 4 byte length, a kind and the content.
const (
	kindAnswer    = iota // the host's reply to the offer, once the connection to it works
	kindVideo            // a frame
	kindAudio            // an Opus packet
	kindText             // on the data channel "input"
	kindBytes            // on the data channel "input"
	kindMouse            // on the data channel "mouse"
	kindShown            // the browser has taken a frame
	kindPing             // answered with the same
	kindWantAudio        // the viewer has turned the sound on
)

const (
	maxRelays  = 8 // as many as the host has sessions
	maxMessage = 1 << 20
	silence    = 10 * time.Second // the page pings every 2 seconds
	maxLag     = 2 * time.Second
	// The host takes 65 ms of sudden extra delay for a change of the network, and
	// then does not slow down for half a second. A relay delays like that all the time.
	maxJump = 50 * time.Millisecond
)

var sessions = make(chan struct{}, maxRelays)

const twccURI = "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01"

// A stream is the connection to one page.
type stream struct {
	net.Conn
	in    *bufio.Reader
	write sync.Mutex

	mu       sync.Mutex
	unshown  []frame // on their way to the browser
	feedback *twcc.Recorder
	ssrc     uint32
	last     struct{ sent, arrived time.Time } // of the last frame which was shown
}

type frame struct {
	sent    time.Time
	packets []uint16
}

func (s *stream) Read(b []byte) (int, error) {
	s.SetReadDeadline(time.Now().Add(silence))
	return s.in.Read(b)
}

func (s *stream) send(kind byte, b []byte) error {
	s.write.Lock()
	defer s.write.Unlock()
	s.SetWriteDeadline(time.Now().Add(silence))
	h := binary.BigEndian.AppendUint32(make([]byte, 0, 5+len(b)), uint32(len(b)+1))
	_, err := s.Conn.Write(append(append(h, kind), b...))
	return err
}

// lags reports whether the browser is so far behind that new frames would only
// add to the delay.
func (s *stream) lags() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return len(s.unshown) > 0 && time.Since(s.unshown[0].sent) > maxLag
}

// shown reports a frame's packets to the host's bandwidth control as received,
// so that it adapts to the relay and the browser, not to this computer.
func (s *stream) shown() {
	s.mu.Lock()
	defer s.mu.Unlock()
	if len(s.unshown) == 0 {
		return
	}
	at := s.arrival(s.unshown[0].sent, time.Now())
	for _, p := range s.unshown[0].packets {
		s.feedback.Record(s.ssrc, p, at.UnixMicro())
	}
	s.unshown = s.unshown[1:]
}

// arrival returns when to report a frame as received: now, but a sudden delay
// is spread over several frames.
func (s *stream) arrival(sent, now time.Time) time.Time {
	if limit := s.last.arrived.Add(sent.Sub(s.last.sent) + maxJump); !s.last.sent.IsZero() && now.After(limit) {
		now = limit
	}
	s.last.sent, s.last.arrived = sent, now
	return now
}

var videoCodec = regexp.MustCompile(`(?m)^a=rtpmap:(\d+) H264/90000`)

// newViewer returns a connection which can receive what the browser can.
func newViewer(browser string) (*webrtc.PeerConnection, error) {
	m := &webrtc.MediaEngine{}
	err := m.RegisterCodec(webrtc.RTPCodecParameters{RTPCodecCapability: webrtc.RTPCodecCapability{MimeType: webrtc.MimeTypeOpus, ClockRate: 48000, Channels: 2, SDPFmtpLine: "minptime=10;useinbandfec=1;stereo=1"}, PayloadType: 111}, webrtc.RTPCodecTypeAudio)
	for i, c := range videoCodec.FindAllStringSubmatch(browser, 15) {
		_, format, _ := strings.Cut(browser, "a=fmtp:"+c[1]+" ")
		format, _, _ = strings.Cut(format, "\r\n")
		err = errors.Join(err, m.RegisterCodec(webrtc.RTPCodecParameters{RTPCodecCapability: webrtc.RTPCodecCapability{MimeType: webrtc.MimeTypeH264, ClockRate: 90000, SDPFmtpLine: format,
			RTCPFeedback: []webrtc.RTCPFeedback{{Type: "nack", Parameter: "pli"}, {Type: "transport-cc"}}}, PayloadType: webrtc.PayloadType(96 + i)}, webrtc.RTPCodecTypeVideo))
	}
	err = errors.Join(err, m.RegisterHeaderExtension(webrtc.RTPHeaderExtensionCapability{URI: twccURI}, webrtc.RTPCodecTypeVideo))
	if err != nil {
		return nil, err
	}
	local := net.IP(localAddr().AsSlice())
	s := webrtc.SettingEngine{}
	s.SetICEMulticastDNSMode(ice.MulticastDNSModeDisabled)
	s.SetNetworkTypes([]webrtc.NetworkType{webrtc.NetworkTypeUDP4})
	s.SetIncludeLoopbackCandidate(true)
	s.SetIPFilter(local.Equal)
	s.SetICETimeouts(5*time.Second, 5*time.Second, 2*time.Second)
	none := &interceptor.Registry{} // Pion would send its own feedback
	return webrtc.NewAPI(webrtc.WithMediaEngine(m), webrtc.WithSettingEngine(s), webrtc.WithInterceptorRegistry(none)).NewPeerConnection(webrtc.Configuration{})
}

// relayed tells the host's bandwidth control that the viewer is behind a relay.
const relayed = "a=x-tailremote-relay\r\n"

var errAnswered = errors.New("answered")

func relay(w http.ResponseWriter, r *http.Request, host httputil.ReverseProxy) {
	select {
	case sessions <- struct{}{}:
		defer func() { <-sessions }()
	default:
		sendError(w, http.StatusServiceUnavailable, "Too many relayed viewers.")
		return
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, maxMessage))
	var request map[string]any
	if err != nil || json.Unmarshal(body, &request) != nil {
		sendError(w, http.StatusBadRequest, "The request did not arrive completely.")
		return
	}
	browser, _ := request["sdp"].(string)
	pc, err := newViewer(browser)
	if err != nil {
		sendError(w, http.StatusBadRequest, "This browser's request is not valid: "+err.Error())
		return
	}
	defer pc.Close()
	input, err := pc.CreateDataChannel("input", nil)
	mouse, err1 := pc.CreateDataChannel("mouse", &webrtc.DataChannelInit{Ordered: new(false), MaxRetransmits: new(uint16(0))})
	receive := webrtc.RTPTransceiverInit{Direction: webrtc.RTPTransceiverDirectionRecvonly}
	_, err2 := pc.AddTransceiverFromKind(webrtc.RTPCodecTypeVideo, receive)
	var err3 error
	if request["audio"] == true {
		_, err3 = pc.AddTransceiverFromKind(webrtc.RTPCodecTypeAudio, receive)
	}
	offer, err4 := pc.CreateOffer(nil)
	if err = errors.Join(err, err1, err2, err3, err4); err == nil {
		gathered := webrtc.GatheringCompletePromise(pc)
		if err = pc.SetLocalDescription(offer); err == nil {
			<-gathered
		}
	}
	if err != nil {
		sendError(w, http.StatusInternalServerError, "The relayed connection could not start: "+err.Error())
		return
	}

	request["sdp"] = pc.LocalDescription().SDP + relayed
	reply := ask(w, r, host, "/api/offer", request)
	var answer struct{ SDP, SessionID string }
	if json.Unmarshal(reply, &answer) != nil {
		return
	}

	w.Header().Set("Connection", "Upgrade")
	w.Header().Set("Upgrade", "tailremote")
	w.WriteHeader(http.StatusSwitchingProtocols)
	conn, rw, err := http.NewResponseController(w).Hijack()
	if err != nil {
		return
	}
	defer conn.Close()
	defer context.AfterFunc(over, func() { conn.Close() })()
	s := &stream{Conn: conn, in: rw.Reader, feedback: twcc.NewRecorder(1)}
	opened, gone := make(chan struct{}), make(chan struct{})
	input.OnOpen(func() { close(opened) })
	input.OnMessage(func(m webrtc.DataChannelMessage) {
		if m.IsString {
			s.send(kindText, m.Data)
		} else {
			s.send(kindBytes, m.Data)
		}
	})
	var once sync.Once
	pc.OnConnectionStateChange(func(state webrtc.PeerConnectionState) {
		if state == webrtc.PeerConnectionStateConnected {
			s.send(kindAnswer, reply)
		} else if state >= webrtc.PeerConnectionStateDisconnected {
			once.Do(func() { close(gone); conn.Close() })
		}
	})
	pc.OnTrack(func(t *webrtc.TrackRemote, receiver *webrtc.RTPReceiver) {
		if t.Kind() == webrtc.RTPCodecTypeVideo {
			s.video(pc, t, receiver)
			return
		}
		for {
			p, _, err := t.ReadRTP()
			if err != nil {
				return
			}
			if len(p.Payload) > 0 {
				s.send(kindAudio, p.Payload)
			}
		}
	})
	if pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeAnswer, SDP: answer.SDP}) != nil {
		return
	}
	readMessages(s, func(kind byte, b []byte) error {
		switch kind {
		case kindShown:
			s.shown()
		case kindPing:
			return s.send(kindPing, nil)
		case kindWantAudio:
			if len(pc.GetTransceivers()) > 1 {
				return nil
			}
			pc.AddTransceiverFromKind(webrtc.RTPCodecTypeAudio, receive)
			go func() { // someone at the computer may first have to allow it
				offer, err := pc.CreateOffer(nil)
				if err == nil {
					err = pc.SetLocalDescription(offer)
				}
				b := ask(w, r, host, "/api/sessions/"+answer.SessionID+"/audio", map[string]any{"sdp": offer.SDP + relayed})
				if err != nil || json.Unmarshal(b, &answer) != nil || pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeAnswer, SDP: answer.SDP}) != nil {
					conn.Close() // the app connects again, then with sound
				}
			}()
		case kindText, kindBytes, kindMouse:
			select {
			case <-opened:
			case <-gone:
				return io.EOF
			}
			for input.BufferedAmount()+mouse.BufferedAmount() > maxMessage { // wait for the host
				select {
				case <-time.After(5 * time.Millisecond):
				case <-gone:
					return io.EOF
				}
			}
			switch kind {
			case kindText:
				return input.SendText(string(b))
			case kindBytes:
				return input.Send(b)
			}
			mouse.Send(b) // may get lost
		}
		return nil
	})
}

// ask returns the host's reply. If the host refuses, it passes that on and returns nothing.
func ask(w http.ResponseWriter, r *http.Request, host httputil.ReverseProxy, path string, request map[string]any) (reply []byte) {
	body, _ := json.Marshal(request)
	r.URL.Path, r.Header = path, http.Header{"Content-Type": {"application/json"}}
	r.Body, r.ContentLength = io.NopCloser(bytes.NewReader(body)), int64(len(body))
	host.ModifyResponse = func(res *http.Response) (err error) {
		if res.StatusCode != http.StatusOK {
			return nil // the app shows why
		}
		if reply, err = io.ReadAll(res.Body); err == nil {
			err = errAnswered
		}
		return err
	}
	failed := host.ErrorHandler
	host.ErrorHandler = func(w http.ResponseWriter, r *http.Request, err error) {
		if err != errAnswered {
			failed(w, r, err)
		}
	}
	host.ServeHTTP(w, r)
	return reply
}

func readMessages(r io.Reader, f func(kind byte, b []byte) error) {
	for {
		var n uint32
		if binary.Read(r, binary.BigEndian, &n) != nil || n == 0 || n > maxMessage {
			return
		}
		b := make([]byte, n)
		if _, err := io.ReadFull(r, b); err != nil || f(b[0], b[1:]) != nil {
			return
		}
	}
}

// video puts the packets of the host's frames together.
func (s *stream) video(pc *webrtc.PeerConnection, t *webrtc.TrackRemote, receiver *webrtc.RTPReceiver) {
	var ext uint8
	for _, e := range receiver.GetParameters().HeaderExtensions {
		if e.URI == twccURI {
			ext = uint8(e.ID)
		}
	}
	s.mu.Lock()
	s.ssrc = uint32(t.SSRC())
	s.mu.Unlock()
	var f assembler
	go func() {
		var asked time.Time
		for range time.Tick(40 * time.Millisecond) {
			s.mu.Lock()
			report := s.feedback.BuildFeedbackPacket()
			s.mu.Unlock()
			if f.broken.Load() && !s.lags() && time.Since(asked) > 500*time.Millisecond {
				asked = time.Now()
				report = append(report, &rtcp.PictureLossIndication{MediaSSRC: uint32(t.SSRC())})
			}
			if len(report) > 0 && pc.WriteRTCP(report) != nil || pc.ConnectionState() == webrtc.PeerConnectionStateClosed {
				return
			}
		}
	}()
	var packets []uint16
	for {
		p, _, err := t.ReadRTP()
		if err != nil {
			return
		}
		if x := p.GetExtension(ext); len(x) == 2 {
			packets = append(packets, binary.BigEndian.Uint16(x))
		}
		b := f.add(p)
		if !p.Marker {
			continue
		}
		if b != nil && s.lags() {
			f.broken.Store(true)
		} else if len(b) > 0 {
			s.mu.Lock()
			s.unshown = append(s.unshown, frame{time.Now(), packets})
			s.mu.Unlock()
			if s.send(kindVideo, b) != nil {
				return
			}
		}
		packets = nil
	}
}

// An assembler returns each whole frame with its last packet. After a damaged
// one it waits for a key frame, which needs no earlier frame.
type assembler struct {
	broken  atomic.Bool
	begun   bool
	next    uint16
	parts   codecs.H264Packet
	frame   []byte
	damaged bool
}

func (a *assembler) add(p *rtp.Packet) []byte {
	a.damaged = a.damaged || a.begun && p.SequenceNumber != a.next
	a.begun, a.next = true, p.SequenceNumber+1
	if !a.damaged {
		b, err := a.parts.Unmarshal(p.Payload)
		a.frame = append(a.frame, b...)
		a.damaged = err != nil || len(a.frame) >= maxMessage
	}
	if !p.Marker {
		return nil
	}
	f := a.frame
	a.frame = nil
	if a.damaged || a.broken.Load() && !isKey(f) {
		a.broken.Store(true)
		a.damaged, a.parts = false, codecs.H264Packet{}
		return nil
	}
	a.broken.Store(false)
	return f
}

func isKey(frame []byte) bool {
	for _, unit := range bytes.Split(frame, []byte{0, 0, 1})[1:] {
		if len(unit) > 0 && unit[0]&31 == 5 {
			return true
		}
	}
	return false
}
