const assert = require('node:assert/strict')
const { PassThrough } = require('node:stream')
const { test } = require('node:test')
const { readInvitation } = require('./invitation.cjs')

const link = 'https://phenome.github.io/tailremote/#v=1&a=tcFake&e=1893456789'
const code = 'Ab_-'.repeat(10) + '123'
const output = link + '\r\nSend separately. Pairing code: ' + code

test('waits for both complete lines across arbitrary tty chunks', async () => {
  const tty = new PassThrough()
  let ready = false
  const result = readInvitation(tty).then(value => { ready = true; return value })
  for (const c of output) {
    tty.write(c)
    await Promise.resolve()
    assert.equal(ready, false)
  }
  tty.end('\r\n')
  const invite = await result
  assert.ok(invite.link === link && invite.code === code)
})

test('rejects incomplete, oversized and stalled output without disclosing it', async () => {
  for (const data of [output, output + 'x\n', output.replace('&e=1893456789', '') + '\n', output.repeat(100)]) {
    const tty = new PassThrough()
    const result = readInvitation(tty)
    tty.end(data)
    await assert.rejects(result, /^Error: (Incomplete|Oversized) invitation$/)
  }
  await assert.rejects(readInvitation(new PassThrough(), 10), /^Error: Invitation timed out$/)
})
