// The WASM bridge verifies paired before passing any records to this adapter.
// Only this authenticated stream can supply the remote DTLS fingerprint.
function openRemote(address, code, onRecord, onClose, onRoute) {
  'use strict'
  let peer, dc, deadline, watchdog, frame, offset
  const pending = []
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

  function send(body) {
    if (closed) return false
    if (!active) return relay?.send(body) ?? false
    try {
      if (dc?.readyState !== 'open' || dc.bufferedAmount > 65536) throw Error()
      dc.send(body)
      return true
    } catch {
      // Queue only commands the browser did not accept. Replaying any
      // previously sent message could duplicate clicks or key presses.
      fallback()
      if (closed || pending.length >= 32) return false
      pending.push(body)
      return true
    }
  }

  function receive(body) {
    if (closed) return
    if (typeof body === 'string') {
      const msg = JSON.parse(body)
      if (msg.t === 'standby') return
      if (msg.t === 'answer') {
        peer?.setRemoteDescription({type:'answer', sdp:msg.sdp}).catch(fallback)
        return
      }
      if (msg.t === 'relay') {
        stopPeer()
        active = false
        if (!relay.send('{"t":"resume"}')) return finish('lost')
        for (const command of pending.splice(0)) {
          if (!relay.send(command)) return finish('lost')
        }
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
    upgrade: () => negotiate().catch(fallback),
    close: () => finish('lost')
  }
}
