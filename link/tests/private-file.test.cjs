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
    const {privateFile} = await import('./web/private-file.js')
    const root = document.querySelector('template').content.querySelector('#viewer').cloneNode(true)
    root.querySelectorAll('img,script').forEach(e => e.remove())
    document.body.append(root)
    window.epoch = 7
    window.sent = []
    let seq = 0
    window.files = privateFile({root, toolbar:root.querySelector('#toolbar'), stage:root.querySelector('#stage'),
      epoch:()=>epoch, nextID:()=>++seq, supported:true, granted:true, files:true, clipboard:false, control:false,
      send(lane,epoch,id,op,body) { sent.push({lane,epoch,id,op,body}); return true },
      input() { throw Error('unexpected input') }, ...options})
    if (options.granted !== false) files.presented(epoch)
    window.reply = (op,body,id=seq) => files.receive({epoch,lane:'file',id,op,body})
  }, options)
  t.after(() => assert.deepEqual(requests, []))
  return page
}

const button = (page,name) => page.getByRole('button',{name, exact:true})
const queue = page => page.locator('#transferQueue')
test('files only delivers exact bytes on an explicit Save click without network or clipboard', async t => {
  const page = await viewer(t)
  await button(page,'Files').click()
  assert.equal(await page.evaluate(() => sent.at(-1).op), 'offers')
  const bytes = Buffer.alloc(16385, 247)
  await page.evaluate(size => reply('done',{ok:true,value:{offers:[
    {name:'世界.txt',size,token:'a'.repeat(32)}
  ]}}),bytes.length)
  await button(page,'Download').click()
  await page.evaluate(size => reply('ready',{size}), bytes.length)
  for (let offset=0; offset<bytes.length; offset+=8192) {
    await page.evaluate(body => reply('chunk',body),{offset,data:bytes.subarray(offset,offset+8192).toString('base64')})
    if (!offset) assert.match(await queue(page).innerText(), /8192/)
  }
  await page.evaluate(async () => {
    await reply('end',{})
    await reply('done',{ok:true,value:{name:'世界.txt'}})
  })
  const download = page.waitForEvent('download')
  await button(page,'Save').click()
  const result = await download
  assert.equal(result.suggestedFilename(),'世界.txt')
  assert.deepEqual(fs.readFileSync(await result.path()),bytes)
  assert.match(await queue(page).innerText(), /Download started/)
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['offers','get','ack','ack','ack','finish'])
})

async function show(page) {
  await button(page,'Files').click()
  await page.evaluate(() => reply('done',{ok:true,value:{offers:[]}}))
  assert.match(await queue(page).innerText(), /No files offered/)
}

test('picker sends empty file once and reconciles a lost reply across route change',async t => {
  const page = await viewer(t)
  await show(page)
  await page.locator('input[type=file]').setInputFiles({name:'空',mimeType:'text/plain',buffer:Buffer.alloc(0)})
  await page.evaluate(async () => {
    await reply('ready',{size:0})
    epoch=0
    files.reset('route')
    files.presented(epoch=8)
  })
  assert.deepEqual(await page.evaluate(() => sent.map(({op,id})=>[op,id])),[['offers',1],['put',2],['end',2],['check',2]])
  await page.evaluate(() => reply('done',{ok:true,value:{name:'空 (1)'}}))
  assert.match(await queue(page).innerText(), /Saved as 空 \(1\)/)
})

test('drop, queued and active cancellation, route fencing and retry',async t => {
  const page = await viewer(t)
  await page.evaluate(() => {
    const dataTransfer = new DataTransfer()
    for (const name of ['first','second','third']) dataTransfer.items.add(new File([new Uint8Array(9001)],name))
    document.querySelector('#stage').dispatchEvent(new DragEvent('drop',{dataTransfer}))
  })
  await page.evaluate(() => reply('ready',{size:9001}))
  await page.evaluate(() => reply('ack',{next:8192}))
  assert.match(await queue(page).innerText(), /8192 \/ 9001/)
  const cancel = name => page.locator('.tqRow').filter({hasText:name}).getByText('Cancel',{exact:true}).click()
  await cancel('second')
  await cancel('first')
  assert.equal(await page.getByText('Canceled',{exact:true}).count(),2)
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['put','chunk','chunk','cancel','put'])
  await page.evaluate(() => { epoch=0; files.reset('route') })
  await cancel('third')
  await page.evaluate(() => files.presented(epoch=8))
  assert.equal(await page.getByText('Canceled',{exact:true}).count(),3)
})

test('legacy and denied sessions make no transfer requests', async t => {
  for (const supported of [true,false]) {
    const page = await viewer(t,{granted:false,files:false,supported})
    await button(page,'Files').click()
    assert.match(await queue(page).innerText(),supported ? /File sharing not permitted/ : /File sharing unavailable/)
    assert.deepEqual(await page.evaluate(() => sent),[])
  }
})

