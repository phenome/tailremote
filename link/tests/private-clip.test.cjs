const test = require('node:test')
const assert = require('node:assert/strict')
const fs = require('node:fs')
const {trackViewer} = require('./private-viewer.cjs')
const viewer = (t,options) => trackViewer(t,'clip',options)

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
    await page.clock.runFor(50) // paced KeyV and Control releases precede Z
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

for (const manual of [true, false]) test((manual ? 'manual' : 'keyboard') + ' paste distinguishes missing, failed, empty, unsupported and restricted data', async t => {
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
      ['failed','Could not read clipboard'],['rtf','Clipboard format unavailable'],
      ['custom','Clipboard format unavailable'],['file','Images and files require file transfer'],
      ['protected','Protected clipboard content cannot be shared'],['fallback','Sending clipboard…']]) {
    await page.evaluate(kind => {
      window.data = kind === 'missing' ? null : new DataTransfer()
      if (kind === 'failed') data.getData = () => { throw Error('read failed') }
      if (kind === 'custom') data.setData('application/x-custom','custom')
      if (['rtf','file','protected','fallback'].includes(kind)) data.setData('text/rtf','rich')
      if (kind === 'fallback') data.setData('text/plain','plain')
      if (kind === 'file') data.items.add(new File(['x'],'x.txt'))
      if (kind === 'protected') data.setData('X-KDE-passwordManagerHint','secret')
    },kind)
    if (manual) {
      await page.getByRole('button',{name:'Paste',exact:true}).click()
      await page.getByPlaceholder('Paste here manually').focus()
    } else await page.locator('#stage').focus()
    await page.keyboard.press('Control+v')
    assert.equal(await page.locator('#transferToastText').textContent(), message)
    if (kind !== 'fallback') assert.deepEqual(await page.evaluate(() => sent),[])
  }
  assert.deepEqual(await page.evaluate(() => sent.map(m => [m.op,m.body])),[['put',{size:5,htmlBytes:0}]])
})

test('Clipboard API distinguishes unsupported formats from empty data and accepts a plain fallback', async t => {
  const page = await viewer(t)
  await page.evaluate(() => {
    Object.defineProperty(navigator,'clipboard',{value:{
      async read() {
        if (!types.length) return []
        return [{types, async getType(type) {
          if (type !== 'text/plain') throw Error('unsupported')
          return new Blob(['plain'])
        }}]
      },
    }})
  })
  for (const [formats,message] of [[[],'Clipboard empty'],[['text/rtf'],'Clipboard format unavailable'],
      [['text/rtf','image/png'],'Images and files require file transfer']]) {
    await page.evaluate(value => { window.types = value },formats)
    await page.getByRole('button',{name:'Paste',exact:true}).click()
    assert.equal(await page.locator('#transferToastText').textContent(),message)
    assert.deepEqual(await page.evaluate(() => sent),[])
  }
  await page.evaluate(() => { window.types = ['text/rtf','text/plain'] })
  await page.getByRole('button',{name:'Paste',exact:true}).click()
  await page.waitForFunction(() => sent.length)
  assert.deepEqual(await page.evaluate(() => sent.map(m => [m.op,m.body])),[['put',{size:5,htmlBytes:0}]])
})

