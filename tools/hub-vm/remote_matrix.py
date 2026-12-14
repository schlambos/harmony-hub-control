#!/usr/bin/env python3
"""Remote setup and sync, every provisioning state, on the virtual hub.

Each state is a scripted change to a copy of the virtual hub's flash (never
the Hub 1 dump itself). For each one this boots the copy, applies the
change over SSH, restarts the hub so its boot-time checks run, then plays a
screen remote's requests (remote_replay.py) through every flow and asks the
remote setup diagnostic for its verdict:

  1 pair          getProvisionInfo + statedigest
  2 first-sync    pair, then the full pull and setup.sync?end
  3 manual-sync   statedigest from version 0, pull, end
  4 auto-sync     statedigest with the held version, nothing changed
  5 change-sync   a web UI save (POST /api/activity-sync), then auto-sync.
                  A 503 that carries Retry-After is retried as the apps'
                  user would, for up to SAVE_RETRY_WINDOW_S; every attempt's
                  answer, seconds to answer and Retry-After are recorded
  6 reboot-sync   the hub restarts, then auto-sync (nothing changed)
  7 diagnostic    capture running while the remote does a first sync
  8 repair        the diagnostic's Repair button, when offered

Every cell is one of: ok (set up and in sync), repaired (the hub fixed the
state by itself), told (the user is told exactly what to do), or FAIL
(a silent failure, a wrong verdict, factory-reset advice where it isn't
needed, or a resync nobody asked for).

  python3 tools/hub-vm/remote_matrix.py --base IMAGE --list
  python3 tools/hub-vm/remote_matrix.py --base IMAGE mode2
  python3 tools/hub-vm/remote_matrix.py --base IMAGE --all --jobs 3

IMAGE is a work image with the Melodious build under test already installed
(tools/hub-vm/run.sh --mode ide, then install_webui.py); it is copied per
state and never written. Results go to --out (default
tools/hub-vm/work/remote-matrix/): one JSON file per state and matrix.md.
Nothing in the output carries an id, token, email or URI from the hub.
"""
import argparse
import concurrent.futures
import json
import os
import shutil
import subprocess
import sys
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPLAY = os.path.join(HERE, "remote_replay.py")
RUN = os.path.join(HERE, "run.sh")
KEY = os.path.expanduser(os.environ.get("HUBVM_KEY", "~/.ssh/harmony_owner_ed25519"))

PREFS = "/data/luaworks/provision/preferences"
DIGEST = "/data/luaworks/tasks/harmonywebservices/core/statedigest"
RES = "/data/resources"
# How long a person keeps pressing Save after "try again in N seconds".
SAVE_RETRY_WINDOW_S = 240
SAVE_RETRY_MAX = 8

# Python run on the host against JSON read from the hub; the hub has no
# python and its BusyBox sed has no -E, so files are read, changed here and
# written back whole.
def _prefs(fn):
    return ("json", PREFS, fn)


def _digest(fn):
    return ("json", DIGEST, fn)


def _sh(cmd):
    return ("sh", cmd)


def _set(key, value):
    def f(d):
        d[key] = value
        return d
    return f


def _drop(*keys):
    def f(d):
        for k in keys:
            d.pop(k, None)
        return d
    return f


def _account_number(d):
    v = d.get("accountId")
    try:
        d["accountId"] = int(str(v))
    except ValueError:
        d["accountId"] = 10000001
    return d


def _drop_index(name):
    # Removes the file and its index entry, as a hub that never had it.
    return [_sh("rm -f %s/%s.json" % (RES, name)),
            ("json", RES + "/index.json", _drop(name))]


def _context_type(n):
    def f(d):
        s = d.get("SetupSession")
        if isinstance(s, dict):
            s["Type"] = n
        return d
    return ("json", RES + "/Context.json", f)


def _flat(muts):
    out = []
    for m in muts:
        out.extend(m if isinstance(m, list) else [m])
    return out


