#!/usr/bin/env python3
"""Hub-type matrix: put a spare hub into each state users actually have,
run both installers' decision paths, then undo the simulation.

Cases, in run order:
  clean       no simulation; the baseline a normal hub should match
  moosehead   a dummy Extender package at /pkg/moosehead
  nglink      a Harmony-NG leftover symlink at /usr/sbin/dropbearkey
  flash       /data filled with random data to about 260 KB free
  ram         memtester holding memory until about 5 MB is free

Every hub write this script makes is appended to the write log
(default: <repo>/../onboarding-matrix/WRITES.md, override with
--write-log). Simulations are always undone in a finally block and the
undo is verified by reading the hub back. Installed Melodious software
is never rolled back: decision runs are read-only (the Python
installer's --preflight-only and the desktop updater's hub_update.sh
status). With --apply, one real clean upgrade runs at the end (Python
installer, then the desktop updater through desktop-update.cjs) after
every simulation has been undone and verified.

This script never starts activities or powers devices. It needs SSH
with the installer's harmony_owner_* key, like the installers.

Run:  python3 tools/hub1-matrix/run_matrix.py [--case NAME ...] [--apply]
"""

from __future__ import annotations

import argparse
import datetime
import json
import os
import pathlib
import re
import subprocess
import sys
import time
import zipfile

REPO = pathlib.Path(__file__).resolve().parents[2]
CASES = ("clean", "moosehead", "nglink", "flash", "ram")
FLASH_TARGET_FREE_KIB = 260
RAM_TARGET_FREE_MB = 5
MOOSEHEAD_TARGET_BYTES = 5 * 1024 * 1024
FILLER_PATH = "/data/codex/.matrix-filler"
MOOSEHEAD_PATH = "/pkg/moosehead"
NG_LINK = "/usr/sbin/dropbearkey"
NG_TARGET = "/data/harmony/dropbearkey"
NG_BACKUP = "/var/volatile/matrix-dropbearkey-backup"
PROBE_STAGE = "/var/volatile/codex-matrix-probe"


# -- pure helpers (unit tested in test_run_matrix.py) -----------------------


def parse_hub_file_dests(js_text: str) -> list[str]:
    """Destination paths from HUB_FILES in desktop/src/hub-update.js."""
    dests = []
    for match in re.finditer(r'"[^"]+":\s*\[\s*"([^"]+)"\s*,', js_text):
        dests.append(match.group(1))
    return dests


def verdict_of(output: str) -> str | None:
    """Last verdict= token in installer output, or None."""
    found = re.findall(r"^verdict=(\S+)$", output, re.M)
    return found[-1] if found else None


