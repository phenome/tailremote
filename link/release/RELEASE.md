# TailRemote @VERSION@ · Omarchy preview

[Corresponding source at @COMMIT@](https://github.com/phenome/tailremote/tree/@COMMIT@) · [Static viewer](https://phenome.github.io/tailremote/)

This preview moves display selection into the TailRemote browser viewer.
Start with `./tailremote` instead of choosing a monitor in the terminal.
The previous preview remains available as [v0.1.0-tailcat.1](https://github.com/phenome/tailremote/releases/tag/v0.1.0-tailcat.1).

### Start a session

Download the Arch Linux x86-64 archive and `SHA256SUMS` from this release
into a new private directory. The unsigned checksum detects corruption.
Trust the publisher and the code served by Pages before continuing.
In that directory, open a private terminal inside your active Omarchy
Hyprland session and run as the signed-in desktop user, without sudo.

```sh
sha256sum -c SHA256SUMS &&
  tar xzf @NAME@.tar.gz &&
  cd @NAME@ &&
  ./tailremote
```

1. Open the full private link in a trusted recent Chromium browser with
   WebAssembly, WebCodecs H.264 and canvas captureStream support. Verify the prefix
   `https://phenome.github.io/tailremote/#`. Send the separate code over
   another private channel. Enter it and select **Connect** within five minutes.
2. Choose a display in the browser to start capture. Use the display
   switcher to change monitors. **Add virtual display** opens a temporary
   display. Use **Displays** to resize, change scaling or remove it.
   Check **Direct** or **Relay** for the active route. With control enabled,
   click the desktop to focus it. Browser shortcuts can intercept keys.
3. Select **Disconnect** or press **Ctrl+C** in the host terminal. One viewer
   can claim the invitation once. Sessions last up to one hour. Run the
   launcher again after expiry or disconnect for a fresh invitation.

Keep `tailremote` and `tailremote-host` together in the extracted directory,
writable only by you. To run `tailremote` from anywhere, leave the directory
in place and run these commands there after sharing stops. Skip this if
you already use that command for the upstream host.

```sh
mkdir -p "$HOME/.local/bin" &&
  ln -s "$PWD/tailremote" "$HOME/.local/bin/tailremote"
export PATH="$HOME/.local/bin:$PATH"
```

Add the export to your shell profile if needed for future terminals.

### Choose what to share

- `./tailremote` allows the viewer to choose any display and manage one
  temporary Hyprland display even in view-only mode. This can change
  desktop layout. Switching away keeps the temporary display available.
- `./tailremote --display DP-1` restricts viewing to that exact output and
  disables temporary display management. Substitute your output name.
- Keyboard and pointer input are off by default. `./tailremote --control`
  grants control of **the entire login session**, even when combined with
  `--display`. A display restriction does not confine input to one window.
- Tailcat sharing excludes audio, clipboard, file transfer, administration,
  unattended access and unlocking. No viewer install, account or tailnet
  is needed.

### Before you share

Anyone with both secrets can connect first. The fragment contains a
WireGuard secret. Protect terminal scrollback, clipboard and browser
history. Trust the peer, extensions and shared Pages origin, including
service workers. Pairing uses public Tailcat services. An encrypted relay
can observe endpoint metadata. Direct WebRTC uses Google STUN and can
reveal addresses to the peer.

Use an active local logind session with Hyprland lock IPC and wlroots
screencopy. The native host needs compatible Arch libraries including
glibc, wayland, jansson, systemd-libs, openssl, libpipewire and libei.
Use x264 or openh264 for software encoding. Control requires libxkbcommon
and virtual keyboard and pointer support.

**Stop sharing before locking or leaving.** Lock or loss of session
verification should end sharing. Polling can miss brief transitions and
sent frames cannot be recalled. Cleanup targets only the temporary output
whose identity this session can verify. A crash, lost compositor connection
or uncertain creation can leave it behind. If you see “Could not remove
virtual display”, inspect the desktop locally before removing anything.
A name alone cannot establish ownership. Concurrent replacement by another
process running as you can race a compositor operation.

### Previous preview

For the previous single-display workflow, keep `host` beside
`tailremote-capture` and run `./host --display DP-1` (optionally with
`--control`). The same viewer supports this earlier protocol.

### LAN and Tailscale

Keep using your upstream installation for ordinary LAN or Tailscale access.
In this archive the native command is `./tailremote-host`. For example,
use `./tailremote-host up --web-dir /path/to/source/web` for Tailscale
or add `--direct` for LAN token access. Supply the matching source tree’s
`web/` directory. These modes start a host service and use their own
connection instructions. The private link is only for Tailcat.
