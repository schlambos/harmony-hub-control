#!/usr/bin/env python3
"""[STATIC] Melodious log paths: RAM, capped, with the breadcrumb the only
file on flash.

Every log Melodious writes used to sit on flash, some of them uncapped. On the
6.18 kernel every /cache write lands on mtd4 (/data), which is why an
append-only log there shrinks the partition the hub boots from.

This fails on main (the paths are /cache/... and /data/codex/ir-events.log,
codex-recovery.log has no cap, and no breadcrumb exists) and passes once they
have moved.
"""
from __future__ import annotations

import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

VOLATILE = "/var/volatile/"
BREADCRUMB = "/data/codex/last-boot.log"
BREADCRUMB_MAX = 32768

# The old flash paths must not come back anywhere in what ships.
RETIRED = (
    "/cache/codex-init.log",
    "/cache/codex-bthid-keyboard.log",
    "/cache/codex-recovery.log",
    "/data/codex/ir-events.log",
)

# Files whose log paths are part of the product.
SOURCES = (
    "payload/scripts/init.sh",
    "payload/scripts/rcS.local",
    "payload/scripts/offline_egress_guard.sh",
    "payload/scripts/usb_eth_service.sh",
    "payload/scripts/recovery_ap.sh",
    "payload/scripts/codex_breadcrumb.sh",
    "payload/activity/codexactivity.lua",
    "payload/mqtt/codexmqtt.lua",
    "payload/source/codex_bthid_keyboard.c",
    "payload/source/webui/config_paths.h",
    "payload/source/webui/main.c",
    "payload/source/webui/routes_ir.c",
    "payload/source/webui/sysconfig.c",
    "payload/source/webui/sysconfig.h",
    "payload/source/webui/sysread.c",
    "payload/source/webui/html_legacy.c",
    "install_webui.py",
    "install_webui.ps1",
    "desktop/src/hub-update/hub_update.sh",
    "tools/hw-regression/hwreg/checks_core.py",
    "tools/hub-emu/docker/entrypoint.sh",
)

# Every Melodious log path and its cap, as the sources must declare them.
EXPECTED = {
    "/var/volatile/codex-init.log": 32768,
    "/var/volatile/codex-recovery.log": 32768,
    "/var/volatile/codex-bthid-keyboard.log": 32768,
    "/var/volatile/codex-ir-events.log": 65536,
}


def read(rel: str) -> str:
    return (REPO / rel).read_text(encoding="utf-8")


