"""The on-demand Dropbear fetch: pinned, in memory, and never on disk."""

from __future__ import annotations

import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve()
REPO = next(p for p in HERE.parents if (p / "build" / "pins" / "dropbearmulti").is_file())
sys.path.insert(0, str(REPO))

import dropbear_source as ds  # noqa: E402

PINNED = (REPO / "payload" / "bin" / "dropbearmulti").read_bytes()
API = f"https://api.github.com/repositories/{ds.REPOSITORY_ID}/releases/tags/v2.6.0-rc4"
ASSET = (
    "https://github.com/schlambos/harmony-hub-control/releases/download/v2.6.0-rc4/dropbearmulti"
)


def release_json(url: str = ASSET, name: str = "dropbearmulti") -> bytes:
    return json.dumps(
        {"tag_name": "v2.6.0-rc4", "assets": [{"name": name, "browser_download_url": url}]}
    ).encode()


class Opener:
    """A fake GitHub: records every URL and answers from a map."""

    def __init__(self, bodies: dict[str, bytes], final: dict[str, str] | None = None):
        self.bodies = bodies
        self.final = final or {}
        self.urls: list[str] = []

    def __call__(self, url: str, _timeout: int):
        self.urls.append(url)
        if url not in self.bodies:
            raise OSError(f"no route to {url}")
        return self.bodies[url], self.final.get(url, url)


class PinTest(unittest.TestCase):
    def test_the_pin_matches_the_build_scripts_pin_and_the_binary(self):
        pin = (REPO / "build" / "pins" / "dropbearmulti").read_text()
        self.assertIn(f"SHA256={ds.DROPBEAR_SHA256}", pin)
        self.assertIn(f"SIZE={ds.DROPBEAR_SIZE}", pin)
        self.assertEqual(ds.sha256(PINNED), ds.DROPBEAR_SHA256)
        self.assertEqual(len(PINNED), ds.DROPBEAR_SIZE)

    def test_the_hub_root_tool_ships_the_same_build(self):
        self.assertEqual(
            ds.sha256((REPO / "tools" / "hub-root" / "dropbearmulti").read_bytes()),
            ds.DROPBEAR_SHA256,
        )


class VerifyTest(unittest.TestCase):
    def test_the_pinned_build_is_accepted(self):
        self.assertEqual(ds.verify(PINNED), PINNED)

    def test_anything_else_is_refused_with_a_plain_message(self):
        for bad in (b"", b"dropbearmulti\n", PINNED[:-1], PINNED + b"\0"):
            with self.subTest(length=len(bad)), self.assertRaises(ds.DropbearSourceError) as caught:
                ds.verify(bad)
            self.assertIn("SHA-256 mismatch", str(caught.exception))
            self.assertIn("Nothing was used", str(caught.exception))


