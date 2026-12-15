#!/usr/bin/env python3
"""Stage 4 VM test: boot reliability and the long soak at 32 MB (Path A).

One virtual hub at a time (owner rule, 2026-12-14). Two modes:

    # N boots of a pre-installed image on one profile; per boot: OOM kills,
    # residents that did not come up, MemFree and installer-usable RAM at
    # settle, the engine's Lua pid and the watchdog file age
    python3 tools/hub-vm/test_boot_soak_32mb.py boots --base-image flash.bin \
        --profile 32-tight --count 10

    # one boot at 32-real, then MINUTES of mixed use: a save every few
    # minutes, a Home Assistant state push every two, an activity start
    # every ten, a screen-remote sync replay twice. Host samples every 30 s
    # (MemFree, usable RAM, per-process RSS); a guest-side 1 s loop records
    # every second the engine's watchdog file was more than 8 s old *and*
    # how late the loop itself woke, so a stale file the guest was awake
    # for (the engine stalled) is told apart from the whole guest stopping
    # (a host/VM artifact)
    python3 tools/hub-vm/test_boot_soak_32mb.py soak --base-image flash.bin --minutes 60

    # the reload-pending wedge (Stage 3 leftover): grow past 806 kB, restore,
    # restore devices, then a save a minute for --wedge-minutes; a hub that
    # still refuses at the end is wedged
    python3 tools/hub-vm/test_boot_soak_32mb.py wedge --base-image flash.bin

    # six full reloads after a large restore (alternating full-bundle and
    # devices-only), reporting the worst watchdog-file age per reload
    python3 tools/hub-vm/test_boot_soak_32mb.py reloads --base-image flash.bin

    # one large restore or one large save at 32-real, then what the hub answers
    # until it finishes or gives its final answer (PR #590's reload limit):
    # /api/config-ready every 5 s, a save every 30 s, and at the end what the
    # engine is doing (its log, its threads, its memory)
    python3 tools/hub-vm/test_boot_soak_32mb.py reload --base-image flash.bin --scenario restore
    python3 tools/hub-vm/test_boot_soak_32mb.py reload --base-image flash.bin --scenario save

Exits 0 with SKIP when QEMU, the 2.6.31 kernel or the SSH key is missing.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location("idle_sample", os.path.join(HERE, "idle_sample.py"))
I = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(I)

# Residents a settled Hub 1 image runs in the VM. hal, bluetoothd and
# wpa_supplicant are absent in the VM (no hardware), and the stock watchdog
# exits at boot ("can't open watchdog device": Malta has no /dev/watchdog).
STOCK = ("syslogd", "klogd", "dbus-daemon", "lua", "netmonitor", "dropbear")
MELODIOUS = ("codex_webui", "offline_egress_guard.sh monitor", "recovery_ap.sh monitor",
             "codex_bthid_keyboard")

GUEST_WDMON = r'''
B=/data/codex/bin/busybox-extra
L=/var/volatile/s4-wdmon.log
M=/var/volatile/s4-wdmon-max
: > $L
: > $M
mx=0
last=$(cut -d. -f1 /proc/uptime)
off0=$(( $(date +%s) - last ))
while true; do
  sleep 1
  up=$(cut -d. -f1 /proc/uptime)
  n=$(date +%s)
  w=$($B stat -c %Y /var/watchdog/luaworks 2>/dev/null || echo 0)
  a=$((n - w)); late=$((up - last - 1)); last=$up
  if [ "$a" -gt "$mx" ]; then
    mx=$a
    echo "$up $n $mx" > $M
  fi
  step=$(( n - up - off0 ))
  if [ "$a" -gt 8 ] || [ "$late" -gt 3 ] || [ "$step" -gt 2 ] || [ "$step" -lt -2 ]; then
    echo "$up $n age=$a late=$late clockstep=$step" >> $L
    off0=$(( n - up ))
  fi
  # One snapshot per stall, at 20 s: what the engine was last doing.
  if [ "$a" -ge 20 ] && [ "${dumped:-0}" -lt "$w" ]; then
    dumped=$w
    { echo "=== stall up=$up age=$a late=$late"; ps
      for p in $(pidof lua) $(pidof codex_webui); do
        echo "wchan $p $(cat /proc/$p/wchan 2>/dev/null) $($B grep -E '^State|ctxt' /proc/$p/status | tr '\n' ' ')"
      done
      $B grep -E 'MemFree|Inactive.file|pgmajfault|pgscan' /proc/meminfo /proc/vmstat
      logread | $B tail -n 60; } >> /var/volatile/s4-stalls.log 2>&1
  fi
done
'''


def has(procs: list[dict], name: str) -> bool:
    for p in procs:
        cmd = p["cmdline"]
        if name == "lua":
            if cmd.startswith("/usr/bin/lua main.lua"):
                return True
        elif " " in name or name == "netmonitor":
            if name in cmd:
                return True
        elif os.path.basename(cmd.split()[0]) == name if cmd.split() else False:
            return True
    return False


def settle_sample(vm) -> dict:
    s = I.parse(vm.ssh(I.SAMPLE))
    s["missing_stock"] = [n for n in STOCK if not has(s["processes"], n)]
    s["missing_melodious"] = [n for n in MELODIOUS if not has(s["processes"], n)]
    return s


def http(method: str, url: str, body: bytes | None = None, ctype: str = "application/json",
         timeout: int = 180) -> tuple[int, str]:
    origin = url.split("/api", 1)[0].split("/export", 1)[0]
    req = urllib.request.Request(url, data=body, method=method,
                                 headers={"Content-Type": ctype, "Origin": origin})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, r.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as e:
        return e.code, e.read().decode("utf-8", "replace")
    except Exception as e:  # transport drop / timeout
        return 0, f"{type(e).__name__}: {e}"


def run_boots(args, key: str) -> int:
    out = {"profile": args.profile, "boots": []}
    vm = I.Vm(args.name, args.profile, args.ssh_port, args.web_port, key)
    try:
        for n in range(1, args.count + 1):
            rec = {"boot": n}
            t0 = time.time()
            try:
                vm.ctl("--stop")
                time.sleep(2)
                shutil.rmtree(vm.work, ignore_errors=True)
                os.makedirs(vm.work)
                shutil.copy2(args.base_image, os.path.join(vm.work, "flash.bin"))
                booted = vm.ctl("--kernel", "2631", "--ram", args.profile, "--mode", "ide")
                rec["web_up"] = booted.returncode == 0
                rec["ssh_up"] = vm.wait_ssh(240)
                rec["config_ready"] = vm.wait_ready(300) if rec["ssh_up"] else False
                rec["ready_after_s"] = round(time.time() - t0)
                time.sleep(args.settle)
                s = settle_sample(vm)
                rec.update({k: s[k] for k in ("uptime_s", "usable_kb", "engine_pid", "watchdog_age_s",
                                             "oom_kills", "missing_stock", "missing_melodious")})
                rec["memfree_kb"] = s["meminfo_kb"].get("MemFree")
                rec["memtotal_kb"] = s["meminfo_kb"].get("MemTotal")
                rec["rss_kb"] = {I.program(p["cmdline"]): p["rss_kb"] for p in s["processes"]
                                 if p["rss_kb"] > 600}
                try:
                    rec["config_ready_text"] = http("GET", f"http://127.0.0.1:{args.web_port}/api/config-ready",
                                                    timeout=20)[1][:160]
                except Exception:
                    pass
            except Exception as e:
                rec["error"] = repr(e)[:300]
            try:
                serial = open(os.path.join(vm.work, "serial.log"), "rb").read().decode("latin-1")
                rec["serial_oom"] = [l.strip() for l in serial.splitlines()
                                     if "Killed process" in l or "invoked oom-killer" in l][:12]
            except OSError:
                pass
            out["boots"].append(rec)
            print("BOOT", json.dumps(rec, separators=(",", ":"))[:900], flush=True)
            if args.json:
                with open(args.json, "w") as f:
                    json.dump(out, f, indent=1)
    finally:
        vm.ctl("--stop")
    return 0


class Workload:
    def __init__(self, args, vm):
        self.args, self.vm = args, vm
        self.web = f"http://127.0.0.1:{args.web_port}"
        self.events: list[dict] = []
        self.stop = threading.Event()

    def log(self, kind: str, status: int, text: str, t0: float):
        ev = {"t": round(time.time() - self.start), "kind": kind, "status": status,
              "s": round(time.time() - t0, 1), "text": text[:200]}
        self.events.append(ev)
        print("EVENT", json.dumps(ev, separators=(",", ":")), flush=True)

    def save(self, n: int):
        t0 = time.time()
        st, text = http("GET", self.web + "/api/activity-config", timeout=60)
        if st != 200:
            return self.log("save", st, "activity-config " + text, t0)
        cfg = json.loads(text)
        acts = cfg["activityList"]["Activities"]
        base = (acts[0].get("Name") or "A").split(" s4-")[0]
        acts[0]["Name"] = f"{base} s4-{n}"
        body = json.dumps({"baseRevision": cfg["revision"], "activityList": cfg["activityList"],
                           "mapList": cfg["mapList"], "functionList": cfg["functionList"]},
                          separators=(",", ":")).encode()
        st, text = http("POST", self.web + "/api/activity-save", body, timeout=240)
        self.log("save", st, text, t0)

    def ha_push(self, n: int):
        t0 = time.time()
        body = json.dumps({"states": [{"entity_id": "light.stage4", "state": "on" if n % 2 else "off",
                                       "attributes": {}}]}).encode()
        st, text = http("POST", self.web + "/api/ha-state", body, timeout=60)
        self.log("ha-state", st, text, t0)

    def activity(self, n: int):
        t0 = time.time()
        st, text = http("GET", self.web + "/api/activity-config", timeout=60)
        if st != 200:
            return self.log("activity-run", st, text, t0)
        acts = json.loads(text)["activityList"]["Activities"]
        act = str(acts[n % len(acts)].get("Id-"))
        st, text = http("POST", self.web + "/api/activity-run", f"activityId={act}".encode(),
                        "application/x-www-form-urlencoded", timeout=120)
        self.log("activity-run", st, text, t0)

    def backup(self):
        t0 = time.time()
        st, text = http("GET", self.web + "/export/bundle", timeout=120)
        self.bundle = text.encode() if st == 200 else b""
        self.log("backup", st, f"{len(self.bundle)} bytes", t0)

    def restore(self, query: str):
        t0 = time.time()
        if not getattr(self, "bundle", b""):
            return self.log("restore" + query, -1, "no bundle", t0)
        st, text = http("POST", self.web + "/api/import?target=bundle" + query, self.bundle, timeout=240)
        self.log("restore" + query, st, text, t0)

    def remote_sync(self):
        t0 = time.time()
        port = self.args.ltcp_port
        tunnel = subprocess.Popen(
            ["ssh", "-N", "-p", str(self.args.ssh_port), "-i", self.vm.key, "-o", "IdentitiesOnly=yes",
             "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=no", "-o", "LogLevel=ERROR",
             "-o", f"UserKnownHostsFile={self.vm.known_hosts}", "-o", "ExitOnForwardFailure=yes",
             "-L", f"127.0.0.1:{port}:127.0.0.1:16717", "root@127.0.0.1"])
        try:
            for _ in range(20):
                try:
                    socket.create_connection(("127.0.0.1", port), 1).close()
                    break
                except OSError:
                    time.sleep(0.5)
            r = subprocess.run([sys.executable, os.path.join(HERE, "remote_replay.py"), "--port", str(port),
                                "--model", "elite", "first-sync"], capture_output=True, text=True, timeout=300)
            last = [l for l in r.stdout.splitlines() if l.strip()][-1:] or [r.stderr[-200:]]
            self.log("remote-sync", r.returncode, last[0], t0)
        except Exception as e:
            self.log("remote-sync", -1, repr(e), t0)
        finally:
            tunnel.terminate()

    def run(self, minutes: int):
        self.start = time.time()
        done = set()
        n = 0
        while not self.stop.is_set():
            m = (time.time() - self.start) / 60
            if m >= minutes:
                break
            slot = int(m * 2)  # half-minute slots
            if slot not in done:
                done.add(slot)
                n += 1
                try:
                    if slot % 4 == 1:
                        self.ha_push(slot)
                    if slot % 7 == 3:
                        self.save(slot)
                    if slot % 20 == 10:
                        self.activity(slot // 20)
                    if slot in (40, 80):
                        self.remote_sync()
                    if slot == 2:
                        self.backup()
                    if slot == self.args.restore_slot:
                        self.restore("")
                        self.restore("&only=devices")
                except Exception as e:
                    self.log("harness", -1, repr(e), time.time())
            self.stop.wait(2)


def run_soak(args, key: str) -> int:
    vm = I.Vm(args.name, "32-real", args.ssh_port, args.web_port, key)
    result = {"profile": "32-real", "minutes": args.minutes, "samples": [], "errors": []}
    try:
        result["clock_rate"] = vm.boot(args.base_image)
        if not vm.wait_ready(300):
            result["errors"].append("config-ready not true in 300 s")
        vm.ssh(f"cat > /var/volatile/s4-wdmon.sh <<'EOF'\n{GUEST_WDMON}\nEOF\n"
               "/data/codex/bin/busybox-extra setsid sh /var/volatile/s4-wdmon.sh </dev/null >/dev/null 2>&1 &")
        base = settle_sample(vm)
        result["settle"] = {k: base[k] for k in ("uptime_s", "usable_kb", "engine_pid", "missing_stock",
                                                 "missing_melodious", "oom_kills")}
        print("SETTLE", json.dumps(result["settle"]), flush=True)
        wl = Workload(args, vm)
        th = threading.Thread(target=wl.run, args=(args.minutes,), daemon=True)
        th.start()
        t_start = time.time()
        k = 0
        while time.time() - t_start < args.minutes * 60:
            k += 1
            time.sleep(max(0.0, t_start + k * 30 - time.time()))
            try:
                s = I.parse(vm.ssh(I.SAMPLE, timeout=60))
            except Exception as e:
                result["errors"].append(f"sample {k}: {e!r}"[:200])
                print("SAMPLE-FAIL", k, repr(e)[:160], flush=True)
                continue
            rss: dict[str, int] = {}
            for p in s["processes"]:
                rss[I.program(p["cmdline"])] = rss.get(I.program(p["cmdline"]), 0) + p["rss_kb"]
            ready = http("GET", f"http://127.0.0.1:{args.web_port}/api/config-ready", timeout=20)[1]
            try:
                ready = json.loads(ready).get("reason", ready)
            except ValueError:
                ready = ready[:60]
            rec = {"k": k, "wall_s": round(time.time() - t_start), "uptime_s": s["uptime_s"],
                   "ready": ready,
                   "memfree_kb": s["meminfo_kb"].get("MemFree"), "usable_kb": s["usable_kb"],
                   "engine_pid": s["engine_pid"], "wd_age_s": s["watchdog_age_s"],
                   "oom": len(s["oom_kills"]), "rss_kb": {n: v for n, v in rss.items() if v >= 300}}
            result["samples"].append(rec)
            print("SAMPLE", json.dumps(rec, separators=(",", ":"))[:700], flush=True)
            if args.json:
                with open(args.json, "w") as f:
                    json.dump(dict(result, events=wl.events), f, indent=1)
        wl.stop.set()
        th.join(300)
        result["events"] = wl.events
        try:
            result["wdmon"] = vm.ssh("cat /var/volatile/s4-wdmon.log", timeout=60).splitlines()
            result["wd_max"] = vm.ssh("cat /var/volatile/s4-wdmon-max 2>/dev/null; true", timeout=60).strip()
            result["stalls"] = vm.ssh("cat /var/volatile/s4-stalls.log 2>/dev/null; true", timeout=60)
            result["logread"] = vm.ssh("logread", timeout=60)
            result["oom_final"] = I.parse(vm.ssh(I.SAMPLE))["oom_kills"]
            print("WORST_WD", result["wd_max"], flush=True)
        except Exception as e:
            result["errors"].append(f"final: {e!r}"[:200])
    finally:
        vm.ctl("--stop")
        if args.json:
            with open(args.json, "w") as f:
                json.dump(result, f, indent=1)
    return 0



RELOAD_WDMON = r"""
B=/data/codex/bin/busybox-extra
L=/var/volatile/s4-wdmon-reloads.log
: > $L
while true; do
  sleep 1
  up=$(cut -d. -f1 /proc/uptime)
  n=$(date +%s)
  w=$($B stat -c %Y /var/watchdog/luaworks 2>/dev/null || echo 0)
  echo "$up $n $((n - w))" >> $L
