const test = require('node:test')
const assert = require('node:assert/strict')
const fs = require('node:fs')
const {chromium} = require('playwright-core')

async function viewer(t, options = {}) {
  const browser = await chromium.launch({executablePath:'/usr/bin/chromium'})
  t.after(() => browser.close())
  const page = await browser.newPage({permissions:['clipboard-read','clipboard-write']})
  const requests = []
  page.setDefaultTimeout(3000)
  const template = fs.readFileSync('../web/index.html','utf8').match(/<body[^>]*>([\s\S]*)<\/body>/)[1]
  await page.route('**/*', route => {
    const path = new URL(route.request().url()).pathname
    if (path === '/') return route.fulfill({contentType:'text/html',body:'<template>'+template+'</template>'})
    if (/^\/web\/[\w.-]+\.js$/.test(path)) return route.fulfill({path:'..'+path})
    requests.push(path)
    return route.abort()
  })
  await page.goto('https://viewer.invalid/')
  await page.evaluate(async options => {
    const {privateClip} = await import('./web/private-clip.js')
    const root = document.querySelector('template').content.querySelector('#viewer').cloneNode(true)
    root.querySelectorAll('img,script').forEach(e => e.remove())
    document.body.append(root)
    window.epoch = 7
    window.sent = []
    let seq = 0
    window.clip = privateClip({root, toolbar:root.querySelector('#toolbar'), stage:root.querySelector('#stage'),
      epoch:()=>epoch, nextID:()=>++seq, supported:true, granted:true, clipboard:true, control:false,
      send(lane,epoch,id,op,body) { sent.push({lane,epoch,id,op,body}); return true },
      input() { throw Error('unexpected input') }, ...options})
    if (options.granted !== false) clip.presented(epoch)
    window.reply = (op,body,id=seq) => clip.receive({epoch,lane:'clip',id,op,body})
  }, options)
  t.after(() => assert.deepEqual(requests, []))
  return page
}

test('Copy retrieves a snapshot and needs a fresh local gesture. Paste sends independent Unicode without control', async t => {
  const page = await viewer(t)
  await page.evaluate(() => navigator.clipboard.writeText('sentinel'))
  await page.getByRole('button',{name:'Copy',exact:true}).click()
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)), ['get'])
  const bytes = Buffer.from('地球\n☀')
  await page.evaluate(async ({size,data}) => {
    await reply('ready',{size})
    await reply('chunk',{offset:0,data})
    await reply('end',{})
    await reply('done',{ok:true,value:{}})
  }, {size:bytes.length,data:bytes.toString('base64')})
  assert.equal(await page.evaluate(() => navigator.clipboard.readText()), 'sentinel')
  await page.getByRole('button',{name:'Copy locally'}).click()
  await page.waitForFunction(() => document.querySelector('#transferToastText').textContent === 'Copied')
  assert.equal(await page.evaluate(() => navigator.clipboard.readText()), bytes.toString())
  await page.evaluate(() => navigator.clipboard.writeText('São\nβ'))
  await page.getByRole('button',{name:'Paste',exact:true}).click()
  await page.waitForFunction(() => sent.at(-1).op === 'put')
  const size = Buffer.byteLength('São\nβ')
  await page.evaluate(size => reply('ready',{size}),size)
  assert.equal(await page.evaluate(() => sent.at(-1).body.data),Buffer.from('São\nβ').toString('base64'))
  await page.evaluate(async size => {
    await reply('ack',{next:size})
    await reply('done',{ok:true,value:{}})
    clip.close()
  },size)
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)), ['get','ack','finish','put','chunk','end'])
})

test('denied sessions never request browser access or intercept remote shortcuts, even without a presentation callback', async t => {
  const page = await viewer(t, {granted:false,clipboard:false,control:true})
  await page.getByRole('button',{name:'Paste',exact:true}).click()
  assert.equal(await page.locator('#transferToastText').textContent(), 'Clipboard not permitted')
  assert.deepEqual(await page.evaluate(() => [sent, Object.keys(clip.inputHooks)]), [[],[]])
})

