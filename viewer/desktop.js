'use strict'

const privateKeys = new Set(`
Escape Minus Equal Backspace Tab BracketLeft
BracketRight Enter ControlLeft Semicolon Quote Backquote
ShiftLeft Backslash IntlHash Comma Period Slash
ShiftRight NumpadMultiply AltLeft Space CapsLock NumLock
ScrollLock NumpadSubtract NumpadAdd NumpadDecimal IntlBackslash IntlRo
Convert KanaMode NonConvert NumpadEnter ControlRight NumpadDivide
PrintScreen AltRight Home ArrowUp PageUp ArrowLeft
ArrowRight End ArrowDown PageDown Insert Delete
AudioVolumeMute AudioVolumeDown AudioVolumeUp NumpadEqual Pause NumpadComma
Lang1 Lang2 IntlYen MetaLeft MetaRight ContextMenu
MediaTrackNext MediaPlayPause MediaTrackPrevious MediaStop
  `.trim().split(/\s+/))
function supportsPrivateKey(code) {
  return privateKeys.has(code) || /^(Key[A-Z]|(Digit|Numpad)[0-9]|F([1-9]|1[0-9]|2[0-4]))$/.test(code)
}

// Read SPS and PPS from Annex B. Leave start codes in the access unit for WebCodecs.
function parameters(bytes) {
  let start = 0, codec = '', signature = '', pps = false, idr = false
  for (let i = 2; i <= bytes.length; i++) {
    if (i < bytes.length && (bytes[i] !== 1 || bytes[i-1] || bytes[i-2])) continue
    if (start) {
      const type = bytes[start] & 31
      if (type === 5) idr = true
      if (type === 8) pps = true
      if (type === 7 || type === 8) {
        const end = i === bytes.length ? i : i - 2
        if (end - start > 4096) throw Error()
        signature += ':' + bytes.subarray(start, end).join(',')
        if (type === 7) codec = 'avc1.' + Array.from(bytes.subarray(start+1,start+4),
          n => n.toString(16).padStart(2, '0')).join('')
      }
    }
    start = i + 1
  }
  if (!codec || !pps || !idr) throw Error()
  return {codec, signature}
}

function openDesktop(control, send, fail) {
  const canvas = document.querySelector('canvas')
  const shell = document.querySelector('.shell')
  const details = document.querySelector('#details')
  const status = document.querySelector('[role=status]')
  const context = canvas.getContext('2d', {alpha:false})
  const events = new AbortController()
  const timer = setTimeout(() => fail('video_timeout'), 30000)
  function paint(frame) {
    try {
      if (events.signal.aborted) return
      if (canvas.width !== frame.displayWidth || canvas.height !== frame.displayHeight) {
        canvas.width = frame.displayWidth
        canvas.height = frame.displayHeight
      }
      context.drawImage(frame, 0, 0)
      if (!canvas.hidden) return
      clearTimeout(timer)
      document.querySelector('#grant').textContent = (control ? 'Control' : 'View only') +
        ' · Update the host for sound, clipboard and files'
      shell.classList.add('live')
      canvas.hidden = details.hidden = false
      status.textContent = control ? 'Click the desktop to use your keyboard.' : 'Viewing desktop'
      document.title = 'Remote desktop · TailRemote'
      if (control) bindInput(canvas, send, events.signal)
    } catch { fail('decode_failed') }
    finally { frame.close() }
  }
  const {video, close} = openDecoder(paint, send, fail)
  return {video, close() {
    clearTimeout(timer)
    events.abort()
    close()
    canvas.hidden = details.hidden = true
    canvas.width = 0
    canvas.classList.remove('interactive')
    shell.classList.remove('live')
    document.title = 'TailRemote'
  }}
}

