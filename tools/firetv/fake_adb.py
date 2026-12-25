#!/usr/bin/env python3
"""A fake Fire TV for testing firetv_worker without a hub or a TV.

Speaks just enough classic ADB (CNXN/AUTH/shell/sync SEND) on one loopback port
and just enough of the inject helper line protocol (KEY/DOWN/UP/STATE) on
another, recording everything the worker does:

- The first connection from a new ADB key shows the "Allow USB debugging?"
  prompt (recorded as a ``prompt`` event, with the key's ``rr`` checked against
  2^4096 mod n); ``accept_prompt()`` authorizes the key, after which the same
  connection completes and later connections authenticate by signature alone.
- ``sha256sum`` shell answers hash the jar the worker pushed (or the tampered
  bytes a test planted); the launch command starts the fake helper, exactly as
  app_process would on the TV.

Modes for the helper: ``ok`` (normal), ``err`` (answers err), ``garbage``
(answers banana), ``hang`` (accepts and never answers). ``offline = True``
makes the whole TV unreachable: both ports stay bound and accept nothing.
"""
from __future__ import annotations

import base64
import hashlib
import os
import socket
import struct
import threading
import time

AUTH, CLSE, CNXN, OKAY, OPEN, WRTE = b"AUTH", b"CLSE", b"CNXN", b"OKAY", b"OPEN", b"WRTE"
SHA1_DIGESTINFO = bytes.fromhex("3021300906052b0e03021a05000414")


def packet(cmd: bytes, arg0: int, arg1: int, data: bytes = b"") -> bytes:
    wire = sum(c << (i * 8) for i, c in enumerate(cmd))
    return struct.pack("<6I", wire, arg0, arg1, len(data), sum(data) & 0xFFFFFFFF, wire ^ 0xFFFFFFFF) + data


def read_exact(conn: socket.socket, n: int) -> bytes | None:
    data = b""
    while len(data) < n:
        chunk = conn.recv(n - len(data))
        if not chunk:
            return None
        data += chunk
    return data


def read_packet(conn: socket.socket, timeout: float | None = None) -> tuple[bytes, int, int, bytes] | None:
    if timeout is not None:
        conn.settimeout(timeout)
    hdr = read_exact(conn, 24)
    if hdr is None:
        return None
    wire, arg0, arg1, length, check, magic = struct.unpack("<6I", hdr)
    if magic != wire ^ 0xFFFFFFFF:
        return None
    cmd = struct.pack("<I", wire)
    data = read_exact(conn, length) if length else b""
    if data is None or check != sum(data) & 0xFFFFFFFF:
        return None
    return cmd, arg0, arg1, data


def parse_android_pubkey(payload: bytes):
    """Decode the AUTH pubkey payload (base64 struct + user@host + NUL).

    Returns (n, e, rr, rr_ok) or None."""
    try:
        text = payload.split(b"\x00")[0].decode()
        raw = base64.b64decode(text.split(" ")[0])
        if len(raw) != 524:
            return ("badlen", len(raw))
        words, _n0inv, n_bytes, rr_bytes, e = struct.unpack("<II256s256sI", raw)
        if words != 64:
            return ("badwords", words)
        n = int.from_bytes(n_bytes, "little")
        rr = int.from_bytes(rr_bytes, "little")
        return n, e, rr, rr == pow(2, 4096, n)
    except Exception as ex:
        return ("exc", repr(ex))


