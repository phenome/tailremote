#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"

fail() {
    echo "Error: $*" >&2
    exit 1
}

# Without an argument, this builds, signs and packages. The release workflow builds on one machine,
# and on another runs "sign" while the key is there, and "package" when it is gone.
stage=${1:-all}
[[ "$stage" == all || "$stage" == sign || "$stage" == package ]] || fail "unknown stage: $stage"

# The SHA-1 fingerprint of this fork's own certificate, in capitals and without colons.
# make-certificate.sh prints it. docs/DEVELOPMENT.md says what a change means for users.
own_certificate=617B28881C168ECDB17E2BB7A8D6AE9D56228D0D

# Without an Apple Developer ID, macOS blocks the first start of a downloaded copy.
# MACOS_SIGNING=self-signed uses the fork's own certificate, so that macOS can keep the
# permissions after an update. With MACOS_SIGNING=adhoc it asks for all of them again every time.
if [[ $stage != package ]]; then
notarize=1
if [[ "${MACOS_SIGNING:-}" == adhoc ]]; then
    notarize=0
    SIGN_IDENTITY=-
elif [[ "${MACOS_SIGNING:-}" == self-signed ]]; then
    notarize=0
    [[ "$own_certificate" =~ ^[0-9A-F]{40}$ ]] || fail "own_certificate in macos/release.sh is not a SHA-1 fingerprint (got: ${own_certificate}). Set it to the one of the fork's certificate."
    # Without -v, as macOS does not trust a self-signed certificate. codesign uses it all the same.
    identities=$(security find-identity -p codesigning 2>&1) || fail "failed to query codesigning identities from keychain"
    grep -q '"' <<<"$identities" || fail "the keychain has no code signing certificate with its private key"
    own_identity=$(grep -m 1 -F " ${own_certificate} " <<<"$identities") || fail "the certificate in the keychain is not the expected one, ${own_certificate}: ${identities}"
    [[ "$own_identity" != *CERT_EXPIRED* ]] || fail "the certificate ${own_certificate} has expired or is not valid yet"
    SIGN_IDENTITY=$own_certificate
elif [[ -z "${NOTARY_PROFILE:-}" ]]; then
    fail "NOTARY_PROFILE is required for official macOS releases. Store credentials with 'xcrun notarytool store-credentials <profile> --apple-id <email> --team-id <TEAM_ID> --password <app-specific-password>' and pass NOTARY_PROFILE=<profile>."
fi

if [[ $notarize == 1 ]]; then
identities=$(security find-identity -v -p codesigning 2>&1) || fail "failed to query codesigning identities from keychain"

if [[ -z "${SIGN_IDENTITY:-}" ]]; then
    if [[ -n "${APPLE_TEAM_ID:-}" ]]; then
        SIGN_IDENTITY=$(awk -F'"' -v tid="(${APPLE_TEAM_ID})" '$2 ~ /^Developer ID Application:/ && index($2, tid) == length($2) - length(tid) + 1 {print $2; exit}' <<<"$identities")
    else
        SIGN_IDENTITY=$(awk -F'"' '$2 ~ /^Developer ID Application:/ {print $2; exit}' <<<"$identities")
    fi
fi

[[ -n "${SIGN_IDENTITY:-}" ]] || fail "no matching 'Developer ID Application' certificate found in keychain${APPLE_TEAM_ID:+ for team ${APPLE_TEAM_ID}}"
[[ "$SIGN_IDENTITY" == "Developer ID Application:"* ]] || fail "SIGN_IDENTITY must be a 'Developer ID Application:' identity (got: ${SIGN_IDENTITY})"
if [[ -n "${APPLE_TEAM_ID:-}" && "$SIGN_IDENTITY" != *"(${APPLE_TEAM_ID})" ]]; then
    fail "SIGN_IDENTITY '${SIGN_IDENTITY}' does not match APPLE_TEAM_ID '${APPLE_TEAM_ID}'"
fi
grep -Fq -- "\"${SIGN_IDENTITY}\"" <<<"$identities" || fail "SIGN_IDENTITY '${SIGN_IDENTITY}' was not found in valid codesigning identities"

export HARDENED_RUNTIME=1
fi
export SIGN_IDENTITY
fi

arch=${ARCH:-$(uname -m)}
dist="$PWD/dist"
mkdir -p "$dist"

if [[ $stage == all ]]; then
    ../tailrtc/scripts/build_mbedtls_min.sh
    TAILREMOTE_UI_TEST=0 ./build.sh
elif [[ $stage == sign ]]; then
    ./build.sh --sign-only
fi
app="$PWD/.build/TailRemote.app"
version=$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" "$app/Contents/Info.plist")
base="TailRemote-${version}-${arch}"
zip_path="$dist/${base}.zip"
tar_xz_path="$dist/${base}.tar.xz"
dmg_path="$dist/${base}.dmg"
staging="$dist/.dmg-staging"

package_tar_xz() {
    rm -f "$tar_xz_path"
    if ! command -v xz >/dev/null 2>&1; then
        return 0
    fi
    COPYFILE_DISABLE=1 tar -C "$(dirname "$app")" -cf - "$(basename "$app")" \
        | xz --arm64 --lzma2=preset=9e,lc=2,lp=2 > "$tar_xz_path"
}

