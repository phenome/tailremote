const {test} = require('node:test')
const assert = require('node:assert/strict')
const {chromium} = require('playwright-core')

async function fallback(last) {
  const browser = await chromium.launch({executablePath:'/usr/bin/chromium'})
  try {
    const page = await browser.newPage()
    await page.addScriptTag({path:'../viewer/direct.js'})
    return await page.evaluate(async last => {
      let receive, data, reason, blocked = true
      const sent = []
      window.openTailcat = (address, code, record) => {
        receive = record
        return {close() {}, send(body) {
          const command = JSON.parse(body)
          if (['offer','fallback'].includes(command.t)) return true
          if (blocked && sent.length === 2) return false
          sent.push(command)
          return true
        }}
      }
      window.RTCPeerConnection = class {
        createDataChannel() { return data = {} }
        async createOffer() { return {} }
        async setLocalDescription() {
          this.localDescription = {sdp:''}
          this.iceGatheringState = 'complete'
          this.onicegatheringstatechange()
        }
        close() {}
      }
      const channel = openRemote('', '', () => {}, r => reason = r, () => {})
      receive('{"t":"paired"}')
      await channel.upgrade()
      data.onmessage({data:'{"t":"direct"}'})
      data.onclose()
      const emit = msg => channel.send(JSON.stringify(msg))
      for (let i = 0; i < 120; i++) {
        if (!emit({t:'move',x:i/120,y:0})) return 'overflow'
        if (i === 59) emit({t:'button',button:0,down:true})
      }
      emit({t:'button',button:0,down:false})
      for (let i = 0; i < 20; i++) {
        for (const down of [true,false]) emit({t:'key',code:'F8',mods:0,down})
      }
      receive('{"t":"relay"}')
      await new Promise(resolve => setTimeout(resolve, 50))
      blocked = false
      emit({t:last})
      for (let i = 0; i < 100 && sent.at(-1)?.t !== last; i++)
        await new Promise(resolve => setTimeout(resolve, 20))
      return reason || sent
    }, last)
  } finally { await browser.close() }
}

test('delayed fallback coalesces motion and preserves transitions under relay backpressure', async () => {
  const result = await fallback('release')
  assert.ok(Array.isArray(result), String(result))
  assert.deepEqual(result.slice(0,5), [{t:'resume'}, {t:'move',x:59/120,y:0},
    {t:'button',button:0,down:true}, {t:'move',x:119/120,y:0}, {t:'button',button:0,down:false}])
  assert.deepEqual(result.slice(5,-1).map(msg => msg.down), Array(20).fill([true,false]).flat())
  assert.deepEqual(result.at(-1), {t:'release'})
})

test('disconnect discards input still queued for the recovering relay', async () => {
  const result = await fallback('bye')
  assert.deepEqual(result.map(msg => msg.t), ['resume', 'move', 'bye'])
})