test('only clipboard plus files enables deliberate pasted file uploads',async t => {
  for (const clipboard of [false,true]) {
    const page = await viewer(t,{clipboard})
    await show(page)
    const paste = button(page,'Paste files')
    assert.equal(await paste.count(),Number(clipboard))
    if (!clipboard) continue
    await paste.click()
    await page.evaluate(() => {
      const clipboardData = new DataTransfer()
      clipboardData.items.add(new File(['picture'],'image.png',{type:'image/png'}))
      document.activeElement.dispatchEvent(new ClipboardEvent('paste',{clipboardData,cancelable:true}))
    })
    assert.deepEqual(await page.evaluate(() => sent.at(-1).body),{name:'image.png',size:7})
  }
})

test('native receipts and Chromium saved bytes with isolated descriptor offers', {skip:!process.env.TR_FILE_LAB}, async t => {
  const {spawn} = require('node:child_process')
  const {once} = require('node:events')
  const {createInterface} = require('node:readline')
  const home = fs.mkdtempSync('/tmp/private-file-')
  const destination = home+'/Downloads/TailRemote/'
  fs.mkdirSync(destination,{recursive:true,mode:0o700})
  fs.writeFileSync(destination+'unrelated','keep')
  const data = Buffer.from(Array.from({length:24583},(_,i)=>i%251))
  const args = []
  for (const [name,bytes] of [
    ['before-gone',data],['before-read',data],['native-read',data],['native-replaced',data],
    ['fault',data],['gone',data],['大.bin',data],['空.bin',Buffer.alloc(0)]
  ]) {
    fs.writeFileSync(home+'/'+name,bytes)
    args.push('--offer',home+'/'+name)
  }
  const child = spawn(process.env.TR_FILE_LAB,args,{env:{HOME:home},stdio:['pipe','pipe','inherit']})
  const exit = once(child,'exit')
  t.after(async () => {
    child.stdin.end()
    const [code] = await exit
    fs.rmSync(home,{recursive:true})
    assert.equal(code,0)
  })
  const page = await viewer(t)
  const lines = createInterface({input:child.stdout})
  const errors = []
  let chain = Promise.resolve()
  lines.on('line', line => {
    chain = chain.then(() => page.evaluate(msg => files.receive(msg),JSON.parse(line))).catch(e=>errors.push(e))
  })
  await page.exposeFunction('sendToDisk', msg => { child.stdin.write(JSON.stringify({t:'aux',...msg})+'\n') })
  await page.evaluate(() => {
    sent.push = msg => { sendToDisk(msg); return Array.prototype.push.call(sent,msg) }
  })
  await button(page,'Files').click()
  const offer = name => page.locator('.tqRow').filter({hasText:name}).getByText('Download',{exact:true})
  await offer('大.bin').waitFor()
  for (const [name, message] of [
    ['before-gone','Offer withdrawn'],['before-read','Could not read file'],
    ['native-replaced','Offer withdrawn'],['native-read','Could not read file']
  ]) {
    const row = page.locator('.tqRow').filter({hasText:name})
    assert.equal(await row.locator('.tqMeta').innerText(),message)
    assert.equal(await offer(name).count(),0)
  }
  fs.unlinkSync(home+'/gone')
  await offer('gone').click()
  await page.locator('.tqRow').filter({hasText:/^Downloadgone/}).getByText('Offer withdrawn',{exact:true}).waitFor()
  await offer('fault').click()
  await page.locator('.tqRow').filter({hasText:'fault'}).getByText('Could not read file',{exact:true}).waitFor()
  for (const [name,buffer] of [['大.bin',data],['空.bin',Buffer.alloc(0)]]) {
    await offer(name).click()
    const download = page.waitForEvent('download')
    await button(page,'Save').click()
    const actual = await download
    assert.equal(actual.suggestedFilename(),name)
    assert.deepEqual(fs.readFileSync(await actual.path()),buffer)
    await page.locator('input[type=file]').setInputFiles({name,buffer,mimeType:'application/octet-stream'})
    await page.getByText('Saved as '+name,{exact:true}).waitFor()
    assert.deepEqual(fs.readFileSync(destination+name),buffer)
  }
  assert.deepEqual(fs.readdirSync(destination).sort(),['unrelated','大.bin','空.bin'])
  assert.equal(fs.readFileSync(destination+'unrelated','utf8'),'keep')
  assert.deepEqual(errors,[])
})

