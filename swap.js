// Puts the host's frames into the app's connection, in place of the encoder's.
async function swap({ readable, writable, options: { port, live, copies } }) {
  const frames = [], reader = readable.getReader(), writer = writable.getWriter();
  let model, begun, ticks = 0, written = 0;
  const write = async (frame) => {
    frame.data = frames.shift();
    await writer.write(frame);
    if (!live) port.postMessage(++written); // nobody reads it for sound
  };
  const copy = () => {
    const metadata = model.getMetadata();
    ticks = Math.max(ticks + 1, Math.round((performance.now() - begun) * 90)); // 90 a millisecond, and no two frames at the same one
    metadata.rtpTimestamp = (metadata.rtpTimestamp + ticks) % 2 ** 32;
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
    if (!copies) {
      await write(value);
      continue;
    }
    model = value;
    begun = performance.now();
    while (frames.length) write(copy());
  }
}
onmessage = ({ data }) => swap(data);
onrtctransform = ({ transformer }) => swap(transformer);
