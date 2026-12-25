// Package direct upgrades one already admitted Tailcat stream. No peer or
// signaling endpoint is shared between invitations.
package direct

import (
	"context"
	"encoding/json"
	"io"
	"net"
	"sync/atomic"
	"time"
	"unicode/utf8"

	"github.com/phenome/tailremote/link/internal/wire"
	"github.com/pion/webrtc/v4"
)

type write struct {
	terminal bool
	data     []byte
	done     chan error
}

type Link struct {
	ctx      context.Context
	cancel   context.CancelFunc
	incoming chan []byte
	writes   chan write
	active   atomic.Pointer[webrtc.DataChannel]
}

// Open must follow the paired record. Closing the link also closes relay.
func Open(parent context.Context, relay net.Conn, control, bridge bool) *Link {
	ctx, cancel := context.WithCancel(parent)
	l := &Link{ctx: ctx, cancel: cancel, incoming: make(chan []byte, 64), writes: make(chan write)}
	context.AfterFunc(ctx, func() { relay.Close() })
	go l.run(relay, control, bridge)
	return l
}

func (l *Link) Close() error { l.cancel(); return nil }

// Leave room for the next video frame and terminal notifications. A full
// SCTP buffer delays auxiliary production without initiating fallback.
func (l *Link) AuxReady() bool {
	dc := l.active.Load()
	return dc == nil || dc.BufferedAmount() < 256*1024
}

func (l *Link) Read() ([]byte, error) {
	select {
	case <-l.ctx.Done():
		return nil, io.EOF
	case b := <-l.incoming:
		return b, nil
	}
}

func (l *Link) Send(m wire.Record) error { return m.Write(recordWriter{l, false}) }

// SendTerminal sends the final error on every usable authenticated path.
// The caller stops submitting normal records before calling it.
func (l *Link) SendTerminal(m wire.Record) error { return m.Write(recordWriter{l, true}) }

type recordWriter struct {
	link     *Link
	terminal bool
}

// Write accepts one complete framed record per call, as emitted by wire.
func (out recordWriter) Write(b []byte) (int, error) {
	l := out.link
	w := write{out.terminal, b, make(chan error, 1)}
	select {
	case <-l.ctx.Done():
		return 0, io.ErrClosedPipe
	case l.writes <- w:
	}
	if err := <-w.done; err != nil {
		return 0, err
	}
	return len(b), nil
}

func (l *Link) run(relay net.Conn, control, bridge bool) {
	defer l.cancel()
	relayed := make(chan []byte)
	go func(relayed chan<- []byte) {
		defer close(relayed)
		for {
			b, err := wire.ReadControl(relay, wire.MaxJSON)
			if err != nil {
				return
			}
			select {
			case relayed <- b:
			case <-l.ctx.Done():
				return
			}
		}
	}(relayed)
	deliver := func(b []byte) {
		select {
		case l.incoming <- b:
		default:
			l.cancel()
		}
	}
	reset := func() {
		if bridge {
			// Discard commands still queued on the old path. Sync reconciles
			// the single outstanding RPC, but input is never retried.
			for {
				select {
				case queued := <-l.incoming:
					if string(queued) == `{"t":"bye"}` {
						l.cancel()
						return
					}
				default:
					// Both public readers require a nonempty JSON object.
					// Only a local route change can produce this sentinel.
					deliver(nil)
					return
				}
			}
		}
		if control {
			deliver([]byte(`{"t":"release"}`))
		}
		deliver([]byte(`{"t":"idr"}`))
	}
	writeRelay := func(data []byte, timeout time.Duration) error {
		relay.SetWriteDeadline(time.Now().Add(timeout))
		n, err := relay.Write(data)
		if n != len(data) && err == nil {
			return io.ErrShortWrite
		}
		return err
	}
	var standby chan error
	signal := func(b []byte) error {
		relay.SetWriteDeadline(time.Now().Add(time.Second))
		return wire.WriteControl(relay, b)
	}

	// One offer, one negotiated ordered stream, no ICE restart or renegotiation.
	var pc *webrtc.PeerConnection
	var dc *webrtc.DataChannel
	var attempted, active, resuming bool
	messages := make(chan []byte, 32)
	failed := make(chan struct{}, 1)
	fail := func() {
		select {
		case failed <- struct{}{}:
		default:
		}
	}
	answers := make(chan []byte, 1)
	timeout := time.NewTimer(25 * time.Second)
	defer timeout.Stop()
	// A private viewer may spend minutes in the chooser before first play.
	if bridge {
		timeout.Stop()
	}
	tick := time.NewTicker(5 * time.Second)
	defer tick.Stop()
	stop := func() {
		l.active.Store(nil)
		if pc != nil {
			pc.Close()
			pc = nil
		}
	}
	defer stop()
	// The standby writer owns the relay until its bounded write finishes.
	// Never append a record to a failed (possibly partial) write.
	awaitStandby := func() bool {
		if standby != nil {
			err := <-standby
			standby = nil
			if err != nil {
				relay.Close()
				relayed = nil
			}
		}
		return relayed != nil
	}
	fallback := func() {
		stop()
		if !active {
			return
		}
		active = false
		resuming = true
		reset()
		if !awaitStandby() || signal([]byte(`{"t":"relay"}`)) != nil {
			l.cancel()
		}
	}
	for {
		select {
		case <-l.ctx.Done():
			return
		case <-timeout.C:
			attempted = true
			if !active {
				stop()
			}
		case <-failed:
			fallback()
		case <-tick.C:
			// Keep the WASM read deadline alive without requiring a relay response.
			if active && relayed != nil && standby == nil {
				// A stalled standby relay must never block direct input or frames.
				standby = make(chan error, 1)
				go func(done chan<- error) { done <- signal([]byte(`{"t":"standby"}`)) }(standby)
			}
		case err := <-standby:
			standby = nil
			if err != nil {
				relay.Close()
				relayed = nil
			}
		case b, ok := <-relayed:
			if !ok {
				if !active {
					return
				}
				relayed = nil
				continue
			}
			var msg struct{ T, SDP string }
			json.Unmarshal(b, &msg)
			switch msg.T {
			case "offer":
				if attempted {
					continue
				}
				attempted = true
				var err error
				if bridge {
					timeout.Reset(25 * time.Second)
				}
				pc, dc, err = peer(messages, fail)
				if err != nil {
					continue
				}
				go answer(l.ctx, pc, msg.SDP, answers, fail)
			case "fallback":
				fallback()
			case "resume":
				resuming = false
			default:
				if !active && !resuming {
					deliver(b)
				}
			}
		case b := <-answers:
			if pc != nil && signal(b) != nil {
				return
			}
		case b := <-messages:
			if pc == nil {
				continue
			}
			if !active {
				if string(b) != `{"t":"ready"}` {
					stop()
					continue
				}
				active = true
				l.active.Store(dc)
				reset()
				if dc.SendText(`{"t":"direct"}`) != nil {
					fallback()
				}
			} else {
				deliver(b)
			}
		case w := <-l.writes:
			if active && w.terminal {
				// A successful SCTP enqueue can still disappear in a UDP
				// blackout. Only terminal notices go to both paths.
				err := send(dc, w.data)
				if awaitStandby() {
					if writeRelay(w.data, time.Second) == nil {
						err = nil
					} else {
						relay.Close()
						relayed = nil
					}
				}
				w.done <- err
				continue
			}
			if active {
				if send(dc, w.data) != nil {
					fallback()
				}
				w.done <- nil
			} else {
				err := writeRelay(w.data, 5*time.Second)
				w.done <- err
				if err != nil {
					return
				}
			}
		}
	}
}

