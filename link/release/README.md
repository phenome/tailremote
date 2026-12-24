# Build the Tailcat preview

Run from a clean checkout of the desired commit on Linux x86-64 with Bash,
Git, tar and Docker. The build exports committed source from HEAD. The lab
reads the checkout. Keep both at the same revision throughout validation.

```sh
link/release/build.sh
link/release/validate.sh
```

Both default to `~/devel/tailremote-releases/<full HEAD SHA>`. Each accepts
an absolute directory argument. Build requires a new directory. To compare
rebuilds, use a second directory and compare the archive and all viewer
files, including dotfiles. The build fixes archive order, owners and mtime
and uses the Go module checksums. Reuse the same Docker images for byte
comparisons. Local preview image IDs are

- phenome-tailremote-web:local — `sha256:647210d3d53b736dbcbf7f03b039aae2fa966fa6258e513ad1cb5aff77109612`
- phenome-tailremote-lab:6e6d — `sha256:41a3d40608ac023fb9be47732a3ded07f856fa99464ce5b3138eae0e5dcfdfb2`

For a fresh environment, build the [combined image](../tests/lab/README.md)
and export both WEB_IMAGE and LAB_IMAGE with its tag. Rolling Arch packages
may produce different bytes. Build downloads Go dependencies in Docker.
Only the production capture target is packaged. The guard simulation, TLS
keys, probe and private relay stay in the [disposable lab](../tests/lab/README.md).

Validation checks the archive and viewer, unpacks the archive and copies
the candidate viewer next to the two binaries. With LAB_RELEASE pointing
there and LAB_GUARD=1 it runs the default lab, tests/direct.cjs and
tests/relay.cjs, each in a fresh isolated network. Chromium loads the exact
project URL with private DNS and TLS. Record the commit, checksums and each
result before publishing. **Any failure blocks both artifacts.** Check
actual Omarchy login, capture, control and lock in a disposable graphical
session separately. The Sway simulation cannot establish these.

After approval, make the exact source revision public first. Use the generated
RELEASE.md as the prerelease body for the tag in [version.sh](version.sh).
Upload only the tar.gz and SHA256SUMS. Publish only the contents of viewer/ including
.nojekyll at the root of an orphan gh-pages branch. Verify the downloaded
checksum, all static bytes, source link and application/wasm response at
https://phenome.github.io/tailremote/. Keep the optional
[public DERP smoke test](../README.md#public-derp-pairing-smoke-test) separate.
