// Without a direct path, the host's frames arrive through the tunnel. A second
// connection inside this page hands them to the app's own one: it encodes a
// tiny picture and silence, and swap.js puts the real frames in their place.
// If the encoder stops, no more frames get through. So where the browser can copy
// an encoded picture, the first one serves for all frames.
// The kinds of messages are described in relay.go.
const [ANSWER, VIDEO, AUDIO, TEXT, BYTES, MOUSE, SHOWN, , WANT_AUDIO] = Array(9).keys();
const isH264 = (c) => c.mimeType === 'video/H264' && !/packetization-mode=0/.test(c.sdpFmtpLine);
let worker, silence, current, worked, stalls = 0;

// With the page, as later a failure would look like a browser which cannot use the relay.
const swap = await fetch(new URL('swap.js', import.meta.url));
if (!swap.ok) throw new TypeError('swap.js');
const swapCode = URL.createObjectURL(await swap.blob());

// Firefox has the transform, but its encoder does not keep up.
export const supported = () => !!window.RTCRtpScriptTransform && 'requestFrame' in (window.CanvasCaptureMediaStreamTrack?.prototype || {}) && RTCRtpSender.getCapabilities('video').codecs.some(isH264);

// Not every browser can encode H.265, and Chrome takes over a second to start.
// The app reads the browser's codecs when it starts (before 2.5: at each
// connection), so what it asks for is limited here.
export function onlyH264() {
  const native = RTCRtpTransceiver.prototype.setCodecPreferences;
  RTCRtpTransceiver.prototype.setCodecPreferences = function (codecs) { native.call(this, codecs.filter(isH264)); };
}

// The relay is shared and free. A low frame rate would make each frame late there.
export function limit(body) {
  const request = JSON.parse(body);
  return JSON.stringify({ ...request, fps: 60, maxBitrateMbps: Math.min(request.maxBitrateMbps || 4, 4) });
}

function message(kind, data = '') {
  const bytes = typeof data === 'string' ? new TextEncoder().encode(data) : new Uint8Array(data);
  const m = new Uint8Array(bytes.length + 1);
  m[0] = kind;
  m.set(bytes, 1);
  return m;
}

function silentTrack() {
  if (!silence) {
    const context = new AudioContext(), source = context.createConstantSource();
    silence = context.createMediaStreamDestination();
    source.offset.value = 0;
    source.connect(silence);
    source.start();
    // Browsers start sound only after an input.
    for (const type of ['mousedown', 'pointerup', 'keydown']) window.addEventListener(type, () => context.resume(), true);
  }
  return silence.stream.getAudioTracks()[0].clone();
}

// Both ends are in this page, so the loopback address works where mDNS does not.
const addLoopback = (sdp) => sdp.replace(/^(a=candidate:\S+ \d+ udp \d+ )\S+\.local( .*)$/gim, (line, start, end) => `${line}\r\n${start}127.0.0.1${end}`);

async function describe(pc) {
  const gathered = new Promise((resolve) => {
    pc.addEventListener('icegatheringstatechange', () => pc.iceGatheringState === 'complete' && resolve());
    setTimeout(resolve, 1000);
  });
  await pc.setLocalDescription();
  if (pc.iceGatheringState !== 'complete') await gathered;
  return addLoopback(pc.localDescription.sdp);
}

