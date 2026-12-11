#!/usr/bin/env python3
"""hub-emu stand-in for codex_ble (W7): serves 127.0.0.1:8098 with the same
JSON shapes as the real daemon, bound to a pretend hci1. Records every
/cmd body to /tmp/codex-ble-cmds.jsonl so QA can prove engine dispatch.
The real daemon's HCI/NimBLE behaviour is covered by the QEMU Malta
hci_vhci proof (build/kernel6-sprint1/qemu/qemu_test.sh ble)."""
import json
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

CMD_LOG = "/tmp/codex-ble-cmds.jsonl"


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def _send(self, obj):
        body = (json.dumps(obj) + "\n").encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _body(self):
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length else b""
        try:
            return json.loads(raw or b"{}")
        except ValueError:
            return {}

    def do_GET(self):
        if self.path.startswith("/status"):
            self._send({"ok": True, "hci": 1, "bound": True, "synced": True,
                        "bonds": 0, "hogpAdvertising": False,
                        "hogpConnected": False, "lastError": "", "port": 8098})
        elif self.path.startswith("/scan"):
            time.sleep(3)  # Reproduce a scan that outlasts the old 2 s relay timeout.
            self._send({"ok": True, "devices": [{
                "address": "22:33:44:55:66:77", "addrType": 1, "rssi": -42,
                "name": "VHCI-TV", "uuids": ["1812"]}]})
        elif self.path.startswith("/bonds"):
            self._send({"ok": True, "bonds": []})
        elif self.path.startswith("/gatt/services"):
            self._send({"ok": True, "services": [{
                "uuid": "0000180f-0000-1000-8000-00805f9b34fb",
                "start": 1, "end": 4}], "characteristics": [{
                "uuid": "00002a19-0000-1000-8000-00805f9b34fb",
                "handle": 3, "properties": 18}]})
        else:
            self._send({"ok": False, "error": "unknown route"})

    def do_POST(self):
        body = self._body()
        if self.path == "/cmd":
            with open(CMD_LOG, "a", encoding="utf-8") as fh:
                fh.write(json.dumps(body) + "\n")
            self._send({"ok": True, "queued": True})
        elif self.path in ("/pair", "/unpair", "/hogp/start", "/hogp/stop",
                           "/hogp/key", "/gatt/connect", "/gatt/disconnect",
                           "/gatt/read", "/gatt/write", "/gatt/subscribe"):
            if self.path == "/gatt/read":
                self._send({"ok": True, "value": "64"})
            else:
                self._send({"ok": True})
        else:
            self._send({"ok": False, "error": "unknown route"})


if __name__ == "__main__":
    HTTPServer(("127.0.0.1", 8098), Handler).serve_forever()