class FakeFireTV:
    def __init__(self, adb_port: int, helper_port: int) -> None:
        self.adb_port = adb_port
        self.helper_port = helper_port
        self.events: list[dict] = []
        self.keys: list[tuple[str, int]] = []
        self.authorized: dict[int, tuple[int, int]] = {}  # n -> (e, rr)
        self.jars: dict[str, bytes] = {}
        self.awake = True
        self.helper_mode = "ok"
        self.helper_running = False
        self.offline = False
        self._prompt_pending: dict[int, socket.socket] = {}  # n -> conn awaiting accept
        self._accept = threading.Event()
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._threads: list[threading.Thread] = []

    # -- lifecycle ---------------------------------------------------------------

    def start(self) -> None:
        for port, handler in ((self.adb_port, self._adb_serve), (self.helper_port, self._helper_serve)):
            s = socket.socket()
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            s.bind(("127.0.0.1", port))
            s.listen(8)
            s.settimeout(0.2)
            t = threading.Thread(target=handler, args=(s,), daemon=True)
            t.start()
            self._threads.append(t)

    def seed_helper(self) -> None:
        """Pretend the helper is already running (paired earlier, TV not rebooted)."""
        self.helper_running = True

    def kill_helper(self) -> None:
        self.helper_running = False

    def stop(self) -> None:
        self._stop.set()
        self._accept.set()
        for t in self._threads:
            t.join(timeout=2)

    # -- test controls -------------------------------------------------------------

    def accept_prompt(self) -> None:
        self._accept.set()

    def reset_prompt(self) -> None:
        self._accept.clear()

    def event(self, name: str, **kw) -> None:
        with self._lock:
            self.events.append({"event": name, **kw})

    def has(self, name: str, **kw) -> bool:
        return any(e.get("event") == name and all(e.get(k) == v for k, v in kw.items()) for e in self.events)

    def count(self, name: str) -> int:
        return sum(1 for e in self.events if e.get("event") == name)

    def tamper_jar(self) -> None:
        path = "/data/local/tmp/inject.jar"
        self.jars[path] = (self.jars.get(path, b"") + b"tampered") or b"tampered"

    # -- fake helper (:16999-substitute) --------------------------------------------

    def _helper_serve(self, srv: socket.socket) -> None:
        # The helper is "running" only between a launch (or seed_helper) and
        # kill_helper, which is when connections get accepted and answered.
        while not self._stop.is_set():
            if self.offline:
                if srv is None:
                    srv = self._helper_listen()
                time.sleep(0.05)
                continue
            if not self.helper_running:
                # No process on the port: close the listener so a connect is refused (RST),
                # as the TV's kernel does when the helper is not running.
                if srv is not None:
                    with self._lock:
                        srv.close()
                        self._helper_listener = None
                    srv = None
                time.sleep(0.05)
                continue
            if srv is None:
                srv = self._helper_listener or self._helper_listen()
            try:
                conn, _ = srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            t = threading.Thread(target=self._helper_conn, args=(conn,), daemon=True)
            t.start()
        if srv is not None:
            srv.close()

    _helper_listener = None

    def _helper_listen(self) -> socket.socket:
        # Bind before the launch answers, as app_process would be listening by then.
        with self._lock:
            if self._helper_listener is None or self._helper_listener.fileno() < 0:
                s = socket.socket()
                s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                s.bind(("127.0.0.1", self.helper_port))
                s.listen(8)
                s.settimeout(0.2)
                self._helper_listener = s
            return self._helper_listener

    def _helper_conn(self, conn: socket.socket) -> None:
        f = conn.makefile("rb")
        try:
            for raw in f:
                line = raw.decode("utf-8", "replace").strip()
                if not line:
                    conn.sendall(b"ok\n")
                    continue
                if self.helper_mode == "hang" or self.offline:
                    continue
                if line.upper() == "STATE":
                    if self.helper_mode == "garbage":
                        conn.sendall(b"banana\n")
                    elif self.helper_mode == "err":
                        conn.sendall(b"err\n")
                    else:
                        conn.sendall(b"awake\n" if self.awake else b"asleep\n")
                    continue
                parts = line.split()
                if len(parts) == 2 and parts[0].upper() in ("KEY", "DOWN", "UP"):
                    try:
                        code = int(parts[1])
                    except ValueError:
                        conn.sendall(b"err\n")
                        continue
                    self.keys.append((parts[0].upper(), code))
                    self.event("key", cmd=parts[0].upper(), code=code)
                    if self.helper_mode == "garbage":
                        conn.sendall(b"banana\n")
                    elif self.helper_mode == "err":
                        conn.sendall(b"err\n")
                    else:
                        conn.sendall(b"ok\n")
                else:
                    conn.sendall(b"err\n")
        except (OSError, ValueError):
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    # -- fake adbd (:5555-substitute) -------------------------------------------------

    def _verify_signature(self, n: int, e: int, token: bytes, sig: bytes) -> bool:
        if len(sig) != 256:
            return False
        m = pow(int.from_bytes(sig, "big"), e, n)
        em = m.to_bytes(256, "big")
        expect_tail = SHA1_DIGESTINFO + token
        return (em[0] == 0 and em[1] == 1 and
                em[2:256 - len(expect_tail) - 1] == b"\xff" * (256 - len(expect_tail) - 3) and
                em[256 - len(expect_tail) - 1] == 0 and
                em[256 - len(expect_tail):] == expect_tail)

    def _adb_serve(self, srv: socket.socket) -> None:
        while not self._stop.is_set():
            if self.offline:
                time.sleep(0.05)
                continue
            try:
                conn, _ = srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            t = threading.Thread(target=self._adb_conn, args=(conn,), daemon=True)
            t.start()
        srv.close()

    def _adb_conn(self, conn: socket.socket) -> None:
        token = b""
        pub_n = None
        try:
            while not self._stop.is_set():
                pkt = read_packet(conn)
                if pkt is None:
                    return
                cmd, arg0, arg1, data = pkt
                if cmd == CNXN:
                    token = os.urandom(20)
                    conn.sendall(packet(AUTH, 1, 0, token))
                    self.event("cnxn_seen")
                    continue
                if cmd == AUTH and arg0 == 2:  # signature
                    key = self.authorized.get(pub_n) if pub_n else None
                    # pub_n is set from an earlier pubkey on this connection only;
                    # for a fresh connection recover n from any authorized key by
                    # trying each (there is only ever the hub's one key here).
                    ok = False
                    for n_try, (e_try, _rr) in list(self.authorized.items()):
                        if self._verify_signature(n_try, e_try, token, data):
                            ok = True
                            pub_n = n_try
                            break
                    self.event("signature", ok=ok)
                    if ok:
                        conn.sendall(packet(CNXN, 0x01000000, 65536, b"device::fake-firetv\0"))
                        self.event("authenticated")
                        self._streams(conn)
                        return
                    token = os.urandom(20)
                    conn.sendall(packet(AUTH, 1, 0, token))
                    continue
                if cmd == AUTH and arg0 == 3:  # public key: show the prompt
                    parsed = parse_android_pubkey(data)
                    if parsed is None or parsed[0] in ("badlen", "badwords", "exc"):
                        self.event("pubkey_bad", why=parsed)
                        token = os.urandom(20)
                        conn.sendall(packet(AUTH, 1, 0, token))
                        continue
                    n_val, e_val, rr_val, rr_ok = parsed
                    pub_n = n_val
                    self.event("prompt", rr_ok=rr_ok, exponent=e_val)
                    self._prompt_pending[n_val] = conn
                    # Wait for the test to accept (the user taps Allow on the TV).
                    conn.settimeout(0.2)
                    accepted = False
                    while not self._stop.is_set():
                        if self._accept.is_set():
                            accepted = True
                            break
                        try:
                            pkt2 = read_packet(conn, timeout=0.2)
                        except (socket.timeout, TimeoutError):
                            continue
                        if pkt2 is None:
                            return
                        # A re-sent token/signature while the prompt is up:
                        # remember it and keep waiting for the tap.
                        _c, a0, _a1, d2 = pkt2
                        if _c == AUTH and a0 == 2:
                            self.event("signature_while_prompt", ok=True)
                        elif _c == AUTH and a0 == 3:
                            continue
                    if not accepted:
                        return
                    self.authorized[n_val] = (e_val, rr_val)
                    self.event("prompt_accepted")
                    conn.settimeout(None)
                    conn.sendall(packet(CNXN, 0x01000000, 65536, b"device::fake-firetv\0"))
                    self.event("authenticated")
                    self._streams(conn)
                    return
                # Unexpected at handshake stage: ignore.
        except (OSError, struct.error):
            return
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def _streams(self, conn: socket.socket) -> None:
        conn.settimeout(None)
        remote_next = 100
        sync_buf = b""
        sync_started = False
        while not self._stop.is_set():
            pkt = read_packet(conn)
            if pkt is None:
                return
            cmd, arg0, arg1, data = pkt
            if cmd == OPEN:
                # adbd before Android 9 (Fire OS 5/6) overwrites the last byte with NUL.
                service = data[:-1].decode("utf-8", "replace") if data else ""
                remote = remote_next
                remote_next += 1
                conn.sendall(packet(OKAY, remote, arg0))
                self.event("open", service=service[:80])
                if service.startswith("shell:"):
                    self._shell(conn, arg0, remote, service[len("shell:"):])
                elif service == "sync:":
                    sync_started = True
                    sync_buf = b""
                continue
            if cmd == WRTE:
                conn.sendall(packet(OKAY, arg1, arg0))
                if sync_started:
                    sync_buf += data
                    sync_buf = self._filesync(conn, arg0, arg1, sync_buf)
                    if sync_buf is None:
                        sync_started = False
                        sync_buf = b""
                continue
            if cmd == CLSE:
                conn.sendall(CLOSE_INV(arg0, arg1))
                continue
            if cmd == OKAY:
                continue

    def _shell(self, conn: socket.socket, local: int, remote: int, command: str) -> None:
        out = b""
        if command.startswith("sha256sum "):
            path = command.split(None, 1)[1].strip()
            data = self.jars.get(path)
            if data is not None:
                out = f"{hashlib.sha256(data).hexdigest()}  {path}\n".encode()
        elif "InjectServer" in command:
            self.event("launch", cmd=command[:120])
            self._helper_listen()
            self.helper_running = True
        if out:
            conn.sendall(packet(WRTE, remote, local, out))
        conn.sendall(CLOSER(remote, local))

    def _filesync(self, conn: socket.socket, _local: int, _remote: int, buf: bytes):
        # Parse complete filesync messages; returns remainder (None = stream done).
        while len(buf) >= 8:
            mid = buf[:4]
            (length,) = struct.unpack("<I", buf[4:8])
            if mid == b"DONE":
                # length field is the mtime; message is just the 8-byte header
                self.event("sync_done")
                conn.sendall(packet(WRTE, _remote, _local, b"OKAY"))
                return None
            if len(buf) < 8 + length:
                return buf
            payload = buf[8:8 + length]
            buf = buf[8 + length:]
            if mid == b"SEND":
                spec = payload.decode("utf-8", "replace")
                path = spec.rsplit(",", 1)[0] if "," in spec else spec
                self.jars[path] = b""
                self.event("sync_send", path=path)
                self._sync_path = path
            elif mid == b"DATA":
                path = getattr(self, "_sync_path", "/data/local/tmp/inject.jar")
                self.jars[path] = self.jars.get(path, b"") + payload
            else:
                self.event("sync_unknown", mid=mid.decode("latin1"))
        return buf


def CLOSE_INV(arg0: int, arg1: int) -> bytes:
    return packet(CLSE, arg1, arg0)


def CLOSER(remote: int, local: int) -> bytes:
    return packet(CLSE, remote, local)
