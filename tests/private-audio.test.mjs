import test from 'node:test';
import assert from 'node:assert/strict';
import { privateAudio } from '../web/private-audio.js';

function viewer(t, { supported = true, granted = true, resume = async () => {} } = {}) {
  const sent = [], starts = [], outputs = [];
  let now = 0;
  let epoch = 1, id = 0, accepts = true;
  const status = { setAttribute() {}, remove() {} };
  const button = { setAttribute() {}, after() {} };
  const globals = {
    document: { createElement: () => status },
    AudioContext: class {
      state = 'running';
      get currentTime() { return now; }
      createBuffer() { return { getChannelData() { return new Float32Array(960); } }; }
      createBufferSource() {
        return { connect() {}, disconnect() {}, stop() {}, start(at) { starts.push(at); } };
      }
      resume = resume;
      async close() { this.state = 'closed'; }
    },
    EncodedAudioChunk: class { constructor({ timestamp }) { this.timestamp = timestamp; } },
    AudioDecoder: class {
      static async isConfigSupported() { return { supported: true }; }
      constructor({ output }) { this.output = output; }
      configure() {}
      close() {}
      decode({ timestamp }) {
        outputs.push(() => this.output({
          timestamp, numberOfFrames: 960, numberOfChannels: 2, sampleRate: 48000,
          copyTo() {}, close() {},
        }));
      }
    },
  };
  for (const [name, value] of Object.entries(globals)) {
    const previous = Object.getOwnPropertyDescriptor(globalThis, name);
    Object.defineProperty(globalThis, name, { configurable: true, value });
    t.after(() => previous ? Object.defineProperty(globalThis, name, previous) : delete globalThis[name]);
  }
  const track = privateAudio({
    root: { querySelector: () => button }, stage: { focus() {} }, supported, granted,
    epoch: () => epoch, nextID: () => ++id,
    send(lane, epoch, id, op, body) {
      if (accepts) sent.push([lane, epoch, id, op, body]);
      return accepts;
    },
  });
  t.after(() => track.close());
  return {
    track, button, status, sent, starts, outputs,
    time(value) { now = value; },
    packet(seq, ptsUs = seq * 20000) {
      track.receive({ lane: 'audio', epoch, id, op: 'packet', body: { seq, ptsUs, data: 'AA==' } });
    },
    present: () => track.presented(epoch),
    block: value => { accepts = !value; },
    reset() { epoch++; track.reset('route'); },
    done(id, code) {
      track.receive({ lane: 'audio', epoch, id, op: 'done', body: { ok: !code, code } });
    },
  };
}

for (const [supported, message] of [[true, 'Sound not permitted'], [false, 'Sound unavailable']]) {
  test(message + ' prevents subscriptions', async t => {
    const v = viewer(t, { supported, granted: false });
    v.present();
    assert.equal(v.status.textContent, message);
    assert(v.button.disabled);
    await v.button.onclick();
    assert.deepEqual(v.sent, []);
  });
}

test('mute cancels retries and only a fresh presentation renews wanted sound', async t => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const v = viewer(t);
  await v.button.onclick();
  v.present();
  assert.deepEqual(v.sent, []);
  v.block(true);
  await v.button.onclick();
  await v.button.onclick();
  v.block(false);
  t.mock.timers.tick(100);
  assert.deepEqual(v.sent, []);
  await v.button.onclick();
  v.reset();
  assert.deepEqual(v.sent, [['audio', 1, 2, 'start', {}]]);
  v.present();
  v.present();
  assert.deepEqual(v.sent.at(-1), ['audio', 2, 3, 'start', {}]);
  v.block(true);
  await v.button.onclick();
  await v.button.onclick();
  v.block(false);
  t.mock.timers.tick(100);
  assert.deepEqual(v.sent.at(-1), ['audio', 2, 3, 'cancel', {}]);
  v.done(3);
  assert.deepEqual(v.sent.at(-1), ['audio', 2, 4, 'start', {}]);
  v.done(4, 'capture_failed');
  assert.equal(v.status.textContent, 'Could not capture sound');
  v.reset();
  v.present();
  assert.equal(v.sent.length, 4);
});

