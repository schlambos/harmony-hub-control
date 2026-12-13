#!/usr/bin/env python3
"""The Sonos plugin worker's behaviour, against fake Sonos speakers (UPnP
SOAP on port 1400) and a stand-in hub (fd-3 protocol + brokered vault).

Covers: pairing probe (first time, reuse of a known speaker, unreachable,
malformed description), transport commands, volume and mute, one command
per Favourite (stream and queue favourites), line-in and TV inputs on
speakers that have them (and refusal on those that do not), SOAP faults,
group-coordinator routing with re-resolve, timeouts, settings and unpair,
SSDP discovery, vault persistence across a restart, and health staying
prompt beside slow HTTP.

    python3 tools/sonos/worker_test.py --worker /path/to/sonos_worker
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
from fake_sonos import FakeSonos  # noqa: E402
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
    """Answers the worker's M-SEARCH on 239.255.255.250:1900 (best effort:
    some sandbox networks refuse multicast loopback entirely)."""

    def __init__(self, fake: FakeSonos):
        super().__init__(daemon=True)
        self.fake = fake
        self.sock = None
        self.ok = False

    def run(self):
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            s.bind(("", 1900))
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
                if b"ZonePlayer" in data:
                    resp = (
                        "HTTP/1.1 200 OK\r\n"
                        "Cache-Control: max-age=3600\r\n"
                        "ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
                        f"Location: http://{self.fake.host}:1400/xml/device_description.xml\r\n"
                        f"USN: uuid:{self.fake.uid}::urn:schemas-upnp-org:device:ZonePlayer:1\r\n"
                        "\r\n"
                    ).encode()
                    s.sendto(resp, addr)
        except OSError:
            self.ok = False


def pair_and_wait(hub: WorkerHub, host="127.0.0.1", name=""):
    r = hub.request("pair.start", {"host": host, "name": name})
    assert "result" in r, r

    def done():
        rr = hub.request("pair.status", {})
        st = rr.get("result", {})
        return st if st.get("state") in ("paired", "failed") else None

    return wait_until(done, 20, "pairing to settle")


def send(hub: WorkerHub, dev: str, cmd: str, phase="fire", config=None):
    return hub.request("send", {"deviceId": dev, "commandId": cmd, "phase": phase,
                                "deadlineMs": 6000, "configuration": config or {}}, timeout=12)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker", required=True)
    args = ap.parse_args()
    worker = os.path.abspath(args.worker)
    tmp = tempfile.mkdtemp(prefix="sonos-worker-")
    fake_a = FakeSonos(host="127.0.0.1", uid="RINCON_000E5873A1B21400",
                       room="Kitchen", model="Sonos Era 100", mac_hex="102030405060")
    fake_a.start()
    vault = os.path.join(tmp, "vault")
    hub = WorkerHub(worker, vault, log_path=os.path.join(tmp, "worker.log"))
    sonos_id = None
    fake_b = None
    fake_c = None
    try:
        hub.start()
        check("worker healthy with an empty vault", hub.ready)
        st = hub.request("state.get", {})
        check("empty status lists no speakers", st.get("result", {}).get("sonos") == [], str(st))

        # -- pairing ------------------------------------------------------------
        r = hub.request("pair.start", {"host": "not-an-ip"})
        check("pair.start refuses a bad address",
              r.get("error", {}).get("code") == "invalid", str(r))

        st = pair_and_wait(hub, name="Kitchen Sonos")
        check("pairing a speaker by address succeeds", st.get("state") == "paired", str(st))
        sonos_id = st.get("tvId") or ""
        check("device id is a sonos id", sonos_id.startswith("sonos") and len(sonos_id) == 13, sonos_id)

        one = hub.request("state.get", {"deviceId": sonos_id}).get("result", {})
        check("state names the speaker and model",
              one.get("name") == "Kitchen Sonos" and "Era" in (one.get("model") or ""), str(one))
        check("MAC comes from the serial number", one.get("mac") == "10:20:30:40:50:60", str(one.get("mac")))
        check("Era 100 has no line-in and no TV input",
              one.get("hasLineIn") is False and one.get("hasTv") is False, str(one))
        check("state lists the favourites",
              [f["id"] for f in one.get("favourites", [])] == ["1", "2", "3"], str(one.get("favourites")))
        check("favourite titles are unescaped",
              any(f["title"] == "Tom & Jerry's Jazz" for f in one.get("favourites", [])), str(one.get("favourites")))
        check("favourite command names are stable",
              any(f["command"] == "Favourite BBC Radio 2" for f in one.get("favourites", [])), str(one.get("favourites")))

        st2 = pair_and_wait(hub, name="Kitchen Sonos")
        check("re-pairing reuses the same device", st2.get("tvId") == sonos_id, str(st2))
        allst = hub.request("state.get", {}).get("result", {})
        check("reuse keeps one device", len(allst.get("sonos", [])) == 1, str(allst))

        st3 = pair_and_wait(hub, host="127.0.0.9")
        check("pairing an unreachable address fails plainly",
              st3.get("state") == "failed" and "isn't answering" in (st3.get("error") or ""), str(st3))

        fake_a.malformed_desc = True
        st4 = pair_and_wait(hub)
        fake_a.malformed_desc = False
        check("pairing a non-Sonos address fails plainly",
              st4.get("state") == "failed" and "doesn't answer like a Sonos" in (st4.get("error") or ""), str(st4))

        # -- sends: transport faults, volume, mute -------------------------------
        r = send(hub, sonos_id, "play")
        check("Play with an empty queue explains itself",
              "queue may be empty" in (r.get("error", {}).get("message") or ""), str(r))

        fake_a.calls.clear()
        r = send(hub, sonos_id, "fav:1")
        check("a stream Favourite plays", r.get("result", {}).get("outcome") == "sent", str(r))
        acts = fake_a.actions()
        check("stream Favourite sets the URI then plays",
              acts[-2:] == ["SetAVTransportURI", "Play"], str(acts))
        set_calls = fake_a.calls_for("SetAVTransportURI")
        check("stream Favourite URI survives XML round-tripping",
              set_calls and set_calls[-1].get("CurrentURI") == "x-sonosapi-stream:s123?sid=254&flags=32",
              str(set_calls))
        check("stream Favourite metadata carries the reference item",
              set_calls and "10010020-bbc-radio2" in set_calls[-1].get("CurrentURIMetaData", "")
              and "BBC Radio 2" in set_calls[-1].get("CurrentURIMetaData", ""), str(set_calls))

        r = send(hub, sonos_id, "pause")
        check("Pause is sent", r.get("result", {}).get("outcome") == "sent" and fake_a.transport == "PAUSED_PLAYBACK",
              f"{r} {fake_a.transport}")

        fake_a.calls.clear()
        r = send(hub, sonos_id, "VolumeDown")
        check("Harmony volume names map to relative volume",
              r.get("result", {}).get("outcome") == "sent"
              and fake_a.calls_for("SetRelativeVolume")[-1:][0].get("Adjustment") == "-3",
              f"{r} {fake_a.calls}")
        one = hub.request("state.get", {"deviceId": sonos_id}).get("result", {})
        check("state follows the volume", one.get("volume") == 22, str(one.get("volume")))

        fake_a.calls.clear()
        send(hub, sonos_id, "mute")
        send(hub, sonos_id, "mute")
        check("Mute toggles via GetMute + SetMute",
              [c.get("DesiredMute") for c in fake_a.calls_for("SetMute")] == ["1", "0"]
              and fake_a.muted is False, str(fake_a.calls))

        r = send(hub, sonos_id, "inputlinein")
        check("line-in is refused on a speaker without one",
              r.get("error", {}).get("code") == "invalid"
              and "no line-in" in (r.get("error", {}).get("message") or ""), str(r))
        r = send(hub, sonos_id, "inputtv")
        check("TV input is refused on a speaker without one",
              "no TV input" in (r.get("error", {}).get("message") or ""), str(r))

        r = send(hub, sonos_id, "fav:99")
        check("a gone Favourite is refused plainly",
              r.get("error", {}).get("code") == "invalid"
              and "no longer" in (r.get("error", {}).get("message") or ""), str(r))
        r = send(hub, sonos_id, "nosuchcmd")
        check("an unknown command is refused", r.get("error", {}).get("code") == "invalid", str(r))
        r = send(hub, "sonos00000000", "play")
        check("an unknown device is refused", r.get("error", {}).get("code") == "invalid", str(r))

        # -- queue Favourite -------------------------------------------------------
        fake_a.calls.clear()
        r = send(hub, sonos_id, "fav:2")
        acts = fake_a.actions()
        check("a playlist Favourite plays through the queue",
              r.get("result", {}).get("outcome") == "sent"
              and acts == ["RemoveAllTracksFromQueue", "SetAVTransportURI", "AddURIToQueue", "Play"],
              f"{r} {acts}")
        add_calls = fake_a.calls_for("AddURIToQueue")
        check("playlist Favourite enqueues its URI",
              add_calls and add_calls[-1].get("EnqueuedURI") == "x-rincon-cpcontainer:10042020-playlist-mood",
              str(add_calls))

        # -- SOAP faults -------------------------------------------------------------
        fake_a.faults = {"Pause": 704}
        r = send(hub, sonos_id, "pause")
        check("a known SOAP fault explains itself",
              "doesn't support" in (r.get("error", {}).get("message") or ""), str(r))
        fake_a.faults = {"Play": 799}
        r = send(hub, sonos_id, "play")
        check("an unknown SOAP fault names its code",
              "UPnP 799" in (r.get("error", {}).get("message") or ""), str(r))
        fake_a.faults = {}

        # -- grouped speakers: transport goes to the coordinator ----------------------
        # Needs a second loopback address bound at :1400 (the whole 127/8 block
        # on Linux; macOS lo0 only carries 127.0.0.1 by default). Where binding
        # 127.0.0.2 fails, the supervisor suite in Docker covers this instead.
        fake_b = FakeSonos(host="127.0.0.2", uid="RINCON_000E5873A1B31500",
                           room="Hall", model="Sonos Five", mac_hex="A0B0C0D0E0F0")
        try:
            fake_b.start()
            grouped_ok = True
        except OSError:
            grouped_ok = False
            skip("grouped transport goes to the coordinator", "cannot bind 127.0.0.2 on this host")
        if grouped_ok:
            grouped = [(fake_b.uid, [(fake_a.uid, "127.0.0.1", "Kitchen"), (fake_b.uid, "127.0.0.2", "Hall")])]
            fake_a.groups = grouped
            fake_b.groups = grouped
            st = pair_and_wait(hub, host="127.0.0.1", name="Kitchen Sonos")
            check("re-pairing a grouped speaker still reuses it", st.get("tvId") == sonos_id, str(st))
            fake_a.calls.clear()
            fake_b.calls.clear()
            fake_b.current_uri = "x-rincon-queue:group#0"
            r = send(hub, sonos_id, "next")
            check("transport for a grouped speaker goes to the coordinator",
                  r.get("result", {}).get("outcome") == "sent"
                  and fake_b.actions().count("Next") == 1 and "Next" not in fake_a.actions(),
                  f"{r} A={fake_a.actions()} B={fake_b.actions()}")
            one = hub.request("state.get", {"deviceId": sonos_id}).get("result", {})
            check("state reports the grouping", one.get("grouped") is True, str(one))

            # coordinator vanishes from the topology: cached route fails, re-resolve wins
            fake_a.groups = [(fake_a.uid, [(fake_a.uid, "127.0.0.1", "Kitchen")])]
            fake_b.stop()
            fake_a.calls.clear()
            r = send(hub, sonos_id, "previous")
            check("a changed coordinator is re-resolved and retried",
                  r.get("result", {}).get("outcome") == "sent" and fake_a.actions().count("Previous") == 1,
                  f"{r} {fake_a.actions()}")
            fake_b.start()
            fake_b.stop()
            fake_b = None

        # -- line-in (Five) and TV (Beam), one speaker at a time on 127.0.0.1 ---------
        # (Pairing matches by uid, then by host, so the Era must be forgotten
        # before a different speaker takes its address.)
        hub.request("unpair", {"deviceId": sonos_id})
        fake_a.stop()
        fake_five = FakeSonos(host="127.0.0.1", uid="RINCON_000E5873A1B31500",
                              room="Hall", model="Sonos Five", mac_hex="A0B0C0D0E0F0")
        fake_five.start()
        st_b = pair_and_wait(hub, name="Hall Five")
        check("pairing the Five succeeds", st_b.get("state") == "paired", str(st_b))
        five_id = st_b.get("tvId") or ""
        fake_five.calls.clear()
        r = send(hub, five_id, "inputlinein")
        li = fake_five.calls_for("SetAVTransportURI")
        check("line-in switches a Five to its own line-in",
              r.get("result", {}).get("outcome") == "sent"
              and li and li[-1].get("CurrentURI") == f"x-rincon-stream:{fake_five.uid}",
              f"{r} {li}")
        check("no Play follows an input switch", fake_five.actions()[-1:] == ["SetAVTransportURI"], str(fake_five.actions()))
        r = send(hub, five_id, "inputtv")
        check("TV input is refused on a Five",
              "no TV input" in (r.get("error", {}).get("message") or ""), str(r))
        fake_five.stop()
        hub.request("unpair", {"deviceId": five_id})

        fake_beam = FakeSonos(host="127.0.0.1", uid="RINCON_000E5873A1B41600",
                              room="Lounge", model="Sonos Beam", mac_hex="112233445566")
        fake_beam.start()
        st_c = pair_and_wait(hub, name="Lounge Beam")
        check("pairing a Beam succeeds", st_c.get("state") == "paired", str(st_c))
        beam_id = st_c.get("tvId") or ""
        fake_beam.calls.clear()
        r = send(hub, beam_id, "inputtv")
        tv_calls = fake_beam.calls_for("SetAVTransportURI")
        check("TV input switches a Beam to TV",
              r.get("result", {}).get("outcome") == "sent"
              and tv_calls and tv_calls[-1].get("CurrentURI") == f"x-sonos-htastream:{fake_beam.uid}:spdif",
              f"{r} {tv_calls}")
        fake_beam.stop()
        hub.request("unpair", {"deviceId": beam_id})
        fake_a.start()
        st_a2 = pair_and_wait(hub, name="Kitchen Sonos")
        check("re-pairing the Era after the detour succeeds", st_a2.get("state") == "paired", str(st_a2))
        sonos_id = st_a2.get("tvId") or sonos_id

        # -- timeouts ---------------------------------------------------------------------
        fake_a.delay = 4.0
        t0 = time.time()
        r = send(hub, sonos_id, "play")
        elapsed = time.time() - t0
        check("a slow speaker times out instead of hanging the hub",
              "error" in r and elapsed < 3.5, f"{r} in {elapsed:.1f}s")
        t0 = time.time()
        send(hub, sonos_id, "play")
        fake_a.delay = 0.0
        r = hub.request("health", {}, timeout=2)
        check("health answers while a slow request runs",
              r.get("result", {}).get("ready") is True, str(r))

        # -- dead speaker -------------------------------------------------------------------
        fake_a.stop()
        r = send(hub, sonos_id, "play")
        check("a dead speaker fails plainly",
              "isn't answering" in (r.get("error", {}).get("message") or ""), str(r))
        one = hub.request("state.get", {"deviceId": sonos_id}).get("result", {})
        check("state of a dead speaker says unreachable, not off",
              one.get("reachable") is False and "isn't answering" in (one.get("error") or ""), str(one))
        fake_a.start()
        # A just-restarted fake (especially under QEMU) needs a moment before
        # its listener accepts again; wait for it instead of racing it.
        import http.client as _httpc
        _deadline = time.time() + 10
        while time.time() < _deadline:
            try:
                _c = _httpc.HTTPConnection("127.0.0.1", 1400, timeout=2)
                _c.request("GET", "/xml/device_description.xml")
                _r = _c.getresponse()
                _r.read()
                _c.close()
                if _r.status == 200:
                    break
            except OSError:
                pass
            time.sleep(0.1)

        # -- settings -------------------------------------------------------------------------
        r = hub.request("settings.validate", {"deviceId": sonos_id, "values": {"host": "999.1.1.1"}})
        check("settings.validate refuses a bad address", r.get("error", {}).get("code") == "invalid", str(r))
        r = hub.request("settings.validate", {"deviceId": sonos_id, "values": {"host": "127.0.0.1"}})
        check("settings.validate accepts good values", r.get("result", {}).get("valid") is True, str(r))
        r = hub.request("settings.apply", {"deviceId": sonos_id, "name": "Kitchen Speaker"})
        check("rename applies", "result" in r, str(r))
        got = hub.request("settings.get", {"deviceId": sonos_id}).get("result", {})
        check("settings.get reads the rename back",
              got.get("values", {}).get("name") == "Kitchen Speaker", str(got))

        # a favourite appears on the speaker; refresh_choices picks it up
        fake_a.favourites.append({
            "num": "4", "title": "New Station",
            "uri": "x-sonosapi-stream:s555?sid=1&flags=32",
            "inner": ('<DIDL-Lite xmlns:dc="http://purl.org/dc/elements/1.1/" '
                      'xmlns:upnp="urn:schemas-upnp-org:metadata-1-0/upnp/" '
                      'xmlns:r="urn:schemas-rinconnetworks-com:metadata-1-0/" '
                      'xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/">'
                      '<item id="inner-new" parentID="0" restricted="true">'
                      "<dc:title>New Station</dc:title>"
                      "<upnp:class>object.item.audioItem.audioBroadcast</upnp:class>"
                      '<desc id="cdudn" nameSpace="urn:schemas-rinconnetworks-com:metadata-1-0/">RINCON_AssociatedZPUDN</desc>'
                      "</item></DIDL-Lite>"),
            "inner_id": "inner-new",
        })
        r = hub.request("action", {"action": "refresh_choices", "deviceId": sonos_id})
        favs = r.get("result", {}).get("sonos", {}).get("favourites", [])
        check("refresh_choices relearns the favourites list",
              any(f["id"] == "4" for f in favs), str(favs))

        # a generic-path device the worker has never paired (values ride along)
        r = send(hub, "sonosfeed0001", "play", config={
            "typeId": "speaker", "values": {"host": "127.0.0.1", "name": "Adopted"}})
        check("a send can adopt a hub-configured speaker", "result" in r, str(r))

        r = send(hub, sonos_id, "VolumeUp:start")
        check("engine long-press suffixes work",
              r.get("result", {}).get("outcome") == "sent", str(r))

        # -- SSDP discovery ---------------------------------------------------------------------
        responder = SsdpResponder(fake_a)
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
            check("SSDP discovery finds the speaker", found is not None, str(found))
            if found:
                row = next(f for f in found if f.get("host") == "127.0.0.1")
                check("discovery marks the paired speaker", row.get("paired") == sonos_id, str(row))
        else:
            skip("SSDP discovery finds the speaker", "multicast unavailable in this environment")

        # -- persistence across a restart ---------------------------------------------------------
        hub.restart()
        check("worker healthy after restart", hub.ready)
        allst = hub.request("state.get", {}).get("result", {})
        names = {d.get("id"): d.get("name") for d in allst.get("sonos", [])}
        check("devices survive a restart (vault)",
              names.get(sonos_id) == "Kitchen Speaker" and names.get("sonosfeed0001") == "Adopted", str(names))
        one = hub.request("state.get", {"deviceId": sonos_id}).get("result", {})
        check("favourites survive a restart",
              any(f["id"] == "4" for f in one.get("favourites", [])), str(one.get("favourites")))

        # -- unpair -----------------------------------------------------------------------------------
        r = hub.request("unpair", {"deviceId": "sonosfeed0001"})
        check("unpair forgets a speaker", "result" in r, str(r))
        check("the forgotten speaker's favourites record is deleted",
              hub.vault_text("favs-sonosfeed0001") is None)
        allst = hub.request("state.get", {}).get("result", {})
        remaining = {d.get("id") for d in allst.get("sonos", [])}
        check("the adopted speaker is gone", "sonosfeed0001" not in remaining, str(remaining))
        check("the paired speaker remains", sonos_id in remaining, str(remaining))

        check("worker still alive", hub.alive())
    finally:
        try:
            hub.stop()
        except Exception:
            pass
        fake_a.stop()
        if fake_b is not None:
            fake_b.stop()

    print(f"\n{PASSED} passed, {len(FAILED)} failed, {len(SKIPPED)} skipped")
    if FAILED:
        for name in FAILED:
            print(f"  FAIL {name}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
