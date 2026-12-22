#!/usr/bin/env python3
"""check_payload_budget.py's Layout R model must run, and must fail on growth.

    python3 -m unittest tools/ci/test_payload_budget.py
"""
import contextlib
import hashlib
import importlib.util
import io
import random
import shutil
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("check_payload_budget", HERE / "check_payload_budget.py")
budget = importlib.util.module_from_spec(spec)
spec.loader.exec_module(budget)

ROOT = budget.ROOT
DROPBEAR = "/data/codex/bin/dropbearmulti"
LUA = "payload/activity/codexactivity.lua"


class LayoutRPayloadBudget(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.installer = budget.load_installer()
        cls.builder = budget.load_builder()
        cls.hub_files = cls.builder._load_hub_files_from_release_py(ROOT / "tools/releases/release.py")

    def tree(self) -> Path:
        """A throwaway copy of the payload files a 3.0 image installs."""
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        for rel in [*self.hub_files, "payload/bin/MANIFEST.txt", "payload/bin/dropbearmulti",
                    "tools/releases/release.py"]:
            (root / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / rel, root / rel)
        return root

    def check(self, root: Path) -> tuple[int, str]:
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            rc = budget.check_layout_r(self.installer, self.builder, root)
        return rc, out.getvalue()

    def test_the_tree_is_checked_not_skipped(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            rc = budget.main([])
        self.assertEqual(rc, 0, out.getvalue())
        self.assertNotIn("SKIP", out.getvalue())
        self.assertIn("bytes estimated on JFFS2", out.getvalue())
        self.assertIn("not proof that a real hub's migrated data fits", out.getvalue())

    def test_the_inventory_is_what_a_6_18_hub_gets(self):
        inventory = budget.layout_r_inventory(self.builder)
        self.assertFalse([d for d in inventory if "/usb-net/" in d or d.endswith((".mpk", ".stamp"))])
        self.assertEqual(hashlib.md5(inventory[DROPBEAR]).hexdigest(), self.installer.DROPBEAR_PIN_MD5)
        installer = self.installer.Installer.__new__(self.installer.Installer)
        installer.args = self.installer.parse_args(["--hub-host", "budget"])
        installer.hub_id = "1"
        installer.is_kernel6 = True
        installer.build_inventory()
        self.assertEqual(set(inventory), {c.dest for c in installer.candidates if c.kind != "config"})

    def test_a_bundled_plugin_package_fails(self):
        root = self.tree()
        self.assertEqual(self.check(root)[0], 0)
        (root / "payload/plugins").mkdir()
        (root / "payload/plugins/com.melodious.webos.mpk").write_bytes(b"MPK1")
        rc, out = self.check(root)
        self.assertEqual(rc, 1, out)
        self.assertIn("com.melodious.webos.mpk", out)

    def test_a_bundled_plugin_stamp_fails(self):
        root = self.tree()
        release = root / "tools/releases/release.py"
        release.write_text(release.read_text(encoding="utf-8").replace(
            "HUB_FILES = {\n", 'HUB_FILES = {\n    "payload/webos": '
            '("/data/codex/plugins/bundled/com.melodious.webos.stamp", "644", 3),\n', 1), encoding="utf-8")
        (root / "payload/webos").write_bytes(b"1\n")
        rc, out = self.check(root)
        self.assertEqual(rc, 1, out)
        self.assertIn("com.melodious.webos.stamp", out)

    def grow(self, extra: int) -> tuple[int, str]:
        root = self.tree()
        with open(root / LUA, "ab") as f:
            f.write(random.Random(0).randbytes(extra))  # incompressible
        return self.check(root)

    def test_growth_past_the_cap_fails_and_names_the_files(self):
        rc, out = self.grow(65536)
        self.assertEqual(rc, 1, out)
        self.assertIn("over its regression cap", out)
        self.assertIn("codexactivity.lua", out)
        self.assertNotIn("under its floor", out)

    def test_a_payload_that_breaks_the_floor_fails(self):
        rc, out = self.grow(2 * 1024 * 1024)
        self.assertEqual(rc, 1, out)
        self.assertIn("under its floor", out)


if __name__ == "__main__":
    unittest.main()
