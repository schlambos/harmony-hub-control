#!/usr/bin/env python3
"""Stage 1 VM regression test: big activity-config saves at 32 MB.

Tests saving configs >= 806,301 bytes (Discussion #569) and above the old
1 MiB limit but below the 2 MiB activity-save cap on the Path A 2.6.31
virtual hub under both the 32-real (mem=33M) and 32-tight (mem=23M) profiles.

Asserts for every save (initial 806 KB+, map-save.js edit, advanced-editor
edit, and ~1.3 MB save):
  - definite JSON HTTP answer (no dropped connection / empty response);
  - on 32-real: 200 OK saved and persisted on read-back;
  - on 32-tight: 200 OK saved OR clean 507/503 refusal leaving hub unchanged;
  - zero kernel OOM-killer lines, zero process deaths (lua, codex_webui,
    dbus-daemon), zero reboots, watchdog file age <= 12 s;
  - immediate GET /api/activity-config and GET /api/state return 200 OK.

Exits 0 (SKIP) when QEMU, the 2.6.31 VM kernel, or Hub 1's flash dump is
not present on the host, matching tools/hub-vm/check.sh.
"""
import argparse
import copy
import json
import os
import shutil
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
RUN_SH = os.path.join(HERE, "run.sh")
INSTALL_PY = os.path.join(REPO_ROOT, "install_webui.py")
KERNEL_2631 = os.path.join(HERE, "out", "vmlinux-hubvm-2631")

REAL_MEMTOTAL_KB = 30036
MAX_WATCHDOG_AGE_S = 12
TARGET_806K = 820000
TARGET_OVER_1M = 1300000
MAX_REQUEST_BODY = 1048576
MAX_ACTIVITY_SAVE_BODY = 2097152

PROFILE_MEM = {
    "32-real": "33M",
    "32-tight": "23M",
    "32": "23M",
    "64": "64M",
}


def find_flash_dir():
    for cand in (
        os.environ.get("HUB1_FLASH_DIR", ""),
        os.path.join(REPO_ROOT, "..", "hub1-flash-backup-2026-12-07"),
        os.path.expanduser("~/Repos/harmony/hub1-flash-backup-2026-12-07"),
    ):
        if cand and os.path.isfile(os.path.join(cand, "mtd4.bin")):
            return os.path.abspath(cand)
    return ""


def find_ssh_key():
    env_key = os.environ.get("HUBVM_KEY", "")
    if env_key and os.path.isfile(env_key):
        return env_key
    for cand in (
        os.path.expanduser("~/.ssh/harmony_owner_ed25519"),
        os.path.expanduser("~/.ssh/harmony_owner_rsa"),
    ):
        if os.path.isfile(cand):
            return cand
    return ""


def ssh_cmd(ssh_port, key_path, known_hosts, command):
    return [
        "ssh", "-n", "-p", str(ssh_port), "-i", key_path,
        "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
        "-o", "ConnectTimeout=10", "-o", "ServerAliveInterval=5",
        "-o", "ServerAliveCountMax=3", "-o", "StrictHostKeyChecking=no",
        "-o", f"UserKnownHostsFile={known_hosts}",
        "root@127.0.0.1", command,
    ]


def ssh_out(ssh_port, key_path, known_hosts, command, timeout=30):
    return subprocess.check_output(
        ssh_cmd(ssh_port, key_path, known_hosts, command),
        stderr=subprocess.STDOUT, text=True, timeout=timeout,
    )


def run_vm_ctl(args, web_port, ssh_port):
    env = dict(os.environ)
    env["HUBVM_WEB_PORT"] = str(web_port)
    env["HUBVM_SSH_PORT"] = str(ssh_port)
    return subprocess.run(
        ["sh", RUN_SH] + args, env=env, text=True,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
    )


def wait_http(url, timeout_s=90):
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=3) as resp:
                if resp.status in (200, 301, 302, 401, 403):
                    return True
        except urllib.error.HTTPError as err:
            if err.code in (401, 403):
                return True
        except Exception:
            pass
        time.sleep(1)
    return False