done
"""


def run_reloads(args, key: str) -> int:
    """Six full reloads after a large restore, at mem=33M: grow the config
    past 806 kB, back it up, then restore the large bundle and wait for
    codexactivity's reload to finish; alternate full bundle and devices-only
    restores. Guest-side 1 s sampling records the watchdog file age over each
    reload window."""
    spec = importlib.util.spec_from_file_location("test_save_32mb", os.path.join(HERE, "test_save_32mb.py"))
    S = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(S)
    vm = I.Vm(args.name, "32-real", args.ssh_port, args.web_port, key)
    web = f"http://127.0.0.1:{args.web_port}"
    out = {"profile": "32-real", "reloads": [], "errors": []}
    try:
        print("HOST", time.strftime("%H:%M"), flush=True)
        out["clock_rate"] = vm.boot(args.base_image)
        if not vm.wait_ready(300):
            raise RuntimeError("/api/config-ready not true in 300 s")
        vm.ssh(f"cat > /var/volatile/s4-wdmon-reloads.sh <<'EOF'\n{RELOAD_WDMON}\nEOF\n"
               "/data/codex/bin/busybox-extra setsid sh /var/volatile/s4-wdmon-reloads.sh </dev/null >/dev/null 2>&1 &")
        time.sleep(20)
        if not args.skip_grow:
            st, text = http("GET", web + "/api/activity-config", timeout=60)
            if st != 200:
                raise RuntimeError(f"activity-config GET {st}: {text[:120]}")
            raw, acts, maps, fns = S.build_grown_payload(json.loads(text), 820000, S.MAX_REQUEST_BODY - 16384)
            t0 = time.time()
            st, text = http("POST", web + "/api/activity-save", raw, timeout=240)
            print("GROW", st, round(time.time() - t0, 1), len(raw), text[:120], flush=True)
            if st != 200:
                # codex_webui's 120 s writer budget can return 504 while the save
                # is still applying; check whether it landed, otherwise retry.
                time.sleep(45)
                st2, text2 = http("GET", web + "/api/activity-config", timeout=60)
                try:
                    acts_now = len(json.loads(text2)["activityList"]["Activities"]) if st2 == 200 else 0
                except Exception:
                    acts_now = 0
                if acts_now <= 10:
                    st0, text0 = http("GET", web + "/api/activity-config", timeout=60)
                    raw, acts, maps, fns = S.build_grown_payload(json.loads(text0), 820000, S.MAX_REQUEST_BODY - 16384)
                    t0 = time.time()
                    st, text = http("POST", web + "/api/activity-save", raw, timeout=240)
                    print("GROW-RETRY", st, round(time.time() - t0, 1), len(raw), text[:120], flush=True)
                    if st != 200:
                        raise RuntimeError(f"grow save failed {st}: {text[:160]}")
                else:
                    print("GROW-PENDING-LANDED", acts_now, flush=True)
            time.sleep(10)
        else:
            print("GROW skipped (--skip-grow)", flush=True)
        st, bundle = http("GET", web + "/export/bundle", timeout=120)
        if st != 200:
            raise RuntimeError(f"backup failed {st}: {bundle[:120]}")
        print("BACKUP", st, len(bundle), flush=True)
        body = bundle.encode()
        kinds = []
        for i in range(6):
            if args.restore_kind == "bundle":
                kinds.append("bundle")
            elif args.restore_kind == "devices":
                kinds.append("devices")
            else:
                kinds.append("bundle" if i % 2 == 0 else "devices")
        for i, kind in enumerate(kinds, 1):
            q = "" if kind == "bundle" else "&only=devices"
            before = vm.ssh("logread | grep -c 'reloaded resources requested by codex_webui' || true", timeout=30).strip()
            try:
                before_n = int(before.splitlines()[-1])
            except Exception:
                before_n = 0
            start_up = vm.uptime()
            t0 = time.time()
            st, text = http("POST", web + "/api/import?target=bundle" + q, body, timeout=240)
            http_s = round(time.time() - t0, 1)
            print("RESTORE", i, kind, st, http_s, text[:110], flush=True)
            ready_s = None
            try:
                end_txt = vm.ssh(
                    "i=0; while [ $i -lt 180 ]; do "
                    "c=$(logread | grep -c 'reloaded resources requested by codex_webui' || true); "
                    f"[ \"${{c:-0}}\" -gt {before_n} ] && break; sleep 1; i=$((i+1)); done; "
                    "cut -d. -f1 /proc/uptime", timeout=260)
                end_up = float(end_txt.strip().splitlines()[-1])
                ready_s = round(time.time() - t0, 1)
            except Exception as e:
                out["errors"].append(f"reload {i}: {e!r}"[:200])
                end_up = vm.uptime()
            time.sleep(3)
            rec = {"i": i, "restore": kind, "status": st, "http_s": http_s,
                   "reload_s": ready_s, "start_up": start_up, "end_up": end_up,
                   "reload_line": text[:160]}
            out["reloads"].append(rec)
            print("RELOAD-DONE", json.dumps(rec, separators=(",", ":")), flush=True)
        if getattr(args, "wait_uptime", 0):
            # Hold the hub only until the named event: the stock crashlog
            # task's cleanup pass runs about 15 min after engine start
            # (baseline watchdog age peaked at uptime 933-938).
            while True:
                up = vm.uptime()
                if up >= args.wait_uptime:
                    break
                time.sleep(min(30, max(1, args.wait_uptime - up)))
            print("WAITED-TO-UPTIME", round(vm.uptime(), 1), flush=True)
            out["wait_uptime"] = args.wait_uptime
        try:
            wd = vm.ssh("cat /var/volatile/s4-wdmon-reloads.log", timeout=60)
            out["wdmon"] = wd.splitlines()
            out["logread"] = vm.ssh("logread", timeout=60)
            out["oom_final"] = I.parse(vm.ssh(I.SAMPLE))["oom_kills"]
        except Exception as e:
            out["errors"].append(f"final: {e!r}"[:200])
        samples = []
        for line in out.get("wdmon", []):
            parts = line.split()
            if len(parts) >= 3 and parts[0].isdigit():
                samples.append((int(parts[0]), int(parts[2]), line))
        violations = 0
        for rec in out["reloads"]:
            lo, hi = int(rec["start_up"]), int(rec["end_up"]) + 3
            win = [s for s in samples if lo <= s[0] <= hi]
            if win:
                worst = max(win, key=lambda s: s[1])
                rec["max_wd_age_s"] = worst[1]
                rec["worst"] = worst[2]
            else:
                rec["max_wd_age_s"] = None
            rec["samples"] = len(win)
            print("RELOAD", rec["i"], rec["restore"], "status", rec["status"],
                  "http_s", rec["http_s"], "reload_s", rec["reload_s"],
                  "max_wd_age_s", rec["max_wd_age_s"], "samples", rec["samples"], flush=True)
            if rec["max_wd_age_s"] is None or rec["max_wd_age_s"] > 10:
                violations += 1
        out["violations"] = violations
        print("RESULT", json.dumps({"reloads": len(out["reloads"]),
                                    "violations": violations,
                                    "errors": out["errors"]}, separators=(",", ":")), flush=True)
        if args.json:
            with open(args.json, "w") as f:
                json.dump(out, f, indent=1)
        return 1 if violations else 0
    except Exception as e:
        out["errors"].append(repr(e)[:300])
        print("FAIL", repr(e), flush=True)
        return 1
    finally:
        vm.ctl("--stop")
        if args.json:
            with open(args.json, "w") as f:
                json.dump(out, f, indent=1)

def run_wedge(args, key: str) -> int:
    """The Stage 3 reload-pending wedge: grow the config past 806 kB (a full
    load then outlasts the plugin's 90 s wait at 32-real), restore it and
    restore its devices, then try a save every minute and record what the
    hub answers. A hub that refuses for the whole window is wedged."""
    spec = importlib.util.spec_from_file_location("test_save_32mb", os.path.join(HERE, "test_save_32mb.py"))
    S = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(S)
    vm = I.Vm(args.name, "32-real", args.ssh_port, args.web_port, key)
    web = f"http://127.0.0.1:{args.web_port}"
    out = {"steps": [], "tries": []}
    t0 = time.time()

    def step(name, st, text):
        rec = {"t": round(time.time() - t0), "step": name, "status": st, "text": text[:220]}
        out["steps"].append(rec)
        print("STEP", json.dumps(rec), flush=True)

    try:
        out["clock_rate"] = vm.boot(args.base_image)
        vm.wait_ready(300)
        st, text = http("GET", web + "/api/activity-config", timeout=60)
        raw, *_ = S.build_grown_payload(json.loads(text), 820000, S.MAX_REQUEST_BODY - 16384)
        step("grow", *http("POST", web + "/api/activity-save", raw, timeout=240))
        vm.wait_ready(300)
        st, bundle = http("GET", web + "/export/bundle", timeout=120)
        step("backup", st, f"{len(bundle)} bytes")
        step("restore", *http("POST", web + "/api/import?target=bundle", bundle.encode(), timeout=240))
        step("restore-devices", *http("POST", web + "/api/import?target=bundle&only=devices",
                                      bundle.encode(), timeout=240))
        for n in range(args.wedge_minutes):
            time.sleep(60)
            ready = http("GET", web + "/api/config-ready", timeout=20)[1]
            st, text = http("GET", web + "/api/activity-config", timeout=60)
            save = (0, "no config")
            if st == 200:
                cfg = json.loads(text)
                a = cfg["activityList"]["Activities"][0]
                a["Name"] = (a.get("Name") or "A").split(" w")[0] + f" w{n}"
                body = json.dumps({"baseRevision": cfg["revision"], "activityList": cfg["activityList"],
                                   "mapList": cfg["mapList"], "functionList": cfg["functionList"]},
                                  separators=(",", ":")).encode()
                save = http("POST", web + "/api/activity-save", body, timeout=240)
            rec = {"minute": n + 1, "t": round(time.time() - t0), "ready": ready[:120],
                   "save_status": save[0], "save": save[1][:160]}
            out["tries"].append(rec)
            print("TRY", json.dumps(rec), flush=True)
        out["engine_log"] = [l for l in vm.ssh("logread", timeout=60).splitlines()
                             if any(k in l for k in ("not finished a reload", "back from its reload",
                                                     "finished the reload it was given", "msg: config_new",
                                                     "Finished loading data", "requested resource reload"))]
        out["final"] = {k: v for k, v in settle_sample(vm).items()
                        if k in ("engine_pid", "oom_kills", "uptime_s", "usable_kb")}
    finally:
        vm.ctl("--stop")
        if args.json:
            with open(args.json, "w") as f:
                json.dump(out, f, indent=1)
    return 0


GUEST_ENGMON = r'''
B=/data/codex/bin/busybox-extra
L=/var/volatile/rw-engmon.log
: > $L
p=$(pidof lua)
while [ -d /proc/$p ]; do
  up=$(cut -d. -f1 /proc/uptime)
    while read k v u; do
      case "$k" in MemFree:) mf=$v ;; esac
    done < /proc/meminfo
    while read k v u; do
      case "$k" in voluntary_ctxt_switches:) v1=$v ;; nonvoluntary_ctxt_switches:) v2=$v ;; esac
    done < /proc/$p/status
  ut=$(cut -d' ' -f14,15 /proc/$p/stat)
  w=$($B stat -c %Y /var/volatile/watchdog/luaworks 2>/dev/null || echo 0)
  echo "$up memfree=$mf rss=$(cut -d' ' -f24 /proc/$p/stat) ctxt=$((v1 + v2)) cpu=$ut wdage=$(( $(date +%s) - w ))" >> $L
  sleep 2
done
'''

# What a save's answer means for someone waiting for the hub.
def engine_lines(vm) -> int:
    return len([l for l in vm.ssh("logread", timeout=120).splitlines() if "he.main" in l])


def probe_release(vm, web, save, ready, probe_save, t0) -> dict:
    """VM-only diagnostic, never a fix: on a hub whose engine never came back
    from its reload, what its hal daemon's connection looks like, and whether
    the engine is released when that daemon goes away (it is started once at
    boot, by rcS, and nothing starts it again)."""
    B = "/data/codex/bin/busybox-extra"
    out = {"t": round(time.time() - t0)}
    out["tcp"] = vm.ssh("cat /proc/net/tcp", timeout=60).splitlines()[:1]
    # 16716, the hal daemon's port, is 0x413C in /proc/net/tcp.
    out["tcp"] += vm.ssh(f"{B} grep -i ':413C' /proc/net/tcp", timeout=60).splitlines()
    hal_pid = vm.ssh("for d in /proc/[0-9]*; do if tr '\\000' ' ' < $d/cmdline 2>/dev/null | "
                     f"{B} grep -q '^/usr/bin/hal '; then echo ${{d#/proc/}}; fi; done", timeout=60).split()
    out["hal_pid"] = hal_pid
    out["engine_lines_before"] = engine_lines(vm)
    for pid in hal_pid:
        vm.ssh(f"kill {pid} 2>/dev/null; true", timeout=60)
    time.sleep(25)
    out["engine_lines_after_hal_killed"] = engine_lines(vm)
    out["ready_after_hal_killed"] = ready()
    out["save_after_hal_killed"] = probe_save(90)
    return out


def classify_save(status: int, body: str) -> str:
    try:
        err = (json.loads(body) or {}).get("error", "") if body else ""
    except ValueError:
        err = body
    if status == 200:
        return "saved"
    if "Restart the hub" in err or "not going to" in err:
        return "final"
    if "try again" in err or "still loading" in err:
        return "busy"
    return "other"


def run_reload(args, key: str) -> int:
    """One large restore, or one large save, on a 32-real hub; then what the
    hub answers until it finishes or gives its final answer. `out["outcome"]`
    is "finished" (ready again, and a save after it was saved), "final" (the
    hub said the reload is not going to finish: nothing saved, restart) or
    "limit" (still "try again" when the limit ran out)."""
    spec = importlib.util.spec_from_file_location("test_save_32mb", os.path.join(HERE, "test_save_32mb.py"))
    S = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(S)
    vm = I.Vm(args.name, "32-real", args.ssh_port, args.web_port, key)
    web = f"http://127.0.0.1:{args.web_port}"
    out = {"scenario": args.scenario, "limit_s": args.limit_s, "steps": [], "ready": [], "saves": [], "errors": []}
    t0 = time.time()

    def step(name, st, text, extra=None):
        rec = {"t": round(time.time() - t0), "step": name, "status": st, "text": text[:240]}
        if extra:
            rec.update(extra)
        out["steps"].append(rec)
        print("STEP", json.dumps(rec), flush=True)

    def save(label, n):
        t = time.time()
        st, text = http("GET", web + "/api/activity-config", timeout=60)
        if st != 200:
            rec = {"t": round(t - t0), "kind": label, "status": st, "s": round(time.time() - t, 1), "answer": "other",
                   "text": ("activity-config " + text)[:240]}
        else:
            cfg = json.loads(text)
            a = cfg["activityList"]["Activities"][0]
            a["Name"] = (a.get("Name") or "A").split(" r590-")[0] + f" r590-{n}"
            body = json.dumps({"baseRevision": cfg["revision"], "activityList": cfg["activityList"],
                               "mapList": cfg["mapList"], "functionList": cfg["functionList"]},
                              separators=(",", ":")).encode()
            st, text = http("POST", web + "/api/activity-save", body, timeout=240)
            rec = {"t": round(t - t0), "kind": label, "status": st, "s": round(time.time() - t, 1),
                   "answer": classify_save(st, text), "bytes": len(body), "text": text[:240]}
        out["saves"].append(rec)
        print("SAVE", json.dumps(rec), flush=True)
        return rec

    def ready():
        st, text = http("GET", web + "/api/config-ready", timeout=20)
        try:
            d = json.loads(text)
            return {"ready": d.get("ready"), "reason": d.get("reason"), "message": (d.get("message") or "")[:160]}
        except ValueError:
            return {"ready": None, "reason": text[:80], "message": ""}

    try:
        out["clock_rate"] = vm.boot(args.base_image)
        vm.wait_ready(300)
        out["build"] = vm.ssh("md5sum /data/codex/bin/codex_webui /data/codex/bin/codex_hbus "
                              "/pkg/codexactivity/codexactivity.lua; cat /proc/cmdline", timeout=60)
        vm.ssh(f"cat > /var/volatile/rw-engmon.sh <<'EOF'\n{GUEST_ENGMON}\nEOF\n"
               "/data/codex/bin/busybox-extra setsid sh /var/volatile/rw-engmon.sh </dev/null >/dev/null 2>&1 &")
        out["settle"] = {k: v for k, v in settle_sample(vm).items()
                         if k in ("engine_pid", "oom_kills", "uptime_s", "usable_kb")}
        st, text = http("GET", web + "/api/activity-config", timeout=60)
        cfg = json.loads(text)
        raw, n_acts, n_maps, n_fns = S.build_grown_payload(cfg, args.grow_bytes, S.MAX_REQUEST_BODY - 16384)
        trigger = None
        if args.scenario == "restore":
            step("grow", *http("POST", web + "/api/activity-save", raw, timeout=240), {"bytes": len(raw)})
            vm.wait_ready(300)
            st, bundle = http("GET", web + "/export/bundle", timeout=120)
            step("backup", st, f"{len(bundle)} bytes")
            trigger = time.time()
            step("restore", *http("POST", web + "/api/import?target=bundle", bundle.encode(), timeout=240))
            if args.restore_devices:
                step("restore-devices", *http("POST", web + "/api/import?target=bundle&only=devices",
                                              bundle.encode(), timeout=240))
        else:
            trigger = time.time()
            step("save-large", *http("POST", web + "/api/activity-save", raw, timeout=240), {"bytes": len(raw)})
        out["trigger_t"] = round(trigger - t0)
        last, n, final_at, finished_at, early_log = None, 0, None, None, None
        next_save = time.time() + 5
        while time.time() - t0 <= (max(final_at or 0, finished_at or 0) + args.after_s if (final_at or finished_at)
                             else out["trigger_t"] + args.limit_s):
            now = time.time() - t0
            r = ready()
            state = (r["ready"], r["reason"], r["message"])
            if state != last:
                out["ready"].append(dict(r, t=round(now)))
                last = state
            if time.time() >= next_save and not (final_at and now - final_at > 90):
                rec = save("save", n)
                n += 1
                next_save = time.time() + args.save_every_s
                if rec["answer"] == "saved" and not (final_at or finished_at):
                    finished_at = now
                elif rec["answer"] == "final" and not final_at:
                    final_at = now
                if (final_at or finished_at) and early_log is None:
                    # The hub's log ring is small: take it before the wedged
                    # hal task's line a second pushes the reload out of it.
                    early_log = vm.ssh("logread", timeout=120)
            time.sleep(5 if time.time() < next_save else 1)
        out["outcome"] = "final" if final_at else "finished" if finished_at else "limit"
        out["final_after_s"] = round(final_at - out["trigger_t"]) if final_at else None
        out["finished_after_s"] = round(finished_at - out["trigger_t"]) if finished_at else None
        if args.probe_release and out["outcome"] == "final":
            out["probe"] = probe_release(vm, web, save, ready, lambda n: save("probe-save", n), t0)
        out["ready_last"] = ready()
        st, text = http("GET", web + "/api/activity-config", timeout=60)
        out["config_read_after"] = {"status": st, "bytes": len(text)}
        out["final"] = {k: v for k, v in settle_sample(vm).items()
                        if k in ("engine_pid", "oom_kills", "uptime_s", "usable_kb")}
        pid = out["final"].get("engine_pid")
        if pid:
            probe = ""
            for i in (1, 2):
                probe += vm.ssh(f"echo sample{i}; cat /proc/{pid}/status | /data/codex/bin/busybox-extra grep -E "
                                f"'State|VmRSS|Threads|ctxt'; for t in /proc/{pid}/task/*; do echo "
                                f"THREAD $t $(cut -d' ' -f3,14,15 $t/stat) wchan=$(cat $t/wchan) "
                                f"kstack=$(cat $t/stack 2>/dev/null | tr '\\n' ';'); done; "
                                f"cat /proc/meminfo | /data/codex/bin/busybox-extra grep -E "
                                f"'MemFree|Inactive|SReclaimable|AnonPages|Slab'; true", timeout=60)
                if i == 1:
                    time.sleep(10)
            out["engine_threads"] = probe
        out["engmon"] = vm.ssh("cat /var/volatile/rw-engmon.log", timeout=60).splitlines()
        logread = vm.ssh("logread", timeout=120)
        if early_log is not None and len(early_log) > len(logread):
            logread = early_log
        if args.log:
            with open(args.log, "w") as f:
                f.write(logread)
            out["log"] = args.log
        keep = ("he.main", "hal.c.hbus", "codexactivity: the engine", "codexactivity: hal", "TASK", "ERROR",
                "memory usage", "low water", "high water", "hal.main")
        out["engine_log"] = [l[:260] for l in logread.splitlines() if any(k in l for k in keep)][-400:]
    except Exception as e:
        out["errors"].append(repr(e)[:400])
        print("ERROR", repr(e)[:400], flush=True)
    finally:
        vm.ctl("--stop")
        for p in subprocess.run(["pgrep", "-f", f"hub-vm/work/{args.name}"], capture_output=True, text=True).stdout.split():
            subprocess.run(["kill", p])
        if args.json:
            with open(args.json, "w") as f:
                json.dump(out, f, indent=1)
    print("RESULT", json.dumps({k: out.get(k) for k in ("scenario", "outcome", "trigger_t", "final_after_s",
                                                        "finished_after_s", "ready_last", "errors")}), flush=True)
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mode", choices=("boots", "soak", "wedge", "reload", "reloads"))
    ap.add_argument("--base-image", required=True)
    ap.add_argument("--profile", default="32-real", choices=("32-real", "32-tight"))
    ap.add_argument("--count", type=int, default=10)
    ap.add_argument("--settle", type=int, default=60, help="seconds after config-ready before sampling")
    ap.add_argument("--minutes", type=int, default=60)
    ap.add_argument("--name", default="stage4")
    ap.add_argument("--ssh-port", type=int, default=12222)
    ap.add_argument("--web-port", type=int, default=18080)
    ap.add_argument("--ltcp-port", type=int, default=26717)
    ap.add_argument("--restore-slot", type=int, default=10,
                    help="half-minute slot of the soak at which a restore and a devices-only "
                         "restore run back to back (the Stage 3 reload-pending wedge); -1: none")
    ap.add_argument("--wedge-minutes", type=int, default=12)
    ap.add_argument("--restore-kind", choices=("alternate", "bundle", "devices"), default="alternate")
    ap.add_argument("--skip-grow", action="store_true",
                    help="skip the 820 kB grow save (use the base image's existing backup)")
    ap.add_argument("--wait-uptime", type=int, default=0,
                    help="reloads mode: after the six reloads, wait only until this guest "
                         "uptime (e.g. 990 for the stock crashlog cleanup pass) before capture")
    ap.add_argument("--scenario", default="restore", choices=("restore", "save"), help="reload: what starts the reload")
    ap.add_argument("--limit-s", type=int, default=330,
                    help="reload: how long after the restore or save the hub has to finish or say its final answer")
    ap.add_argument("--after-s", type=int, default=120,
                    help="reload: how much longer to keep asking once the hub has finished or given its final answer")
    ap.add_argument("--save-every-s", type=int, default=30, help="reload: one save attempt every this many seconds")
    ap.add_argument("--grow-bytes", type=int, default=820000, help="reload: size of the config before the restore")
    ap.add_argument("--restore-devices", action="store_true", default=True)
    ap.add_argument("--no-restore-devices", dest="restore_devices", action="store_false")
    ap.add_argument("--log", help="reload: write the hub's whole log here")
    ap.add_argument("--probe-release", action="store_true",
                    help="reload: on a hub that gave its final answer, stop its hal daemon to see whether that "
                         "releases the engine (a diagnostic on the virtual hub; never a fix)")
    ap.add_argument("--json")
    args = ap.parse_args(argv)
    key = I.find_key()
    for what, ok in (("qemu-system-mips", shutil.which(os.environ.get("QEMU", "qemu-system-mips"))),
                     (I.KERNEL_2631, os.path.isfile(I.KERNEL_2631)), ("an SSH key (HUBVM_KEY)", key),
                     (args.base_image, os.path.isfile(args.base_image))):
        if not ok:
            print(f"SKIP: {what} not found; nothing was run")
            return 0
    if args.mode == "wedge":
        return run_wedge(args, key)
    if args.mode == "reloads":
        return run_reloads(args, key)
    if args.mode == "reload":
        return run_reload(args, key)
    return run_boots(args, key) if args.mode == "boots" else run_soak(args, key)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