// Connects the app's connection to the host through the tunnel, and returns the
// reply to its offer, or null if either of the two connections cannot start.
export async function offer(app, body, request, NativePC) {
  const copies = 'createEncodedStreams' in RTCRtpSender.prototype; // a script transform drops copies
  const pc = new NativePC({ encodedInsertableStreams: copies }), wanted = JSON.parse(body), channels = {}, early = [], ports = {}, tracks = [];
  Object.assign(wanted, { codec: 'H264', hdr: false }); // also if the user chose another
  let send = () => {}, answered, got = 0, gotAt, shown = 0, idle = 0, asked = 0;
  const answer = new Promise((resolve) => { answered = resolve; });

  const canvas = Object.assign(document.createElement('canvas'), { width: 320, height: 240 }), pen = canvas.getContext('2d', { willReadFrequently: true });
  const [picture] = canvas.captureStream(0).getVideoTracks();
  const encode = () => {
    if (copies && shown) return;
    pen.fillStyle = pen.fillStyle === '#000000' ? '#111111' : '#000000';
    pen.fillRect(0, 0, 8, 8);
    picture.requestFrame();
  };
  const timer = setInterval(() => {
    if (shown === got) return;
    if (document.hidden || pc.connectionState !== 'connected') idle = 0; // a hidden page's encoder may pause
    else if (++idle > 150) { // 3 seconds; before the first picture, the app itself gives up after 4
      end();
      setTimeout(() => stalls--, 60000); // only stalls within a minute are a reason to stop trying
      return app.fail(++stalls > 2 && (worked ? 'both' : 'path')); // a new connection has a new encoder
    }
    encode(); // the encoder may skip a picture
  }, 20);
  // The browser asks for a key frame when it cannot show the picture, but also
  // after 3 seconds without a frame, and then the screen just stands still.
  const watch = setInterval(async () => {
    for (const { pliCount } of (await pc.getStats()).values()) {
      if (!(pliCount > asked)) continue;
      asked = pliCount;
      if (performance.now() - gotAt < 2500) send(message(TEXT, 'request-keyframe'));
    }
  }, 500);
  pc.onconnectionstatechange = () => {
    if (pc.connectionState === 'connected') setTimeout(() => { if (!shown) [canvas.width, canvas.height] = [640, 480]; }, 2000); // or may not take such a small one
  };

  const end = () => {
    clearInterval(timer);
    clearInterval(watch);
    pc.close();
    for (const track of tracks) track.stop();
  };
  app.addEventListener('close', () => { send(); end(); });

  // The frames wait in the port until the transform takes them.
  for (const kind of ['video', 'audio']) ports[kind] = new MessageChannel();
  ports.video.port1.onmessage = ({ data: written }) => {
    worked = true;
    idle = 0;
    for (; shown < written; shown++) send(message(SHOWN)); // it counts all frames, so the next one makes up for a lost one
  };
  const toApp = (data) => (channels.input?.readyState === 'open' ? channels.input.send(data) : early.push(data));
  pc.ondatachannel = ({ channel }) => {
    channels[channel.label] = channel;
    channel.binaryType = 'arraybuffer';
    channel.onmessage = ({ data }) => send(message(channel.label === 'mouse' ? MOUSE : typeof data === 'string' ? TEXT : BYTES, data));
    channel.onopen = () => { if (channel.label === 'input') early.splice(0).forEach(toApp); };
  };

  const chunks = [new TextEncoder().encode(JSON.stringify(wanted))];
  const reply = await request('POST', '/tailcat/relay', [['Connection', 'Upgrade'], ['Upgrade', 'tailremote']], chunks[0].length, async () => chunks.shift(), undefined, (m) => {
    if (!m) {
      answered();
      return setTimeout(() => { end(); app.fail(); }, 300); // after the last message has reached the app
    }
    const data = m.slice(1);
    switch (m[0]) {
      case ANSWER: return answered(JSON.parse(new TextDecoder().decode(data)));
      case VIDEO:
        ports.video.port1.postMessage(data.buffer, [data.buffer]);
        got++;
        gotAt = performance.now();
        return encode();
      case AUDIO: return ports.audio.port1.postMessage(data.buffer, [data.buffer]);
      case TEXT: return toApp(new TextDecoder().decode(data));
      case BYTES: return toApp(data);
    }
  });
  if (!reply.send) {
    end();
    return reply;
  }
  send = reply.send;
  if (app.signalingState === 'closed') send();

  const host = await answer;
  if (!host) return null;
  worker ||= new Worker(swapCode);
  current = async (offered) => {
    // Nothing limits the bandwidth inside this page.
    await pc.setRemoteDescription({ type: 'offer', sdp: addLoopback(offered).replace(/^a=fmtp:\d+ .*profile-level-id=.*$/gm, '$&;x-google-min-bitrate=20000;x-google-start-bitrate=50000;x-google-max-bitrate=100000') });
    for (const t of pc.getTransceivers()) {
      if (t.sender.track) continue;
      const { kind } = t.receiver.track, track = kind === 'video' ? picture : silentTrack();
      tracks.push(track);
      await t.sender.replaceTrack(track);
      t.direction = 'sendonly';
      if (kind === 'audio' && !wanted.audio) send(message(WANT_AUDIO));
      const options = { port: ports[kind].port2, live: kind === 'audio', copies: copies && kind === 'video' };
      if (copies) {
        const { readable, writable } = t.sender.createEncodedStreams();
        worker.postMessage({ readable, writable, options }, [readable, writable, options.port]);
      } else t.sender.transform = new RTCRtpScriptTransform(worker, options, [options.port]);
    }
    return describe(pc);
  };
  const sdp = await current(wanted.sdp).catch((e) => console.error(e));
  return sdp ? { ...reply, status: 200, body: JSON.stringify({ ...host, sdp }) } : null;
}

// The app turns the sound on later with a new offer.
export const addAudio = async (body) => JSON.stringify({ sdp: await current(JSON.parse(body).sdp) });
