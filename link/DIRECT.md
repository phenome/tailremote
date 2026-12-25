# Direct desktop transport

Start with the admitted Tailcat connection. Send the paired response before
calling `direct.Open(ctx, conn, control, bridge)`. The link owns that connection until
Close or context cancellation. Use Read for viewer commands and pass one
wire.Record to Send. Keep admission, lifetime, the control grant,
input validation and capture in the same session across route changes.

Load direct.js before pair.js. The returned handle from
`openRemote(address, code, onRecord, onClose, onRoute)` wraps openTailcat.
Call `channel.upgrade()` once the desktop is ready. This is a no-op before
pairing. The route callback receives Relay, Direct,
Reconnecting… during fallback or an empty string on close.
Keep the route visible only while sharing and update it on every change.

The browser sends one SDP offer through the authenticated stream. The host
answers on that stream. Both use the browser/Pion DTLS fingerprint checks and
a single reliable ordered data channel, negotiated ID 0. Each side allows two
seconds to gather candidates. The browser abandons negotiation after 12 seconds.
The host closes unused negotiation state 25 seconds after the first v2
offer or 25 seconds after preview pairing. JSON input uses text messages. Host records use ordered binary
messages of up to 16 KiB each, with the usual length and kind at the beginning
of each record.

Both peers contact stun.l.google.com:19302 for address discovery. STUN can
observe public addresses, and the paired peer may learn local addresses.
No TURN servers are configured. With no usable candidate pair or unavailable
WebRTC, the session stays on Tailcat.

The host switches on a direct ready message and confirms over the same channel.
Only the active path can deliver desktop commands. A standby Tailcat record
keeps the WASM read deadline alive. Its loss does not end a direct session.
Revocation closes worker input and discards queued media. With an outstanding
write the preview closes immediately. V2 allows up to 200 ms for that one
record to finish. A timeout or write failure closes the connection without
appending an error. Otherwise the host attempts SendTerminal for up to 1.5 s
and allows up to one second for the viewer to close after a successful send.
While direct is active it sends the same notice on both authenticated paths.
The viewer accepts that notice even during fallback and closes both routes.
A transport failure alone conveys no lock state.
On fallback the host sends a relay marker and ignores stale commands until
the browser replies with resume on the same ordered stream. Each transition
requests an IDR and releases held input for control sessions. Neither side
replays commands accepted by the old transport or opens a new invitation.
For v2, an internal reset fences input and advances the stream epoch.
The viewer discards unsent input, clears its decoder, and sends a sync
nonce on the new route. The response confirms the selection and includes
the last RPC result. A pending request is sent only if the host has not
processed its ID. The next keyframe enables playback on the same admission.

For the preview, while waiting for the relay marker, the viewer holds up to 128 unsent
commands and coalesces consecutive absolute moves. It sends resume first,
then drains commands in order at most once every 5 ms. A full WASM queue
leaves the command pending for retry for up to five seconds. Disconnect
discards any unsent input.

## Offline desktop verification

Run from the combined desktop checkout in Docker with the lab images.

```sh
link/tests/lab/run.sh "$PWD" tests/direct.cjs
```

The test uses real Chromium, private DERP, the moving Sway fixture and the
adjacent worker. It checks denial, worker EOF, host shutdown, direct failure with held
input, relay recovery and desktop control after suspending DERP for longer
than the session heartbeat timeout. Browser data channel counters must increase
in both directions. The isolated bridge tests local ICE, not public NAT or STUN.
