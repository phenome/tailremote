// The WASM bridge verifies paired before passing any records to this adapter.
// Only this authenticated stream can supply the remote DTLS fingerprint.
function openRemote(address, code, onRecord, onClose, onRoute) {
  'use strict'
  let peer, dc, deadline, watchdog, frame, offset
  const pending = []
  let pump, stalled
  let bridge = false
  let paired = false
  let active = false
  let closed = false
  let attempted = false
  let relay = openTailcat(address, code, receive, reason => {
    relay = null
    if (!active || !peer) finish(reason)
  })

  function stopPeer() {
    clearTimeout(deadline)
    clearTimeout(watchdog)
    frame = null
    dc = null
    const old = peer
    peer = null
    old?.close()
  }

  function finish(reason) {
    if (closed) return
    closed = true
    clearTimeout(pump)
    pending.length = 0
    stopPeer()
    relay?.close()
    onRoute('')
    onClose(reason)
  }

  function fallback() {
    if (!peer) return
    stopPeer()
    if (!relay?.send('{"t":"fallback"}')) return finish('lost')
    if (active) {
      onRoute('Reconnecting…')
      watchdog = setTimeout(() => finish('lost'), 6000)
    }
  }

  function enqueue(body) {
    // Adjacent absolute positions supersede each other. A button or key
    // transition is a barrier, preserving the position of every click.
    const type = JSON.parse(body).t
    // Disconnect revokes unsent input. Keep only the route handshake.
    if (type === 'bye') pending.length = pending[0]?.resume ? 1 : 0
    const move = type === 'move'
    if (move && pending.at(-1)?.move) pending.pop()
    if (pending.length >= 128) return false
    pending.push({body, move})
    return true
  }

  function drain() {
    if (closed || !pending.length) return
    if (relay?.send(pending[0].body)) {
      pending.shift()
      stalled = undefined
    } else {
      stalled ??= performance.now()
      if (performance.now() - stalled >= 5000) return finish('write_failed')
    }
    if (pending.length) pump = setTimeout(drain, 5)
  }

  function send(body) {
    if (closed) return false
    if (!active) return pending.length ? enqueue(body) : relay?.send(body) ?? false
    try {
      if (dc?.readyState !== 'open' || dc.bufferedAmount > 65536) throw Error()
      dc.send(body)
      return true
    } catch {
      // Queue only commands the browser did not accept. Replaying any
      // previously sent message could duplicate clicks or key presses.
      fallback()
      if (bridge && body !== '{"t":"bye"}') return !closed
      return !closed && enqueue(body)
    }
  }

  function receive(body) {
    if (closed) return
    if (typeof body === 'string') {
      const msg = JSON.parse(body)
      if (msg.t === 'bridge') bridge = true
      if (msg.t === 'standby') return
      // An authenticated terminal error revokes both routes, including
      // during direct blackout before ICE has detected the outage.
      if (msg.t === 'error') return onRecord(body)
      if (msg.t === 'answer') {
        peer?.setRemoteDescription({type:'answer', sdp:msg.sdp}).catch(fallback)
        return
      }
      if (msg.t === 'relay') {
        stopPeer()
        active = false
        pending.unshift({body:'{"t":"resume"}', resume:true})
        drain()
        onRoute('Relay')
        return
      }
      if (msg.t === 'paired') {
        paired = true
        onRoute('Relay')
      }
    }
    if (!active) onRecord(body)
  }

  function direct(event) {
    if (!peer) return
    clearTimeout(watchdog)
    watchdog = setTimeout(fallback, 12000)
    if (!active) {
      if (event.data !== '{"t":"direct"}') return fallback()
      clearTimeout(deadline)
      active = true
      onRoute('Direct')
      return
    }
    const chunk = new Uint8Array(event.data)
    if (!frame) {
      if (chunk.length < 5) return fallback()
      const n = new DataView(chunk.buffer).getUint32(0)
      if (n < 2 || n > 4194304 || !(chunk[4] === 1 && n <= 65537 || chunk[4] === 2 && n > 14)) return fallback()
      frame = new Uint8Array(n + 4)
      offset = 0
    }
    if (!chunk.length || offset + chunk.length > frame.length) return fallback()
    frame.set(chunk, offset)
    offset += chunk.length
    if (offset === frame.length) {
      const body = frame.subarray(5)
      const video = frame[4] === 2
      frame = null
      onRecord(video ? body : new TextDecoder().decode(body))
    }
  }

  async function negotiate() {
    if (!paired || closed || attempted || !window.RTCPeerConnection) return
    attempted = true
    const pc = peer = new RTCPeerConnection({
      iceServers: [{urls:'stun:stun.l.google.com:19302'}]
    })
    deadline = setTimeout(fallback, 12000)
    pc.onconnectionstatechange = () => {
      if (['failed', 'disconnected','closed'].includes(pc.connectionState)) fallback()
    }
    dc = pc.createDataChannel('desktop', {negotiated:true, id:0})
    dc.binaryType = 'arraybuffer'
    dc.onopen = () => { if (peer) dc.send('{"t":"ready"}') }
    dc.onmessage = direct
    dc.onclose = dc.onerror = fallback
    const gathered = new Promise(resolve => {
      pc.onicegatheringstatechange = () => {
        if (pc.iceGatheringState === 'complete') resolve()
      }
      setTimeout(resolve, 2000)
    })
    await pc.setLocalDescription(await pc.createOffer())
    await gathered
    if (peer && !relay.send(JSON.stringify({t:'offer', sdp:pc.localDescription.sdp}))) fallback()
  }
  return {
    send,
    inputReady() {
      if (closed || pending.length) return false
      if (!active) return relay?.inputReady() ?? false
      return dc?.readyState === 'open' && dc.bufferedAmount < 16384
    },
    trySendBulk(body) {
      if (closed || pending.length) return false
      if (!active) return relay?.send(body, true) ?? false
      if (dc?.readyState !== 'open' || dc.bufferedAmount + new TextEncoder().encode(body).length > 49152) return false
      try {
        dc.send(body)
        return true
      } catch {
        fallback()
        return false
      }
    },
    upgrade: () => negotiate().catch(fallback),
    close: () => finish('lost')
  }
}