def wait_ssh(ssh_port, key_path, known_hosts, timeout_s=90):
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            ssh_out(ssh_port, key_path, known_hosts, "true", timeout=5)
            return True
        except Exception:
            time.sleep(1)
    return False


def wait_config_ready(web_port, timeout_s=120):
    url = f"http://127.0.0.1:{web_port}/api/config-ready"
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=5) as resp:
                data = json.loads(resp.read().decode("utf-8", "replace"))
                if data.get("ready") is True:
                    return data
        except Exception:
            pass
        time.sleep(2)
    return None


def http_get_json(url, timeout_s=30):
    t0 = time.time()
    try:
        with urllib.request.urlopen(url, timeout=timeout_s) as resp:
            raw = resp.read().decode("utf-8", "replace")
            return resp.status, json.loads(raw), len(raw), time.time() - t0, None
    except urllib.error.HTTPError as err:
        raw = err.read().decode("utf-8", "replace")
        try:
            parsed = json.loads(raw)
        except Exception:
            parsed = None
        return err.code, parsed, len(raw), time.time() - t0, raw[:200]
    except Exception as err:
        return 0, None, 0, time.time() - t0, f"{type(err).__name__}: {err}"


def http_post_json(url, payload_bytes, origin, timeout_s=150):
    t0 = time.time()
    req = urllib.request.Request(
        url,
        data=payload_bytes,
        headers={"Content-Type": "application/json", "Origin": origin},
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout_s) as resp:
            raw = resp.read().decode("utf-8", "replace")
            try:
                parsed = json.loads(raw)
            except Exception:
                parsed = None
            return resp.status, parsed, raw, time.time() - t0, None
    except urllib.error.HTTPError as err:
        raw = err.read().decode("utf-8", "replace")
        try:
            parsed = json.loads(raw)
        except Exception:
            parsed = None
        return err.code, parsed, raw, time.time() - t0, None
    except Exception as err:
        return 0, None, "", time.time() - t0, f"{type(err).__name__}: {err}"


def read_vm_state(ssh_port, key_path, known_hosts):
    cmd = r"""
awk '/^(MemTotal|MemFree|Inactive\(file\)|SReclaimable|AnonPages|Committed_AS):/{gsub(/:/,"",$1); print "MEM:" $1 "=" $2}' /proc/meminfo
awk '{print "UPTIME:" $1}' /proc/uptime
for p in /proc/[0-9]*; do
  [ -r "$p/cmdline" ] || continue
  pid=${p#/proc/}
  cl=$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)
  rss=$(awk '/^VmRSS:/{print $2}' "$p/status" 2>/dev/null)
  case "$cl" in
    "/usr/bin/lua main.lua"*) echo "PID:lua=$pid:$rss" ;;
    "/usr/bin/dbus-daemon"*) echo "PID:dbus=$pid:$rss" ;;
    "/data/codex/bin/codex_webui"*) echo "PID:webui=$pid:$rss" ;;
  esac
done
"""
    raw = ssh_out(ssh_port, key_path, known_hosts, cmd, timeout=15)
    mem = {}
    uptime = 0.0
    pids = {"lua": [], "dbus": [], "webui": []}
    for line in raw.splitlines():
        if line.startswith("MEM:"):
            k, v = line[4:].split("=", 1)
            mem[k] = int(v)
        elif line.startswith("UPTIME:"):
            uptime = float(line.split(":", 1)[1])
        elif line.startswith("PID:"):
            role, rest = line[4:].split("=", 1)
            pid_s, rss_s = rest.split(":", 1)
            pids[role].append((int(pid_s), int(rss_s or 0)))
    for role in pids:
        pids[role].sort()
    return mem, uptime, pids


def engine_reload_log(ssh_port, key_path, known_hosts, lines=60):
    """The engine's own account of the reloads behind a save: when it took
    each one, when it reached its hal commands, and what the writer said.
    The hub's BusyBox has no tail, so the text is cut here."""
    try:
        raw = ssh_out(ssh_port, key_path, known_hosts, "logread 2>/dev/null", timeout=60)
    except Exception as err:  # noqa: BLE001
        return [f"logread failed: {type(err).__name__}"]
    keep = ("he.main", "hal.c.hbus", "codexactivity: the engine", "codexactivity: hal", "activity engine barrier",
            "Broadcasting event", "memory usage changed", "low water", "high water")
    out = []
    for line in raw.splitlines():
        if not any(k in line for k in keep):
            continue
        parts = line.split(None, 5)
        out.append((parts[2] + " " + parts[5] if len(parts) == 6 and ":" in parts[2] else line)[:200])
    return out[-lines:]