test('real keyboard paste waits for host commit before subsequent keystrokes', async t => {
  const page = await viewer(t,{control:true})
  await page.evaluate(async () => {
    const {installInput} = await import('./web/input.js')
    window.events = []
    const stage = document.querySelector('#stage')
    installInput({stage,zoom:{},touchViewer:false,softKeyboard:document.querySelector('#softKeyboard'),
      touchCursor:document.querySelector('#touchCursor'), mode:()=> 'mouse', getHost:()=>({platform:'linux'}),
      send:e=>{if (e.action==='down') events.push(e.code)}, ...clip.inputHooks})
    await navigator.clipboard.writeText('text')
    stage.focus()
  })
  await page.keyboard.press('Control+v')
  await page.keyboard.press('z')
  await page.waitForFunction(() => sent.at(-1)?.op === 'put')
  await page.evaluate(async () => {
    await reply('ready',{size:4})
    await reply('ack',{next:4})
  })
  assert.deepEqual(await page.evaluate(() => events),['ControlLeft'])
  await page.evaluate(() => reply('done',{ok:true,value:{}}))
  await page.waitForFunction(() => events.includes('KeyZ'))
  assert.deepEqual(await page.evaluate(() => events),['ControlLeft','KeyV','KeyZ'])
})

test('permission failures expose manual surfaces, never send a file as text, and reset clears pending work', async t => {
  const page = await viewer(t)
  await page.evaluate(() => {
    Object.defineProperty(navigator, 'clipboard', {value:{
      async read() { throw new DOMException('Denied', 'NotAllowedError') },
      async writeText() { throw new DOMException('Denied', 'NotAllowedError') },
    }})
  })
  await page.getByRole('button',{name:'Paste',exact:true}).click()
  await page.getByPlaceholder('Paste here manually').fill('hello')
  await page.getByRole('button',{name:'Send clipboard',exact:true}).click()
  assert.deepEqual(await page.evaluate(() => sent.at(-1).body), {size:5,htmlBytes:0})
  await page.evaluate(() => {
    epoch = 0
    clip.reset('route')
    clip.presented(epoch = 8)
    clip.receive({epoch:7,lane:'clip',id:1,op:'ready',body:{size:5}})
  })
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['put'])
  await page.getByRole('button',{name:'Copy',exact:true}).click()
  await page.evaluate(async () => {
    await reply('ready',{size:2})
    await reply('chunk',{offset:0,data:'aGk='})
    await reply('end',{})
    await reply('done',{ok:true,value:{}})
  })
  await page.getByRole('button',{name:'Copy locally'}).click()
  await page.waitForFunction(() => document.querySelector('#transferToastText').textContent.includes('Could not write clipboard'))
  assert.equal(await page.getByLabel('Select and copy manually').inputValue(), 'hi')
  await page.evaluate(() => { epoch = 0; clip.reset('selection') })
  assert.equal(await page.locator('.toastClipField').count(), 0)
})

test('image clipboard requires file sharing even when a plain alternative exists', async t => {
  const page = await viewer(t,{control:true})
  const result = await page.evaluate(() => clip.inputHooks.onBeforePaste(
    Promise.resolve({kind:'files', files:[new File(['x'],'x.png')],text:'ignore'}),
    {signal:new AbortController().signal}))
  assert.equal(result,false)
  assert.deepEqual(await page.evaluate(() => sent),[])
  assert.equal(await page.locator('#transferToastText').textContent(), 'Images and files require file transfer')
})

test('a route change during a pending browser read prevents stale upload', async t => {
  const page = await viewer(t)
  await page.evaluate(() => Object.defineProperty(navigator, 'clipboard', {value:{
    readText: () => new Promise(resolve => {window.release = resolve})
  }}) && undefined)
  await page.getByRole('button',{name:'Paste',exact:true}).click()
  await page.evaluate(() => {epoch = 0; clip.reset('route'); clip.presented(epoch = 8); release('stale')})
  assert.deepEqual(await page.evaluate(() => sent),[])
  assert.equal(await page.locator('#transferToastText').textContent(), 'Clipboard changed')
})

test('route loss after end reconciles only status and never injects a delayed paste', async t => {
  const page = await viewer(t,{control:true})
  await page.evaluate(async () => {
    window.pending = clip.inputHooks.onBeforePaste(Promise.resolve({kind:'text',text:'a'}),
      {signal:new AbortController().signal})
    await Promise.resolve()
    await reply('ready',{size:1})
    await reply('ack',{next:1})
    epoch = 0
    clip.reset('route')
    clip.presented(epoch = 9)
  })
  assert.deepEqual(await page.evaluate(() => sent.map(m => m.op)), ['put','chunk','end','check'])
  assert.equal(await page.evaluate(() => pending), false)
  await page.evaluate(() => reply('done',{ok:true,value:{}}))
  assert.equal(await page.locator('#transferToastText').textContent(), 'Copied to host clipboard')
})

