#!/usr/bin/env python3
"""The Sony Bravia plugin worker's behaviour, against a fake Bravia (ScalarWebAPI
over HTTP) and a stand-in hub (fd-3 protocol + brokered vault/WoL/ARP).

Covers: pairing by pre-shared key (first time, reuse, wrong key, unreachable,
malformed), IRCC buttons learned from getRemoteControllerInfo, discrete REST
power/volume/mute/inputs, holds (press/hold repeat, release is a no-op),
Power On from standby/deep-off (Wake-on-LAN detour, setPowerStatus, WakeUp
IRCC), settings and unpair, SSDP discovery, vault persistence across a
restart, and health staying prompt beside slow HTTP.

The fake binds 127.0.0.1:80, so this needs permission to use a privileged
port (root in a container is fine).

    python3 tools/sony/worker_test.py --worker /path/to/sony_worker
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
from fake_sony_tv import FakeSonyTv  # noqa: E402
from worker_hub import HubError, WorkerHub  # noqa: E402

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
    """Answers the worker's M-SEARCH on 239.255.255.250:1900 (best effort)."""

    def __init__(self, fake: FakeSonyTv):
        super().__init__(daemon=True)
        self.fake = fake
        self.sock = None
        self.ok = False

    def run(self):
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            s.bind(("", 1900))
            for iface in ("127.0.0.1", "0.0.0.0"):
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
                if b"ScalarWebAPI" in data:
                    resp = (
                        "HTTP/1.1 200 OK\r\n"
                        "Cache-Control: max-age=3600\r\n"
                        "ST: urn:schemas-sony-com:service:ScalarWebAPI:1\r\n"
                        f"Location: http://{self.fake.host}:{self.fake.port}/sony/desc.xml\r\n"
                        "USN: uuid:00000000-0000-0000-0000-000000000001::urn:schemas-sony-com:service:ScalarWebAPI:1\r\n"
                        "\r\n"
                    ).encode()
                    s.sendto(resp, addr)
        except OSError:
            self.ok = False


PSK = "testpsk123"


def pair_and_wait(hub: WorkerHub, host="127.0.0.1", name="", mac="", psk=PSK):
    r = hub.request("pair.start", {"host": host, "name": name, "mac": mac, "psk": psk})
    assert "result" in r, r

    def done():
        rr = hub.request("pair.status", {})
        st = rr.get("result", {})
        return st if st.get("state") in ("paired", "failed") else None

    return wait_until(done, 15, "pairing to settle")


