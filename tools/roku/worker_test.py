#!/usr/bin/env python3
"""The Roku plugin worker's behaviour, against a fake Roku (ECP over HTTP)
and a stand-in hub (fd-3 protocol + brokered vault/WoL/ARP).

Covers: pairing probe (first time, reuse of a known device, unreachable,
malformed), the full key set over keypress, phased press/hold/release
(keydown/keyup), app launches, blocked keys, timeouts, Power On/Off with
the Wake-on-LAN detour, settings and unpair, SSDP discovery, vault
persistence across a restart, and health staying prompt beside slow HTTP.

    python3 tools/roku/worker_test.py --worker /path/to/roku_worker
"""
from __future__ import annotations

import argparse
import os
import socket
import struct
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(1, os.path.dirname(os.path.dirname(HERE)))
from fake_roku import FakeRoku  # noqa: E402
from tools.plugins.testkit.worker_hub import HubError, WorkerHub  # noqa: E402

FAILED: list[str] = []
PASSED = 0
SKIPPED: list[str] = []


def check(name: str, ok: bool, detail: str = "") -> None:
    global PASSED
    if ok:
        PASSED += 1
        print(f"ok   {name}")
    else:
        FAILED.append(name)
        print(f"FAIL {name} {detail}")


def skip(name: str, why: str) -> None:
    SKIPPED.append(name)
    print(f"skip {name} ({why})")


def wait_until(fn, timeout=15.0, what="condition"):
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


class SsdpResponder(threading.Thread):
    """Answers the worker's M-SEARCH on 239.255.255.250:1900 (best effort:
    some sandbox networks refuse multicast loopback entirely)."""

    def __init__(self, fake: FakeRoku):
        super().__init__(daemon=True)
        self.fake = fake
        self.sock = None
        self.ok = False

    def run(self):
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            s.bind(("", 1900))
            # The worker's multicast leaves on the default interface; join the
            # group there (INADDR_ANY membership) as well as on loopback.
            ifaces = {"127.0.0.1", "0.0.0.0"}
            for iface in ifaces:
                mreq = struct.pack("4s4s", socket.inet_aton("239.255.255.250"), socket.inet_aton(iface))
                try:
                    s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
                except OSError:
                    pass
            s.settimeout(0.5)
            self.sock = s
            self.ok = True
            while True:
                try:
                    data, addr = s.recvfrom(2048)
                except socket.timeout:
                    continue
                except OSError:
                    return
                if b"roku:ecp" in data:
                    resp = (
                        "HTTP/1.1 200 OK\r\n"
                        "Cache-Control: max-age=3600\r\n"
                        "ST: roku:ecp\r\n"
                        f"Location: http://{self.fake.host}:{self.fake.port}/\r\n"
                        f"USN: uuid:roku:ecp:{self.fake.serial}\r\n"
                        "\r\n"
                    ).encode()
                    s.sendto(resp, addr)
        except OSError:
            self.ok = False


