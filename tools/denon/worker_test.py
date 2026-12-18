#!/usr/bin/env python3
"""The Denon plugin worker's behaviour, against a fake receiver (telnet +
/goform/ HTTP) and a fake HEOS player (TCP 1255 CLI), driven through a
stand-in hub (fd-3 protocol + brokered vault/ARP/WoL).

Covers: AVR pairing (first time, reuse, unreachable, garbage replies),
renamed + deleted inputs from HTTP, discrete power/inputs/volume/mute,
sound modes, Zone 2/3, a phased volume hold, stale-friendly state,
HEOS pairing with player pick, favourites, transport/volume/mute/
presets/favourite playback, signed-out favourites, settings and unpair,
Wake-on-LAN when the receiver can't be reached, vault persistence across
a restart, and SSDP discovery (best effort on loopback multicast).

    python3 tools/denon/worker_test.py --worker /path/to/denon_worker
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
from fake_denon import FakeDenon  # noqa: E402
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


class SsdpResponder(threading.Thread):
    """Answers the worker's M-SEARCH on 239.255.255.250:1900 (best effort:
    loopback multicast is refused on some networks)."""

    def __init__(self, fake: FakeDenon):
        super().__init__(daemon=True)
        self.fake = fake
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
            self.ok = True
            while True:
                try:
                    data, addr = s.recvfrom(2048)
                except socket.timeout:
                    continue
                except OSError:
                    return
                if b"ACT-Denon" in data or b"MediaRenderer" in data:
                    resp = (
                        "HTTP/1.1 200 OK\r\n"
                        "ST: urn:schemas-denon-com:device:ACT-Denon:1\r\n"
                        f"LOCATION: http://{self.fake.host}:{self.fake.http_port}/description.xml\r\n"
                        "USN: uuid:fake-denon\r\n\r\n"
                    ).encode()
                    s.sendto(resp, addr)
        except OSError:
            self.ok = False


def wait_until(fn, timeout=15.0, what="condition"):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            last = fn()
            if last:
                return last
        except Exception:
            pass
        time.sleep(0.1)
    raise AssertionError(f"timed out waiting for {what} (last={last!r})")


def pair_and_wait(hub: WorkerHub, params: dict, timeout=20.0) -> dict:
    hub.request("pair.start", params, timeout=10)

    def done():
        rr = hub.request("pair.status", {}, timeout=10)
        st = rr.get("result", {})
        return st if st.get("state") in ("paired", "failed") else None

    return wait_until(done, timeout, "pairing to settle")


def send(hub: WorkerHub, devid: str, command: str, phase: str = "fire", wait_event: bool = True, **kw) -> dict:
    params = {"deviceId": devid, "commandId": command, "phase": phase, "deadlineMs": 8000}
    params.update(kw)
    def events_for():
        return [e for e in hub.events if e.get("params", {}).get("deviceId") == devid]
    # Flush any in-flight state events (the reader appends in socket
    # order, so a reply proves earlier events have landed).
    try:
        hub.request("state.get", {}, timeout=5)
    except Exception:
        pass
    before = len(events_for())
    r = hub.request("send", params, timeout=10)
    if wait_event and "error" not in r:
        # send replies queued; the job reports done with state.changed
        wait_until(lambda: len(events_for()) > before, 12, f"{command} job to finish")
    return r


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker", required=True)
    args = ap.parse_args()
    worker = os.path.abspath(args.worker)
    tmp = tempfile.mkdtemp(prefix="denon-worker-")
    fake = FakeDenon()
    fake.start()
    responder = SsdpResponder(fake)
    responder.start()
    time.sleep(0.3)
    vault = os.path.join(tmp, "vault")
    worker_args = [
        "--telnet-port", str(fake.telnet_port),
        "--http-port", str(fake.http_port),
        "--heos-port", str(fake.heos_port),
    ]
    hub = WorkerHub(worker, vault, log_path=os.path.join(tmp, "worker.log"), verbose=False,
                    extra_args=worker_args, vault_key="devices.v1")
    hub.arp["127.0.0.1"] = "02:00:5e:10:20:30"
    avr_id = None
    heos_id = None
    try:
        hub.start()
        check("worker healthy with an empty vault", hub.ready)
        st = hub.request("state.get", {})
        check("empty status lists no devices", st.get("result", {}).get("devices") == [], str(st))

        # -- pairing: AVR ----------------------------------------------------
        res = pair_and_wait(hub, {"typeId": "avr", "host": "127.0.0.1"})
        check("AVR pair succeeds", res.get("state") == "paired", str(res))
        avr_id = res.get("deviceId", "")
        check("AVR device id is denonavr…", avr_id.startswith("denonavr"), avr_id)
        inputs = {i.get("code"): i.get("name") for i in res.get("inputs", [])}
        check("renamed input HDMI 1 shows as Apple TV", inputs.get("HDMI1") == "Apple TV", str(inputs))
        check("deleted input Blu-ray is dropped", "BD" not in inputs, str(inputs))
        check("model read over HTTP", res.get("model") == "AVR-X3800H", str(res.get("model")))
        st = hub.request("state.get", {"deviceId": avr_id})
        dev = st.get("result", {})
        check("MAC address read from Deviceinfo", dev.get("mac") == "00:11:22:33:44:55", str(dev.get("mac")))
        check("live state: power on, HDMI 1", dev.get("power") == "on" and dev.get("input_code") == "HDMI1", str(dev))

        res2 = pair_and_wait(hub, {"typeId": "avr", "host": "127.0.0.1"})
        check("re-pairing the same receiver reuses its id",
              res2.get("deviceId") == avr_id, str(res2))
        st = hub.request("state.get", {})
        check("still one AVR after re-pair",
              len([d for d in st.get("result", {}).get("devices", []) if d.get("typeId") == "avr"]) == 1, str(st))

        # -- AVR commands -------------------------------------------------------
        fake.clear_commands()
        r = send(hub, avr_id, "poweroff")
        check("poweroff sent as PWSTANDBY", "error" not in r and "PWSTANDBY" in fake.telnet_commands, str(fake.telnet_commands))
        st = hub.request("state.get", {"deviceId": avr_id})
        check("state shows standby after Power Off", st.get("result", {}).get("power") == "standby", str(st))

        fake.clear_commands()
        r = send(hub, avr_id, "poweron")
        check("poweron sent as PWON", "error" not in r and "PWON" in fake.telnet_commands, str(fake.telnet_commands))

        fake.clear_commands()
        r = send(hub, avr_id, "inputhdmi2")
        check("inputhdmi2 sent as SIHDMI2", "error" not in r and "SIHDMI2" in fake.telnet_commands, str(fake.telnet_commands))
        st = hub.request("state.get", {"deviceId": avr_id})
        check("state input follows the switch", st.get("result", {}).get("input_code") == "HDMI2", str(st))

        fake.clear_commands()
        send(hub, avr_id, "volumeup")
        check("volumeup sent as MVUP", "MVUP" in fake.telnet_commands, str(fake.telnet_commands))
        send(hub, avr_id, "volumedown")
        check("volumedown sent as MVDOWN", "MVDOWN" in fake.telnet_commands, str(fake.telnet_commands))

        send(hub, avr_id, "muteon")
        st = hub.request("state.get", {"deviceId": avr_id})
        check("muteon read back", st.get("result", {}).get("muted") is True, str(st))
        send(hub, avr_id, "mute")
        st = hub.request("state.get", {"deviceId": avr_id})
        check("mute toggle turns it back off", st.get("result", {}).get("muted") is False, str(st))

        fake.clear_commands()
        send(hub, avr_id, "soundmodestereo")
        check("sound mode sent as MSSTEREO", "MSSTEREO" in fake.telnet_commands, str(fake.telnet_commands))
        st = hub.request("state.get", {"deviceId": avr_id})
        check("sound mode read back", st.get("result", {}).get("soundmode") == "STEREO", str(st))

        fake.clear_commands()
        send(hub, avr_id, "zone2poweron")
        check("zone2 power sent as Z2ON", "Z2ON" in fake.telnet_commands, str(fake.telnet_commands))
        send(hub, avr_id, "zone3poweron")
        check("zone3 power sent as Z3ON", "Z3ON" in fake.telnet_commands, str(fake.telnet_commands))

        fake.clear_commands()
        r = send(hub, avr_id, "nosuchcommand", wait_event=False)
        check("unknown command is refused plainly", "error" in r, str(r))

        # phased hold: one soft press of Volume Up repeats while held
        fake.clear_commands()
        send(hub, avr_id, "volumeup", phase="press", leaseMs=900)
        time.sleep(0.65)
        held_up = fake.telnet_commands.count("MVUP")
        send(hub, avr_id, "volumeup", phase="release", wait_event=False)
        time.sleep(0.35)
        after_release = fake.telnet_commands.count("MVUP")
        check("phased hold repeats, release stops it", held_up >= 2 and after_release == held_up,
              f"held={held_up} after={after_release} cmds={fake.telnet_commands}")

        # -- pairing failures -----------------------------------------------------
        fake.silent = True
        res = pair_and_wait(hub, {"typeId": "avr", "host": "127.0.0.1"}, timeout=12)
        check("silent receiver fails pairing with the Always On hint",
              res.get("state") == "failed" and "Always On" in res.get("error", ""), str(res))
        fake.silent = False

        fake.garbage = True
        res = pair_and_wait(hub, {"typeId": "avr", "host": "127.0.0.1"}, timeout=12)
        check("garbage replies fail pairing plainly",
              res.get("state") == "failed" and "not like a Denon" in res.get("error", ""), str(res))
        fake.garbage = False

        # reachable then unreachable: state stays distinct from off
        fake.silent = True
        st = hub.request("state.get", {"deviceId": avr_id}, timeout=12)
        dev = st.get("result", {})
        check("unreachable state is not 'off'", dev.get("connected") is False and dev.get("power") != "standby" or "Always On" in dev.get("error", ""), str(dev))
        fake.silent = False

        # Wake-on-LAN detour: receiver unreachable, MAC known
        fake.set_telnet_down(True)
        hub.wol.clear()
        send(hub, avr_id, "poweron")
        check("Power On unreachable receiver asks the hub to wake it (WoL)",
              "00:11:22:33:44:55" in hub.wol, str(hub.wol))
        st = hub.request("state.get", {"deviceId": avr_id}, timeout=12)
        check("and still reports unreachable plainly",
              "Always On" in st.get("result", {}).get("error", ""), str(st.get("result", {})))
        fake.set_telnet_down(False)
        time.sleep(0.3)

        # -- settings -------------------------------------------------------------
        r = hub.request("settings.apply", {"deviceId": avr_id, "name": "Cinema"})
        check("rename applies", "error" not in r, str(r))
        r = hub.request("settings.get", {"deviceId": avr_id})
        check("rename read back", r.get("result", {}).get("values", {}).get("name") == "Cinema", str(r))
        r = hub.request("settings.apply", {"deviceId": avr_id, "host": "999.1.1.1"})
        check("bad address refused", "error" in r, str(r))

        # -- HEOS pairing ------------------------------------------------------------
        res = pair_and_wait(hub, {"typeId": "heos", "host": "127.0.0.1"})
        check("HEOS pair succeeds", res.get("state") == "paired", str(res))
        heos_id = res.get("deviceId", "")
        check("HEOS device id is heos…", heos_id.startswith("heos"), heos_id)
        check("HEOS player id picked", res.get("pid") == "123456789", str(res))
        favs = [f.get("name") for f in res.get("favourites", [])]
        check("HEOS favourites listed", favs == ["Radio Paradise", "Jazz FM"], str(favs))

        fake.clear_commands()
        fake.send_event_first = True
        r = send(hub, heos_id, "play")
        check("HEOS play sent, event lines skipped",
              "error" not in r and fake.heos_cmds("set_play_state") and "state=play" in fake.heos_cmds("set_play_state")[0], str(fake.heos_commands))
        fake.send_event_first = False
        send(hub, heos_id, "pause")
        check("HEOS pause sent", fake.heos_cmds("state=pause") != [], str(fake.heos_commands))
        fake.clear_commands()
        send(hub, heos_id, "next")
        check("HEOS next sent", fake.heos_cmds("play_next") != [], str(fake.heos_commands))
        send(hub, heos_id, "previous")
        check("HEOS previous sent", fake.heos_cmds("play_previous") != [], str(fake.heos_commands))
        fake.clear_commands()
        send(hub, heos_id, "volumeup")
        check("HEOS volume up sent", fake.heos_cmds("volume_up") != [], str(fake.heos_commands))
        st = hub.request("state.get", {"deviceId": heos_id})
        dev = st.get("result", {})
        check("HEOS state: playing=false(paused), volume moved",
              dev.get("playstate") == "pause" and dev.get("volume") == 25, str(dev))
        send(hub, heos_id, "mute")
        st = hub.request("state.get", {"deviceId": heos_id})
        check("HEOS mute toggle read back", st.get("result", {}).get("muted") is True, str(st))
        send(hub, heos_id, "muteoff")
        fake.clear_commands()
        send(hub, heos_id, "preset2")
        check("HEOS preset 2 sent", any("preset=2" in c for c in fake.heos_cmds("play_preset")), str(fake.heos_commands))
        fake.clear_commands()
        r = send(hub, heos_id, "fav:mid-radio-paradise")
        check("HEOS favourite plays by mid",
              "error" not in r and any("play_stream" in c and "mid=mid-radio-paradise" in c for c in fake.heos_commands),
              str(fake.heos_commands))

        # signed-out favourites: refresh lists none, pairing survives
        fake.signed_in = False
        r = hub.request("action", {"deviceId": heos_id, "action": "refresh_choices"}, timeout=12)
        dev = r.get("result", {}).get("device", {})
        check("signed-out refresh lists no favourites but keeps the player",
              dev.get("favourites") == [] and dev.get("id") == heos_id, str(dev))
        fake.signed_in = True
        r = hub.request("action", {"deviceId": heos_id, "action": "refresh_choices"}, timeout=12)
        dev = r.get("result", {}).get("device", {})
        check("refresh brings favourites back", len(dev.get("favourites") or []) == 2, str(dev))

        # -- discovery (best effort) -------------------------------------------------
        if responder.ok:
            time.sleep(0.2)
            hub.request("discover.start", {"typeId": "avr"}, timeout=15)
            def settled():
                rr = hub.request("discover.status", {}, timeout=10)
                st = rr.get("result", {})
                return st.get("found", []) if st.get("searching") is False else None
            try:
                found = wait_until(settled, 25, "discovery to settle")
            except AssertionError:
                found = []
            kinds = {f.get("typeId") for f in found if f.get("host") == "127.0.0.1"}
            if "avr" in kinds and "heos" in kinds:
                check("SSDP discovery finds AVR and HEOS kinds", True)
            else:
                skip("SSDP discovery finds AVR and HEOS kinds", f"loopback multicast gave {found!r}")
        else:
            skip("SSDP discovery finds AVR and HEOS kinds", "responder could not bind 1900")

        # -- persistence across a restart ----------------------------------------------
        hub.restart()
        check("worker healthy after restart", hub.ready)
        st = hub.request("state.get", {})
        devs = st.get("result", {}).get("devices", [])
        byid = {d.get("id"): d for d in devs}
        check("both devices survive a restart in the vault", avr_id in byid and heos_id in byid, str(devs))
        check("renamed receiver name survives", byid.get(avr_id, {}).get("name") == "Cinema", str(byid.get(avr_id)))
        inputs = {i.get("code"): i.get("name") for i in byid.get(avr_id, {}).get("inputs", [])}
        check("renamed inputs survive a restart", inputs.get("HDMI1") == "Apple TV", str(inputs))
        fake.clear_commands()
        r = send(hub, avr_id, "poweron")
        check("commands still work after restart", "error" not in r and "PWON" in fake.telnet_commands, str(fake.telnet_commands))

        # -- unpair -----------------------------------------------------------------------
        r = hub.request("unpair", {"deviceId": heos_id})
        check("HEOS unpair applies", "error" not in r, str(r))
        st = hub.request("state.get", {})
        ids = [d.get("id") for d in st.get("result", {}).get("devices", [])]
        check("HEOS device forgotten", heos_id not in ids, str(ids))
        r = hub.request("unpair", {"deviceId": heos_id})
        check("second unpair is a harmless note", r.get("result", {}).get("note") == "no such device", str(r))
    finally:
        try:
            hub.stop(graceful=False)
        except Exception:
            pass
        fake.stop()
        try:
            with open(os.path.join(tmp, "worker.log")) as f:
                tail = f.read()[-2000:]
            if FAILED:
                print("--- worker log tail ---\n" + tail)
        except OSError:
            pass

    print(f"\n{PASSED} passed, {len(FAILED)} failed, {len(SKIPPED)} skipped")
    if FAILED:
        print("failed:", ", ".join(FAILED))
    return 1 if FAILED else 0


if __name__ == "__main__":
    raise SystemExit(main())
