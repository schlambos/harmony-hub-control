#!/usr/bin/env python3
"""[CI] The idle memory budget: what Melodious keeps running on an idle hub.

A 32 MB hub idles with a few MB of RAM to spare, and every process Melodious
leaves running comes out of it (docs/ARCHITECTURE.md, "What runs while the
hub is idle"). Services were added one at a time, each started on every hub
whether or not the setup used it, until an idle 32 MB hub was killing its own
processes. This check keeps that from growing back.

It reads every place that starts a Melodious program on the hub:

  * payload/scripts/init.sh (boot);
  * the restart step of the three installers: install_webui.py
    start_services, install_webui.ps1 Start-Services, and
    desktop/src/hub-update/hub_update.sh start_services;
  * codex_webui's start-up (payload/source/webui/main.c).

and fails when:

  * one of them starts a program that RESIDENTS below does not declare;
  * a program declared on-demand is started without its setup gate (an
    unconditional start on any one path means it runs on every hub);
  * the always-on programs' measured RSS adds up to more than
    IDLE_BUDGET_KB;
  * docs/ARCHITECTURE.md's idle table does not name a declared program.

Adding an always-on program is a product decision for 32 MB hubs: measure it
on the hub VM (tools/hub-vm, --kernel 2631, --ram 32-tight and 32-real),
declare it here with its RSS, add it to the docs table, and raise
IDLE_BUDGET_KB in the same PR, saying so. A program only some setups use
belongs behind a gate instead, like the ones below.

    python3 tools/ci/check_idle_budget.py            # check
    python3 tools/ci/check_idle_budget.py --report   # also list every start found
"""
from __future__ import annotations

import argparse
import importlib.util
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

ALWAYS = "always-on"      # runs on every hub while Melodious is on
ON_DEMAND = "on-demand"   # runs only when the setup uses it: must sit behind its gate
ONE_SHOT = "one-shot"     # starts, does its job, exits: nothing left at idle
K6_ONLY = "k6-only"       # 3.0: Linux 6.18 and a RAM floor gate it out of a 32 MB hub; its RSS is not in the budget

# Every Melodious program a start path may run. The key is the program's file
# name, plus its first argument when the same file does different jobs.
#   kind      ALWAYS / ON_DEMAND / ONE_SHOT
#   rss_kb    ALWAYS only: idle VmRSS of the whole group it leaves running
#             (the program, a wrapper shell, its sleep), measured on the Path A
#             hub VM at 32-tight (mem=23M); the 2.6.31 kernel has no PSS
#   gate      ON_DEMAND only: text that must appear in the condition the start
#             sits in ("self" for a script that checks the setup itself: see
#             SELF_GATE)
#   K6_ONLY   3.0 programs (D22: 3.0 needs Linux 6.18 and a hub with more
#             than 32 MB). Each leaves at once below its RAM floor or off 6.18,
#             and SELF_GATE proves the marker for that is still in the code, so
#             none runs on the 32 MB hub this budget is about. Their idle RSS is
#             NOT measured here (the hub VM boots the 2.6.31 kernel, not 6.18):
#             the budget does not count them, and says so in its OK line.
RESIDENTS = {
    "offline_egress_guard.sh monitor": dict(kind=ALWAYS, rss_kb=852),   # guard + init.sh respawn shell + sleep 2
    "dropbear": dict(kind=ALWAYS, rss_kb=208),
    "codex_webui": dict(kind=ALWAYS, rss_kb=300),                       # server + Touch probe sink child
    "recovery_ap.sh monitor": dict(kind=ALWAYS, rss_kb=628),            # monitor + sleep 1; also runs the breadcrumb flush
    "codex_bt_pair_agent": dict(kind=ON_DEMAND, gate="bt_keyboard_configured"),
    "codex_bthid_keyboard": dict(kind=ON_DEMAND, gate=("bt_keyboard_configured", "bthid_target")),
    "usb_eth_service.sh restart": dict(kind=ON_DEMAND, gate="ENABLED=1"),
    # 3.0 (6.18) programs: plugin-service leaves with exit 3 under 48 MB of RAM
    # and runs the plugin workers; the broker needs 40,000 kB (init.sh); the BLE
    # service leaves unless the kernel is 6.x and usb_ble_dongle.conf says ENABLED=1.
    "plugin-service": dict(kind=K6_ONLY),
    "hubd_service.sh": dict(kind=K6_ONLY),
    "ble_service.sh": dict(kind=K6_ONLY),
    # Only while a legacy TV is unconverted; plugin-service takes over after install.
    "androidtv_service.sh": dict(kind=ON_DEMAND, gate="legacy_tv_needed"),
    "webos_service.sh": dict(kind=ON_DEMAND, gate="legacy_tv_needed"),
    # Only when recovery_ap.sh's monitor, which normally runs the flush, is not there.
    "codex_breadcrumb.sh loop": dict(kind=ON_DEMAND, gate="codex-recovery-monitor.pid"),
    "codex_breadcrumb.sh boot": dict(kind=ONE_SHOT),
    "codex_breadcrumb.sh enforce": dict(kind=ONE_SHOT),
    "codex_hbus": dict(kind=ONE_SHOT),
}