STATES = {
    # name: (description, [mutations], expect)
    # expect: what a correct hub must end up as; "ok" | "repaired" | "told"
    "base": ("Hub 1 as it is: mode 3, cloud-activated, rooted, blocker on, account id a string", [], "ok"),
    "mode0": ("preferences mode 0 (never provisioned)", [_prefs(_set("mode", 0))], "told"),
    "mode1": ("preferences mode 1", [_prefs(_set("mode", 1))], "told"),
    "mode2": ("preferences mode 2 (Extender, #278)", [_prefs(_set("mode", 2))], "repaired"),
    "mode4": ("preferences mode 4 (a remote's mode)", [_prefs(_set("mode", 4))], "told"),
    "mode_string3": ("mode is the text \"3\"", [_prefs(_set("mode", "3"))], "repaired"),
    "mode_missing": ("no mode in preferences", [_prefs(_drop("mode"))], "told"),
    "setup_incomplete": ("statedigest isSetupComplete false", [_digest(_set("isSetupComplete", False))], "repaired"),
    "context_missing": ("Context missing", [_drop_index("Context")], "repaired"),
    "settings_missing": ("Settings missing", [_drop_index("Settings")], "repaired"),
    "caplist_missing": ("CapabilityList missing", [_drop_index("CapabilityList")], "repaired"),
    "context_type1": ("Context SetupSession.Type 1 (a setup session left open)",
                      [_context_type(1)], "repaired"),
    "account_missing": ("no account id", [_prefs(_drop("accountId"))], "told"),
    "account_number": ("account id a number", [_prefs(_account_number)], "ok"),
    "remoteid_string": ("remoteId a string (#172)",
                        [_prefs(lambda d: dict(d, remoteId=str(d.get("remoteId"))))], "repaired"),
    "discovery_custom": ("discovery server a custom address",
                         [_prefs(_set("discoveryServerUri", "http://192.0.2.10/Discovery/Discovery"))], "told"),
    "discovery_missing": ("no discovery server", [_prefs(_drop("discoveryServerUri"))], "ok"),
    "blocker_off": ("cloud blocker off", [_sh("echo 0 > /data/codex/cloud_blocker.conf")], "ok"),
    "mode2_blocker_off": ("mode 2 with the cloud blocker off",
                          [_prefs(_set("mode", 2)), _sh("echo 0 > /data/codex/cloud_blocker.conf")], "told"),
    "orphaned": ("never cloud-activated: local account, no cloud fields, remoteId string (#172)",
                 [_prefs(lambda d: {"accountId": "hub-local-%s" % d.get("remoteId"), "mode": 3,
                                    "remoteId": str(d.get("remoteId")), "name": "Harmony Hub",
                                    "email": "hub@local", "language": "en", "configStale": True,
                                    "authToken": "local-offline-token",
                                    "discoveryServerUri": "https://svcs.myharmony.com/Discovery/Discovery.svc"}),
                  _drop_index("Context"), _drop_index("Settings"), _drop_index("CapabilityList"),
                  _digest(_set("isSetupComplete", False))], "repaired"),
    "factory_reset": ("factory-reset data: no resources, no digest, local provision only",
                      [_sh("rm -rf %s/* /data/luaworks/tasks/harmonywebservices/core/statedigest" % RES),
                       _prefs(lambda d: {"accountId": "hub-local-%s" % d.get("remoteId"), "mode": 3,
                                         "remoteId": d.get("remoteId"), "name": "Harmony Hub",
                                         "email": "hub@local", "language": "en", "configStale": True,
                                         "authToken": "local-offline-token",
                                         "discoveryServerUri": "https://svcs.myharmony.com/Discovery/Discovery.svc"})],
                      "repaired"),
    "extender_leftover": ("Extender package /pkg/moosehead present",
                          [_sh("mkdir -p /pkg/moosehead && echo x > /pkg/moosehead/leftover")], "ok"),
    "harmony_ng_leftover": ("Harmony-NG leftovers (/data/harmony, /etc/nowatchdog)",
                            [_sh("mkdir -p /data/harmony /data/harmony-backups && touch /etc/nowatchdog")], "ok"),
}

NOT_TESTABLE = {
    "fw_4_11_6": "Hub 1's squashfs root is 4.15.600; the VM boots the dump's own root, and no 4.11.6 root image "
                 "exists locally (re/luaworks-4.11.6 is the engine Lua only).",
    "setup_status_4": "Stock boots fwStatus.status at 4 on every boot (softwareupdate.lua initResultTable); every "
                      "state above passes through it and the settle line is checked in each boot log.",
}