def send(hub, tv_id, cmd, phase="fire", timeout=8):
    return hub.request("send", {"deviceId": tv_id, "commandId": cmd, "phase": phase,
                                 "deadlineMs": 6000,
                                 "configuration": {"typeId": "tv", "values": {}}},
                       timeout=timeout)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker", required=True)
    args = ap.parse_args()
    worker = os.path.abspath(args.worker)
    tmp = tempfile.mkdtemp(prefix="sony-worker-")
    fake = FakeSonyTv()
    fake.start()
    vault = os.path.join(tmp, "vault")
    hub = WorkerHub(worker, vault, log_path=os.path.join(tmp, "worker.log"))
    try:
        hub.start()
        check("worker healthy with an empty vault", hub.ready)
        st = hub.request("state.get", {})
        check("empty status lists no TVs", st.get("result", {}).get("tvs") == [], str(st))

        # -- pairing ------------------------------------------------------------
        r = hub.request("pair.start", {"host": "not-an-ip", "psk": PSK})
        check("pair.start refuses a bad address",
              r.get("error", {}).get("code") == "invalid", str(r))
        r = hub.request("pair.start", {"host": "127.0.0.1", "psk": ""})
        check("pair.start refuses a missing pre-shared key",
              r.get("error", {}).get("code") == "invalid", str(r))

        st = pair_and_wait(hub, name="Lounge TV")
        check("pairing by pre-shared key succeeds", st.get("state") == "paired", str(st))
        tv_id = st.get("tvId") or ""
        check("device id is a sony id", tv_id.startswith("sony") and len(tv_id) == 12, tv_id)
        check("pairing learned the button codes and inputs",
              ("system", "getRemoteControllerInfo") in fake.requests
              and ("avContent", "getCurrentExternalInputsStatus") in fake.requests,
              str(fake.requests[:5]))

        one = hub.request("state.get", {"deviceId": tv_id}).get("result", {})
        check("state names the TV", one.get("vendor") == "Sony" and "XH9005" in (one.get("model") or ""), str(one))
        check("state shows the TV-reported MAC", one.get("mac") == "AA:BB:CC:11:22:33", str(one.get("mac")))
        check("state shows power, volume and the current input",
              one.get("power") == "on" and one.get("volume") == 25 and one.get("input") == "Blu-ray",
              str(one))
        check("state lists the learned inputs with the TV's own labels",
              {i["slot"]: i["title"] for i in one.get("inputs", [])}.get("hdmi1") == "Blu-ray"
              and {i["slot"]: i["title"] for i in one.get("inputs", [])}.get("tuner") == "TV",
              str(one.get("inputs")))

        st2 = pair_and_wait(hub, name="Lounge TV")
        check("re-pairing reuses the same device", st2.get("tvId") == tv_id, str(st2))

        st2b = pair_and_wait(hub, name="Lounge TV", psk="")
        check("re-checking a known TV reuses its stored key",
              st2b.get("state") == "paired" and st2b.get("tvId") == tv_id, str(st2b))

        stw = pair_and_wait(hub, psk="wrongkey")
        check("a wrong pre-shared key fails plainly",
              stw.get("state") == "failed" and "pre-shared key" in (stw.get("error") or ""), str(stw))
        r = send(hub, tv_id, "home")
        check("the stored key survives a failed re-pair", "result" in r, str(r))

        stu = pair_and_wait(hub, host="127.0.0.2")
        check("pairing an unreachable address fails plainly",
              stu.get("state") == "failed" and "isn't answering" in (stu.get("error") or ""), str(stu))

        fake.malformed_info = True
        stm = pair_and_wait(hub)
        fake.malformed_info = False
        check("pairing a non-Bravia address fails plainly",
              stm.get("state") == "failed" and "doesn't answer like a Sony Bravia" in (stm.get("error") or ""), str(stm))

        # -- sends: IRCC buttons, REST inputs/volume/mute, holds --------------------
        fake.ircc.clear()
        r = send(hub, tv_id, "home")
        check("Home sends its learned IRCC code", "result" in r and fake.ircc == ["Home"], f"{r} {fake.ircc}")

        fake.ircc.clear()
        r = send(hub, tv_id, "Input HDMI 1")
        check("Harmony input names switch over REST",
              "result" in r and ("avContent", "setPlayContent") in fake.requests
              and fake.playing_uri == "extInput:hdmi?port=1", f"{r} {fake.requests[-2:]}")
        one = hub.request("state.get", {"deviceId": tv_id}).get("result", {})
        check("state input uses the TV's own label", one.get("input") == "Blu-ray", str(one.get("input")))

        r = send(hub, tv_id, "inputhdmi2")
        one = hub.request("state.get", {"deviceId": tv_id}).get("result", {})
        check("HDMI 2 input title comes from the TV", one.get("input") == "HDMI2", str(one.get("input")))

        r = send(hub, tv_id, "inputtuner")
        check("the tuner input uses its learned URI",
              "result" in r and fake.playing_uri == "extInput:dvbt", f"{r} {fake.playing_uri}")

        fake.ircc.clear()
        for phase in ("press", "hold", "hold", "release"):
            send(hub, tv_id, "directionup", phase)
        check("hold repeats the momentary code and release sends nothing",
              fake.ircc == ["Up", "Up", "Up"], str(fake.ircc))

        fake.ircc.clear()
        send(hub, tv_id, "number5")
        send(hub, tv_id, "VolumeUp")
        check("number and volume-via-IRCC-fallback names work",
              fake.ircc == ["Num5"], str(fake.ircc))  # VolumeUp goes over REST first

        v0 = fake.volume
        r = send(hub, tv_id, "volumeup")
        check("Volume Up goes over REST audio", "result" in r and fake.volume == v0 + 1, f"{r} v={fake.volume}")
        r = send(hub, tv_id, "volumedown")
        check("Volume Down goes over REST audio", "result" in r and fake.volume == v0, f"{r} v={fake.volume}")
        r = send(hub, tv_id, "mute")
        one = hub.request("state.get", {"deviceId": tv_id}).get("result", {})
        check("Mute toggles over REST audio", "result" in r and fake.muted is True and one.get("muted") is True,
              f"{r} muted={fake.muted} state={one.get('muted')}")
        r = send(hub, tv_id, "mute")
        check("Mute again unmutes", fake.muted is False, str(fake.muted))

        r = send(hub, tv_id, "nosuchkey")
        check("an unknown command is refused", r.get("error", {}).get("code") == "invalid", str(r))
        r = send(hub, tv_id, "youtube")
        check("a declared button the TV reports works", "result" in r and fake.ircc[-1:] == ["YouTube"], f"{r} {fake.ircc[-1:]}")
        r = send(hub, "sony00000000", "home")
        check("an unknown device is refused", r.get("error", {}).get("code") == "invalid", str(r))

        # -- power ------------------------------------------------------------------
        r = send(hub, tv_id, "poweroff")
        one = hub.request("state.get", {"deviceId": tv_id}).get("result", {})
        check("Power Off reaches the device", "result" in r and fake.power == "standby" and one.get("power") == "standby",
              f"{r} {fake.power} {one.get('power')}")
        r = send(hub, tv_id, "poweron")
        one = hub.request("state.get", {"deviceId": tv_id}).get("result", {})
        check("Power On reaches the device", "result" in r and fake.power == "active" and one.get("power") == "on",
              f"{r} {fake.power} {one.get('power')}")

        # deep off: REST refuses with "not power-on"; WakeUp IRCC wakes it
        fake.deep_off = True
        fake.power = "off"
        fake.ircc.clear()
        r = send(hub, tv_id, "poweron")
        check("Power On from deep off falls through to the WakeUp code",
              "result" in r and fake.power == "active" and "WakeUp" in fake.ircc, f"{r} {fake.power} {fake.ircc}")
        fake.deep_off = True
        fake.power = "off"
        r = send(hub, tv_id, "inputhdmi1")
        check("an input while the TV is off says so plainly",
              "TV is off" in (r.get("error", {}).get("message") or ""), str(r))
        fake.deep_off = False
        fake.power = "active"

        # Power On against a silent device: Wake-on-LAN detour
        fake.stop()
        hub.wol.clear()
        r = send(hub, tv_id, "poweron", timeout=15)
        check("Power On falls back to Wake-on-LAN",
              hub.wol == ["AA:BB:CC:11:22:33"] and "result" in r, f"{hub.wol} {r}")
        r = send(hub, tv_id, "home")
        check("a dead device fails plainly",
              "isn't answering" in (r.get("error", {}).get("message") or ""), str(r))
        one = hub.request("state.get", {"deviceId": tv_id}).get("result", {})
        check("state of a dead device says unreachable, not off",
              one.get("reachable") is False and "isn't answering" in (one.get("error") or ""), str(one))
        fake.start()

        # -- timeouts -----------------------------------------------------------------
        fake.delay = 4.0
        t0 = time.time()
        r = send(hub, tv_id, "home", timeout=10)
        elapsed = time.time() - t0
        check("a slow device times out instead of hanging the hub",
              "error" in r and elapsed < 3.5, f"{r} in {elapsed:.1f}s")
        fake.delay = 2.5
        send(hub, tv_id, "home", timeout=10)
        fake.delay = 0.0
        r = hub.request("health", {}, timeout=2)
        check("health answers while a slow request runs",
              r.get("result", {}).get("ready") is True, str(r))

        # -- settings -------------------------------------------------------------------
        r = hub.request("settings.validate", {"deviceId": tv_id, "values": {"host": "127.0.0.1", "mac": "zz"}})
        check("settings.validate refuses a bad MAC", r.get("error", {}).get("code") == "invalid", str(r))
        r = hub.request("settings.validate", {"deviceId": tv_id, "values": {"host": "127.0.0.1", "psk": "has\ttab"}})
        check("settings.validate refuses a PSK with a tab", r.get("error", {}).get("code") == "invalid", str(r))
        r = hub.request("settings.validate", {"deviceId": tv_id, "values": {"host": "127.0.0.1", "mac": "aa:bb:cc:dd:ee:ff"}})
        check("settings.validate accepts good values (stored key kept)", r.get("result", {}).get("valid") is True, str(r))
        r = hub.request("settings.apply", {"deviceId": tv_id, "name": "Den TV"})
        check("rename applies", "result" in r, str(r))
        got = hub.request("settings.get", {"deviceId": tv_id}).get("result", {})
        check("settings.get reads the rename back",
              got.get("values", {}).get("name") == "Den TV", str(got))
        check("settings.get never returns the PSK, only configured",
              got.get("values", {}).get("psk") == {"configured": True}
              and PSK not in str(got), str(got))

        # refresh_choices relearns inputs from the TV
        fake.inputs[1]["label"] = "PlayStation"
        r = hub.request("action", {"action": "refresh_choices", "deviceId": tv_id})
        inputs = r.get("result", {}).get("sony", {}).get("inputs", [])
        check("refresh_choices relearns the inputs",
              {i["slot"]: i["title"] for i in inputs}.get("hdmi2") == "PlayStation", str(inputs))

        # a generic-path device the worker has never paired (values ride along)
        fake.ircc.clear()
        r = hub.request("send", {"deviceId": "sonyfeed0001", "commandId": "poweroff", "phase": "fire",
                                  "deadlineMs": 6000,
                                  "configuration": {"typeId": "tv", "values": {
                                      "host": "127.0.0.1", "name": "Adopted",
                                      "psk": {"secret": PSK}}}})
        check("a send can adopt a hub-configured device", "result" in r and fake.power == "standby", str(r))
        send(hub, tv_id, "poweron")

        # -- SSDP discovery -------------------------------------------------------------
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
            check("SSDP discovery finds the Bravia", found is not None, str(found))
            if found:
                row = next(f for f in found if f.get("host") == "127.0.0.1")
                check("discovery marks the paired device", row.get("paired") == tv_id, str(row))
        else:
            skip("SSDP discovery finds the Bravia", "multicast unavailable in this environment")

        # -- persistence across a restart -----------------------------------------------
        hub.restart()
        check("worker healthy after restart", hub.ready)
        allst = hub.request("state.get", {}).get("result", {})
        names = {d.get("id"): d.get("name") for d in allst.get("tvs", [])}
        check("devices survive a restart (vault)",
              names.get(tv_id) == "Den TV" and names.get("sonyfeed0001") == "Adopted", str(names))
        fake.ircc.clear()
        r = send(hub, tv_id, "home")
        check("learned button codes survive a restart",
              "result" in r and fake.ircc == ["Home"], f"{r} {fake.ircc}")
        one = hub.request("state.get", {"deviceId": tv_id}).get("result", {})
        check("learned inputs survive a restart",
              {i["slot"]: i["title"] for i in one.get("inputs", [])}.get("hdmi2") == "PlayStation",
              str(one.get("inputs")))

        # -- unpair -----------------------------------------------------------------------
        r = hub.request("unpair", {"deviceId": "sonyfeed0001"})
        check("unpair forgets a device", "result" in r, str(r))
        check("the forgotten device's code and input records are deleted",
              hub.vault_text("codes-sonyfeed0001") is None
              and hub.vault_text("inputs-sonyfeed0001") is None)
        allst = hub.request("state.get", {}).get("result", {})
        check("one device remains after unpair",
              [d.get("id") for d in allst.get("tvs", [])] == [tv_id], str(allst))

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