def build_grown_payload(cfg, target_bytes, max_bytes=None):
    acts = copy.deepcopy(cfg["activityList"]["Activities"])
    maps = copy.deepcopy(cfg["mapList"]["ButtonMaps"])
    fns = copy.deepcopy(cfg["functionList"]["FunctionMaps"])
    # Pick an activity that has both ButtonMaps and a FunctionMap.
    fn_by_act = {str(f.get("ActivityId-")): f for f in fns if f.get("ActivityId-") is not None}
    tmpl_act = None
    for a in acts:
        aid = str(a.get("Id-"))
        if aid in fn_by_act and any(str(m.get("ActivityId-")) == aid for m in maps):
            tmpl_act = a
            break
    if tmpl_act is None:
        raise RuntimeError("No activity with matching ButtonMap and FunctionMap found")
    tmpl_id = str(tmpl_act.get("Id-"))
    tmpl_maps = [m for m in maps if str(m.get("ActivityId-")) == tmpl_id]
    tmpl_fn = fn_by_act[tmpl_id]

    existing_act_ids = {int(a["Id-"]) for a in acts if str(a.get("Id-")).lstrip("-").isdigit()}
    existing_map_ids = {int(m["ButtonMapId-"]) for m in maps if str(m.get("ButtonMapId-")).isdigit()}
    next_act_id = max(existing_act_ids | {1900000000}) + 1
    next_map_id = max(existing_map_ids | {600000000}) + 1
    order = max((int(a.get("ActivityOrder", 0)) for a in acts), default=0) + 1
    idx = 1
    last_payload = None
    while True:
        payload = {
            "baseRevision": cfg["revision"],
            "activityList": {"Activities": acts},
            "mapList": {"ButtonMaps": maps},
            "functionList": {"FunctionMaps": fns},
        }
        raw = json.dumps(payload, separators=(",", ":")).encode("utf-8")
        if max_bytes and len(raw) > max_bytes:
            if last_payload is not None:
                return last_payload
            raise RuntimeError(f"Config already exceeded max_bytes={max_bytes}: {len(raw)}")
        last_payload = (raw, len(acts), len(maps), len(fns))
        if len(raw) >= target_bytes:
            return last_payload
        new_act = copy.deepcopy(tmpl_act)
        aid = next_act_id
        next_act_id += 1
        new_act["Id-"] = aid
        new_act["Name"] = f"Scale Test {idx}"
        new_act["ActivityDisplayName"] = f"Scale Test {idx}"
        new_act["ActivityOrder"] = order
        order += 1
        acts.append(new_act)
        for tm in tmpl_maps:
            nm = copy.deepcopy(tm)
            nm["ButtonMapId-"] = next_map_id
            next_map_id += 1
            nm["ActivityId-"] = aid
            ident = str(nm.get("ButtonMapIdentifier", ""))
            prefix = ident.split("Activity")[0] if "Activity" in ident else "16414"
            nm["ButtonMapIdentifier"] = f"{prefix}Activity{aid}"
            maps.append(nm)
        nfn = copy.deepcopy(tmpl_fn)
        nfn["ActivityId-"] = aid
        fns.append(nfn)
        idx += 1


class StopAfterStep(Exception):
    """--until: the named step has run; the rest is not wanted."""


