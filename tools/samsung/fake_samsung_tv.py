#!/usr/bin/env python3
"""Fake Samsung Tizen TV for testing samsung_worker without a real TV.

Speaks the TV's own local protocols on loopback:
  - WebSocket remote (ws:// and wss://): ms.channel.connect / unauthorized,
    ms.remote.control keys (Click/Press/Release recorded).
  - Consumer IP Control JSON-RPC over HTTPS (:1515/:1516 roles): token
    pairing with an "Allow" delay, power, states, volume, mute, inputs,
    remote keys, and injectable failures (-32001, -32601, revoked tokens,
    hangs).
  - REST device info (:8001 role): PowerState, model, wifiMac.
  - UPnP RenderingControl (:9197 role): Get/Set volume and mute.

Standard library only (plus openssl for an ephemeral self-signed cert).
Tokens are generated per run and never printed.
"""
from __future__ import annotations

import base64
import hashlib
import json
import os
import secrets
import shutil
import socket
import ssl
import struct
import subprocess
import tempfile
import threading
import time

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def make_self_signed_cert(cert_dir: str) -> tuple[str, str]:
    key = os.path.join(cert_dir, "key.pem")
    cert = os.path.join(cert_dir, "cert.pem")
    exe = shutil.which("openssl")
    if not exe:
        raise RuntimeError("openssl is required to make the fake TV certificate")
    subprocess.run(
        [exe, "req", "-x509", "-newkey", "rsa:2048", "-keyout", key, "-out", cert,
         "-days", "2", "-nodes", "-subj", "/CN=Samsung Tizen TV"],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    return cert, key


def ws_handshake(sock: socket.socket) -> str | None:
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = sock.recv(4096)
        if not chunk:
            return None
        data += chunk
        if len(data) > 16384:
            return None
    head = data.split(b"\r\n\r\n", 1)[0].decode("latin1")
    key = None
    for line in head.split("\r\n")[1:]:
        if line.lower().startswith("sec-websocket-key:"):
            key = line.split(":", 1)[1].strip()
    if not key:
        return None
    accept = base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()
    resp = (
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\n"
        f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
    )
    sock.sendall(resp.encode())
    # Return the request head so the caller can read the path/query.
    return head.split("\r\n", 1)[0]


def ws_send_frame(sock: socket.socket, opcode: int, payload: bytes) -> bool:
    try:
        if len(payload) < 126:
            hdr = bytes([0x80 | opcode, len(payload)])
        elif len(payload) < 65536:
            hdr = bytes([0x80 | opcode, 126]) + struct.pack(">H", len(payload))
        else:
            hdr = bytes([0x80 | opcode, 127]) + struct.pack(">Q", len(payload))
        sock.sendall(hdr + payload)
        return True
    except OSError:
        return False


def ws_send_text(sock: socket.socket, text: str) -> bool:
    return ws_send_frame(sock, 0x1, text.encode())


def ws_recv_frame(sock: socket.socket) -> tuple[int, bytes] | None:
    def exact(n: int) -> bytes | None:
        data = b""
        while len(data) < n:
            chunk = sock.recv(n - len(data))
            if not chunk:
                return None
            data += chunk
        return data

    head = exact(2)
    if not head:
        return None
    opcode = head[0] & 0x0F
    masked = head[1] & 0x80
    plen = head[1] & 0x7F
    if plen == 126:
        raw = exact(2)
        if raw is None:
            return None
        plen = struct.unpack(">H", raw)[0]
    elif plen == 127:
        raw = exact(8)
        if raw is None:
            return None
        plen = struct.unpack(">Q", raw)[0]
    mask = exact(4) if masked else None
    payload = exact(plen) if plen else b""
    if payload is None:
        return None
    if mask:
        payload = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
    return opcode, payload


def read_http_request(conn: socket.socket) -> tuple[str, dict[str, str], bytes] | None:
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = conn.recv(4096)
        if not chunk:
            return None
        data += chunk
        if len(data) > 65536:
            return None
    head, rest = data.split(b"\r\n\r\n", 1)
    lines = head.decode("latin1").split("\r\n")
    method_line = lines[0]
    headers: dict[str, str] = {}
    for line in lines[1:]:
        if ":" in line:
            k, v = line.split(":", 1)
            headers[k.strip().lower()] = v.strip()
    clen = int(headers.get("content-length", "0") or "0")
    body = rest
    while len(body) < clen:
        chunk = conn.recv(4096)
        if not chunk:
            break
        body += chunk
    return method_line, headers, body[:clen]


def http_response(conn: socket.socket, status: int, body: bytes, ctype: str = "application/json") -> None:
    reason = {200: "OK", 404: "Not Found"}.get(status, "OK")
    head = (
        f"HTTP/1.1 {status} {reason}\r\nContent-Type: {ctype}\r\n"
        f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n"
    )
    conn.sendall(head.encode() + body)


class FakeSamsungTV:
    def __init__(
        self,
        ws_port: int,
        ws1_port: int | None = None,
        ip_ports=(1516,),
        rest_port: int | None = None,
        upnp_port: int | None = None,
        mac: str = "AA:BB:CC:11:22:33",
        model: str = "24_LUBTL_ATSC",
        power: str = "on",
        volume: int = 25,
        muted: bool = False,
        input_source: str = "HDMI1",
    ) -> None:
        self.ws_port = ws_port
        self.ws1_port = ws1_port
        self.ip_ports = tuple(ip_ports)  # caller-chosen free ports standing in for 1515/1516
        self.rest_port = rest_port
        self.upnp_port = upnp_port
        self.mac = mac
        self.model = model
        self.power = power  # "on" | "standby"
        self.volume = volume
        self.muted = muted
        self.input_source = input_source

        self.ws_token: str | None = None
        self.ip_token: str | None = None
        self.ws_tokens_issued = 0
        self.ip_tokens_issued = 0
        self.allow_delay = 0.25
        self.connect_delay = 0.5                     # saved token; long enough to fail a send that doesn't wait
        self.deny_ws = False
        self.perm_unsupported: set[str] = set()      # methods answering -32001
        self.temp_not_found: set[str] = set()        # methods answering -32601
        self.hang_methods: set[str] = set()
        self.keys: list[dict] = []                   # {cmd,data}
        self.ip_calls: list[dict] = []               # {port,method,params}
        self.ws_connects = 0

        self._lock = threading.Lock()
        self._clients: list[socket.socket] = []
        self._servers: list[socket.socket] = []
        self._stop = threading.Event()
        self._tmpdir = tempfile.mkdtemp(prefix="fake-samsung-")
        self._cert, self._key = make_self_signed_cert(self._tmpdir)
        self._threads: list[threading.Thread] = []

    # -- lifecycle -----------------------------------------------------------

    def start(self) -> None:
        self._start_ws(self.ws_port, tls=True)
        if self.ws1_port:
            self._start_ws(self.ws1_port, tls=False)
        for p in self.ip_ports:
            self._start_ip(p)
        if self.rest_port:
            self._spawn(self.rest_port, self._handle_rest_client, tls=False)
        if self.upnp_port:
            self._spawn(self.upnp_port, self._handle_upnp_client, tls=False)

    def stop(self) -> None:
        self._stop.set()
        for s in self._clients + self._servers:
            try:
                s.close()
            except OSError:
                pass
        shutil.rmtree(self._tmpdir, ignore_errors=True)

    def _track(self, sock: socket.socket) -> None:
        with self._lock:
            self._clients.append(sock)

    def drop_ws_clients(self) -> None:
        with self._lock:
            clients = list(self._clients)
        for s in clients:
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                s.close()
            except OSError:
                pass

    def _listen(self, port: int) -> socket.socket:
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("127.0.0.1", port))
        srv.listen(16)
        srv.settimeout(0.5)
        self._servers.append(srv)
        return srv

    def _spawn(self, port: int, handler, tls: bool) -> None:
        srv = self._listen(port)

        def loop() -> None:
            while not self._stop.is_set():
                try:
                    conn, _ = srv.accept()
                except socket.timeout:
                    continue
                except OSError:
                    return
                self._track(conn)
                threading.Thread(target=handler, args=(conn, tls), daemon=True).start()

        t = threading.Thread(target=loop, daemon=True)
        t.start()
        self._threads.append(t)

    def _start_ws(self, port: int, tls: bool) -> None:
        self._spawn(port, self._handle_ws_client, tls)

    def _start_ip(self, port: int) -> None:
        self._spawn(port, self._handle_ip_client, tls=True)

    def _tls_context(self) -> ssl.SSLContext:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(self._cert, self._key)
        return ctx

    # -- WebSocket remote ------------------------------------------------------

    def rotate_ws_token(self) -> None:
        with self._lock:
            self.ws_token = secrets.token_hex(8)

    def _handle_ws_client(self, conn: socket.socket, tls: bool) -> None:
        try:
            if tls:
                conn = self._tls_context().wrap_socket(conn, server_side=True)
                self._track(conn)
            conn.settimeout(30)
            request_line = ws_handshake(conn)
            if request_line is None:
                return
            from urllib.parse import urlparse, parse_qs

            query = parse_qs(urlparse(request_line.split(" ")[1]).query)
            token = (query.get("token") or [None])[0]
            with self._lock:
                current = self.ws_token
            if token is None:
                if self.deny_ws:
                    ws_send_text(conn, json.dumps({"event": "ms.channel.unauthorized", "data": {}}))
                    return
                time.sleep(self.allow_delay)
                with self._lock:
                    self.ws_token = secrets.token_hex(8)
                    self.ws_tokens_issued += 1
                    new_token = self.ws_token
                ws_send_text(conn, json.dumps({
                    "event": "ms.channel.connect",
                    "data": {"token": new_token, "name": "[TV] Samsung"},
                }))
            elif token == current:
                time.sleep(self.connect_delay)
                ws_send_text(conn, json.dumps({
                    "event": "ms.channel.connect",
                    "data": {"name": "[TV] Samsung"},
                }))
            else:
                ws_send_text(conn, json.dumps({"event": "ms.channel.unauthorized", "data": {}}))
                return
            with self._lock:
                self.ws_connects += 1
            while not self._stop.is_set():
                frame = ws_recv_frame(conn)
                if frame is None:
                    return
                opcode, payload = frame
                if opcode == 0x9:
                    ws_send_frame(conn, 0xA, payload)
                elif opcode == 0x8:
                    return
                elif opcode == 0x1:
                    try:
                        msg = json.loads(payload.decode("utf-8", "replace"))
                    except ValueError:
                        continue
                    if msg.get("method") == "ms.remote.control":
                        params = msg.get("params") or {}
                        with self._lock:
                            self.keys.append({
                                "cmd": params.get("Cmd", ""),
                                "data": params.get("DataOfCmd", ""),
                            })
        except (OSError, ssl.SSLError):
            return
        finally:
            try:
                conn.close()
            except OSError:
                pass

    # -- REST device info --------------------------------------------------------

    def _handle_rest_client(self, conn: socket.socket, tls: bool) -> None:
        try:
            conn.settimeout(10)
            req = read_http_request(conn)
            if req is None:
                return
            device = {
                "name": "[TV] Samsung",
                "model": self.model,
                "modelName": "GQ55Q80RATXZG",
                "wifiMac": self.mac,
                "ethMac": self.mac,
                "PowerState": self.power,
            }
            http_response(conn, 200, json.dumps({"device": device}).encode())
        except OSError:
            return
        finally:
            try:
                conn.close()
            except OSError:
                pass

    # -- IP Control --------------------------------------------------------------

    def rotate_ip_token(self) -> None:
        with self._lock:
            self.ip_token = secrets.token_hex(16)

    def _ip_error(self, code: int, message: str) -> bytes:
        return json.dumps({
            "jsonrpc": "2.0", "id": 1,
            "error": {"code": code, "message": message},
        }).encode()

    def _handle_ip_client(self, conn: socket.socket, tls: bool) -> None:
        try:
            conn = self._tls_context().wrap_socket(conn, server_side=True)
            self._track(conn)
            conn.settimeout(30)
            req = read_http_request(conn)
            if req is None:
                return
            _line, _headers, body = req
            try:
                msg = json.loads(body.decode("utf-8", "replace"))
            except ValueError:
                http_response(conn, 400, b"{}")
                return
            method = msg.get("method", "")
            params = msg.get("params") or {}
            if not isinstance(params, dict):
                params = {}
            with self._lock:
                self.ip_calls.append({"method": method, "params": dict(params)})
            if method in self.hang_methods:
                time.sleep(30)
                return
            if method == "createAccessToken":
                time.sleep(self.allow_delay)
                with self._lock:
                    self.ip_token = secrets.token_hex(16)
                    self.ip_tokens_issued += 1
                    tok = self.ip_token
                http_response(conn, 200, json.dumps({
                    "jsonrpc": "2.0", "id": 1, "result": {"AccessToken": tok},
                }).encode())
                return
            with self._lock:
                current = self.ip_token
            if not current or params.get("AccessToken") != current:
                http_response(conn, 200, self._ip_error(-32010, "Unauthorized"))
                return
            if method in self.perm_unsupported:
                http_response(conn, 200, self._ip_error(-32001, "Not supported on this model"))
                return
            if method in self.temp_not_found:
                http_response(conn, 200, self._ip_error(-32601, "Method not found"))
                return
            result = self._ip_method(method, params)
            if isinstance(result, int):
                http_response(conn, 200, self._ip_error(result, "error"))
                return
            http_response(conn, 200, json.dumps({
                "jsonrpc": "2.0", "id": 1, "result": result,
            }).encode())
        except (OSError, ssl.SSLError):
            return
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def _ip_method(self, method: str, params: dict) -> dict | int:
        with self._lock:
            if method == "powerControl":
                want = params.get("power")
                if want == "powerOn":
                    self.power = "on"
                    return {"power": "powerOn"}
                if want == "powerOff":
                    self.power = "standby"
                    return {"power": "powerOff"}
                return {"power": "powerOn" if self.power == "on" else "powerOff"}
            if method == "getTVStates":
                return {
                    "volume": self.volume,
                    "mute": "muteOn" if self.muted else "muteOff",
                    "inputSource": self.input_source,
                    "speakerSelect": "Internal",
                    "pictureMode": "Standard",
                    "soundMode": "Standard",
                }
            if method == "directVolumeControl":
                if "volume" in params:
                    self.volume = max(0, min(100, int(params["volume"])))
                return {"volume": self.volume}
            if method == "volumeUpDnControl":
                if params.get("control") == "volumeUp":
                    self.volume = min(100, self.volume + 1)
                elif params.get("control") == "volumeDn":
                    self.volume = max(0, self.volume - 1)
                return {"volume": self.volume}
            if method == "muteControl":
                if "mute" in params:
                    self.muted = params["mute"] == "muteOn"
                return {"mute": "muteOn" if self.muted else "muteOff"}
            if method == "inputSourceControl":
                src = str(params.get("inputSource", ""))
                if src not in ("TV", "HDMI1", "HDMI2", "HDMI3", "HDMI4"):
                    return -32003
                self.input_source = src
                return {"inputSource": src}
            if method == "remoteKeyControl":
                self.keys.append({"cmd": "Click", "data": str(params.get("remoteKey", "")), "via": "ip"})
                return {}
            if method == "getDeviceInformation":
                return -32601
            return -32601

    # -- UPnP RenderingControl -----------------------------------------------------

    def _handle_upnp_client(self, conn: socket.socket, tls: bool) -> None:
        try:
            conn.settimeout(10)
            req = read_http_request(conn)
            if req is None:
                return
            _line, headers, body = req
            action = headers.get("soapaction", "")
            text = body.decode("utf-8", "replace")
            with self._lock:
                if "GetVolume" in action:
                    inner = f"<CurrentVolume>{self.volume}</CurrentVolume>"
                elif "GetMute" in action:
                    inner = f"<CurrentMute>{1 if self.muted else 0}</CurrentMute>"
                elif "SetVolume" in action:
                    import re
                    m = re.search(r"<DesiredVolume>(\d+)</DesiredVolume>", text)
                    if m:
                        self.volume = max(0, min(100, int(m.group(1))))
                    inner = ""
                elif "SetMute" in action:
                    self.muted = "<DesiredMute>1</DesiredMute>" in text
                    inner = ""
                else:
                    inner = ""
            xml = (
                '<?xml version="1.0" encoding="utf-8"?>'
                '<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/">'
                f"<s:Body>{inner}</s:Body></s:Envelope>"
            )
            http_response(conn, 200, xml.encode(), ctype='text/xml; charset="utf-8"')
        except OSError:
            return
        finally:
            try:
                conn.close()
            except OSError:
                pass

    # -- test helpers ---------------------------------------------------------------

    def key_count(self, data: str, cmd: str = "Click") -> int:
        with self._lock:
            return sum(1 for k in self.keys if k.get("data") == data and k.get("cmd") == cmd)

    def ip_call_count(self, method: str, **param_match) -> int:
        with self._lock:
            n = 0
            for c in self.ip_calls:
                if c["method"] != method:
                    continue
                if all(c["params"].get(k) == v for k, v in param_match.items()):
                    n += 1
            return n

    def wait_for_key(self, data: str, cmd: str = "Click", timeout: float = 8.0, since: int = 0) -> bool:
        end = time.time() + timeout
        while time.time() < end:
            with self._lock:
                if any(k.get("data") == data and k.get("cmd") == cmd for k in self.keys[since:]):
                    return True
            time.sleep(0.05)
        return False

    def wait_for_ip_call(self, method: str, timeout: float = 8.0, since: int = 0, **param_match) -> bool:
        end = time.time() + timeout
        while time.time() < end:
            with self._lock:
                calls = self.ip_calls[since:]
            if any(
                c["method"] == method and all(c["params"].get(k) == v for k, v in param_match.items())
                for c in calls
            ):
                return True
            time.sleep(0.05)
        return False
