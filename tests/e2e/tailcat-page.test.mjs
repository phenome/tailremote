// Whether the Tailcat page says what is wrong when one of its files, or one of
// the app's, does not load. The WebAssembly program is replaced by a stand-in.
import test from 'node:test';
import assert from 'node:assert/strict';
import http from 'node:http';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';

const page = new URL('../../tailcat/page/', import.meta.url);
const files = {
  'wasm_exec.js': `window.Go = class { importObject = {}; run() {
    window.tailcatOpen = (link) => link === 'good' && (async (method, path) => {
      if (path !== '/') throw new Error('offline');
      return { status: 200, headers: [], body: new TextEncoder().encode('<script type="module" src="/app.js"></script>') };
    });
  } };`,
  'tailcat.wasm': Buffer.from('0061736d01000000', 'hex'),
};
const types = { html: 'text/html', js: 'text/javascript', wasm: 'application/wasm' };
const report = '<script>setInterval(() => document.body && navigator.sendBeacon("/page/said", document.body.textContent), 50)</script>';

async function said(link, missing) {
  let heard;
  const text = new Promise((resolve) => { heard = resolve; });
  const server = http.createServer(async (req, res) => {
    const name = req.url.replace('/page/', '') || 'index.html'; // the app's files are outside its folder, as on GitHub Pages
    if (name === 'said') {
      let body = '';
      for await (const part of req) body += part;
      if (body.trim() && !body.startsWith('Connecting')) heard(body);
      return res.end();
    }
    const body = name === missing ? null : files[name] || await readFile(new URL(name, page)).catch(() => null);
    if (!body) return res.writeHead(404).end();
    res.setHeader('Content-Type', types[name.split('.').pop()] || 'application/octet-stream');
    res.end(name === 'index.html' ? report + body : body);
  }).listen(0, '127.0.0.1');
  await once(server, 'listening');
  const profile = await mkdtemp(path.join(tmpdir(), 'tailcat-page-'));
  const chrome = spawn(process.env.WEB_E2E_CHROME || 'google-chrome', ['--headless=new', '--disable-gpu', '--no-first-run', '--disable-background-networking',
    '--remote-debugging-port=0', `--user-data-dir=${profile}`, `http://127.0.0.1:${server.address().port}/page/#${link}`], { stdio: 'ignore' });
  const closed = once(chrome, 'close');
  try {
    return await Promise.race([text, closed.then(() => 'Chrome ended'), new Promise((resolve) => setTimeout(resolve, 20000, 'Connecting').unref())]);
  } finally {
    chrome.kill();
    await closed.catch(() => {});
    server.closeAllConnections();
    server.close();
    await rm(profile, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });
  }
}

test('the page loads', async () => assert.match(await said('bad'), /^This link is not valid/));
for (const name of ['boot.js', 'wasm_exec.js', 'tailcat.wasm', 'relay.js', 'swap.js', 'sw.js']) {
  test(`without ${name}`, async () => assert.match(await said('bad', name), /^Could not load the viewer/));
}
test("without the app's script", async () => assert.match(await said('good'), /^Can’t reach this computer/));