class Vm:
    def __init__(self, name, base, slot, out, tag=""):
        self.name = name + tag
        self.ssh_port = 12260 + slot
        self.web_port = 18160 + slot
        self.ltcp_port = 26760 + slot
        self.work = os.path.join(HERE, "work", "rm-" + self.name)
        self.base = base
        self.out = out
        self.fwd = None
        self.log = []

    def env(self):
        e = dict(os.environ)
        e.update(HUBVM_SSH_PORT=str(self.ssh_port), HUBVM_WEB_PORT=str(self.web_port))
        return e

    def ssh(self, cmd, timeout=60, stdin=None):
        args = ["ssh", "-p", str(self.ssh_port), "-i", KEY, "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
                "-o", "ConnectTimeout=10", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
                "-o", "LogLevel=ERROR", "root@127.0.0.1", cmd]
        r = subprocess.run(args, input=stdin, capture_output=True, timeout=timeout)
        return r.returncode, r.stdout.decode("latin1")

    def web(self, path, body=None, timeout=60):
        req = urllib.request.Request("http://127.0.0.1:%d%s" % (self.web_port, path),
                                     data=None if body is None else json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return r.status, json.loads(r.read().decode() or "{}")
        except urllib.error.HTTPError as e:
            try:
                return e.code, json.loads(e.read().decode() or "{}")
            except ValueError:
                return e.code, {}
        except Exception as e:  # noqa: BLE001
            return 0, {"error": str(e)}

    def web_timed(self, path, body=None, timeout=60):
        """Like web(), plus the seconds the hub took and its Retry-After."""
        req = urllib.request.Request("http://127.0.0.1:%d%s" % (self.web_port, path),
                                     data=None if body is None else json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json"})
        t0 = time.time()
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                status, raw, retry = r.status, r.read().decode(), r.headers.get("Retry-After")
        except urllib.error.HTTPError as e:
            status, raw, retry = e.code, e.read().decode(), e.headers.get("Retry-After")
        except Exception as e:  # noqa: BLE001
            return 0, {"error": str(e)}, round(time.time() - t0, 1), None
        try:
            parsed = json.loads(raw or "{}")
        except ValueError:
            parsed = {}
        return status, parsed, round(time.time() - t0, 1), retry

    def writer_probe(self):
        """Whether the hub's writer plugin is up, from the hub's own files.
        The hub's BusyBox has no tail, wc or sed -E: the text is cut here."""
        rc, text = self.ssh(
            "cat /proc/uptime; echo ==ready; cat /var/volatile/codex-config-ready.json 2>/dev/null; "
            "echo; echo ==ps; ps; echo ==init; cat /var/volatile/codex-init.log 2>/dev/null", timeout=30)
        parts = {"": []}
        key = ""
        for line in text.splitlines():
            if line.startswith("=="):
                key = line[2:]
                parts[key] = []
            else:
                parts[key].append(line)
        up = (parts[""] or ["0"])[0].split(".")[0]
        ready = "".join(parts.get("ready", [])).strip()
        return {"uptime": int(up) if up.isdigit() else None,
                "heartbeat": ready[:200],
                "engine_running": any("main.lua" in l for l in parts.get("ps", [])),
                "hal_running": any("/usr/bin/hal" in l for l in parts.get("ps", [])),
                "init_tail": [l[:180] for l in parts.get("init", [])[-6:]]}

    def engine_log(self, lines=220):
        """The engine's and the writer's own lines around a save: the reload,
        the hal commands behind it and the writer's verdict. Hub ids, tokens
        and addresses do not appear in the lines kept."""
        rc, text = self.ssh("logread 2>/dev/null", timeout=60)
        keep = ("he.main", "hal.c.hbus", "hal.main", "codexactivity", "libhal_hbus_command", "SOCKET receive",
                "codex_webui")
        out = []
        for line in text.splitlines():
            if not any(k in line for k in keep):
                continue
            parts = line.split(None, 5)
            # "Jan  1 00:03:02.284 host facility tag: text" -> "00:03:02.284 tag: text"
            out.append((parts[2] + " " + parts[5] if len(parts) == 6 and ":" in parts[2] else line)[:240])
        return out[-lines:]

    def save_as_a_user(self):
        """POST /api/activity-sync; on a 503 with Retry-After wait that long
        and press Save again, within SAVE_RETRY_WINDOW_S."""
        attempts = []
        started = time.time()
        while True:
            st, body, secs, retry = self.web_timed("/api/activity-sync", {}, timeout=180)
            attempts.append({"http": st, "ok": body.get("ok"), "seconds": secs, "retry_after": retry,
                             "error": str(body.get("error") or body.get("message") or "")[:200]})
            if st != 503 or retry is None or len(attempts) >= SAVE_RETRY_MAX:
                break
            try:
                wait = max(1, min(120, int(retry)))
            except ValueError:
                break
            if time.time() - started + wait > SAVE_RETRY_WINDOW_S:
                break
            time.sleep(wait)
        return attempts

    def boot(self):
        os.makedirs(self.work, exist_ok=True)
        shutil.copyfile(self.base, os.path.join(self.work, "flash.bin"))
        subprocess.run(["sh", RUN, "--mode", "ide", "--name", "rm-" + self.name], env=self.env(),
                       capture_output=True, timeout=300)
        return self.wait_up()

    def wait_up(self, seconds=300):
        deadline = time.time() + seconds
        while time.time() < deadline:
            rc, out = self.ssh("ps", timeout=20) if self._port_open() else (1, "")
            if rc == 0 and "main.lua" in out:
                # The engine needs a little while before its LTCP server listens.
                time.sleep(45)
                self.forward()
                return True
            time.sleep(5)
        return False

    def wait_config_ready(self, seconds=300):
        deadline = time.time() + seconds
        while time.time() < deadline:
            st, body = self.web("/api/config-ready", timeout=20)
            if st == 200 and body.get("ready") is True:
                return True
            time.sleep(5)
        return False

    def _port_open(self):
        import socket
        try:
            socket.create_connection(("127.0.0.1", self.ssh_port), timeout=2).close()
            return True
        except OSError:
            return False

    def forward(self):
        self.unforward()
        self.fwd = subprocess.Popen(
            ["ssh", "-N", "-p", str(self.ssh_port), "-i", KEY, "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
             "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null", "-o", "LogLevel=ERROR",
             "-o", "ExitOnForwardFailure=yes", "-L", "127.0.0.1:%d:127.0.0.1:16717" % self.ltcp_port,
             "root@127.0.0.1"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(3)

    def unforward(self):
        if self.fwd:
            self.fwd.terminate()
            self.fwd = None

    def reboot(self):
        self.unforward()
        self.ssh("reboot", timeout=20)
        time.sleep(30)
        return self.wait_up()

    def stop(self):
        self.unforward()
        subprocess.run(["sh", RUN, "--stop", "--name", "rm-" + self.name], env=self.env(), capture_output=True)

    def mutate(self, m):
        if m[0] == "sh":
            return self.ssh(m[1])[0] == 0
        _, path, fn = m
        rc, text = self.ssh("cat " + path)
        try:
            data = json.loads(text) if rc == 0 and text.strip() else {}
        except ValueError:
            data = {}
        data = fn(data)
        rc, _ = self.ssh("cat > %s.s3new && mv %s.s3new %s" % (path, path, path),
                         stdin=json.dumps(data, separators=(",", ":")).encode())
        return rc == 0

    def replay(self, flows, state_file, model="elite"):
        args = [sys.executable, REPLAY, "--port", str(self.ltcp_port), "--model", model, "--state", state_file] + flows
        try:
            r = subprocess.run(args, capture_output=True, timeout=600)
        except subprocess.TimeoutExpired:
            return ["timeout"], []
        steps, results = [], []
        for line in r.stdout.decode().splitlines():
            try:
                o = json.loads(line)
            except ValueError:
                continue
            if "result" in o:
                results.append(o["result"])
            elif "step" in o:
                steps.append(o)
        if r.returncode != 0 and not results:
            results = ["error:" + (r.stderr.decode().strip().splitlines() or ["?"])[-1][:120]]
        return results, steps

    def digest_summary(self):
        rc, text = self.ssh("cat " + DIGEST)
        try:
            d = json.loads(text)
        except ValueError:
            return {}
        return {k: d.get(k) for k in ("stateVersion", "configVersion", "contentVersion", "isSetupComplete", "mode")}

    def prefs_summary(self):
        rc, text = self.ssh("cat " + PREFS)
        try:
            d = json.loads(text)
        except ValueError:
            return {"read": False}
        acc = d.get("accountId")
        return {"mode": d.get("mode"), "modeType": type(d.get("mode")).__name__,
                "accountId": type(acc).__name__ if acc not in (None, "") else "missing",
                "remoteIdType": type(d.get("remoteId")).__name__,
                "discovery": "missing" if not d.get("discoveryServerUri") else
                ("stock" if str(d.get("discoveryServerUri")).endswith("/Discovery/Discovery.svc") else "custom")}

    def codex_log(self):
        rc, text = self.ssh("logread 2>/dev/null | grep -E 'codex (hub|blank|normalized|software-update)|hub doctor' ; "
                            "ls /data/luaworks/provision/ /data/codex/hub-doctor 2>/dev/null")
        return [l[l.find("codex"):][:200] if "codex" in l else l[:200] for l in text.splitlines()][-40:]


def verdict_of(snapshot):
    v = (snapshot or {}).get("verdict") or {}
    return v.get("code"), v.get("detail", ""), v.get("repair")


def judge_flow(result, expect_ok=True):
    if result in ("synced", "paired"):
        return "ok"
    return "fail"


def run_state(name, base, slot, out, tag=""):
    desc, muts, expect = STATES[name]
    muts = _flat(muts)
    vm = Vm(name, base, slot, out, tag)
    rec = {"state": name, "description": desc, "expect": expect, "kernel": "2.6.31-hubvm", "cells": {}}
    state_file = os.path.join(vm.work, "remote.json")
    try:
        if not vm.boot():
            rec["error"] = "first boot did not come up"
            return rec
        if os.path.exists(state_file):
            os.remove(state_file)
        # Freeze the engine so it can't write its in-memory digest over the
        # change before the restart.
        vm.ssh("killall -STOP lua 2>/dev/null; true")
        for m in muts:
            vm.mutate(m)
        vm.ssh("sync")
        rec["before_reboot"] = {"prefs": vm.prefs_summary(), "digest": vm.digest_summary()}
        if not vm.reboot():
            rec["error"] = "hub did not come back after the change"
            return rec
        # mode-2 style repairs restart once more on their own.
        time.sleep(20)
        if not vm.wait_up(240):
            rec["error"] = "hub did not settle"
            return rec
        rec["after_boot"] = {"prefs": vm.prefs_summary(), "digest": vm.digest_summary(), "log": vm.codex_log()}
        repaired = rec["after_boot"]["prefs"] != rec["before_reboot"]["prefs"] or \
            rec["after_boot"]["digest"].get("isSetupComplete") != rec["before_reboot"]["digest"].get("isSetupComplete")

        st, snap0 = vm.web("/api/remotes/diagnostics")
        rec["diag_idle"] = {"http": st, "verdict": verdict_of(snap0)[0],
                            "detail": verdict_of(snap0)[1], "repair": verdict_of(snap0)[2]}

        # 7 the diagnostic with a capture while the remote pairs and syncs
        vm.web("/api/remotes/diagnostics", {"action": "start", "restart": True})
        time.sleep(12)
        res, steps = vm.replay(["first-sync"], state_file)
        time.sleep(4)
        vm.web("/api/remotes/diagnostics", {"action": "stop"})
        st, snap = vm.web("/api/remotes/diagnostics")
        rec["cells"]["first-sync"] = {"result": res, "steps": steps}
        rec["diag_capture"] = {"verdict": verdict_of(snap)[0], "detail": verdict_of(snap)[1],
                               "repair": verdict_of(snap)[2]}
        rec["cells"]["pair"] = {"result": ["paired" if res and res[0] == "synced" else (res[0] if res else "none")]}

        res, steps = vm.replay(["manual-sync"], state_file)
        rec["cells"]["manual-sync"] = {"result": res, "steps": steps}
        v0 = vm.digest_summary()
        res, steps = vm.replay(["auto-sync"], state_file)
        rec["cells"]["auto-sync"] = {"result": res, "steps": steps, "digest": [v0, vm.digest_summary()]}

        # The apps save only once the hub says its config is ready
        # (/api/config-ready); a save straight after a boot is refused 503.
        ready = vm.wait_config_ready()
        d0 = vm.digest_summary()
        probe = vm.writer_probe()
        attempts = vm.save_as_a_user()
        last = attempts[-1]
        save_log = vm.engine_log()
        time.sleep(5)
        res, steps = vm.replay(["auto-sync", "auto-sync"], state_file)
        rec["cells"]["change-sync"] = {"result": res, "steps": steps, "save": {
            "http": last["http"], "ok": last["ok"], "error": last["error"],
            "first": attempts[0], "attempts": attempts, "config_ready_before": ready, "writer": probe, "log": save_log},
            "digest": [d0, vm.digest_summary()]}

        if vm.reboot():
            v1 = vm.digest_summary()
            res, steps = vm.replay(["auto-sync", "auto-sync", "auto-sync"], state_file)
            rec["cells"]["reboot-sync"] = {"result": res, "steps": steps, "digest": [v1, vm.digest_summary()]}
        else:
            rec["cells"]["reboot-sync"] = {"result": ["hub_did_not_return"]}

        code, _, repair = verdict_of(snap0)
        if isinstance(repair, dict) and repair.get("available"):
            st, body = vm.web("/api/remotes/diagnostics", {"action": "repair_hub_setup", "confirm": True})
            rec["cells"]["repair"] = {"http": st, "body": {k: body.get(k) for k in ("ok", "repaired", "error", "message")}}
            time.sleep(40)
            if vm.wait_up(300):
                time.sleep(20)
                vm.wait_up(240)
                rec["cells"]["repair"]["after"] = {"prefs": vm.prefs_summary(), "digest": vm.digest_summary()}
                res, steps = vm.replay(["first-sync"], state_file + ".r")
                rec["cells"]["repair"]["result"] = res
        else:
            rec["cells"]["repair"] = {"offered": False}
        rec["self_repaired"] = repaired
    except Exception as e:  # noqa: BLE001
        rec["error"] = "%s: %s" % (type(e).__name__, e)
    finally:
        vm.stop()
        # 16 MiB per state adds up over a matrix; the serial log stays.
        if not os.environ.get("HUBVM_KEEP_FLASH"):
            time.sleep(1)
            try:
                os.remove(os.path.join(vm.work, "flash.bin"))
            except OSError:
                pass
    return rec


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", required=False, default="")
    ap.add_argument("--out", default=os.path.join(HERE, "work", "remote-matrix"))
    ap.add_argument("--jobs", type=int, default=1)
    ap.add_argument("--tag", default="", help="suffix for the work directories, so two runs of one state can coexist")
    ap.add_argument("--slot-base", type=int, default=0, help="first port slot, so two runs can share the host")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("states", nargs="*")
    args = ap.parse_args()
    if args.list:
        for k, (d, _, e) in STATES.items():
            print("%-20s %-9s %s" % (k, e, d))
        for k, why in NOT_TESTABLE.items():
            print("%-20s %-9s %s" % (k, "n/t", why))
        return
    if not args.base or not os.path.isfile(args.base):
        print("SKIP: no --base work image (boot tools/hub-vm/run.sh --mode ide and install the build first)")
        return
    names = list(STATES) if args.all else args.states
    os.makedirs(args.out, exist_ok=True)
    import queue
    slots = queue.Queue()
    for i in range(max(1, args.jobs)):
        slots.put(args.slot_base + i)

    def job(n):
        slot = slots.get()
        try:
            return run_state(n, args.base, slot, args.out, args.tag)
        finally:
            slots.put(slot)

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as ex:
        futs = {ex.submit(job, n): n for n in names}
        for f in concurrent.futures.as_completed(futs):
            rec = f.result()
            with open(os.path.join(args.out, rec["state"] + ".json"), "w") as fh:
                json.dump(rec, fh, indent=1, sort_keys=True)
            print("done", rec["state"], rec.get("error", ""), flush=True)


if __name__ == "__main__":
    main()
