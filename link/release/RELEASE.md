# TailRemote @VERSION@ · Omarchy preview

[Corresponding source at @COMMIT@](https://github.com/phenome/tailremote/tree/@COMMIT@) · [Static viewer](https://phenome.github.io/tailremote/)

This preview adds optional desktop sound, clipboard exchange and file
transfers over direct and relayed private links. Existing commands keep
their permissions.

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
- Add only the grants you need. Run `./tailremote --help` for options and
  check the on/off summary before sending the link. **A pin limits video
  and disables temporary displays.** Control, sound and clipboard still
  cover the whole login. Files use the same destinations on every display.

| Example launch | Extra access |
| --- | --- |
| `./tailremote --audio` | Hear the default output, including other apps |
| `./tailremote --clipboard` | Read and replace clipboard contents, potentially including secrets |
| `./tailremote --files` | Upload persistent files, with no host files offered |
| `./tailremote --files --offer ./notes.txt --offer ./photo.jpg` | Upload and download these two host selections |
| `./tailremote --control --clipboard` | Use keyboard and pointer and exchange clipboard data |
| `./tailremote --display DP-1 --full-access` | Grant control, audio, clipboard and files together, with video pinned |

Each row starts a separate session. Neither the default nor `--control`
alone enables any of the three new features. Add `--offer FILE` to
`--full-access` to make a host file available. Control itself lets a
viewer act as you in desktop apps, including opening other files.
There is no private-link administration, unattended access or unlock
command. The viewer needs no installation, account or tailnet.

### Sound

Use a running PipeWire session with a default audio sink and an accessible
monitor. In a secure browser with WebCodecs Opus decoding and Web Audio,
click **Sound** after the picture appears. Click again to mute. This
shares output only. Silence is normal when nothing is playing. Mute survives
display and route changes. Playback may pause as old audio is discarded.

**Sound not permitted** means the host must grant sound on a new invitation.
For **Sound unavailable**, check browser and host support and the default
output. For **Could not capture sound**, check that PipeWire is running and
the monitor is accessible, then click **Sound** again.

### Clipboard

The host needs Wayland wlr-data-control. Focus the secure viewer and allow
browser clipboard access if prompted. Use harmless sample text first.

- **Copy** fetches host text for inspection. Choose **Copy locally** or
  select and copy the displayed text manually.
- **Paste** replaces the host clipboard. If the browser blocks reading,
  type sample text into **Paste here manually** and click **Send clipboard**.
  **Pasting into that field sends immediately.** Check your local clipboard
  first. Manual entry still requires the host grant.
- These buttons work without control. With control, Ctrl+V on the desktop
  can also paste into the focused app. After a remote copy or cut it can
  reuse the host selection. Use **Paste** explicitly to replace it.

Use UTF-8 plain text without NULs, up to 16 MiB. Browser-to-host paste
also accepts HTML containing media or HTML without plain text. Any supplied
plain alternative counts toward the same limit. HTML alone has no generated
text fallback. Use Files for images and files. If the selection changes or
a request expires, check the contents before trying again. The host serves
a received selection until replacement or worker exit. Clipboard managers
can retain copies. Submitted writes cannot be recalled.

### Files

Try a small disposable file first. **Files → Upload** or drop individual
files on the desktop. With both files and clipboard enabled, **Paste files**
also accepts browser file objects and images. All uploads go to
`~/Downloads/TailRemote` on the host. Treat received files as untrusted.
Check **Saved as** for the final name. Collisions add a suffix such as
`notes.txt (1)` and preserve the original.

The host needs an absolute home path. The home, Downloads and TailRemote
directories must belong to the user, be real directories and deny group
and other writes. Missing upload directories are created. The filesystem
must support anonymous temporary files (`O_TMPFILE`) and linking them via
`/proc/self/fd`. Check permissions, storage support and space on save errors.

For the reverse direction, offer up to eight readable regular files at
launch. Avoid symlinks anywhere in the path. Changing or removing a selection
during pairing or later withdraws that offer. A read failure affects only
that file. The viewer cannot browse directories. Choose **Files → Download**
for an offer, then **Save**. Check your browser's download manager and
destination. **Download started** only confirms handoff to the browser.

- Start downloads within 60 seconds of the first listing. **Refresh** can
  renew a used download token within that window, including for repeat
  downloads. After expiry, launch again with a fresh invitation and offers.
- Use simple UTF-8 filenames up to 180 bytes without slashes, backslashes,
  colons or control characters. Allow 64 MiB per file and 512 MiB across
  both directions per session, up to 256 accepted attempts. Canceled and
  failed transfers count toward the attempt limit. Only bytes transferred
  count toward the session total. One transfer runs at a time with up to
  16 waiting or unsaved items. Save earlier downloads to free the
  viewer's 64 MiB download buffer.
- Watch progress and click **Cancel** while queued or transferring. Once
  final saving starts cancellation may be disabled. A canceled upload
  leaves no visible partial file. Completed files persist.
- A route or display change can interrupt transfers and discard unsaved
  downloads. A stalled transfer can time out after 10 seconds of inactivity.
  Check the destination before retrying, especially if the save status is
  unknown. Refresh offers and retry explicitly. No automatic resume.

### Before you share

Anyone with both secrets can connect first. The fragment contains a
WireGuard secret. Protect terminal scrollback, clipboard and browser
history. Trust the peer, extensions and shared Pages origin, including
service workers. Pairing uses public Tailcat services. An encrypted relay
can observe endpoint metadata. Direct WebRTC uses Google STUN and can
reveal addresses to the peer.

Use an active local logind session with Hyprland lock IPC and wlroots
screencopy. The native host needs compatible Arch libraries including
glibc, wayland, jansson, systemd-libs, openssl (libssl.so.4 and
libcrypto.so.4), libpipewire even when muted, and libei.
Use x264 or openh264 for software encoding. Control requires libxkbcommon
and virtual keyboard and pointer support.

**Stop sharing before locking or leaving.** Lock or loss of session
verification ends sharing, as do heartbeat timeout and session expiry.
Use a fresh invitation after unlocking or losing the connection. Revocation
cannot recall sent data. Slow disk operations can delay cleanup. Cleanup targets only the temporary output
whose identity this session can verify. A crash, lost compositor connection
or uncertain creation can leave it behind. If you see “Could not remove
virtual display”, inspect the desktop locally before removing anything.
A name alone cannot establish ownership. Concurrent replacement by another
process running as you can race a compositor operation.

### Earlier previews

[v0.1.0-tailcat.2](https://github.com/phenome/tailremote/releases/tag/v0.1.0-tailcat.2)
introduced the chooser.
[v0.1.0-tailcat.1](https://github.com/phenome/tailremote/releases/tag/v0.1.0-tailcat.1)
requires a display name. Use matching current binaries and reload the
current viewer for sound, clipboard and files. Older peers may hide these
controls or report them unavailable. Keep each release's binaries together.

For the original single-display workflow, keep `host` beside
`tailremote-capture` and run `./host --display DP-1` (optionally with
`--control`). The same viewer supports this earlier protocol.

### LAN and Tailscale

Keep using your upstream installation for ordinary LAN or Tailscale access.
In this archive the native command is `./tailremote-host`. For example,
use `./tailremote-host up --web-dir /path/to/source/web` for Tailscale
or add `--direct` for LAN token access. Supply the matching source tree’s
`web/` directory. These modes start a host service and use their own
connection instructions. The private link is only for Tailcat.
