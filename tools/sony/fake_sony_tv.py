#!/usr/bin/env python3
"""A fake Sony Bravia TV for offline worker tests.

Speaks just enough of the Bravia ScalarWebAPI on 127.0.0.1:80 (the port
the worker dials, so the suite needs root/allowed ports, e.g. in the CI
container): JSON-RPC POSTs to /sony/system, /sony/audio and
/sony/avContent, SOAP IRCC POSTs to /sony/ircc, all gated on the
X-Auth-PSK header. Stateful: setPowerStatus and the WakeUp IRCC code
move the reported power status, setAudioVolume/setAudioMute move the
reported volume, setPlayContent moves the playing input. Flippable
faults: wrong PSK (401), deep-off ("not power-on" REST errors), slow
replies, and a malformed system-information body.

Only one fake may run at a time (the worker hard-codes port 80); tests
drive it sequentially.
"""
from __future__ import annotations

import json
import re
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

# IRCC names a real Bravia reports (from the public getRemoteControllerInfo
# shape): the useful buttons plus aliases and junk the worker must dedupe
# or ignore. Codes are synthetic but stable per name.
IRCC_NAMES = [
    "Num1", "Num2", "Num3", "Num4", "Num5", "Num6", "Num7", "Num8", "Num9",
    "Num0", "Num11", "Num12", "Enter", "GGuide", "ChannelUp", "ChannelDown",
    "VolumeUp", "VolumeDown", "Mute", "TvPower", "Audio", "MediaAudioTrack",
    "Tv", "Input", "TvInput", "TvAntennaCable", "WakeUp", "PowerOff",
    "Sleep", "Right", "Left", "SleepTimer", "Display", "Jump", "PicOff",
    "PictureOff", "Home", "Exit", "Confirm", "Up", "Down", "ClosedCaption",
    "Wide", "Stop", "Pause", "Play", "Rewind", "Forward", "DOT", "Rec",
    "Return", "Blue", "Red", "Green", "Yellow", "SubTitle", "Digital",
    "Options", "Prev", "Next", "DpadCenter", "Hdmi1", "Hdmi2", "Hdmi3",
    "Hdmi4", "TopMenu", "Netflix", "Assists", "ActionMenu", "Help",
    "YouTube", "ApplicationLauncher", "GooglePlay", "TenKey",
    "PartnerApp1", "PartnerApp7", "PartnerApp20", "DemoMode",
    "ShopRemoteControlForcedDynamic",
]


def _code_for(name: str) -> str:
    import base64
    raw = b"\x00" * 8 + bytes([len(name)]) + name.encode()
    return base64.b64encode(raw).decode()


