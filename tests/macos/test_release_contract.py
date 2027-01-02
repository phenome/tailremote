import hashlib
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
RELEASE_SH = REPO_ROOT / "macos" / "release.sh"
BUILD_SH = REPO_ROOT / "macos" / "build.sh"
RELEASE_YML = REPO_ROOT / ".github" / "workflows" / "release.yml"
TEAM_ID = "ABCDE12345"
DEV_ID = f"Developer ID Application: TailRemote Test ({TEAM_ID})"
OWN_CERT = "0123456789ABCDEF0123456789ABCDEF01234567"
OTHER_CERT = OWN_CERT[::-1]


def _write_exe(path: Path, content: str) -> None:
    path.write_text(textwrap.dedent(content).lstrip("\n"), encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def _extract_step_block(yml: str, step_name: str) -> str:
    marker = f"      - name: {step_name}\n"
    start = yml.index(marker)
    rest = yml[start + len(marker) :]
    end = len(rest)
    for idx, line in enumerate(rest.splitlines(keepends=True)):
        if line.startswith("      - ") or (line.startswith("  ") and not line.startswith("    ")):
            end = sum(len(l) for l in rest.splitlines(keepends=True)[:idx])
            break
    return rest[:end]


def _extract_step_run(yml: str, step_name: str) -> str:
    block = _extract_step_block(yml, step_name)
    lines = block.splitlines()
    for i, line in enumerate(lines):
        if line.strip() == "run: |":
            body = []
            for sub in lines[i + 1 :]:
                if sub and not sub.startswith("          "):
                    break
                body.append(sub[10:] if sub.startswith("          ") else "")
            return "\n".join(body)
    raise AssertionError(f"Could not find 'run: |' in step {step_name!r}")


def _jobs(yml: str) -> dict[str, str]:
    parts = re.split(r"(?m)^  ([\w-]+):\n", yml[yml.index("\njobs:\n") :])
    return dict(zip(parts[1::2], parts[2::2]))


class MacOSReleaseContractTest(unittest.TestCase):
    def _run_release(
        self,
        env_overrides: dict[str, str | None],
        stub_env: dict[str, str] | None = None,
        own_certificate: str | None = None,
        stages: tuple[str, ...] = (),
        last_stage_env: dict[str, str] | None = None,
    ):
        with tempfile.TemporaryDirectory(prefix="tailremote-release-test-") as tmp:
            root = Path(tmp)
            macos_dir = root / "macos"
            pkg_dir = macos_dir / "Packaging"
            scripts_dir = root / "tailrtc" / "scripts"
            stub_bin = root / "stub-bin"
            for d in (pkg_dir, scripts_dir, stub_bin):
                d.mkdir(parents=True, exist_ok=True)

            script = RELEASE_SH.read_text(encoding="utf-8")
            if own_certificate is not None:
                script, count = re.subn(r"(?m)^own_certificate=.*$", f"own_certificate={own_certificate}", script)
                self.assertEqual(count, 1)
            _write_exe(macos_dir / "release.sh", script)
            shutil.copy2(REPO_ROOT / "macos" / "Packaging" / "Info.plist", pkg_dir / "Info.plist")

            log_file = root / "calls.log"
            for helper in ("repack-dmg.py", "repack-zip.py"):
                (macos_dir / helper).write_text("pass\n", encoding="utf-8")
            _write_exe(stub_bin / "unzip", "#!/bin/bash\nexit 0\n")
            _write_exe(
                scripts_dir / "build_mbedtls_min.sh",
                f"""
                #!/bin/bash
                echo "build_mbedtls_min" >> "{log_file}"
                """,
            )
            _write_exe(
                macos_dir / "build.sh",
                f"""
                #!/bin/bash
                set -euo pipefail
                echo "build.sh$([[ $# == 0 ]] || echo " $*") SIGN_IDENTITY=${{SIGN_IDENTITY:-}} HARDENED_RUNTIME=${{HARDENED_RUNTIME:-}}" >> "{log_file}"
                app="$PWD/.build/TailRemote.app"
                mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources/Web"
                cp Packaging/Info.plist "$app/Contents/"
                printf 'binary' > "$app/Contents/MacOS/TailRemote"
                printf '<html></html>' > "$app/Contents/Resources/Web/index.html"
                """,
            )
            _write_exe(
                stub_bin / "security",
                """
                #!/bin/bash
                [[ "${STUB_SECURITY_FAIL:-0}" == "1" ]] && exit 1
                printf '%s\n' "${STUB_IDENTITIES:-}"
                """,
            )
            _write_exe(
                stub_bin / "hdiutil",
                """
                #!/bin/bash
                printf 'dmg' > "${@: -1}"
                """,
            )
            _write_exe(
                stub_bin / "ditto",
                """
                #!/bin/bash
                printf 'zip' > "${@: -1}"
                """,
            )
            _write_exe(
                stub_bin / "xz",
                """
                #!/bin/bash
                cat >/dev/null
                printf 'xz'
                """,
            )
            _write_exe(
                stub_bin / "codesign",
                f"""
                #!/bin/bash
                echo "codesign $*" >> "{log_file}"
                target="${{@: -1}}"
                is_dmg=0
                [[ "$target" == *.dmg ]] && is_dmg=1
                if [[ "$1" == "--verify" ]]; then
                    [[ "${{STUB_OTHER_CERTIFICATE:-0}}" == "1" && " $*" == *" -R="* ]] && exit 1
                    [[ "$is_dmg" == "0" && "${{STUB_CODESIGN_VERIFY_APP_FAIL:-0}}" == "1" ]] && exit 1
                    [[ "$is_dmg" == "1" && "${{STUB_CODESIGN_VERIFY_DMG_FAIL:-0}}" == "1" ]] && exit 1
                    exit 0
                fi
                if [[ "$1" == "-d" ]]; then
                    id=com.phenome.tailremote
                    [[ "$target" == */tailremote-tailcat ]] && id=tailremote-tailcat
                    [[ "$id" == "${{STUB_CDHASH_ID:-}}" ]] && {{ echo '# designated => cdhash H"00"'; exit 0; }}
                    echo "designated => identifier \\"$id\\" and certificate leaf = H\\"{OWN_CERT.lower()}\\""
                    exit 0
                fi
                if [[ "$1" == "-dv" ]]; then
                    if [[ "$is_dmg" == "1" && -n "${{STUB_CODESIGN_DMG_META:-}}" ]]; then
                        printf '%s\n' "${{STUB_CODESIGN_DMG_META}}" >&2
                    else
                        printf '%s\n' "${{STUB_CODESIGN_META:-}}" >&2
                    fi
                    exit 0
                fi
                exit 0
                """,
            )
            _write_exe(
                stub_bin / "xcrun",
                f"""
                #!/bin/bash
                echo "xcrun $*" >> "{log_file}"
                target="${{@: -1}}"
                is_dmg=0
                [[ "$target" == *.dmg ]] && is_dmg=1
                if [[ "$1" == "notarytool" && "${{STUB_NOTARY_FAIL:-0}}" == "1" ]]; then
                    exit 1
                fi
                if [[ "$1" == "stapler" && "$2" == "staple" ]]; then
                    [[ "$is_dmg" == "0" && "${{STUB_STAPLE_APP_FAIL:-0}}" == "1" ]] && exit 1
                    [[ "$is_dmg" == "1" && "${{STUB_STAPLE_DMG_FAIL:-0}}" == "1" ]] && exit 1
                fi
                if [[ "$1" == "stapler" && "$2" == "validate" ]]; then
                    [[ "$is_dmg" == "0" && "${{STUB_VALIDATE_APP_FAIL:-0}}" == "1" ]] && exit 1
                    [[ "$is_dmg" == "1" && "${{STUB_VALIDATE_DMG_FAIL:-0}}" == "1" ]] && exit 1
                fi
                exit 0
                """,
            )
            _write_exe(
                stub_bin / "spctl",
                f"""
                #!/bin/bash
                echo "spctl $*" >> "{log_file}"
                if [[ "${{@: -1}}" == *.dmg ]]; then
                    [[ "${{STUB_SPCTL_DMG_FAIL:-0}}" == "1" ]] && exit 1
                else
                    [[ "${{STUB_SPCTL_APP_FAIL:-0}}" == "1" ]] && exit 1
                fi
                exit 0
                """,
            )

            default_meta = "\n".join(
                [
                    "CodeDirectory v=20500 size=100 flags=0x10000(runtime) hashes=1+2",
                    f"Authority={DEV_ID}",
                    "Timestamp=Dec 15, 2026 at 00:00:00",
                    f"TeamIdentifier={TEAM_ID}",
                ]
            )
            env = {
                "PATH": f"{stub_bin}:/usr/bin:/bin:/usr/sbin:/sbin",
                "ARCH": "arm64",
                "NOTARY_PROFILE": "tailremote-ci",
                "APPLE_TEAM_ID": TEAM_ID,
                "STUB_IDENTITIES": f'  1) 0123456789ABCDEF "{DEV_ID}"\n     1 valid identities found',
                "STUB_CODESIGN_META": default_meta,
            }
            if stub_env:
                env.update(stub_env)
            for k, v in env_overrides.items():
                if v is None:
                    env.pop(k, None)
                else:
                    env[k] = v

            runs = [[stage] for stage in stages] or [[]]
            for args in runs:
                if args is runs[-1]:
                    env.update(last_stage_env or {})
                proc = subprocess.run(
                    ["bash", str(macos_dir / "release.sh"), *args],
                    cwd=macos_dir,
                    env=env,
                    capture_output=True,
                    text=True,
                    check=False,
                )
                if proc.returncode != 0:
                    break
            calls = log_file.read_text(encoding="utf-8") if log_file.exists() else ""
            dist_files = sorted(p.name for p in (macos_dir / "dist").glob("*")) if (macos_dir / "dist").exists() else []
            return proc, calls, dist_files

    def test_succeeds_when_signed_notarized_and_verified(self):
        proc, calls, dist_files = self._run_release({})
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn(f"SIGN_IDENTITY={DEV_ID} HARDENED_RUNTIME=1", calls)
        self.assertIn("xcrun notarytool submit", calls)
        self.assertIn("xcrun stapler validate", calls)
        self.assertIn("spctl -a -t exec -vvv", calls)
        self.assertIn("spctl -a -t open --context context:primary-signature -vvv", calls)
        self.assertTrue(any(f.endswith(".dmg") for f in dist_files))
        self.assertTrue(any(f.endswith(".zip") for f in dist_files))
        self.assertTrue(any(f.endswith(".tar.xz") for f in dist_files))

    def test_adhoc_packages_without_credentials(self):
        proc, calls, dist_files = self._run_release(
            {"MACOS_SIGNING": "adhoc", "NOTARY_PROFILE": None, "APPLE_TEAM_ID": None}, {"STUB_SECURITY_FAIL": "1"}
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("build.sh SIGN_IDENTITY=- HARDENED_RUNTIME=\n", calls)
        self.assertNotIn("xcrun", calls)
        self.assertEqual(len([f for f in dist_files if f.endswith((".dmg", ".zip", ".tar.xz"))]), 3)

    def _run_self_signed(self, identities: str, own_certificate: str = OWN_CERT, stages=(), last_stage_env=None, **stub_env: str):
        return self._run_release(
            {"MACOS_SIGNING": "self-signed", "NOTARY_PROFILE": None, "APPLE_TEAM_ID": None},
            {"STUB_IDENTITIES": identities, **stub_env},
            own_certificate,
            stages,
            last_stage_env,
        )

    def test_self_signed_packages_only_with_the_expected_certificate(self):
        def identity(sha1: str, status: str = "CSSMERR_TP_NOT_TRUSTED") -> str:
            return f'  1) {sha1} "TailRemote fork (phenome)" ({status})'

        proc, calls, dist_files = self._run_self_signed(identity(OWN_CERT))
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn(f"build.sh SIGN_IDENTITY={OWN_CERT} HARDENED_RUNTIME=\n", calls)
        self.assertNotIn("xcrun", calls)
        self.assertEqual(len([f for f in dist_files if f.endswith((".dmg", ".zip", ".tar.xz"))]), 3)

        for identities, own_certificate, stub_env, message in [
            (identity(OWN_CERT), "NOT-SET-YET", {}, "is not a SHA-1 fingerprint"),
            (identity(OWN_CERT), "", {}, "is not a SHA-1 fingerprint"),
            ("     0 identities found", OWN_CERT, {}, "no code signing certificate with its private key"),
            (identity(OTHER_CERT), OWN_CERT, {}, "is not the expected one"),
            (identity(OWN_CERT, "CSSMERR_TP_CERT_EXPIRED"), OWN_CERT, {}, "has expired or is not valid yet"),
            ("", OWN_CERT, {"STUB_SECURITY_FAIL": "1"}, "failed to query codesigning identities"),
        ]:
            with self.subTest(message=message, own_certificate=own_certificate):
                proc, calls, _ = self._run_self_signed(identities, own_certificate, **stub_env)
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn(message, proc.stderr)
                self.assertEqual(calls, "")

        for stub_env, message in [
            ({"STUB_CDHASH_ID": "com.phenome.tailremote"}, "has another designated requirement"),
            ({"STUB_CDHASH_ID": "tailremote-tailcat"}, "has another designated requirement"),
            ({"STUB_OTHER_CERTIFICATE": "1"}, "is not signed with the certificate"),
            ({"STUB_CODESIGN_META": "CodeDirectory v=20400 size=100 flags=0x0(none) hashes=1+2"}, "is missing hardened runtime"),
        ]:
            with self.subTest(stub_env=stub_env):
                proc, _, dist_files = self._run_self_signed(identity(OWN_CERT), **stub_env)
                self.assertNotEqual(proc.returncode, 0)
                self.assertIn(message, proc.stderr)
                self.assertEqual(dist_files, [])

    def test_sign_and_package_stages(self):
        identity = f'  1) {OWN_CERT} "TailRemote fork (phenome)" (CSSMERR_TP_NOT_TRUSTED)'
        no_key = {"STUB_SECURITY_FAIL": "1"}  # the keychain is gone

        proc, calls, dist_files = self._run_self_signed(identity, stages=("sign",))
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual([f[-4:] for f in dist_files if not f.startswith(".")], [".dmg"])
        self.assertIn(f"build.sh --sign-only SIGN_IDENTITY={OWN_CERT}", calls)
        self.assertNotIn("build_mbedtls_min", calls)

        proc, calls, dist_files = self._run_self_signed(identity, stages=("sign", "package"), last_stage_env=no_key)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(calls.count("build.sh"), 1)
        self.assertEqual(len([f for f in dist_files if f.endswith((".dmg", ".zip", ".tar.xz"))]), 3)

        # Something has changed the app after the signing.
        changed = {**no_key, "STUB_OTHER_CERTIFICATE": "1"}
        proc, _, dist_files = self._run_self_signed(identity, stages=("sign", "package"), last_stage_env=changed)
        self.assertNotEqual(proc.returncode, 0)
        self.assertEqual([f for f in dist_files if f.endswith((".zip", ".tar.xz"))], [])

        developer_id = {"MACOS_SIGNING": "developer-id", "NOTARY_KEYCHAIN": "/tmp/build.keychain-db"}
        proc, calls, dist_files = self._run_release(developer_id, stages=("sign", "package"), last_stage_env=no_key)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertRegex(calls, r"notarytool submit \S+ --keychain-profile tailremote-ci --keychain /tmp/build.keychain-db --wait")
        self.assertEqual(len([f for f in dist_files if f.endswith((".dmg", ".zip", ".tar.xz"))]), 3)
        changed = {**no_key, "STUB_CODESIGN_VERIFY_APP_FAIL": "1"}
        proc, _, dist_files = self._run_release(developer_id, stages=("sign", "package"), last_stage_env=changed)
        self.assertNotEqual(proc.returncode, 0)
        self.assertEqual([f for f in dist_files if f.endswith((".zip", ".tar.xz"))], [])

        proc, calls, _ = self._run_release({"MACOS_SIGNING": "adhoc"}, stages=("signed",))
        self.assertNotEqual(proc.returncode, 0)
        self.assertEqual(calls, "")

    def test_build_script_signs_the_app_and_the_helper(self):
        for signing, identity in (("self-signed", OWN_CERT), ("adhoc", "-")):
            with self.subTest(signing=signing), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp).resolve()
                shutil.copy2(BUILD_SH, root / "build.sh")
                app = root / ".build" / "TailRemote.app"
                app.mkdir(parents=True)
                (root / "bin").mkdir()
                _write_exe(root / "bin" / "codesign", f'#!/bin/bash\n[[ "$1" == --verify ]] || echo "$*" >> "{root}/calls"\n')
                proc = subprocess.run(
                    ["/bin/bash", str(root / "build.sh"), "--sign-only"],
                    env={"PATH": f"{root}/bin:/usr/bin:/bin", "MACOS_SIGNING": signing, "SIGN_IDENTITY": identity},
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(proc.returncode, 0, proc.stderr)
                wanted = []
                # The helper first, as the app's signature covers it.
                for target, name in ((f"{app}/Contents/Helpers/tailremote-tailcat", "tailremote-tailcat"), (app, "com.phenome.tailremote")):
                    own = f'--options runtime --identifier {name} -r=designated => identifier "{name}" and certificate leaf = H"{OWN_CERT}" '
                    finder = "--entitlements Packaging/TailRemote.entitlements " if target == app else ""
                    wanted.append(f"--force --sign {identity} --timestamp=none {finder}{own if signing == 'self-signed' else ''}{target}")
                self.assertEqual((root / "calls").read_text().splitlines(), wanted)

    def test_only_the_signing_job_gets_the_secrets_and_only_trusted_tools_see_them(self):
        yml = RELEASE_YML.read_text(encoding="utf-8")
        self.assertRegex(yml, r"(?s)\n      macos_signing:\n.*?\n        default: self-signed\n")
        jobs = _jobs(yml)
        secret = re.compile(r"secrets\.(MACOS|APPLE)_")
        self.assertEqual([name for name, text in jobs.items() if secret.search(text)], ["sign-macos"])
        self.assertEqual([name for name, text in jobs.items() if "environment:" in text], ["sign-macos"])
        self.assertNotIn("secrets.", jobs["build-macos"])
        self.assertIn("sign-macos", re.search(r"needs: (.*)", jobs["publish"])[1])

        job = jobs["sign-macos"]
        self.assertIn("    environment: macos-signing\n", job)
        steps = re.split(r"(?m)^      - ", job)[1:]
        names = [step.splitlines()[0].removeprefix("name: ") for step in steps]
        deleted = names.index("Delete the signing keychain")
        self.assertIn("if: always() && inputs.macos_signing != 'adhoc'\n", steps[deleted])
        self.assertEqual(
            [re.sub(r"@.*", "", name) for name in names[:deleted]],
            [
                "uses: actions/checkout",
                "uses: actions/download-artifact",
                "Unpack the app of build-macos",
                "Import macOS signing certificate",
                "Store Apple notarytool profile",
                "Sign macOS app and make the DMG",
            ],
        )
        for step in steps[:deleted]:
            self.assertNotRegex(step, r"\b(brew|pip3?|npm|npx|node)\b|Contents/MacOS")
        for step in steps[deleted:]:
            self.assertNotRegex(step, secret)

        sign = steps[names.index("Sign macOS app and make the DMG")]
        self.assertIn("export PATH=/usr/bin:/bin:/usr/sbin:/sbin", sign)
        self.assertIn("APPLE_TEAM_ID: ${{ secrets.APPLE_TEAM_ID }}", sign)
        self.assertIn("set -o pipefail\n", sign)
        for step in (sign, steps[names.index("Package macOS app")]):
            self.assertIn("MACOS_SIGNING: ${{ inputs.macos_signing }}", step)

    @unittest.skipUnless(sys.platform == "darwin", "shasum and bsdtar")
    def test_signing_job_takes_only_the_app_of_the_build_job(self):
        run = _extract_step_run(RELEASE_YML.read_text(encoding="utf-8"), "Unpack the app of build-macos")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "TailRemote.app").mkdir()
            (root / "TailRemote.app" / "tool").write_text("new")
            (root / "TailRemote.app" / "tool").chmod(0o755)
            (root / "TailRemote.app" / "link").symlink_to("tool")
            (root / "release.sh").write_text("foreign")
            subprocess.run(
                ["tar", "-C", tmp, "-cf", f"{tmp}/TailRemote.app.tar", "TailRemote.app", "release.sh"], check=True
            )
            digest = hashlib.sha256((root / "TailRemote.app.tar").read_bytes()).hexdigest()
            for given, works in ((digest, True), ("", False), ("0" * 64, False)):
                with self.subTest(given=given):
                    work = root / f"work-{given[:4]}"
                    work.mkdir()
                    proc = subprocess.run(
                        ["bash", "-e", "-c", run],
                        cwd=work,
                        env={"PATH": "/usr/bin:/bin", "RUNNER_TEMP": tmp, "APP_SHA256": given},
                        capture_output=True,
                        text=True,
                        check=False,
                    )
                    self.assertEqual(proc.returncode == 0, works, proc.stderr)
                    unpacked = sorted(p.name for p in (work / "macos" / ".build").glob("*")) if works else []
                    self.assertEqual(unpacked, ["TailRemote.app"] if works else [])
                    if works:
                        self.assertTrue((work / "macos/.build/TailRemote.app/link").is_symlink())
                        self.assertEqual((work / "macos/.build/TailRemote.app/tool").stat().st_mode & 0o777, 0o755)
                    else:
                        self.assertIn("::error::This is not the app which build-macos made.", proc.stdout)
                        self.assertEqual(list(work.iterdir()), [])

    def test_signing_step_says_why_the_dmg_must_not_be_repacked(self):
        run = _extract_step_run(RELEASE_YML.read_text(encoding="utf-8"), "Sign macOS app and make the DMG")
        repacks = "::error::repack-dmg.py repacks this DMG"
        for release, code, message in (
            ("echo 'Kept the DMG of hdiutil: ...'", 0, None),
            ("echo 'Repacked DMG: 2 -> 1 bytes'", 1, repacks),
            ("echo \"FileNotFoundError: [Errno 2] No such file or directory: 'xz'\" >&2; exit 1", 1, repacks),
            ("echo 'Error: another one' >&2; exit 3", 3, None),
        ):
            with self.subTest(release=release), tempfile.TemporaryDirectory() as tmp:
                (Path(tmp) / "macos").mkdir()
                _write_exe(Path(tmp) / "macos" / "release.sh", f"#!/bin/bash\n{release}\n")
                proc = subprocess.run(
                    ["bash", "-e", "-c", run],
                    cwd=tmp,
                    env={"PATH": "/usr/bin:/bin", "RUNNER_TEMP": tmp},
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(proc.returncode, code, proc.stderr)
                self.assertEqual("::error::" in proc.stdout, message is not None)
                self.assertIn(message or "", proc.stdout)

    def test_signing_job_deletes_the_keychain_and_the_certificate(self):
        run = _extract_step_run(RELEASE_YML.read_text(encoding="utf-8"), "Delete the signing keychain")
        for made in (True, False):
            with self.subTest(made=made), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / "bin").mkdir()
                _write_exe(root / "bin" / "security", '#!/bin/bash\n[[ "$1" == delete-keychain ]] && rm "$2"\n')
                if made:
                    (root / "cert.p12").write_text("key")
                    (root / "build.keychain-db").write_text("key")
                proc = subprocess.run(
                    ["bash", "-e", "-c", run],
                    env={"PATH": f"{root}/bin:/usr/bin:/bin", "RUNNER_TEMP": tmp},
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(proc.returncode, 0, proc.stderr)
                self.assertEqual([path.name for path in root.iterdir()], ["bin"])

    def test_fails_before_build_on_missing_or_invalid_credentials(self):
        cases = [
            ({"NOTARY_PROFILE": None}, {}),
            ({}, {"STUB_IDENTITIES": "     0 valid identities found"}),
            ({"SIGN_IDENTITY": "-"}, {}),
            ({"APPLE_TEAM_ID": "WRONG99999"}, {}),
        ]
        for env_overrides, stub_env in cases:
            with self.subTest(env_overrides=env_overrides, stub_env=stub_env):
                proc, calls, _ = self._run_release(env_overrides, stub_env)
                self.assertNotEqual(proc.returncode, 0)
                self.assertEqual(calls, "")

    def test_fails_on_every_artifact_trust_gate(self):
        gate_flags = [
            "STUB_NOTARY_FAIL",
            "STUB_STAPLE_APP_FAIL",
            "STUB_STAPLE_DMG_FAIL",
            "STUB_CODESIGN_VERIFY_APP_FAIL",
            "STUB_CODESIGN_VERIFY_DMG_FAIL",
            "STUB_VALIDATE_APP_FAIL",
            "STUB_VALIDATE_DMG_FAIL",
            "STUB_SPCTL_APP_FAIL",
            "STUB_SPCTL_DMG_FAIL",
        ]
        for flag in gate_flags:
            with self.subTest(flag=flag):
                proc, _, _ = self._run_release({}, {flag: "1"})
                self.assertNotEqual(proc.returncode, 0)

    def test_fails_when_app_or_dmg_codesign_metadata_invalid(self):
        no_runtime = "\n".join(
            [
                "CodeDirectory v=20500 size=100 flags=0x0(none) hashes=1+2",
                f"Authority={DEV_ID}",
                "Timestamp=Dec 15, 2026 at 00:00:00",
                f"TeamIdentifier={TEAM_ID}",
            ]
        )
        proc_rt, _, _ = self._run_release({}, {"STUB_CODESIGN_META": no_runtime})
        self.assertNotEqual(proc_rt.returncode, 0)

        wrong_team = no_runtime.replace("flags=0x0(none)", "flags=0x10000(runtime)").replace(TEAM_ID, "OTHER99999")
        proc_team, _, _ = self._run_release({}, {"STUB_CODESIGN_META": wrong_team})
        self.assertNotEqual(proc_team.returncode, 0)

        dmg_no_ts = "\n".join(
            [
                "CodeDirectory v=20500 size=100 flags=0x0(none) hashes=1+2",
                f"Authority={DEV_ID}",
                f"TeamIdentifier={TEAM_ID}",
            ]
        )
        proc_dmg_ts, _, _ = self._run_release({}, {"STUB_CODESIGN_DMG_META": dmg_no_ts})
        self.assertNotEqual(proc_dmg_ts.returncode, 0)

        dmg_wrong_team = f"{dmg_no_ts}\nTimestamp=Dec 15, 2026 at 00:00:00".replace(TEAM_ID, "OTHER99999")
        proc_dmg_team, _, _ = self._run_release({}, {"STUB_CODESIGN_DMG_META": dmg_wrong_team})
        self.assertNotEqual(proc_dmg_team.returncode, 0)

    def test_release_workflow_enforces_fail_closed_macos_signing(self):
        yml = RELEASE_YML.read_text(encoding="utf-8")

        import_step = "Import macOS signing certificate"
        self.assertIn("if: inputs.macos_signing != 'adhoc'\n", _extract_step_block(yml, import_step))
        cert_run = _extract_step_run(yml, import_step)
        cases = [
            ("", "", "", "MACOS_CERT_P12 is missing or empty"),
            ("QUJD", "", "", "MACOS_CERT_PASSWORD is missing or empty"),
        ]
        if sys.platform == "darwin":  # base64 -o
            cases += [
                ("!!!", "secret", "", "MACOS_CERT_P12 is not valid base64"),
                ("QUJD", "secret", "The user name or passphrase you entered is not correct.", "is not the password of"),
                ("QUJD", "secret", "MAC verification failed (wrong password?)", "is not the password of"),
                ("QUJD", "secret", "Unable to decode the provided data.", "MACOS_CERT_P12 could not be imported"),
                ("QUJD", "secret", "", "cannot get the private key of MACOS_CERT_P12"),
            ]
        for p12, password, import_error, message in cases:
            with self.subTest(message=message), tempfile.TemporaryDirectory() as tmp:
                # Never the real one: the step changes the keychain search list.
                _write_exe(
                    Path(tmp) / "security",
                    """
                    #!/bin/bash
                    [[ "$1" == import && -n "$STUB_ERROR" ]] && { echo "$STUB_ERROR" >&2; exit 1; }
                    [[ "$1" != set-key-partition-list ]]
                    """,
                )
                cert_proc = subprocess.run(
                    ["bash", "-e", "-c", cert_run],  # as GitHub runs it
                    env={
                        "PATH": f"{tmp}:/usr/bin:/bin",
                        "RUNNER_TEMP": tmp,
                        "MACOS_CERT_P12": p12,
                        "MACOS_CERT_PASSWORD": password,
                        "STUB_ERROR": import_error,
                    },
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertNotEqual(cert_proc.returncode, 0)
                self.assertIn("::error::", cert_proc.stdout)
                self.assertIn(message, cert_proc.stdout)

        notary_run = _extract_step_run(yml, "Store Apple notarytool profile")
        notary_proc = subprocess.run(
            ["bash", "-euo", "pipefail", "-c", notary_run],
            env={"PATH": "/usr/bin:/bin", "APPLE_ID": "", "APPLE_TEAM_ID": "", "APPLE_APP_PASSWORD": ""},
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(notary_proc.returncode, 0)

        self.assertIn("name: macos-arm64\n          if-no-files-found: error", yml)


if __name__ == "__main__":
    unittest.main()