class TelemetryMonitor:
    def __init__(self, ssh_port, key_path, known_hosts):
        self.ssh_port = ssh_port
        self.key_path = key_path
        self.known_hosts = known_hosts
        self.stop_event = threading.Event()
        self.lines = []
        self.oom_lines = []
        self.proc = None
        self.thread = None

    def start(self):
        cmd = r"""
BB=/data/codex/bin/busybox-extra
dmesg -c >/dev/null 2>&1 || true
while true; do
  now=$(date +%s)
  mf=0; an=0; inf=0
  eval "$(awk '/^MemFree:/{print "mf="$2} /^AnonPages:/{print "an="$2} /^Inactive\(file\):/{print "inf="$2}' /proc/meminfo)"
  wd=0
  [ -e /var/volatile/watchdog/luaworks ] && wd=$($BB stat -c '%Y' /var/volatile/watchdog/luaworks 2>/dev/null || echo 0)
  wage=$((now - wd))
  req="-"
  [ -f /var/volatile/codex-activity-request.json ] && req=$($BB stat -c '%s' /var/volatile/codex-activity-request.json 2>/dev/null || echo -)
  stg=0
  for sf in /var/volatile/codex-activity-stage-*.json; do
    [ -f "$sf" ] && stg=$((stg + $($BB stat -c '%s' "$sf" 2>/dev/null || echo 0)))
  done
  lua_r=0
  web_r=0
  for p in /proc/[0-9]*; do
    [ -r "$p/status" ] || continue
    IFS= read -r nm < "$p/status" 2>/dev/null || continue
    case "$nm" in
      *"	lua"|*"	codex_webui")
        r=0
        while IFS= read -r line; do
          case "$line" in
            VmRSS:*) set -- $line; r=${2:-0}; break ;;
          esac
        done < "$p/status"
        case "$nm" in
          *"	lua") [ "$r" -gt "$lua_r" ] && lua_r=$r ;;
          *"	codex_webui") [ "$r" -gt "$web_r" ] && web_r=$r ;;
        esac
        ;;
    esac
  done
  echo "S t=$now free=${mf} anon=${an} inact=${inf} lua=${lua_r} web=${web_r} wd=${wage} req=${req} stg=${stg}"
  dmesg -c 2>/dev/null | awk '{print "D " $0}'
  sleep 1
done
"""
        self.proc = subprocess.Popen(
            ssh_cmd(self.ssh_port, self.key_path, self.known_hosts, cmd),
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        )

        def reader():
            for line in self.proc.stdout:
                s = line.rstrip()
                if s.startswith("S "):
                    self.lines.append(s)
                elif s.startswith("D "):
                    body = s[2:]
                    if any(tok in body for tok in ("oom-killer", "Out of memory", "Killed process", "page allocation failure")):
                        self.oom_lines.append(body)
                if self.stop_event.is_set():
                    break

        self.thread = threading.Thread(target=reader, daemon=True)
        self.thread.start()
        deadline = time.time() + 5.0
        while not self.lines and time.time() < deadline:
            time.sleep(0.1)

    def stop(self):
        self.stop_event.set()
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=3)
            except Exception:
                self.proc.kill()
        if self.thread:
            self.thread.join(timeout=2)

    def window_stats(self, start_idx):
        samples = self.lines[start_idx:]
        parsed = []
        for s in samples:
            kv = {}
            for part in s.split()[1:]:
                k, v = part.split("=", 1)
                kv[k] = -1 if v == "-" else int(v)
            parsed.append(kv)
        if not parsed:
            return {}
        return {
            "min_free_kb": min(p["free"] for p in parsed),
            "max_anon_kb": max(p["anon"] for p in parsed),
            "max_lua_rss_kb": max(p["lua"] for p in parsed),
            "max_web_rss_kb": max(p["web"] for p in parsed),
            "max_wd_age_s": max(p["wd"] for p in parsed),
            "max_req_bytes": max(p["req"] for p in parsed),
            "max_stage_bytes": max(p["stg"] for p in parsed),
        }


