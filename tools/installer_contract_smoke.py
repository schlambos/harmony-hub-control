#!/usr/bin/env python3
"""Deterministic local contract tests for the Step 4A root installers.

Subjects under test (repo root):

* ``install_webui.py``  -- Python installer.
  [PYTHON BEHAVIORAL] coverage: the real installer code is executed through a
  fake SSH/transport harness (a simulated BusyBox hub that answers the
  installer's shell commands). No network, no real ssh. One exception: the
  /cache OTA probe is executed for real under /bin/sh against fixture
  directories (ProbeRealSh), because its exit code is the behavior
  and a faked exit code hid exactly that bug.

* ``install_webui.ps1`` -- PowerShell installer.
  [PS1 STATIC] coverage: structured assertions on flags, constants, path
  arrays, and main-flow call ordering (always run; pwsh not required).
  [PS1 RUNTIME-OPTIONAL] coverage: a pwsh AST parse/param check that runs
  only when pwsh is installed; otherwise it is skipped and left to Main.

* ``desktop/src/hub-update.js`` + ``desktop/src/hub-update/hub_update.sh``
  -- desktop updater.
  [PARITY] coverage: the same hub states reach the same decision with the
  same numbers in all three installers (InstallerParityContract below);
  the desktop suite and the hub-emu QA run the updater itself.

Contract proven (Python behavioral):
  preflight-only stages candidates in a private /var/volatile/codex-install-*
  0700 tree (no mktemp), strict-MD5 verifies them, probes destinations with
  one BusyBox ls/md5sum probe, checks RAM for rollback copies, performs no
  persistent writes/prune/handoff/install/restart, reports ALLOWED/BLOCKED_*,
  and removes only its staging tree; unchanged files are not rewritten; a
  flash-full phase 1 removes every new copy and changes nothing live; strict
  checksum failure; later-rename failure restoring earlier files' bytes and
  original modes; created-file removal on rollback; post-write verification
  failure; simulated service validation failure; incomplete rollback is fatal
  and preserves staging; upgrade preserves existing configuration;
  codex_webui is installed last; no service action before post-install
  verification; only installer handoffs are pruned; reboot only when the
  cloud-blocker files change; free flash is measured from RAM and a short
  hub is blocked before any write, with a fallback when it can't be
  measured; harmony-hub-root's identical Dropbear is hard-linked (copied if
  the link fails) and survives rollback; its leftovers are reported and
  removed automatically before the capacity check (the flag is a no-op
  alias), the spare Dropbear only while SSH runs ours; plus stale binaries
  the hub's own MANIFEST.txt records but this payload no longer ships,
  backup generations past the newest three per kind, and interrupted-install
  temp files -- never /data/resources, /pkg/moosehead, or stock files.

Determinism: no randomness, no clock reads, fixed fake staging suffix,
fixed fake timestamps. All hosts/IDs/credentials are obviously fake
(192.0.2.0/24 TEST-NET-1, hub id 1234, "fake-*" literals).

Run (single command, from the repo root or anywhere):

    python3 tools/installer_contract_smoke.py

Python stdlib only. The Python behavioral suite does NOT require pwsh.
"""

from __future__ import annotations

import ast
import base64
import contextlib
import hashlib
import fnmatch
import json
import importlib.util
import io
import os
import platform
import random
import re
import shutil
import shlex
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TOOLS_DIR.parent
INSTALLER_PY = REPO_ROOT / "install_webui.py"
INSTALLER_PS1 = REPO_ROOT / "install_webui.ps1"

# Obviously fake endpoint/identity literals (TEST-NET-1, no real secrets).
FAKE_HUB_HOST = "192.0.2.10"
FAKE_BROKER = "192.0.2.20"
FAKE_HUB_ID = "1234"
FAKE_MQTT_USER = "fake-user"
FAKE_MQTT_PASSWORD = "fake-password-never-used"
FAKE_STAGE = "/var/volatile/codex-install-fake01"
FAKE_HANDOFF_STAMP = "20260101-000000"
FAKE_EXISTING_GENERATION = "/data/codex-backups/webui-handoff-20251231-235959"


# The hub runs these scripts under BusyBox ash. A Windows host has no POSIX
# /bin/sh with hub paths, so those tests run on Linux and macOS only.
POSIX_HUB_SHELL = unittest.skipUnless(
    os.name == "posix",
    "runs hub shell scripts (BusyBox ash) under a POSIX /bin/sh, not on Windows",
)


def load_installer_module():
    """Import install_webui.py without executing installer logic."""
    spec = importlib.util.spec_from_file_location("install_webui_under_test", INSTALLER_PY)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


INST = load_installer_module()
INST_SOURCE = INSTALLER_PY.read_text(encoding="utf-8")

CONVERSION_PLUGIN_IDS = ("com.melodious.webos", "com.melodious.androidtv")
CONVERSION_FIXTURE_DIR = TOOLS_DIR / "plugins" / "fixtures"
CONVERSION_FIXTURES = {
    "com.melodious.webos": (197_580, "0729039ffbd3ef31e7543ced18e327ce079768b67c42efa30110ab3754a1c6d3"),
    "com.melodious.androidtv": (238_601, "6e593b5ed069c24d217ac97ee5873715d69c51e4d5f4cb900e1e8795734b3e4d"),
}
CONVERSION_LEGACY_PATHS = {
    "com.melodious.webos": ("/data/codex/bin/codex_webos", "/data/codex/webos_service.sh"),
    "com.melodious.androidtv": ("/data/codex/bin/codex_androidtv", "/data/codex/androidtv_service.sh"),
}
_CONVERSION_PACKAGES: dict[str, bytes] = {}


def conversion_package(plugin: str) -> bytes:
    """Local test-only conversion fixture, not a bundled payload file or git lookup."""
    if plugin not in _CONVERSION_PACKAGES:
        _CONVERSION_PACKAGES[plugin] = (CONVERSION_FIXTURE_DIR / f"{plugin}.mpk").read_bytes()
    return _CONVERSION_PACKAGES[plugin]


def md5_bytes(data: bytes) -> str:
    return hashlib.md5(data).hexdigest()


def flip_digest(digest: str) -> str:
    return digest[:-1] + ("0" if digest[-1] != "0" else "1")


def run_probe_against_fixture(probe: str, replacements: dict[str, str]) -> tuple[int, str, str]:
    """Run a hub shell probe string under the host's real /bin/sh.

    Absolute hub paths in the probe are rewritten to fixture directories
    (``replacements`` maps hub prefix -> fixture path); everything else --
    including the probe's exit code, the thing a fake can hide -- is the
    actual string's real behavior. POSIX only; callers skip elsewhere.
    """
    cmd = probe
    for hub_path, fixture in replacements.items():
        cmd = re.sub(re.escape(hub_path) + r"(?=[/\s;\]]|$)", fixture, cmd)
    run = subprocess.run(["/bin/sh", "-c", cmd], capture_output=True, text=True, timeout=30)
    return run.returncode, run.stdout, run.stderr


class FakeHub:
    """Simulated BusyBox hub: a fake filesystem answering the installer's shell.

    Every remote command the installer issues over ssh lands in dispatch().
    The fake records an ordered event log used for sequencing assertions and
    tracks file-level persistent writes (any mutation outside the staging
    prefix). Like the real hub it has no mktemp, stat, readlink, or df.
    """

    def __init__(self, available_bytes: int = 4_000_000) -> None:
        self.fs: dict[str, dict[str, object]] = {}
        self.symlinks: set[str] = set()
        self.events: list[tuple] = []
        self.stage = FAKE_STAGE
        # Free flash, charged with the installer's own jffs2 estimate per new
        # file. codex_flash_free reports it unless flash_probe is False.
        self.available_bytes = available_bytes
        self.flash_total = 5_242_880
        self.flash_probe = True
        # #453: /cache (mtd5) as the RAM-short hub's staging flash. None means
        # the hub has no usable /cache (the probe answers nothing).
        self.cache_available_bytes: int | None = 4_000_000
        self.cache_total = 5_242_880
        self.cache_type = "0x72b6"
        self.cache_stage = ""
        self.cache_stale: list[str] = []
        self.uname = "uid=0(root) gid=0(root)\nLinux harmony-fake 3.10.14-codex #1 MIPS\n"
        self.layout_r = False
        # #460: stock firmware-download artifacts already on /cache, and
        # whether the probe answers.
        self.cache_ota: list[str] = []
        self.cache_ota_probe_fail = False
        # A unionfs that refuses hard links.
        self.fail_link = False
        # harmony-hub-root staging folders: path -> (bytes, files).
        self.root_stages: dict[str, tuple[int, int]] = {}
        # /pkg/moosehead (the Harmony Hub Extender package) as (bytes, files),
        # or None when the hub never had an Extender.
        self.moosehead: tuple[int, int] | None = None
        # Module names /proc/modules lists, and whether reading it times out.
        self.loaded_modules: set[str] = set()
        self.proc_modules_timeout = False
        self.proc_modules_fail = False
        self.next_inode = 100
        # Report a fresh inode per path, as the hub's unionfs does after a reboot.
        self.union_inodes = False
        self.ram_free_kb = 26_000
        self.ram_inactive_file_kb = 0
        self.ram_slab_reclaimable_kb = 0
        self.backup_listing = [FAKE_EXISTING_GENERATION]
        self.handoff_stamp = FAKE_HANDOFF_STAMP
        self.fail_rename_dest: str | None = None
        # Low-flash sequential installs: fail (or "lose power" during) the
        # .codex-new copy of this destination.
        self.fail_new_copy_dest: str | None = None
        self.fail_new_copy_once: str | None = None
        self.crash_copy_dest: str | None = None
        self.fail_rollback_restore_dest: str | None = None
        # #452, measured on a real hub's jffs2: reported-free bytes no write
        # can use (cp fails with "No space left on device" under it).
        self.write_floor = 0
        # Destinations a running process has open: the replaced or removed
        # old copy gives its flash back only when that process stops
        # (killall <name>, the services restart, or a reboot).
        self.held_open: set[str] = set()
        self.held_flash: dict[str, int] = {}
        # What the held-open scan reports (/proc exe/fd targets), which the
        # preflight must not count as flash a tier-1 replace frees.
        self.held_open_scan: set[str] = set()
        # Files still executing after 15 s: emptying them is refused.
        self.busy_text: set[str] = set()
        # Charge the handoff backup written to flash (off: free, as before).
        self.charge_handoff = False
        # ENOSPC the first N .codex-new writes of this destination while its
        # old copy is still in place (tier 1), whatever the free flash says.
        self.no_space_beside: dict[str, int] = {}
        self.corrupt_staged_md5: str | None = None
        # #456: the next N candidate uploads (stage/NN-<name>) stall and time
        # out, and md5sum answers that lie once per path.
        self.upload_timeout_times = 0
        self.md5_corrupt_once: set[str] = set()
        # Post-install probe corruption: flip the reported md5 after N renames.
        self.file_status_corrupt_md5_after: int | None = None
        self.file_status_wrong_mode: dict[str, str] = {}
        self.file_status_garbage: set[str] = set()
        self.installs_done = 0
        self.smoke_fail = False
        # Transport-level failures (must NOT be RuntimeError subclasses).
        self.timeout_rename_dest: str | None = None
        # Wiring/service exceptions after destinations were replaced.
        self.fail_wiring = False
        self.fail_service_start_times = 0
        # /usr/bin/hal has the multi-remote copy bind-mounted over it.
        self.hal_bound = False
        # The next reboot leaves hal as it was (rcS.local didn't bind the copy).
        self.reboot_keeps_hal = False
        # /usr/bin/hal has the two-screen copy bind-mounted over it, and the
        # gates rcS.local wrote for it (/var/run, gone with every boot).
        self.remotes_bound = False
        self.hal_gates = ""
        # Reads of /usr/bin/hal return the copy bound over it (the two-screen
        # tests; the multi-remote tests place the bytes they want read).
        self.read_through_bind = False
        # The hub's kernel and loader start the two-screen copy.
        self.hal_copy_loads = True
        # A pairing window is open, and hal's rf.info answer.
        self.rf_pairing = False
        self.rf_info = RF_INFO_ONE_SMART
        # What this hub reports as its own Hub ID
        # (/data/luaworks/provision/preferences), and the Hub IDs the root tool
        # handed off for other hubs on this machine (host -> hub id).
        self.preferences = ""
        self.known_hubs: dict[str, str] = {}
        # The pending-restart guard can't be written.
        self.guard_fail = False
        # Short md5sum responses: these paths emit no output line.
        self.md5sum_drop_paths: set[str] = set()
        # Harmony-NG leftovers: link targets (the links are also in
        # self.symlinks), stock programs without their execute bit, and
        # what HARMONY_NG_SCAN finds beyond those (kind -> paths).
        self.link_targets: dict[str, str] = {}
        self.noexec: set[str] = set()
        self.ng_extra: list[tuple[str, str]] = []
        # The backup+remove command fails before removing anything.
        self.fail_ng_backup = False
        # Legacy TV conversion: needed signals come from the fake filesystem,
        # fetch failures are per plugin, and installed plugins are never removed.
        self.plugin_convert_fail: set[str] = set()
        self.installed_plugins: set[str] = set()
        self.conversion_fetches: list[str] = []
        self.legacy_retired = False
        self.retired_plugins: set[str] = set()
        # Model --ensure's conversion-only swap margin and the flash it charges.
        self.plugin_flash_model = False
        self.ensure_replies: list[str] = []
        # ha-melodious#60: folders, FIFOs and the like (the probe's "other"),
        # and files rm can't remove.
        self.other_paths: set[str] = set()
        self.unremovable: set[str] = set()

    # ------------------------------------------------------------- fs model

    def is_staged(self, path: str) -> bool:
        """A path inside a staging tree (RAM or /cache flash), not a hub file."""
        return path.startswith(self.stage + "/") or path == self.stage or (
            bool(self.cache_stage) and (path.startswith(self.cache_stage + "/") or path == self.cache_stage)
        )

    def set_file(self, path: str, data: bytes, mode: str) -> None:
        self.fs[path] = {"data": data, "mode": mode}
        if self.cache_stage and path.startswith(self.cache_stage + "/"):
            # /cache staging costs flash there, not on /data and not RAM.
            cost = INST.flash_estimate(data, path.rsplit("/", 1)[-1])
            self.fs[path]["cache_cost"] = cost
            if self.cache_available_bytes is not None:
                self.cache_available_bytes -= cost
        if not self.is_staged(path):
            self.events.append(("persistent_write", path))

    def remove_file(self, path: str) -> None:
        entry = self.fs.get(path)
        if entry is not None and self.cache_stage and path.startswith(self.cache_stage + "/"):
            if self.cache_available_bytes is not None:
                self.cache_available_bytes += int(entry.get("cache_cost", 0))
        self.release(path)
        self.fs.pop(path, None)

    def links(self, entry: dict[str, object]) -> int:
        return sum(1 for value in self.fs.values() if value is entry)

    def release(self, path: str) -> None:
        """Give back the flash of a persistent file whose last name goes away."""
        entry = self.fs.get(path)
        if entry is None or self.is_staged(path) or self.links(entry) > 1:
            return
        cost = int(entry.get("flash", INST.flash_estimate(entry["data"], path.rsplit("/", 1)[-1])))
        if path in self.held_open:
            self.held_flash[path] = self.held_flash.get(path, 0) + cost
            return
        self.available_bytes += cost

    def stop_holding(self, name: str | None = None) -> None:
        """A process stopped: its replaced files' flash comes back (all of
        them with no name: the services restart, or a reboot)."""
        for path in list(self.held_flash):
            if name is None or path.rsplit("/", 1)[-1] == name:
                self.available_bytes += self.held_flash.pop(path)
        self.held_open = {p for p in self.held_open if name is not None and p.rsplit("/", 1)[-1] != name}

    def inode(self, entry: dict[str, object]) -> int:
        if "inode" not in entry:
            self.next_inode += 1
            entry["inode"] = self.next_inode
        return int(entry["inode"])

    def paths_under_stage(self) -> list[str]:
        return sorted(p for p in self.fs if self.is_staged(p))

    def leftovers(self) -> list[str]:
        return sorted(p for p in self.fs if p.endswith((INST.NEW_SUFFIX, INST.RESTORE_SUFFIX)))

    def real_cache_ota_probe(self) -> tuple[int, str, str]:
        """#460: run the installer's actual CACHE_OTA_PROBE under a real sh
        against a fixture /cache holding this hub's staged artifacts. The
        probe's exit code is part of the behavior -- when the test faked it
        (always 0 with invented output) it hid that the loop exited 1 with
        nothing staged, which turned /cache staging off on every hub.
        cache_ota_probe_fail leaves the fixture dir missing so the real
        probe exits non-zero. Windows has no hub /bin/sh: fabricate there."""
        if os.name != "posix":
            if self.cache_ota_probe_fail:
                return 1, "", "probe failed"
            return 0, "".join(f"ota={p}\n" for p in self.cache_ota), ""
        with tempfile.TemporaryDirectory(prefix="fake-cache-") as td:
            cache_dir = Path(td) / "cache"
            if not self.cache_ota_probe_fail:
                cache_dir.mkdir()
                for p in self.cache_ota:
                    (cache_dir / Path(p).name).touch()
            return run_probe_against_fixture(INST.CACHE_OTA_PROBE, {"/cache": str(cache_dir)})

    def plugin_needed(self, plugin: str) -> bool:
        if plugin == "com.melodious.webos" and "/data/codex/webos/tvs.tsv" in self.fs:
            return True
        if plugin == "com.melodious.androidtv" and any(
            path.startswith("/data/codex/androidtv/") for path in self.fs
        ):
            return True
        if any(path.startswith(f"/data/codex/plugins/state/{plugin}/") for path in self.fs):
            return True
        device = self.fs.get("/data/resources/DeviceList.json")
        if not device:
            return False
        tag = b"melodious-webos-" if plugin == "com.melodious.webos" else b"melodious-androidtv-"
        return tag in device["data"]

    def migrate_legacy_store(self, plugin: str) -> None:
        if plugin == "com.melodious.webos":
            source = self.fs.get("/data/codex/webos/tvs.tsv")
            if source:
                self.set_file(f"/data/codex/plugins/state/{plugin}/vault/tvs.tsv", source["data"], "600")
        else:
            for path, source in list(self.fs.items()):
                if not path.startswith("/data/codex/androidtv/"):
                    continue
                name = path.rsplit("/", 1)[-1]
                if not (name in ("client.key.der", "client.crt.der", "tvs.tsv")
                        or (name.startswith("tv-") and name.endswith(".crt.der"))
                        or (name.startswith("inputs-") and name.endswith(".tsv"))):
                    continue
                self.set_file(f"/data/codex/plugins/state/{plugin}/vault/{name}", source["data"], "600")
        self.set_file(f"/data/codex/plugins/state/{plugin}/migrated.v1", b"1\n", "600")

    def convert_plugins(self) -> tuple[int, str, str]:
        out = []
        failed = False
        for plugin in CONVERSION_PLUGIN_IDS:
            if plugin in self.installed_plugins:
                out.append(f"unchanged={plugin}")
                continue
            if not self.plugin_needed(plugin):
                out.append(f"not-needed={plugin}")
                continue
            self.conversion_fetches.append(plugin)
            if plugin in self.plugin_convert_fail:
                out.append(f"kept={plugin} refused={{\"ok\":false,\"error\":\"offline\"}}")
                failed = True
                continue
            if self.plugin_flash_model:
                package = conversion_package(plugin)
                need = len(package) + 128 * 1024
                if self.available_bytes < need:
                    reply = (f"{{\"ok\":false,\"error\":\"low_flash\",\"required\":{need},"
                             f"\"available\":{self.available_bytes}}}")
                    self.ensure_replies.append(reply)
                    out.append(f"kept={plugin} refused={reply}")
                    failed = True
                    continue
                self.available_bytes -= INST.flash_estimate(package, "worker")
            self.installed_plugins.add(plugin)
            self.migrate_legacy_store(plugin)
            out.append(f"plugin={plugin}.mpk {{\"ok\":true}}")
        return (1 if failed else 0), "\n".join(out) + "\n", ""

    def retire_plugins(self) -> tuple[int, str, str]:
        out = []
        for plugin in CONVERSION_PLUGIN_IDS:
            daemon = f"codex_{plugin.rsplit('.', 1)[-1]}"
            if plugin not in self.installed_plugins:
                out.append(f"kept={daemon} (the plugin is not installed)")
                continue
            for path in CONVERSION_LEGACY_PATHS[plugin]:
                self.remove_file(path)
            self.retired_plugins.add(plugin)
            self.legacy_retired = True
            out.append(f"retired={daemon}")
        return 0, "\n".join(out) + "\n", ""

    # ------------------------------------------------------------ dispatch

    def dispatch(self, command: str, input_bytes: bytes | None = None) -> tuple[int, str, str]:
        self.events.append(("cmd", command))
        c = command.strip()

        # The real hub's BusyBox has none of these applets. Match whole words:
        # a bare substring check also matched an MD5 digest ending in "df".
        for missing in ("mktemp", "stat", "readlink", "df", "statvfs"):
            if re.search(rf"(?<![\w-]){missing}(?![\w-])", c):
                raise AssertionError(f"fake hub has no {missing!r}: {c!r}")

        # ha-melodious#60: a temporary name is cleared before it is written.
        # Anything but a regular file there is refused, and nothing runs after
        # a failed rm (TempNameRealSh runs the same text under a real sh).
        clear = re.match(r"^if \[ -L (\S+) \] .*?; fi; rm -f \1(?: && (.+))?$", c, re.S)
        if clear:
            path, rest = shlex.split(clear.group(1))[0], clear.group(2)
            if path in self.symlinks or path in self.other_paths:
                return INST.TEMP_NAME_TAKEN, "", f"{path} is not a regular file"
            if path in self.unremovable:
                return 1, "", f"rm: can't remove '{path}': Read-only file system"
            if path in self.fs:
                self.remove_file(path)
                self.events.append(("rm", path))
            if not rest:
                return 0, "", ""
            # The restore simulation below is keyed on the rm that comes first.
            restore = path.endswith(INST.RESTORE_SUFFIX) and rest.startswith("cp ")
            c = f"rm -f {path}; {rest}" if restore else rest

        if c == "id; uname -a":
            return 0, self.uname, ""

        if c == INST.CACHE_MTD_PROBE:
            return 0, "layout_r\n" if self.layout_r else "", ""

        if c == "if [ -f /var/k6-data-unavailable ]; then echo recovery; fi":
            return 0, "recovery\n" if "/var/k6-data-unavailable" in self.fs else "", ""

        # #575: the installer's first hub command trims an oversized
        # last-boot.log before anything is measured. Accept it and model
        # the recovery: an oversized file is cut to the newest 32 KB
        # (whole lines) and the flash comes back.
        if c == INST.TRIM_BREADCRUMB_COMMAND:
            entry = self.fs.get(INST.BREADCRUMB_LOG)
            if not entry or len(entry["data"]) <= 32768:
                return 0, "", ""
            before = len(entry["data"])
            kept = entry["data"][-32768:]
            nl = kept.find(b"\n")
            if nl != -1:
                kept = kept[nl + 1:]
            freed = max(entry.get("flash", before) - len(kept), 0)
            entry["data"] = kept
            entry["flash"] = len(kept)
            self.available_bytes += freed
            freed_kb = (before - len(kept) + 1023) // 1024
            return 0, f"freed {freed_kb} KB from an oversized log ({INST.BREADCRUMB_LOG})\n", ""

        # codex_webui supervision stand-aside hold (RAM): set/clear are
        # not persistent mutations.
        if c == INST.WEBUI_HOLD_SET.rstrip("; ") or c == INST.WEBUI_HOLD_CLEAR.rstrip("; "):
            self.events.append(("webui_hold", "set" if "awk" in c else "clear"))
            return 0, "", ""

        if c == INST.MELODIOUS_OFF_CHECK_CMD:
            is_off = INST.MELODIOUS_OFF_MARKER in self.fs or INST.LEGACY_MELODIOUS_OFF_MARKER in self.fs
            return 0, "off\n" if is_off else "", ""

        if c == "cat /data/codex/hub_id 2>/dev/null || true":
            entry = self.fs.get("/data/codex/hub_id")
            return 0, entry["data"].decode("utf-8") if entry else "", ""

        if c == INST.hub_reported_hub_id_command():
            return 0, self.preferences, ""

        if c == "cat /proc/meminfo":
            self.events.append(("meminfo",))
            return 0, (
                f"MemTotal:          62524 kB\nMemFree:           {self.ram_free_kb} kB\n"
                f"Inactive(file):    {self.ram_inactive_file_kb} kB\n"
                f"SReclaimable:      {self.ram_slab_reclaimable_kb} kB\n"
            ), ""

        if c.startswith("mkdir " + INST.STAGE_PREFIX):
            path = shlex.split(c)[1]
            if path != self.stage:
                raise AssertionError(f"unexpected staging path {path!r}")
            self.events.append(("staging_create", path, "700"))
            return 0, path + "\n", ""

        if c.startswith("sh /data/codex/bundled_plugins.sh "):
            action = shlex.split(c)[2]
            self.events.append(("bundled_plugins", action))
            if action == "convert":
                return self.convert_plugins()
            if action == "retire":
                return self.retire_plugins()
            raise AssertionError(f"unexpected bundled_plugins.sh action {action!r}")

        if c.startswith("mkdir " + INST.CACHE_STAGE_PREFIX):
            path = shlex.split(c)[1]
            if self.cache_available_bytes is None:
                return 1, "", "mkdir: can't create directory: Read-only file system"
            self.cache_stage = path
            self.events.append(("cache_staging_create", path, "700"))
            return 0, path + "\n", ""

        if c.startswith("for d in /cache/codex-install-*"):
            # The installer's sweep of /cache staging trees a crashed run left.
            self.events.append(("cache_sweep",))
            swept = list(self.cache_stale)
            self.cache_stale = []
            return 0, "".join(f"swept={p}\n" for p in swept), ""

        if c == INST.CACHE_OTA_PROBE:
            # #460: stock's firmware-download probe of /cache -- the actual
            # string, really executed (see real_cache_ota_probe).
            self.events.append(("cache_ota_probe",))
            return self.real_cache_ota_probe()

        if c.startswith("cat > "):
            segments = c.split(" && ")
            path = shlex.split(segments[0])[2]
            mode = shlex.split(segments[1])[1] if len(segments) > 1 else ""
            if self.upload_timeout_times > 0 and re.search(r"/\d\d-", path):
                self.upload_timeout_times -= 1
                self.events.append(("upload_timeout", path))
                raise subprocess.TimeoutExpired(c, 90)
            self.set_file(path, input_bytes or b"", mode)
            self.events.append(("staged_upload", path, mode))
            return 0, "", ""

        if c == f"{self.stage}/{INST.FLASH_HELPER_NAME} {INST.FLASH_PATH}":
            self.events.append(("flash_probe",))
            if f"{self.stage}/{INST.FLASH_HELPER_NAME}" not in self.fs:
                return 127, "", "sh: codex_flash_free: not found"
            if not self.flash_probe:
                return 1, "", "/data: Function not implemented"
            free = min(self.available_bytes, self.flash_total)
            return 0, (
                f"flash type=0xf15f083d total_bytes={self.flash_total} free_bytes={free} "
                f"avail_bytes={free} path={INST.FLASH_PATH}\n"
            ), ""

        if c == f"{self.stage}/{INST.FLASH_HELPER_NAME} {INST.CACHE_PATH}":
            # #453: the same probe against /cache (mtd5).
            self.events.append(("cache_probe",))
            if f"{self.stage}/{INST.FLASH_HELPER_NAME}" not in self.fs:
                return 127, "", "sh: codex_flash_free: not found"
            if self.cache_available_bytes is None:
                return 1, "", "/cache: No such file or directory"
            free = min(self.cache_available_bytes, self.cache_total)
            return 0, (
                f"flash type={self.cache_type} total_bytes={self.cache_total} free_bytes={free} "
                f"avail_bytes={free} path={INST.CACHE_PATH}\n"
            ), ""

        if c == "cat /proc/modules":
            self.events.append(("proc_modules",))
            if self.proc_modules_timeout:
                raise INST.subprocess.TimeoutExpired(c, 30)
            if self.proc_modules_fail:
                return 1, "", "cat: can't open '/proc/modules'"
            return 0, "".join(f"{m} 12345 0 - Live 0xc0000000\n" for m in sorted(self.loaded_modules)), ""

        if c == getattr(INST, "HARMONY_NG_SCAN", None):
            self.events.append(("harmony_ng_scan",))
            lines = []
            for path in INST.HARMONY_NG_LINKS:
                if path in self.symlinks:
                    lines.append(f"ng_link path={path} target={self.link_targets.get(path, '/nowhere')}")
            for path in INST.HARMONY_NG_STOCK_PROGRAMS:
                if path in self.noexec:
                    lines.append(f"ng_noexec path={path}")
            lines += [f"{kind} path={path}" for kind, path in self.ng_extra]
            return 0, "".join(line + "\n" for line in lines), ""

        if c.startswith("B=" + getattr(INST, "HARMONY_NG_BACKUP_PREFIX", "\0")):
            links = {p: self.link_targets.get(p, "/nowhere") for p in sorted(self.symlinks) if p in INST.HARMONY_NG_REMOVABLE_LINKS}
            if c != INST.harmony_ng_remove_command(links):
                raise AssertionError(f"unexpected Harmony-NG remove command: {c!r}")
            if self.fail_ng_backup:
                return 1, "", "mkdir: can't create directory: No space left on device"
            backup = INST.HARMONY_NG_BACKUP_PREFIX + "20260101-000000"
            listing = "".join(f"lrwxrwxrwx 1 root root 18 Jan  1 00:00 {p} -> {t}\n" for p, t in links.items())
            self.set_file(backup + "/links.txt", listing.encode(), "644")
            restore = "#!/bin/sh\n" + "".join(
                f"rm -f '{p}.codex-new-link'; ln -s '{t}' '{p}.codex-new-link' && mv -f '{p}.codex-new-link' '{p}'\n"
                for p, t in links.items())
            self.set_file(backup + "/restore.sh", restore.encode(), "755")
            for path in links:
                self.symlinks.discard(path)
                self.fs.pop(path, None)
                self.events.append(("rm", path))
            return 0, f"backup={backup}\n", ""

        if c == INST.ROOT_TOOL_SCAN:
            lines = [
                f"root_tool_stage bytes={size} files={files} path={path}"
                for path, (size, files) in sorted(self.root_stages.items())
            ]
            for path in (INST.ROOT_TOOL_DROPBEAR, INST.DROPBEAR_DEST):
                entry = self.fs.get(path)
                if entry is not None and path not in self.symlinks:
                    links = sum(1 for e in self.fs.values() if e is entry)
                    # The hub's unionfs, after a reboot, numbers each path afresh.
                    inode = 900000 + len(path) if self.union_inodes else self.inode(entry)
                    lines.append(f"dropbear_copy inode={inode} links={links} path={path}")
            return 0, "".join(line + "\n" for line in lines), ""

        if c == INST.EXTENDER_SCAN:
            self.events.append(("extender_scan",))
            if self.moosehead is None:
                return 0, "", ""
            size, files = self.moosehead
            return 0, f"extender_package bytes={size} files={files} path={INST.EXTENDER_PACKAGE}\n", ""

        if c == INST.HELD_OPEN_SCAN:
            self.events.append(("held_open_scan",))
            return 0, "".join(f"held_open path={p}\n" for p in sorted(self.held_open_scan)), ""

        if c == INST.BIN_DIR_SCAN:
            lines = []
            manifest = self.fs.get("/data/codex/bin/MANIFEST.txt")
            old = {}
            if manifest is not None:
                for entry in manifest["data"].decode("utf-8", "replace").splitlines():
                    parts = entry.split()
                    if len(parts) == 2 and re.fullmatch(r"[0-9a-f]{32}", parts[0]):
                        old[parts[1]] = parts[0]
            for path in sorted(self.fs):
                if path.startswith("/data/codex/bin/") and "/" not in path[len("/data/codex/bin/"):]:
                    if path in self.symlinks:
                        continue
                    entry = self.fs[path]
                    name = path[len("/data/codex/bin/"):]
                    lines.append(f"bin_file bytes={len(entry['data'])} name={name}")
                    lines.append(f"{md5_bytes(entry['data'])}  {path}")
            for name, digest in sorted(old.items()):
                lines.append(f"old_manifest md5={digest} name={name}")
            return 0, "".join(line + "\n" for line in lines), ""

        if c == INST.BACKUP_SCAN:
            lines = []
            for path in sorted(self.fs):
                if any(path.startswith(root + "/") for root in
                       ("/data/codex/resource-backups", "/data/codex-backups", "/data/codex/update-backups")):
                    if path in self.symlinks:
                        continue
                    lines.append(f"backup_file bytes={len(self.fs[path]['data'])} path={path}")
            return 0, "".join(line + "\n" for line in lines), ""

        if c == INST.ROOT_TOOL_DROPBEAR_REMOVE:
            wrapper = self.fs.get("/usr/sbin/dropbear")
            if INST.DROPBEAR_DEST in self.fs and wrapper and b"/data/codex/bin/dropbear" in wrapper["data"]:
                for path in INST.ROOT_TOOL_FILES:
                    self.remove_file(path)
                    self.events.append(("rm", path))
                return 0, "removed\n", ""
            return 0, "", ""

        if c.startswith("ln "):
            return self.do_link(c)

        if c.startswith("for p in "):
            return self.do_probe(shlex.split(c[len("for p in "):c.index("; do ")]))

        if c == INST.running_hal_command():
            # What runs is what is bound over /usr/bin/hal, if anything.
            path = INST.HAL_REMOTES_DEST if self.remotes_bound else INST.HAL_MULTI_DEST if self.hal_bound else INST.HAL_PATH
            entry = self.fs.get(path)
            conf = self.fs.get(INST.MULTI_REMOTE_CONF, {}).get("data", b"")
            out = (md5_bytes(entry["data"]) + f"  {INST.HAL_PATH}\n") if entry else ""
            out += f"gates={self.hal_gates}\nmulti={conf.decode().strip()}\n"
            out += "multi_copy=" + ("yes" if INST.HAL_MULTI_DEST in self.fs else "no") + "\n"
            return 0, out, ""

        if c == INST.hal_load_check_command():
            self.events.append(("load_check",))
            if INST.HAL_REMOTES_DEST not in self.fs:
                return 0, f"sh: {INST.HAL_REMOTES_DEST}: not found\nrc=127\n", ""
            if not self.hal_copy_loads:
                return 0, "Segmentation fault\nrc=139\n", ""
            # As the hub prints it: the usage text has no trailing newline, so
            # the status lands glued to it ("...threadrc=1") unless the check
            # command puts it on its own line (the f6bd325 fix).
            usage = f"Usage: {INST.HAL_REMOTES_DEST}\n\t-d: enable debug\n\t-w: disable watchdog thread"
            if "echo; echo rc=" in c:
                return 0, usage + "\nrc=1\n", ""
            return 0, usage + "rc=1\n", ""

        if c == f"echo 0 > {INST.TWO_SCREEN_CONF}":
            self.set_file(INST.TWO_SCREEN_CONF, b"0\n", "644")
            return 0, "", ""

        if c.startswith("md5sum "):
            return self.do_md5sum(shlex.split(c)[1:])

        if c.startswith("cp -p "):
            return self.do_rollback_copy(c)

        if c.startswith("cp "):
            return self.do_copy(c)

        if c.startswith("mv -f "):
            src, dst = shlex.split(c)[2:4]
            return self.do_rename(src, dst)

        if c.startswith("rm -rf "):
            target = shlex.split(c)[2]
            self.events.append(("rm_rf", target))
            for path in list(self.fs):
                if path == target or path.startswith(target + "/"):
                    if self.cache_stage and path.startswith(self.cache_stage + "/"):
                        # /cache staging: its flash comes back there.
                        cost = int(self.fs[path].get("cache_cost", 0))
                        if self.cache_available_bytes is not None:
                            self.cache_available_bytes += cost
                    else:
                        self.release(path)
                    self.fs.pop(path, None)
                    if path in self.backup_listing:
                        self.backup_listing.remove(path)
            if target == self.cache_stage:
                self.cache_stage = ""
            if target in self.backup_listing:
                self.backup_listing.remove(target)
            if target in self.root_stages:
                # Base64 chunks take about two thirds of their size on jffs2.
                self.available_bytes += self.root_stages.pop(target)[0] * 2 // 3
            return 0, "", ""

        if c in (INST.multi_remote_off_check_command(True), INST.multi_remote_off_check_command(False)):
            # --multi-remote off's check: guard, pairing window, rf.info.
            if not self.hal_bound:
                return 0, "inactive\n", ""
            if c == INST.multi_remote_off_check_command(True):
                if self.guard_fail:
                    return 0, "guard-failed\n", ""
                self.events.append(("guard", INST.MULTI_REMOTE_PENDING))
            if self.rf_pairing:
                return 0, "pairing\n", ""
            return 0, self.rf_info + "\n", ""

        # Rollback restores (rc4 hub-VM gate): the safe write beside the new
        # copy, and the freed-first write that removes the new copy first
        # after checking the rollback copy's MD5. Both are simulated with
        # the same flash accounting as a real cp onto jffs2.
        _safe = re.match(r"^rm -f (\S+); cp (\S+) (\S+) && chmod (\S+) (\S+) && mv -f (\S+) (\S+)$", c)
        if _safe and _safe.group(3) == _safe.group(5) == _safe.group(6) and _safe.group(3).endswith(INST.RESTORE_SUFFIX):
            return self.simulate_restore(_safe.group(2), _safe.group(3), _safe.group(4), _safe.group(7), freed_first=False)
        _free = re.match(
            r"^set -- \$\(md5sum (\S+)\); \[ \"\$1\" = (\S+) \] && rm -f (\S+) (\S+) && cp (\S+) (\S+) && chmod (\S+) (\S+) && mv -f (\S+) (\S+)$", c)
        if _free:
            return self.simulate_restore(_free.group(5), _free.group(6), _free.group(7), _free.group(10),
                                         freed_first=True, expected_md5=_free.group(2))

        if c.startswith("rm -f "):
            target = shlex.split(c)[2]
            if target in self.unremovable or target in self.other_paths:
                return 1, "", f"rm: can't remove '{target}': Read-only file system"
            self.symlinks.discard(target)  # the link goes, not what it points at
            self.remove_file(target)
            self.events.append(("rm", target))
            return 0, "", ""

        if c.startswith("test ! -e "):
            target = shlex.split(c)[3]
            return (1, "", "") if target in self.fs else (0, "", "")

        if c.startswith("mkdir -p") and "ln -s dropbearmulti" in c and "wiring_ok" in c:
            if self.fail_wiring:
                return 0, "wiring_failed\n", "simulated wiring failure"
            self.events.append(("wiring",))
            if INST.REPAIR_REMOTE_MAPS_FLAG in c:
                self.events.append(("repair_flag", INST.REPAIR_REMOTE_MAPS_FLAG))
            return 0, "wiring_ok\n", ""

        if c.startswith("mkdir -p"):
            self.events.append(("mkdir",))
            return 0, "", ""

        if c.startswith("for d in /data/codex-backups"):
            return 0, "".join(p + "\n" for p in self.backup_listing), ""

        if c.startswith("S=$(date"):
            # Handoff create (flash root, or a RAM staging root for low-flash
            # installs) and the RAM-to-flash persist copy share this shape:
            # S=$(date ...); B=<root>; I="$B/.incomplete-webui-handoff-$S"; ...
            match = re.search(r"B=([^;]+);", c)
            root = match.group(1) if match else INST.HANDOFF_ROOT
            created = f"{root}/webui-handoff-{self.handoff_stamp}"
            if root.startswith(self.stage):
                # RAM handoff: copy the probe-visible handoff files under
                # the staging root, charged no flash (it is tmpfs).
                total = 0
                for path in INST.HANDOFF_REQUIRED_PATHS:
                    entry = self.fs.get(path)
                    if entry is None or path in self.symlinks:
                        continue
                    if total + len(entry["data"]) > INST.HANDOFF_BUDGET_BYTES:
                        continue
                    total += len(entry["data"])
                    name = path.replace("/", "_")
                    self.set_file(f"{created}/{name}", entry["data"], entry["mode"])
                self.events.append(("handoff_ram", created))
                return 0, f"handoff={created}\n", ""
            if "cp -r" in c:
                # Persist: copy the RAM handoff files to flash, charged per file.
                src_match = re.search(r"cp -r '?([^' ]+?)'?/\*", c)
                src_dir = src_match.group(1) if src_match else ""
                for path in sorted(self.fs):
                    if not path.startswith(src_dir + "/"):
                        continue
                    data = self.fs[path]["data"]
                    cost = INST.flash_estimate(data, path.rsplit("/", 1)[-1])
                    if cost > self.available_bytes:
                        return 1, "", "cp: write error: No space left on device"
                    self.available_bytes -= cost
                    self.set_file(f"{created}/{path.rsplit('/', 1)[-1]}", data, self.fs[path]["mode"])
                self.events.append(("handoff", created))
                self.backup_listing.append(created)
                return 0, f"handoff={created}\n", ""
            if self.charge_handoff:
                cost = total = 0
                for path in INST.HANDOFF_REQUIRED_PATHS:
                    entry = self.fs.get(path)
                    if entry is None or path in self.symlinks:
                        continue
                    if total + len(entry["data"]) > INST.HANDOFF_BUDGET_BYTES:
                        continue
                    total += len(entry["data"])
                    cost += INST.flash_estimate(entry["data"], path.replace("/", "_"))
                if cost + self.write_floor > self.available_bytes:
                    return 1, "", "cp: write error: No space left on device"
                self.available_bytes -= cost
            self.events.append(("handoff", created))
            self.backup_listing.append(created)
            return 0, f"handoff={created}\n", ""

        if "killall codex_webui" in c and "killall codex_bthid_keyboard" in c:
            self.events.append(("service", "start"))
            if INST.WEBUI_HOLD_SET in c and "/data/codex/bin/codex_webui 8080" in c:
                self.events.append(("webui_hold", "start-services"))
            self.stop_holding()
            if self.fail_service_start_times > 0:
                self.fail_service_start_times -= 1
                return 1, "", "simulated service start failure"
            return 0, " 4242 root     codex_webui\n", ""

        if c.startswith("killall "):
            # A tier-2 low-flash step stopping a running copy, then emptying
            # the old file: its flash comes back whoever still has it open.
            name = shlex.split(c)[1]
            self.events.append(("killall", name))
            self.stop_holding(name)
            match = re.search(r"until cp /dev/null '?([^' ]+)'? 2>/dev/null", c)
            if not match:
                return 0, "", ""
            if c != INST.free_old_copy_command(match.group(1)):
                raise AssertionError(f"unexpected free-old-copy command: {c!r}")
            path = match.group(1)
            if path in self.busy_text:
                return 1, "", ""
            entry = self.fs.get(path)
            if entry is not None:
                self.available_bytes += self.held_flash.pop(path, 0)
                self.held_open.discard(path)
                self.release(path)
                self.fs[path] = {"data": b"", "mode": entry["mode"], "flash": 0}
                self.events.append(("emptied", path))
            return 0, "emptied\n", ""

        if c.startswith("(/bin/sleep 2;"):
            self.events.append(("service", "reboot"))
            self.stop_holding()
            # Like rcS.local at the next boot: the two-screen copy when its
            # setting asks for it, else the multi-remote copy when its setting is 1.
            conf = self.fs.get(INST.MULTI_REMOTE_CONF, {}).get("data")
            two = self.fs.get(INST.TWO_SCREEN_CONF, {}).get("data", b"").decode().strip()
            self.remotes_bound, self.hal_gates = False, ""
            if two in INST.TWO_SCREEN_SETTINGS.values() and INST.HAL_REMOTES_DEST in self.fs and not self.reboot_keeps_hal:
                if two.endswith("once"):
                    self.fs[INST.TWO_SCREEN_CONF]["data"] = b"0\n"
                self.remotes_bound = True
                self.hal_gates = "1" + ("1" if conf == b"1\n" else "0") + ("1" if two.startswith("serial") else "0")
            elif two not in INST.TWO_SCREEN_SETTINGS.values():
                self.fs.pop(INST.HAL_REMOTES_DEST, None)
            self.hal_bound = (
                not self.remotes_bound and conf == b"1\n" and INST.HAL_MULTI_DEST in self.fs and not self.reboot_keeps_hal
            )
            return 0, "rebooting\n", ""

        if c == INST.hal_bound_command():
            return 0, ("bound\n" if self.hal_bound or self.remotes_bound else "stock\n"), ""

        if c == f"touch {INST.MULTI_REMOTE_PENDING} 2>/dev/null; true":
            self.events.append(("guard", INST.MULTI_REMOTE_PENDING))
            return 0, "", ""

        raise AssertionError(f"fake hub received unexpected command: {c!r}")

    # --------------------------------------------------------- sub-handlers

    def do_probe(self, paths: list[str]) -> tuple[int, str, str]:
        if self.installs_done > 0:
            self.events.append(("verify_installed",))
        self.events.append(("probe", tuple(paths)))
        lines = []
        for path in paths:
            if path in self.file_status_garbage:
                lines.append(f"file_status type=regular perm=?????????? bytes=x md5=none path={path}")
            elif path in self.symlinks:
                lines.append(f"file_status type=symlink path={path}")
            elif path in self.other_paths:
                lines.append(f"file_status type=other path={path}")
            elif path not in self.fs:
                lines.append(f"file_status type=absent path={path}")
            else:
                entry = self.fs[path]
                mode = entry["mode"]
                if self.installs_done > 0:
                    mode = self.file_status_wrong_mode.get(path, mode)
                digest = md5_bytes(entry["data"])
                if (
                    self.file_status_corrupt_md5_after is not None
                    and self.installs_done >= self.file_status_corrupt_md5_after
                ):
                    digest = flip_digest(digest)
                lines.append(
                    f"file_status type=regular perm={mode_to_perm(mode)} "
                    f"bytes={len(entry['data'])} md5={digest} path={path}"
                )
        return 0, "\n".join(lines) + "\n", ""

    def do_md5sum(self, paths: list[str]) -> tuple[int, str, str]:
        lines = []
        for path in paths:
            if any(fnmatch.fnmatch(path, pattern) for pattern in self.md5sum_drop_paths):
                continue
            entry = self.fs.get(path)
            if entry is None:
                return 1, "", f"md5sum: {path}: No such file or directory"
            digest = md5_bytes(entry["data"])
            if self.corrupt_staged_md5 == path:
                digest = flip_digest(digest)
            if path in self.md5_corrupt_once:
                self.md5_corrupt_once.discard(path)
                digest = flip_digest(digest)
            lines.append(f"{digest}  {path}")
        return 0, "\n".join(lines) + "\n", ""

    def do_rollback_copy(self, command: str) -> tuple[int, str, str]:
        segments = command.split(" && ")
        src, dst = shlex.split(segments[0])[2], shlex.split(segments[0])[3]
        entry = self.fs.get(src)
        if entry is None:
            return 1, "", f"cp: {src}: No such file or directory"
        mode = shlex.split(segments[1])[1]
        self.set_file(dst, entry["data"], mode)
        self.events.append(("rollback_copy", src, dst))
        return 0, f"{md5_bytes(entry['data'])}  {dst}\n", ""

    def do_copy(self, command: str) -> tuple[int, str, str]:
        segments = command.split(" && ")
        src, dst = shlex.split(segments[0])[1:3]
        mode = shlex.split(segments[1])[1]
        data = self.fs[src]["data"]
        if dst in self.symlinks:  # the worst a cp does; the hub's 1.13.4 replaces the link
            self.set_file(self.link_targets[dst], data, mode)
            return 0, f"{md5_bytes(data)}  {dst}\n", ""
        if dst.endswith(INST.NEW_SUFFIX):
            dest = dst[: -len(INST.NEW_SUFFIX)]
            if self.crash_copy_dest == dest:
                raise KeyboardInterrupt("simulated power loss during low-flash copy")
            if self.fail_new_copy_dest == dest:
                return 1, "", "cp: write error: No space left on device"
            if self.fail_new_copy_once == dest:
                self.fail_new_copy_once = None
                self.events.append(("no_space", dest))
                return 1, "", "cp: write error: No space left on device"
            cost = INST.flash_estimate(data, dst.rsplit("/", 1)[-1])
            if self.no_space_beside.get(dest, 0) > 0 and dest in self.fs:
                self.no_space_beside[dest] -= 1
                self.set_file(dst, data[:4096], "644")
                self.fs[dst]["flash"] = 0
                self.events.append(("no_space", dest))
                return 1, "", "cp: write error: No space left on device"
            if cost + self.write_floor > self.available_bytes:
                # Real cp leaves a truncated file behind on ENOSPC, with the
                # flash down to what no write can use.
                wrote = max(0, self.available_bytes - self.write_floor)
                self.set_file(dst, data[:wrote], "644")
                self.fs[dst]["flash"] = wrote
                self.available_bytes -= wrote
                self.events.append(("no_space", dest))
                return 1, "", "cp: write error: No space left on device"
            self.available_bytes -= cost
            self.set_file(dst, data, mode)
            self.events.append(("new_copy", dst[: -len(INST.NEW_SUFFIX)]))
            return 0, f"{md5_bytes(data)}  {dst}\n", ""
        if dst.endswith(INST.RESTORE_SUFFIX):
            dest = dst[: -len(INST.RESTORE_SUFFIX)]
            if self.fail_rollback_restore_dest == dest:
                return 1, "", "simulated rollback restore failure"
            final = shlex.split(segments[2])[3]
            self.set_file(final, data, mode)
            self.events.append(("install_file", dest, True))
            return 0, "", ""
        raise AssertionError(f"unexpected copy destination {dst!r}")

    def simulate_restore(self, rb: str, tmp: str, mode: str, dest: str,
                         freed_first: bool, expected_md5: str | None = None) -> tuple[int, str, str]:
        """One rollback restore on the fake hub's jffs2 accounting: writing
        the original costs its flash estimate (and fails at the write floor
        leaving a truncated temp, as cp does); freed-first checks the
        rollback copy's MD5, then removing the temp and the new copy gives
        their flash back before the write."""
        entry = self.fs.get(rb)
        if entry is None:
            return 1, "", f"cp: {rb}: No such file or directory"
        if self.fail_rollback_restore_dest == dest:
            return 1, "", "simulated rollback restore failure"
        if freed_first:
            if expected_md5 is not None and md5_bytes(entry["data"]) != expected_md5:
                return 1, "", "md5 mismatch"
            for path in (tmp, dest):
                if path in self.fs:
                    self.remove_file(path)
                    self.events.append(("rm", path))
        elif tmp in self.fs:
            self.remove_file(tmp)
            self.events.append(("rm", tmp))
        self.symlinks.discard(tmp)
        self.events.append(("rollback_restore_try", dest, freed_first))
        cost = INST.flash_estimate(entry["data"], tmp.rsplit("/", 1)[-1])
        if cost + self.write_floor > self.available_bytes:
            wrote = max(0, self.available_bytes - self.write_floor)
            self.set_file(tmp, entry["data"][:wrote], mode)
            self.fs[tmp]["flash"] = wrote
            self.available_bytes -= wrote
            self.events.append(("no_space_restore", dest, freed_first))
            return 1, "", "cp: write error: No space left on device"
        self.available_bytes -= cost
        self.set_file(tmp, entry["data"], mode)
        self.release(dest)
        self.fs[dest] = self.fs.pop(tmp)
        self.events.append(("persistent_write", dest))
        self.events.append(("install_file", dest, True))
        self.events.append(("rollback_restore", dest, freed_first))
        return 0, f"{md5_bytes(entry['data'])}  {tmp}\n", ""

    def do_link(self, command: str) -> tuple[int, str, str]:
        """`ln SRC DST && chmod MODE DST && md5sum DST`: a second name, same file."""
        segments = command.split(" && ")
        src, dst = shlex.split(segments[0])[1:3]
        mode = shlex.split(segments[1])[1]
        if self.fail_link or src not in self.fs:
            return 1, "", f"ln: {dst}: Operation not permitted"
        if dst in self.fs or dst in self.symlinks:
            return 1, "", f"ln: {dst}: File exists"
        entry = self.fs[src]
        self.fs[dst] = entry
        entry["mode"] = mode
        self.events.append(("persistent_write", dst))
        self.events.append(("link", src, dst[: -len(INST.NEW_SUFFIX)]))
        return 0, f"{md5_bytes(entry['data'])}  {dst}\n", ""

    def do_rename(self, src: str, dst: str) -> tuple[int, str, str]:
        if self.timeout_rename_dest == dst:
            raise subprocess.TimeoutExpired(cmd=f"ssh mv {dst}", timeout=60, output=None, stderr=None)
        if self.fail_rename_dest == dst:
            return 1, "", f"mv: can't rename '{src}': simulated failure"
        if src in self.symlinks:  # the link itself lands over the file
            self.symlinks.discard(src)
            self.symlinks.add(dst)
            self.link_targets[dst] = self.link_targets.pop(src)
            self.fs.pop(dst, None)
            self.events.append(("persistent_write", dst))
            return 0, "", ""
        self.release(dst)
        # Same file under a new name: hard links stay links.
        self.fs[dst] = self.fs.pop(src)
        self.events.append(("persistent_write", dst))
        self.installs_done += 1
        self.events.append(("install_file", dst, False))
        return 0, "", ""

    # ------------------------------------------------------------- queries

    def indices(self, predicate) -> list[int]:
        return [i for i, event in enumerate(self.events) if predicate(event)]

    def first_index(self, predicate) -> int:
        found = self.indices(predicate)
        assert found, f"no event matched {predicate!r} in {self.events!r}"
        return found[0]


def mode_to_perm(mode: str) -> str:
    """`ls -l` permission string for an octal mode (inverse of perm_to_mode)."""
    value = int(mode, 8)
    out = "-"
    for shift in (6, 3, 0):
        bits = (value >> shift) & 7
        out += ("r" if bits & 4 else "-") + ("w" if bits & 2 else "-") + ("x" if bits & 1 else "-")
    return out


def prime_upgrade_hub(hub: FakeHub, pre_modes: dict[str, str] | None = None) -> dict[str, bytes]:
    """Populate a deterministic existing-install hub state (upgrade scenario).

    Returns the original bytes per path so tests can assert byte-exact
    restoration after rollback.
    """
    pre_modes = pre_modes or {}
    originals: dict[str, bytes] = {}

    def put(path: str, data: bytes, mode: str) -> None:
        hub.fs[path] = {"data": data, "mode": mode}
        originals[path] = data

    for name in INST.bin_manifest_names():
        put(f"/data/codex/bin/{name}", f"fake-original-binary {name} v0\n".encode() * 4,
            pre_modes.get(f"/data/codex/bin/{name}", "755"))
    # The pinned build, as an installed Melodious hub has it (Dropbear is no
    # longer in payload/bin/MANIFEST.txt, so bin_manifest_names() misses it).
    put(INST.DROPBEAR_DEST, (INST.PAYLOAD / "bin" / "dropbearmulti").read_bytes(),
        pre_modes.get(INST.DROPBEAR_DEST, "755"))
    for path in ("/usr/sbin/dropbear", "/usr/sbin/dropbearkey"):
        put(path, f"fake-original {path}\n".encode() * 3, pre_modes.get(path, "755"))
    for path in (
        "/data/codex/init.sh",
        "/data/codex/offline_egress_guard.sh",
        "/data/codex/recovery_ap.sh",
        "/data/codex/usb_eth_service.sh",
        "/etc/init.d/rcS.local",
    ):
        put(path, f"fake-original {path}\n".encode() * 3, pre_modes.get(path, "755"))
    for path in (
        "/data/codex/modules/usb-net/r8152.ko",
        "/data/codex/modules/usb-net/usbnet.ko",
        "/data/codex/modules/usb-net/asix.ko",
        "/data/codex/modules/usb-net/cdc_ether.ko",
        "/data/codex/modules/usb-net/cdc_ncm.ko",
        "/data/codex/modules/usb-net/ax88179_178a.ko",
        "/data/codex/modules/usb-net/README.md",
    ):
        put(path, f"fake-original {path}\n".encode() * 3, pre_modes.get(path, "644"))
    put("/opt/luaworks/tasks/connectserver/netservicestarter.lua",
        b"fake-original netservicestarter\n" * 3,
        pre_modes.get("/opt/luaworks/tasks/connectserver/netservicestarter.lua", "644"))
    put("/pkg/codexactivity/codexactivity.lua", b"fake-original codexactivity\n" * 3, "644")
    put("/pkg/codexmqtt/codexmqtt.lua", b"fake-original codexmqtt\n" * 3, "644")
    # Existing configuration an upgrade must preserve.
    put("/data/codex/hub_id", (FAKE_HUB_ID + "\n").encode(), "644")
    put("/data/codex/cloud_blocker.conf", b"1\n", "644")
    put("/data/codexmqtt/config.json", b'{"fake":"old-config"}\n', "600")
    put("/etc/tdeenable", b"1\n", "644")
    # Deliberately absent: if-missing candidates become "create" actions.
    # (/pkg/codexactivity/manifest.json and /pkg/codexmqtt/manifest.json)
    return originals


def prime_current_hub(hub: FakeHub) -> None:
    """A hub that already runs exactly this payload (nothing to install)."""
    prime_upgrade_hub(hub)
    installer = INST.Installer.__new__(INST.Installer)
    installer.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST])
    installer.hub_id = FAKE_HUB_ID
    installer.build_inventory()
    for cand in installer.candidates:
        data = cand.data() if cand.local is not None else (INST.PAYLOAD / "bin" / "dropbearmulti").read_bytes()
        hub.fs[cand.dest] = {"data": data, "mode": cand.mode}


class InstallerHarness:
    """Runs the real installer main() against a FakeHub.

    Patches exactly five seams on the imported module: the ssh transport
    (Installer.run_remote_rc, and Installer.run_remote_raw for binary reads),
    wait_for_port, time.sleep, and the random staging suffix. Everything else
    is real installer code.
    """

    def __init__(self, hub: FakeHub) -> None:
        self.hub = hub
        # Dropbear is fetched, not bundled; tests answer from the pinned build
        # and count the calls (a hub that already has it must download nothing).
        self.dropbear_fetches = 0
        self.dropbear_body = (INST.PAYLOAD / "bin" / "dropbearmulti").read_bytes()
        self.dropbear_raises: Exception | None = None
        self._tmpdir = tempfile.mkdtemp(prefix="installer-contract-")
        self.key_path = os.path.join(self._tmpdir, "fake_id_ed25519")
        with open(self.key_path, "w", encoding="utf-8") as handle:
            handle.write("fake-ssh-private-key-material-never-used\n")

    def close(self) -> None:
        shutil.rmtree(self._tmpdir, ignore_errors=True)

    def base_argv(self, *extra: str) -> list[str]:
        return [
            "--hub-host", FAKE_HUB_HOST,
            "--key-path", self.key_path,
            "--no-prompt",
            "--no-apply-cloud-restart",
            *extra,
        ]

    def run(self, argv: list[str]) -> tuple[int, str, str]:
        hub = self.hub

        def fake_run_remote_rc(self_installer, command, input_bytes=None, timeout=90):
            return hub.dispatch(command, input_bytes)

        def fake_run_remote_raw(self_installer, command, timeout=90):
            # Binary reads (the multi-remote hal): `cat '<path>'` only.
            match = re.match(r"^cat '?([^' ]+)'?$", command.strip())
            if not match:
                raise AssertionError(f"fake hub: unexpected raw command {command!r}")
            hub.events.append(("raw_read", match.group(1)))
            bound = INST.HAL_REMOTES_DEST if hub.remotes_bound else INST.HAL_MULTI_DEST if hub.hal_bound else None
            if match.group(1) == INST.HAL_PATH and bound and hub.read_through_bind:
                entry = hub.fs.get(bound)  # a read of /usr/bin/hal sees the copy bound over it
            else:
                entry = hub.fs.get(match.group(1))
            return (0, entry["data"], "") if entry else (1, b"", f"cat: {match.group(1)}: No such file or directory")

        def fake_wait_for_port(host, port, seconds, label):
            hub.events.append(("port_wait", port, label))
            if hub.smoke_fail and port == 8080:
                raise RuntimeError("simulated service validation failure (fake port 8080)")

        old_rrc = INST.Installer.run_remote_rc
        old_raw = INST.Installer.run_remote_raw
        old_wait = INST.wait_for_port
        old_sleep = INST.time.sleep
        old_suffix = INST.stage_suffix
        old_known = INST.known_hubs_by_host
        old_fetch = INST.dropbear_source.fetch

        def fake_dropbear_fetch(tag="", *args, **kwargs):
            self.dropbear_fetches += 1
            if self.dropbear_raises is not None:
                raise self.dropbear_raises
            return self.dropbear_body

        INST.dropbear_source.fetch = fake_dropbear_fetch
        INST.Installer.run_remote_rc = fake_run_remote_rc
        INST.Installer.run_remote_raw = fake_run_remote_raw
        INST.wait_for_port = fake_wait_for_port
        INST.time.sleep = lambda _seconds: None
        INST.stage_suffix = lambda: FAKE_STAGE[len(INST.STAGE_PREFIX):]
        INST.known_hubs_by_host = lambda: dict(hub.known_hubs)
        stdout_buf, stderr_buf = io.StringIO(), io.StringIO()
        try:
            with contextlib.redirect_stdout(stdout_buf), contextlib.redirect_stderr(stderr_buf):
                try:
                    code = INST.main(argv)
                except SystemExit as exc:
                    code = int(exc.code or 0)
        finally:
            INST.Installer.run_remote_rc = old_rrc
            INST.Installer.run_remote_raw = old_raw
            INST.wait_for_port = old_wait
            INST.time.sleep = old_sleep
            INST.stage_suffix = old_suffix
            INST.known_hubs_by_host = old_known
        return code, stdout_buf.getvalue(), stderr_buf.getvalue()


def kv_values(stdout: str, key: str) -> list[str]:
    prefix = key + "="
    return [line[len(prefix):] for line in stdout.splitlines() if line.startswith(prefix)]


def kv_value(stdout: str, key: str) -> str | None:
    prefix = key + "="
    for line in stdout.splitlines():
        if line.startswith(prefix):
            return line[len(prefix):]
    return None


def kv_multi(stdout: str, key: str) -> list[str]:
    prefix = key + "="
    return [line[len(prefix):] for line in stdout.splitlines() if line.startswith(prefix)]


def install_file_dests(hub: FakeHub, rollback: bool | None = None) -> list[str]:
    return [
        event[1]
        for event in hub.events
        if event[0] == "install_file" and (rollback is None or event[2] is rollback)
    ]


class PythonInstallerPreflight(unittest.TestCase):
    """[PYTHON BEHAVIORAL] --preflight-only contracts: no mutation, verdicts."""

    def setUp(self):
        self.hub = FakeHub()
        self.originals = prime_upgrade_hub(self.hub)
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def assert_no_persistent_mutation(self):
        writes = [e[1] for e in self.hub.events if e[0] == "persistent_write"]
        self.assertEqual(writes, [], f"unexpected persistent writes: {writes}")
        self.assertFalse(any(e[0] in ("install_file", "new_copy", "handoff") for e in self.hub.events))
        self.assertFalse(any(e[0] == "service" for e in self.hub.events))
        # Removing a partial staged upload (#456 retry) is staging hygiene,
        # not a persistent mutation; removing anything else is.
        rms = [e[1] for e in self.hub.events if e[0] == "rm" and not self.hub.is_staged(e[1])]
        self.assertEqual(rms, [], f"unexpected removals: {rms}")
        self.assertEqual(self.hub.fs, {k: v for k, v in self.hub.fs.items()
                                       if not k.startswith(self.hub.stage)})

    def assert_stage_removed_only(self):
        rm_rf_targets = [e[1] for e in self.hub.events if e[0] == "rm_rf"]
        self.assertEqual(rm_rf_targets, [self.hub.stage],
                         "cleanup must remove exactly the owned staging tree")
        self.assertEqual(self.hub.paths_under_stage(), [])
        self.assertEqual(kv_value(self._stdout, "staging_removed"), self.hub.stage)

    def test_ssh_permission_denied_names_the_key_fix(self):
        """[PYTHON BEHAVIORAL] a hub rooted by another tool holds that tool's
        key in authorized_keys; ssh's bare "Permission denied" must come with
        the --key-path hint, and other ssh failures must not get it."""
        installer = object.__new__(INST.Installer)
        installer.run_remote_rc = lambda command, input_bytes=None, timeout=90: (
            255, "", "root@192.0.2.1: Permission denied (publickey).")
        with self.assertRaises(RuntimeError) as denied:
            installer.run_remote("id; uname -a")
        self.assertIn(INST.SSH_KEY_HINT, str(denied.exception))
        installer.run_remote_rc = lambda command, input_bytes=None, timeout=90: (
            255, "", "ssh: connect to host 192.0.2.1 port 22: Connection refused")
        with self.assertRaises(RuntimeError) as refused:
            installer.run_remote("id; uname -a")
        self.assertNotIn(INST.SSH_KEY_HINT, str(refused.exception))

    def test_preflight_only_allowed_no_mutation(self):
        """[PYTHON BEHAVIORAL] preflight stages in a 0700 volatile tree without
        mktemp, verifies MD5 strictly, probes destinations with one BusyBox
        probe, checks RAM, reports ALLOWED, and mutates nothing else."""
        argv = self.harness.base_argv(
            "--preflight-only",
            "--mqtt-broker", FAKE_BROKER,
            "--mqtt-user", FAKE_MQTT_USER,
            "--mqtt-password", FAKE_MQTT_PASSWORD,
        )
        code, stdout, _stderr = self.harness.run(argv)
        self._stdout = stdout
        self.assertEqual(code, 0, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertEqual(kv_value(stdout, "staging_dir"), self.hub.stage)
        self.assertIn(("staging_create", self.hub.stage, "700"), self.hub.events)
        # Staged candidates uploaded at 0600 under the private tree; only the
        # flash probe is executable.
        uploads = [e for e in self.hub.events if e[0] == "staged_upload"]
        self.assertTrue(uploads)
        helper = f"{self.hub.stage}/{INST.FLASH_HELPER_NAME}"
        for _kind, path, mode in uploads:
            self.assertTrue(path.startswith(self.hub.stage + "/"))
            self.assertEqual(mode, "700" if path == helper else "600", f"staged {path} mode")
        self.assertIn(("staged_upload", helper, "700"), self.hub.events)
        self.assertEqual(len([e for e in self.hub.events if e[0] == "probe"]), 1)
        self.assertIn(("meminfo",), self.hub.events)
        self.assertIn(("flash_probe",), self.hub.events)
        self.assertEqual(kv_value(stdout, "flash_capacity_check"), "measured")
        # Sensitive MQTT config redaction in staged + report lines.
        sensitive_lines = [
            line for line in stdout.splitlines()
            if "dest=/data/codexmqtt/config.json" in line and "md5=" in line
        ]
        self.assertTrue(sensitive_lines)
        for line in sensitive_lines:
            self.assertIn("md5=<hidden>", line)
            self.assertNotRegex(line, r"md5=[0-9a-f]{32}")
        self.assert_no_persistent_mutation()
        self.assert_stage_removed_only()

    def test_preflight_totals_cover_changed_files_only(self):
        """[PYTHON BEHAVIORAL] forward bytes are the changed candidates' sizes,
        rollback bytes the replaced originals' sizes, and RAM required is
        rollback plus the fixed margin."""
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self._stdout = stdout
        self.assertEqual(code, 0, stdout)
        lines = [l for l in stdout.splitlines() if l.startswith("candidate ")]
        forward = sum(
            int(re.search(r" bytes=(\d+)", l).group(1))
            for l in lines if re.search(r"action=(replace|create)\b", l)
        )
        rollback = sum(
            len(self.originals[re.search(r" dest=(\S+)", l).group(1)])
            for l in lines if "action=replace" in l
        )
        self.assertEqual(int(kv_value(stdout, "forward_total_bytes")), forward)
        self.assertEqual(int(kv_value(stdout, "rollback_total_bytes")), rollback)
        self.assertEqual(int(kv_value(stdout, "ram_required_bytes")), rollback + INST.RAM_MARGIN_BYTES)

    def test_preflight_blocked_rollback_ram(self):
        """[PYTHON BEHAVIORAL] a hub that can hold the update neither in RAM
        nor on /cache flash refuses with BLOCKED_ROLLBACK_CAPACITY, before
        anything is uploaded or written (#453)."""
        self.hub.ram_free_kb = 1024
        self.hub.cache_available_bytes = None
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self._stdout = stdout
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ROLLBACK_CAPACITY)
        self.assertEqual(kv_value(stdout, "batch_count"), "0")
        # Nothing was uploaded into /var/volatile: RAM is checked first.
        self.assertEqual([e for e in self.hub.events if e[0] == "staged_upload" and e[1].endswith(".codex-new")], [])
        self.assert_no_persistent_mutation()
        self.assert_stage_removed_only()

    def test_preflight_credits_reclaimable_ram(self):
        """[PYTHON BEHAVIORAL] the hub kernel has no MemAvailable, so usable
        RAM is MemFree plus inactive file cache plus reclaimable slab. A 32 MB
        hub after staging (about 1 MiB free, 8 MiB reclaimable) is allowed."""
        self.hub.ram_free_kb = 1176
        self.hub.ram_inactive_file_kb = 7312
        self.hub.ram_slab_reclaimable_kb = 988
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self._stdout = stdout
        self.assertEqual(code, 0, stdout)
        self.assertEqual(int(kv_value(stdout, "ram_free_bytes")), (1176 + 7312 + 988) * 1024)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assert_no_persistent_mutation()
        self.assert_stage_removed_only()

    def test_unchanged_destinations_are_not_rewritten(self):
        """[PYTHON BEHAVIORAL] a destination whose md5 and mode already match
        is reported unchanged and excluded from the forward total."""
        webui = (INST.PAYLOAD / "bin" / "codex_webui").read_bytes()
        self.hub.fs[INST.WEBUI_DEST] = {"data": webui, "mode": "755"}
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self._stdout = stdout
        self.assertEqual(code, 0, stdout)
        line = next(l for l in stdout.splitlines()
                    if l.startswith("candidate ") and f"dest={INST.WEBUI_DEST} " in l)
        self.assertIn("action=unchanged", line)
        self.assertLess(int(kv_value(stdout, "forward_total_bytes")), sum(
            int(re.search(r" bytes=(\d+)", l).group(1))
            for l in stdout.splitlines() if l.startswith("candidate ")))

    def test_strict_staged_md5_failure(self):
        """[PYTHON BEHAVIORAL] a corrupted staged digest is rejected by the
        strict BusyBox md5 verification before any persistent mutation.

        The candidates are uploaded (and so verified on the hub) only once an
        install actually runs (#453): a preflight that uploaded first is what
        stalled a 32 MB hub."""
        first_binary = next(n for n in INST.bin_manifest_names() if n != "codex_webui")
        staged_path = f"{self.hub.stage}/00-{first_binary}"
        self.hub.corrupt_staged_md5 = staged_path
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self._stdout = stdout
        self.assertEqual(code, 1, stderr)
        self.assertIn("staged md5 mismatch", stderr)
        self.assert_no_persistent_mutation()
        self.assert_stage_removed_only()

    def test_dropped_sensitive_checksum_is_fatal(self):
        """[PYTHON BEHAVIORAL] a missing sensitive md5sum line is fatal,
        even though sensitive hashes are redacted from reports."""
        # The staged name is "<index>-<basename>", and the index moves whenever
        # a candidate is added, so match on the name instead of counting.
        self.hub.md5sum_drop_paths.add(f"{self.hub.stage}/*-config.json")
        argv = self.harness.base_argv(
            "--clean-install",
            "--mqtt-broker", FAKE_BROKER,
            "--mqtt-user", FAKE_MQTT_USER,
            "--mqtt-password", FAKE_MQTT_PASSWORD,
        )
        code, stdout, stderr = self.harness.run(argv)
        self._stdout = stdout
        self.assertEqual(code, 1, stderr)
        self.assertIn("sensitive candidate failed md5 verification", stderr)
        self.assert_no_persistent_mutation()
        self.assert_stage_removed_only()

    def test_ssh_keepalives_bound_a_dead_link(self):
        """#456: ssh notices a dead link in seconds (keepalive probes), not
        at the 90 s upload timeout."""
        installer = object.__new__(INST.Installer)
        installer.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST])
        installer.key_path = self.harness.key_path
        args = installer.ssh_base_args()
        self.assertIn("ServerAliveInterval=10", args)
        self.assertIn("ServerAliveCountMax=3", args)

    def test_upload_timeout_once_then_succeeds(self):
        """#456: a candidate upload that stalls partway and times out is
        removed and resent, the install continues, and the throughput
        (bytes and seconds) is logged."""
        self.hub.upload_timeout_times = 1
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self._stdout = stdout
        self.assertEqual(code, 0, stderr or stdout)
        timeouts = [e for e in self.hub.events if e[0] == "upload_timeout"]
        self.assertEqual(len(timeouts), 1)
        path = timeouts[0][1]
        rm_at = self.hub.first_index(lambda e: e == ("rm", path))
        staged_at = [
            i for i, e in enumerate(self.hub.events)
            if e[0] == "staged_upload" and e[1] == path
        ]
        self.assertEqual(len(staged_at), 1, "the stalled file is uploaded exactly once more")
        self.assertLess(rm_at, staged_at[0], "the partial file is removed before the retry")
        self.assertRegex(stdout, r"staged index=\d+ .*bytes=\d+ .*secs=\d+\.\d\d")

    def test_upload_failing_three_times_stops_with_link_message(self):
        """#456: a file whose upload keeps dropping stops the install after
        3 attempts with the plain link-dropping message, changing nothing."""
        self.hub.upload_timeout_times = 3
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self._stdout = stdout
        self.assertEqual(code, 1, stdout + stderr)
        self.assertIn("link to the hub keeps dropping", stderr)
        self.assertIn("move the hub closer to the router or use a wired computer", stderr)
        self.assertIn("Nothing changed on the hub", stderr)
        self.assertIn("kept dropping while files were being sent", stderr)
        self.assertEqual(len([e for e in self.hub.events if e[0] == "upload_timeout"]), 3)
        self.assert_no_persistent_mutation()
        self.assert_stage_removed_only()

    def test_upload_md5_mismatch_once_retries(self):
        """#456: a staged file whose md5 doesn't match right after upload is
        removed and resent instead of aborting the install."""
        first_binary = next(n for n in INST.bin_manifest_names() if n != "codex_webui")
        staged_path = f"{self.hub.stage}/00-{first_binary}"
        self.hub.md5_corrupt_once = {staged_path}
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self._stdout = stdout
        self.assertEqual(code, 0, stderr or stdout)
        uploads = [e for e in self.hub.events if e[0] == "staged_upload" and e[1] == staged_path]
        self.assertEqual(len(uploads), 2, "the mismatched file is uploaded again")
        self.assertIn(("rm", staged_path), self.hub.events)


class PythonInstallerMutating(unittest.TestCase):
    """[PYTHON BEHAVIORAL] normal install, rollback, and service contracts."""

    def setUp(self):
        self.hub = FakeHub()
        self.originals = prime_upgrade_hub(
            self.hub,
            # Non-canonical observed mode: rollback must restore THIS mode,
            # not the candidate's canonical 755.
            pre_modes={"/data/codex/init.sh": "600"},
        )
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)
        self.webui_dest = INST.WEBUI_DEST
        self.protected_configs = [
            "/data/codex/hub_id",
            "/data/codex/cloud_blocker.conf",
            "/data/codexmqtt/config.json",
            "/etc/tdeenable",
        ]
        self.created_paths = [
            "/pkg/codexactivity/manifest.json",
            "/pkg/codexmqtt/manifest.json",
        ]

    def assert_originals_restored(self, restored_modes: dict[str, str]):
        for path, data in self.originals.items():
            entry = self.hub.fs.get(path)
            self.assertIsNotNone(entry, f"{path} missing after rollback")
            self.assertEqual(md5_bytes(entry["data"]), md5_bytes(data),
                             f"{path} bytes not restored")
        for path, mode in restored_modes.items():
            self.assertEqual(self.hub.fs[path]["mode"], mode,
                             f"{path} mode not restored to observed {mode}")
        self.assertEqual(self.hub.leftovers(), [])

    def assert_no_service_before(self, index: int):
        service = self.hub.indices(lambda e: e[0] == "service")
        for i in service:
            self.assertGreater(i, index, f"service action at {i} before index {index}")

    def test_full_install_ordering_config_preservation_webui_last(self):
        """[PYTHON BEHAVIORAL] happy path: rollback copies and handoff precede
        phase 1, every new copy lands before the first rename, codex_webui is
        renamed last, upgrade configuration is preserved, and no service action
        happens before post-write verification."""
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)

        last_rb_copy = max(self.hub.indices(lambda e: e[0] == "rollback_copy"))
        handoff = self.hub.first_index(lambda e: e[0] == "handoff")
        first_copy = self.hub.first_index(lambda e: e[0] == "new_copy")
        last_copy = max(self.hub.indices(lambda e: e[0] == "new_copy"))
        first_install = self.hub.first_index(lambda e: e[0] == "install_file")
        self.assertLess(last_rb_copy, first_copy)
        self.assertLess(handoff, first_copy)
        self.assertLess(last_copy, first_install)

        # codex_webui is the final replacement and appears exactly once.
        forward = install_file_dests(self.hub, rollback=False)
        self.assertEqual(forward[-1], self.webui_dest)
        self.assertEqual(forward.count(self.webui_dest), 1)

        # Upgrade omits protected configuration candidates entirely.
        for path in self.protected_configs:
            self.assertNotIn(path, forward, f"upgrade replaced protected {path}")
        candidate_lines = [l for l in stdout.splitlines() if l.startswith("candidate ")]
        hub_id_lines = [l for l in candidate_lines if "dest=/data/codex/hub_id" in l]
        self.assertEqual(hub_id_lines, [], "upgrade must not carry a hub_id candidate")
        tde_lines = [l for l in candidate_lines if "dest=/etc/tdeenable" in l]
        self.assertTrue(tde_lines and all("action=preserve" in l for l in tde_lines))

        # Existing configuration byte-identical after the install.
        for path in ("/data/codex/hub_id", "/data/codex/cloud_blocker.conf",
                     "/data/codexmqtt/config.json", "/etc/tdeenable"):
            self.assertEqual(md5_bytes(self.hub.fs[path]["data"]),
                             md5_bytes(self.originals[path]))

        # No service action before post-write verification.
        verify_index = self.hub.first_index(lambda e: e[0] == "verify_installed")
        self.assert_no_service_before(verify_index)
        webui_bytes = (INST.PAYLOAD / "bin" / "codex_webui").read_bytes()
        self.assertEqual(md5_bytes(self.hub.fs[self.webui_dest]["data"]),
                         md5_bytes(webui_bytes))
        self.assertEqual(self.hub.fs[self.webui_dest]["mode"], "755")

        # Staging removed, no .codex-new/.codex-rb left, and only candidate
        # dests (plus their temporary copies) were persistently touched.
        rm_rf_targets = [e[1] for e in self.hub.events if e[0] == "rm_rf"]
        self.assertEqual(rm_rf_targets, [self.hub.stage])
        self.assertEqual(self.hub.paths_under_stage(), [])
        self.assertEqual(self.hub.leftovers(), [])
        for event in self.hub.events:
            if event[0] == "persistent_write":
                self.assertTrue(
                    event[1] in forward or event[1].removesuffix(INST.NEW_SUFFIX) in forward,
                    f"unrelated persistent path mutated: {event[1]}",
                )
        self.assertNotIn(("service", "reboot"), self.hub.events)
        # Post-install wiring schedules automatic remote activity map repair (#250).
        repair_index = self.hub.first_index(lambda e: e == ("repair_flag", INST.REPAIR_REMOTE_MAPS_FLAG))
        self.assertGreater(repair_index, verify_index)

    def test_flash_full_in_phase_one_changes_nothing(self):
        """[PYTHON BEHAVIORAL] running out of flash while writing new copies
        removes every copy (including the truncated one), leaves all live
        files untouched, starts no services, and reports BLOCKED_CAPACITY.
        The flash probe is off, so only the two-phase commit protects."""
        self.hub.flash_probe = False
        webui = INST.flash_estimate((INST.PAYLOAD / "bin" / "codex_webui").read_bytes(), "codex_webui.codex-new")
        self.hub.available_bytes = webui  # earlier copies use some of it
        # Unmeasured flash refuses by default now; --skip-flash-check is the
        # owner saying "install anyway", which is where the two-phase commit
        # is the only protection left.
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--skip-flash-check"))
        self.assertEqual(code, 2, stderr or stdout)
        self.assertEqual(kv_multi(stdout, "verdict")[-1], INST.VERDICT_CAPACITY)
        self.assertEqual(kv_value(stdout, "flash_capacity_check"), "two-phase-commit")
        self.assertIn("flash filled up while writing the new copies", stdout)
        self.assertEqual(install_file_dests(self.hub), [])
        self.assert_originals_restored({"/data/codex/init.sh": "600"})
        for path in self.created_paths:
            self.assertNotIn(path, self.hub.fs)
        self.assertFalse(any(e[0] == "service" for e in self.hub.events))
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_nothing_to_install_writes_nothing(self):
        """[PYTHON BEHAVIORAL] a hub that already matches the payload gets no
        handoff, no writes, and no service restart."""
        hub = FakeHub()
        prime_current_hub(hub)
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        code, stdout, stderr = harness.run(harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "changed_count"), "0")
        self.assertEqual([e for e in hub.events if e[0] == "persistent_write"], [])
        self.assertFalse(any(e[0] in ("handoff", "service", "new_copy") for e in hub.events))

    def test_true_reverse_install_order_on_rollback(self):
        """[PYTHON BEHAVIORAL] failing the LAST rename (codex_webui)
        reverse-restores every earlier file to original bytes and observed
        mode, removes created files and leftover copies, and never continues
        to services."""
        self.hub.fail_rename_dest = self.webui_dest
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn("install failed and was rolled back", stderr)

        forward = install_file_dests(self.hub, rollback=False)
        self.assertNotIn(self.webui_dest, forward)
        self.assertTrue(forward)
        restored = install_file_dests(self.hub, rollback=True)
        expected = [d for d in reversed(forward) if d in self.originals]
        self.assertCountEqual(restored, expected, "rollback restores every replaced file")
        # rc4 hub-VM gate: restores run biggest flash gain first (the space a
        # restore frees comes before a file whose original is bigger than its
        # replacement needs it), reverse install order among equals.
        _inst = INST.Installer.__new__(INST.Installer)
        _inst.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST])
        _inst.hub_id = FAKE_HUB_ID
        _inst.build_inventory()
        _new = {c.dest: c for c in _inst.candidates}
        def _delta(dest: str) -> int:
            cand = _new[dest]
            return cand.flash_bytes - cand.flash_bytes * len(self.originals[dest]) // max(cand.bytes, 1)
        deltas = [_delta(d) for d in restored if d in _new]
        self.assertEqual(deltas, sorted(deltas, reverse=True),
                         "rollback restores in descending flash-gain order")
        self.assert_originals_restored({"/data/codex/init.sh": "600"})
        for path in self.created_paths:
            self.assertNotIn(path, self.hub.fs, f"created {path} must be removed")
            self.assertIn(("rm", path), self.hub.events)

        # Never continues: no service actions, no reboot, staging removed.
        self.assertFalse(any(e[0] == "service" for e in self.hub.events))
        rm_rf_targets = [e[1] for e in self.hub.events if e[0] == "rm_rf"]
        self.assertEqual(rm_rf_targets, [self.hub.stage])
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_transport_timeout_rolls_back(self):
        """[PYTHON BEHAVIORAL] transport timeout after earlier replacements
        follows the same rollback path and removes staging."""
        self.hub.timeout_rename_dest = "/data/codex/init.sh"
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn("install failed and was rolled back", stderr)
        self.assertTrue(install_file_dests(self.hub, rollback=True))
        self.assert_originals_restored({"/data/codex/init.sh": "600"})
        self.assertEqual(self.hub.paths_under_stage(), [])
        self.assertFalse(any(e[0] == "service" for e in self.hub.events))

    def test_no_legacy_tv_fetches_nothing_and_an_installed_plugin_is_left_alone(self):
        """[PYTHON BEHAVIORAL] no signals means no install; an existing plugin
        is not removed or fetched even when its devices are gone."""
        self.hub.installed_plugins = {"com.melodious.webos"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.hub.conversion_fetches, [])
        self.assertEqual(self.hub.installed_plugins, {"com.melodious.webos"})
        self.assertNotIn("com.melodious.androidtv", self.hub.installed_plugins)
        self.assertFalse(any(e[0] == "staged_upload" and e[1].endswith(".mpk") for e in self.hub.events))

    def test_legacy_tv_conversion_installs_before_restart_and_retires_last(self):
        """[PYTHON BEHAVIORAL] both legacy TV stores convert before services restart;
        credentials migrate and only then are the old daemons retired."""
        credentials = {
            "com.melodious.webos": b"webos-tv\tsecret\n",
            "com.melodious.androidtv": b"androidtv-tv\tsecret\n",
        }
        for plugin, secret in credentials.items():
            store = "/data/codex/webos/tvs.tsv" if plugin.endswith("webos") else "/data/codex/androidtv/tvs.tsv"
            self.hub.fs[store] = {"data": secret, "mode": "600"}
            for path in CONVERSION_LEGACY_PATHS[plugin]:
                self.hub.fs[path] = {"data": b"legacy daemon\n", "mode": "755"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(set(self.hub.conversion_fetches), set(CONVERSION_PLUGIN_IDS))
        self.assertFalse(any(e[0] == "staged_upload" and e[1].endswith(".mpk") for e in self.hub.events))
        self.assertFalse(any(path.endswith(".stamp") for path in self.hub.fs))
        convert = self.hub.first_index(lambda e: e == ("bundled_plugins", "convert"))
        retire = self.hub.first_index(lambda e: e == ("bundled_plugins", "retire"))
        first_service = self.hub.first_index(lambda e: e[0] == "service")
        last_install = max(self.hub.indices(lambda e: e[0] == "install_file"))
        self.assertLess(last_install, convert)
        self.assertLess(convert, first_service)
        self.assertLess(first_service, retire)
        self.assertEqual(self.hub.installed_plugins, set(CONVERSION_PLUGIN_IDS))
        self.assertEqual(self.hub.retired_plugins, set(CONVERSION_PLUGIN_IDS))
        for plugin, secret in credentials.items():
            for path in CONVERSION_LEGACY_PATHS[plugin]:
                self.assertNotIn(path, self.hub.fs)
            vault = f"/data/codex/plugins/state/{plugin}/vault/tvs.tsv"
            self.assertEqual(self.hub.fs[vault]["data"], secret)
        self.assertEqual(self.hub.fs["/data/codex/webos/tvs.tsv"]["data"], credentials["com.melodious.webos"])
        self.assertEqual(self.hub.fs["/data/codex/androidtv/tvs.tsv"]["data"], credentials["com.melodious.androidtv"])
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_conversion_refusal_keeps_the_update_and_legacy_daemon(self):
        """[PYTHON BEHAVIORAL] an unreachable repository does not roll back the
        update or retire the only working TV integration."""
        plugin = "com.melodious.webos"
        self.hub.fs["/data/codex/webos/tvs.tsv"] = {"data": b"webos-tv\tsecret\n", "mode": "600"}
        for path in CONVERSION_LEGACY_PATHS[plugin]:
            self.hub.fs[path] = {"data": b"legacy daemon\n", "mode": "755"}
        self.hub.plugin_convert_fail = {plugin}
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn("legacy TV conversion is incomplete", stdout)
        self.assertIn(("bundled_plugins", "convert"), self.hub.events)
        self.assertIn(("bundled_plugins", "retire"), self.hub.events)
        self.assertNotIn(plugin, self.hub.installed_plugins)
        self.assertFalse(self.hub.legacy_retired)
        for path in CONVERSION_LEGACY_PATHS[plugin]:
            self.assertIn(path, self.hub.fs)
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_smoke_failure_never_removes_an_installed_plugin_or_retires_the_daemon(self):
        """[PYTHON BEHAVIORAL] rollback leaves a converted plugin installed and
        does not retire the old daemon before the smoke test passed."""
        plugin = "com.melodious.webos"
        self.hub.fs["/data/codex/webos/tvs.tsv"] = {"data": b"webos-tv\tsecret\n", "mode": "600"}
        for path in CONVERSION_LEGACY_PATHS[plugin]:
            self.hub.fs[path] = {"data": b"legacy daemon\n", "mode": "755"}
        self.hub.smoke_fail = True
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn(plugin, self.hub.installed_plugins, "a plugin is never auto-removed")
        self.assertNotIn(("bundled_plugins", "undo"), self.hub.events)
        self.assertNotIn(("bundled_plugins", "retire"), self.hub.events)
        self.assertFalse(self.hub.legacy_retired)
        for path in CONVERSION_LEGACY_PATHS[plugin]:
            self.assertIn(path, self.hub.fs)

    def test_wiring_failure_rolls_back_and_restarts(self):
        """[PYTHON BEHAVIORAL] post-install wiring failure reverses every
        replacement and starts services again with the originals."""
        self.hub.fail_wiring = True
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn("post-install wiring/start failed and changes were rolled back", stderr)
        self.assertTrue(install_file_dests(self.hub, rollback=True))
        self.assert_originals_restored({"/data/codex/init.sh": "600"})
        starts = [e for e in self.hub.events if e == ("service", "start")]
        self.assertGreaterEqual(len(starts), 1)

    def test_service_start_failure_rolls_back_and_restarts(self):
        """[PYTHON BEHAVIORAL] a service-start failure after wiring reverses
        replacements and the retry starts services successfully."""
        self.hub.fail_service_start_times = 1
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn("post-install wiring/start failed and changes were rolled back", stderr)
        self.assertTrue(install_file_dests(self.hub, rollback=True))
        self.assert_originals_restored({"/data/codex/init.sh": "600"})
        starts = [e for e in self.hub.events if e == ("service", "start")]
        self.assertGreaterEqual(len(starts), 2)

    def test_post_write_verification_failure_rolls_back(self):
        """[PYTHON BEHAVIORAL] a post-install checksum mismatch triggers a
        full reverse restore and exits nonzero."""
        self.hub.file_status_corrupt_md5_after = 1
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn("post-install checksum mismatch", stderr)
        self.assertIn("install failed and was rolled back", stderr)
        self.assert_originals_restored({"/data/codex/init.sh": "600"})
        for path in self.created_paths:
            self.assertNotIn(path, self.hub.fs)
        self.assertFalse(any(e[0] == "service" for e in self.hub.events))
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_service_validation_failure_rolls_back_and_restarts(self):
        """[PYTHON BEHAVIORAL] simulated post-install service validation
        failure rolls changes back and restarts services with the originals."""
        self.hub.smoke_fail = True
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn("smoke test failed and changes were rolled back", stderr)
        starts = self.hub.indices(lambda e: e[0] == "service" and e[1] == "start")
        self.assertGreaterEqual(len(starts), 2,
                                "services must be restarted after rollback")
        restore_indices = self.hub.indices(
            lambda e: e[0] == "install_file" and e[2] is True
        )
        self.assertTrue(restore_indices)
        self.assertLess(starts[0], min(restore_indices))
        self.assertLess(max(restore_indices), starts[-1])
        self.assert_originals_restored({"/data/codex/init.sh": "600"})
        self.assertNotIn(("service", "reboot"), self.hub.events)
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_incomplete_rollback_is_fatal_and_preserves_stage(self):
        """[PYTHON BEHAVIORAL] a failed rollback restore is fatal: staging is
        deliberately preserved for manual recovery and never removed."""
        self.hub.fail_rename_dest = self.webui_dest
        self.hub.fail_rollback_restore_dest = "/data/codex/bin/codex_hbus"
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn("rollback incomplete", stderr)
        self.assertIn("Do NOT reboot", stderr)
        # Staging preserved: no rm -rf of the tree, staged files still there.
        self.assertEqual([e[1] for e in self.hub.events if e[0] == "rm_rf"], [])
        self.assertTrue(self.hub.paths_under_stage())
        self.assertFalse(any(e[0] == "service" for e in self.hub.events))
        # The unrestorable file keeps the new content; the others were
        # restored (reverse order continued past the failed item).
        restored = install_file_dests(self.hub, rollback=True)
        self.assertNotIn("/data/codex/bin/codex_hbus", restored)
        self.assertTrue(restored)

    def test_prunes_only_old_installer_handoffs(self):
        """[PYTHON BEHAVIORAL] after the new handoff, only installer-owned
        webui-handoff-* generations beyond the newest HANDOFF_KEEP are
        removed; other backups are never touched."""
        old = [f"{INST.HANDOFF_ROOT}/webui-handoff-2025010{i}-000000" for i in range(1, 5)]
        other = f"{INST.HANDOFF_ROOT}/webui-irdb-fix-20250101T000000Z"
        self.hub.backup_listing = old + [other]
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        pruned = kv_multi(stdout, "pruned")
        self.assertEqual(pruned, old[:2])
        rm_rf_targets = [e[1] for e in self.hub.events if e[0] == "rm_rf"]
        self.assertNotIn(other, rm_rf_targets)
        self.assertEqual(set(rm_rf_targets), set(old[:2]) | {self.hub.stage})

    def test_reboot_only_when_cloud_blocker_or_plugins_change(self):
        """[PYTHON BEHAVIORAL] without --no-apply-cloud-restart the hub reboots
        only if netservicestarter.lua, cloud_blocker.conf or an engine plugin
        changed: the engine loads /pkg plugins once, at start."""
        argv = [a for a in self.harness.base_argv() if a != "--no-apply-cloud-restart"]
        code, stdout, stderr = self.harness.run(argv)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(("service", "reboot"), self.hub.events)

        def hub_matching_engine_files():
            hub = FakeHub()
            prime_upgrade_hub(hub)
            same = {
                "/opt/luaworks/tasks/connectserver/netservicestarter.lua":
                    (INST.PAYLOAD / "scripts" / "netservicestarter.lua").read_bytes(),
                "/pkg/codexactivity/codexactivity.lua":
                    (INST.PAYLOAD / "activity" / "codexactivity.lua").read_bytes(),
                "/pkg/codexmqtt/codexmqtt.lua":
                    (INST.PAYLOAD / "mqtt" / "codexmqtt.lua").read_bytes(),
                "/pkg/haautomation/haautomation.lua":
                    (INST.PAYLOAD / "haautomation" / "haautomation.lua").read_bytes(),
                "/pkg/codexactivity/manifest.json": b'{"plugin":"codexactivity"}\n',
                "/pkg/codexmqtt/manifest.json": b'{"plugin":"codexmqtt"}\n',
                "/pkg/haautomation/manifest.json": b'{"plugin":"haautomation"}\n',
            }
            for path, data in same.items():
                hub.fs[path] = {"data": data, "mode": "644"}
            return hub

        hub = hub_matching_engine_files()
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        code, stdout, stderr = harness.run(argv)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn(("service", "reboot"), hub.events)

        hub = hub_matching_engine_files()
        hub.fs["/pkg/codexactivity/codexactivity.lua"]["data"] = b"-- older writer\n"
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        code, stdout, stderr = harness.run(argv)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(("service", "reboot"), hub.events)
        self.assertIn("engine loads the updated plugins", stdout)


class PythonInstallerConversionFlash(unittest.TestCase):
    """[PYTHON BEHAVIORAL] conversion keeps the legacy swap margin. A tight hub
    updates without the plugin when the transient does not fit and keeps its daemon."""

    PLUGIN = "com.melodious.webos"
    LEGACY = CONVERSION_LEGACY_PATHS[PLUGIN]

    def setUp(self):
        self.hub = FakeHub()
        prime_current_hub(self.hub)
        self.hub.fs.pop("/data/codex/bundled_plugins.sh", None)
        package = conversion_package(self.PLUGIN)
        daemon = (package * 2)[:218_600]  # the old daemon's size, as compressible as an ELF
        self.hub.fs[self.LEGACY[0]] = {"data": daemon, "mode": "755"}
        self.hub.fs[self.LEGACY[1]] = {"data": b"#!/bin/sh\n# legacy service loop\n" * 8, "mode": "755"}
        self.hub.fs["/data/codex/webos/tvs.tsv"] = {"data": b"webos-tv\tsecret\n", "mode": "600"}
        self.hub.plugin_flash_model = True
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def used(self):
        return 5_242_880 - self.hub.available_bytes

    def test_hub_with_1272_kib_free_updates_and_the_swap_frees_flash(self):
        self.hub.available_bytes = 1272 * 1024
        before = self.hub.available_bytes
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(("bundled_plugins", "convert"), self.hub.events)
        self.assertTrue(self.hub.legacy_retired)
        for legacy in self.LEGACY:
            self.assertNotIn(legacy, self.hub.fs, f"{legacy} must be gone after the swap")
        self.assertFalse(any(path.endswith(".stamp") for path in self.hub.fs))
        net_used = before - self.hub.available_bytes
        print(f"\n  [measured] 1,272 KiB hub: net flash change of the whole update = {-net_used:+d} bytes "
              f"(free {before} -> {self.hub.available_bytes})")
        self.assertLess(net_used, 0, "the swap is net-negative on flash")

    def test_hub_below_the_transient_updates_unconverted_and_keeps_the_old_daemon(self):
        need = len(conversion_package(self.PLUGIN)) + 128 * 1024
        self.hub.available_bytes = need - 4096
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertTrue(self.hub.ensure_replies and '"error":"low_flash"' in self.hub.ensure_replies[0])
        self.assertIn(("bundled_plugins", "retire"), self.hub.events)
        self.assertFalse(self.hub.legacy_retired)
        self.assertNotIn(self.PLUGIN, self.hub.installed_plugins)
        for legacy in self.LEGACY:
            self.assertIn(legacy, self.hub.fs, f"{legacy} must still be there")
        self.assertFalse(any(path.endswith(".stamp") for path in self.hub.fs))
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_the_boundary_is_package_plus_margin(self):
        need = len(conversion_package(self.PLUGIN)) + 128 * 1024
        self.hub.available_bytes = need + 64 * 1024  # room for the transient and the installer's own small files
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertTrue(self.hub.legacy_retired)

    def test_conversion_fixtures_are_local_and_match_pinned_identities(self):
        payload_dir = (REPO_ROOT / "payload").resolve()
        self.assertEqual(set(CONVERSION_FIXTURES), set(CONVERSION_PLUGIN_IDS))
        _CONVERSION_PACKAGES.clear()
        with mock.patch.object(subprocess, "run", side_effect=AssertionError("unexpected subprocess call")):
            for plugin in CONVERSION_PLUGIN_IDS:
                fixture = (CONVERSION_FIXTURE_DIR / f"{plugin}.mpk").resolve()
                self.assertTrue(fixture.is_file(), f"missing conversion fixture: {fixture}")
                self.assertFalse(fixture.is_relative_to(payload_dir), f"fixture must stay outside payload/: {fixture}")
                data = conversion_package(plugin)
                expected_size, expected_sha = CONVERSION_FIXTURES[plugin]
                self.assertEqual(len(data), expected_size, plugin)
                self.assertEqual(hashlib.sha256(data).hexdigest(), expected_sha, plugin)


class PythonInstallerLowRam(unittest.TestCase):
    """[PYTHON BEHAVIORAL] #453: a 32 MB hub upgrades.

    @clemon79's hub: 17 changed files, about 2.55 MB of rollback copies and
    about 5.5 MB of RAM free. Before this change the installer uploaded every
    candidate into /var/volatile first and only then compared RAM with
    rollback copies + a 4 MiB margin, and refused.
    """

    def setUp(self):
        self.hub = FakeHub()
        self.originals = prime_upgrade_hub(self.hub)
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)
        self.webui_dest = INST.WEBUI_DEST
        self.created_paths = ["/pkg/codexactivity/manifest.json", "/pkg/codexmqtt/manifest.json"]

    def candidate_uploads(self) -> list[tuple]:
        helper = f"{self.hub.stage}/{INST.FLASH_HELPER_NAME}"
        return [
            e for e in self.hub.events
            if e[0] == "staged_upload" and e[1] != helper and "/plugins/" not in e[1]
        ]

    def cache_needs(self) -> tuple[int, int]:
        """(/cache free the whole update needs staged at once, /cache free
        its largest single file needs), from this payload and this fake
        hub's files, as the planner counts them: derived at test time, so a
        payload that grows can't silently turn a test of one path into a
        test of another (#505, #518, #556 hit exactly that)."""
        inst = INST.Installer.__new__(INST.Installer)
        inst.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST, "--hub-id", FAKE_HUB_ID])
        inst.hub_id = FAKE_HUB_ID
        inst.build_inventory()
        per_file = []
        for cand in inst.candidates:
            old = self.hub.fs.get(cand.dest)
            if cand.condition == "if-missing" and old is not None:
                continue
            if old is not None and md5_bytes(old["data"]) == cand.md5:
                continue
            old_size = len(old["data"]) if old is not None else 0
            on_cache = cand.flash_bytes + (cand.flash_bytes * old_size // max(cand.bytes, 1) if old is not None else 0)
            per_file.append(on_cache)

        def need(total: int) -> int:
            on = total + INST.HANDOFF_BUDGET_BYTES
            return on + INST.flash_margin(on) + INST.CACHE_MIN_FREE_BYTES

        return need(sum(per_file)), need(max(per_file))

    def test_ram_is_measured_before_anything_is_uploaded(self):
        """[PYTHON BEHAVIORAL] /proc/meminfo is read before the first candidate
        byte reaches the hub, and a hub that fits nowhere uploads nothing."""
        self.hub.ram_free_kb = 1024
        self.hub.cache_available_bytes = None
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertEqual(code, 2, stdout)
        self.assertEqual(self.candidate_uploads(), [], "nothing may be uploaded into a hub that cannot hold it")

        # And on a hub that can: the measurement still comes first.
        hub = FakeHub()
        prime_upgrade_hub(hub)
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        code, stdout, stderr = harness.run(harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        meminfo = hub.first_index(lambda e: e[0] == "meminfo")
        first_upload = hub.first_index(
            lambda e: e[0] == "staged_upload" and e[1] != f"{hub.stage}/{INST.FLASH_HELPER_NAME}"
        )
        self.assertLess(meminfo, first_upload, "RAM must be measured before the first upload")

    def test_low_ram_hub_installs_from_cache_flash(self):
        """[PYTHON BEHAVIORAL] 1 MB of usable RAM: the candidates and the
        rollback copies are staged on /cache flash, the install finishes, every
        file is verified, and the /cache staging tree is removed."""
        self.hub.ram_free_kb = 1024
        # Exactly what the whole update needs on /cache, from this payload:
        # one batch, however the payload grows.
        self.hub.cache_available_bytes = self.cache_needs()[0]
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "stage_placement"), "cache")
        self.assertEqual(kv_value(stdout, "batch_count"), "1")
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        # Every candidate and rollback copy went to /cache, not to /var/volatile.
        uploads = self.candidate_uploads()
        self.assertTrue(uploads)
        for _kind, path, _mode in uploads:
            self.assertTrue(path.startswith(INST.CACHE_STAGE_PREFIX), path)
        rollback_copies = [e for e in self.hub.events if e[0] == "rollback_copy"]
        self.assertTrue(rollback_copies)
        for _kind, _src, dst in rollback_copies:
            self.assertTrue(dst.startswith(INST.CACHE_STAGE_PREFIX), dst)
        # Installed and verified, with nothing left behind anywhere.
        self.assertIn(self.webui_dest, install_file_dests(self.hub))
        self.assertEqual(self.hub.leftovers(), [])
        self.assertEqual(self.hub.paths_under_stage(), [])
        for path in self.created_paths:
            self.assertIn(path, self.hub.fs)
        self.assertEqual(
            [e[1] for e in self.hub.events if e[0] == "rm_rf"],
            [self.hub.stage, self.hub.cache_stage or f"{INST.CACHE_STAGE_PREFIX}fake01"],
            "both staging trees are removed when the install ends",
        )

    def test_rollback_from_cache_flash_restores_the_originals(self):
        """[PYTHON BEHAVIORAL] a RAM-short hub whose last rename fails rolls
        every touched file back from the /cache rollback copies, byte for byte."""
        self.hub.ram_free_kb = 1024
        self.hub.cache_available_bytes = self.cache_needs()[0]
        self.hub.fail_rename_dest = self.webui_dest
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn("install failed and was rolled back", stderr)
        for path, data in self.originals.items():
            entry = self.hub.fs.get(path)
            self.assertIsNotNone(entry, f"{path} missing after rollback")
            self.assertEqual(md5_bytes(entry["data"]), md5_bytes(data), f"{path} not restored")
        for path in self.created_paths:
            self.assertNotIn(path, self.hub.fs, f"created {path} must be removed")
        self.assertEqual(self.hub.leftovers(), [])
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_batches_when_neither_ram_nor_cache_holds_everything(self):
        """[PYTHON BEHAVIORAL] a hub too small for the whole update anywhere
        installs it in batches, each with its own verified rollback copies."""
        self.hub.ram_free_kb = 6000
        # /cache holds the largest file alone but not the whole update
        # (derived from this payload), so the installer has to batch.
        whole, largest = self.cache_needs()
        self.assertLess(largest, whole)
        self.hub.cache_available_bytes = (largest + whole) // 2
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertGreater(int(kv_value(stdout, "batch_count")), 1)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertIn(self.webui_dest, install_file_dests(self.hub))
        self.assertIn("Batch 1 of", stdout)
        self.assertEqual(self.hub.leftovers(), [])
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_refuses_before_any_write_when_nothing_fits(self):
        """[PYTHON BEHAVIORAL] a hub too small even for one file gets a clear
        refusal with the real numbers, before anything is written."""
        self.hub.ram_free_kb = 1024
        # One byte short of what the largest file needs on its own.
        self.hub.cache_available_bytes = self.cache_needs()[1] - 1
        code, stdout, _ = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ROLLBACK_CAPACITY)
        self.assertTrue(kv_values(stdout, "verdict_reason"))
        self.assertEqual(self.candidate_uploads(), [])
        writes = [e[1] for e in self.hub.events if e[0] == "persistent_write"]
        self.assertEqual(writes, [])
        self.assertFalse(any(e[0] in ("install_file", "handoff", "service") for e in self.hub.events))

    def test_cache_is_not_used_while_a_logitech_firmware_download_is_staged(self):
        """[PYTHON BEHAVIORAL] #460: stock's software update writes into
        /cache too (tempOta*, ota-update.zip), and clears /cache before a
        download. A staged artifact must keep the installer out of /cache,
        so a download starting cannot delete its staging tree (and the
        installer never deletes a download in progress)."""
        self.hub.ram_free_kb = 1024
        self.hub.cache_ota = ["/cache/tempOta4.15.600.zip"]
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ROLLBACK_CAPACITY)
        self.assertIn("a Logitech firmware update is staged there", stdout)
        self.assertIn("tempOta4.15.600.zip", stdout)
        self.assertEqual(self.candidate_uploads(), [])
        self.assertFalse(any(e[0] == "cache_staging_create" for e in self.hub.events))

    def test_cache_is_not_used_when_its_update_probe_cannot_answer(self):
        """[PYTHON BEHAVIORAL] #460: an unanswered /cache check is not proof
        that /cache is safe, so the installer stays in RAM rather than
        guessing."""
        self.hub.ram_free_kb = 1024
        self.hub.cache_ota_probe_fail = True
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertEqual(code, 2, stdout)
        self.assertIn("the /cache update check didn't answer", stdout)
        self.assertFalse(any(e[0] == "cache_staging_create" for e in self.hub.events))

    def test_cache_keeps_stock_reserve_free(self):
        """[PYTHON BEHAVIORAL] #460: staging leaves at least
        CACHE_MIN_FREE_BYTES of /cache free for the hub's own crash logs and
        firmware writes; a near-full /cache is not used at all."""
        self.hub.ram_free_kb = 1024
        self.hub.cache_available_bytes = INST.CACHE_MIN_FREE_BYTES - 1
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertEqual(code, 2, stdout)
        self.assertIn("left for the hub's own logs and firmware updates", stdout)
        self.assertFalse(any(e[0] == "cache_staging_create" for e in self.hub.events))

    def test_only_changed_files_are_uploaded(self):
        """[PYTHON BEHAVIORAL] an unchanged destination costs no RAM: only the
        files that change are staged on the hub."""
        webui = (INST.PAYLOAD / "bin" / "codex_webui").read_bytes()
        self.hub.fs[INST.WEBUI_DEST] = {"data": webui, "mode": "755"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        uploaded = {path.rsplit("/", 1)[-1] for _kind, path, _mode in self.candidate_uploads()}
        self.assertNotIn(f"00-{INST.WEBUI_DEST.rsplit('/', 1)[-1]}", uploaded)
        self.assertNotIn("codex_webui", {p.split("-", 1)[1] for p in uploaded})

    def test_cache_is_skipped_on_kernel6_layout_r_and_non_jffs2(self):
        """[PYTHON BEHAVIORAL] Linux 6.18 / Layout R mounts /cache as tmpfs in
        RAM or omits mtd5 cache: never use /cache as off-RAM staging there."""
        for label, attrs, expected in (
            ("kernel6", {"uname": "uid=0(root) gid=0(root)\nLinux harmony-hub 6.18.65 #1 MIPS\n"}, "Linux 6.18 has no dedicated /cache"),
            ("layout_r", {"layout_r": True}, "Layout R has no /cache"),
            ("tmpfs", {"cache_type": "0x1021994", "cache_available_bytes": 8_388_608, "cache_total": 8_388_608}, "0x1021994, not JFFS2 flash"),
        ):
            with self.subTest(label=label):
                hub = FakeHub()
                prime_upgrade_hub(hub)
                hub.ram_free_kb = 1024
                for k, v in attrs.items():
                    setattr(hub, k, v)
                harness = InstallerHarness(hub)
                self.addCleanup(harness.close)
                code, stdout, _ = harness.run(harness.base_argv("--preflight-only"))
                self.assertEqual(code, 2, stdout)
                self.assertIn(expected, stdout)
                self.assertFalse(any(e[0] == "cache_staging_create" for e in hub.events))


class PythonInstallerFirstInstall(unittest.TestCase):
    """[PYTHON BEHAVIORAL] a hub with no configuration of ours, and a hub whose
    cloud blocker file went missing, both end up with the blocker on."""

    BLOCKER = "/data/codex/cloud_blocker.conf"

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def candidate_line(self, stdout: str, dest: str) -> str:
        lines = [l for l in stdout.splitlines() if l.startswith("candidate ") and f"dest={dest} " in l]
        self.assertEqual(len(lines), 1, f"expected one candidate line for {dest}")
        return lines[0]

    def test_fresh_hub_default_run_writes_configuration(self):
        """[PYTHON BEHAVIORAL] with no /data/codex/hub_id on the hub, a default
        run is a first install: it writes the hub id, the cloud blocker (on) and
        a disabled MQTT config, and installs codex_webui last."""
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertEqual(kv_value(stdout, "preflight_mode"), "clean")
        self.assertIn("first install", stdout)
        self.assertEqual(self.hub.fs["/data/codex/hub_id"]["data"], (FAKE_HUB_ID + "\n").encode())
        self.assertEqual(self.hub.fs[self.BLOCKER]["data"], b"1\n")
        mqtt = self.hub.fs["/data/codexmqtt/config.json"]
        self.assertEqual(mqtt["mode"], "600")
        self.assertIn(b'"enabled": false', mqtt["data"].replace(b'"enabled":false', b'"enabled": false'))
        self.assertEqual(self.hub.fs["/data/codex/codex_breadcrumb.sh"]["mode"], "755")
        self.assertEqual(install_file_dests(self.hub, rollback=False)[-1], INST.WEBUI_DEST)
        self.assertEqual(self.hub.leftovers(), [])

    def test_fresh_install_accepts_older_wizard_payload_without_breadcrumb(self):
        with tempfile.TemporaryDirectory() as tmp:
            payload = Path(tmp) / "payload"
            shutil.copytree(INST.PAYLOAD, payload)
            (payload / "scripts" / "codex_breadcrumb.sh").unlink()
            with mock.patch.object(INST, "PAYLOAD", payload):
                code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertIn(INST.WEBUI_DEST, self.hub.fs)
        self.assertNotIn("/data/codex/codex_breadcrumb.sh", self.hub.fs)

    def test_fresh_hub_takes_hub_id_from_root_tool_handoff(self):
        """[PYTHON BEHAVIORAL] on a fresh hub the root tool's handoff file is
        enough when the hub itself reports that ID: the preflight is ALLOWED and
        creates the hub id, instead of BLOCKED_CONFIGURATION_UNCERTAINTY."""
        self.hub.preferences = '{"mode":3,"remoteId":%s}' % FAKE_HUB_ID
        old = INST.resolve_saved_hub_id
        INST.resolve_saved_hub_id = lambda host: (FAKE_HUB_ID, "test handoff")
        self.addCleanup(setattr, INST, "resolve_saved_hub_id", old)
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertIn("action=create", self.candidate_line(stdout, "/data/codex/hub_id"))
        self.assertIn("action=create", self.candidate_line(stdout, self.BLOCKER))
        writes = [e[1] for e in self.hub.events if e[0] == "persistent_write"]
        self.assertEqual(writes, [], "preflight must not write")

    def test_upgrade_creates_missing_cloud_blocker(self):
        """[PYTHON BEHAVIORAL] an installed hub without the blocker file gets it
        created (on); the rest of its configuration is untouched."""
        originals = prime_upgrade_hub(self.hub)
        del self.hub.fs[self.BLOCKER]
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "preflight_mode"), "upgrade")
        self.assertNotIn("first install", stdout)
        self.assertEqual(self.hub.fs[self.BLOCKER]["data"], b"1\n")
        for path in ("/data/codex/hub_id", "/data/codexmqtt/config.json", "/etc/tdeenable"):
            self.assertEqual(md5_bytes(self.hub.fs[path]["data"]), md5_bytes(originals[path]))

    def test_upgrade_keeps_existing_cloud_blocker_value(self):
        """[PYTHON BEHAVIORAL] an existing blocker value is preserved, even 0."""
        prime_upgrade_hub(self.hub)
        self.hub.fs[self.BLOCKER] = {"data": b"0\n", "mode": "644"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn("action=preserve", self.candidate_line(stdout, self.BLOCKER))
        self.assertEqual(self.hub.fs[self.BLOCKER]["data"], b"0\n")

    def test_skip_cloud_suppression_never_creates_blocker_on_upgrade(self):
        """[PYTHON BEHAVIORAL] --skip-cloud-suppression leaves a missing blocker
        file missing on an upgrade."""
        prime_upgrade_hub(self.hub)
        del self.hub.fs[self.BLOCKER]
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--skip-cloud-suppression"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn(self.BLOCKER, self.hub.fs)


class PythonInstallerUsbPortService(unittest.TestCase):
    """[PYTHON BEHAVIORAL] a fresh install puts /data/codex/usb_port_service.sh
    on the hub, executable, so init.sh's `-x` guard runs it.

    Without it a hub installed from next has no USB port service at all: on
    Linux 6.18 that silently disables USB host mode, the 5 GHz dongle, the
    BLE dongle and 6.18 USB Ethernet (hub-update.js shipped the script; the
    installers did not)."""

    DEST = "/data/codex/usb_port_service.sh"

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def test_fresh_install_writes_the_script_executable(self):
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        entry = self.hub.fs[self.DEST]
        self.assertEqual(entry["mode"], "755")
        self.assertEqual(
            md5_bytes(entry["data"]),
            md5_bytes((INST.PAYLOAD / "scripts" / "usb_port_service.sh").read_bytes()),
        )
        self.assertIn(self.DEST, install_file_dests(self.hub, rollback=False))

    @POSIX_HUB_SHELL
    def test_installed_mode_passes_init_sh_executable_check(self):
        """init.sh starts the service only when the installed file is -x."""
        code, _stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr)
        entry = self.hub.fs[self.DEST]
        init = (INST.PAYLOAD / "scripts" / "init.sh").read_text(encoding="utf-8")
        self.assertIn(f"[ -x {self.DEST} ]", init)
        with tempfile.TemporaryDirectory() as tmp:
            installed = Path(tmp) / "usb_port_service.sh"
            installed.write_bytes(entry["data"])
            installed.chmod(int(entry["mode"], 8))
            probe = subprocess.run(
                ["/bin/sh", "-c", 'if [ -x "$1" ]; then echo executable; else echo not-executable; fi',
                 "sh", str(installed)],
                capture_output=True, text=True, check=True,
            )
        self.assertEqual(probe.stdout.strip(), "executable")

    def test_payload_copy_is_executable_in_the_repo(self):
        """The shipped script carries its own execute bit (git 100755)."""
        script = INST.PAYLOAD / "scripts" / "usb_port_service.sh"
        self.assertTrue(os.access(script, os.X_OK))
        self.assertTrue(os.access(INST.PAYLOAD / "scripts" / "ble_service.sh", os.X_OK))


class PythonInstallerHubIdentity(unittest.TestCase):
    """[PYTHON BEHAVIORAL] a Hub ID is tied to the hub it is written to (#428).

    Setting up two hubs one after another on one computer used to hand the
    second hub the first hub's ID: the installer fell back to "the last hub"
    files (~/.harmony-hub/hub_id.txt, harmony_hub_id.txt) and to host-keyed
    records, and never checked the ID against the hub it was about to write.
    """

    SECOND_HUB_HOST = "192.0.2.11"

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def assert_nothing_written(self):
        writes = [e[1] for e in self.hub.events if e[0] == "persistent_write"]
        self.assertEqual(writes, [], f"unexpected persistent writes: {writes}")
        self.assertFalse(any(e[0] in ("install_file", "new_copy", "handoff", "service") for e in self.hub.events))

    def test_saved_id_for_another_host_is_never_offered(self):
        """[PYTHON BEHAVIORAL] the host-scoped records are the only saved IDs the
        installer reads; the "last hub" text files are ignored outright."""
        with tempfile.TemporaryDirectory() as home:
            config = Path(home) / ".harmony-hub"
            config.mkdir()
            (config / "hub_id.txt").write_text("11112222\n", encoding="utf-8")
            (config / "last_root.json").write_text(
                json.dumps({"host": FAKE_HUB_HOST, "hub_id": "11112222"}), encoding="utf-8"
            )
            (config / "known_hubs.json").write_text(
                json.dumps({FAKE_HUB_HOST: {"host": FAKE_HUB_HOST, "hub_id": "11112222"}}),
                encoding="utf-8",
            )
            with mock.patch.object(INST.Path, "home", staticmethod(lambda: Path(home))):
                self.assertIsNone(INST.resolve_saved_hub_id(self.SECOND_HUB_HOST))
                self.assertEqual(
                    INST.resolve_saved_hub_id(FAKE_HUB_HOST),
                    ("11112222", config / "known_hubs.json"),
                )

    def test_second_hub_refuses_the_first_hubs_id(self):
        """[PYTHON BEHAVIORAL] hub 2 is set up right after hub 1 on the same
        computer: hub 1's ID is in the handoff files, and the installer must
        stop with a plain message instead of writing it to hub 2."""
        self.hub.known_hubs = {FAKE_HUB_HOST: "11112222"}
        old = INST.resolve_saved_hub_id
        INST.resolve_saved_hub_id = lambda host: ("11112222", "test handoff")
        self.addCleanup(setattr, INST, "resolve_saved_hub_id", old)
        code, stdout, stderr = self.harness.run(
            self.harness.base_argv("--hub-host", self.SECOND_HUB_HOST)
        )
        self.assertNotEqual(code, 0, stdout)
        self.assertIn("already belongs to the hub at", stdout + stderr)
        self.assertIn("11112222", stdout + stderr)
        self.assert_nothing_written()

    def test_id_the_hub_does_not_report_is_refused(self):
        """[PYTHON BEHAVIORAL] an explicit --hub-id that the hub itself does not
        report stops the run before anything is written."""
        self.hub.preferences = '{"mode":3,"remoteId":33334444,"cloudAuth":"svcs.myharmony.com;99;33334444;tok"}'
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", "11112222"))
        self.assertNotEqual(code, 0, stdout)
        self.assertIn("is not this hub's ID", stdout + stderr)
        self.assertIn("33334444", stdout + stderr)
        self.assert_nothing_written()

    def test_saved_id_the_hub_does_not_report_is_refused(self):
        """[PYTHON BEHAVIORAL] a handoff ID for this host that the hub does not
        report is refused too: a hub that reports nothing cannot be given an ID
        from a file."""
        old = INST.resolve_saved_hub_id
        INST.resolve_saved_hub_id = lambda host: ("11112222", "test handoff")
        self.addCleanup(setattr, INST, "resolve_saved_hub_id", old)
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertNotEqual(code, 0, stdout)
        self.assertIn("came from a saved file", stdout + stderr)
        self.assert_nothing_written()

    def test_id_the_hub_reports_is_accepted(self):
        """[PYTHON BEHAVIORAL] the same run passes when the hub reports the ID."""
        self.hub.preferences = '{"mode":3,"remoteId":11112222}'
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", "11112222"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.hub.fs["/data/codex/hub_id"]["data"], b"11112222\n")

    def test_reported_ids_ignore_the_account_number(self):
        """[PYTHON BEHAVIORAL] cloudAuth's second field is the Logitech account,
        never a Hub ID, so it must not make a wrong ID look like this hub's."""
        ids = INST.extract_reported_hub_ids(
            '{"cloudAuth":"svcs.myharmony.com;55556666;33334444;token","remoteId":33334444}'
        )
        self.assertEqual(ids, ["33334444"])
        self.assertNotIn("55556666", ids)

    def moved_hub_home(self, home: str) -> Path:
        """A ~/.harmony-hub whose known_hubs.json still lists hub 11112222 at
        its old address (.30), plus an unrelated hub that must be left alone."""
        config = Path(home) / ".harmony-hub"
        config.mkdir(parents=True)
        (config / "known_hubs.json").write_text(
            json.dumps(
                {
                    "192.0.2.30": {"host": "192.0.2.30", "hub_id": "11112222", "source": "harmony-hub-root"},
                    "192.0.2.99": {"host": "192.0.2.99", "hub_id": "77778888", "source": "harmony-hub-root"},
                }
            ),
            encoding="utf-8",
        )
        (config / "last_root.json").write_text(
            json.dumps({"host": "192.0.2.30", "hub_id": "11112222"}), encoding="utf-8"
        )
        self.hub.known_hubs = {"192.0.2.30": "11112222", "192.0.2.99": "77778888"}
        return config

    def test_dhcp_moved_hub_upgrades_and_known_hubs_is_corrected(self):
        """[PYTHON BEHAVIORAL] DHCP moved this hub from .30 to .31: it still
        reports its own ID, so an upgrade with no --hub-id must proceed, and
        known_hubs.json must be corrected to point at the new address instead
        of refusing the hub's own ID as another hub's."""
        with tempfile.TemporaryDirectory() as home:
            config = self.moved_hub_home(home)
            prime_upgrade_hub(self.hub)
            self.hub.fs["/data/codex/hub_id"]["data"] = b"11112222\n"
            self.hub.preferences = '{"mode":3,"remoteId":11112222}'
            with mock.patch.object(INST.Path, "home", staticmethod(lambda: Path(home))):
                code, stdout, stderr = self.harness.run(
                    self.harness.base_argv("--hub-host", "192.0.2.31")
                )
            self.assertEqual(code, 0, stderr or stdout)
            self.assertEqual(self.hub.fs["/data/codex/hub_id"]["data"], b"11112222\n")
            known = json.loads((config / "known_hubs.json").read_text(encoding="utf-8"))
            self.assertNotIn("192.0.2.30", known)
            self.assertEqual(known["192.0.2.31"]["hub_id"], "11112222")
            self.assertEqual(known["192.0.2.99"]["hub_id"], "77778888")
            last_root = json.loads((config / "last_root.json").read_text(encoding="utf-8"))
            self.assertEqual(last_root["host"], "192.0.2.31")

    def test_explicit_id_matching_the_hub_wins_over_a_stale_known_hub(self):
        """[PYTHON BEHAVIORAL] --hub-id that matches what this hub reports is
        its own ID even when known_hubs.json lists that ID at the address the
        hub used to have."""
        with tempfile.TemporaryDirectory() as home:
            config = self.moved_hub_home(home)
            self.hub.preferences = '{"mode":3,"remoteId":11112222}'
            with mock.patch.object(INST.Path, "home", staticmethod(lambda: Path(home))):
                code, stdout, stderr = self.harness.run(
                    self.harness.base_argv("--hub-host", "192.0.2.31", "--hub-id", "11112222")
                )
            self.assertEqual(code, 0, stderr or stdout)
            known = json.loads((config / "known_hubs.json").read_text(encoding="utf-8"))
            self.assertNotIn("192.0.2.30", known)
            self.assertEqual(known["192.0.2.31"]["hub_id"], "11112222")

    def test_clashing_id_is_still_refused_when_the_hub_reports_another_id(self):
        """[PYTHON BEHAVIORAL] two different hubs, one clashing ID: hub 2 at
        .11 reports 33334444, so hub 1's 11112222 (known at .10) is still
        refused and nothing is written."""
        self.hub.known_hubs = {FAKE_HUB_HOST: "11112222"}
        self.hub.preferences = '{"mode":3,"remoteId":33334444}'
        code, stdout, stderr = self.harness.run(
            self.harness.base_argv("--hub-host", self.SECOND_HUB_HOST, "--hub-id", "11112222")
        )
        self.assertNotEqual(code, 0, stdout)
        self.assertIn("11112222", stdout + stderr)
        self.assert_nothing_written()

    def test_blank_hub_first_setup_still_works(self):
        """[PYTHON BEHAVIORAL] a blank, never-provisioned hub reports nothing:
        an explicit fresh Hub ID no known hub uses still installs."""
        self.assertEqual(self.hub.preferences, "")
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", "20264150"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.hub.fs["/data/codex/hub_id"]["data"], b"20264150\n")


class PythonInstallerNtpServers(unittest.TestCase):
    """[PYTHON BEHAVIORAL] --ntp-server writes the custom NTP servers the hub's clock
    sync asks (netservicestarter.lua), clears them with "", refuses what the
    hub would refuse, and leaves the file alone when omitted."""

    CONF = "/data/codex/ntp_servers.conf"

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)
        prime_upgrade_hub(self.hub)

    def writes(self):
        return [e[1] for e in self.hub.events if e[0] == "persistent_write"]

    def test_sets_the_servers_one_per_line(self):
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--ntp-server", "ntp.example.com, 10.0.0.5"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "ntp_servers"), "ntp.example.com,10.0.0.5")
        self.assertEqual(self.hub.fs[self.CONF]["data"], b"ntp.example.com\n10.0.0.5\n")
        self.assertEqual(self.hub.fs[self.CONF]["mode"], "644")

    def test_empty_value_goes_back_to_the_public_servers(self):
        self.hub.fs[self.CONF] = {"data": b"ntp.example.com\n", "mode": "644"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--ntp-server", ""))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "ntp_servers"), "public")
        self.assertEqual(self.hub.fs[self.CONF]["data"], b"")

    def test_omitted_leaves_the_setting_alone(self):
        self.hub.fs[self.CONF] = {"data": b"ntp.example.com\n", "mode": "644"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "ntp_servers"), "unchanged")
        self.assertEqual(self.hub.fs[self.CONF]["data"], b"ntp.example.com\n")
        self.assertNotIn(f"dest={self.CONF} ", stdout)

    def test_bad_values_are_refused_before_anything_is_written(self):
        for value in ("ntp.example.com;reboot", "-x", "a,b,c,d", "a" * 254):
            with self.subTest(value=value):
                self.hub.events.clear()
                code, stdout, stderr = self.harness.run(self.harness.base_argv("--ntp-server", value))
                self.assertNotEqual(code, 0, stdout)
                self.assertIn("--ntp-server", stderr + stdout)
                self.assertEqual(self.writes(), [])

    def test_preflight_writes_nothing(self):
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--preflight-only", "--ntp-server", "ntp.example.com"))
        self.assertEqual(code, 0, stderr or stdout)
        line = [l for l in stdout.splitlines() if l.startswith("candidate ") and f"dest={self.CONF} " in l]
        self.assertEqual(len(line), 1, stdout)
        self.assertIn("action=create", line[0])
        self.assertEqual(self.writes(), [])
        self.assertNotIn(self.CONF, self.hub.fs)


ROOT_TOOL_WRAPPER = b'#!/bin/sh\nexec /data/rootssh/bin/dropbear -s -g -K 300 "$@"\n'


def candidate_flash(stdout: str) -> list[tuple[str, str, int]]:
    """(dest, action, estimated flash bytes) for every candidate line."""
    rows = []
    for line in stdout.splitlines():
        if line.startswith("candidate "):
            rows.append((
                re.search(r" dest=(\S+)", line).group(1),
                re.search(r" action=(\S+)", line).group(1),
                int(re.search(r" flash=(\d+)", line).group(1)),
            ))
    return rows


class PythonInstallerUsbNetModules(unittest.TestCase):
    """[PYTHON BEHAVIORAL] a replaced USB Ethernet module that is loaded
    needs a reboot; one that isn't loaded doesn't."""

    ASIX = INST.USB_NET_MODULES_DIR + "asix.ko"

    def setUp(self):
        self.hub = FakeHub()
        prime_current_hub(self.hub)
        self.hub.fs[self.ASIX] = {"data": b"an older asix.ko\n", "mode": "644"}
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def argv(self) -> list[str]:
        return [a for a in self.harness.base_argv() if a != "--no-apply-cloud-restart"]

    def test_loaded_module_update_reboots(self):
        """...reading /proc/modules before anything is replaced, so a module
        loaded from the new file mid-install doesn't count."""
        self.hub.loaded_modules = {"usbnet", "asix"}
        code, stdout, stderr = self.harness.run(self.argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(("service", "reboot"), self.hub.events)
        self.assertIn("loads the updated USB Ethernet driver", stdout)
        events = self.hub.events
        first_write = next(i for i, e in enumerate(events) if e[0] == "persistent_write")
        self.assertLess(events.index(("proc_modules",)), first_write)
        self.assertEqual(events.count(("proc_modules",)), 1)

    def test_unreadable_module_list_reboots_to_be_safe(self):
        """...a timeout reading /proc/modules counts as loaded, not a crash."""
        self.hub.loaded_modules = {"usbnet"}
        self.hub.proc_modules_timeout = True
        code, stdout, stderr = self.harness.run(self.argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(("service", "reboot"), self.hub.events)

    def test_failed_module_list_read_reboots_to_be_safe(self):
        """...so does a read that fails (non-zero exit)."""
        self.hub.loaded_modules = {"usbnet"}
        self.hub.proc_modules_fail = True
        code, stdout, stderr = self.harness.run(self.argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(("service", "reboot"), self.hub.events)

    def test_first_install_with_no_restart_flag_gives_no_reboot_advice(self):
        """...the advice is for replaced modules only, not newly created ones."""
        del self.hub.fs[self.ASIX]
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn("reboot the hub to load it", stdout)

    def test_unloaded_module_update_does_not_reboot(self):
        self.hub.loaded_modules = {"usbnet"}
        code, stdout, stderr = self.harness.run(self.argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn(("service", "reboot"), self.hub.events)

    def test_no_module_change_does_not_read_proc_modules(self):
        self.hub.fs[self.ASIX] = {"data": (INST.PAYLOAD / "modules" / "usb-net" / "asix.ko").read_bytes(), "mode": "644"}
        self.hub.fs[INST.WEBUI_DEST] = {"data": b"an older codex_webui\n", "mode": "755"}  # something else to install
        self.hub.loaded_modules = {"asix"}
        code, stdout, stderr = self.harness.run(self.argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(("new_copy", INST.WEBUI_DEST), self.hub.events)
        self.assertNotIn(("proc_modules",), self.hub.events)
        self.assertNotIn(("service", "reboot"), self.hub.events)

    def test_no_restart_flag_skips_the_check_and_says_to_reboot(self):
        self.hub.loaded_modules = {"asix"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn(("proc_modules",), self.hub.events)
        self.assertNotIn(("service", "reboot"), self.hub.events)
        self.assertIn("reboot the hub to load it", stdout)

    def test_kernel6_hub_does_not_get_the_modules_and_a_2x_hub_still_does(self):
        """[PYTHON BEHAVIORAL] the 2.6.31 modules are dead on a Linux 6.18 hub
        (the dongle set on mtd5 supplies them): a 6.18 hub gets none of them,
        and its copies are left alone. A 2.x hub is still updated."""
        code, stdout, stderr = self.harness.run(self.argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(self.ASIX, install_file_dests(self.hub, rollback=False))

        hub = FakeHub()
        prime_current_hub(hub)
        hub.fs[self.ASIX] = {"data": b"an older asix.ko\n", "mode": "644"}
        hub.uname = "uid=0(root) gid=0(root)\nLinux harmony-hub 6.18.65 #1 MIPS\n"
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        code, stdout, stderr = harness.run([a for a in harness.base_argv() if a != "--no-apply-cloud-restart"])
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual([d for d in install_file_dests(hub) if d.startswith(INST.USB_NET_MODULES_DIR)], [])
        self.assertEqual(hub.fs[self.ASIX]["data"], b"an older asix.ko\n")
        self.assertNotIn(("proc_modules",), hub.events)


class PythonInstallerDropbearOnDemand(unittest.TestCase):
    """[PYTHON BEHAVIORAL] Dropbear is fetched from the release, in memory,
    only when the hub needs it; a hub that already runs it downloads nothing."""

    DROPBEAR = (INST.PAYLOAD / "bin" / "dropbearmulti").read_bytes()

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)
        prime_upgrade_hub(self.hub)

    def run_install(self, *extra: str):
        return self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID, *extra))

    def test_the_pinned_size_sha_and_flash_cost_match_the_binary(self):
        self.assertEqual(len(self.DROPBEAR), INST.dropbear_source.DROPBEAR_SIZE)
        self.assertEqual(md5_bytes(self.DROPBEAR), INST.DROPBEAR_PIN_MD5)
        self.assertEqual(
            INST.flash_estimate(self.DROPBEAR, "dropbearmulti.codex-new"),
            INST.dropbear_source.DROPBEAR_FLASH_BYTES,
        )

    def test_a_hub_without_it_fetches_the_pinned_build_in_memory(self):
        self.hub.fs.pop(INST.DROPBEAR_DEST, None)
        before = sorted(os.listdir(self.harness._tmpdir))
        code, stdout, stderr = self.run_install()
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.harness.dropbear_fetches, 1)
        self.assertEqual(self.hub.fs[INST.DROPBEAR_DEST]["data"], self.DROPBEAR)
        after = sorted(os.listdir(self.harness._tmpdir))
        self.assertEqual(before, after, "nothing was written beside the installer")

    def test_a_hub_that_already_has_it_downloads_nothing(self):
        code, stdout, stderr = self.run_install()
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.harness.dropbear_fetches, 0)
        self.assertEqual(self.hub.fs[INST.DROPBEAR_DEST]["data"], self.DROPBEAR)

    def test_the_root_tools_copy_is_linked_without_downloading(self):
        self.hub.fs.pop(INST.DROPBEAR_DEST, None)
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.DROPBEAR, "mode": "755"}
        self.hub.fs["/usr/sbin/dropbear"] = {"data": ROOT_TOOL_WRAPPER, "mode": "755"}
        code, stdout, stderr = self.run_install()
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.harness.dropbear_fetches, 0)
        self.assertEqual(self.hub.fs[INST.DROPBEAR_DEST]["data"], self.DROPBEAR)

    def test_a_tampered_download_is_refused_with_a_plain_message(self):
        self.hub.fs.pop(INST.DROPBEAR_DEST, None)
        self.harness.dropbear_raises = INST.dropbear_source.DropbearSourceError(
            INST.dropbear_source.CHECKSUM_MISMATCH)
        code, stdout, stderr = self.run_install()
        self.assertNotEqual(code, 0)
        self.assertIn("SHA-256 mismatch", stderr + stdout)
        self.assertIn("Nothing was used", stderr + stdout)
        self.assertNotIn(INST.DROPBEAR_DEST, self.hub.fs)
        self.assertEqual(install_file_dests(self.hub), [])

    def test_a_local_file_is_the_offline_fallback(self):
        self.hub.fs.pop(INST.DROPBEAR_DEST, None)
        local = os.path.join(self.harness._tmpdir, "chosen-dropbearmulti")
        with open(local, "wb") as handle:
            handle.write(self.DROPBEAR)
        code, stdout, stderr = self.run_install("--dropbearmulti", local)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.harness.dropbear_fetches, 0)
        self.assertEqual(self.hub.fs[INST.DROPBEAR_DEST]["data"], self.DROPBEAR)

    def test_a_local_file_with_another_build_is_refused(self):
        self.hub.fs.pop(INST.DROPBEAR_DEST, None)
        local = os.path.join(self.harness._tmpdir, "wrong-dropbearmulti")
        with open(local, "wb") as handle:
            handle.write(b"not the pinned build")
        code, stdout, stderr = self.run_install("--dropbearmulti", local)
        self.assertNotEqual(code, 0)
        self.assertIn("SHA-256 mismatch", stderr + stdout)
        self.assertEqual(install_file_dests(self.hub), [])


class PythonInstallerFlash(unittest.TestCase):
    """[PYTHON BEHAVIORAL] measured free flash, harmony-hub-root's Dropbear
    reused as a hard link, and its leftovers removed only on request."""

    DROPBEAR = (INST.PAYLOAD / "bin" / "dropbearmulti").read_bytes()

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def root_tool_hub(self, stages: dict[str, tuple[int, int]] | None = None) -> None:
        """A hub harmony-hub-root just rooted: its Dropbear and wrapper, no Melodious."""
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.DROPBEAR, "mode": "755"}
        self.hub.fs["/usr/sbin/dropbear"] = {"data": ROOT_TOOL_WRAPPER, "mode": "755"}
        self.hub.fs["/etc/tdeenable"] = {"data": b"1\n", "mode": "644"}
        self.hub.root_stages.update(stages or {})

    def expected_required(self, stdout: str, linked: tuple[str, ...] = ()) -> int:
        copies = sum(
            flash for dest, action, flash in candidate_flash(stdout)
            if action in ("replace", "create") and dest not in linked
        )
        handoff = int(kv_value(stdout, "handoff_estimate_bytes")) // 2 + 1024
        return copies + handoff + INST.flash_margin(copies)

    def required(self, *extra: str) -> int:
        """flash_required_bytes from a preflight against a copy of this hub."""
        hub = FakeHub(self.hub.available_bytes)
        hub.fs = {path: dict(entry) for path, entry in self.hub.fs.items()}
        hub.root_stages = dict(self.hub.root_stages)
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        _code, stdout, _ = harness.run(harness.base_argv("--preflight-only", *extra))
        return int(kv_value(stdout, "flash_required_bytes"))

    def sequential_required(self, *extra: str) -> int:
        """flash_required_bytes at zero free flash: the low-flash sequential
        requirement (the planner reports its best-case need when blocked)."""
        hub = FakeHub(0)
        hub.fs = {path: dict(entry) for path, entry in self.hub.fs.items()}
        hub.root_stages = dict(self.hub.root_stages)
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        _code, stdout, _ = harness.run(harness.base_argv("--preflight-only", *extra))
        self.assertEqual(kv_value(stdout, "install_mode"), "sequential")
        return int(kv_value(stdout, "flash_required_bytes"))

    def short_after_cleanup(self, stages: dict[str, tuple[int, int]]) -> int:
        """Free flash that is still 50 KB short of the one-file-at-a-time
        need once the root tool's staging folders are removed (the fake hub
        gives back two thirds of their size)."""
        credit = sum(size * 2 // 3 for size, _files in stages.values())
        return self.sequential_required("--hub-id", FAKE_HUB_ID) - credit - 50_000

    def persistent_writes(self) -> list[str]:
        return [e[1] for e in self.hub.events if e[0] == "persistent_write"]

    def test_flash_estimate_models_compression(self):
        """[PYTHON BEHAVIORAL] the jffs2 estimate charges compressed 4 KiB
        nodes: binaries about half, zeros almost nothing, random bytes raw.
        codex_webui is no longer "about half": its text assets are stored
        gzip-9, so jffs2 keeps those pages raw (an ordinary binary is the
        sample for that bound)."""
        webui = (INST.PAYLOAD / "bin" / "codex_webui").read_bytes()
        webui_ratio = INST.flash_estimate(webui, "codex_webui") / len(webui)
        self.assertTrue(0.6 < webui_ratio < 0.7, webui_ratio)
        binary = (INST.PAYLOAD / "bin" / "codex_ble").read_bytes()
        ratio = INST.flash_estimate(binary, "codex_ble") / len(binary)
        self.assertTrue(0.35 < ratio < 0.6, ratio)
        self.assertLess(INST.flash_estimate(bytes(65536), "z"), 2048)
        # One page of incompressible bytes is stored raw.
        random_page = b"".join(hashlib.sha256(bytes([i])).digest() for i in range(128))
        self.assertEqual(INST.flash_estimate(random_page, "r"),
                         ((INST.JFFS2_DIRENT_HEADER + 1 + 3) & ~3) + INST.JFFS2_NODE_HEADER + 4096)

    def test_preflight_reports_measured_flash(self):
        """[PYTHON BEHAVIORAL] the preflight runs codex_flash_free from RAM and
        reports free flash, the estimate for the changed files, and the free
        space left afterwards."""
        prime_upgrade_hub(self.hub)
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertEqual(code, 0, stdout)
        self.assertEqual(kv_value(stdout, "flash_capacity_check"), "measured")
        self.assertEqual(int(kv_value(stdout, "flash_free_bytes")), self.hub.available_bytes)
        self.assertEqual(int(kv_value(stdout, "flash_total_bytes")), self.hub.flash_total)
        self.assertEqual(int(kv_value(stdout, "flash_required_bytes")), self.expected_required(stdout))
        self.assertIsNotNone(kv_value(stdout, "flash_after_bytes"))
        self.assertEqual(self.persistent_writes(), [])

    def test_preflight_blocks_when_flash_is_short(self):
        """[PYTHON BEHAVIORAL] measured free flash below even the low-flash
        sequential need stops a normal run at the preflight with
        BLOCKED_CAPACITY and exact freeing steps: no handoff, no copies,
        no writes."""
        prime_upgrade_hub(self.hub)
        self.hub.available_bytes = self.sequential_required() - 1
        code, stdout, _ = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        self.assertEqual(kv_value(stdout, "install_mode"), "sequential")
        self.assertGreaterEqual(int(kv_value(stdout, "flash_shortfall_bytes")), 1)
        self.assertIn("not enough free flash", stdout)
        self.assertIn("Free at least", stdout)
        self.assertIn("keeping the newest", stdout)
        self.assertIn("--skip-flash-check", stdout)
        self.assertEqual(self.persistent_writes(), [])
        self.assertFalse(any(e[0] in ("handoff", "new_copy", "service") for e in self.hub.events))
        self.assertEqual(self.hub.paths_under_stage(), [])

    def test_skip_flash_check_tries_anyway(self):
        """[PYTHON BEHAVIORAL] --skip-flash-check installs past a pessimistic
        estimate; here the copies themselves fit."""
        prime_upgrade_hub(self.hub)
        _code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        copies = sum(f for _d, action, f in candidate_flash(stdout) if action in ("replace", "create"))
        self.hub.available_bytes = copies + 1000
        self.hub.events.clear()
        code, stdout, _ = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--skip-flash-check"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertEqual(install_file_dests(self.hub, rollback=False)[-1], INST.WEBUI_DEST)

    def test_unmeasurable_flash_refuses_before_any_write(self):
        """[PYTHON BEHAVIORAL] rc3 virtual test, finding 4: when the probe
        can't answer the preflight refuses (BLOCKED_CAPACITY, with the reason
        and what to do) instead of guessing ALLOWED, and writes nothing.
        --skip-flash-check still installs, behind the two-phase commit."""
        prime_upgrade_hub(self.hub)
        self.hub.flash_probe = False
        code, stdout, _ = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "flash_capacity_check"), "two-phase-commit")
        self.assertIsNone(kv_value(stdout, "flash_free_bytes"))
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        self.assertIn("couldn't measure the hub's free flash", stdout)
        self.assertIn("--skip-flash-check", stdout)
        self.assertEqual(self.persistent_writes(), [])
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--preflight-only", "--skip-flash-check"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)

    def test_missing_helper_refuses(self):
        """[PYTHON BEHAVIORAL] a payload without the probe binary uploads no
        probe, so flash is unmeasured and the preflight refuses."""
        prime_upgrade_hub(self.hub)
        old = INST.FLASH_HELPER
        INST.FLASH_HELPER = INST.PAYLOAD / "helpers" / "missing-flash-probe"
        self.addCleanup(setattr, INST, "FLASH_HELPER", old)
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "flash_capacity_check"), "two-phase-commit")
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        self.assertIn("is missing", stdout)
        self.assertNotIn(("flash_probe",), self.hub.events)

    def test_root_tool_dropbear_hard_linked_on_first_install(self):
        """[PYTHON BEHAVIORAL] harmony-hub-root's byte-identical dropbearmulti
        becomes ours by hard link: no second copy, and the estimate leaves it out."""
        self.root_tool_hub()
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIs(self.hub.fs[INST.DROPBEAR_DEST], self.hub.fs[INST.ROOT_TOOL_DROPBEAR])
        self.assertIn(("link", INST.ROOT_TOOL_DROPBEAR, INST.DROPBEAR_DEST), self.hub.events)
        self.assertNotIn(("new_copy", INST.DROPBEAR_DEST), self.hub.events)
        self.assertEqual(kv_value(stdout, "flash_link dest"),
                         f"{INST.DROPBEAR_DEST} source={INST.ROOT_TOOL_DROPBEAR}")
        self.assertEqual(int(kv_value(stdout, "flash_required_bytes")),
                         self.expected_required(stdout, linked=(INST.DROPBEAR_DEST,)))
        wrapper = (INST.PAYLOAD / "scripts" / "dropbear").read_bytes()
        self.assertEqual(self.hub.fs["/usr/sbin/dropbear"]["data"], wrapper)
        self.assertEqual(self.hub.leftovers(), [])

    # A stand-in for the other build of the same Dropbear: the payload is the
    # .pdr-stripped build, and the plain-strip one is 41644 bytes larger (its
    # .pdr, which compresses well). Registered as equivalent for the test.
    OTHER_BUILD = DROPBEAR + bytes(41644)

    def other_build_known(self):
        version = INST.DROPBEAR_BUILDS[hashlib.md5(self.DROPBEAR).hexdigest()]
        other = {hashlib.md5(self.OTHER_BUILD).hexdigest(): version}
        return mock.patch.dict(INST.DROPBEAR_BUILDS, other)

    def test_payload_dropbear_is_a_known_build(self):
        """[PYTHON BEHAVIORAL] the shipped dropbearmulti is listed in
        DROPBEAR_BUILDS, or no other build would count as the same program."""
        self.assertIn(hashlib.md5(self.DROPBEAR).hexdigest(), INST.DROPBEAR_BUILDS)

    def test_both_real_builds_of_dropbear_2025_89_are_known(self):
        """[PYTHON BEHAVIORAL] the plain-strip build (what older releases and
        harmony-hub-root ship, and older hubs run) and the .pdr-stripped one
        count as the same Dropbear, so neither gets a second copy."""
        plain, stripped = "3733327fd04bca282dbf06f33da0bf6c", "ceabc15471be6f67f1e13fccd20a9508"
        self.assertEqual(hashlib.md5(self.DROPBEAR).hexdigest(), stripped)
        self.assertEqual(INST.DROPBEAR_BUILDS.get(plain), "2025.89")
        self.assertEqual(INST.DROPBEAR_BUILDS.get(stripped), "2025.89")

    def test_a_new_dropbear_version_still_replaces_the_old_one(self):
        """[PYTHON BEHAVIORAL] builds count as each other only within one
        Dropbear version: a hub with an older version's build gets ours."""
        ours = hashlib.md5(self.DROPBEAR).hexdigest()
        old = hashlib.md5(self.OTHER_BUILD).hexdigest()
        with mock.patch.dict(INST.DROPBEAR_BUILDS, {old: "2020.1"}):
            self.assertFalse(INST.hub_copy_current(INST.DROPBEAR_DEST, old, ours))
        with self.other_build_known():
            self.assertTrue(INST.hub_copy_current(INST.DROPBEAR_DEST, old, ours))
            self.assertFalse(INST.hub_copy_current(INST.WEBUI_DEST, old, ours))

    def test_root_tool_other_dropbear_build_is_linked(self):
        """[PYTHON BEHAVIORAL] a root tool that ships the other (plain-strip)
        build still gets its copy reused by hard link, and the install verifies
        the linked file against that build."""
        self.root_tool_hub()
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.OTHER_BUILD, "mode": "755"}
        with self.other_build_known():
            code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIs(self.hub.fs[INST.DROPBEAR_DEST], self.hub.fs[INST.ROOT_TOOL_DROPBEAR])
        self.assertEqual(self.hub.fs[INST.DROPBEAR_DEST]["data"], self.OTHER_BUILD)
        self.assertIn(("link", INST.ROOT_TOOL_DROPBEAR, INST.DROPBEAR_DEST), self.hub.events)
        self.assertNotIn(("new_copy", INST.DROPBEAR_DEST), self.hub.events)
        self.assertEqual(kv_value(stdout, "flash_link dest"),
                         f"{INST.DROPBEAR_DEST} source={INST.ROOT_TOOL_DROPBEAR}")
        self.assertEqual(self.hub.leftovers(), [])

    def test_installed_other_dropbear_build_is_left_alone(self):
        """[PYTHON BEHAVIORAL] once linked, the other build counts as current:
        the next run leaves it (and the link) alone instead of copying ours."""
        self.root_tool_hub()
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.OTHER_BUILD, "mode": "755"}
        with self.other_build_known():
            code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
            self.assertEqual(code, 0, stderr or stdout)
            self.hub.events.clear()
            code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        line = next(l for l in stdout.splitlines()
                    if l.startswith(f"destination dest={INST.DROPBEAR_DEST} "))
        self.assertIn("action=unchanged", line)
        self.assertNotIn(("new_copy", INST.DROPBEAR_DEST), self.hub.events)
        self.assertIs(self.hub.fs[INST.DROPBEAR_DEST], self.hub.fs[INST.ROOT_TOOL_DROPBEAR])

    def test_linked_dropbear_is_not_a_leftover_after_a_reboot(self):
        """[PYTHON BEHAVIORAL] after a reboot the hub's unionfs shows the two
        names of the linked Dropbear with different inodes; their link counts
        and MD5 still mark them as one file, so it is neither reported as a
        spare copy nor removed with --remove-root-tool-leftovers."""
        self.root_tool_hub()
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.OTHER_BUILD, "mode": "755"}
        with self.other_build_known():
            code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
            self.assertEqual(code, 0, stderr or stdout)
            self.hub.union_inodes = True
            code, stdout, stderr = self.harness.run(self.harness.base_argv("--remove-root-tool-leftovers"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn(f"path={INST.ROOT_TOOL_DROPBEAR}", stdout)
        self.assertNotIn(f"removed_leftover={INST.ROOT_TOOL_DROPBEAR}", stdout)
        self.assertIs(self.hub.fs[INST.DROPBEAR_DEST], self.hub.fs[INST.ROOT_TOOL_DROPBEAR])

    def test_separate_root_dropbear_copy_is_credited_at_its_own_size(self):
        """[PYTHON BEHAVIORAL] a separate (unlinked) root-tool copy of the
        other, larger build is reported at its own size and credited at no
        more than ours (its extra bytes are a .pdr that compresses well)."""
        self.root_tool_hub()
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.OTHER_BUILD, "mode": "755"}
        self.hub.fail_link = True  # the first install has to copy ours
        with self.other_build_known():
            code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
            self.assertEqual(code, 0, stderr or stdout)
            code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(f"removed_legacy class=root_tool_dropbear bytes={len(self.OTHER_BUILD)} files=1 path={INST.ROOT_TOOL_DROPBEAR}", stdout)
        # On a full hub, the advice names the credit: ours, not scaled up.
        ours_flash = next(int(flash) for dest, _action, flash in candidate_flash(stdout) if dest == INST.DROPBEAR_DEST)
        self.hub.fs[INST.WEBUI_DEST] = {"data": b"an older codex_webui\n", "mode": "755"}  # something to install
        self.hub.available_bytes = 1
        with self.other_build_known():
            code, stdout, _stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        # The copy was already removed automatically by the run above.
        self.assertNotIn(INST.ROOT_TOOL_DROPBEAR, self.hub.fs)

    def test_unknown_root_tool_dropbear_is_not_linked(self):
        """[PYTHON BEHAVIORAL] a root-tool Dropbear that is neither build gets
        an ordinary copy of ours, never a link."""
        self.root_tool_hub()
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.OTHER_BUILD, "mode": "755"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(("new_copy", INST.DROPBEAR_DEST), self.hub.events)
        self.assertEqual(self.hub.fs[INST.DROPBEAR_DEST]["data"], self.DROPBEAR)
        self.assertIsNone(kv_value(stdout, "flash_link dest"))

    def test_hard_link_lets_a_tight_hub_install(self):
        """[PYTHON BEHAVIORAL] flash that fits everything but a second Dropbear
        is enough once the root tool's copy is linked, and too little without it."""
        self.root_tool_hub()
        need = self.required("--hub-id", FAKE_HUB_ID)
        self.hub.available_bytes = need
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIsNotNone(kv_value(stdout, "flash_free_after_bytes"))

        hub = FakeHub(need)  # same hub without the root tool's copy
        hub.fs["/etc/tdeenable"] = {"data": b"1\n", "mode": "644"}
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        code, stdout, _ = harness.run(harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)

    def test_link_failure_copies_instead(self):
        """[PYTHON BEHAVIORAL] a filesystem that refuses the hard link gets an
        ordinary verified copy."""
        self.root_tool_hub()
        self.hub.fail_link = True
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn("copying instead", stdout)
        self.assertIn(("new_copy", INST.DROPBEAR_DEST), self.hub.events)
        self.assertIsNot(self.hub.fs[INST.DROPBEAR_DEST], self.hub.fs[INST.ROOT_TOOL_DROPBEAR])
        self.assertEqual(self.hub.fs[INST.DROPBEAR_DEST]["data"], self.DROPBEAR)
        self.assertEqual(self.hub.leftovers(), [])

    def test_rollback_after_link_keeps_root_tool_dropbear(self):
        """[PYTHON BEHAVIORAL] rolling back removes only our name for the
        linked Dropbear; the root tool's copy and wrapper keep SSH working."""
        self.root_tool_hub()
        self.hub.fail_rename_dest = INST.WEBUI_DEST
        code, _stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 1, stderr)
        self.assertIn("install failed and was rolled back", stderr)
        self.assertNotIn(INST.DROPBEAR_DEST, self.hub.fs)
        self.assertEqual(self.hub.fs[INST.ROOT_TOOL_DROPBEAR]["data"], self.DROPBEAR)
        self.assertEqual(self.hub.fs[INST.ROOT_TOOL_DROPBEAR]["mode"], "755")
        self.assertEqual(self.hub.fs["/usr/sbin/dropbear"]["data"], ROOT_TOOL_WRAPPER)
        self.assertEqual(self.hub.leftovers(), [])

    def test_leftovers_reported_and_removed_without_flag(self):
        """[PYTHON BEHAVIORAL] root-tool staging folders are listed in
        preflight, and a normal run removes them automatically: no flag."""
        stages = {"/data/codexssh_19f9ec4dbc1_094b_stage": (771_000, 556),
                  "/data/codexssh_19f9ed7731a_7bc7_stage": (771_000, 556)}
        self.root_tool_hub(stages)
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID, "--preflight-only"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_multi(stdout, "root_tool_leftover bytes"),
                         [f"771000 files=556 path={p}" for p in sorted(stages)])
        self.assertEqual(sorted(self.hub.root_stages), sorted(stages))
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_multi(stdout, "removed_leftover"), sorted(stages))
        self.assertNotIn("--remove-root-tool-leftovers", stdout)
        self.assertEqual(self.hub.root_stages, {})

    def test_leftovers_removed_before_install_with_flag(self):
        """[PYTHON BEHAVIORAL] --remove-root-tool-leftovers deletes exactly the
        staging folders before the handoff and phase 1; the root tool's
        Dropbear stays while SSH still runs it."""
        stages = {"/data/codexssh_19f9ec4dbc1_094b_stage": (771_000, 556)}
        self.root_tool_hub(stages)
        code, stdout, stderr = self.harness.run(
            self.harness.base_argv("--hub-id", FAKE_HUB_ID, "--remove-root-tool-leftovers"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_multi(stdout, "removed_leftover"), list(stages))
        removed = self.hub.first_index(lambda e: e == ("rm_rf", next(iter(stages))))
        self.assertLess(removed, self.hub.first_index(lambda e: e[0] == "handoff"))
        self.assertLess(removed, self.hub.first_index(lambda e: e[0] in ("new_copy", "link")))
        self.assertEqual(self.hub.root_stages, {})
        self.assertIn(INST.ROOT_TOOL_DROPBEAR, self.hub.fs)
        self.assertIsNotNone(kv_value(stdout, "flash_free_after_cleanup_bytes"))

    def test_leftover_removal_unblocks_a_short_hub(self):
        """[PYTHON BEHAVIORAL] a hub too full for the install fits once the
        root tool's staging folder is removed automatically, no flag."""
        stages = {"/data/codexssh_19f9ec4dbc1_094b_stage": (900_000, 640)}
        self.root_tool_hub(stages)
        self.hub.available_bytes = self.required("--hub-id", FAKE_HUB_ID) - 300_000
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertEqual(self.hub.root_stages, {})
        self.assertIsNotNone(kv_value(stdout, "flash_free_after_cleanup_bytes"))

    def test_too_little_even_after_cleanup_still_blocks(self):
        """[PYTHON BEHAVIORAL] when the freed space still isn't enough, the
        dead data is already gone but nothing is installed."""
        stages = {"/data/codexssh_19f9ec4dbc1_094b_stage": (900_000, 640)}
        self.root_tool_hub(stages)
        self.hub.available_bytes = self.short_after_cleanup(stages)
        code, stdout, _ = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        self.assertEqual(self.hub.root_stages, {})
        self.assertFalse(any(e[0] in ("handoff", "new_copy", "link") for e in self.hub.events))

    def test_preflight_only_never_removes_leftovers(self):
        """[PYTHON BEHAVIORAL] --preflight-only with the cleanup flag still
        writes and removes nothing."""
        stages = {"/data/codexssh_19f9ec4dbc1_094b_stage": (771_000, 556)}
        self.root_tool_hub(stages)
        code, stdout, _ = self.harness.run(self.harness.base_argv(
            "--hub-id", FAKE_HUB_ID, "--preflight-only", "--remove-root-tool-leftovers"))
        self.assertEqual(code, 0, stdout)
        self.assertEqual([e[1] for e in self.hub.events if e[0] == "rm_rf"], [self.hub.stage])
        self.assertEqual(self.persistent_writes(), [])
        self.assertEqual(sorted(self.hub.root_stages), sorted(stages))

    MOOSEHEAD = (5_557_453, 212)

    def assert_moosehead_untouched(self) -> None:
        """Only the read-only scan ever names /pkg/moosehead on the hub."""
        named = [e[1] for e in self.hub.events if e[0] == "cmd" and "moosehead" in e[1]]
        self.assertEqual(named, [INST.EXTENDER_SCAN])
        self.assertNotIn("rm ", INST.EXTENDER_SCAN)
        self.assertFalse([e for e in self.hub.events if e[0] in ("rm", "rm_rf") and "moosehead" in str(e[1])])
        self.assertFalse([p for p in self.persistent_writes() if p.startswith(INST.EXTENDER_PACKAGE)])
        self.assertEqual(self.hub.moosehead, self.MOOSEHEAD)

    def test_no_extender_package_reports_nothing(self):
        """[PYTHON BEHAVIORAL] a hub without /pkg/moosehead is scanned and the
        report doesn't mention the Extender."""
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID, "--preflight-only"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(("extender_scan",), self.hub.events)
        self.assertEqual(kv_multi(stdout, "extender_package bytes"), [])
        self.assertNotIn("moosehead", stdout)

    def test_extender_package_called_out_when_flash_is_short(self):
        """[PYTHON BEHAVIORAL] /pkg/moosehead on a hub too full to install: the
        block reports its size and names it as the likely cause, and nothing
        removes it, cleanup flag or not."""
        stages = {"/data/codexssh_19f9ec4dbc1_094b_stage": (900_000, 640)}
        self.root_tool_hub(stages)
        self.hub.moosehead = self.MOOSEHEAD
        self.hub.available_bytes = self.short_after_cleanup(stages)
        code, stdout, _ = self.harness.run(
            self.harness.base_argv("--hub-id", FAKE_HUB_ID, "--remove-root-tool-leftovers"))
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        size, files = self.MOOSEHEAD
        self.assertEqual(kv_multi(stdout, "extender_package bytes"),
                         [f"{size} files={files} path=/pkg/moosehead"])
        self.assertIn(f"Harmony Hub Extender package found at /pkg/moosehead ({INST.kib(size)} in {files} file(s))",
                      stdout)
        self.assertIn(f"/pkg/moosehead ({INST.kib(size)}) is a likely cause of the shortfall", stdout)
        self.assertIn("docs/INSTALL.md", stdout)
        self.assertIn("don't delete it if you still use an Extender", stdout)
        self.assert_moosehead_untouched()
        self.assertEqual(self.persistent_writes(), [])

    def test_extender_package_reported_and_kept_when_flash_fits(self):
        """[PYTHON BEHAVIORAL] /pkg/moosehead on a hub with room: the install
        warns, goes ahead, and --remove-root-tool-leftovers removes only the
        root tool's leftovers."""
        stages = {"/data/codexssh_19f9ec4dbc1_094b_stage": (771_000, 556)}
        self.root_tool_hub(stages)
        self.hub.moosehead = self.MOOSEHEAD
        code, stdout, stderr = self.harness.run(
            self.harness.base_argv("--hub-id", FAKE_HUB_ID, "--remove-root-tool-leftovers"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        size, files = self.MOOSEHEAD
        self.assertEqual(kv_multi(stdout, "extender_package bytes"),
                         [f"{size} files={files} path=/pkg/moosehead"])
        self.assertIn("only if you no longer use a Harmony Hub Extender", stdout)
        self.assertNotIn("likely cause of the shortfall", stdout)
        self.assertEqual(kv_multi(stdout, "removed_leftover"), list(stages))
        self.assert_moosehead_untouched()

    def test_extender_scan_failure_does_not_block(self):
        """[PYTHON BEHAVIORAL] the Extender scan is advisory: output that isn't
        the expected line is ignored and the preflight carries on."""
        self.hub.moosehead = self.MOOSEHEAD
        scan = INST.EXTENDER_SCAN
        real = self.hub.dispatch
        self.hub.dispatch = lambda c, i=None: (1, "extender_package bytes=x\n", "awk: not found") \
            if c.strip() == scan else real(c, i)
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID, "--preflight-only"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_multi(stdout, "extender_package bytes"), [])

    @POSIX_HUB_SHELL
    def test_extender_scan_walks_folders_without_following_links(self):
        """[PYTHON BEHAVIORAL] the scan itself, run by a local sh on a copy of
        the tree: every regular file in every folder counts, hidden ones too,
        and a symlink is neither followed nor counted."""
        root = Path(tempfile.mkdtemp(prefix="extender-scan-"))
        self.addCleanup(shutil.rmtree, root, True)
        pkg = root / "pkg" / "moosehead"
        outside = root / "outside"
        (pkg / "lib" / "sub dir" / ".hidden").mkdir(parents=True)
        outside.mkdir()
        (pkg / "a").write_bytes(b"a" * 5)
        (pkg / "lib" / "b").write_bytes(b"b" * 3)
        (pkg / "lib" / "sub dir" / "c c").write_bytes(b"c" * 2)
        (pkg / "lib" / "sub dir" / ".hidden" / ".d").write_bytes(b"d")
        (outside / "big").write_bytes(b"z" * 4096)
        os.symlink(outside, pkg / "link")
        os.symlink(pkg / "a", pkg / "alink")
        self.assertEqual(INST.EXTENDER_SCAN.count("d=/pkg/moosehead;"), 1)
        local = INST.EXTENDER_SCAN.replace("d=/pkg/moosehead;", f"d={shlex.quote(str(pkg))};")

        def scan() -> str:
            return subprocess.run(["sh", "-c", local], capture_output=True, text=True, check=True).stdout

        self.assertEqual(scan(), "extender_package bytes=11 files=4 path=/pkg/moosehead\n")
        shutil.rmtree(pkg)
        self.assertEqual(scan(), "")
        os.symlink(outside, pkg)
        self.assertEqual(scan(), "")

    def test_extender_scan_uses_only_hub_applets(self):
        """[PYTHON BEHAVIORAL] the hub's BusyBox has no du, find, stat, sort,
        df, head, tail or mktemp, and its ls has no -R."""
        words = set(re.findall(r"[A-Za-z_]+", INST.EXTENDER_SCAN))
        self.assertFalse(words & {"du", "find", "stat", "sort", "df", "head", "tail", "mktemp", "rm", "mv"})
        self.assertNotIn("-R", INST.EXTENDER_SCAN)

    def test_spare_root_tool_dropbear_removed_once_ssh_runs_ours(self):
        """[PYTHON BEHAVIORAL] on a hub already running Melodious, the root
        tool's separate Dropbear copy is a leftover; the cleanup flag removes
        it even when nothing else needs installing."""
        prime_current_hub(self.hub)
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.DROPBEAR, "mode": "755"}
        before = self.hub.available_bytes
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertIn(f"root_tool_leftover bytes={len(self.DROPBEAR)} files=1 path={INST.ROOT_TOOL_DROPBEAR}", stdout)
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--remove-root-tool-leftovers"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_multi(stdout, "removed_leftover"), [INST.ROOT_TOOL_DROPBEAR])
        for path in INST.ROOT_TOOL_FILES:
            self.assertNotIn(path, self.hub.fs)
        self.assertIn(INST.DROPBEAR_DEST, self.hub.fs)
        self.assertGreater(self.hub.available_bytes, before)
        self.assertFalse(any(e[0] in ("handoff", "service", "new_copy") for e in self.hub.events))

    def test_root_tool_dropbear_kept_while_ours_is_damaged(self):
        """[PYTHON BEHAVIORAL] while our Dropbear isn't a known build (a
        damaged copy), the root tool's working one is never offered for removal."""
        # A root copy that isn't a listed build is never a link source, so
        # only the known-build check on ours can keep it.
        argv = self.harness.base_argv("--preflight-only", "--remove-root-tool-leftovers")
        prime_current_hub(self.hub)
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.OTHER_BUILD, "mode": "755"}
        code, stdout, stderr = self.harness.run(argv)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(f"root_tool_leftover bytes={len(self.OTHER_BUILD)} files=1 path={INST.ROOT_TOOL_DROPBEAR}", stdout)

        self.hub.fs[INST.DROPBEAR_DEST] = {"data": self.DROPBEAR[:4096], "mode": "755"}
        code, stdout, stderr = self.harness.run(argv)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn(f"path={INST.ROOT_TOOL_DROPBEAR}", stdout)
        self.assertIn(INST.ROOT_TOOL_DROPBEAR, self.hub.fs)

    def test_spare_root_tool_dropbear_kept_while_ssh_uses_it(self):
        """[PYTHON BEHAVIORAL] with the root tool's wrapper still in
        /usr/sbin/dropbear its Dropbear is never offered for removal."""
        prime_current_hub(self.hub)
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.DROPBEAR, "mode": "755"}
        self.hub.fs["/usr/sbin/dropbear"] = {"data": ROOT_TOOL_WRAPPER, "mode": "755"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--remove-root-tool-leftovers"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn(f"path={INST.ROOT_TOOL_DROPBEAR}", stdout.replace("source=", ""))
        self.assertIn(INST.ROOT_TOOL_DROPBEAR, self.hub.fs)
        self.assertEqual(kv_multi(stdout, "removed_leftover"), [])

    def test_root_tool_dropbear_kept_when_it_is_the_link_source(self):
        """[PYTHON BEHAVIORAL] when our Dropbear is out of date and the root
        tool's copy matches the payload, the cleanup flag keeps that copy and
        phase 1 links it."""
        prime_current_hub(self.hub)
        self.hub.fs[INST.DROPBEAR_DEST] = {"data": b"fake-older-dropbear\n" * 64, "mode": "755"}
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": self.DROPBEAR, "mode": "755"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--remove-root-tool-leftovers"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_multi(stdout, "removed_leftover"), [])
        self.assertIn(("link", INST.ROOT_TOOL_DROPBEAR, INST.DROPBEAR_DEST), self.hub.events)
        self.assertIs(self.hub.fs[INST.DROPBEAR_DEST], self.hub.fs[INST.ROOT_TOOL_DROPBEAR])

    def test_linked_dropbear_is_not_a_leftover(self):
        """[PYTHON BEHAVIORAL] a root-tool name that is a hard link to our
        Dropbear frees nothing, so it is not reported."""
        prime_current_hub(self.hub)
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = self.hub.fs[INST.DROPBEAR_DEST]
        code, stdout, _ = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertEqual(code, 0, stdout)
        self.assertEqual(kv_multi(stdout, "root_tool_leftover bytes"), [])

    def test_free_flash_reported_after_install(self):
        """[PYTHON BEHAVIORAL] a finished install measures flash once more,
        after the originals were replaced, before removing the staging tree."""
        prime_upgrade_hub(self.hub)
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(int(kv_value(stdout, "flash_free_after_bytes")), self.hub.available_bytes)
        probes = self.hub.indices(lambda e: e == ("flash_probe",))
        self.assertEqual(len(probes), 2)
        self.assertLess(probes[-1], self.hub.first_index(lambda e: e == ("rm_rf", self.hub.stage)))


def _sized_bytes(seed: int, size: int) -> bytes:
    """Deterministic filler compressing on jffs2 like JSON text (each 4 KiB
    page is one 512-byte token repeated, so a page costs ~0.13 of raw)."""
    rng = random.Random(seed)
    out = bytearray()
    while len(out) < size:
        out += rng.randbytes(512) * 8
    return bytes(out[:size])


class PythonInstallerLowFlash(unittest.TestCase):
    """[PYTHON BEHAVIORAL] #411: rc1-sized updates on hubs with little free
    flash. Fixtures seed the 2.5.0 destination files (sizes measured from
    the 2.5.0 hub zip; contents derived from this payload truncated to
    those sizes, so jffs2 compression ratios match the real binaries) and
    backup generations sized like Hub 1's."""

    # 2.5.0 raw sizes per destination, for files rc1 changed.
    OLD_SIZES = {
        "/data/codex/bin/codex_androidtv": 233496,
        "/data/codex/bin/codex_bt_pair_agent": 83160,
        "/data/codex/bin/codex_bthid_keyboard": 89544,
        "/data/codex/bin/codex_hal_ltcp": 53848,
        "/data/codex/bin/codex_hbus": 47160,
        "/data/codex/bin/codex_webui": 1375080,
        "/usr/sbin/dropbear": 52,
        "/data/codex/init.sh": 4606,
        "/data/codex/offline_egress_guard.sh": 10859,
        "/data/codex/recovery_ap.sh": 1980,
        "/data/codex/usb_eth_service.sh": 49933,
        "/etc/init.d/rcS.local": 8379,
        "/opt/luaworks/tasks/connectserver/netservicestarter.lua": 56012,
        "/pkg/codexactivity/codexactivity.lua": 133797,
        "/pkg/codexmqtt/codexmqtt.lua": 24802,
    }
    CREATES = {"/data/codex/bin/codex_webos", "/data/codex/webos_service.sh",
               "/data/codex/codex_breadcrumb.sh"}
    HIS_AVAIL = 516096          # @jluc2808's flash_free_bytes (#411)
    HIS_RAM_FREE_KB = 21319680 // 1024
    RESOURCE_FILES = {"DeviceList.json": 170024, "MapList.json": 283820,
                      "AutomationConfig.json": 38975, "FunctionList.json": 31703,
                      "ProtocolList.json": 8777, "ActivityList.json": 5015}

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def seed_hub(self, avail: int, resource_gens: int = 3, handoff_gens: int = 3,
                 old_sizes: dict[str, int] | None = None) -> dict[str, bytes]:
        hub = self.hub
        hub.available_bytes = avail
        hub.ram_free_kb = self.HIS_RAM_FREE_KB
        hub.handoff_stamp = "20270101-000000"
        prime_upgrade_hub(hub)
        sizes = dict(self.OLD_SIZES)
        sizes.update(old_sizes or {})
        inst = INST.Installer.__new__(INST.Installer)
        inst.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST])
        inst.hub_id = FAKE_HUB_ID
        inst.build_inventory()
        originals: dict[str, bytes] = {}
        for cand in inst.candidates:
            if cand.dest in self.CREATES:
                hub.fs.pop(cand.dest, None)
                continue
            if cand.local is None:
                continue
            data = cand.data()
            size = sizes.get(cand.dest)
            if size is None:
                old = data
            else:
                old = (data * (size // max(len(data), 1) + 1))[:size] if data else _sized_bytes(7, size)
                if old == data and data:
                    old = bytes([data[0] ^ 0xFF]) + data[1:]
            hub.fs[cand.dest] = {"data": old, "mode": cand.mode}
            originals[cand.dest] = old
        listing = []
        stamps = ["20260101", "20260102", "20260103"]
        for gi in range(resource_gens):
            gen = f"{stamps[3 - resource_gens + gi]}_000000"
            listing.append(f"/data/codex/resource-backups/{gen}")
            for name, size in self.RESOURCE_FILES.items():
                hub.fs[f"/data/codex/resource-backups/{gen}/{name}"] = {
                    "data": _sized_bytes(1000 * (gi + 1) + len(name), size), "mode": "644"}
        for gi in range(handoff_gens):
            gen = f"{stamps[3 - handoff_gens + gi]}-000000"
            listing.append(f"{INST.HANDOFF_ROOT}/webui-handoff-{gen}")
            for path in INST.HANDOFF_REQUIRED_PATHS:
                entry = hub.fs.get(path)
                if entry is not None:
                    hub.fs[f"{INST.HANDOFF_ROOT}/webui-handoff-{gen}/{path.replace('/', '_')}"] = {
                        "data": entry["data"], "mode": "644"}
        hub.backup_listing = listing
        return originals

    def new_bytes(self) -> dict[str, bytes]:
        inst = INST.Installer.__new__(INST.Installer)
        inst.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST])
        inst.hub_id = FAKE_HUB_ID
        inst.build_inventory()
        return {c.dest: c.data() for c in inst.candidates if c.local is not None}

    def _low_flash_bounds(self) -> dict[str, int]:
        """Derive sequential low-flash budgets from the seeded hub and
        current payload sizes using the flash-estimate contract directly."""
        inst = INST.Installer.__new__(INST.Installer)
        inst.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST, "--hub-id", FAKE_HUB_ID])
        inst.hub_id = FAKE_HUB_ID
        inst.build_inventory()
        net_spent = 0
        tier1_peak = 0
        webui_need1 = 0
        webui_need2 = 0
        webui_old_flash = 0
        webui_net = 0
        for cand in inst.candidates:
            cand.prepare()
            old_entry = self.hub.fs.get(cand.dest)
            if cand.condition == "if-missing" and old_entry is not None:
                continue
            if old_entry is not None and md5_bytes(old_entry["data"]) == cand.md5:
                continue
            new_cost = cand.flash_bytes
            old_flash = new_cost * len(old_entry["data"]) // max(cand.bytes, 1) if old_entry is not None else 0
            margin = INST.flash_margin(new_cost)
            if cand.dest == INST.WEBUI_DEST:
                webui_old_flash = old_flash
                webui_need1 = new_cost + margin
                webui_need2 = max(0, new_cost - old_flash) + margin
                webui_net = new_cost - old_flash
                continue
            tier1_peak = max(tier1_peak, net_spent + new_cost + margin)
            net_spent += new_cost - old_flash
        seq_need = max(tier1_peak, net_spent + webui_need2)
        handoff_est = sum(
            len(self.hub.fs[p]["data"])
            for p in INST.HANDOFF_REQUIRED_PATHS
            if p in self.hub.fs
        )
        handoff_flash = handoff_est // 2 + 1024
        persist_need = handoff_flash + INST.flash_margin(handoff_flash)
        prune_freed = 0
        for root in (INST.RESOURCE_BACKUP_ROOT, INST.HANDOFF_ROOT):
            gens = sorted({
                root + "/" + p[len(root) + 1:].split("/", 1)[0]
                for p in self.hub.fs
                if p.startswith(root + "/")
            })
            for old_gen in gens[:-INST.LOW_FLASH_KEEP]:
                for p, entry in self.hub.fs.items():
                    if p.startswith(old_gen + "/"):
                        prune_freed += INST.flash_estimate(entry["data"], p.rsplit("/", 1)[-1])
        return {
            "seq_need": seq_need,
            "net_before_webui": net_spent,
            "total_net": net_spent + webui_net,
            "webui_need1": webui_need1,
            "webui_need2": webui_need2,
            "webui_old_flash": webui_old_flash,
            "handoff_flash": handoff_flash,
            "persist_need": persist_need,
            "prune_freed": prune_freed,
        }

    def _seed_for_prune(self) -> tuple[dict[str, bytes], dict[str, int]]:
        """Seed a hub whose free flash needs prune-to-one (fits after pruning,
        too short before it, and codex_webui still requires tier 2)."""
        originals = self.seed_hub(0)
        bounds = self._low_flash_bounds()
        lower = bounds["seq_need"] - bounds["prune_freed"]
        upper = bounds["seq_need"]
        self.assertLess(lower, upper)
        self.assertLess(lower + bounds["prune_freed"] - bounds["net_before_webui"], bounds["webui_need1"])
        avail = (
            self.HIS_AVAIL
            if lower + 32_768 <= self.HIS_AVAIL <= upper - 32_768
            else (lower + upper) // 2
        )
        self.hub.available_bytes = avail
        return originals, bounds

    def _ram_handoff_old_sizes(self) -> dict[str, int]:
        """Derive old hub file sizes from the current payload so the handoff
        estimate stays big and codex_webui stays a tier-2 replacement."""
        new = self.new_bytes()
        return {
            INST.WEBUI_DEST: max(1, len(new[INST.WEBUI_DEST]) * 3 // 4),
            "/pkg/codexactivity/codexactivity.lua": max(
                1, len(new["/pkg/codexactivity/codexactivity.lua"]) - 1024
            ),
            "/opt/luaworks/tasks/connectserver/netservicestarter.lua": max(
                1, len(new["/opt/luaworks/tasks/connectserver/netservicestarter.lua"]) * 7 // 10
            ),
        }

    def test_516k_installs_pruning_backups_to_newest(self):
        """[PYTHON BEHAVIORAL] the #411 fixture (516096 bytes free, three
        backup generations of each kind, 2.5.0 -> rc1): the install goes
        sequential, prunes backups to the newest generation (told and
        logged), frees codex_webui's old copy first (tier 2) because its
        new copy alone exceeds the free flash, and lands rc1 bytes."""
        originals, _bounds = self._seed_for_prune()
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "install_mode"), "sequential")
        self.assertEqual(kv_value(stdout, "low_flash_prune_to_one"), "1")
        self.assertIn(INST.WEBUI_DEST, (kv_value(stdout, "tier2_dests") or "").split(","))
        self.assertIn(("killall", "codex_webui"), self.hub.events)
        for dest, data in self.new_bytes().items():
            self.assertEqual(self.hub.fs[dest]["data"], data, dest)
        # Newest generations kept, older pruned (user told, in the log).
        self.assertIn("/data/codex/resource-backups/20260103_000000/MapList.json", self.hub.fs)
        self.assertNotIn("/data/codex/resource-backups/20260101_000000/MapList.json", self.hub.fs)
        self.assertNotIn("/data/codex/resource-backups/20260102_000000/MapList.json", self.hub.fs)
        oldest_handoff = [p for p in self.hub.fs if "webui-handoff-20260101-000000" in p]
        self.assertEqual(oldest_handoff, [])
        self.assertIn("keeping only the newest", stdout)
        self.assertGreater(self.hub.available_bytes, 0)
        self.assertEqual(self.hub.leftovers(), [])
        _ = originals

    def test_516k_ram_handoff_when_handoff_itself_is_big(self):
        """[PYTHON BEHAVIORAL] a low-flash hub whose live files already
        resemble the current payload (so the handoff estimate is big), with
        free flash derived from current payload sizes so sequential RAM
        handoff fits without pruning while flash handoff and post-install
        persistence do not: keeps the handoff in RAM, writes codex_webui
        tier-2, and discards the RAM handoff afterwards."""
        self.seed_hub(0, old_sizes=self._ram_handoff_old_sizes())
        bounds = self._low_flash_bounds()
        lower = bounds["seq_need"]
        upper = min(
            bounds["seq_need"] + bounds["handoff_flash"],
            bounds["total_net"] + bounds["persist_need"],
            bounds["net_before_webui"] + bounds["webui_need1"],
        )
        self.assertLess(lower, upper)
        self.hub.available_bytes = lower + min(32_768, (upper - lower) // 2)
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "install_mode"), "sequential")
        self.assertEqual(kv_value(stdout, "handoff_placement"), "ram")
        self.assertEqual(kv_value(stdout, "handoff_persisted"), "0")
        self.assertIn(INST.WEBUI_DEST, (kv_value(stdout, "tier2_dests") or "").split(","))
        self.assertTrue(any(e[0] == "handoff_ram" for e in self.hub.events))
        for dest, data in self.new_bytes().items():
            self.assertEqual(self.hub.fs[dest]["data"], data, dest)
        # Nothing was pruned: the RAM handoff made pruning unnecessary.
        self.assertIn("/data/codex/resource-backups/20260101_000000/MapList.json", self.hub.fs)
        self.assertGreater(self.hub.available_bytes, 0)

    def test_300k_blocked_with_exact_steps(self):
        """[PYTHON BEHAVIORAL] 307200 bytes free and nothing to prune (one
        backup generation each kind): rc1's net flash growth alone exceeds
        the free space, so the run blocks with the exact shortfall and
        steps, leaving backups and live files untouched."""
        originals = self.seed_hub(0, resource_gens=1, handoff_gens=1)
        bounds = self._low_flash_bounds()
        self.hub.available_bytes = min(307200, max(0, bounds["seq_need"] - 250_000))
        code, stdout, _ = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        self.assertGreater(int(kv_value(stdout, "flash_shortfall_bytes")), 200000)
        self.assertIn("Free at least", stdout)
        self.assertIn("short by", stdout)
        self.assertFalse(any(e[0] == "install_file" for e in self.hub.events))
        for dest, data in originals.items():
            if dest in self.hub.fs:
                self.assertEqual(self.hub.fs[dest]["data"], data, dest)
        self.assertIn("/data/codex/resource-backups/20260103_000000/MapList.json", self.hub.fs)

    def test_preflight_516k_plans_prune_without_writing(self):
        """[PYTHON BEHAVIORAL] --preflight-only at 516096 free: ALLOWED with
        the prune-to-one plan reported as planned, zero persistent writes,
        backup generations intact."""
        self._seed_for_prune()
        code, stdout, _ = self.harness.run(
            self.harness.base_argv("--preflight-only", "--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertEqual(kv_value(stdout, "install_mode"), "sequential")
        self.assertEqual(kv_value(stdout, "low_flash_prune_to_one"), "planned")
        self.assertFalse(any(e[0] == "install_file" for e in self.hub.events))
        self.assertIn("/data/codex/resource-backups/20260101_000000/MapList.json", self.hub.fs)
        self.assertIn("/data/codex/resource-backups/20260103_000000/MapList.json", self.hub.fs)

    def test_tier2_copy_failure_rolls_back_everything(self):
        """[PYTHON BEHAVIORAL] flash fills during the tier-2 codex_webui
        write (its old copy already freed): every touched file is restored
        from the RAM rollback copies, codex_webui included."""
        originals, _bounds = self._seed_for_prune()
        self.hub.fail_new_copy_dest = INST.WEBUI_DEST
        code, stdout, _ = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertNotEqual(code, 0, stdout)
        self.assertIn(("killall", "codex_webui"), self.hub.events)
        for dest, data in originals.items():
            self.assertEqual(self.hub.fs[dest]["data"], data, dest)
        self.assertEqual(self.hub.leftovers(), [])

    def test_power_loss_mid_tier2_then_rerun_recovers(self):
        """[PYTHON BEHAVIORAL] power loss while the tier-2 codex_webui copy
        is written (RAM staging gone): codex_webui is absent (never
        partial), every other file is complete-old or complete-new, the
        hub files are otherwise intact, and re-running the installer
        finishes the install."""
        originals, bounds = self._seed_for_prune()
        self.hub.crash_copy_dest = INST.WEBUI_DEST
        # The fake hub raises KeyboardInterrupt mid-copy; main() turns it
        # into a cancellation and drops the staging tree — the same end
        # state as a real power loss (volatile staging gone, no rollback).
        code, _stdout, _stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertNotEqual(code, 0)
        # Volatile staging is gone with the power.
        for path in self.hub.paths_under_stage():
            self.hub.fs.pop(path, None)
        self.assertNotIn(INST.WEBUI_DEST, self.hub.fs)
        new = self.new_bytes()
        for dest, data in originals.items():
            if dest == INST.WEBUI_DEST:
                continue  # asserted absent above: never partial
            have = self.hub.fs[dest]["data"]
            self.assertIn(have, (data, new.get(dest, data)), dest)
        # Re-running the installer (fresh staging) completes the update.
        self.hub.crash_copy_dest = None
        self.hub.available_bytes = max(1_500_000, bounds["webui_need1"] + 250_000)
        self.hub.events.clear()
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        for dest, data in new.items():
            self.assertEqual(self.hub.fs[dest]["data"], data, dest)


class PythonInstallerLowFlash452(unittest.TestCase):
    """[PYTHON BEHAVIORAL] #452: 2.6.0-rc2 ran out of flash writing
    codexactivity.lua on a full hub, after replacing eight files, and
    rolled everything back. The fake hub here behaves as Hub 1's real jffs2
    was measured to (2026-12-11): with 106,496 bytes still reported free no
    write succeeds, and the old copy of a file a running process has open
    keeps its flash until that process stops."""

    # The files @jluc2808's rc2 install replaced, in his order, then the one
    # it failed on; codex_webui (always last) had not been reached.
    HIS_FILES = [
        "/data/codex/bin/codex_hal_ltcp",
        "/data/codex/bin/codex_hbus",
        "/data/codex/init.sh",
        "/data/codex/offline_egress_guard.sh",
        "/data/codex/recovery_ap.sh",
        "/data/codex/codex_breadcrumb.sh",
        "/data/codex/usb_eth_service.sh",
        "/opt/luaworks/tasks/connectserver/netservicestarter.lua",
    ]
    FAILED_ON = "/pkg/codexactivity/codexactivity.lua"
    # Long-running on a hub (ps on Hub 1): replaced while still open.
    RUNNING = {
        "/data/codex/init.sh",
        "/data/codex/offline_egress_guard.sh",
        "/data/codex/recovery_ap.sh",
        "/data/codex/codex_breadcrumb.sh",
        INST.WEBUI_DEST,
    }
    HUB1_WRITE_FLOOR = 106496
    HIS_AVAIL = 516096          # "about 504 KB free" (#452, #411)
    # Hub 1, 2026-12-11: cp of codexactivity.lua beside itself failed with
    # "cp: write error: No space left on device" at this reported free
    # flash (and worked at 262,144). rc2 planned that write from 212,082.
    HUB1_FAILED_AT = 245760

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def new_bytes(self) -> dict[str, bytes]:
        inst = INST.Installer.__new__(INST.Installer)
        inst.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST])
        inst.hub_id = FAKE_HUB_ID
        inst.build_inventory()
        return {c.dest: c.data() for c in inst.candidates if c.local is not None}

    def _rc1_costs(self, changed: list[str] | None = None) -> dict[str, dict[str, int]]:
        """Per-file flash estimates and tier-1/tier-2 needs for same-sized
        replacements derived from the current payload."""
        new = self.new_bytes()
        targets = changed if changed is not None else self.HIS_FILES + [self.FAILED_ON, INST.WEBUI_DEST]
        costs: dict[str, dict[str, int]] = {}
        for dest in targets:
            nc = INST.flash_estimate(new[dest], dest.rsplit("/", 1)[-1] + INST.NEW_SUFFIX)
            margin = INST.flash_margin(nc)
            costs[dest] = {"nc": nc, "need1": nc + margin, "need2": margin}
        return costs

    def _held_before(self, costs: dict[str, dict[str, int]], held: set[str] | None = None) -> int:
        """Flash held by running HIS_FILES replaced at tier 1 before codexactivity.lua."""
        active = self.RUNNING if held is None else held
        return sum(costs[p]["nc"] for p in self.HIS_FILES if p in active)

    def _failed_at_avail(self) -> int:
        """Free flash where the eight prior files fit, codexactivity.lua
        must take tier 2 (below its need1), and codex_webui still fits at
        tier 2 even with the open HIS_FILES holding their flash."""
        costs = self._rc1_costs()
        held_before = self._held_before(costs)
        lower = held_before + costs[INST.WEBUI_DEST]["need2"]
        upper = held_before + costs[self.FAILED_ON]["need1"]
        self.assertLess(lower, upper)
        return (lower + upper) // 2

    def seed_rc1_hub(self, avail: int, changed: list[str] | None = None) -> dict[str, bytes]:
        """A hub on the previous build: every file current except `changed`
        (his nine and codex_webui by default), which hold same-sized older
        bytes. One backup generation of each kind, so nothing to prune."""
        hub = self.hub
        prime_current_hub(hub)
        if changed is None:
            changed = self.HIS_FILES + [self.FAILED_ON, INST.WEBUI_DEST]
        originals: dict[str, bytes] = {}
        for dest in changed:
            data = hub.fs[dest]["data"]
            hub.fs[dest] = {"data": bytes([data[0] ^ 0xFF]) + data[1:], "mode": hub.fs[dest]["mode"]}
        for dest, entry in hub.fs.items():
            originals[dest] = entry["data"]
        for path in ("/pkg/codexactivity/manifest.json", "/pkg/codexmqtt/manifest.json"):
            hub.fs.setdefault(path, {"data": b'{"fake":"manifest"}\n', "mode": "644"})
        hub.available_bytes = avail
        hub.ram_free_kb = 24_000
        hub.handoff_stamp = "20270101-000000"
        hub.write_floor = self.HUB1_WRITE_FLOOR
        hub.held_open = set(self.RUNNING)
        hub.charge_handoff = True
        return originals

    def assert_installed(self, stdout: str) -> None:
        for dest, data in self.new_bytes().items():
            self.assertEqual(self.hub.fs[dest]["data"], data, dest)
        self.assertNotIn("Rolling back", stdout)
        self.assertEqual(self.hub.leftovers(), [])

    def test_his_nine_files_install_where_rc2_ran_out_of_flash(self):
        """[PYTHON BEHAVIORAL] his eight files, then codexactivity.lua, with
        the free flash Hub 1 reported when copying that file failed with his
        exact error (his own figure is not in the screenshot): every file
        lands. The step that failed for him measures the flash really free,
        sees the new copy will not fit beside the old one, and frees the old
        copy first (its rollback copy is in RAM) instead of running out of
        flash and rolling everything back."""
        self.seed_rc1_hub(self._failed_at_avail())
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "install_mode"), "sequential")
        installed = [e[1] for e in self.hub.events if e[0] == "install_file" and not e[2]]
        self.assertEqual(sorted(installed[:8]), sorted(self.HIS_FILES))
        self.assertEqual(installed[8], self.FAILED_ON)
        self.assertEqual(installed[-1], INST.WEBUI_DEST)
        self.assertEqual(len(kv_multi(stdout, "step_flash dest")), len(installed))
        self.assertIn(self.FAILED_ON, kv_values(stdout, "tier2_freed"))
        self.assertFalse(any(e[0] == "no_space" for e in self.hub.events))
        self.assert_installed(stdout)

    def test_his_nine_files_install_at_the_free_flash_he_reported(self):
        """[PYTHON BEHAVIORAL] the same update at the 504 KB he reported
        free: it installs, each step choosing from the flash measured
        there and then."""
        costs = self._rc1_costs()
        self.seed_rc1_hub(max(self.HIS_AVAIL, self._held_before(costs) + costs[INST.WEBUI_DEST]["need2"] + 50_000))
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        steps = kv_multi(stdout, "step_flash dest")
        self.assertEqual(len(steps), 10)
        for line in steps:
            fields = dict(part.split("=", 1) for part in ("dest=" + line).split(" "))
            want = "2" if int(fields["free"]) < int(fields["need"]) else "1"
            self.assertEqual(fields["tier"], want, line)
        self.assert_installed(stdout)

    def test_out_of_flash_beside_the_old_copy_finishes_by_freeing_it(self):
        """[PYTHON BEHAVIORAL] the hub reports room for codexactivity.lua's
        new copy beside the old one, and the write still fails with "No
        space left on device" (his exact error). That file alone goes to
        tier 2: the partial copy is removed, the old copy freed, the new
        one written and renamed in. No rollback, and the files already
        replaced are not touched again."""
        costs = self._rc1_costs()
        self.seed_rc1_hub(max(900_000, self._held_before(costs) + costs[self.FAILED_ON]["need1"] + 100_000))
        self.hub.no_space_beside = {self.FAILED_ON: 1}
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "install_mode"), "sequential")
        self.assertNotIn(self.FAILED_ON, (kv_value(stdout, "tier2_dests") or "").split(","))
        self.assertIn(f"{self.FAILED_ON} tier=1", kv_multi(stdout, "step_no_space dest"))
        self.assertIn(self.FAILED_ON, kv_values(stdout, "tier2_freed"))
        order = [e for e in self.hub.events if e[0] in ("no_space", "rm", "new_copy", "install_file")
                 and self.FAILED_ON in str(e[1])]
        self.assertEqual(order, [
            ("no_space", self.FAILED_ON),
            ("rm", self.FAILED_ON + INST.NEW_SUFFIX),
            ("rm", self.FAILED_ON),
            ("new_copy", self.FAILED_ON),
            ("install_file", self.FAILED_ON, False),
        ])
        for dest in self.HIS_FILES:
            writes = [e for e in self.hub.events if e[0] == "install_file" and e[1] == dest]
            self.assertEqual(writes, [("install_file", dest, False)], dest)
        self.assert_installed(stdout)

    def test_no_room_even_with_the_old_copy_freed_is_refused_before_any_write(self):
        """[PYTHON BEHAVIORAL] too full even to replace codex_webui with its
        old copy freed first, and nothing to prune: the preflight says so,
        with the shortfall, before anything is written."""
        costs = self._rc1_costs()
        need = costs[INST.WEBUI_DEST]["need2"]   # same size as the old copy: no growth
        avail = min(180_000, max(1, need - 40_000))
        originals = self.seed_rc1_hub(avail)
        code, stdout, _ = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        required = int(kv_value(stdout, "flash_required_bytes"))
        self.assertGreaterEqual(required, need)
        self.assertEqual(int(kv_value(stdout, "flash_shortfall_bytes")), required - avail)
        self.assertIn("short by", stdout)
        self.assertIn("Nothing was installed", stdout)
        self.assertFalse(any(e[0] in ("install_file", "new_copy", "handoff", "killall") for e in self.hub.events))
        self.assertEqual([e[1] for e in self.hub.events if e[0] == "persistent_write"], [])
        for dest, data in originals.items():
            self.assertEqual(self.hub.fs[dest]["data"], data, dest)

    def test_old_copy_that_keeps_running_is_left_untouched(self):
        """[PYTHON BEHAVIORAL] the old codex_webui is emptied before it is
        removed, so its flash comes back even if something still has it
        open. If it is still executing after the wait, the hub refuses to
        empty it: the file is left exactly as it was, the files already
        replaced are rolled back, and the services are started again."""
        originals = self.seed_rc1_hub(self._failed_at_avail())
        self.hub.busy_text = {INST.WEBUI_DEST}
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertNotEqual(code, 0, stdout)
        self.assertIn("codex_webui is still running", stderr + stdout)
        self.assertFalse([e for e in self.hub.events if e[0] in ("rm", "emptied") and e[1] == INST.WEBUI_DEST])
        for dest, data in originals.items():
            self.assertEqual(self.hub.fs[dest]["data"], data, dest)
        self.assertEqual(self.hub.leftovers(), [])
        self.assertIn(("service", "start"), self.hub.events)

    def test_freed_old_copy_is_emptied_before_it_is_removed(self):
        """[PYTHON BEHAVIORAL] tier 2 empties the old file, then removes it,
        then writes the new copy, in that order."""
        self.seed_rc1_hub(self._failed_at_avail())
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        order = [e[0] for e in self.hub.events
                 if e[0] in ("killall", "emptied", "rm", "new_copy") and "codex_webui" in str(e[1])
                 and not str(e[1]).endswith(INST.NEW_SUFFIX)]
        self.assertEqual(order, ["killall", "emptied", "rm", "new_copy"])

    def test_new_file_out_of_flash_prunes_backups_and_tries_again(self):
        """[PYTHON BEHAVIORAL] a file that is new on the hub has no old copy
        to free. When its write runs out of flash, older backup generations
        are pruned to the newest of each kind and the write tried once
        more, before any rollback."""
        costs = self._rc1_costs(self.HIS_FILES)
        avail = max(400_000, self._held_before(costs) + max(c["need1"] for c in costs.values()) + 50_000)
        self.seed_rc1_hub(avail, changed=self.HIS_FILES)
        new_file = "/data/codex/usb_port_service.sh"
        del self.hub.fs[new_file]
        listing = []
        for gen in ("20260101_000000", "20260102_000000"):
            listing.append(f"/data/codex/resource-backups/{gen}")
            self.hub.fs[f"/data/codex/resource-backups/{gen}/MapList.json"] = {
                "data": _sized_bytes(11, 283820), "mode": "644"}
        self.hub.backup_listing = listing
        self.hub.fail_new_copy_once = new_file
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_values(stdout, "low_flash_prune_for"), [new_file])
        self.assertNotIn("/data/codex/resource-backups/20260101_000000/MapList.json", self.hub.fs)
        self.assertIn("/data/codex/resource-backups/20260102_000000/MapList.json", self.hub.fs)
        self.assertEqual(self.hub.fs[new_file]["data"], self.new_bytes()[new_file])
        self.assertNotIn("Rolling back", stdout)
        self.assertEqual(self.hub.leftovers(), [])


class PythonInstallerLowFlashRollbackRc4(unittest.TestCase):
    """[PYTHON BEHAVIORAL] rc4 hub-VM gate, 184 KB /data free: the preflight
    credited the flash of replaced files a running process still has open
    (jffs2 keeps that copy until the process stops), let the install start,
    and the rollback then ran out of flash beside the new copies, leaving
    a mixed-version hub with the web UI gone. Two fixes: the planner gives
    a tier-1 replace of a held-open file no credit, and a rollback restore
    that has no room beside the new copy removes the new copy first (its
    flash pays for the original), restoring biggest flash gain first."""

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)
        self.lowflash = PythonInstallerLowFlash452("test_his_nine_files_install_where_rc2_ran_out_of_flash")
        self.lowflash.hub = self.hub

    def _held_open_bounds(self) -> tuple[set[str], int, int]:
        """(held_open_scan, lower, upper): the free-flash window where
        codexactivity.lua takes tier 1 (so held-open accounting withholds
        its flash) and the install fits only if that held flash is present."""
        costs = self.lowflash._rc1_costs()
        held_scan = {self.lowflash.FAILED_ON} | self.lowflash.RUNNING
        held_before = self.lowflash._held_before(costs, held_scan)
        lower = held_before + costs[self.lowflash.FAILED_ON]["need1"]
        upper = held_before + costs[self.lowflash.FAILED_ON]["nc"] + costs[INST.WEBUI_DEST]["need2"]
        self.assertLess(lower, upper)
        return held_scan, lower, upper

    def test_preflight_refuses_when_held_open_files_hold_the_flash(self):
        """[PYTHON BEHAVIORAL] between the unheld requirement and the
        held-open requirement the old planner (which credited every replaced
        file's flash at tier 1) allowed the install; with the held-open
        files' flash not credited it refuses before any write, every file
        still at its old bytes, web UI untouched."""
        held_scan, lower, upper = self._held_open_bounds()
        avail = (lower + upper) // 2
        originals = self.lowflash.seed_rc1_hub(avail)
        self.hub.held_open_scan = held_scan
        code, stdout, _ = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        self.assertIn(f"held_open dest={self.lowflash.FAILED_ON}", stdout)
        self.assertIn(f"held_open dest={INST.WEBUI_DEST}", stdout)
        required = int(kv_value(stdout, "flash_required_bytes"))
        self.assertGreater(required, avail)
        self.assertEqual(int(kv_value(stdout, "flash_shortfall_bytes")), required - avail)
        self.assertFalse(any(e[0] in ("install_file", "new_copy", "handoff", "killall") for e in self.hub.events))
        for dest, data in originals.items():
            self.assertEqual(self.hub.fs[dest]["data"], data, dest)

    def test_same_hub_installs_when_the_held_open_flash_is_counted_and_present(self):
        """[PYTHON BEHAVIORAL] the same hub with enough flash above the
        held-open requirement installs: the planner's held-open accounting
        is not a blanket refusal."""
        held_scan, _lower, upper = self._held_open_bounds()
        self.lowflash.seed_rc1_hub(upper + 100_000)
        self.hub.held_open_scan = held_scan
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn(self.lowflash.FAILED_ON, kv_values(stdout, "held_open dest"))
        self.lowflash.assert_installed(stdout)

    def test_rollback_restores_beside_a_new_copy_it_has_no_room_for(self):
        """[PYTHON BEHAVIORAL] the install runs out of flash mid-write; the
        rollback's first restore of codexactivity.lua beside its new copy
        has no room, so the new copy is removed first (after the rollback
        copy's MD5 check) and the original goes back byte-exact. Every file
        ends at its old bytes and the services start again."""
        changed = self.lowflash.HIS_FILES + [self.lowflash.FAILED_ON, "/pkg/codexmqtt/codexmqtt.lua"]
        costs = self.lowflash._rc1_costs(changed)
        avail = self.lowflash._held_before(costs) + self.lowflash.HUB1_WRITE_FLOOR + costs[self.lowflash.FAILED_ON]["nc"] - 20_000
        originals = self.lowflash.seed_rc1_hub(avail, changed=changed)
        self.hub.fail_new_copy_dest = "/pkg/codexmqtt/codexmqtt.lua"
        code, stdout, stderr = self.harness.run(
            self.harness.base_argv("--hub-id", FAKE_HUB_ID, "--skip-flash-check"))
        self.assertNotEqual(code, 0, stdout)
        self.assertIn("install failed and was rolled back", stderr)
        self.assertIn(f"{self.lowflash.FAILED_ON}: no room to write the original beside the new copy", stdout)
        self.assertIn(("rollback_restore", self.lowflash.FAILED_ON, True), self.hub.events)
        for dest, data in originals.items():
            self.assertEqual(self.hub.fs[dest]["data"], data, dest)
        self.assertEqual(self.hub.leftovers(), [])
        self.assertIn(("service", "start"), self.hub.events)

    def test_restore_order_is_biggest_flash_gain_first(self):
        """[UNIT] restore_order: reverse install order, then descending
        flash_delta (stable for equals)."""
        items = [{"dest": d, "flash_delta": delta} for d, delta in
                 [("a", 0), ("b", 100), ("c", 100), ("d", -50), ("e", 0)]]
        self.assertEqual([i["dest"] for i in INST.restore_order(items)],
                         ["c", "b", "e", "a", "d"])


class PythonInstallerLegacyCleanup(unittest.TestCase):
    """Automatic dead-legacy cleanup: every class, and the never-remove list."""

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)
        prime_upgrade_hub(self.hub)

    def run_install(self, *extra: str):
        return self.harness.run(self.harness.base_argv(*extra))

    def test_stale_binary_removed_only_with_manifest_match(self):
        """[PYTHON BEHAVIORAL] a binary the hub's MANIFEST.txt records, that
        this payload no longer ships and whose MD5 still matches, is removed;
        an unrecorded file and a recorded-but-changed file are kept."""
        stale = b"fake stale binary from an old release\n" * 8
        changed = b"recorded but modified locally\n" * 8
        unknown = b"never shipped by melodious\n" * 8
        manifest = (
            f"{md5_bytes(stale)}  codex_oldthing\n"
            f"{md5_bytes(b'original recorded bytes')}  codex_changed\n"
            f"{md5_bytes(b'x')}  codex_webui\n"
        ).encode()
        self.hub.fs["/data/codex/bin/MANIFEST.txt"] = {"data": manifest, "mode": "644"}
        self.hub.fs["/data/codex/bin/codex_oldthing"] = {"data": stale, "mode": "755"}
        self.hub.fs["/data/codex/bin/codex_changed"] = {"data": changed, "mode": "755"}
        self.hub.fs["/data/codex/bin/codex_unknown"] = {"data": unknown, "mode": "755"}
        code, stdout, stderr = self.run_install()
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn("removed_legacy class=stale_binary", stdout)
        self.assertNotIn("/data/codex/bin/codex_oldthing", self.hub.fs)
        self.assertIn("/data/codex/bin/codex_changed", self.hub.fs)
        self.assertIn("/data/codex/bin/codex_unknown", self.hub.fs)
        self.assertIn("/data/codex/bin/MANIFEST.txt", self.hub.fs)

    def test_old_backups_pruned_to_newest_three_per_kind(self):
        """[PYTHON BEHAVIORAL] resource and settings generations past the
        newest three go; the newest three of each kind stay; an incomplete
        handoff goes; update generations are never removed."""
        for i in range(5):
            gen = f"/data/codex/resource-backups/2026010{i + 1}_000000"
            self.hub.fs[f"{gen}/DeviceList.json"] = {"data": b"{}" * 100, "mode": "644"}
            self.hub.backup_listing.append(gen)
        for i in range(4):
            gen = f"/data/codex/resource-backups/settings_2026010{i + 1}_000000"
            self.hub.fs[f"{gen}/config.json"] = {"data": b"{}" * 10, "mode": "644"}
        self.hub.fs["/data/codex-backups/.incomplete-webui-handoff-20260101-000000/x"] = {"data": b"z" * 50, "mode": "644"}
        self.hub.fs["/data/codex/update-backups/12345/file"] = {"data": b"u" * 50, "mode": "644"}
        code, stdout, stderr = self.run_install()
        self.assertEqual(code, 0, stderr or stdout)
        removed = kv_multi(stdout, "removed_legacy class")
        self.assertTrue(any(r.startswith("old_backup") and "20260101_000000" in r for r in removed), removed)
        self.assertTrue(any("install_temp" in r and ".incomplete" in r for r in removed), removed)
        for kept in ("20260103_000000", "20260104_000000", "20260105_000000"):
            self.assertIn(f"/data/codex/resource-backups/{kept}/DeviceList.json", self.hub.fs)
        self.assertNotIn("/data/codex/resource-backups/20260101_000000/DeviceList.json", self.hub.fs)
        self.assertIn("/data/codex/update-backups/12345/file", self.hub.fs)
        self.assertNotIn("/data/codex-backups/.incomplete-webui-handoff-20260101-000000/x", self.hub.fs)

    def test_interrupted_install_temp_files_removed(self):
        """[PYTHON BEHAVIORAL] .codex-new/.codex-rb next to installer
        destinations are removed; the live destinations are untouched."""
        self.hub.fs[INST.WEBUI_DEST + INST.NEW_SUFFIX] = {"data": b"partial new copy", "mode": "644"}
        self.hub.fs["/data/codex/init.sh" + INST.RESTORE_SUFFIX] = {"data": b"partial restore", "mode": "644"}
        self.hub.fs["/data/codex/init.sh.codex-old"] = {"data": b"not an installer suffix", "mode": "644"}
        code, stdout, stderr = self.run_install()
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn(INST.WEBUI_DEST + INST.NEW_SUFFIX, self.hub.fs)
        self.assertNotIn("/data/codex/init.sh" + INST.RESTORE_SUFFIX, self.hub.fs)
        self.assertIn("/data/codex/init.sh.codex-old", self.hub.fs)
        self.assertIn("/data/codex/init.sh", self.hub.fs)

    def test_never_remove_list_survives(self):
        """[PYTHON BEHAVIORAL] user resources, stock firmware, the running
        SSH server, and anything unclassified survive a full cleanup run."""
        self.hub.fs["/data/resources/DeviceList.json"] = {"data": b"{\"devices\":[]}", "mode": "644"}
        self.hub.fs["/usr/bin/hal"] = {"data": b"stock hal bytes", "mode": "755"}
        self.hub.moosehead = (5_557_453, 212)
        self.hub.root_stages["/data/codexssh_19f9ec4dbc1_094b_stage"] = (771_000, 556)
        code, stdout, stderr = self.run_install()
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn("removed_legacy class=root_tool_stage", stdout)  # the cleanup did run
        removed = [e[1] for e in self.hub.events if e[0] in ("rm", "rm_rf")]
        self.assertFalse([p for p in removed if p.startswith(INST.NEVER_REMOVE_PREFIXES)], removed)
        self.assertEqual(self.hub.fs["/data/resources/DeviceList.json"]["data"], b"{\"devices\":[]}")
        self.assertEqual(self.hub.fs["/usr/bin/hal"]["data"], b"stock hal bytes")
        for path in ("/data/resources/DeviceList.json", "/usr/bin/hal", INST.DROPBEAR_DEST, "/usr/sbin/dropbear"):
            self.assertIn(path, self.hub.fs)
        with self.assertRaises(RuntimeError):
            INST.assert_removable("/data/resources/DeviceList.json", "old_backup")
        with self.assertRaises(RuntimeError):
            INST.assert_removable("/pkg/moosehead", "old_backup")
        with self.assertRaises(RuntimeError):
            INST.assert_removable("/usr/bin/hal", "stale_binary")

    def test_flag_is_a_noop_alias(self):
        """[PYTHON BEHAVIORAL] --remove-root-tool-leftovers is still accepted
        and changes nothing about the automatic cleanup."""
        self.hub.root_stages["/data/codexssh_19f9ec4dbc1_094b_stage"] = (771_000, 556)
        code, stdout, stderr = self.run_install("--remove-root-tool-leftovers")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.hub.root_stages, {})

    # Sizes/names measured from Hub 1's backup
    # (~/Repos/harmony/hub1-backup-pre-2.5-smoke/, tar SHA256 in its
    # SHA256.txt): five resource generations of 492080, 492238, 538314,
    # 562015 and 538314 bytes, plus the root tool's 577296-byte Dropbear.
    HUB1_RESOURCE_GENS = [
        ("20261119_041535", 492080), ("20261119_142004", 492238),
        ("20261119_172510", 538314), ("20261119_174014", 562015),
        ("20261121_124211", 538314),
    ]

    def test_hub1_backup_fixture_unblocks(self):
        """[PYTHON BEHAVIORAL] a fixture built from Hub 1's backup: flash
        300 KB short of the need, dead data from every Hub 1 class present.
        On main this run is BLOCKED_CAPACITY without the flag; automatic
        cleanup frees the room and the install succeeds."""
        import random
        rng = random.Random(15390924)
        prime_current_hub(self.hub)
        # Hub 1 runs an older webui, so there is something to install.
        self.hub.fs[INST.WEBUI_DEST] = {"data": b"hub1 older codex_webui\n", "mode": "755"}
        for name, size in self.HUB1_RESOURCE_GENS:
            self.hub.fs[f"/data/codex/resource-backups/{name}/DeviceList.json"] = {
                "data": rng.randbytes(size), "mode": "644"}
        self.hub.fs[INST.ROOT_TOOL_DROPBEAR] = {"data": (INST.PAYLOAD / "bin" / "dropbearmulti").read_bytes(), "mode": "755"}
        # Measure the need from a preflight, then set flash 300 KB short.
        code, stdout, _ = self.run_install("--preflight-only")
        self.assertEqual(code, 0, stdout)
        need = int(kv_value(stdout, "flash_required_bytes"))
        self.hub.available_bytes = need - 300_000
        code, stdout, stderr = self.run_install()
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        removed = kv_multi(stdout, "removed_legacy class")
        self.assertTrue(any(r.startswith("old_backup") for r in removed), removed)
        self.assertTrue(any(r.startswith("root_tool_dropbear") for r in removed), removed)
        # Newest three Hub 1 generations kept, oldest two gone.
        for name, _size in self.HUB1_RESOURCE_GENS[:2]:
            self.assertNotIn(f"/data/codex/resource-backups/{name}/DeviceList.json", self.hub.fs)
        for name, _size in self.HUB1_RESOURCE_GENS[2:]:
            self.assertIn(f"/data/codex/resource-backups/{name}/DeviceList.json", self.hub.fs)
        self.assertNotIn(INST.ROOT_TOOL_DROPBEAR, self.hub.fs)
        self.assertIn(INST.DROPBEAR_DEST, self.hub.fs)

    def _seed_five_compressible_resource_gens(self) -> tuple[int, int]:
        """Seed 5 compressible JSON-like resource backups (~15% jffs2 size)
        matching Hub 1's 2.6.0 gate sizes. Returns (oldest_two_raw, all_four_old_jffs)."""
        sizes = [554323, 544876, 544876, 544876, 544876]
        names = [
            "20261217_205727", "20261218_093305", "20261218_120000",
            "20261219_090000", "20261219_093000",
        ]
        oldest_two_raw = 0
        all_four_jffs = 0
        for idx, (name, size) in enumerate(zip(names, sizes)):
            data = _sized_bytes(2000 + idx, size)
            self.hub.fs[f"/data/codex/resource-backups/{name}/DeviceList.json"] = {
                "data": data, "mode": "644"}
            if idx < 2:
                oldest_two_raw += size
            if idx < 4:
                all_four_jffs += INST.flash_estimate(data, "DeviceList.json")
        return oldest_two_raw, all_four_jffs

    def test_preflight_blocks_when_real_backup_recovery_is_short(self):
        """[PYTHON BEHAVIORAL] a low-flash hub with 5 compressible JSON
        resource backups whose real recovery falls short must be refused at
        --preflight-only (60% credit and double-counting used to allow it)."""
        prime_current_hub(self.hub)
        self.hub.fs[INST.WEBUI_DEST] = {"data": b"hub1 older codex_webui\n", "mode": "755"}
        oldest_two_raw, all_four_jffs = self._seed_five_compressible_resource_gens()
        self.hub.available_bytes = 253952
        code, stdout, _ = self.run_install("--preflight-only")
        real_required = int(kv_value(stdout, "flash_required_bytes"))
        # Place free flash so real recovery of all 4 prunable gens is still short.
        self.hub.available_bytes = max(0, real_required - all_four_jffs - 10_000)
        code, stdout, _ = self.run_install("--preflight-only")
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)
        credit = int(kv_value(stdout, "legacy_credit_bytes"))
        self.assertLessEqual(credit, oldest_two_raw // 8)
        # Double-counting the oldest 2 gens would exceed 1/8 of all 4 prunable gens.
        prune_credit = int(kv_value(stdout, "low_flash_prune_credit_bytes") or 0)
        self.assertLessEqual(credit + prune_credit, all_four_jffs)

    def test_preflight_hub1_gate_shape_avoids_false_two_phase(self):
        """[PYTHON BEHAVIORAL] Hub 1's 2.6.0 gate shape (5 compressible JSON
        backups, 253952 free, --clean-install --preflight-only): corrected
        1/8 credit (137399) does not cover two-phase (446741), so preflight
        selects sequential/ram (131419) and ALLOWs with real recovery room."""
        prime_current_hub(self.hub)
        inst = INST.Installer.__new__(INST.Installer)
        inst.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST, "--hub-id", FAKE_HUB_ID])
        inst.hub_id = FAKE_HUB_ID
        inst.build_inventory()
        for cand in inst.candidates:
            if cand.local is None and cand.dest != INST.DROPBEAR_DEST:
                self.hub.fs[cand.dest] = {"data": cand.data(), "mode": cand.mode}
        self.hub.fs["/data/codexmqtt/config.json"] = {"data": b"x" * 254, "mode": "600"}
        oldest_two_raw, _all_four_jffs = self._seed_five_compressible_resource_gens()
        self.hub.available_bytes = 253952
        code, stdout, stderr = self.run_install("--preflight-only", "--clean-install")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertEqual(kv_value(stdout, "changed_count"), "1")
        self.assertEqual(kv_value(stdout, "install_mode"), "sequential")
        self.assertEqual(kv_value(stdout, "handoff_placement"), "ram")
        self.assertEqual(kv_value(stdout, "flash_required_bytes"), "131419")
        self.assertEqual(int(kv_value(stdout, "legacy_credit_bytes")), 554323 // 8 + 544876 // 8)
        self.assertLessEqual(int(kv_value(stdout, "legacy_credit_bytes")), oldest_two_raw // 8)

    def test_preflight_allows_when_real_backup_recovery_fits(self):
        """[PYTHON BEHAVIORAL] a low-flash hub with 5 compressible JSON
        resource backups whose real recovery fits (even after pruning past 3)
        is ALLOWED at --preflight-only with no double-counted credit."""
        prime_current_hub(self.hub)
        self.hub.fs[INST.WEBUI_DEST] = {"data": b"hub1 older codex_webui\n", "mode": "755"}
        _oldest_two_raw, all_four_jffs = self._seed_five_compressible_resource_gens()
        self.hub.available_bytes = 253952
        _code, probe_out, _ = self.run_install("--preflight-only")
        req = int(kv_value(probe_out, "flash_required_bytes"))
        # Need slightly less than the conservative 1/8 credit across 4 prunable gens.
        self.hub.available_bytes = req - (554323 // 8 + 3 * (544876 // 8)) + 1024
        code, stdout, stderr = self.run_install("--preflight-only")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        credit = int(kv_value(stdout, "legacy_credit_bytes"))
        prune_credit = int(kv_value(stdout, "low_flash_prune_credit_bytes") or 0)
        self.assertLessEqual(credit + prune_credit, all_four_jffs)


class PythonInstallerFileStatus(unittest.TestCase):
    """[PYTHON BEHAVIORAL] the BusyBox ls/md5sum probe powers discovery and
    post-install verification; the fake fails any stat/readlink/mktemp/df."""

    def setUp(self):
        self.hub = FakeHub()
        self.originals = prime_upgrade_hub(self.hub)
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def test_probe_covers_candidates_and_handoff_paths(self):
        """[PYTHON BEHAVIORAL] one probe covers every candidate and handoff path."""
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertEqual(code, 0, stderr or stdout)
        probes = [e[1] for e in self.hub.events if e[0] == "probe"]
        self.assertEqual(len(probes), 1)
        for path in INST.HANDOFF_REQUIRED_PATHS:
            self.assertIn(path, probes[0], f"handoff path {path} not probed")

    def test_post_install_wrong_mode_rejected(self):
        """[PYTHON BEHAVIORAL] a post-install mode mismatch fails verification
        and rolls back."""
        self.hub.file_status_wrong_mode["/data/codex/init.sh"] = "777"
        code, _stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 1, stderr)
        self.assertIn("post-install mode mismatch", stderr)
        self.assertIn("install failed and was rolled back", stderr)

    def test_malformed_probe_output_is_fatal_validation(self):
        """[PYTHON BEHAVIORAL] an unparsable probe record is a validation
        failure with no persistent mutation."""
        self.hub.file_status_garbage.add("/data/codex/init.sh")
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--preflight-only"))
        self.assertNotEqual(code, 0, stderr or stdout)
        self.assertIn("file-status", stderr)
        self.assertEqual([e[1] for e in self.hub.events if e[0] == "persistent_write"], [])

    def test_symlink_destination_is_refused(self):
        """[PYTHON BEHAVIORAL] a candidate destination that is a symlink is a
        validation failure, never written through."""
        self.hub.symlinks.add("/data/codex/init.sh")
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertNotEqual(code, 0, stderr or stdout)
        self.assertIn("symlink", stderr)
        self.assertEqual([e[1] for e in self.hub.events if e[0] == "persistent_write"], [])

    def test_absence_and_presence_via_probe(self):
        """[PYTHON BEHAVIORAL] absent if-missing destinations are created and
        present ones replaced with the payload bytes."""
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        for path in ("/pkg/codexactivity/manifest.json", "/pkg/codexmqtt/manifest.json"):
            self.assertIn(path, self.hub.fs, f"absent {path} must be created")
        self.assertEqual(
            md5_bytes(self.hub.fs["/data/codex/bin/codex_webui"]["data"]),
            md5_bytes((INST.PAYLOAD / "bin" / "codex_webui").read_bytes()),
        )

    def test_perm_string_round_trip(self):
        """[PYTHON BEHAVIORAL] ls -l permission strings map to octal modes."""
        for mode in ("755", "644", "600", "700", "777"):
            self.assertEqual(INST.perm_to_mode(mode_to_perm(mode)), mode)
        self.assertEqual(INST.perm_to_mode("-rwsr-xr-x"), "4755")
        self.assertEqual(INST.perm_to_mode("-rwxr-xr-t"), "1755")
        with self.assertRaises(ValueError):
            INST.perm_to_mode("drwxr-xr-x")


class PythonInstallerHarmonyNg(unittest.TestCase):
    """[PYTHON BEHAVIORAL] #303/#299: a hub coming from Harmony-NG. Its USB
    root tool (also run by its restore_stock.py) links /usr/sbin/dropbearkey
    to /data/dropbearmulti; the installer refused that symlink and stopped."""

    NG_KEY_LINK = "/usr/sbin/dropbearkey"
    NG_TARGET = "/data/dropbearmulti"

    def setUp(self):
        self.hub = FakeHub()
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def give_ng_leftovers(self):
        """What Harmony-NG's restore_stock.py (without --pure-stock) leaves."""
        for path in (self.NG_KEY_LINK, "/usr/sbin/scp"):
            self.hub.symlinks.add(path)
            self.hub.link_targets[path] = self.NG_TARGET
        self.hub.ng_extra = [
            ("ng_file", self.NG_TARGET),
            ("ng_file", "/etc/nowatchdog"),
            ("ng_wrapper", "/usr/sbin/dropbear"),
            ("ng_blank_password", "/etc/passwd"),
        ]

    def persistent_writes(self):
        return [e[1] for e in self.hub.events if e[0] == "persistent_write"]

    def test_dropbearkey_link_is_backed_up_then_removed_and_install_finishes(self):
        """[PYTHON BEHAVIORAL] the blocking link is backed up (ls -l record and
        a restore script), removed, and the install completes with our wrapper
        at /usr/sbin/dropbearkey; the harmless leftovers are reported and kept."""
        self.give_ng_leftovers()
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        backup = INST.HARMONY_NG_BACKUP_PREFIX + "20260101-000000"
        self.assertIn(f"{self.NG_KEY_LINK} -> {self.NG_TARGET}", self.hub.fs[backup + "/links.txt"]["data"].decode())
        self.assertIn(f"ln -s '{self.NG_TARGET}' '{self.NG_KEY_LINK}.codex-new-link' && mv -f '{self.NG_KEY_LINK}.codex-new-link' '{self.NG_KEY_LINK}'", self.hub.fs[backup + "/restore.sh"]["data"].decode())
        self.assertIn(f"harmony_ng_removed path={self.NG_KEY_LINK} target={self.NG_TARGET} backup={backup}", stdout)
        self.assertNotIn(self.NG_KEY_LINK, self.hub.symlinks)
        self.assertEqual(
            self.hub.fs[self.NG_KEY_LINK]["data"], (INST.PAYLOAD / "scripts" / "dropbearkey").read_bytes()
        )
        # Backed up first, removed second, probed third.
        backup_at = self.hub.first_index(lambda e: e == ("persistent_write", backup + "/restore.sh"))
        removed_at = self.hub.first_index(lambda e: e == ("rm", self.NG_KEY_LINK))
        probe_at = self.hub.first_index(lambda e: e[0] == "probe")
        self.assertLess(backup_at, removed_at)
        self.assertLess(removed_at, probe_at)
        # Harmless ones: reported, never touched.
        self.assertIn("/usr/sbin/scp", self.hub.symlinks)
        for path in ("/usr/sbin/scp", self.NG_TARGET, "/etc/nowatchdog", "/etc/passwd"):
            self.assertIn(f"path={path}", stdout)
        self.assertNotIn(("rm", "/usr/sbin/scp"), self.hub.events)
        self.assertNotIn(("rm", self.NG_TARGET), self.hub.events)

    def test_preflight_reports_the_link_and_changes_nothing(self):
        """[PYTHON BEHAVIORAL] --preflight-only names the leftovers, plans the
        link as removed (ALLOWED), and writes or removes nothing."""
        self.give_ng_leftovers()
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID, "--preflight-only"))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertIn(f"harmony_ng kind=link path={self.NG_KEY_LINK} target={self.NG_TARGET}", stdout)
        self.assertIn("backed up, then removed", stdout)
        self.assertIn(self.NG_KEY_LINK, self.hub.symlinks)
        self.assertEqual(self.persistent_writes(), [])
        self.assertFalse([e for e in self.hub.events if e[0] == "rm"])

    def test_a_hub_without_harmony_ng_shows_nothing(self):
        """[PYTHON BEHAVIORAL] no leftovers, no Harmony-NG step or backup."""
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn("Harmony-NG", stdout)
        self.assertFalse([p for p in self.hub.fs if p.startswith(INST.HARMONY_NG_BACKUP_PREFIX)])

    def assert_stopped_unchanged(self, code, stdout, stderr, *needles):
        self.assertNotEqual(code, 0, stdout)
        for needle in needles:
            self.assertIn(needle, stderr)
        self.assertIn("nothing was changed", stderr)
        self.assertEqual(self.persistent_writes(), [])
        self.assertFalse([e for e in self.hub.events if e[0] in ("rm", "staging_create")])

    def test_harmony_ng_still_installed_stops(self):
        """[PYTHON BEHAVIORAL] Harmony-NG still running: stop, change nothing."""
        self.give_ng_leftovers()
        self.hub.ng_extra.append(("ng_running", "/etc/init.d/rcS.local"))
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assert_stopped_unchanged(code, stdout, stderr, "Harmony-NG is still installed", "revert to stock")
        self.assertIn(self.NG_KEY_LINK, self.hub.symlinks)

    def test_stock_program_switched_off_stops_with_the_fix(self):
        """[PYTHON BEHAVIORAL] luaworks without its execute bit: stop and print
        the exact command that switches the stock programs back on."""
        self.hub.noexec.add("/opt/luaworks/luaworks")
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assert_stopped_unchanged(code, stdout, stderr, "/opt/luaworks/luaworks", INST.HARMONY_NG_CHMOD_FIX)

    def test_dropbear_link_is_never_removed(self):
        """[PYTHON BEHAVIORAL] /usr/sbin/dropbear as a link: SSH starts through
        it, so stop and say what to do instead of removing it."""
        self.hub.symlinks.add("/usr/sbin/dropbear")
        self.hub.link_targets["/usr/sbin/dropbear"] = self.NG_TARGET
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assert_stopped_unchanged(code, stdout, stderr, "/usr/sbin/dropbear is a link", "root tool again")
        self.assertIn("/usr/sbin/dropbear", self.hub.symlinks)

    def test_failed_backup_keeps_the_link_and_says_what_to_remove(self):
        """[PYTHON BEHAVIORAL] no backup, no removal: the link stays and the
        message names the command to run."""
        self.give_ng_leftovers()
        self.hub.fail_ng_backup = True
        code, stdout, stderr = self.harness.run(self.harness.base_argv("--hub-id", FAKE_HUB_ID))
        self.assertNotEqual(code, 0, stdout)
        self.assertIn(f"rm {self.NG_KEY_LINK}", stderr)
        self.assertIn(self.NG_KEY_LINK, self.hub.symlinks)
        self.assertNotIn(("rm", self.NG_KEY_LINK), self.hub.events)


class PythonInstallerSshKeyOnly(unittest.TestCase):
    """[PYTHON BEHAVIORAL] #299: --ssh-key-only writes the setting the
    Dropbear wrapper reads; without the flag an upgrade keeps it as it is."""

    def setUp(self):
        self.hub = FakeHub()
        prime_upgrade_hub(self.hub)
        self.harness = InstallerHarness(self.hub)
        self.addCleanup(self.harness.close)

    def test_on_and_off_write_the_setting(self):
        for flag, value, words in (("on", b"1\n", "Key-only SSH: on"), ("off", b"0\n", "Key-only SSH: off")):
            code, stdout, stderr = self.harness.run(self.harness.base_argv("--ssh-key-only", flag))
            self.assertEqual(code, 0, stderr or stdout)
            self.assertEqual(self.hub.fs[INST.SSH_KEY_ONLY_CONF]["data"], value)
            self.assertIn(words, stdout)
            if flag == "on":
                self.assertIn("a lost key leaves only the root tool", stdout)

    def test_upgrade_without_the_flag_keeps_the_setting(self):
        self.hub.fs[INST.SSH_KEY_ONLY_CONF] = {"data": b"1\n", "mode": "644"}
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.hub.fs[INST.SSH_KEY_ONLY_CONF]["data"], b"1\n")
        self.assertNotIn(("persistent_write", INST.SSH_KEY_ONLY_CONF),
                         [e for e in self.hub.events if e[0] == "persistent_write"])
        self.assertIn(INST.SSH_KEY_ONLY_CONF, INST.UPGRADE_PROTECTED_PATHS)
        # The wrapper an update installs reads the setting.
        wrapper = self.hub.fs["/usr/sbin/dropbear"]["data"].decode()
        self.assertIn(INST.SSH_KEY_ONLY_CONF, wrapper)
        self.assertIn("set -- -s -g", wrapper)

    def test_default_install_leaves_password_logins_on(self):
        code, stdout, stderr = self.harness.run(self.harness.base_argv())
        self.assertEqual(code, 0, stderr or stdout)
        self.assertNotIn(INST.SSH_KEY_ONLY_CONF, self.hub.fs)


@POSIX_HUB_SHELL
class HarmonyNgShellCommands(unittest.TestCase):
    """[SHELL] the scan and the backup+remove command, run by a real sh in a
    scratch root (hub paths relocated)."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="harmony-ng-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        for d in ("usr/sbin", "data", "etc/init.d", "opt/luaworks", "data/codex-backups"):
            (self.tmp / d).mkdir(parents=True, exist_ok=True)
        (self.tmp / "data/dropbearmulti").write_bytes(b"fake dropbear")
        os.symlink(str(self.tmp / "data/dropbearmulti"), self.tmp / "usr/sbin/dropbearkey")
        os.symlink(str(self.tmp / "data/dropbearmulti"), self.tmp / "usr/sbin/scp")
        # Relocated like the scan's grep pattern.
        (self.tmp / "usr/sbin/dropbear").write_text(f'#!/bin/sh\nexec {self.tmp}/data/dropbearmulti dropbear -s -g "$@"\n')
        (self.tmp / "etc/passwd").write_text("root::0:0:root:/home/root:/bin/sh\n")
        (self.tmp / "etc/init.d/rcS.local").write_text("#!/bin/sh\n")
        luaworks = self.tmp / "opt/luaworks/luaworks"
        luaworks.write_text("#!/bin/sh\n")
        luaworks.chmod(0o644)

    def sh(self, command: str) -> str:
        script = relocate_hub_script(command, self.tmp)
        return subprocess.run(["sh", "-c", script], capture_output=True, text=True, check=True).stdout

    def test_scan_finds_the_leftovers(self):
        out = self.sh(INST.HARMONY_NG_SCAN)
        self.assertIn(f"ng_link path={self.tmp}/usr/sbin/dropbearkey target={self.tmp}/data/dropbearmulti", out)
        self.assertIn(f"ng_link path={self.tmp}/usr/sbin/scp", out)
        self.assertIn(f"ng_file path={self.tmp}/data/dropbearmulti", out)
        self.assertIn(f"ng_noexec path={self.tmp}/opt/luaworks/luaworks", out)
        self.assertIn(f"ng_wrapper path={self.tmp}/usr/sbin/dropbear", out)
        self.assertIn("ng_blank_password", out)
        self.assertNotIn("ng_running", out)

    def test_backup_then_remove_then_restore(self):
        link = str(self.tmp / "usr/sbin/dropbearkey")
        target = str(self.tmp / "data/dropbearmulti")
        prefix = str(self.tmp / "data/codex-backups/harmony-ng-")
        with mock.patch.object(INST, "HARMONY_NG_BACKUP_PREFIX", prefix):
            command = INST.harmony_ng_remove_command({link: target})
        out = subprocess.run(["sh", "-c", command], capture_output=True, text=True, check=True).stdout
        backup = kv_value(out, "backup")
        self.assertTrue(backup and backup.startswith(prefix), out)
        self.assertNotIn("kept=", out)
        self.assertFalse(os.path.lexists(link))
        self.assertTrue(os.path.exists(target), "the link's target is never touched")
        self.assertIn(f"{link} -> {target}", Path(backup, "links.txt").read_text())
        subprocess.run(["sh", Path(backup, "restore.sh")], check=True)
        self.assertEqual(os.readlink(link), target)

    def test_unwritable_backup_removes_nothing(self):
        link = str(self.tmp / "usr/sbin/dropbearkey")
        blocker = self.tmp / "not-a-dir"
        blocker.write_text("file")
        with mock.patch.object(INST, "HARMONY_NG_BACKUP_PREFIX", str(blocker) + "/harmony-ng-"):
            command = INST.harmony_ng_remove_command({link: "/data/dropbearmulti"})
        out = subprocess.run(["sh", "-c", command], capture_output=True, text=True).stdout
        self.assertIsNone(kv_value(out, "backup"))
        self.assertEqual(kv_value(out, "kept"), link)
        self.assertTrue(os.path.islink(link))


RF_INFO_ONE_SMART = '{"id":1,"data":{"EquadID":"34827","Devices":[{"EquadID":"16414","SkinId":"","DeviceIndex":"1","RFID":"1"}],"DeviceCount":1},"code":200}'
RF_INFO_TWO_SMART = '{"id":1,"data":{"EquadID":"34827","Devices":[{"EquadID":"16414","SkinId":"","DeviceIndex":"1","RFID":"1"},{"EquadID":"16414","SkinId":"","DeviceIndex":"2","RFID":"2"}],"DeviceCount":2},"code":200}'


def fake_stock_hal() -> bytes:
    """A stand-in for the hub's /usr/bin/hal: filler bytes carrying the real
    stock instructions at the real patch offsets (hal itself is never in
    the repo). Tests point HAL_STOCK_MD5/HAL_MULTI_MD5 at it."""
    data = bytearray((b"fake-hal-image-" * 25000)[:363640])  # hal's size: the two-screen edits reach its end
    for offset, old, _new in INST.HAL_MULTI_PATCH:
        data[offset : offset + len(old)] = old
    return bytes(data)


def fake_patched_hal() -> bytes:
    data = bytearray(fake_stock_hal())
    for offset, _old, new in INST.HAL_MULTI_PATCH:
        data[offset : offset + len(new)] = new
    return bytes(data)


class PythonInstallerMultiRemote(unittest.TestCase):
    """[PYTHON BEHAVIORAL] --multi-remote on|off: the patched hal is built from
    the hub's own file and fails closed on any other build, the setting
    reboots the hub only when it changes, off removes the copy, and leaving
    the flag out touches nothing."""

    def setUp(self):
        saved = (INST.HAL_STOCK_MD5, INST.HAL_MULTI_MD5)
        INST.HAL_STOCK_MD5 = md5_bytes(fake_stock_hal())
        INST.HAL_MULTI_MD5 = md5_bytes(fake_patched_hal())

        def restore():
            INST.HAL_STOCK_MD5, INST.HAL_MULTI_MD5 = saved

        self.addCleanup(restore)

    def current_hub(self, conf: bytes | None = None, copy: bool = False) -> FakeHub:
        """A hub that already runs this payload, with the stock hal."""
        hub = FakeHub()
        prime_current_hub(hub)
        hub.fs[INST.HAL_PATH] = {"data": fake_stock_hal(), "mode": "755"}
        if conf is not None:
            hub.fs[INST.MULTI_REMOTE_CONF] = {"data": conf, "mode": "644"}
        if copy:
            hub.fs[INST.HAL_MULTI_DEST] = {"data": fake_patched_hal(), "mode": "755"}
        return hub

    def run_on(self, hub: FakeHub, *extra: str, restart: bool = True) -> tuple[int, str, str]:
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        argv = harness.base_argv(*extra)
        if restart:
            argv = [a for a in argv if a != "--no-apply-cloud-restart"]
        elif "--no-apply-cloud-restart" not in argv:
            argv.append("--no-apply-cloud-restart")
        return harness.run(argv)

    def writes(self, hub: FakeHub) -> list[str]:
        return [e[1] for e in hub.events if e[0] == "persistent_write"]

    def test_patch_changes_only_the_two_instructions(self):
        """[PYTHON BEHAVIORAL] the patch rewrites exactly the table's bytes,
        accepts an already-patched copy as is, and refuses anything else."""
        stock, patched = fake_stock_hal(), INST.patched_hal(fake_stock_hal())
        self.assertEqual(patched, fake_patched_hal())
        diff = [i for i in range(len(stock)) if stock[i] != patched[i]]
        allowed = {o + k for o, old, _ in INST.HAL_MULTI_PATCH for k in range(len(old))}
        self.assertTrue(diff and set(diff) <= allowed, diff)
        self.assertEqual(INST.patched_hal(patched), patched)
        with self.assertRaisesRegex(RuntimeError, "not the hal build"):
            INST.patched_hal(stock + b"x")
        wrong = bytearray(stock)
        wrong[INST.HAL_MULTI_PATCH[0][0]] ^= 0xFF
        INST.HAL_STOCK_MD5 = md5_bytes(bytes(wrong))
        with self.assertRaisesRegex(RuntimeError, "unexpected bytes"):
            INST.patched_hal(bytes(wrong))

    def test_real_patch_matches_rcs_local(self):
        """[PYTHON BEHAVIORAL] the patch file is well formed, the boot script
        binds only the builds it describes, and it carries both parts: the
        same-model unpair kept for 16417 and 16420 only, and the per-slot key
        threads."""
        doc = json.loads(INST.HAL_PATCH_FILE.read_text(encoding="utf-8"))
        self.assertEqual(doc["stock_md5"], "a3fdd823440c43f36e235fe51c45f008")
        self.assertEqual(doc["size"], 363640)
        rcs = (INST.PAYLOAD / "scripts" / "rcS.local").read_text(encoding="utf-8")
        for value in (doc["stock_md5"], doc["patched_md5"], INST.HAL_MULTI_DEST, INST.MULTI_REMOTE_CONF, INST.HAL_PATH):
            self.assertIn(value, rcs)
        offsets = [o for o, _, _ in INST.HAL_MULTI_PATCH]
        self.assertEqual(offsets, sorted(set(offsets)))  # sorted, no overlap
        for offset, old, new in INST.HAL_MULTI_PATCH:
            self.assertEqual((len(old), len(new)), (4, 4))
            self.assertNotEqual(old, new)
            self.assertLess(offset + 4, doc["size"])
        table = {o: (old, new) for o, old, new in INST.HAL_MULTI_PATCH}
        # Same-model unpair: skip unless 16417..16420 (only 16417 and 16420
        # reach it); odd (16417) keeps the stock flag check, even unpairs.
        self.assertEqual(table[0x27CDC], (bytes.fromhex("3406880e"), bytes.fromhex("2466bfdf")))  # addiu a2, v1, -16417
        self.assertEqual(table[0x27CE0][1], bytes.fromhex("2cc60004"))  # sltiu a2, a2, 4
        self.assertEqual(table[0x27CE4][1], bytes.fromhex("10c0ffd9"))  # beqz a2, 0x427c4c (skip)
        self.assertEqual(table[0x27CE8][1], bytes.fromhex("30660001"))  # andi a2, v1, 1
        self.assertEqual(table[0x27CEC][1], bytes.fromhex("10c00004"))  # beqz a2, 0x427d00 (unpair)
        self.assertEqual(table[0x07B04], (bytes.fromhex("8c920000"), bytes.fromhex("00809021")))  # arg by value
        self.assertIn(0x07B64, table)  # the key thread's malloc'd subscriber

    def test_preflight_on_writes_nothing(self):
        """[PYTHON BEHAVIORAL] --preflight-only --multi-remote on reads hal and
        stages the copy in RAM only."""
        hub = self.current_hub()
        code, stdout, stderr = self.run_on(hub, "--preflight-only", "--multi-remote", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "multi_remote"), "on")
        self.assertIn(("raw_read", INST.HAL_PATH), hub.events)
        self.assertEqual(self.writes(hub), [])
        self.assertNotIn(INST.HAL_MULTI_DEST, hub.fs)

    def test_on_installs_the_patched_copy_and_reboots(self):
        """[PYTHON BEHAVIORAL] on: the patched copy and conf=1 go in, nothing
        else changes, and the hub reboots so rcS.local binds it."""
        hub = self.current_hub()
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(hub.fs[INST.HAL_MULTI_DEST]["data"], fake_patched_hal())
        self.assertEqual(hub.fs[INST.HAL_MULTI_DEST]["mode"], "755")
        self.assertEqual(hub.fs[INST.MULTI_REMOTE_CONF]["data"], b"1\n")
        self.assertEqual(hub.fs[INST.HAL_PATH]["data"], fake_stock_hal())
        self.assertEqual(set(install_file_dests(hub, rollback=False)), {INST.HAL_MULTI_DEST, INST.MULTI_REMOTE_CONF})
        self.assertIn(("service", "reboot"), hub.events)
        self.assertIn("starts the multi-remote hal", stdout)

        # Run again: nothing changes, no reboot.
        hub.events.clear()
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.writes(hub), [])
        self.assertNotIn(("service", "reboot"), hub.events)

    def test_on_while_bound_reads_the_patched_copy(self):
        """[PYTHON BEHAVIORAL] with the copy bind-mounted, /usr/bin/hal reads
        as the patched build; that is accepted as is."""
        hub = self.current_hub(conf=b"1\n", copy=True)
        hub.fs[INST.HAL_PATH] = {"data": fake_patched_hal(), "mode": "755"}
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.writes(hub), [])

    def test_on_refuses_another_hal_build(self):
        """[PYTHON BEHAVIORAL] any other /usr/bin/hal stops the run before a
        write: the patch is only right for the build it was made from."""
        hub = self.current_hub()
        hub.fs[INST.HAL_PATH]["data"] = b"a different firmware's hal\n" * 100
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "on")
        self.assertNotEqual(code, 0)
        self.assertIn("not the hal build", stdout + stderr)
        self.assertEqual(self.writes(hub), [])

    def test_off_restores_stock_and_leaves_the_copy_to_rcs_local(self):
        """[PYTHON BEHAVIORAL] off while the multi-remote hal runs, one remote of
        each model: the guard goes up, conf=0, the hub reboots into the stock
        hal; the copy stays for rcS.local to delete at boot (deleting it while
        bound would leave /usr/bin/hal a stale handle)."""
        hub = self.current_hub(conf=b"1\n", copy=True)
        hub.hal_bound = True
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "off")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "multi_remote_off_check"), "ok")
        self.assertIn(("guard", INST.MULTI_REMOTE_PENDING), hub.events)
        self.assertEqual(hub.fs[INST.MULTI_REMOTE_CONF]["data"], b"0\n")
        self.assertIn(INST.HAL_MULTI_DEST, hub.fs)
        self.assertFalse([e for e in hub.events if e[0] == "rm"])
        self.assertNotIn(("raw_read", INST.HAL_PATH), hub.events)
        self.assertIn(("service", "reboot"), hub.events)
        self.assertIn("starts the stock hal", stdout)
        rcs = (INST.PAYLOAD / "scripts" / "rcS.local").read_text(encoding="utf-8")
        self.assertIn("rm -f /data/codex/bin/hal_multiremote", rcs)

    def test_off_refused_with_two_remotes_of_one_model(self):
        """[PYTHON BEHAVIORAL] off with two Smart Controls paired would boot the
        stock hal onto them and hang its radio: refused before any write, and
        the guard comes down again."""
        hub = self.current_hub(conf=b"1\n", copy=True)
        hub.hal_bound = True
        hub.rf_info = RF_INFO_TWO_SMART
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "off")
        self.assertNotEqual(code, 0)
        self.assertIn("16414 (slots 1, 2)", stdout + stderr)
        self.assertEqual(self.writes(hub), [])
        self.assertIn(("rm", INST.MULTI_REMOTE_PENDING), hub.events)
        self.assertNotIn(("service", "reboot"), hub.events)

    def test_off_refused_during_pairing_or_without_a_slot_table(self):
        """[PYTHON BEHAVIORAL] an open pairing window, an rf.info answer that
        can't be read, or a guard that can't be written refuses off too: the
        check can't vouch for the table until the reboot."""
        expected = {"pairing": "pairing window is open", "garbage": "didn't list its paired remotes",
                    "guard": "couldn't write /var/run/codex-multi-remote-pending"}
        for setup in ("pairing", "garbage", "guard"):
            hub = self.current_hub(conf=b"1\n", copy=True)
            hub.hal_bound = True
            if setup == "pairing":
                hub.rf_pairing = True
            elif setup == "guard":
                hub.guard_fail = True
            else:
                hub.rf_info = "decode_ltcp_payload failed (raw_len=0)"
            code, stdout, stderr = self.run_on(hub, "--multi-remote", "off")
            self.assertNotEqual(code, 0, setup)
            self.assertIn(expected[setup], stdout + stderr)
            self.assertEqual(self.writes(hub), [], setup)

    def test_off_without_restart_refused_while_the_copy_runs(self):
        """[PYTHON BEHAVIORAL] --multi-remote off --no-apply-cloud-restart would
        save 0 and leave the multi-remote hal running, with nothing blocking a
        duplicate pair once the guard lapses: refused before any write, with no
        guard left behind. With the stock hal already running it's harmless."""
        hub = self.current_hub(conf=b"1\n", copy=True)
        hub.hal_bound = True
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "off", restart=False)
        self.assertNotEqual(code, 0)
        self.assertIn("leave out --no-apply-cloud-restart", stdout + stderr)
        self.assertEqual(self.writes(hub), [])
        self.assertNotIn(("guard", INST.MULTI_REMOTE_PENDING), hub.events)
        self.assertNotIn(("service", "reboot"), hub.events)
        hub = self.current_hub(conf=b"1\n", copy=True)
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "off", restart=False)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "multi_remote_off_check"), "inactive")
        self.assertEqual(hub.fs[INST.MULTI_REMOTE_CONF]["data"], b"0\n")
        self.assertNotIn(("service", "reboot"), hub.events)

    def test_reboots_when_the_running_hal_is_not_the_one_asked_for(self):
        """[PYTHON BEHAVIORAL] the files can be right while the hal isn't (a
        setting saved without a reboot): on with conf=1 and the copy in place
        but the stock hal running reboots, and so does off with conf=0 while
        the copy still runs. After the reboot the installer checks the mount
        and warns when rcS.local didn't bind what was asked for."""
        hub = self.current_hub(conf=b"1\n", copy=True)
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.writes(hub), [])
        self.assertIn(("service", "reboot"), hub.events)
        self.assertEqual(kv_values(stdout, "multi_remote_active"), ["no", "yes"])  # before, after the reboot
        self.assertNotIn("WARNING", stdout)

        hub = self.current_hub(conf=b"0\n", copy=True)
        hub.hal_bound = True
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "off")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.writes(hub), [])
        self.assertIn(("service", "reboot"), hub.events)
        self.assertEqual(kv_values(stdout, "multi_remote_active"), ["no"])  # after the reboot

        hub = self.current_hub(conf=b"1\n", copy=True)
        hub.reboot_keeps_hal = True
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertIn("WARNING: the hub restarted but still runs the stock hal", stdout)

    def test_force_off_skips_the_radio(self):
        """[PYTHON BEHAVIORAL] force-off is for a radio that stopped answering:
        it asks hal nothing (an open window or an unreadable table doesn't stop
        it), still puts the guard up, writes conf=0 and reboots; it warns that
        duplicates would hang the stock hal too. With --no-apply-cloud-restart
        it is refused while the copy runs."""
        hub = self.current_hub(conf=b"1\n", copy=True)
        hub.hal_bound = True
        hub.rf_pairing = True
        hub.rf_info = "decode_ltcp_payload failed (raw_len=0)"
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "force-off")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "multi_remote"), "force-off")
        self.assertEqual(kv_value(stdout, "multi_remote_off_check"), "forced")
        self.assertIn("WARNING: force-off skips the radio check", stdout)
        self.assertIn(("guard", INST.MULTI_REMOTE_PENDING), hub.events)
        self.assertEqual(hub.fs[INST.MULTI_REMOTE_CONF]["data"], b"0\n")
        self.assertIn(("service", "reboot"), hub.events)
        self.assertFalse(hub.hal_bound)

        hub = self.current_hub(conf=b"1\n", copy=True)
        hub.hal_bound = True
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "force-off", restart=False)
        self.assertNotEqual(code, 0)
        self.assertIn("leave out --no-apply-cloud-restart", stdout + stderr)
        self.assertEqual(self.writes(hub), [])
        self.assertNotIn(("guard", INST.MULTI_REMOTE_PENDING), hub.events)

    def test_off_preflight_checks_without_a_guard(self):
        """[PYTHON BEHAVIORAL] --preflight-only --multi-remote off reports the
        check but leaves no guard behind and writes nothing."""
        hub = self.current_hub(conf=b"1\n", copy=True)
        hub.hal_bound = True
        code, stdout, stderr = self.run_on(hub, "--preflight-only", "--multi-remote", "off")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "multi_remote_off_check"), "ok")
        self.assertNotIn(("guard", INST.MULTI_REMOTE_PENDING), hub.events)
        self.assertEqual(self.writes(hub), [])

    def test_off_when_already_off_changes_nothing(self):
        """[PYTHON BEHAVIORAL] conf already 0 and the stock hal running: the
        check has nothing to do, nothing is written or rebooted, and a leftover
        copy is left for rcS.local."""
        hub = self.current_hub(conf=b"0\n", copy=True)
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "off")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "multi_remote_off_check"), "inactive")
        self.assertIn(INST.HAL_MULTI_DEST, hub.fs)
        self.assertEqual(self.writes(hub), [])
        self.assertNotIn(("service", "reboot"), hub.events)

    def test_rf_duplicate_models(self):
        """[PYTHON BEHAVIORAL] the duplicate finder reads hal's rf.info text."""
        self.assertEqual(INST.rf_duplicate_models(RF_INFO_ONE_SMART), "")
        self.assertEqual(INST.rf_duplicate_models(RF_INFO_TWO_SMART), "16414 (slots 1, 2)")
        self.assertIsNone(INST.rf_duplicate_models("decode_ltcp_payload failed"))
        self.assertIsNone(INST.rf_duplicate_models('{"id":1,"code":500}'))

    def test_without_the_flag_nothing_changes(self):
        """[PYTHON BEHAVIORAL] an upgrade without --multi-remote keeps the
        setting and the copy exactly as they are, and never reads hal."""
        hub = self.current_hub(conf=b"1\n", copy=True)
        code, stdout, stderr = self.run_on(hub)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "multi_remote"), "unchanged")
        self.assertEqual(hub.fs[INST.MULTI_REMOTE_CONF]["data"], b"1\n")
        self.assertIn(INST.HAL_MULTI_DEST, hub.fs)
        self.assertEqual(self.writes(hub), [])
        self.assertNotIn(("raw_read", INST.HAL_PATH), hub.events)
        self.assertFalse([e for e in hub.events if e[0] == "rm"])


def fake_remotes_patch() -> list[tuple[int, bytes | None, bytes]]:
    """The real two-screen edits, with the stock bytes of the multi-remote
    region taken from the fake stock hal (the real ones would not match it
    anywhere else)."""
    stock = fake_stock_hal()
    return [(o, None if old is None else stock[o : o + len(old)], new) for o, old, new in INST.HAL_REMOTES_PATCH]


def fake_remotes_hal() -> bytes:
    data = bytearray(fake_stock_hal())
    for offset, _old, new in INST.HAL_REMOTES_PATCH:
        data[offset : offset + len(new)] = new
    return bytes(data)


class PythonInstallerTwoScreen(unittest.TestCase):
    """[PYTHON BEHAVIORAL] --two-screen: the copy is built from the hub's own
    hal (stock, or the multi-remote copy with its edits taken back out) and
    fails closed on anything else; the hub reboots only when the setting or
    the running hal changes; "once" is spent by the boot; off leaves the copy
    to rcS.local; and multi-remote is never left on without a copy to carry it."""

    def setUp(self):
        saved = (INST.HAL_STOCK_MD5, INST.HAL_MULTI_MD5, INST.HAL_REMOTES_MD5, INST.HAL_REMOTES_PATCH)
        INST.HAL_STOCK_MD5 = md5_bytes(fake_stock_hal())
        INST.HAL_MULTI_MD5 = md5_bytes(fake_patched_hal())
        INST.HAL_REMOTES_MD5 = md5_bytes(fake_remotes_hal())
        INST.HAL_REMOTES_PATCH = fake_remotes_patch()

        def restore():
            INST.HAL_STOCK_MD5, INST.HAL_MULTI_MD5, INST.HAL_REMOTES_MD5, INST.HAL_REMOTES_PATCH = saved

        self.addCleanup(restore)

    def current_hub(self, two: bytes | None = None, multi: bytes | None = None, multi_copy: bool = False) -> FakeHub:
        hub = FakeHub()
        prime_current_hub(hub)
        hub.read_through_bind = True
        hub.fs[INST.HAL_PATH] = {"data": fake_stock_hal(), "mode": "755"}
        if two is not None:
            hub.fs[INST.TWO_SCREEN_CONF] = {"data": two, "mode": "644"}
        if multi is not None:
            hub.fs[INST.MULTI_REMOTE_CONF] = {"data": multi, "mode": "644"}
        if multi_copy:
            hub.fs[INST.HAL_MULTI_DEST] = {"data": fake_patched_hal(), "mode": "755"}
        return hub

    def run_on(self, hub: FakeHub, *extra: str, restart: bool = True) -> tuple[int, str, str]:
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        argv = harness.base_argv(*extra)
        if restart:
            argv = [a for a in argv if a != "--no-apply-cloud-restart"]
        elif "--no-apply-cloud-restart" not in argv:
            argv.append("--no-apply-cloud-restart")
        return harness.run(argv)

    def writes(self, hub: FakeHub) -> list[str]:
        """Destinations written, without the installer's own temporary names."""
        temp = (INST.NEW_SUFFIX, INST.RESTORE_SUFFIX)
        return sorted({e[1] for e in hub.events if e[0] == "persistent_write" and not e[1].endswith(temp)})

    def reboots(self, hub: FakeHub) -> int:
        return hub.events.count(("service", "reboot"))

    def test_build_from_stock_or_multi_remote_only(self):
        want = fake_remotes_hal()
        self.assertEqual(INST.remotes_hal(fake_stock_hal()), want)
        self.assertEqual(INST.remotes_hal(fake_patched_hal()), want)  # the multi-remote copy, undone first
        self.assertEqual(INST.remotes_hal(want), want)  # already this build
        with self.assertRaisesRegex(RuntimeError, "not the hal build two-screen supports"):
            INST.remotes_hal(fake_stock_hal() + b"x")
        other = bytearray(fake_stock_hal())
        other[0x27CE8:0x27CEC] = bytes.fromhex("24064021")  # the Phase 1 test build's first word
        with self.assertRaisesRegex(RuntimeError, "restart the hub into the stock hal first"):
            INST.remotes_hal(bytes(other))

    def test_real_patch_matches_rcs_local(self):
        """The boot script binds only the builds the patch file names, writes
        the gates before the mount, and clears "once" before either."""
        doc = json.loads(INST.HAL_REMOTES_PATCH_FILE.read_text(encoding="utf-8"))
        rcs = (INST.PAYLOAD / "scripts" / "rcS.local").read_text(encoding="utf-8")
        block = rcs[rcs.index("# Two remotes with a screen") : rcs.index("# Multiple remotes of one model")]
        for value in (doc["stock_md5"], doc["patched_md5"], INST.HAL_REMOTES_DEST, INST.TWO_SCREEN_CONF,
                      INST.HAL_REMOTES_TRIES, INST.HAL_GATES, doc["gates_file"], INST.HAL_PATH):
            self.assertIn(value, block)
        self.assertEqual(doc["gates_file"], INST.HAL_GATES)
        self.assertLess(block.index("echo 0 > /data/codex/two_screen.conf"), block.index("mount -o bind"))
        self.assertLess(block.index('> /var/run/codex_hal_gates'), block.index("mount -o bind"))
        self.assertLess(block.index("hal_remotes.tries &&"), block.index("mount -o bind"))
        self.assertIn("\n" + " | ".join(INST.TWO_SCREEN_SETTINGS.values()) + ") ;;\n", block)
        # and the multi-remote copy is not bound on top of it
        legacy = rcs[rcs.index("# Multiple remotes of one model") :]
        self.assertIn("! grep ' /usr/bin/hal ' /proc/mounts", legacy[: legacy.index("mount -o bind")])

    def test_preflight_writes_nothing(self):
        hub = self.current_hub()
        code, stdout, stderr = self.run_on(hub, "--preflight-only", "--two-screen", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "two_screen"), "on")
        self.assertEqual(kv_value(stdout, "two_screen_active"), "no")
        self.assertEqual(self.writes(hub), [])
        self.assertEqual(self.reboots(hub), 0)

    def test_on_installs_the_copy_and_reboots_once(self):
        hub = self.current_hub()
        code, stdout, stderr = self.run_on(hub, "--two-screen", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(sorted(self.writes(hub)), sorted([INST.HAL_REMOTES_DEST, INST.TWO_SCREEN_CONF, INST.HAL_REMOTES_TRIES]))
        self.assertEqual(hub.fs[INST.HAL_REMOTES_DEST]["data"], fake_remotes_hal())
        self.assertEqual(hub.fs[INST.TWO_SCREEN_CONF]["data"], b"1\n")
        self.assertEqual(hub.fs[INST.HAL_PATH]["data"], fake_stock_hal())  # the stock file is never written
        self.assertEqual(self.reboots(hub), 1)
        self.assertEqual(kv_values(stdout, "two_screen_active"), ["no", "yes"])
        self.assertEqual(kv_values(stdout, "two_screen_gates")[-1], "100")
        self.assertNotIn("WARNING", stdout)
        # again: it reads the bound copy, finds everything in place, restarts nothing
        hub.events.clear()
        code, stdout, stderr = self.run_on(hub, "--two-screen", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.writes(hub), [])
        self.assertEqual(self.reboots(hub), 0)

    def test_copy_must_start_on_the_hub_before_any_reboot(self):
        """The installer runs the installed copy with -h before it restarts the
        hub. A hub whose kernel can't start it keeps running what it runs."""
        hub = self.current_hub()
        code, stdout, stderr = self.run_on(hub, "--two-screen", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "two_screen_load_check"), "ok")
        self.assertLess(hub.events.index(("load_check",)), hub.events.index(("service", "reboot")))

        hub = self.current_hub()
        hub.hal_copy_loads = False
        code, stdout, stderr = self.run_on(hub, "--two-screen", "on")
        self.assertNotEqual(code, 0)
        self.assertEqual(kv_value(stdout, "two_screen_load_check"), "failed")
        self.assertIn("could not start", stderr + stdout)
        self.assertEqual(self.reboots(hub), 0)
        self.assertEqual(hub.fs[INST.TWO_SCREEN_CONF]["data"], b"0\n")
        self.assertFalse(hub.remotes_bound)

    def test_once_is_spent_by_the_boot(self):
        hub = self.current_hub()
        code, stdout, stderr = self.run_on(hub, "--two-screen", "serial-once")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(hub.fs[INST.TWO_SCREEN_CONF]["data"], b"0\n")  # rcS.local cleared it before binding
        self.assertEqual(kv_values(stdout, "two_screen_gates")[-1], "101")
        self.assertEqual(kv_values(stdout, "two_screen_active")[-1], "yes")
        self.assertNotIn("WARNING", stdout)
        # the next boot of any kind is the stock hal, and the copy is gone
        hub.dispatch("(/bin/sleep 2; /sbin/reboot || reboot) >/dev/null 2>&1 & echo rebooting")
        self.assertFalse(hub.remotes_bound)
        self.assertNotIn(INST.HAL_REMOTES_DEST, hub.fs)

    def test_from_a_hub_running_the_multi_remote_copy(self):
        hub = self.current_hub(multi=b"1\n", multi_copy=True)
        hub.hal_bound = True
        code, stdout, stderr = self.run_on(hub, "--two-screen", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(hub.fs[INST.HAL_REMOTES_DEST]["data"], fake_remotes_hal())
        self.assertTrue(hub.remotes_bound and not hub.hal_bound)
        self.assertEqual(kv_values(stdout, "two_screen_gates")[-1], "110")  # multi-remote stays on, inside it
        self.assertIn(INST.HAL_MULTI_DEST, hub.fs)
        # off again: back to the multi-remote copy, not to stock
        hub.events.clear()
        code, stdout, stderr = self.run_on(hub, "--two-screen", "off")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.reboots(hub), 1)
        self.assertTrue(hub.hal_bound and not hub.remotes_bound)
        self.assertNotIn(INST.HAL_REMOTES_DEST, hub.fs)

    def test_refuses_any_other_hal_before_writing(self):
        hub = self.current_hub()
        hub.fs[INST.HAL_PATH] = {"data": fake_stock_hal() + b"firmware-update", "mode": "755"}
        code, stdout, stderr = self.run_on(hub, "--two-screen", "on")
        self.assertNotEqual(code, 0)
        self.assertIn("not the hal build two-screen supports", stderr + stdout)
        self.assertEqual(self.writes(hub), [])
        self.assertEqual(self.reboots(hub), 0)

    def test_off_writes_the_setting_and_reboots_into_stock(self):
        hub = self.current_hub(two=b"1\n")
        hub.fs[INST.HAL_REMOTES_DEST] = {"data": fake_remotes_hal(), "mode": "755"}
        hub.remotes_bound, hub.hal_gates = True, "100"
        for flag in ("off", "force-off"):
            with self.subTest(flag=flag):
                h = self.current_hub(two=b"1\n")
                h.fs[INST.HAL_REMOTES_DEST] = {"data": fake_remotes_hal(), "mode": "755"}
                h.remotes_bound, h.hal_gates = True, "100"
                code, stdout, stderr = self.run_on(h, "--two-screen", flag)
                self.assertEqual(code, 0, stderr or stdout)
                self.assertEqual(self.writes(h), [INST.TWO_SCREEN_CONF])
                self.assertEqual(h.fs[INST.TWO_SCREEN_CONF]["data"], b"0\n")
                self.assertEqual(self.reboots(h), 1)
                self.assertFalse(h.remotes_bound)
                self.assertEqual(kv_values(stdout, "two_screen_active"), ["yes", "no"])
                self.assertIn("stay paired", stdout)

    def test_off_refused_when_only_this_copy_carries_multi_remote(self):
        hub = self.current_hub(two=b"1\n", multi=b"1\n")  # multi-remote on, no hal_multiremote
        hub.fs[INST.HAL_REMOTES_DEST] = {"data": fake_remotes_hal(), "mode": "755"}
        hub.remotes_bound, hub.hal_gates = True, "110"
        code, stdout, stderr = self.run_on(hub, "--two-screen", "off")
        self.assertNotEqual(code, 0)
        self.assertIn("--two-screen off refused", stderr + stdout)
        self.assertEqual(self.writes(hub), [])
        self.assertEqual(self.reboots(hub), 0)

    def test_multi_remote_on_while_it_runs_only_saves_the_setting(self):
        hub = self.current_hub(two=b"1\n", multi=b"0\n")
        hub.fs[INST.HAL_REMOTES_DEST] = {"data": fake_remotes_hal(), "mode": "755"}
        hub.remotes_bound, hub.hal_gates = True, "100"
        code, stdout, stderr = self.run_on(hub, "--multi-remote", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.writes(hub), [INST.MULTI_REMOTE_CONF])
        self.assertNotIn(INST.HAL_MULTI_DEST, hub.fs)
        self.assertEqual(self.reboots(hub), 1)
        self.assertTrue(hub.remotes_bound)
        self.assertEqual(hub.hal_gates, "110")

    def test_warns_when_the_boot_did_not_bind_it(self):
        hub = self.current_hub()
        hub.reboot_keeps_hal = True
        code, stdout, stderr = self.run_on(hub, "--two-screen", "on")
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_values(stdout, "two_screen_active"), ["no", "no"])
        self.assertIn("WARNING: the hub restarted but does not run the two-screen hal", stdout)

    def test_leaving_the_flag_out_touches_nothing(self):
        hub = self.current_hub(two=b"1\n")
        hub.fs[INST.HAL_REMOTES_DEST] = {"data": fake_remotes_hal(), "mode": "755"}
        hub.remotes_bound, hub.hal_gates = True, "100"
        code, stdout, stderr = self.run_on(hub)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(self.writes(hub), [])
        self.assertEqual(self.reboots(hub), 0)
        self.assertNotIn(("raw_read", INST.HAL_PATH), hub.events)


@POSIX_HUB_SHELL
class RcsLocalHalBoot(unittest.TestCase):
    """[SHELL BEHAVIORAL] the two hal blocks of rcS.local, run by /bin/sh in a
    scratch root with mount, md5sum, pidof and sleep stubbed: which copy gets
    bound, what it is told, and what a boot leaves behind."""

    STOCK, MULTI = "a3fdd823440c43f36e235fe51c45f008", "cafdd7930309c7d74a6a41a87642f0c1"
    SHELL = "/bin/sh"

    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="rcs-hal-"))
        self.addCleanup(shutil.rmtree, self.root, True)
        for d in ("data/codex/bin", "run", "usr/bin", "cache", "proc", "var/volatile"):
            (self.root / d).mkdir(parents=True)
        (self.root / "proc/mounts").write_text("rootfs / rootfs rw 0 0\n")
        (self.root / "usr/bin/hal").write_text("stock")
        self.remotes_md5 = json.loads(INST.HAL_REMOTES_PATCH_FILE.read_text(encoding="utf-8"))["patched_md5"]
        rcs = (INST.PAYLOAD / "scripts" / "rcS.local").read_text(encoding="utf-8")
        block = rcs[rcs.index("# Two remotes with a screen") : rcs.index("# USB Ethernet over")]
        self.assertIn("# Multiple remotes of one model", block)
        for path, to in (("/data/codex", "data/codex"), ("/var/run", "run"), ("/usr/bin/hal", "usr/bin/hal"),
                         ("/var/volatile", "var/volatile"),
                         ("/cache", "cache"), ("/proc/mounts", "proc/mounts")):
            block = block.replace(path, str(self.root / to))
        self.assertNotIn(" /data", block)
        stubs = f"""
md5sum() {{ case "$1" in
  */usr/bin/hal) echo "$HAL_MD5  $1" ;;
  */hal_remotes) echo "$REMOTES_MD5  $1" ;;
  */hal_multiremote) echo "$MULTI_MD5  $1" ;;
esac; }}
mount() {{ [ -n "${{MOUNT_FAILS:-}}" ] && return 1; echo "none {self.root}/usr/bin/hal unionfs rw 0 0 from=$3" >> {self.root}/proc/mounts; }}
pidof() {{ [ -z "${{HAL_DIED:-}}" ]; }}
sleep() {{ :; }}
"""
        self.script = stubs + block + "\nwait\n"

    def put(self, name: str, text: str) -> None:
        (self.root / "data/codex" / name).write_text(text)

    def get(self, name: str) -> str | None:
        path = self.root / name
        return path.read_text() if path.exists() else None

    def boot(self, **env: str) -> str:
        """One boot; returns which copy was bound ("" for the stock hal)."""
        (self.root / "proc/mounts").write_text("rootfs / rootfs rw 0 0\n")  # mounts and /var/run don't outlive a boot
        (self.root / "run/codex_hal_gates").unlink(missing_ok=True)
        full = {"HAL_MD5": self.STOCK, "REMOTES_MD5": self.remotes_md5, "MULTI_MD5": self.MULTI, "PATH": os.environ["PATH"], **env}
        # rcS sources rcS.local without -e; -u is ours, to catch a misspelt variable.
        done = subprocess.run([self.SHELL, "-u", "-c", self.script], env=full, capture_output=True, text=True, timeout=60)
        self.assertEqual((done.returncode, done.stderr), (0, ""), done.stdout)
        bound = [line.rsplit("from=", 1)[1] for line in self.get("proc/mounts").splitlines() if "from=" in line]
        self.assertLessEqual(len(bound), 1, "two copies bound over one another")
        return Path(bound[0]).name if bound else ""

    def test_nothing_configured_is_the_stock_hal(self):
        self.assertEqual(self.boot(), "")
        self.assertIsNone(self.get("run/codex_hal_gates"))
        self.assertIsNone(self.get("var/volatile/codex-init.log"))

    def test_each_setting(self):
        for setting, gates, after in (("1", "100", "1"), ("serial", "101", "serial"), ("once", "100", "0"), ("serial-once", "101", "0")):
            with self.subTest(setting=setting):
                self.put("bin/hal_remotes", "copy")
                self.put("two_screen.conf", setting + "\n")
                self.assertEqual(self.boot(), "hal_remotes")
                self.assertEqual(self.get("run/codex_hal_gates"), gates + "\n")
                self.assertEqual(self.get("data/codex/two_screen.conf").strip(), after)
                self.assertEqual(self.get("data/codex/hal_remotes.tries").strip(), "0")  # it stayed up
                self.assertIn(f"bound over {self.root}/usr/bin/hal (setting {setting}, gates {gates})", self.get("var/volatile/codex-init.log"))

    def test_once_then_any_boot_is_stock_and_the_copy_goes(self):
        self.put("bin/hal_remotes", "copy")
        self.put("two_screen.conf", "once\n")
        self.assertEqual(self.boot(), "hal_remotes")
        self.assertEqual(self.boot(), "")
        self.assertIsNone(self.get("data/codex/bin/hal_remotes"))
        self.assertIsNone(self.get("run/codex_hal_gates"))
        self.assertEqual(self.boot(), "")

    def test_with_multi_remote_on_one_copy_carries_both(self):
        self.put("bin/hal_remotes", "copy")
        self.put("bin/hal_multiremote", "copy")
        self.put("two_screen.conf", "1\n")
        self.put("multi_remote.conf", "1\n")
        self.assertEqual(self.boot(), "hal_remotes")
        self.assertEqual(self.get("run/codex_hal_gates"), "110\n")
        self.assertIsNotNone(self.get("data/codex/bin/hal_multiremote"))  # kept for when two-screen goes off
        self.assertNotIn("multi-remote hal", self.get("var/volatile/codex-init.log"))
        # two-screen off: the multi-remote copy takes over, with no gates file
        self.put("two_screen.conf", "0\n")
        self.assertEqual(self.boot(), "hal_multiremote")
        self.assertIsNone(self.get("run/codex_hal_gates"))
        self.assertIsNone(self.get("data/codex/bin/hal_remotes"))

    def test_multi_remote_alone_is_unchanged(self):
        self.put("bin/hal_multiremote", "copy")
        self.put("multi_remote.conf", "1\n")
        self.assertEqual(self.boot(), "hal_multiremote")
        self.assertIsNone(self.get("run/codex_hal_gates"))
        self.put("multi_remote.conf", "0\n")
        self.assertEqual(self.boot(), "")
        self.assertIsNone(self.get("data/codex/bin/hal_multiremote"))

    def test_fails_closed_on_any_other_build(self):
        for env in ({"HAL_MD5": "0" * 32}, {"REMOTES_MD5": "1" * 32}):
            with self.subTest(env=env):
                self.put("bin/hal_remotes", "copy")
                self.put("two_screen.conf", "1\n")
                self.assertEqual(self.boot(**env), "")
                self.assertIsNone(self.get("run/codex_hal_gates"))
                self.assertIn("skipped (unexpected hal build)", self.get("var/volatile/codex-init.log"))

    def test_garbage_setting_is_off(self):
        self.put("bin/hal_remotes", "copy")
        for text in ("", "2\n", "on\n", "1 1\n", "once more\n"):
            with self.subTest(text=text):
                self.put("bin/hal_remotes", "copy")
                self.put("two_screen.conf", text)
                self.assertEqual(self.boot(), "")
                self.assertIsNone(self.get("data/codex/bin/hal_remotes"))

    def test_three_boots_that_did_not_stay_up(self):
        self.put("bin/hal_remotes", "copy")
        self.put("two_screen.conf", "1\n")
        for n in (1, 2, 3):
            self.assertEqual(self.boot(HAL_DIED="1"), "hal_remotes")
            self.assertEqual(self.get("data/codex/hal_remotes.tries").strip(), str(n))
        self.assertEqual(self.boot(HAL_DIED="1"), "")  # left alone now
        self.assertEqual(self.boot(), "")
        self.assertIn("didn't stay up", self.get("var/volatile/codex-init.log"))
        self.assertEqual(self.get("data/codex/two_screen.conf"), "1\n")
        self.put("hal_remotes.tries", "0\n")  # what saving the setting again does
        self.assertEqual(self.boot(), "hal_remotes")
        self.assertEqual(self.get("data/codex/hal_remotes.tries").strip(), "0")
        # a count that isn't a number is no count
        self.put("hal_remotes.tries", "many\n")
        self.assertEqual(self.boot(), "hal_remotes")

    def test_mount_failure_leaves_no_gates(self):
        self.put("bin/hal_remotes", "copy")
        self.put("two_screen.conf", "1\n")
        self.assertEqual(self.boot(MOUNT_FAILS="1"), "")
        self.assertIsNone(self.get("run/codex_hal_gates"))
        self.assertIn("not bound", self.get("var/volatile/codex-init.log"))

    def test_usb_ethernet_binds_the_copy_with_a_fourth_gate(self):
        """#705: the copy answers wifi.status for the cable."""
        self.put("usb_eth.conf", "ENABLED=1\nWIFI_OFF=1\n")
        for two, multi, gates in (("", "0", "0001"), ("", "1", "0101"), ("1", "0", "1001"), ("serial", "1", "1111")):
            with self.subTest(two=two, multi=multi):
                self.put("bin/hal_remotes", "copy")
                self.put("bin/hal_multiremote", "copy")
                self.put("two_screen.conf", two + "\n")
                self.put("multi_remote.conf", multi + "\n")
                self.assertEqual(self.boot(), "hal_remotes")
                self.assertEqual(self.get("run/codex_hal_gates"), gates + "\n")
                self.assertEqual(self.get("data/codex/hal_remotes.tries").strip(), "0")

    def test_usb_ethernet_off_is_stock_and_the_copy_goes(self):
        self.put("bin/hal_remotes", "copy")
        self.put("usb_eth.conf", "ENABLED=0\n")
        self.assertEqual(self.boot(), "")
        self.assertIsNone(self.get("run/codex_hal_gates"))
        self.assertIsNone(self.get("data/codex/bin/hal_remotes"))

    def test_usb_ethernet_without_the_copy_is_stock(self):
        self.put("usb_eth.conf", "ENABLED=1\n")
        self.assertEqual(self.boot(), "")
        self.assertIsNone(self.get("run/codex_hal_gates"))

    def test_usb_ethernet_fails_closed_and_stops_after_three_boots(self):
        self.put("bin/hal_remotes", "copy")
        self.put("usb_eth.conf", "ENABLED=1\n")
        for env in ({"HAL_MD5": "0" * 32}, {"REMOTES_MD5": "1" * 32}):
            self.assertEqual(self.boot(**env), "")
        for _ in range(3):
            self.assertEqual(self.boot(HAL_DIED="1"), "hal_remotes")
        self.assertEqual(self.boot(), "")
        self.assertIsNone(self.get("run/codex_hal_gates"))

    def test_the_copy_before_wifi_status_still_binds(self):
        """Updating rcS.local alone must not stop two-screen."""
        self.put("bin/hal_remotes", "copy")
        self.put("two_screen.conf", "1\n")
        self.assertEqual(self.boot(REMOTES_MD5="904560dfaa3dc84a175524c2a80ec240"), "hal_remotes")
        self.assertEqual(self.get("run/codex_hal_gates"), "100\n")

    # rcS.local builds the copy for USB Ethernet (codex_usbeth hal-copy). In
    # these a file's second line is its MD5, and "-h" runs it.
    OLD = "904560dfaa3dc84a175524c2a80ec240"
    NEW_LOG, FAIL_LOG = "hal copy for USB Ethernet built", "hal copy for USB Ethernet not built"

    @staticmethod
    def hal(md5: str, usage: str = "Usage: hal") -> str:
        return f"#!/bin/sh\n#md5 {md5}\necho '{usage}'\nexit 1\n"

    def put_exe(self, name: str, text: str) -> None:
        self.put(name, text)
        (self.root / "data/codex" / name).chmod(0o755)

    def put_builder(self, body: str) -> None:
        self.put_exe("bin/codex_usbeth", f'#!/bin/sh\necho "$1 $2" >> "{self.root}/builds"\n{body}\n')

    def setup_build(self, *, copy: str = "", two: str = "", multi: str = "0", eth: str = "1", stock: str = "") -> None:
        for name in ("bin/hal_remotes", "bin/hal_remotes.codex-new", "bin/codex_usbeth", "hal_remotes.tries"):
            (self.root / "data/codex" / name).unlink(missing_ok=True)
        for name in ("builds", "var/volatile/codex-init.log"):
            (self.root / name).unlink(missing_ok=True)
        (self.root / "usr/bin/hal").write_text(self.hal(stock or self.STOCK))
        if copy:
            self.put_exe("bin/hal_remotes", self.hal(copy))
        self.put_exe("bin/hal_multiremote", self.hal(self.MULTI))
        self.put("two_screen.conf", two + "\n")
        self.put("multi_remote.conf", multi + "\n")
        self.put("usb_eth.conf", f"ENABLED={eth}\n")
        self.put_builder(f"cat > \"$3\" <<'EOF'\n{self.hal(self.remotes_md5)}EOF\nchmod 755 \"$3\"")

    def boot_build(self, **env: str) -> tuple[str, str | None, str | None]:
        """One boot: (the copy bound, its MD5 on flash, the gates)."""
        script = self.script
        by_content = 'md5sum() { [ -f "$1" ] && echo "$(sed -n "s/^#md5 //p" "$1")  $1"; }\n'
        self.script = script.replace("\nmount() {", "\n" + by_content + "mount() {", 1)
        try:
            bound = self.boot(**env)
        finally:
            self.script = script
        self.assertIsNone(self.get("data/codex/bin/hal_remotes.codex-new"))
        copy = self.get("data/codex/bin/hal_remotes")
        return bound, copy and copy.split("#md5 ")[-1].split("\n")[0], self.get("run/codex_hal_gates")

    def test_usb_ethernet_builds_a_missing_or_older_copy(self):
        for name, setup, gates in (
            ("no copy", {}, "0001\n"),
            ("old copy, two-screen", {"copy": self.OLD, "two": "1"}, "1001\n"),
            ("old copy alone", {"copy": self.OLD}, "0001\n"),
            ("multi-remote", {"multi": "1"}, "0101\n"),
            ("truncated copy", {"copy": "2" * 32}, "0001\n"),
        ):
            with self.subTest(name):
                self.setup_build(**setup)
                self.put("bin/hal_remotes.codex-new", "left by a power cut")
                self.assertEqual(self.boot_build(), ("hal_remotes", self.remotes_md5, gates))
                self.assertIn(self.NEW_LOG, self.get("var/volatile/codex-init.log"))
                for _ in range(2):  # built once: later boots only check it
                    self.assertEqual(self.boot_build(), ("hal_remotes", self.remotes_md5, gates))
                self.assertEqual(self.get("builds"), f"hal-copy {self.root}/usr/bin/hal\n")

    def test_the_copy_is_not_built_without_usb_ethernet_or_the_stock_hal(self):
        self.setup_build(copy=self.OLD, two="1", eth="0")
        self.assertEqual(self.boot_build(), ("hal_remotes", self.OLD, "100\n"))
        self.setup_build(stock="0" * 32)
        self.assertEqual(self.boot_build(), ("", None, None))
        self.setup_build(copy=self.OLD, two="1", stock="0" * 32)
        self.assertEqual(self.boot_build(), ("", self.OLD, None))
        self.assertIsNone(self.get("builds"))

    def test_a_failed_build_leaves_what_was_there(self):
        wont_load = self.hal(self.remotes_md5, "Segmentation fault")
        for name, body, why in (
            ("junk", 'echo junk > "$3"', "it failed its checks"),
            ("won't load", f"cat > \"$3\" <<'EOF'\n{wont_load}EOF\nchmod 755 \"$3\"", "it failed its checks"),
            ("killed while writing", 'echo half > "$3"; exit 137', ""),
            ("low flash", 'echo "106 KB of flash free, 483 KB needed" >&2; exit 1', "106 KB of flash free, 483 KB needed"),
            ("older codex_usbeth", "echo \"codex_usbeth: unknown subcommand '$1'\" >&2; exit 2", "unknown subcommand 'hal-copy'"),
            ("no codex_usbeth", None, ""),
        ):
            for copy, two, want in (("", "", ("", None, None)), (self.OLD, "1", ("hal_remotes", self.OLD, "1001\n"))):
                with self.subTest(name, copy=copy):
                    self.setup_build(copy=copy, two=two)
                    self.put_builder(body or "")
                    if body is None:
                        (self.root / "data/codex/bin/codex_usbeth").unlink()
                    self.assertEqual(self.boot_build(), want)
                    log = self.get("var/volatile/codex-init.log")
                    self.assertIn(self.FAIL_LOG, log)
                    self.assertIn(why, log)

    def test_building_the_copy_does_not_reset_the_boot_counter(self):
        self.setup_build(copy=self.OLD, two="1")
        self.put("hal_remotes.tries", "3\n")
        self.assertEqual(self.boot_build(), ("", self.remotes_md5, None))
        self.assertEqual(self.get("data/codex/hal_remotes.tries"), "3\n")

    def test_the_copy_stays_while_it_is_all_that_carries_multi_remote(self):
        """USB Ethernet switched off after multi-remote went on inside the copy."""
        self.put("bin/hal_remotes", "copy")
        self.put("multi_remote.conf", "1\n")
        self.put("usb_eth.conf", "ENABLED=0\n")
        self.assertEqual(self.boot(), "hal_remotes")
        self.assertEqual(self.get("run/codex_hal_gates"), "010\n")
        self.put("bin/hal_multiremote", "copy")
        self.assertEqual(self.boot(), "hal_multiremote")
        self.assertIsNone(self.get("data/codex/bin/hal_remotes"))


@unittest.skipUnless(os.path.exists("/bin/dash"), "no /bin/dash")
class RcsLocalHalBootDash(RcsLocalHalBoot):
    """The same, under dash: nearer the hub's BusyBox ash than bash is."""

    SHELL = "/bin/dash"


def relocate_hub_script(text: str, root: Path) -> str:
    """Relocate absolute hub paths in a shell script to a scratch root while
    preserving the #!/bin/sh shebang and /dev/null."""
    lines = text.splitlines(keepends=True)
    shebang = ""
    if lines and lines[0].startswith("#!"):
        shebang = lines.pop(0)
    body = "".join(lines)
    # Protect /dev/null first so /dev replacement doesn't touch it.
    sentinel = "__CODEX_DEV_NULL__"
    body = body.replace("/dev/null", sentinel)
    prefixes = (
        "/data/codex-backups",
        "/data/codexmqtt",
        "/data/codex",
        "/data/luaworks",
        "/data",
        "/etc",
        "/var",
        "/usr",
        "/sbin",
        "/cache",
        "/proc",
        "/sys",
        "/lib",
        "/pkg",
        "/opt",
        "/home",
        "/tmp",
        "/dev",
    )
    # Also a ${VAR:-/path} default (offline_egress_guard.sh's GUARD_* paths).
    pattern = re.compile(r"(?:(?<=:-)|(?<![A-Za-z0-9_.-]))(" + "|".join(re.escape(p) for p in prefixes) + r")(?=/|[\s\"';)&|}]|$)")
    body = pattern.sub(lambda m: str(root) + m.group(1), body)
    body = body.replace(sentinel, "/dev/null")
    return shebang + body


class SingleStateBootAndDefenseInDepth(unittest.TestCase):
    """[SHELL/LUA/STATIC] /etc/melodious-off gates rcS.local + init.sh and
    every payload script and Lua plugin."""

    def test_every_payload_script_and_plugin_references_melodious_off(self):
        scripts_dir = INST.PAYLOAD / "scripts"
        checked = []
        for path in sorted(scripts_dir.iterdir()):
            if path.name in ("dropbear", "dropbearkey") or not path.is_file():
                continue
            checked.append(path)
            self.assertIn(
                "/etc/melodious-off",
                path.read_text(encoding="utf-8"),
                f"{path.relative_to(REPO_ROOT)} must check /etc/melodious-off",
            )
        for sub in ("activity", "mqtt"):
            for path in sorted((INST.PAYLOAD / sub).glob("*.lua")):
                checked.append(path)
                self.assertIn(
                    "/etc/melodious-off",
                    path.read_text(encoding="utf-8"),
                    f"{path.relative_to(REPO_ROOT)} must check /etc/melodious-off",
                )
        self.assertGreaterEqual(len(checked), 9)

    def _make_boot_root(self) -> Path:
        root = Path(tempfile.mkdtemp(prefix="rcs-full-"))
        self.addCleanup(shutil.rmtree, root, True)
        for d in (
            "bin", "sbin", "usr/bin", "usr/sbin", "etc/init.d", "etc/dropbear",
            "data/codex/bin", "cache", "proc/sys/vm", "sys/class/input/input0",
            "sys/class/net/ath0", "lib/firmware", "lib/modules/2.6.31-g89d565c",
            "var/run", "var/volatile", "tmp", "dev",
        ):
            (root / d).mkdir(parents=True, exist_ok=True)

        (root / "sys/class/input/input0/tde").write_text("1 0x0\n")
        (root / "sys/class/net/ath0/address").write_text("00:04:20:aa:bb:cc\n")
        (root / "etc/tdeinfo").write_text("5\n")
        (root / "etc/modules.wlan").write_text("adf\nath_hal\n")
        (root / "etc/wpa_supplicant.conf").write_text('network={\n\tssid="Home"\n}\n')
        (root / "etc/hosts").write_text(
            "127.0.0.1\tlocalhost\n127.0.0.1\tping.myharmony.com\t# codex: Harmony Touch sync probe\n"
        )
        (root / "proc/mounts").write_text("rootfs / rootfs rw 0 0\n")
        (root / "proc/mtd").write_text('dev: size erasesize name\nmtd6: 00010000 00010000 "mfg"\n')
        (root / "dev/mtd6").write_text("hw_ver\n\n\n\n00.40\n")
        (root / "lib/firmware/csr8811-a08-pb1.psr").write_text("// pskeys\n")
        (root / "lib/firmware/csr8811-a08.psr").write_text("// pskeys\n")
        (root / "usr/bin/hal").write_text("stock-hal")

        # Enable every Melodious boot feature at once.
        (root / "data/codex/hub_id").write_text("1234\n")
        (root / "data/codex/cloud_blocker.conf").write_text("1\n")
        (root / "data/codex/two_screen.conf").write_text("1\n")
        (root / "data/codex/multi_remote.conf").write_text("1\n")
        (root / "data/codex/usb_eth.conf").write_text("ENABLED=1\n")
        (root / "data/codex/bin/hal_remotes").write_text("remotes-hal")
        (root / "data/codex/bin/hal_multiremote").write_text("multi-hal")

        inv_log = root / "codex_invocations.log"
        sys_log = root / "sys_calls.log"
        mount_log = root / "mounts.log"

        # Real init.sh relocated, plus a tracker line right after #!/bin/sh so any
        # invocation of init.sh itself is recorded before init.sh's own guard.
        real_init = relocate_hub_script((INST.PAYLOAD / "scripts/init.sh").read_text(encoding="utf-8"), root)
        init_lines = [
            f'PATH="{root}/data/codex/bin:{root}/bin:{root}/sbin:{root}/usr/bin:{root}/usr/sbin:/usr/bin:/bin"\n'
            if line.startswith("PATH=") else line
            for line in real_init.splitlines(keepends=True)
        ]
        tracked_init = (
            init_lines[0]
            + f'echo "init.sh $*" >> "{inv_log}"\n'
            + "".join(init_lines[1:])
        )
        init_path = root / "data/codex/init.sh"
        init_path.write_text(tracked_init, encoding="utf-8")
        init_path.chmod(0o755)

        # Every other /data/codex executable records any invocation.
        for rel in (
            "recovery_ap.sh", "usb_eth_service.sh", "offline_egress_guard.sh",
            "bin/codex_webui", "bin/codex_bt_pair_agent",
            "bin/codex_bthid_keyboard", "bin/codex_hbus", "bin/dropbear",
        ):
            target = root / "data/codex" / rel
            target.write_text(f'#!/bin/sh\necho "{rel} $*" >> "{inv_log}"\nexit 0\n')
            target.chmod(0o755)

        # Shimmed system commands called by rcS.local.
        shims = {
            "sbin/insmod": f'#!/bin/sh\necho "insmod $*" >> "{sys_log}"\n',
            "sbin/wlanconfig": f'#!/bin/sh\necho "wlanconfig $*" >> "{sys_log}"\n',
            "usr/sbin/wpa_supplicant": f'#!/bin/sh\necho "wpa_supplicant $*" >> "{sys_log}"\n',
            "usr/bin/netmonitor": f'#!/bin/sh\necho "netmonitor $*" >> "{sys_log}"\n',
            "usr/sbin/bccmd": (
                f'#!/bin/sh\necho "bccmd $*" >> "{sys_log}"\n'
                'if [ "$3" = "buildname" ]; then echo "CSR8811 A08"; fi\n'
            ),
            "usr/sbin/hciattach": f'#!/bin/sh\necho "hciattach $*" >> "{sys_log}"\n',
            "usr/sbin/dropbear": f'#!/bin/sh\necho "dropbear $*" >> "{sys_log}"\n',
            "bin/ifup": f'#!/bin/sh\necho "ifup $*" >> "{sys_log}"\n',
            "bin/ps": "#!/bin/sh\nexit 0\n",
            "bin/reboot": f'#!/bin/sh\necho "reboot $*" >> "{sys_log}"\n',
            "bin/mount": (
                f'#!/bin/sh\necho "mount $*" >> "{mount_log}"\n'
                f'echo "none {root}/usr/bin/hal unionfs rw 0 0" >> "{root}/proc/mounts"\n'
            ),
        }
        for rel, content in shims.items():
            p = root / rel
            p.write_text(content)
            p.chmod(0o755)

        real_rcs = relocate_hub_script((INST.PAYLOAD / "scripts/rcS.local").read_text(encoding="utf-8"), root)
        (root / "etc/init.d/rcS.local").write_text(real_rcs, encoding="utf-8")
        (root / "etc/init.d/rcS.local").chmod(0o755)
        return root

    def _run_rcs_local(self, root: Path, wait_bg: bool = True, expect_invocation: str | None = None) -> subprocess.CompletedProcess[str]:
        remotes_md5 = json.loads(INST.HAL_REMOTES_PATCH_FILE.read_text(encoding="utf-8"))["patched_md5"]
        stock_md5 = "a3fdd823440c43f36e235fe51c45f008"
        multi_md5 = "cafdd7930309c7d74a6a41a87642f0c1"
        out_log = root / "rcs_stdout.log"
        # wait_bg=False: init.sh runs in the background and a plain `wait`
        # would also wait its `sleep 70` subshell, so Python polls for its
        # completion line below under a generous deadline. A fixed iteration
        # count expires under load while the background init is still working.
        wait_line = "wait" if wait_bg else "true"
        wrapper = f"""
exec >"{out_log}" 2>&1
load_modules() {{
  while read module args; do
    case "$module" in \\#*|"") continue ;; esac
    "{root}/sbin/insmod" "{root}/lib/modules/2.6.31-g89d565c/${{module}}.ko" $args
  done < "$1"
}}
uname() {{ echo "2.6.31-g89d565c"; }}
md5sum() {{
  case "$1" in
    */usr/bin/hal) echo "{stock_md5}  $1" ;;
    */hal_remotes) echo "{remotes_md5}  $1" ;;
    */hal_multiremote) echo "{multi_md5}  $1" ;;
  esac
}}
pidof() {{ return 0; }}
sleep() {{ :; }}
run_rcs() {{ . "{root}/etc/init.d/rcS.local"; }}
run_rcs
{wait_line}
"""
        env = {"PATH": f"{root}/bin:{root}/sbin:{root}/usr/bin:{root}/usr/sbin:" + os.environ["PATH"]}
        # start_new_session so any daemon spawned in the ON control case can be reaped cleanly.
        proc = subprocess.Popen(["/bin/sh", "-c", wrapper], env=env, start_new_session=True)
        try:
            if wait_bg:
                rc = proc.wait(timeout=60)
            else:
                init_log = root / "var/volatile/codex-init.log"
                inv_log = root / "codex_invocations.log"
                deadline = time.monotonic() + 60
                done_found = False
                while time.monotonic() < deadline:
                    # "codex init done" alone is not enough: daemons init.sh
                    # spawned in the background record their invocation when
                    # they get scheduled, which can lag the done line (and
                    # the killpg below would then kill them first).
                    if (init_log.exists() and "codex init done" in init_log.read_text(errors="replace")
                            and (expect_invocation is None
                                 or (inv_log.exists() and expect_invocation in inv_log.read_text(errors="replace")))):
                        done_found = True
                        break
                    time.sleep(0.05)
                rc = 0 if done_found else 124
        finally:
            try:
                import signal
                os.killpg(proc.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
        out = out_log.read_text() if out_log.exists() else ""
        return subprocess.CompletedProcess(["/bin/sh"], rc, out, "")

    @POSIX_HUB_SHELL
    def test_real_rcs_local_with_melodious_off_invokes_zero_codex_and_zero_bind_mounts(self):
        root = self._make_boot_root()
        (root / "etc/melodious-off").write_text("off 20261111-120000\n")
        done = self._run_rcs_local(root)
        self.assertEqual(done.returncode, 0, done.stderr or done.stdout)

        invocations = (root / "codex_invocations.log").read_text() if (root / "codex_invocations.log").exists() else ""
        mounts = (root / "mounts.log").read_text() if (root / "mounts.log").exists() else ""
        self.assertEqual(invocations, "", f"expected zero /data/codex/* invocations, got: {invocations!r}")
        self.assertEqual(mounts, "", f"expected zero mount -o bind calls, got: {mounts!r}")

        # Touch sync probe removed atomically from /etc/hosts; stock entries kept.
        hosts = (root / "etc/hosts").read_text()
        self.assertIn("127.0.0.1\tlocalhost", hosts)
        self.assertNotIn("ping.myharmony.com", hosts)
        self.assertFalse((root / "etc/hosts.codex-new").exists())

        # Stock Wi-Fi and Bluetooth boot steps still ran.
        sys_calls = (root / "sys_calls.log").read_text()
        for expected in ("wlanconfig ath0", "wpa_supplicant", "netmonitor", "bccmd -t bcsp psload", "hciattach ttyS0"):
            self.assertIn(expected, sys_calls)

        # Saved Melodious configs and hal copies stay untouched for --turn-on.
        self.assertEqual((root / "data/codex/two_screen.conf").read_text(), "1\n")
        self.assertEqual((root / "data/codex/multi_remote.conf").read_text(), "1\n")
        self.assertEqual((root / "data/codex/usb_eth.conf").read_text(), "ENABLED=1\n")
        self.assertTrue((root / "data/codex/bin/hal_remotes").exists())
        self.assertTrue((root / "data/codex/bin/hal_multiremote").exists())
        self.assertIn("melodious off", (root / "var/volatile/codex-init.log").read_text())

        # Direct init.sh invocation also exits 0 immediately while marker exists.
        direct = subprocess.run(["/bin/sh", str(root / "data/codex/init.sh")], capture_output=True, text=True, timeout=60)
        self.assertEqual(direct.returncode, 0)
        inv_after = (root / "codex_invocations.log").read_text().splitlines()
        self.assertEqual(inv_after, ["init.sh "], "init.sh must exit before spawning any daemon")

        # Control check: unlink /etc/melodious-off -> TDE=1 runs recovery_ap.sh boot-tde;
        # TDE=0 binds hal_remotes, starts usb_eth_service.sh and init.sh.
        (root / "codex_invocations.log").unlink()
        (root / "etc/melodious-off").unlink()
        done_tde = self._run_rcs_local(root)
        self.assertEqual(done_tde.returncode, 0)
        self.assertIn("recovery_ap.sh boot-tde", (root / "codex_invocations.log").read_text())

        (root / "codex_invocations.log").unlink()
        (root / "sys/class/input/input0/tde").write_text("0 0x0\n")
        done_on = self._run_rcs_local(root, wait_bg=False, expect_invocation="bin/codex_webui 8080")
        self.assertEqual(done_on.returncode, 0)
        self.assertIn("mount -o bind", (root / "mounts.log").read_text())
        inv_on = (root / "codex_invocations.log").read_text()
        self.assertIn("usb_eth_service.sh start", inv_on)
        self.assertIn("init.sh ", inv_on)
        self.assertIn("bin/codex_webui 8080", inv_on, done_on.stdout + "\nLOG:\n" + (root / "var/volatile/codex-init.log").read_text())

    @POSIX_HUB_SHELL
    def test_defense_in_depth_scripts_and_lua_plugins_honor_melodious_off(self):
        root = Path(tempfile.mkdtemp(prefix="did-off-"))
        self.addCleanup(shutil.rmtree, root, True)
        for d in ("etc", "data/codex/bin", "var/volatile", "var/run", "cache", "bin"):
            (root / d).mkdir(parents=True, exist_ok=True)
        (root / "etc/melodious-off").write_text("off\n")
        (root / "data/codex/cloud_blocker.conf").write_text("1\n")
        (root / "var/volatile/codex-default-gateway").write_text("192.0.2.1\n")

        # 1. offline_egress_guard.sh: restores WAN default route when marker exists, even with cloud_blocker.conf=1.
        route_log = root / "route.log"
        route_shim = root / "bin/route"
        route_shim.write_text(
            '#!/bin/sh\n'
            'if [ "$1" = "-n" ]; then\n'
            '  echo "Destination Gateway Genmask Flags Metric Ref Use Iface"\n'
            '  echo "10.0.0.0 192.0.2.1 255.0.0.0 UG 0 0 0 ath0"\n'
            '  echo "224.0.0.0 0.0.0.0 240.0.0.0 U 0 0 0 ath0"\n'
            '  exit 0\n'
            'fi\n'
            f'echo "route $*" >> "{route_log}"\n'
        )
        route_shim.chmod(0o755)
        egress = root / "egress.sh"
        egress_lines = relocate_hub_script(
            (INST.PAYLOAD / "scripts/offline_egress_guard.sh").read_text(encoding="utf-8"), root
        ).splitlines(keepends=True)
        egress_text = "".join(
            f'PATH="{root}/bin:"$PATH\n' if line.startswith("PATH=") else line
            for line in egress_lines
        )
        egress.write_text(egress_text)
        egress.chmod(0o755)
        res = subprocess.run(["/bin/sh", str(egress)], capture_output=True, text=True, timeout=60)
        self.assertEqual(res.returncode, 0, res.stderr)
        routes = route_log.read_text()
        self.assertIn("route add default gw 192.0.2.1 dev ath0", routes)
        self.assertIn("route del -net 10.0.0.0 netmask 255.0.0.0 gw 192.0.2.1", routes)

        # 2. recovery_ap.sh (monitor + boot-tde) exits 0 without spawning.
        spawn_log = root / "spawn.log"
        for name in ("codex_dhcpd", "codex_portal"):
            b = root / "data/codex/bin" / name
            b.write_text(f'#!/bin/sh\necho "{name}" >> "{spawn_log}"\n')
            b.chmod(0o755)

        rec = root / "rec.sh"
        rec.write_text(relocate_hub_script((INST.PAYLOAD / "scripts/recovery_ap.sh").read_text(encoding="utf-8"), root))
        rec.chmod(0o755)
        for mode in ("monitor", "boot-tde"):
            self.assertEqual(subprocess.run(["/bin/sh", str(rec), mode], timeout=30).returncode, 0)
        self.assertFalse(spawn_log.exists())

        # 3. codexactivity.lua and codexmqtt.lua: discover() returns {} and spawns 0 tasks when off.
        if shutil.which("luajit"):
            lua_check = f"""
local tasks = {{}}
local noop = function() return nil end
local anything
anything = function() return setmetatable({{}}, {{ __index = function() return noop end }}) end
local realOpen = io.open
io.open = function(p, m)
  if p == "/etc/melodious-off" then return {{ read = function() return "off" end, close = noop }} end
  return realOpen(p, m)
end
package.preload["system"] = function()
  return {{ addTask = function(n) tasks[#tasks + 1] = n return n end, sleep = noop, safeCall = pcall,
            taskStatus = function() return "dead" end }}
end
package.preload["json"] = function() return {{ encode = noop, decode = noop, null = {{}} }} end
package.preload["log"] = function() return {{ logger = function() return anything() end }} end
package.preload["socket"] = function() return anything() end
for _, m in ipairs({{
  "tasks.harmonywebservices.core.resourcemanager",
  "tasks.connectserver.core.utils",
  "tasks.connectserver.core.engine",
  "tasks.harmonywebservices.core.session",
}}) do package.preload[m] = function() return anything() end end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return {{ instance = function() return {{}} end }}
end
package.path = "{INST.PAYLOAD}/activity/?.lua;{INST.PAYLOAD}/mqtt/?.lua;" .. package.path
local act = require("codexactivity")
local mqtt = require("codexmqtt")
local g1 = act:discover()
local g2 = mqtt:discover()
act:monitor()
mqtt:monitor()
assert(type(g1) == "table" and next(g1) == nil, "codexactivity discover not empty")
assert(type(g2) == "table" and next(g2) == nil, "codexmqtt discover not empty")
assert(#tasks == 0, "tasks spawned: " .. table.concat(tasks, ","))
print("LUA_PLUGINS_OFF_OK")
"""
            lua_res = subprocess.run(["luajit", "-e", lua_check], capture_output=True, text=True, timeout=60)
            self.assertEqual(lua_res.returncode, 0, lua_res.stderr or lua_res.stdout)
            self.assertIn("LUA_PLUGINS_OFF_OK", lua_res.stdout)


RF_INFO_TWO_SCREEN = (
    '{"id":1,"data":{"EquadID":"34827","Devices":['
    '{"EquadID":"16417","SkinId":"97","DeviceIndex":"1","RFID":"1"},'
    '{"EquadID":"16417","SkinId":"97","DeviceIndex":"2","RFID":"2"}'
    '],"DeviceCount":2},"code":200}'
)
CLOUD_PREFS_JSON = (
    '{"accountId":"998877","authToken":"fake-cloud-token-xyz","mode":3,'
    '"remoteId":1234,"discoveryServerUri":"https://svcs.myharmony.com/Discovery/Discovery.svc"}\n'
)
LOCAL_PREFS_JSON = (
    '{\n  "accountId": "hub2-local",\n  "authToken": "local",\n  "mode": 3,\n  "remoteId": 1234\n}\n'
)


class SingleStateTurnOffTree:
    """Fake hub filesystem on disk for testing TURN_OFF_SCRIPT + real rcS.local
    + install_webui.py (--turn-off, --turn-on, and normal-run refusal)."""

    STOCK_HAL_MD5 = "a3fdd823440c43f36e235fe51c45f008"

    def __init__(self) -> None:
        self.dir = Path(tempfile.mkdtemp(prefix="ss-turnoff-"))
        self.root = self.dir / "root"
        self.bin_shims = self.dir / "shims"
        self.bin_shims.mkdir(parents=True)
        self.calls_log = self.dir / "shim_calls.log"
        self.rf_reply = RF_INFO_ONE_SMART
        self.hal_loads = True
        self.wifi_ip = "192.0.2.10"
        self.wired_ip = ""
        self.wpa_disconnected = False
        self.boot_counter = 1
        self.reboot_noops = False
        self.post_boot_override: dict[str, object] = {}
        self._build_root()

    def close(self) -> None:
        for dirpath, _dirs, _files in os.walk(self.dir):
            try:
                os.chmod(dirpath, 0o755)
            except OSError:
                pass
        shutil.rmtree(self.dir, ignore_errors=True)

    def put(self, path: str, data: bytes | str, mode: int = 0o644) -> Path:
        raw = data.encode("utf-8") if isinstance(data, str) else data
        target = self.root / path.lstrip("/")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(raw)
        target.chmod(mode)
        return target

    def read(self, path: str) -> bytes:
        return (self.root / path.lstrip("/")).read_bytes()

    def exists(self, path: str) -> bool:
        return os.path.lexists(self.root / path.lstrip("/"))

    def mode(self, path: str) -> int:
        return (self.root / path.lstrip("/")).stat().st_mode & 0o777

    def snapshot(self) -> dict[str, tuple[bytes, int]]:
        out: dict[str, tuple[bytes, int]] = {}
        for dirpath, _dirs, files in os.walk(self.root):
            for name in files:
                full = Path(dirpath) / name
                rel = "/" + str(full.relative_to(self.root))
                if rel.startswith(("/proc/", "/sys/", "/tmp/")):
                    continue
                out[rel] = (full.read_bytes(), full.stat().st_mode & 0o777)
        return out

    def _write_shims(self) -> None:
        state_file = self.dir / "shim_state.json"
        self._sync_shim_state()

        (self.bin_shims / "ifconfig").write_text(
            f'''#!/usr/bin/env python3
import json, sys
s = json.loads(open({str(state_file)!r}).read())
arg = sys.argv[1] if len(sys.argv) > 1 else ""
if arg in ("", "ath0"):
    print("ath0      Link encap:Ethernet  HWaddr 00:04:20:AA:BB:CC")
    if s.get("wifi_ip"):
        print(f"          inet addr:{{s['wifi_ip']}}  Bcast:192.0.2.255  Mask:255.255.255.0")
if arg == "" and s.get("wired_ip"):
    print("eth2      Link encap:Ethernet  HWaddr 00:E0:4C:11:22:33")
    print(f"          inet addr:{{s['wired_ip']}}  Bcast:192.0.2.255  Mask:255.255.255.0")
'''
        )
        (self.bin_shims / "ifconfig").chmod(0o755)

        (self.bin_shims / "wpa_cli").write_text(
            f'''#!/usr/bin/env python3
import json, sys
p = {str(state_file)!r}
s = json.loads(open(p).read())
with open({str(self.calls_log)!r}, "a") as f:
    f.write("wpa_cli " + " ".join(sys.argv[1:]) + "\\n")
cmd = sys.argv[-1] if len(sys.argv) > 1 else ""
if cmd == "status":
    st = "DISCONNECTED" if s.get("wpa_disconnected") else "COMPLETED"
    print(f"wpa_state={{st}}")
elif cmd == "reconnect":
    s["wpa_disconnected"] = False
    if s.get("wifi_ip_on_reconnect"):
        s["wifi_ip"] = s["wifi_ip_on_reconnect"]
    open(p, "w").write(json.dumps(s))
    print("OK")
'''
        )
        (self.bin_shims / "wpa_cli").chmod(0o755)

        (self.bin_shims / "route").write_text(
            f'''#!/usr/bin/env python3
import pathlib, sys
rf = pathlib.Path({str(self.root / "proc/codex_route")!r})
with open({str(self.calls_log)!r}, "a") as f:
    f.write("route " + " ".join(sys.argv[1:]) + "\\n")
args = sys.argv[1:]
if args == ["-n"]:
    print(rf.read_text() if rf.exists() else "")
elif len(args) >= 4 and args[:3] == ["add", "default", "gw"]:
    gw = args[3]
    lines = rf.read_text().splitlines() if rf.exists() else [
        "Destination Gateway Genmask Flags Metric Ref Use Iface"
    ]
    lines.append(f"0.0.0.0 {{gw}} 0.0.0.0 UG 0 0 0 ath0")
    rf.write_text("\\n".join(lines) + "\\n")
elif len(args) >= 2 and args[:2] == ["del", "default"]:
    if rf.exists():
        lines = [l for l in rf.read_text().splitlines() if not l.startswith("0.0.0.0 ")]
        rf.write_text("\\n".join(lines) + "\\n")
'''
        )
        (self.bin_shims / "route").chmod(0o755)

    def _sync_shim_state(self, wifi_ip_on_reconnect: str = "") -> None:
        state_file = self.dir / "shim_state.json"
        state_file.write_text(
            json.dumps(
                {
                    "wifi_ip": self.wifi_ip,
                    "wired_ip": self.wired_ip,
                    "wpa_disconnected": self.wpa_disconnected,
                    "wifi_ip_on_reconnect": wifi_ip_on_reconnect,
                }
            )
        )

    def _build_root(self) -> None:
        for d in (
            "etc/init.d", "etc/dropbear", "home/root/.ssh", "data/codex/bin",
            "data/luaworks/provision", "opt/luaworks/tasks/connectserver",
            "pkg/codexactivity", "pkg/codexmqtt", "pkg/heos", "var/run",
            "var/volatile", "cache", "proc/sys/kernel/random", "proc/sys/vm",
            "sys/class/input/input0", "sys/class/net/ath0", "lib/firmware",
            "lib/modules/2.6.31-g89d565c", "usr/bin", "usr/sbin", "sbin", "bin", "tmp", "dev",
        ):
            (self.root / d).mkdir(parents=True, exist_ok=True)

        # Current gate-aware Melodious files from the repo.
        for dest, mode, _kind, local in INST.GATE_SCRIPT_SPECS:
            self.put(dest, local.read_bytes(), int(mode, 8))
        self.put("/pkg/codexactivity/manifest.json", '{"plugin":"codexactivity"}\n')
        self.put("/pkg/codexmqtt/manifest.json", '{"plugin":"codexmqtt"}\n')
        self.put("/pkg/heos/heos.lua", "-- stock heos\n")

        # Relocate offline_egress_guard.sh paths so running it in apply updates self.root!
        reloc_egress = relocate_hub_script(
            (INST.PAYLOAD / "scripts/offline_egress_guard.sh").read_text(encoding="utf-8"), self.root
        )
        egress_lines = [
            f'PATH="{self.bin_shims}:"$PATH\n' if line.startswith("PATH=") else line
            for line in reloc_egress.splitlines(keepends=True)
        ]
        # Keep the literal /etc/melodious-off comment so bootstrap check sees it as gate-aware!
        egress_lines.insert(1, "# gate: /etc/melodious-off\n")
        self.put("/data/codex/offline_egress_guard.sh", "".join(egress_lines), 0o755)

        # SSH survival prerequisites.
        self.put(
            "/etc/init.d/rcS",
            "if [ -r /etc/tdeenable -a -x /usr/sbin/dropbear ]; then /usr/sbin/dropbear; fi\n",
            0o755,
        )
        self.put("/etc/tdeenable", "1\n")
        self.put("/usr/sbin/dropbear", '#!/bin/sh\nexec /data/codex/bin/dropbear -K 300 "$@"\n', 0o755)
        self.put("/usr/sbin/dropbearkey", '#!/bin/sh\nexec /data/codex/bin/dropbearkey "$@"\n', 0o755)
        self.put("/data/codex/bin/dropbear", "#!/bin/sh\nexit 0\n", 0o755)
        self.put("/data/codex/bin/dropbearkey", "#!/bin/sh\nexit 0\n", 0o755)
        self.put("/home/root/.ssh/authorized_keys", "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIFakeOwnerKey owner@local\n", 0o600)
        self.put("/etc/dropbear/dropbear_rsa_host_key", "fake-rsa-host-key-bytes\n", 0o600)

        # Wi-Fi + Logitech cloud provisioning + Melodious configs all active.
        self.put("/etc/wpa_supplicant.conf", 'ctrl_interface=/var/run/wpa_supplicant\nnetwork={\n\tssid="HomeWiFi"\n}\n')
        self.put("/data/luaworks/provision/preferences", CLOUD_PREFS_JSON)
        self.put("/data/codex/hub_id", "1234\n")
        self.put("/data/codex/cloud_blocker.conf", "1\n")
        self.put("/data/codex/two_screen.conf", "1\n")
        self.put("/data/codex/multi_remote.conf", "1\n")
        self.put("/data/codex/usb_eth.conf", "ENABLED=1\n")
        self.put("/data/codex/timezone.conf", "America/New_York\nEST5EDT,M3.2.0,M11.1.0\n")
        self.put("/data/codex/activity-restrictions.json", '{"activities":{}}\n')
        self.put(
            "/etc/hosts",
            "127.0.0.1\tlocalhost\n127.0.0.1\tping.myharmony.com\t# codex: Harmony Touch sync probe\n",
        )
        self.put("/var/volatile/codex-default-gateway", "192.0.2.1\n")

        # Stock and patched hal copies.
        self.put("/usr/bin/hal", fake_remotes_hal(), 0o755)
        self.put("/data/codex/bin/hal_multiremote", fake_patched_hal(), 0o755)
        self._refresh_hal_helpers()

        # Pre-reboot running Melodious state: bound hal, running daemons, blocked WAN route.
        self.put("/proc/mounts", "rootfs / rootfs rw 0 0\nnone /usr/bin/hal unionfs rw 0 0\n")
        self.put(
            "/proc/codex_ps",
            "  201 root /data/codex/bin/codex_webui 8080\n"
            "  202 root /bin/sh /data/codex/offline_egress_guard.sh monitor\n"
            "  203 root /bin/sh /data/codex/usb_eth_service.sh worker\n"
        )
        self.put("/var/run/codex-offline-egress.pid", "202\n")
        self.put("/var/run/codex-usb-eth-worker.pid", "203\n")
        self.put(
            "/proc/codex_route",
            "Destination Gateway Genmask Flags Metric Ref Use Iface\n"
            "192.0.2.0 0.0.0.0 255.255.255.0 U 0 0 0 ath0\n"
            "224.0.0.0 0.0.0.0 240.0.0.0 U 0 0 0 ath0\n",
        )
        self.put("/proc/sys/kernel/random/boot_id", "00000000-0000-4000-8000-000000000001\n")
        self.put("/proc/stat", "btime 1760000100\n")
        self.put("/proc/uptime", "540.20 500.00\n")
        self._write_shims()

    keep_hal_remotes = False  # leave data/codex/bin/hal_remotes to the test and the boot

    def _refresh_hal_helpers(self) -> None:
        ltcp = self.root / "data/codex/bin/codex_hal_ltcp"
        ltcp.write_text(f"#!/bin/sh\ncat <<'EOF'\n{self.rf_reply}\nEOF\n")
        ltcp.chmod(0o755)

        hal_rem = self.root / "data/codex/bin/hal_remotes"
        if self.keep_hal_remotes:
            return
        if self.hal_loads:
            # Executable script when invoked with -h, whose md5 we match via patch mock in tests.
            hal_rem.write_text('#!/bin/sh\nprintf "Usage: hal [-f] [-s]" >&2\nexit 1\n')
        else:
            hal_rem.write_text('#!/bin/sh\necho "Segmentation fault" >&2\nexit 139\n')
        hal_rem.chmod(0o755)

    def simulate_reboot(self) -> None:
        """Simulate a real hub reboot by resetting volatile state, advancing
        boot_id/btime/uptime, and running the relocated rcS.local under /bin/sh."""
        if self.reboot_noops:
            return
        self.boot_counter += 1
        self.put(
            "/proc/sys/kernel/random/boot_id",
            f"00000000-0000-4000-8000-{self.boot_counter:012d}\n",
        )
        self.put("/proc/stat", f"btime {1760000100 + self.boot_counter * 100}\n")
        self.put("/proc/uptime", "12.40 10.00\n")
        # Volatile /var/run and /proc/mounts reset across boot; /usr/bin/hal starts as stock.
        shutil.rmtree(self.root / "var/run", ignore_errors=True)
        (self.root / "var/run").mkdir(parents=True, exist_ok=True)
        self.put("/proc/mounts", "rootfs / rootfs rw 0 0\n")
        self.put("/usr/bin/hal", b"stock-hal-image", 0o755)
        self.put("/proc/codex_ps", "  101 root /usr/sbin/dropbear\n")
        self.put(
            "/proc/codex_route",
            "Destination Gateway Genmask Flags Metric Ref Use Iface\n"
            "0.0.0.0 192.0.2.1 0.0.0.0 UG 0 0 0 ath0\n",
        )

        # Execute the hub's installed /etc/init.d/rcS.local against self.root!
        for d in ("sys/class/input/input0", "sys/class/net/ath0", "lib/firmware", "dev", "sbin", "usr/sbin", "usr/bin", "bin"):
            (self.root / d).mkdir(parents=True, exist_ok=True)
        self.put("/sys/class/input/input0/tde", "0 0x0\n")
        self.put("/sys/class/net/ath0/address", "00:04:20:aa:bb:cc\n")
        self.put("/etc/modules.wlan", "")
        self.put("/proc/mtd", 'mtd6: 00010000 00010000 "mfg"\n')
        self.put("/dev/mtd6", "hw_ver\n\n\n\n00.40\n")
        self.put("/lib/firmware/csr8811-a08.psr", "// pskeys\n")
        self.put("/lib/firmware/csr8811-a08-pb1.psr", "// pskeys\n")

        installed_rcs = self.read("/etc/init.d/rcS.local").decode("utf-8")
        reloc_rcs = relocate_hub_script(installed_rcs, self.root)
        rcs_runner = self.dir / "boot_rcs.sh"
        real_remotes_md5 = json.loads(INST.HAL_REMOTES_PATCH_FILE.read_text(encoding="utf-8"))["patched_md5"]
        real_multi_md5 = json.loads(INST.HAL_PATCH_FILE.read_text(encoding="utf-8"))["patched_md5"]
        rcs_runner.write_text(
            f"""#!/bin/sh
load_modules() {{ :; }}
ifup() {{ :; }}
wlanconfig() {{ :; }}
wpa_supplicant() {{ :; }}
netmonitor() {{ :; }}
bccmd() {{ [ "${{3:-}}" = "buildname" ] && echo "CSR8811 A08" || true; }}
hciattach() {{ :; }}
pidof() {{ return 0; }}
sleep() {{ :; }}
md5sum() {{
  case "$1" in
    */usr/bin/hal) echo "{self.STOCK_HAL_MD5}  $1" ;;
    */hal_remotes | */hal_remotes.codex-new) [ -f "$1" ] && echo "{real_remotes_md5}  $1" ;;
    */hal_multiremote) echo "{real_multi_md5}  $1" ;;
  esac
}}
mount() {{
  echo "none /usr/bin/hal {self.root}/usr/bin/hal unionfs rw 0 0" >> "{self.root}/proc/mounts"
  cp "$3" "{self.root}/usr/bin/hal"
}}
"""
            + "\n".join(
                line
                for line in reloc_rcs.splitlines()
                if "/sbin/wlanconfig" not in line
                and "/usr/sbin/wpa_supplicant" not in line
                and "/usr/bin/netmonitor" not in line
                and "/usr/sbin/bccmd" not in line
                and "/usr/sbin/hciattach" not in line
            )
            + "\n",
            encoding="utf-8",
        )
        # Stub init.sh and usb_eth_service.sh during simulated boot to record daemon state in codex_ps
        orig_init = self.read("/data/codex/init.sh")
        orig_usb = self.read("/data/codex/usb_eth_service.sh")
        if b"/etc/melodious-off" in orig_init:
            boot_init = (
                f"#!/bin/sh\n[ -f '{self.root}/etc/melodious-off' ] && exit 0\n"
                f"echo '  301 root /data/codex/bin/codex_webui 8080' >> '{self.root}/proc/codex_ps'\n"
            ).encode()
        else:
            boot_init = (
                f"#!/bin/sh\necho '  301 root /data/codex/bin/codex_webui 8080' >> '{self.root}/proc/codex_ps'\n"
            ).encode()
        self.put("/data/codex/init.sh", boot_init, orig_init and self.mode("/data/codex/init.sh") or 0o755)
        self.put("/data/codex/usb_eth_service.sh", b"#!/bin/sh\nexit 0\n", 0o755)
        try:
            subprocess.run(["/bin/sh", str(rcs_runner)], check=True, capture_output=True, text=True, timeout=60)
        finally:
            self.put("/data/codex/init.sh", orig_init, 0o755)
            self.put("/data/codex/usb_eth_service.sh", orig_usb, 0o755)

        for k, v in self.post_boot_override.items():
            self.put(k, v)

    def run_turn_off_script(self, mode: str, *extra: str) -> tuple[int, str, str]:
        self._refresh_hal_helpers()
        script = self.dir / "turn_off.sh"
        script.write_text(INST.TURN_OFF_SCRIPT, encoding="utf-8")
        env = {
            **os.environ,
            "CODEX_OFF_ROOT": str(self.root),
            "CODEX_OFF_PATH": f"{self.bin_shims}:{os.environ['PATH']}",
            "CODEX_WIFI_WAIT": "1",
        }
        proc = subprocess.run(
            ["/bin/sh", str(script), mode, *extra],
            env=env,
            capture_output=True,
            text=True,
            timeout=60,
        )
        return proc.returncode, proc.stdout, proc.stderr


class SingleStateTurnOffOnFlow(unittest.TestCase):
    """[PYTHON + SHELL BEHAVIORAL] single-state /etc/melodious-off --turn-off,
    --turn-on, normal-install refusal, older-install bootstrap, preflight gates,
    and post-reboot verification."""

    def setUp(self):
        self.tree = SingleStateTurnOffTree()
        self.addCleanup(self.tree.close)
        self.key_file = self.tree.dir / "fake_key"
        self.key_file.write_text("fake-private-key\n")
        self.hosts_contacted: list[tuple[str, str]] = []
        self.ports_waited: list[tuple[str, int, str]] = []

        # Point INST.HAL_REMOTES_MD5 / HAL_MULTI_MD5 at our fake hal files on disk.
        self._saved_md5s = (INST.HAL_REMOTES_MD5, INST.HAL_MULTI_MD5)
        self.tree._refresh_hal_helpers()
        INST.HAL_REMOTES_MD5 = hashlib.md5(self.tree.read("/data/codex/bin/hal_remotes")).hexdigest()
        INST.HAL_MULTI_MD5 = hashlib.md5(self.tree.read("/data/codex/bin/hal_multiremote")).hexdigest()
        self.addCleanup(self._restore_md5s)

    def _restore_md5s(self):
        INST.HAL_REMOTES_MD5, INST.HAL_MULTI_MD5 = self._saved_md5s

    def run_cli(self, *argv: str, host: str = FAKE_HUB_HOST) -> tuple[int, str, str]:
        tree = self.tree
        uploaded = tree.dir / "uploaded_turn_off.sh"
        hosts_contacted = self.hosts_contacted
        ports_waited = self.ports_waited
        # Also wire a FakeHub synced with tree.root for bootstrap staging/handoff commands!
        fake_hub = FakeHub()
        for rel, (data, fmode) in tree.snapshot().items():
            fake_hub.fs[rel] = {"data": data, "mode": f"{fmode:o}"}

        def fake_rrc(self_inst, command, input_bytes=None, timeout=90):
            c = command.strip()
            hosts_contacted.append((self_inst.args.hub_host, c))
            if c == "id; uname -a":
                return 0, "uid=0(root) gid=0(root)\n", ""
            if c == INST.MELODIOUS_OFF_CHECK_CMD:
                is_off = tree.exists(INST.MELODIOUS_OFF_MARKER) or tree.exists(INST.LEGACY_MELODIOUS_OFF_MARKER)
                return 0, "off\n" if is_off else "", ""
            if c == f"cat > {INST.TURN_OFF_SCRIPT_PATH}":
                uploaded.write_bytes(input_bytes or b"")
                return 0, "", ""
            if c.startswith(f"sh {INST.TURN_OFF_SCRIPT_PATH} "):
                parts = shlex.split(c)[2:]
                return tree.run_turn_off_script(*parts)
            if c == f"rm -f {INST.TURN_OFF_SCRIPT_PATH}":
                uploaded.unlink(missing_ok=True)
                return 0, "", ""
            if c.startswith("(/bin/sleep 2;"):
                tree.simulate_reboot()
                return 0, "rebooting\n", ""
            # Bootstrap commands delegate to FakeHub and mirror persistent writes back to tree.root!
            rc, out, err = fake_hub.dispatch(command, input_bytes)
            for path, entry in list(fake_hub.fs.items()):
                if not path.startswith(fake_hub.stage):
                    tree.put(path, entry["data"], int(str(entry["mode"]), 8))
            for rel in list(tree.snapshot()):
                if rel.startswith("/data/codex-backups/webui-handoff-") and rel not in fake_hub.fs:
                    # Keep handoff directories created by FakeHub.do_handoff
                    pass
            return rc, out, err

        old_rrc = INST.Installer.run_remote_rc
        old_wait = INST.wait_for_port
        old_sleep = INST.time.sleep
        old_suffix = INST.stage_suffix
        INST.Installer.run_remote_rc = fake_rrc
        INST.wait_for_port = lambda h, p, _s, label: ports_waited.append((h, p, label))
        INST.time.sleep = lambda _s: None
        INST.stage_suffix = lambda: "fake01"
        out_buf, err_buf = io.StringIO(), io.StringIO()
        try:
            with contextlib.redirect_stdout(out_buf), contextlib.redirect_stderr(err_buf):
                try:
                    code = INST.main(["--hub-host", host, "--key-path", str(self.key_file), *argv])
                except SystemExit as exc:
                    code = int(exc.code or 0)
        finally:
            INST.Installer.run_remote_rc = old_rrc
            INST.wait_for_port = old_wait
            INST.time.sleep = old_sleep
            INST.stage_suffix = old_suffix
        self.assertFalse(uploaded.exists(), "RAM helper must be cleaned up")
        return code, out_buf.getvalue(), err_buf.getvalue()

    def test_flag_mutual_exclusions_and_rejections(self):
        for bad_args, needle in (
            (("--turn-off", "--turn-on", "--no-prompt"), "cannot be used together"),
            (("--turn-off", "--clean-install", "--no-prompt"), "--clean-install"),
            (("--turn-on", "--clean-install", "--no-prompt"), "--clean-install"),
            (("--turn-off", "--no-apply-cloud-restart", "--no-prompt"), "--no-apply-cloud-restart"),
            (("--turn-on", "--no-apply-cloud-restart", "--no-prompt"), "--no-apply-cloud-restart"),
            (("--force", "--no-prompt"), "only be used with --turn-off"),
            (("--turn-on", "--force", "--no-prompt"), "only be used with --turn-off"),
        ):
            with self.subTest(bad_args=bad_args):
                code, _out, err = self.run_cli(*bad_args)
                self.assertEqual(code, 1)
                self.assertIn(needle, err)
                self.assertEqual(self.hosts_contacted, [])

    @POSIX_HUB_SHELL
    def test_experimental_banner_prints_and_noninteractive_requires_ack(self):
        """[PYTHON BEHAVIORAL] --turn-off/--turn-on print the EXPERIMENTAL
        banner before any action; non-interactive runs refuse without
        --i-understand-experimental; --preflight-only prints the banner and
        needs no ack; the interactive confirmation carries the warning."""
        banner_first = INST.EXPERIMENTAL_TURN_OFF_WARNING.split("\n")[0]

        # 1. --preflight-only prints the banner before any action, needs no ack,
        #    and mutates nothing.
        before = self.tree.snapshot()
        code_pf, out_pf, err_pf = self.run_cli("--turn-off", "--preflight-only", "--no-prompt")
        self.assertEqual(code_pf, 0, err_pf or out_pf)
        self.assertIn(banner_first, out_pf)
        self.assertLess(out_pf.index(banner_first), out_pf.index("== Checking SSH =="))
        self.assertEqual(self.tree.snapshot(), before)
        code_on_pf, out_on_pf, err_on_pf = self.run_cli("--turn-on", "--preflight-only", "--no-prompt")
        self.assertEqual(code_on_pf, 0, err_on_pf or out_on_pf)
        self.assertIn(banner_first, out_on_pf)
        self.assertEqual(self.tree.snapshot(), before)

        # 2. Non-interactive without the ack flag: refuses before contacting
        #    the hub, pointing at the flag; nothing changes.
        self.hosts_contacted.clear()
        code, out, err = self.run_cli("--turn-off", "--no-prompt")
        self.assertEqual(code, 1)
        self.assertIn(banner_first, out)
        self.assertIn("--i-understand-experimental", err)
        self.assertEqual(self.hosts_contacted, [])
        self.assertFalse(self.tree.exists("/etc/melodious-off"))
        self.assertEqual(self.tree.snapshot(), before)

        code_ton, out_ton, err_ton = self.run_cli("--turn-on", "--no-prompt")
        self.assertEqual(code_ton, 1)
        self.assertIn(banner_first, out_ton)
        self.assertIn("--i-understand-experimental", err_ton)
        self.assertEqual(self.hosts_contacted, [])
        self.assertEqual(self.tree.snapshot(), before)

        # 3. Interactive mode: the confirmation prompt itself carries the warning.
        import builtins
        prompts = []
        old_input = builtins.input
        builtins.input = lambda p="": (prompts.append(p), "n")[1]
        self.addCleanup(setattr, builtins, "input", old_input)
        code_no, _out_no, _err_no = self.run_cli("--turn-off")
        self.assertEqual(code_no, 1)
        self.assertEqual(self.tree.snapshot(), before)
        self.assertTrue(any("EXPERIMENTAL" in p for p in prompts), prompts)

        # 4. With the ack flag the banner still prints and the turn-off proceeds.
        code_ack, out_ack, err_ack = self.run_cli(
            "--turn-off", "--no-prompt", "--i-understand-experimental"
        )
        self.assertEqual(code_ack, 0, err_ack or out_ack)
        self.assertIn(banner_first, out_ack)
        self.assertTrue(self.tree.exists("/etc/melodious-off"))

    def test_normal_install_refuses_when_melodious_off_marker_exists(self):
        for marker in (INST.MELODIOUS_OFF_MARKER, INST.LEGACY_MELODIOUS_OFF_MARKER):
            with self.subTest(marker=marker):
                hub = FakeHub()
                prime_current_hub(hub)
                hub.fs[marker] = {"data": b"off\n", "mode": "644"}
                harness = InstallerHarness(hub)
                self.addCleanup(harness.close)
                for extra in ((), ("--preflight-only",)):
                    code, stdout, stderr = harness.run(harness.base_argv(*extra))
                    self.assertEqual(code, 1, stdout + stderr)
                    self.assertIn(INST.MELODIOUS_OFF_REFUSAL, stderr)
                    self.assertEqual([e for e in hub.events if e[0] == "persistent_write"], [])

    def test_install_refuses_in_kernel_data_recovery_before_staging(self):
        hub = FakeHub()
        hub.fs["/var/k6-data-unavailable"] = {"data": b"Persistent data is not writable.\n", "mode": "644"}
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        code, stdout, stderr = harness.run(harness.base_argv())
        self.assertEqual(code, 1, stdout + stderr)
        self.assertIn("Fix persistent storage before installing Melodious.", stderr)
        self.assertFalse(any(event[0] == "staging_create" for event in hub.events))

    @POSIX_HUB_SHELL
    def test_turn_off_preflight_only_checks_all_gates_and_mutates_nothing(self):
        before = self.tree.snapshot()
        code, out, err = self.run_cli("--turn-off", "--preflight-only", "--no-prompt")
        self.assertEqual(code, 0, err or out)
        self.assertEqual(kv_value(out, "rf_check"), "ok")
        self.assertEqual(kv_value(out, "wifi_check"), "ok")
        self.assertEqual(kv_value(out, "provision_state"), "cloud")
        self.assertEqual(kv_value(out, "bootstrap_needed"), "no")
        self.assertEqual(kv_value(out, "active_off"), "no")
        self.assertEqual(self.tree.snapshot(), before)
        self.assertEqual(self.ports_waited, [])

    @POSIX_HUB_SHELL
    def test_turn_off_current_hub_writes_only_marker_restores_wan_and_verifies_reboot(self):
        before = self.tree.snapshot()
        code, out, err = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code, 0, err or out)
        self.assertEqual(kv_value(out, "reboot_confirmed"), "yes")
        self.assertTrue(self.tree.exists("/etc/melodious-off"))
        self.assertLessEqual(len(self.tree.read("/etc/melodious-off")), 32)
        self.assertIn("route add default gw 192.0.2.1 dev ath0", self.tree.calls_log.read_text())

        # Every Melodious config, plugin, init.sh mode, and patched hal copy is untouched!
        for untouched in (
            "/data/codex/cloud_blocker.conf",
            "/data/codex/two_screen.conf",
            "/data/codex/multi_remote.conf",
            "/data/codex/usb_eth.conf",
            "/data/codex/timezone.conf",
            "/data/codex/activity-restrictions.json",
            "/data/codex/init.sh",
            "/pkg/codexactivity/codexactivity.lua",
            "/pkg/codexmqtt/codexmqtt.lua",
            "/data/codex/bin/hal_remotes",
            "/data/codex/bin/hal_multiremote",
        ):
            self.assertEqual(self.tree.snapshot()[untouched], before[untouched], untouched)
        self.assertNotIn(b"ping.myharmony.com", self.tree.read("/etc/hosts"))
        self.assertFalse(any(p.endswith(".codex-new") for p in self.tree.snapshot()))

        # Idempotent second --turn-off: already off, no second reboot.
        self.ports_waited.clear()
        code2, out2, err2 = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code2, 0, err2 or out2)
        self.assertIn("already off", out2)
        self.assertEqual(self.ports_waited, [])

    def test_declining_prompt_changes_nothing(self):
        import builtins
        old_input = builtins.input
        builtins.input = lambda _p="": "n"
        self.addCleanup(setattr, builtins, "input", old_input)

        before = self.tree.snapshot()
        code, _out, _err = self.run_cli("--turn-off")
        self.assertEqual(code, 1)
        self.assertEqual(self.tree.snapshot(), before)

    @POSIX_HUB_SHELL
    def test_bootstrap_older_install_updates_gate_scripts_and_prunes_handoffs(self):
        # Simulate pre-single-state rcS.local and netservicestarter.lua without /etc/melodious-off,
        # plus 3 existing webui-handoff backups so pruning to HANDOFF_KEEP=3 runs.
        self.tree.put("/etc/init.d/rcS.local", "#!/bin/sh\n[ -x /data/codex/init.sh ] && /data/codex/init.sh &\n", 0o755)
        self.tree.put("/opt/luaworks/tasks/connectserver/netservicestarter.lua", "-- old nss\n", 0o644)
        code_pf, out_pf, err_pf = self.run_cli("--turn-off", "--preflight-only", "--no-prompt")
        self.assertEqual(code_pf, 0, err_pf or out_pf)
        self.assertEqual(kv_value(out_pf, "bootstrap_needed"), "yes")
        self.assertFalse(self.tree.exists("/etc/melodious-off"))

        code, out, err = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code, 0, err or out)
        self.assertIn("Bootstrapping gate-aware scripts", out)
        self.assertIn("handoff=/data/codex-backups/webui-handoff-", out)
        self.assertIn(b"/etc/melodious-off", self.tree.read("/etc/init.d/rcS.local"))
        self.assertIn(b"/etc/melodious-off", self.tree.read("/opt/luaworks/tasks/connectserver/netservicestarter.lua"))
        self.assertTrue(self.tree.exists("/etc/melodious-off"))

    @POSIX_HUB_SHELL
    def test_false_success_prevented_on_no_reboot_or_any_surviving_component(self):
        # 1. Reboot did not happen (boot_id/btime/uptime unchanged).
        self.tree.reboot_noops = True
        code, out, err = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code, 1)
        self.assertIn("did not restart", err)
        self.assertEqual(kv_value(out, "reboot_confirmed"), "no")

        # 2. Reboot happened, but individual Melodious components kept running / stayed bound.
        cases = [
            ({"/proc/codex_ps": "  401 root /data/codex/bin/codex_webui 8080\n"}, "webui=running"),
            ({"/proc/codex_ps": "  402 root /bin/sh /data/codex/offline_egress_guard.sh monitor\n"}, "egress_guard=running"),
            ({"/var/run/codex-usb-eth-worker.pid": "403\n", "/proc/codex_ps": "  403 root worker\n"}, "usb_eth_worker=running"),
            # A daemon an older release left running: the turn-off check still names it.
            ({"/proc/codex_ps": "  404 root /data/codex/bin/codex_androidtv\n"}, "androidtv=running"),
            ({"/proc/mounts": "rootfs / rootfs rw 0 0\nnone /usr/bin/hal unionfs rw 0 0\n"}, "hal_mount=bound"),
            ({"/etc/hosts": "127.0.0.1\tping.myharmony.com\t# codex: Harmony Touch sync probe\n"}, "touch_probe=present"),
        ]
        for override, expected_reason in cases:
            with self.subTest(expected_reason=expected_reason):
                t = SingleStateTurnOffTree()
                self.addCleanup(t.close)
                self.tree = t
                self.tree._refresh_hal_helpers()
                INST.HAL_REMOTES_MD5 = hashlib.md5(self.tree.read("/data/codex/bin/hal_remotes")).hexdigest()
                t.post_boot_override = override
                code, _out, err = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
                self.assertEqual(code, 1, expected_reason)
                self.assertIn(expected_reason, err)

    @POSIX_HUB_SHELL
    def test_duplicate_remote_gate_refuses_noscreen_dups_and_warns_two_screen(self):
        # Two Smart Controls (16414) -> refused without --force, allowed with --force.
        self.tree.rf_reply = RF_INFO_TWO_SMART
        code, _out, err = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code, 1)
        self.assertIn("16414 (slots 1, 2)", err)
        self.assertFalse(self.tree.exists("/etc/melodious-off"))

        code_f, out_f, err_f = self.run_cli("--turn-off", "--force", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code_f, 0, err_f or out_f)
        self.assertIn("WARNING:", out_f)
        self.assertTrue(self.tree.exists("/etc/melodious-off"))

        # Two screen remotes (16417) -> warns and proceeds without --force.
        t2 = SingleStateTurnOffTree()
        self.addCleanup(t2.close)
        self.tree = t2
        t2.rf_reply = RF_INFO_TWO_SCREEN
        self.tree._refresh_hal_helpers()
        INST.HAL_REMOTES_MD5 = hashlib.md5(self.tree.read("/data/codex/bin/hal_remotes")).hexdigest()
        code_s, out_s, err_s = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code_s, 0, err_s or out_s)
        self.assertIn("EquadID 16417, slots 1, 2", out_s)

    @POSIX_HUB_SHELL
    def test_wifi_survival_gate_reconnects_wifi_off_and_switches_from_wired_ip(self):
        # 1. Pristine wpa_supplicant.conf without network={ -> refused unless --force.
        self.tree.put("/etc/wpa_supplicant.conf", "ctrl_interface=/var/run/wpa_supplicant\n")
        code, _out, err = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code, 1)
        self.assertIn("wpa_supplicant.conf", err)
        self.assertFalse(self.tree.exists("/etc/melodious-off"))

        # Restore valid wpa_supplicant.conf; simulate #125 wifi-off active while connected on wired IP!
        self.tree.put("/etc/wpa_supplicant.conf", 'network={\n\tssid="HomeWiFi"\n}\n')
        self.tree.put("/var/run/codex-usb-eth-wifi-off", "")
        self.tree.wifi_ip = ""
        self.tree.wired_ip = "192.0.2.50"
        self.tree.wpa_disconnected = True
        self.tree._sync_shim_state(wifi_ip_on_reconnect="192.0.2.10")

        # Preflight-only must NOT run wpa_cli reconnect.
        code_pf, out_pf, err_pf = self.run_cli("--turn-off", "--preflight-only", "--no-prompt", host="192.0.2.50")
        self.assertEqual(code_pf, 0, err_pf or out_pf)
        self.assertEqual(kv_value(out_pf, "wifi_off_active"), "yes")
        calls = self.tree.calls_log.read_text() if self.tree.calls_log.exists() else ""
        self.assertNotIn("wpa_cli -i ath0 reconnect", calls)

        # Apply reconnects ath0, obtains 192.0.2.10, and waits/verifies on 192.0.2.10 after reboot!
        self.ports_waited.clear()
        self.hosts_contacted.clear()
        code_go, out_go, err_go = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental", host="192.0.2.50")
        self.assertEqual(code_go, 0, err_go or out_go)
        self.assertIn("wpa_cli -i ath0 reconnect", self.tree.calls_log.read_text())
        self.assertEqual(kv_value(out_go, "post_reboot_host"), "192.0.2.10")
        self.assertIn("Hub Wi-Fi IP: 192.0.2.10", out_go)
        self.assertIn(("192.0.2.10", 22, "SSH"), self.ports_waited)
        verify_hosts = [h for h, cmd in self.hosts_contacted if "verify-off" in cmd]
        self.assertEqual(verify_hosts, ["192.0.2.10"])

    @POSIX_HUB_SHELL
    def test_fresh_hub_local_account_and_unprovisioned_refused_unless_force(self):
        # #130 local account
        self.tree.put("/data/luaworks/provision/preferences", LOCAL_PREFS_JSON)
        code, _out, err = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code, 1)
        self.assertIn("local_account", err)
        self.assertIn("cleanDataFolder", err)
        self.assertFalse(self.tree.exists("/etc/melodious-off"))

        # Unprovisioned
        (self.tree.root / "data/luaworks/provision/preferences").unlink()
        code_u, _out_u, err_u = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code_u, 1)
        self.assertIn("unprovisioned", err_u)

        # --force overrides with warning
        code_f, out_f, err_f = self.run_cli("--turn-off", "--force", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code_f, 0, err_f or out_f)
        self.assertIn("WARNING:", out_f)
        self.assertTrue(self.tree.exists("/etc/melodious-off"))

    @POSIX_HUB_SHELL
    def test_hardened_ssh_survival_checks_never_bypassed_by_force(self):
        # 1. Missing authorized_keys or whitespace-only authorized_keys
        self.tree.put("/home/root/.ssh/authorized_keys", "   \n")
        code, _out, err = self.run_cli("--turn-off", "--force", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code, 1)
        self.assertIn("authorized_keys", err)
        self.tree.put("/home/root/.ssh/authorized_keys", "ssh-ed25519 AAAAC3Nza owner\n")

        # 2. Missing host key AND broken dropbearkey -> refused; working dropbearkey -> allowed!
        (self.tree.root / "etc/dropbear/dropbear_rsa_host_key").unlink()
        (self.tree.root / "data/codex/bin/dropbearkey").unlink()
        code2, _out2, err2 = self.run_cli("--turn-off", "--force", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code2, 1)
        self.assertIn("dropbearkey", err2)

        self.tree.put("/data/codex/bin/dropbearkey", "#!/bin/sh\nexit 0\n", 0o755)
        code3, out3, err3 = self.run_cli("--turn-off", "--preflight-only", "--no-prompt")
        self.assertEqual(code3, 0, err3 or out3)

        # 3. Empty 0-byte host key file (rcS [ -r ] would skip dropbearkey and Dropbear would fail!)
        self.tree.put("/etc/dropbear/dropbear_rsa_host_key", "")
        code4, _out4, err4 = self.run_cli("--turn-off", "--force", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code4, 1)
        self.assertIn("dropbear_rsa_host_key", err4)

    @POSIX_HUB_SHELL
    def test_turn_on_checks_hal_load_unlinks_markers_and_verifies_reboot(self):
        # Turn off first.
        code_off, out_off, err_off = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code_off, 0, err_off or out_off)
        self.tree.put(INST.LEGACY_MELODIOUS_OFF_MARKER, "legacy\n")

        # 1. --turn-on --preflight-only runs hal_remotes load-check and keeps marker.
        code_pf, out_pf, err_pf = self.run_cli("--turn-on", "--preflight-only", "--no-prompt")
        self.assertEqual(code_pf, 0, err_pf or out_pf)
        self.assertEqual(kv_value(out_pf, "expected_hal"), "two-screen")
        self.assertEqual(kv_value(out_pf, "two_screen_load_check"), "ok")
        self.assertTrue(self.tree.exists(INST.MELODIOUS_OFF_MARKER))

        # 2. Broken hal_remotes binary: --turn-on refuses BEFORE unlinking /etc/melodious-off!
        self.tree.hal_loads = False
        self.tree._refresh_hal_helpers()
        INST.HAL_REMOTES_MD5 = hashlib.md5(self.tree.read("/data/codex/bin/hal_remotes")).hexdigest()
        self.ports_waited.clear()
        code_bad, out_bad, err_bad = self.run_cli("--turn-on", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code_bad, 1)
        self.assertEqual(kv_value(out_bad, "two_screen_load_check"), "failed")
        self.assertIn("left off", err_bad)
        self.assertTrue(self.tree.exists(INST.MELODIOUS_OFF_MARKER))
        self.assertEqual(self.ports_waited, [])

        # 3. Working hal_remotes: --turn-on unlinks both markers, reboots, waits for :22 and :8080,
        # and verifies codex_webui + two-screen hal!
        self.tree.hal_loads = True
        self.tree._refresh_hal_helpers()
        INST.HAL_REMOTES_MD5 = hashlib.md5(self.tree.read("/data/codex/bin/hal_remotes")).hexdigest()
        code_on, out_on, err_on = self.run_cli("--turn-on", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code_on, 0, out_on + "\nERR:\n" + err_on + "\nLOG:\n" + self.tree.read("/var/volatile/codex-init.log").decode())
        self.assertFalse(self.tree.exists(INST.MELODIOUS_OFF_MARKER))
        self.assertFalse(self.tree.exists(INST.LEGACY_MELODIOUS_OFF_MARKER))
        self.assertIn((FAKE_HUB_HOST, 22, "SSH"), self.ports_waited)
        self.assertIn((FAKE_HUB_HOST, 8080, "Web UI"), self.ports_waited)
        self.assertEqual(kv_value(out_on, "reboot_confirmed"), "yes")
        self.assertEqual(kv_value(out_on, "active_on"), "yes")
        self.assertIn("Melodious is back on (hal: two-screen).", out_on)

        # 4. No copy when --turn-on looks: the restart builds it for USB Ethernet.
        for two, multi, want in (("0", "0", "stock"), ("0", "1", "multi-remote"), ("1", "0", "stock")):
            with self.subTest(two=two, multi=multi):
                code_off, out_off, err_off = self.run_cli("--turn-off", "--no-prompt", "--i-understand-experimental")
                self.assertEqual(code_off, 0, err_off or out_off)
                self.tree.put("/data/codex/two_screen.conf", two + "\n")
                self.tree.put("/data/codex/multi_remote.conf", multi + "\n")
                self.tree.put("/data/codex/bin/hal_multiremote", fake_patched_hal(), 0o755)
                copy = self.tree.root / "data/codex/bin/hal_remotes"
                self.tree.put(
                    "/data/codex/bin/codex_usbeth",
                    f"#!/bin/sh\n[ \"$1\" = hal-copy ] || exit 0\ncat > \"$3\" <<'EOF'\n{copy.read_text()}EOF\nchmod 755 \"$3\"\n",
                    0o755,
                )
                copy.unlink()
                self.tree.keep_hal_remotes = True
                code_on, out_on, err_on = self.run_cli("--turn-on", "--no-prompt", "--i-understand-experimental")
                self.assertEqual(code_on, 0, err_on or out_on)
                self.assertEqual(kv_value(out_on, "expected_hal"), want)
                self.assertEqual(kv_value(out_on, "hal_mount"), "bound")
                self.assertEqual(self.tree.read("/var/run/codex_hal_gates").decode()[3:], "1\n")
                self.tree.keep_hal_remotes = False

        # 5. Already on -> no-op.
        self.ports_waited.clear()
        code_again, out_again, err_again = self.run_cli("--turn-on", "--no-prompt", "--i-understand-experimental")
        self.assertEqual(code_again, 0, err_again or out_again)
        self.assertIn("already on", out_again)
        self.assertEqual(self.ports_waited, [])


class PowerShellStaticContract(unittest.TestCase):
    """[PS1 STATIC] structured assertions on install_webui.ps1 (no pwsh run).

    These verify the PowerShell installer exposes the same flags/constants
    and the same orchestration ordering as the Python behavioral contract.
    """

    @classmethod
    def setUpClass(cls):
        cls.text = INSTALLER_PS1.read_text(encoding="utf-8")
        cls.main = cls.text.split('Step "Checking SSH"', 1)[1]
        cls.inventory = cls.text.split("function Build-Inventory()", 1)[1].split(
            "# --------------------------------------------------------------- staging", 1
        )[0]
        cls.rollback = cls.text.split("function Restore-ChangedItem(", 1)[1].split(
            "function Remove-StagingTree()", 1
        )[0]

    def ps_scalar(self, variable: str) -> str:
        match = re.search(rf"\${re.escape(variable)}\s*=\s*\"([^\"]*)\"", self.text)
        assert match, f"missing ${variable} string assignment"
        return match.group(1)

    def ps_array(self, variable: str) -> list[str]:
        match = re.search(rf"\${re.escape(variable)} = @\((.*?)\)", self.text, re.S)
        assert match, f"missing ${variable} array"
        return re.findall(r'"([^"]+)"', match.group(1))

    def test_ssh_stdin_cannot_gain_a_bom(self):
        """[PS1 STATIC] every ssh child starts with a BOM-less console input
        encoding (issue #257).

        On Windows PowerShell 5.1 with a UTF-8 console (chcp 65001), .NET
        Framework's Process wraps the child's redirected stdin in a
        StreamWriter over [Console]::InputEncoding and flushes it the moment
        the child starts, prepending the EF BB BF preamble to whatever the
        installer streams. The hub then staged 00-codex_dhcpd as
        BOM + payload, whose MD5 is exactly the "got" digest in #257
        (103e32167328f7443c390260f05d84b6), so every install aborted at the
        staged-MD5 check while install_webui.py worked. Both ssh starters
        must switch to a BOM-less input encoding before Start() and restore
        the user's encoding afterwards.
        """
        self.assertIn("function Set-BomlessStdinEncoding(", self.text)
        helper = self.text.split("function Set-BomlessStdinEncoding(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn("[Console]::InputEncoding", helper)
        self.assertIn("GetPreamble().Length", helper)
        self.assertIn("[Text.UTF8Encoding]::new($false)", helper)
        for starter, closer in (
            ("function Invoke-RemoteRc(", "function Invoke-Remote("),
            ("function Get-RemoteBytes(", "function Get-BytesMd5("),
        ):
            body = self.text.split(starter, 1)[1].split(closer, 1)[0]
            self.assertIn("$restoreInputEncoding = Set-BomlessStdinEncoding", body, starter)
            self.assertLess(body.index("Set-BomlessStdinEncoding"), body.index(".Start()"), starter)
            self.assertIn("} finally {", body, starter)
            self.assertIn("[Console]::InputEncoding = $restoreInputEncoding", body, starter)
            # The encoding must stay switched until stdin is closed: on
            # pwsh 7 the writer is created at the first StandardInput touch,
            # not at Start().
            self.assertLess(body.index("$proc.StandardInput.Close()"),
                            body.index("[Console]::InputEncoding = $restoreInputEncoding"), starter)

    def test_hub_id_is_tied_to_this_hub(self):
        """[PS1 STATIC] the Windows installer checks a Hub ID against the hub it
        is about to write it to (#428), and never falls back to the "last hub"
        files that handed a second hub the first hub's ID."""
        saved = self.text.split("function Resolve-SavedHubId(", 1)[1].split("\nfunction ", 1)[0]
        paths = saved.split("$candidatePaths = @(", 1)[1].split("\n    )", 1)[0]
        self.assertNotIn("hub_id.txt", paths)
        self.assertNotIn("harmony_hub_id.txt", paths)
        self.assertIn("known_hubs.json", paths)
        self.assertIn("last_root.json", paths)
        self.assertIn("function Get-KnownHubsByHost", self.text)
        self.assertIn("function Get-HubReportedHubIdCommand", self.text)
        self.assertIn("function Get-ReportedHubIds", self.text)
        self.assertIn("function Test-HubIdForTarget", self.text)
        identity = self.text.split("function Resolve-HubIdentity()", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn("Get-HubReportedHubIdCommand", identity)
        self.assertIn("Test-HubIdForTarget", identity)
        self.assertIn("Stop-WithValidation $reason", identity)
        # The check has to run before anything is written.
        self.assertLess(
            self.main.index("Resolve-HubIdentity"),
            self.main.index("Build-Inventory"),
        )

    def test_ssh_key_hint_matches_python(self):
        """[PS1 STATIC] Invoke-Remote appends the same key hint as Python's
        run_remote when ssh answers "Permission denied"."""
        self.assertEqual(self.ps_scalar("SshKeyHint"), INST.SSH_KEY_HINT)
        invoke = self.text.split("function Invoke-Remote(", 1)[1].split("function Get-RemoteBytes", 1)[0]
        self.assertIn('"*Permission denied*"', invoke)
        self.assertIn("$SshKeyHint", invoke)

    def test_candidate_upload_retries_like_python(self):
        """#456: Send-CandidatesToStage retries each upload up to 3 attempts
        (partial removed, md5 verified after upload, throughput logged),
        ssh carries keepalives like Python's, and giving up uses the shared
        plain link-dropping wording."""
        self.assertIn('"ServerAliveInterval=10"', self.text)
        self.assertIn('"ServerAliveCountMax=3"', self.text)
        body = self.text.split("function Send-CandidatesToStage()", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn("for ($attempt = 1; $attempt -le 3; $attempt++)", body)
        self.assertIn('Invoke-RemoteRc "rm -f $(Remote-Quote $remote)"', body)
        self.assertIn("Get-RemoteMd5 $remote", body)
        self.assertIn("staged md5 mismatch", body)
        self.assertIn(
            "link to the hub keeps dropping, so move the hub closer to the router "
            "or use a wired computer, then try again. Nothing changed on the hub.",
            body,
        )
        self.assertIn("secs=", body)
        plain = next(e for e in INST.PLAIN_ERRORS if e[0] == "ssh_upload_dropped")
        self.assertIn(plain[2], self.text)
        self.assertIn(plain[3], self.text)

    def test_dropbear_builds_match_python(self):
        """[PS1 STATIC] $DropbearBuilds lists the same builds as DROPBEAR_BUILDS."""
        match = re.search(r"\$DropbearBuilds = @\{(.*?)\n\}", self.text, re.S)
        self.assertIsNotNone(match)
        builds = dict(re.findall(r'"([0-9a-f]{32})"\s*=\s*"([^"]+)"', match.group(1)))
        self.assertEqual(builds, INST.DROPBEAR_BUILDS)
        for name in ("Set-UpgradeGates", "Set-DropbearLink"):
            body = self.text.split(f"function {name}(", 1)[1].split("\nfunction ", 1)[0]
            self.assertIn("Test-HubCopyCurrent", body, name)
        removable = self.text.split("function Test-RootToolDropbearRemovable(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn("$DropbearLinks[$RootToolDropbear] -ne 1", removable)
        self.assertIn("$DropbearBuilds.Keys -ccontains [string]$Probe[$DropbearDest]", removable)
        credit = self.text.split("function Get-LeftoverCredit(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn('$Probe[$RootToolDropbear]["size"]', credit)
        self.assertIn("$Cand.LinkMd5", self.text.split("function Add-NewCopyLink(", 1)[1].split("\nfunction ", 1)[0])
        self.assertIn("$cand.LinkMd5", self.text.split("function Test-Installed(", 1)[1].split("\nfunction ", 1)[0])

    def test_usb_net_module_update_reboots_like_python(self):
        """[PS1 STATIC] a loaded USB Ethernet module that changed reboots the
        hub, read from /proc/modules only when restarts are allowed."""
        self.assertEqual(self.ps_scalar("UsbNetModulesDir"), INST.USB_NET_MODULES_DIR)
        body = self.text.split("function Read-LoadedModules(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn('"cat /proc/modules"', body)
        self.assertIn("} catch {", body)
        self.assertLess(self.main.index("if (-not $NoApplyCloudRestart) { Read-LoadedModules }"),
                        self.main.index("Add-RollbackCopies"))
        self.assertIn("$usbNetChanged = (-not $NoApplyCloudRestart) -and (Test-UsbNetModulesChanged)", self.main)
        self.assertIn('(Get-UsbNetModuleNames @("replace")).Count -gt 0', self.main)
        self.assertIn("$script:LoadedModules = $names", body)
        changed = self.text.split("function Test-UsbNetModulesChanged(", 1)[1].split("\n}\n", 1)[0]
        self.assertNotIn("Read-LoadedModules", changed)
        self.assertIn("-or $usbNetChanged)", self.main)

    def test_usb_net_modules_are_gated_on_kernel6_like_python(self):
        """[PS1 STATIC] like Python: a Linux 6.18 hub does not get the 2.6.31
        USB Ethernet modules (the dongle set on mtd5 supplies them); a 2.x hub
        still does."""
        self.assertIn("if (-not $IsKernel6) {", self.inventory)
        gated = self.inventory.split("if (-not $IsKernel6) {", 1)[1].split("\n    }", 1)[0]
        for name in ("r8152.ko", "usbnet.ko", "asix.ko", "cdc_ether.ko", "cdc_ncm.ko", "ax88179_178a.ko", "README.md"):
            self.assertIn(f'Add-Candidate (New-Candidate "/data/codex/modules/usb-net/{name}"', gated)
        self.assertEqual(self.inventory.count('Add-Candidate (New-Candidate "/data/codex/modules/usb-net/'), 7)

    def test_contract_switches_present(self):
        """[PS1 STATIC] -PreflightOnly and -CleanInstall switches exist."""
        self.assertIn("[switch]$PreflightOnly", self.text)
        self.assertIn("[switch]$CleanInstall", self.text)

    def test_start_services_replaces_the_guard_and_the_usb_eth_worker(self):
        """[PS1 STATIC] Like the Python installer: the running egress guard is
        stopped (so the new one, with the Wi-Fi watchdog, takes over) before it's
        started, and USB Ethernet's worker is restarted only if switched on."""
        start = self.text.split("function Start-Services()", 1)[1].split("function Ensure-ParentDirs()", 1)[0]
        kill = start.index("cat /var/run/codex-offline-egress.pid")
        self.assertLess(kill, start.index("offline_egress_guard.sh monitor"))
        self.assertIn("grep '^ENABLED=1`$' /data/codex/usb_eth.conf", start)
        self.assertIn("/data/codex/usb_eth_service.sh restart", start)
        py = INST_SOURCE.split("def start_services(self)", 1)[1].split("\n    def ", 1)[0]
        self.assertLess(py.index("GUARD_REPLACE"), py.index("offline_egress_guard.sh monitor"))
        self.assertIn("USB_ETH_RESTART", py)
        self.assertIn("usb_eth_service.sh restart", INST_SOURCE.split("USB_ETH_RESTART = (", 1)[1].split(")", 1)[0])

    def test_flag_parity_with_python(self):
        """[PS1 STATIC] Python's preflight/clean-install flags have PS1 parity."""
        source = INSTALLER_PY.read_text(encoding="utf-8")
        self.assertIn('"--preflight-only"', source)
        self.assertIn('"--clean-install"', source)
        self.assertIn("[switch]$PreflightOnly", self.text)
        self.assertIn("[switch]$CleanInstall", self.text)

    def test_first_install_and_missing_blocker_parity(self):
        """[PS1 STATIC] like Python, a hub without /data/codex/hub_id makes the
        run a first (clean) install, and an upgrade creates a missing cloud
        blocker file without replacing an existing one."""
        source = INSTALLER_PY.read_text(encoding="utf-8")
        self.assertIn("self.args.clean_install = True", source)
        self.assertIn('Candidate("/data/codex/cloud_blocker.conf", "644", "config", text="1\\n", condition="if-missing")', source)
        resolve = self.text.split("function Resolve-HubIdentity()", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn("$script:CleanInstall = $true", resolve)
        self.assertIn("$script:FirstInstall = $true", resolve)
        self.assertIn(
            'Add-Candidate (New-Candidate "/data/codex/cloud_blocker.conf" "644" "config" -Text "1`n" -Condition "if-missing")',
            self.inventory,
        )

    def test_constants_match_python(self):
        """[PS1 STATIC] stage prefix, suffixes, margins, verdicts match Python."""
        self.assertIn(f"$HandoffKeep = {INST.HANDOFF_KEEP}", self.text)
        self.assertIn(f"$RamMarginBytes = {INST.RAM_MARGIN_BYTES // 1048576} * 1048576", self.text)
        self.assertEqual(self.ps_scalar("NewSuffix"), INST.NEW_SUFFIX)
        self.assertEqual(self.ps_scalar("RestoreSuffix"), INST.RESTORE_SUFFIX)
        self.assertEqual(self.ps_scalar("StagePrefix"), INST.STAGE_PREFIX)
        self.assertEqual(self.ps_scalar("HandoffRoot"), INST.HANDOFF_ROOT)
        self.assertEqual(self.ps_scalar("WebuiDest"), INST.WEBUI_DEST)
        self.assertEqual(self.ps_scalar("VerdictAllowed"), INST.VERDICT_ALLOWED)
        self.assertEqual(self.ps_scalar("VerdictCapacity"), INST.VERDICT_CAPACITY)
        self.assertEqual(self.ps_scalar("VerdictRollbackCapacity"),
                         INST.VERDICT_ROLLBACK_CAPACITY)
        self.assertEqual(self.ps_scalar("VerdictConfigUncertain"),
                         INST.VERDICT_CONFIG_UNCERTAIN)
        self.assertEqual(self.ps_scalar("VerdictValidation"), INST.VERDICT_VALIDATION)
        self.assertEqual(self.ps_scalar("RepairRemoteMapsFlag"), INST.REPAIR_REMOTE_MAPS_FLAG)
        wiring = self.text.split("function Invoke-PostWiring()", 1)[1].split("\nfunction ", 1)[0]
        # The flag is written via a temp name + rename and the result is
        # checked, never a bare `: >` on a special builtin (see install_webui.py).
        self.assertIn("[ -f $RepairRemoteMapsFlag ]", wiring)
        self.assertIn("wiring_ok", wiring)
        self.assertNotIn(": > $RepairRemoteMapsFlag", wiring)
        self.assertNotIn("ln -sf dropbearmulti", wiring)

    def test_multi_remote_parity(self):
        """[PS1 STATIC] -MultiRemote on|off mirrors --multi-remote: same
        paths, md5s and patch table, both inventory branches, the copy
        removed after a good install (and on the nothing-to-install path),
        and a reboot when the setting changes."""
        self.assertEqual(self.ps_scalar("HalPath"), INST.HAL_PATH)
        self.assertEqual(self.ps_scalar("HalMultiDest"), INST.HAL_MULTI_DEST)
        self.assertEqual(self.ps_scalar("MultiRemoteConf"), INST.MULTI_REMOTE_CONF)
        # Both installers apply the one patch file: no md5s or edits inline.
        self.assertEqual(self.ps_scalar("HalPatchFile"), "helpers/hal_multiremote_patch.json")
        self.assertEqual(INST.HAL_PATCH_FILE, INST.PAYLOAD / "helpers" / "hal_multiremote_patch.json")
        getter = self.text.split("function Get-PatchedHal(", 1)[1].split("\nfunction ", 1)[0]
        for needle in ("ConvertFrom-Json", "$patch.stock_md5", "$patch.patched_md5", "$patch.edits",
                       "$edit.stock", "$edit.patched", "$edit.offset"):
            self.assertIn(needle, getter)
        doc = json.loads(INST.HAL_PATCH_FILE.read_text(encoding="utf-8"))
        self.assertNotIn(doc["patched_md5"], self.text)
        self.assertIn('Add-Candidate (New-Candidate $HalMultiDest "755" "binary" -Blob $hal)', self.inventory)
        self.assertIn('Add-Candidate (New-Candidate $MultiRemoteConf "644" "config" -Text "1`n")', self.inventory)
        self.assertIn('Add-Candidate (New-Candidate $MultiRemoteConf "644" "config" -Text "0`n")', self.inventory)
        # Neither installer deletes the copy (rcS.local does, at boot); both check
        # the slot table before turning it off.
        self.assertNotIn("Remove-MultiRemoteCopy", self.text)
        self.assertNotIn("rm -f /data/codex/bin/hal_multiremote", self.text)
        self.assertEqual(self.ps_scalar("MultiRemotePending"), INST.MULTI_REMOTE_PENDING)
        self.assertEqual(self.ps_array("NoScreenEquads"), list(INST.NO_SCREEN_EQUADS))
        self.assertIn('Resolve-HubIdentity\nTest-TwoScreen\nTest-MultiRemoteOff\n', self.main)
        command = self.text.split("function Get-MultiRemoteOffCheckCommand(", 1)[1].split("\nfunction ", 1)[0]
        python_command = INST.multi_remote_off_check_command(True)
        for fragment in ("then echo inactive; ", "then echo guard-failed; ",
                         "elif ps | grep '[r]f.pairing' >/dev/null 2>&1; then echo pairing; ",
                         "else /data/codex/bin/codex_hal_ltcp rf.info '{}' 8 2>&1; fi"):
            self.assertIn(fragment, python_command)
            self.assertIn(fragment, command)
        self.assertIn("-or $multiRemoteChanged -or $usbNetChanged) -and -not $NoApplyCloudRestart", self.main)
        # force-off, the mount probe, and the reboot decided by the running hal too.
        self.assertRegex(self.text, r'\[ValidateSet\("on", "off", "force-off"\)\]\s*\[string\]\$MultiRemote')
        self.assertIn('$MultiRemoteForce = $MultiRemote -eq "force-off"', self.text)
        bound = self.text.split("function Get-HalBoundCommand(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn(INST.hal_bound_command().replace(INST.HAL_PATH, "$HalPath"), bound)
        check = self.text.split("function Test-MultiRemoteOff(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn('KV "multi_remote_off_check=forced"', check)
        self.assertIn("WARNING: force-off skips the radio check", check)
        self.assertIn('Invoke-Remote "touch $MultiRemotePending 2>/dev/null; true"', check)
        self.assertLess(check.index("if ($MultiRemoteForce) {"), check.index("Get-MultiRemoteOffCheckCommand"))
        changed = self.text.split("function Test-MultiRemoteChanged(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn('($script:HalBound -ne ($MultiRemote -eq "on"))', changed)
        restart = self.text.split("function Restart-HubAndWait(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn("WARNING: the hub restarted but still runs the", restart)
        early = self.main.split("if ((Get-ActiveCandidates).Count -eq 0) {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("(Test-HalSettingChanged) -and -not $NoApplyCloudRestart", early)
        self.assertIn("Restart-HubAndWait", early)
        hal_changed = self.text.split("function Test-HalSettingChanged(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn("Test-MultiRemoteChanged", hal_changed)
        self.assertIn("Test-TwoScreenChanged", hal_changed)
        # Off without the restart is refused while the copy runs, before the guard.
        check = self.text.split("function Test-MultiRemoteOff(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn("$guard = (-not $PreflightOnly) -and (-not $NoApplyCloudRestart)", check)
        self.assertLess(check.index('if ($out -eq "inactive")'), check.index("if ($NoApplyCloudRestart) {"))
        self.assertLess(check.index("if ($NoApplyCloudRestart) {"), check.index('elseif ($out -eq "guard-failed")'))
        self.assertNotIn("FromHexString", self.text)  # Windows PowerShell 5.1

    def test_two_screen_parity(self):
        """[PS1 STATIC] -TwoScreen on|once|serial|serial-once|off|force-off
        mirrors --two-screen: constants, settings map, patch builder (stock or
        undone multi-remote hal, optional stock field for .pdr), preflight/off
        refusals, load check before reboot, post-reboot gate check, and
        -TurnOn/-TurnOff/-PreflightOnly safety."""
        self.assertIn(".PARAMETER TwoScreen", self.text)
        self.assertRegex(
            self.text,
            r'\[ValidateSet\("on", "once", "serial", "serial-once", "off", "force-off"\)\]\s*\[string\]\$TwoScreen',
        )
        self.assertIn('if ($TwoScreen -eq "force-off") { $TwoScreen = "off" }', self.text)
        self.assertEqual(self.ps_scalar("HalRemotesDest"), INST.HAL_REMOTES_DEST)
        self.assertEqual(self.ps_scalar("TwoScreenConf"), INST.TWO_SCREEN_CONF)
        self.assertEqual(self.ps_scalar("HalRemotesTries"), INST.HAL_REMOTES_TRIES)
        self.assertEqual(self.ps_scalar("HalGates"), INST.HAL_GATES)
        self.assertEqual(self.ps_scalar("HalRemotesPatchFile"), "helpers/hal_remotes_patch.json")
        self.assertEqual(INST.HAL_REMOTES_PATCH_FILE, INST.PAYLOAD / "helpers" / "hal_remotes_patch.json")

        settings_match = re.search(r"\$TwoScreenSettings = \[ordered\]@\{(.*?)\n\}", self.text, re.S)
        self.assertIsNotNone(settings_match)
        ps_settings = dict(re.findall(r'"([^"]+)"\s*=\s*"([^"]+)"', settings_match.group(1)))
        self.assertEqual(ps_settings, INST.TWO_SCREEN_SETTINGS)

        doc = json.loads(INST.HAL_REMOTES_PATCH_FILE.read_text(encoding="utf-8"))
        self.assertNotIn(doc["patched_md5"], self.text)
        self.assertNotIn(doc["stock_md5"], self.text)

        builder = self.text.split("function Get-RemotesHal(", 1)[1].split("\nfunction ", 1)[0]
        for needle in (
            "$patch.patched_md5",
            "$multiPatch.patched_md5",
            "$patch.stock_md5",
            '$edit.PSObject.Properties["stock"]',
            "not the hal build two-screen supports",
            "restart the hub into the stock hal first",
            "the two-screen hal does not match its expected md5",
        ):
            self.assertIn(needle, builder)

        running_cmd = self.text.split("function Get-RunningHalCommand(", 1)[1].split("\nfunction ", 1)[0]
        expected_running = (
            INST.running_hal_command()
            .replace(INST.HAL_PATH, "$HalPath")
            .replace(INST.HAL_GATES, "$HalGates")
            .replace(INST.MULTI_REMOTE_CONF, "$MultiRemoteConf")
            .replace(INST.HAL_MULTI_DEST, "$HalMultiDest")
            .replace("$(", "`$(")
        )
        for fragment in expected_running.split("; "):
            self.assertIn(fragment, running_cmd)

        load_cmd = self.text.split("function Get-HalLoadCheckCommand(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn(
            INST.hal_load_check_command()
            .replace(INST.HAL_REMOTES_DEST, "$HalRemotesDest")
            .replace("$?", "`$?")
            .replace("$rc", "`$rc"),
            load_cmd,
        )

        check = self.text.split("function Test-TwoScreen(", 1)[1].split("\nfunction ", 1)[0]
        for needle in (
            "two_screen_active=",
            "two_screen_gates=",
            "-MultiRemote on with -TwoScreen off refused:",
            "-TwoScreen off refused: multi-remote is on and only the two-screen hal carries it",
            "Remotes with a screen that are paired stay paired.",
        ):
            self.assertIn(needle, check)

        self.assertIn(
            '$halRead = if ($MultiRemote -eq "on" -or (Get-TwoScreenWanted) -eq "on") { Get-RemoteBytes $HalPath }',
            self.inventory,
        )
        self.assertIn("if ((Get-BytesMd5 $halRead) -cne [string]$remotesPatch.patched_md5)", self.inventory)
        self.assertIn('Add-Candidate (New-Candidate $HalRemotesDest "755" "binary" -Blob $remotesHal)', self.inventory)
        self.assertIn(
            'Add-Candidate (New-Candidate $TwoScreenConf "644" "config" -Text "$($TwoScreenSettings[$TwoScreen])`n")',
            self.inventory,
        )
        self.assertIn('Add-Candidate (New-Candidate $HalRemotesTries "644" "config" -Text "0`n")', self.inventory)
        self.assertIn('Add-Candidate (New-Candidate $TwoScreenConf "644" "config" -Text "0`n")', self.inventory)

        load_fn = self.text.split("function Test-TwoScreenLoads(", 1)[1].split("\nfunction ", 1)[0]
        self.assertIn('KV "two_screen_load_check=ok"', load_fn)
        self.assertIn('KV "two_screen_load_check=failed"', load_fn)
        self.assertIn('Invoke-Remote "echo 0 > $TwoScreenConf"', load_fn)

        restart = self.text.split("function Restart-HubAndWait(", 1)[1].split("\nfunction ", 1)[0]
        self.assertLess(restart.index("Test-TwoScreenLoads"), restart.index("reboot"))
        self.assertIn("if ($TwoScreen) {\n        Test-TwoScreenAfterReboot", restart)

        # -PreflightOnly exits before any reboot or load check.
        self.assertLess(self.main.index("if ($PreflightOnly)"), self.main.index("Restart-HubAndWait"))

        # -TurnOn verifies two-screen hal MD5 from hal_remotes_patch.json.
        turn_on = self.text.split("function Invoke-TurnOn(", 1)[1].split("\n# ----", 1)[0]
        self.assertIn('if ($expectedHal -eq "two-screen")', turn_on)
        self.assertIn("hal_remotes_patch.json", turn_on)

    def test_cli_flag_set_parity_with_python(self):
        """[PS1 STATIC] every CLI option, alias, switch, and ValidateSet choice
        list in install_webui.py has an exact 1-to-1 counterpart in
        install_webui.ps1's param(...) block, so future flag drift is caught."""
        import ast

        tree = ast.parse(INST_SOURCE)
        parse_fn = next(
            node for node in tree.body if isinstance(node, ast.FunctionDef) and node.name == "parse_args"
        )

        def eval_choices(expr: ast.AST) -> list[str]:
            if isinstance(expr, (ast.Tuple, ast.List)):
                out: list[str] = []
                for elt in expr.elts:
                    if isinstance(elt, ast.Starred) and isinstance(elt.value, ast.Name):
                        out.extend(getattr(INST, elt.value.id))
                    else:
                        out.append(ast.literal_eval(elt))
                return out
            return list(ast.literal_eval(expr))

        def kebab_to_pascal(opt: str) -> str:
            return "".join(part.capitalize() for part in opt.lstrip("-").split("-"))

        py_params: dict[str, dict[str, object]] = {}
        for node in ast.walk(parse_fn):
            if not (
                isinstance(node, ast.Call)
                and isinstance(node.func, ast.Attribute)
                and node.func.attr == "add_argument"
            ):
                continue
            longs = [ast.literal_eval(arg) for arg in node.args]
            kw = {k.arg: k.value for k in node.keywords if k.arg}
            # PowerShell's own spelling of the two Dropbear options.
            special = {"--dropbearmulti": "DropbearMulti", "--dropbear-release": "DropbearRelease"}
            primary = special.get(longs[0], kebab_to_pascal(longs[0]))
            aliases = [special.get(o, kebab_to_pascal(o)) for o in longs[1:]]
            is_switch = "action" in kw and ast.literal_eval(kw["action"]) == "store_true"
            choices = eval_choices(kw["choices"]) if "choices" in kw else None
            py_params[primary] = {"aliases": aliases, "switch": is_switch, "choices": choices}

        param_match = re.search(r"\nparam\(\r?\n(.*?)\r?\n\)", self.text, re.S)
        self.assertIsNotNone(param_match)
        ps_params: dict[str, dict[str, object]] = {}
        pending_aliases: list[str] = []
        pending_choices: list[str] | None = None
        for raw_line in param_match.group(1).splitlines():
            line = raw_line.strip()
            if not line or line.startswith("#"):
                continue
            alias_m = re.match(r'^\[Alias\((.+)\)\]$', line)
            if alias_m:
                pending_aliases.extend(re.findall(r'"([^"]+)"', alias_m.group(1)))
                continue
            vs_m = re.match(r'^\[ValidateSet\((.+)\)\]$', line)
            if vs_m:
                pending_choices = re.findall(r'"([^"]+)"', vs_m.group(1))
                continue
            var_m = re.match(r'^\[([A-Za-z0-9_.]+)\]\$([A-Za-z0-9_]+)', line)
            self.assertIsNotNone(var_m, f"unparsed param line: {line}")
            ps_type, name = var_m.group(1), var_m.group(2)
            ps_params[name] = {
                "aliases": pending_aliases,
                "switch": ps_type.lower() == "switch",
                "choices": pending_choices,
            }
            pending_aliases = []
            pending_choices = None

        self.assertEqual(
            sorted(ps_params.keys()),
            sorted(py_params.keys()),
            f"CLI flag drift: only in Python={sorted(set(py_params) - set(ps_params))}, "
            f"only in PowerShell={sorted(set(ps_params) - set(py_params))}",
        )
        for name, py_meta in sorted(py_params.items()):
            self.assertEqual(ps_params[name], py_meta, f"parameter contract mismatch for {name}")

    def test_path_arrays_match_python(self):
        """[PS1 STATIC] handoff-required and upgrade-protected paths match."""
        self.assertEqual(self.ps_array("HandoffRequiredPaths"),
                         list(INST.HANDOFF_REQUIRED_PATHS))
        self.assertEqual(self.ps_array("UpgradeProtectedPaths"),
                         list(INST.UPGRADE_PROTECTED_PATHS))

    def test_preflight_gate_precedes_mutation(self):
        """[PS1 STATIC] the PreflightOnly and verdict gates exit before any
        rollback-copy/handoff/install mutation in the main flow."""
        main = self.main
        preflight_gate = main.index("if ($PreflightOnly)")
        verdict_gate = main.index("if ($Verdict -ne $VerdictAllowed)")
        mutation = main.index("Add-RollbackCopies")
        self.assertLess(main.index("Show-PreflightReport"), preflight_gate)
        self.assertLess(preflight_gate, mutation)
        self.assertLess(verdict_gate, mutation)
        # #453: the staging tree and the flash probe come first, RAM and the
        # placement are decided before anything is uploaded, and the upload
        # and its strict verification precede the first rollback copy.
        self.assertLess(main.index("New-StagingTree"), main.index("Send-FlashHelper"))
        self.assertLess(main.index("Get-RamStatus"), main.index("Send-CandidatesToStage"))
        self.assertLess(main.index("Measure-Cache"), main.index("Send-CandidatesToStage"))
        self.assertLess(main.index("Set-Placement"), main.index("Send-CandidatesToStage"))
        self.assertLess(main.index("Send-CandidatesToStage"), main.index("Test-StagedMd5"))
        self.assertLess(main.index("Test-StagedMd5"), main.index("Add-RollbackCopies"))
        self.assertLess(main.index("Build-Plans"), main.index("Set-Verdict"))

    def test_rollback_prepared_before_replacement_and_verified_before_services(self):
        """[PS1 STATIC] main order: rollback copies -> retention/handoff ->
        install -> Test-Installed -> wiring -> Start-Services -> cleanup."""
        main = self.main
        self.assertLess(main.index("Add-RollbackCopies"), main.index("New-HandoffBackup"))
        self.assertLess(main.index("New-HandoffBackup"), main.index("Write-NewCopies"))
        self.assertLess(main.index("Write-NewCopies"), main.index("Install-Sequence"))
        self.assertLess(main.index("Install-Sequence"), main.index("Test-Installed"))
        self.assertLess(main.index("Test-Installed"), main.index("Invoke-PostWiring"))
        self.assertLess(main.index("Invoke-PostWiring"), main.index("Start-Services"))
        self.assertLess(main.index("Start-Services"),
                        main.index("Remove-StagingTree", main.index("Start-Services")))

    def test_webui_installed_last_in_inventory(self):
        """[PS1 STATIC] codex_webui skipped in the manifest loop and appended
        as the final candidate."""
        self.assertIn('if ($name -eq "codex_webui") { continue }', self.inventory)
        add_lines = [
            line.strip()
            for line in self.inventory.splitlines()
            if line.strip().startswith("Add-Candidate")
        ]
        self.assertTrue(add_lines)
        self.assertIn("$WebuiDest", add_lines[-1])

    def test_rollback_contract_tokens(self):
        """[PS1 STATIC] rollback removes leftover copies, restores biggest
        flash gain first via copy-then-rename (removing the new copy first
        when there is no room beside it, rc4 hub-VM gate), and an incomplete
        rollback preserves staging."""
        self.assertIn("Remove-NewCopies", self.rollback)
        self.assertIn("$RestoreSuffix", self.rollback)
        self.assertIn("mv -f", self.rollback)
        self.assertIn("[Array]::Reverse($pending)", self.rollback)
        self.assertIn("FlashDelta", self.rollback)
        self.assertIn("Restore-ChangedItem $item", self.rollback)
        self.assertIn("no room to write the original beside the new copy", self.rollback)
        self.assertIn("$RestoreAttempts", self.rollback)
        self.assertIn("$script:PreserveStage = $true", self.rollback)
        self.assertIn("rollback incomplete", self.rollback)
        self.assertIn("Do NOT reboot", self.rollback)

    def test_busybox_only_and_strict_md5(self):
        """[PS1 STATIC] no C engine modes or missing BusyBox applets remain;
        strict BusyBox md5 regex and the flash-full abort are present."""
        for gone in ("--storage-status", "--install-plan", "--install-file",
                     "--prune-backups", "--rollback-restore", "--file-status",
                     "mktemp -d", "Invoke-StagedC"):
            self.assertNotIn(gone, self.text)
        self.assertIn("'^[0-9a-f]{32}  .+$'", self.text)
        self.assertIn("catch [CapacityAbort]", self.main)
        self.assertIn("cat /proc/meminfo", self.text)

    def test_no_remote_shell_stat_or_readlink(self):
        """[PS1 STATIC] no remote shell stat/readlink may remain anywhere in
        the PowerShell installer (documentation text excepted)."""
        self.assertNotIn("stat -c", self.text)
        self.assertNotIn("$(stat", self.text)
        self.assertNotIn("readlink", self.text)

    def test_file_status_powers_probe_and_verify(self):
        """[PS1 STATIC] destination discovery and post-install verification
        both use the shared BusyBox Get-FileStatus probe, which matches the
        Python probe command byte for byte."""
        probe = self.text.split("function Invoke-DestinationProbe()", 1)[1].split(
            "function Stop-WithValidation(", 1
        )[0]
        self.assertIn("Get-FileStatus", probe)
        verify = self.text.split("function Test-Installed()", 1)[1].split(
            "function Restore-ChangedItem(", 1
        )[0]
        self.assertIn("Get-FileStatus", verify)
        self.assertNotIn("md5sum", verify)
        loop = INST.file_status_command(["X"]).split("; do ", 1)[1]
        ps_loop = "".join(re.findall(
            r"'([^']*)'", self.text.split("function Get-FileStatus(", 1)[1].split("$r = Invoke-RemoteRc", 1)[0]))
        self.assertEqual(ps_loop, loop)
        handoff = self.text.split("function New-HandoffBackup(", 1)[1].split(
            "function Install-Sequence()", 1
        )[0]
        self.assertNotIn("stat -c", handoff)
        self.assertNotIn("$(stat", handoff)
        self.assertNotIn("readlink", handoff)

    def ps_here_string(self, variable: str) -> str:
        match = re.search(rf"\${re.escape(variable)} = @'\r?\n(.*?)\r?\n'@", self.text, re.S)
        assert match, f"missing ${variable} here-string"
        return match.group(1)

    def test_flash_constants_match_python(self):
        """[PS1 STATIC] flash probe, jffs2 model, margins, and root-tool paths
        match Python."""
        for variable, value in (
            ("Jffs2Page", INST.JFFS2_PAGE),
            ("Jffs2NodeHeader", INST.JFFS2_NODE_HEADER),
            ("Jffs2DirentHeader", INST.JFFS2_DIRENT_HEADER),
            ("FlashMarginPercent", INST.FLASH_MARGIN_PERCENT),
        ):
            self.assertIn(f"${variable} = {value}\n", self.text)
        self.assertIn(f"$FlashMarginBytes = {INST.FLASH_MARGIN_BYTES // 1024} * 1024", self.text)
        self.assertIn(f"$RestoreAttempts = {INST.RESTORE_ATTEMPTS}\n", self.text)
        self.assertEqual(self.ps_scalar("FlashHelperName"), INST.FLASH_HELPER_NAME)
        self.assertEqual(INST.FLASH_HELPER.name, INST.FLASH_HELPER_NAME)
        self.assertEqual(self.ps_scalar("FlashPath"), INST.FLASH_PATH)
        self.assertEqual(self.ps_scalar("DropbearDest"), INST.DROPBEAR_DEST)
        self.assertEqual(self.ps_scalar("RootToolDropbear"), INST.ROOT_TOOL_DROPBEAR)
        pattern = re.search(r"\$RootToolStagePattern = '([^']*)'", self.text).group(1)
        self.assertEqual(pattern, INST.ROOT_TOOL_STAGE_RE.pattern)

    def test_harmony_ng_handling_matches_python(self):
        """[PS1 STATIC] #303: the Harmony-NG scan, lists and fix command match
        Python byte for byte; the scan runs before staging, the backup+remove
        only outside -PreflightOnly and before the destination probe, and the
        remove command backs up before it removes."""
        self.assertEqual(self.ps_here_string("HarmonyNgScan"), INST.HARMONY_NG_SCAN)
        self.assertEqual(self.ps_scalar("HarmonyNgChmodFix"), INST.HARMONY_NG_CHMOD_FIX)
        self.assertEqual(self.ps_scalar("HarmonyNgBackupPrefix"), INST.HARMONY_NG_BACKUP_PREFIX)
        self.assertEqual(self.ps_array("HarmonyNgRemovableLinks"), sorted(INST.HARMONY_NG_REMOVABLE_LINKS))
        main = self.main
        self.assertLess(main.index("Get-HarmonyNgLeftovers"), main.index("New-StagingTree"))
        self.assertIn("if (-not $PreflightOnly) { Remove-HarmonyNgLinks }", main)
        self.assertLess(main.index("Remove-HarmonyNgLinks"), main.index("Invoke-DestinationProbe"))
        func = re.search(r"function Get-HarmonyNgRemoveCommand\(.*?\n}\n", self.text, re.S).group(0)
        self.assertLess(func.index('> "$B/restore.sh"'), func.index('rm -f "$p"'))
        self.assertIn("echo \"kept=$p\"", func)
        probe = re.search(r"function Invoke-DestinationProbe\(\) \{.*?\n}\n", self.text, re.S).group(0)
        self.assertIn("$script:HarmonyNgRemove.Keys", probe)

    def test_ssh_key_only_matches_python(self):
        """[PS1 STATIC] #299: -SshKeyOnly writes the same file with the same
        values, and its change reboots like Python's."""
        self.assertEqual(self.ps_scalar("SshKeyOnlyConf"), INST.SSH_KEY_ONLY_CONF)
        self.assertIn('[ValidateSet("on", "off")]\n    [string]$SshKeyOnly,', self.text)
        self.assertIn('New-Candidate $SshKeyOnlyConf "644" "config" -Text "1`n"', self.text)
        self.assertIn('New-Candidate $SshKeyOnlyConf "644" "config" -Text "0`n"', self.text)
        self.assertIn("if (($sshKeyOnlyChanged -or $cloudChanged", self.main)

    def test_root_tool_commands_match_python(self):
        """[PS1 STATIC] the leftover scan and the Dropbear removal run the
        same hub commands as Python, byte for byte."""
        self.assertEqual(self.ps_here_string("HeldOpenScan"), INST.HELD_OPEN_SCAN)
        self.assertEqual(self.ps_here_string("RootToolScan"), INST.ROOT_TOOL_SCAN)
        self.assertEqual(self.ps_here_string("RootToolDropbearRemove"), INST.ROOT_TOOL_DROPBEAR_REMOVE)
        self.assertEqual(self.ps_here_string("BinDirScan"), INST.BIN_DIR_SCAN)
        self.assertEqual(self.ps_here_string("BackupScan"), INST.BACKUP_SCAN)
        self.assertIn("function Get-LegacyCleanup()", self.text)
        self.assertIn("function Remove-LegacyData(", self.text)
        self.assertIn("removed_legacy class=", self.text)

    def test_extender_package_parity(self):
        """[PS1 STATIC] /pkg/moosehead is scanned with Python's command, byte
        for byte, after the leftover scan and before the plans, reported with
        the same key=value line, and never removed."""
        self.assertEqual(self.ps_here_string("ExtenderScan"), INST.EXTENDER_SCAN)
        self.assertEqual(self.ps_scalar("ExtenderPackage"), INST.EXTENDER_PACKAGE)
        main = self.main
        self.assertLess(main.index("Get-RootToolLeftovers"), main.index("Get-ExtenderPackage"))
        self.assertLess(main.index("Get-ExtenderPackage"), main.index("Build-Plans"))
        report = self.text.split("function Show-FlashReport()", 1)[1].split("function Show-Verdict()", 1)[0]
        self.assertIn('KV "extender_package bytes=$MooseheadBytes files=$MooseheadFiles path=$ExtenderPackage"', report)
        self.assertIn("only if you no longer use a Harmony Hub Extender", report)
        verdict = self.text.split("function Show-Verdict()", 1)[1].split("function Add-RollbackCopies()", 1)[0]
        self.assertIn("likely cause of the shortfall", verdict)
        self.assertIn("docs/INSTALL.md", verdict)
        for line in self.text.splitlines():
            if "moosehead" in line.lower() or "$ExtenderPackage" in line:
                self.assertNotRegex(line, r"\brm\b|Remove-Item", line)

    def test_flash_switches_parity(self):
        """[PS1 STATIC] Python's flash and cleanup flags have PS1 switches."""
        source = INSTALLER_PY.read_text(encoding="utf-8")
        self.assertIn('"--remove-root-tool-leftovers"', source)
        self.assertIn('"--skip-flash-check"', source)
        self.assertIn("[switch]$RemoveRootToolLeftovers", self.text)
        self.assertIn("[switch]$SkipFlashCheck", self.text)

    def test_flash_steps_in_main_flow(self):
        """[PS1 STATIC] main order matches Python: probe staged with the
        candidates, flash measured before the plans, link planned after the
        gates, leftovers removed after the verdict gate and before any
        rollback copy, flash measured again before the final cleanup."""
        main = self.main
        # #453: the probe is staged before the candidates, which are uploaded
        # only after RAM and /cache have been measured and the placement chosen.
        self.assertLess(main.index("Send-FlashHelper"), main.index("Send-CandidatesToStage"))
        self.assertLess(main.index("Measure-Cache"), main.index("Send-CandidatesToStage"))
        self.assertLess(main.index("Set-Placement"), main.index("Set-Verdict"))
        self.assertLess(main.index("Set-UpgradeGates"), main.index("Set-DropbearLink"))
        self.assertLess(main.index("Measure-Flash"), main.index("Build-Plans"))
        self.assertLess(main.index("Get-RootToolLeftovers"), main.index("Build-Plans"))
        self.assertLess(main.index("Get-LegacyCleanup"), main.index("Remove-LegacyData"))
        self.assertLess(main.index("Remove-LegacyData"), main.index("Set-Verdict"))
        self.assertLess(main.index("Remove-LegacyData"), main.index("Add-RollbackCopies"))
        self.assertLess(main.index("Show-FlashAfterInstall"), main.rindex("Remove-StagingTree"))
        self.assertIn('$script:CapacityStage = "phase1"', main)
        write = self.text.split("function Write-NewCopies()", 1)[1].split("function Install-Sequence()", 1)[0]
        self.assertLess(write.index("Add-NewCopyLink"), write.index("cp $(Remote-Quote"))
        probe = self.text.split("function Invoke-DestinationProbe()", 1)[1].split("function Stop-WithValidation(", 1)[0]
        self.assertIn("$RootToolDropbear", probe)

    def test_low_flash_sequential_install_parity(self):
        """[PS1 STATIC] #411: the PowerShell installer carries the same
        low-flash plan as Python: sequential install, tier-2 free-first for
        oversized replacements, RAM handoff saved after verification, and
        backup pruning to the newest generation only when space is short."""
        for fn in ("Set-SequentialPlan", "Set-InstallPlan", "Get-PruneToOneItems",
                   "Get-PruneToOneCredit", "Remove-PruneToOne", "Install-FilesSequentially",
                   "Restart-AfterRollback", "New-HandoffRam", "Save-RamHandoff"):
            self.assertIn(f"function {fn}(", self.text, fn)
        self.assertIn('KV "install_mode=$InstallMode"', self.text)
        self.assertIn('KV "handoff_placement=', self.text)
        self.assertIn('KV "tier2_dests=', self.text)
        self.assertIn('KV "low_flash_prune_to_one=', self.text)
        self.assertIn('KV "flash_shortfall_bytes=$FlashShortfallBytes"', self.text)
        main = self.main
        self.assertLess(main.index("Remove-LegacyData"), main.index("Remove-PruneToOne"))
        self.assertLess(main.index("Remove-PruneToOne"), main.index("Set-Verdict"))
        self.assertLess(main.index("Remove-PruneToOne"), main.index("Add-RollbackCopies"))
        self.assertLess(main.index("New-HandoffRam"), main.index("Install-FilesSequentially"))
        self.assertLess(main.index("Install-FilesSequentially"), main.index("Save-RamHandoff"))
        self.assertLess(main.index("Test-Installed"), main.index("Save-RamHandoff"))
        seq = self.text.split("function Install-FilesSequentially()", 1)[1].split("function Restart-AfterRollback()", 1)[0]
        free = self.text.split("function Clear-OldCopy(", 1)[1].split("function Install-FilesSequentially()", 1)[0]
        self.assertLess(free.index("killall"), free.index("cp /dev/null"))
        self.assertLess(free.index("cp /dev/null"), free.index("rm -f "))
        self.assertLess(free.index("$item.Done = $true"), free.index("rm -f "))
        ps_cmd = "".join(re.findall(r'"((?:[^"`]|`.)*)"', free.split("$cmd = ", 1)[1].split("$r = Invoke-RemoteRc", 1)[0]))
        ps_cmd = ps_cmd.replace("`$", "$").replace("$base", "codex_webui").replace("$(Remote-Quote $Cand.Dest)", INST.WEBUI_DEST)
        self.assertEqual(ps_cmd, INST.free_old_copy_command(INST.WEBUI_DEST))
        self.assertLess(seq.index("Clear-OldCopy $cand"), seq.rindex("Write-NewCopy $cand $new"))
        self.assertIn("InstallFailure", seq)
        prunes = self.text.split("function Remove-PruneToOne()", 1)[1].split("function Remove-LegacyData(", 1)[0]
        self.assertIn("Assert-Removable", self.text.split("function Remove-LegacyData(", 1)[1].split("# Measures /pkg/moosehead", 1)[0])
        self.assertIn("$LowFlashKeep", self.text.split("function Get-PruneToOneItems()", 1)[1].split("function Get-PruneToOneCredit()", 1)[0])
        for name in ("install_files_sequentially", "plan_install", "prune_backups_to_one",
                     "create_handoff_ram", "persist_ram_handoff", "restart_after_rollback"):
            self.assertIn(f"def {name}(", INST_SOURCE, name)

    def ps_function(self, name: str) -> str:
        match = re.search(rf"function {re.escape(name)}\(.*?\n}}\n", self.text, re.S)
        assert match, f"missing function {name}"
        return match.group(0)

    def test_452_measures_each_step_and_falls_back_to_tier2(self):
        """[PS1 STATIC] #452 (his install ran install_webui.ps1): the
        sequential install measures free flash before every file and picks
        the tier from that, not from the plan's running estimate; a tier-1
        write that runs out of flash removes its partial copy and frees the
        old copy (tier 2) before any rollback; a write that still runs out
        of flash prunes backups once and tries again; and the margin is the
        measured one, as in Python."""
        self.assertEqual(self.ps_scalar("NoSpaceText"), INST.NO_SPACE_TEXT)
        self.assertIn(f"$FlashSettleReads = {INST.FLASH_SETTLE_READS}\n", self.text)
        self.assertIn(f"$FlashSettleSeconds = {int(INST.FLASH_SETTLE_SECONDS)}\n", self.text)
        self.assertGreaterEqual(INST.FLASH_MARGIN_BYTES, 117964)   # jffs2 nospc_dirty_size on /data
        measure = self.ps_function("Measure-StepFlash")
        self.assertLess(measure.index("Measure-Flash"), measure.index("Start-Sleep"))
        self.assertIn("$FlashAvail -le $avail", measure)
        seq = self.ps_function("Install-FilesSequentially")
        # The tier comes from the flash measured at this step.
        self.assertLess(seq.index("Measure-StepFlash $need1"), seq.index("Write-NewCopy $cand $new"))
        self.assertIn("$tier2 = ($replace -and (($avail -lt $need1) -or $plannedStop))", seq)
        self.assertIn('KV "step_flash dest=$($cand.Dest) free=$avail need=$need1 tier=$tierShown"', seq)
        # Planned tiers only when the probe gives no answer.
        self.assertRegex(seq, r"if \(\$null -eq \$avail\) \{\s+\$tier2 = \(\$Tier2Dests -ccontains \$cand\.Dest\)")
        # Tier-1 ENOSPC: partial copy removed, then tier 2, before any throw.
        tier1 = seq.split("if (-not $tier2) {", 1)[1].split("\n        if ($tier2) {\n", 1)[0]
        self.assertIn("$reason.Contains($NoSpaceText)", tier1)
        self.assertLess(tier1.index('"rm -f " + (Remote-Quote $new)'), tier1.index("$tier2 = $true"))
        self.assertIn('KV "step_no_space dest=$($cand.Dest) tier=1"', tier1)
        self.assertLess(tier1.index("$tier2 = $true"), tier1.index("throw (New-Object InstallFailure"))
        self.assertIn("} elseif (Invoke-PruneForStep $cand.Dest) {", tier1)
        tier2 = seq.split("\n        if ($tier2) {\n", 1)[1].split("$r = Invoke-RemoteRc (\"mv -f \"", 1)[0]
        self.assertLess(tier2.index("Clear-OldCopy $cand"), tier2.index("Write-NewCopy $cand $new"))
        self.assertLess(tier2.index("Invoke-PruneForStep $cand.Dest"), tier2.index("throw (New-Object InstallFailure"))
        prune = self.ps_function("Invoke-PruneForStep")
        self.assertIn("if ($PrunedToOne) { return $false }", prune)
        self.assertIn("Remove-PruneToOne", prune)
        free = self.ps_function("Clear-OldCopy")
        self.assertIn("$Tier2Used.Add($Cand.Dest)", free)
        self.assertIn("$item.Done = $true", free)
        self.assertIn("if ($Tier2Used.Count -eq 0) { return }", self.ps_function("Restart-AfterRollback"))
        # Python carries the same steps under the same key=value names.
        for text in ('kv(f"step_flash dest={cand.dest} free={avail} need={need1} tier={2 if tier2 else 1}")',
                     'kv(f"step_no_space dest={cand.dest} tier=1")', 'kv(f"step_no_space dest={cand.dest} tier=2")',
                     'kv(f"low_flash_prune_for={dest}")', "tier2 = replace and (avail < need1 or planned_stop)"):
            self.assertIn(text, INST_SOURCE, text)

    def test_trap_guarantees_staging_cleanup(self):
        """[PS1 STATIC] unhandled terminating errors remove the owned stage."""
        main = self.main
        trap_at = main.index("trap {")
        self.assertLess(trap_at, main.index("New-StagingTree"))
        self.assertIn("Remove-StagingTree", main[trap_at:trap_at + 120])

    def test_turn_off_and_turn_on_parity_and_crlf(self):
        """[PS1 STATIC] install_webui.ps1 keeps CRLF, embeds the exact same
        TURN_OFF_SCRIPT and MELODIOUS_OFF_CHECK_CMD bytes as install_webui.py,
        and mirrors -TurnOff, -TurnOn, -Force, refusal, bootstrap, and Wi-Fi
        switchover."""
        raw = INSTALLER_PS1.read_bytes()
        self.assertIn(b"\r\n", raw)
        self.assertNotIn(b"\n", raw.replace(b"\r\n", b""), "install_webui.ps1 must use CRLF on every line")

        for sw in ("[switch]$TurnOff", "[switch]$TurnOn", "[switch]$Force"):
            self.assertIn(sw, self.text)
        self.assertEqual(self.ps_scalar("TurnOffScriptPath"), INST.TURN_OFF_SCRIPT_PATH)
        self.assertEqual(self.ps_scalar("MelodiousOffMarker"), INST.MELODIOUS_OFF_MARKER)
        self.assertEqual(self.ps_scalar("LegacyMelodiousOffMarker"), INST.LEGACY_MELODIOUS_OFF_MARKER)
        self.assertEqual(self.ps_here_string("MelodiousOffCheckCmd"), INST.MELODIOUS_OFF_CHECK_CMD)
        self.assertEqual(self.ps_here_string("TurnOffScript") + "\n", INST.TURN_OFF_SCRIPT)

        # GateScriptSpecs matches GATE_SCRIPT_SPECS destinations and modes in order.
        specs_block = self.text.split("$GateScriptSpecs = @(", 1)[1].split("\n)", 1)[0]
        ps_specs = re.findall(r'@\("([^"]+)",\s*"([^"]+)",\s*"([^"]+)",\s*"([^"]+)"\)', specs_block)
        py_specs = [
            (dest, mode, kind, str(local.relative_to(INST.PAYLOAD)).replace("\\", "/"))
            for dest, mode, kind, local in INST.GATE_SCRIPT_SPECS
        ]
        self.assertEqual(ps_specs, py_specs)

        # Mutual exclusions + normal-run refusal + TurnOff/TurnOn dispatch order.
        self.assertIn('if ($TurnOff -and $TurnOn)', self.text)
        self.assertIn('if ($Force -and -not $TurnOff)', self.text)
        self.assertIn('if ($CleanInstall) { throw "$modeFlag cannot be combined with -CleanInstall" }', self.text)
        self.assertIn('if ($NoApplyCloudRestart) { throw "$modeFlag cannot be combined with -NoApplyCloudRestart" }', self.text)
        main = self.main.replace("\r\n", "\n")
        self.assertLess(main.index("if ($TurnOff) { exit (Invoke-TurnOff) }"), main.index("Test-NotTurnedOff"))
        self.assertLess(main.index("if ($TurnOn) { exit (Invoke-TurnOn) }"), main.index("Test-NotTurnedOff"))
        self.assertLess(main.index("Test-NotTurnedOff"), main.index("Resolve-HubIdentity"))
        self.assertIn("Invoke-TurnOffBootstrap", self.text)
        self.assertIn("post_reboot_host=$wifiIp", self.text)
        self.assertIn("reboot_confirmed=", self.text)

        # EXPERIMENTAL disclaimer parity: identical banner bytes, printed
        # before any action, with an explicit non-interactive acknowledgment
        # gate and the warning folded into both confirmation prompts.
        self.assertEqual(
            self.ps_here_string("ExperimentalTurnOffWarning"), INST.EXPERIMENTAL_TURN_OFF_WARNING
        )
        self.assertIn("[switch]$IUnderstandExperimental", self.text)
        self.assertIn("if ($IUnderstandExperimental -and -not ($TurnOff -or $TurnOn))", self.text)
        banner_call = self.text.index("Warn-ExperimentalTurnOffOn\n")
        ack_gate = self.text.index("if ($NoPrompt -and -not $PreflightOnly -and -not $IUnderstandExperimental)")
        ssh_step = self.text.index('Step "Checking SSH"')
        self.assertLess(banner_call, ssh_step, "the EXPERIMENTAL banner must print before any action")
        self.assertLess(ack_gate, ssh_step, "the -NoPrompt ack gate must fire before any hub contact")
        for prompt in (
            "EXPERIMENTAL, not validated on live hardware. Turn Melodious off and restart the hub?",
            "EXPERIMENTAL, not validated on live hardware. Turn Melodious back on and restart the hub?",
        ):
            self.assertIn(prompt, self.text)
            self.assertIn(prompt, INST_SOURCE)


def shipped_ps1_files() -> list[Path]:
    """Every .ps1 in the repo tree, skipping hidden, virtualenv and build dirs."""
    skip = {"node_modules", "build", "venv", "__pycache__"}
    found = []
    for root, dirs, files in os.walk(REPO_ROOT):
        dirs[:] = sorted(d for d in dirs if not d.startswith(".") and d not in skip)
        found.extend(Path(root) / name for name in sorted(files) if name.lower().endswith(".ps1"))
    return found


@unittest.skipUnless(shutil.which("pwsh") and os.name == "posix", "[PS1 RUNTIME-OPTIONAL] needs pwsh and a POSIX /bin/sh")
class PowerShellRemoteQuote(unittest.TestCase):
    """[PS1 RUNTIME-OPTIONAL] Remote-Quote, taken from the script and run
    under pwsh, quotes for the hub's sh: every value comes back unchanged
    through a real /bin/sh, including the nested
    quotes of the Harmony-NG restore command (Sprint 2 matrix, state ng: the
    old quoting made that command a shell syntax error)."""

    VALUES = ["plain", "/usr/sbin/dropbearkey", "it's", "a'b'c", "'", "''", 'say "hi"', "x y $HOME `id`"]

    def test_values_survive_a_real_shell(self):
        driver = r"""
$path = '__PS1__'; $t = $null; $e = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($path, [ref]$t, [ref]$e)
foreach ($fn in $ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true)) {
    if (@("Remote-Quote", "Get-HarmonyNgRemoveCommand") -contains $fn.Name) { Invoke-Expression $fn.Extent.Text }
}
$HarmonyNgBackupPrefix = "/data/codex-backups/harmony-ng-"
$vals = Get-Content -Raw '__VALS__' | ConvertFrom-Json
$links = [ordered]@{ "/usr/sbin/dropbearkey" = "/data/dropbearmulti" }
ConvertTo-Json -Compress -InputObject @{ quoted = @($vals | ForEach-Object { Remote-Quote $_ }); ng = (Get-HarmonyNgRemoveCommand $links) }
"""
        with tempfile.TemporaryDirectory() as tmp:
            vals = Path(tmp) / "vals.json"
            vals.write_text(json.dumps(self.VALUES))
            proc = subprocess.run(["pwsh", "-NoProfile", "-Command",
                                   driver.replace("__PS1__", str(INSTALLER_PS1)).replace("__VALS__", str(vals))],
                                  capture_output=True, text=True, timeout=120, check=False)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        out = json.loads(proc.stdout)
        for value, quoted in zip(self.VALUES, out["quoted"]):
            got = subprocess.run(["/bin/sh", "-c", f"printf %s {quoted}"], capture_output=True, text=True, check=True).stdout
            self.assertEqual(got, value)
        # The whole Harmony-NG command parses under sh, and the restore
        # script it writes is the same text Python's command writes.
        ng = out["ng"]
        self.assertEqual(subprocess.run(["/bin/sh", "-n", "-c", ng], capture_output=True).returncode, 0, ng)
        def restore_text(cmd: str) -> str:
            part = cmd.split("printf '%s\\n' ", 1)[1].split(' > "$B/restore.sh"', 1)[0]
            return subprocess.run(["/bin/sh", "-c", f"printf '%s\\n' {part}"], capture_output=True, text=True, check=True).stdout
        # Both restore scripts, run against a scratch root, put the same link back.
        py = INST.harmony_ng_remove_command({"/usr/sbin/dropbearkey": "/data/dropbearmulti"})
        made = []
        for cmd in (ng, py):
            with tempfile.TemporaryDirectory() as root:
                (Path(root) / "usr/sbin").mkdir(parents=True)
                script = restore_text(cmd).replace("/usr/sbin/", f"{root}/usr/sbin/")
                subprocess.run(["/bin/sh", "-c", script], check=True)
                made.append(os.readlink(Path(root) / "usr/sbin/dropbearkey"))
        self.assertEqual(made, ["/data/dropbearmulti", "/data/dropbearmulti"])


class PowerShell51Encoding(unittest.TestCase):
    """[PS1 STATIC] every shipped .ps1 decodes the same under Windows
    PowerShell 5.1 as under pwsh 7 (no pwsh run).

    Windows PowerShell 5.1 reads a script without a byte order mark as
    Windows-1252, not UTF-8. A UTF-8 em dash (E2 80 94) then becomes three
    characters, the last of which (0x94, a right double quote) PowerShell
    treats as a string delimiter, so the script stops parsing (issue #139).
    A script is safe only if it is pure ASCII or starts with a UTF-8 BOM.
    """

    UTF8_BOM = b"\xef\xbb\xbf"

    def test_shipped_ps1_are_ascii_or_bom_prefixed(self):
        scripts = shipped_ps1_files()
        names = {path.name for path in scripts}
        self.assertIn("install_webui.ps1", names)
        self.assertIn("restore_backup.ps1", names)
        problems = []
        for path in scripts:
            raw = path.read_bytes()
            rel = path.relative_to(REPO_ROOT)
            if raw.startswith(self.UTF8_BOM):
                try:
                    raw.decode("utf-8")
                except UnicodeDecodeError as exc:
                    problems.append(f"{rel}: has a UTF-8 BOM but is not valid UTF-8 ({exc})")
                continue
            for number, line in enumerate(raw.split(b"\n"), 1):
                bad = sorted({byte for byte in line if byte > 0x7F})
                if bad:
                    problems.append(
                        f"{rel}:{number}: non-ASCII bytes {' '.join(f'{b:02X}' for b in bad)} "
                        f"in a file without a UTF-8 BOM: {line.strip()[:80]!r}"
                    )
        self.assertEqual(
            problems, [],
            "Windows PowerShell 5.1 reads these as Windows-1252; use ASCII or add a UTF-8 BOM:\n"
            + "\n".join(problems),
        )


@unittest.skipUnless(shutil.which("pwsh"),
                     "[PS1 RUNTIME-OPTIONAL] pwsh not installed; left to Main")
class PowerShellRuntimeParse(unittest.TestCase):
    """[PS1 RUNTIME-OPTIONAL] pwsh AST parse: the script must parse cleanly
    and expose the contract parameters. No installer logic is executed."""

    def test_script_parses_and_exposes_contract_parameters(self):
        ps_code = (
            "$tokens = $null; $errors = $null\n"
            "$ast = [System.Management.Automation.Language.Parser]::ParseFile("
            f"'{INSTALLER_PS1}', [ref]$tokens, [ref]$errors)\n"
            "if ($errors.Count -gt 0) { $errors | ForEach-Object { "
            "Write-Error $_.Message }; exit 1 }\n"
            "$pb = $ast.Find({ param($n) $n -is "
            "[System.Management.Automation.Language.ParamBlockAst] }, $true)\n"
            "($pb.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath }) "
            "-join ','\n"
        )
        proc = subprocess.run(
            ["pwsh", "-NoProfile", "-Command", ps_code],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=120,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", "replace"))
        names = proc.stdout.decode("utf-8", "replace").strip().split(",")
        for required in ("HubHost", "PreflightOnly", "CleanInstall", "MqttPassword", "MultiRemote", "TwoScreen"):
            self.assertIn(required, names)


PS1_SEQUENTIAL_DRIVER = r"""
$ErrorActionPreference = "Stop"
class InstallFailure : System.Exception { InstallFailure([string]$m) : base($m) {} }
$path = '__PS1__'
$tokens = $null; $errors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
if ($errors.Count -gt 0) { $errors | ForEach-Object { Write-Error $_.Message }; exit 1 }
# The installer's own functions, unmodified, taken from the script.
$want = @("Get-FlashMargin", "Measure-StepFlash", "Get-ClearTempCommand", "Invoke-TempWrite", "Write-NewCopy", "Invoke-PruneForStep", "Clear-OldCopy", "Install-FilesSequentially")
$found = @{}
foreach ($fn in $ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true)) {
    if ($want -contains $fn.Name) { $found[$fn.Name] = $fn.Extent.Text }
}
foreach ($name in $want) {
    if (-not $found.ContainsKey($name)) { Write-Error "install_webui.ps1 has no function $name"; exit 1 }
    Invoke-Expression $found[$name]
}
$text = [IO.File]::ReadAllText($path)
foreach ($v in "FlashMarginBytes", "FlashMarginPercent", "FlashSettleReads", "FlashSettleSeconds", "NoSpaceText", "NewSuffix") {
    $m = [regex]::Match($text, "(?m)^\`$$v = (.+?)\r?$")
    if (-not $m.Success) { Write-Error "install_webui.ps1 has no `$$v"; exit 1 }
    Set-Variable -Name $v -Value (Invoke-Expression $m.Groups[1].Value) -Scope Script
}
# #575: the installer's first hub command, exactly as shipped.
$m = [regex]::Match($text, "(?s)\`$TrimBreadcrumbCommand = @'\r?\n(.*?)\r?\n'@")
if (-not $m.Success) { Write-Error "install_webui.ps1 has no `$TrimBreadcrumbCommand"; exit 1 }
$TrimBreadcrumbCommand = $m.Groups[1].Value
$Stage = "/var/volatile/codex-install-fake01"

# Everything around them: a fake hub whose flash behaves as Hub 1's real
# jffs2 was measured to (no write succeeds under 106,496 reported free).
function Remote-Quote($t) { return [string]$t }
function Step($t) { }
function Info($t) { }
function KV($t) { $script:Log.Add([string]$t) | Out-Null }
function Start-Sleep($Seconds) { $script:Sleeps++ }
function Add-NewCopyLink($Cand, $New) { return $false }
function Measure-Flash() { $script:FlashAvail = [long]$Hub.Avail }
function Get-ActiveCandidates() { return $script:Cands }
function Get-PruneToOneItems() { return $script:Prunable }
function Remove-PruneToOne() {
    $script:PrunedToOne = $true
    $Hub.Avail += [long]$script:PruneFrees
    $script:Prunable = @()
    $Hub.Events.Add("prune") | Out-Null
}
function Invoke-RemoteRc($Command, $InputBytes, $Timeout) {
    # No scenario here leaves anything odd at a temporary name, so clearing it
    # is a no-op (InterruptedInstallRetry covers what else can be there).
    $c = [string]$Command -creplace '^if \[ -L \S+ \] .*?; fi; rm -f \S+ && ', ''
    $ok = @{ Code = 0; Out = ""; Err = "" }
    if ($c -eq $TrimBreadcrumbCommand) {
        # #575: the installer's first hub command trims an oversized
        # last-boot.log; no fake hub state carries one, so it is a no-op.
        return $ok
    }
    if ($c.StartsWith("killall ")) {
        $Hub.Events.Add("killall " + $c.Split(' ')[1]) | Out-Null
        $m = [regex]::Match($c, "until cp /dev/null (\S+) 2>/dev/null")
        if (-not $m.Success) { return $ok }
        $p = $m.Groups[1].Value
        if ($Hub.Busy -contains $p) { return @{ Code = 1; Out = ""; Err = "" } }
        if ($Hub.Files.ContainsKey($p)) { $Hub.Avail += [long]$Hub.Files[$p]; $Hub.Files[$p] = [long]0 }
        $Hub.Events.Add("emptied $p") | Out-Null
        return @{ Code = 0; Out = "emptied`n"; Err = "" }
    }
    if ($c.StartsWith("rm -f ")) {
        $p = $c.Substring(6)
        if ($Hub.Files.ContainsKey($p)) { $Hub.Avail += [long]$Hub.Files[$p]; $Hub.Files.Remove($p) }
        $Hub.Events.Add("rm $p") | Out-Null
        return $ok
    }
    if ($c.StartsWith("mv -f ")) {
        $src = $c.Split(' ')[2]; $dst = $c.Split(' ')[3]
        if ($Hub.Files.ContainsKey($dst)) { $Hub.Avail += [long]$Hub.Files[$dst] }
        $Hub.Files[$dst] = $Hub.Files[$src]; $Hub.Files.Remove($src)
        $Hub.Events.Add("mv $dst") | Out-Null
        return $ok
    }
    if ($c.StartsWith("cp ")) {
        $dst = $c.Split(' ')[2]
        $dest = $dst.Substring(0, $dst.Length - $NewSuffix.Length)
        $cand = $null
        foreach ($x in $script:Cands) { if ($x.Dest -eq $dest) { $cand = $x } }
        $cost = [long]$cand.FlashBytes
        $forced = ($Hub.Fail.ContainsKey($dest) -and ($Hub.Fail[$dest] -gt 0) -and $Hub.Files.ContainsKey($dest))
        if ($forced) { $Hub.Fail[$dest] = $Hub.Fail[$dest] - 1 }
        if ($forced -or (($Hub.Avail - $cost) -lt $Hub.Floor)) {
            $wrote = [long][Math]::Max(0, $Hub.Avail - $Hub.Floor)
            if ($forced) { $wrote = [long]0 }
            $Hub.Files[$dst] = $wrote; $Hub.Avail -= $wrote
            $Hub.Events.Add("nospace $dest") | Out-Null
            return @{ Code = 1; Out = ""; Err = "cp: write error: No space left on device`n" }
        }
        $Hub.Avail -= $cost; $Hub.Files[$dst] = $cost
        $Hub.Events.Add("cp $dest") | Out-Null
        return @{ Code = 0; Out = "$($cand.Md5)  $dst`n"; Err = "" }
    }
    throw "fake hub: unexpected command $c"
}
function New-Cand($Dest, $Action, [long]$Flash, [long]$OldFlash) {
    return @{ Dest = $Dest; Action = $Action; FlashBytes = $Flash; OldFlash = $OldFlash; LinkSource = ""; Linked = $false
              LinkBytes = 0; StagedName = "00-x"; Mode = "644"; Bytes = $Flash * 2; Md5 = ("ab" * 16) }
}
function Invoke-Scenario($Name, [long]$Avail, $Cands, $Fail, [long]$PruneFrees, $Planned, $Busy = @()) {
    $script:Hub = @{ Avail = $Avail; Floor = [long]106496; Files = @{}; Fail = $Fail; Busy = @($Busy); Events = [System.Collections.ArrayList]::new() }
    $script:Cands = @($Cands)
    $script:Log = [System.Collections.ArrayList]::new()
    $script:Sleeps = 0
    $script:NewCopies = [System.Collections.ArrayList]::new()
    $script:Changed = [System.Collections.ArrayList]::new()
    $script:Tier2Dests = @($Planned)
    $script:Tier2Used = [System.Collections.ArrayList]::new()
    $script:PrunedToOne = $false
    $script:PruneFrees = $PruneFrees
    $script:Prunable = @()
    if ($PruneFrees -gt 0) { $script:Prunable = @(@{ Path = "/data/codex/resource-backups/20260101_000000" }) }
    foreach ($c in $script:Cands) {
        if ($c.Action -eq "replace") { $Hub.Files[$c.Dest] = [long]$c.OldFlash }
        $Changed.Add(@{ Dest = $c.Dest; Done = $false }) | Out-Null
    }
    $err = ""
    try { Install-FilesSequentially } catch { $err = $_.Exception.GetType().Name + ": " + $_.Exception.Message }
    $done = @(); foreach ($i in $Changed) { if ($i.Done) { $done += $i.Dest } }
    return @{ name = $Name; error = $err; log = @($Log); events = @($Hub.Events); avail = $Hub.Avail
              tier2 = @($Tier2Used); done = $done; left = @($NewCopies); pruned = $PrunedToOne; sleeps = $Sleeps }
}
$A = "/data/codex/init.sh"; $B = "/pkg/codexactivity/codexactivity.lua"; $W = "/data/codex/bin/codex_webui"
$N = "/data/codex/webos_service.sh"
$results = @()
$results += Invoke-Scenario "his_case" 245760 @((New-Cand $A replace 3368 3368), (New-Cand $B replace 139568 139568), (New-Cand $W replace 884364 884364)) @{} 0 @($W)
$results += Invoke-Scenario "tier1_no_space" 900000 @((New-Cand $A replace 3368 3368), (New-Cand $B replace 139568 139568)) @{ $B = 1 } 0 @()
$results += Invoke-Scenario "tier2_prunes" 250000 @(,(New-Cand $W replace 884364 700000)) @{} 100000 @($W)
$results += Invoke-Scenario "nothing_helps" 250000 @((New-Cand $A replace 3368 3368), (New-Cand $W replace 884364 700000)) @{} 0 @($W)
$results += Invoke-Scenario "new_file_prunes" 150000 @(,(New-Cand $N create 50000 0)) @{} 100000 @()
$results += Invoke-Scenario "still_running" 250000 @((New-Cand $A replace 3368 3368), (New-Cand $W replace 884364 884364)) @{} 0 @($W) @($W)
ConvertTo-Json -InputObject $results -Depth 6 -Compress
"""


@unittest.skipUnless(shutil.which("pwsh"),
                     "[PS1 RUNTIME-OPTIONAL] pwsh not installed; left to Main")
class PowerShellRuntimeSequential452(unittest.TestCase):
    """[PS1 RUNTIME-OPTIONAL] #452 (his install ran install_webui.ps1): the
    script's own Install-FilesSequentially and its helpers, taken from the
    file unmodified and run under pwsh against a fake hub whose flash
    refuses writes under 106,496 reported free, as Hub 1's did."""

    A = "/data/codex/init.sh"
    B = "/pkg/codexactivity/codexactivity.lua"
    W = "/data/codex/bin/codex_webui"
    N = "/data/codex/webos_service.sh"

    @classmethod
    def setUpClass(cls):
        proc = subprocess.run(
            ["pwsh", "-NoProfile", "-Command", PS1_SEQUENTIAL_DRIVER.replace("__PS1__", str(INSTALLER_PS1))],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=180, check=False,
        )
        if proc.returncode != 0:
            raise AssertionError(proc.stderr.decode("utf-8", "replace") or proc.stdout.decode("utf-8", "replace"))
        cls.results = {r["name"]: r for r in json.loads(proc.stdout.decode("utf-8"))}

    def test_his_case_frees_the_old_copy_instead_of_running_out(self):
        """codexactivity.lua at the free flash where Hub 1 reproduced his
        error: measured, sent to tier 2, installed; no write ran out."""
        r = self.results["his_case"]
        self.assertEqual(r["error"], "")
        self.assertEqual(r["tier2"], [self.B, self.W])
        self.assertEqual(r["done"], [self.A, self.B, self.W])
        self.assertFalse([e for e in r["events"] if e.startswith("nospace")], r["events"])
        need = 139568 + INST.flash_margin(139568)
        self.assertIn(f"step_flash dest={self.B} free=245760 need={need} tier=2", r["log"])
        self.assertIn(f"step_flash dest={self.A} free=245760 need={3368 + INST.flash_margin(3368)} tier=1", r["log"])
        self.assertEqual(r["left"], [])
        self.assertEqual(r["avail"], 245760)

    def test_tier1_out_of_flash_falls_back_to_tier2_for_that_file(self):
        r = self.results["tier1_no_space"]
        self.assertEqual(r["error"], "")
        self.assertIn(f"step_no_space dest={self.B} tier=1", r["log"])
        b_events = [e for e in r["events"] if self.B in e]
        self.assertEqual(b_events, [f"nospace {self.B}", f"rm {self.B}.codex-new", f"emptied {self.B}",
                                    f"rm {self.B}", f"cp {self.B}", f"mv {self.B}"])
        self.assertEqual(r["tier2"], [self.B])
        self.assertEqual([e for e in r["events"] if self.A in e], [f"cp {self.A}", f"mv {self.A}"])

    def test_tier2_out_of_flash_prunes_backups_and_tries_again(self):
        r = self.results["tier2_prunes"]
        self.assertEqual(r["error"], "")
        self.assertTrue(r["pruned"])
        self.assertIn(f"low_flash_prune_for={self.W}", r["log"])
        self.assertEqual(r["events"], ["killall codex_webui", f"emptied {self.W}", f"rm {self.W}",
                                       f"nospace {self.W}", f"rm {self.W}.codex-new", "prune",
                                       f"cp {self.W}", f"mv {self.W}"])

    def test_when_nothing_helps_it_fails_with_the_file_marked_for_rollback(self):
        r = self.results["nothing_helps"]
        self.assertTrue(r["error"].startswith("InstallFailure: could not write"), r["error"])
        self.assertIn(INST.NO_SPACE_TEXT, r["error"])
        self.assertEqual(r["done"], [self.A, self.W])        # both restored by the rollback
        self.assertEqual(r["left"], [self.W + ".codex-new"])  # removed by the rollback
        self.assertEqual(r["tier2"], [self.W])                # services restarted after it

    def test_old_copy_still_running_is_left_untouched(self):
        r = self.results["still_running"]
        self.assertTrue(r["error"].startswith("InstallFailure: could not free"), r["error"])
        self.assertIn("codex_webui is still running", r["error"])
        self.assertEqual(r["done"], [self.A])                 # codex_webui was never touched
        self.assertFalse([e for e in r["events"] if e in (f"rm {self.W}", f"emptied {self.W}")], r["events"])
        self.assertEqual(r["tier2"], [self.W])                # so the services are started again

    def test_new_file_out_of_flash_prunes_backups_and_tries_again(self):
        r = self.results["new_file_prunes"]
        self.assertEqual(r["error"], "")
        self.assertEqual(r["events"], [f"nospace {self.N}", f"rm {self.N}.codex-new", "prune",
                                       f"cp {self.N}", f"mv {self.N}"])
        self.assertEqual(r["tier2"], [])


# ha-melodious#60: an install cut off while it writes <dest>.codex-new beside a
# file under /usr, /etc, /opt or /pkg left a file its own cleanup then refused
# to remove, so every retry stopped there. The scenarios in
# InterruptedInstallRetry run on both installers against the same FakeHub.
SSH_WRAPPER = "/usr/sbin/dropbear"
USER_FILE = "/data/resources/DeviceList.json"
PS1_MAIN = "# ------------------------------------------------------------------ main"
PS1_SEAMS = r"""
$ErrorView = "NormalView"
$Payload = '__PAYLOAD__'
$HubSocket = [Net.Sockets.TcpClient]::new('127.0.0.1', __PORT__)
$HubReader = [IO.StreamReader]::new($HubSocket.GetStream())
$HubWriter = [IO.StreamWriter]::new($HubSocket.GetStream())
$HubWriter.AutoFlush = $true
function Invoke-RemoteRc([string]$Command, [byte[]]$InputBytes = $null, [int]$TimeoutMs = 90000) {
    $body = ""
    if ($null -ne $InputBytes) { $body = [Convert]::ToBase64String($InputBytes) }
    $HubWriter.WriteLine([Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($Command)) + " " + $body)
    $reply = $HubReader.ReadLine().Split(" ")
    if ($reply[0] -eq "timeout") { throw "ssh timed out after $TimeoutMs ms running: $Command" }
    $text = @($reply[1..2] | ForEach-Object { [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($_)) })
    return @{ Code = [int]$reply[0]; Out = $text[0]; Err = $text[1] }
}
# Quotes only what shlex.quote does, so both installers send FakeHub the same
# text; PowerShellRemoteQuote runs the script's own through a real sh.
function Remote-Quote([string]$Value) {
    if ($Value -cmatch '^[A-Za-z0-9_@%+=:,./-]+$') { return $Value }
    return "'" + $Value.Replace("'", "'\''") + "'"
}
function Get-KnownHubsByHost { return @{} }
function New-StageSuffix() { return "fake01" }
function Wait-TcpPort([string]$TargetHost, [int]$TargetPort, [int]$Seconds, [string]$Label) { }
function Start-Sleep { }

"""
# Hands each [class, path] to the real cleanup, as a scan result would.
PS1_GUARD_MAIN = r"""
Build-Inventory
Invoke-DestinationProbe
foreach ($item in (Get-Content -Raw -LiteralPath '__ITEMS__' | ConvertFrom-Json)) {
    $LegacyItems.Clear()
    $LegacyItems.Add(@{ Class = $item[0]; Path = $item[1]; Bytes = [long]1; Files = [long]1 }) | Out-Null
    $said = ""
    try { Remove-LegacyData } catch { $said = $_.Exception.Message }
    KV "guard=$said"
}
"""


class PwshInstallerHarness(InstallerHarness):
    """Runs the whole install_webui.ps1 under PowerShell against a FakeHub.

    The script is the shipped one with PS1_SEAMS added just before its main
    flow. That replaces only the seams InstallerHarness patches: the ssh
    transport (a local socket to FakeHub.dispatch), the port wait, sleep, the
    staging suffix and this computer's saved hub records. It also quotes names
    as Python does, because FakeHub matches commands as text.
    """

    SHELL = "pwsh"

    def run(self, argv: list[str]) -> tuple[int, str, str]:
        flags = ["-" + "".join(part.capitalize() for part in arg[2:].split("-")) if arg.startswith("--") else arg
                 for arg in argv]
        return self.run_script([*flags, "-DropbearMulti", str(INST.PAYLOAD / "bin" / "dropbearmulti")])

    def run_script(self, flags: list[str], main: str | None = None) -> tuple[int, str, str]:
        """`main`, when given, runs in place of the script's own main flow."""
        functions, marker, own_main = INSTALLER_PS1.read_bytes().decode("utf-8").partition(PS1_MAIN)
        assert marker, "install_webui.ps1 has no main marker"
        broken: list[Exception] = []

        def answer(line: bytes) -> str:
            command, body = (base64.b64decode(part) for part in line.rstrip(b"\r\n").split(b" "))
            text = command.decode("utf-8").replace("\r\n", "\n")
            try:
                if text == f"cat {INST.USB_ETH_CONF} 2>/dev/null":  # run_remote_raw's, in Python
                    return "1  "
                code, out, err = self.hub.dispatch(text, body or None)
            except subprocess.TimeoutExpired:
                return "timeout"
            except Exception as exc:  # raised again below, in the test
                broken.append(exc)
                return "97  "
            return " ".join([str(code), *(base64.b64encode(t.encode("utf-8")).decode() for t in (out, err))])

        def serve() -> None:
            try:
                conn, _addr = server.accept()
                with conn, conn.makefile("rwb") as stream:
                    for line in stream:
                        stream.write(answer(line).encode("ascii") + b"\n")
                        stream.flush()
            except OSError:
                pass  # the script ended, or never connected

        with socket.create_server(("127.0.0.1", 0)) as server:
            server.settimeout(120)
            seams = PS1_SEAMS.replace("__PAYLOAD__", str(INST.PAYLOAD)).replace("__PORT__", str(server.getsockname()[1]))
            script = Path(self._tmpdir) / "install_webui.ps1"
            script.write_bytes((functions + seams + (marker + own_main if main is None else main)).encode("utf-8"))
            thread = threading.Thread(target=serve, daemon=True)
            thread.start()
            proc = subprocess.run(
                [self.SHELL, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", str(script), *flags],
                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=300, check=False,
            )
            thread.join(10)
        if broken:
            raise broken[0]
        return proc.returncode, proc.stdout.decode("utf-8", "replace"), proc.stderr.decode("utf-8", "replace")


def protected_destinations() -> list[str]:
    """Every installer destination under a never-remove prefix, from the inventory."""
    inst = INST.Installer.__new__(INST.Installer)
    inst.args = INST.parse_args(["--hub-host", FAKE_HUB_HOST])
    inst.hub_id = FAKE_HUB_ID
    inst.build_inventory()
    prefixes = tuple(prefix + "/" for prefix in INST.NEVER_REMOVE_PREFIXES)
    return [cand.dest for cand in inst.candidates if cand.dest.startswith(prefixes)]


def before_command(hub: FakeHub, matches, action) -> None:
    """Run `action` once, just before the first command `matches` accepts."""
    dispatch, todo = hub.dispatch, [action]

    def hooked(command: str, input_bytes: bytes | None = None):
        if todo and matches(command):
            todo.pop()()
        return dispatch(command, input_bytes)

    hub.dispatch = hooked


def put_link(hub: FakeHub, path: str, target: str) -> None:
    hub.symlinks.add(path)
    hub.link_targets[path] = target


def files(hub: FakeHub) -> dict[str, tuple[bytes, str]]:
    """Every persistent file's bytes and mode."""
    return {path: (entry["data"], entry["mode"]) for path, entry in hub.fs.items() if not hub.is_staged(path)}


class InterruptedInstallRetry:
    """ha-melodious#60, for one installer. A PowerShell run takes seconds, so
    those subclasses group the leftovers and run every STEPth case."""

    harness_class: type[InstallerHarness] = InstallerHarness
    STEP = 1

    @classmethod
    def runtime(cls) -> str:
        return f"Python {platform.python_version()}"

    @classmethod
    def setUpClass(cls) -> None:
        print(f"[{cls.__name__}] {cls.runtime()} on {platform.platform()}", file=sys.stderr)

    def install(self, hub: FakeHub, *flags: str) -> tuple[int, str, str]:
        harness = self.harness_class(hub)
        self.addCleanup(harness.close)
        return harness.run(["--key-path", harness.key_path, *flags])

    def assert_error(self, text: str, stderr: str) -> None:
        """`text` is in the error, however PowerShell wrapped and coloured it."""
        said, wanted = (re.sub(r"\x1b\[[0-9;]*m|\s+", "", value) for value in (stderr, text))
        self.assertIn(wanted, said, stderr)

    def upgrade(self, hub: FakeHub, *flags: str) -> tuple[int, str, str]:
        return self.install(hub, "--hub-host", FAKE_HUB_HOST, "--no-prompt", "--no-apply-cloud-restart", *flags)

    def wizard_install(self, hub: FakeHub) -> tuple[int, str, str]:
        """The Setup Wizard's arguments (desktop/src/wizard/installer.js, buildInstallerArgs)."""
        return self.install(hub, "--hub-host", FAKE_HUB_HOST, "--hub-id", FAKE_HUB_ID, "--no-prompt", "--mqtt-disabled",
                            "--remove-root-tool-leftovers", "--dropbear-release", "v2.6.0")

    def wizard_hub(self) -> FakeHub:
        """The reporter's hub: SSH runs through the root tool's wrapper, and
        nothing of ours is in /data/codex, hub_id included."""
        hub = FakeHub()
        for path, data, mode in (
            (INST.ROOT_TOOL_DROPBEAR, PythonInstallerFlash.DROPBEAR, "755"),
            (SSH_WRAPPER, ROOT_TOOL_WRAPPER, "755"),
            ("/usr/sbin/dropbearkey", b'#!/bin/sh\nexec /data/rootssh/bin/dropbearkey "$@"\n', "755"),
            ("/etc/init.d/rcS.local", b"stock rcS.local\n", "755"),
            ("/opt/luaworks/tasks/connectserver/netservicestarter.lua", b"-- stock netservicestarter\n", "644"),
            ("/etc/tdeenable", b"1\n", "644"),
        ):
            hub.fs[path] = {"data": data, "mode": mode}
        return hub

    def installed_hub(self) -> FakeHub:
        """An installed hub with a live regular file at every destination."""
        hub = FakeHub()
        prime_upgrade_hub(hub)
        for dest in protected_destinations():
            hub.fs.setdefault(dest, {"data": f"fake-original {dest}\n".encode(), "mode": "644"})
        hub.fs[USER_FILE] = {"data": b'{"devices":[]}', "mode": "644"}
        return hub

    def low_flash_hub(self) -> FakeHub:
        """A nearly full hub: files are replaced one at a time, and
        codexactivity.lua only after its old copy is freed (tier 2)."""
        low = PythonInstallerLowFlash452("test_his_nine_files_install_where_rc2_ran_out_of_flash")
        low.hub = FakeHub()
        low.seed_rc1_hub(low._failed_at_avail())
        low.hub.fs[USER_FILE] = {"data": b'{"devices":[]}', "mode": "644"}
        return low.hub

    def assert_only_renamed_over(self, hub: FakeHub, dest: str) -> None:
        """Nothing removed, emptied or wrote the live file but the verified rename."""
        kinds = ("rm", "rm_rf", "emptied", "persistent_write", "install_file")
        touched = [event for event in hub.events if event[0] in kinds and event[1] == dest]
        self.assertIn(touched, ([], [("persistent_write", dest), ("install_file", dest, False)]))

    def assert_first_install_finished(self, hub: FakeHub, code: int, stdout: str, stderr: str) -> None:
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertEqual(hub.fs["/data/codex/hub_id"]["data"], (FAKE_HUB_ID + "\n").encode())
        self.assertEqual(hub.fs[INST.WEBUI_DEST]["data"], (INST.PAYLOAD / "bin" / "codex_webui").read_bytes())
        self.assertEqual(hub.fs[SSH_WRAPPER]["data"], (INST.PAYLOAD / "scripts" / "dropbear").read_bytes())
        self.assertEqual(hub.fs[INST.ROOT_TOOL_DROPBEAR]["data"], PythonInstallerFlash.DROPBEAR)
        self.assertIs(hub.fs[INST.DROPBEAR_DEST], hub.fs[INST.ROOT_TOOL_DROPBEAR])  # one file, two names
        self.assertEqual(hub.leftovers(), [])
        self.assert_only_renamed_over(hub, SSH_WRAPPER)

    def test_a_first_install_cut_off_in_phase_one_finishes_on_one_retry(self):
        """The reported case: the link dies as soon as dropbear.codex-new is
        written. Then at the last file, when every new copy is a leftover, the
        one hard-linked to the running Dropbear too. One retry finishes, and
        the wrapper SSH runs through is only replaced by the verified rename."""
        hub = self.wizard_hub()
        self.assert_first_install_finished(hub, *self.wizard_install(hub))

        size = len((INST.PAYLOAD / "scripts" / "dropbear").read_bytes())
        for cut_at in (SSH_WRAPPER, INST.WEBUI_DEST)[::self.STEP]:
            with self.subTest(cut_at=cut_at):
                hub, last = self.wizard_hub(), cut_at + INST.NEW_SUFFIX
                dispatch = hub.dispatch

                def dying_link(command: str, input_bytes: bytes | None = None):
                    if last not in hub.fs:
                        reply = dispatch(command, input_bytes)
                        if last not in hub.fs:
                            return reply
                    raise subprocess.TimeoutExpired(command, 90)

                hub.dispatch = dying_link
                code, stdout, stderr = self.wizard_install(hub)
                self.assertNotEqual(code, 0, stdout)
                self.assertIn(last, hub.leftovers())
                self.assertEqual(hub.fs[SSH_WRAPPER]["data"], ROOT_TOOL_WRAPPER)

                # The hub is restarted (its RAM staging goes) and setup is run again.
                hub.dispatch = dispatch
                for path in hub.paths_under_stage():
                    del hub.fs[path]
                hub.events.clear()
                code, stdout, stderr = self.wizard_install(hub)
                self.assert_first_install_finished(hub, code, stdout, stderr)
                new = SSH_WRAPPER + INST.NEW_SUFFIX
                self.assertIn(f"removed_legacy class=install_temp bytes={size} files=1 path={new}", stdout)

    def test_leftovers_beside_every_protected_destination_are_cleaned(self):
        """Both suffixes at every destination under a never-remove prefix, each
        beside its live file. Files that only look alike stay."""
        dests = protected_destinations()
        self.assertGreaterEqual(len(dests), 9, dests)
        leftovers = [dest + suffix for dest in dests for suffix in (INST.NEW_SUFFIX, INST.RESTORE_SUFFIX)]
        lookalikes = ["/usr/sbin/other.codex-new", "/usr/sbin/DROPBEAR.codex-new", "/usr/sbin/dropbear.CODEX-NEW",
                      "/etc/passwd.codex-rb", "/data/codex/other.codex-new", USER_FILE + ".codex-new"]
        for group in [[path] for path in leftovers] if self.STEP == 1 else [leftovers]:
            with self.subTest(leftovers=group):
                hub = self.installed_hub()
                hub.fs.update({path: {"data": b"cut off", "mode": "644"} for path in group})
                hub.fs.update({path: {"data": b"not ours", "mode": "644"} for path in lookalikes})
                code, stdout, stderr = self.upgrade(hub)
                self.assertEqual(code, 0, stderr or stdout)
                for path in group:
                    self.assertIn(f"removed_legacy class=install_temp bytes=7 files=1 path={path}", stdout)
                for path in lookalikes:
                    self.assertEqual(hub.fs.pop(path)["data"], b"not ours", path)
                self.assertEqual(hub.leftovers(), [])
                for dest in dests:
                    self.assert_only_renamed_over(hub, dest)

    def guard_says(self, hub: FakeHub, items: list[tuple[str, str]]) -> list[str]:
        """After a real probe, hand each (class, path) to the real cleanup as a
        scan result: "" when it was removed, or the refusal."""
        installer = INST.Installer(INST.parse_args(["--hub-host", FAKE_HUB_HOST, "--key-path", "unused"]))
        installer.hub_id = FAKE_HUB_ID
        installer.run_remote_rc = lambda command, input_bytes=None, timeout=90: hub.dispatch(command, input_bytes)
        said = []
        with contextlib.redirect_stdout(io.StringIO()):
            installer.build_inventory()
            installer.probe_destinations()
            for kind, path in items:
                installer.legacy_items = [{"class": kind, "path": path, "bytes": 1, "files": 1}]
                try:
                    installer.clean_legacy_data()
                    said.append("")
                except RuntimeError as exc:
                    said.append(str(exc))
        return said

    def test_the_guard_lets_only_this_runs_own_leftovers_go(self):
        """Neither the suffix, the folder nor being in a scan result is enough:
        only install_temp, at the exact name the probe found a regular file."""
        hub = self.installed_hub()
        ours = SSH_WRAPPER + INST.NEW_SUFFIX
        sole_copy = "/etc/init.d/rcS.local" + INST.RESTORE_SUFFIX
        del hub.fs["/etc/init.d/rcS.local"]
        handoff = "/data/codex-backups/.incomplete-webui-handoff-20260101-000000"
        refused = [("install_temp", path) for path in (
            SSH_WRAPPER, INST.WEBUI_DEST, USER_FILE, "/usr/bin/hal", "/usr",
            "/usr/sbin/other.codex-new", "/etc/passwd.codex-new", "/pkg/moosehead/x.codex-new", USER_FILE + ".codex-new",
            "/data/codex/other.codex-new", "/data/codex/bin/other.codex-rb",
            "/usr/sbin/DROPBEAR.codex-new", "/usr/sbin/dropbear.CODEX-NEW", "/data/codex/INIT.SH.codex-new",
            "/usr/sbin/../sbin/dropbear.codex-new", ours + "/", "/usr/sbin/dropbearkey.codex-new", sole_copy,
        )] + [(kind, ours) for kind in ("root_tool_stage", "root_tool_dropbear", "stale_binary", "old_backup")]
        for path in {path for _kind, path in refused} | {ours, handoff + "/part"}:
            if path not in ("/usr", "/usr/sbin/dropbearkey.codex-new"):  # a folder, and a name with nothing there
                hub.fs.setdefault(path, {"data": b"keep me", "mode": "644"})
        before = files(hub)
        said = self.guard_says(hub, refused)
        for item, refusal in zip(refused, said, strict=True):
            self.assertIn("refusing to remove", refusal, item)
        self.assertEqual(files(hub), before)
        self.assertEqual(self.guard_says(hub, [("install_temp", ours), ("install_temp", handoff)]), ["", ""])
        self.assertEqual(set(before) - set(files(hub)), {ours, handoff + "/part"})

    def test_a_rollback_copy_whose_original_is_gone_is_kept(self):
        """It may be the only copy of that file: the retry finishes beside it
        and counts no flash for it, and neither a later cleanup pass nor a
        rollback touches it."""
        gone = {SSH_WRAPPER: b"the only wrapper left", "/data/codex/init.sh": b"the only init.sh left"}

        def run(hub: FakeHub, *flags: str) -> tuple[int, str, str]:
            for dest, data in gone.items():
                del hub.fs[dest]
                hub.fs[dest + INST.RESTORE_SUFFIX] = {"data": data, "mode": "600"}
            result = self.upgrade(hub, *flags)
            for dest, data in gone.items():
                copy = dest + INST.RESTORE_SUFFIX
                self.assertEqual(hub.fs.get(copy), {"data": data, "mode": "600"})
                self.assertIn(f"kept {copy}", result[1])
                self.assertFalse([event for event in hub.events if event[0] != "cmd" and event[1:2] == (copy,)])
            self.assertNotIn("class=install_temp", result[1])
            return result

        hub = self.installed_hub()
        code, stdout, stderr = run(hub)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "legacy_credit_bytes"), "0")
        self.assertEqual(hub.fs[SSH_WRAPPER]["data"], (INST.PAYLOAD / "scripts" / "dropbear").read_bytes())

        hub = self.installed_hub()
        hub.fail_rename_dest = INST.WEBUI_DEST
        code, stdout, stderr = run(hub)
        self.assertEqual(code, 1, stdout)
        self.assert_error("install failed and was rolled back", stderr)
        for dest in gone:
            self.assertNotIn(dest, hub.fs)

        # Low flash: a second cleanup pass prunes backups before the install.
        low = PythonInstallerLowFlash("test_516k_installs_pruning_backups_to_newest")
        low.hub = hub = FakeHub()
        low._seed_for_prune()
        code, stdout, stderr = run(hub, "--hub-id", FAKE_HUB_ID)
        self.assertEqual(code, 0, stderr or stdout)
        self.assertEqual(kv_value(stdout, "low_flash_prune_to_one"), "1")

    def test_anything_but_a_file_at_a_temporary_name_is_refused(self):
        """Links (to the SSH wrapper, to a user file, to nothing), folders and
        special files stop the preflight and the install before any cleanup or
        write. They, and what they point at, stay as they were."""
        kinds = {"link to the wrapper": SSH_WRAPPER, "link to a user file": USER_FILE, "dangling link": "/nowhere",
                 "folder or special file": None}
        cases = [(dest + suffix, kind, flags) for dest in (SSH_WRAPPER, "/data/codex/init.sh")
                 for suffix in (INST.NEW_SUFFIX, INST.RESTORE_SUFFIX)
                 for kind in kinds for flags in (["--preflight-only"], [])]
        # A step of 3 still pairs each kind with both suffixes and both modes.
        for path, kind, flags in cases[::self.STEP]:
            with self.subTest(path=path, kind=kind, flags=flags):
                hub = self.installed_hub()
                hub.fs[INST.WEBUI_DEST + INST.NEW_SUFFIX] = {"data": b"cut off", "mode": "644"}  # nor is this cleaned
                if kinds[kind]:
                    put_link(hub, path, kinds[kind])
                else:
                    hub.other_paths.add(path)
                before = files(hub)
                code, stdout, stderr = self.upgrade(hub, *flags)
                self.assertEqual(code, 1, stdout)
                self.assert_error(f"{path} is a {'symlink' if kinds[kind] else 'folder or special file'}, not a regular file", stderr)
                self.assertEqual(files(hub), before)
                self.assertIn(path, hub.symlinks | hub.other_paths)
                self.assertFalse([e for e in hub.events if e[0] in ("rm", "persistent_write", "link", "staged_upload")
                                  and INST.FLASH_HELPER_NAME not in e[1]])

    def test_a_leftover_that_cannot_be_removed_is_never_written_through(self):
        """rm fails on the leftover: the run stops there, before anything is
        installed, whichever way the files would have been replaced."""
        hubs = (self.installed_hub, self.low_flash_hub)
        cases = [(hub, suffix) for hub in hubs for suffix in (INST.NEW_SUFFIX, INST.RESTORE_SUFFIX)]
        for make_hub, suffix in cases[::self.STEP]:
            with self.subTest(hub=make_hub.__name__, suffix=suffix):
                hub, path = make_hub(), "/data/codex/init.sh" + suffix
                hub.fs[path] = {"data": b"cut off", "mode": "644"}
                hub.unremovable.add(path)
                before = files(hub)
                code, stdout, stderr = self.upgrade(hub)
                self.assertEqual(code, 1, stdout)
                self.assert_error(f"could not remove {path}", stderr)
                self.assertEqual(files(hub), before)
                self.assertFalse([event for event in hub.events if event[0] in ("handoff", "new_copy", "install_file")])

    def test_a_link_that_appears_after_the_probe_is_never_followed(self):
        """The write itself checks the name again: cp in the normal and the
        low-flash install, and ln for the Dropbear the hub already has. The
        link and its target stay, and every file already replaced
        (codexactivity.lua's old copy, freed first on a full hub) goes back."""
        lua = "/pkg/codexactivity/codexactivity.lua"
        for make_hub, run, dest in (
            (self.installed_hub, self.upgrade, lua),
            (self.low_flash_hub, self.upgrade, lua),
            (self.wizard_hub, self.wizard_install, INST.DROPBEAR_DEST),
        ):
            with self.subTest(hub=make_hub.__name__):
                hub, new = make_hub(), dest + INST.NEW_SUFFIX
                before = files(hub)
                before_command(hub, lambda c: c.startswith("mkdir -p"), lambda: put_link(hub, new, USER_FILE))
                code, stdout, stderr = run(hub)
                self.assertEqual(code, 1, stdout)
                self.assertEqual(files(hub), before)
                self.assertIn(new, hub.symlinks)
                self.assert_error(f"install failed and was rolled back: could not write {new}", stderr)

    def test_a_link_that_appears_before_a_rollback_is_never_followed(self):
        """The same for .codex-rb. That one file can't go back, so the
        rollback says so and keeps its copies; every other file is restored."""
        dest = "/pkg/codexactivity/codexactivity.lua"
        copy = dest + INST.RESTORE_SUFFIX
        hub = self.installed_hub()
        before = files(hub)
        hub.fail_rename_dest = INST.WEBUI_DEST
        before_command(hub, lambda c: c.startswith("mv -f") and c.endswith(INST.WEBUI_DEST),
                       lambda: put_link(hub, copy, USER_FILE))
        code, stdout, stderr = self.upgrade(hub)
        self.assertEqual(code, 1, stdout)
        self.assert_error("rollback incomplete", stderr)
        self.assertIn(f"ROLLBACK FAILED restore {dest}", stdout)
        self.assertIn(copy, hub.symlinks)
        self.assertTrue(hub.paths_under_stage())
        after = files(hub)
        self.assertNotEqual(after.pop(dest), before.pop(dest))
        self.assertEqual({path: after.get(path) for path in before}, before)

    def test_a_link_that_appears_in_a_low_flash_restore_is_never_followed(self):
        """No room beside the new copy, so the restore frees it first and
        writes again: that second write checks the name too, before it removes
        the new copy."""
        low = PythonInstallerLowFlash452("test_his_nine_files_install_where_rc2_ran_out_of_flash")
        low.hub = hub = FakeHub()
        changed = low.HIS_FILES + [low.FAILED_ON, "/pkg/codexmqtt/codexmqtt.lua"]
        costs = low._rc1_costs(changed)
        low.seed_rc1_hub(low._held_before(costs) + low.HUB1_WRITE_FLOOR + costs[low.FAILED_ON]["nc"] - 20_000, changed=changed)
        hub.fail_new_copy_dest = "/pkg/codexmqtt/codexmqtt.lua"
        hub.fs[USER_FILE] = {"data": b'{"devices":[]}', "mode": "644"}
        copy = low.FAILED_ON + INST.RESTORE_SUFFIX
        before_command(hub, lambda c: "set -- $(md5sum" in c and copy in c, lambda: put_link(hub, copy, USER_FILE))
        code, stdout, stderr = self.upgrade(hub, "--hub-id", FAKE_HUB_ID, "--skip-flash-check")
        self.assertEqual(code, 1, stdout)
        self.assertIn(f"{low.FAILED_ON}: no room to write the original beside the new copy", stdout)
        self.assertIn(f"ROLLBACK FAILED restore {low.FAILED_ON}", stdout)
        self.assertIn(copy, hub.symlinks)
        self.assertIn(low.FAILED_ON, hub.fs)
        self.assertEqual(hub.fs[USER_FILE]["data"], b'{"devices":[]}')


class PythonInterruptedInstallRetry(InterruptedInstallRetry, unittest.TestCase):
    """[PYTHON BEHAVIORAL] install_webui.py."""


@unittest.skipUnless(shutil.which("pwsh"), "[PS1 RUNTIME-OPTIONAL] pwsh not installed; left to Main")
class PowerShellInterruptedInstallRetry(InterruptedInstallRetry, unittest.TestCase):
    """[PS1 RUNTIME-OPTIONAL] install_webui.ps1, run whole under pwsh."""

    harness_class = PwshInstallerHarness
    STEP = 3

    @classmethod
    def runtime(cls) -> str:
        shell = [cls.harness_class.SHELL, "-NoProfile", "-Command"]
        version = "'PowerShell ' + $PSVersionTable.PSVersion + ' (' + $PSVersionTable.PSEdition + ')'"
        return subprocess.run([*shell, version], capture_output=True, text=True, timeout=120, check=True).stdout.strip()

    def run_functions(self, hub: FakeHub, main: str) -> str:
        harness = self.harness_class(hub)
        self.addCleanup(harness.close)
        code, stdout, stderr = harness.run_script(["-HubHost", FAKE_HUB_HOST, "-NoPrompt"], main)
        self.assertEqual(code, 0, stderr or stdout)
        return stdout

    def guard_says(self, hub: FakeHub, items: list[tuple[str, str]]) -> list[str]:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "items.json"
            path.write_text(json.dumps(items), encoding="utf-8")
            return kv_values(self.run_functions(hub, PS1_GUARD_MAIN.replace("__ITEMS__", str(path))), "guard")

    def test_the_clearing_command_is_pythons(self):
        """The same text, so TempNameRealSh covers both installers."""
        path = SSH_WRAPPER + INST.NEW_SUFFIX
        stdout = self.run_functions(FakeHub(), f"KV ('clear=' + (Get-ClearTempCommand '{path}'))\n")
        self.assertEqual(kv_value(stdout, "clear"), INST.clear_temp_command(path))


@unittest.skipUnless(os.name == "nt" and shutil.which("powershell"), "[PS1 RUNTIME-OPTIONAL] needs Windows PowerShell 5.1")
class WindowsPowerShellInterruptedInstallRetry(PowerShellInterruptedInstallRetry):
    """[PS1 RUNTIME-OPTIONAL] the same under Windows PowerShell 5.1, which
    Install_Harmony_Control.cmd starts."""

    harness_class = type("WindowsPowerShellHarness", (PwshInstallerHarness,), {"SHELL": "powershell"})
    STEP = 11


@POSIX_HUB_SHELL
class TempNameRealSh(unittest.TestCase):
    """[REAL SH] clear_temp_command and the copy that follows it, under a real
    /bin/sh on real files: FakeHub only models what this proves."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="temp-name-")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.live, self.staged, self.folder = (self.root / name for name in ("dropbear", "staged", "folder"))
        self.temp = self.root / "sbin" / "dropbear.codex-new"
        self.live.write_bytes(b"live wrapper")
        self.staged.write_bytes(b"new wrapper")
        self.folder.mkdir()
        self.temp.parent.mkdir()

    def write(self) -> int:
        copy = f"cp {shlex.quote(str(self.staged))} {shlex.quote(str(self.temp))}"
        command = f"{INST.clear_temp_command(str(self.temp))} && {copy}"
        return subprocess.run(["/bin/sh", "-c", command], capture_output=True, timeout=30).returncode

    def test_a_missing_name_or_a_leftover_file_is_written(self):
        for name, leave in (("nothing", lambda: None), ("file", lambda: self.temp.write_bytes(b"cut off")),
                            ("hard link to the live file", lambda: os.link(self.live, self.temp))):
            with self.subTest(name):
                self.temp.unlink(missing_ok=True)
                leave()
                self.assertEqual(self.write(), 0)
                self.assertEqual(self.temp.read_bytes(), b"new wrapper")
                self.assertEqual(self.live.read_bytes(), b"live wrapper")

    def test_anything_else_is_refused_and_left_alone(self):
        for name, leave in (("link", lambda: self.temp.symlink_to(self.live)),
                            ("dangling link", lambda: self.temp.symlink_to(self.root / "nowhere")),
                            ("link to a folder", lambda: self.temp.symlink_to(self.folder)),
                            ("FIFO", lambda: os.mkfifo(self.temp)), ("folder", self.temp.mkdir)):
            with self.subTest(name):
                self.temp.unlink(missing_ok=True)
                leave()
                before = os.lstat(self.temp)
                self.assertEqual(self.write(), INST.TEMP_NAME_TAKEN)
                after = os.lstat(self.temp)
                self.assertEqual((after.st_ino, after.st_mode, after.st_mtime_ns),
                                 (before.st_ino, before.st_mode, before.st_mtime_ns))
                self.assertEqual(self.live.read_bytes(), b"live wrapper")
                self.assertFalse((self.root / "nowhere").exists())
                self.assertEqual(list(self.folder.iterdir()), [])

    def test_nothing_is_copied_through_a_leftover_rm_cannot_remove(self):
        if os.geteuid() == 0:  # type: ignore[attr-defined]
            self.skipTest("root removes files from a read-only folder")
        os.link(self.live, self.temp)
        self.temp.parent.chmod(0o555)
        self.addCleanup(self.temp.parent.chmod, 0o755)
        self.assertNotIn(self.write(), (0, INST.TEMP_NAME_TAKEN))
        self.assertEqual(self.live.read_bytes(), b"live wrapper")


HUB_UPDATE_JS = REPO_ROOT / "desktop/src/hub-update.js"
HUB_UPDATE_SH = REPO_ROOT / "desktop/src/hub-update/hub_update.sh"


def _eval_product(text: str, pattern: str) -> int:
    """Evaluate a `N * M * ...` integer constant matched by pattern."""
    match = re.search(pattern, text)
    assert match, f"constant not found: {pattern}"
    value = 1
    for part in match.group(1).split("*"):
        value *= int(part.strip())
    return value


class InstallerParityContract(unittest.TestCase):
    """[PARITY] The same hub state reaches the same decision, with the same
    numbers, in the Python installer, the PowerShell installer and the
    desktop updater (hub-update.js placement plus hub_update.sh).

    The Python installer runs for real against the fake hub. PowerShell
    and the desktop shell script are checked structurally: the placement
    formulas and every number in them must match the Python ones, so a
    state the behavioral scenarios below decide one way cannot be
    decided another way by an installer whose formula drifted. The
    desktop updater's on-hub refusals carry the same measured numbers in
    their RESULT text (hub-update.test.mjs covers that path against a
    fake hub in the desktop suite, and the hub-emu QA covers it against
    the pinned MIPS backend).
    """

    @classmethod
    def setUpClass(cls):
        cls.ps1 = INSTALLER_PS1.read_text(encoding="utf-8")
        cls.js = HUB_UPDATE_JS.read_text(encoding="utf-8")
        cls.sh = HUB_UPDATE_SH.read_text(encoding="utf-8")

    def _preflight(self, **hub_attrs):
        hub = FakeHub()
        prime_upgrade_hub(hub)
        for name, value in hub_attrs.items():
            setattr(hub, name, value)
        harness = InstallerHarness(hub)
        self.addCleanup(harness.close)
        return harness.run(harness.base_argv("--preflight-only"))

    def test_same_hub_state_same_decision(self):
        """[PARITY] (==) four hub states, four decisions, through the real
        Python planner: plenty -> ram staging; RAM short -> /cache flash;
        RAM and /cache both short -> refused as BLOCKED_ROLLBACK_CAPACITY
        with nothing uploaded; flash short -> BLOCKED_CAPACITY."""
        # Plenty of everything: RAM staging, allowed.
        code, stdout, _ = self._preflight()
        self.assertEqual(code, 0, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertEqual(kv_value(stdout, "stage_placement"), "ram")

        # 1 MiB usable RAM, /cache available: cache staging, allowed.
        code, stdout, _ = self._preflight(ram_free_kb=1024)
        self.assertEqual(code, 0, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ALLOWED)
        self.assertEqual(kv_value(stdout, "stage_placement"), "cache")

        # 1 MiB usable RAM and no /cache answer: even one file with its
        # rollback copy, the handoff budget and the 4 MiB margin does not
        # fit, so the decision is refuse and nothing is uploaded.
        code, stdout, _ = self._preflight(ram_free_kb=1024, cache_available_bytes=None)
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_ROLLBACK_CAPACITY)

        # Flash short of what the install needs: refused on capacity.
        code, stdout, _ = self._preflight(available_bytes=50_000)
        self.assertEqual(code, 2, stdout)
        self.assertEqual(kv_value(stdout, "verdict"), INST.VERDICT_CAPACITY)

    def test_placement_numbers_match_across_all_installers(self):
        """[PARITY] RAM margin, flash margin, handoff budget and the /cache
        reserve are the same numbers in install_webui.py, install_webui.ps1,
        desktop/src/hub-update.js and desktop/src/hub-update/hub_update.sh."""
        self.assertEqual(INST.RAM_MARGIN_BYTES, 4 * 1024 * 1024)
        self.assertEqual(_eval_product(self.ps1, r"\$RamMarginBytes\s*=\s*([\d\s\*]+)"), INST.RAM_MARGIN_BYTES)
        self.assertEqual(_eval_product(self.js, r"RAM_MARGIN_BYTES\s*=\s*([\d\s\*]+)"), INST.RAM_MARGIN_BYTES)
        # hub_update.sh counts the margin in kB (4096) at apply time, after
        # the desktop app has already placed the stage with the full formula.
        sh_margin = re.search(r"ram_need=\$\(\(need / 1024 \+ (\d+)\)\)", self.sh)
        self.assertIsNotNone(sh_margin, "hub_update.sh RAM margin check")
        self.assertEqual(int(sh_margin.group(1)) * 1024, INST.RAM_MARGIN_BYTES)

        self.assertEqual(INST.FLASH_MARGIN_BYTES, 128 * 1024)
        self.assertEqual(INST.FLASH_MARGIN_PERCENT, 10)
        self.assertEqual(_eval_product(self.ps1, r"\$FlashMarginBytes\s*=\s*([\d\s\*]+)"), INST.FLASH_MARGIN_BYTES)
        self.assertEqual(_eval_product(self.js, r"FLASH_MARGIN_BYTES\s*=\s*([\d\s\*]+)"), INST.FLASH_MARGIN_BYTES)
        self.assertEqual(int(re.search(r"FLASH_MARGIN_BYTES=(\d+)", self.sh).group(1)), INST.FLASH_MARGIN_BYTES)
        self.assertEqual(int(re.search(r"\$FlashMarginPercent\s*=\s*(\d+)", self.ps1).group(1)), INST.FLASH_MARGIN_PERCENT)
        self.assertEqual(int(re.search(r"FLASH_MARGIN_PERCENT\s*=\s*(\d+)", self.js).group(1)), INST.FLASH_MARGIN_PERCENT)
        self.assertEqual(int(re.search(r"FLASH_MARGIN_PERCENT=(\d+)", self.sh).group(1)), INST.FLASH_MARGIN_PERCENT)
        # The margin formula itself: bytes + estimate * percent / 100, floored.
        self.assertIn("FLASH_MARGIN_BYTES + estimate * FLASH_MARGIN_PERCENT // 100", INST_SOURCE)
        self.assertIn("$FlashMarginBytes + [Math]::Floor($Estimate * $FlashMarginPercent / 100)", self.ps1)
        self.assertIn("FLASH_MARGIN_BYTES + Math.floor((estimate * FLASH_MARGIN_PERCENT) / 100)", self.js)

        self.assertEqual(INST.HANDOFF_BUDGET_BYTES, 256 * 1024)
        self.assertEqual(_eval_product(self.ps1, r"\$HandoffBudgetBytes\s*=\s*([\d\s\*]+)"), INST.HANDOFF_BUDGET_BYTES)
        self.assertEqual(_eval_product(self.js, r"HANDOFF_BYTES\s*=\s*([\d\s\*]+)"), INST.HANDOFF_BUDGET_BYTES)
        self.assertEqual(int(re.search(r"HANDOFF_BUDGET=(\d+)", self.sh).group(1)), INST.HANDOFF_BUDGET_BYTES)
        self.assertEqual(int(re.search(r"HANDOFF_KEEP=(\d+)", self.sh).group(1)), 3)

        self.assertEqual(INST.CACHE_MIN_FREE_BYTES, 1024 * 1024)
        self.assertEqual(_eval_product(self.ps1, r"\$CacheMinFreeBytes\s*=\s*([\d\s\*]+)"), INST.CACHE_MIN_FREE_BYTES)
        self.assertEqual(_eval_product(self.js, r"CACHE_MIN_FREE_BYTES\s*=\s*([\d\s\*]+)"), INST.CACHE_MIN_FREE_BYTES)

        self.assertEqual(INST.BACKUP_KEEP, 3)
        self.assertEqual(int(re.search(r"\$BackupKeep\s*=\s*(\d+)", self.ps1).group(1)), INST.BACKUP_KEEP)
        self.assertEqual(INST.LOW_FLASH_KEEP, 1)
        self.assertEqual(int(re.search(r"\$LowFlashKeep\s*=\s*(\d+)", self.ps1).group(1)), INST.LOW_FLASH_KEEP)

    def test_planners_agree_on_every_vector(self):
        """[PARITY] One capacity planner: every hub state in
        tools/capacity_vectors.json goes through install_webui.py
        capacity_placement, install_webui.ps1 Get-CapacityPlacement (its own
        function, taken from the script and run under pwsh) and
        desktop/src/hub-update.js capacityPlacement (run under node). All
        three must return the same batches, placements and refusal."""
        vectors = json.loads((TOOLS_DIR / "capacity_vectors.json").read_text())["vectors"]
        py = {}
        for v in vectors:
            batches, refused = INST.capacity_placement([tuple(c) for c in v["costs"]], v["ram_free"], v["cache_avail"])
            py[v["name"]] = {"batches": [[list(idx), where] for idx, where in batches], "refused": refused}
        # The planner must reach every outcome somewhere in the vectors.
        kinds = {("refused" if r["refused"] is not None else
                  "batched" if len(r["batches"]) > 1 else
                  r["batches"][0][1] if r["batches"] else "nothing") for r in py.values()}
        self.assertEqual(kinds, {"ram", "cache", "batched", "refused", "nothing"}, kinds)

        js_driver = (
            "const { capacityPlacement } = require(process.argv[1]);"
            "const vs = JSON.parse(require('fs').readFileSync(process.argv[2], 'utf8')).vectors;"
            "const out = {};"
            "for (const v of vs) { const r = capacityPlacement(v.costs, v.ram_free, v.cache_avail);"
            " out[v.name] = { batches: r.batches.map((b) => [b.idx, b.where]), refused: r.refused }; }"
            "process.stdout.write(JSON.stringify(out));"
        )
        proc = subprocess.run(
            ["node", "-e", js_driver, str(HUB_UPDATE_JS), str(TOOLS_DIR / "capacity_vectors.json")],
            capture_output=True, text=True, timeout=120, check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(json.loads(proc.stdout), py, "desktop/src/hub-update.js disagrees with install_webui.py")

        if not shutil.which("pwsh"):
            self.skipTest("pwsh not installed: PowerShell planner checked statically only")
        ps_driver = r"""
$ErrorActionPreference = "Stop"
$path = '__PS1__'
$tokens = $null; $errors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
if ($errors.Count -gt 0) { exit 1 }
foreach ($fn in $ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true)) {
    if (@("Get-FlashMargin", "Get-CapacityPlacement") -contains $fn.Name) { Invoke-Expression $fn.Extent.Text }
}
$text = [IO.File]::ReadAllText($path)
foreach ($v in "FlashMarginBytes", "FlashMarginPercent", "RamMarginBytes", "HandoffBudgetBytes", "CacheMinFreeBytes", "CacheStageRamFloorBytes") {
    $m = [regex]::Match($text, "(?m)^\`$$v = (.+?)\r?$")
    if (-not $m.Success) { Write-Error "no `$$v"; exit 1 }
    Set-Variable -Name $v -Value (Invoke-Expression $m.Groups[1].Value) -Scope Script
}
$vs = (Get-Content -Raw '__VEC__' | ConvertFrom-Json).vectors
$out = [ordered]@{}
foreach ($v in $vs) {
    $costs = @(); foreach ($c in $v.costs) { $costs += ,@([long]$c[0], [long]$c[1], [long]$c[2]) }
    $cache = $null; if ($null -ne $v.cache_avail) { $cache = [long]$v.cache_avail }
    $r = Get-CapacityPlacement $costs ([long]$v.ram_free) $cache
    $b = @(); foreach ($x in $r.Batches) { $b += ,@(@($x.Idx | ForEach-Object { [int]$_ }), $x.Where) }
    $refused = $null; if ($r.Refused -ge 0) { $refused = [int]$r.Refused }
    $out[$v.name] = [ordered]@{ batches = $b; refused = $refused }
}
ConvertTo-Json -InputObject $out -Depth 8 -Compress
"""
        ps_driver = ps_driver.replace("__PS1__", str(INSTALLER_PS1)).replace("__VEC__", str(TOOLS_DIR / "capacity_vectors.json"))
        proc = subprocess.run(["pwsh", "-NoProfile", "-Command", ps_driver],
                              capture_output=True, text=True, timeout=300, check=False)
        self.assertEqual(proc.returncode, 0, proc.stderr or proc.stdout)
        ps = json.loads(proc.stdout)
        for name, want in py.items():
            got = ps[name]
            # ConvertTo-Json flattens a one-element array: normalize.
            batches = got["batches"] or []
            if batches and not isinstance(batches[0], list):
                batches = [batches]
            batches = [[idx if isinstance(idx, list) else [idx], where] for idx, where in batches]
            self.assertEqual({"batches": batches, "refused": got["refused"]}, want, f"install_webui.ps1 disagrees on {name}")

    def test_flash_planners_agree_on_every_vector(self):
        """[PARITY] One flash forecast: every sequential vector in
        tools/capacity_vectors.json goes through install_webui.py
        sequential_flash_plan, install_webui.ps1 Get-SequentialFlashPlan
        (under pwsh) and hub_update.sh's flash_plan_short (under /bin/sh,
        via its flashplan command). Python and PowerShell must agree on fit,
        tier 2 and the flash required; hub_update.sh on the shortfall."""
        vectors = json.loads((TOOLS_DIR / "capacity_vectors.json").read_text())["sequential"]
        py = {}
        for v in vectors:
            fits, tier2, req = INST.sequential_flash_plan([tuple(bool(x) if i >= 2 else x for i, x in enumerate(st)) for st in v["steps"]], v["avail"])
            py[v["name"]] = {"fits": fits, "tier2": tier2, "required": req, "short": max(0, req - v["avail"])}
        self.assertTrue(any(r["fits"] for r in py.values()) and not all(r["fits"] for r in py.values()))
        self.assertTrue(py["hub1-rc4-584896"]["fits"] and not py["hub1-rc4-584895"]["fits"], py["hub1-rc4-584896"])
        if os.name == "posix":
            for v in vectors:
                # hub_update.sh gets "<new flash> <new bytes> <old bytes>" and
                # scales: old flash = new flash * old bytes / new bytes, so
                # passing new bytes = new flash gives old flash exactly. The
                # desktop updater never hard-links a file, so a step with no
                # new flash (a link) does not reach it.
                if any(st[0] == 0 for st in v["steps"]):
                    continue
                text = "".join(f"{n} {n} {o} {h} {r} {st}\n" for n, o, h, r, st in v["steps"])
                proc = subprocess.run(["/bin/sh", str(HUB_UPDATE_SH), "flashplan", str(v["avail"])],
                                      input=text, capture_output=True, text=True, timeout=30, check=False)
                self.assertEqual(proc.returncode, 0, proc.stderr)
                self.assertEqual(int(proc.stdout.strip()), py[v["name"]]["short"], f"hub_update.sh disagrees on {v['name']}")
        if not shutil.which("pwsh"):
            self.skipTest("pwsh not installed")
        ps_driver = r"""
$ErrorActionPreference = "Stop"
$path = '__PS1__'
$tokens = $null; $errors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile($path, [ref]$tokens, [ref]$errors)
if ($errors.Count -gt 0) { exit 1 }
foreach ($fn in $ast.FindAll({ param($n) $n -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true)) {
    if (@("Get-FlashMargin", "Get-SequentialFlashPlan") -contains $fn.Name) { Invoke-Expression $fn.Extent.Text }
}
$text = [IO.File]::ReadAllText($path)
foreach ($v in "FlashMarginBytes", "FlashMarginPercent") {
    $m = [regex]::Match($text, "(?m)^\`$$v = (.+?)\r?$")
    Set-Variable -Name $v -Value (Invoke-Expression $m.Groups[1].Value) -Scope Script
}
$vs = (Get-Content -Raw '__VEC__' | ConvertFrom-Json).sequential
$out = [ordered]@{}
foreach ($v in $vs) {
    $steps = @(); foreach ($st in $v.steps) { $steps += ,@([long]$st[0], [long]$st[1], [bool]$st[2], [bool]$st[3], [bool]$st[4]) }
    $r = Get-SequentialFlashPlan $steps ([long]$v.avail)
    $out[$v.name] = [ordered]@{ fits = [bool]$r.Fits; tier2 = @($r.Tier2 | ForEach-Object { [int]$_ }); required = [long]$r.Required }
}
ConvertTo-Json -InputObject $out -Depth 6 -Compress
"""
        ps_driver = ps_driver.replace("__PS1__", str(INSTALLER_PS1)).replace("__VEC__", str(TOOLS_DIR / "capacity_vectors.json"))
        proc = subprocess.run(["pwsh", "-NoProfile", "-Command", ps_driver], capture_output=True, text=True, timeout=300, check=False)
        self.assertEqual(proc.returncode, 0, proc.stderr or proc.stdout)
        ps = json.loads(proc.stdout)
        for name, want in py.items():
            got = ps[name]
            tier2 = got["tier2"] if isinstance(got["tier2"], list) else [got["tier2"]]
            self.assertEqual({"fits": got["fits"], "tier2": tier2, "required": got["required"]},
                             {k: want[k] for k in ("fits", "tier2", "required")}, f"install_webui.ps1 disagrees on {name}")

    def test_planner_entry_points_use_the_one_planner(self):
        """[PARITY] Each installer's placement goes through its planner
        function (nothing re-derives a placement on its own), the PowerShell
        installer installs in batches like the other two, and hub_update.sh,
        which re-checks RAM on the hub, uses the same numbers."""
        self.assertIn("capacity_placement(costs, self.ram_free_bytes, self.cache_avail)", INST_SOURCE)
        self.assertIn("Get-CapacityPlacement $costs $RamFreeBytes $CacheAvail", self.ps1)
        self.assertIn("capacityPlacement(changed.map((f) => fileCosts(f, ctx)), ctx.memfreeBytes, ctx.cacheAvail)", self.js)
        self.assertIn("for ($bi = 0; $bi -lt $Batches.Count; $bi++)", self.ps1)
        self.assertNotIn("placementFor(", self.js)
        self.assertEqual(_eval_product(self.ps1, r"\$CacheStageRamFloorBytes\s*=\s*([\d\s\*]+)"), INST.CACHE_STAGE_RAM_FLOOR_BYTES)
        self.assertEqual(_eval_product(self.js, r"FLASH_STAGE_RAM_MARGIN_BYTES\s*=\s*([\d\s\*]+)"), INST.CACHE_STAGE_RAM_FLOOR_BYTES)
        self.assertEqual(int(re.search(r"^  ram_need=(\d+)$", self.sh, re.M).group(1)) * 1024, INST.CACHE_STAGE_RAM_FLOOR_BYTES)
        self.assertEqual(int(re.search(r"^HANDOFF_BUDGET=(\d+)$", self.sh, re.M).group(1)), INST.HANDOFF_BUDGET_BYTES)
        self.assertIn('result nothing-changed "The hub doesn\'t have enough free memory for a safe update (${free} kB free, ${ram_need} kB needed). Nothing changed."', self.sh)
        self.assertIn("stage_on_flash", self.sh)

    def test_verdict_tokens_match(self):
        """[PARITY] the terminal verdict tokens are byte-identical between
        the Python and PowerShell installers; the desktop updater reports
        the same refusals as RESULT lines (nothing-changed) with the
        numbers in the text the app shows."""
        for token in (
            INST.VERDICT_ALLOWED,
            INST.VERDICT_CAPACITY,
            INST.VERDICT_ROLLBACK_CAPACITY,
            INST.VERDICT_CONFIG_UNCERTAIN,
            INST.VERDICT_VALIDATION,
        ):
            self.assertIn(token, self.ps1, token)
        self.assertIn("result nothing-changed", self.sh)
        self.assertIn("result refused", self.sh)
        self.assertIn("result rolled-back", self.sh)


def _eval_string_expr(node: ast.AST) -> str:
    """Evaluate a string literal/concatenation AST node (probe cmd built
    from pieces in install_webui.py) without executing installer code."""
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return node.value
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
        return _eval_string_expr(node.left) + _eval_string_expr(node.right)
    raise AssertionError(f"not a plain string expression: {ast.dump(node)[:120]}")


def _string_in_function(func_name: str, *, assign_target: str | None = None, call_attr: str | None = None) -> str:
    """The exact remote-command string built inside an install_webui.py
    function: an assignment to `assign_target`, or the first argument of a
    `.<call_attr>(...)` call."""
    for node in ast.walk(ast.parse(INST_SOURCE)):
        if not (isinstance(node, ast.FunctionDef) and node.name == func_name):
            continue
        for sub in ast.walk(node):
            if assign_target and isinstance(sub, ast.Assign) and any(
                isinstance(t, ast.Name) and t.id == assign_target for t in sub.targets
            ):
                return _eval_string_expr(sub.value)
            if (
                call_attr
                and isinstance(sub, ast.Call)
                and isinstance(sub.func, ast.Attribute)
                and sub.func.attr == call_attr
                and sub.args
            ):
                return _eval_string_expr(sub.args[0])
    raise AssertionError(f"string not found in {func_name}()")


@POSIX_HUB_SHELL
class ProbeRealSh(unittest.TestCase):
    """[REAL SH] Remote shell probes executed under a real /bin/sh against
    fixture directories -- actual strings, actual exit codes.

    Regression cover for the exit-code trap: a probe whose last command is
    a conditional test exits 1 exactly when the thing it looks for is
    absent, and consumers read non-zero as "didn't answer". CACHE_OTA_PROBE
    did that whenever /cache/factoryreset was missing, turning /cache
    staging off on every hub; the fake hub used to invent the probe's exit
    code, so nothing caught it. The same trap shape (unpinned loop exit)
    was audited and pinned in the scans and count/sweep commands below.
    Host /bin/sh is bash-as-sh or dash, not BusyBox ash; loop-exit semantics
    are POSIX, and the hub-vm run covers the hub's own ash.
    """

    OTA_FILES = (
        "tempOta",
        "tempOta4.15.600.zip",
        "ota-update.zip",
        "ota-update-complete.zip",
        "factoryreset",
    )

    @classmethod
    def setUpClass(cls) -> None:
        cls.ps1 = INSTALLER_PS1.read_text(encoding="utf-8")
        cls.js = (REPO_ROOT / "desktop/src/hub-update.js").read_text(encoding="utf-8")
        ps1_probe = re.search(r"\$CacheOtaProbe = '([^']*)'", cls.ps1)
        assert ps1_probe, "$CacheOtaProbe not found in install_webui.ps1"
        js_match = re.search(r"const CACHE_OTA_PROBE =\s*((?:'[^']*'\s*\+?\s*)+);", cls.js)
        assert js_match, "CACHE_OTA_PROBE not found in hub-update.js"
        js_probe = "".join(re.findall(r"'([^']*)'", js_match.group(1)))
        cls.ota_probes = {
            "install_webui.py": INST.CACHE_OTA_PROBE,
            "install_webui.ps1": ps1_probe.group(1),
            "desktop hub-update.js": js_probe,
        }

    def run_ota(self, probe: str, files: tuple[str, ...] = (), *, present: bool = True, mode: int | None = None) -> tuple[int, str, Path]:
        with tempfile.TemporaryDirectory(prefix="probe-cache-") as td:
            cache = Path(td) / "cache"
            if present:
                cache.mkdir()
                for name in files:
                    (cache / name).touch()
                if mode is not None:
                    cache.chmod(mode)
            try:
                code, out, _err = run_probe_against_fixture(probe, {"/cache": str(cache)})
            finally:
                if mode is not None and present:
                    cache.chmod(0o755)
            return code, out, cache

    def test_ota_probe_copies_are_byte_identical(self):
        """[PARITY] one probe string in all three installers."""
        values = set(self.ota_probes.values())
        self.assertEqual(len(values), 1, self.ota_probes)

    def test_ota_probe_real_sh(self):
        """[REAL SH] exit 0 with ota= lines for whatever is staged (each
        artifact alone, factoryreset included), exit 0 when nothing is,
        non-zero only when /cache cannot be probed at all."""
        for source, probe in self.ota_probes.items():
            with self.subTest(source=source):
                code, out, _ = self.run_ota(probe)
                self.assertEqual((code, out), (0, ""), "empty /cache must exit 0")
                for name in self.OTA_FILES:
                    code, out, cache = self.run_ota(probe, (name,))
                    self.assertEqual(code, 0, name)
                    self.assertEqual(out.strip(), f"ota={cache / name}", name)
                code, out, cache = self.run_ota(probe, self.OTA_FILES)
                self.assertEqual(code, 0)
                self.assertEqual(
                    [line[4:] for line in out.splitlines()],
                    [str(cache / n) for n in self.OTA_FILES],
                )
                code, _out, _ = self.run_ota(probe, present=False)
                self.assertNotEqual(code, 0, "a missing /cache must not read as safe")

    def test_ota_probe_unreadable_cache_real_sh(self):
        """[REAL SH] an unsearchable /cache exits non-zero (root ignores
        permission bits, so there is nothing to test as euid 0)."""
        if os.geteuid() == 0:  # type: ignore[attr-defined]
            self.skipTest("root bypasses directory permissions")
        for source, probe in self.ota_probes.items():
            with self.subTest(source=source):
                code, out, _ = self.run_ota(probe, mode=0o000)
                self.assertNotEqual(code, 0)
                self.assertEqual(out, "")

    def test_backup_generation_listing_real_sh(self):
        """[REAL SH] count_backup_generations' inline listing (and its PS1
        twin) exits 0 with the backup roots absent or empty -- on the old
        string, all roots present but empty exited 1 (last inner test
        false) and run_remote() failed the whole install."""
        cmd = _string_in_function("count_backup_generations", assign_target="cmd")
        ps1_cmd = re.search(r"'(for d in /data/codex-backups[^']*)'", self.ps1)
        self.assertIsNotNone(ps1_cmd, "PS1 backup listing not found")
        self.assertEqual(ps1_cmd.group(1), cmd)
        with tempfile.TemporaryDirectory(prefix="probe-data-") as td:
            data = Path(td) / "data"
            data.mkdir()
            code, out, _ = run_probe_against_fixture(cmd, {"/data": str(data)})
            self.assertEqual((code, out), (0, ""), "roots absent")
            for root in ("codex-backups", "codex/resource-backups", "codex/update-backups"):
                (data / root).mkdir(parents=True)
            code, out, _ = run_probe_against_fixture(cmd, {"/data": str(data)})
            self.assertEqual((code, out), (0, ""), "roots present but empty")
            entry = data / "codex/update-backups" / "webui-handoff-20260101-000000"
            entry.mkdir()
            code, out, _ = run_probe_against_fixture(cmd, {"/data": str(data)})
            self.assertEqual(code, 0)
            self.assertEqual(out.strip(), str(entry))

    def test_scans_real_sh(self):
        """[REAL SH] ROOT_TOOL_SCAN and BACKUP_SCAN exit 0 on an empty hub
        (their value is stdout; the trailing ':' pins it instead of
        resting on loop-exit semantics) and still report what they find."""
        with tempfile.TemporaryDirectory(prefix="probe-data-") as td:
            data = Path(td) / "data"
            data.mkdir()
            for name, cmd in (("ROOT_TOOL_SCAN", INST.ROOT_TOOL_SCAN), ("BACKUP_SCAN", INST.BACKUP_SCAN)):
                code, out, _ = run_probe_against_fixture(cmd, {"/data": str(data)})
                self.assertEqual((code, out), (0, ""), name)
            stage = data / "codexssh_cache1_stage" / "chunks"
            stage.mkdir(parents=True)
            (data / "codexssh_cache1_stage" / "dropbearmulti").write_bytes(b"x" * 10)
            (stage / "f1.1").write_bytes(b"y" * 5)
            code, out, _ = run_probe_against_fixture(INST.ROOT_TOOL_SCAN, {"/data": str(data)})
            self.assertEqual(code, 0)
            self.assertIn("root_tool_stage bytes=15 files=2", out)
            gen = data / "codex-backups" / "webui-handoff-20260101-000000"
            gen.mkdir(parents=True)
            (gen / "file").write_bytes(b"z" * 7)
            code, out, _ = run_probe_against_fixture(INST.BACKUP_SCAN, {"/data": str(data)})
            self.assertEqual(code, 0)
            self.assertIn(f"backup_file bytes=7 path={gen / 'file'}", out)

    def test_cache_stage_sweep_real_sh(self):
        """[REAL SH] sweep_cache_stages' command exits 0 when there is
        nothing to sweep and when a sweep target cannot be removed (the
        swept= lines are the value; a failed rm must not read as a failed
        probe and discard the report)."""
        cmd = _string_in_function("sweep_cache_stages", call_attr="run_remote_rc")
        with tempfile.TemporaryDirectory(prefix="probe-cache-") as td:
            cache = Path(td) / "cache"
            cache.mkdir()
            code, out, _ = run_probe_against_fixture(cmd, {"/cache": str(cache)})
            self.assertEqual((code, out), (0, ""), "nothing staged")
            kept = cache / "codex-install-XYZ"
            kept.mkdir()
            swept = cache / "codex-install-abc123"
            swept.mkdir()
            code, out, _ = run_probe_against_fixture(cmd, {"/cache": str(cache)})
            self.assertEqual(code, 0)
            self.assertEqual(out.strip(), f"swept={swept}")
            self.assertFalse(swept.exists())
            self.assertTrue(kept.exists())
            if os.geteuid() != 0:  # type: ignore[attr-defined]
                stuck = cache / "codex-install-def456"
                stuck.mkdir()
                cache.chmod(0o555)
                try:
                    code, out, _ = run_probe_against_fixture(cmd, {"/cache": str(cache)})
                finally:
                    cache.chmod(0o755)
                self.assertEqual(code, 0, "an undeletable stage must not fail the sweep")

    def test_powershell_sweeps_the_same_cache_stages(self):
        """[PARITY] install_webui.ps1 sweeps a crashed run's /cache stage
        before staging, with Python's exact command (Sprint 2 matrix, state
        half: the PowerShell installer left it there)."""
        cmd = _string_in_function("sweep_cache_stages", call_attr="run_remote_rc")
        ps1 = INSTALLER_PS1.read_text(encoding="utf-8")
        body = ps1.split("function Clear-StaleCacheStages() {", 1)[1].split("\n}", 1)[0]
        self.assertIn("$cmd = '" + cmd + "'", body.replace("\r", ""))
        main = ps1.replace("\r", "")
        self.assertLess(main.index("\nClear-StaleCacheStages\n"), main.index("\nNew-StagingTree\n"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
