import { bytePump, checkTransfer } from './private-bytes.js';
import { extractClipboardData, hasHtmlMedia, protectedClipboard } from './clipboard-data.js';

const LIMIT = 16 * 1024 * 1024;
const encoder = new TextEncoder();
const focused = () => document.hasFocus() && !document.hidden;
const large = 'Clipboard too large';
const empty = 'Clipboard empty';
const unknown = 'Clipboard status unknown. Check the host clipboard before retrying';
const expired = 'Clipboard request expired';
const copied = 'Copied to host clipboard';
const changed = 'Clipboard changed';
const readFailed = 'Could not read clipboard';
const writeFailed = 'Could not write clipboard';

function restricted(types) {
  const names = Array.from(types || [], type => type.toLowerCase());
  if (protectedClipboard(names)) return {kind:'protected'};
  if (names.some(type => type.startsWith('image/') || type === 'text/uri-list' ||
      type === 'x-special/gnome-copied-files')) return {kind:'files'};
}

const supportedText = type => type === 'text/plain' || type === 'text/html';

function snapshotPaste(data) {
  try {
    if (data) {
      const payload = restricted(data.types) || extractClipboardData(data);
      if (payload.kind === 'empty' && data.types?.length && !Array.from(data.types).some(supportedText))
        return {kind:'unsupported'};
      return payload;
    }
  } catch {}
  return {kind:'unreadable'};
}

async function readLocal() {
  if (!focused()) throw Error(readFailed);
  if (!navigator.clipboard?.read) return {kind:'text', text:await navigator.clipboard.readText()};
  const items = await navigator.clipboard.read();
  const blocked = restricted(items.flatMap(item => [...item.types]));
  if (blocked) return blocked;
  const item = items.find(i => i.types.some(supportedText));
  if (!item) return {kind:items.length ? 'unsupported' : 'empty'};
  const load = async type => {
    if (!item.types.includes(type)) return '';
    const blob = await item.getType(type);
    if (blob.size > LIMIT) throw Error(large);
    return blob.text();
  };
  const html = await load('text/html');
  const text = await load('text/plain');
  return html && (!text || hasHtmlMedia(html)) ? {kind:'html', html, text} : {kind:'text', text};
}

function encodeLocal(payload) {
  if (payload.kind === 'unreadable') throw Error(readFailed);
  if (payload.kind === 'protected') throw Error('Protected clipboard content cannot be shared');
  if (payload.kind === 'files') throw Error('Images and files require file transfer');
  if (payload.kind === 'unsupported') throw Error('Clipboard format unavailable');
  const html = payload.kind === 'html' ? payload.html : '';
  const text = payload.text || '';
  if (!html && !text) throw Error(empty);
  if (html.length + text.length > LIMIT) throw Error(large);
  if (html.includes('\0') || text.includes('\0')) throw Error(readFailed);
  const htmlBytes = encoder.encode(html).length;
  const bytes = encoder.encode(html + text);
  if (bytes.length > LIMIT) throw Error(large);
  return {bytes, htmlBytes};
}

