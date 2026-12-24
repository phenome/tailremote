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
    denied: 'Link rejected.',
    expired: 'Link expired. Create a new link.',
    unreachable: 'Cannot reach host or relay.',
    lost: 'Connection lost. Sharing stopped.',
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
    let channel
    let leaving = false
    function onRecord(body) {
      const msg = JSON.parse(body)
      if (msg.t === 'paired') {
        status.textContent = 'Paired. Desktop sharing is not available in this build.'
        disconnect.hidden = false
      } else if (msg.t === 'ping') {
        channel.send('{"t":"pong"}')
      } else {
        channel.close()
      }
    }
    function onClose(reason) {
      channel = null
      disconnect.hidden = true
      status.textContent = leaving ? 'Disconnected.' : errors[reason]
      if (!leaving && ['denied', 'unreachable'].includes(reason)) {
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
      channel = openTailcat(address, field.value, onRecord, onClose)
      field.value = ''
    }
    field.onkeydown = event => { if (event.key === 'Enter') connect.click() }
    disconnect.onclick = () => {
      leaving = true
      disconnect.hidden = true
      status.textContent = 'Disconnecting…'
      channel.send('{"t":"bye"}')
      setTimeout(() => channel?.close(), 2000)
    }
    window.addEventListener('pagehide', () => {
      field.value = ''
      channel?.close()
    })
  })

  async function load() {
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
