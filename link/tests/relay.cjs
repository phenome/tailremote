// Offline Sway + private DERP fixture only. Never log credentials or URLs.
const { chromium } = require('playwright-core')
const { spawn } = require('node:child_process')
const { mkdirSync, copyFileSync, readFileSync, readdirSync, readlinkSync } = require('node:fs')
const { setTimeout: delay } = require('node:timers/promises')
const assert = require('node:assert/strict')
const cwd = process.argv[2]
const events = () => readFileSync(process.env.LAB_EVIDENCE + '/fixture-events.log', 'utf8')
function workers() {
  return readdirSync('/proc').filter(pid => {
    try { return readlinkSync('/proc/' + pid + '/exe') === cwd + '/tailremote-capture' }
    catch { return false }
  })
}
async function until(check, message, ms = 15000) {
  for (const end = Date.now() + ms; Date.now() < end; await delay(100)) if (await check()) return
  throw Error('Timeout waiting for ' + message)
}
async function checkFailure(browser, mode) {
  const control = mode === 'loss'
  const folder = mode === 'missing' ? cwd + '/missing' : cwd
  if (mode === 'missing') {
    mkdirSync(folder)
    copyFileSync(cwd + '/host', folder + '/host')
  }
  const args = control ? '--control' : ''
  const env = mode === 'session' ? {...process.env, XDG_SESSION_ID:'43'} : process.env
  const display = mode === 'display' ? 'HEADLESS-99' : 'HEADLESS-1'
  const host = spawn('script', ['-qec', 'exec ./host --display ' + display + ' ' + args, '/dev/null'], {cwd:folder, env})
  let terminal = ''
  host.stdout.on('data', part => terminal += part)
  const page = await browser.newPage({viewport:{width:320,height:640}})
  try {
    await until(() => /Pairing code: [\w-]{43}/.test(terminal), 'host')
    await page.addInitScript(() => {
      window.RTCPeerConnection = undefined
      // Exercise the authenticated API directly for a forged view-only event.
      Object.defineProperty(window, 'openTailcat', {
        set(open) {
          window.connectRelay = (...args) => {
            window.transport = open(...args)
            return window.transport
          }
        },
        get() { return window.connectRelay }
      })
    })
    if (mode === 'offline') await page.route('https://tailcat.dev/derpmap.json', route => route.abort())
    const sockets = []
    if (control) await page.routeWebSocket('wss://derp1.ipn.dev/**', socket => {
      if (sockets.cut) return socket.close()
      sockets.push(socket, socket.connectToServer())
    })
    await page.goto(terminal.match(/https:\/\/\S+/)[0])
    await page.getByLabel('Pairing code').fill(terminal.match(/Pairing code: ([\w-]+)/)[1])
    await page.getByText('Connect', {exact:true}).click()
    const status = text => until(async () => (await page.getByRole('status').textContent()) === text, text, 30000)
      .catch(async () => { throw Error('Timeout waiting for ' + text + ' Got ' + await page.getByRole('status').textContent()) })
    const canvas = page.locator('canvas')
    if (mode === 'offline') {
      await status('Cannot reach host or relay.')
      assert.ok(!terminal.includes('Paired'))
    } else if (mode === 'session') {
      await status('Cannot verify host session. Sharing stopped.')
    } else if (mode === 'missing') {
      await status('Could not start the desktop worker.')
    } else if (mode === 'lock') {
      await status('Viewing desktop')
      require('node:fs').writeFileSync(process.env.LAB_LOCK_FILE, 'locked')
      await status('Host session locked. Sharing stopped.')
    } else if (mode === 'eof') {
      await status('Viewing desktop')
      assert.equal(workers().length, 1)
      process.kill(Number(workers()[0]), 'SIGKILL')
      await status('Desktop read failed. Sharing stopped.')
    } else if (mode === 'display') {
      await status('Selected display unavailable.')
    } else if (control) {
      await canvas.waitFor()
      assert.ok(sockets.length)
      await canvas.click()
      const start = events().length
      await page.keyboard.down('F8')
      await until(() => events().slice(start).includes('KEY down F8 '), 'held key')
      sockets.cut = true
      await Promise.all(sockets.map(socket => socket.close()))
      await status('Connection lost. Sharing stopped.')
      await until(() => events().slice(start).includes('KEY up F8 '), 'release after loss', 25000)
    } else {
      await status('Viewing desktop')
      assert.ok(await page.evaluate(() => document.body.scrollWidth <= innerWidth))
      const start = events().length
      await canvas.click()
      await page.keyboard.press('F8')
      await page.evaluate(() => window.transport.send('{"t":"key","code":"F8","down":true,"mods":0}'))
      await status('Control denied by host.')
      assert.equal(events().length, start)
    }
    await until(() => !workers().length, 'worker teardown')
    assert.equal(await canvas.isVisible(), false)
    console.log('PASS ' + mode)
  } finally {
    await page.close()
    host.kill()
  }
}

