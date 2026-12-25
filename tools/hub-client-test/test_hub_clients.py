#!/usr/bin/env python3
"""Protocol tests for the shared hub clients (webui/hub_ltcp.c, hub_hbus.c).

Fake servers stand in for hal (LTCP on 127.0.0.1:16716) and the engine (HBus
WebSocket on 127.0.0.1:8088); tools/hub-client-test/hub_probe.c drives the real
client code against them.  Each test covers one behaviour the Phase A build
promises:

  * a complete payload, and a binary tail (--bin-hex)
  * the peer closing mid-reply, and never replying (the deadline fires)
  * reconnecting after a server restart
  * a Bluetooth report sequence over ONE connection
  * id matching with a broadcast in between, ping/pong
  * a drop before the reply: outcome unknown, never a success

Run:  python3 -m unittest tools/hub-client-test/test_hub_clients.py
(the suite runner builds hub_probe first; see tools/ci/run_suites.sh)
"""

import json
import os
import socket
import struct
import subprocess
import time
import sys
import tempfile
import threading
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))

LTCP_PORT = 16716
HBUS_PORT = 8088

HUB_LTCP_OK = 0
HUB_LTCP_CONNECT_FAILED = 1
HUB_LTCP_SEND_FAILED = 2
HUB_LTCP_BAD_REPLY = 3
HUB_LTCP_REFUSED = 4
HUB_LTCP_TIMED_OUT = 5
HUB_LTCP_UNKNOWN = 6

HUB_HBUS_OK = 0
HUB_HBUS_NOT_SENT = 1
HUB_HBUS_UNKNOWN = 2


# --- LTCP framing (the mirror of hub_ltcp.c) --------------------------------

def encode_ltcp(payload: bytes) -> bytes:
    primary = bytes([0xFF, 0x08, 0x00, 0x01, 0x01, 0x02])
    n = len(payload)
    if n > 63:
        secondary = bytes([0x01, 0x80 | 0x40 | ((n >> 8) & 0x3F), n & 0xFF])
    else:
        secondary = bytes([0x01, 0x80 | n])
    stream = primary + secondary + payload
    out = bytearray()
    for i in range(0, len(stream), 64):
        frame = stream[i:i + 64]
        out += frame + b"\x00" * (64 - len(frame))
    return bytes(out)


