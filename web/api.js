import { localizeError, localizeUnexpectedResponse, t } from './i18n.js';

const CLIENT_ID_KEY = 'tailremote.clientId';
const CLIENT_ID_RE = /^[a-zA-Z0-9_-]{8,64}$/;
let cachedClientId = '';

function generateClientId() {
  const c = globalThis.crypto;
  if (c?.randomUUID) return c.randomUUID();
  if (c?.getRandomValues) {
    const bytes = new Uint8Array(16);
    c.getRandomValues(bytes);
    return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
  }
  return `${Date.now().toString(16)}-${Math.random().toString(16).slice(2, 14)}`;
}

export function getClientId(storage) {
  let store = null;
  try {
    store = storage ?? (typeof localStorage !== 'undefined' ? localStorage : null);
  } catch {}
  if (store) {
    try {
      const existing = store.getItem(CLIENT_ID_KEY)?.trim() || '';
      if (CLIENT_ID_RE.test(existing)) {
        if (!storage) cachedClientId = existing;
        return existing;
      }
    } catch {}
  }
  if (!storage && cachedClientId) return cachedClientId;
  const id = generateClientId();
  if (!storage) cachedClientId = id;
  if (store) {
    try {
      store.setItem(CLIENT_ID_KEY, id);
    } catch {}
  }
  return id;
}

// Private links carry typed operations only. Never fall through to Pages fetch.
export function statusTransport(send, fail) {
  let id = 0;
  let pending;
  return {
    status() {
      if (pending) return pending.promise;
      let resolve, reject;
      const promise = new Promise((ok, bad) => { resolve = ok; reject = bad; });
      const timer = setTimeout(() => fail('read_failed'), 8000);
      pending = { promise, resolve, reject, timer };
      send(JSON.stringify({ t: 'rpc', id: ++id, op: 'status' }));
      return promise;
    },
    receive(msg) {
      if (!pending || msg.t !== 'result' || msg.id !== id) return fail('read_failed');
      const call = pending;
      clearTimeout(call.timer);
      pending = null;
      if (msg.status === 200 && Array.isArray(msg.body?.displays)) call.resolve(msg.body);
      else if (msg.status === 503 && msg.body?.code === 'displays_failed') call.reject(Error('Could not read displays'));
      else {
        call.reject(Error('Invalid status'));
        fail('read_failed');
      }
    },
    close() {
      clearTimeout(pending?.timer);
      pending?.reject(Error('Disconnected'));
      pending = null;
    },
  };
}

export async function api(path, method = 'GET', body, { signal } = {}) {
  if (method === 'GET' && path === '/api/status' && body === undefined && window.__trInitialStatus) {
    const initial = window.__trInitialStatus;
    window.__trInitialStatus = null;
    return initial;
  }
  let response;
  let text;
  try {
    if (method === 'GET' && path === '/api/status' && body === undefined && window.__trStatusFetch) {
      const prefetched = window.__trStatusFetch;
      window.__trStatusFetch = null;
      response = await prefetched;
    } else {
      response = await fetch(path, {
        method,
        cache: 'no-store',
        headers: body === undefined ? {} : { 'Content-Type': 'application/json' },
        body: body === undefined ? undefined : JSON.stringify(body),
        signal,
      });
    }
    text = await response.text();
  } catch (err) {
    if (err instanceof TypeError) {
      const error = new Error(t('conn.lost'));
      error.detail = err.message || String(err);
      error.cause = err;
      throw error;
    }
    throw err;
  }
  let data;
  try {
    data = text ? JSON.parse(text) : {};
  } catch {
    const error = new Error(localizeUnexpectedResponse(response.status));
    error.status = response.status;
    error.detail = `Unexpected response (HTTP ${response.status})`;
    throw error;
  }
  if (!response.ok) {
    const rawError = typeof data.error === 'string' ? data.error.trim() : '';
    const error = new Error(localizeError(rawError, data.code, response.status));
    error.status = response.status;
    error.code = data.code;
    error.authRequired = Boolean(data.authRequired);
    error.detail = rawError || `HTTP ${response.status}`;
    throw error;
  }
  return data;
}