def pair_and_wait(hub: WorkerHub, host="127.0.0.1", name="", mac=""):
    r = hub.request("pair.start", {"host": host, "name": name, "mac": mac})
    assert "result" in r, r

    def done():
        rr = hub.request("pair.status", {})
        st = rr.get("result", {})
        return st if st.get("state") in ("paired", "failed") else None

    return wait_until(done, 15, "pairing to settle")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker", required=True)
    args = ap.parse_args()
    worker = os.path.abspath(args.worker)
    tmp = tempfile.mkdtemp(prefix="roku-worker-")
    fake = FakeRoku()
    fake.start()
    vault = os.path.join(tmp, "vault")
    hub = WorkerHub(worker, vault, log_path=os.path.join(tmp, "worker.log"), vault_key="devices.v1")
    roku_id = None
    try:
        hub.start()
        check("worker healthy with an empty vault", hub.ready)
        st = hub.request("state.get", {})
        check("empty status lists no Rokus", st.get("result", {}).get("roks") == [], str(st))

        # -- pairing ------------------------------------------------------------
        r = hub.request("pair.start", {"host": "not-an-ip"})
        check("pair.start refuses a bad address",
              r.get("error", {}).get("code") == "invalid", str(r))

        st = pair_and_wait(hub, name="Lounge Roku")
        check("pairing a Roku by address succeeds", st.get("state") == "paired", str(st))
        roku_id = st.get("tvId") or ""
        check("device id is a roku id", roku_id.startswith("roku") and len(roku_id) == 12, roku_id)
        check("pairing fetched the app list",
              any(m == "GET" and p == "/query/apps" for m, p in fake.requests), str(fake.requests[:4]))

        one = hub.request("state.get", {"deviceId": roku_id}).get("result", {})
        check("state names the Roku", one.get("vendor") == "Roku" and "Ultra" in (one.get("model") or ""), str(one))
        check("state shows the device-info MAC", one.get("mac") == "B0:A7:37:96:4D:FB", str(one.get("mac")))
        check("state lists the installed apps",
              [a["id"] for a in one.get("apps", [])] == ["12", "8378", "99988"], str(one.get("apps")))
        check("app titles are unescaped", any(a["title"] == "Tom & Jerry" for a in one.get("apps", [])), str(one.get("apps")))
        check("app command names are stable",
              any(a["command"] == "App Netflix" for a in one.get("apps", [])), str(one.get("apps")))

        st2 = pair_and_wait(hub, name="Lounge Roku")
        check("re-pairing reuses the same device", st2.get("tvId") == roku_id, str(st2))
        allst = hub.request("state.get", {}).get("result", {})
        check("reuse keeps one device", len(allst.get("roks", [])) == 1, str(allst))

        # unreachable address: nothing listens on 127.0.0.2:8060
        st3 = pair_and_wait(hub, host="127.0.0.2")
        check("pairing an unreachable address fails plainly",
              st3.get("state") == "failed" and "isn't answering" in (st3.get("error") or ""), str(st3))

        fake.malformed_info = True
        st4 = pair_and_wait(hub)
        fake.malformed_info = False
        check("pairing a non-Roku address fails plainly",
              st4.get("state") == "failed" and "doesn't answer like a Roku" in (st4.get("error") or ""), str(st4))

        # -- sends: taps, harmony names, phased holds, apps ----------------------
        fake.keys.clear()
        r = hub.request("send", {"deviceId": roku_id, "commandId": "home", "phase": "fire",
                                  "deadlineMs": 3000, "configuration": {"typeId": "tv", "values": {}}})
        check("Home tap is sent", r.get("result", {}).get("outcome") == "sent"
              and ("keypress", "Home") in fake.keys, f"{r} {fake.keys}")

        fake.keys.clear()
        r = hub.request("send", {"deviceId": roku_id, "commandId": "Input HDMI 1", "phase": "fire",
                                  "deadlineMs": 3000, "configuration": {}})
        check("Harmony input names map to ECP keys",
              ("keypress", "InputHDMI1") in fake.keys, f"{r} {fake.keys}")

        fake.keys.clear()
        for phase in ("press", "hold", "hold", "release"):
            hub.request("send", {"deviceId": roku_id, "commandId": "directionup", "phase": phase,
                                  "deadlineMs": 3000, "configuration": {}})
        check("press/hold/release use keydown+keyup once",
              fake.keys == [("keydown", "Up"), ("keyup", "Up")], str(fake.keys))

        fake.keys.clear()
        hub.request("send", {"deviceId": roku_id, "commandId": "VolumeUp:start", "phase": "fire",
                              "deadlineMs": 3000, "configuration": {}})
        hub.request("send", {"deviceId": roku_id, "commandId": "VolumeUp:end", "phase": "fire",
                              "deadlineMs": 3000, "configuration": {}})
        check("engine long-press suffixes work",
              fake.keys == [("keydown", "VolumeUp"), ("keyup", "VolumeUp")], str(fake.keys))

        hub.request("send", {"deviceId": roku_id, "commandId": "app:99988", "phase": "fire",
                              "deadlineMs": 3000, "configuration": {}})
        check("an app command launches the app", fake.launches[-1:] == ["99988"], str(fake.launches))
        one = hub.request("state.get", {"deviceId": roku_id}).get("result", {})
        check("state follows the launched app", one.get("appId") == "99988", str(one.get("appId")))

        r = hub.request("send", {"deviceId": roku_id, "commandId": "nosuchkey", "phase": "fire",
                                  "deadlineMs": 3000, "configuration": {}})
        check("an unknown command is refused", r.get("error", {}).get("code") == "invalid", str(r))
        r = hub.request("send", {"deviceId": "roku00000000", "commandId": "home", "phase": "fire",
                                  "deadlineMs": 3000, "configuration": {}})
        check("an unknown device is refused", r.get("error", {}).get("code") == "invalid", str(r))

        # -- blocked keys ("Control by mobile apps" off) -------------------------
        fake.blocked = True
        r = hub.request("send", {"deviceId": roku_id, "commandId": "home", "phase": "fire",
                                  "deadlineMs": 3000, "configuration": {}})
        check("blocked keys explain the Roku setting",
              "Control by mobile apps" in (r.get("error", {}).get("message") or ""), str(r))
        fake.blocked = False

        # -- power on/off ---------------------------------------------------------
        hub.request("send", {"deviceId": roku_id, "commandId": "poweroff", "phase": "fire",
                              "deadlineMs": 3000, "configuration": {}})
        one = hub.request("state.get", {"deviceId": roku_id}).get("result", {})
        check("Power Off reaches the device", fake.power == "PowerOff" and one.get("power") == "off",
              f"{fake.power} {one.get('power')}")
        hub.request("send", {"deviceId": roku_id, "commandId": "poweron", "phase": "fire",
                              "deadlineMs": 3000, "configuration": {}})
        one = hub.request("state.get", {"deviceId": roku_id}).get("result", {})
        check("Power On reaches the device", fake.power == "PowerOn" and one.get("power") == "on",
              f"{fake.power} {one.get('power')}")

        # Power On against a silent device: Wake-on-LAN detour
        fake.stop()
        hub.wol.clear()
        r = hub.request("send", {"deviceId": roku_id, "commandId": "poweron", "phase": "fire",
                                  "deadlineMs": 8000, "configuration": {}}, timeout=12)
        check("Power On falls back to Wake-on-LAN",
              hub.wol == ["B0:A7:37:96:4D:FB"] and "result" in r, f"{hub.wol} {r}")
        r = hub.request("send", {"deviceId": roku_id, "commandId": "home", "phase": "fire",
                                  "deadlineMs": 3000, "configuration": {}})
        check("a dead device fails plainly",
              "isn't answering" in (r.get("error", {}).get("message") or ""), str(r))
        one = hub.request("state.get", {"deviceId": roku_id}).get("result", {})
        check("state of a dead device says unreachable, not off",
              one.get("reachable") is False and "isn't answering" in (one.get("error") or ""), str(one))
        fake.start()

        # -- timeouts --------------------------------------------------------------
        fake.delay = 4.0
        t0 = time.time()
        r = hub.request("send", {"deviceId": roku_id, "commandId": "home", "phase": "fire",
                                  "deadlineMs": 6000, "configuration": {}}, timeout=10)
        elapsed = time.time() - t0
        check("a slow device times out instead of hanging the hub",
              "error" in r and elapsed < 3.5, f"{r} in {elapsed:.1f}s")
        # health stays prompt while HTTP is slow
        t0 = time.time()
        fake.delay = 2.5
        hub.request("send", {"deviceId": roku_id, "commandId": "home", "phase": "fire",
                              "deadlineMs": 6000, "configuration": {}}, timeout=10)
        fake.delay = 0.0
        r = hub.request("health", {}, timeout=2)
        check("health answers while a slow request runs",
              r.get("result", {}).get("ready") is True, str(r))

        # -- settings ---------------------------------------------------------------
        r = hub.request("settings.validate", {"deviceId": roku_id, "values": {"host": "127.0.0.1", "mac": "zz"}})
        check("settings.validate refuses a bad MAC", r.get("error", {}).get("code") == "invalid", str(r))
        r = hub.request("settings.validate", {"deviceId": roku_id, "values": {"host": "127.0.0.1", "mac": "aa:bb:cc:dd:ee:ff"}})
        check("settings.validate accepts good values", r.get("result", {}).get("valid") is True, str(r))
        r = hub.request("settings.apply", {"deviceId": roku_id, "name": "Den Roku"})
        check("rename applies", "result" in r, str(r))
        got = hub.request("settings.get", {"deviceId": roku_id}).get("result", {})
        check("settings.get reads the rename back",
              got.get("values", {}).get("name") == "Den Roku", str(got))

        # add an app on the fake; refresh_choices picks it up and persists it
        fake.apps.append(("555", "Disney+"))
        r = hub.request("action", {"action": "refresh_choices", "deviceId": roku_id})
        apps = r.get("result", {}).get("roku", {}).get("apps", [])
        check("refresh_choices relearns the app list",
              any(a["id"] == "555" for a in apps), str(apps))

        # a generic-path device the worker has never paired (values ride along)
        r = hub.request("send", {"deviceId": "rokufeed0001", "commandId": "home", "phase": "fire",
                                  "deadlineMs": 3000,
                                  "configuration": {"typeId": "tv", "values": {"host": "127.0.0.1", "name": "Adopted"}}})
        check("a send can adopt a hub-configured device", "result" in r, str(r))

        # -- SSDP discovery -----------------------------------------------------------
        responder = SsdpResponder(fake)
        responder.start()
        time.sleep(0.3)
        if responder.ok:
            hub.request("discover.start", {})
            found = None
            deadline = time.time() + 6
            while time.time() < deadline:
                r = hub.request("discover.status", {})
                rows = r.get("result", {}).get("found", [])
                if any(f.get("host") == "127.0.0.1" for f in rows):
                    found = rows
                    break
                time.sleep(0.3)
            check("SSDP discovery finds the Roku", found is not None, str(found))
            if found:
                row = next(f for f in found if f.get("host") == "127.0.0.1")
                check("discovery marks the paired device", row.get("paired") == roku_id, str(row))
        else:
            skip("SSDP discovery finds the Roku", "multicast unavailable in this environment")

        # -- persistence across a restart ---------------------------------------------
        hub.restart()
        check("worker healthy after restart", hub.ready)
        allst = hub.request("state.get", {}).get("result", {})
        names = {d.get("id"): d.get("name") for d in allst.get("roks", [])}
        check("devices and apps survive a restart (vault)",
              names.get(roku_id) == "Den Roku" and names.get("rokufeed0001") == "Adopted", str(names))
        one = hub.request("state.get", {"deviceId": roku_id}).get("result", {})
        check("apps survive a restart", any(a["id"] == "555" for a in one.get("apps", [])), str(one.get("apps")))

        # -- unpair ---------------------------------------------------------------------
        r = hub.request("unpair", {"deviceId": "rokufeed0001"})
        check("unpair forgets a device", "result" in r, str(r))
        check("the forgotten device's apps record is deleted",
              hub.vault_text("apps-rokufeed0001") is None)
        allst = hub.request("state.get", {}).get("result", {})
        check("one device remains after unpair",
              [d.get("id") for d in allst.get("roks", [])] == [roku_id], str(allst))

        check("worker still alive", hub.alive())
    finally:
        try:
            hub.stop()
        except Exception:
            pass
        fake.stop()

    print(f"\n{PASSED} passed, {len(FAILED)} failed, {len(SKIPPED)} skipped")
    if FAILED:
        for name in FAILED:
            print(f"  FAIL {name}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
