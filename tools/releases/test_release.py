#!/usr/bin/env python3
"""Tests for tools/releases/release.py on a synthetic release.

  python3 tools/releases/test_release.py
"""

from __future__ import annotations

import hashlib
import json
import re
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import release  # noqa: E402

VERSION = "9.8.7"
COMMIT = "0123456789abcdef0123456789abcdef01234567"
WIN_SETUP = f"Melodious-{VERSION}-win-x64-setup.exe"
WIN_ZIP = f"Melodious-{VERSION}-win-x64.zip"
TARBALL = b"fake busybox-1.37.0 source\n"
TARBALL_NAME = "busybox-1.37.0.tar.bz2"
README = ("| Upstream source | `https://busybox.net/downloads/busybox-1.37.0.tar.bz2`, SHA-256 `"
          + hashlib.sha256(TARBALL).hexdigest() + "` (matches busybox.net's `.sha256`) |\n")
KERNEL_TARBALL = b"fake Harmony hub kernel source\n"
KERNEL_NAME = "Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip"
KERNEL_README = ("| Kernel tree | `" + KERNEL_NAME + "`, linked from Logitech | `"
                 + hashlib.sha256(KERNEL_TARBALL).hexdigest() + "` |\n")
IPA_NAME = f"melodious-ios-{VERSION}.ipa"


def fake_apk(_path: Path, version: str = VERSION) -> dict:
    return {"package": "app.melodious", "versionCode": 42, "versionName": version,
            "certs": [release.ANDROID_RELEASE_CERT]}


def write_hub_zip(path: Path, extra: dict | None = None, bad_md5: bool = False, helpers: bool = True,
                  gpl_source: bool = True, gpl_source_omit: str = "", readme: str = README,
                  patch_inputs: bool = True, version: str = VERSION, breadcrumb: bool = True) -> None:
    files = {rel: f"content of {rel}\n".encode() for rel in release.HUB_FILES}
    if not breadcrumb:
        del files[release.HUB_BREADCRUMB]
    if patch_inputs:
        files.update({rel: b"{}" for rel in release.HUB_PATCH_INPUTS})
    if helpers:
        files.update({rel: f"helper {rel}\n".encode() for rel in release.HUB_INSTALLER_HELPERS})
    files.update(extra or {})
    manifest = "".join(
        f"{hashlib.md5(data).hexdigest() if not bad_md5 else '0' * 32}  {rel.split('/')[-1]}\n"
        for rel, data in files.items() if rel.startswith("payload/bin/")
    )
    top = f"melodious-hub-{version}/"
    with zipfile.ZipFile(path, "w") as z:
        z.comment = COMMIT.encode()
        z.writestr(top + "install_webui.py", "# installer\n")
        z.writestr(top + "payload/bin/MANIFEST.txt", manifest)
        if gpl_source:
            for rel in sorted(release.HUB_GPL_SOURCE) + [
                    "third_party/busybox-1.37.0/" + f for f in release.BUSYBOX_SOURCE_FILES] + [
                    "third_party/busybox-1.37.0/patches/0001-fix.patch"]:
                if rel != gpl_source_omit:
                    z.writestr(top + rel, readme if rel.endswith("/README.md") else f"source {rel}\n")
        for rel, data in files.items():
            z.writestr(top + rel, data)


class ReleaseToolTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.dir = root / "release"
        self.dir.mkdir()
        # The kernel archive's pin lives in the repo README; point the tool
        # at a synthetic one pinning the fake tarball above.
        self._real_kernel_readme = release.KERNEL_README
        kernel_readme = root / "linux-2.6.31-harmony-README.md"
        kernel_readme.write_text(KERNEL_README)
        release.KERNEL_README = kernel_readme

    def tearDown(self):
        release.KERNEL_README = self._real_kernel_readme
        self.tmp.cleanup()

    def make_release(self, series="hub", tarball: bytes | None = TARBALL, version=VERSION,
                     platform_versions: dict[str, str] | None = None,
                     kernel_tarball: bytes | None = KERNEL_TARBALL, **zip_args):
        if series == "hub" and tarball is not None:
            (self.dir / TARBALL_NAME).write_bytes(tarball)
        if series == "hub" and kernel_tarball is not None:
            (self.dir / KERNEL_NAME).write_bytes(kernel_tarball)
        for name in release.ordered_assets(series, version, platform_versions):
            if name.startswith("melodious-hub-"):
                write_hub_zip(self.dir / name, version=version, **zip_args)
            else:
                (self.dir / name).write_bytes(f"asset {name}".encode())
        (self.dir / release.DROPBEAR_ASSET).write_bytes(
            (release.ROOT / "payload" / "bin" / "dropbearmulti").read_bytes())
        manifest = release.build_manifest(self.dir, series, version, "1.2.0",
                                          None if series == "hub" else COMMIT,
                                          apk_reader=lambda path: fake_apk(
                                              path, (platform_versions or {}).get("android", version)),
                                          platform_versions=platform_versions)
        (self.dir / release.MANIFEST_NAME).write_text(json.dumps(manifest, indent=2) + "\n")
        release.write_sums(self.dir, release.release_assets(self.dir, series, version,
                                                            platform_versions) + [release.MANIFEST_NAME])
        return manifest

    def verify(self, platform_versions: dict[str, str] | None = None):
        return release.verify_release(
            self.dir,
            apk_reader=lambda path: fake_apk(path, (platform_versions or {}).get("android", VERSION)))

    def assertRejected(self, pattern):
        with self.assertRaisesRegex(release.ReleaseError, pattern):
            self.verify()

    def test_hub_release_round_trip(self):
        manifest = self.make_release()
        report = self.verify()
        self.assertIn("matches the assets", report[-1])
        self.assertEqual(manifest["commit"], COMMIT)
        self.assertEqual(manifest["android"]["versionCode"], 42)
        tiers = {f["path"]: f["tier"] for f in manifest["hub"]["files"]}
        self.assertEqual(tiers["payload/bin/codex_webui"], 1)
        self.assertEqual(tiers["payload/activity/codexactivity.lua"], 2)
        self.assertEqual(tiers["payload/scripts/rcS.local"], 3)
        self.assertEqual(tiers["payload/bin/codex_portal"], 3)
        self.assertWindows(manifest)

    def test_every_release_carries_dropbear_separately(self):
        for series in ("hub", "desktop"):
            with self.subTest(series=series):
                self.make_release(series=series)
                sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
                self.assertIn(release.DROPBEAR_ASSET, sums)
                release.verify_release(self.dir, apk_reader=fake_apk)
            self.tearDown()
            self.setUp()

    def test_the_release_refuses_a_missing_or_tampered_dropbear(self):
        self.make_release()
        pin = self.dir / release.DROPBEAR_ASSET
        saved = pin.read_bytes()
        pin.unlink()
        with self.assertRaisesRegex(release.ReleaseError, "missing asset dropbearmulti"):
            release.build_manifest(self.dir, "hub", VERSION, "1.2.0", None, apk_reader=fake_apk)
        pin.write_bytes(saved)
        pin.write_bytes(b"not the pinned build")
        with self.assertRaisesRegex(release.ReleaseError, "differs from the pin"):
            release.build_manifest(self.dir, "hub", VERSION, "1.2.0", None, apk_reader=fake_apk)
        with self.assertRaisesRegex(release.ReleaseError, "SHA-256 does not match"):
            self.verify()

    def test_a_desktop_zip_that_still_carries_dropbear_is_refused(self):
        self.make_release(series="desktop")
        name = release.ordered_assets("desktop", VERSION)[2]  # a macOS zip
        with zipfile.ZipFile(self.dir / name, "w") as z:
            z.writestr("Melodious.app/Contents/Resources/hub-root/dropbearmulti", b"stale")
        with self.assertRaisesRegex(release.ReleaseError, "must be the release's separate asset"):
            release.build_manifest(self.dir, "desktop", VERSION, None, COMMIT)

    def test_a_hub_zip_that_still_carries_dropbear_is_refused(self):
        with self.assertRaisesRegex(release.ReleaseError, "must be the release's separate asset"):
            self.make_release(extra={"payload/bin/dropbearmulti": b"stale bundled dropbear"})

    def test_the_pin_file_is_the_build_scripts_pin(self):
        pin = (release.ROOT / "build" / "pins" / "dropbearmulti").read_text()
        self.assertEqual(release.dropbear_pin(), (
            "3403183654a48993dcf66d7180954c88664b7044747276b617640aebe7a43ff2", 535652))
        self.assertIn("SHA256=", pin)

    def test_desktop_release_round_trip(self):
        manifest = self.make_release(series="desktop")
        self.verify()
        self.assertEqual(manifest["tag"], f"desktop-v{VERSION}")
        self.assertNotIn("hub", manifest)
        self.assertWindows(manifest)

    def test_candidate_hub_release_round_trip(self):
        version = "2.6.0-rc1"
        manifest = self.make_release(version=version)
        self.assertEqual(manifest["tag"], f"v{version}")
        self.assertEqual(manifest["hub"]["asset"], f"melodious-hub-{version}.zip")
        self.assertEqual(manifest["android"]["asset"], f"melodious-{version}.apk")
        release.verify_release(self.dir, apk_reader=lambda path: fake_apk(path, version))

    def test_candidate_fix_release_keeps_the_unchanged_android_apk(self):
        # 2.6.0-rc2.1 only changes the hub installers. The rc2 APK is attached
        # exactly as built, so the manifest must name its own version.
        version = "2.6.0-rc2.1"
        platforms = {"hub": version, "desktop": version, "android": "2.6.0-rc2", "ios": "2.6.0-rc2"}
        manifest = self.make_release(version=version, platform_versions=platforms)
        self.assertEqual(manifest["tag"], "v2.6.0-rc2.1")
        self.assertEqual(manifest["version"], "2.6.0-rc2.1")
        self.assertEqual(manifest["versions"], platforms)
        self.assertEqual(manifest["hub"]["asset"], "melodious-hub-2.6.0-rc2.1.zip")
        self.assertEqual(manifest["android"]["asset"], "melodious-2.6.0-rc2.apk")
        self.assertEqual(manifest["android"]["versionCode"], 42)
        self.assertNotIn("version", manifest["android"])
        self.assertEqual(manifest["macos"]["assets"]["arm64"], "Melodious-2.6.0-rc2.1-arm64.zip")
        self.assertEqual(manifest["windows"]["assets"]["x64"], "Melodious-2.6.0-rc2.1-win-x64-setup.exe")
        self.verify(platform_versions=platforms)
        sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
        self.assertIn("melodious-2.6.0-rc2.apk", sums)
        self.assertNotIn("melodious-2.6.0-rc2.1.apk", sums)
        self.assertIn("melodious-ios-2.6.0-rc2.ipa", sums)
        self.assertNotIn("melodious-ios-2.6.0-rc2.1.ipa", sums)

    def test_platform_versions_are_validated(self):
        with self.assertRaisesRegex(release.ReleaseError, "unknown platform version"):
            self.make_release(version="2.6.0-rc2.1",
                              platform_versions={"windows": "2.6.0-rc2.1"})
        with self.assertRaisesRegex(release.ReleaseError, "android version '2.6.0rc2'"):
            self.make_release(version="2.6.0-rc2.1",
                              platform_versions={"android": "2.6.0rc2"})

    def test_apk_must_match_the_platforms_own_version(self):
        # The unchanged APK must really be the rc2 build, not a renamed rc2.1.
        self.make_release(version="2.6.0-rc2.1", platform_versions={"android": "2.6.0-rc2"})
        with self.assertRaisesRegex(release.ReleaseError, "versionName is 2.6.0-rc2.1"):
            release.build_manifest(self.dir, "hub", "2.6.0-rc2.1", "1.2.0", None,
                                   apk_reader=lambda path: fake_apk(path, "2.6.0-rc2.1"),
                                   platform_versions={"android": "2.6.0-rc2"})

    def test_release_version_accepts_candidate_fix_numbers(self):
        self.assertTrue(release.RELEASE_VERSION_RE.fullmatch("2.6.0-rc2.1"))
        self.assertTrue(release.RELEASE_VERSION_RE.fullmatch("2.6.0-rc10.12"))
        self.assertFalse(release.RELEASE_VERSION_RE.fullmatch("2.6.0-rc2.1.2"))
        self.assertFalse(release.RELEASE_VERSION_RE.fullmatch("2.6.0.1"))

    def test_manifest_records_repository_id_and_both_names(self):
        manifest = self.make_release()
        self.assertEqual(manifest["repository"], {
            "id": 1313194597,
            "names": ["schlambos/harmony-hub-control", "schlambos/Melodious"],
            "releasesUrl": "https://api.github.com/repositories/1313194597/releases?per_page=20",
        })
        self.verify()

    def test_breadcrumb_is_required_from_first_2_6_candidate(self):
        stable = self.make_release(version="2.5.0", breadcrumb=False)
        self.assertFalse(any(f["path"] == release.HUB_BREADCRUMB for f in stable["hub"]["files"]))
        with self.assertRaisesRegex(release.ReleaseError, r"missing payload files .*codex_breadcrumb\.sh"):
            self.make_release(version="2.6.0-rc1", breadcrumb=False)

    def assertWindows(self, manifest):
        self.assertEqual(manifest["windows"], {
            "assets": {"x64": WIN_SETUP}, "zip": {"x64": WIN_ZIP}, "minSystem": "10.0", "minHub": "1.2.0"})
        self.assertEqual(manifest["macos"]["assets"],
                         {arch: f"Melodious-{VERSION}-{arch}.zip" for arch in ("arm64", "x64")})
        sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
        for name in (WIN_SETUP, WIN_ZIP):
            self.assertEqual(sums[name], hashlib.sha256(f"asset {name}".encode()).hexdigest())
        at = list(sums).index(f"Melodious-{VERSION}-x64.zip")
        self.assertEqual(list(sums)[at + 1:at + 3], [WIN_SETUP, WIN_ZIP])

    def test_windows_min_hub_is_optional_for_desktop(self):
        self.make_release(series="desktop")
        manifest = release.build_manifest(self.dir, "desktop", VERSION, None, COMMIT)
        self.assertNotIn("minHub", manifest["windows"])
        self.assertNotIn("minHub", manifest["macos"])

    def test_missing_windows_asset_is_rejected(self):
        for series in ("hub", "desktop"):
            for name in (WIN_SETUP, WIN_ZIP):
                with self.subTest(series=series, name=name):
                    self.make_release(series=series)
                    (self.dir / name).unlink()
                    self.assertRejected(f"lists {name}, which is not in")
                    with self.assertRaisesRegex(release.ReleaseError, f"missing asset {name}"):
                        release.build_manifest(self.dir, series, VERSION, "1.2.0", COMMIT, apk_reader=fake_apk)
                self.tearDown()
                self.setUp()

    def test_corrupted_windows_asset_is_rejected(self):
        for series in ("hub", "desktop"):
            for name in (WIN_SETUP, WIN_ZIP):
                with self.subTest(series=series, name=name):
                    self.make_release(series=series)
                    (self.dir / name).write_bytes(b"swapped")
                    self.assertRejected(f"{name}: SHA-256 does not match")
                self.tearDown()
                self.setUp()

    def test_windows_asset_left_out_of_sums_is_rejected(self):
        for series in ("hub", "desktop"):
            with self.subTest(series=series):
                self.make_release(series=series)
                names = [n for n in release.release_assets(self.dir, series, VERSION) if n != WIN_ZIP]
                release.write_sums(self.dir, names + [release.MANIFEST_NAME])
                self.assertRejected("not covered")
                (self.dir / WIN_ZIP).unlink()
                self.assertRejected("expected")
            self.tearDown()
            self.setUp()

    def test_edited_windows_manifest_is_rejected(self):
        self.make_release(series="desktop")
        path = self.dir / release.MANIFEST_NAME
        data = json.loads(path.read_text())
        data["windows"]["assets"]["x64"] = WIN_ZIP
        path.write_text(json.dumps(data, indent=2) + "\n")
        release.write_sums(self.dir, release.release_assets(self.dir, "desktop", VERSION) + [release.MANIFEST_NAME])
        self.assertRejected("does not match the assets")

    def test_tampered_asset_is_rejected(self):
        self.make_release()
        (self.dir / f"melodious-{VERSION}.apk").write_bytes(b"swapped")
        self.assertRejected("SHA-256 does not match")

    def test_extra_unlisted_asset_is_rejected(self):
        self.make_release()
        (self.dir / "surprise.bin").write_bytes(b"x")
        self.assertRejected("not covered")

    def test_unknown_payload_file_is_rejected(self):
        with self.assertRaisesRegex(release.ReleaseError, "no install destination"):
            self.make_release(extra={"payload/bin/codex_new_daemon": b"new"})

    def test_installer_helpers_ship_but_are_not_installed(self):
        manifest = self.make_release()
        paths = {f["path"] for f in manifest["hub"]["files"]}
        self.assertTrue(release.HUB_INSTALLER_HELPERS)
        self.assertFalse(paths & release.HUB_INSTALLER_HELPERS)

    def test_missing_installer_helper_is_rejected(self):
        with self.assertRaisesRegex(release.ReleaseError, "missing payload files payload/helpers/"):
            self.make_release(helpers=False)

    def test_installer_patch_data_ships_but_is_not_installed(self):
        manifest = self.make_release()
        paths = {f["path"] for f in manifest["hub"]["files"]}
        self.assertTrue(release.HUB_PATCH_INPUTS)
        self.assertFalse(paths & release.HUB_PATCH_INPUTS)

    def test_missing_installer_patch_data_is_rejected(self):
        with self.assertRaisesRegex(release.ReleaseError, "missing payload files payload/helpers/hal_"):
            self.make_release(patch_inputs=False)

    def test_busybox_needs_its_licence_and_source_in_the_zip(self):
        self.assertIn("payload/bin/busybox-extra", release.HUB_FILES)
        with self.assertRaisesRegex(release.ReleaseError, "missing BusyBox licence/source files"):
            self.make_release(gpl_source=False)
        for omit in ("build/busybox-zig-cc.sh", "third_party/busybox-1.37.0/busybox.config",
                     "third_party/busybox-1.37.0/patches/0001-fix.patch"):
            with self.subTest(omit=omit), self.assertRaisesRegex(release.ReleaseError, "missing BusyBox"):
                self.make_release(gpl_source_omit=omit)

    def test_hub_release_carries_busybox_upstream_source(self):
        self.make_release()
        sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
        self.assertEqual(sums[TARBALL_NAME], hashlib.sha256(TARBALL).hexdigest())
        self.verify()
        self.assertEqual(release.source_assets(self.dir, "desktop", VERSION), {})

    def test_missing_busybox_tarball_is_rejected(self):
        with self.assertRaisesRegex(release.ReleaseError, f"missing asset {TARBALL_NAME}"):
            self.make_release(tarball=None)

    def test_busybox_tarball_must_match_the_pin(self):
        with self.assertRaisesRegex(release.ReleaseError, "differs from the pin"):
            self.make_release(tarball=b"another tarball\n")
        self.tearDown()
        self.setUp()
        self.make_release()
        (self.dir / TARBALL_NAME).write_bytes(b"swapped\n")
        self.assertRejected("SHA-256 does not match")

    def test_busybox_tarball_left_out_of_sums_is_rejected(self):
        self.make_release()
        release.write_sums(self.dir, release.ordered_assets("hub", VERSION) + [release.MANIFEST_NAME])
        self.assertRejected("not covered")

    def test_hub_release_carries_the_ios_ipa_and_kernel_source(self):
        self.make_release()
        sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
        self.assertIn(IPA_NAME, sums)
        self.assertIn(KERNEL_NAME, sums)
        self.assertEqual(sums[KERNEL_NAME], hashlib.sha256(KERNEL_TARBALL).hexdigest())
        sources = release.source_assets(self.dir, "hub", VERSION)
        self.assertEqual(sources[KERNEL_NAME], hashlib.sha256(KERNEL_TARBALL).hexdigest())
        self.verify()

    def test_missing_ipa_is_rejected(self):
        self.make_release()
        (self.dir / IPA_NAME).unlink()
        self.assertRejected(rf"lists {re.escape(IPA_NAME)}, which is not in")
        # Left out of the sums as well: verify names the missing asset.
        self.make_release()
        names = [n for n in release.release_assets(self.dir, "hub", VERSION) if n != IPA_NAME]
        release.write_sums(self.dir, names + [release.MANIFEST_NAME])
        (self.dir / IPA_NAME).unlink()
        self.assertRejected(rf"missing {re.escape(IPA_NAME)}")

    def test_missing_kernel_tarball_is_rejected(self):
        self.make_release()
        (self.dir / KERNEL_NAME).unlink()
        self.assertRejected(rf"lists {re.escape(KERNEL_NAME)}, which is not in")
        with self.assertRaisesRegex(release.ReleaseError, rf"missing asset {re.escape(KERNEL_NAME)}"):
            release.build_manifest(self.dir, "hub", VERSION, "1.2.0", None, apk_reader=fake_apk)
        self.make_release()
        names = [n for n in release.release_assets(self.dir, "hub", VERSION) if n != KERNEL_NAME]
        release.write_sums(self.dir, names + [release.MANIFEST_NAME])
        (self.dir / KERNEL_NAME).unlink()
        self.assertRejected(rf"missing {re.escape(KERNEL_NAME)}")

    def test_kernel_tarball_must_match_the_pin(self):
        with self.assertRaisesRegex(release.ReleaseError, "differs from the pin"):
            self.make_release(kernel_tarball=b"another kernel archive\n")
        self.tearDown()
        self.setUp()
        self.make_release()
        (self.dir / KERNEL_NAME).write_bytes(b"swapped\n")
        self.assertRejected("SHA-256 does not match")

    def test_missing_dropbearmulti_is_rejected_by_verify(self):
        self.make_release()
        (self.dir / release.DROPBEAR_ASSET).unlink()
        self.assertRejected(rf"lists {release.DROPBEAR_ASSET}, which is not in")
        self.make_release()
        names = [n for n in release.release_assets(self.dir, "hub", VERSION)
                 if n != release.DROPBEAR_ASSET]
        release.write_sums(self.dir, names + [release.MANIFEST_NAME])
        (self.dir / release.DROPBEAR_ASSET).unlink()
        self.assertRejected(rf"missing {release.DROPBEAR_ASSET}")

    def test_unknown_extra_listed_in_sums_is_rejected(self):
        self.make_release()
        (self.dir / "surprise.bin").write_bytes(b"x")
        names = release.release_assets(self.dir, "hub", VERSION) + ["surprise.bin",
                                                                    release.MANIFEST_NAME]
        release.write_sums(self.dir, names)
        self.assertRejected(r"unexpected surprise\.bin")

    def test_readme_must_pin_the_tarball(self):
        with self.assertRaisesRegex(release.ReleaseError, "doesn't name the upstream"):
            self.make_release(readme="no pin here\n")
        with self.assertRaisesRegex(release.ReleaseError, "another version"):
            self.make_release(readme=README.replace("1.37.0", "1.36.1"))

    def test_payload_manifest_mismatch_is_rejected(self):
        with self.assertRaisesRegex(release.ReleaseError, "md5 for"):
            self.make_release(bad_md5=True)

    def test_hub_release_needs_min_hub(self):
        self.make_release()
        with self.assertRaisesRegex(release.ReleaseError, "--min-hub is required"):
            release.build_manifest(self.dir, "hub", VERSION, None, None, apk_reader=fake_apk)

    def test_apk_from_another_key_is_rejected(self):
        self.make_release()
        wrong = lambda p: {**fake_apk(p), "certs": ["00" * 32]}  # noqa: E731
        with self.assertRaisesRegex(release.ReleaseError, "expected the release key"):
            release.build_manifest(self.dir, "hub", VERSION, "1.2.0", None, apk_reader=wrong)

    def test_edited_sums_are_rejected(self):
        self.make_release()
        sums = self.dir / release.SUMS_NAME
        sums.write_text(sums.read_text().replace("0", "1", 1))
        self.assertRejected("SHA-256 does not match|bad SHA256SUMS|does not match")

    def test_edited_manifest_is_rejected(self):
        self.make_release()
        path = self.dir / release.MANIFEST_NAME
        data = json.loads(path.read_text())
        data["android"]["minHub"] = "1.0.0"
        path.write_text(json.dumps(data, indent=2) + "\n")
        release.write_sums(self.dir, release.release_assets(self.dir, "hub", VERSION) + [release.MANIFEST_NAME])
        self.assertRejected("does not match the assets")

if __name__ == "__main__":
    unittest.main()