for (const direct of [false,true]) test((direct ? 'Direct' : 'Relay') + ' bounds paste snapshots and drains accepted keys in order under pressure', async t => {
  const page = await pressureViewer(t,direct)
  for (const outcome of ['complete','timeout','reset','overflow','superseded']) {
    await page.evaluate(()=>{keys.length=0; sent.length=0})
    await page.keyboard.press('Control+v')
    await page.waitForFunction(()=>sent.at(-1)?.op==='put')
    for (let i=0;i<3;i++) await page.keyboard.press('Control+v')
    assert.match(await page.locator('#transferToastText').textContent(),/Paste busy/)
    await page.keyboard.down('Shift')
    await page.evaluate(n=>typeKeys(n),outcome==='overflow'?900:300)
    await page.keyboard.up('Shift')
    if (outcome==='overflow') assert.match(await page.locator('#transferToastText').textContent(),/Input queue full/)
    await page.evaluate(async outcome=>{
      window.blocked=true
      if (outcome==='reset') {
        clip.reset('route')
        input.releaseAll(false)
        clip.presented(++epoch)
      } else if (outcome!=='timeout') {
        await reply('ready',{size:1})
        await reply('ack',{next:1})
        await reply('done',{ok:true,value:{}})
      }
    },outcome)
    await page.clock.runFor(outcome==='timeout'?10050:50)
    const beforeDrain = await page.evaluate(()=>keys.map(e=>e.slice(0,3)))
    assert.deepEqual(beforeDrain,outcome==='timeout'
      ? [['ControlLeft','down',2],['ControlLeft','up',0]] : [['ControlLeft','down',2]])
    if (outcome==='superseded') await page.evaluate(()=>clip.inputHooks.onRemoteClipboardAction())
    await page.evaluate(()=>{window.blocked=false})
    await page.clock.runFor(9000)
    const events = await page.evaluate(()=>keys)
    assert.equal(await page.evaluate(()=>sent.filter(m=>m.op==='put').length),1)
    if (outcome==='reset') { assert.equal(events.length,1); continue }
    assert.equal(events.filter(e=>e[0]==='KeyV').length,['timeout','superseded'].includes(outcome)?0:2)
    const letters = events.filter(e=>/^Key[AB]$/.test(e[0]))
    if (outcome==='overflow') assert.ok(letters.length>=600 && letters.length<1800)
    else assert.equal(letters.length,600)
    assert.deepEqual(letters.map(e=>e.slice(0,3)),Array.from({length:letters.length},(_,i)=>
      [i%4<2?'KeyA':'KeyB',i%2?'up':'down',1]))
    assert.deepEqual(events.at(-1).slice(0,3),['ShiftLeft','up',0])
    assert.ok(letters.at(-1)[3]-letters[0][3]>2000)
    assert.equal(await page.evaluate(()=>!!window.disconnected),false)
  }
})

async function pressureViewer(t,direct) {
  const page = await viewer(t,{control:true})
  await page.addScriptTag({content:fs.readFileSync('../viewer/direct.js','utf8')})
  await page.clock.install()
  await page.evaluate(async direct => {
    const {installInput} = await import('./web/input.js')
    let receive, dc
    window.blocked = false
    let reserve = 8
    window.keys = []
    window.transitions = []
    window.record = raw => {
      const event = JSON.parse(raw)
      if (event.type === 'key') keys.push([event.code,event.action,event.modifiers,Date.now()])
      if (event.type === 'key' || event.type === 'pointer') {
        if (blocked && --reserve < 0) throw Error('input exceeded route reserve')
        const code = event.code ?? event.button
        transitions.push([code,event.action,event.modifiers,Date.now()])
        if (event.action === 'down' && code === window.pressureAfter) {
          reserve = 8
          window.blocked = true
          setTimeout(()=>{window.blocked=false},1000)
        }
      }
      return true
    }
    window.openTailcat = (_,code,callback) => {
      receive = callback
      return {send:record,inputReady:()=>!blocked,close(){}}
    }
    window.RTCPeerConnection = class {
      createDataChannel() {
        return dc = {readyState:'open',get bufferedAmount(){return blocked ? 60000 : 0},send:record}
      }
      async createOffer(){return {}}
      async setLocalDescription(){
        this.localDescription = {sdp:''}
        this.iceGatheringState = 'complete'
        this.onicegatheringstatechange()
      }
      close(){}
    }
    const channel = openRemote('', '', ()=>{}, ()=>{window.disconnected=true}, ()=>{})
    receive('{"t":"paired"}')
    if (direct) {
      await channel.upgrade()
      dc.onmessage({data:'{"t":"direct"}'})
      const ping = new TextEncoder().encode('{"t":"ping"}')
      setInterval(()=>dc.onmessage({data:Uint8Array.of(0,0,0,ping.length+1,1,...ping)}),3000)
    }
    const stage = document.querySelector('#stage')
    window.input = installInput({stage,zoom:{frame:{width:640,height:480}},touchViewer:false,softKeyboard:document.querySelector('#softKeyboard'),
      touchCursor:document.querySelector('#touchCursor'), mode:()=> 'mouse', getHost:()=>({platform:'linux'}),
      send:e=>channel.send(JSON.stringify(e)), inputReady:()=>channel.inputReady(), ...clip.inputHooks})
    window.typeKeys = count => {
      for (let i=0; i<count; i++) for (const type of ['keydown','keyup'])
        stage.dispatchEvent(new KeyboardEvent(type,{code:i%2 ? 'KeyB':'KeyA',key:i%2 ? 'b':'a',bubbles:true}))
    }
    await navigator.clipboard.writeText('x')
    stage.focus()
  },direct)
  return page
}