func peer(messages chan<- []byte, fail func()) (*webrtc.PeerConnection, *webrtc.DataChannel, error) {
	var settings webrtc.SettingEngine
	settings.SetICETimeouts(4*time.Second, 8*time.Second, time.Second)
	settings.SetSCTPMaxMessageSize(wire.MaxJSON)
	settings.SetSCTPMaxReceiveBufferSize(256 << 10)
	api := webrtc.NewAPI(webrtc.WithSettingEngine(settings))
	pc, err := api.NewPeerConnection(webrtc.Configuration{ICEServers: []webrtc.ICEServer{{URLs: []string{"stun:stun.l.google.com:19302"}}}})
	if err != nil {
		return nil, nil, err
	}
	negotiated, id := true, uint16(0)
	dc, err := pc.CreateDataChannel("desktop", &webrtc.DataChannelInit{Negotiated: &negotiated, ID: &id})
	if err != nil {
		pc.Close()
		return nil, nil, err
	}
	pc.OnConnectionStateChange(func(s webrtc.PeerConnectionState) {
		if s == webrtc.PeerConnectionStateFailed || s == webrtc.PeerConnectionStateDisconnected {
			fail()
		}
	})
	dc.OnClose(fail)
	dc.OnError(func(error) { fail() })
	dc.OnMessage(func(m webrtc.DataChannelMessage) {
		b := m.Data
		if !m.IsString || len(b) == 0 || len(b) > wire.MaxJSON || b[0] != '{' || !utf8.Valid(b) || !json.Valid(b) {
			fail()
			return
		}
		select {
		case messages <- b:
		default:
			fail()
		}
	})
	return pc, dc, nil
}

func answer(ctx context.Context, pc *webrtc.PeerConnection, sdp string, out chan<- []byte, fail func()) {
	if pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeOffer, SDP: sdp}) != nil {
		fail()
		return
	}
	a, err := pc.CreateAnswer(nil)
	gathered := webrtc.GatheringCompletePromise(pc)
	if err != nil || pc.SetLocalDescription(a) != nil {
		fail()
		return
	}
	select {
	case <-ctx.Done():
		return
	case <-gathered:
	case <-time.After(2 * time.Second):
	}
	local := pc.LocalDescription()
	if local == nil {
		fail()
		return
	}
	b, _ := json.Marshal(map[string]string{"t": "answer", "sdp": local.SDP})
	if len(b) > wire.MaxJSON {
		fail()
		return
	}
	out <- b
}

// Small SCTP messages avoid browser-specific message size limits. Reassemble
// exactly one record at a time using the existing length and kind header.
func send(dc *webrtc.DataChannel, b []byte) error {
	if dc.BufferedAmount()+uint64(len(b)) > 2*wire.MaxRecord {
		return io.ErrShortWrite
	}
	for len(b) > 0 {
		n := min(len(b), 16384)
		if err := dc.Send(b[:n]); err != nil {
			return err
		}
		b = b[n:]
	}
	return nil
}
