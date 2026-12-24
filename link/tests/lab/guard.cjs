// Public worker pipes under headless Sway with simulated login and Hyprland IPC.
const assert = require('node:assert/strict')
const { spawn } = require('node:child_process')
const { once } = require('node:events')
const fs = require('node:fs')

async function main() {
  const lock = process.env.LAB_LOCK_FILE
  assert.ok(lock, 'requires LAB_GUARD=1')
  const worker = spawn('./tailremote-capture', ['--display', 'HEADLESS-1', '--control'],
    { cwd: process.argv[2], stdio: ['pipe', 'pipe', 'inherit'], timeout: 10000 })
  const exited = once(worker, 'exit')
  let pending = Buffer.alloc(0)
  let started = false
  let frames = 0
  let revoked = false
  try {
    for await (const chunk of worker.stdout) {
      pending = Buffer.concat([pending, chunk])
      while (pending.length >= 4) {
        const size = pending.readUInt32BE()
        assert.ok(size > 0 && size <= 4194304)
        if (pending.length < size + 4) break
        const body = pending.subarray(4, size + 4)
        pending = pending.subarray(size + 4)
        assert.ok(!revoked)
        if (body[0] === 1) {
          const status = JSON.parse(body.subarray(1))
          if (!started) {
            assert.deepEqual(status, { t: 'started' })
            started = true
          } else {
            assert.deepEqual(status, { t: 'error', code: 'session_locked' })
            revoked = true
          }
        } else {
          assert.ok(started && body[0] === 2 && body.length > 14)
          assert.equal(body.readUInt32BE(1), ++frames)
          if (frames === 4) {
            fs.writeFileSync(lock, 'locked')
            setTimeout(() => worker.kill('SIGKILL'), 2000).unref()
          }
        }
      }
    }
    assert.deepEqual(await exited, [1, null])
    assert.ok(frames >= 4 && revoked && !pending.length)
    console.log('PASS production worker streamed', frames, 'frames and stopped on simulated lock')
  } finally {
    worker.kill()
    fs.rmSync(lock, { force: true })
  }
}

main().catch(error => { console.error(error); process.exitCode = 1 })
