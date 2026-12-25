#!/usr/bin/env python3
"""Offline proofs for codex_hubd, the engine/hal connection broker.

A real codex_hubd (payload/source/codex_hubd.c, built for the host) runs
against a fake hal (LTCP on 127.0.0.1:16716) and a fake engine (HBus
WebSocket on 127.0.0.1:8088).  tools/hub-broker-test/broker_probe.c drives the
real client (payload/source/webui/hub_broker.c) at it, so every assertion is
about the shipped code, not a model of it.

What is proved here (Phase B of REVIEW_PERSISTENT_HUB_CONNECTIONS.md):

  * the engine websocket and the hal connection are reused: N requests take
    one connection each, not N;
  * broadcasts are drained and request ids still match; pings are answered;
  * a peer that drops after the request went out is "outcome unknown" and is
    never replayed, and the next request reconnects cleanly;
  * a hung peer hits the deadline, and never reports success;
  * a Bluetooth report sequence runs over one connection with the bthid flock
    held;
  * lane isolation: rf.pairing holding lane 3 open does not delay a short hal
    call on lane 2 or an engine call on lane 1;
  * no broker is "nothing was sent" (the caller may fall back), while a broker
    killed after taking the request is "outcome unknown" (it must not).

Run:  python3 tools/hub-broker-test/test_hub_broker.py
"""

import fcntl
import json
import os
import signal
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SRC = os.path.join(REPO, "payload/source")
WEBUI = os.path.join(SRC, "webui")

LTCP_PORT = 16716
HBUS_PORT = 8088

HUBD_OK = 0
HUBD_NOT_SENT = 1
HUBD_UNKNOWN = 2
HUBD_TIMED_OUT = 3
HUBD_BUSY = 4
HUBD_BAD_REQUEST = 5
HUBD_UNAVAILABLE = 6
HUBD_REFUSED = 7

TMP = tempfile.mkdtemp(prefix="hub-broker-test-")
SOCKET_PATH = os.path.join(TMP, "hubd.sock")
BTHID_LOCK = os.path.join(TMP, "bthid.lock")
BTHID_STAMP = os.path.join(TMP, "bthid.last")
BROKER = os.path.join(TMP, "codex_hubd_host")
PROBE = os.path.join(TMP, "broker_probe")

DEFINES = [
    "-DHUBD_SOCKET_PATH=%s" % json.dumps(SOCKET_PATH),
    "-DBTHID_LOCK_PATH=%s" % json.dumps(BTHID_LOCK),
    "-DBTHID_STAMP_PATH=%s" % json.dumps(BTHID_STAMP),
]


def build():
    cc = os.environ.get("CC", "cc")
    common = [cc, "-std=gnu99", "-O1", "-w", "-I", os.path.join(SRC, "common"), "-I", SRC, "-I", WEBUI] + DEFINES
    subprocess.run(
        common + ["-o", BROKER, os.path.join(SRC, "codex_hubd.c"),
                  os.path.join(WEBUI, "hub_hbus.c"),
                  os.path.join(WEBUI, "hub_ltcp.c"),
                  os.path.join(SRC, "common", "hub_io.c"),
                  os.path.join(SRC, "common", "hub_ltcp_wire.c"), "-lpthread"],
        check=True,
    )
    subprocess.run(
        common + ["-o", PROBE, os.path.join(HERE, "broker_probe.c"),
                  os.path.join(WEBUI, "hub_broker.c"),
                  os.path.join(WEBUI, "hub_ltcp.c"),
                  os.path.join(SRC, "common", "hub_io.c"),
                  os.path.join(SRC, "common", "hub_ltcp_wire.c")],
        check=True,
    )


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


def json_head(payload: bytes):
    """The leading JSON value of a hal payload (bthid.report appends a binary
    tail after it), or None when there is none."""
    text = payload.decode("latin-1")
    start = text.find("{")
    if start < 0:
        return None
    depth = 0
    in_string = False
    escaped = False
    for index in range(start, len(text)):
        char = text[index]
        if in_string:
            if escaped:
                escaped = False
            elif char == "\\":
                escaped = True
            elif char == '"':
                in_string = False
            continue
        if char == '"':
            in_string = True
        elif char in "{[":
            depth += 1
        elif char in "}]":
            depth -= 1
            if depth == 0:
                return json.loads(text[start:index + 1])
    return None