class LogPathContract(unittest.TestCase):
    def test_every_shipped_log_path_is_in_ram(self):
        """codex_breadcrumb.sh is exempt: naming the old flash paths is how it
        finds and deletes them on the first boot after an update."""
        for rel in SOURCES:
            if rel.endswith("codex_breadcrumb.sh"):
                continue
            text = read(rel)
            for old in RETIRED:
                self.assertNotIn(old, text, f"{rel} still writes or reads {old}")

    def test_the_migration_deletes_exactly_the_old_flash_logs(self):
        script = read("payload/scripts/codex_breadcrumb.sh")
        for old in RETIRED:
            self.assertIn(old, script, f"the migration does not know about {old}")
        self.assertIn("/cache/codex-bthid-keyboard.log.1", script)
        self.assertIn("/data/codex/ir-events.log.1", script)

    def test_the_four_logs_are_declared_with_their_caps(self):
        paths_h = read("payload/source/webui/config_paths.h")
        for path, cap in EXPECTED.items():
            self.assertIn(f'"{path}"', paths_h, f"{path} is not declared in config_paths.h")
        self.assertIn(f"#define IR_EVENT_MAX_BYTES {EXPECTED['/var/volatile/codex-ir-events.log']}", paths_h)
        for macro, path in (
            ("INIT_LOG_MAX_BYTES", "/var/volatile/codex-init.log"),
            ("RECOVERY_LOG_MAX_BYTES", "/var/volatile/codex-recovery.log"),
            ("BTHID_KEYBOARD_LOG_MAX_BYTES", "/var/volatile/codex-bthid-keyboard.log"),
        ):
            self.assertIn(f"#define {macro} 32768", paths_h, f"{path} has no 32 KiB cap macro")

    def test_the_breadcrumb_is_the_only_flash_log_and_is_capped(self):
        paths_h = read("payload/source/webui/config_paths.h")
        self.assertIn(f'#define BREADCRUMB_LOG "{BREADCRUMB}"', paths_h)
        self.assertIn(f"#define BREADCRUMB_LOG_MAX_BYTES {BREADCRUMB_MAX}", paths_h)
        script = read("payload/scripts/codex_breadcrumb.sh")
        self.assertIn(f"BREADCRUMB=${{BREADCRUMB:-{BREADCRUMB}}}", script)
        self.assertIn(f"MAX_BYTES=${{BREADCRUMB_MAX_BYTES:-{BREADCRUMB_MAX}}}", script)

    def test_every_rotation_writes_one_dot_one(self):
        """A cap with no rotation silently stops logging; a rotation with no
        cap grows without bound. Both halves have to be there."""
        for rel in (
            "payload/scripts/init.sh",
            "payload/scripts/offline_egress_guard.sh",
            "payload/scripts/usb_eth_service.sh",
            "payload/scripts/recovery_ap.sh",
        ):
            text = read(rel)
            self.assertIn('rm -f "$LOG.1"', text, f"{rel} does not drop the old rotation")
            self.assertIn('mv "$LOG" "$LOG.1"', text, f"{rel} does not rotate")
            self.assertRegex(
                text,
                re.compile(r'LOG_MAX_BYTES=(\$\{[A-Z_]+:-)?32768'),
                f"{rel} does not cap at 32 KiB",
            )

    def test_c_writers_rotate_too(self):
        bthid = read("payload/source/codex_bthid_keyboard.c")
        self.assertIn("#define LOG_MAX_BYTES 32768", bthid)
        self.assertIn('unlink(DEFAULT_LOG ".1")', bthid)
        self.assertIn("rename(DEFAULT_LOG, DEFAULT_LOG \".1\")", bthid)

        routes_ir = read("payload/source/webui/routes_ir.c")
        self.assertIn('unlink(IR_EVENT_LOG ".1")', routes_ir)
        self.assertIn("rename(IR_EVENT_LOG, IR_EVENT_LOG \".1\")", routes_ir)

    def test_lua_writers_rotate_too(self):
        activity = read("payload/activity/codexactivity.lua")
        self.assertIn('INIT_LOG = "/var/volatile/codex-init.log"', activity)
        self.assertIn('os.rename(path, path .. ".1")', activity)

        mqtt = read("payload/mqtt/codexmqtt.lua")
        self.assertIn('local IR_EVENT_LOG = "/var/volatile/codex-ir-events.log"', mqtt)
        self.assertIn('os.rename(IR_EVENT_LOG, IR_EVENT_LOG .. ".1")', mqtt)

    def test_readers_use_the_new_paths(self):
        """The Logs panel, hw-regression and the emulator all have to follow,
        or the panel shows nothing and the regression check silently passes."""
        sysconfig_h = read("payload/source/webui/sysconfig.h")
        for macro in ("INIT_LOG", "RECOVERY_LOG", "BTHID_KEYBOARD_LOG", "IR_EVENT_LOG"):
            self.assertIn(f"SYSTEM_LOG_TAIL \" \" {macro}", sysconfig_h)
        self.assertIn("SYSTEM_BREADCRUMB_SECTION", sysconfig_h)

        # The tails are direct reads now (sysread.c): the same RAM paths, the
        # same newest-lines shape, no awk and no shell per poll.
        sysread_c = read("payload/source/webui/sysread.c")
        for macro in ("INIT_LOG", "RECOVERY_LOG", "BTHID_KEYBOARD_LOG", "IR_EVENT_LOG"):
            self.assertIn(macro, sysread_c)
        self.assertIn("BREADCRUMB_LOG", sysread_c)
        self.assertIn("connect.statedigest?get", sysread_c)

        sysconfig_c = read("payload/source/webui/sysconfig.c")
        self.assertIn("sys_ram_log_sections", sysconfig_c)
        self.assertIn("sys_breadcrumb_section", sysconfig_c)
        self.assertIn("lastBoot", sysconfig_c)

        legacy = read("payload/source/webui/html_legacy.c")
        self.assertIn("sys_ram_log_sections", legacy)
        self.assertIn("Before the last reboot", legacy)

        checks = read("tools/hw-regression/hwreg/checks_core.py")
        self.assertIn("/var/volatile/codex-init.log", checks)

        panel = read("tools/webui-sim/public/js/views/system.js")
        self.assertIn("probe.lastBoot", panel)
        self.assertIn("Before the last reboot", panel)

    def test_the_breadcrumb_is_never_written_from_a_request_path(self):
        """Nothing that runs per IR send or per state poll may write the
        breadcrumb: it is the only flash file Melodious still has. The web
        server only ever reads it, through run_cmd()."""
        for rel in SOURCES:
            if not rel.startswith("payload/source/"):
                continue
            text = read(rel)
            for call in ("fopen(BREADCRUMB_LOG", "open(BREADCRUMB_LOG"):
                self.assertNotIn(
                    call,
                    text,
                    f"{rel} opens the flash breadcrumb from C; only codex_breadcrumb.sh writes it",
                )
        for rel in ("payload/source/webui/sysconfig.c", "payload/source/webui/html_legacy.c"):
            text = read(rel)
            self.assertEqual(
                text.count("sys_breadcrumb_section"),
                1,
                f"{rel} reads the breadcrumb in exactly one place",
            )
        # The one reader of the flash file reads it; nothing opens it to write.
        sysread_c = read("payload/source/webui/sysread.c")
        self.assertIn("BREADCRUMB_LOG", sysread_c)
        self.assertNotIn("O_WRONLY", sysread_c.split("BREADCRUMB_LOG")[0][-200:])


if __name__ == "__main__":
    unittest.main()
