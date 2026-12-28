// Puts the host's frames into the app's connection, in place of the encoder's.
async function swap({ readable, writable, options: { port, live } }, copies) {
  const frames = [], reader = readable.getReader(), writer = writable.getWriter();
  let model, first, time = 0, written = 0;
  const write = async (frame) => {
    frame.data = frames.shift();
    await writer.write(frame);
    if (!live) port.postMessage(++written); // nobody reads it for sound
  };
  const copy = () => {
    const metadata = model.getMetadata();
    time = Math.max(time + 1, Math.round((performance.now() - first) * 90)); // each frame needs its own
    metadata.rtpTimestamp = (metadata.rtpTimestamp + time) % 2 ** 32;
    return new RTCEncodedVideoFrame(model, { metadata });
  };
  port.onmessage = ({ data }) => {
    frames.push(data);
    if (live && frames.length > 6) frames.shift();
    if (model) write(copy());
  };
  for (;;) {
    const { value, done } = await reader.read();
    if (done) return;
    if (model || !frames.length) continue;
    if (copies && !live) {
      model = value;
      first = performance.now();
      try { copy(); } catch { model = copies = undefined; } // then the encoder has to keep up
    }
    if (!model) {
      await write(value);
      continue;
    }
    port.postMessage('copying');
    while (frames.length) write(copy());
  }
}
onmessage = ({ data }) => swap(data, true);
onrtctransform = ({ transformer }) => swap(transformer);
