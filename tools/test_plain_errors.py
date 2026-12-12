#!/usr/bin/env python3
"""Plain-error catalog tests for install_webui.py (onboarding Part 1).

Run from the repo root: python3 tools/test_plain_errors.py
"""

import importlib.util
import json
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location("install_webui", ROOT / "install_webui.py")
assert spec is not None and spec.loader is not None
install_webui = importlib.util.module_from_spec(spec)
spec.loader.exec_module(install_webui)

SURFACES = {
    "desktop catalog": ROOT / "desktop/src/plain-errors.js",
    "wizard": ROOT / "desktop/src/wizard/flow.js",
    "Python installer": ROOT / "install_webui.py",
    "PowerShell installer": ROOT / "install_webui.ps1",
}

KNOWN = [
    ("TDE gate stayed closed after marker write attempts", "tde_gate"),
    ("write /etc/tdeenable failed: code=203 error=Firmware download in progress", "tde_gate"),
    ("BLOCKED_ROLLBACK_CAPACITY - not enough free RAM", "rollback_capacity"),
    ("This hub cannot hold the files this update needs to stage, in RAM or on /cache flash, even one file at a time.", "rollback_capacity"),
    ("This hub can't hold this update: it needs about 4200 kB of free memory (1000 kB free) or an unknown amount of /cache flash, even one file at a time.", "rollback_capacity"),
    ("/data/codex/bin/codex_webui alone needs 900000 bytes of RAM (700000 staged + 200000 rollback)", "rollback_capacity"),
    ("this update needs 4200000 bytes of RAM (3000000 staged + 1000000 rollback + 262144 handoff + 4194304 margin; 1048576 usable) or 5000000 bytes of /cache flash", "rollback_capacity"),
    ("The hub doesn't have enough free memory for a safe update (1000 kB free, 5000 kB needed).", "rollback_capacity"),
    ("Not enough free RAM for the staged files and their rollback copies (5000 bytes needed, 1000 usable), so they are staged on /cache flash instead.", "ram_short_staging"),
    ("Neither RAM nor /cache flash can hold all 4 changed files at once, so the install runs in 2 batches.", "batch_install"),
    ("Sending batch 1 of 2 (3 files) to the hub", "batch_install"),
    ("a Logitech firmware update is staged there (/cache/tempOta4.15.600.zip)", "cache_firmware_guard"),
    ("the /cache update check didn't answer (exit 1)", "cache_firmware_guard"),
    ("only 500000 bytes are free there; at least 1048576 are left for the hub's own logs and firmware updates", "cache_space"),
    ("BLOCKED_CAPACITY - not enough free flash: about 900 KB needed", "capacity_flash"),
    ("The hub doesn't have enough free flash for this update: it is about 44 KB short (97 KB free), even with older backup generations removed.", "capacity_flash"),
    ("BLOCKED_CONFIGURATION_UNCERTAINTY - state is missing", "config_uncertain"),
    ("BLOCKED_VALIDATION_FAILURE - staging validation failed", "validation"),
    ("Web UI did not become reachable on port 8080 within 60 seconds", "webui_unreachable"),
    ("ssh exited with null", "ssh_ended"),
    ("write EPIPE", "ssh_ended"),
    ("REMOTE HOST IDENTIFICATION HAS CHANGED", "host_key_changed"),
    ("Permission denied (publickey)", "ssh_key_refused"),
    ("No Harmony Hub USB HID device (046D:C129) found.", "no_usb_hid"),
    ("Invalid Wi-Fi SSID.", "invalid_ssid"),
    ("Hub ID is required.", "hub_id"),
    ("ssh timed out after 90000 ms", "timeout"),
]


