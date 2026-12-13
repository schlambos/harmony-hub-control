#!/usr/bin/env python3
"""A fake Sonos speaker for offline worker tests.

Speaks just enough of the local UPnP surface on port 1400: the device
description document, ZoneGroupTopology GetZoneGroupState, AVTransport
(Play/Pause/Stop/Next/Previous/SetAVTransportURI/RemoveAllTracksFromQueue/
AddURIToQueue/GetTransportInfo/GetPositionInfo), RenderingControl volume
and mute, and ContentDirectory Browse of FV:2 (the Favourites list, with
the nested resMD reference metadata real speakers send). Stateful:
transport state, volume, mute, current URI and a queue. Flippable faults:
per-action SOAP fault codes, slow replies, a malformed description, and
dropped connections.

The worker hard-codes port 1400 (as real speakers do), so grouped tests
bind additional loopback addresses (127.0.0.2, 127.0.0.3) - the whole
127/8 block is local on macOS and Linux.
"""
from __future__ import annotations

import re
import threading
import time
import xml.sax.saxutils as sax
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def esc(text: str) -> str:
    return sax.escape(text, {'"': "&quot;"})


# One favourites fixture set, shared shape with real FV:2 items: an outer
# sonos-favorite item carrying res + resMD (the escaped reference DIDL).
def default_favourites():
    inner_tpl = (
        '<DIDL-Lite xmlns:dc="http://purl.org/dc/elements/1.1/" '
        'xmlns:upnp="urn:schemas-upnp-org:metadata-1-0/upnp/" '
        'xmlns:r="urn:schemas-rinconnetworks-com:metadata-1-0/" '
        'xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/">'
        '<item id="{iid}" parentID="{parent}" restricted="true">'
        "<dc:title>{title}</dc:title><upnp:class>{cls}</upnp:class>"
        '<desc id="cdudn" nameSpace="urn:schemas-rinconnetworks-com:metadata-1-0/">{ns}</desc>'
        "</item></DIDL-Lite>"
    )
    rows = [
        # (num, title, uri, inner_id, inner_parent, inner_class, ns)
        ("1", "BBC Radio 2", "x-sonosapi-stream:s123?sid=254&flags=32",
         "10010020-bbc-radio2", "0", "object.item.audioItem.audioBroadcast", "RINCON_AssociatedZPUDN"),
        ("2", "Morning Playlist", "x-rincon-cpcontainer:10042020-playlist-mood",
         "10042020-playlist-mood", "0", "object.container.playlistContainer", "RINCON_AssociatedZPUDN"),
        ("3", "Tom & Jerry's Jazz", "x-sonosapi-stream:s999?sid=77&flags=32",
         "10010020-tomjerry", "0", "object.item.audioItem.audioBroadcast", "RINCON_AssociatedZPUDN"),
    ]
    favs = []
    for num, title, uri, iid, parent, cls, ns in rows:
        inner = inner_tpl.format(iid=iid, parent=parent, title=esc(title), cls=cls, ns=ns)
        favs.append({
            "num": num, "title": title, "uri": uri, "inner": inner,
            "inner_id": iid,
        })
    return favs