# The always-on total may not pass this (kB of VmRSS, as measured above).
# Today's four add up to 1,988.
IDLE_BUDGET_KB = 2000

# A program that gates itself must still say so: the marker is the line that
# makes it leave at once on a hub that does not need it or cannot afford it.
SELF_GATE: dict[str, tuple[str, str]] = {
    "plugin-service": ("payload/source/plugins/ingress.c", "if (!enough_memory()) return 3;"),
    "hubd_service.sh": ("payload/scripts/init.sh", 'if [ "$MEMTOTAL" -lt 40000 ]; then'),
    "ble_service.sh": ("payload/scripts/ble_service.sh", "grep -q '^ENABLED=1$' /data/codex/usb_ble_dongle.conf 2>/dev/null || exit 0"),
}

DOC = "docs/ARCHITECTURE.md"
DOC_HEADING = "## What runs while the hub is idle"

# A Melodious program where the shell expects a command: at the start of a
# line or after ; & | ( ! then do else. A path that is an argument ([ -x ... ],
# ln -s ..., a redirect, grep ... FILE) is not a start.
PROGRAM = re.compile(
    r"(?:^|[;&|(!]|\bthen\b|\bdo\b|\belse\b)[ \t]*"
    r"(/data/codex/(?:bin/)?[A-Za-z0-9_.-]+|/usr/sbin/dropbear)\b([^\n;&|]*)",
    re.MULTILINE,
)
KEYWORD = re.compile(r"\b(if|fi)\b")


def strip_comments(text: str) -> str:
    """Drop whole-line shell comments, keeping line count."""
    return "\n".join("" if line.lstrip().startswith("#") else line for line in text.split("\n"))


def key_of(path: str, rest: str) -> str:
    name = path.rsplit("/", 1)[-1]
    words = rest.split()
    first = words[0] if words else ""
    with_arg = f"{name} {first}"
    return with_arg if with_arg in RESIDENTS else name


def scan(text: str):
    """Every program start in a piece of shell: (key, the conditions it sits
    in, line number)."""
    text = strip_comments(text)
    events = [(m.start(), m.group(1), None) for m in KEYWORD.finditer(text)]
    events += [(m.start(1), "start", m) for m in PROGRAM.finditer(text)]
    events.sort(key=lambda e: e[0])
    open_ifs: list[int] = []
    found = []
    for pos, what, m in events:
        if what == "if":
            open_ifs.append(pos)
        elif what == "fi":
            if open_ifs:
                open_ifs.pop()
        else:
            conditions = text[open_ifs[0]:pos] if open_ifs else ""
            found.append((key_of(m.group(1), m.group(2)), conditions, text.count("\n", 0, pos) + 1))
    return found