test('browser password-manager hint prevents requesting even the plain fallback', async t => {
  const page = await viewer(t)
  await page.evaluate(() => {
    window.reads = 0
    Object.defineProperty(navigator, 'clipboard', {value:{
      async read() { return [{types:['x-kde-passwordManagerHint','text/plain'],
        async getType() { reads++; return new Blob(['private']) }}] },
    }})
  })
  await page.getByRole('button',{name:'Paste',exact:true}).click()
  assert.deepEqual(await page.evaluate(() => [reads,sent]),[0,[]])
  assert.equal(await page.locator('#transferToastText').textContent(), 'Protected clipboard content cannot be shared')
})

test('media HTML is followed by its plain fallback, plain formatting sends text only', async t => {
  const page = await viewer(t,{control:true})
  await page.evaluate(() => {
    window.pause = payload => {
      window.promise = clip.inputHooks.onBeforePaste(Promise.resolve(payload), {signal:new AbortController().signal})
    }
    pause({kind:'html',html:'<svg/>',text:'é'})
  })
  assert.deepEqual(await page.evaluate(() => sent.at(-1).body), {size:8,htmlBytes:6})
  await page.evaluate(() => reply('ready',{size:8}))
  assert.equal(await page.evaluate(() => sent.at(-1).body.data), Buffer.from('<svg/>é').toString('base64'))
  await page.evaluate(() => reply('done',{ok:false,code:'write_failed',error:'Could not write clipboard'}))
  assert.equal(await page.evaluate(() => promise),false)
  assert.equal(await page.locator('#transferToastText').textContent(), 'Could not write clipboard')
  await page.evaluate(async () => {
    await navigator.clipboard.write([new ClipboardItem({
      'text/plain':new Blob(['text'],{type:'text/plain'}),
      'text/html':new Blob(['<b>text</b>'],{type:'text/html'}),
    })])
  })
  await page.getByRole('button',{name:'Paste',exact:true}).click()
  await page.waitForFunction(() => sent.at(-1).id === 2)
  assert.deepEqual(await page.evaluate(() => sent.at(-1).body), {size:4,htmlBytes:0})
})

async function submittedPaste(page, keyboard = false) {
  await page.clock.install()
  await page.evaluate(async keyboard => {
    await navigator.clipboard.writeText('x')
    if (!keyboard) return
    const {installInput} = await import('./web/input.js')
    window.keys = []
    const stage = document.querySelector('#stage')
    installInput({stage,zoom:{},touchViewer:false,softKeyboard:document.querySelector('#softKeyboard'),
      touchCursor:document.querySelector('#touchCursor'), mode:()=> 'mouse', getHost:()=>({platform:'linux'}),
      send:e=>{ if (e.action==='down') keys.push(e.code) }, ...clip.inputHooks})
    stage.focus()
  }, keyboard)
  if (keyboard) await page.keyboard.press('Control+v')
  else await page.getByRole('button',{name:'Paste',exact:true}).click()
  await page.waitForFunction(() => sent.at(-1)?.op === 'put')
  await page.evaluate(async () => {
    await reply('ready',{size:1})
    await reply('ack',{next:1})
  })
}

for (const keyboard of [false,true]) test((keyboard ? 'keyboard' : 'toolbar') +
  ' timeout after end requests only the receipt and never injects a late paste', async t => {
  const page = await viewer(t,{control:true})
  await submittedPaste(page,keyboard)
  await page.clock.fastForward(10001)
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['put','chunk','end','check'])
  await page.evaluate(() => reply('working',{}))
  await page.clock.fastForward(251)
  await page.evaluate(() => reply('done',{ok:true,value:{}}))
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['put','chunk','end','check','check'])
  assert.equal(await page.locator('#transferToastText').textContent(),'Copied to host clipboard')
  if (keyboard) {
    await page.keyboard.press('z')
    assert.deepEqual(await page.evaluate(() => keys),['ControlLeft','KeyZ'])
  }
})

test('a lost status response after submission leaves the outcome unknown across route changes', async t => {
  const page = await viewer(t)
  await submittedPaste(page)
  await page.clock.fastForward(10001)
  await page.evaluate(() => { epoch=0; clip.reset('route'); clip.presented(epoch=9) })
  await page.clock.fastForward(10001)
  assert.match(await page.locator('#transferToastText').textContent(),/Clipboard status unknown/)
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['put','chunk','end','check','check'])
})

