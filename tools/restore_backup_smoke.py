#!/usr/bin/env python3
"""Smoke test for restore_backup.ps1 (#300).

The tests run the remote shell scripts against a scratch directory
(CODEX_RESTORE_ROOT), and check the actual stdin bytes when pwsh is available.

It covers what the reporter hit on a hub:
  1. the newest-backup lookup used `head`, which the hub's BusyBox lacks;
  2. an unescaped `$B` in the here-string was expanded by PowerShell to an
     empty string, so every backup path started with "/" and reported
     "missing backup" even with -BackupDir;
  3. rolling back to Logitech's own scripts left the Touch sync probe line in
     /etc/hosts.

RESTORE_BACKUP_PS1 points the test at another copy of the script (to show a
fail-before against an older one).
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SCRIPT = Path(os.environ.get("RESTORE_BACKUP_PS1", REPO / "restore_backup.ps1"))
PROBE = "127.0.0.1\tping.myharmony.com\t# codex: Harmony Touch sync probe"
RCS = "etc/init.d/rcS.local"
NSS = "opt/luaworks/tasks/connectserver/netservicestarter.lua"
SUBEXPRESSION = "$(Remote-Quote $BackupDir)"


def script_text() -> str:
    return SCRIPT.read_text(encoding="utf-8")


def here_string(text: str) -> str:
    match = re.search(r'^\$restore = @"\n(.*?)\n"@', text, re.S | re.M)
    if not match:
        raise AssertionError("restore_backup.ps1 has no $restore here-string")
    return match.group(1)


def lookup_script() -> str:
    match = re.search(r"^\s*\$lookup = @'\n(.*?)\n'@", script_text(), re.S | re.M)
    if not match:
        raise AssertionError("restore_backup.ps1 has no $lookup here-string")
    return match.group(1)


def remote_quote(value: str) -> str:
    """The script's Remote-Quote: single quotes, a ' becomes '"'"'."""
    return "'" + value.replace("'", "'\"'\"'") + "'"


def expand(body: str, backup_dir: str) -> str:
    """What the hub receives: the subexpression filled in, `$ turned into $."""
    return body.replace(SUBEXPRESSION, remote_quote(backup_dir)).replace("`$", "$")


class StaticChecks(unittest.TestCase):
    def test_only_the_backup_dir_is_expanded_by_powershell(self):
        body = here_string(script_text())
        rest = body.replace(SUBEXPRESSION, "").replace("`$", "")
        self.assertNotIn("`", rest, "a backtick other than `$ in the here-string")
        stray = sorted(set(re.findall(r"\$\w+", rest)))
        self.assertEqual(
            stray, [], "PowerShell would expand these on this computer, not on the hub: %s" % stray
        )

    def test_backup_lookup_does_not_use_head(self):
        code = [l for l in script_text().splitlines() if not l.lstrip().startswith("#")]
        for line in code:
            self.assertIsNone(re.search(r"\bhead\b", line), "BusyBox on the hub has no head: " + line)


