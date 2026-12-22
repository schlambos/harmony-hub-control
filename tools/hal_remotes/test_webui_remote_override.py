#!/usr/bin/env python3
"""Builds and runs test_webui_remote_override.c: the model picked for a paired
remote with a screen, through codex_webui's own dispatch, handler and file."""
from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CC = os.environ.get("CC") or shutil.which("cc")


@unittest.skipUnless(CC and os.name == "posix", "needs a C compiler")
class WebuiRemoteOverride(unittest.TestCase):
    def test_saved_by_rfid_and_kept_by_a_new_process(self):
        sources = (ROOT / "payload/source/webui/SOURCES").read_text(encoding="utf-8").split()
        others = [s for s in sources if not s.endswith(("/main.c", "/routes_remotes.c"))]
        with tempfile.TemporaryDirectory(prefix="webui-remote-override-") as tmp:
            exe = Path(tmp) / "test"
            paths = {
                "REMOTE_MODELS_CONF": "remote_models.conf",
                "REMOTES_CACHE_FILE": "remotes-cache.txt",
                "RF_PAIR_LOCK": "rf-pair.lock",
                "WEBUI_AUTH_CONFIG": "webui_auth.conf",
            }
            build = subprocess.run(
                [CC, "-std=gnu99", "-O1", "-w", "-I", "payload/source", "-I", "payload/source/webui",
                 *(f'-D{name}="{tmp}/{file}"' for name, file in paths.items()), "-o", str(exe),
                 "tools/hal_remotes/test_webui_remote_override.c", *others],
                cwd=ROOT, capture_output=True, text=True,
            )
            self.assertEqual(build.returncode, 0, build.stderr)
            for step in ("save", "restart"):
                run = subprocess.run([str(exe), step], capture_output=True, text=True, timeout=120)
                self.assertEqual(run.returncode, 0, step + "\n" + run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