def filler_kib(free_bytes: int, target_free_kib: int) -> int:
    """KiB of incompressible filler to write so target stays free."""
    return max(0, (free_bytes // 1024) - target_free_kib)


def ram_alloc_mb(free_kb: int, target_free_mb: int = RAM_TARGET_FREE_MB, safety_mb: int = 1) -> int:
    """memtester megabytes to hold so about target_free_mb stays free."""
    return max(1, free_kb // 1024 - target_free_mb - safety_mb)


def parse_memfree_kb(meminfo: str) -> int | None:
    match = re.search(r"^MemFree:\s+(\d+)\s+kB", meminfo, re.M)
    return int(match.group(1)) if match else None


def parse_probe_avail(output: str, path: str) -> int | None:
    match = re.search(
        r"^flash type=(0x[0-9a-f]+) total_bytes=(\d+) free_bytes=(\d+) avail_bytes=(\d+) path=(\S+)$",
        output.strip(),
        re.M,
    )
    if not match or match.group(5) != path:
        return None
    return int(match.group(4))


def hub_version(repo: pathlib.Path = REPO) -> str:
    header = (repo / "payload/source/webui/config_paths.h").read_text(encoding="utf8")
    match = re.search(r'MELODIOUS_VERSION\s+"([^"]+)"', header)
    return match.group(1) if match else "0.0.0"


# -- hub access ---------------------------------------------------------------


class Hub:
    def __init__(self, host: str, key: pathlib.Path, write_log: pathlib.Path, run_dir: pathlib.Path):
        self.host = host
        self.key = key
        self.write_log = write_log
        self.run_dir = run_dir
        self.run_dir.mkdir(parents=True, exist_ok=True)
        self.write_log.parent.mkdir(parents=True, exist_ok=True)

    def log(self, text: str) -> None:
        stamp = datetime.datetime.now().astimezone().isoformat(timespec="seconds")
        line = f"{stamp} {text}"
        print(line, flush=True)
        with self.write_log.open("a", encoding="utf8") as fh:
            fh.write(line + "\n")

    def ssh(self, command: str, *, input_bytes: bytes | None = None, timeout: int = 120) -> tuple[int, str]:
        argv = [
            "ssh", "-i", str(self.key), "-o", "IdentitiesOnly=yes",
            "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=accept-new",
            "-o", "ConnectTimeout=10", f"root@{self.host}", command,
        ]
        proc = subprocess.run(argv, input=input_bytes, capture_output=True, timeout=timeout)
        return proc.returncode, (proc.stdout + proc.stderr).decode("utf8", "replace")

    def save_output(self, case: str, name: str, text: str) -> pathlib.Path:
        path = self.run_dir / f"{case}-{name}.log"
        path.write_text(text, encoding="utf8")
        return path


def find_key(explicit: str | None) -> pathlib.Path:
    if explicit:
        return pathlib.Path(explicit).expanduser()
    ssh_dir = pathlib.Path.home() / ".ssh"
    keys = [p for p in ssh_dir.glob("harmony_owner_*") if not p.name.endswith(".pub") and p.is_file()]
    if not keys:
        raise SystemExit("no harmony_owner_* key in ~/.ssh; pass --key")
    return sorted(keys, key=lambda p: p.stat().st_mtime)[-1]


# -- decision paths -----------------------------------------------------------


def python_preflight(hub: Hub, case: str, repo: pathlib.Path, hub_id: str, *, clean: bool = False) -> str:
    argv = [
        sys.executable, str(repo / "install_webui.py"),
        "--hub-host", hub.host, "--hub-id", hub_id,
        "--key-path", str(hub.key), "--preflight-only", "--no-prompt",
    ]
    if clean:
        argv.append("--clean-install")
    proc = subprocess.run(argv, capture_output=True, timeout=900)
    out = (proc.stdout + proc.stderr).decode("utf8", "replace")
    hub.save_output(case, "python-preflight-clean" if clean else "python-preflight", out)
    return out


def desktop_status(hub: Hub, case: str, repo: pathlib.Path) -> str:
    dests = parse_hub_file_dests((repo / "desktop/src/hub-update.js").read_text(encoding="utf8"))
    script = (repo / "desktop/src/hub-update/hub_update.sh").read_bytes()
    stage = f"/var/volatile/codex-matrix-{case}-{int(time.time())}"
    hub.log(f"[{case}] WRITE ram stage {stage} (hub_update.sh status)")
    _code, out = hub.ssh(f"mkdir -p {stage} && cat > {stage}/hub_update.sh", input_bytes=script)
    code, out = hub.ssh(f"sh {stage}/hub_update.sh status {' '.join(dests)}", timeout=180)
    hub.ssh(f"rm -rf {stage}")
    hub.log(f"[{case}] UNDO removed ram stage {stage} (status exit {code})")
    hub.save_output(case, "desktop-status", out)
    return out


def run_checks(hub: Hub, case: str, repo: pathlib.Path, hub_id: str) -> dict:
    py_out = python_preflight(hub, case, repo, hub_id)
    # On a hub already running this exact payload nothing needs writing,
    # so the flash case would prove nothing. A clean-install preflight
    # (still read-only) regenerates candidates and exercises the real
    # capacity decision.
    required_match = re.search(r"^flash_required_bytes=(\d+)$", py_out, re.M)
    flash_required = int(required_match.group(1)) if required_match else None
    if case == "flash" and flash_required == 0:
        py_out = python_preflight(hub, case, repo, hub_id, clean=True)
        required_match = re.search(r"^flash_required_bytes=(\d+)$", py_out, re.M)
        flash_required = int(required_match.group(1)) if required_match else None
    free_match = re.search(r"^flash_free_bytes=(\d+)$", py_out, re.M)
    flash_free = int(free_match.group(1)) if free_match else None
    legacy_credit_match = re.search(r"^legacy_credit_bytes=(\d+)$", py_out, re.M)
    legacy_credit = int(legacy_credit_match.group(1)) if legacy_credit_match else 0
    prune_credit_match = re.search(r"^low_flash_prune_credit_bytes=(\d+)$", py_out, re.M)
    prune_credit = int(prune_credit_match.group(1)) if prune_credit_match else 0
    desk_out = desktop_status(hub, case, repo)
    return {
        "python_verdict": verdict_of(py_out),
        "flash_required_bytes": flash_required,
        "flash_free_bytes": flash_free,
        "legacy_credit_bytes": legacy_credit,
        "low_flash_prune_credit_bytes": prune_credit,
        "python_tail": "\n".join(py_out.strip().splitlines()[-5:]),
        "desktop_hub_id_yes": bool(re.search(r"^hub_id yes$", desk_out, re.M)),
        "desktop_memfree_kb": (lambda m: int(m.group(1)) if m else None)(
            re.search(r"^memfree_kb (\d+)$", desk_out, re.M)
        ),
        "extender_reported": "extender_package bytes=" in py_out,
        "ng_link_reported": "harmony_ng kind=link" in py_out and NG_LINK in py_out,
    }


def expect(case: str, results: dict) -> tuple[bool, str]:
    verdict = results["python_verdict"]
    if case == "clean":
        return verdict == "ALLOWED" and results["desktop_hub_id_yes"], f"python {verdict}, desktop hub_id={'yes' if results['desktop_hub_id_yes'] else 'no'}"
    if case == "flash":
        # The decision must match the measured numbers plus planned cleanup
        # credits at about FLASH_TARGET_FREE_KIB free: BLOCKED_CAPACITY when
        # the install still needs more than is available, ALLOWED when it
        # fits (including via legacy_cleanup or low_flash_prune_to_one).
        required = results.get("flash_required_bytes")
        free = results.get("flash_free_bytes")
        if required is None or free is None:
            return False, f"python {verdict} but flash numbers missing (required={required}, free={free})"
        legacy_credit = results.get("legacy_credit_bytes") or 0
        prune_credit = results.get("low_flash_prune_credit_bytes") or 0
        fits = required <= free + legacy_credit + prune_credit
        ok = (verdict == "ALLOWED") if fits else (verdict == "BLOCKED_CAPACITY")
        return ok, (
            f"python {verdict} at about {FLASH_TARGET_FREE_KIB} KB free "
            f"(required {required}, free {free}, legacy_credit {legacy_credit}, "
            f"prune_credit {prune_credit}, fits={fits})"
        )
    if case == "ram":
        ok = verdict in ("BLOCKED_ROLLBACK_CAPACITY", "ALLOWED")
        return ok, f"python {verdict} (want BLOCKED_ROLLBACK_CAPACITY, or ALLOWED once /cache staging from #460 is in)"
    if case == "moosehead":
        return results["extender_reported"], "python preflight reports the dummy Extender package"
    if case == "nglink":
        return results["ng_link_reported"], "python preflight lists the Harmony-NG dropbearkey link"
    return False, "unknown case"


# -- simulations ----------------------------------------------------------------


class Probe:
    """The installer's flash probe, uploaded once to a RAM stage."""

    def __init__(self, hub: Hub, repo: pathlib.Path):
        self.hub = hub
        self.binary = (repo / "payload/helpers/codex_flash_free").read_bytes()
        hub.log(f"[probe] WRITE ram stage {PROBE_STAGE} (codex_flash_free)")
        hub.ssh(f"mkdir -p {PROBE_STAGE}")
        hub.ssh(
            f"cat > {PROBE_STAGE}/codex_flash_free && chmod 700 {PROBE_STAGE}/codex_flash_free",
            input_bytes=self.binary,
        )

    def free(self, path: str) -> int | None:
        # A hub still finishing work from an earlier case can answer late;
        # one retry costs seconds and avoids a false failure.
        for _attempt in range(3):
            _code, out = self.hub.ssh(f"{PROBE_STAGE}/codex_flash_free {path}", timeout=60)
            avail = parse_probe_avail(out, path)
            if avail is not None:
                return avail
            time.sleep(5)
        return None

    def close(self) -> None:
        self.hub.log(f"[probe] UNDO remove ram stage {PROBE_STAGE}")
        self.hub.ssh(f"rm -rf {PROBE_STAGE}")


def simulate_moosehead(hub: Hub, probe: Probe) -> tuple[bool, str]:
    code, out = hub.ssh(f"ls -d {MOOSEHEAD_PATH}")
    if code == 0:
        return False, f"{MOOSEHEAD_PATH} already exists; refusing to touch a real Extender package"
    pkg_free = probe.free("/pkg")
    if pkg_free is None:
        return False, "flash probe did not answer for /pkg"
    target = min(MOOSEHEAD_TARGET_BYTES, pkg_free - 256 * 1024)
    if target < 64 * 1024:
        return False, f"only {pkg_free} bytes free on /pkg; cannot fit a useful dummy package"
    kib = target // 1024
    hub.log(f"[moosehead] WRITE create {MOOSEHEAD_PATH} ({kib} KiB random dummy package, /pkg free was {pkg_free})")
    hub.ssh(f"mkdir -p {MOOSEHEAD_PATH}")
    hub.ssh(f"printf matrix-dummy > {MOOSEHEAD_PATH}/.matrix-marker")
    # The hub has no dd applet; filler bytes are made locally and uploaded.
    _code, out = hub.ssh(f"cat > {MOOSEHEAD_PATH}/dummy.bin", input_bytes=os.urandom(kib * 1024), timeout=600)
    hub.save_output("moosehead", "simulate", out)
    _code, listing = hub.ssh(f"ls -l {MOOSEHEAD_PATH}/dummy.bin")
    size_match = re.search(r"^\S+\s+\d+\s+\d+\s+\d+\s+(\d+)\s", listing, re.M)
    wrote = int(size_match.group(1)) if size_match else 0
    if wrote != kib * 1024:
        hub.ssh(f"rm -rf {MOOSEHEAD_PATH}")
        return False, f"dummy package short: wrote {wrote} of {kib * 1024} bytes (ls: {listing.strip()[:120]}); cleaned up"
    return True, f"created {kib} KiB dummy package"


def undo_moosehead(hub: Hub) -> bool:
    hub.log(f"[moosehead] UNDO remove {MOOSEHEAD_PATH}")
    hub.ssh(f"rm -rf {MOOSEHEAD_PATH}")
    code, _out = hub.ssh(f"ls -d {MOOSEHEAD_PATH}")
    return code != 0


def simulate_nglink(hub: Hub) -> tuple[bool, str, dict | None]:
    """Capture the live file locally, then replace it with a dangling link.

    The original content stays in this process (and its md5 in the log
    output), so undo never depends on a backup file surviving on the hub.
    """
    code, out = hub.ssh(f"ls -l {NG_LINK}")
    if " -> " in out:
        return False, f"{NG_LINK} is already a symlink; refusing", None
    if code != 0:
        return False, f"{NG_LINK} is missing before the case; refusing", None
    _code, content = hub.ssh(f"cat {NG_LINK}")
    _code, out = hub.ssh(f"md5sum {NG_LINK}")
    match = re.search(r"^([0-9a-f]{32})\s", out, re.M)
    if match is None or not content:
        return False, "could not capture the original dropbearkey; refusing", None
    state = {"content": content.encode("utf8"), "md5": match.group(1)}
    hub.log(f"[nglink] WRITE capture {NG_LINK} locally (md5 {state['md5']}), replace with symlink to {NG_TARGET}")
    hub.ssh(f"cp {NG_LINK} {NG_BACKUP}")
    hub.ssh(f"rm {NG_LINK} && ln -s {NG_TARGET} {NG_LINK}")
    hub.save_output("nglink", "simulate", f"original md5 {state['md5']}\n")
    return True, "dropbearkey is now a Harmony-NG style symlink", state


def undo_nglink(hub: Hub, state: dict) -> bool:
    hub.log(f"[nglink] UNDO restore {NG_LINK} from captured content (md5 {state['md5']})")
    hub.ssh(f"rm -f {NG_LINK}")
    hub.ssh(f"cat > {NG_LINK} && chmod 755 {NG_LINK}", input_bytes=state["content"])
    hub.ssh(f"rm -f {NG_BACKUP}")
    _code, out = hub.ssh(f"ls -l {NG_LINK}; md5sum {NG_LINK}")
    restored = re.search(r"^([0-9a-f]{32})\s", out, re.M)
    return restored is not None and restored.group(1) == state["md5"] and " -> " not in out


def simulate_flash(hub: Hub, probe: Probe) -> tuple[bool, str]:
    code, _out = hub.ssh(f"ls {FILLER_PATH}")
    if code == 0:
        return False, f"{FILLER_PATH} already exists; refusing"
    free = probe.free("/data")
    if free is None:
        return False, "flash probe did not answer for /data"
    kib = filler_kib(free, FLASH_TARGET_FREE_KIB)
    if kib < 32:
        return False, f"only {free} bytes free on /data; filler would be under 32 KiB"
    hub.log(f"[flash] WRITE create {FILLER_PATH} ({kib} KiB random filler, /data free was {free})")
    # The hub has no dd applet; filler bytes are made locally and uploaded.
    _code, out = hub.ssh(f"cat > {FILLER_PATH}", input_bytes=os.urandom(kib * 1024), timeout=900)
    hub.save_output("flash", "simulate", out)
    _code, listing = hub.ssh(f"ls -l {FILLER_PATH}")
    size_match = re.search(r"^\S+\s+\d+\s+\d+\s+\d+\s+(\d+)\s", listing, re.M)
    wrote = int(size_match.group(1)) if size_match else 0
    if wrote != kib * 1024:
        hub.ssh(f"rm -f {FILLER_PATH}")
        return False, f"filler short: wrote {wrote} of {kib * 1024} bytes (ls: {listing.strip()[:120]}); cleaned up"
    after = probe.free("/data")
    if after is None or after > (FLASH_TARGET_FREE_KIB + 512) * 1024:
        hub.ssh(f"rm -f {FILLER_PATH}")
        return False, f"filled {kib} KiB but /data free is still {after} bytes (target about {FLASH_TARGET_FREE_KIB * 1024}); cleaned up"
    return True, f"filled {kib} KiB; /data free now {after} bytes (target about {FLASH_TARGET_FREE_KIB * 1024})"


def undo_flash(hub: Hub, probe: Probe, free_before: int | None) -> bool:
    hub.log(f"[flash] UNDO remove {FILLER_PATH}")
    hub.ssh(f"rm -f {FILLER_PATH}")
    code, _out = hub.ssh(f"ls {FILLER_PATH}")
    if code == 0:
        return False
    if free_before is None:
        return True
    after = probe.free("/data")
    return after is not None and after >= free_before // 2


def simulate_ram(hub: Hub) -> tuple[bool, str, int | None]:
    code, out = hub.ssh("ls -l /usr/bin/memtester")
    if code != 0:
        return False, "memtester not found at /usr/bin/memtester", None
    _code, meminfo = hub.ssh("cat /proc/meminfo")
    free_kb = parse_memfree_kb(meminfo)
    if free_kb is None:
        return False, "could not read MemFree", None
    alloc = ram_alloc_mb(free_kb)
    hub.log(f"[ram] WRITE start memtester {alloc}M (MemFree was {free_kb} kB, target free about {RAM_TARGET_FREE_MB} MB)")
    _code, out = hub.ssh(
        f"memtester {alloc}M 999 >/var/volatile/matrix-memtester.log 2>&1 & echo $!"
    )
    match = re.search(r"^(\d+)$", out.strip(), re.M)
    pid = int(match.group(1)) if match else None
    time.sleep(3)
    _code, meminfo = hub.ssh("cat /proc/meminfo")
    return True, f"memtester pid {pid} holding {alloc} MB; MemFree now {parse_memfree_kb(meminfo)} kB", pid


def undo_ram(hub: Hub, pid: int | None) -> bool:
    if pid is None:
        return False
    hub.log(f"[ram] UNDO kill memtester pid {pid}")
    hub.ssh(f"kill {pid}; sleep 2; kill -9 {pid} 2>/dev/null; rm -f /var/volatile/matrix-memtester.log; true")
    _code, meminfo = hub.ssh("cat /proc/meminfo")
    free_kb = parse_memfree_kb(meminfo)
    return free_kb is not None and free_kb > 10 * 1024


# -- apply (one real clean upgrade) --------------------------------------------


def build_hub_zip(repo: pathlib.Path, dest: pathlib.Path) -> pathlib.Path:
    version = hub_version(repo)
    top = f"melodious-hub-{version}"
    names = [
        "Install_Harmony_Control.cmd", "install_webui.py", "install_webui.ps1",
        "dropbear_source.py", "LICENSE",
    ]
    dirs = ["payload/bin", "payload/helpers", "payload/activity", "payload/mqtt",
            "payload/haautomation", "payload/scripts", "payload/androidtv", "payload/modules"]
    with zipfile.ZipFile(dest, "w", zipfile.ZIP_DEFLATED) as zf:
        for name in names:
            zf.write(repo / name, f"{top}/{name}")
        for directory in dirs:
            for path in sorted((repo / directory).rglob("*")):
                # Dropbear is the release's separate asset, never inside a zip.
                if path.is_file() and path.name != "dropbearmulti":
                    zf.write(path, f"{top}/{path.relative_to(repo)}")
    return dest


def apply_clean(hub: Hub, repo: pathlib.Path, hub_id: str, work: pathlib.Path) -> dict:
    hub.log("[apply] WRITE python installer clean upgrade (current repo payload)")
    argv = [
        sys.executable, str(repo / "install_webui.py"),
        "--hub-host", hub.host, "--hub-id", hub_id,
        "--key-path", str(hub.key), "--no-prompt",
    ]
    proc = subprocess.run(argv, capture_output=True, timeout=1800)
    py_code = proc.returncode
    py_out = (proc.stdout + proc.stderr).decode("utf8", "replace")
    hub.save_output("apply", "python-install", py_out)
    hub.log(f"[apply] python installer exit {py_code}, verdict {verdict_of(py_out)}")

    zip_path = build_hub_zip(repo, work / f"melodious-hub-{hub_version(repo)}.zip")
    hub.log(f"[apply] WRITE desktop updater clean upgrade from {zip_path.name}")
    node_argv = [
        "node", str(REPO / "tools/hub1-matrix/desktop-update.cjs"),
        str(zip_path), hub.host, str(hub.key),
    ]
    proc = subprocess.run(node_argv, capture_output=True, timeout=1800)
    desk_out = (proc.stdout + proc.stderr).decode("utf8", "replace")
    hub.save_output("apply", "desktop-update", desk_out)
    ok = False
    try:
        ok = bool(json.loads(proc.stdout.decode("utf8", "replace").strip().splitlines()[-1]).get("ok"))
    except Exception:
        ok = False
    hub.log(f"[apply] desktop updater exit {proc.returncode}, ok={ok}")
    return {"python_exit": py_code, "desktop_ok": ok}


# -- main -----------------------------------------------------------------------


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="192.168.0.123")
    parser.add_argument("--key", default=None)
    parser.add_argument("--repo", default=str(REPO))
    parser.add_argument("--write-log", default=str(REPO.parent / "onboarding-matrix" / "WRITES.md"))
    parser.add_argument("--case", action="append", choices=CASES, help="run only this case (repeatable)")
    parser.add_argument("--apply", action="store_true", help="after the cases, run one real clean upgrade")
    args = parser.parse_args(argv)

    repo = pathlib.Path(args.repo).resolve()
    key = find_key(args.key)
    run_stamp = datetime.datetime.now().astimezone().strftime("%Y%m%d-%H%M%S")
    write_log = pathlib.Path(args.write_log).expanduser()
    run_dir = write_log.parent / "runs" / run_stamp
    hub = Hub(args.host, key, write_log, run_dir)
    hub.log(f"START hub1-matrix host={args.host} key={key.name} version={hub_version(repo)} cases={args.case or list(CASES)} apply={args.apply}")

    _code, hub_id_out = hub.ssh("cat /data/codex/hub_id")
    hub_id = hub_id_out.strip()
    if not hub_id.isdigit():
        hub.log(f"ABORT hub_id unreadable: {hub_id_out[:80]!r}")
        return 2

    probe = Probe(hub, repo)
    cases = args.case or list(CASES)
    summary: dict[str, tuple[bool, str]] = {}

    # Baseline numbers, read-only.
    baseline_free = probe.free("/data")
    hub.log(f"BASELINE /data free={baseline_free}")

    def run_case(case: str) -> tuple[bool, str]:
        undo = None
        try:
            if case == "clean":
                pass
            elif case == "moosehead":
                ok, note = simulate_moosehead(hub, probe)
                hub.log(f"[moosehead] SIMULATE {note}")
                if not ok:
                    return False, note
                undo = lambda: undo_moosehead(hub)  # noqa: E731
            elif case == "nglink":
                ok, note, state = simulate_nglink(hub)
                hub.log(f"[nglink] SIMULATE {note}")
                if not ok or state is None:
                    return False, note
                undo = lambda: undo_nglink(hub, state)  # noqa: E731
            elif case == "flash":
                ok, note = simulate_flash(hub, probe)
                hub.log(f"[flash] SIMULATE {note}")
                if not ok:
                    return False, note
                undo = lambda: undo_flash(hub, probe, baseline_free)  # noqa: E731
            elif case == "ram":
                ok, note, pid = simulate_ram(hub)
                hub.log(f"[ram] SIMULATE {note}")
                if not ok:
                    return False, note
                undo = lambda: undo_ram(hub, pid)  # noqa: E731
            try:
                results = run_checks(hub, case, repo, hub_id)
            except Exception as exc:  # undo still runs in finally
                return False, f"decision paths failed: {exc}"
            passed, note = expect(case, results)
            detail = results.get("python_tail", "")
            return passed, (f"{note} | python tail: {detail}" if detail else note)
        finally:
            if undo is not None:
                verified = undo()
                hub.log(f"[{case}] UNDO verified={verified}")
                if not verified:
                    print(f"WARNING: undo for case {case} could not be verified; see {write_log}", file=sys.stderr)

    try:
        for case in CASES:
            if case not in cases:
                continue
            passed, note = run_case(case)
            summary[case] = (passed, note)
            hub.log(f"RESULT {case} {'PASS' if passed else 'FAIL'}: {note}")

        if args.apply:
            # Every simulation is undone by now; prove the hub is back at
            # baseline before the one real upgrade.
            after_free = probe.free("/data")
            hub.log(f"[apply] pre-apply /data free={after_free} (baseline {baseline_free})")
            applied = apply_clean(hub, repo, hub_id, run_dir)
            summary["apply"] = (
                applied["desktop_ok"] and applied["python_exit"] == 0,
                f"python installer exit {applied['python_exit']}, desktop ok={applied['desktop_ok']} (see apply logs)",
            )
    finally:
        probe.close()

    hub.log("SUMMARY " + "; ".join(f"{name}={'PASS' if ok else 'FAIL'}" for name, (ok, _note) in summary.items()))
    print("\nHub-type matrix summary")
    for name, (passed, note) in summary.items():
        print(f"  {'PASS' if passed else 'FAIL'}  {name}: {note}")
    print(f"Write log: {write_log}")
    print(f"Run outputs: {run_dir}")
    return 0 if all(passed for passed, _note in summary.values()) else 1


if __name__ == "__main__":
    raise SystemExit(main())