class PlainErrorForTests(unittest.TestCase):
    def test_every_known_raw_error_maps_to_its_plain_key(self):
        for raw, key in KNOWN:
            plain = install_webui.plain_error_for(raw)
            self.assertIsNotNone(plain, raw)
            assert plain is not None
            self.assertEqual(plain[0], key, raw)
            self.assertTrue(plain[1], raw)
            self.assertTrue(plain[2], raw)

    def test_unknown_error_has_no_plain_entry(self):
        self.assertIsNone(install_webui.plain_error_for("some brand new failure"))
        self.assertIsNone(install_webui.plain_error_for(""))

    def test_every_blocked_verdict_has_a_plain_key(self):
        for verdict, key in install_webui.VERDICT_PLAIN_KEY.items():
            plain = install_webui.plain_error_for(verdict)
            self.assertIsNotNone(plain, verdict)
            assert plain is not None
            self.assertEqual(plain[0], key, verdict)

    def test_new_installer_refusals_are_plain(self):
        for raw in (
            "Not enough free RAM for the staged files and their rollback copies",
            "so the install runs in 2 batches",
            "a Logitech firmware update is staged there",
            "at least 1048576 are left for the hub's own logs and firmware updates",
            "this hub cannot hold the files this update needs to stage",
            "even with older backup generations removed",
        ):
            self.assertTrue(install_webui.plain_error_for(raw), raw)

    def test_new_installer_refusals_appear_in_the_preflight_report(self):
        """#455/#460 text must carry the catalog's plain sentence."""
        for key, raw in (
            ("ram_short_staging", "Not enough free RAM for the staged files and their rollback copies"),
            ("batch_install", "so the install runs in 2 batches"),
            ("cache_firmware_guard", "a Logitech firmware update is staged there"),
            ("cache_space", "at least 1048576 are left for the hub's own logs and firmware updates"),
            ("rollback_capacity", "this hub cannot hold the files this update needs to stage"),
            ("capacity_flash", "even with older backup generations removed"),
        ):
            plain = install_webui.plain_error_for(raw)
            self.assertIsNotNone(plain, raw)
            assert plain is not None
            self.assertEqual(plain[0], key, raw)

    def test_new_installer_messages_use_the_same_plain_words_on_every_surface(self):
        """#455 and #460 added the RAM, /cache, batch and flash refusals.
        Each plain sentence and next step must be identical in the desktop
        catalog, the wizard copy, and both installers."""
        for key in (
            "ram_short_staging",
            "batch_install",
            "cache_firmware_guard",
            "cache_space",
            "rollback_capacity",
            "capacity_flash",
        ):
            what, nxt = next(
                (what, nxt) for entry_key, _pattern, what, nxt in install_webui.PLAIN_ERRORS if entry_key == key
            )
            for surface, path in SURFACES.items():
                text = path.read_text(encoding="utf-8")
                self.assertIn(what, text, f"{surface} is missing {key} what")
                self.assertIn(nxt, text, f"{surface} is missing {key} next")

    def test_new_installer_messages_map_in_the_desktop_catalog_too(self):
        """The JS catalog carries the same keys and the same plain wording."""
        js = SURFACES["desktop catalog"].read_text(encoding="utf-8")
        entries = re.findall(
            r'key: "([a-z_]+)",\s*pattern: .*?\bwhat: "([^"]*)",\s*next: "([^"]*)",',
            js,
            re.S,
        )
        js_by_key = {key: (what, nxt) for key, what, nxt in entries}
        for key, _pattern, what, nxt in install_webui.PLAIN_ERRORS:
            self.assertIn(key, js_by_key)
            self.assertEqual(js_by_key[key], (what, nxt), key)
        for _key, search, what, nxt in install_webui.PLAIN_ERRORS:
            for text in (what, nxt):
                self.assertNotIn("!", text)
                self.assertNotIn("\u2013", text)
                self.assertNotIn("\u2014", text)
                self.assertNotIn("\u2192", text)
            # every catalog pattern must be a valid search string
            self.assertTrue(search)


if __name__ == "__main__":
    unittest.main()
