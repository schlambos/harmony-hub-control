#!/usr/bin/env python3
"""Tests for tools/releases/release.py on a synthetic release.

  python3 tools/releases/test_release.py
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import subprocess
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
IPA_NAME = f"melodious-ios-{VERSION}.ipa"
HARMONY_TARBALL = b"fake Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip\n"
HARMONY_NAME = "Harmony.hub.4.3.48.mips-linux-2.6.31.tar.zip"
HARMONY_README = ("| Kernel tree | `" + HARMONY_NAME + "`, linked from <https://opensource.logitech.com/wiki/harmony/> | `"
                  + hashlib.sha256(HARMONY_TARBALL).hexdigest() + "` |\n")
# Synthetic 6.18 pins: build.sh text generated from these tarball contents,
# so a mismatch test only has to write different bytes.
K6_CONTENTS = {
    "linux-6.18.65.tar.xz": b"fake linux tarball\n",
    "musl-1.2.5.tar.gz": b"fake musl tarball\n",
    "wpa_supplicant-2.11.tar.gz": b"fake wpa_supplicant tarball\n",
    "libnl-tiny-40493a6.tar.gz": b"fake libnl-tiny tarball\n",
    "wolfssl-5.9.4.tar.gz": b"fake wolfssl tarball\n",
    # The recovery image's own BusyBox (build.sh BBVER), not the hub one.
    "busybox-1.36.1.tar.bz2": b"fake recovery busybox tarball\n",
}


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def kernel6_build_sh(contents: dict | None = None) -> str:
    c = dict(K6_CONTENTS)
    c.update(contents or {})
    # NLCOMMIT's 7-char prefix names the libnl-tiny archive, like build.sh.
    return "".join([
        "KVER=6.18.65\n", f"KSHA256={_sha(c['linux-6.18.65.tar.xz'])}\n",
        "MUSLVER=1.2.5\n", f"MUSLSHA256={_sha(c['musl-1.2.5.tar.gz'])}\n",
        "WPAVER=2.11\n", f"WPASHA256={_sha(c['wpa_supplicant-2.11.tar.gz'])}\n",
        "NLCOMMIT=40493a655d8caa2ccf5206dde1e733abe2920432\n",
        f"NLSHA256={_sha(c['libnl-tiny-40493a6.tar.gz'])}\n",
        "WOLFVER=5.9.4\n", f"WOLFSHA256={_sha(c['wolfssl-5.9.4.tar.gz'])}\n",
        "FWCOMMIT=eab06815cb7f4258852e0d7b3934da8e5c43637a\n",
        "REGDBCOMMIT=412d41068c46d53467135affa1ac9a885af044c7\n",
        "BBVER=1.36.1\n", f"BBSHA256={_sha(c['busybox-1.36.1.tar.bz2'])}\n",
    ])


def wolfssl_readme(contents: dict | None = None) -> str:
    c = dict(K6_CONTENTS)
    c.update(contents or {})
    return ("| Upstream source | `https://codeload.github.com/wolfSSL/wolfssl/tar.gz/refs/tags/v5.9.4-stable`, "
            f"SHA-256 `{_sha(c['wolfssl-5.9.4.tar.gz'])}` (vendor zip `wolfssl-5.9.4.zip`, SHA-256 `{'0' * 64}`) |\n"
            f"| wpa_supplicant source | `https://w1.fi/releases/wpa_supplicant-2.11.tar.gz`, SHA-256 `{_sha(c['wpa_supplicant-2.11.tar.gz'])}` |\n")


def fake_apk(_path: Path, version: str = VERSION) -> dict:
    return {"package": "app.melodious", "versionCode": 42, "versionName": version,
            "certs": [release.ANDROID_RELEASE_CERT]}


def write_hub_zip(path: Path, extra: dict | None = None, bad_md5: bool = False, helpers: bool = True,
                  gpl_source: bool = True, gpl_source_omit: str = "", readme: str = README,
                  patch_inputs: bool = True, version: str = VERSION, kernel6: bool = False,
                  omit: tuple = (), wolf_readme: str | None = None, k6_build: str | None = None,
                  breadcrumb: bool = True, busybox: bytes | None = None) -> None:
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
                    body = readme if rel.endswith("/README.md") else f"source {rel}\n"
                    if rel.endswith("/busybox"):
                        # The real pinned binary: release.py checks it
                        # against build/pins/busybox.
                        body = busybox if busybox is not None else (release.ROOT / rel).read_bytes()
                    z.writestr(top + rel, body)
            for rel in sorted(release.HUB_NOTICE_FILES):
                if rel not in omit:
                    z.writestr(top + rel, f"notice {rel}\n")
            for rel in [release.HARMONY_KERNEL_DIR + "/" + f for f in release.HARMONY_KERNEL_FILES] + [
                    release.HARMONY_KERNEL_DIR + "/patches/0001-asix.patch"]:
                if rel not in omit:
                    body = HARMONY_README if rel.endswith("/README.md") else f"source {rel}\n"
                    z.writestr(top + rel, body)
            if kernel6:
                for f in release.KERNEL6_NOTICE_FILES:
                    rel = "third_party/wolfssl-5.9.4/" + f
                    if rel not in omit:
                        body = wolfssl_readme() if (wolf_readme is None and rel.endswith("/README.md")) else \
                            (wolf_readme if rel.endswith("/README.md") else f"notice {rel}\n")
                        z.writestr(top + rel, body)
                k6_files = [release.KERNEL6_SOURCE_DIR + "/" + f for f in sorted(release.KERNEL6_SOURCE_FILES)] + [
                    release.KERNEL6_SOURCE_DIR + "/patches/0001-x.patch",
                    release.KERNEL6_SOURCE_DIR + "/initramfs/init.c",
                    release.KERNEL6_SOURCE_DIR + "/drivers/harmony_x.c",
                    release.KERNEL6_SOURCE_DIR + "/slim-root-files/etc/modules",
                ]
                for rel in k6_files:
                    if rel in omit:
                        continue
                    body = (k6_build if k6_build is not None else kernel6_build_sh()) \
                        if rel.endswith("/build.sh") else f"source {rel}\n"
                    z.writestr(top + rel, body)
        for rel, data in files.items():
            if rel not in omit:
                z.writestr(top + rel, data)


class ReleaseToolTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        root = Path(self.tmp.name)
        self.dir = root / "release"
        self.dir.mkdir()

    def tearDown(self):
        self.tmp.cleanup()

    def make_release(self, series="hub", tarball: bytes | None = TARBALL, version=VERSION,
                     harmony: bytes | None = HARMONY_TARBALL, kernel6: bool = False, dongle: bool = False,
                     dongle_sqfs: bool = False,
                     ios: bool = False, k6_tarballs: dict | None = None, k6_omit: tuple = (),
                     auto_kernel6: bool = False, platform_versions: dict[str, str] | None = None, **zip_args):
        if series == "hub" and tarball is not None:
            (self.dir / TARBALL_NAME).write_bytes(tarball)
        if series == "hub" and harmony is not None:
            (self.dir / HARMONY_NAME).write_bytes(harmony)
        if kernel6:
            zip_args.setdefault("kernel6", True)
            for name in release.KERNEL6_REQUIRED_ASSETS:
                (self.dir / name).write_bytes(f"asset {name}".encode())
            if dongle:
                (self.dir / "k6s2-dongle-modules.tar").write_bytes(b"asset dongle\n")
                for lic in release.KERNEL6_FIRMWARE_LICENCES:
                    (self.dir / lic).write_bytes(f"licence {lic}\n".encode())
            if dongle_sqfs:
                (self.dir / "k6s2-dongle.sqfs").write_bytes(b"asset dongle sqfs\n")
                for lic in release.KERNEL6_FIRMWARE_LICENCES:
                    (self.dir / lic).write_bytes(f"licence {lic}\n".encode())
            contents = dict(K6_CONTENTS)
            contents.update(k6_tarballs or {})
            for name, data in contents.items():
                if name not in k6_omit:
                    (self.dir / name).write_bytes(data)
        if ios and series == "hub":
            ios_version = (platform_versions or {}).get("ios", version)
            (self.dir / f"melodious-ios-{ios_version}.ipa").write_bytes(b"fake ipa\n")
        for name in release.ordered_assets(series, version, platform_versions):
            if name.startswith("melodious-hub-"):
                write_hub_zip(self.dir / name, version=version, **zip_args)
            else:
                (self.dir / name).write_bytes(f"asset {name}".encode())
        k6_arg = None if auto_kernel6 else (True if kernel6 else None)
        (self.dir / release.DROPBEAR_ASSET).write_bytes(
            (release.ROOT / "payload" / "bin" / "dropbearmulti").read_bytes())
        manifest = release.build_manifest(self.dir, series, version, "1.2.0",
                                          None if series == "hub" else COMMIT,
                                          apk_reader=lambda path: fake_apk(
                                              path, (platform_versions or {}).get("android", version)),
                                          platform_versions=platform_versions,
                                          kernel6=k6_arg)
        (self.dir / release.MANIFEST_NAME).write_text(json.dumps(manifest, indent=2) + "\n")
        release.write_sums(self.dir, release.release_assets(self.dir, series, version,
                                                            platform_versions, kernel6=k6_arg) + [release.MANIFEST_NAME])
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
        manifest = self.make_release(version=version, platform_versions=platforms, ios=True)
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

    def test_hub_release_carries_no_plugin_packages(self):
        self.make_release()
        hub_zip = next(self.dir.glob("melodious-hub-*.zip"))
        with zipfile.ZipFile(hub_zip) as z:
            names = z.namelist()
        self.assertFalse(any(name.endswith(".mpk") for name in names), names)
        self.assertFalse(any("/payload/plugins/" in name for name in names), names)

    def test_hub_release_rejects_a_plugin_package(self):
        with self.assertRaisesRegex(release.ReleaseError, "bundled"):
            self.make_release(extra={"payload/plugins/com.melodious.webos.mpk": b"MPK1 fixture"})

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
        self.assertNotIn("payload/bin/busybox-extra", release.HUB_FILES)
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
        self.make_release(ios=True)
        sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
        self.assertIn(IPA_NAME, sums)
        self.assertIn(HARMONY_NAME, sums)
        self.assertEqual(sums[HARMONY_NAME], hashlib.sha256(HARMONY_TARBALL).hexdigest())
        sources = release.source_assets(self.dir, "hub", VERSION)
        self.assertEqual(sources[HARMONY_NAME], hashlib.sha256(HARMONY_TARBALL).hexdigest())
        self.verify()

    def test_ipa_left_out_of_sums_is_rejected(self):
        # On 3.0 the IPA is optional (test_ios_ipa_is_optional_and_first_class),
        # but one that is in the folder must be covered by the checksums.
        self.make_release(ios=True)
        names = [n for n in release.release_assets(self.dir, "hub", VERSION) if n != IPA_NAME]
        release.write_sums(self.dir, names + [release.MANIFEST_NAME])
        self.assertRejected(rf"{re.escape(IPA_NAME)}")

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

class Kernel6AndSourcesTest(ReleaseToolTest):
    """3.0 / Linux 6.18 assets, GPL tarballs, IPA, notices (synthetic, offline)."""

    def test_kernel6_release_round_trip(self):
        manifest = self.make_release(kernel6=True)
        self.verify()
        self.assertEqual(manifest["schema"], 1)
        self.assertEqual(manifest["kernel6"]["assets"], list(release.KERNEL6_REQUIRED_ASSETS))
        self.assertEqual(manifest["kernel6"]["firmwareLicences"], [])
        for name, data in K6_CONTENTS.items():
            self.assertEqual(manifest["sources"][name], _sha(data))
        self.assertEqual(manifest["sources"][TARBALL_NAME], _sha(TARBALL))
        self.assertEqual(manifest["sources"][HARMONY_NAME], _sha(HARMONY_TARBALL))
        sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
        for name in list(release.KERNEL6_REQUIRED_ASSETS) + list(K6_CONTENTS):
            self.assertIn(name, sums)

    def test_kernel6_auto_detection(self):
        manifest = self.make_release(kernel6=True, auto_kernel6=True)
        self.assertIn("kernel6", manifest)
        self.verify()

    def test_kernel6_with_dongle_and_firmware_licences(self):
        manifest = self.make_release(kernel6=True, dongle=True)
        self.verify()
        self.assertIn("k6s2-dongle-modules.tar", manifest["kernel6"]["assets"])
        self.assertEqual(manifest["kernel6"]["firmwareLicences"], list(release.KERNEL6_FIRMWARE_LICENCES))

    def test_kernel6_dongle_sqfs_requires_firmware_licences(self):
        manifest = self.make_release(kernel6=True, dongle_sqfs=True)
        self.verify()
        self.assertIn("k6s2-dongle.sqfs", manifest["kernel6"]["assets"])
        self.assertEqual(manifest["kernel6"]["firmwareLicences"],
                         list(release.KERNEL6_FIRMWARE_LICENCES))
        self.tearDown(); self.setUp()
        self.make_release(kernel6=True, dongle_sqfs=True)
        (self.dir / "LICENCE.mediatek").unlink()
        with self.assertRaisesRegex(release.ReleaseError, "firmware but its licences are missing"):
            release.build_manifest(self.dir, "hub", VERSION, "1.2.0", None, apk_reader=fake_apk, kernel6=True)

    def test_slim_root_sqfs_is_refused_as_a_release_asset(self):
        self.make_release(kernel6=True)
        (self.dir / release.SLIM_ROOT_ASSET).write_bytes(b"assembled slim root\n")
        with self.assertRaisesRegex(release.ReleaseError, "must never be a release asset"):
            release.build_manifest(self.dir, "hub", VERSION, "1.2.0", None, apk_reader=fake_apk, kernel6=True)

    def test_slim_root_sqfs_inside_the_hub_zip_is_refused(self):
        with self.assertRaisesRegex(release.ReleaseError, "must never be published"):
            self.make_release(kernel6=True, extra={"slim-root-extra.sqfs": b"assembled slim root\n"})

    def test_busybox_binary_in_the_zip_matches_its_pin(self):
        manifest = self.make_release(kernel6=True)
        self.verify()
        self.assertIn("third_party/busybox-1.37.0/busybox",
                      [f"third_party/busybox-1.37.0/{f}" for f in release.BUSYBOX_SOURCE_FILES])
        self.tearDown(); self.setUp()
        with self.assertRaisesRegex(release.ReleaseError, "busybox differs from the pin"):
            self.make_release(busybox=b"not the pinned busybox\n")
        self.tearDown(); self.setUp()
        with self.assertRaisesRegex(release.ReleaseError, "missing BusyBox licence/source files"):
            self.make_release(gpl_source_omit="third_party/busybox-1.37.0/busybox")

    def test_kernel6_recovery_busybox_source_is_required(self):
        manifest = self.make_release(kernel6=True)
        self.assertEqual(manifest["sources"]["busybox-1.36.1.tar.bz2"],
                         _sha(K6_CONTENTS["busybox-1.36.1.tar.bz2"]))
        sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
        self.assertIn("busybox-1.36.1.tar.bz2", sums)

    def test_kernel6_dongle_without_firmware_licences_is_rejected(self):
        self.make_release(kernel6=True, dongle=True)
        (self.dir / "LICENCE.mediatek").unlink()
        with self.assertRaisesRegex(release.ReleaseError, "firmware but its licences are missing"):
            release.build_manifest(self.dir, "hub", VERSION, "1.2.0", None, apk_reader=fake_apk, kernel6=True)

    def test_kernel6_half_baked_set_is_refused(self):
        (self.dir / "harmony-hub-loader.uImage").write_bytes(b"loader only\n")
        with self.assertRaisesRegex(release.ReleaseError, "half-baked Linux 6.18 set"):
            self.make_release()
        self.tearDown(); self.setUp()
        self.make_release()
        (self.dir / "harmony-hub-loader.uImage").write_bytes(b"loader only\n")
        with self.assertRaisesRegex(release.ReleaseError, "--kernel6 but missing 6.18 assets"):
            release.build_manifest(self.dir, "hub", VERSION, "1.2.0", None,
                                   apk_reader=fake_apk, kernel6=True)

    def test_kernel6_staging_tools_are_required(self):
        name = "k6s2-staging-tools.tar"
        self.assertIn(name, release.KERNEL6_REQUIRED_ASSETS)
        self.assertNotIn(name, release.KERNEL6_OPTIONAL_ASSETS)
        self.make_release(kernel6=True)
        (self.dir / name).unlink()
        for kernel6, message in ((True, "--kernel6 but missing 6.18 assets"),
                                 (None, "half-baked Linux 6.18 set")):
            with self.subTest(kernel6=kernel6):
                with self.assertRaisesRegex(release.ReleaseError, rf"{message}.*{re.escape(name)}"):
                    release.build_manifest(self.dir, "hub", VERSION, "1.2.0", None,
                                           apk_reader=fake_apk, kernel6=kernel6)

    def test_kernel6_missing_each_gpl_tarball_is_rejected(self):
        for name in K6_CONTENTS:
            with self.subTest(missing=name):
                with self.assertRaisesRegex(release.ReleaseError, rf"missing asset {re.escape(name)}"):
                    self.make_release(kernel6=True, k6_omit=(name,))
                self.tearDown(); self.setUp()

    def test_kernel6_wrong_sha256_is_rejected(self):
        for name in K6_CONTENTS:
            with self.subTest(wrong=name):
                with self.assertRaisesRegex(release.ReleaseError, "differs from the pin"):
                    self.make_release(kernel6=True, k6_tarballs={name: b"swapped\n"})
                self.tearDown(); self.setUp()

    def test_kernel6_wolfssl_readme_must_agree_with_build_sh(self):
        wrong = wolfssl_readme({"wolfssl-5.9.4.tar.gz": b"another wolfssl tarball\n"})
        with self.assertRaisesRegex(release.ReleaseError, "wolfSSL README pin .* differs from build.sh"):
            self.make_release(kernel6=True, wolf_readme=wrong)

    def test_kernel6_zip_missing_corresponding_source_is_rejected(self):
        with self.assertRaisesRegex(release.ReleaseError, "missing 6.18 GPL"):
            self.make_release(kernel6=True, omit=("build/kernel6-sprint1/build.sh",))
        self.tearDown(); self.setUp()
        with self.assertRaisesRegex(release.ReleaseError, "missing 6.18 GPL"):
            self.make_release(kernel6=True, omit=("third_party/wolfssl-5.9.4/LICENSE",))

    def test_kernel6_stray_file_is_rejected(self):
        self.make_release(kernel6=True)
        (self.dir / "surprise.bin").write_bytes(b"x")
        self.assertRejected("not covered")

    def test_kernel6_source_left_out_of_sums_is_rejected(self):
        self.make_release(kernel6=True)
        names = [n for n in release.release_assets(self.dir, "hub", VERSION, kernel6=True)
                 if n != "wolfssl-5.9.4.tar.gz"]
        release.write_sums(self.dir, names + [release.MANIFEST_NAME])
        self.assertRejected("not covered")

    def test_harmony_kernel_archive_is_required_with_asix(self):
        self.make_release()
        sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
        self.assertEqual(sums[HARMONY_NAME], _sha(HARMONY_TARBALL))
        self.tearDown(); self.setUp()
        with self.assertRaisesRegex(release.ReleaseError, rf"missing asset {re.escape(HARMONY_NAME)}"):
            self.make_release(harmony=None)
        self.tearDown(); self.setUp()
        with self.assertRaisesRegex(release.ReleaseError, "differs from the pin"):
            self.make_release(harmony=b"swapped\n")

    def test_notice_files_are_required_in_the_zip(self):
        for omit in ("third_party/nimble-1.8.0/LICENSE", "third_party/tinycrypt/README.md",
                     "third_party/bearssl-0.6/LICENSE",
                     "third_party/linux-2.6.31-harmony/harmony-hub-4.15.600.config"):
            with self.subTest(omit=omit):
                with self.assertRaisesRegex(release.ReleaseError, "missing licence/notice files"):
                    self.make_release(omit=(omit,))
                self.tearDown(); self.setUp()

    def test_new_hub_files_have_destinations_and_tiers(self):
        manifest = self.make_release()
        by_path = {f["path"]: f for f in manifest["hub"]["files"]}
        self.assertEqual(by_path["payload/bin/codex_hubd"]["dest"], "/data/codex/bin/codex_hubd")
        self.assertEqual(by_path["payload/bin/codex_hubd"]["tier"], 1)
        self.assertEqual(by_path["payload/bin/codex_ble"]["dest"], "/data/codex/bin/codex_ble")
        self.assertEqual(by_path["payload/bin/codex_ble"]["tier"], 1)
        for rel in ("payload/scripts/hubd_service.sh", "payload/scripts/ble_service.sh",
                    "payload/scripts/codex_breadcrumb.sh", "payload/scripts/usb_port_service.sh"):
            self.assertEqual(by_path[rel]["dest"], "/data/codex/" + rel.rsplit("/", 1)[-1])
            self.assertEqual(by_path[rel]["mode"], "755")
            self.assertEqual(by_path[rel]["tier"], 3)

    def test_ios_ipa_is_optional_and_first_class(self):
        manifest = self.make_release(ios=True)
        self.verify()
        self.assertEqual(manifest["ios"], {"asset": f"melodious-ios-{VERSION}.ipa"})
        sums = release.parse_sums((self.dir / release.SUMS_NAME).read_text())
        self.assertIn(f"melodious-ios-{VERSION}.ipa", sums)
        self.tearDown(); self.setUp()
        manifest = self.make_release()
        self.assertNotIn("ios", manifest)

    def test_2x_release_without_kernel6_still_passes(self):
        manifest = self.make_release()
        self.assertNotIn("kernel6", manifest)
        self.verify()


class HubFilesDriftTest(unittest.TestCase):
    """release.py HUB_FILES vs install_webui.py, install_webui.ps1 and
    payload_bin_inventory.mjs.

    Every HUB_FILES entry must be a file build_inventory installs on a normal
    run: the MANIFEST-driven bin loop or an explicit Candidate(local=...).
    GATE_SCRIPT_SPECS is deliberately NOT counted as coverage: it only
    uploads a script on the --turn-off bootstrap path, so a file listed
    there alone never reaches a freshly installed hub (that is how
    hubd_service.sh and usb_port_service.sh were both missed).
    """

    def setUp(self):
        self.root = Path(__file__).resolve().parents[2]

    def inventory_install_names(self):
        node = shutil.which("node")
        script = self.root / "tools" / "payload_bin_inventory.mjs"
        if node:
            out = subprocess.run([node, str(script)], capture_output=True, text=True, check=True)
            return json.loads(out.stdout)["install"]
        # Fallback (same derivation the .mjs documents): MANIFEST md5 lines.
        names = []
        for line in (self.root / "payload/bin/MANIFEST.txt").read_text().splitlines():
            m = re.match(r"^([0-9a-f]{32})\s+(\S+)$", line)
            if m:
                names.append(m.group(2))
        return names

    @staticmethod
    def _payload_of(segments: str) -> str:
        return "payload/" + "/".join(re.findall(r'"([^"]+)"', segments))

    def py_candidates(self):
        """{payload rel: (dest, mode)} for every explicit build_inventory Candidate."""
        text = (self.root / "install_webui.py").read_text()
        found = {}
        # A destination may be a module-level string constant (for example
        # BUNDLED_PLUGIN_STAMP) instead of a literal: resolve it from the file.
        consts = dict(re.findall(r'^([A-Z][A-Z0-9_]*) = "([^"]+)"$', text, re.M))
        cand = re.compile(
            r'Candidate\(\s*(?:"([^"]+)"|([A-Z][A-Z0-9_]*))\s*,\s*"(\d+)"\s*,\s*"[^"]+"\s*,\s*local=PAYLOAD'
            r'((?:\s*/\s*"[^"]+")+)', re.S)
        for literal, const, mode, segments in cand.findall(text):
            dest = literal or consts.get(const)
            self.assertIsNotNone(dest, f"installer constant {const} not found")
            found[self._payload_of(segments)] = (dest, mode)
        return found

    def ps1_candidates(self):
        """The same map parsed from install_webui.ps1's Build-Inventory."""
        text = (self.root / "install_webui.ps1").read_text()
        found = {}
        # Same constant resolution as py_candidates, for $BundledPluginStamp.
        consts = dict(re.findall(r'^\$([A-Za-z][A-Za-z0-9_]*) = "([^"]+)"\r?$', text, re.M))
        cand = re.compile(
            r'New-Candidate\s+(?:"([^"]+)"|\$([A-Za-z][A-Za-z0-9_]*))\s+"(\d+)"\s+"[^"]+"\s+-Local\s+\(Join-Path \$Payload\s+"([^"]+)"\)')
        for literal, var, mode, rel in cand.findall(text):
            dest = literal or consts.get(var)
            self.assertIsNotNone(dest, f"installer constant ${var} not found")
            if "$" in dest or "$" in rel:
                continue  # the MANIFEST-driven bin loop, covered by the inventory
            found["payload/" + rel] = (dest, mode)
        return found

    def installer_payload_files(self):
        found = dict(self.py_candidates())
        for name in self.inventory_install_names():
            found[f"payload/bin/{name}"] = (f"/data/codex/bin/{name}", "755")
        return found

    def test_hub_files_match_installer_and_inventory(self):
        installed = self.installer_payload_files()
        self.assertEqual(set(installed), set(release.HUB_FILES),
                         "installer/HUB_FILES drift: a shipped file is not installed, "
                         "or an installed file is not shipped")
        for rel, (dest, mode) in installed.items():
            want_dest, want_mode, _tier = release.HUB_FILES[rel]
            self.assertEqual((want_dest, want_mode), (dest, mode), rel)
        for rel in release.HUB_FILES:
            self.assertTrue((self.root / rel).is_file(), f"HUB_FILES lists {rel}, not in the repo")

    def test_hub_zip_archive_paths_cover_every_hub_file(self):
        """The `git archive` path list carries every file hub_zip_files() requires."""
        for kernel6 in (False, True):
            paths = release.hub_zip_archive_paths(kernel6=kernel6)
            missing = [rel for rel in release.HUB_FILES
                       if not any(rel == p or rel.startswith(p + "/") for p in paths)]
            self.assertEqual(missing, [], f"kernel6={kernel6}")

    def test_payload_plugins_are_not_bundled(self):
        paths = release.hub_zip_archive_paths(kernel6=True)
        self.assertNotIn("payload/plugins", paths)
        plugins = self.root / "payload/plugins"
        self.assertEqual(list(plugins.glob("*.mpk")), [])
        self.assertEqual(list(plugins.glob("*.stamp")), [])
        for path in sorted(plugins.rglob("*")):
            if path.is_file():
                self.assertEqual(path.suffix, ".json", f"{path} is not a retained source manifest")

    def test_inventory_bins_match_hub_files(self):
        inv = set(self.inventory_install_names())
        hub_bins = {rel.split("/", 2)[-1] for rel in release.HUB_FILES if rel.startswith("payload/bin/")}
        self.assertEqual(inv, hub_bins)

    def test_powershell_installer_installs_the_same_files(self):
        """install_webui.ps1's candidate list is the same set, dest and mode."""
        self.assertEqual(self.ps1_candidates(), self.py_candidates())

    def test_gate_script_specs_are_installed_by_the_normal_run(self):
        """The --turn-off bootstrap list only refreshes files the installer ships."""
        text = (self.root / "install_webui.py").read_text()
        gate = re.compile(
            r'\(\s*"([^"]+)"\s*,\s*"(\d+)"\s*,\s*"[^"]+"\s*,\s*PAYLOAD'
            r'((?:\s*/\s*"[^"]+")+)', re.S)
        specs = {self._payload_of(segments): (dest, mode)
                 for dest, mode, segments in gate.findall(text)}
        self.assertTrue(specs)
        installed = self.installer_payload_files()
        for rel, (dest, mode) in specs.items():
            self.assertIn(rel, installed, f"GATE_SCRIPT_SPECS uploads {rel}, which no install run ships")
            self.assertEqual(installed[rel], (dest, mode), rel)

    def test_turn_off_bootstrap_paths_are_installed(self):
        """Every path the turn-off helper bootstraps is a destination the installer writes."""
        text = (self.root / "install_webui.py").read_text()
        for name in ("BOOTSTRAP_ALWAYS", "BOOTSTRAP_IF_PRESENT"):
            match = re.search(rf'^{name}="([^"]*)"', text, re.M)
            self.assertIsNotNone(match, name)
            dests = {dest for dest, _mode in self.installer_payload_files().values()}
            for path in match.group(1).split():
                self.assertIn(path, dests, f"{name} lists {path}, which no install run writes")

    def test_every_installed_service_script_is_turn_off_gated(self):
        """Each payload/scripts/*.sh the installers ship is in the turn-off
        bootstrap list (ble_service.sh was missing, so the gate check never
        refreshed it), and lands 755 under the post-install wiring."""
        text = (self.root / "install_webui.py").read_text()
        listed = set()
        for name in ("BOOTSTRAP_ALWAYS", "BOOTSTRAP_IF_PRESENT"):
            listed.update(re.search(rf'^{name}="([^"]*)"', text, re.M).group(1).split())
        wiring = text.split("def post_install_wiring(self)", 1)[1].split("\n    def ", 1)[0]
        for rel, (dest, mode) in self.installer_payload_files().items():
            if not rel.startswith("payload/scripts/") or not rel.endswith(".sh"):
                continue
            self.assertIn(dest, listed, f"{rel} is installed but the turn-off helper never gates it")
            self.assertEqual(mode, "755", rel)
            self.assertIn(dest, wiring, f"{rel} is not chmod'ed by the post-install wiring")
            self.assertTrue(os.access(self.root / rel, os.X_OK), f"{rel} has no execute bit in the repo")