verify_codesign_metadata() {
    local target="$1"
    local require_runtime="$2"
    local meta
    meta=$(codesign -dv --verbose=2 "$target" 2>&1) || fail "codesign metadata inspection failed for $target"
    grep -q '^Authority=Developer ID Application:' <<<"$meta" || fail "$target is not signed with Developer ID Application"
    if grep -q '^Signature=adhoc$' <<<"$meta"; then
        fail "$target has an ad-hoc signature"
    fi
    grep -q '^Timestamp=' <<<"$meta" || fail "$target is missing a secure timestamp"
    if [[ "$require_runtime" == "1" ]]; then
        grep -Eq '^CodeDirectory .*flags=.*\(runtime\)' <<<"$meta" || fail "$target is missing hardened runtime"
    fi
    if [[ -n "${APPLE_TEAM_ID:-}" ]]; then
        grep -Fxq "TeamIdentifier=${APPLE_TEAM_ID}" <<<"$meta" || fail "$target TeamIdentifier does not match APPLE_TEAM_ID=${APPLE_TEAM_ID}"
    else
        grep -Eq '^TeamIdentifier=[A-Z0-9]{10}$' <<<"$meta" || fail "$target is missing a valid TeamIdentifier"
    fi
}

verify_own_requirement() { # file, identifier
    local wanted requirement meta
    wanted="identifier \"$2\" and certificate leaf = H\"$(tr A-F a-f <<<"$own_certificate")\""
    requirement=$(codesign -d -r- "$1" 2>/dev/null) || fail "cannot read the signature of $1"
    [[ "$requirement" == "designated => $wanted" ]] || fail "$1 has another designated requirement than '${wanted}': ${requirement}"
    # --verify alone accepts a signature that does not meet its own requirement.
    codesign --verify --deep --strict -R="$wanted" "$1" || fail "$1 is not signed with the certificate ${own_certificate}"
    meta=$(codesign -dv --verbose=2 "$1" 2>&1) || fail "cannot read the signature of $1"
    grep -Eq '^CodeDirectory .*flags=.*\(runtime\)' <<<"$meta" || fail "$1 is missing hardened runtime"
}
# Also before packaging: other programs have run since the signing.
if [[ "${MACOS_SIGNING:-}" == self-signed ]]; then
    verify_own_requirement "$app" com.phenome.tailremote
    verify_own_requirement "$app/Contents/Helpers/tailremote-tailcat" tailremote-tailcat
elif [[ $stage == package && "${MACOS_SIGNING:-}" != adhoc ]]; then
    codesign --verify --deep --strict "$app"
    verify_codesign_metadata "$app" 1
fi

if [[ $stage != package ]]; then
rm -f "$zip_path" "$tar_xz_path" "$dmg_path"
rm -rf "$staging"
mkdir -p "$staging"
cp -R "$app" "$staging/TailRemote.app"
ln -s /Applications "$staging/Applications"

hdiutil create -volname "TailRemote" -srcfolder "$staging" -fs HFS+ -fsargs "-c c=64,a=16,e=16" -layout NONE -ov -format ULMO "$dmg_path" >/dev/null
rm -rf "$staging"
if [[ "$arch" == "arm64" ]]; then
    python3 repack-dmg.py "$dmg_path" "$app/Contents/MacOS/TailRemote"
fi

if [[ $notarize == 1 ]]; then
codesign --force --sign "$SIGN_IDENTITY" --timestamp "$dmg_path"

echo "Submitting $dmg_path for Apple notarization (profile: $NOTARY_PROFILE)..."
xcrun notarytool submit "$dmg_path" --keychain-profile "$NOTARY_PROFILE" ${NOTARY_KEYCHAIN:+--keychain "$NOTARY_KEYCHAIN"} --wait
xcrun stapler staple "$dmg_path"
xcrun stapler staple "$app"

codesign --verify --deep --strict "$app"
verify_codesign_metadata "$app" 1
xcrun stapler validate "$app"
spctl -a -t exec -vvv "$app"

codesign --verify --strict "$dmg_path"
verify_codesign_metadata "$dmg_path" 0
xcrun stapler validate "$dmg_path"
spctl -a -t open --context context:primary-signature -vvv "$dmg_path"
echo "Notarized and verified: $dmg_path"
else
echo "Signed (${MACOS_SIGNING}), not notarized: $dmg_path"
fi
fi
[[ $stage != sign ]] || exit 0

ditto -c -k --norsrc --noextattr --keepParent "$app" "$zip_path"
python3 repack-zip.py "$zip_path"
unzip -t "$zip_path"
package_tar_xz

echo "Packages:"
if [[ -f "$tar_xz_path" ]]; then
    ls -lh "$dmg_path" "$zip_path" "$tar_xz_path"
else
    ls -lh "$dmg_path" "$zip_path"
fi

bin_bytes=$(stat -f%z "$app/Contents/MacOS/TailRemote")
web_bytes=$(find "$app/Contents/Resources/Web" -type f -exec stat -f%z {} + | awk '{s+=$1} END {print s+0}')
dmg_bytes=$(stat -f%z "$dmg_path")
xz_bytes=0
if [[ -f "$tar_xz_path" ]]; then
    xz_bytes=$(stat -f%z "$tar_xz_path")
fi
awk -v bin="$bin_bytes" -v web="$web_bytes" -v dmg="$dmg_bytes" -v xz="$xz_bytes" 'BEGIN {
    printf "Size ledger (macOS):\n"
    printf "  Binary:             %d B (%.1f KB)\n", bin, bin/1000
    printf "  Web assets:         %d B (%.1f KB)\n", web, web/1000
    printf "  Installer (.dmg):   %d B (%.1f KB)\n", dmg, dmg/1000
    if (xz > 0) printf "  Updater (.tar.xz):  %d B (%.1f KB)\n", xz, xz/1000
}'
