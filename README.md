# TailRemote over Tailcat · Omarchy preview

[Download v0.1.0-tailcat.3](https://github.com/phenome/tailremote/releases/tag/v0.1.0-tailcat.3) · [Browser viewer](https://phenome.github.io/tailremote/) · [Rebuild and verify](link/release/README.md)

Share your Linux desktop with one browser. Choose a monitor after pairing,
without running a monitor command on the host. The bundled README and Pages
**Source code** link identify the corresponding AGPLv3 source revision.

### Start a session

Download the Arch Linux x86-64 archive and `SHA256SUMS` from this release
into a new private directory. The unsigned checksum detects corruption.
Trust the publisher and the code served by Pages before continuing.
In that directory, open a private terminal inside your active Omarchy
Hyprland session and run as the signed-in desktop user, without sudo.

```sh
sha256sum -c SHA256SUMS &&
  tar xzf tailremote-v0.1.0-tailcat.3-arch-x86_64.tar.gz &&
  cd tailremote-v0.1.0-tailcat.3-arch-x86_64 &&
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

See the [protocol and trust model](link/README.md) and [fork security notes](SECURITY.md).

---

<details>
<summary>Original upstream README · downloads, apps and benchmarks below belong to upstream</summary>

<div align="center">

<br />

<img src="docs/assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote

**The fastest remote desktop. 0.5 MB native host (macOS · Windows · Linux) over Tailscale & LAN.**

**[Native Apps: iPad, Android, Desktop & Steam Deck (via Steam) · Join TestFlight →](https://tailremote.com/apps)**

**[Website](https://tailremote.com)** &nbsp;·&nbsp; **[Docs](https://tailremote.com/docs)** &nbsp;·&nbsp; **[#1 Benchmark](https://tailremote.com/blog/fastest-remote-desktop-benchmark)** &nbsp;·&nbsp; **[Mac Benchmark](https://tailremote.com/blog/best-remote-desktop-for-mac-benchmark)** &nbsp;·&nbsp; **[Support](https://buymeacoffee.com/lewisorton)**

<sub>
<b>English</b> ·
<a href="docs/i18n/README.zh-CN.md">简体中文</a> ·
<a href="docs/i18n/README.zh-TW.md">繁體中文</a> ·
<a href="docs/i18n/README.ja.md">日本語</a> ·
<a href="docs/i18n/README.ko.md">한국어</a> ·
<a href="docs/i18n/README.de.md">Deutsch</a> ·
<a href="docs/i18n/README.fr.md">Français</a> ·
<a href="docs/i18n/README.es.md">Español</a> ·
<a href="docs/i18n/README.pt.md">Português</a>
</sub>

<br /><br />

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/hero-light.svg" />
  <img src="docs/assets/hero-dark.svg" width="900" alt="TailRemote: under-0.5 MB native macOS, Windows, and Linux (Wayland) remote desktop host streaming 120fps hardware HEVC via P2P WebRTC to any browser over Tailscale or LAN" />
</picture>

</div>

<br />

> Every modern browser already decodes hardware HEVC over WebRTC. Your devices already share an encrypted WireGuard tunnel. Yet remote desktop software still demands 100 MB Electron clients, cloud accounts, and third-party relays.
>
> **TailRemote is the missing 0.5 MB native host.** Install it on macOS, Windows, or Linux (Wayland), open a link or scan a QR code on any desktop, iPad, or phone, and your screen is right there - at up to 120fps, peer-to-peer.

<br />

## Real-World Benchmark

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/bench-apps-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/bench-apps-light.svg" />
  <img src="docs/assets/bench-apps-dark.svg" width="900" alt="TailRemote 9-App Benchmark (240 ms RTT)" />
</picture>

<sub>**[▶ 4K60 Video](https://www.youtube.com/watch?v=Bq3B-bukrRM)** · **[Full Report](https://tailremote.com/blog/fastest-remote-desktop-benchmark)** · **[Mac Benchmark](https://tailremote.com/blog/best-remote-desktop-for-mac-benchmark)** · **[Benchmark Repo](https://github.com/LewisOrton/remote-desktop-benchmark)**</sub>
</div>

<br />

## Quick Start

Ask your agent to install it:

```text
Read https://tailremote.com/SKILL.md and install TailRemote on this machine.
```

Or, if you prefer the traditional way:

| Platform | Requirements | Direct Download |
| :--- | :--- | :--- |
| **macOS** | macOS 13.0+ (Apple Silicon) | [TailRemote-arm64.dmg](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-arm64.dmg) (0.57 MB) · [R2 Mirror](https://dl.tailremote.com/releases/latest/TailRemote-arm64.dmg) |
| **Windows** | Windows 10 / 11 (x64) | [TailRemote-windows-x64-setup.exe](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64-setup.exe) (0.53 MB) · [Portable .zip](https://github.com/LewisOrton/tailremote/releases/latest/download/TailRemote-windows-x64.zip) · [R2 Mirror](https://dl.tailremote.com/releases/latest/TailRemote-windows-x64-setup.exe) |
| **Linux** | Wayland · Arch (x86_64) · Ubuntu / Debian (amd64 / arm64) | [Arch `.pkg.tar.zst` & Ubuntu/Debian `.deb`](https://github.com/LewisOrton/tailremote/releases/latest) (~0.30 MB) · [Support Matrix](linux/README.md) |

1. **Install the host** on the machine you want to control - on macOS, drag **TailRemote.app** to `/Applications` and grant **Screen Recording** & **Accessibility**; on Windows, run the single-file installer (see [windows/README.md](windows/README.md)); on Linux (Wayland), install the `.pkg.tar.zst` or `.deb` package and enable `tailremote-host.service` (see [linux/README.md](linux/README.md) for the full support matrix).
2. **Enable HTTPS Certificates** in your [Tailscale Admin Console](https://login.tailscale.com/admin/dns) - or switch TailRemote to **LAN / VPN** mode for local networks, Headscale, NetBird, ZeroTier, or custom WireGuard.
3. **Connect** by opening `https://<your-machine>.ts.net:7443` in any browser or scanning the QR code in TailRemote - no TailRemote viewer app needed (in Tailscale mode, your viewing device needs tailnet access; in LAN / VPN mode, open directly).

> **Restrictive Tailscale grants / firewalls:** the web UI uses `tcp:7443`, while WebRTC media uses ephemeral peer-to-peer UDP (`udp:*`). Allow both from viewer to host so ICE does not stall at `checking`.

<br />

## How It Compares

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/compare-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/compare-light.svg" />
  <img src="docs/assets/compare-dark.svg" width="800" alt="TailRemote feature comparison matrix against TeamViewer, RustDesk, Parsec, and Moonlight + Sunshine: 0.5 MB native host, any browser viewer without an app, no vendor account or paywall, 120fps hardware HEVC, built-in virtual display and screen match, remote unlock, agent-friendly CLI and SKILL.md, Linux Wayland host, and Windows HDR10" />
</picture>
</div>

<details>
<summary>View full text comparison table</summary>

| | **TailRemote** | TeamViewer | RustDesk | Parsec | Moonlight + Sunshine |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **Browser viewer (no viewer app)** | **Any browser** | Paid / account | Pro / preview | Chromium (Windows hosts) | No |
| **Host size** | **~0.5 MB** (macOS / Win / Linux) | 65–200 MB | 26–89 MB | 50–120 MB installed (3–5 MB downloader) | 10–43 MB (Sunshine) |
| **No account / paywall** | **Yes** (AGPL-3.0, P2P) | Paid / popups | **Yes** (self-host) | Account / Warp paid | **Yes** |
| **120fps hardware HEVC** | **Yes** | No (60fps max) | **Yes** | **Yes** | **Yes** |
| **Virtual display + Match** | **Yes** (macOS / Win / Linux) | Paid / limited | Windows only | Windows (extras paid) | External VDD |
| **Remote unlock (Lock / UAC)** | **Yes** | **Yes** | **Yes** | **Yes** | **Yes** |
| **Agent-friendly** | **Yes** (CLI + `SKILL.md`) | No | No | No | No |
| **Linux host** | **Yes** (Wayland · [matrix](linux/README.md)) | **Yes** | **Yes** | Client only | **Yes** |
| **HDR10 streaming** | **Yes** (Windows) | No | No | No | **Yes** |
| **Ad-hoc support (no VPN)** | No | **Yes** | **Yes** | Account | No |
| **4:4:4 chroma** | No (4:2:0) | No | **Yes** | Paid (Warp) | **Yes** |
| **Gamepad** | No | No | No | **Yes** | **Yes** |

</details>

<br />

## Under the Hood

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/arch-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/arch-light.svg" />
  <img src="docs/assets/arch-dark.svg" width="900" alt="TailRemote zero-relay P2P architecture: any browser connects directly to the macOS, Windows, or Linux host via WebRTC DTLS/SRTP over Tailscale WireGuard or LAN with no cloud server" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/stack-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/stack-light.svg" />
  <img src="docs/assets/stack-dark.svg" width="900" alt="TailRemote zero-framework native stack: ScreenCaptureKit, DXGI, and Wayland/PipeWire capture; VideoToolbox, NVENC/AMF/QSV, and VA-API HEVC encoding; and custom TailRTC without Electron or Qt" />
</picture>
<br /><br />
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="https://tailremote.com/api/size-history.svg?theme=dark" />
  <source media="(prefers-color-scheme: light)" srcset="https://tailremote.com/api/size-history.svg?theme=light" />
  <img src="https://tailremote.com/api/size-history.svg?theme=dark" width="900" alt="TailRemote release binary size history chart: signed macOS .dmg, Windows setup.exe, and Linux packages tracked against the 500 KB ceiling across releases" />
</picture>
</div>

<br />

- **Custom pure-C WebRTC engine (`TailRTC`)** - Replaces Google's multi-megabyte `libwebrtc` with a small C11 stack ([`tailrtc/`](tailrtc/README.md)) supporting hardware HEVC/H.264 video (`VideoToolbox`, NVENC, AMF, QuickSync, VA-API), Opus audio (Apple `AudioToolbox` on macOS, in-tree `TailOpus` on Windows & Linux), congestion control, and data channels. Brings the signed macOS `.dmg` down to **`0.57 MB`**.
- **Zero-framework native hosts** - Written directly against OS APIs: pure AppKit and `Network.framework` on macOS, pure Win32/Direct2D and Winsock2 on Windows (`0.53 MB` installer), and pure C11 Wayland Hub UI, PipeWire audio, Wayland/portal capture & input, clipboard, automatic display wake & sleep inhibit, and Wake-on-LAN on Linux ([linux/README.md](linux/README.md)). No WebView, no FFmpeg, and no bundled runtime DLLs.
- **Built for desktop and touch** - Opens as a frameless desktop app window on macOS and Windows, or a native Wayland Hub UI on Linux; on phones and tablets, adds a smooth local cursor, floating touch controls with one-handed hold-and-slide drag, OS-aware modifier keys (`⌘ ⌃ ⌥ ⇧` / `Ctrl Win Alt`), **`Maxxing`** / **`Data Saver`** stream modes, and drag-and-drop file transfer (**Downloads**, **Desktop**, **Clipboard**).
- **Virtual displays & remote unlock** - Creates native HiDPI virtual displays on headless Macs, offers a 1-click signed virtual display driver on Windows, supports native virtual displays on Linux (Hyprland, Sway, GNOME, and KDE Plasma 6), and includes an optional local background helper so you can unlock the Lock Screen and answer UAC prompts remotely.

### `TailRTC` vs. Google `libwebrtc` Benchmark

Measured on Apple M3 Pro (`macOS 27.2`, `swift test -c release`, commit `55cca6c`) on a high-entropy modern desktop workload (`1440p120 HEVC`, `4K60 HEVC`, and impaired `1440p60`), driving both Google `libwebrtc` and `TailRTC` into the same black-box `libwebrtc` receiver through a seeded UDP network-impairment proxy (full details in [tailrtc/README.md](tailrtc/README.md)):

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/bench-tailrtc-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/bench-tailrtc-light.svg" />
  <img src="docs/assets/bench-tailrtc-dark.svg" width="900" alt="TailRTC vs. Google libwebrtc Release benchmark on Apple M3 Pro: -87% 1440p120 HEVC steady p99 latency (11.7 vs 87.3 ms, 120.3 fps, 0 drops), -84% 4K60 HEVC full p99 (23.9 vs 151.2 ms, 60.0 fps, 0 drops), -92% congestion step p95 latency (126 vs 1,723 ms), 8.2x FPS under 3% loss + 80 ms RTT, and -96% binary footprint (0.49 MB vs 12.1 MiB)" />
</picture>
</div>

<details>
<summary>View exact TailRTC vs. libwebrtc benchmark numbers</summary>

| Workload (Apple M3 Pro, Release) | TailRTC | Google libwebrtc M158 | Delta |
| --- | ---: | ---: | ---: |
| 1440p120 HEVC · Steady p99 (120.3 fps, 0 vs 20 drops) | **11.7 ms** | 87.3 ms | **-87%** |
| 1440p120 HEVC · Full p99 (351/351 vs 341/361 decoded) | **33.4 ms** | 159.8 ms | **-79%** |
| 4K60 HEVC · Full p99 (60.0 fps, 0 vs 11 drops) | **23.9 ms** | 151.2 ms | **-84%** |
| 1440p60 Step 20→4→15 Mbps · p95 (139 vs 2,930 drops) | **126 ms** | 1,723 ms | **-92%** |
| 1440p60 H.264 Clean LAN (0 drops) | **60.0 fps** | 0.5 fps | **120×** |
| 1440p60 · 3% Loss + 80 ms RTT (0 queue drops) | **39.6 fps** | 4.8 fps | **8.2×** |
| 79.8 KiB DataChannel Ordered Delivery (SCTP) | **24.9 ms** | 27.0 ms | **-8%** |
| Binary Footprint (compressed signed `.dmg` vs uncompressed arm64 `WebRTC.framework`) | **0.49 MB** | 12.1 MiB | **-96%** |

</details>

### `TailHTTP` Benchmark (macOS, Windows & Linux)

All three hosts replace third-party HTTP libraries (`FlyingFox 0.27.1` on macOS, `cpp-httplib 0.20.1` on Windows, and `GNU libmicrohttpd 1.0.11` on Linux) with purpose-built RFC 9112 HTTP/1.1 servers (`TailHTTP`, zero external HTTP dependencies) verified against black-box contract tests:

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/bench-tailhttp-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/bench-tailhttp-light.svg" />
  <img src="docs/assets/bench-tailhttp-dark.svg" width="900" alt="TailHTTP 3-OS loopback benchmark: macOS vs FlyingFox 0.27.1 (1,901 MiB/s download, 4.25x faster chunked upload, -97% peak RAM), Windows vs cpp-httplib 0.20.1 (715 MiB/s download, 6.46x faster concurrent API, -89% peak RAM), and Linux vs GNU libmicrohttpd 1.0.11 (3,750 MiB/s download, 325.6k req/s 32-client keep-alive, -57% peak RAM, -90% binary size)" />
</picture>
</div>

<details>
<summary>View exact TailHTTP loopback benchmark numbers (macOS · Windows · Linux)</summary>

| Platform & Baseline | Metric | TailHTTP | Baseline | Delta |
| --- | --- | ---: | ---: | ---: |
| **macOS** (M3 Pro, vs. FlyingFox 0.27.1) | 256 MiB Download | **1,901 MiB/s** | 1,163 MiB/s | **1.63×** |
| **macOS** | 256 MiB Upload | **1,025 MiB/s** | 528 MiB/s | **1.94×** |
| **macOS** | 64 MiB Chunked Upload | **513 MiB/s** | 121 MiB/s | **4.25×** |
| **macOS** | 256 MiB Peak RAM | **8.3 MiB** | 267.8 MiB | **-97%** |
| **macOS** | Stripped Binary | **1.47 MiB** | 2.28 MiB | **-35%** |
| **Windows** (i9-14900K, vs. cpp-httplib 0.20.1) | 256 MiB Download | **715 MiB/s** | 388 MiB/s | **1.84×** |
| **Windows** | 256 MiB Upload | **697 MiB/s** | 568 MiB/s | **1.23×** |
| **Windows** | Concurrent API + 256 MiB | **10.2k req/s** | 1.57k req/s | **6.46×** |
| **Windows** | 256 MiB Peak RAM | **30.8 MiB** | 283.4 MiB | **-89%** |
| **Windows** | 32-Client Keep-Alive | **16.8k req/s** | 14.7k req/s | **+15%** |
| **Linux** (Ryzen 5 4600H, vs. libmicrohttpd 1.0.11) | 256 MiB Download | **3,750 MiB/s** | 3,281 MiB/s | **+14%** |
| **Linux** | 256 MiB Upload | **2,929 MiB/s** | 2,561 MiB/s | **+14%** |
| **Linux** | 64 MiB Chunked Upload | **2,189 MiB/s** | 1,791 MiB/s | **+22%** |
| **Linux** | Concurrent API + 256 MiB | **216.9k req/s** | 181.7k req/s | **+19%** |
| **Linux** | 32-Client Keep-Alive (p99 0.35 vs 0.43 ms) | **325.6k req/s** | 277.7k req/s | **+17%** |
| **Linux** | 256 MiB Peak RAM | **2.62 MiB** | 6.14 MiB | **-57%** |
| **Linux** | Stripped Binary | **26.4 KiB** | 260.2 KiB | **-90%** |

</details>

<br />

## CLI & AI Agents

macOS, Windows, and Linux ship a clean `tailremote` CLI with plain-text output for humans and AI agents (see [SKILL.md](SKILL.md)):

```sh
tailremote start                                           # Start host silently & print URL (Linux: tailremote up)
tailremote status                                          # URL, displays, permissions, active sessions & peers
tailremote wake <peer|mac>                                 # Wake a sleeping peer over LAN or Tailnet relay (macOS / Windows)
tailremote display add --width 1920 --height 1080 --hidpi  # Create a 2x HiDPI virtual display (macOS)
tailremote stop                                            # Stop host (Linux: systemctl --user stop tailremote-host.service)
```

<details>
<summary><b>Build from source &amp; development</b></summary>

<br />

```sh
# macOS (Swift 5.10+ / Xcode Command Line Tools)
./macos/install.sh
open ~/Applications/TailRemote.app

# Windows (CMake 3.24+ / Visual Studio 2022 Build Tools)
.\windows\build.ps1 -Architecture x64

# Linux (CMake + Ninja + Wayland + PipeWire + OpenSSL)
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
```

See **[docs/DEVELOPMENT.md](docs/DEVELOPMENT.md)** for Apple notarization (`macos/release.sh`), benchmark harness, and E2E test instructions.

</details>

<br />

## Philosophy

TailRemote is an **opinionated, open-source** (not open-contribution) project maintained clean-room, so external pull requests and suggested code patches or implementations are not needed or accepted (PRs are closed automatically). What genuinely helps is opening an [Issue](https://github.com/LewisOrton/tailremote/issues) with clear bug reports and reproduction steps, test cases, real-world diagnostics (including `tailremote status`), or feature and design directions.

<br />

## Star History

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="https://tailremote.com/api/stars.svg?theme=dark" />
  <source media="(prefers-color-scheme: light)" srcset="https://tailremote.com/api/stars.svg?theme=light" />
  <img src="https://tailremote.com/api/stars.svg?theme=dark" width="900" alt="TailRemote GitHub Star History chart" />
</picture>
</div>

<br />

## Support

If TailRemote replaced a paid remote desktop subscription or saved you a headache, consider supporting ongoing development:

[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-Support%20TailRemote-FFDD00?style=for-the-badge&logo=buy-me-a-coffee&logoColor=000000)](https://buymeacoffee.com/lewisorton)

---

<div align="center">

<sub>
Licensed under <a href="LICENSE">AGPL-3.0</a> · <a href="SECURITY.md">Security</a> · <a href="THIRD_PARTY_LICENSES.md">Third-Party Licenses</a> · Not affiliated with Tailscale Inc.<br />
Built by <a href="https://lewiso.com/about">Lewis Orton</a> · <a href="https://x.com/mumblinglewis">X (@mumblinglewis)</a> · <a href="https://buymeacoffee.com/lewisorton">Support</a>
</sub>

</div>


</details>
