#!/usr/bin/env python3
"""Fake Logitech software-update service (SUS) for the engine-boot harness.

Binds 192.168.77.1:18080 (the harness veth gateway). Mode from argv[1]:
  empty  -> 200 {"responses": []}   (the wedging partial answer)
  hang   -> accept and never answer (the silent-cloud window)
  ok204  -> one 204 response per request (a healthy "no updates")
Every hit is logged to stdout.
"""
import json
import sys
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

MODE = sys.argv[1] if len(sys.argv) > 1 else "empty"


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):  # noqa: D102
        print(f"fake_sus: {fmt % args}", flush=True)

    def do_POST(self):
        length = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(length) if length else b""
        print(f"fake_sus: POST {self.path} body={body[:200]!r}", flush=True)
        if MODE == "hang":
            time.sleep(3600)
            return
        if MODE == "ok204":
            try:
                n = len(json.loads(body or b"{}").get("requests", []))
            except Exception:
                n = 0
            payload = {"responses": [{"status": 204} for _ in range(n)]}
        else:
            payload = {"responses": []}
        raw = json.dumps(payload).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def do_GET(self):
        print(f"fake_sus: GET {self.path}", flush=True)
        self.send_response(404)
        self.send_header("Content-Length", "0")
        self.end_headers()


if __name__ == "__main__":
    HTTPServer(("192.168.77.1", 18080), Handler).serve_forever()
