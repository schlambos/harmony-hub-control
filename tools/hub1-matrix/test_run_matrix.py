#!/usr/bin/env python3
"""Offline tests for run_matrix.py parsing helpers. No hub, no writes.

Run from the repo root: python3 tools/hub1-matrix/test_run_matrix.py
"""

import importlib.util
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("run_matrix", ROOT / "tools/hub1-matrix/run_matrix.py")
assert spec is not None and spec.loader is not None
run_matrix = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run_matrix)


class HelperTests(unittest.TestCase):
    def test_hub_file_dests_match_desktop_updater(self):
        text = (ROOT / "desktop/src/hub-update.js").read_text(encoding="utf8")
        dests = run_matrix.parse_hub_file_dests(text)
        self.assertIn("/data/codex/bin/codex_webui", dests)
        self.assertIn("/usr/sbin/dropbearkey", dests)
        self.assertGreater(len(dests), 20)

    def test_verdict_of_takes_the_last_verdict(self):
        out = "verdict=ALLOWED\nverdict=BLOCKED_CAPACITY\n"
        self.assertEqual(run_matrix.verdict_of(out), "BLOCKED_CAPACITY")
        self.assertIsNone(run_matrix.verdict_of("no verdict here"))

    def test_filler_and_ram_math(self):
        self.assertEqual(run_matrix.filler_kib(1024 * 1024, 260), 764)
        self.assertEqual(run_matrix.filler_kib(100 * 1024, 260), 0)
        self.assertEqual(run_matrix.ram_alloc_mb(25 * 1024), 25 - 5 - 1)
        self.assertEqual(run_matrix.ram_alloc_mb(1024), 1)

    def test_parse_memfree_and_probe(self):
        self.assertEqual(run_matrix.parse_memfree_kb("MemFree: 25100 kB\n"), 25100)
        self.assertIsNone(run_matrix.parse_memfree_kb("nothing"))
        line = "flash type=0x1 total_bytes=5242880 free_bytes=900000 avail_bytes=800000 path=/data"
        self.assertEqual(run_matrix.parse_probe_avail(line, "/data"), 800000)
        self.assertIsNone(run_matrix.parse_probe_avail(line, "/pkg"))

    def test_expectations(self):
        base = {
            "python_verdict": "ALLOWED",
            "desktop_hub_id_yes": True,
            "extender_reported": False,
            "ng_link_reported": False,
        }
        self.assertTrue(run_matrix.expect("clean", base)[0])
        self.assertTrue(run_matrix.expect(
            "flash", {**base, "python_verdict": "BLOCKED_CAPACITY", "flash_required_bytes": 900000, "flash_free_bytes": 260000})[0])
        self.assertTrue(run_matrix.expect(
            "flash", {**base, "flash_required_bytes": 131419, "flash_free_bytes": 241664})[0])
        self.assertFalse(run_matrix.expect(
            "flash", {**base, "flash_required_bytes": 900000, "flash_free_bytes": 260000})[0])
        self.assertTrue(run_matrix.expect("ram", {**base, "python_verdict": "BLOCKED_ROLLBACK_CAPACITY"})[0])
        self.assertTrue(run_matrix.expect("moosehead", {**base, "extender_reported": True})[0])
        self.assertTrue(run_matrix.expect("nglink", {**base, "ng_link_reported": True})[0])

    def test_hub_version_reads_the_header(self):
        self.assertRegex(run_matrix.hub_version(), r"^\d+\.\d+\.\d+")


if __name__ == "__main__":
    unittest.main()