def python_start_command() -> str:
    """The exact shell install_webui.py's start_services sends."""
    sys.path.insert(0, str(ROOT))
    spec = importlib.util.spec_from_file_location("install_webui_idle", ROOT / "install_webui.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    inst = mod.Installer.__new__(mod.Installer)
    inst.hub_id = "1"
    sent: list[str] = []
    inst.run_remote = lambda command, **_kw: sent.append(command) or ""
    inst.start_services()
    return "\n".join(sent)


def powershell_start_command(source: str) -> str:
    """Start-Services' command: its string literals, joined."""
    body = source.split("function Start-Services()", 1)[1].split("\nfunction ", 1)[0]
    parts = []
    for line in body.splitlines():
        line = line.strip()
        if line.startswith("#") or '"' not in line:
            continue
        text = line[line.index('"') + 1:line.rindex('"')]
        parts.append(text.replace('""', '"').replace("`$", "$"))
    return "".join(parts)


def desktop_start_command(source: str) -> str:
    return source.split("\n  start_services() {\n", 1)[1].split("\n  }\n", 1)[0]


def start_paths() -> dict[str, str]:
    read = lambda rel: (ROOT / rel).read_text(encoding="utf-8")
    return {
        "payload/scripts/init.sh": read("payload/scripts/init.sh"),
        "install_webui.py start_services": python_start_command(),
        "install_webui.ps1 Start-Services": powershell_start_command(read("install_webui.ps1")),
        "desktop/src/hub-update/hub_update.sh start_services": desktop_start_command(
            read("desktop/src/hub-update/hub_update.sh")),
    }


def check_paths(paths: dict[str, str], report: bool = False) -> list[str]:
    problems = []
    for where, text in paths.items():
        starts = scan(text)
        if not starts:
            problems.append(f"{where}: no program start found; the check no longer understands this file.")
        for key, conditions, line in starts:
            entry = RESIDENTS.get(key)
            if report:
                print(f"  {where}:{line}: {key} ({entry['kind'] if entry else 'UNDECLARED'})")
            if entry is None:
                problems.append(
                    f"{where}: starts {key}, which the idle budget does not declare. If it keeps running, "
                    f"it costs every 32 MB hub its RSS: gate it on the setup, or declare it in "
                    f"tools/ci/check_idle_budget.py (RESIDENTS) and docs/ARCHITECTURE.md with its measured RSS.")
                continue
            if entry["kind"] != ON_DEMAND or entry["gate"] == "self":
                continue
            gates = entry["gate"] if isinstance(entry["gate"], tuple) else (entry["gate"],)
            if not any(gate in conditions for gate in gates):
                problems.append(
                    f"{where}: starts {key} without its setup gate ({' or '.join(gates)}). Started "
                    f"unconditionally on any one path, it runs on every hub.")
    return problems


def check_self_gates(read=None) -> list[str]:
    read = read or (lambda rel: (ROOT / rel).read_text(encoding="utf-8"))
    return [
        f"{rel}: {name} must leave at once on a hub that doesn't need it or can't afford it "
        f"({marker!r} is gone), or every start path runs it on every hub."
        for name, (rel, marker) in SELF_GATE.items() if marker not in read(rel)
    ]


def check_webui_startup(main_c: str) -> list[str]:
    """codex_webui's main() may start the Bluetooth helpers only behind the gate."""
    body = main_c.split("int main(int argc, char **argv)", 1)[1]
    problems = []
    for line in body.splitlines():
        code = line.split("/*", 1)[0]
        if not re.search(r"\b(ensure_bt_hid_control_runtime|start_bthid_keyboard_runtime|ensure_bt_keyboard_runtime)\s*\(", code):
            continue
        if "bt_keyboard_configured()" not in code:
            problems.append(
                "payload/source/webui/main.c: codex_webui's start-up starts a Bluetooth keyboard helper "
                f"without bt_keyboard_configured(): {code.strip()}")
    return problems


def check_budget() -> list[str]:
    total = sum(e["rss_kb"] for e in RESIDENTS.values() if e["kind"] == ALWAYS)
    if total > IDLE_BUDGET_KB:
        return [f"the always-on programs add up to {total} kB of RSS, over the idle budget of "
                f"{IDLE_BUDGET_KB} kB. Raising IDLE_BUDGET_KB takes RAM from every 32 MB hub: "
                f"a product decision the PR and {DOC} must state."]
    return []


def check_docs(doc: str) -> list[str]:
    if DOC_HEADING not in doc:
        return [f"{DOC}: the section {DOC_HEADING!r} is missing."]
    section = doc.split(DOC_HEADING, 1)[1].split("\n## ", 1)[0]
    problems = []
    for key, entry in RESIDENTS.items():
        if entry["kind"] == ONE_SHOT:
            continue
        if f"`{key}`" not in section:
            problems.append(f"{DOC}: the idle table does not list `{key}` ({entry['kind']}).")
    return problems


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--report", action="store_true", help="list every program start found")
    args = ap.parse_args(argv)
    problems = check_paths(start_paths(), args.report)
    problems += check_self_gates()
    problems += check_webui_startup((ROOT / "payload/source/webui/main.c").read_text(encoding="utf-8"))
    problems += check_budget()
    problems += check_docs((ROOT / DOC).read_text(encoding="utf-8"))
    always = {k: e["rss_kb"] for k, e in RESIDENTS.items() if e["kind"] == ALWAYS}
    on_demand = [k for k, e in RESIDENTS.items() if e["kind"] == ON_DEMAND]
    k6_only = [k for k, e in RESIDENTS.items() if e["kind"] == K6_ONLY]
    if problems:
        print("idle-budget: FAILED")
        for problem in problems:
            print(f"  {problem}")
        return 1
    print(f"idle-budget: OK. Always on: {len(always)} programs, {sum(always.values())} kB RSS of a "
          f"{IDLE_BUDGET_KB} kB budget ({', '.join(always)}). Only when the setup uses them: "
          f"{', '.join(on_demand)}. Not in the budget, gated to 6.18 hubs with the RAM for them "
          f"(RSS not measured): {', '.join(k6_only)}.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
