const CHUNK = 8192;
const shape = (obj, ...keys) => obj && typeof obj === 'object' && !Array.isArray(obj) &&
  Object.keys(obj).length === keys.length && keys.every(k => Object.hasOwn(obj, k));

function encode(bytes) {
  return btoa(String.fromCharCode(...bytes));
}

// Keep a retry independent of the payload and the old transfer's callbacks.
// A new begin must not overtake its cancellation on the same ordered lane.
const cancellations = new WeakMap();
function flushCancels(api) {
  const queue = cancellations.get(api);
  if (!queue) return true;
  clearTimeout(queue.timer);
  while (queue.length) {
    const {lane,epoch,id} = queue[0];
    if (api.epoch() === epoch && performance.now() < queue[0].deadline && !api.send(lane, epoch, id, 'cancel', {})) {
      queue.timer = setTimeout(() => flushCancels(api), 16);
      return false;
    }
    queue.shift();
  }
  cancellations.delete(api);
  return true;
}

function cancelTransfer(api, lane, epoch, id) {
  const queue = cancellations.get(api) || [];
  queue.push({lane,epoch,id,deadline:performance.now() + 10000});
  cancellations.set(api, queue);
  flushCancels(api);
}

export function bytePump({api, lane, epoch, id, size, limit = size, read, write, consume,
  progress, complete, fail}) {
  let started = false, next = 0, pending, phase = 'new', retry, idle;
  const live = () => phase !== 'closed' && api.epoch() === epoch;
  function reset() {
    phase = 'closed';
    clearTimeout(retry);
    clearTimeout(idle);
  }
  function stop(error, cancel = true) {
    if (!live()) return reset();
    reset();
    if (cancel && started) cancelTransfer(api, lane, epoch, id);
    fail(error);
  }
  function touch() {
    clearTimeout(idle);
    idle = setTimeout(() => stop(Object.assign(Error('Request expired'), {code:'timeout'})), 10000);
  }
  function send(op, body, waitFor) {
    phase = 'sending';
    function attempt() {
      if (!live()) return reset();
      if ((!started && !flushCancels(api)) || !api.send(lane, epoch, id, op, body)) {
        retry = setTimeout(attempt, 16);
        return;
      }
      started = true;
      phase = waitFor;
      touch();
    }
    attempt();
  }
  async function upload() {
    if (next === size) return send('end', {}, 'done');
    phase = 'reading';
    const length = Math.min(size - next, CHUNK);
    const bytes = await read(next, length);
    if (!live()) return;
    if (!(bytes instanceof Uint8Array) || bytes.length !== length) throw Error('Short read');
    pending = next + length;
    send('chunk', {offset:next, data:encode(bytes)}, 'ack');
  }
  const invalid = () => stop(Object.assign(Error('Invalid transfer response'), {code:'invalid'}));
  async function handle(op, body) {
    if (op === 'done' && shape(body, 'ok', 'error', 'code') && body.ok === false &&
        typeof body.error === 'string' && typeof body.code === 'string') {
      return stop(Object.assign(Error(body.error), {code:body.code}), false);
    }
    if (!['ready','ack','chunk','end','done'].includes(op) || phase !== op) return invalid();
    switch (op) {
      case 'ready':
        if (!shape(body, 'size') || !Number.isSafeInteger(body.size) || body.size < 0 ||
            body.size > limit || (size !== null && body.size !== size)) return invalid();
        size = body.size;
        touch();
        if (read) return upload();
        phase = size ? 'chunk' : 'end';
        return;
      case 'ack':
        if (!shape(body, 'next') || body.next !== pending) return invalid();
        next = pending;
        progress?.(next);
        if (live()) return upload();
        return;
      case 'chunk': {
        if (!shape(body, 'offset', 'data') || body.offset !== next ||
            typeof body.data !== 'string' || !body.data.length || body.data.length > 10924) return invalid();
        const bytes = Uint8Array.from(atob(body.data), c => c.charCodeAt(0));
        if (!bytes.length || bytes.length > Math.min(size - next, CHUNK) || encode(bytes) !== body.data) return invalid();
        phase = 'writing';
        await write(next, bytes);
        if (!live()) return;
        next += bytes.length;
        progress?.(next);
        if (live()) send('ack', {next}, next === size ? 'end' : 'chunk');
        return;
      }
      case 'end':
        if (!shape(body)) return invalid();
        phase = 'consuming';
        await consume();
        if (live()) send('finish', {}, 'done');
        return;
      case 'done':
        if (!shape(body, 'ok', 'value') || body.ok !== true || !body.value ||
            typeof body.value !== 'object' || Array.isArray(body.value)) return invalid();
        reset();
        complete(body.value);
        return;
      default: invalid();
    }
  }
  return {
    awaitingDone: () => phase === 'done',
    start(op, body) {
      if (!live() || phase !== 'new') return;
      touch();
      send(op, body, 'ready');
    },
    receive(msg) {
      if (live() && msg.lane === lane && msg.epoch === epoch && msg.id === id)
        return handle(msg.op, msg.body).catch(stopError => stop(stopError));
    },
    cancel: () => stop(Object.assign(Error('Canceled'), {code:'canceled'})),
    reset,
  };
}

// Reconcile a possibly committed operation across a route change. No payload
// or original commit callback survives the interruption.
export function checkTransfer({api, lane, epoch, id, complete, fail}) {
  let retry, timer, closed = false;
  function reset() {
    closed = true;
    clearTimeout(timer);
    clearTimeout(retry);
  }
  function request() {
    if (closed || epoch !== api.epoch()) return reset();
    if (!api.send(lane, epoch, id, 'check', {})) retry = setTimeout(request, 16);
  }
  timer = setTimeout(() => {
    reset();
    if (epoch === api.epoch()) fail(Object.assign(Error('Request expired'), {code:'timeout'}));
  }, 10000);
  request();
  return {
    reset, cancel:reset,
    receive(msg) {
      if (closed || epoch !== api.epoch() || msg.lane !== lane || msg.epoch !== epoch || msg.id !== id) return;
      if (msg.op === 'working' && shape(msg.body)) {
        clearTimeout(retry);
        retry = setTimeout(request, 250);
      } else if (msg.op === 'done') {
        reset();
        const body = msg.body;
        if (shape(body,'ok','value') && body.ok === true && body.value && typeof body.value === 'object' &&
            !Array.isArray(body.value)) complete(body.value);
        else if (shape(body,'ok','code','error') && body.ok === false &&
            typeof body.code === 'string' && typeof body.error === 'string')
          fail(Object.assign(Error(body.error), {code:body.code}));
        else fail(Object.assign(Error('Invalid response'), {code:'invalid'}));
      }
    },
  };
}