test('lost download completion checks the receipt without repeating finish', async t => {
  const page = await viewer(t)
  await page.clock.install()
  await button(page,'Files').click()
  await page.evaluate(async () => {
    await reply('done',{ok:true,value:{offers:[{name:'zero',size:0,token:'a'.repeat(32)}]}})
  })
  await button(page,'Download').click()
  await page.evaluate(async () => {
    await reply('ready',{size:0})
    await reply('end',{})
  })
  await page.clock.fastForward(10001)
  assert.equal(await page.evaluate(() => sent.at(-1).op),'check')
  await page.evaluate(() => reply('done',{ok:true,value:{name:'zero'}}))
  assert.equal(await button(page,'Save').count(),1)
  assert.equal(await page.evaluate(() => sent.filter(m=>m.op==='finish').length),1)
})

test('cancel active download and reset while the picker is open fence old work',async t => {
  const page = await viewer(t)
  await button(page,'Files').click()
  await page.evaluate(async () => {
    await reply('done',{ok:true,value:{offers:[{name:'item',size:1,token:'a'.repeat(32)}]}})
  })
  await button(page,'Download').click()
  await page.evaluate(() => reply('ready',{size:1}))
  await button(page,'Cancel').click()
  assert.match(await queue(page).innerText(),/Canceled/)
  const chooser = page.waitForEvent('filechooser')
  await button(page,'Upload').click()
  const handle = await chooser
  await page.evaluate(async () => {
    epoch=0
    files.reset('route')
    files.presented(epoch=8)
    await reply('done',{ok:true,value:{offers:[]}})
  })
  await handle.setFiles({name:'old',buffer:Buffer.alloc(0),mimeType:'text/plain'})
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['offers','get','cancel','offers'])
})

test('an old listing and an offer expiring in the queue both retain the host diagnosis', async t => {
  const page = await viewer(t)
  await page.clock.install()
  await button(page,'Files').click()
  await page.evaluate(() => reply('done',{ok:true,value:{offers:['a','b','c'].map(name =>
    ({name,size:0,token:name.repeat(32)}))}}))
  await page.clock.fastForward(55000)
  await button(page,'Download').first().click()
  await button(page,'Download').first().click()
  await page.clock.fastForward(6000)
  await button(page,'Download').click()
  assert.equal(await page.evaluate(() => sent.length),2)
  await page.clock.fastForward(4001)
  assert.equal(await page.getByText('Transfer interrupted',{exact:true}).count(),1)
  for (const token of ['b','c']) {
    assert.equal(await page.evaluate(() => sent.at(-1).body.token),token.repeat(32))
    await page.evaluate(() => reply('done',{ok:false,code:'expired',error:'Offer expired'}))
  }
  assert.equal(await page.getByText('Offer expired',{exact:true}).count(),2)
})

test('receipt checks retain host offer expiry and leave a lost upload outcome unknown', async t => {
  const page = await viewer(t)
  await page.clock.install()
  await button(page,'Files').click()
  await page.evaluate(() => reply('done',{ok:true,value:{offers:[{name:'a',size:0,token:'a'.repeat(32)}]}}))
  await button(page,'Download').click()
  await page.evaluate(async () => {
    await reply('ready',{size:0})
    await reply('end',{})
  })
  await page.clock.fastForward(10001)
  await page.evaluate(() => reply('done',{ok:false,code:'expired',error:'Offer expired'}))
  assert.match(await queue(page).innerText(),/Offer expired/)
  await page.locator('input[type=file]').setInputFiles({name:'empty',buffer:Buffer.alloc(0)})
  await page.evaluate(() => reply('ready',{size:0}))
  await page.clock.fastForward(10001)
  await page.clock.fastForward(10001)
  assert.match(await queue(page).innerText(),/Save status unknown/)
  assert.deepEqual(await page.evaluate(() => sent.map(m=>m.op)),['offers','get','finish','check','put','end','check'])
})

test('file paste distinguishes unavailable clipboard, text and protected data',async t => {
  const page = await viewer(t,{clipboard:true})
  await show(page)
  for (const [kind,message] of [['text','No files to paste'],['missing','Could not read clipboard'],
      ['protected','Protected clipboard content cannot be shared']]) {
    await button(page,'Paste files').click()
    await page.evaluate(kind => {
      const clipboardData = kind === 'missing' ? null : new DataTransfer()
      clipboardData?.setData('text/plain','sentinel')
      if (kind === 'protected') clipboardData.setData('X-KDE-passwordManagerHint','secret')
      document.activeElement.dispatchEvent(new ClipboardEvent('paste',{clipboardData,cancelable:true}))
    },kind)
    assert.ok((await queue(page).innerText()).includes(message), await queue(page).innerText())
  }
  assert.equal(await page.evaluate(() => sent.some(m=>m.op==='put')),false)
})