for (const direct of [false,true]) test((direct ? 'Direct' : 'Relay') + ' releases queued taps before soft pressure clears', async t => {
  const page = await pressureViewer(t,direct)
  const expected = [
    ['ControlLeft','down',2], ['KeyV','down',2], ['KeyV','up',2], ['ControlLeft','up',0],
    ['KeyA','down',0], ['KeyA','up',0], [0,'down',0], [0,'up',0], ['KeyB','down',0], ['KeyB','up',0],
  ]
  const delays = []
  for (const code of ['KeyV','KeyA',0]) {
    await page.evaluate(code=>{
      window.pressureAfter = code
      transitions.length = sent.length = 0
    },code)
    await page.keyboard.press('Control+v')
    await page.waitForFunction(()=>sent.at(-1)?.op==='put')
    await page.evaluate(async ()=>{
      input.keyTap('KeyA')
      input.mouseButtonDown(0)
      input.mouseButtonUp(0)
      input.keyTap('KeyB')
      await reply('ready',{size:1})
      await reply('ack',{next:1})
      await reply('done',{ok:true,value:{}})
    })
    await page.clock.runFor(1500)
    const events = await page.evaluate(()=>transitions)
    assert.deepEqual(events.map(e=>e.slice(0,3)),expected)
    const start = events.findIndex(e=>e[0]===code)
    const end = code==='KeyV' ? 3 : start+1
    delays.push(events[end][3]-events[start][3])
    assert.ok(events[end+1][3]-events[start][3] >= 1000)
    assert.equal(await page.evaluate(()=>!!window.disconnected),false)
  }
  assert.ok(delays.every(ms=>ms<10), JSON.stringify(delays))
})

