import { privateAudio } from './private-audio.js';
import { privateFile } from './private-file.js';
import { privateClip } from './private-clip.js';

// Register only tracks shipped in the same viewer bundle.
const tracks = { audio: privateAudio, clip: privateClip, file: privateFile };
const features = { audio: 'audio', clip: 'clipboard', file: 'files' };
const uint32 = n => Number.isInteger(n) && n > 0 && n <= 0xffffffff;
const text = new TextEncoder();

function limiter(rate, burst) {
  let last = performance.now(), credit = burst;
  return () => {
    const now = performance.now();
    credit = Math.min(burst, credit + (now - last) * rate / 1000);
    last = now;
    if (credit < 1) return false;
    credit--;
    return true;
  };
}

export function privateAux(view, trySend, fail, factories = tracks) {
  let configured = false, caps, epoch = 0, closed = false;
  const modules = new Map();
  const ids = new Map();
  const bulk = limiter(100, 4), probe = limiter(8, 2);
  const enabled = () => [...modules.keys()].some(lane => caps?.[features[lane]]);
  const owner = lane => lane === 'probe' ? 'file' : lane;

  function send(lane, generation, id, op, body = {}) {
    if (!epoch || generation !== epoch || !uint32(id) || !caps?.[features[owner(lane)]] ||
        (lane === 'probe' && (!view.control || !probe()))) return false;
    if ((op === 'chunk' || op === 'ack') && !bulk()) return false;
    const raw = JSON.stringify({ t: 'aux', epoch, lane, id, op, body });
    if (text.encode(raw).length > (op === 'chunk' ? 12288 : 4096)) return false;
    return trySend(raw);
  }

  function configure(value) {
    if (closed) return;
    const next = value?.v === 1 ? value : undefined;
    if (next && (Object.keys(next).length !== 4 ||
        Object.values(features).some(key => typeof next[key] !== 'boolean'))) return fail('protocol_failed');
    if (configured) {
      if (Object.values(features).some(key => caps?.[key] !== next?.[key])) fail('protocol_failed');
      return;
    }
    configured = true;
    caps = next;
    try {
      for (const [name, create] of Object.entries(factories)) {
        modules.set(name, create({
          ...view, supported: !!caps, granted: !!caps?.[features[name]],
          clipboard: !!caps?.clipboard, files: !!caps?.files,
          epoch: () => view.active && !view.active() ? 0 : epoch,
          nextID(lane) {
            const id = (ids.get(lane) || 0) + 1;
            if (owner(lane) !== name || !uint32(id)) throw Error('Invalid transaction');
            ids.set(lane, id);
            return id;
          },
          send: (lane, ...args) => owner(lane) === name && send(lane, ...args),
        }));
      }
    } catch { fail('load'); }
  }
  return {
    configure, enabled,
    inputHooks: () => caps?.clipboard ? modules.get('clip')?.inputHooks : undefined,
    presented(next) {
      if (closed || !uint32(next) || !enabled()) return;
      epoch = next;
      for (const [name, track] of modules) if (caps[features[name]]) track.presented(epoch);
    },
    receive(msg) {
      if (!epoch || msg.epoch !== epoch) return;
      const name = owner(msg.lane);
      if (!modules.has(name) || !caps[features[name]] || !uint32(msg.id) ||
          msg.id > (ids.get(msg.lane) || 0) || !msg.body || typeof msg.body !== 'object' ||
          Array.isArray(msg.body) || Object.keys(msg).length !== 6) return fail('protocol_failed');
      modules.get(name).receive(msg);
    },
    reset(reason) {
      epoch = 0;
      for (const track of modules.values()) track.reset(reason);
    },
    close() {
      closed = true;
      epoch = 0;
      for (const track of modules.values()) track.close();
      modules.clear();
    },
  };
}
