import test from 'node:test';
import assert from 'node:assert/strict';
import { privateAudio } from '../web/private-audio.js';

function viewer(t, { supported = true, granted = true, resume = async () => {} } = {}) {
  const sent = [];
  let epoch = 1, id = 0, accepts = true;
  const status = { setAttribute() {}, remove() {} };
  const button = { setAttribute() {}, after() {} };
  const globals = {
    document: { createElement: () => status },
    AudioContext: class {
      state = 'running';
      resume = resume;
      async close() { this.state = 'closed'; }
    },
    EncodedAudioChunk: class {},
    AudioDecoder: class { static async isConfigSupported() { return { supported: true }; } },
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
    track, button, status, sent,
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
