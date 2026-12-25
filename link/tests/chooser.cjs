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
  for (const fault of ['write', 'read', 'owned']) {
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
          send(message) {
            if (fault === 'owned') {
              const {id, op} = JSON.parse(message)
              const display = {id:'temporary', name:'Temporary', width:800, height:600, pixelWidth:800, isVirtual:true}
              const reply = op === 'select'
                ? {status:409, body:{code:'output_expired', error:'Virtual display disconnected'}}
                : {status:200, body:{platform:'linux', displays:[display]}}
              queueMicrotask(() => record(JSON.stringify({t:'result', id, ...reply})))
              window.loseDisplay = () => record(JSON.stringify({t:'display_lost', error:'Could not read displays'}))
              return true
            }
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
    if (fault === 'owned') {
      await page.locator('.displayRowMain').click({timeout:5000})
      await page.getByText('Could not switch display. Virtual display disconnected', {exact:true}).waitFor({timeout:3000})
      await page.evaluate(() => loseDisplay())
      await page.getByText('Could not switch display. Could not read displays', {exact:true}).waitFor({timeout:3000})
      await page.close()
      continue
    }
    await page.getByText('Desktop ' + fault + ' failed. Sharing stopped.').waitFor({timeout:5000})
    assert.equal(await page.locator('#viewer').count(), 0)
    await page.close()
  }
}

