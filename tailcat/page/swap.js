// Puts the host's frames into the app's connection, in place of the encoder's.
onrtctransform = async ({ transformer: { readable, writable, options: { port, live } } }) => {
  const frames = [], reader = readable.getReader(), writer = writable.getWriter();
  port.onmessage = ({ data }) => {
    frames.push(data);
    if (live && frames.length > 6) frames.shift();
  };
  for (let begun;;) {
    const { value, done } = await reader.read();
    if (done) return;
    if (begun && value.type === 'key') port.postMessage('key'); // the app asked for one
    if (!frames.length) continue;
    begun = true;
    value.data = frames.shift();
    await writer.write(value);
    if (!live) port.postMessage(frames.length); // nobody reads it for sound
  }
};
