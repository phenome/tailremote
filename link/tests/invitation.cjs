// Never include tty output in diagnostics. Keep only a bounded transcript so
// callers can check later host status and detect repeated credentials.
function readInvitation(tty, timeout = 20000) {
  return new Promise((resolve, reject) => {
    let text = ''
    const timer = setTimeout(() => fail('Invitation timed out'), timeout)
    function fail(message) {
      clearTimeout(timer)
      tty.off('data', read)
      reject(Error(message))
    }
    function read(chunk) {
      if (text.length + chunk.length > 8192) return fail('Oversized invitation')
      text += chunk
      const match = /^(https:\/\/phenome\.github\.io\/tailremote\/#v=1&a=tc[\w-]{1,510}&e=[1-9]\d{9})\r?\nSend separately\. Pairing code: ([\w-]{43})\r?\n/m.exec(text)
      if (!match) return
      clearTimeout(timer)
      resolve({link:match[1], code:match[2], includes:value => text.includes(value),
        occurrences:value => text.split(value).length - 1})
    }
    tty.on('data', read)
    tty.once('close', () => fail('Incomplete invitation'))
    tty.once('error', () => fail('Invitation read failed'))
  })
}

module.exports = { readInvitation }