class FakeSonos:
    def __init__(self, host="127.0.0.1", port=1400, uid="RINCON_000E5873A1B21400",
                 room="Kitchen", model="Sonos Era 100", mac_hex="102030405060"):
        self.host = host
        self.port = port
        self.uid = uid
        self.room = room
        self.model = model
        self.mac_hex = mac_hex
        self.transport = "STOPPED"
        self.volume = 25
        self.muted = False
        self.current_uri = ""
        self.current_meta = ""
        self.queue = []          # list of (uri, metadata)
        self.favourites = default_favourites()
        # groups: list of (coordinator_uid, [(uid, host, zone_name), ...])
        self.groups = [(uid, [(uid, host, room)])]
        self.delay = 0.0
        self.malformed_desc = False
        self.drop = False        # accept then close without replying
        self.faults = {}         # action -> UPnP error code
        self.requests = []       # (method, path)
        self.calls = []          # (action, args dict) for SOAP posts
        self._server = None
        self._thread = None
        self._lock = threading.Lock()

    # -- lifecycle -----------------------------------------------------------

    def start(self):
        fake = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def _reply(self, code, body=b"", ctype="text/xml"):
                if fake.delay:
                    time.sleep(fake.delay)
                data = body.encode() if isinstance(body, str) else body
                self.send_response(code)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                if data:
                    self.wfile.write(data)

            def _soap_ok(self, action, urn, inner=""):
                self._reply(200, fake.soap_envelope(action, urn, inner))

            def _soap_fault(self, code):
                self._reply(500, fake.soap_fault(code))

            def do_GET(self):
                with fake._lock:
                    fake.requests.append(("GET", self.path))
                if self.path == "/xml/device_description.xml":
                    if fake.malformed_desc:
                        return self._reply(200, b"this is not xml", "text/plain")
                    return self._reply(200, fake.description().encode())
                return self._reply(404, b"<error>nope</error>")

            def do_POST(self):
                with fake._lock:
                    fake.requests.append(("POST", self.path))
                length = int(self.headers.get("Content-Length") or 0)
                body = self.rfile.read(length).decode("utf-8", "replace") if length else ""
                if fake.drop:
                    self.close_connection = True
                    return
                action = ""
                m = re.search(r"<u:(\w+)\s", body)
                if m:
                    action = m.group(1)
                args = {}
                for am in re.finditer(r"<(\w+)>(.*?)</\1>", body, re.S):
                    tag, val = am.group(1), am.group(2)
                    # unescape once, as a SOAP parser would
                    import html as _html
                    args[tag] = _html.unescape(val)
                with fake._lock:
                    fake.calls.append((action, dict(args)))
                if action in fake.faults:
                    return self._soap_fault(fake.faults[action])
                return fake.dispatch(self, action, args)

        self._server = ThreadingHTTPServer((self.host, self.port), Handler)
        self._server.daemon_threads = True
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)
        self._thread.start()

    def stop(self):
        if self._server is not None:
            self._server.shutdown()
            self._server.server_close()
            self._server = None

    def actions(self):
        with self._lock:
            return [a for a, _ in self.calls]

    def calls_for(self, action):
        with self._lock:
            return [args for a, args in self.calls if a == action]

    # -- SOAP helpers ----------------------------------------------------------

    def soap_envelope(self, action, urn, inner=""):
        return (
            '<?xml version="1.0" encoding="utf-8"?>'
            '<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
            's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/">'
            f'<s:Body><u:{action}Response xmlns:u="{urn}">{inner}</u:{action}Response>'
            "</s:Body></s:Envelope>"
        )

    def soap_fault(self, code):
        return (
            '<?xml version="1.0" encoding="utf-8"?>'
            '<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/">'
            "<s:Body><s:Fault><faultcode>s:Client</faultcode>"
            "<faultstring>UPnPError</faultstring><detail>"
            '<UPnPError xmlns="urn:schemas-upnp-org:control-1-0">'
            f"<errorCode>{code}</errorCode><errorDescription>fake fault</errorDescription>"
            "</UPnPError></detail></s:Fault></s:Body></s:Envelope>"
        )

    # -- documents -------------------------------------------------------------

    def description(self):
        return (
            '<root xmlns="urn:schemas-upnp-org:device-1-0">'
            "<specVersion><major>1</major><minor>0</minor></specVersion>"
            "<device>"
            "<deviceType>urn:schemas-upnp-org:device:ZonePlayer:1</deviceType>"
            f"<friendlyName>{esc(self.room)}</friendlyName>"
            "<manufacturer>Sonos, Inc.</manufacturer>"
            f"<modelDescription>{esc(self.model)}</modelDescription>"
            f"<modelName>{esc(self.model)}</modelName>"
            "<modelNumber>S1</modelNumber>"
            f"<serialNum>{self.mac_hex}:1401</serialNum>"
            f"<UDN>uuid:{self.uid}</UDN>"
            f"<roomName>{esc(self.room)}</roomName>"
            "</device></root>"
        )

    def zone_group_state_xml(self):
        groups = []
        for coord, members in self.groups:
            rows = []
            for uuid, host, zone in members:
                rows.append(
                    f'<ZoneGroupMember UUID="{uuid}" '
                    f'Location="http://{host}:1400/xml/device_description.xml" '
                    f'ZoneName="{esc(zone)}" Configuration="1"/>'
                )
            groups.append(f'<ZoneGroup Coordinator="{coord}" ID="{coord}:229">{"".join(rows)}</ZoneGroup>')
        return "<ZoneGroups>" + "".join(groups) + "</ZoneGroups><VanishedDevices/>"

    def favourites_didl(self):
        items = []
        for fav in self.favourites:
            items.append(
                f'<item id="FV:2/{fav["num"]}" parentID="FV:2" restricted="true">'
                f"<dc:title>{esc(fav['title'])}</dc:title>"
                "<upnp:class>object.itemobject.item.sonos-favorite</upnp:class>"
                f"<r:ordinal>{fav['num']}</r:ordinal>"
                f'<res protocolInfo="x-sonosapi-stream:*:*:*">{esc(fav["uri"])}</res>'
                "<r:type>instantPlay</r:type>"
                f"<r:resMD>{esc(fav['inner'])}</r:resMD>"
                "</item>"
            )
        return (
            '<DIDL-Lite xmlns:dc="http://purl.org/dc/elements/1.1/" '
            'xmlns:upnp="urn:schemas-upnp-org:metadata-1-0/upnp/" '
            'xmlns:r="urn:schemas-rinconnetworks-com:metadata-1-0/" '
            'xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/">'
            + "".join(items) + "</DIDL-Lite>"
        )

    def track_metadata(self):
        title = "Line-In" if self.current_uri.startswith("x-rincon-stream:") else (
            "TV" if self.current_uri.startswith("x-sonos-htastream:") else self.current_uri)
        return (
            '<DIDL-Lite xmlns:dc="http://purl.org/dc/elements/1.1/" '
            'xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/">'
            f'<item id="track1" parentID="0"><dc:title>{esc(title)}</dc:title></item></DIDL-Lite>'
        )

    # -- action dispatch ---------------------------------------------------------

    def dispatch(self, handler, action, args):
        AVT = "urn:schemas-upnp-org:service:AVTransport:1"
        RC = "urn:schemas-upnp-org:service:RenderingControl:1"
        CD = "urn:schemas-upnp-org:service:ContentDirectory:1"
        ZGT = "urn:schemas-upnp-org:service:ZoneGroupTopology:1"
        with self._lock:
            if action == "GetZoneGroupState":
                inner = f"<ZoneGroupState>{esc(self.zone_group_state_xml())}</ZoneGroupState>"
                return handler._soap_ok(action, ZGT, inner)
            if action == "Browse":
                result = esc(self.favourites_didl())
                inner = (f"<NumberReturned>{len(self.favourites)}</NumberReturned>"
                         f"<TotalMatches>{len(self.favourites)}</TotalMatches>"
                         f"<UpdateID>1</UpdateID><Result>{result}</Result>")
                return handler._soap_ok(action, CD, inner)
            if action == "Play":
                if not self.current_uri and not self.queue:
                    return handler._soap_fault(701)
                self.transport = "PLAYING"
                return handler._soap_ok(action, AVT)
            if action == "Pause":
                self.transport = "PAUSED_PLAYBACK"
                return handler._soap_ok(action, AVT)
            if action == "Stop":
                self.transport = "STOPPED"
                return handler._soap_ok(action, AVT)
            if action in ("Next", "Previous"):
                if len(self.queue) < 2 and not self.current_uri:
                    return handler._soap_fault(701)
                self.transport = "PLAYING"
                return handler._soap_ok(action, AVT)
            if action == "SetAVTransportURI":
                self.current_uri = args.get("CurrentURI", "")
                self.current_meta = args.get("CurrentURIMetaData", "")
                if self.current_uri.startswith("x-rincon-queue:"):
                    self.current_uri = self.queue[0][0] if self.queue else self.current_uri
                if self.current_uri.startswith(("x-rincon-stream:", "x-sonos-htastream:")):
                    self.transport = "PLAYING"
                else:
                    self.transport = "STOPPED"
                return handler._soap_ok(action, AVT)
            if action == "RemoveAllTracksFromQueue":
                self.queue = []
                return handler._soap_ok(action, AVT)
            if action == "AddURIToQueue":
                self.queue.append((args.get("EnqueuedURI", ""), args.get("EnqueuedURIMetaData", "")))
                return handler._soap_ok(action, AVT)
            if action == "GetTransportInfo":
                inner = (f"<CurrentTransportState>{self.transport}</CurrentTransportState>"
                         "<CurrentTransportStatus>OK</CurrentTransportStatus>"
                         "<CurrentSpeed>1</CurrentSpeed>")
                return handler._soap_ok(action, AVT, inner)
            if action == "GetPositionInfo":
                inner = (f"<Track>1</Track><TrackDuration>0:03:00</TrackDuration>"
                         f"<TrackMetaData>{esc(self.track_metadata())}</TrackMetaData>"
                         f"<TrackURI>{esc(self.current_uri)}</TrackURI>"
                         "<RelTime>0:00:10</RelTime><AbsTime>0:00:10</AbsTime>"
                         "<RelCount>2147483647</RelCount><AbsCount>2147483647</AbsCount>")
                return handler._soap_ok(action, AVT, inner)
            if action == "GetVolume":
                return handler._soap_ok(action, RC, f"<CurrentVolume>{self.volume}</CurrentVolume>")
            if action == "GetMute":
                return handler._soap_ok(action, RC, f"<CurrentMute>{1 if self.muted else 0}</CurrentMute>")
            if action == "SetVolume":
                self.volume = max(0, min(100, int(args.get("DesiredVolume", "0") or 0)))
                return handler._soap_ok(action, RC)
            if action == "SetRelativeVolume":
                adj = int(args.get("Adjustment", "0") or 0)
                self.volume = max(0, min(100, self.volume + adj))
                return handler._soap_ok(action, RC, f"<NewVolume>{self.volume}</NewVolume>")
            if action == "SetMute":
                self.muted = args.get("DesiredMute", "0") == "1"
                return handler._soap_ok(action, RC)
        return handler._soap_fault(401)
