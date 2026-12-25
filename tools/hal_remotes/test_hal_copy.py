#!/usr/bin/env python3
"""codex_usbeth hal-copy builds, on the hub, the copy the installers build.

    HAL_STOCK=/path/to/stock/hal  python3 tools/hal_remotes/test_hal_copy.py

Logitech's hal is not in this repository: without HAL_STOCK only the edits are
checked, over made-up bytes. HAL_OLD names a copy from before wifi.status.
"""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("cc")
PATCH = json.loads((ROOT / "payload/helpers/hal_remotes_patch.json").read_text(encoding="utf-8"))
MULTI = json.loads((ROOT / "payload/helpers/hal_multiremote_patch.json").read_text(encoding="utf-8"))


def patched(data: bytes, doc: dict) -> bytes:
    out = bytearray(data)
    for e in doc["edits"]:
        offset, new = int(e["offset"], 16), bytes.fromhex(e["patched"])
        out[offset : offset + len(new)] = new
    return bytes(out)


@unittest.skipUnless(CC and os.name == "posix", "needs a C compiler")
class HalCopy(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix="hal-copy-"))
        cls.addClassCleanup(shutil.rmtree, cls.tmp, True)
        # /data stands for a flash with "$FREE_KB" free (unset: unknown).
        (cls.tmp / "main.c").write_text(
            "#include <stdlib.h>\n#include <sys/statvfs.h>\n"
            "static int fake_statvfs(const char *path, struct statvfs *st) {\n"
            "    const char *kb = getenv(\"FREE_KB\");\n"
            "    (void)path;\n    if (!kb) return -1;\n"
            "    st->f_frsize = 1024; st->f_bavail = atoi(kb);\n    return 0;\n}\n"
            "#define statvfs(path, st) fake_statvfs(path, st)\n"
            f'#include "{ROOT}/payload/source/codex_usbeth.c"\n'
        )
        done = subprocess.run([CC, "-std=gnu99", "-w", "-o", str(cls.tmp / "codex_usbeth"), str(cls.tmp / "main.c")],
                              capture_output=True, text=True)  # fmt: skip
        if done.returncode:
            raise RuntimeError(done.stderr)

    def build(self, data: bytes, **env: str) -> tuple[int, bytes | None, str]:
        src, out = self.tmp / "hal", self.tmp / "out"
        src.write_bytes(data)
        out.unlink(missing_ok=True)
        done = subprocess.run([str(self.tmp / "codex_usbeth"), "hal-copy", str(src), str(out)],
                              env={**os.environ, **env}, capture_output=True, text=True)  # fmt: skip
        if out.exists():
            self.assertEqual(out.stat().st_mode & 0o777, 0o755)
        return done.returncode, out.read_bytes() if out.exists() else None, done.stderr

    def test_writes_every_edit_and_nothing_else(self):
        data = b"".join(hashlib.sha256(str(i).encode()).digest() for i in range(PATCH["size"] // 32 + 1))[: PATCH["size"]]
        self.assertEqual(self.build(data), (0, patched(data, PATCH), ""))

    def test_refuses_another_size(self):
        for size in (0, PATCH["size"] - 1, PATCH["size"] + 1):
            code, out, err = self.build(b"x" * size)
            self.assertEqual((code, out), (1, None))
            self.assertIn("not the hal this was made for", err)

    def test_needs_the_installers_free_flash(self):
        data = b"x" * PATCH["size"]
        self.assertEqual(self.build(data, FREE_KB="483")[:2], (1, None))
        self.assertIn("483 KB needed", self.build(data, FREE_KB="106")[2])
        self.assertEqual(self.build(data, FREE_KB="484")[0], 0)

    @unittest.skipUnless(os.environ.get("HAL_STOCK"), "needs HAL_STOCK (stock hal 4.15.600)")
    def test_same_file_as_the_installers(self):
        stock = Path(os.environ["HAL_STOCK"]).read_bytes()
        self.assertEqual(hashlib.md5(stock).hexdigest(), PATCH["stock_md5"])
        inputs = {"stock": stock, "multi-remote": patched(stock, MULTI)}
        if os.environ.get("HAL_OLD"):
            inputs["old copy"] = Path(os.environ["HAL_OLD"]).read_bytes()
        for name, data in inputs.items():
            with self.subTest(name):
                code, out, err = self.build(data)
                self.assertEqual((code, err), (0, ""))
                self.assertEqual(hashlib.md5(out).hexdigest(), PATCH["patched_md5"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