def prepare_installed_image(work_dir, ssh_port, install_web_port, key_path, known_hosts):
    prep_name = os.path.basename(work_dir) + "-prep"
    prep_flash = os.path.join(HERE, "work", prep_name, "flash.bin")
    run_vm_ctl(["--stop", "--name", prep_name], install_web_port, ssh_port)
    res = run_vm_ctl(
        ["--reset", "--kernel", "2631", "--ram", "64", "--mode", "ide", "--name", prep_name],
        install_web_port, ssh_port,
    )
    if res.returncode != 0:
        raise RuntimeError(f"Prep boot failed:\n{res.stdout}")
    try:
        if not wait_ssh(ssh_port, key_path, known_hosts, 90):
            raise RuntimeError("Prep VM SSH did not answer")
        inst = subprocess.run(
            [
                sys.executable, INSTALL_PY,
                "--hub-host", "127.0.0.1",
                "--port", str(ssh_port),
                "--key-path", key_path,
                "--no-prompt",
            ],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=240,
        )
        if inst.returncode != 0:
            raise RuntimeError(f"install_webui.py failed (rc={inst.returncode}):\n{inst.stdout[-2000:]}")
        # Wait for the post-install reboot (if any) and confirm both the new
        # web UI and /api/config-ready are live before flushing IDE flash.
        time.sleep(5)
        if not wait_ssh(ssh_port, key_path, known_hosts, 120):
            raise RuntimeError("Prep VM SSH did not return after install")
        if not wait_http(f"http://127.0.0.1:{install_web_port}/api/version", 90):
            raise RuntimeError("Web UI did not answer after install")
        if not wait_config_ready(install_web_port, 120):
            raise RuntimeError("Prep /api/config-ready never became ready after install")
        ssh_out(ssh_port, key_path, known_hosts, "sync; sync; sleep 2", timeout=20)
    finally:
        run_vm_ctl(["--stop", "--name", prep_name], install_web_port, ssh_port)
        time.sleep(1)
    if not os.path.isfile(prep_flash):
        raise RuntimeError(f"Missing prepared image {prep_flash}")
    os.makedirs(work_dir, exist_ok=True)
    dst = os.path.join(work_dir, "flash.bin")
    shutil.copy2(prep_flash, dst)
    return dst


