(() => {
  'use strict'
  const site = 'https://phenome.github.io/tailremote/'
  const fragment = location.hash
  const validSite = window === top && location.href.split('#')[0] === site
  history.replaceState(null, '', location.pathname)
  // A second private link pasted in this tab is a same-document navigation.
  window.addEventListener('hashchange', () => location.reload())
  const invite = /^#v=1&a=(tc[A-Za-z0-9_-]{1,510})&e=([1-9]\d{9})$/.exec(fragment)
  const errors = {
    invalid: 'Invalid private link.',
    denied: 'Access denied. Check the pairing code.',
    pair_write_failed: 'Could not send the pairing code.',
    pair_read_failed: 'Could not read the pairing response.',
    pair_invalid: 'Invalid pairing response.',
    expired: 'Link expired. Create a new link.',
    unreachable: 'Cannot reach host or relay.',
    lost: 'Connection lost. Sharing stopped.',
    version_mismatch: 'Launcher and host versions differ. Use both files from the same package.',
    worker_failed: 'Could not start the desktop worker.',
    startup_timeout: 'Desktop startup timed out.',
    display_failed: 'Selected display unavailable.',
    capture_failed: 'Desktop capture failed.',
    encoder_failed: 'Video encoding failed.',
    input_failed: 'Remote input unavailable.',
    session_locked: 'Host session locked. Sharing stopped.',
    session_failed: 'Cannot verify host session. Sharing stopped.',
    control_denied: 'Control denied by host.',
    unsupported: 'Unsupported desktop action. Sharing stopped.',
    protocol_failed: 'Invalid desktop command. Sharing stopped.',
    read_failed: 'Desktop read failed. Sharing stopped.',
    write_failed: 'Desktop write failed. Sharing stopped.',
    decode_failed: 'Cannot decode H.264 video in this browser.',
    video_timeout: 'No video received from host.',
    load: 'Viewer failed to load.'
  }
  const prompt = 'Enter the pairing code from your host.'
  document.addEventListener('DOMContentLoaded', async () => {
    const status = document.querySelector('[role=status]')
    const section = document.querySelector('section')
    const field = document.querySelector('#code')
    const connect = document.querySelector('#connect')
    const disconnect = document.querySelector('#disconnect')
    if (!fragment && validSite) return status.textContent = 'Open the private link from your host.'
    if (!invite || !validSite) return status.textContent = errors.invalid
    status.textContent = 'Loading viewer…'
    try {
      await load()
    } catch {
      return status.textContent = errors.load
    }
    const [, address, expiry] = invite
    if (!validTailcat(address)) return status.textContent = errors.invalid
    const expired = () => Date.now() >= Number(expiry) * 1000
    if (expired()) return status.textContent = errors.expired
    status.textContent = prompt
    section.hidden = false
    let channel, desktop, failure, bridge, loading
    let leaving = false
    function stop() {
      loading = false
      document.querySelector('.shell').hidden = false
      bridge?.close()
      bridge = null
      desktop?.close()
      desktop = null
      disconnect.hidden = true
    }
    function fail(reason) {
      if (failure || leaving) return
      failure = reason
      stop()
      status.textContent = errors[reason] || errors.lost
      channel?.close()
    }
    function send(message) {
      if (!channel?.send(message)) fail('write_failed')
    }
    function onRecord(body) {
      if (leaving || failure) return
      if (body instanceof Uint8Array) {
        if (bridge) return bridge.video(body)
        if (!desktop) return fail('read_failed')
        return desktop.video(body)
      }
      const msg = JSON.parse(body)
      if (msg.t === 'paired') {
        status.textContent = 'Paired. Starting desktop…'
        disconnect.hidden = false
      } else if (msg.t === 'bridge' && msg.v === 2 && typeof msg.control === 'boolean' &&
                 typeof msg.pinned === 'boolean' && !desktop && !bridge && !loading) {
        loading = true
        status.textContent = 'Paired. Reading displays…'
        import('./web/app.js').then(({openPrivateViewer}) => {
          if (!loading) return
          loading = false
          document.querySelector('.shell').hidden = true
          bridge = openPrivateViewer(send, fail, () => disconnect.click(), msg, () => channel.upgrade(),
            raw => channel?.trySendBulk(raw) ?? false)
        }).catch(() => fail('load'))
      } else if (['result', 'sync', 'display_lost', 'aux'].includes(msg.t) && bridge) {
        bridge.receive(msg)
      } else if (msg.t === 'ready' && typeof msg.control === 'boolean' && !desktop && !loading && !bridge) {
        status.textContent = 'Paired. Waiting for video…'
        desktop = openDesktop(msg.control, send, fail)
        channel.upgrade()
      } else if (msg.t === 'ping') {
        send('{"t":"pong"}')
      } else {
        fail(msg.t === 'error' && Object.hasOwn(errors, msg.code) ? msg.code : 'read_failed')
      }
    }
    function onClose(reason) {
      channel = null
      if (reason === 'lost' && (bridge || loading)) reason = 'read_failed'
      stop()
      status.textContent = leaving ? 'Disconnected.' : errors[failure || reason] || errors.lost
      if (!leaving && !failure && ['denied', 'unreachable', 'pair_write_failed', 'pair_read_failed', 'pair_invalid'].includes(reason)) {
        section.hidden = false
        field.focus()
      }
    }
    connect.onclick = () => {
      if (channel) return
      if (expired()) {
        field.value = ''
        section.hidden = true
        return status.textContent = errors.expired
      }
      if (!field.value) {
        field.focus()
        return status.textContent = prompt
      }
      section.hidden = true
      status.textContent = 'Pairing…'
      channel = openRemote(address, field.value, onRecord, onClose, route => {
        document.querySelector('#route').textContent = route
        if (route) bridge?.route(route)
      })
      field.value = ''
    }
    field.onkeydown = event => { if (event.key === 'Enter') connect.click() }
    disconnect.onclick = () => {
      leaving = true
      stop()
      status.textContent = 'Disconnecting…'
      channel.send('{"t":"bye"}')
      setTimeout(() => channel?.close(), 2000)
    }
    window.addEventListener('pagehide', () => {
      field.value = ''
      stop()
      channel?.close()
    })
  })

  async function load() {
    if (typeof openRemote !== 'function' || typeof openDesktop !== 'function') throw Error()
    const loaded = new Promise((resolve, reject) => {
      const script = document.createElement('script')
      script.src = './wasm_exec.js'
      script.onload = resolve
      script.onerror = reject
      document.head.append(script)
    })
    await loaded
    const go = new Go()
    const response = await fetch('./tailcat.wasm', {signal: AbortSignal.timeout(30000)})
    if (!response.ok) throw Error()
    const {instance} = await WebAssembly.instantiateStreaming(response, go.importObject)
    await new Promise((resolve, reject) => {
      window.tailcatLoaded = resolve
      go.run(instance).then(reject, reject)
    })
  }
})()
