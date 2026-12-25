const {test} = require('node:test')
const assert = require('node:assert/strict')
test('legacy status disables extensions, malformed grants fail closed', async () => {
  const {privateAux} = await import('../../web/private-aux.js')
  for (const caps of [undefined, {v:2}, {v:1,audio:true}]) {
    const errors = []
    const aux = privateAux({}, () => assert.fail(), reason => errors.push(reason), {audio: () => ({})})
    aux.configure(caps)
    assert.equal(aux.enabled(), false)
    assert.equal(errors.length, caps?.v === 1 ? 1 : 0)
  }
})

test('one module per admission, fresh presentation after route and selection loss', async () => {
  const {privateAux} = await import('../../web/private-aux.js')
  let api, count = 0, closed = 0, received = 0
  const sent = []
  const hooks = {onBeforePaste() {}}
  const aux = privateAux({}, raw => { sent.push(JSON.parse(raw)); return true }, assert.fail, {
    clip(options) {
      count++
      api = options
      return {
        inputHooks: hooks,
        presented(epoch) { assert.equal(api.epoch(), epoch) },
        receive() { received++ },
        reset() { assert.equal(api.epoch(), 0) },
        close() { closed++ },
      }
    }
  })
  const caps = {v:1,audio:false,clipboard:true,files:false}
  aux.configure(caps)
  aux.configure(caps)
  assert.equal(count, 1)
  assert.equal(aux.inputHooks(), hooks)
  assert.equal(api.send('clip', 7, 1, 'get'), false)
  aux.presented(7)
  assert.equal(api.send('clip', 7, api.nextID('clip'), 'get'), true)
  assert.deepEqual(sent, [{t:'aux',epoch:7,lane:'clip',id:1,op:'get',body:{}}])
  const reply = {...sent[0],op:'ready',body:{size:0}}
  aux.receive(reply)
  aux.reset('route')
  aux.presented(8)
  aux.receive(reply)
  assert.equal(received, 1)
  assert.equal(api.send('clip', 7, 1, 'end'), false)
  assert.equal(api.nextID('clip'), 2)
  aux.reset('selection')
  aux.close()
  assert.equal(closed, 1)
})

test('private viewer initializes input once after inventory recovers, including legacy status', async () => {
  const {chromium} = require('playwright-core')
  const fs = require('node:fs')
  const browser = await chromium.launch({executablePath:'/usr/bin/chromium'})
  try {
    const template = fs.readFileSync('../web/index.html','utf8').match(/<body[^>]*>([\s\S]*)<\/body>/)[1]
    for (const legacy of [true, false]) {
      const page = await browser.newPage({hasTouch:legacy})
      await page.route('**/*', route => {
        const path = new URL(route.request().url()).pathname
        if (path === '/') return route.fulfill({contentType:'text/html',body:'<template id="tailcatViewer">'+template+'</template>'})
        if (/^\/web\/[\w.-]+\.(js|css)$/.test(path)) return route.fulfill({path:'..'+path})
        return route.abort()
      })
      await page.goto('https://viewer.invalid/')
      await page.clock.install()
      await page.evaluate(async legacy => {
        const {openPrivateViewer} = await import('./web/app.js')
        window.requests = []
        window.errors = []
        window.viewer = openPrivateViewer(raw => requests.push(JSON.parse(raw)), e => errors.push(e),
          () => {}, {control:true,pinned:true}, () => {}, () => false)
        window.keys = 0
        const stage = document.querySelector('#stage')
        const add = stage.addEventListener.bind(stage)
        stage.addEventListener = (type,...args) => {
          if (type === 'keydown') keys++
          add(type,...args)
        }
        window.reply = () => viewer.receive({t:'result',id:requests.at(-1).id,status:200,
          body:{displays:[],aux:legacy ? undefined : {v:1,audio:false,clipboard:false,files:false}}})
      }, legacy)
      await page.evaluate(() => viewer.receive({t:'result',id:1,status:503,body:{error:'Could not read displays'}}))
      assert.equal(await page.evaluate(() => keys), 0)
      await page.clock.fastForward(3100)
      await page.evaluate(() => reply())
      assert.equal(await page.evaluate(() => keys), 1)
      assert.deepEqual(await page.locator("#sound").evaluate(el => [el.hidden, el.disabled, el.title]),
        [false, true, legacy ? "Sound unavailable" : "Sound not permitted"])
      await page.evaluate(() => document.querySelector('[title="Get host text"]').click())
      assert.equal(await page.locator('#transferToastText').textContent(),
        legacy ? 'Clipboard unavailable' : 'Clipboard not permitted')
      await page.clock.fastForward(3100)
      await page.evaluate(() => {
        viewer.route('Direct')
        viewer.receive({t:'sync',nonce:1,epoch:0,displayID:''})
        reply()
      })
      assert.deepEqual(await page.evaluate(() => [keys,errors,requests.map(r=>r.t)]), [1,[],['rpc','rpc','rpc','sync','rpc']])
      await page.evaluate(() => viewer.close())
      await page.close()
    }
  } finally { await browser.close() }
})

test('bulk pressure reserves direct capacity without falling back or replaying', async () => {
  const vm = require('node:vm')
  const fs = require('node:fs')
  const routes = [], sent = []
  const dc = {readyState:'open',bufferedAmount:49000,send:raw=>sent.push(raw)}
  class Peer {
    createDataChannel() { return dc }
    async createOffer() { return {} }
    async setLocalDescription() {
      this.localDescription = {sdp:''}
      this.iceGatheringState = 'complete'
      this.onicegatheringstatechange()
    }
    close() {}
  }
  let receive
  const context = vm.createContext({
    window:{RTCPeerConnection:Peer}, RTCPeerConnection:Peer, TextEncoder,
    openTailcat(address,code,onRecord) {
      receive = onRecord
      return {send:()=>true,close() {}}
    },
    setTimeout:()=>0,clearTimeout() {},
  })
  vm.runInContext(fs.readFileSync('../viewer/direct.js','utf8'),context)
  const channel = context.openRemote('', '', () => {}, () => {}, label => routes.push(label))
  receive('{"t":"paired"}')
  await channel.upgrade()
  dc.onmessage({data:'{"t":"direct"}'})
  const raw = JSON.stringify({t:'aux',body:{data:'X'.repeat(2048)}})
  assert.equal(channel.trySendBulk(raw),false)
  assert.equal(channel.send('{"t":"pong"}'),true)
  dc.bufferedAmount = 0
  assert.equal(channel.trySendBulk(raw),true)
  assert.deepEqual(sent,['{"t":"pong"}',raw])
  assert.deepEqual(routes,['Relay','Direct'])
  channel.close()
})