class NewestBackupLookup(unittest.TestCase):
    def run_lookup(self, root: Path):
        # An empty PATH ensures the stock ash script only needs builtins.
        return subprocess.run(
            ["/bin/sh", "-c", lookup_script().replace("/data/codex-backups", remote_quote(str(root)))],
            capture_output=True, text=True, env={"PATH": ""},
        )

    def test_picks_the_newest_completed_timestamp_with_shell_builtins(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "codex-backups"
            now = time.time()
            for age, name in (
                (300, "webui-handoff-20261201-100000"),
                (200, "webui-handoff-20261203-100000"),
                (100, "webui-handoff-20261202-100000"),
                (10, ".incomplete-webui-handoff-20261204-100000"),
            ):
                (root / name).mkdir(parents=True)
                os.utime(root / name, (now - age, now - age))
            (root / "webui-handoff-20261205-100000").touch()
            (root / "webui-handoff-9999-incomplete").mkdir()
            result = self.run_lookup(root)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), str(root / "webui-handoff-20261203-100000"))

    def test_no_backup_gives_an_empty_answer(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "codex-backups"
            root.mkdir()
            result = self.run_lookup(root)
            self.assertEqual(result.returncode, 0)
            self.assertEqual(result.stdout.strip(), "")


class RestoreRun(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.root = self.base / "root"
        self.backup = self.base / "data" / "codex-backups" / "webui-handoff-20261201-100000"
        self.backup.mkdir(parents=True)
        shim = self.base / "bin"
        shim.mkdir()
        killall = shim / "killall"
        killall.write_text("#!/bin/sh\nexit 0\n")
        killall.chmod(0o755)
        self.shim = shim
        for rel in ("usr/sbin", "data/codexmqtt", "data/codex"):
            (self.root / rel).mkdir(parents=True)
        # the hub today (put() makes the parent folders): Melodious scripts, the probe line in /etc/hosts
        self.put(self.root / RCS, "#!/bin/sh\n# codex: Melodious boot\n")
        self.put(self.root / NSS, "-- codex netservicestarter\n")
        self.hosts("127.0.0.1\tlocalhost\n" + PROBE + "\n")
        self.blocker = self.root / "data/codex/cloud_blocker.conf"
        self.put(self.blocker, "1\n")

    @staticmethod
    def put(path: Path, text: str) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def hosts(self, text: str) -> None:
        self.put(self.root / "etc/hosts", text)

    def stage(self, name: str, text: str) -> None:
        self.put(self.backup / name, text)

    def run_restore(self, backup_dir: Path | None = None) -> str:
        script = expand(here_string(script_text()), str(backup_dir or self.backup))
        env = {
            "PATH": "%s:/usr/bin:/bin" % self.shim,
            "CODEX_RESTORE_ROOT": str(self.root),
        }
        result = subprocess.run(["/bin/sh", "-c", script], capture_output=True, text=True, env=env)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout

    def stock_backup(self) -> None:
        self.stage("_etc_init.d_rcS.local", "#!/bin/sh\n# Logitech boot\n")
        self.stage("_opt_luaworks_tasks_connectserver_netservicestarter.lua", "-- Logitech starter\n")

    def test_backup_dir_is_found_and_the_files_come_back(self):
        self.stock_backup()
        out = self.run_restore()
        # only these two are staged; dropbear and the rest are rightly "missing"
        self.assertNotIn("missing backup for /etc/init.d/rcS.local", out)
        self.assertNotIn("missing backup for /opt/luaworks", out)
        self.assertIn("restored /etc/init.d/rcS.local", out)
        self.assertIn("restored /opt/luaworks/tasks/connectserver/netservicestarter.lua", out)
        self.assertEqual((self.root / RCS).read_text(), "#!/bin/sh\n# Logitech boot\n")
        self.assertEqual((self.root / NSS).read_text(), "-- Logitech starter\n")

    def test_a_backup_dir_with_a_quote_and_a_space_still_works(self):
        odd = self.base / "it's a backup"
        odd.mkdir()
        self.put(odd / "_etc_init.d_rcS.local", "#!/bin/sh\n# Logitech boot\n")
        self.put(odd / "_opt_luaworks_tasks_connectserver_netservicestarter.lua", "-- Logitech starter\n")
        out = self.run_restore(odd)
        self.assertIn("restored /etc/init.d/rcS.local", out)
        self.assertEqual((self.root / NSS).read_text(), "-- Logitech starter\n")

    def test_stock_scripts_back_means_the_probe_line_goes(self):
        self.stock_backup()
        out = self.run_restore()
        hosts = (self.root / "etc/hosts").read_text()
        self.assertNotIn("ping.myharmony.com", hosts)
        self.assertIn("127.0.0.1\tlocalhost", hosts)
        self.assertIn("removed the Touch sync probe", out)
        self.assertFalse((self.root / "etc/hosts.codex-new").exists())

    def test_a_hosts_file_that_is_only_the_probe_ends_up_empty(self):
        self.hosts(PROBE + "\n")
        self.stock_backup()
        self.run_restore()
        self.assertEqual((self.root / "etc/hosts").read_text(), "")

    def test_cloud_blocker_is_left_alone(self):
        self.stock_backup()
        self.run_restore()
        self.assertEqual(self.blocker.read_text(), "1\n")

    def test_an_older_melodious_backup_keeps_the_probe_line(self):
        self.stage("_etc_init.d_rcS.local", "#!/bin/sh\n# codex: older Melodious boot\n")
        self.stage("_opt_luaworks_tasks_connectserver_netservicestarter.lua", "-- codex older starter\n")
        out = self.run_restore()
        self.assertIn("ping.myharmony.com", (self.root / "etc/hosts").read_text())
        self.assertNotIn("removed the Touch sync probe", out)

    def test_a_missing_starter_backup_is_not_stock_so_hosts_stays(self):
        self.stage("_etc_init.d_rcS.local", "#!/bin/sh\n# Logitech boot\n")
        out = self.run_restore()
        self.assertIn("missing backup for /opt/luaworks/tasks/connectserver/netservicestarter.lua", out)
        self.assertIn("ping.myharmony.com", (self.root / "etc/hosts").read_text())
        self.assertIn("codex", (self.root / NSS).read_text())

    def test_no_probe_line_is_a_quiet_no_op(self):
        self.hosts("127.0.0.1\tlocalhost\n")
        self.stock_backup()
        out = self.run_restore()
        self.assertEqual((self.root / "etc/hosts").read_text(), "127.0.0.1\tlocalhost\n")
        self.assertNotIn("removed the Touch sync probe", out)

    @unittest.skipUnless(os.name == "posix" and shutil.which("pwsh"), "requires pwsh on POSIX")
    def test_powershell_sends_bomless_lf_script_to_ssh(self):
        self.stock_backup()
        # Force CRLF in the copy so this also detects the Windows checkout
        # failure when run on a host with LF line endings.
        script = self.base / "restore.ps1"
        script.write_bytes(script_text().replace("\n", "\r\n").encode())
        key = self.base / "fake-owner-key"
        key.touch()
        ssh = self.shim / "ssh"
        ssh.write_text(
            f"#!{sys.executable}\n"
            "import subprocess, sys\n"
            "assert sys.argv[-2:] == ['root@192.0.2.10', 'sh -s'], sys.argv\n"
            "program = sys.stdin.buffer.read()\n"
            "assert program.startswith(b'set -e\\n') and b'\\r' not in program\n"
            "sys.exit(subprocess.run(['/bin/sh', '-s'], input=program, check=False).returncode)\n"
        )
        ssh.chmod(0o755)
        run = subprocess.run(
            ["pwsh", "-NoLogo", "-NoProfile", "-NonInteractive", "-File", str(script),
             "-HubHost", "192.0.2.10", "-KeyPath", str(key), "-BackupDir", str(self.backup), "-NoPrompt"],
            capture_output=True, text=True, check=False, timeout=20,
            env={**os.environ, "PATH": f"{self.shim}{os.pathsep}{os.environ['PATH']}",
                 "CODEX_RESTORE_ROOT": str(self.root)},
        )
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertEqual((self.root / RCS).read_text(), "#!/bin/sh\n# Logitech boot\n")


if __name__ == "__main__":
    unittest.main(verbosity=2)
