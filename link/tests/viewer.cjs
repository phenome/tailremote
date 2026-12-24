const { readInvitation } = require('./invitation.cjs')
const { chromium } = require('playwright-core')
const { spawn } = require('node:child_process')
const { setTimeout: delay } = require('node:timers/promises')
const assert = require('node:assert/strict')
const site = 'https://phenome.github.io/tailremote/'
const prompt = 'Enter the pairing code from your host.'
const paired = 'Paired. Waiting for video…'
const unreachable = 'Cannot reach host or relay.'

async function expectStatus(page, message) {
  try {
    await page.getByText(message, { exact: true }).waitFor({ timeout: 20000 })
  } catch {
    throw Error('Expected ' + message + ' Got ' + await page.getByRole('status').textContent())
  }
}

async function main() {
  const browser = await chromium.launch({
    executablePath: '/usr/bin/chromium',
    args: ['--ignore-certificate-errors-spki-list=' + process.env.PIN]
  })
  // Pairing tests also run against a guarded build without a login session.
  // Keep its production worker untouched and test the real desktop in relay.cjs.
  const fs = require('node:fs')
  const dir = fs.mkdtempSync(process.argv[2] + '/pair-')
  fs.copyFileSync(process.argv[2] + '/host', dir + '/host')
  fs.writeFileSync(dir + '/tailremote-capture', String.raw`#!/bin/sh
test "$*" = "--display HEADLESS-1" || exit 1
printf '\000\000\000\020\001{"t":"started"}'
cat >/dev/null
`, {mode:0o755, flag:'wx'})
  const host = spawn('script', ['-qec', './host --display HEADLESS-1 >../stdout 2>../stderr', '/dev/null'], { cwd: dir })
  const observed = []
  const sockets = []
  async function open(url, failRead = false) {
    const page = await browser.newPage({ viewport: {width: 320, height: 640} })
    page.on('request', req => observed.push(req.url(), JSON.stringify(req.headers()), req.postData() || ''))
    page.on('console', msg => observed.push(msg.text()))
    page.on('pageerror', err => observed.push(err.message))
    page.on('websocket', ws => { sockets.push(ws.url()); observed.push(ws.url()) })
    if (failRead) await page.route(site + 'tailcat.wasm', route => route.abort())
    await page.goto(url)
    assert.ok(page.url() === site)
    assert.ok(await page.evaluate(() => document.body.scrollWidth <= innerWidth))
    return page
  }

  try {
    const landing = await open(site)
    await expectStatus(landing, 'Open the private link from your host.')
    await landing.goto(site + '#invalid')
    await landing.waitForURL(site, {timeout: 2000})
    await expectStatus(landing, 'Invalid private link.')
    await expectStatus(await open(site + '#v=1&a=tcBAD&k=secret&e=123'), 'Invalid private link.')
    const terminal = await readInvitation(host.stdout)
    const {link, code} = terminal
    const address = new URLSearchParams(link.split('#')[1]).get('a')
    assert.ok(!link.includes(code))
    const probe = spawn('./probe', [], {cwd: process.argv[2], stdio: ['pipe', 'inherit', 'inherit']})
    probe.stdin.end(JSON.stringify({address, code}))
    assert.equal(await new Promise(resolve => probe.once('exit', resolve)), 0)
    await delay(4100) // Refill two admission attempts.
    await expectStatus(await open(link, true), 'Viewer failed to load.')
    await expectStatus(await open(link.replace(address, 'tcBAD')), 'Invalid private link.')
    await expectStatus(await open(link.replace(/e=\d+$/, 'e=1000000000')), 'Link expired. Create a new link.')
    // Exercise the real route wrapper and retry UI at the WASM close boundary.
    const retry = await open(link)
    await expectStatus(retry, prompt)
    for (const [reason, message] of [
      ['pair_write_failed', 'Could not send the pairing code.'],
      ['pair_read_failed', 'Could not read the pairing response.'],
      ['pair_invalid', 'Invalid pairing response.'],
      ['expired', 'Link expired. Create a new link.']
    ]) {
      await retry.evaluate(reason => {
        window.openTailcat = (address, code, record, close) => {
          queueMicrotask(() => close(reason))
          return {close() {}}
        }
      }, reason)
      await retry.getByLabel('Pairing code').fill('invalid')
      await retry.getByText('Connect', {exact:true}).click()
      await expectStatus(retry, message)
    }
    assert.equal(await retry.getByLabel('Pairing code').isVisible(), false)
    await retry.close()
    const viewer = await open(link)
    await viewer.evaluate(() => {
      window.violations = []
      document.addEventListener('securitypolicyviolation', event => window.violations.push(event.effectiveDirective))
    })
    const field = viewer.getByLabel('Pairing code')
    const connect = viewer.getByRole('button', {name: 'Connect', exact: true})
    await expectStatus(viewer, prompt)
    assert.equal(await field.getAttribute('type'), 'password')
    await connect.click()
    await expectStatus(viewer, prompt)
    assert.equal(sockets.length, 0)
    assert.ok(!observed.some(s => s.includes('tailcat.dev')))
    await field.fill('A'.repeat(43))
    await connect.click()
    await expectStatus(viewer, 'Access denied. Check the pairing code.')
    assert.ok(!terminal.includes('Paired'))
    await field.fill(code)
    await connect.click()
    await expectStatus(viewer, paired)
    assert.ok(terminal.includes('Paired'))
    assert.ok(sockets.length >= 2 && sockets.every(url => url.startsWith('wss://derp1.ipn.dev/')))
    assert.ok(!(await field.inputValue()))
    assert.ok(await viewer.evaluate(() => !localStorage.length && !sessionStorage.length && !document.cookie))

    async function cannotJoin() {
      const other = await open(link)
      await expectStatus(other, prompt)
      await other.getByLabel('Pairing code').fill(code)
      await other.getByText('Connect', {exact: true}).click()
      await expectStatus(other, unreachable)
    }
    await cannotJoin()
    await expectStatus(viewer, paired)
    await viewer.getByRole('button', {name: 'Disconnect'}).click()
    await expectStatus(viewer, 'Disconnected.')
    assert.deepEqual(await viewer.evaluate(() => window.violations), [])
    await new Promise(resolve => host.exitCode !== null ? resolve() : host.once('exit', resolve))
    assert.equal(host.exitCode, 0)
    assert.ok(terminal.includes('Sharing stopped.'))
    await cannotJoin()
    assert.equal(terminal.occurrences(code), 1)
    assert.equal(terminal.occurrences(address), 1)
    assert.ok(!observed.some(text => text.includes(code) || text.includes(address)))
    console.log('PASS Chromium pairing, denial, single viewer, disconnect, expiry, load failure, unreachable and secret handling')
  } finally {
    host.kill()
    fs.rmSync(dir, {recursive:true})
    await browser.close()
  }
}
// Playwright errors can contain navigation URLs or field values.
main().catch(error => {
  console.error(error.message.startsWith('Expected ') ? error.message : 'Browser check failed at ' + error.stack.match(/viewer\.cjs:\d+/)?.[0])
  process.exitCode = 1
})
