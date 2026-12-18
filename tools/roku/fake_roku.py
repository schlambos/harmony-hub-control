#!/usr/bin/env python3
"""A fake Roku device for offline worker tests.

Speaks just enough of the Roku External Control Protocol on 127.0.0.1:8060:
GET /query/device-info, /query/apps, /query/active-app and
POST /keypress/<key>, /keydown/<key>, /keyup/<key>, /launch/<appId>.
Stateful: PowerOn/PowerOff keys move the reported power-mode, launching an
installed app moves the active app. Flippable faults: blocked keys (403, as
a Roku with "Control by mobile apps" off answers), slow replies, and a
malformed device-info body.

Because the worker hard-codes ECP port 8060, only one fake may run at a
time; tests drive it sequentially.
"""
from __future__ import annotations

import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class FakeRoku:
    def __init__(self, host="127.0.0.1", port=8060):
        self.host = host
        self.port = port
        self.vendor = "Roku"
        self.model = "Roku Ultra"
        self.serial = "1GU48T017973"
        self.user_name = "Living Room"
        self.wifi_mac = "b0:a7:37:96:4d:fb"
        self.device_type = "player"  # or "tv", or None to omit the element
        self.power = "PowerOn"
        self.apps = [("12", "Netflix"), ("8378", "Tom &amp; Jerry"), ("99988", "YouTube")]
        self.active_app = "12"
        self.blocked = False      # keypress/keydown/keyup -> 403
        self.delay = 0.0          # seconds to delay every reply
        self.malformed_info = False
        self.requests = []        # (method, path)
        self.keys = []            # (verb, key)
        self.launches = []        # app ids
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
                self.send_response(code)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                if body:
                    self.wfile.write(body)

            def do_GET(self):
                with fake._lock:
                    fake.requests.append(("GET", self.path))
                if self.path == "/query/device-info":
                    if fake.malformed_info:
                        return self._reply(200, b"this is not xml", "text/plain")
                    return self._reply(200, fake.device_info_xml().encode())
                if self.path == "/query/apps":
                    return self._reply(200, fake.apps_xml().encode())
                if self.path == "/query/active-app":
                    return self._reply(200, fake.active_app_xml().encode())
                return self._reply(404, b"<error>nope</error>")

            def do_POST(self):
                with fake._lock:
                    fake.requests.append(("POST", self.path))
                length = int(self.headers.get("Content-Length") or 0)
                if length:
                    self.rfile.read(length)
                parts = self.path.strip("/").split("/")
                if len(parts) == 2 and parts[0] in ("keypress", "keydown", "keyup"):
                    verb, key = parts
                    if fake.blocked:
                        return self._reply(403, b"<error>blocked</error>")
                    with fake._lock:
                        fake.keys.append((verb, key))
                        if verb == "keypress":
                            if key == "PowerOn":
                                fake.power = "PowerOn"
                            elif key == "PowerOff":
                                fake.power = "PowerOff"
                    return self._reply(200, b"")
                if len(parts) == 2 and parts[0] == "launch":
                    app_id = parts[1]
                    known = {a for a, _ in fake.apps}
                    if app_id not in known:
                        return self._reply(404, b"<error>no such app</error>")
                    with fake._lock:
                        fake.launches.append(app_id)
                        fake.active_app = app_id
                    return self._reply(200, b"")
                return self._reply(404, b"<error>nope</error>")

        self._server = ThreadingHTTPServer((self.host, self.port), Handler)
        self._server.daemon_threads = True
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)
        self._thread.start()

    def stop(self):
        if self._server is not None:
            self._server.shutdown()
            self._server.server_close()
            self._server = None

    # -- XML bodies ------------------------------------------------------------

    def device_info_xml(self):
        dt = f"<device-type>{self.device_type}</device-type>" if self.device_type else ""
        mac = f"<wifi-mac>{self.wifi_mac}</wifi-mac>" if self.wifi_mac else ""
        return (
            "<device-info>"
            "<udn>015e5108-9000-1046-8035-b0a737964dfb</udn>"
            f"<serial-number>{self.serial}</serial-number>"
            f"<device-id>{self.serial}</device-id>"
            f"<vendor-name>{self.vendor}</vendor-name>"
            "<model-number>4800X</model-number>"
            f"<model-name>{self.model}</model-name>"
            "<model-region>US</model-region>"
            "<ui-resolution>1080p</ui-resolution>"
            "<supports-ethernet>true</supports-ethernet>"
            f"{mac}"
            "<network-type>wifi</network-type>"
            f"<user-device-name>{self.user_name}</user-device-name>"
            "<software-version>14.1.0</software-version>"
            "<software-build>7707</software-build>"
            "<secure-device>true</secure-device>"
            "<language>en</language>"
            f"<power-mode>{self.power}</power-mode>"
            "<supports-find-remote>true</supports-find-remote>"
            f"{dt}"
            "</device-info>"
        )

    def apps_xml(self):
        rows = "".join(f'<app id="{aid}" type="appl" version="1.0">{title}</app>' for aid, title in self.apps)
        return f"<apps>{rows}</apps>"

    def active_app_xml(self):
        title = next((t for a, t in self.apps if a == self.active_app), "")
        return f'<active-app><app id="{self.active_app}">{title}</app></active-app>'

    def title_of(self, app_id):
        return next((t for a, t in self.apps if a == app_id), "")
