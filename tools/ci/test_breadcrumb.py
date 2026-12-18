#!/usr/bin/env python3
"""[SHELL] codex_breadcrumb.sh: the one flash file Melodious keeps.

Runs the real payload script against a scratch root with stub `logread`,
`uname` and `date`, and a PATH farmed with only the commands the 3.0 slim
root's BusyBox 1.37 provides (including `wc`, which the script uses; 1.13
lacked it and the trim silently failed on rc1 hubs, reaching 494 KB against
the 32 KiB cap). Checks the properties the flash breadcrumb has to have:

1. **Migration.** On the first boot after an update the old flash logs are
   folded into the breadcrumb and deleted; a second boot does nothing.
2. **Batched, rare writes.** An idle hub writes the breadcrumb once per boot
   and never again; a flush with nothing new does not touch the file at all.
   A simulated hour of IR sends and state polls adds no write.
3. **The cap.** The file never exceeds 32 KiB, and the newest lines are the
   ones that survive.

Fails on main (there is no codex_breadcrumb.sh and the logs are on flash).
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT = REPO / "payload" / "scripts" / "codex_breadcrumb.sh"
SH = "/bin/sh"

OLD_FLASH_LOGS = (
    "cache/codex-init.log",
    "cache/codex-bthid-keyboard.log",
    "cache/codex-bthid-keyboard.log.1",
    "cache/codex-recovery.log",
    "data/codex/ir-events.log",
    "data/codex/ir-events.log.1",
)


class BreadcrumbTree:
    """A scratch root laid out the way the hub is, with the script relocated."""

    def __init__(self, root: Path, *, syslog: str = "", version: str = "2.5.0") -> None:
        self.root = root
        for d in ("cache", "data/codex", "var/volatile", "bin"):
            (root / d).mkdir(parents=True, exist_ok=True)
        self.bin = root / "bin"
        self.syslog_file = root / "logread.out"
        self.syslog_file.write_text(syslog, encoding="utf-8")

        (self.bin / "logread").write_text(f'#!/bin/sh\ncat "{self.syslog_file}"\n', encoding="utf-8")
        (self.bin / "uname").write_text('#!/bin/sh\necho 2.6.31-g89d565c\n', encoding="utf-8")
        # A deterministic clock: boot lines and error lines must be reproducible.
        (self.bin / "date").write_text("#!/bin/sh\necho '2026-12-09 08:14:02'\n", encoding="utf-8")
        for p in self.bin.iterdir():
            p.chmod(0o755)
        # 3.0's slim root has wc, head, tail, sort, stat, mktemp and df. Farm
        # only what the script actually uses, so a missing command is caught.
        for name in ("awk", "cat", "cp", "ls", "mkdir", "mv", "rm", "sed", "sleep", "tr", "wc"):
            src = shutil.which(name)
            if src and not (self.bin / name).exists():
                os.symlink(src, self.bin / name)

        self.breadcrumb = root / "data/codex/last-boot.log"
        self.volatile = root / "var/volatile"
        (self.volatile / "codex-melodious-version").write_text(version + "\n", encoding="utf-8")
        self.old_flash_logs = " ".join(str(root / rel) for rel in OLD_FLASH_LOGS)

    def env(self, **extra: str) -> dict[str, str]:
        env = dict(os.environ)
        env.update(
            {
                "PATH": str(self.bin),
                "BREADCRUMB": str(self.breadcrumb),
                "BREADCRUMB_VOLATILE": str(self.volatile),
                "BREADCRUMB_VERSION_FILE": str(self.volatile / "codex-melodious-version"),
                "BREADCRUMB_OLD_FLASH_LOGS": self.old_flash_logs,
                "BREADCRUMB_PATH": str(self.bin),
            }
        )
        env.update(extra)
        return env

    def run(self, verb: str, **extra: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [SH, str(SCRIPT), verb],
            env=self.env(**extra),
            capture_output=True,
            text=True,
            timeout=60,
        )

    def boot(self) -> subprocess.CompletedProcess[str]:
        return self.run("boot")

    def text(self) -> str:
        return self.breadcrumb.read_text(encoding="utf-8") if self.breadcrumb.exists() else ""

    def stamp(self) -> tuple[int, int] | None:
        """mtime (ns) and size: any write to the flash file changes one of them."""
        if not self.breadcrumb.exists():
            return None
        st = self.breadcrumb.stat()
        return (st.st_mtime_ns, st.st_size)

    def put_old_log(self, rel: str, body: str) -> None:
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(body, encoding="utf-8")

    def old_logs_present(self) -> list[str]:
        return [rel for rel in OLD_FLASH_LOGS if (self.root / rel).exists()]


class MigrationTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="breadcrumb-migrate-"))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.tree = BreadcrumbTree(self.root)

    def test_first_boot_folds_the_old_flash_logs_in_and_deletes_them(self):
        self.tree.put_old_log("cache/codex-init.log", "old init line 1\nold init line 2\n")
        self.tree.put_old_log("cache/codex-bthid-keyboard.log", "old bthid line\n")
        self.tree.put_old_log("cache/codex-bthid-keyboard.log.1", "older bthid line\n")
        self.tree.put_old_log("cache/codex-recovery.log", "old recovery line\n")
        self.tree.put_old_log("data/codex/ir-events.log", "old ir line\n")
        self.tree.put_old_log("data/codex/ir-events.log.1", "older ir line\n")

        done = self.tree.boot()
        self.assertEqual(done.returncode, 0, done.stderr)

        self.assertEqual(self.tree.old_logs_present(), [], "the old flash logs must be deleted")
        body = self.tree.text()
        self.assertIn("migrated 6 flash log(s)", body)
        self.assertIn("old init line 2", body)
        self.assertIn("old ir line", body)
        self.assertIn("boot melodious=2.5.0 kernel=2.6.31-g89d565c", body)

    def test_a_second_boot_does_nothing(self):
        self.tree.put_old_log("cache/codex-init.log", "old init line\n")
        self.assertEqual(self.tree.boot().returncode, 0)
        after_first = self.tree.text()

        self.assertEqual(self.tree.boot().returncode, 0)

        self.assertEqual(self.tree.old_logs_present(), [])
        self.assertNotIn("migrated", self.tree.text()[len(after_first):])
        # One boot line and nothing else: the only change is that one append.
        self.assertEqual(self.tree.text().count("boot melodious="), 2)
        self.assertEqual(len(self.tree.text()), len(after_first) + len(self.tree.text().splitlines()[-1]) + 1)

    def test_a_hub_that_never_had_flash_logs_just_writes_a_boot_line(self):
        self.assertEqual(self.tree.boot().returncode, 0)
        body = self.tree.text()
        self.assertIn("boot melodious=2.5.0 kernel=2.6.31-g89d565c", body)
        self.assertNotIn("migrated", body)
        self.assertEqual(len(body.splitlines()), 1)


class BatchedWriteTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="breadcrumb-writes-"))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.tree = BreadcrumbTree(self.root)

    def test_an_idle_hub_writes_the_breadcrumb_once_per_boot(self):
        self.assertEqual(self.tree.boot().returncode, 0)
        after_boot = self.tree.stamp()
        self.assertIsNotNone(after_boot)

        for _ in range(12):  # an hour of five-minute flushes
            self.assertEqual(self.tree.run("flush").returncode, 0)
        self.assertEqual(
            self.tree.stamp(),
            after_boot,
            "a flush with nothing new must not touch flash at all",
        )

    def test_a_simulated_hour_of_ir_sends_and_polls_writes_nothing(self):
        """IR sends and state polls are the two high-rate paths on the hub.
        They write the RAM IR event log; the flash breadcrumb must not move."""
        self.assertEqual(self.tree.boot().returncode, 0)
        after_boot = self.tree.stamp()

        ir_log = self.tree.volatile / "codex-ir-events.log"
        for minute in range(60):
            # 20 IR sends a minute and a state poll every 3 s, the rates the
            # log-noise review measured with a browser tab open.
            for send in range(20):
                ir_log.write_text(
                    '{"event":"ir_send","ts":%d,"command":"PowerOn"}\n' % (minute * 60 + send),
                    encoding="utf-8",
                )
            for poll in range(20):
                (self.tree.volatile / "codex-ha-state.json").write_text(
                    '{"version":%d}\n' % (minute * 20 + poll), encoding="utf-8"
                )
            self.assertEqual(self.tree.run("flush").returncode, 0)

        self.assertEqual(
            self.tree.stamp(),
            after_boot,
            "an hour of IR sends and polls must not write the flash breadcrumb",
        )

    def test_a_new_error_line_is_appended_once(self):
        self.assertEqual(self.tree.boot().returncode, 0)
        (self.tree.volatile / "codex-init.log").write_text(
            "Wed Dec  9 08:15:00 UTC 2026 codex offline egress guard exited; restarting\n",
            encoding="utf-8",
        )
        self.assertEqual(self.tree.run("flush").returncode, 0)
        self.assertIn("offline egress guard exited", self.tree.text())

        after_append = self.tree.stamp()
        # The syslog ring and the RAM log still hold the same line: a second
        # flush must not append it again.
        self.assertEqual(self.tree.run("flush").returncode, 0)
        self.assertEqual(self.tree.stamp(), after_append)
        self.assertEqual(self.tree.text().count("offline egress guard exited"), 1)

    def test_only_melodious_error_lines_from_syslog_are_taken(self):
        tree = BreadcrumbTree(
            self.root / "syslog",
            syslog=(
                "Jan  1 18:53:22.836 w.system: error CRASHLOG engine_handler_failed\n"
                "Jan  1 18:53:23.100 hal/hot_send_data: notice paired remote\n"
                "Jan  1 18:53:24.000 codexactivity: error repair failed\n"
                "Jan  1 18:53:25.000 kernel: eth0 link down\n"
            ),
        )
        self.assertEqual(tree.boot().returncode, 0)
        body = tree.text()
        self.assertIn("codexactivity: error repair failed", body)
        self.assertNotIn("engine_handler_failed", body, "not a Melodious line")
        self.assertNotIn("hot_send_data", body, "not an error line")

    # Real lines from Hub 1's syslog (hub1-rc2-evidence FINDING3): a state
    # poll every few seconds while a web UI page is open.
    POLL_LINES = (
        "Dec 11 16:21:16.971 pimentoblue user.notice luaworks[343]: cs.c.engine [39809]: "
        "processMessage(req): [ transport: websocket ] [ id: codex-1797006076-798477-332 ] "
        "[ cmd: connect.statedigest?get ]\n"
        "Dec 11 16:21:16.974 pimentoblue user.notice luaworks[343]: cs.c.engine [39809]: "
        "processMessage(res): [ transport: websocket ] [ id: codex-1797006076-798477-332 ] "
        "[ cmd: connect.statedigest?get ] [ errorCode: 304 ] [ errorString: OK ]\n"
        "Dec 11 16:21:16.975 pimentoblue user.notice luaworks[343]: cs.c.websocketconnection [39809]: "
        "sendResponse: [ clientId: 09b8f7e9 ] [ size: 90 ] [ id: codex-1797006076-798477-332 ] "
        "[ code: 304 ] [ cmd: connect.statedigest?get ]\n"
    )

    def test_successful_state_polls_are_never_filed(self):
        """errorCode: 304 is a successful poll, not an error: the word
        "error" is only the field name, and "codex" only the request id.
        rc1 filed 1769 of its 1988 breadcrumb lines this way."""
        tree = BreadcrumbTree(self.root / "polls", syslog=self.POLL_LINES)
        self.assertEqual(tree.boot().returncode, 0)
        body = tree.text()
        self.assertNotIn("errorCode", body)
        self.assertNotIn("statedigest", body)
        self.assertEqual(len(body.splitlines()), 1, "only the boot line")
        after_boot = tree.stamp()
        self.assertEqual(tree.run("flush").returncode, 0)
        self.assertEqual(tree.stamp(), after_boot, "a flush of polls must not write flash")

    def test_a_successful_engine_answer_in_a_ram_log_is_not_filed(self):
        self.assertEqual(self.tree.boot().returncode, 0)
        (self.tree.volatile / "codex-init.log").write_text(
            "Dec 11 16:21:16 cs.c.engine processMessage(res): [ id: codex-1797006076-798477-332 ] "
            "[ cmd: harmony.command?send ] [ errorCode: 200 ] [ errorString: OK ]\n",
            encoding="utf-8",
        )
        self.assertEqual(self.tree.run("flush").returncode, 0)
        self.assertNotIn("errorCode: 200", self.tree.text())

    def test_a_500_engine_answer_naming_melodious_is_filed(self):
        tree = BreadcrumbTree(
            self.root / "err500",
            syslog=(
                "Dec 11 16:21:16.974 pimentoblue user.notice luaworks[343]: cs.c.engine [39809]: "
                "processMessage(res): [ transport: websocket ] [ id: codex-1797006076-798477-332 ] "
                "[ cmd: codexactivity.repair ] [ errorCode: 500 ] [ errorString: Internal ]\n"
            ),
        )
        self.assertEqual(tree.boot().returncode, 0)
        self.assertIn("errorCode: 500", tree.text())

    def test_a_500_engine_answer_not_naming_melodious_is_not_filed(self):
        # Once the request id is stripped this line names nothing of ours:
        # it is the stock engine's own error, not a Melodious line.
        tree = BreadcrumbTree(
            self.root / "err500stock",
            syslog=(
                "Dec 11 16:21:16.974 pimentoblue user.notice luaworks[343]: cs.c.engine [39809]: "
                "processMessage(res): [ transport: websocket ] [ id: codex-1797006076-798477-332 ] "
                "[ cmd: connect.statedigest?get ] [ errorCode: 500 ] [ errorString: Internal ]\n"
            ),
        )
        self.assertEqual(tree.boot().returncode, 0)
        self.assertNotIn("errorCode: 500", tree.text())


class CapTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="breadcrumb-cap-"))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.tree = BreadcrumbTree(self.root)

    def test_the_file_never_exceeds_32_kib_and_keeps_the_newest_lines(self):
        self.assertEqual(self.tree.boot().returncode, 0)
        init_log = self.tree.volatile / "codex-init.log"
        for batch in range(20):
            lines = [
                "Wed Dec  9 08:%02d:00 UTC 2026 codex failure %d-%d" % (batch, batch, i)
                for i in range(200)
            ]
            init_log.write_text("\n".join(lines) + "\n", encoding="utf-8")
            self.assertEqual(self.tree.run("flush").returncode, 0)
            self.assertLessEqual(
                self.tree.breadcrumb.stat().st_size,
                32768,
                f"the breadcrumb grew past its cap after batch {batch}",
            )

        body = self.tree.text()
        self.assertIn("failure 19-199", body, "the newest error line must survive the trim")
        self.assertNotIn("failure 0-0\n", body, "the oldest error line must be trimmed away")

    def test_an_rc1_oversized_breadcrumb_self_heals_on_the_next_flush(self):
        """Hubs already running rc1 hold hundreds of KB filed by the
        never-trimming rc1 script. The fixed script must recover on its
        own, with nothing new to file."""
        self.tree.breadcrumb.parent.mkdir(parents=True, exist_ok=True)
        lines = ["filler error line %d %s" % (i, "x" * 120) for i in range(4000)]
        self.tree.breadcrumb.write_text("\n".join(lines) + "\n", encoding="utf-8")
        self.assertGreater(self.tree.breadcrumb.stat().st_size, 32768)

        self.assertEqual(self.tree.run("flush").returncode, 0)
        self.assertLessEqual(self.tree.breadcrumb.stat().st_size, 32768)
        body = self.tree.text()
        self.assertIn("filler error line 3999", body, "the newest lines survive")
        self.assertNotIn("filler error line 0\n", body, "the oldest lines are trimmed away")

    def test_the_cap_is_trimmed_line_wise(self):
        self.assertEqual(self.tree.boot().returncode, 0)
        init_log = self.tree.volatile / "codex-init.log"
        init_log.write_text("\n".join("x" * 200 + " failure %d" % i for i in range(400)) + "\n", encoding="utf-8")
        self.assertEqual(self.tree.run("flush").returncode, 0)
        for line in self.tree.text().splitlines():
            self.assertTrue(line.endswith(tuple("0123456789")) or line.startswith("==="), line[:80])


class BoundedCapTests(unittest.TestCase):
    """#575: the cap must hold whatever the file's size is.

    rc1 never trimmed, so a hub updating from it arrives with a
    multi-megabyte last-boot.log. The rc2/rc3 trim read that whole file
    into awk arrays (lines[NR], seen[$0]): on the reporter's state the
    first flush loaded the file into memory twice, and on the 32 MB hub-VM
    the awk OOM-killed the engine (which is what made the real hub reboot
    every 2 to 3 minutes: the engine stops touching /var/watchdog/luaworks
    and the stock watchdog resets the hub). These tests pin the property
    that prevents that: the trim's memory is bounded by the cap, never by
    the file, and nothing is appended when the cap cannot be guaranteed.
    """

    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="breadcrumb-bounded-"))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.tree = BreadcrumbTree(self.root)

    @staticmethod
    def _flush_peak_kb(tree: "BreadcrumbTree") -> tuple[int, int]:
        """Run one flush in a fresh helper process and report its children's
        peak RSS in kB. The helper keeps the measurement honest: a test
        process that has just written a 12 MB file would otherwise fork the
        flush from ~15-25 MB of its own resident pages (COW at spawn), which
        lands in RUSAGE_CHILDREN on Linux and swamps the number under test.
        The helper's own ~10 MB floor is the price; the bound in the test
        leaves room for it and still catches a whole-file trim."""
        runner = (
            "import resource, subprocess, sys\n"
            "p = subprocess.run(sys.argv[1:], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)\n"
            "peak = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss\n"
            "if sys.platform == 'darwin':\n"
            "    peak //= 1024\n"
            "print(peak)\n"
            "raise SystemExit(p.returncode)\n"
        )
        out = subprocess.run(
            [sys.executable, "-c", runner, SH, str(SCRIPT), "flush"],
            env=tree.env(),
            capture_output=True,
            text=True,
            timeout=120,
        )
        try:
            peak = int(out.stdout.strip() or 0)
        except ValueError:
            peak = 0
        return out.returncode, peak

    def test_a_12_mb_log_is_cut_to_the_cap_with_bounded_memory(self):
        """The reporter's state (#575): a 12,271,616-byte last-boot.log.
        The fixed trim streams the file through two counting passes, so the
        peak child memory stays bounded by the cap. On the pre-#575 script
        this fails: keep_newest and unseen read the whole file into awk
        arrays, and a 12 MB log shows up as 25 MB and more of child RSS
        (measured: 25,504 kB on this suite's host awk; the OOM it causes on
        a real 32 MB hub is the hub-vm replay's evidence)."""
        target = 12271616
        line = (
            "Dec 28 19:42:47.322 pimentoblue user.notice luaworks[343]: cs.c.engine [39809]: "
            "processMessage(res): [ transport: websocket ] [ id: codex-1765000000-099664-303 ] "
            "[ cmd: connect.statedigest?get ] [ errorCode: 304 ] [ errorString: OK ]\n"
        )
        marker = (
            "Dec 28 19:42:47.999 pimentoblue user.notice luaworks[343]: cs.c.engine [39809]: "
            "processMessage(res): [ transport: websocket ] [ id: codex-1765000000-999999-999 ] "
            "[ cmd: codexactivity.repair ] [ errorCode: 500 ] [ errorString: Internal ]\n"
        )
        with open(self.tree.breadcrumb, "w", encoding="utf-8") as f:
            written = 0
            n = 0
            while written + len(line) < target - len(marker):
                f.write(line.replace("099664", "%06d" % (n % 1000000)))
                written += len(line)
                n += 1
            f.write(marker)
            written += len(marker)
            f.write("x" * (target - written - 1) + "\n")
        self.assertEqual(self.tree.breadcrumb.stat().st_size, target)

        # Nothing new to file: the flush's only job is bringing the file
        # under the cap, whatever its size.
        rc, peak_kb = self._flush_peak_kb(self.tree)
        self.assertEqual(rc, 0, "the flush must succeed")
        self.assertLessEqual(
            self.tree.breadcrumb.stat().st_size,
            32768,
            "a 12 MB log must be cut to the cap by one flush",
        )
        body = self.tree.text()
        self.assertIn(
            "errorCode: 500",
            body,
            "the newest lines (the marker) survive the cut",
        )
        # Bounded by the cap, not by the file: the pre-#575 awk arrays for a
        # 12 MB log peak at 25 MB and more of child RSS (the helper's own
        # floor is ~10 MB; the sliding two-pass trim needs a few hundred kB
        # on top of the awk binary).
        self.assertLessEqual(
            peak_kb,
            20 * 1024,
            f"the trim's peak child memory must be bounded by the cap, not the file (peak {peak_kb} kB for a 12 MB log)",
        )

    def test_enforce_cuts_an_oversized_log_and_reports_what_it_freed(self):
        """The recovery entry point init.sh and the installers call: an
        oversized log is cut to the cap even with nothing new to file, and
        the freed size is reported."""
        self.tree.breadcrumb.parent.mkdir(parents=True, exist_ok=True)
        lines = ["oversized error line %d %s" % (i, "y" * 100) for i in range(900)]
        self.tree.breadcrumb.write_text("\n".join(lines) + "\n", encoding="utf-8")
        before = self.tree.breadcrumb.stat().st_size
        self.assertGreater(before, 32768)

        done = self.tree.run("enforce")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertLessEqual(self.tree.breadcrumb.stat().st_size, 32768)
        freed_kb = (before - self.tree.breadcrumb.stat().st_size + 1023) // 1024
        self.assertIn(
            f"freed {freed_kb} KB from an oversized last-boot.log",
            done.stdout,
        )
        # An under-cap file is left alone: an idle hub writes nothing.
        stamp = self.tree.stamp()
        self.assertEqual(self.tree.run("enforce").returncode, 0)
        self.assertEqual(done.stdout.count("freed"), 1)
        self.assertEqual(self.tree.stamp(), stamp)


class FailClosedTests(unittest.TestCase):
    """#575, the fail-closed rule: if the size cannot be read, or a trim
    fails, nothing is appended, so no path can leave the log growing."""

    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="breadcrumb-failclosed-"))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.tree = BreadcrumbTree(self.root)

    def _tree_without_wc(self) -> BreadcrumbTree:
        """A tree whose `wc` fails: file_bytes (wc -c on 3.0's BusyBox 1.37)
        cannot size the breadcrumb."""
        tree = BreadcrumbTree(self.root / "nowc")
        (tree.bin / "wc").unlink()
        (tree.bin / "wc").write_text("#!/bin/sh\nexit 1\n", encoding="utf-8")
        (tree.bin / "wc").chmod(0o755)
        return tree

    def test_nothing_is_appended_when_the_size_cannot_be_read(self):
        tree = self._tree_without_wc()
        tree.breadcrumb.parent.mkdir(parents=True, exist_ok=True)
        tree.breadcrumb.write_text("=== old boot line ===\n", encoding="utf-8")
        before = tree.stamp()

        # An error line is waiting to be filed, and the file is under the
        # cap anyway: the append must still be refused, because the size is
        # not known.
        (tree.volatile / "codex-init.log").write_text(
            "Wed Dec  9 08:15:00 UTC 2026 codex offline egress guard exited; restarting\n",
            encoding="utf-8",
        )
        done = tree.run("flush")
        self.assertNotEqual(done.returncode, 0, "a flush that cannot size the file must fail")
        self.assertEqual(tree.stamp(), before, "nothing may be appended")
        self.assertNotIn("offline egress guard exited", tree.text())

        # The boot line too: a boot that cannot guarantee the cap writes
        # nothing at all.
        done = tree.run("boot")
        self.assertNotEqual(done.returncode, 0, "a boot that cannot size the file must fail")
        self.assertEqual(tree.stamp(), before, "no boot line either")
        self.assertEqual(tree.text(), "=== old boot line ===\n")

    def test_the_loop_survives_a_refused_flush(self):
        """The flush loop must not die when a flush is refused: the hub
        keeps its RAM logs and tries again on the next tick."""
        tree = self._tree_without_wc()
        tree.breadcrumb.parent.mkdir(parents=True, exist_ok=True)
        tree.breadcrumb.write_text("=== old boot line ===\n", encoding="utf-8")
        before = tree.stamp()

        proc = subprocess.Popen(
            [SH, str(SCRIPT), "loop"],
            env=tree.env(BREADCRUMB_INTERVAL="1"),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            import time

            time.sleep(5)
            self.assertIsNone(
                proc.poll(),
                "the loop must survive refused flushes (it retries each tick)",
            )
        finally:
            proc.kill()
            proc.wait()
        self.assertEqual(tree.stamp(), before, "still nothing appended")


if __name__ == "__main__":
    unittest.main()