def decode_ltcp(buf: bytes):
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
    """A fake hal: one thread per connection, as many commands as the client
    sends on it (that is exactly what the broker relies on)."""

    def __init__(self, script):
        super().__init__(daemon=True)
        self.script = script
        self.connections = 0
        self.requests = []
        self.lock = threading.Lock()
        self.ready = threading.Event()
        self.stop_flag = threading.Event()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", LTCP_PORT))
        self.sock.listen(8)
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
            with self.lock:
                self.connections += 1
            threading.Thread(target=self.serve, args=(conn,), daemon=True).start()
        try:
            self.sock.close()
        except OSError:
            pass

    def serve(self, conn):
        try:
            conn.settimeout(20)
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
                with self.lock:
                    self.requests.append(payload)
                    index = len(self.requests) - 1
                action = self.script(payload, index, conn)
                if action is None:
                    return
                conn.sendall(action)
        except OSError:
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def stop(self):
        self.stop_flag.set()
        self.join(2)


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
    """A fake engine that keeps every websocket open and answers as many
    requests as the client sends on it, the way the real one does."""

    def __init__(self, script):
        super().__init__(daemon=True)
        self.script = script
        self.connections = 0
        self.requests = []
        self.pongs = []
        self.conns = []
        self.lock = threading.Lock()
        self.ready = threading.Event()
        self.stop_flag = threading.Event()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", HBUS_PORT))
        self.sock.listen(8)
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
            with self.lock:
                self.connections += 1
            threading.Thread(target=self.serve, args=(conn,), daemon=True).start()
        try:
            self.sock.close()
        except OSError:
            pass

    def serve(self, conn):
        try:
            conn.settimeout(20)
            request = bytearray()
            while b"\r\n\r\n" not in request:
                chunk = conn.recv(1024)
                if not chunk:
                    return
                request.extend(chunk)
            conn.sendall(HANDSHAKE)
            with self.lock:
                self.conns.append(conn)
            while True:
                opcode, body = recv_frame(conn)
                if opcode == 0xA:
                    with self.lock:
                        self.pongs.append(body)
                    continue
                if opcode != 0x1:
                    return
                command = json.loads(body)
                with self.lock:
                    self.requests.append(command)
                if self.script(conn, command) is False:
                    return
        except (OSError, RuntimeError, ValueError):
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def stop(self):
        self.stop_flag.set()
        self.join(2)


# --- the broker and the probe ----------------------------------------------

def start_broker():
    if os.path.exists(SOCKET_PATH):
        os.unlink(SOCKET_PATH)
    process = subprocess.Popen([BROKER, SOCKET_PATH],
                               stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL)
    for _ in range(100):
        if os.path.exists(SOCKET_PATH):
            return process
        time.sleep(0.05)
    process.kill()
    raise AssertionError("codex_hubd did not bind %s" % SOCKET_PATH)


def rss_of(pid):
    """Resident size in KB, from the host's own process table."""
    out = subprocess.run(["ps", "-o", "rss=", "-p", str(pid)],
                         capture_output=True, text=True).stdout.strip()
    try:
        return int(out.split()[0])
    except (ValueError, IndexError):
        return 0