class LocalFileTest(unittest.TestCase):
    def test_a_local_file_is_the_offline_fallback(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "dropbearmulti"
            path.write_bytes(PINNED)
            data, source = ds.load(local_path=path, opener=Opener({}))
            self.assertEqual(data, PINNED)
            self.assertEqual(source, str(path))

    def test_a_local_file_with_the_wrong_build_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "dropbearmulti"
            path.write_bytes(b"not the build")
            with self.assertRaises(ds.DropbearSourceError) as caught:
                ds.load(local_path=path)
            self.assertIn("SHA-256 mismatch", str(caught.exception))

    def test_a_missing_local_file_says_so_plainly(self):
        with self.assertRaises(ds.DropbearSourceError) as caught:
            ds.load(local_path="/nonexistent/dropbearmulti")
        self.assertIn("Couldn't read that dropbearmulti file", str(caught.exception))


class FetchTest(unittest.TestCase):
    def test_fetch_verifies_and_returns_bytes_without_touching_the_disk(self):
        opener = Opener({API: release_json(), ASSET: PINNED})
        with tempfile.TemporaryDirectory() as tmp:
            previous = os.getcwd()
            os.chdir(tmp)
            try:
                data = ds.fetch("v2.6.0-rc4", opener=opener)
                self.assertEqual(data, PINNED)
                self.assertEqual(os.listdir(tmp), [])
            finally:
                os.chdir(previous)
        self.assertEqual(opener.urls, [API, ASSET])

    def test_a_tampered_download_is_refused_and_nothing_is_returned(self):
        opener = Opener({API: release_json(), ASSET: b"tampered"})
        with self.assertRaises(ds.DropbearSourceError) as caught:
            ds.fetch("v2.6.0-rc4", opener=opener)
        self.assertIn("SHA-256 mismatch", str(caught.exception))

    def test_a_release_without_the_asset_says_so(self):
        opener = Opener({API: release_json(name="other.bin")})
        with self.assertRaises(ds.DropbearSourceError) as caught:
            ds.fetch("v2.6.0-rc4", opener=opener)
        self.assertIn("no Dropbear SSH server to download", str(caught.exception))

    def test_an_asset_url_outside_the_project_is_refused(self):
        for url in (
            "https://cdn.example.com/dropbearmulti",
            "http://github.com/schlambos/harmony-hub-control/releases/download/x/dropbearmulti",
            "https://github.com/other/repo/releases/download/x/dropbearmulti",
            "https://api.github.com/repositories/1/releases/assets/2",
            "https://github.com:8443/schlambos/harmony-hub-control/x",
        ):
            with self.subTest(url=url):
                opener = Opener({API: release_json(url=url)})
                with self.assertRaises(ds.DropbearSourceError) as caught:
                    ds.fetch("v2.6.0-rc4", opener=opener)
                self.assertIn("no Dropbear SSH server", str(caught.exception))

    def test_a_redirect_to_another_host_is_refused(self):
        opener = Opener(
            {API: release_json(), ASSET: PINNED},
            final={ASSET: "https://evil.example.com/dropbearmulti"},
        )
        with self.assertRaises(ds.DropbearSourceError) as caught:
            ds.fetch("v2.6.0-rc4", opener=opener)
        self.assertIn("Couldn't download the Dropbear", str(caught.exception))

    def test_a_redirect_to_release_assets_is_accepted_and_other_hosts_refused(self):
        opener = Opener(
            {API: release_json(), ASSET: PINNED},
            final={ASSET: "https://release-assets.githubusercontent.com/github-production-release-asset/1/dropbearmulti"},
        )
        self.assertEqual(ds.fetch("v2.6.0-rc4", opener=opener), PINNED)

        for bad_final in (
            "https://evil.example.com/dropbearmulti",
            "https://release-assets.githubusercontent.com.evil.example/dropbearmulti",
            "http://release-assets.githubusercontent.com/github-production-release-asset/1/dropbearmulti",
        ):
            with self.subTest(final=bad_final):
                bad_opener = Opener({API: release_json(), ASSET: PINNED}, final={ASSET: bad_final})
                with self.assertRaises(ds.DropbearSourceError) as caught:
                    ds.fetch("v2.6.0-rc4", opener=bad_opener)
                self.assertIn("Couldn't download the Dropbear", str(caught.exception))

    def test_a_network_failure_is_plain(self):
        opener = Opener({})
        with self.assertRaises(ds.DropbearSourceError) as caught:
            ds.fetch("v2.6.0-rc4", opener=opener)
        self.assertIn("Couldn't download the Dropbear", str(caught.exception))
        self.assertIn("internet connection", str(caught.exception))

    def test_the_latest_release_is_used_when_no_tag_is_given(self):
        latest = release_json()
        opener = Opener({ds.RELEASES_URL + "?per_page=20": b"[{}," + latest + b"]", ASSET: PINNED})
        self.assertEqual(ds.fetch(opener=opener), PINNED)
        self.assertEqual(opener.urls[0], ds.RELEASES_URL + "?per_page=20")

    def test_a_bundled_file_is_used_before_the_network(self):
        opener = Opener({})
        data, source = ds.load(bundled_path=REPO / "tools" / "hub-root" / "dropbearmulti", opener=opener)
        self.assertEqual(data, PINNED)
        self.assertEqual(opener.urls, [])
        self.assertTrue(source.endswith("dropbearmulti"))


class TagTest(unittest.TestCase):
    def test_tags_for_hub_and_desktop_releases(self):
        self.assertEqual(ds.tag_for_version("2.6.0-rc4"), "v2.6.0-rc4")
        self.assertEqual(ds.tag_for_version("2.6.0-rc4", "desktop"), "desktop-v2.6.0-rc4")
        self.assertEqual(ds.tag_for_version("v2.6.0-rc4"), "v2.6.0-rc4")
        self.assertEqual(ds.tag_for_version(""), "")

    def test_the_installer_version_comes_from_the_hub_zip_folder(self):
        self.assertEqual(
            ds.version_from_installer("/tmp/melodious-hub-2.6.0-rc4/install_webui.py"), "2.6.0-rc4"
        )
        self.assertEqual(ds.version_from_installer("/tmp/somewhere/install_webui.py"), "")


if __name__ == "__main__":
    unittest.main()