async function main() {
  const browser = await chromium.launch({
    executablePath: '/usr/bin/chromium',
    args: ['--ignore-certificate-errors-spki-list=' + process.env.PIN]
  })
  const host = spawn('script', ['-qec', 'exec ./host --display HEADLESS-1 --control', '/dev/null'], {cwd})
  let terminal = ''
  host.stdout.on('data', part => terminal += part)
  try {
    await until(() => /Pairing code: [\w-]{43}/.test(terminal), 'host')
    const link = terminal.match(/https:\/\/\S+/)[0]
    const code = terminal.match(/Pairing code: ([\w-]+)/)[1]
    const page = await browser.newPage()
    // Make a direct connection impossible, including after integration.
    await page.addInitScript(() => { window.RTCPeerConnection = undefined })
    let bytes = 0
    page.on('websocket', socket => {
      if (socket.url().startsWith('wss://derp1.ipn.dev/'))
        socket.on('framereceived', frame => bytes += frame.payload.length)
    })
    await page.goto(link)
    const connect = async value => {
      await page.getByLabel('Pairing code').fill(value)
      await page.getByText('Connect', {exact:true}).click()
    }
    await connect('')
    await page.getByText('Enter the pairing code from your host.', {exact:true}).waitFor()
    assert.deepEqual(workers(), [])
    await connect('A'.repeat(43))
    await page.getByText('Link rejected.', {exact:true}).waitFor()
    assert.deepEqual(workers(), [])
    assert.equal(await page.locator('canvas').isVisible(), false)
    await connect(code)
    const canvas = page.locator('canvas')
    await until(() => canvas.isVisible(), 'painted canvas').catch(async () => {throw Error('Timeout waiting for paint. ' + await page.getByRole('status').textContent())})
    await page.getByText('Relay', {exact:true}).waitFor()
    const position = () => canvas.evaluate(c => {
      if (c.width !== 640 || c.height !== 480) return -1
      const data = c.getContext('2d').getImageData(0, 240, 640, 1).data
      for (let i=0; i<data.length; i+=4) if (data[i]>200 && data[i+1]>150 && data[i+2]<100) return i/4
      return -1
    })
    const before = bytes
    const pixels = new Set()
    await until(async () => {
      const x = await position()
      if (x >= 0) pixels.add(x)
      return pixels.size >= 4 && bytes > before + 1000
    }, 'moving fixture and DERP traffic')
    console.log('PASS relay denial without worker, live H.264 pixels over DERP')
    const start = events().length
    const rect = await canvas.boundingBox()
    await page.mouse.move(rect.x + rect.width/4, rect.y + rect.height/2)
    await page.mouse.down()
    await page.keyboard.down('F8')
    const check = async text => until(() => events().slice(start).includes(text), text, 4000)
    await check('BUTTON down 1 160 240')
    await check('KEY down F8 ')
    await page.getByText('Disconnect', {exact:true}).evaluate(button => button.click())
    await page.getByText('Disconnected.', {exact:true}).waitFor()
    await check('BUTTON up 1')
    await check('KEY up F8 ')
    await until(() => host.exitCode === 0, 'host shutdown')
    assert.deepEqual(workers(), [])
    assert.equal(await canvas.isVisible(), false)
    const end = events().length
    await page.keyboard.press('F9')
    await page.mouse.click(200, 200)
    await delay(400)
    assert.equal(events().length, end)
    console.log('PASS keyboard, pointer and held input release on disconnect')
    await page.close()
    for (const mode of ['display', 'missing', 'session', 'eof', 'view-only', 'loss', 'offline']) await checkFailure(browser, mode)
    if (process.env.LAB_LOCK_FILE) await checkFailure(browser, 'lock')
  } finally {
    host.kill()
    await browser.close()
  }
}
main().catch(error => {
  console.error(error.message.startsWith('Timeout waiting for ') ? error.message : 'Browser check failed at ' + error.stack.match(/relay\.cjs:\d+/)?.[0])
  process.exitCode = 1
})
