#!/usr/bin/env python3
"""The Enigma2 plugin worker's behaviour, against a fake OpenWebif server.

Covers: pairing by connection test (powerstate read), presses and long
presses (fire/press/hold/release), every power state, mute via the volume
endpoint, Basic Auth success and 401, HTTPS with a self-signed cert,
malformed powerstate replies, timeouts and unreachable boxes, settings
(including the password vault record) and unpair.

    python3 tools/enigma2/worker_test.py --worker /path/to/enigma2_worker
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from fake_openwebif import FakeOpenWebif  # noqa: E402
from worker_hub import HubError, WorkerHub  # noqa: E402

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


def wait_until(fn, timeout=20.0, what="condition"):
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


def pair_state(hub, want):
    def probe():
        r = hub.request("pair.status", {})
        st = r.get("result", {})
        return st if st.get("state") == want else None
    return wait_until(probe, 20, f"pair state {want}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker", required=True)
    args = ap.parse_args()
    worker = os.path.abspath(args.worker)
    tmp = tempfile.mkdtemp(prefix="enigma2-worker-")

    fake = FakeOpenWebif()
    fake.start()
    hub = WorkerHub(worker, os.path.join(tmp, "vault"),
                    log_path=os.path.join(tmp, "worker.log"),
                    extra_args=["--timeout-ms", "1200"])
    box_id = None
    try:
        hub.start()
        check("worker healthy with an empty vault", hub.ready)

        # -- pairing: connection test reads the power state -------------------------
        fake.clear()
        r = hub.request("pair.start", {"host": "127.0.0.1", "port": fake.port, "https": False,
                                       "name": "Living room"})
        check("pair.start accepted", "result" in r, str(r))
        st = pair_state(hub, "paired")
        box_id = st.get("boxId", "")
        check("device created as enigma2<hex>", box_id.startswith("enigma2") and len(box_id) == 15, str(st))
        check("pairing tested the power state", fake.has("/api/powerstate"))
        check("box + no password needed in the vault", box_id in (hub.vault_text("boxes.tsv") or ""))
        r = hub.request("state.get", {"deviceId": box_id})
        s = r.get("result", {})
        check("state on after pairing (instandby=false)",
              s.get("power") == "on" and s.get("on") is True and s.get("connected") is True, str(s))

        def send(cmd, phase="fire"):
            return hub.request("send", {"deviceId": box_id, "commandId": cmd, "phase": phase,
                                        "deadlineMs": 1500,
                                        "configuration": {"typeId": "receiver", "values": {}}})

        def err():
            return hub.request("state.get", {"deviceId": box_id})["result"].get("error", "")

        # -- presses and holds --------------------------------------------------------
        fake.clear()
        check("send directionup queued", "result" in send("directionup"))
        wait_until(lambda: fake.has("/api/remotecontrol?command=103"), 10, "KEY_UP 103")
        send("volumeup", "press")
        wait_until(lambda: fake.has("/api/remotecontrol?command=115"), 10, "press 115")
        send("volumeup", "hold")
        wait_until(lambda: fake.has("/api/remotecontrol?command=115&type=long"), 10, "long 115")
        check("hold is &type=long, press is not",
              fake.count("/api/remotecontrol?command=115") == 1 and
              fake.count("/api/remotecontrol?command=115&type=long") == 1, str(fake.paths()))
        before = len(fake.paths())
        send("volumeup", "release")
        time.sleep(0.8)
        check("release sends nothing (no key-up exists)", len(fake.paths()) == before, str(fake.paths()))
        send("DirectionUp")
        wait_until(lambda: fake.count("/api/remotecontrol?command=103") >= 2, 10, "Harmony alias")
        send("number3")
        wait_until(lambda: fake.has("/api/remotecontrol?command=4"), 10, "number 3 = 4")
        send("lettera")
        wait_until(lambda: fake.has("/api/remotecontrol?command=30"), 10, "letter a = 30")
        send("KEY_OK")
        wait_until(lambda: fake.has("/api/remotecontrol?command=352"), 10, "KEY_OK alias")
        send("mute")
        wait_until(lambda: fake.has("/web/vol?set=mute"), 10, "mute via vol endpoint")
        check("unknown command is invalid",
              "error" in hub.request("send", {"deviceId": box_id, "commandId": "nosuchkey",
                                              "phase": "fire", "deadlineMs": 1500, "configuration": {}}))

        # -- every power state ----------------------------------------------------------
        for cmd, n in [("poweroff", 5), ("poweron", 4), ("powertoggle", 0),
                       ("deepstandby", 1), ("reboot", 2), ("restartgui", 3)]:
            send(cmd)
            wait_until(lambda n=n: fake.has(f"/api/powerstate?newstate={n}"), 10, f"powerstate {n}")
        check("poweroff optimistic state is standby",
              hub.request("state.get", {"deviceId": box_id})["result"].get("power") in ("standby", "unknown"))
        fake.instandby = True
        hub.restart()
        check("worker healthy after restart", hub.ready)
        wait_until(lambda: hub.request("state.get", {"deviceId": box_id})["result"].get("power") == "standby",
                   15, "standby after restart poll")
        check("poll after restart reads standby", True)
        fake.instandby = False
        hub.restart()
        wait_until(lambda: hub.request("state.get", {"deviceId": box_id})["result"].get("power") == "on",
                   15, "on after restart poll")
        check("poll after restart reads on; vault+id persisted", True)

        # -- Basic Auth: wrong login 401, then the right one -----------------------------
        fake.expect_user, fake.expect_pass = "root", "dreambox"
        fake.clear()
        r = hub.request("pair.start", {"host": "127.0.0.1", "port": fake.port, "https": False,
                                       "username": "root", "password": "wrong"})
        st = pair_state(hub, "failed")
        check("wrong password fails pairing with 401 wording", "401" in st.get("error", ""), str(st))
        check("401 pair attempt never saved a second box",
              (hub.vault_text("boxes.tsv") or "").count("enigma2") == 1)
        # The saved box has no password yet: a key now 401s and says so.
        send("home")
        wait_until(lambda: "401" in err(), 10, "401 error on the box")
        check("key with no/wrong login surfaces HTTP 401", True)
        # Give the box its password through settings (secret envelope shape).
        r = hub.request("settings.apply", {"deviceId": box_id,
                                           "values": {"password": {"secret": "dreambox"},
                                                      "username": "root"}})
        check("settings.apply with secret accepted", "result" in r, str(r))
        wait_until(lambda: hub.vault_bytes(f"pw-{box_id}") == b"dreambox", 10, "password vault record")
        check("password is a vault record, not in boxes.tsv",
              b"dreambox" not in (hub.vault_bytes("boxes.tsv") or b""))
        fake.clear()
        send("home")
        wait_until(lambda: fake.has("/api/remotecontrol?command=102"), 10, "authed key")
        auths = [q["auth"] for q in fake.requests] if hasattr(fake, "requests") else []
        check("Basic Auth header sent on keys", all(a == "root:dreambox" for a in auths) and auths, str(auths))
        r = hub.request("settings.get", {"deviceId": box_id})
        vals = r.get("result", {}).get("values", {})
        check("settings.get never returns the password",
              vals.get("password", {}).get("configured") is True and "dreambox" not in str(vals), str(vals))
        # Wrong password again, via the plain-string shape the web proxy uses.
        r = hub.request("settings.apply", {"deviceId": box_id, "values": {"password": "nope"}})
        check("password replace accepted", "result" in r, str(r))
        wait_until(lambda: hub.vault_bytes(f"pw-{box_id}") == b"nope", 10, "password replaced")
        send("back")
        wait_until(lambda: "401" in err(), 10, "401 after password change")
        check("changed wrong password 401s on keys", True)

        # -- malformed replies ------------------------------------------------------------
        fake.expect_user = fake.expect_pass = None
        hub.request("settings.apply", {"deviceId": box_id, "values": {"password": ""}})
        wait_until(lambda: hub.vault_bytes(f"pw-{box_id}") is None, 10, "password cleared")
        fake.mode = "garbage"
        hub.restart()
        wait_until(lambda: "couldn't be read" in err() or "couldn" in err(), 15, "garbage powerstate")
        check("malformed powerstate reply reported plainly", True)
        fake.mode = "ok"

        # -- timeouts -----------------------------------------------------------------------
        fake.mode = "hang"
        send("directionleft")
        wait_until(lambda: "didn't answer in time" in err(), 15, "timeout error")
        check("hanging receiver times out; worker stays alive", hub.alive() and hub.ready)
        fake.mode = "ok"

        # -- HTTPS with a self-signed certificate --------------------------------------------
        cert = os.path.join(tmp, "cert.pem")
        key = os.path.join(tmp, "key.pem")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-keyout", key,
                        "-out", cert, "-days", "2", "-nodes", "-subj", "/CN=localhost"],
                       check=True, capture_output=True)
        tfake = FakeOpenWebif(tls_cert=cert, tls_key=key)
        tfake.start()
        try:
            r = hub.request("pair.start", {"host": "127.0.0.1", "port": tfake.port, "https": True,
                                           "name": "Secure box"})
            st = pair_state(hub, "paired")
            sbox = st.get("boxId", "")
            check("HTTPS pairing against self-signed cert works", bool(sbox), str(st))
            hub.request("send", {"deviceId": sbox, "commandId": "select", "phase": "fire",
                                 "deadlineMs": 1500, "configuration": {"typeId": "receiver", "values": {}}})
            wait_until(lambda: tfake.has("/api/remotecontrol?command=352"), 10, "key over TLS")
            check("key sent over HTTPS", True)
            hub.request("unpair", {"deviceId": sbox})
        finally:
            tfake.stop()

        # -- unreachable box -------------------------------------------------------------------
        r = hub.request("pair.start", {"host": "127.0.0.1", "port": 1, "https": False})
        st = pair_state(hub, "failed")
        check("unreachable/deep-standby box fails clearly", "Couldn't reach" in st.get("error", ""), str(st))
        r = hub.request("settings.validate", {"host": "not a host!"})
        check("settings.validate refuses a bad host", "error" in r, str(r))
        r = hub.request("settings.validate", {"host": "dreambox.lan", "port": 443})
        check("settings.validate accepts a hostname", "result" in r, str(r))

        # -- settings + unpair ------------------------------------------------------------------
        r = hub.request("settings.get", {"deviceId": box_id})
        rev = r["result"]["revision"]
        r = hub.request("settings.apply", {"deviceId": box_id, "revision": rev, "values": {"name": "Cinema box"}})
        check("rename applies", "result" in r, str(r))
        wait_until(lambda: "Cinema box" in (hub.vault_text("boxes.tsv") or ""), 10, "rename in vault")
        check("rename saved to the vault", True)
        r = hub.request("unpair", {"deviceId": box_id})
        check("unpair replies", "result" in r, str(r))
        wait_until(lambda: box_id not in (hub.vault_text("boxes.tsv") or ""), 10, "unpair in vault")
        check("password record deleted on unpair", hub.vault_bytes(f"pw-{box_id}") is None)
        r = hub.request("state.get", {"deviceId": box_id})
        check("state.get after unpair is invalid", "error" in r, str(r))
    except Exception as exc:  # noqa: BLE001
        check(f"scenario completed ({exc!r})", False)
        try:
            with open(os.path.join(tmp, "worker.log")) as f:
                print("--- worker log tail ---")
                print("".join(f.readlines()[-60:]))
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
