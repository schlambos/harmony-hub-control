#!/usr/bin/env python3
"""The Fire TV plugin worker's behaviour, against a fake ADB server + fake helper.

Covers: first pairing shows the TV prompt (and the Android pubkey's rr is right),
the second connection authenticates by signature alone; the jar is pushed only
when its hash differs and relaunched when the helper dies (a TV reboot);
KEY / DOWN / UP / STATE; unknown (garbage) and err replies; timeouts; settings
and unpair.

    python3 tools/firetv/worker_test.py --worker /path/to/firetv_worker
"""
from __future__ import annotations

import argparse
import os
import socket
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(1, os.path.dirname(os.path.dirname(HERE)))
from fake_adb import FakeFireTV  # noqa: E402
from tools.plugins.testkit.worker_hub import HubError, WorkerHub  # noqa: E402

FAILED: list[str] = []
PASSED = 0


def check(name: str, ok: bool, detail: str = "") -> None:
    global PASSED
    if ok:
        PASSED += 1
        print(f"ok   {name}")
    else:
        FAILED.append(name)
        print(f"FAIL {name} {detail}")


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def wait_until(fn, timeout=30.0, what="condition"):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            last = fn()
            if last:
                return last
        except (HubError, OSError, KeyError, IndexError):
            pass
        time.sleep(0.1)
    raise AssertionError(f"timed out waiting for {what} (last={last!r})")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker", required=True)
    args = ap.parse_args()
    worker = os.path.abspath(args.worker)
    tmp = tempfile.mkdtemp(prefix="firetv-worker-")
    adb_port, helper_port = free_port(), free_port()
    fake = FakeFireTV(adb_port, helper_port)
    fake.start()
    hub = WorkerHub(worker, os.path.join(tmp, "vault"),
                    log_path=os.path.join(tmp, "worker.log"),
                    adb_port=adb_port, helper_port=helper_port)
    tv_id = None
    try:
        hub.start()
        check("worker healthy with an empty vault", hub.ready)

        # -- pairing: prompt first, acceptance second -------------------------------
        r = hub.request("pair.start", {"host": "127.0.0.1", "name": "Den Fire TV"})
        check("pair.start accepted", "result" in r, str(r))
        wait_until(lambda: fake.has("prompt"), 30, "the TV prompt")
        check("the Android pubkey's rr is 2^4096 mod n",
              any(e.get("rr_ok") for e in fake.events if e.get("event") == "prompt"))
        r = hub.request("pair.status", {})
        check("pairing waits at the prompt", r.get("result", {}).get("state") == "checking", str(r))
        check("no jar pushed before acceptance", fake.count("sync_send") == 0)

        fake.accept_prompt()
        r = wait_until(lambda: (lambda rr: rr if rr.get("result", {}).get("state") == "paired" else None)(
            hub.request("pair.status", {})), 60, "pairing to finish")
        tv_id = r["result"]["tvId"]
        check("device created as firetv<hex>", tv_id.startswith("firetv") and len(tv_id) == 14, tv_id)
        check("jar pushed exactly once", fake.count("sync_send") == 1, str(fake.events))
        jar = fake.jars.get("/data/local/tmp/inject.jar", b"")
        import hashlib
        expect = hashlib.sha256(open(os.path.join(HERE, "..", "..", "third_party", "firetv-inject", "inject.jar"), "rb").read()).hexdigest()
        check("pushed jar is the pinned upstream jar", hashlib.sha256(jar).hexdigest() == expect)
        check("helper launched over ADB", fake.count("launch") >= 1)
        check("adb key + pubkey + tv list in the vault",
              hub.vault_bytes("adb.key.der") is not None and hub.vault_bytes("adb.pub") is not None
              and tv_id in (hub.vault_text("tvs.tsv") or ""))

        # -- keys ----------------------------------------------------------------------
        def send(cmd, phase="fire"):
            return hub.request("send", {"deviceId": tv_id, "commandId": cmd, "phase": phase,
                                        "deadlineMs": 1500, "configuration": {"typeId": "tv", "values": {}}})
        send("directionup")
        wait_until(lambda: ("KEY", 19) in fake.keys, 10, "KEY 19")
        send("directiondown", "press")
        wait_until(lambda: ("DOWN", 20) in fake.keys, 10, "DOWN 20")
        send("directiondown", "release")
        wait_until(lambda: ("UP", 20) in fake.keys, 10, "UP 20")
        send("PowerOn")
        wait_until(lambda: ("KEY", 26) in fake.keys, 10, "KEY 26 (PowerOn alias)")
        check("KEY via fire, DOWN/UP via press/release, Harmony alias works", True)

        r = hub.request("state.get", {"deviceId": tv_id})
        st = r.get("result", {})
        check("STATE awake reports on", st.get("power") == "on" and st.get("on") is True, str(st))
        fake.awake = False
        wait_until(lambda: hub.request("state.get", {"deviceId": tv_id})["result"].get("power") == "standby",
                   20, "standby after STATE asleep")
        check("STATE asleep reports standby", True)
        fake.awake = True
        send("poweroff")
        wait_until(lambda: ("KEY", 223) in fake.keys, 10, "KEY 223 (sleep)")
        check("poweroff sends the sleep key", True)

        # -- second connection: signature only, no new prompt ---------------------------
        prompts = fake.count("prompt")
        hub.restart()
        check("worker healthy after restart (vault persisted)", hub.ready)
        send("home")
        wait_until(lambda: ("KEY", 3) in fake.keys, 15, "KEY 3 after restart")
        # The restart's proof: the (dead-port) helper needed no ADB relaunch because
        # it was still running; kill it and restart the worker to force the ADB path.
        fake.kill_helper()
        hub.restart()
        before_launch = fake.count("launch")
        before_push = fake.count("sync_send")
        send("select")
        wait_until(lambda: fake.keys.count(("KEY", 23)) >= 1, 20, "KEY 23 after relaunch")
        check("helper relaunched over ADB after a refused :16999", fake.count("launch") > before_launch)
        check("jar NOT re-pushed when its hash matches", fake.count("sync_send") == before_push,
              f"pushes {before_push}->{fake.count('sync_send')}")
        check("no second prompt was shown", fake.count("prompt") == prompts)
        check("second connection authenticated by signature",
              any(e.get("event") == "signature" and e.get("ok") for e in fake.events))

        # -- jar pushed again when its hash differs --------------------------------------
        fake.tamper_jar()
        fake.kill_helper()
        hub.restart()
        before_push = fake.count("sync_send")
        send("back")
        wait_until(lambda: ("KEY", 4) in fake.keys, 20, "KEY 4 after tamper relaunch")
        check("jar re-pushed when its hash differs", fake.count("sync_send") == before_push + 1)

        # -- unknown / err replies ----------------------------------------------------------
        def tv_error():
            return hub.request("state.get", {"deviceId": tv_id})["result"].get("error", "")
        fake.helper_mode = "garbage"
        keys_before = len(fake.keys)
        send("menu")
        wait_until(lambda: "banana" in tv_error(), 20, "garbage reply surfaced")
        check("unknown helper reply fails the command with a clear error", True)
        fake.helper_mode = "err"
        send("search")
        wait_until(lambda: "'err'" in tv_error(), 20, "err reply surfaced")
        check("err helper reply fails the command", True)
        fake.helper_mode = "ok"

        # -- timeouts ------------------------------------------------------------------------
        fake.helper_mode = "hang"
        send("settings")
        wait_until(lambda: "didn't answer" in tv_error(), 25, "timeout surfaced")
        check("a hanging helper times out and the worker stays alive", hub.alive() and hub.ready)
        fake.helper_mode = "ok"

        # -- settings + unpair ------------------------------------------------------------------
        r = hub.request("settings.get", {"deviceId": tv_id})
        check("settings.get returns host/name", r["result"]["values"]["host"] == "127.0.0.1", str(r))
        r = hub.request("settings.validate", {"host": "999.1.1.1"})
        check("settings.validate refuses a bad IP", "error" in r, str(r))
        r = hub.request("settings.apply", {"deviceId": tv_id, "revision": r["result"]["revision"] if "result" in r else 1, "name": "Cinema Fire TV"})
        check("rename applies", "result" in r, str(r))
        wait_until(lambda: "Cinema Fire TV" in (hub.vault_text("tvs.tsv") or ""), 10, "rename in vault")
        check("rename saved to the vault", True)

        # -- MAC address ---------------------------------------------------------------------
        for mac in ("00:11:22:33:44:55", "AA-BB-CC-DD-EE-FF", "001122334455"):
            r = hub.request("settings.validate", {"mac": mac})
            check(f"settings.validate accepts MAC {mac}", "result" in r, str(r))
        for mac in ("00:11:22:33:44", "00:11:22:33:44:5g", "00:00:00:00:00:00", "ff:ff:ff:ff:ff:ff"):
            r = hub.request("settings.validate", {"mac": mac})
            check(f"settings.validate refuses MAC {mac}", "error" in r, str(r))
        rev = hub.request("settings.get", {"deviceId": tv_id})["result"]["revision"]
        r = hub.request("settings.apply", {"deviceId": tv_id, "revision": rev, "mac": "AA-BB-CC-DD-EE-FF"})
        check("MAC applies", "result" in r, str(r))
        wait_until(lambda: "\taa:bb:cc:dd:ee:ff\t" in (hub.vault_text("tvs.tsv") or ""), 10, "MAC in vault")
        check("MAC saved normalized and lower case", True)

        # -- offline TV: health stays fast, PowerOn wakes it, no ADB attempt -----------------
        fake.offline = True
        health_ms: list[float] = []
        orig_request = hub.request

        def timed_request(method, params, timeout=None):
            t0 = time.monotonic()
            try:
                return orig_request(method, params, timeout)
            finally:
                if method == "health":
                    health_ms.append((time.monotonic() - t0) * 1000)
        hub.request = timed_request
        hub.restart()
        time.sleep(17)  # past the first STATE poll and the next one 15 s later
        for cmd in ("PowerOn", "directionup", "select"):
            send(cmd)
            time.sleep(1)
        time.sleep(2)
        hub.request = orig_request
        check("worker stays alive with the TV offline", hub.alive() and hub.ready)
        worst = max(health_ms) if health_ms else -1
        check("every health reply under 450 ms with the TV offline", 0 <= worst < 450,
              f"worst {worst:.0f} ms over {len(health_ms)} replies")
        check("PowerOn to the offline TV sends Wake-on-LAN to the saved MAC", "aa:bb:cc:dd:ee:ff" in [m.lower() for m in hub.wol],
              str(hub.wol))
        check("no ADB relaunch tried against the offline TV", not tv_error().startswith("ADB"), tv_error())
        fake.offline = False

        r = hub.request("unpair", {"deviceId": tv_id})
        check("unpair replies", "result" in r, str(r))
        wait_until(lambda: tv_id not in (hub.vault_text("tvs.tsv") or ""), 10, "unpair in vault")
        r = hub.request("state.get", {"deviceId": tv_id})
        check("state.get after unpair is invalid", "error" in r, str(r))
        check("unknown command is invalid",
              "error" in hub.request("send", {"deviceId": tv_id, "commandId": "volumeup", "phase": "fire",
                                              "deadlineMs": 1500, "configuration": {}}))
    except Exception as exc:  # noqa: BLE001
        check(f"scenario completed ({exc!r})", False)
        try:
            with open(os.path.join(tmp, "worker.log")) as f:
                print("--- worker log tail ---")
                print("".join(f.readlines()[-40:]))
        except OSError:
            pass
    finally:
        try:
            hub.stop()
        except Exception:
            pass
        fake.stop()
    print(f"\n{PASSED} passed, {len(FAILED)} failed")
    if FAILED:
        print("failed:", ", ".join(FAILED))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
