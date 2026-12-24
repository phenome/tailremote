const {test} = require('node:test')
const assert = require('node:assert/strict')
const {chromium} = require('playwright-core')

test('chorded buttons retain every transition on the captured pointer', async () => {
  const browser = await chromium.launch({executablePath:'/usr/bin/chromium'})
  try {
    const page = await browser.newPage()
    await page.setContent('<canvas></canvas>')
    await page.addScriptTag({path:'../viewer/desktop.js'})
    await page.evaluate(() => {
      window.buttons = []
      bindInput(document.querySelector('canvas'), body => {
        const {t, button, down} = JSON.parse(body)
        if (t === 'button') buttons.push([button, down])
      }, new AbortController().signal)
    })
    await page.mouse.move(50, 50)
    await page.mouse.down()
    await page.mouse.down({button:'right'})
    await page.mouse.up()
    await page.mouse.up({button:'right'})
    assert.deepEqual(await page.evaluate(() => buttons), [[0,true],[2,true],[0,false],[2,false]])
  } finally { await browser.close() }
})
