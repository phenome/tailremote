// Loads the host's own web app through Tailcat and runs it in this page.
// The app stays unmodified, so the few browser APIs it uses to reach its
// host are redirected here.
const home = location.pathname, product = document.title; // Tail Assist's page shares this file
const look = document.getElementById('look')?.outerHTML || '';
// These, or from text/*.json in the first language of the browser that is there. web/i18n.js has the same rule.
const language = navigator.languages.map((tag) => !/^zh/i.test(tag) ? tag.toLowerCase().split('-')[0] : /hans/i.test(tag) || !/hant|tw|hk|mo/i.test(tag) ? 'zh-Hans' : 'zh-Hant')
  .find((tag) => ['en', 'zh-Hans', 'zh-Hant', 'ja', 'ko', 'de', 'fr', 'es', 'it', 'pt', 'ru'].includes(tag)) || 'en';
const messages = {
  connecting: 'Connecting…',
  again: 'Try again',
  source: 'Source code',
  none: 'Open the link from TailRemote on the computer you want to reach.',
  link: 'This link is not valid. Copy it again from TailRemote.',
  browser: `This browser cannot open ${product} links. Use a current Chrome, Edge, Firefox or Safari.`,
  storage: 'This browser blocks site data for this page. Allow it, then open the link again.',
  start: 'The viewer did not start.',
  load: 'Could not load the viewer. Check this device’s internet connection.',
  relay: 'Could not reach the Tailcat relay. Check this device’s internet connection.',
  offline: 'Can’t reach this computer. It may be offline, or the link may have been replaced. Get the current link from TailRemote on that computer.',
  ended: 'Session ended. It was ended on the computer. Ask for a new link to connect again.',
  expired: 'This link has expired. Nobody was connected for 5 minutes. Ask for a new link to connect again.',
  busy: 'Someone else is connected to this computer. Try again when they have disconnected.',
  protected: 'Windows is locked or shows a protected screen that only the person at the computer can see. The picture comes back by itself afterwards.',
  replaced: `The link was replaced on the computer. Get the current link from ${product} there.`,
  host: 'The computer is online, but TailRemote is not responding.',
  path: 'Could not open a direct connection for the video, and this browser cannot use the relay instead. Use a current Chrome, Edge or Safari, or try another network.',
  old: `Could not open a direct connection for the video, and ${product} on the computer is too old to use the relay instead. Update it there, or try another network.`,
  both: 'Could not open a direct connection for the video, and the connection over the relay failed too. Try again, or try another network.',
  gone: '"{name}" is no longer available. Copy it again on the computer.',
  refused: `"{name}" could not be downloaded: ${product} on the computer answered with error {status}.`,
  large: '"{name}" is too large. This page can download files of up to 512 MB, if the browser has enough memory.',
  interrupted: 'The connection was interrupted while downloading "{name}". Copy it again on the computer.',
};
let translated;
async function translate() {
  if (language !== 'en') try {
    const file = await fetch(`text/${language}.json`, { signal: AbortSignal.timeout(4000) });
    const texts = JSON.parse((await file.text()).replaceAll('{product}', product));
    Object.assign(messages, texts, texts[product]);
    document.documentElement.lang = language;
  } catch {} // stays English
  document.getElementById('status').textContent = messages.connecting;
  document.getElementById('retry').textContent = messages.again;
  document.querySelector('a').textContent = messages.source;
}
async function fail(code) {
  await translated;
  const heading = document.getElementById('heading'), [, first, rest] = /^(.*?)(?:\. |。|\.$)(.*)$/.exec(messages[code]);
  if (heading) heading.textContent = first;
  document.getElementById('status').textContent = heading ? rest : messages[code];
  document.body.className = 'error';
  document.getElementById('retry').hidden = ['none', 'link', 'browser', 'storage', 'replaced', 'ended', 'expired'].includes(code);
}
function leave(code) {
  sessionStorage.setItem('tailcat.error', code);
  location.reload();
}

