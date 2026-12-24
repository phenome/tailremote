// Only the static site is local. Keep credentials and raw diagnostics in memory.
const { chromium } = require('playwright-core')
const { spawn } = require('node:child_process')
const { setTimeout: delay } = require('node:timers/promises')
const assert = require('node:assert/strict')
const fs = require('node:fs')
const site = 'https://phenome.github.io/tailremote/'
const cwd = process.argv[2]
const types = {html:'text/html', js:'text/javascript', css:'text/css', wasm:'application/wasm'}
const server = require('node:https').createServer({
  key: fs.readFileSync(cwd + '/key.pem'), cert: fs.readFileSync(cwd + '/cert.pem')
}, (req, res) => {
  const file = req.url === '/tailremote/' ? 'index.html' : req.url.match(/^\/tailremote\/([\w]+\.(?:js|css|wasm))$/)?.[1]
  if (!file || !fs.existsSync(cwd + '/viewer/' + file)) return res.writeHead(404).end()
  res.setHeader('Content-Type', types[file.split('.').pop()])
  fs.createReadStream(cwd + '/viewer/' + file).pipe(res)
})

async function main() {
  server.listen(443, '127.0.0.1')
  await require('node:events').once(server, 'listening')
  const browser = await chromium.launch({
    executablePath: '/usr/bin/chromium',
    args: ['--ignore-certificate-errors-spki-list=' + process.env.PIN]
  })
  fs.writeFileSync(cwd + '/tailremote-capture', String.raw`#!/bin/sh
printf '\000\000\000\020\001{"t":"started"}'
cat >/dev/null
`, {mode:0o755, flag:'wx'})
  const host = spawn('script', ['-qec', 'exec ./host --display HEADLESS-1', '/dev/null'], {cwd})
  let terminal = ''
  host.stdout.on('data', chunk => terminal += chunk)
  try {
    const page = await browser.newPage()
    const observed = []
    const violations = []
    let bytes = 0, consoleErrors = 0
    page.on('request', req => observed.push(req.url(), JSON.stringify(req.headers()), req.postData() || ''))
    page.on('websocket', ws => {
      observed.push(ws.url())
      if (/^wss:\/\/[\w.-]+\.ipn\.dev\//.test(ws.url()))
        ws.on('framereceived', frame => bytes += frame.payload.length)
    })
    page.on('console', msg => {
      observed.push(msg.text())
      if (/content security policy/i.test(msg.text())) {
        consoleErrors++
        console.log('CSP console', msg.type(), msg.text().includes('/derp/probe') ? 'blocked /derp/probe' : 'other', msg.location().lineNumber)
      }
    })
    await page.exposeFunction('reportViolation', event => {
      violations.push(event)
      console.log('CSP', event)
    })
    await page.addInitScript(() => {
      const sanitize = value => {
        try {
          const url = new URL(value)
          return url.origin + (/^\/tailremote\/[\w.]+$/.test(url.pathname) ? url.pathname : '')
        } catch { return 'non-URL' }
      }
      document.addEventListener('securitypolicyviolation', event => window.reportViolation({
        directive: event.effectiveDirective, blocked: sanitize(event.blockedURI),
        source: sanitize(event.sourceFile), line: event.lineNumber, column: event.columnNumber
      }))
    })
    for (let i = 0; i < 200 && !/Pairing code: [\w-]{43}/.test(terminal); i++) await delay(100)
    const link = terminal.match(/https:\/\/phenome\.github\.io\/tailremote\/#\S+/)[0]
    const code = terminal.match(/Pairing code: ([\w-]+)/)[1]
    const address = new URLSearchParams(link.split('#')[1]).get('a')
    await page.goto(link)
    assert.ok(page.url() === site)
    await page.getByLabel('Pairing code').fill(code)
    await page.getByText('Connect', {exact:true}).click()
    await page.getByText('Paired. Waiting for video…', {exact:true}).waitFor()
    assert.ok(bytes > 0 && terminal.includes('Paired'))
    await page.getByText('Disconnect', {exact:true}).click()
    await page.getByText('Disconnected.', {exact:true}).waitFor()
    if (host.exitCode === null) await new Promise(resolve => host.once('exit', resolve))
    assert.equal(host.exitCode, 0)
    assert.ok(!observed.some(text => text.includes(code) || text.includes(address)))
    console.log('PASS public DERP pairing and disconnect')
    assert.equal(violations.length, 0)
    assert.equal(consoleErrors, 0)
    assert.ok(!observed.some(text => text.includes('/derp/probe')))
    console.log('PASS no CSP violations')
  } finally {
    host.kill()
    await browser.close()
  }
}
main().finally(() => server.close()).catch(error => {
  console.error('Browser check failed at ' + error.stack.match(/public\.cjs:\d+/)?.[0])
  process.exitCode = 1
})