def stop_broker(process):
    if process is None:
        return
    process.send_signal(signal.SIGTERM)
    try:
        process.wait(5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(5)


def probe(*args, timeout=30):
    result = subprocess.run([PROBE, *[str(a) for a in args]], text=True,
                            capture_output=True, timeout=timeout)
    if result.returncode != 0:
        raise AssertionError("probe failed (%d): %s" % (result.returncode, result.stderr))
    lines = result.stdout.split("\n")
    fields = {}
    for line in lines[:2]:
        key, value = line.split("=", 1)
        fields[key] = value
    fields["text"] = "\n".join(lines[2:]).rstrip("\n")
    fields["raw"] = result.stdout
    return fields


def reply_json(code=200, **extra):
    body = {"id": 1, "code": code}
    body.update(extra)
    return json.dumps(body).encode()


class BrokerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build()

    def setUp(self):
        self.broker = None
        self.servers = []

    def tearDown(self):
        stop_broker(self.broker)
        for server in self.servers:
            server.stop()

    def serve(self, server):
        server.start()
        server.ready.wait(2)
        self.servers.append(server)
        return server

    # --- wire format --------------------------------------------------------

    def test_deadline_ms_is_64_bit(self):
        """deadline_ms must not wrap at 49.7 days (2^32 ms of uptime).

        A 32-bit absolute CLOCK_MONOTONIC deadline truncated on the client
        and zero-extended on the broker reads as already expired once the
        hub passes 2^32 ms, failing every request with HUBD_NOT_SENT."""
        src = os.path.join(TMP, "deadline_check.c")
        exe = os.path.join(TMP, "deadline_check")
        with open(src, "w") as handle:
            handle.write(
                '#include <stdio.h>\n'
                '#include <stdint.h>\n'
                '#include "hub_ipc.h"\n'
                'int main(void) {\n'
                '    struct hubd_req_hdr hdr;\n'
                '    uint64_t want = (UINT64_C(1) << 32) + 12345;\n'
                '    hdr.deadline_ms = want;\n'
                '    printf("%zu %llu\\n", sizeof(hdr.deadline_ms),\n'
                '           (unsigned long long)hdr.deadline_ms);\n'
                '    return hdr.deadline_ms == want ? 0 : 1;\n'
                '}\n')
        cc = os.environ.get("CC", "cc")
        subprocess.run([cc, "-std=gnu99", "-O1", "-w", "-I", WEBUI,
                        "-o", exe, src], check=True)
        out = subprocess.run([exe], check=True, capture_output=True,
                             text=True).stdout
        size, value = out.split()
        self.assertEqual(int(size), 8)
        self.assertEqual(int(value), (1 << 32) + 12345)

    # --- connection reuse ---------------------------------------------------

    def test_engine_connection_is_reused(self):
        server = self.serve(HbusServer(
            lambda conn, command: conn.sendall(frame(0x1, json.dumps(
                {"id": command["hbus"]["id"], "code": 200,
                 "cmd": command["hbus"]["cmd"]}).encode()))))
        self.broker = start_broker()
        for _ in range(5):
            got = probe("hbus", "1234", "harmony.engine?getCurrentActivity", "{}", "", 5000)
            self.assertEqual(int(got["rc"]), HUBD_OK, got["raw"])
            self.assertEqual(json.loads(got["text"])["code"], 200)
        # Five requests, one websocket: that is the whole point of the broker.
        self.assertEqual(server.connections, 1)
        self.assertEqual(len(server.requests), 5)

    def test_hal_connection_is_reused(self):
        server = self.serve(LtcpServer(
            lambda payload, index, conn: encode_ltcp(reply_json())))
        self.broker = start_broker()
        for _ in range(5):
            got = probe("ltcp", "", "sys.led", "{\"action\":\"off\"}", "", 5000)
            self.assertEqual(int(got["rc"]), HUBD_OK, got["raw"])
        self.assertEqual(server.connections, 1)
        self.assertEqual(len(server.requests), 5)

    # --- engine lane behaviour ---------------------------------------------

    def test_broadcasts_are_skipped_and_the_id_still_matches(self):
        def script(conn, command):
            for _ in range(3):
                conn.sendall(frame(0x1, json.dumps(
                    {"notification": "stateChanged", "id": "someone-else"}).encode()))
            conn.sendall(frame(0x1, json.dumps(
                {"id": command["hbus"]["id"], "code": 200}).encode()))
            return True

        server = self.serve(HbusServer(script))
        self.broker = start_broker()
        got = probe("hbus", "1234", "harmony.engine?getCurrentActivity", "{}", "", 5000)
        self.assertEqual(int(got["rc"]), HUBD_OK, got["raw"])
        self.assertEqual(json.loads(got["text"])["code"], 200)
        self.assertEqual(server.connections, 1)

    def test_idle_broadcasts_are_drained(self):
        def script(conn, command):
            conn.sendall(frame(0x1, json.dumps(
                {"id": command["hbus"]["id"], "code": 200}).encode()))
            return True

        server = self.serve(HbusServer(script))
        self.broker = start_broker()
        self.assertEqual(int(probe("hbus", "1234", "a", "{}", "", 5000)["rc"]), HUBD_OK)
        self.assertEqual(len(server.conns), 1)

        # More broadcasts than a single reply window can skip (256 frames), on
        # a connection nobody is reading: only a broker that drains while idle
        # can still answer the next request.
        conn = server.conns[0]
        for index in range(400):
            conn.sendall(frame(0x1, json.dumps(
                {"notification": "stateChanged", "n": index}).encode()))
        time.sleep(0.5)

        got = probe("hbus", "1234", "b", "{}", "", 5000)
        self.assertEqual(int(got["rc"]), HUBD_OK, got["raw"])
        self.assertEqual(json.loads(got["text"])["code"], 200)
        self.assertEqual(server.connections, 1)

    def test_ping_is_answered(self):
        def script(conn, command):
            conn.sendall(frame(0x9, b"ping"))
            conn.sendall(frame(0x1, json.dumps(
                {"id": command["hbus"]["id"], "code": 200}).encode()))
            return True

        server = self.serve(HbusServer(script))
        self.broker = start_broker()
        got = probe("hbus", "1234", "harmony.engine?getCurrentActivity", "{}", "", 5000)
        self.assertEqual(int(got["rc"]), HUBD_OK, got["raw"])
        time.sleep(0.3)
        self.assertTrue(server.pongs, "the broker never answered the engine's ping")

    def test_engine_drop_after_the_request_is_outcome_unknown(self):
        def script(conn, command):
            conn.close()
            return False

        server = self.serve(HbusServer(script))
        self.broker = start_broker()
        got = probe("hbus", "1234", "harmony.engine?holdaction", "{}", "", 3000)
        self.assertEqual(int(got["rc"]), HUBD_UNKNOWN, got["raw"])
        self.assertEqual(got["text"], "")
        # Exactly one request reached the engine: nothing was replayed.
        self.assertEqual(len(server.requests), 1)

        # And the next request reconnects cleanly.
        server.stop()
        self.servers.remove(server)
        good = self.serve(HbusServer(
            lambda conn, command: conn.sendall(frame(0x1, json.dumps(
                {"id": command["hbus"]["id"], "code": 200}).encode()))))
        time.sleep(0.5)  # let the reconnect backoff elapse
        got = probe("hbus", "1234", "harmony.engine?getCurrentActivity", "{}", "", 5000)
        self.assertEqual(int(got["rc"]), HUBD_OK, got["raw"])
        self.assertEqual(good.connections, 1)

    # --- hal lane behaviour -------------------------------------------------

    def test_hal_drop_after_the_command_is_outcome_unknown(self):
        def script(payload, index, conn):
            conn.close()
            return None

        server = self.serve(LtcpServer(script))
        self.broker = start_broker()
        got = probe("ltcp", "", "sys.led", "{\"action\":\"off\"}", "", 3000)
        self.assertEqual(int(got["rc"]), HUBD_UNKNOWN, got["raw"])
        self.assertEqual(len(server.requests), 1)

    def test_hung_hal_hits_the_deadline(self):
        def script(payload, index, conn):
            time.sleep(10)
            return None

        server = self.serve(LtcpServer(script))
        self.broker = start_broker()
        started = time.time()
        got = probe("ltcp", "", "sys.led", "{\"action\":\"off\"}", "", 1000)
        took = time.time() - started
        self.assertEqual(int(got["rc"]), HUBD_TIMED_OUT, got["raw"])
        self.assertLess(took, 5, "the deadline did not fire")
        self.assertEqual(got["text"], "")

    def test_no_hal_is_nothing_sent(self):
        # Nothing listens on 16716: the broker could not even connect, so the
        # caller may fall back to Phase A's in-process client.
        self.broker = start_broker()
        got = probe("ltcp", "", "sys.led", "{\"action\":\"off\"}", "", 2000)
        self.assertEqual(int(got["rc"]), HUBD_NOT_SENT, got["raw"])

    def test_bt_sequence_runs_on_one_connection_with_the_bthid_lock(self):
        held = threading.Event()
        release = threading.Event()

        def script(payload, index, conn):
            command = json_head(payload)
            if command["cmd"] == "bthid.status":
                return encode_ltcp(json.dumps(
                    {"id": 1, "code": 200, "connected": True,
                     "bdaddr": "AA:BB:CC:DD:EE:FF"}).encode())
            # The report itself: slow, so the test can look at the lock.
            held.set()
            release.wait(5)
            return encode_ltcp(reply_json())

        server = self.serve(LtcpServer(script))
        self.broker = start_broker()
        result = {}

        def run():
            result["got"] = probe("seq", "", "bthid.report",
                                  "{\"type\":\"keyboard\",\"bdaddr\":\"AA:BB:CC:DD:EE:FF\"}",
                                  "AABB|CCDD", 5000, 15)

        thread = threading.Thread(target=run)
        thread.start()
        self.assertTrue(held.wait(5), "the sequence never reached bthid.report")
        # The cross-process bthid flock is held for the whole call.
        fd = os.open(BTHID_LOCK, os.O_RDWR | os.O_CREAT, 0o600)
        try:
            locked = False
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                locked = True
            except OSError:
                locked = False
            self.assertFalse(locked, "the bthid flock was not held during the sequence")
        finally:
            os.close(fd)
        release.set()
        thread.join(20)

        got = result["got"]
        self.assertEqual(int(got["rc"]), HUBD_OK, got["raw"])
        self.assertIn("seq_sent=2", got["text"])
        # One connection for the whole sequence, and every report was preceded
        # by its bthid.status check on that same connection.
        self.assertEqual(server.connections, 1)
        commands = [json_head(p)["cmd"] for p in server.requests]
        self.assertEqual(commands, ["bthid.status", "bthid.report",
                                    "bthid.status", "bthid.report"])

    def test_sequence_press_duration_holds_through_broker(self):
        report_times = []

        def script(payload, index, conn):
            command = json_head(payload)
            if command["cmd"] == "bthid.status":
                return encode_ltcp(json.dumps(
                    {"id": 1, "code": 200, "connected": True,
                     "bdaddr": "AA:BB:CC:DD:EE:FF"}).encode())
            report_times.append(time.monotonic())
            return encode_ltcp(reply_json())

        server = self.serve(LtcpServer(script))
        self.broker = start_broker()
        got = probe("seq", "", "bthid.report",
                    "{\"type\":\"keyboard\",\"bdaddr\":\"AA:BB:CC:DD:EE:FF\"}",
                    "AABB|CCDD", 5000, 15, 0, 120)
        self.assertEqual(int(got["rc"]), HUBD_OK, got["raw"])
        self.assertIn("seq_sent=2", got["text"])
        self.assertEqual(server.connections, 1)
        self.assertEqual(len(report_times), 2)
        elapsed_ms = (report_times[1] - report_times[0]) * 1000.0
        self.assertGreaterEqual(elapsed_ms, 95.0,
                                f"expected >=95ms hold between press and release, got {elapsed_ms:.1f}ms")

    # --- lane isolation -----------------------------------------------------

    def test_pairing_on_lane_3_does_not_block_lanes_1_and_2(self):
        pairing_open = threading.Event()
        release = threading.Event()

        def hal_script(payload, index, conn):
            command = json_head(payload)
            if command["cmd"] == "rf.pairing":
                pairing_open.set()
                release.wait(10)
            return encode_ltcp(reply_json())

        hal = self.serve(LtcpServer(hal_script))
        engine = self.serve(HbusServer(
            lambda conn, command: conn.sendall(frame(0x1, json.dumps(
                {"id": command["hbus"]["id"], "code": 200}).encode()))))
        self.broker = start_broker()

        pairing = {}

        def pair():
            pairing["got"] = probe("ltcp", "", "rf.pairing", "{\"timeout\":30}", "", 20000)

        thread = threading.Thread(target=pair)
        thread.start()
        self.assertTrue(pairing_open.wait(5), "rf.pairing never reached hal")

        started = time.time()
        short = probe("ltcp", "", "sys.led", "{\"action\":\"off\"}", "", 5000)
        engine_call = probe("hbus", "1234", "harmony.engine?getCurrentActivity", "{}", "", 5000)
        took = time.time() - started

        self.assertEqual(int(short["rc"]), HUBD_OK, short["raw"])
        self.assertEqual(int(engine_call["rc"]), HUBD_OK, engine_call["raw"])
        self.assertLess(took, 4, "a short call waited behind the pairing window")
        # Lane 3 has its own hal connection; lane 2 has another.
        self.assertGreaterEqual(hal.connections, 2)

        release.set()
        thread.join(25)
        self.assertEqual(int(pairing["got"]["rc"]), HUBD_OK, pairing["got"]["raw"])

    # --- fallback and the broker dying --------------------------------------

    def test_no_broker_is_nothing_sent(self):
        if os.path.exists(SOCKET_PATH):
            os.unlink(SOCKET_PATH)
        got = probe("ltcp", "", "sys.led", "{\"action\":\"off\"}", "", 2000)
        self.assertEqual(int(got["rc"]), HUBD_UNAVAILABLE, got["raw"])
        got = probe("hbus", "1234", "harmony.engine?getCurrentActivity", "{}", "", 2000)
        self.assertEqual(int(got["rc"]), HUBD_UNAVAILABLE, got["raw"])

    def test_broker_killed_after_taking_the_request_is_outcome_unknown(self):
        arrived = threading.Event()

        def script(payload, index, conn):
            arrived.set()
            time.sleep(10)
            return None

        server = self.serve(LtcpServer(script))
        self.broker = start_broker()
        result = {}

        def run():
            result["got"] = probe("ltcp", "", "sys.led", "{\"action\":\"off\"}", "", 20000)

        thread = threading.Thread(target=run)
        thread.start()
        self.assertTrue(arrived.wait(5), "the broker never sent the command")
        stop_broker(self.broker)
        self.broker = None
        thread.join(20)

        got = result["got"]
        # The request was on the wire: unknown, and never re-sent.
        self.assertEqual(int(got["rc"]), HUBD_UNKNOWN, got["raw"])
        self.assertEqual(len(server.requests), 1)

    def test_rss_is_flat_over_500_requests(self):
        """No per-request heap growth: the broker's buffers are fixed."""
        server = self.serve(LtcpServer(
            lambda payload, index, conn: encode_ltcp(reply_json())))
        self.broker = start_broker()
        # Warm up, so the first-touch page faults are not counted as growth.
        for _ in range(20):
            self.assertEqual(int(probe("ltcp", "", "sys.led", "{}", "", 5000)["rc"]),
                             HUBD_OK)
        before = rss_of(self.broker.pid)
        for _ in range(500):
            got = probe("ltcp", "", "sys.led", "{}", "", 5000)
            if int(got["rc"]) != HUBD_OK:
                self.fail("request failed mid-run: %s" % got["raw"])
        after = rss_of(self.broker.pid)
        self.assertGreater(before, 0, "could not read the broker's RSS")
        self.assertLess(after - before, 512,
                        "RSS grew from %d KB to %d KB over 500 requests"
                        % (before, after))
        self.assertEqual(server.connections, 1)

    def test_status_reports_the_lanes(self):
        server = self.serve(LtcpServer(
            lambda payload, index, conn: encode_ltcp(reply_json())))
        self.broker = start_broker()
        self.assertEqual(int(probe("ltcp", "", "sys.led", "{}", "", 5000)["rc"]), HUBD_OK)
        got = probe("status", "", "", "", "", 2000)
        self.assertEqual(int(got["rc"]), HUBD_OK, got["raw"])
        health = json.loads(got["text"])
        self.assertIn("engine", health)
        self.assertIn("halShort", health)
        self.assertIn("halLong", health)
        self.assertTrue(health["halShort"]["connected"])
        self.assertGreaterEqual(health["halShort"]["requests"], 1)
        self.assertGreaterEqual(health["rssKb"], 0)
        self.assertEqual(server.connections, 1)


if __name__ == "__main__":
    unittest.main()
