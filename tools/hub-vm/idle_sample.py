#!/usr/bin/env python3
"""Measure what an idle hub has left: the numbers behind the idle table.

Boots a flash image that already has a payload installed (a copy; the image
given is never written) on one RAM profile of the Path A hub VM, waits for
/api/config-ready, lets the hub idle, and samples /proc/meminfo and every
process's VmRSS:

    # three samples a minute apart after five idle minutes
    python3 tools/hub-vm/idle_sample.py --base-image flash.bin --profile 32-tight

    # the same, then keep idling to minute 30, sampling every minute: OOM
    # kills, the engine's pid, the age of its watchdog file
    python3 tools/hub-vm/idle_sample.py --base-image flash.bin --profile 32-tight --soak 30

A base image is a hub VM work image after an install, for example
tools/hub-vm/work/<name>/flash.bin once check.sh or install_webui.py has run
against `run.sh --mode ide --name <name>`. To compare two payloads, install
each over a copy of the same image and run this on both.

docs/ARCHITECTURE.md ("What runs while the hub is idle") has the table this
produced, and tools/ci/check_idle_budget.py the per-program RSS it guards.
Measure on 32-tight (mem=23M) and 32-real (mem=33M); a new always-on program
is declared with its 32-tight RSS.

What to know when reading the numbers:

  * VmRSS, not PSS: the 2.6.31 kernel has no /proc/<pid>/smaps, and RSS
    counts pages processes share. MemFree and the installers' usable sum
    (MemFree + Inactive(file) + SReclaimable) move by less than the RSS of
    whatever was removed.
  * The VM has no hal, bluetoothd, wpa_supplicant or watchdog, so a real
    hub has less free than any figure here. Compare runs with each other.
  * The Malta kernel calibrates its clock once, at boot. On a busy host it
    can come out several times slow, and five idle minutes are then not five
    guest minutes: this boots again until the guest clock keeps wall time
    within 10%.
  * Each sample is one SSH login, a few hundred kB for a moment. On 32-tight
    that alone can be what pushes the hub into an OOM kill; it is the same
    for every run, so runs still compare.

Exits 0 with SKIP when QEMU, the 2.6.31 VM kernel or the SSH key is missing,
like the other hub-vm tools: CI has no firmware.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
RUN_SH = os.path.join(HERE, "run.sh")
KERNEL_2631 = os.path.join(HERE, "out", "vmlinux-hubvm-2631")

SAMPLE = r'''
echo "===SELF==="; echo "$PPID $$"
echo "===CMDLINE==="; cat /proc/cmdline
echo "===MEMINFO==="; cat /proc/meminfo
echo "===UPTIME==="; cat /proc/uptime
echo "===WATCHDOG==="; date +%s; date -r /var/volatile/watchdog/luaworks +%s 2>/dev/null
echo "===OOM==="; dmesg | grep 'Killed process'
echo "===PROCS==="
for p in /proc/[0-9]*; do
  pid=${p#/proc/}
  cmd=$(tr '\000' ' ' < "$p/cmdline" 2>/dev/null)
  [ -n "$cmd" ] || continue
  rss=$(awk '/^VmRSS:/{print $2; exit}' "$p/status" 2>/dev/null)
  ppid=$(awk '/^PPid:/{print $2; exit}' "$p/status" 2>/dev/null)
  echo "PROC|$pid|$ppid|${rss:-0}|$cmd"
done
'''


def find_key() -> str:
    for cand in (os.environ.get("HUBVM_KEY", ""), os.path.expanduser("~/.ssh/harmony_owner_ed25519"),
                 os.path.expanduser("~/.ssh/harmony_owner_rsa")):
        if cand and os.path.isfile(cand):
            return cand
    return ""


class Vm:
    def __init__(self, name: str, profile: str, ssh_port: int, web_port: int, key: str):
        self.name, self.profile, self.ssh_port, self.web_port, self.key = name, profile, ssh_port, web_port, key
        self.work = os.path.join(HERE, "work", name)
        self.known_hosts = os.path.join(self.work, "known_hosts")

    def ctl(self, *args: str) -> subprocess.CompletedProcess:
        env = dict(os.environ, HUBVM_SSH_PORT=str(self.ssh_port), HUBVM_WEB_PORT=str(self.web_port))
        return subprocess.run(["sh", RUN_SH, *args, "--name", self.name], env=env, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)

    def ssh(self, command: str, timeout: int = 120) -> str:
        return subprocess.check_output(
            ["ssh", "-n", "-p", str(self.ssh_port), "-i", self.key, "-o", "IdentitiesOnly=yes",
             "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", "-o", "ServerAliveInterval=5",
             "-o", "ServerAliveCountMax=4", "-o", "StrictHostKeyChecking=no", "-o", "LogLevel=ERROR",
             "-o", f"UserKnownHostsFile={self.known_hosts}", "root@127.0.0.1", command],
            stderr=subprocess.STDOUT, text=True, timeout=timeout)

    def uptime(self) -> float:
        return float(self.ssh("cat /proc/uptime", timeout=30).split()[0])

    def wait_ssh(self, seconds: int) -> bool:
        end = time.time() + seconds
        while time.time() < end:
            try:
                self.ssh("true", timeout=8)
                return True
            except Exception:
                time.sleep(1)
        return False

    def wait_ready(self, seconds: int) -> bool:
        end = time.time() + seconds
        while time.time() < end:
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{self.web_port}/api/config-ready", timeout=5) as resp:
                    if json.loads(resp.read().decode()).get("ready") is True:
                        return True
            except Exception:
                pass
            time.sleep(2)
        return False

    def boot(self, base_image: str) -> float:
        """Boot a fresh copy of base_image until the guest clock keeps wall
        time; returns the clock rate."""
        for _attempt in range(8):
            self.ctl("--stop")
            time.sleep(2)
            shutil.rmtree(self.work, ignore_errors=True)
            os.makedirs(self.work)
            shutil.copy2(base_image, os.path.join(self.work, "flash.bin"))
            booted = self.ctl("--kernel", "2631", "--ram", self.profile, "--mode", "ide")
            if booted.returncode != 0 or not self.wait_ssh(240):
                raise RuntimeError("the VM did not boot:\n" + booted.stdout[-2000:])
            a, wall_a = self.uptime(), time.time()
            time.sleep(12)
            b, wall_b = self.uptime(), time.time()
            rate = (b - a) / (wall_b - wall_a)
            if 0.9 <= rate <= 1.1:
                return rate
        raise RuntimeError("the guest clock never calibrated within 10% in 8 boots (busy host?)")


def parse(raw: str) -> dict:
    sections: dict[str, list[str]] = {}
    current = None
    for line in raw.splitlines():
        if line.startswith("===") and line.endswith("==="):
            current = line.strip("=")
            sections[current] = []
        elif current:
            sections[current].append(line)
    mem = {}
    for line in sections.get("MEMINFO", []):
        key, _, value = line.partition(":")
        words = value.split()
        if words and words[0].isdigit():
            mem[key] = int(words[0])
    own = {int(w) for line in sections.get("SELF", []) for w in line.split() if w.isdigit()}
    procs = []
    for line in sections.get("PROCS", []):
        # The sampling shell's own command line is this script, PROC lines
        # and all: only a line that really is a record counts.
        parts = line.split("|", 4)
        if len(parts) != 5 or parts[0] != "PROC" or not all(p.isdigit() for p in parts[1:4]):
            continue
        if int(parts[1]) not in own and int(parts[2]) not in own:
            procs.append({"pid": int(parts[1]), "rss_kb": int(parts[3]), "cmdline": parts[4].strip()})
    stamps = [int(line) for line in sections.get("WATCHDOG", []) if line.strip().isdigit()]
    engine = [p["pid"] for p in procs if p["cmdline"].startswith("/usr/bin/lua main.lua")]
    return {
        "cmdline": (sections.get("CMDLINE") or [""])[0],
        "uptime_s": float((sections.get("UPTIME") or ["0"])[0].split()[0]),
        "meminfo_kb": mem,
        "usable_kb": mem.get("MemFree", 0) + mem.get("Inactive(file)", 0) + mem.get("SReclaimable", 0),
        "processes": procs,
        "engine_pid": engine[0] if engine else None,
        "watchdog_age_s": stamps[0] - stamps[1] if len(stamps) > 1 else None,
        "oom_kills": [line.strip() for line in sections.get("OOM", []) if line.strip()],
    }


def program(cmdline: str) -> str:
    """One name per program, so a shell and its changing sleep do not make a
    new row each sample."""
    words = cmdline.split()
    if not words:
        return cmdline
    if words[0] in ("/bin/sh", "sh") and len(words) > 1:
        return " ".join(os.path.basename(w) if w.startswith("/") else w for w in words[1:3])
    if os.path.basename(words[0]) == "sleep":
        return " ".join(words[:2])
    return os.path.basename(words[0])


def report(result: dict) -> None:
    idle = [s for s in result["samples"] if s["minute"] in (5, 6, 7)]
    mem = re.search(r"mem=(\d+M)", idle[0]["cmdline"])
    line = lambda key: " / ".join(f"{s['meminfo_kb'].get(key, 0):,}" for s in idle)
    print(f"profile {result['profile']} (kernel 2.6.31, mem={mem.group(1) if mem else '?'}, "
          f"MemTotal {idle[0]['meminfo_kb'].get('MemTotal', 0):,} kB), guest clock rate {result['clock_rate']:.2f}")
    print(f"  MemFree kB           {line('MemFree')}")
    print(f"  Inactive(file) kB    {line('Inactive(file)')}")
    print(f"  SReclaimable kB      {line('SReclaimable')}")
    print("  installer-usable kB  " + " / ".join(f"{s['usable_kb']:,}" for s in idle))
    print(f"  AnonPages kB         {line('AnonPages')}")
    print("  guest uptime s       " + " / ".join(f"{s['uptime_s']:.0f}" for s in idle))
    rss: dict[str, list[int]] = {}
    for s in idle:
        seen: dict[str, int] = {}
        for p in s["processes"]:
            seen[program(p["cmdline"])] = seen.get(program(p["cmdline"]), 0) + p["rss_kb"]
        for name, kb in seen.items():
            rss.setdefault(name, []).append(kb)
    print("  VmRSS kB (median), in how many of the samples:")
    for name in sorted(rss, key=lambda n: -statistics.median(rss[n])):
        print(f"    {int(statistics.median(rss[name])):6,}  {len(rss[name])}/{len(idle)}  {name}")
    if result["soak_minutes"]:
        samples = result["samples"]
        ages = [s["watchdog_age_s"] for s in samples if s["watchdog_age_s"] is not None]
        kills = samples[-1]["oom_kills"]
        print(f"  soak: {len(samples)} samples to wall minute {samples[-1]['minute']} "
              f"(guest uptime {samples[0]['uptime_s']:.0f} s to {samples[-1]['uptime_s']:.0f} s)")
        print(f"    OOM kills: {len(kills)}" + "".join(f"\n      {k}" for k in kills))
        print(f"    engine pid: {sorted({str(s['engine_pid']) for s in samples})}")
        print(f"    engine watchdog file age: max {max(ages) if ages else '?'} s "
              f"(the stock watchdog resets a real hub at 15 s)")
    for error in result["errors"]:
        print(f"  NOTE: {error}")


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--base-image", required=True, help="a flash.bin with the payload installed (copied, never written)")
    ap.add_argument("--profile", default="32-tight", choices=("32-tight", "32-real", "64"))
    ap.add_argument("--soak", type=int, default=0, metavar="MINUTES",
                    help="keep idling to this wall minute, sampling every minute")
    ap.add_argument("--name", default="idle-sample")
    ap.add_argument("--ssh-port", type=int, default=12290)
    ap.add_argument("--web-port", type=int, default=18190)
    ap.add_argument("--json", help="also write every sample to this file")
    args = ap.parse_args(argv)
    key = find_key()
    for what, ok in (("qemu-system-mips", shutil.which(os.environ.get("QEMU", "qemu-system-mips"))),
                     (KERNEL_2631, os.path.isfile(KERNEL_2631)), ("an SSH key for the hub (HUBVM_KEY)", key),
                     (args.base_image, os.path.isfile(args.base_image))):
        if not ok:
            print(f"SKIP: {what} not found; nothing was measured")
            return 0
    vm = Vm(args.name, args.profile, args.ssh_port, args.web_port, key)
    result = {"profile": args.profile, "kernel": "2631", "base_image": args.base_image,
              "soak_minutes": args.soak, "samples": [], "errors": []}
    try:
        result["clock_rate"] = vm.boot(args.base_image)
        if not vm.wait_ready(300):
            result["errors"].append("/api/config-ready was not true within 300 s")
        ready = time.time()
        for minute in range(0, max(args.soak, 7) + 1):
            time.sleep(max(0.0, ready + minute * 60 - time.time()))
            if not (minute in (5, 6, 7) or (args.soak and minute <= args.soak)):
                continue
            try:
                sample = parse(vm.ssh(SAMPLE))
            except Exception as error:
                result["errors"].append(f"minute {minute}: no sample ({error!r})")
                continue
            sample["minute"] = minute
            result["samples"].append(sample)
            if sample["engine_pid"] is None:
                result["errors"].append(f"minute {minute}: the engine is not running")
    finally:
        vm.ctl("--stop")
    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(result, f, indent=1)
    if not [s for s in result["samples"] if s["minute"] in (5, 6, 7)]:
        print("FAIL: no idle sample was taken")
        for error in result["errors"]:
            print(f"  {error}")
        return 1
    report(result)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
