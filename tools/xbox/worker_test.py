#!/usr/bin/env python3
"""The Xbox plugin worker's behaviour, against a fake console (UDP horizon).

Covers: discovery finds the console and reads its Live ID out of the
certificate; pairing a reachable console (and failing plainly for a silent
one); malformed replies are ignored; status awake/asleep from discovery
answers; Power On packets carry the Live ID and wake a sleeping console;
Power Off refuses plainly and sends nothing; settings, vault failures,
restart persistence and unpair.

    python3 tools/xbox/worker_test.py --worker /path/to/xbox_worker
"""
from __future__ import annotations

import argparse
import os
import socket
import struct
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(1, os.path.dirname(os.path.dirname(HERE)))
from fake_xbox import LIVEID, FakeXbox, poweron_liveid  # noqa: E402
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
    tmp = tempfile.mkdtemp(prefix="xbox-worker-")
    port = free_port()
    fake = FakeXbox(port)
    fake.start()
    hub = WorkerHub(worker, os.path.join(tmp, "vault"), log_path=os.path.join(tmp, "worker.log"),
                    udp_port=port, vault_key="consoles.tsv")
    console_id = None
    try:
        # A corrupt vault record must not stop the worker.
        os.makedirs(os.path.join(tmp, "vault"), exist_ok=True)
        with open(os.path.join(tmp, "vault", "consoles.tsv"), "w") as f:
            f.write("junk line without tabs\nxboxzz\t999.1.1.1\n")
        hub.start()
        check("worker healthy with a corrupt vault", hub.ready)
        st = hub.request("state.get", {})["result"]
        check("corrupt vault yields no consoles (short lines skipped)", st["consoles"] == [], str(st))
        hub.stop()
        os.unlink(os.path.join(tmp, "vault", "consoles.tsv"))
        hub.start()
        check("worker healthy with an empty vault", hub.ready)

        def send(cmd, phase="fire", dev=None):
            return hub.request("send", {"deviceId": dev or console_id, "commandId": cmd, "phase": phase,
                                        "deadlineMs": 1500, "configuration": {"typeId": "console", "values": {}}})

        def repoll():
            # Re-applying the same address re-runs the status poll right away
            # instead of waiting out the 15 s poll interval.
            r = hub.request("settings.get", {"deviceId": console_id})["result"]
            return hub.request("settings.apply", {"deviceId": console_id, "revision": r["revision"],
                                                  "host": r["values"]["host"]})

        def power():
            return hub.request("state.get", {"deviceId": console_id})["result"].get("power")

        # -- discovery: finds the awake console, Live ID from the certificate ----------
        r = hub.request("discover.start", {})
        check("discover.start begins a search", r.get("result", {}).get("searching") is True, str(r))
        found = wait_until(lambda: (lambda rr: rr["result"]["found"]
                                    if not rr["result"]["searching"] else None)(
            hub.request("discover.status", {})), 15, "discovery to finish")
        hit = [f for f in found if f.get("liveId") == LIVEID]
        check("discovery finds the fake console with its Live ID", len(hit) == 1 and hit[0]["name"] == "Living Room Xbox",
              str(found))
        check("discovery packets reached the fake", fake.discovery_requests >= 1)

        # -- pairing a silent console fails plainly --------------------------------------
        fake.awake = False
        r = hub.request("pair.start", {"host": "127.0.0.1", "name": "Sleepy Xbox"})
        check("pair.start accepted for a silent console", "result" in r, str(r))
        r = wait_until(lambda: (lambda rr: rr["result"] if rr["result"]["state"] == "failed" else None)(
            hub.request("pair.status", {})), 15, "pairing to fail")
        check("silent console fails pairing with a plain message", "turn" in r["error"].lower()
              and "on" in r["error"].lower(), str(r))

        # -- pairing the awake console ------------------------------------------------------
        fake.awake = True
        r = hub.request("pair.start", {"host": "127.0.0.1"})
        check("pair.start accepted", "result" in r, str(r))
        r = wait_until(lambda: (lambda rr: rr["result"] if rr["result"]["state"] == "paired" else None)(
            hub.request("pair.status", {})), 15, "pairing to finish")
        console_id = r["consoleId"]
        check("device created as xbox<8 hex>", console_id.startswith("xbox") and len(console_id) == 12, console_id)
        vault = hub.vault_text() or ""
        check("Live ID and address in the vault", LIVEID in vault and "127.0.0.1" in vault, vault)
        check("discovered name kept", "Living Room Xbox" in vault, vault)
        check("state awake reports on", power() == "on", str(hub.request("state.get", {"deviceId": console_id})))

        # -- malformed replies are ignored, not fatal ----------------------------------------
        fake.garbage = True
        repoll()
        wait_until(lambda: power() == "standby", 15, "standby after garbage replies")
        check("garbage discovery replies read as asleep, worker alive", hub.alive() and hub.ready)
        fake.garbage = False

        # -- Power On wakes a sleeping console ------------------------------------------------
        fake.awake = False
        check("fake is asleep", not fake.awake)
        before = len(fake.poweron_packets)
        r = send("poweron")
        check("poweron queued", "result" in r, str(r))
        wait_until(lambda: fake.awake and len(fake.poweron_packets) > before, 10, "wake-up packets")
        time.sleep(0.7)  # let the remaining spaced tries go out
        packets = fake.poweron_packets[before:]
        check("wake packets carry DD02 + version 0 + the Live ID",
              all(p[0:2] == b"\xdd\x02" and p[4:6] == b"\x00\x00" and poweron_liveid(p) == LIVEID
                  for p in packets), str(packets))
        check("wake packets sent several times", len(packets) >= 2, f"{len(packets)} packets")
        repoll()
        wait_until(lambda: power() == "on", 15, "awake again after wake")
        check("status on again after Power On", True)

        # -- Power Off over the network: plainly unavailable, nothing sent ----------------------
        before = len(fake.poweron_packets)
        r = send("poweroff")
        err = r.get("error", {})
        check("poweroff refuses as unavailable", err.get("code") == "unavailable", str(r))
        check("poweroff message points at IR", "IR" in err.get("message", ""), str(r))
        time.sleep(0.4)
        check("poweroff sent no packets", len(fake.poweron_packets) == before)

        # -- already-on console: Power On succeeds without packets --------------------------------
        before = len(fake.poweron_packets)
        r = send("PowerOn")  # Harmony-style alias, console known awake
        check("PowerOn alias accepted while awake", "result" in r, str(r))
        time.sleep(0.4)
        check("no wake packets to an awake console", len(fake.poweron_packets) == before)
        r = send("poweron", phase="release")
        check("release phase is a harmless no-op", "result" in r, str(r))
        r = send("volumeup")
        check("unknown command is invalid", r.get("error", {}).get("code") == "invalid", str(r))

        # -- settings ------------------------------------------------------------------------------
        r = hub.request("settings.get", {"deviceId": console_id})
        rev = r["result"]["revision"]
        check("settings.get returns host/name", r["result"]["values"]["host"] == "127.0.0.1", str(r))
        r = hub.request("settings.validate", {"host": "999.1.1.1"})
        check("settings.validate refuses a bad IP", "error" in r, str(r))
        r = hub.request("settings.apply", {"deviceId": console_id, "revision": rev + 9, "name": "Nope"})
        check("stale revision conflicts", r.get("error", {}).get("code") == "conflict", str(r))
        r = hub.request("settings.apply", {"deviceId": console_id, "revision": rev, "name": "Cinema Xbox"})
        check("rename applies", "result" in r, str(r))
        wait_until(lambda: "Cinema Xbox" in (hub.vault_text() or ""), 10, "rename in vault")
        check("rename saved to the vault", True)

        # -- a failing vault surfaces as a failed save ----------------------------------------------
        hub.fail_vault_set = 3
        r = hub.request("settings.apply", {"deviceId": console_id, "name": "Lost Xbox"}, timeout=20)
        check("exhausted vault retries fail the save plainly", r.get("error", {}).get("code") == "failed", str(r))

        # -- restart: the console comes back from the vault, still wakeable ----------------------------
        hub.restart()
        check("worker healthy after restart (vault persisted)", hub.ready)
        fake.awake = False
        repoll()
        wait_until(lambda: power() == "standby", 15, "standby after restart")
        before = len(fake.poweron_packets)
        send("poweron")
        wait_until(lambda: fake.awake and len(fake.poweron_packets) > before, 10, "wake after restart")
        check("wake works after restart without re-pairing", True)

        # -- unpair -----------------------------------------------------------------------------------
        r = hub.request("unpair", {"deviceId": console_id})
        check("unpair replies", "result" in r, str(r))
        wait_until(lambda: console_id not in (hub.vault_text() or ""), 10, "unpair in vault")
        r = hub.request("state.get", {"deviceId": console_id})
        check("state.get after unpair is invalid", "error" in r, str(r))
        r = hub.request("unpair", {"deviceId": console_id})
        check("second unpair is idempotent", "result" in r, str(r))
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
