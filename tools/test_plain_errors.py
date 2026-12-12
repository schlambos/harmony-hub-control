#!/usr/bin/env python3
"""Plain-error catalog tests for install_webui.py (onboarding Part 1).

Run from the repo root: python3 tools/test_plain_errors.py
"""

import importlib.util
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location("install_webui", ROOT / "install_webui.py")
assert spec is not None and spec.loader is not None
install_webui = importlib.util.module_from_spec(spec)
spec.loader.exec_module(install_webui)

KNOWN = [
    ("TDE gate stayed closed after marker write attempts", "tde_gate"),
    ("write /etc/tdeenable failed: code=203 error=Firmware download in progress", "tde_gate"),
    ("BLOCKED_ROLLBACK_CAPACITY - not enough free RAM", "rollback_capacity"),
    ("BLOCKED_CAPACITY - not enough free flash: about 900 KB needed", "capacity_flash"),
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

    def test_plain_wording_has_no_exclamation_em_dash_or_arrow(self):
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
