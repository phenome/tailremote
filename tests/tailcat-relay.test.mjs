import test from 'node:test';
import assert from 'node:assert/strict';
import { sortVideoCodecs } from '../web/codec.js';

test('onlyH264 leaves nothing but H.264 of the codecs which the app read before', async (t) => {
  t.mock.method(globalThis, 'fetch', async () => new Response('')); // swap.js
  const { onlyH264 } = await import('../tailcat/page/relay.js');
  const h264 = (profile, mode) => ({ mimeType: 'video/H264', sdpFmtpLine: `level-asymmetry-allowed=1;packetization-mode=${mode};profile-level-id=${profile}` });
  const codecs = [{ mimeType: 'video/VP8' }, h264('42e01f', 1), h264('42e01f', 0), { mimeType: 'video/rtx' }, h264('64001f', 1), { mimeType: 'video/H265', sdpFmtpLine: 'profile-id=1' }, { mimeType: 'video/H265', sdpFmtpLine: 'profile-id=2' }];
  let set;
  globalThis.RTCRtpTransceiver = class { setCodecPreferences(list) { set = list; } };
  t.after(() => { delete globalThis.RTCRtpTransceiver; });
  const transceiver = new RTCRtpTransceiver();
  onlyH264();
  for (const app of [['H264', false], ['H265', true], ['H265', false, true]]) {
    const sorted = sortVideoCodecs(codecs, ...app);
    transceiver.setCodecPreferences(sorted);
    assert.deepEqual(set, sorted.filter((c) => c === codecs[1] || c === codecs[4]));
  }
});