async function boot() {
  const files = document.baseURI;
  translated = translate();
  if (language !== 'en') fetch(`i18n/${language}.json`).catch(() => {}); // the app soon needs it
  // Keep the credential out of the address bar and in this tab. The browser's
  // own history still has the opened link, which a page cannot change.
  let link, error;
  try {
    if (location.hash) {
      sessionStorage.setItem('tailcat', location.hash.slice(1));
      history.replaceState(null, '', home);
    }
    link = sessionStorage.getItem('tailcat');
    error = sessionStorage.getItem('tailcat.error');
    sessionStorage.removeItem('tailcat.error');
  } catch { return fail('storage'); }
  if (error) return fail(error);
  if (!link) return fail('none');
  if (!navigator.serviceWorker || !window.navigation || !window.RTCPeerConnection || !window.WebAssembly) return fail('browser');
  let relay;
  try {
    const go = new Go();
    const controlled = new Promise((resolve, reject) => {
      setTimeout(reject, 10000, { name: 'start' }); // such as after a forced reload
      if (navigator.serviceWorker.controller) resolve();
      navigator.serviceWorker.oncontrollerchange = resolve;
    });
    const [{ instance }, module] = await Promise.all([
      WebAssembly.instantiateStreaming(fetch('tailcat.wasm'), go.importObject),
      import('./relay.js'),
      navigator.serviceWorker.register('sw.js'),
    ]);
    go.run(instance);
    relay = module;
    await controlled;
  } catch (e) { return fail({ start: 'start', SecurityError: 'browser' }[e.name] || 'load'); }
  // request(method, path, headers, bodySize, nextBodyChunk, signal, onmessage, onprogress)
  const tunnel = tailcatOpen(link);
  if (!tunnel) return fail('link');
  // A restarted helper or relay is back within seconds, a replaced link never.
  let pc, lost, replaced;
  let relayed, hasRelay, roundTrip = Infinity; // direct first at each visit
  const missed = (code) => {
    if (code === 'relay' || pc?.connectionState === 'connected') lost = 0;
    else if (['offline', 'host'].includes(code) && Date.now() - (lost ||= Date.now()) > 10000) leave(replaced && code === 'offline' ? 'replaced' : code);
  };
  // Tail Assist repeats this every second while the picture stands still.
  let note;
  const showProtected = () => {
    note ||= Object.assign(document.createElement('p'), { role: 'status', textContent: messages.protected,
      style: 'position:absolute;inset:16px 16px auto;z-index:9;margin:auto;width:fit-content;padding:8px 16px;border-radius:8px;background:#fafafa;color:#09090b;pointer-events:none' });
    if (!note.isConnected) document.getElementById('viewer').append(note); // the part that can fill the screen
    clearTimeout(note.timer);
    note.timer = setTimeout(() => note.remove(), 3000);
  };
  const request = (...args) => {
    // Someone at the computer may first have to allow the connection. Other requests work meanwhile, unless the host hangs.
    const check = ['/api/offer', '/tailcat/relay'].includes(args[1]) && setInterval(() => request('GET', '/api/status', []).catch(() => {}), 10000);
    const start = performance.now();
    return tunnel(...args).finally(() => clearInterval(check)).then((res) => {
      const [, ended] = res.headers?.find(([name]) => name === 'Tailcat-Ended') || [];
      if (ended) return new Promise(() => leave(ended === 'expired' ? 'expired' : 'ended')); // Tail Assist's link, nothing else answers
      roundTrip = Math.min(roundTrip, performance.now() - start);
      if (res.status === 502 && new TextDecoder().decode(res.body).includes('TailRemote is not responding')) missed('host'); // the helper's own text
      else lost = 0;
      if (check && res.status === 423) leave('busy'); // Tail Assist lets one person in
      return res;
    }, (e) => { missed(e.message); throw e; });
  };
  let index;
  try { index = await request('GET', '/', []); } catch (e) { return fail(['relay', 'offline'].includes(e.message) ? e.message : 'host'); }
  if (index.status !== 200) return fail('host');
  await translated; // needs this page's elements, which the app replaces

  // The app's own files, requested by the document itself.
  let reason = 'host';
  navigator.serviceWorker.onmessage = ({ data, ports: [port] }) =>
    request('GET', data, []).then((res) => port.postMessage(res), (e) => {
      if (['relay', 'offline'].includes(e.message)) reason = e.message;
      port.postMessage(null);
    });

  // API requests skip the service worker, which cannot outlive the page's exit
  // requests or report upload progress.
  const nativeFetch = window.fetch;
  window.__TAILREMOTE_I18N_BASE__ = '/i18n'; // the app's languages, which hosts do not have, from this page's server
  window.fetch = async (path, init = {}) => {
    if (typeof path !== 'string' || !path.startsWith('/')) return nativeFetch(path, init);
    if (path.startsWith('/i18n/')) return nativeFetch(new URL(path.slice(1).split('?')[0], files), init);
    let { method = 'GET', headers, body, signal } = init;
    signal?.throwIfAborted();
    const [, action] = /^\/api\/(?:sessions\/[^/]+\/)?(offer|audio|stream|display|stats)$/.exec(path) || [];
    if (relayed && action) {
      if (action === 'audio') return new Response(await relay.addAudio(body));
      if (action !== 'stats') body = relay.limit(body);
      if (action === 'offer') {
        const app = pc, res = await relay.offer(app, body, request, NativePC);
        if (res) return new Response(res.body, res);
        await app.giveUp();
        throw new TypeError('relay');
      }
    }
    const bytes = body == null ? null : new Uint8Array(await new Response(body).arrayBuffer());
    const chunks = [bytes];
    const res = await request(method, path, [...new Headers(headers)], bytes?.length, bytes && (async () => chunks.shift()), signal);
    signal?.throwIfAborted();
    if (action === 'offer') hasRelay = res.headers.some(([name]) => name === 'Tailcat-Relay'); // hosts before 2.4.0.1 have none
    if (relayed && action === 'stats' && res.status === 200) return Response.json({ ...await new Response(res.body).json(), networkPath: 'relay:Tailcat' }); // the app's own mark
    return new Response(res.status === 204 ? null : res.body, res);
  };
  window.XMLHttpRequest = class {
    upload = {}; headers = []; abortion = new AbortController();
    open(method, path) { this.method = method; this.path = path; }
    setRequestHeader(...header) { this.headers.push(header); }
    abort() { this.abortion.abort(); }
    async send(file) {
      if (file?.path) return this.download(file);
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
      } catch (e) { this.fail(messages[e.message]); }
    }
    end(status, error) { Object.assign(this, { status, responseText: JSON.stringify({ error }) }).onload?.(); }
    fail(text) {
      if (this.abortion.signal.aborted) this.onabort?.();
      else if (text) this.end(500, text); // the app's list shows it beside the file's name
      else this.onerror?.();
    }
    async download({ name, path, size }) { // see save()
      try {
        const res = await request('GET', path, [], 0, null, this.abortion.signal, undefined, (loaded) => this.upload.onprogress({ loaded, total: size, lengthComputable: true })); // fetch would hold the file twice
        if (res.status === 404) return this.end(404, 'No longer available. Copy it again on the computer.');
        if (res.status === 502) return this.end(502, messages.host);
        if (res.status !== 200) return this.end(res.status, `TailRemote on the computer answered with error ${res.status}.`);
        const href = URL.createObjectURL(new Blob([res.body]));
        Object.assign(document.createElement('a'), { href, download: name }).click();
        setTimeout(() => URL.revokeObjectURL(href), 60000);
        this.end(200);
      } catch (e) {
        const large = 'Too large. This page can download files of up to 512 MB, if the browser has enough memory.';
        this.fail({ ...messages, large }[e.message] || 'The connection was interrupted. Copy it again on the computer.');
      }
    }
  };

  // The app expects both ends on one network. Let the browser find its public
  // address and put it in the offer, as the app sends no candidates later.
  // If no path opens, tell the app that it failed. Its next try uses the relay.
  const NativePC = window.RTCPeerConnection;
  let offer;
  window.RTCPeerConnection = class extends NativePC {
    constructor(config) {
      super(relayed ? config : { ...config, iceServers: [{ urls: 'stun:stun.cloudflare.com:3478' }] });
      pc = this;
      this.relayed = relayed;
      this.addEventListener('connectionstatechange', () => {
        if (this.connectionState === 'connected') {
          this.worked = true;
          replaced = false;
        } else if (this.connectionState === 'failed' && !this.worked && !this.hopeless) this.giveUp();
      });
    }
    get connectionState() { return this.hopeless ? 'failed' : super.connectionState; }
    giveUp() {
      // If the API works, it is the path. If not, request() finds out why.
      return request('GET', '/api/status', []).then((res) => {
        if (res.status === 502 || this.worked || this.signalingState === 'closed') return;
        if (this.relayed) return leave('both');
        if (!hasRelay) return leave('old');
        if (!relay.supported()) return leave('path');
        relayed = true;
        relay.onlyH264();
        this.fail();
      }, () => {});
    }
    fail(code) {
      if (code) return leave(code);
      this.hopeless = true;
      this.dispatchEvent(new Event('connectionstatechange'));
    }
    async setRemoteDescription(description) {
      await super.setRemoteDescription(description);
      if (this.relayed) setTimeout(() => this.giveUp(), 15000);
      else if (hasRelay && relay.supported()) setTimeout(() => { if (['new', 'checking'].includes(this.iceConnectionState)) this.giveUp(); }, 2000 + 4 * roundTrip);
    }
    close() {
      super.close();
      this.dispatchEvent(new Event('close'));
    }
    createDataChannel(...args) {
      const channel = super.createDataChannel(...args);
      channel.addEventListener('message', ({ data }) => {
        if (data === 'link-ended' || data === 'link-expired') leave(data.slice(5));
        if (data === 'screen-protected') showProtected();
        if (data instanceof ArrayBuffer && new Uint8Array(data)[0] === 0x13) offer = data; // the files which the app offers to download
        if (data !== 'link-replaced') return;
        replaced = true;
        setTimeout(() => { if (this.connectionState === 'connected') replaced = false; }, 15000); // the rotation failed
      });
      return channel;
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
    if (path?.startsWith('/display/')) localStorage.setItem('tailremote.lastDisplay', decodeURIComponent(path.slice(9).split('?')[0]));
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
  window.addEventListener('error', ({ target }) => target.type === 'module' && leave(reason), true); // the app cannot start, nor say so
  window.addEventListener('hashchange', () => location.reload());
  window.addEventListener('popstate', () => display(history.state));
  // The browser would ask this page's own server for a file from the host. So
  // drop it on the app, whose list of transfers then hands it to the request above.
  const save = ({ download: name, pathname, search }) => {
    const at = offer ? new TextDecoder('latin1').decode(offer).indexOf(new URLSearchParams(search).get('token')) : -1;
    const size = at < 0 ? 0 : Number(new DataView(offer).getBigUint64(at - 10, true)); // before the token and its length
    const dataTransfer = { types: ['Files'], files: [{ name, size, path: pathname + search }] };
    document.querySelector('.dropZone[data-dest="downloads"]').dispatchEvent(Object.assign(new Event('drop', { bubbles: true }), { dataTransfer }));
  };
  // Middle click is an auxclick.
  for (const type of ['click', 'auxclick']) window.addEventListener(type, (event) => {
    if (event.button > 1) return;
    const a = event.target.closest?.('a[href^="/display/"], a[href^="/api/files/"]');
    if (!a) return;
    event.preventDefault();
    if (a.download) return save(a);
    display(a.pathname);
    window.open(home);
  });
  document.write(new TextDecoder().decode(index.body).replace(/<link rel="manifest"[^>]*>/, '')
    .replaceAll('"/icon', '"icon').replaceAll('>TailRemote<', `>${product}<`)
    .replace(/ data-i18n="conn.connecting">[^<]*/, () => '>' + messages.connecting).replace('</head>', () => look + '</head>'));
  document.close();
}
window.addEventListener('hashchange', () => location.reload());
window.addEventListener('DOMContentLoaded', boot, { once: true });