test('blocked playback requires a fresh gesture', async t => {
  const v = viewer(t, { resume: async () => { throw new Error('denied'); } });
  v.present();
  await v.button.onclick();
  assert.equal(v.status.textContent, 'Click to play sound');
  assert.deepEqual(v.sent, []);
});

test('an AudioContext constructor failure leaves sound retryable', async t => {
  const v = viewer(t);
  v.present();
  await v.button.onclick();
  await v.button.onclick();
  v.done(1);
  Object.defineProperty(globalThis, 'AudioContext', { value: class { constructor() { throw Error(); } } });
  await v.button.onclick();
  assert.equal(v.status.textContent, 'Sound unavailable');
});

test('a stalled decoder and gapped backlog expire without renewing sound', async t => {
  const v = viewer(t);
  v.present();
  await v.button.onclick();
  v.track.receive({ lane: 'audio', epoch: 1, id: 1, op: 'ready' });
  v.packet(1);
  v.outputs.shift()();
  v.packet(2);
  v.time(.4);
  v.outputs.shift()();
  for (const seq of [3, 7, 8, 14]) {
    v.packet(seq);
    v.outputs.shift()?.();
  }
  assert.deepEqual(v.starts, [.06]);
  v.packet(21);
  v.outputs.shift()();
  assert.equal(v.starts.length, 2);
  assert(Math.abs(v.starts[1] - .46) < .001);
  assert.equal(v.sent.length, 1);
  v.packet(22);
  await v.button.onclick();
  v.outputs.shift()();
  assert.equal(v.starts.length, 2);
});

test('first decode delay and decoder resets preserve the packet clock until route reset', async t => {
  const v = viewer(t);
  v.present();
  await v.button.onclick();
  v.track.receive({ lane: 'audio', epoch: 1, id: 1, op: 'ready' });
  v.packet(1);
  v.time(.3);
  v.outputs.shift()();
  assert.deepEqual(v.starts, []);
  for (let seq = 16; seq <= 20; seq++) v.packet(seq);
  v.time(.6);
  for (const output of v.outputs.splice(0)) output();
  v.packet(22);
  v.outputs.shift()?.();
  assert.deepEqual(v.starts, []);
  v.packet(31);
  const stale = v.outputs.shift();
  v.reset();
  v.present();
  stale();
  assert.deepEqual(v.starts, []);
  v.track.receive({ lane: 'audio', epoch: 2, id: 2, op: 'ready' });
  v.packet(1);
  v.outputs.shift()();
  assert.equal(v.starts.length, 1);
  assert(Math.abs(v.starts[0] - .66) < .001);
});

test('only missing support or a missing output reports unavailable on start', async t => {
  const v = viewer(t);
  v.present();
  for (const [code, message] of [
    ['denied', 'Sound not permitted'],
    ['unavailable', 'Sound unavailable'],
    ['capture_failed', 'Could not capture sound'],
    ['busy', 'Could not capture sound'],
  ]) {
    await v.button.onclick();
    v.done(v.sent.at(-1)[2], code);
    assert.equal(v.status.textContent, message);
  }
});

test('a sustained 100 ms latency step renews once and plays only the fresh stream', async t => {
  const v = viewer(t);
  v.present();
  await v.button.onclick();
  v.track.receive({ lane:'audio', epoch:1, id:1, op:'ready' });
  v.packet(1);
  v.outputs.shift()();
  for (let seq = 2; seq <= 22; seq++) {
    v.time(.1 + (seq - 1) * .02);
    v.packet(seq);
    v.outputs.shift()?.();
  }
  assert.deepEqual(v.starts, [.06]);
  assert.deepEqual(v.sent.map(m => m[3]), ['start', 'cancel']);
  v.done(1);
  assert.deepEqual(v.sent.at(-1).slice(2,4), [2, 'start']);
  v.track.receive({ lane:'audio', epoch:1, id:2, op:'ready' });
  v.track.receive({ lane:'audio', epoch:1, id:1, op:'packet', body:{seq:23,ptsUs:460000,data:'AA=='} });
  assert.equal(v.outputs.length, 0);
  for (let seq = 1; seq <= 30; seq++) {
    v.time(.5 + seq * .02);
    v.packet(seq);
    v.outputs.shift()();
  }
  assert.equal(v.starts.length, 31);
  assert.equal(v.sent.length, 3);
});
