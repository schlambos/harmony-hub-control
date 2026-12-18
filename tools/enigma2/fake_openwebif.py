#!/usr/bin/env python3
"""A fake OpenWebif server for offline Enigma2 worker tests.

Speaks just enough of the receiver's HTTP API:
  GET /api/remotecontrol?command=<code>[&type=long]
  GET /api/powerstate[?newstate=N]        -> {"instandby": bool}
  GET /web/vol?set=mute

Records every request (path + decoded Basic Auth) so tests can assert
what the worker sent. Modes: "ok", "garbage" (unreadable powerstate
body), "hang" (slow remotecontrol answers). Optional Basic Auth
expectation answers 401 to anything else. No network beyond loopback.
"""
from __future__ import annotations

import base64
import json
import ssl
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse


class FakeOpenWebif:
    def __init__(self, port: int = 0, tls_cert: str | None = None, tls_key: str | None = None):
        self.instandby = False
        self.mode = "ok"
        self.expect_user: str | None = None
        self.expect_pass: str | None = None
        self.requests: list[dict] = []
        self._lock = threading.Lock()
        outer = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):  # keep test output clean
                pass

            def _send(self, code: int, body: bytes, ctype="application/json"):
                try:
                    self.send_response(code)
                    self.send_header("Content-Type", ctype)
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass

            def do_GET(self):
                parsed = urlparse(self.path)
                query = parse_qs(parsed.query)
                auth = None
                header = self.headers.get("Authorization", "")
                if header.startswith("Basic "):
                    try:
                        auth = base64.b64decode(header[6:]).decode()
                    except Exception:
                        auth = "<bad>"
                with outer._lock:
                    outer.requests.append({"path": self.path, "route": parsed.path,
                                           "query": query, "auth": auth})
                if outer.expect_user is not None:
                    if auth != f"{outer.expect_user}:{outer.expect_pass}":
                        return self._send(401, b"Unauthorized", "text/plain")
                if outer.mode == "hang" and parsed.path == "/api/remotecontrol":
                    time.sleep(4)
                if parsed.path == "/api/powerstate":
                    if outer.mode == "garbage":
                        return self._send(200, b"banana{{not json")
                    return self._send(200, json.dumps({"instandby": outer.instandby}).encode())
                if parsed.path in ("/api/remotecontrol", "/web/vol"):
                    return self._send(200, b'{"result":true}')
                return self._send(404, b"not found", "text/plain")

        self.server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
        self.port = self.server.server_address[1]
        if tls_cert and tls_key:
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(tls_cert, tls_key)
            self.server.socket = ctx.wrap_socket(self.server.socket, server_side=True)
        self._thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def start(self):
        self._thread.start()

    def stop(self):
        self.server.shutdown()
        self.server.server_close()

    # -- assertions -------------------------------------------------------------

    def paths(self):
        with self._lock:
            return [r["path"] for r in self.requests]

    def has(self, path: str) -> bool:
        return path in self.paths()

    def count(self, path: str) -> int:
        return self.paths().count(path)

    def clear(self):
        with self._lock:
            self.requests.clear()
