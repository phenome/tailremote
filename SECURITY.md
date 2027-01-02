# Security Policy

## Security Model

TailRemote is designed around peer-to-peer, end-to-end encrypted remote access:

- **Tailscale mode (default)**: All signaling and media run directly over your private Tailscale WireGuard tailnet via Tailscale Serve HTTPS (`7443`) and WebRTC DTLS/SRTP, with no third-party relay servers and no TailRemote account.
- **Direct Mode (LAN / VPN)**: Serves the web UI, authentication, and signaling over plain HTTP (no built-in TLS) using a host-generated access token, per-IP rate limiting, and `HttpOnly`/`SameSite` session cookies, with WebRTC DTLS/SRTP for media and data. Because HTTP authentication and WebRTC signaling are unencrypted, an active or passive attacker on an untrusted LAN can intercept the access token or session cookie, or perform a man-in-the-middle attack on signaling SDP (including DTLS fingerprints). Use Direct Mode only on a trusted private LAN or inside an encrypted VPN/mesh tunnel, and never expose the Direct Mode port to the public internet or untrusted networks.
- **Tailcat mode (this fork, Linux and macOS)**: A link opens the desktop from any network with the rights of a Direct Mode viewer. The link is the only credential: it holds the keys of an end-to-end encrypted tunnel and is new on every host start, unless the host runs with `--stable-link`. Signaling and files go through Tailcat's public relay, and media directly between both ends as WebRTC DTLS/SRTP. If no direct path opens, media goes through the relay too, inside the same encrypted tunnel, and the host's own helper ends the WebRTC session on that computer. Tailcat's relays and a public STUN server see IP addresses, but no content. The viewer page is served from `phenome.github.io`, so whoever controls that site controls its viewers. The host's Tailcat port only listens on loopback and only accepts its own helper. Viewers of a link do not get the host's permanent device ID or the hardware addresses of its network adapters, so a new link does not show them that it is the same computer that way. They cannot unlock a locked desktop either: Remote Unlock refuses them. In Direct Mode, the host announces that ID on the local network over mDNS.
- **Tail Assist (this fork, Windows)**: One program that makes a link for the person who helps, with the same tunnel, relay and viewer as Tailcat mode. Whoever has the link controls the computer, without a question on it. They can also read its clipboard, including what was copied before they came, and copy files in both directions, and nothing on the screen shows that. The link is new each time and never stored. One person can be connected at a time. Disconnect, or closing the window, ends the link and the session at once. Otherwise the link ends 5 minutes after a disconnect, or up to 40 seconds later if someone is connecting just then. Until the window closes or makes a new link, an ended link only answers whether it was ended or has expired, and leads to nothing on the computer. Admin prompts and the lock screen can neither be seen nor controlled through it.
- **Privileged input (Remote Unlock)**: On macOS, uses a minimal local-only `SMAppService` LaunchDaemon that accepts input only from the authenticated local host process for the active console user. In this fork's releases, this is any TailRemote that was ever signed with the fork's certificate, old versions with known flaws too, and no longer one exact build. The daemon also restarts as root into such a version if it is put in the place of the installed app. On Windows, runs via a `LocalSystem` Windows Service that launches the host in the active console session for Session 0, lock-screen capture, and SAS (`Ctrl+Alt+Del`) access, and requires a protected admin-only installation directory (such as the standard installer).

## Explicitly Out of Scope

The following are intentional design boundaries and are not treated as security vulnerabilities:

- **Tailnet peer trust**: In Tailscale mode, access control is delegated to Tailscale ACLs and node sharing. TailRemote is designed for unattended access and intentionally does not add per-session approval prompts or secondary account matching on top of Tailscale.
- **Direct Mode transport and short codes**: Direct Mode is for trusted LAN/VPN networks only (plain HTTP signaling with a 6-character code and per-source exponential backoff).
- **Authorized viewer actions**: Once a viewer is authorized to control the remote desktop, normal desktop actions (such as file uploads, clipboard sync, or triggering a host update) are expected behavior, not privilege escalation.
- **Personal file transfers**: Files transferred between your own devices intentionally omit forced Mark-of-the-Web or quarantine attributes.
- **Update checks, locale packs, and unsigned test builds**: Periodic update checks contact `https://updates.tailremote.com/latest.json`, or `https://github.com/phenome/tailremote/releases/latest/download/latest.json` on Linux and macOS in this fork, and non-English web UI locale packs are fetched on demand from `https://dl.tailremote.com` and cached locally (no analytics or user tracking). Tail Assist does not check for updates, and the page of a Tailcat link brings its languages itself. Self-built or unsigned development builds intentionally skip release signature pinning.
- **Unverified static/automated scans**: Reports must include a concrete, reproducible proof of concept against a running current release rather than unverified static-analysis or automated checklist output.

## Release Integrity & Privacy

- Official published releases on `github.com/LewisOrton/tailremote/releases` are built directly from public source on GitHub-hosted Actions runners and ship with SHA-256 checksums (`SHA256SUMS.txt`), GitHub build provenance attestations, and OS code signatures (Apple Developer ID signing and notarization on macOS; Authenticode EV on Windows when signing is configured; unsigned CI builds are for testing only).
- This fork's releases on `github.com/phenome/tailremote/releases` are built the same way, with the same checksums and attestations for the packages. The macOS app is signed with a certificate of this fork's own, which Apple does not know, and the Linux packages are not signed. `latest.json`, which tells installed hosts about an update and its checksum, is in the same release and has no attestation. The checksum therefore finds a broken download, but does not protect against someone who can publish releases there: updates rest on HTTPS and that GitHub account. A macOS app with the certificate also refuses an update without it, but the key is a secret of the same repository, for a job that signs what the build made. A build that somebody has tampered with would be signed too, and a DMG changed during the packaging would not be noticed.
- Tail Assist has its own pre-releases on the same page, tagged `tail-assist-v…`. They are built the same way, with a checksum and an attestation, but not signed, so Windows and the browser warn about them. The first one, 2.4.0, was built by hand and has no attestation. None is ever the latest release there, where installed hosts look for updates.
- TailRemote collects zero telemetry, analytics, or user data (aside from standard HTTPS requests to the addresses above for update checks and language packs). All video, audio, and input stays peer-to-peer on your own network, except in Tailcat mode, where it crosses the Internet, directly between both ends or encrypted through Tailcat's relay.

## Supported Versions

Security fixes are released for the latest version of TailRemote.

| Version | Supported |
| :--- | :--- |
| Latest release | Yes |
| Older releases | No (please update to the latest release) |

## Crash Dump & Diagnostic Privacy

- **Do not attach `.dmp` process/memory dumps or public cloud-drive dump links to public GitHub issues**, as memory dumps may contain private paths, clipboard contents, or session data.
- For public bug reports, share only redacted `tailremote status` output, `Copy for AI` diagnostics, or plain-text stack traces.
- If a raw crash dump is requested for investigation, send it privately to **`hello@lewiso.com`** (prefer minimal thread/stack minidumps over full memory dumps). Dumps are deleted immediately after investigation.

## Reporting a Vulnerability

**Please do not report security vulnerabilities through public GitHub issues.**

Instead, use **[GitHub Private Vulnerability Reporting (Security Advisories)](https://github.com/LewisOrton/tailremote/security/advisories/new)** to send a private report directly to Lewis Orton.

Please include:
- A clear description of the vulnerability and potential impact
- Steps to reproduce or a minimal proof of concept
- Affected platform (macOS, Windows, Linux / Omarchy, or Web viewer) and TailRemote version

I aim to acknowledge reports within 48 hours and coordinate a fix before public disclosure.

## Security Acknowledgments

Thanks to the following community members for responsibly reporting security improvements:

- **v2.3.0**: @ATTILA-KRB, @BenjaminJornet, @gavinmcfall, @imateusdev, @Laertees, @Liam-G, @sancri430-dev, @stilwellj1983, @sudoBrandino