class StageGplSourcesTest(unittest.TestCase):
    """The helper reads the same pins release.py checks; offline only."""

    def test_collect_pins_covers_every_release_asset(self):
        import stage_gpl_sources
        pins, _build = stage_gpl_sources.collect_pins()
        assets = {p["name"] for p in pins if p["release_asset"]}
        self.assertEqual(assets, {
            "busybox-1.37.0.tar.bz2", HARMONY_NAME,
            "linux-6.18.65.tar.xz", "musl-1.2.5.tar.gz", "wpa_supplicant-2.11.tar.gz",
            "libnl-tiny-40493a6.tar.gz", "wolfssl-5.9.4.tar.gz",
            "busybox-1.36.1.tar.bz2"})
        # licences recorded per component, not inferred from a binary
        by_name = {p["name"]: p for p in pins}
        self.assertEqual(by_name["musl-1.2.5.tar.gz"]["licence"], "MIT")
        self.assertEqual(by_name["wolfssl-5.9.4.tar.gz"]["licence"], "GPL-3.0-only")

    def test_repo_pins_cross_check_clean(self):
        import stage_gpl_sources
        pins, _build = stage_gpl_sources.collect_pins()
        self.assertEqual(stage_gpl_sources.cross_checks(pins), [])

    def test_linux_firmware_licences_are_under_licenses(self):
        import stage_gpl_sources
        _pins, build_text = stage_gpl_sources.collect_pins()
        urls = {f["name"]: f["url"] for f in stage_gpl_sources.firmware_licences(build_text)}
        for name in ("LICENCE.mediatek", "LICENCE.rtlwifi_firmware.txt"):
            with self.subTest(name):
                self.assertIn(f"/LICENSES/{name}?", urls[name])

    def test_hub_zip_archive_paths(self):
        plain = release.hub_zip_archive_paths(kernel6=False)
        self.assertIn("third_party/linux-2.6.31-harmony", plain)
        self.assertIn("third_party/nimble-1.8.0", plain)
        self.assertNotIn("build/kernel6-sprint1", plain)
        for p in (plain, release.hub_zip_archive_paths(kernel6=True)):
            self.assertNotIn("payload/plugins", p)
            self.assertIn("dropbear_source.py", p)
            self.assertIn(":(exclude)payload/bin/dropbearmulti", p)
        k6 = release.hub_zip_archive_paths(kernel6=True)
        self.assertTrue(any(p.startswith("third_party/wolfssl-") for p in k6))
        self.assertIn("build/kernel6-sprint1", k6)
        self.assertIn("tools/build_migrated_mtd4.py", release.KERNEL6_SOURCE_FILES)
        self.assertIn("tools/k6-stage-recovery.c", release.KERNEL6_SOURCE_FILES)
        self.assertIn("payload/scripts", k6)


if __name__ == "__main__":
    unittest.main()
