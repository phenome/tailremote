const { readInvitation } = require('./invitation.cjs')
// Run last. The final session takes the entire offline DERP fixture down.
const { chromium } = require('playwright-core')
const { spawn } = require('node:child_process')
const { setTimeout: delay } = require('node:timers/promises')
const assert = require('node:assert/strict')

const { readFileSync, readdirSync, readlinkSync } = require('node:fs')
const lab = process.env.LAB_EVIDENCE
const events = () => readFileSync(lab + '/fixture-events.log', 'utf8')
function findProcess(name) {
  return readdirSync('/proc').find(pid => {
    try { return readlinkSync('/proc/' + pid + '/exe') === process.argv[2] + '/' + name }
    catch { return false }
  })
}

async function until(check, label) {
  for (let i = 0; i < 80; i++) {
    if (await check()) return
    await delay(100)
  }
  throw Error('Timeout waiting for ' + label)
}

async function motion(page) {
  const positions = new Set()
  await until(async () => {
    const x = await page.locator('canvas').evaluate(canvas => {
      const data = canvas.getContext('2d').getImageData(0, 240, 640, 1).data
      for (let i = 0; i < data.length; i += 4) {
        if (data[i] > 200 && data[i+1] > 150 && data[i+2] < 100) return i/4
      }
      return -1
    })
    if (x >= 0) positions.add(x)
    return positions.size >= 4
  }, 'moving desktop')
}

async function hold(page, x) {
  const start = events().length
  const box = await page.locator('canvas').boundingBox()
  await page.mouse.move(box.x + box.width*x/640, box.y + box.height/2)
  await page.mouse.down()
  await page.keyboard.down('F8')
  const check = text => until(() => events().slice(start).includes(text), text)
  await check(`MOVE ${x} 240`)
  await check(`BUTTON down 1 ${x} 240`)
  await check('KEY down F8 ')
  return async () => {
    await check('BUTTON up 1')
    await check('KEY up F8 ')
    assert.equal(events().slice(start).split('BUTTON down 1').length, 2)
    await page.keyboard.up('F8')
    await page.mouse.up()
  }
}