def decode_ltcp(buf: bytes):
    """Returns (payload, complete).  Mirrors decode_ltcp_payload()."""
    if len(buf) < 4 or buf[0] != 0xFF:
        return None, False
    param_count = buf[3] & 0x3F
    pos = 4
    packets = 0
    for _ in range(param_count):
        if pos >= len(buf):
            return None, False
        tag = buf[pos]
        pos += 1
        plen = tag & 0x3F
        if plen == 0:
            while pos < len(buf) and buf[pos] != 0:
                pos += 1
            if pos >= len(buf):
                return None, False
            pos += 1
        else:
            if pos + plen > len(buf):
                return None, False
            packets = int.from_bytes(buf[pos:pos + plen], "big")
            pos += plen
    if packets == 0:
        return None, False
    packets -= 1
    payload = bytearray()
    while packets > 0 and pos + 2 <= len(buf):
        next_frame = ((pos // 64) + 1) * 64
        if next_frame > pos and next_frame < len(buf) and all(b == 0 for b in buf[pos:next_frame]):
            pos = next_frame
        if pos + 2 > len(buf):
            return None, False
        pos += 1
        hdr = buf[pos]
        pos += 1
        if hdr & 0x40:
            if pos >= len(buf):
                return None, False
            chunk = ((hdr & 0x3F) << 8) | buf[pos]
            pos += 1
        else:
            chunk = hdr & 0x3F
        if pos + chunk > len(buf):
            return None, False
        payload += buf[pos:pos + chunk]
        pos += chunk
        packets -= 1
    if packets > 0:
        return None, False
    return bytes(payload), True


class LtcpServer(threading.Thread):
    """One fake hal: a scripted reply per accepted connection."""

    def __init__(self, script):
        super().__init__(daemon=True)
        self.script = script
        self.connections = 0
        self.requests = []
        self.ready = threading.Event()
        self.stop_flag = threading.Event()
        self._lock = threading.Lock()
        self._conns = set()
        self._serve_threads = set()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", LTCP_PORT))
        self.sock.listen(4)
        self.sock.settimeout(0.2)

    def run(self):
        self.ready.set()
        while not self.stop_flag.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            self.connections += 1
            thread = threading.Thread(target=self.serve, args=(conn,), daemon=True)
            with self._lock:
                self._conns.add(conn)
                self._serve_threads.add(thread)
            thread.start()
        try:
            self.sock.close()
        except OSError:
            pass

    def serve(self, conn):
        """One connection, as many commands as the client sends on it."""
        try:
            conn.settimeout(10)
            if not conn.recv(1):
                return
            buf = bytearray()
            while True:
                payload = None
                while payload is None:
                    chunk = conn.recv(4096)
                    if not chunk:
                        return
                    buf += chunk
                    candidate, complete = decode_ltcp(bytes(buf))
                    if complete:
                        payload = candidate
                        buf = bytearray()
                self.requests.append(payload)
                action = self.script(payload, len(self.requests) - 1, conn)
                if action is None:
                    return
                conn.sendall(action)
        except OSError:
            pass
        finally:
            with self._lock:
                self._conns.discard(conn)
                self._serve_threads.discard(threading.current_thread())
            try:
                conn.close()
            except OSError:
                pass

    def stop(self):
        # Deterministic shutdown: the old join(2) could time out and return
        # while the accept thread (and its listen socket) and serve threads
        # were still alive, so the next server on this port raced them.
        # Close the listen socket, join the accept thread, then close every
        # live connection so serve threads wake and can be joined too.
        self.stop_flag.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self.join(5)
        with self._lock:
            conns = list(self._conns)
            threads = list(self._serve_threads)
        for conn in conns:
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                conn.close()
            except OSError:
                pass
        for thread in threads:
            if thread is not threading.current_thread():
                thread.join(5)


# --- HBus (WebSocket) -------------------------------------------------------

def recv_exact(conn, length):
    chunks = bytearray()
    while len(chunks) < length:
        chunk = conn.recv(length - len(chunks))
        if not chunk:
            raise RuntimeError("client disconnected")
        chunks.extend(chunk)
    return bytes(chunks)


def recv_frame(conn):
    first, second = recv_exact(conn, 2)
    opcode = first & 0x0F
    length = second & 0x7F
    if length == 126:
        length = struct.unpack("!H", recv_exact(conn, 2))[0]
    elif length == 127:
        length = struct.unpack("!Q", recv_exact(conn, 8))[0]
    masked = bool(second & 0x80)
    mask = recv_exact(conn, 4) if masked else b""
    payload = bytearray(recv_exact(conn, length))
    if masked:
        for index in range(length):
            payload[index] ^= mask[index & 3]
    return opcode, bytes(payload)


def frame(opcode, payload, fin=True):
    first = opcode | (0x80 if fin else 0)
    length = len(payload)
    if length < 126:
        header = bytes((first, length))
    elif length <= 65535:
        header = bytes((first, 126)) + struct.pack("!H", length)
    else:
        header = bytes((first, 127)) + struct.pack("!Q", length)
    return header + payload


HANDSHAKE = (
    b"HTTP/1.1 101 Switching Protocols\r\n"
    b"Upgrade: websocket\r\n"
    b"Connection: Upgrade\r\n\r\n"
)


class HbusServer(threading.Thread):
    def __init__(self, script):
        super().__init__(daemon=True)
        self.script = script
        self.connections = 0
        self.ready = threading.Event()
        self.stop_flag = threading.Event()
        self._lock = threading.Lock()
        self._conns = set()
        self._serve_threads = set()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", HBUS_PORT))
        self.sock.listen(4)
        self.sock.settimeout(0.2)

    def run(self):
        self.ready.set()
        while not self.stop_flag.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            self.connections += 1
            thread = threading.Thread(target=self.serve, args=(conn,), daemon=True)
            with self._lock:
                self._conns.add(conn)
                self._serve_threads.add(thread)
            thread.start()
        try:
            self.sock.close()
        except OSError:
            pass

    def serve(self, conn):
        try:
            conn.settimeout(10)
            request = bytearray()
            while b"\r\n\r\n" not in request:
                chunk = conn.recv(1024)
                if not chunk:
                    return
                request.extend(chunk)
            conn.sendall(HANDSHAKE)
            opcode, body = recv_frame(conn)
            if opcode != 0x1:
                return
            command = json.loads(body)
            self.script(conn, command)
        except (OSError, RuntimeError, ValueError):
            pass
        finally:
            with self._lock:
                self._conns.discard(conn)
                self._serve_threads.discard(threading.current_thread())
            try:
                conn.close()
            except OSError:
                pass

    def stop(self):
        # As LtcpServer.stop: settle every thread before returning, so the
        # next server on this port never races a live predecessor.
        self.stop_flag.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self.join(5)
        with self._lock:
            conns = list(self._conns)
            threads = list(self._serve_threads)
        for conn in conns:
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                conn.close()
            except OSError:
                pass
        for thread in threads:
            if thread is not threading.current_thread():
                thread.join(5)


# --- A faithful stock hal ----------------------------------------------------
#
# hal's per-connection parser (libhal_socket_handler / _parse_primary_packet /
# _parse_secondary_packet / libhal_hbus_command, decompiled in
# re/reports/hal.md) does not read 64-byte frames.  It reads a request by its
# declared lengths -- primary header + parameters, then one secondary packet
# per payload chunk -- and only tolerates frame padding for the FIRST request
# on a connection:
#
#   * a request that starts with 0x00 makes it skip the leading zeros and
#     flips a per-connection state that, from then on, consumes "the rest of
#     the 64-byte frame" after every primary header and every secondary
#     packet, and pads its own replies out to 64-byte frames;
#   * at that first skip, while its state was still clean, it also pads its
#     previous reply out to a frame boundary by writing
#     64 - last_reply_write_len zero bytes to the client -- an arithmetic
#     that underflows (and the handler cannot survive) once that reply was
#     longer than one frame, which a bthid.status reply always is;
#   * a body whose head is not one JSON value, or that lacks "id"/"cmd", is
#     answered {"id":"(unknown)","code":400} ("can't parse/unpack json
#     request", cmd "(unknown)").
#
# The clients under test must therefore send each request contiguously, the
# way the engine's own client (tasks/hal/core/ltcp.lua) does.  A client that
# zero-pads its request stream out to 64-byte frames works only while every
# command opens its own connection -- which is what codex_hal_ltcp always
# did, and what hub_ltcp_sequence(one_connection=1) stopped doing (#574).

def json_head_length(body):
    """Where hal's json_loadb(..., JSON_DISABLE_EOF_CHECK) ends the JSON."""
    i = 0
    n = len(body)
    while i < n and body[i:i + 1] != b"{":
        i += 1
    if i >= n:
        return None
    depth = 0
    in_str = False
    esc = False
    for j in range(i, n):
        c = body[j:j + 1]
        if in_str:
            if esc:
                esc = False
            elif c == b"\\":
                esc = True
            elif c == b'"':
                in_str = False
            continue
        if c == b'"':
            in_str = True
        elif c in (b"{", b"["):
            depth += 1
        elif c in (b"}", b"]"):
            depth -= 1
            if depth == 0:
                return j + 1
    return None


def hal_reply_frame(mid, payload):
    """hal's reply: primary header + one secondary packet per <=62/1022-byte
    chunk, unpadded while the connection state is clean."""
    cap = 1022
    chunks = [payload[i:i + cap] for i in range(0, len(payload), cap)] or [b""]
    out = bytes([0xFF, 0x08, mid | 0x80, 0x01, 0x01, 1 + len(chunks)])
    for seq, chunk in enumerate(chunks):
        ln = len(chunk)
        if ln > 63:
            out += bytes([seq & 0x3F, 0x80 | 0x40 | ((ln >> 8) & 0x3F), ln & 0xFF])
        else:
            out += bytes([seq & 0x3F, 0x80 | ln])
        out += chunk
    return out


class ConnectionDied(Exception):
    pass


class FaithfulHalConnection(threading.Thread):
    def __init__(self, conn, server):
        super().__init__(daemon=True)
        self.conn = conn
        self.server = server
        self.buf = b""
        self.state = 0          # hal conn+8: 0 until a request starts with 0x00
        self.last_write = 0     # hal conn+0xc: bytes of the last reply write
        self.counter = 0         # hal packet+0x14: bytes read of this frame
        self.events = []

    def read_exact(self, n):
        while len(self.buf) < n:
            chunk = self.conn.recv(65536)
            if not chunk:
                raise ConnectionDied()
            self.buf += chunk
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def read_byte(self):
        self.counter += 1
        return self.read_exact(1)[0]

    def write(self, data):
        self.conn.sendall(data)
        self.last_write = len(data)

    def decode_param(self):
        """hal's FUN_00417b58: one primary parameter."""
        tag = self.read_byte()
        if tag & 0x40:
            lo = self.read_byte()
            length = ((tag & 0x3F) << 8) | lo
        else:
            length = tag & 0x3F
        if tag & 0x80:
            if length:
                data = self.read_exact(length)
                self.counter += length
                return ("bytes", data)
            out = b""
            while True:
                c = self.read_byte()
                if c == 0:
                    break
                out += bytes([c])
            return ("str", out)
        if length == 1:
            return ("int", self.read_byte())
        if length == 2:
            data = self.read_exact(2)
            self.counter += 2
            return ("int", int.from_bytes(data, "big"))
        if length == 4:
            data = self.read_exact(4)
            self.counter += 4
            return ("int", int.from_bytes(data, "big"))
        if length == 0:
            return ("int", 0)
        data = self.read_exact(length)
        self.counter += length
        return ("bytes", data)

    def parse_primary(self):
        self.counter = 0
        first = self.read_byte()
        if first == 0:
            self.events.append("zero_skip")
            if self.state == 0 and self.last_write != 0:
                pad = 64 - self.last_write
                if pad > 0:
                    self.events.append("reply_pad_write:%d" % pad)
                    self.write(b"\x00" * pad)
                else:
                    # 64 - last_write underflows; hal's connection handler
                    # cannot run this as written.  What the client can
                    # observe either way: the connection is destroyed.
                    self.events.append("reply_pad_underflow:last_write=%d" % self.last_write)
                    raise ConnectionDied()
            while first == 0:
                first = self.read_byte()
            self.state = 1
            self.counter = 1
        if first != 0xFF:
            self.events.append("service_id_invalid:0x%02x" % first)
            raise ConnectionDied()
        cmd = self.read_byte()
        if 10 <= cmd <= 254:
            self.events.append("command_id_invalid:0x%02x" % cmd)
            raise ConnectionDied()
        mid = self.read_byte() & 0x7F
        pcount = self.read_byte() & 0x7F
        params = [self.decode_param() for _ in range(pcount)]
        if self.state:
            rest = 64 - self.counter
            if rest > 0:
                self.events.append("primary_frame_consume:%d" % rest)
                self.read_exact(rest)
            elif rest < 0:
                self.events.append("primary_frame_consume_underflow:%d" % rest)
                raise ConnectionDied()
        return cmd, mid, params

    def parse_command_body(self, chunks):
        body = b""
        for _ in range(chunks):
            self.counter = 0
            seq = self.read_byte() & 0x7F
            tag = self.read_byte()
            if tag & 0x40:
                lo = self.read_byte()
                length = ((tag & 0x3F) << 8) | lo
            else:
                length = tag & 0x3F
            if not (tag & 0x80):
                self.events.append("secondary_not_payload:seq=%d,tag=0x%02x" % (seq, tag))
                raise ConnectionDied()
            data = self.read_exact(length)
            self.counter += length
            if self.state:
                rest = 64 - self.counter
                if rest > 0:
                    self.events.append("secondary_frame_consume:%d" % rest)
                    self.read_exact(rest)
                elif rest < 0:
                    self.events.append("secondary_frame_consume_underflow:%d" % rest)
                    raise ConnectionDied()
            body += data
        return body

    def run(self):
        try:
            hello = self.read_exact(1)[0]
            if not (1 <= hello <= 6):
                self.events.append("unknown_source:0x%02x" % hello)
                return
            self.server.hellos.append(hello)
            while True:
                cmd, mid, params = self.parse_primary()
                if cmd != 8:
                    self.events.append("unhandled_opcode:%d" % cmd)
                    raise ConnectionDied()
                chunks = params[0][1] - 1 if params else 0
                body = self.parse_command_body(chunks)
                request = {"events": list(self.events), "body": body}
                self.events = []
                self.server.requests.append(request)
                head = json_head_length(body)
                req = None
                if head is not None:
                    try:
                        req = json.loads(body[:head])
                    except ValueError:
                        req = None
                if req is None or not isinstance(req, dict) or \
                        "id" not in req or not isinstance(req.get("cmd"), str):
                    self.events.append("cant_parse_or_unpack_json_request")
                    reply = b'{"id":"(unknown)","code":400}'
                else:
                    reply = self.server.answer(req, body[head:], self)
                if reply is None:
                    return
                frame = hal_reply_frame(mid, reply)
                if self.server.split_replies and len(frame) > 8:
                    half = len(frame) // 2
                    self.write(frame[:half])
                    time.sleep(0.01)
                    self.write(frame[half:])
                else:
                    self.write(frame)
        except ConnectionDied:
            pass
        except OSError:
            pass
        finally:
            self.server.deaths.append(len(self.server.requests))
            try:
                self.conn.close()
            except OSError:
                pass


class FaithfulHalServer(threading.Thread):
    """One stock hal: bthid.status / bthid.report over the real parser.

    answer(req, binary, conn) returns the reply bytes; the default speaks
    hal's Bluetooth HID dialect: a status reply with the descriptor name,
    a boolean connected, BlueZ's lowercase bdaddr and extra fields, and a
    report reply of {"id":N,"code":200}.
    """

    def __init__(self, status_connected=True, status_bdaddr="aa:bb:cc:dd:ee:ff",
                 split_replies=False, answer=None):
        super().__init__(daemon=True)
        self.requests = []
        self.hellos = []
        self.deaths = []
        self.reports = []
        self.split_replies = split_replies
        self.status_connected = status_connected
        self.status_bdaddr = status_bdaddr
        self.answer_fn = answer
        self.ready = threading.Event()
        self.stop_flag = threading.Event()
        self._lock = threading.Lock()
        self._conns = []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", LTCP_PORT))
        self.sock.listen(4)
        self.sock.settimeout(0.2)
        self.accepted = 0

    def answer(self, req, binary, conn):
        if self.answer_fn is not None:
            return self.answer_fn(req, binary, conn)
        cmd = req.get("cmd")
        rid = req.get("id", 1)
        if cmd == "bthid.status":
            data = {"type": "Harmony Keyboard", "connected": bool(self.status_connected)}
            if self.status_connected:
                data["bdaddr"] = self.status_bdaddr
            # hal's status can also carry the pairing state as an extra field.
            data["pinrequest"] = False
            return json.dumps({"id": rid, "code": 200, "data": data},
                              separators=(",", ":")).encode()
        if cmd == "bthid.report":
            if not binary:
                return b'{"id":' + str(rid).encode() + b',"code":500}'
            self.reports.append(binary)
            return b'{"id":' + str(rid).encode() + b',"code":200}'
        return json.dumps({"id": rid, "code": 404},
                          separators=(",", ":")).encode()

    def run(self):
        self.ready.set()
        while not self.stop_flag.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            self.accepted += 1
            handler = FaithfulHalConnection(conn, self)
            with self._lock:
                self._conns.append(handler)
            handler.start()
        with self._lock:
            conns = list(self._conns)
        for conn in conns:
            try:
                conn.conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                conn.conn.close()
            except OSError:
                pass
        try:
            self.sock.close()
        except OSError:
            pass

    def stop(self):
        self.stop_flag.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self.join(5)
        with self._lock:
            conns = list(self._conns)
        for conn in conns:
            try:
                conn.conn.close()
            except OSError:
                pass
        for conn in conns:
            if conn is not threading.current_thread():
                conn.join(5)

    def cmd_bodies(self):
        out = []
        for r in self.requests:
            head = json_head_length(r["body"])
            try:
                req = json.loads(r["body"][:head]) if head else None
            except ValueError:
                req = None
            out.append((req.get("cmd") if isinstance(req, dict) else None, r["events"]))
        return out


# --- the probe --------------------------------------------------------------

def build_probe():
    out = os.path.join(tempfile.gettempdir(), "hub_probe_%d" % os.getpid())
    subprocess.run(
        [
            os.environ.get("CC", "cc"), "-std=gnu99", "-O1", "-w",
            "-I", os.path.join(REPO, "payload/source/common"),
            "-I", os.path.join(REPO, "payload/source"),
            "-I", os.path.join(REPO, "payload/source/webui"),
            "-o", out,
            os.path.join(HERE, "hub_probe.c"),
            os.path.join(REPO, "payload/source/webui/hub_ltcp.c"),
            os.path.join(REPO, "payload/source/webui/hub_hbus.c"),
            os.path.join(REPO, "payload/source/common/hub_io.c"),
            os.path.join(REPO, "payload/source/common/hub_ltcp_wire.c"),
        ],
        check=True,
    )
    return out


PROBE = None


def probe(*args, timeout=30):
    result = subprocess.run([PROBE, *args], text=True, capture_output=True, timeout=timeout)
    if result.returncode != 0:
        raise AssertionError(f"probe failed ({result.returncode}): {result.stderr}")
    fields = {}
    for line in result.stdout.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            fields[key] = value
    fields["raw"] = result.stdout.strip()
    return fields


class HubClientTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        global PROBE
        PROBE = build_probe()

    # --- LTCP ---------------------------------------------------------------

    def test_complete_payload(self):
        reply = json.dumps({"id": 1, "code": 200, "data": {"ok": True}}).encode()
        server = LtcpServer(lambda payload, index, conn: encode_ltcp(reply))
        server.start()
        server.ready.wait(2)
        try:
            got = probe("ltcp", "sys.ping", "{}", "5")
        finally:
            server.stop()
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(json.loads(got["resp"])["code"], 200)
        self.assertEqual(server.connections, 1)

    def test_binary_tail(self):
        head = json.dumps({"id": 1, "code": 200}).encode()
        tail = bytes([0x00, 0x01, 0xFF, 0x10])
        server = LtcpServer(lambda payload, index, conn: encode_ltcp(head + tail))
        server.start()
        server.ready.wait(2)
        try:
            got = probe("ltcp", "ir.cap", "{}", "5", "", "1")
        finally:
            server.stop()
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        # The head stays JSON and hal's binary tail comes back as hex.
        self.assertIn("BINHEX:0001FF10", got["raw"])

    def test_peer_closes_mid_reply(self):
        full = encode_ltcp(json.dumps({"id": 1, "code": 200, "pad": "x" * 400}).encode())

        def script(payload, index, conn):
            conn.sendall(full[:len(full) // 2])
            conn.close()
            return None

        server = LtcpServer(script)
        server.start()
        server.ready.wait(2)
        try:
            got = probe("ltcp", "sys.ping", "{}", "5")
        finally:
            server.stop()
        # The command went out, so this is outcome unknown, never a success.
        self.assertEqual(int(got["rc"]), HUB_LTCP_UNKNOWN, got["raw"])
        self.assertEqual(got["wrote"], "1")
        self.assertEqual(got["resp"], "")

    def test_peer_never_replies_deadline_fires(self):
        def script(payload, index, conn):
            time.sleep(3)  # hal never answers, and never hangs up
            return None

        server = LtcpServer(script)
        server.start()
        server.ready.wait(2)
        try:
            got = probe("ltcp", "sys.ping", "{}", "5", "", "0", "700")
        finally:
            server.stop()
        self.assertEqual(int(got["rc"]), HUB_LTCP_TIMED_OUT, got["raw"])
        self.assertEqual(got["resp"], "")

    def test_reconnect_after_server_restart(self):
        reply = encode_ltcp(json.dumps({"id": 1, "code": 200}).encode())
        first = LtcpServer(lambda payload, index, conn: reply)
        first.start()
        first.ready.wait(2)
        try:
            self.assertEqual(int(probe("ltcp", "sys.ping", "{}", "5")["rc"]), HUB_LTCP_OK)
        finally:
            first.stop()
        second = LtcpServer(lambda payload, index, conn: reply)
        second.start()
        second.ready.wait(2)
        try:
            got = probe("ltcp", "sys.ping", "{}", "5")
        finally:
            second.stop()
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        # stop() settles the first server's threads and sockets before the
        # second binds, so this count is the new server's alone.
        self.assertEqual(second.connections, 1)
        self.assertEqual(len(second.requests), 1)

    def test_bluetooth_sequence_over_one_connection(self):
        def script(payload, index, conn):
            text = payload.decode("utf-8", "replace")
            if '"cmd":"bthid.status"' in text:
                return encode_ltcp(json.dumps({
                    "id": 1, "code": 200, "connected": True,
                    "type": "btkeyboard", "bdaddr": "AA:BB:CC:DD:EE:FF",
                }).encode())
            return encode_ltcp(json.dumps({"id": 1, "code": 200}).encode())

        server = LtcpServer(script)
        server.start()
        server.ready.wait(2)
        try:
            got = probe(
                "ltcp-seq", "bthid.report",
                '{"type":"btkeyboard","bdaddr":"AA:BB:CC:DD:EE:FF"}',
                "8", "15", "1", "AABBCCDD|EEFF0011\n11223344\n",
            )
        finally:
            server.stop()
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(int(got["sent"]), 3, got["raw"])
        # One connection for the whole sequence: the status check and all three
        # reports share it.
        self.assertEqual(server.connections, 1)

    # --- key press duration (per-device pressMs) -----------------------------
    #
    # The press-to-release sleep inside one sequence line is the device's
    # pressMs (5 ms before this setting existed).  The fake hal timestamps
    # each report as it arrives, so the hold is measured server-side, not
    # by wall-clock on the client.

    PRESS_TEXT = "A1010000520000000000|A1010000000000000000\n"
    PRESS_DATA = '{"type":"btkeyboard","bdaddr":"AA:BB:CC:DD:EE:FF"}'

    def _report_times(self, *probe_args):
        times = []

        def script(payload, index, conn):
            text = payload.decode("utf-8", "replace")
            if '"cmd":"bthid.status"' in text:
                return encode_ltcp(json.dumps({
                    "id": 1, "code": 200, "connected": True,
                    "type": "btkeyboard", "bdaddr": "AA:BB:CC:DD:EE:FF",
                }).encode())
            if '"cmd":"bthid.report"' in text:
                times.append(time.monotonic())
            return encode_ltcp(json.dumps({"id": 1, "code": 200}).encode())

        server = LtcpServer(script)
        server.start()
        server.ready.wait(2)
        try:
            got = probe(*probe_args)
        finally:
            server.stop()
        return got, times

    def test_press_duration_holds_the_key(self):
        got, times = self._report_times(
            "ltcp-seq", "bthid.report", self.PRESS_DATA,
            "8", "15", "1", self.PRESS_TEXT, "13000", "120")
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(int(got["sent"]), 2, got["raw"])
        self.assertEqual(len(times), 2)
        hold = times[1] - times[0]
        self.assertGreaterEqual(hold, 0.09, "pressMs 120 must hold the key: %.3fs" % hold)
        self.assertLess(hold, 2.0, "pressMs 120 hold ran away: %.3fs" % hold)

    def test_press_duration_default_is_five_ms(self):
        got, times = self._report_times(
            "ltcp-seq", "bthid.report", self.PRESS_DATA,
            "8", "15", "1", self.PRESS_TEXT, "13000")
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(len(times), 2)
        hold = times[1] - times[0]
        self.assertLess(hold, 0.09, "default press must stay at 5 ms: %.3fs" % hold)

    def test_press_duration_is_clamped(self):
        got, times = self._report_times(
            "ltcp-seq", "bthid.report", self.PRESS_DATA,
            "8", "15", "1", self.PRESS_TEXT, "13000", "9999")
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(len(times), 2)
        hold = times[1] - times[0]
        self.assertGreaterEqual(hold, 0.4, "pressMs 9999 must clamp to 500: %.3fs" % hold)
        self.assertLess(hold, 2.0, "pressMs 9999 was not clamped: %.3fs" % hold)
        got, times = self._report_times(
            "ltcp-seq", "bthid.report", self.PRESS_DATA,
            "8", "15", "1", self.PRESS_TEXT, "13000", "1")
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(len(times), 2)
        hold = times[1] - times[0]
        self.assertLess(hold, 0.09, "pressMs 1 must clamp to 5: %.3fs" % hold)

    def test_long_press_sequence_fits_scaled_deadline(self):
        # 26 keys at 500 ms press + 15 ms gap need about 13.4 s of sleeps:
        # past the old 8 s + 5 s chunk deadline, inside the scaled one
        # (deadline + keys x pressMs, as run_hal_json_binary_sequence sets).
        text = self.PRESS_TEXT * 26
        got, times = self._report_times(
            "ltcp-seq", "bthid.report", self.PRESS_DATA,
            "8", "15", "1", text, str(13000 + 26 * 500), "500")
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(int(got["sent"]), 52, got["raw"])
        self.assertEqual(len(times), 52)
        # The same sequence under the old unscaled deadline must fail.
        got, times = self._report_times(
            "ltcp-seq", "bthid.report", self.PRESS_DATA,
            "8", "15", "1", text, "13000", "500")
        self.assertNotEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])

    # --- stock hal's own parser (#574) ---------------------------------------
    #
    # hub_ltcp_sequence reuses one connection for a whole bthid.report
    # sequence.  hal only accepts a request stream that is not padded to
    # 64-byte frames from the second request on, so these tests run against
    # a faithful model of hal's per-connection parser, not the client's own
    # mirror (test_bluetooth_sequence_over_one_connection above).

    SEQ_DATA = '{"type":"btkeyboard","bdaddr":"AA:BB:CC:DD:EE:FF"}'
    SEQ_TEXT = "A1010000520000000000|A1010000000000000000\n"

    def test_report_sequence_over_one_connection_speaks_hal(self):
        server = FaithfulHalServer()
        server.start()
        server.ready.wait(2)
        try:
            got = probe("ltcp-seq", "bthid.report", self.SEQ_DATA,
                        "8", "15", "1", self.SEQ_TEXT, "13000")
        finally:
            server.stop()
        # The press and the release both went out over one connection.
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(int(got["sent"]), 2, got["raw"])
        self.assertEqual(server.accepted, 1)
        # hal saw exactly the gate, the press, the gate, the release -- each
        # request byte-exact, none of them garbled by its frame logic.
        self.assertEqual(
            [(cmd, events) for cmd, events in server.cmd_bodies()],
            [("bthid.status", []), ("bthid.report", []),
             ("bthid.status", []), ("bthid.report", [])],
            server.requests)
        # The two HID reports hal actually put on the radio.
        self.assertEqual([r.hex() for r in server.reports],
                         ["a1010000520000000000", "a1010000000000000000"])
        self.assertEqual(server.deaths, [4])

    def test_report_sequence_fresh_connection_per_part_still_works(self):
        server = FaithfulHalServer()
        server.start()
        server.ready.wait(2)
        try:
            got = probe("ltcp-seq", "bthid.report", self.SEQ_DATA,
                        "8", "15", "0", self.SEQ_TEXT, "13000")
        finally:
            server.stop()
        # codex_hal_ltcp's mode: one fresh connection per report (and per
        # gate), which is why the helper never tripped hal's frame logic.
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(int(got["sent"]), 2, got["raw"])
        self.assertEqual(server.accepted, 4)
        self.assertEqual([r.hex() for r in server.reports],
                         ["a1010000520000000000", "a1010000000000000000"])
        for cmd, events in server.cmd_bodies():
            self.assertEqual(events, [])

    def test_report_gate_accepts_hal_status_reply_shapes(self):
        """The gate must accept the shapes stock hal really answers with:
        a boolean connected, BlueZ's lowercase bdaddr, extra fields, a reply
        that TCP split across reads -- and the numeric/string spellings of
        true so no hal build can turn a live link into a refused press."""
        shapes = [
            ('{"id":1,"code":200,"data":{"type":"Harmony Keyboard",'
             '"connected":true,"bdaddr":"aa:bb:cc:dd:ee:ff","pinrequest":false}}', True),
            ('{"id":1,"code":200,"data":{"type":"Harmony Keyboard",'
             '"connected":"true","bdaddr":"AA:BB:CC:DD:EE:FF"}}', True),
            ('{"id":1,"code":200,"data":{"type":"Harmony Keyboard",'
             '"connected":1,"bdaddr":"aa:bb:cc:dd:ee:ff"}}', True),
            ('{"id":1,"code":200,"data":{"type":"Harmony Keyboard",'
             '"connected":false}}', False),
            ('{"id":1,"code":200,"data":{"type":"Harmony Keyboard",'
             '"connected":true,"bdaddr":"11:22:33:44:55:66"}}', False),
            ('{"id":1,"code":500,"data":null}', False),
        ]
        for status_json, should_pass in shapes:
            def answer(req, binary, conn, status_json=status_json):
                if req.get("cmd") == "bthid.status":
                    return status_json.encode()
                server.reports.append(binary)
                return json.dumps({"id": req.get("id", 1), "code": 200},
                                  separators=(",", ":")).encode()

            server = FaithfulHalServer(answer=answer)
            server.start()
            server.ready.wait(2)
            try:
                got = probe("ltcp-seq", "bthid.report", self.SEQ_DATA,
                            "8", "15", "1", self.SEQ_TEXT, "13000")
            finally:
                server.stop()
            if should_pass:
                self.assertEqual(int(got["rc"]), HUB_LTCP_OK,
                                 "%s: %s" % (status_json, got["raw"]))
                self.assertEqual(int(got["sent"]), 2, got["raw"])
                self.assertEqual(len(server.reports), 2,
                                 "%s: reports=%r" % (status_json, server.reports))
            else:
                self.assertEqual(int(got["rc"]), HUB_LTCP_REFUSED,
                                 "%s: %s" % (status_json, got["raw"]))
                self.assertEqual(server.reports, [],
                                 "%s: no report may be sent" % status_json)

    def test_report_gate_tolerates_a_reply_split_across_reads(self):
        server = FaithfulHalServer(split_replies=True)
        server.start()
        server.ready.wait(2)
        try:
            got = probe("ltcp-seq", "bthid.report", self.SEQ_DATA,
                        "8", "15", "1", self.SEQ_TEXT, "13000")
        finally:
            server.stop()
        self.assertEqual(int(got["rc"]), HUB_LTCP_OK, got["raw"])
        self.assertEqual(int(got["sent"]), 2, got["raw"])
        self.assertEqual(len(server.reports), 2)

    def test_connect_refused_is_not_sent(self):
        got = probe("ltcp", "sys.ping", "{}", "5")
        self.assertEqual(int(got["rc"]), HUB_LTCP_CONNECT_FAILED, got["raw"])
        self.assertEqual(got["wrote"], "0")

    # --- HBus ---------------------------------------------------------------

    def test_id_matching_with_broadcast_and_ping(self):
        def script(conn, command):
            request_id = command["hbus"]["id"]
            conn.sendall(frame(0x9, b"probe"))
            opcode, body = recv_frame(conn)
            assert opcode == 0xA and body == b"probe", "expected a masked pong"
            conn.sendall(frame(0x1, json.dumps({
                "type": "connect.stateDigest?notify", "data": {"activityId": "-1"},
            }).encode()))
            conn.sendall(frame(0x1, json.dumps({
                "cmd": "unrelated", "code": 200, "id": "not-our-id",
            }).encode()))
            conn.sendall(frame(0x1, json.dumps({
                "cmd": command["hbus"]["cmd"], "code": 200, "id": request_id, "msg": "OK",
            }).encode()))

        server = HbusServer(script)
        server.start()
        server.ready.wait(2)
        try:
            got = probe("hbus", "12345678", "harmony.engine?getCurrentActivity", "{}")
        finally:
            server.stop()
        self.assertEqual(int(got["rc"]), HUB_HBUS_OK, got["raw"])
        self.assertEqual(json.loads(got["reply"])["id"], got["id"])
        self.assertNotIn("notify", got["reply"])
        self.assertNotIn("unrelated", got["reply"])

    def test_drop_before_reply_is_outcome_unknown(self):
        def script(conn, command):
            conn.close()

        server = HbusServer(script)
        server.start()
        server.ready.wait(2)
        try:
            got = probe("hbus", "12345678", "harmony.engine?holdaction", "{}")
        finally:
            server.stop()
        self.assertEqual(int(got["rc"]), HUB_HBUS_UNKNOWN, got["raw"])
        self.assertEqual(got["wrote"], "1")

    def test_engine_never_replies_deadline_fires(self):
        def script(conn, command):
            return

        server = HbusServer(script)
        server.start()
        server.ready.wait(2)
        try:
            got = probe("hbus", "12345678", "connect.statedigest?get", "{}", "700")
        finally:
            server.stop()
        self.assertEqual(int(got["rc"]), HUB_HBUS_UNKNOWN, got["raw"])

    def test_engine_refused_is_not_sent(self):
        got = probe("hbus", "12345678", "harmony.engine?getCurrentActivity", "{}")
        self.assertEqual(int(got["rc"]), HUB_HBUS_NOT_SENT, got["raw"])
        self.assertEqual(got["wrote"], "0")


if __name__ == "__main__":
    unittest.main(verbosity=2)