function bindInput(canvas, send, signal) {
  canvas.classList.add('interactive')
  const listen = (target, name, fn) => target.addEventListener(name, fn, {signal, passive:false})
  const emit = msg => { if (!signal.aborted) send(JSON.stringify(msg)) }
  let pending, pointer, buttons = 0
  function release() {
    pointer = undefined
    buttons = 0
    cancelAnimationFrame(pending)
    emit({t:'release'})
  }
  function move(event) {
    const rect = canvas.getBoundingClientRect()
    const clamp = n => Math.min(1, Math.max(0,n))
    emit({t:'move', x:clamp((event.clientX-rect.left)/rect.width), y:clamp((event.clientY-rect.top)/rect.height)})
  }
  // Pointer Events report intermediate chord transitions as pointermove.
  // The buttons bit order swaps DOM button numbers for right and middle.
  const masks = [1, 4, 2, 8, 16]
  for (const type of ['pointerdown','pointermove','pointerup']) listen(canvas, type, event => {
    if (!event.isPrimary) return
    if (type === 'pointerdown') {
      event.preventDefault()
      canvas.focus({preventScroll:true})
      canvas.setPointerCapture(event.pointerId)
      pointer = event.pointerId
    }
    cancelAnimationFrame(pending)
    const next = pointer === event.pointerId ? event.buttons & 31 : buttons
    if (type === 'pointerup') pointer = undefined
    if (buttons === next) {
      pending = requestAnimationFrame(() => move(event))
      return
    }
    move(event)
    masks.forEach((mask, button) => {
      if ((buttons ^ next) & mask) emit({t:'button', button, down:Boolean(next & mask)})
    })
    buttons = next
  })
  listen(canvas, 'contextmenu', event => event.preventDefault())
  listen(canvas, 'wheel', event => {
    event.preventDefault()
    const scale = [1,16,canvas.clientHeight][event.deltaMode]
    const pixels = n => Math.min(1000, Math.max(-1000,n*scale))
    move(event)
    emit({t:'wheel', dx:pixels(event.deltaX), dy:pixels(event.deltaY)})
  })
  for (const type of ['keydown','keyup']) listen(canvas, type, event => {
    const code = event.code
    if (!supportsPrivateKey(code)) return
    event.preventDefault()
    if (event.repeat) return
    const mods = +event.shiftKey | event.ctrlKey << 1 | event.altKey << 2 | event.metaKey << 3
    emit({t:'key', code, down:type === 'keydown', mods})
  })
  listen(canvas, 'pointercancel', release)
  listen(canvas, 'blur', release)
  listen(window, 'blur', release)
  listen(document, 'visibilitychange', () => { if (document.hidden) release() })
  signal.addEventListener('abort', () => cancelAnimationFrame(pending), {once:true})
}


function openDecoder(paint, send, fail) {
  let decoder, config, last, waiting = false
  function video(body) {
    try {
      const header = new DataView(body.buffer, body.byteOffset, body.byteLength)
      const sequence = header.getUint32(0)
      const timestamp = Number(header.getBigUint64(4))
      const key = Boolean(header.getUint8(12) & 1)
      const data = body.subarray(13)
      if (!key && (waiting || !decoder || sequence !== ((last + 1) >>> 0) || decoder.decodeQueueSize >= 4)) {
        if (!waiting) send('{"t":"idr"}')
        waiting = true
        return
      }
      if (key) {
        const {codec, signature} = parameters(data)
        if (signature !== config || waiting || decoder.decodeQueueSize >= 4) {
          decoder?.close()
          decoder = new VideoDecoder({
            output(frame) { if (decoder === current) paint(frame); else frame.close() },
            error() { if (decoder === current) fail('decode_failed') }
          })
          const current = decoder
          decoder.configure({codec, optimizeForLatency:true})
          config = signature
        }
        waiting = false
      }
      last = sequence
      decoder.decode(new EncodedVideoChunk({type:key ? 'key' : 'delta', timestamp, data}))
    } catch { fail('decode_failed') }
  }
  return {video, close() {
    if (decoder && decoder.state !== 'closed') decoder.close()
    decoder = null
  }}
}
