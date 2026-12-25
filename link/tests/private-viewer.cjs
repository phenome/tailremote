const assert = require('node:assert/strict')
const fs = require('node:fs')
const {chromium} = require('playwright-core')

async function viewerPage(t, browser, {permissions, hasTouch, styles = false} = {}) {
  const page = await browser.newPage({permissions,hasTouch})
  const requests = []
  page.setDefaultTimeout(3000)
  const template = fs.readFileSync('../web/index.html','utf8').match(/<body[^>]*>([\s\S]*)<\/body>/)[1]
  await page.route('**/*', route => {
    const path = new URL(route.request().url()).pathname
    if (path === '/') return route.fulfill({contentType:'text/html',body:'<template id="tailcatViewer">'+template+'</template>'})
    if (/^\/web\/[\w.-]+\.js$/.test(path)) return route.fulfill({path:'..'+path})
    if (styles && path === '/web/style.css') return route.fulfill({path:'..'+path})
    if (styles && path === '/icon.svg') return route.fulfill({path:'../web/icon.svg'})
    requests.push(path)
    return route.abort()
  })
  await page.goto('https://viewer.invalid/')
  t.after(() => assert.deepEqual(requests, []))
  return page
}

async function trackViewer(t, lane, options = {}) {
  const browser = await chromium.launch({executablePath:'/usr/bin/chromium'})
  t.after(() => browser.close())
  const page = await viewerPage(t,browser,{permissions:['clipboard-read','clipboard-write']})
  await page.evaluate(async ({lane,options}) => {
    const create = lane === 'clip' ? (await import('./web/private-clip.js')).privateClip :
      (await import('./web/private-file.js')).privateFile
    const root = document.querySelector('template').content.querySelector('#viewer').cloneNode(true)
    root.querySelectorAll('img,script').forEach(e => e.remove())
    document.body.append(root)
    window.epoch = 7
    window.sent = []
    let seq = 0
    const track = window[lane === 'clip' ? 'clip' : 'files'] = create({root, toolbar:root.querySelector('#toolbar'), stage:root.querySelector('#stage'),
      epoch:()=>epoch, nextID:()=>++seq, supported:true, granted:true, clipboard:lane==='clip', files:lane==='file', control:false,
      send(lane,epoch,id,op,body) { sent.push({lane,epoch,id,op,body}); return true },
      ...options})
    if (options.granted !== false) track.presented(epoch)
    window.reply = (op,body,id=seq) => track.receive({epoch,lane,id,op,body})
  }, {lane,options})
  return page
}

module.exports = {viewerPage, trackViewer}
