# Build and verify the Tailcat preview

Use a clean checkout of the **integrated** commit on Linux x86-64 with
Bash, Git, tar and Docker. Build reads HEAD and the lab reads the checkout.
Keep them at the same revision. Use the [combined image](../tests/lab/README.md)
for both stages. Build downloads Go modules inside Docker. The package
and archive checks run offline. The native launch check needs the desktop
image’s runtime libraries and a pseudo-terminal from `script`.

```sh
export LAB_IMAGE=phenome-tailremote-lab:combined
export WEB_IMAGE="$LAB_IMAGE"
link/release/build.sh
link/release/validate.sh
```

Both commands default to `~/devel/tailremote-releases/<full HEAD SHA>`
and accept an absolute output directory. Build requires a new directory.
Record the commit, image IDs, archive checksum and viewer file hashes.
Compare a second build in another directory, including dotfiles. Archive
order, owners and mtime are fixed. Rolling Arch packages can change bytes.

## Gates before publication

**Any failure blocks both artifacts.** Record results against the exact
package and staged Pages root. Keep the ordinary source test suites too.

1. Check the checksum, archive inventory, no-argument launcher on PATH,
   native CLI, grant flags in help and both startup guides, source links,
   notices and viewer assets including all five private scripts. Only production
   executables belong in the archive. Keep fixture keys, probes, private
   relay and simulated login in the lab. Both checks compare the complete
   Opus notice with THIRD_PARTY_LICENSES.md and the protocol copyrights
   with linux/protocols. Validation removes the Opus and wlr-data-control
   copyrights in separate trials from both copies and requires rejection
   after repacking.
2. Validation extracts the candidate and copies its viewer beside the
   binaries. It sets `LAB_RELEASE` and `LAB_GUARD=1` for separate isolated
   default, direct, relay and chooser runs. The first three exercise the
   legacy `host` and `tailremote-capture` pair. The chooser uses `tailremote`
   and `tailremote-host`. Sway with simulated login and Hyprland IPC covers
   neither actual Omarchy login nor the complete new sharing flow.
3. In a disposable Hyprland desktop with a real local login, run the
   extracted `./tailremote` and serve the exact staged viewer over HTTPS
   at the project path. Check wrong, expired and reused invitations, idle
   lock, loss of verification, no host service port and static-only Pages
   requests. Confirm display choice precedes capture, pinned access stays
   scoped and view-only input has no effect.
4. Require moving pictures and actual permitted input on direct and forced
   relay routes, including upgrade, fallback, switches and a stalled stream
   during lock. Check stale frames, held keys and delayed input. Exercise
   temporary creation, retry, resize, switching, removal and interrupted
   setup. Compare output inventories across disconnect, connection loss,
   lock, expiry and shutdown. Preserve unrelated and replacement displays.
   Check cleanup errors locally. Verify capture, control and lock on a
   disposable Omarchy session before claiming support.
5. On both routes check defaults, control only, each individual grant,
   clipboard with control and pinned full access. Attempt denied operations.
   Under load verify moving video and input, silent monitor capture and
   browser playback counters, exact independent clipboard contents and
   file hashes both ways. Exercise manual paste, offer expiry, progress,
   cancellation, lost replies, mute and newer edits across route changes.
   Check lock during direct loss, disconnect, expiry and process exits for
   revocation, cleanup of unfinished work and fresh pairing.
6. Exercise ordinary LAN and Tailscale sessions. Pair the published
   [first](https://github.com/phenome/tailremote/releases/tag/v0.1.0-tailcat.1)
   and [second](https://github.com/phenome/tailremote/releases/tag/v0.1.0-tailcat.2)
   launchers with the staged viewer and the new package with an older
   viewer. Check supported actions and missing capabilities. The rebuilt
   compatibility pair alone cannot establish compatibility with released bytes.

## Publish together after approval

Make the corresponding source revision public first. Use the new tag in
[version.sh](version.sh) and generated RELEASE.md as the prerelease body.
Leave both previous releases and tags intact. Upload only the tested tar.gz
and SHA256SUMS. Publish only the contents of viewer/ including .nojekyll
at the root of the orphan gh-pages branch. Keep the runtime JS, WASM and
web/ assets together at https://phenome.github.io/tailremote/.

Download the published files into fresh isolation. Verify the checksum,
source link, every static byte and the application/wasm response. Smoke-test
the downloaded package and published viewer together, then remove the test
environment. Keep the optional [public DERP smoke test](../README.md#public-derp-pairing-smoke-test)
separate. Never record private links, codes or session payloads.