test('clipboard reads that time out before completion still expire', async t => {
  const page = await viewer(t)
  await page.clock.install()
  await page.getByRole('button',{name:'Copy',exact:true}).click()
  await page.clock.fastForward(10001)
  assert.equal(await page.locator('#transferToastText').textContent(),'Clipboard request expired')
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['get','cancel'])
})

test('aborting after end releases input, reconciles supersession and ignores stale success', async t => {
  const page = await viewer(t,{control:true})
  await page.evaluate(async () => {
    const controller = new AbortController()
    window.pending = clip.inputHooks.onBeforePaste(Promise.resolve({kind:'text',text:'x'}),
      {signal:controller.signal})
    await Promise.resolve()
    await reply('ready',{size:1})
    await reply('ack',{next:1})
    controller.abort()
  })
  assert.equal(await page.evaluate(() => pending),false)
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['put','chunk','end','check'])
  await page.evaluate(() => reply('done',{ok:false,code:'changed',error:'Clipboard changed'}))
  assert.equal(await page.locator('#transferToastText').textContent(),'Clipboard changed')
  await page.getByRole('button',{name:'Copy',exact:true}).click()
  await page.evaluate(() => reply('done',{ok:true,value:{}},1))
  assert.equal(await page.locator('#transferToastText').textContent(),'Reading clipboard…')
})

test('malformed completion after end checks status and a malformed receipt stays unknown', async t => {
  const page = await viewer(t)
  await submittedPaste(page)
  await page.evaluate(() => reply('done',{ok:true,value:[]}))
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['put','chunk','end','check'])
  await page.evaluate(() => reply('done',{ok:false,code:'expired',error:'Clipboard request expired',extra:true}))
  assert.match(await page.locator('#transferToastText').textContent(),/Clipboard status unknown/)
})

test('a display change after submission reconciles only on a fresh presentation', async t => {
  const page = await viewer(t)
  await submittedPaste(page)
  await page.evaluate(() => { epoch=0; clip.reset('selection') })
  assert.match(await page.locator('#transferToastText').textContent(),/Clipboard status unknown/)
  await page.evaluate(() => clip.presented(epoch=8))
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['put','chunk','end','check'])
  await page.evaluate(() => reply('done',{ok:false,code:'changed',error:'Clipboard changed'}))
  assert.equal(await page.locator('#transferToastText').textContent(),'Clipboard changed')
})

test('a delayed keyboard snapshot cannot replace a newer remote clipboard action', async t => {
  const page = await viewer(t,{control:true})
  const proceed = await page.evaluate(async () => {
    let release
    const ready = new Promise(resolve => { release = resolve })
    const pending = clip.inputHooks.onBeforePaste(ready,{signal:new AbortController().signal})
    clip.inputHooks.onRemoteClipboardAction()
    release({kind:'text',text:'stale'})
    return pending
  })
  assert.equal(proceed,false)
  assert.deepEqual(await page.evaluate(() => sent),[])
  assert.equal(await page.locator('#transferToastText').textContent(),'Host clipboard')
})

for (const manual of [true, false]) test((manual ? 'manual' : 'keyboard') + ' paste distinguishes missing, empty and protected data', async t => {
  const page = await viewer(t, {control:true})
  await page.evaluate(async () => {
    const {installInput} = await import('./web/input.js')
    const stage = document.querySelector('#stage')
    installInput({stage,zoom:{},touchViewer:false,softKeyboard:document.querySelector('#softKeyboard'),
      touchCursor:document.querySelector('#touchCursor'), mode:()=> 'mouse', getHost:()=>({platform:'linux'}),
      send:()=>true, ...clip.inputHooks})
    await navigator.clipboard.writeText('sentinel')
    Object.defineProperty(navigator,'clipboard',{value:{}})
    Object.defineProperty(ClipboardEvent.prototype,'clipboardData',{get:()=>window.data})
  })
  for (const [kind,message] of [['missing','Could not read clipboard'],['empty','Clipboard empty'],
      ['protected','Protected clipboard content cannot be shared']]) {
    await page.evaluate(kind => {
      window.data = kind === 'missing' ? null : new DataTransfer()
      if (kind === 'protected') data.setData('X-KDE-passwordManagerHint','secret')
    },kind)
    if (manual) {
      await page.getByRole('button',{name:'Paste',exact:true}).click()
      await page.getByPlaceholder('Paste here manually').focus()
    } else await page.locator('#stage').focus()
    await page.keyboard.press('Control+v')
    assert.equal(await page.locator('#transferToastText').textContent(), message)
  }
  assert.deepEqual(await page.evaluate(() => sent),[])
})
