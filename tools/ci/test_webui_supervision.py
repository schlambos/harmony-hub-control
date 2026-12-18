#!/usr/bin/env python3
"""[SHELL] codex_webui supervision: a dead web server comes back, an update is never fought.

Runs the real payload/scripts/recovery_ap.sh one supervision pass at a
time ("webui-tick") against a scratch hub with stub `ps` and `date`, a
fake uptime file the test advances by hand, and a fake codex_webui that
records every start and exits at once (a server that dies at start).
Checks the properties the supervision has to have:

1. **Restart.** A dead codex_webui is started again on a tick; a running
   one is left alone.
2. **Update stand-aside.** While /var/run/codex-webui-hold is there (what
   the three installers write before they stop the server), nothing is
   started and no attempt is counted; removing or expiring the hold lets
   supervision resume. Each installer must write and clear that hold.
3. **Turn-off.** With Melodious off, nothing is started.
4. **No loop.** Restarts back off, and after the stated maximum the
   restarts stop with exactly one gave-up line in the log.
5. **No new resident.** The check rides on the recovery monitor's loop,
   and the idle budget still passes.

Fails on main (recovery_ap.sh has no webui-tick, and no installer writes
the hold).

    python3 -m unittest tools/ci/test_webui_supervision.py
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "payload" / "scripts" / "recovery_ap.sh"
SH = "/bin/sh"


class SupervisionTree:
    """A scratch hub: the real script, stub ps/date, a fake web server."""

    def __init__(self, root: Path) -> None:
        self.root = root
        for d in ("bin", "run", "var/volatile", "fakebin", "etc"):
            (root / d).mkdir(parents=True, exist_ok=True)
        self.bin = root / "bin"
        self.calls = root / "webui-calls.log"
        self.running_flag = root / "webui-running"
        self.uptime = root / "uptime"
        self.hold = root / "run/codex-webui-hold"
        self.state = root / "run/codex-webui-restarts"
        self.recovery_log = root / "var/volatile/codex-recovery.log"
        self.set_uptime(1000)

        # ps answers from the running flag, the way the hub's ps would
        # list a live codex_webui.
        (self.bin / "ps").write_text(
            '#!/bin/sh\n'
            f'if [ -f "{self.running_flag}" ]; then\n'
            '  echo "  123 root      0:00 /data/codex/bin/codex_webui 8080"\n'
            "fi\n",
            encoding="utf-8",
        )
        (self.bin / "date").write_text(
            "#!/bin/sh\necho '2026-12-15 08:14:02'\n", encoding="utf-8")
        for p in self.bin.iterdir():
            p.chmod(0o755)
        # The hub's stock BusyBox has no wc, head, tail, sort, stat or
        # mktemp: farm only what it does have.
        for name in ("awk", "cat", "cp", "grep", "ls", "mkdir", "mv", "rm", "sed", "sleep"):
            src = shutil.which(name)
            if src and not (self.bin / name).exists():
                os.symlink(src, self.bin / name)

        # A web server that dies at start: record the start, then exit.
        self.webui = root / "fakebin/codex_webui"
        self.webui.write_text(
            "#!/bin/sh\n"
            f'echo started >> "{self.calls}"\n'
            "exit 1\n",
            encoding="utf-8",
        )
        self.webui.chmod(0o755)

    def set_uptime(self, seconds: int) -> None:
        self.uptime.write_text(f"{seconds}.0 0.0\n", encoding="utf-8")

    def env(self) -> dict[str, str]:
        env = dict(os.environ)
        env.update({
            "PATH": str(self.bin),
            "RECOVERY_PATH": str(self.bin),
            "RECOVERY_LOG": str(self.recovery_log),
            "RECOVERY_WEBUI_BIN": str(self.webui),
            "RECOVERY_WEBUI_LOG": str(self.root / "var/volatile/codex-init.log"),
            "RECOVERY_WEBUI_HOLD": str(self.hold),
            "RECOVERY_WEBUI_STATE": str(self.state),
            "RECOVERY_MELODIOUS_OFF": str(self.root / "etc/melodious-off"),
            "RECOVERY_MELODIOUS_OFF_LEGACY": str(self.root / "etc/melodious-off-legacy"),
            "RECOVERY_UPTIME": str(self.uptime),
        })
        return env

    def tick(self) -> subprocess.CompletedProcess[str]:
        result = subprocess.run(
            [SH, str(SCRIPT), "webui-tick"],
            env=self.env(), capture_output=True, text=True, timeout=30)
        # The tick starts the server in the background, as on the hub:
        # give the record of that start a moment to land.
        time.sleep(0.5)
        return result

    def starts(self) -> int:
        return len(self.calls.read_text(encoding="utf-8").splitlines()) if self.calls.exists() else 0

    def log_text(self) -> str:
        return self.recovery_log.read_text(encoding="utf-8") if self.recovery_log.exists() else ""


class SupervisionTests(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.hub = SupervisionTree(Path(self._tmp.name))

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def test_a_dead_webui_is_restarted_on_a_tick(self):
        result = self.hub.tick()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.hub.starts(), 1)
        self.assertIn("restarting it (attempt 1 of 5)", self.hub.log_text())

    def test_a_running_webui_is_left_alone(self):
        self.hub.running_flag.write_text("running\n", encoding="utf-8")
        for _ in range(3):
            self.assertEqual(self.hub.tick().returncode, 0)
        self.assertEqual(self.hub.starts(), 0)

    def test_the_update_hold_stands_aside_and_release_resumes(self):
        # What the installers write: an expiry ahead of the current uptime.
        self.hub.hold.write_text("1900\n", encoding="utf-8")
        self.hub.tick()
        self.hub.tick()
        self.assertEqual(self.hub.starts(), 0, "the hold must stop every restart mid-update")
        self.hub.hold.unlink()
        self.hub.tick()
        self.assertEqual(self.hub.starts(), 1, "supervision resumes once the installer clears the hold")

    def test_an_expired_hold_no_longer_stands_aside(self):
        self.hub.hold.write_text("500\n", encoding="utf-8")  # uptime is 1000
        self.hub.tick()
        self.assertEqual(self.hub.starts(), 1)
        self.assertFalse(self.hub.hold.exists(), "a stale hold is removed")

    def test_turned_off_stays_off(self):
        off = Path(self.hub.env()["RECOVERY_MELODIOUS_OFF"])
        off.write_text("off\n", encoding="utf-8")
        self.hub.tick()
        self.assertEqual(self.hub.starts(), 0)
        off.unlink()
        legacy = Path(self.hub.env()["RECOVERY_MELODIOUS_OFF_LEGACY"])
        legacy.write_text("off\n", encoding="utf-8")
        self.hub.tick()
        self.assertEqual(self.hub.starts(), 0)

    def test_a_missing_webui_binary_is_not_chased(self):
        self.hub.webui.unlink()
        self.hub.tick()
        self.assertEqual(self.hub.starts(), 0)
        self.assertNotIn("restarting", self.hub.log_text())

    def test_restarts_back_off_and_then_stop_after_the_limit(self):
        hub = self.hub
        hub.tick()
        self.assertEqual(hub.starts(), 1)
        hub.tick()  # same uptime: the backoff has not run out
        self.assertEqual(hub.starts(), 1, "a restart that died at once is not retried at once")
        for want in (2, 3, 4, 5):
            hub.set_uptime(1000 + want * 200)
            hub.tick()
            self.assertEqual(hub.starts(), want)
        hub.set_uptime(3000)
        hub.tick()
        hub.tick()
        self.assertEqual(hub.starts(), 5, "no restart past the stated limit")
        self.assertEqual(hub.log_text().count("gave up after 5 restarts"), 1,
                         "exactly one gave-up line in the log")

    def test_staying_up_clears_the_count(self):
        hub = self.hub
        hub.tick()
        self.assertEqual(hub.starts(), 1)
        hub.running_flag.write_text("running\n", encoding="utf-8")
        hub.set_uptime(1000 + 61)
        hub.tick()  # up for over a minute: the count clears
        hub.running_flag.unlink()
        hub.tick()
        self.assertEqual(hub.starts(), 2)
        self.assertEqual(hub.log_text().count("attempt 1 of 5"), 2,
                         "a later death is a new incident, not the loop's next try")

    def test_the_monitor_loop_carries_the_check(self):
        text = SCRIPT.read_text(encoding="utf-8")
        monitor = text.split("monitor() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("webui_tick", monitor)
        self.assertIn("WEBUI_CHECK_TICKS", monitor)

    def test_no_new_resident_the_idle_budget_still_passes(self):
        sys.path.insert(0, str(REPO / "tools/ci"))
        import importlib.util
        spec = importlib.util.spec_from_file_location(
            "check_idle_budget", REPO / "tools/ci/check_idle_budget.py")
        budget = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(budget)
        self.assertEqual(budget.check_paths(budget.start_paths()), [])
        self.assertEqual(budget.check_budget(), [])


class InstallerHoldTests(unittest.TestCase):
    """Each installer tells the supervision to stand aside before it stops
    the server, and lets it resume once the new copy is running."""

    def test_python_installer(self):
        text = (REPO / "install_webui.py").read_text(encoding="utf-8")
        self.assertIn('WEBUI_HOLD_PATH = "/var/run/codex-webui-hold"', text)
        start = text.split("def start_services(self)", 1)[1].split("\n    def ", 1)[0]
        self.assertLess(start.index("WEBUI_HOLD_SET"), start.index("killall codex_webui"))
        self.assertLess(start.index("/data/codex/bin/codex_webui 8080"),
                        start.index("WEBUI_HOLD_CLEAR"))
        # The hold goes on before the batches can stop the server.
        self.assertIn("self.hold_webui_supervision()\n        try:\n            self.ensure_parent_dirs()", text)

    def test_powershell_installer(self):
        text = (REPO / "install_webui.ps1").read_text(encoding="utf-8")
        self.assertIn("/var/run/codex-webui-hold", text)
        start = text.split("function Start-Services()", 1)[1].split("\nfunction ", 1)[0]
        self.assertLess(start.index("$WebuiHoldSet"), start.index("killall codex_webui"))
        self.assertLess(start.index("/data/codex/bin/codex_webui 8080"),
                        start.index("$WebuiHoldClear"))
        self.assertIn("Set-WebuiSupervisionHold\ntry {\n    Ensure-ParentDirs", text)

    def test_desktop_hub_update(self):
        text = (REPO / "desktop/src/hub-update/hub_update.sh").read_text(encoding="utf-8")
        self.assertIn("/var/run/codex-webui-hold", text)
        start = text.split("  start_services() {", 1)[1].split("\n  }\n", 1)[0]
        self.assertLess(start.index("webui_hold_set"), start.index("killall codex_webui"))
        self.assertLess(start.index("/data/codex/bin/codex_webui 8080"),
                        start.index("webui_hold_clear"))
        # The hold goes on before the replace loop can stop the server.
        replace = text.split("# Replace files one at a time", 1)[0]
        self.assertIn("webui_hold_set", replace.rsplit("webui_hold_clear", 1)[-1])


if __name__ == "__main__":
    unittest.main()