test('mobile queue overflow releases consumed latches and reports only admitted toggles', async t => {
  const page = await pressureViewer(t,false)
  for (const [slots,shortcut] of [[1,'KeyC'],[1,'KeyX'],[1,'KeyZ'],[1,'KeyV'],[1,'toggle'],[0,'toggle'],[2,'KeyC'],[1,'reset']]) {
    await page.evaluate(()=>{
      clip.reset('route')
      input.releaseAll(false)
      clip.presented(++epoch)
      keys.length = sent.length = 0
      input.keyCombo('ControlLeft','KeyV')
    })
    await page.waitForFunction(()=>sent.at(-1)?.op==='put')
    const latched = await page.evaluate(([slots,shortcut])=>{
      for (let i=0; i<768-slots; i++) input.scroll(0,1)
      const changes = []
      input.onModifiersChange = () => changes.push(input.hasModifier('ShiftLeft'))
      input.toggleModifier('ShiftLeft')
      if (shortcut==='toggle') {
        if (slots) input.toggleModifier('ShiftLeft')
      } else input.keyCombo('ControlLeft',shortcut==='reset'?'KeyC':shortcut)
      return [input.hasModifier('ShiftLeft'),changes]
    },[slots,shortcut])
    assert.deepEqual(latched,[false,slots?[true,false]:[]],shortcut)
    if (!slots || (slots===1 && shortcut!=='toggle'))
      assert.match(await page.locator('#transferToastText').textContent(),shortcut==='KeyV'?/Paste busy/:/Input queue full/)
    await page.evaluate(async reset=>{
      if (reset) {
        clip.reset('route')
        input.releaseAll(false)
        clip.presented(++epoch)
        return
      }
      await reply('ready',{size:1})
      await reply('ack',{next:1})
      await reply('done',{ok:true,value:{}})
    },shortcut==='reset')
    await page.clock.runFor(8500)
    const events = await page.evaluate(()=>{
      input.keyTap('KeyA')
      return keys.map(e=>e.slice(0,3))
    })
    const shift = events.filter(e=>e[0]==='ShiftLeft')
    assert.deepEqual(shift,slots && shortcut!=='reset' ? [['ShiftLeft','down',1],['ShiftLeft','up',0]] : [],shortcut)
    assert.equal(events.filter(e=>e[0]==='KeyC').length,slots===2?2:0)
    assert.deepEqual(events.slice(-2),[['KeyA','down',0],['KeyA','up',0]])
  }
})

test('many simultaneous queued releases stay within the relay reserve', async t => {
  const page = await pressureViewer(t,false)
  await page.keyboard.press('Control+v')
  await page.waitForFunction(()=>sent.at(-1)?.op==='put')
  await page.evaluate(async ()=>{
    const stage = document.querySelector('#stage')
    for (const type of ['keydown','keyup']) for (const letter of 'ABCDEFGHIJKLMNOPQRST')
      stage.dispatchEvent(new KeyboardEvent(type,{code:'Key'+letter,key:letter.toLowerCase(),bubbles:true}))
    await reply('ready',{size:1})
    await reply('ack',{next:1})
    await reply('done',{ok:true,value:{}})
  })
  await page.clock.runFor(1000)
  const events = await page.evaluate(()=>keys.slice(4))
  assert.equal(events.length,40)
  assert.deepEqual(events.slice(20).map(e=>e[0]),events.slice(0,20).map(e=>e[0]))
  const bursts = new Map()
  for (const event of events) bursts.set(event[3],(bursts.get(event[3]) || 0)+1)
  assert.ok(Math.max(...bursts.values())<=8)
})

for (const direct of [false,true]) test((direct ? 'Direct' : 'Relay') + ' preserves rollover and drag order through a pressure spike', async t => {
  const page = await pressureViewer(t,direct)
  await page.keyboard.press('Control+v')
  await page.waitForFunction(()=>sent.at(-1)?.op==='put')
  await page.keyboard.down('a')
  await page.keyboard.down('b')
  await page.keyboard.up('a')
  await page.keyboard.up('b')
  await page.evaluate(async ()=>{
    window.pressureAfter = 'KeyA'
    input.mouseButtonDown(0)
    input.dragMouse(8,8)
    input.mouseButtonUp(0)
    await reply('ready',{size:1})
    await reply('ack',{next:1})
    await reply('done',{ok:true,value:{}})
  })
  await page.clock.runFor(500)
  const letters = await page.evaluate(()=>transitions.slice(4))
  assert.deepEqual(letters.map(e=>e.slice(0,2)),[['KeyA','down'],['KeyB','down'],['KeyA','up'],['KeyB','up']])
  assert.ok(letters[3][3]-letters[0][3]<10)
  await page.evaluate(()=>{window.pressureAfter=0})
  await page.clock.runFor(1000)
  const drag = await page.evaluate(()=>transitions.slice(8))
  assert.deepEqual(drag.map(e=>e[1]),['down','move','up'])
  assert.ok(drag[2][3]-drag[0][3]<10)
})