def main():
    parser = argparse.ArgumentParser(description="Stage 1 32 MB big-save VM regression test")
    parser.add_argument("--profile", choices=("32-real", "32-tight"), default="32-real")
    parser.add_argument("--base-image", default="", help="Pre-installed flash.bin to test (skips install_webui.py step)")
    parser.add_argument("--web-port", type=int, default=int(os.environ.get("HUBVM_WEB_PORT", "18080")))
    parser.add_argument("--install-web-port", type=int, default=8080)
    parser.add_argument("--ssh-port", type=int, default=int(os.environ.get("HUBVM_SSH_PORT", "12222")))
    parser.add_argument("--name", default="")
    parser.add_argument("--report-json", default="")
    parser.add_argument("--keep-running", action="store_true")
    parser.add_argument("--until", default="", help="Stop after this step (for example map-save-806k)")
    args = parser.parse_args()

    flash_dir = find_flash_dir()
    if not flash_dir:
        print("SKIP: Hub 1 flash dump not present; 32 MB save test was not run")
        return 0
    if not shutil.which("qemu-system-mips"):
        print("SKIP: qemu-system-mips not found; 32 MB save test was not run")
        return 0
    if not os.path.isfile(KERNEL_2631):
        print(f"SKIP: {KERNEL_2631} missing; 32 MB save test was not run")
        return 0
    key_path = find_ssh_key()
    if not key_path:
        print("FAIL: SSH owner key not found (~/.ssh/harmony_owner_ed25519)", file=sys.stderr)
        return 1

    name = args.name or f"save32-{args.profile}"
    work_dir = os.path.join(HERE, "work", name)
    known_hosts = os.path.join(work_dir, "known_hosts")
    os.makedirs(work_dir, exist_ok=True)
    if os.path.exists(known_hosts):
        os.remove(known_hosts)

    run_vm_ctl(["--stop", "--name", name], args.web_port, args.ssh_port)
    time.sleep(0.5)

    if args.base_image:
        if not os.path.isfile(args.base_image):
            print(f"FAIL: --base-image not found: {args.base_image}", file=sys.stderr)
            return 1
        shutil.copy2(args.base_image, os.path.join(work_dir, "flash.bin"))
    else:
        print(f"Preparing fresh 2.6.31 image with current repo payload (port {args.install_web_port})...")
        prepare_installed_image(work_dir, args.ssh_port, args.install_web_port, key_path, known_hosts)

    mem_spec = PROFILE_MEM[args.profile]
    origin = f"http://127.0.0.1:{args.web_port}"
    print(f"Booting VM name={name} kernel=2631 profile={args.profile} mem={mem_spec} mode=ide...")
    boot_res = run_vm_ctl(
        ["--kernel", "2631", "--ram", args.profile, "--mode", "ide", "--name", name],
        args.web_port, args.ssh_port,
    )
    if boot_res.returncode != 0:
        print(f"FAIL: boot failed:\n{boot_res.stdout}", file=sys.stderr)
        run_vm_ctl(["--stop", "--name", name], args.web_port, args.ssh_port)
        return 1

    mon = None
    failures = []
    report = {
        "profile": args.profile,
        "kernel": "2631",
        "mem": mem_spec,
        "steps": [],
    }
    try:
        if not wait_ssh(args.ssh_port, key_path, known_hosts, 90):
            raise RuntimeError("SSH did not come up")
        # 120 s is ample on an idle host; a host running other virtual hubs
        # boots this one several times slower (HUBVM_READY_WAIT_S).
        ready = wait_config_ready(args.web_port, int(os.environ.get("HUBVM_READY_WAIT_S", "120")))
        if not ready:
            raise RuntimeError("/api/config-ready never became ready")
        time.sleep(5)

        base_mem, base_uptime, base_pids = read_vm_state(args.ssh_port, key_path, known_hosts)
        report["settled_meminfo_kb"] = base_mem
        report["baseline_pids"] = base_pids
        mem_total = base_mem.get("MemTotal", 0)
        print(
            f"Settled: kernel=2631 profile={args.profile} mem={mem_spec} "
            f"MemTotal={mem_total}kB MemFree={base_mem.get('MemFree')}kB "
            f"Inactive(file)={base_mem.get('Inactive(file)')}kB SReclaimable={base_mem.get('SReclaimable')}kB "
            f"lua={base_pids['lua']} webui_parent={base_pids['webui'][:1]} dbus={base_pids['dbus']}"
        )
        if args.profile == "32-real":
            diff_pct = abs(mem_total - REAL_MEMTOTAL_KB) * 100.0 / REAL_MEMTOTAL_KB
            if diff_pct > 2.0:
                failures.append(f"MemTotal {mem_total} kB is {diff_pct:.2f}% from {REAL_MEMTOTAL_KB} kB (> 2%)")
        if not base_pids["lua"] or not base_pids["webui"] or not base_pids["dbus"]:
            failures.append(f"Missing baseline residents: {base_pids}")

        st, cfg, _, _, err = http_get_json(f"{origin}/api/activity-config")
        if st != 200 or not cfg or not cfg.get("ok"):
            raise RuntimeError(f"Initial GET /api/activity-config failed: status={st} err={err}")

        raw_806, acts_806, maps_806, fns_806 = build_grown_payload(cfg, TARGET_806K, MAX_REQUEST_BODY - 16384)
        print(f"Built 806KB+ config: {len(raw_806)} bytes ({acts_806} acts, {maps_806} maps, {fns_806} fns)")

        mon = TelemetryMonitor(args.ssh_port, key_path, known_hosts)
        mon.start()

        def run_step(step_name, payload_bytes, verify_fn, allow_refusal=False):
            start_idx = len(mon.lines)
            oom_before = len(mon.oom_lines)
            pre_st, pre_cfg, _, _, _ = http_get_json(f"{origin}/api/activity-config")
            pre_rev = pre_cfg.get("revision") if pre_cfg else None

            status, parsed, raw_text, elapsed, net_err = http_post_json(
                f"{origin}/api/activity-save", payload_bytes, origin, timeout_s=150,
            )
            time.sleep(1.5)
            cfg_st, post_cfg, post_cfg_len, cfg_t, cfg_err = http_get_json(f"{origin}/api/activity-config")
            state_st, post_state, _, state_t, state_err = http_get_json(f"{origin}/api/state")
            time.sleep(0.8)

            stats = mon.window_stats(start_idx)
            step_oom = mon.oom_lines[oom_before:]
            post_mem, post_uptime, post_pids = read_vm_state(args.ssh_port, key_path, known_hosts)

            step_errs = []
            if net_err or status == 0:
                step_errs.append(f"transport drop ({net_err})")
            elif parsed is None:
                step_errs.append(f"non-JSON response HTTP {status}: {raw_text[:160]}")

            outcome = "unknown"
            if status == 200 and parsed and parsed.get("ok") is True and parsed.get("saved") is True:
                outcome = "saved"
                if post_cfg and not verify_fn(post_cfg, post_cfg_len):
                    step_errs.append("200 saved reported, but read-back config did not reflect the change")
            elif status in (503, 507) and parsed and parsed.get("ok") is False and parsed.get("error"):
                outcome = f"refused({status})"
                if not allow_refusal:
                    step_errs.append(f"unexpected refusal HTTP {status}: {parsed.get('error')}")
                elif pre_rev and post_cfg and post_cfg.get("revision") != pre_rev:
                    step_errs.append("refusal altered stored revision")
            elif not step_errs:
                step_errs.append(f"unexpected HTTP {status}: {raw_text[:200]}")

            if cfg_st != 200:
                step_errs.append(f"GET /api/activity-config returned {cfg_st} ({cfg_err})")
            if state_st != 200:
                step_errs.append(f"GET /api/state returned {state_st} ({state_err})")
            if step_oom:
                step_errs.append(f"OOM-killer fired {len(step_oom)}x: {step_oom[-1]}")
            if [p[0] for p in post_pids["lua"]] != [p[0] for p in base_pids["lua"]]:
                step_errs.append(f"lua PID changed/died: {base_pids['lua']} -> {post_pids['lua']}")
            if [p[0] for p in post_pids["dbus"]] != [p[0] for p in base_pids["dbus"]]:
                step_errs.append(f"dbus-daemon PID changed/died: {base_pids['dbus']} -> {post_pids['dbus']}")
            if base_pids["webui"][0][0] not in [p[0] for p in post_pids["webui"]]:
                step_errs.append(f"codex_webui parent died: {base_pids['webui']} -> {post_pids['webui']}")
            if post_uptime < base_uptime:
                step_errs.append(f"hub rebooted: uptime {base_uptime:.1f}s -> {post_uptime:.1f}s")
            if stats.get("max_wd_age_s", 0) > MAX_WATCHDOG_AGE_S:
                step_errs.append(f"watchdog age {stats['max_wd_age_s']}s > {MAX_WATCHDOG_AGE_S}s")

            step_rec = {
                "engine_log": engine_reload_log(args.ssh_port, key_path, known_hosts),
                "error": (parsed or {}).get("error") if isinstance(parsed, dict) else None,
                "name": step_name,
                "bytes": len(payload_bytes),
                "status": status,
                "outcome": outcome,
                "elapsed_s": round(elapsed, 2),
                "cfg_get_status": cfg_st,
                "state_get_status": state_st,
                "telemetry": stats,
                "oom_count": len(step_oom),
                "errors": step_errs,
                "pass": len(step_errs) == 0,
            }
            report["steps"].append(step_rec)
            verdict = "PASS" if step_rec["pass"] else "FAIL"
            print(
                f"STEP {step_name} {verdict}: bytes={len(payload_bytes)} http={status}({outcome}) "
                f"t={elapsed:.2f}s minFree={stats.get('min_free_kb')}kB "
                f"maxLua={stats.get('max_lua_rss_kb')}kB maxWeb={stats.get('max_web_rss_kb')}kB "
                f"maxWdAge={stats.get('max_wd_age_s')}s oom={len(step_oom)}"
            )
            if step_errs:
                for e in step_errs:
                    print(f"  ERROR: {e}")
                failures.append(f"{step_name}: {'; '.join(step_errs)}")
            if args.until and step_name == args.until:
                raise StopAfterStep()
            return outcome, post_cfg

        strict_save = args.profile == "32-real"

        # 1. Initial 806 KB+ save
        outcome1, cfg1 = run_step(
            "save-806k",
            raw_806,
            lambda c, clen: len(c["activityList"]["Activities"]) == acts_806 and clen >= len(raw_806) * 0.9,
            allow_refusal=not strict_save,
        )

        # 2. map-save.js style MapList edit on the large config (or on 806 KB+ candidate if 1 refused)
        base_for_edits = cfg1 if (cfg1 and len(cfg1["activityList"]["Activities"]) == acts_806) else None
        if base_for_edits:
            m_edit = copy.deepcopy(base_for_edits)
            m_edit["mapList"]["ButtonMaps"][-1]["DateModified"] = "2026-12-14T12:34:56Z"
            raw_map_edit = json.dumps({
                "baseRevision": m_edit["revision"],
                "activityList": m_edit["activityList"],
                "mapList": m_edit["mapList"],
                "functionList": m_edit["functionList"],
            }, separators=(",", ":")).encode("utf-8")
            _, cfg2 = run_step(
                "map-save-806k",
                raw_map_edit,
                lambda c, _l: c["mapList"]["ButtonMaps"][-1].get("DateModified") == "2026-12-14T12:34:56Z",
                allow_refusal=not strict_save,
            )
        else:
            m_edit = json.loads(raw_806.decode("utf-8"))
            if cfg1 and cfg1.get("revision"):
                m_edit["baseRevision"] = cfg1["revision"]
            m_edit["mapList"]["ButtonMaps"][-1]["DateModified"] = "2026-12-14T12:34:56Z"
            raw_map_edit = json.dumps(m_edit, separators=(",", ":")).encode("utf-8")
            _, cfg2 = run_step(
                "map-save-806k",
                raw_map_edit,
                lambda c, _l: c["mapList"]["ButtonMaps"][-1].get("DateModified") == "2026-12-14T12:34:56Z",
                allow_refusal=not strict_save,
            )

        # 3. Advanced-editor style ActivityList edit
        cur_cfg = cfg2 if cfg2 else cfg1
        if cur_cfg:
            a_edit = copy.deepcopy(cur_cfg)
            target_name = a_edit["activityList"]["Activities"][-1].get("Name", "") + " Edited"
            a_edit["activityList"]["Activities"][-1]["Name"] = target_name
            raw_act_edit = json.dumps({
                "baseRevision": a_edit["revision"],
                "activityList": a_edit["activityList"],
                "mapList": a_edit["mapList"],
                "functionList": a_edit["functionList"],
            }, separators=(",", ":")).encode("utf-8")
            _, cfg3 = run_step(
                "adv-editor-806k",
                raw_act_edit,
                lambda c, _l, tn=target_name: c["activityList"]["Activities"][-1].get("Name") == tn,
                allow_refusal=not strict_save,
            )
        else:
            cfg3 = None

        # 4. ~1.3 MB save (above the old 1 MiB cap, below the 2 MiB activity cap)
        seed_cfg = cfg3 or cfg2 or cfg1 or cfg
        raw_over_1m, acts_over_1m, maps_over_1m, fns_over_1m = build_grown_payload(
            seed_cfg, TARGET_OVER_1M, MAX_ACTIVITY_SAVE_BODY - 4096,
        )
        print(f"Built ~1.3 MB config: {len(raw_over_1m)} bytes ({acts_over_1m} acts, {maps_over_1m} maps, {fns_over_1m} fns)")
        run_step(
            "save-over-1m",
            raw_over_1m,
            lambda c, _l, n=acts_over_1m: len(c["activityList"]["Activities"]) == n,
            allow_refusal=not strict_save,
        )

        # Print exact report summary
        if args.report_json:
            with open(args.report_json, "w") as rf:
                json.dump(report, rf, indent=2)

    except StopAfterStep:
        if args.report_json:
            with open(args.report_json, "w") as rf:
                json.dump(report, rf, indent=2)
    finally:
        if mon:
            mon.stop()
        if not args.keep_running:
            run_vm_ctl(["--stop", "--name", name], args.web_port, args.ssh_port)

    if failures:
        print(f"RESULT FAIL ({args.profile}, kernel=2631, mem={mem_spec}): {len(failures)} step(s) failed")
        return 1
    print(f"RESULT PASS ({args.profile}, kernel=2631, mem={mem_spec})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