class FakeSonyTv:
    def __init__(self, host="127.0.0.1", port=80):
        self.host = host
        self.port = port
        self.psk = "testpsk123"
        self.mac = "aa:bb:cc:11:22:33"
        self.serial = "8071234"
        self.model = "KD-55XH9005"
        self.power = "active"       # active | standby | off
        self.deep_off = False       # REST (except getPowerStatus) -> not power-on
        self.volume = 25
        self.muted = False
        self.playing_uri = "extInput:hdmi?port=1"
        self.playing_title = "HDMI1"
        self.inputs = [
            {"uri": "extInput:hdmi?port=1", "title": "HDMI1", "label": "Blu-ray", "connection": True},
            {"uri": "extInput:hdmi?port=2", "title": "HDMI2", "label": "", "connection": True},
            {"uri": "extInput:hdmi?port=3", "title": "HDMI3", "label": "Game Console", "connection": False},
            {"uri": "extInput:hdmi?port=4", "title": "HDMI4", "label": "", "connection": False},
            {"uri": "extInput:dvbt", "title": "TV", "label": "", "connection": True},
        ]
        self.report_tuner = True
        self.delay = 0.0
        self.malformed_info = False
        self.requests = []          # (service, method)
        self.ircc = []              # IRCC names pressed
        self.codes = {name: _code_for(name) for name in IRCC_NAMES}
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

            def _reply(self, code, body=b"", ctype="application/json"):
                if fake.delay:
                    time.sleep(fake.delay)
                if isinstance(body, str):
                    body = body.encode()
                self.send_response(code)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                if body:
                    self.wfile.write(body)

            def _rpc(self, result):
                return json.dumps({"result": result, "id": 1})

            def _rpc_error(self, msg):
                return json.dumps({"error": [1, msg], "id": 1})

            def do_POST(self):
                length = int(self.headers.get("Content-Length") or 0)
                body = self.rfile.read(length).decode("utf-8", "replace") if length else ""
                if self.headers.get("X-Auth-PSK") != fake.psk:
                    return self._reply(401, '{"error":[1,"Unauthorized"],"id":1}')
                if self.path == "/sony/ircc":
                    return self._ircc(body)
                m = re.match(r"^/sony/(system|audio|avContent)$", self.path)
                if not m:
                    return self._reply(404, "{}")
                service = m.group(1)
                try:
                    req = json.loads(body)
                except ValueError:
                    return self._reply(400, "{}")
                method = req.get("method", "")
                params = req.get("params") or []
                with fake._lock:
                    fake.requests.append((service, method))
                return self._rest(service, method, params)

            def _ircc(self, body):
                m = re.search(r"<IRCCCode>([^<]*)</IRCCCode>", body)
                code = m.group(1) if m else ""
                name = next((n for n, c in fake.codes.items() if c == code), None)
                if name is None:
                    return self._reply(500, "<s:Envelope><s:Body><s:Fault/></s:Body></s:Envelope>", "text/xml")
                with fake._lock:
                    fake.ircc.append(name)
                    if name == "WakeUp":
                        fake.power = "active"
                        fake.deep_off = False
                return self._reply(200, "<s:Envelope><s:Body/></s:Envelope>", "text/xml")

            def _rest(self, service, method, params):
                if fake.malformed_info and method == "getSystemInformation":
                    return self._reply(200, "this is not json", "text/plain")
                p0 = params[0] if params and isinstance(params[0], dict) else {}
                if fake.deep_off and method != "getPowerStatus":
                    return self._reply(200, self._rpc_error("not power-on"))
                if service == "system" and method == "getPowerStatus":
                    return self._reply(200, self._rpc([{"status": fake.power}]))
                if service == "system" and method == "setPowerStatus":
                    with fake._lock:
                        fake.power = "active" if p0.get("status") else "standby"
                    return self._reply(200, self._rpc([{}]))
                if service == "system" and method == "getSystemInformation":
                    return self._reply(200, self._rpc([{
                        "macAddr": fake.mac, "serial": fake.serial,
                        "model": fake.model, "product": "BRAVIA",
                        "generation": "2020", "name": "Living Room TV",
                    }]))
                if service == "system" and method == "getRemoteControllerInfo":
                    lst = [{"name": n, "value": fake.codes[n]} for n in IRCC_NAMES]
                    return self._reply(200, self._rpc([
                        {"bundled": True, "type": "IR_REMOTE_BUNDLE_TYPE_AEP_N"}, lst]))
                if service == "audio" and method == "getVolumeInformation":
                    return self._reply(200, self._rpc([[
                        {"target": "speaker", "volume": fake.volume,
                         "mute": fake.muted, "maxVolume": 100},
                        {"target": "headphone", "volume": 10,
                         "mute": False, "maxVolume": 100},
                    ]]))
                if service == "audio" and method == "setAudioVolume":
                    vol = str(p0.get("volume", ""))
                    with fake._lock:
                        if vol.startswith(("+", "-")):
                            fake.volume = max(0, min(100, fake.volume + int(vol)))
                        elif vol.isdigit():
                            fake.volume = int(vol)
                        fake.muted = False
                    return self._reply(200, self._rpc([{}]))
                if service == "audio" and method == "setAudioMute":
                    with fake._lock:
                        fake.muted = bool(p0.get("status"))
                    return self._reply(200, self._rpc([{}]))
                if service == "avContent" and method == "getCurrentExternalInputsStatus":
                    rows = [e for e in fake.inputs
                            if fake.report_tuner or "dvbt" not in e["uri"]]
                    return self._reply(200, self._rpc([rows]))
                if service == "avContent" and method == "setPlayContent":
                    uri = p0.get("uri", "")
                    known = {e["uri"]: e for e in fake.inputs}
                    if uri not in known:
                        return self._reply(200, self._rpc_error("invalid uri"))
                    with fake._lock:
                        fake.playing_uri = uri
                        fake.playing_title = known[uri]["title"]
                    return self._reply(200, self._rpc([{}]))
                if service == "avContent" and method == "getPlayingContentInfo":
                    return self._reply(200, self._rpc([{
                        "uri": fake.playing_uri, "title": fake.playing_title}]))
                return self._reply(200, self._rpc_error("unsupported method"))

        class Server(ThreadingHTTPServer):
            daemon_threads = True

            def handle_error(self, request, client_address):
                pass  # the worker rightly hangs up on timeouts; stay quiet

        self._server = Server((self.host, self.port), Handler)
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)
        self._thread.start()

    def stop(self):
        if self._server is not None:
            self._server.shutdown()
            self._server.server_close()
            self._server = None
