// Loads the host's own web app through Tailcat and runs it in this page.
// The app stays unmodified, so the few browser APIs it uses to reach its
// host are redirected here.
const home = location.pathname;
const messages = {
  none: 'Open the link from TailRemote on the computer you want to reach.',
  link: 'This link is not valid. Copy it again from TailRemote.',
  browser: 'This browser cannot open TailRemote links. Use a current Chrome, Edge, Firefox or Safari.',
  load: 'Could not load the viewer. Check this device’s internet connection.',
  relay: 'Could not reach the Tailcat relay. Check this device’s internet connection.',
  offline: 'Can’t reach this computer. It may be offline, or the link may have been replaced. Get the current link from TailRemote on that computer.',
  host: 'The computer is online, but TailRemote is not responding.',
  path: 'The two networks do not allow a direct connection. Try another network, or turn off the VPN.',
};
function fail(code) {
  document.getElementById('status').textContent = messages[code];
  document.getElementById('retry').hidden = ['none', 'link', 'browser'].includes(code);
}
function leave(code) {
  sessionStorage.setItem('tailcat.error', code);
  location.reload();
}

async function boot() {
  // Keep the credential out of the address bar, and only as long as this tab.
  if (location.hash) {
    sessionStorage.setItem('tailcat', location.hash.slice(1));
    history.replaceState(null, '', home);
  }
  const link = sessionStorage.getItem('tailcat');
  const error = sessionStorage.getItem('tailcat.error');
  sessionStorage.removeItem('tailcat.error');
  if (error) return fail(error);
  if (!link) return fail('none');
  if (!navigator.serviceWorker || !window.navigation || !window.RTCPeerConnection) return fail('browser');
  try {
    const go = new Go();
    const controlled = new Promise((resolve) => {
      if (navigator.serviceWorker.controller) resolve();
      navigator.serviceWorker.oncontrollerchange = resolve;
    });
    const [{ instance }] = await Promise.all([
      WebAssembly.instantiateStreaming(fetch('tailcat.wasm'), go.importObject),
      navigator.serviceWorker.register('sw.js'),
    ]);
    go.run(instance);
    await controlled;
  } catch { return fail('load'); }
  // request(method, path, headers, bodySize, nextBodyChunk, signal)
  const tunnel = tailcatOpen(link);
  if (!tunnel) return fail('link');
  // A restarted helper or relay is back within seconds, a replaced link never.
  let pc, lost;
  const request = (...args) => tunnel(...args).then((res) => { lost = 0; return res; }, (e) => {
    if (e.message === 'relay' || pc?.connectionState === 'connected') lost = 0;
    else if (e.message === 'offline' && Date.now() - (lost ||= Date.now()) > 10000) leave('offline');
    throw e;
  });
  let index;
  try { index = await request('GET', '/', []); } catch (e) { return fail(e.message in messages ? e.message : 'offline'); }
  if (index.status !== 200) return fail('host');

  // The app's own files, requested by the document itself.
  navigator.serviceWorker.onmessage = ({ data, ports: [port] }) =>
    request('GET', data, []).then((res) => port.postMessage(res), () => port.postMessage(null));

  // API requests skip the service worker, which cannot outlive the page's exit
  // requests or report upload progress.
  const nativeFetch = window.fetch;
  window.fetch = async (path, init = {}) => {
    if (typeof path !== 'string' || !path.startsWith('/')) return nativeFetch(path, init);
    const { method = 'GET', headers, body, signal } = init;
    signal?.throwIfAborted();
    const bytes = body == null ? null : new Uint8Array(await new Response(body).arrayBuffer());
    const chunks = [bytes];
    const res = await request(method, path, [...new Headers(headers)], bytes?.length, bytes && (async () => chunks.shift()), signal);
    signal?.throwIfAborted();
    return new Response(res.status === 204 ? null : res.body, res);
  };
  window.XMLHttpRequest = class {
    upload = {}; headers = []; abortion = new AbortController();
    open(method, path) { this.method = method; this.path = path; }
    setRequestHeader(...header) { this.headers.push(header); }
    abort() { this.abortion.abort(); }
    async send(file) {
      let at = 0;
      const total = file?.size || 0;
      const next = async () => {
        this.upload.onprogress?.({ loaded: at, total, lengthComputable: true });
        if (at < total) return new Uint8Array(await file.slice(at, at += 65536).arrayBuffer());
      };
      try {
        const res = await request(this.method, this.path, this.headers, total, next, this.abortion.signal);
        this.status = res.status;
        this.responseText = new TextDecoder().decode(res.body);
        this.onload?.();
      } catch { this.abortion.signal.aborted ? this.onabort?.() : this.onerror?.(); }
    }
  };

  // The app expects both ends on one network. Let the browser find its public
  // address and put it in the offer, as the app sends no candidates later.
  const NativePC = window.RTCPeerConnection;
  let connected = false;
  window.RTCPeerConnection = class extends NativePC {
    constructor(config) {
      super({ ...config, iceServers: [{ urls: 'stun:stun.cloudflare.com:3478' }] });
      pc = this;
      this.addEventListener('connectionstatechange', () => {
        connected ||= this.connectionState === 'connected';
        if (this.connectionState === 'failed' && !connected) leave('path');
      });
    }
    async setLocalDescription(description) {
      const gathered = new Promise((resolve) => {
        this.addEventListener('icegatheringstatechange', () => this.iceGatheringState === 'complete' && resolve());
        setTimeout(resolve, 2000);
      });
      await super.setLocalDescription(description);
      await gathered;
    }
  };

  // All hosts share this origin and path. Keep the app's tab takeover per
  // host, and turn its own addresses into this page's.
  const NativeChannel = window.BroadcastChannel;
  window.BroadcastChannel = class extends NativeChannel { constructor(name) { super(name + link); } };
  const display = (path) => {
    if (path?.startsWith('/display/')) localStorage.setItem('tailremote.lastDisplay', decodeURIComponent(path.slice(9)));
  };
  for (const name of ['pushState', 'replaceState']) {
    const native = history[name];
    history[name] = (_, title, path) => native.call(history, path, title, home);
  }
  display(history.state);
  navigation.addEventListener('navigate', (event) => {
    const { pathname } = new URL(event.destination.url);
    if (!pathname.startsWith('/display/')) return;
    event.preventDefault();
    display(pathname);
    location.reload();
  });
  document.open(); // drops the window's listeners
  window.addEventListener('hashchange', () => location.reload());
  window.addEventListener('popstate', () => display(history.state));
  window.addEventListener('click', (event) => {
    const a = event.target.closest?.('a[href^="/display/"]');
    if (!a) return;
    event.preventDefault();
    display(a.pathname);
    window.open(home);
  });
  document.write(new TextDecoder().decode(index.body).replace(/<link rel="manifest".*/, '').replaceAll('"/icon', '"icon'));
  document.close();
}
window.addEventListener('hashchange', () => location.reload());
window.addEventListener('DOMContentLoaded', boot, { once: true });