async function exercise(browser, mode) {
  const cutRelay = mode === 'cut-relay'
  const host = spawn('script', ['-qec', 'exec ./host --display HEADLESS-1 --control', '/dev/null'], {cwd: process.argv[2]})
  const page = await browser.newPage()
  let stopped
  try {
    await page.addInitScript(() => {
      window.RTCPeerConnection = class extends RTCPeerConnection {
        constructor(config) {
          super(config)
          window.peer = this
        }
      }
    })
    const terminal = await readInvitation(host.stdout)
    const {link, code} = terminal
    await page.goto(link)
    const connect = page.getByRole('button', {name: 'Connect', exact: true})
    const field = page.getByLabel('Pairing code')
    await field.fill('invalid')
    await connect.click()
    await page.getByText('Access denied. Check the pairing code.', {exact:true}).waitFor()
    assert.equal(await page.evaluate(() => !!window.peer), false)
    if (lab) {
      assert.equal(findProcess('tailremote-capture'), undefined)
      assert.equal(await page.locator('canvas').isVisible(), false)
    }
    await field.fill(code)
    await connect.click()
    await page.getByText('Direct', {exact:true}).waitFor({timeout:15000})
    if (mode === 'worker-eof') {
      const pid = Number(findProcess('tailremote-capture'))
      assert.ok(pid > 1)
      process.kill(pid, 'SIGKILL')
      await page.getByText('Desktop read failed. Sharing stopped.', {exact:true}).waitFor()
      await until(() => host.exitCode !== null, 'host shutdown')
      assert.equal(await page.locator('canvas').isVisible(), false)
      assert.equal(await page.locator('#route').textContent(), '')
      console.log('PASS direct worker EOF reported and desktop cleared')
      return
    }
    if (mode === 'host-stop') {
      const pid = Number(findProcess('host'))
      assert.ok(pid > 1)
      process.kill(pid, 'SIGTERM')
      await page.getByText('Connection lost. Sharing stopped.', {exact:true}).waitFor({timeout:20000})
      await until(() => host.exitCode !== null, 'host shutdown')
      if (lab) {
        assert.equal(await page.locator('canvas').isVisible(), false)
        assert.equal(findProcess('tailremote-capture'), undefined)
      }
      console.log('PASS host stop reported as connection loss')
      return
    }
    let released
    if (cutRelay) {
      const counters = () => page.evaluate(async () => {
        const stats = [...(await peer.getStats()).values()]
        const pair = stats.find(s => s.type === 'candidate-pair' && s.nominated)
        const channel = stats.find(s => s.type === 'data-channel')
        return [stats.find(s => s.id === pair.remoteCandidateId).candidateType,
          channel.bytesSent, channel.bytesReceived]
      })
      stopped = Number(findProcess('fixture'))
      assert.ok(stopped > 1)
      process.kill(stopped, 'SIGSTOP')
      await delay(21000)
      const [kind, tx, rx] = await counters()
      assert.ok(['host','srflx','prflx'].includes(kind))
      if (lab) {
        await motion(page)
        released = await hold(page, 480)
      }
      await delay(6000)
      const [, sent, received] = await counters()
      assert.ok(sent > tx && received > rx)
      console.log('PASS direct traffic after DERP shutdown', {kind, sent, received})
    } else {
      if (lab) released = await hold(page, 160)
      stopped = Number(findProcess('fixture'))
      assert.ok(stopped > 1)
      process.kill(stopped, 'SIGSTOP')
      await page.evaluate(() => peer.close())
      await page.getByText('Reconnecting…', {exact:true}).waitFor({timeout:3000})
      const start = events().length
      await page.locator('canvas').evaluate(async canvas => {
        const rect = canvas.getBoundingClientRect()
        for (let i = 0; i < 70; i++) {
          canvas.dispatchEvent(new PointerEvent('pointermove', {isPrimary:true,
            clientX:rect.left + rect.width*(i+1)/140, clientY:rect.top+rect.height/2}))
          await new Promise(resolve => requestAnimationFrame(resolve))
        }
      })
      await page.keyboard.press('F10')
      process.kill(stopped, 'SIGCONT')
      stopped = undefined
      await page.getByText('Relay', {exact:true}).waitFor({timeout:12000})
      if (lab) await until(() => /MOVE 320 240.*KEY down F10 .*KEY up F10 /s.test(events().slice(start)), 'queued input after fallback')
    }
    if (lab) {
      if (!cutRelay) {
        await released()
        const start = events().length
        await page.keyboard.press('F9')
        await until(() => events().slice(start).includes('KEY up F9 '), 'relay input')
      }
      await motion(page)
      console.log('PASS moving desktop via', cutRelay ? 'direct' : 'restored relay')
    }
    await page.getByRole('button', {name:'Disconnect'}).evaluate(button => button.click())
    await page.getByText('Disconnected.', {exact:true}).waitFor()
    if (lab && cutRelay) await released()
    await until(() => host.exitCode !== null, 'host shutdown')
    assert.equal(host.exitCode, 0)
    if (lab) assert.equal(findProcess('tailremote-capture'), undefined)
    console.log('PASS clean disconnect via', cutRelay ? 'direct' : 'restored relay')
  } finally {
    if (stopped > 1) process.kill(stopped, 'SIGCONT')
    host.kill()
    await page.close()
  }
}

async function main() {
  const browser = await chromium.launch({executablePath:'/usr/bin/chromium',
    args:['--ignore-certificate-errors-spki-list=' + process.env.PIN]})
  try {
    if (lab) await exercise(browser, 'worker-eof')
    await exercise(browser, 'host-stop')
    await exercise(browser, 'cut-direct')
    await exercise(browser, 'cut-relay')
  } finally {
    await browser.close()
  }
}

main().catch(error => {
  console.error(error.message.startsWith('Timeout waiting for ') ? error.message : 'Direct browser check failed at ' + error.stack.match(/direct\.cjs:\d+/)?.[0])
  process.exitCode = 1
})
