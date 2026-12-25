// Run with LAB_GUARD=1. Only the fixture sockets inside the lab are changed.
const { readInvitation } = require('./invitation.cjs')
const { chromium } = require('playwright-core')
const { spawn, execFileSync } = require('node:child_process')
const { setTimeout: delay } = require('node:timers/promises')
const { once } = require('node:events')
const assert = require('node:assert/strict')
const fs = require('node:fs')
const cwd = process.argv[2]
const lock = process.env.LAB_LOCK_FILE

function processes(name) {
  return fs.readdirSync('/proc').filter(pid => {
    try { return fs.readlinkSync('/proc/' + pid + '/exe') === cwd + '/' + name }
    catch { return false }
  })
}

async function transportFaults(browser, link) {
  for (const fault of ['write', 'read']) {
    const page = await browser.newPage()
    await page.goto(link)
    await page.waitForSelector('#code:visible')
    await page.evaluate(fault => {
      window.openTailcat = (address, code, record, close) => {
        queueMicrotask(() => {
          record('{"t":"paired","ends":2000000000}')
          record('{"t":"bridge","v":2,"control":false,"pinned":false}')
        })
        return {
          send() {
            if (fault === 'write') return false
            queueMicrotask(() => close('lost'))
            return true
          },
          close() {}
        }
      }
    }, fault)
    await page.fill('#code', 'test')
    await page.click('#connect')
    await page.getByText('Desktop ' + fault + ' failed. Sharing stopped.').waitFor({timeout:5000})
    assert.equal(await page.locator('#viewer').count(), 0)
    await page.close()
  }
}

async function trial(browser, flags, check, env = {}) {
  const host = spawn('script', ['-qec', 'exec ./tailremote ' + flags, '/dev/null'],
    { cwd, env: {...process.env, ...env} })
  const exited = once(host, 'exit')
  const page = await browser.newPage({viewport:{width:320, height:640}})
  const requests = []
  const errors = []
  page.on('request', r => requests.push(new URL(r.url()).pathname))
  page.on('pageerror', e => errors.push(e.name))
  page.setDefaultTimeout(12000)
  try {
    const terminal = await readInvitation(host.stdout)
    assert.ok(terminal.includes('temporary display') && terminal.includes('--control'))
    if (flags === '--display HEADLESS-2 --control') await transportFaults(browser, terminal.link)
    await page.addInitScript(() => localStorage.setItem('tailremote.lastDisplay', 'HEADLESS-1'))
    await page.goto(terminal.link)
    assert.equal(page.url(), 'https://phenome.github.io/tailremote/')
    await page.waitForSelector('#code:visible')
    assert.equal(processes('tailremote-host').length, 0)
    assert.ok(!requests.includes('/tailremote/web/app.js'))
    // Observe the authenticated public wire, including fields withheld by the UI.
    await page.evaluate(() => {
      const open = window.openTailcat
      window.records = []
      window.openTailcat = (address, code, record, close) => {
        window.transport = open(address, code, body => {
          window.records.push(JSON.parse(body))
          record(body)
        }, close)
        return window.transport
      }
    })
    await page.fill('#code', terminal.code)
    await page.click('#connect')
    await check(page, page.locator('dialog[open] .displayRow'))
    await exited
    assert.equal(processes('tailremote-host').length, 0)
    assert.ok(!requests.some(p => /\/(api|display)\//.test(p)))
    assert.deepEqual(errors, [])
  } finally {
    host.kill()
    await page.close()
    fs.rmSync(lock, {force:true})
  }
}

async function main() {
  assert.equal(process.env.LAB_GUARD, '1')
  assert.ok(lock)
  const browser = await chromium.launch({
    executablePath: '/usr/bin/chromium',
    args: ['--ignore-certificate-errors-spki-list=' + process.env.PIN]
  })
  try {
    await trial(browser, '', async (page, rows) => {
      await rows.first().waitFor()
      assert.equal(await rows.count(), 1)
      assert.equal(await page.locator('video').evaluate(v => v.srcObject), null)
      assert.equal(processes('tailremote-capture').length, 0)
      const [pid] = processes('tailremote-host')
      for (const file of ['tcp','tcp6']) {
        const listeners = fs.readFileSync('/proc/net/' + file, 'utf8').trim().split('\n')
          .map(line => line.trim().split(/\s+/)).filter(fields => fields[3] === '0A')
        const fds = fs.readdirSync('/proc/' + pid + '/fd').map(fd => fs.readlinkSync('/proc/' + pid + '/fd/' + fd))
        assert.ok(!listeners.some(fields => fds.includes('socket:[' + fields[9] + ']')))
      }
      const socket = process.env.XDG_RUNTIME_DIR + '/' + process.env.WAYLAND_DISPLAY
      fs.renameSync(socket, socket + '.held')
      try {
        await page.getByText('Could not read displays', {exact:true}).waitFor()
        assert.equal(await rows.count(), 0)
      } finally { fs.renameSync(socket + '.held', socket) }
      execFileSync('swaymsg', ['create_output'])
      await rows.nth(1).waitFor()
      assert.ok(await page.evaluate(() => records.some(r => r.t === 'ping')))
      fs.writeFileSync(lock, 'locked')
      await page.getByText('Host session locked. Sharing stopped.').waitFor({timeout: 3000})
      assert.equal(await rows.count(), 0)
    })
    await trial(browser, '--display HEADLESS-2 --control', async (page, rows) => {
      await rows.first().waitFor()
      assert.equal(await rows.count(), 1)
      const [paired, bridge, result] = await page.evaluate(() => records.filter(r => r.t !== 'ping'))
      assert.deepEqual(Object.keys(paired).sort(), ['ends','t'])
      assert.deepEqual(bridge, {t:'bridge',v:2,control:true,pinned:true})
      assert.deepEqual(Object.keys(result.body).sort(), ['displayModes','displays','platform','virtualDisplays'])
      assert.deepEqual(result.body.displays.map(d => d.id), ['HEADLESS-2'])
      assert.equal(result.body.virtualDisplays, false)
      assert.equal(await page.locator('dialog a, .addVirtualRow, .rowIconBtn').count(), 0)
      await page.evaluate(() => transport.send('{"t":"rpc","id":2,"op":"status","op":"create"}'))
      await page.getByText('Invalid desktop command. Sharing stopped.').waitFor()
    })
    await trial(browser, '--display HEADLESS-99', async (page, rows) => {
      await page.getByText('No displays connected', {exact:true}).waitFor()
      assert.equal(await rows.count(), 0)
      await page.getByRole('button', {name:'Disconnect', exact:true}).click()
      await page.getByText('Disconnected.', {exact:true}).waitFor()
    })
    await trial(browser, '', async page => {
      await page.getByText('Cannot verify host session. Sharing stopped.').waitFor()
      assert.equal(await page.locator('#viewer').count(), 0)
    }, {XDG_SESSION_ID:'43'})
    await trial(browser, '', async (page, rows) => {
      await rows.first().waitFor()
      const [pid] = processes('tailremote-host')
      process.kill(Number(pid), 'SIGSTOP')
      try { await delay(800) } finally { process.kill(Number(pid), 'SIGCONT') }
      await page.getByText('Cannot verify host session. Sharing stopped.').waitFor({timeout:3000})
    })
    console.log('PASS chooser, scoped status, enumeration recovery, denial, idle lock and missing login')
  } finally { await browser.close() }
}
// Playwright diagnostics can contain the invitation or pairing code.
main().catch(e => {
  console.error('Chooser check failed at', e.stack.match(/chooser\.cjs:\d+/)?.[0], e.name)
  process.exitCode = 1
})