export function privateClip(api) {
  const find = id => api.root.querySelector('#' + id);
  const toast = find('transferToast');
  const label = find('transferToastText');
  const action = find('transferToastAction');
  const dismiss = find('transferToastDismiss');
  const allowed = api.supported && api.granted && api.clipboard;
  let epoch = 0, serial = 0, active, field, remote = false, closed = false;
  let reading = false, readTimeout, receipt;
  const live = token => token === serial && epoch && epoch === api.epoch() && !closed;
  function clear() {
    if (field) {
      field.value = '';
      field.remove();
      field = null;
    }
    toast.hidden = action.hidden = true;
    toast.classList.remove('visible', 'clipboard-surface');
    label.textContent = action.textContent = '';
    action.onclick = null;
    action.disabled = false;
  }
  function show(message, button, run) {
    clear();
    label.textContent = message;
    toast.hidden = false;
    toast.classList.add('visible');
    if (button) {
      action.textContent = button;
      action.hidden = false;
      action.onclick = run;
    }
  }
  function stop(cancel) {
    serial++;
    reading = false;
    clearTimeout(readTimeout);
    if (cancel) active?.cancel();
    else active?.reset();
    active = null;
    clear();
  }
  function start() {
    if (closed) return;
    if (!allowed) {
      show(api.supported ? 'Clipboard not permitted' : 'Clipboard unavailable');
      return;
    }
    if (!live(serial)) return;
    stop(true);
    return serial;
  }
  function manual(text, message) {
    const token = serial;
    const copying = text !== undefined;
    show(message, copying ? 'Copy locally' : 'Send clipboard', () => {
      if (!live(token)) return;
      if (copying) copyLocal(text, token);
      else paste({kind:'text', text:field.value});
    });
    toast.classList.add('clipboard-surface');
    field = document.createElement('textarea');
    field.className = 'toastClipField';
    field.rows = 3;
    field.readOnly = copying;
    field.value = text || '';
    field.placeholder = copying ? '' : 'Paste here manually';
    field.setAttribute('aria-label', copying ? 'Select and copy manually' : field.placeholder);
    field.spellcheck = false;
    field.autocomplete = 'off';
    if (!copying) field.onpaste = event => {
      if (!event.isTrusted || !live(token)) return;
      event.preventDefault();
      paste(snapshotPaste(event.clipboardData));
    };
    toast.insertBefore(field, dismiss);
    field.focus();
    if (copying) field.select();
  }
  async function copyLocal(text, token) {
    if (!live(token)) return;
    action.disabled = true;
    try {
      if (!focused()) throw Error(writeFailed);
      await navigator.clipboard.writeText(text);
      if (live(token)) show('Copied');
    } catch {
      if (live(token)) manual(text, writeFailed + ' · Select and copy manually');
    }
  }
  function reconcile(id) {
    const report = message => { active = null; show(message); };
    show('Checking host clipboard…');
    active = {
      receipt: () => id,
      ...checkTransfer({api,lane:'clip',epoch,id,
        complete: () => report(copied),
        fail: e => report(['timeout','invalid','busy'].includes(e.code) ? unknown : e.message),
      }),
    };
  }
  function transfer(token, payload, options = {}) {
    const put = Boolean(payload);
    const size = put ? payload.bytes.length : null;
    let text = '';
    const decoder = new TextDecoder('utf-8', {fatal:true, ignoreBOM:true});
    return new Promise(resolve => {
      function settle(ok, message) {
        options.signal?.removeEventListener('abort', abort);
        if (live(token)) {
          active = null;
          if (ok && !put) manual(text, 'Host clipboard');
          else show(message);
          if (ok && !put) remote = true;
        }
        resolve(ok && Boolean(live(token)) && (!options.signal || focused()));
      }
      const id = api.nextID('clip');
      const pump = bytePump({
        api, lane:'clip', epoch, id, size, limit:LIMIT,
        read: put ? (offset, n) => payload.bytes.subarray(offset, offset + n) : undefined,
        write(_, bytes) { text += decoder.decode(bytes, {stream:true}); },
        consume() {
          text += decoder.decode();
          if (!text || text.includes('\0')) throw Error(readFailed);
        },
        progress:options.keepAlive,
        complete: () => settle(true, copied),
        fail(e, unconfirmed) {
          if (put && unconfirmed && live(token)) {
            // Release the keyboard queue now. A receipt can update the toast
            // but must never authorize a delayed Ctrl+V.
            options.signal?.removeEventListener('abort', abort);
            resolve(false);
            reconcile(id);
            return;
          }
          const timedOut = e.code === 'timeout' ||
            (e.code === 'canceled' && options.signal?.reason === 'timeout');
          settle(false, timedOut ? expired :
            e.code && e.code !== 'invalid' ? e.message : put ? writeFailed : readFailed);
        },
      });
      const abort = () => pump.cancel();
      options.signal?.addEventListener('abort', abort, {once:true});
      active = {
        receive:pump.receive, cancel:abort,
        receipt: () => put && pump.awaitingDone() ? id : undefined,
        reset() { pump.reset(); settle(false); },
      };
      show(put ? 'Sending clipboard…' : 'Reading clipboard…');
      pump.start(put ? 'put' : 'get', put ? {size,htmlBytes:payload.htmlBytes} : {});
    });
  }
  function copy() {
    const token = start();
    if (token) transfer(token);
  }
  async function paste(payload, options = {}) {
    const token = start();
    if (!token) return false;
    if (payload === undefined) {
      reading = true;
      readTimeout = setTimeout(() => {
        if (!live(token)) return;
        stop(true);
        manual(undefined, readFailed + ' · Paste here manually');
      }, 10000);
      try { payload = await readLocal(); }
      catch (error) {
        if (live(token)) {
          if (error.message === large) show(large);
          else manual(undefined, readFailed + ' · Paste here manually');
        }
        return false;
      } finally {
        if (live(token)) {
          reading = false;
          clearTimeout(readTimeout);
        }
      }
    }
    if (!live(token) || options.signal?.aborted) return false;
    if (!focused()) { manual(undefined, 'Paste here manually'); return false; }
    try {
      remote = false;
      return transfer(token, encodeLocal(payload), options);
    } catch (error) { show(error.message); return false; }
  }
  const inputHooks = allowed && api.control ? {
    snapshotPaste,
    onInputRejected(message) {
      if (live(serial)) show(message);
    },
    async onBeforePaste(ready, options) {
      const before = epoch, token = serial;
      const payload = await ready;
      if (!before || epoch !== before || !live(token) || options.signal.aborted || payload?.cancelled) return false;
      const useRemote = remote && focused() && !['protected','unreadable'].includes(payload?.kind);
      const result = useRemote || paste(payload, options);
      const revision = serial;
      if (!await result || (options.waitForInput && !await options.waitForInput())) return false;
      return live(revision) && focused() && !options.signal.aborted;
    },
    onRemoteClipboardAction() {
      if (!live(serial)) return;
      stop(true);
      remote = true;
      show('Host clipboard', 'Copy', copy);
    },
  } : {};
  function button(name, title, run) {
    const b = document.createElement('button');
    b.type = 'button';
    b.textContent = name;
    b.title = title;
    b.disabled = allowed;
    b.onclick = run;
    api.toolbar.append(b);
    return b;
  }
  const get = button('Copy', 'Get host text', copy);
  const put = button('Paste', 'Send clipboard to host', () => paste());
  dismiss.onclick = () => { stop(true); api.stage.focus(); };
  function blur() { remote = false; }
  window.addEventListener('blur', blur);
  function reset(reason) {
    const pending = Boolean(active) || reading;
    receipt = reason === 'route' || reason === 'selection' ? active?.receipt?.() ?? receipt : undefined;
    epoch = 0;
    remote = false;
    stop(false);
    get.disabled = put.disabled = allowed;
    if (pending && reason) show(receipt ? unknown : changed);
  }
  return {
    inputHooks,
    receive: msg => active?.receive(msg),
    presented(next) {
      if (closed) return;
      epoch = next;
      get.disabled = put.disabled = false;
      if (receipt) {
        const id = receipt;
        receipt = undefined;
        reconcile(id);
      }
    },
    reset,
    close() {
      closed = true;
      reset();
      dismiss.onclick = null;
      window.removeEventListener('blur', blur);
      get.remove();
      put.remove();
    },
  };
}