async function trial(browser, flags, check, env = {}) {
  const host = spawn('script', ['-qec', 'exec ./tailremote ' + flags, '/dev/null'],
    { cwd, env: {...process.env, ...env} })
  const exited = once(host, 'exit')
  const page = await browser.newPage({viewport:{width:320, height:640}, hasTouch: env.TOUCH === '1'})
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
    await page.addInitScript(direct => {
      if (!direct) window.RTCPeerConnection = undefined
      else window.RTCPeerConnection = class extends RTCPeerConnection {
        constructor(config) { super(config); window.peer = this }
        createDataChannel(...args) {
          const channel = window.directChannel = super.createDataChannel(...args)
          channel.addEventListener('message', event => {
            if (window.dropDirect) return event.stopImmediatePropagation()
            if (!window.loseSelection || typeof event.data === 'string') return
            const bytes = new Uint8Array(event.data)
            if (bytes[4] !== 1) return
            const record = JSON.parse(new TextDecoder().decode(bytes.subarray(5)))
            if (record.t !== 'result' || record.body?.displayID !== 'HEADLESS-2') return
            event.stopImmediatePropagation()
            window.loseSelection = false
            this.close()
          })
          return channel
        }
      }
    }, env.DIRECT === '1')
    await page.goto(terminal.link)
    assert.equal(page.url(), 'https://phenome.github.io/tailremote/')
    await page.waitForSelector('#code:visible')
    assert.equal(processes('tailremote-host').length, 0)
    assert.ok(!requests.includes('/tailremote/web/app.js'))
    // Observe the authenticated public wire, including fields withheld by the UI.
    await page.evaluate(() => {
      const open = window.openTailcat
      window.records = []
      window.relayBytes = 0
      window.relayInput = 0
      window.packets = []
      window.openTailcat = (address, code, record, close) => {
        window.transport = open(address, code, body => {
          if (typeof body === 'string') window.records.push(JSON.parse(body))
          else window.relayBytes += body.byteLength
          record(body)
        }, close)
        const send = transport.send
        transport.send = message => {
          const cmd = JSON.parse(message)
          if (cmd.t === 'input') {
            window.relayInput++
            packets.push([...atob(cmd.data)].map(c => c.charCodeAt(0)))
          }
          return send(message)
        }
        return window.transport
      }
    })
    await page.fill('#code', terminal.code)
    await page.click('#connect')
    await check(page, page.locator('dialog[open] .displayRow'), host)
    await exited
    assert.equal(processes('tailremote-host').length, 0)
    assert.ok(!requests.some(p => /\/(api|display)\//.test(p)))
    assert.deepEqual(errors, [])
  } catch (error) {
    console.error('State', await page.evaluate(() => [
      document.querySelector('.shell [role=status]')?.textContent,
      document.querySelector('#route')?.textContent,
      window.records?.map(x => x.t), document.querySelector('video')?.videoWidth,
    ]), errors)
    throw error
  } finally {
    host.kill()
    await page.close()
    fs.rmSync(lock, {force:true})
  }
}

const events = () => fs.readFileSync(process.env.LAB_EVIDENCE + '/fixture-events.log', 'utf8')
async function until(test, label) {
  for (let i = 0; i < 60; i++) {
    if (test()) return
    await delay(50)
  }
  throw Error(label)
}

async function hold(page) {
  fs.writeFileSync('/work/check-input', '')
  await until(() => !fs.existsSync('/work/check-input'), 'seat')
  const offset = events().length
  await page.mouse.move(160, 320)
  await page.mouse.down()
  await page.keyboard.down('F8')
  await page.keyboard.down('F8') // auto-repeat must preserve every held release
  const check = text => until(() => events().slice(offset).includes(text), text)
  await until(() => /BUTTON down 1 32[01] 24[01]/.test(events().slice(offset)), 'center click')
  await check('KEY down F8 ')
  return async () => {
    await check('BUTTON up 1')
    await check('KEY up F8 ')
    assert.equal(events().slice(offset).split('BUTTON down 1').length, 2)
    await page.keyboard.up('F8')
    await page.mouse.up()
  }
}

async function moving(page) {
  await page.waitForFunction(() => {
    const v = document.querySelector('video#screen')
    if (v?.videoWidth !== 640 || v.videoHeight !== 480) return false
    const canvas = document.createElement('canvas')
    canvas.width = 640
    const ctx = canvas.getContext('2d')
    ctx.drawImage(v, 0, -240)
    const pixels = ctx.getImageData(0, 0, 640, 1).data
    const marker = pixels.findIndex((value, i) => i % 4 === 0 && value > 200)
    if (marker < 0) return false
    window.firstMarker ??= marker
    return marker !== firstMarker
  })
  await page.evaluate(() => delete window.firstMarker)
}

async function main() {
  assert.equal(process.env.LAB_GUARD, '1')
  assert.ok(lock)
  const browser = await chromium.launch({
    executablePath: '/usr/bin/chromium',
    args: ['--ignore-certificate-errors-spki-list=' + process.env.PIN]
  })
  try {
    await trial(browser, '--control', async (page, rows) => {
      await rows.first().locator('button').click()
      await page.locator('#toolbar').getByText('Direct', {exact:true}).waitFor({timeout:15000})
      await moving(page)
      // Suppress all subsequent SCTP delivery without signaling a route change.
      await page.evaluate(() => { window.dropDirect = true })
      fs.writeFileSync(lock, 'locked')
      await page.waitForFunction(() => records.some(r => r.t === 'error' && r.code === 'session_locked'), null, {timeout:3000})
      await page.getByText('Host session locked. Sharing stopped.', {exact:true}).waitFor({timeout:3000})
      assert.equal(await page.locator('video#screen').count(), 0)
      assert.equal(await page.evaluate(() => directChannel.readyState === 'open'), false)
      console.log('PASS authenticated standby revocation during direct blackout')
    }, {DIRECT:'1'})
    await trial(browser, '--control', async (page, rows) => {
      await rows.first().locator('button').click()
      await moving(page)
      const released = await hold(page)
      await page.mouse.up()
      await page.keyboard.up('F8')
      await released()
      const offset = events().length
      for (const reset of ['normal', 'blur', 'hide']) {
        const keys = await page.evaluate(reset => {
          packets.length = 0
          const stage = document.querySelector('#stage')
          const fire = (code, type, repeat = false) =>
            stage.dispatchEvent(new KeyboardEvent(type, {code, repeat, bubbles:true, cancelable:true}))
          fire('ShiftLeft', 'keydown')
          fire('F7', 'keydown')
          fire('F7', 'keydown', true)
          if (reset === 'blur') window.dispatchEvent(new Event('blur'))
          if (reset === 'hide') {
            Object.defineProperty(document, 'hidden', {value:true, configurable:true})
            document.dispatchEvent(new Event('visibilitychange'))
            delete document.hidden
          }
          fire('F7', 'keyup')
          fire('ShiftLeft', 'keyup')
          fire('F7', 'keydown', true)
          return packets.filter(p => [5,6].includes(p[0])).map(p => p[0] + String.fromCharCode(...p.slice(4))).sort()
        }, reset)
        assert.deepEqual(keys, ['5F7','5ShiftLeft','6F7','6ShiftLeft'])
      }
      console.log('PASS repeat with modifier, blur, hide and reset')
      const packets = await page.evaluate(async () => {
        window.packets.length = 0
        const stage = document.querySelector('#stage')
        function caps(event) {
          event.getModifierState = key => key === 'CapsLock'
          stage.dispatchEvent(event)
        }
        const opts = {bubbles:true, cancelable:true, clientX:160, clientY:320}
        for (const type of ['mousemove','mousedown','mouseup']) caps(new MouseEvent(type, opts))
        caps(new WheelEvent('wheel', {...opts, deltaY:10}))
        for (const code of ['BrowserBack', 'F10']) {
          for (const type of ['keydown','keyup']) caps(new KeyboardEvent(type, {...opts,code}))
        }
        await new Promise(resolve => requestAnimationFrame(resolve))
        return window.packets
      })
      assert.deepEqual([...new Set(packets.map(p => p[0]))].sort(), [1,2,3,4,5,6])
      assert.ok(packets.every(p => p[1] === 0))
      assert.deepEqual(packets.filter(p => p[0] >= 5).map(p => String.fromCharCode(...p.slice(4))), ['F10','F10'])
      await page.mouse.wheel(0, 50)
      await page.keyboard.press('Shift+F9')
      await until(() => events().slice(offset).includes('SCROLL '), 'wheel')
      await until(() => events().slice(offset).includes('KEY down F9 '), 'chord')
      await page.getByRole('button', {name:'Disconnect', exact:true}).click()
      await page.getByText('Disconnected.', {exact:true}).waitFor()
      console.log('PASS control, moving video and disconnect')
      assert.ok(await page.evaluate(() => !window.peer && relayBytes > 1024 && relayInput >= 4))
    })
    await trial(browser, '--control', async (page, rows) => {
      await rows.first().locator('button').click()
      await moving(page)
      await page.locator('#toolbar').getByText('Direct', {exact:true}).waitFor({timeout:15000})
      const directBytes = () => page.evaluate(async () => {
        const stats = [...(await peer.getStats()).values()]
        return stats.find(s => s.type === 'candidate-pair' && s.nominated && s.state === 'succeeded')?.bytesReceived
      })
      await page.waitForFunction(() => document.querySelector('video')?.srcObject)
      const before = await directBytes()
      const relayed = await page.evaluate(() => relayBytes)
      await moving(page)
      const released = await hold(page)
      assert.ok(await directBytes() > before)
      assert.equal(await page.evaluate(() => relayBytes), relayed)
      await page.evaluate(() => peer.close())
      await page.locator('#toolbar').getByText('Relay', {exact:true}).waitFor()
      await released()
      await moving(page)
      assert.ok(await page.evaluate(() => relayBytes) > relayed)
      const offset = events().length
      await page.evaluate(() => {
        document.querySelector('#stage').dispatchEvent(new KeyboardEvent('keydown', {code:'F7',repeat:true}))
        // Replay a well-formed key press from the previous route.
        const epoch = records.findLast(m => m.t === 'sync').epoch
        transport.send(JSON.stringify({t:'input', epoch:epoch-1, data:btoa(String.fromCharCode(5,0,0,2,70,55))}))
      })
      const releaseAgain = await hold(page)
      assert.ok(!events().slice(offset).includes('KEY down F7'))
      await page.mouse.up()
      await page.keyboard.up('F8')
      await releaseAgain()
      await page.getByRole('button', {name:'Disconnect', exact:true}).click()
      await page.getByText('Disconnected.', {exact:true}).waitFor()
      console.log('PASS direct ICE payload, release, stale input rejection and relay fallback')
    }, {DIRECT:'1'})
    await trial(browser, '', async (page, rows) => {
      await rows.first().locator('button').click({timeout:4000})
      await moving(page)
      const offset = events().length
      await page.evaluate(() => transport.send(JSON.stringify({t:'input', epoch:1, data:btoa(String.fromCharCode(5,0,0,2,70,56))})))
      await page.getByText('Control denied by host.', {exact:true}).waitFor()
      assert.equal(events().length, offset)
      console.log('PASS authenticated view-only input denial')
    })
    await trial(browser, '', async (page, rows) => {
      await rows.first().waitFor()
      assert.equal(await rows.count(), 1)
      // Sway's pre-existing headless output is never ours to manage.
      assert.equal(await rows.locator('.rowIconBtn').count(), 0)
      await page.locator('.addVirtualRow').click()
      await page.getByText('Could not read displays', {exact:true}).waitFor()
      assert.ok(await page.evaluate(() => records.some(r => r.body?.code === 'output_read_failed')))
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
        await page.waitForFunction(() => records.some(r => r.body?.code === 'displays_failed'))
        await page.getByText('Could not read displays', {exact:true}).waitFor()
        await rows.first().waitFor({state:'detached'})
      } finally { fs.renameSync(socket + '.held', socket) }
      execFileSync('swaymsg', ['create_output'])
      await rows.nth(1).waitFor()
      assert.ok(await page.evaluate(() => records.some(r => r.t === 'ping')))
      fs.writeFileSync(lock, 'locked')
      await page.getByText('Host session locked. Sharing stopped.').waitFor({timeout: 3000})
      assert.equal(await rows.count(), 0)
    })
    await trial(browser, '', async (page, rows) => {
      await rows.nth(1).locator('button').click()
      await page.waitForFunction(() => document.querySelector('video')?.videoWidth > 640)
      await page.click('#qualityButton')
      await page.getByRole('button', {name:'Data Saver'}).click()
      await page.locator('#panel').getByText(/H.264 .*fps/).waitFor()
      assert.ok(await page.evaluate(() => records.some(r => r.body?.fps === 30 && r.body.bps === 3000000)))
      await page.click('#qualityButton')
      execFileSync('swaymsg', ['output', 'HEADLESS-2', 'disable'])
      await page.getByText('Could not switch display', {exact:true}).waitFor()
      assert.equal(await page.locator('video').evaluate(v => v.srcObject), null)
      await rows.first().locator('button').click()
      await moving(page)
      execFileSync('swaymsg', ['output', 'HEADLESS-2', 'enable'])
      await page.getByRole('button', {name:'Disconnect', exact:true}).click()
      console.log('PASS stream controls, output loss and explicit reselection')
    })
    await trial(browser, '--control', async (page, rows) => {
      await rows.first().locator('button').click()
      await page.locator('#toolbar').getByText('Direct', {exact:true}).waitFor({timeout:15000})
      await moving(page)
      const released = await hold(page)
      await page.evaluate(() => document.querySelector('#displayButton').click())
      await rows.nth(1).waitFor()
      await page.evaluate(() => { window.loseSelection = true })
      await rows.nth(1).locator('button').evaluate(button => button.click())
      await released()
      await page.locator('#toolbar').getByText('Relay', {exact:true}).waitFor()
      await page.waitForFunction(() => document.querySelector('video')?.videoWidth > 640)
      assert.ok(await page.evaluate(() => !loseSelection &&
        records.some(r => r.t === 'sync' && r.displayID === 'HEADLESS-2' && r.last.body.displayID === r.displayID)))
      await page.click('#displayButton')
      await rows.first().locator('button').click()
      await moving(page)
      await page.getByRole('button', {name:'Disconnect', exact:true}).click()
      console.log('PASS lost direct selection result reconciled on relay and switched back')
    }, {DIRECT:'1'})
    await trial(browser, '', async (page, rows) => {
      await rows.first().locator('button').click()
      await page.locator('#toolbar').getByText('Direct', {exact:true}).waitFor({timeout:15000})
      await moving(page)
      const offset = events().length
      await page.evaluate(() => directChannel.send(JSON.stringify({t:'input', epoch:2, data:btoa(String.fromCharCode(5,0,0,2,70,56))})))
      await page.getByText('Control denied by host.', {exact:true}).waitFor()
      assert.equal(events().length, offset)
      console.log('PASS direct view-only denial')
    }, {DIRECT:'1'})
    await trial(browser, '--control', async (page, rows, host) => {
      await rows.first().locator('button').click()
      await moving(page)
      const released = await hold(page)
      const launcher = Number(processes('tailremote')[0])
      assert.ok(launcher > 1)
      // Stop draining the pipe while the real encoder is running.
      process.kill(launcher, 'SIGSTOP')
      try {
        await delay(400)
        fs.writeFileSync(lock, 'locked')
        await until(() => !processes('tailremote-host').length, 'stalled desktop lock')
        await released()
      } finally { process.kill(launcher, 'SIGCONT'); host.kill('SIGCONT') }
      // A truncated record cannot carry a final error. Allow the WASM reader's 20 s deadline.
      await page.waitForSelector('#viewer', {state:'detached', timeout:25000})
      await until(() => !processes('tailremote').length, 'launcher exit')
      // util-linux script can miss SIGCHLD while suspended with its child.
      if (host.exitCode === null) host.kill('SIGKILL')
      console.log('PASS lock while video pipe stalled and devices held')
    })
    await trial(browser, '--control', async (page, rows) => {
      await rows.first().locator('button').click()
      await moving(page)
      await page.locator('#mouseButton').click()
      const offset = events().length
      await page.touchscreen.tap(160, 320)
      await until(() => events().slice(offset).includes('BUTTON down 1'), 'touch')
      const cdp = await page.context().newCDPSession(page)
      const fingers = distance => [{x:160-distance,y:320,id:0}, {x:160+distance,y:320,id:1}]
      await cdp.send('Input.dispatchTouchEvent', {type:'touchStart',touchPoints:fingers(30)})
      await cdp.send('Input.dispatchTouchEvent', {type:'touchMove',touchPoints:fingers(50)})
      await cdp.send('Input.dispatchTouchEvent', {type:'touchMove',touchPoints:fingers(95)})
      await cdp.send('Input.dispatchTouchEvent', {type:'touchEnd',touchPoints:[]})
      await page.waitForFunction(() => document.querySelector('video').getBoundingClientRect().width > 330)
      await page.getByRole('button', {name:'Disconnect', exact:true}).click()
      console.log('PASS direct touch and local pinch zoom')
    }, {TOUCH:'1'})
    await trial(browser, '--control', async (page, rows) => {
      await rows.first().locator('button').click()
      await moving(page)
      const offset = events().length
      await page.evaluate(() => {
        const data = new Uint8Array(15)
        data[0] = 4
        new DataView(data.buffer).setFloat32(7, Infinity, true)
        transport.send(JSON.stringify({t:'input',epoch:1,data:btoa(String.fromCharCode(...data))}))
      })
      await page.getByText('Invalid desktop command. Sharing stopped.').waitFor()
      assert.ok(!events().slice(offset).includes('SCROLL '))
      console.log('PASS rejected nonfinite wheel input')
    })
    await trial(browser, '--display HEADLESS-1', async (page, rows) => {
      await rows.first().waitFor()
      // Replace the chooser request at the public Tailcat boundary.
      await page.evaluate(() => {
        const send = transport.send
        transport.send = message => {
          const cmd = JSON.parse(message)
          if (cmd.op === 'select') cmd.body.displayID = 'HEADLESS-2'
          return send(JSON.stringify(cmd))
        }
      })
      await rows.first().locator('button').click()
      await page.getByText('Could not switch display', {exact:true}).waitFor()
      assert.equal(await page.locator('video').evaluate(v => v.srcObject), null)
      await page.getByRole('button', {name:'Disconnect', exact:true}).click()
      console.log('PASS pinned host denied other output')
    })
    await trial(browser, '--display HEADLESS-2 --control', async (page, rows) => {
      await rows.first().waitFor()
      assert.equal(await rows.count(), 1)
      const [paired, bridge, result] = await page.evaluate(() => records.filter(r => r.t !== 'ping'))
      assert.deepEqual(Object.keys(paired).sort(), ['ends','t'])
      assert.deepEqual(bridge, {t:'bridge',v:2,control:true,pinned:true})
      assert.deepEqual(Object.keys(result.body).sort(), ['aux','displayModes','displays','platform','virtualDisplays'])
      assert.deepEqual(result.body.aux, {v:1,audio:false,clipboard:false,files:false})
      assert.deepEqual(result.body.displays.map(d => d.id), ['HEADLESS-2'])
      assert.equal(result.body.virtualDisplays, false)
      assert.equal(await page.locator('dialog a, .addVirtualRow, .rowIconBtn').count(), 0)
      for (const op of ['create', 'mode', 'remove']) {
        await page.evaluate(op => {
          const send = transport.send
          transport.send = message => {
            const cmd = JSON.parse(message)
            if (cmd.op !== 'select') return send(message)
            transport.send = send
            cmd.op = op
            cmd.body = op === 'remove' ? {} : {width:800,height:600,hiDPI:false}
            if (op !== 'create') cmd.body.displayID = 'HEADLESS-2'
            return send(JSON.stringify(cmd))
          }
        }, op)
        await rows.first().locator('button').click()
        await page.waitForFunction(count => records.filter(r => r.body?.code === 'output_denied').length === count,
          ['create', 'mode', 'remove'].indexOf(op) + 1)
        await page.getByText('Could not switch display. Virtual display access denied', {exact:true}).waitFor()
      }
      await page.evaluate(() => transport.send('{"t":"rpc","id":99,"op":"status","op":"create"}'))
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
