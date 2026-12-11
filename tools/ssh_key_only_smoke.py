#!/usr/bin/env python3
"""Smoke test for key-only SSH (#299): /data/codex/ssh_key_only.conf.

Runs the real payload/scripts/dropbear wrapper, and the Dropbear block cut out
of payload/scripts/init.sh, with /bin/sh in a temporary directory: the hub
paths point there, and Dropbear, ps and killall are stand-ins that record what
they were asked to do. Nothing outside the temporary directory is touched; the
test refuses to run if the block names any other absolute path.

Run from the repo root: python3 tools/ssh_key_only_smoke.py
"""

import re
import shutil
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
INIT = ROOT / "payload" / "scripts" / "init.sh"
WRAPPER = ROOT / "payload" / "scripts" / "dropbear"
DROPBEAR = "/data/codex/bin/dropbear"
CONF = "/data/codex/ssh_key_only.conf"
SBIN = "/usr/sbin/dropbear"


def dropbear_block() -> str:
    text = INIT.read_text()
    m = re.search(r"^if \[ -x /data/codex/bin/dropbear \]; then\n.*?^fi\n", text, re.M | re.S)
    if not m:
        raise AssertionError("init.sh has no Dropbear block")
    return m.group(0)


class KeyOnlySsh(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ssh-key-only-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.bin = self.tmp / "bin"
        self.bin.mkdir()
        self.dropbear = self.tmp / "dropbear"
        self.conf = self.tmp / "ssh_key_only.conf"
        self.sbin = self.tmp / "sbin-dropbear"
        self.log = self.tmp / "calls.log"
        self.ps_out = self.tmp / "ps.out"
        self.ps_out.write_text("")
        # Dropbear: records its arguments.
        self.script(self.dropbear, f'echo "dropbear $*" >> {self.log}\n')
        # ps lists what self.ps_out holds; killall records the call.
        self.script(self.bin / "ps", f"cat {self.ps_out}\n")
        self.script(self.bin / "killall", f'echo "killall $*" >> {self.log}\n')

    def script(self, path: Path, body: str):
        path.write_text("#!/bin/sh\n" + body)
        path.chmod(path.stat().st_mode | stat.S_IXUSR)

    def relocate(self, text: str) -> str:
        return text.replace(DROPBEAR, str(self.dropbear)).replace(CONF, str(self.conf)).replace(SBIN, str(self.sbin))

    def calls(self) -> list[str]:
        return self.log.read_text().splitlines() if self.log.exists() else []

    def run_wrapper(self, path: Path) -> str:
        subprocess.run(["/bin/sh", str(path), "-R", "-p", "22"], check=True, env={"PATH": f"{self.bin}:/usr/bin:/bin"})
        return self.calls()[-1]

    def run_block(self):
        block = dropbear_block()
        # init.sh writes the wrapper to SBIN + ".codex-new" and renames it in.
        others = set(re.findall(r"(?<![\w$])/[\w./-]+", block)) - {DROPBEAR, CONF, SBIN, SBIN + ".codex-new", "/dev/null", "/bin/sh"}
        self.assertEqual(others, set(), "the block names paths this test doesn't redirect")
        r = subprocess.run(["/bin/sh", "-c", self.relocate(block) + "echo boot-continues\n"],
                           capture_output=True, text=True, env={"PATH": f"{self.bin}:/usr/bin:/bin"})
        self.assertIn("boot-continues", r.stdout, r.stderr)

    def installed_wrapper(self) -> Path:
        path = self.tmp / "payload-dropbear"
        path.write_text(self.relocate(WRAPPER.read_text()))
        path.chmod(0o755)
        return path

    # -- the start command

    def test_setting_on_starts_dropbear_with_s_g(self):
        self.conf.write_text("1\n")
        self.assertEqual(self.run_wrapper(self.installed_wrapper()), "dropbear -K 300 -s -g -R -p 22")

    def test_setting_off_or_missing_starts_dropbear_without_s_g(self):
        self.assertEqual(self.run_wrapper(self.installed_wrapper()), "dropbear -K 300 -R -p 22")
        for value in ("0\n", "", "yes\n"):
            self.conf.write_text(value)
            self.assertNotIn("-s -g", self.run_wrapper(self.installed_wrapper()), repr(value))

    def test_init_writes_the_same_wrapper_as_the_payload(self):
        """The boot writes /usr/sbin/dropbear byte for byte as the installer
        and the desktop update install it, so the setting (in /data) is read
        the same way whichever put the wrapper there last."""
        self.run_block()
        self.assertEqual(self.sbin.read_text(), self.relocate(WRAPPER.read_text()))
        self.assertTrue(self.sbin.stat().st_mode & stat.S_IXUSR)

    def test_setting_survives_an_update(self):
        """An update replaces the wrapper and leaves /data/codex alone: the
        setting is still read after it."""
        self.conf.write_text("1\n")
        self.run_block()
        self.sbin.write_text("#!/bin/sh\nexec old-wrapper\n")  # what the hub had before
        updated = self.installed_wrapper()  # the update installs the payload wrapper
        self.assertEqual(self.conf.read_text(), "1\n")
        self.assertIn("-s -g", self.run_wrapper(updated))

    # -- what the boot does with a Dropbear already running

    def test_boot_with_setting_on_restarts_a_password_dropbear(self):
        self.conf.write_text("1\n")
        self.ps_out.write_text(" 300 root  1234 S  /data/codex/bin/dropbear -K 300 -R -p 22\n")
        self.run_block()
        self.assertEqual(self.calls(), ["killall dropbear", "dropbear -K 300 -s -g"])

    def test_boot_with_setting_on_keeps_a_key_only_dropbear(self):
        self.conf.write_text("1\n")
        self.ps_out.write_text(" 300 root  1234 S  /data/rootssh/bin/dropbear -s -g -K 300 -R -E -p 22\n")
        self.run_block()
        self.assertEqual(self.calls(), [])

    def test_boot_with_setting_off_restarts_a_key_only_dropbear(self):
        self.ps_out.write_text(" 300 root  1234 S  /data/codex/bin/dropbear -K 300 -s -g\n")
        self.run_block()
        self.assertEqual(self.calls(), ["killall dropbear", "dropbear -K 300"])

    def test_boot_with_nothing_running_starts_one(self):
        for value in ("1\n", "0\n"):
            self.log.unlink(missing_ok=True)
            self.conf.write_text(value)
            self.run_block()
            self.assertEqual(self.calls(), ["dropbear -K 300" + (" -s -g" if value == "1\n" else "")])


if __name__ == "__main__":
    unittest.main(verbosity=2)
