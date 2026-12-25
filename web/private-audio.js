const format = { codec: 'opus', sampleRate: 48000, numberOfChannels: 2 };
const blocked = 'Click to play sound';
const unavailable = 'Sound unavailable';

export function privateAudio(api) {
  const button = api.root.querySelector('#sound');
  const status = document.createElement('span');
  status.className = 'privateRoute';
  status.setAttribute('role', 'status');
  button.after(status);
  const denied = !api.supported ? unavailable : !api.granted ? 'Sound not permitted' : '';
  let epoch = 0, closed = false, context, enabled = false, current, retry, activation;
  button.hidden = false;
  button.disabled = true;

  function show(message = '') {
    button.setAttribute('aria-pressed', String(!!context));
    button.title = message || (context ? 'Mute' : 'Unmute');
    button.setAttribute('aria-label', 'Sound · ' + button.title);
    status.textContent = message;
    status.hidden = !message;
  }
  show(denied);

  function flush(s) {
    if (s.decoder && s.decoder.state !== 'closed') s.decoder.close();
    s.decoder = null;
    for (const node of s.nodes) {
      node.onended = null;
      node.stop();
      node.disconnect();
    }
    s.nodes.clear();
    s.pending = 0;
  }

  function live(s) {
    return current === s && !s.cancel && s.epoch === api.epoch() && enabled && !closed;
  }

  function request(s, op) {
    clearTimeout(retry);
    if (closed || current !== s || api.epoch() !== s.epoch) return;
    if (!api.send('audio', s.epoch, s.id, op, {})) {
      retry = setTimeout(() => request(s, op), 20);
    } else s.sent = true;
  }

  function start() {
    if (closed || current || !enabled || !epoch || epoch !== api.epoch()) return;
    current = { epoch, id: api.nextID('audio'), nodes: new Set(), pending: 0 };
    request(current, 'start');
  }

  function mute(message = '') {
    clearTimeout(activation);
    enabled = false;
    if (current && !current.cancel) {
      flush(current);
      current.cancel = true;
      if (current.sent) request(current, 'cancel');
      else {
        clearTimeout(retry);
        current = null;
      }
    }
    if (context) {
      context.onstatechange = null;
      context.close().catch(() => {});
      context = null;
    }
    show(message);
  }

  button.onclick = async () => {
    if (closed || denied || !epoch) return;
    api.stage.focus({ preventScroll: true });
    if (context) return mute();
    if (!globalThis.AudioDecoder || !globalThis.EncodedAudioChunk || !globalThis.AudioContext)
      return show(unavailable);
    let ctx;
    try {
      ctx = context = new AudioContext({ latencyHint: 'interactive' });
      show();
      activation = setTimeout(() => { if (context === ctx) mute(blocked); }, 3000);
      const [support] = await Promise.all([
        AudioDecoder.isConfigSupported(format), ctx.resume(),
      ]);
      if (ctx !== context) return;
      clearTimeout(activation);
      if (!support.supported) return mute(unavailable);
      if (ctx.state !== 'running') return mute(blocked);
      ctx.onstatechange = () => {
        if (context === ctx && ctx.state !== 'running') mute(blocked);
      };
      enabled = true;
      start();
    } catch {
      if (!ctx || ctx === context) mute(ctx ? blocked : unavailable);
    }
  };

  function late(s, now, pts) {
    // A brief stall may deliver a whole backlog at once. Never re-anchor
    // that backlog. Only a new subscription can establish a fresh clock.
    if (pts <= s.lastLatePts) return;
    s.lastLatePts = pts;
    // Require three distinct observations, even across long delivery gaps.
    // A stalled decoder followed by a single backlog only gives us two.
    if (!s.lateWindow) s.lateWindow = { start: now, last: now, count: 1 };
    const window = s.lateWindow;
    if (now - window.last < .02) return;
    window.last = now;
    if (++window.count < 3 || now - window.start < .2) return;
    flush(s);
    s.cancel = true;
    request(s, 'cancel');
  }

  function play(s, decoder, frame) {
    try {
      if (!live(s) || s.decoder !== decoder) return;
      s.pending--;
      if (frame.numberOfFrames !== 960 || frame.numberOfChannels !== 2 || frame.sampleRate !== 48000)
        return mute(unavailable);
      const now = context.currentTime;
      let when = s.anchor + frame.timestamp / 1e6;
      if (when < now) return late(s, now, frame.timestamp);
      s.lateWindow = null;
      if (when > now + .1) {
        flush(s);
        s.anchor = now + .06 - frame.timestamp / 1e6;
        when = now + .06;
      }
      const buffer = context.createBuffer(2, 960, 48000);
      for (let planeIndex = 0; planeIndex < 2; planeIndex++)
        frame.copyTo(buffer.getChannelData(planeIndex), { planeIndex, format: 'f32-planar' });
      const node = context.createBufferSource();
      node.buffer = buffer;
      node.connect(context.destination);
      node.onended = () => {
        node.disconnect();
        s.nodes.delete(node);
      };
      node.start(when);
      s.nodes.add(node);
    } catch {
      if (live(s)) mute(unavailable);
    } finally { frame.close(); }
  }

  function packet(s, { seq, ptsUs, data }) {
    if (!Number.isSafeInteger(seq) || seq < 0 || seq > 0xffffffff ||
        !Number.isSafeInteger(ptsUs) || ptsUs < 0 || typeof data !== 'string' ||
        !data.length || data.length > 1600) return mute(unavailable);
    if (seq <= s.seq || ptsUs <= s.pts) return;
    // Keep the subscription clock across decoder resets. A sequence gap
    // may be followed by more of the same backlog.
    const now = context.currentTime;
    s.anchor ??= now + .06 - ptsUs / 1e6;
    if (s.anchor + ptsUs / 1e6 < now) return late(s, now, ptsUs);
    if (s.pending >= 4 || (s.seq != null && (seq !== s.seq + 1 || ptsUs !== s.pts + 20000)))
      flush(s);
    s.seq = seq;
    s.pts = ptsUs;
    try {
      if (!s.decoder) {
        const decoder = new AudioDecoder({
          output: frame => play(s, decoder, frame),
          error: () => { if (live(s) && s.decoder === decoder) mute(unavailable); },
        });
        s.decoder = decoder;
        decoder.configure(format);
      }
      const raw = atob(data);
      if (!raw.length || raw.length > 1200 || btoa(raw) !== data) return mute(unavailable);
      s.pending++;
      s.decoder.decode(new EncodedAudioChunk({
        type: 'key', timestamp: ptsUs, data: Uint8Array.from(raw, c => c.charCodeAt(0)),
      }));
    } catch { mute(unavailable); }
  }

  function receive({ lane, epoch: e, id, op, body }) {
    const s = current;
    if (!s || lane !== 'audio' || e !== s.epoch || e !== api.epoch() || id !== s.id) return;
    if (op === 'done') {
      clearTimeout(retry);
      current = null;
      flush(s);
      if (s.cancel) return start();
      const message = body.code === 'unavailable' ? unavailable :
        body.code === 'denied' ? 'Sound not permitted' : 'Could not capture sound';
      mute(message);
    } else if (live(s)) {
      if (op === 'ready') s.ready = true;
      if (op === 'packet' && s.ready) packet(s, body);
    }
  }

  function reset() {
    clearTimeout(retry);
    epoch = 0;
    button.disabled = true;
    if (current) flush(current);
    current = null;
  }

  return {
    receive, reset,
    presented(value) {
      if (closed || denied || !value || value !== api.epoch()) return;
      epoch = value;
      button.disabled = false;
      start();
    },
    close() {
      closed = true;
      reset();
      mute();
      button.onclick = null;
      status.remove();
    },
  };
}
