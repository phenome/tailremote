# TailRemote v0.1.0-tailcat.1 · Omarchy preview

[Corresponding source at @COMMIT@](https://github.com/phenome/tailremote/tree/@COMMIT@) · [Static viewer](https://phenome.github.io/tailremote/)

Share one output with one browser. No account, installed viewer or tailnet
is required. This fork targets Arch Linux x86-64 with an active local
Omarchy Hyprland session. It does not provide unattended access or unlock.

Download the archive and SHA256SUMS from this release to a private directory.
Verify the checksum before extracting. The checksum detects corruption and
is unsigned. Trust the release publisher and the code served by Pages.

```sh
sha256sum -c SHA256SUMS &&
  tar xzf tailremote-v0.1.0-tailcat.1-arch-x86_64.tar.gz &&
  cd tailremote-v0.1.0-tailcat.1-arch-x86_64
hyprctl monitors
./host --display DP-1
```

Use your exact monitor name in place of DP-1. Run in a private desktop
terminal as your normal user. Keep host and tailremote-capture together
and writable only by you. View only is the default. Add `--control` to
allow pointer and keyboard input across the entire login session.

Open the full private link in a trusted recent Chromium browser with
WebAssembly and WebCodecs H.264 support. Verify the Pages URL above.
Deliver the independent code through another private channel and select
Connect. Click the desktop to focus input. Browser shortcuts may intercept
keys. The invitation expires after five minutes or one claim. Sessions
last up to one hour. Press Ctrl+C on the host or Disconnect in the browser.
Start the host again for a fresh invitation.

The link fragment contains a secret. Anyone with both credentials can claim
the session first. Protect browser history, extensions, clipboard and terminal
scrollback. A compromised viewer or shared Pages origin can read both.
Pairing requires public Tailcat infrastructure. Relay traffic is encrypted
but exposes endpoint metadata. Direct WebRTC uses Google STUN and may
expose addresses to the peer. Check the route label for Direct or Relay.

The host needs glibc, wayland, jansson, systemd-libs, logind, Hyprland
lock IPC and wlroots screencopy. Have x264 or openh264 available for software
encoding. Control also needs libxkbcommon and virtual keyboard and pointer
protocols. No system installation of TailRemote is required.

Stop before locking or leaving. Lock or uncertain session state should stop
sharing, but polling can miss short transitions and sent frames cannot be
recalled. Docker validation uses Chromium, Sway, private DERP and simulated
logind and Hyprland responses. It cannot establish live Omarchy compatibility,
real lock behavior, hardware encoding or public NAT traversal.
