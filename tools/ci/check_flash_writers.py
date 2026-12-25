#!/usr/bin/env python3
"""[CI] Every file Melodious writes to hub flash must have a declared cap.

#575: rc1's breadcrumb wrote /data/codex/last-boot.log with a trim that
could not size the file, the log grew until it filled /data, and the hub
rebooted in a loop. The fix bounded the breadcrumb and capped the one other
uncapped file (hub-doctor.log); this check keeps the rest of the table
complete: it scans the hub-side shell, the web UI's C sources, the engine's
Lua and the installers' remote command strings for write targets on /data
or /cache, and fails when a written path has no entry in FLASH_WRITERS
below (or an entry with no cap and no enforcer). A new flash writer without
a declared cap fails here.

The human-readable table (what writes each file, its cap, what enforces it
and what happens when flash is full) lives in docs/ARCHITECTURE.md,
"Files Melodious writes to hub flash"; this registry is the machine-checked
copy. Keep the two in step: the docs explain, this enforces.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

# path prefix -> (cap, enforced by, what happens when flash is full).
# "cap" is the size the file can never grow past, and what bounds it: a byte
# cap enforced by a trim, a structural bound (a form or request limit), or a
# generation count. The enforcer column names the code that keeps it.
FLASH_WRITERS: dict[str, tuple[str, str, str]] = {
    "/data/codex/last-boot.log": (
        "32 KB (BREADCRUMB_LOG_MAX_BYTES); 256 KB hard limit",
        "codex_breadcrumb.sh: bounded ring-buffer trim before and after every append, fail-closed appends, boot-time enforce, hard cut",
        "appends refused (fail closed); an untrimmable file over the hard limit is dropped and only its kept tail written back",
    ),
    "/data/codex/hub-doctor.log": (
        "16 KB (offlineSetup.DOCTOR_LOG_MAX_BYTES)",
        "netservicestarter.lua doctorNote: over the cap the old notes are dropped and the new note starts a fresh file",
        "pcall'd: the note is dropped, the repair still runs",
    ),
    "/data/codex/hub-doctor-reboot": (
        "one line, a few dozen bytes (one JSON object: rule, time, uptime, skips)",
        "netservicestarter.lua offlineSetup.writeDoctorReboot: saveDataFile overwrites it whole in place before a doctor restart or a deferred boot, read back to verify",
        "read or write fails (full flash): the doctor does not restart; it fails closed",
    ),
    # Doctor rule backups: each rule runs once per repair and then restarts
    # the hub; saveDataFile overwrites, remote_diag.c keeps at most two
    # (.bak -> .bak.1). Bounded by the file each rule backs up.
    "/data/luaworks/provision/preferences.account.bak": (
        "the preferences file it backs up, overwritten per repair",
        "netservicestarter.lua repairAccountId: saveDataFile overwrite, verified before the repair proceeds",
        "the repair is refused and the original left as is",
    ),
    "/data/luaworks/provision/preferences.mode": (
        "the preferences file itself; at most two .bak copies (mode2 keeps .bak.1)",
        "netservicestarter.lua repairMode2Preferences: saveDataFile overwrite + .bak/.bak.1 rotation; routes_remote_diag.c the same",
        "the repair is refused and the original restored",
    ),
    "/data/resources/Context.json.doctor.bak": (
        "the Context file it backs up, overwritten per repair",
        "netservicestarter.lua repairSetupSession: saveDataFile overwrite, verified before the repair proceeds",
        "the repair is refused and the original left as is",
    ),
    # The engine's own files, written through saveDataFile/write_file_atomic.
    "/data/luaworks/": (
        "the engine's own fixed-format records (statedigest, policymgr, preferences, SyncServer), each written whole from bounded memory",
        "the engine writes them whole (saveDataFile); the web UI's import restores them atomically (write_file_atomic_ex, temp+rename) from a bundle bounded by MAX_IMPORT_BODY",
        "import write fails -> the restore is refused/reported; engine saves are pcall'd",
    ),
    "/data/codex/statedigest-offer": (
        "a fixed ~50-byte JSON record",
        "netservicestarter.lua statedigestRecord: written only when the record changes",
        "pcall'd: the record is dropped, sync falls back to empty baselines",
    ),
    # Web UI resources and settings: size-checked before every write.
    "/data/resources/": (
        "MAX_RESOURCE_FILE (2 MB) per file",
        "webui: size-checked before write; resource backups keep 4+1 generations (prune_resource_backups)",
        "write fails -> the request is answered with an error; the file keeps its old copy",
    ),
    "/data/codex/resource-backups/": (
        "4+1 generations per kind (resource and settings_*), each file <= MAX_RESOURCE_FILE",
        "webui engine.c backup_resources/backup_settings: prune before and after every backup",
        "copy failure -> that file is skipped; the backup proceeds",
    ),
    "/data/codex-backups/": (
        "HANDOFF_KEEP (3) webui-handoff generations, 1 after a low-flash prune; HANDOFF_BUDGET 256 KB of sources",
        "installers create_handoff/prune_handoffs and hub_update.sh apply: pruned after every save",
        "best effort: 'handoff discarded (not enough flash to keep it)'",
    ),
    "/data/codex/update-backups": (
        "removed by the legacy cleanup (dead pre-2.6 data), never written",
        "installers scan_legacy_cleanup/prune_backups_to_one",
        "nothing new is written",
    ),
    "/data/codex/.hub-update-result": (
        "two short lines (RESULT + stage name), overwritten per update",
        "hub_update.sh apply: temp + rename, best effort, only on the ok-reboot path",
        "best effort: the app re-verifies the files after the reboot anyway",
    ),
    "/data/codexmqtt/config.json": (
        "the MQTT form's fixed fields (host/user/password/topics)",
        "installers build it whole; webui routes write it whole via write_file_atomic_secret",
        "write fails -> the request is answered with an error; the old config stays",
    ),
    "/data/codex/ha-automation.json": (
        "HA_FAMILY.automation.MAX_ENTITIES (128) compact entity specs plus one webhook URL (~24 KB max)",
        "codexactivity.lua HA_FAMILY.automation writes it whole via writeFileAtomic only when changed and removes it when empty",
        "write fails -> the writer rolls back AutomationConfig and returns an error",
    ),
    "/data/codex/bt-devices.json": (
        "MAX_BT_DEVICES (12) x MAX_BT_COMMANDS (32) x MAX_BT_SCRIPT_LEN (2 KB)",
        "webui routes_bt.c: the inventory is capped before every save; engine backups beside it",
        "write fails -> the request is answered with an error",
    ),
    # Small fixed-shape config files, each written whole from a size-checked
    # request or a fixed payload.
    "/data/codex/hub_id": (
        "one line",
        "installer/doctor write it once; never appended",
        "write fails -> the install is refused",
    ),
    "/data/codex/cloud_blocker.conf": (
        "one line",
        "installers and webui write it whole",
        "write fails -> the request/install is refused",
    ),
    "/data/codex/timezone.conf": (
        "one POSIX TZ string",
        "webui writes it whole",
        "write fails -> the request is answered with an error",
    ),
    "/data/codex/ntp_servers.conf": (
        "NTP_SERVERS_MAX (3) hosts",
        "webui writes it whole",
        "write fails -> the request is answered with an error",
    ),
    "/data/codex/activity-restrictions.json": (
        "MAX_DEVICE_SETTINGS (16 KB)",
        "webui writes it whole (routes_*); the engine reads it",
        "write fails -> the request is answered with an error",
    ),
    "/data/codex/webui_auth.conf": (
        "the auth form's fixed fields",
        "webui auth.c writes it whole",
        "write fails -> the request is answered with an error",
    ),
    "/data/codex/ssh_key_only.conf": (
        "one line",
        "installers write it whole",
        "write fails -> the install is refused",
    ),
    "/data/codex/two_screen.conf": (
        "one line",
        "installers write it whole",
        "write fails -> the install is refused",
    ),
    "/data/codex/multi_remote.conf": (
        "one line",
        "installers write it whole",
        "write fails -> the install is refused",
    ),
    "/data/codex/remote_models.conf": (
        "one 15-byte line per radio slot (RF_SLOTS, 6)",
        "webui routes_remotes.c save_remote_model writes it whole; a new line past RF_SLOTS replaces the oldest whose remote isn't paired any more, or is refused when the radio's list can't show that",
        "write fails -> the request is answered with an error; the old file stays",
    ),
    "/data/codex/bthid_target": (
        "one device id",
        "webui routes_bt.c writes it whole",
        "write fails -> the request is answered with an error",
    ),
    "/data/codex/bthid_profile": (
        "one profile name",
        "webui routes_bt.c writes it whole",
        "write fails -> the request is answered with an error",
    ),
    "/data/codex/reload_resources": (
        "a few resource names per request, consumed and deleted by the engine",
        "webui request_resource_reload_names appends; codexactivity reads and removes",
        "append fails -> the reload is not requested (the next save re-asks)",
    ),
    "/data/codex/repair_remote_maps": (
        "an empty flag file",
        "installers/hub_update.sh reserve it by temp+rename; codexactivity deletes it",
        "reserve fails -> the update is refused before anything is installed",
    ),
    "/data/codex/update_state.conf": (
        "a small state file from the legacy Android TV service: removed only after its plugin takes over",
        "bundled_plugins.sh retires the service after conversion; an unconverted hub keeps it",
        "nothing new is written",
    ),
    "/data/codex/bin/": (
        "the payload's fixed binary set, each replaced whole",
        "installers and hub_update.sh apply: temp+rename, one file at a time, capacity planned before any byte is sent",
        "refused or rolled back; a held binary is freed first (tier 2)",
    ),
    # The payload's fixed scripts and their config, each replaced whole by
    # the installer (the same temp+rename rule as the binaries).
    "/data/codex/offline_egress_guard.sh": (
        "the payload script itself, replaced whole",
        "installer/hub_update: temp+rename, capacity planned before any byte is sent",
        "refused or rolled back",
    ),
    "/data/codex/usb_eth_service.sh": (
        "the payload script itself, replaced whole",
        "installer/hub_update: temp+rename, capacity planned before any byte is sent",
        "refused or rolled back",
    ),
    "/data/codex/init.sh": (
        "the payload script itself, replaced whole",
        "installer/hub_update: temp+rename, capacity planned before any byte is sent",
        "refused or rolled back",
    ),
    "/data/codex/codex_breadcrumb.sh": (
        "the payload script itself, replaced whole",
        "installer/hub_update: temp+rename, capacity planned before any byte is sent",
        "refused or rolled back",
    ),
    "/data/codex/recovery_ap.sh": (
        "the payload script itself, replaced whole",
        "installer/hub_update: temp+rename, capacity planned before any byte is sent",
        "refused or rolled back",
    ),
    "/data/codex/usb_port_service.sh": (
        "the payload script itself, replaced whole",
        "installer/hub_update: temp+rename, capacity planned before any byte is sent",
        "refused or rolled back",
    ),
    "/data/codex/androidtv_service.sh": (
        "removed only after the Android TV plugin takes over; an unconverted legacy TV keeps it",
        "bundled_plugins.sh removes it after conversion; init.sh starts it while unconverted",
        "nothing new is written",
    ),
    "/data/codex/webos_service.sh": (
        "removed only after the LG webOS plugin takes over; an unconverted legacy TV keeps it",
        "bundled_plugins.sh removes it after conversion; init.sh starts it while unconverted",
        "nothing new is written",
    ),
    "/data/codex/usb_eth.conf": (
        "the USB Ethernet service's small fixed config",
        "webui routes_network.c writes it whole from a size-checked form",
        "write fails -> the request is answered with an error",
    ),
    # 3.0 settings: one small fixed-shape file each, written whole.
    "/data/codex/usb_wifi_dongle.conf": (
        "ENABLED= and COUNTRY= lines (a form with a two-letter country)",
        "webui routes_network.c write_file_atomic (temp+rename) from a validated request, under a lock",
        "write fails -> the request is answered 500 and the old file stays",
    ),
    "/data/codex/usb_ble_dongle.conf": (
        "one ENABLED= line",
        "webui routes_ble.c writes it whole",
        "write fails -> the request is answered with an error",
    ),
    "/data/codex/builtin_wifi_mac": (
        "one MAC address line",
        "usb_port_service.sh save_builtin_mac: rewritten only when the built-in radio's MAC differs from the saved one",
        "the write is skipped (stderr discarded); the dongle falls back to the radio's current MAC",
    ),
    "/data/codex/night_mode.conf": (
        "one character, 0 or 1",
        "webui routes_remotes.c write_file_atomic (temp+rename); rolled back to the old value if the remote refuses",
        "write fails -> the request is answered with an error",
    ),
    # The plugin framework (plugin-service, plugin workers and their sidecars).
    "/data/codex/plugins": (
        "versioned plugin slots (one active, one known-good previous) plus the per-plugin vault: a record <= 16 KiB, a plugin's vault <= 128 KiB (PLUGIN_VAULT_QUOTA_MAX)",
        "plugin-service: package.c and vault.c refuse a write that would take logical /data below the 1,536 KiB floor (448 KiB on mtd5); slots are activated by atomic rename after a health probe",
        "the install or vault write is refused with ENOSPC; the previous slot keeps running",
    ),
    "/data/codex/ble": (
        "bonds.tsv, one line per bonded BLE device (0600)",
        "codex_ble ble_bonds.c writes it whole by temp+rename",
        "the bond is not saved; the device pairs again next time",
    ),
    # A path on the Fire TV, reached over ADB, never on the hub's flash.
    "/data/local/tmp/": (
        "not on the hub: the Fire TV's own /data/local/tmp (inject.jar, inject.log), written over ADB by the Fire TV plugin worker",
        "the Fire TV (Android), outside Melodious's flash; the worker pushes the pinned jar only when its SHA-256 differs",
        "the push fails and the worker reports it; the hub's flash is not touched",
    ),
    "/data/codex/hal_remotes.tries": (
        "one small counter file",
        "rcS.local appends a line per failed load, deleted once hal_remotes loads",
        "append fails -> the two-screen retry still runs next boot",
    ),
    "/data/codex/androidtv": (
        "the Android TV plugin's fixed inputs, each <= MAX_RESOURCE_FILE",
        "webui writes members whole from a size-checked request",
        "write fails -> the request is answered with an error",
    ),
    "/data/codex/webos": (
        "the webOS plugin's fixed inputs, each <= MAX_RESOURCE_FILE",
        "webui writes members whole from a size-checked request",
        "write fails -> the request is answered with an error",
    ),
    "/data/codex/hal_remotes": (
        "the two-screen hal patch's fixed inputs",
        "installer uploads the patch set whole",
        "upload fails -> the install is refused",
    ),
    "/data/codex/ir-events.log": (
        "pre-2.6 legacy file: deleted by the breadcrumb's migrate, never written",
        "codex_breadcrumb.sh migrate removes it",
        "nothing new is written",
    ),
    "/data/codex/modules": (
        "the USB Ethernet module set the installer copies, fixed size",
        "install_webui.py copies the modules whole",
        "copy fails -> the install is refused",
    ),
    # /cache: staging that is swept, one link, and nothing else.
    "/cache/codex-install-": (
        "the installer's staging tree, bounded by the upload it stages and swept on the next run",
        "installers sweep_cache_stages; hub_update.sh cleanup_stale_stages sweeps the same shape",
        "placement falls back to RAM or the install is refused before it starts",
    ),
    "/cache/codex-update-": (
        "the desktop update's staging tree, bounded by the payload it stages and swept by status/apply",
        "hub_update.sh cleanup_stale_stages (status runs it at the start of every desktop update)",
        "the stage is removed on the next update; a running apply's stage is kept",
    ),
    "/cache/bin/bthid_keyboard": (
        "one symlink",
        "init.sh and hub_update.sh start_services: temp + rename, never ln -sf",
        "the link is left as it was; the old one keeps working",
    ),
    "/cache/memtester": (
        "the stock factory-test files (memtester.run/log), not ours: rcS.local writes them only in the factory test path",
        "stock rcS.local (guarded by /cache/memtester.run existing)",
        "the factory test loop holds the hub by design",
    ),
    # Files Melodious only ever removes. A deleted file is not a writer, but
    # the table stays honest by saying so.
    "/data/rootssh/bin/": (
        "the root tool's spare Dropbear: removed by the legacy cleanup, never written",
        "installers scan_root_tool_leftovers/clean_legacy_data and hub_update.sh cleanup_legacy",
        "nothing new is written",
    ),
    "/data/dropbearmulti": (
        "a Harmony-NG file: reported and removed, never written",
        "installers scan_harmony_ng/clean_harmony_ng",
        "nothing new is written",
    ),
    "/data/harmony": (
        "a Harmony-NG folder: reported, never written",
        "installers scan_harmony_ng (removal is the user's choice)",
        "nothing new is written",
    ),
    # Managed files that live on the read-only root but reach flash through
    # the unionfs write layer: replaced whole by the installer, same capacity
    # plan and temp+rename rule as the payload set.
    "/etc/init.d/rcS.local": (
        "the Melodious boot hook, replaced whole",
        "installer/hub_update: temp+rename (the unionfs copy-up lands on /data), capacity planned before any byte is sent",
        "refused or rolled back",
    ),
    "/usr/sbin/dropbear": (
        "the Dropbear wrapper, replaced whole (unionfs copy-up to /data)",
        "installer/hub_update and init.sh: temp+rename, never truncated in place",
        "refused or rolled back; the old wrapper keeps working",
    ),
    "/usr/sbin/dropbearkey": (
        "the Dropbear wrapper, replaced whole (unionfs copy-up to /data)",
        "installer/hub_update: temp+rename",
        "refused or rolled back",
    ),
}


def covered(path: str) -> str | None:
    """The registry entry whose prefix covers `path`, or None."""
    path = path.rstrip("/")
    for prefix in FLASH_WRITERS:
        if path.startswith(prefix.rstrip("/")):
            return prefix
    return None


def shell_write_paths(text: str, label: str, found: list[str]) -> None:
    """Write targets in hub-side shell: redirections and cp/mv/ln destinations
    on /data or /cache. Variables and quoted expansions are left alone: only
    literal paths count, which is what a new writer would spell out."""
    for m in re.finditer(r">{1,2}\s*(\$R)?((?:/data|/cache)/[A-Za-z0-9_./*-]+)", text):
        found.append((label, m.group(2).rstrip('"')))
    for m in re.finditer(
        r"\b(?:cp|mv|ln)\b[^;\n|&]*?((?:/data|/cache)/[A-Za-z0-9_./*-]+)", text
    ):
        found.append((label, m.group(1)))


def c_write_paths(text: str, label: str, found: list[str]) -> None:
    """Literal /data or /cache paths in C write contexts, plus the config
    macros that define them (any macro whose value is a flash path is a
    write target someone fopen()s with "w"/"a")."""
    for m in re.finditer(r'fopen\s*\(\s*[^,]+,\s*"[wa]', text):
        for p in re.finditer(r'"((?:/data|/cache)/[A-Za-z0-9_./-]+)"', m.group(0)):
            found.append((label, p.group(1)))
    for m in re.finditer(
        r'#define\s+\w+\s+"((?:/data|/cache)/[A-Za-z0-9_./-]+)"', text
    ):
        found.append((label, m.group(1)))


def lua_write_paths(text: str, label: str, found: list[str]) -> None:
    for m in re.finditer(
        r'io\.open\s*\(\s*[^,]+,\s*"[wa][^"]*"', text
    ):
        for p in re.finditer(r'"((?:/data|/cache)/[A-Za-z0-9_./-]+)"', m.group(0)):
            found.append((label, p.group(1)))
    for m in re.finditer(r'os\.remove\s*\(\s*"((?:/data|/cache)/[A-Za-z0-9_./-]+)"', text):
        found.append((label, m.group(1) + " (removed, never written)"))


def main(argv: list[str]) -> int:
    del argv  # takes no arguments
    findings: list[str] = []
    found: list[tuple[str, str]] = []

    shell_targets = sorted(
        [str(p) for p in (REPO / "payload/scripts").glob("*.sh")]
        + [str(REPO / "payload/scripts/rcS.local")]
        + [str(REPO / "desktop/src/hub-update/hub_update.sh")]
    )
    for target in shell_targets:
        p = Path(target)
        shell_write_paths(p.read_text(encoding="utf-8", errors="replace"), str(p), found)

    c_targets = sorted(
        [str(p) for p in (REPO / "payload/source").glob("*.c")]
        + [str(p) for p in (REPO / "payload/source/webui").glob("*.c")]
        + [str(REPO / "payload/source/webui/config_paths.h")]
    )
    for target in c_targets:
        p = Path(target)
        c_write_paths(p.read_text(encoding="utf-8", errors="replace"), str(p), found)

    for p in sorted((REPO / "payload/scripts").glob("*.lua")):
        lua_write_paths(p.read_text(encoding="utf-8", errors="replace"), str(p), found)

    for p in [REPO / "install_webui.py", REPO / "install_webui.ps1",
              REPO / "restore_backup.ps1"]:
        if not p.exists():
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        for lineno, line in enumerate(text.splitlines(), start=1):
            # Only a literal in write-target position counts: after a
            # redirection, or as a cp/mv/ln/cat-into destination. Mentions
            # inside scans, greps and rms are not writes.
            for m in re.finditer(r">{1,2}\s*\"?((?:/data|/cache)/[A-Za-z0-9_./-]+)", line):
                found.append((f"{p.name}:{lineno}", m.group(1)))
            for m in re.finditer(
                r"\b(?:cp|mv|ln|cat)\b[^;|&]*?\"?((?:/data|/cache)/[A-Za-z0-9_./-]+)", line
            ):
                found.append((f"{p.name}:{lineno}", m.group(1)))

    for label, path in found:
        entry = covered(path)
        if entry is None:
            findings.append(f"{label}: writes `{path}` with no entry in FLASH_WRITERS; add the path, its cap and its enforcer")
        else:
            cap, enforcer, _ = FLASH_WRITERS[entry]
            if not cap.strip() or not enforcer.strip():
                findings.append(f"{label}: `{path}` is registered under `{entry}` with no cap or no enforcer")

    if findings:
        for f in findings:
            print(f)
        print(f"check_flash_writers: {len(findings)} finding(s); every file Melodious writes to /data or /cache needs a declared cap and enforcer in {Path(__file__).name}. See docs/ARCHITECTURE.md, 'Files Melodious writes to hub flash'.")
        return 1
    print(f"check_flash_writers: every flash write path is registered with a cap ({len(FLASH_WRITERS)} entries)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
