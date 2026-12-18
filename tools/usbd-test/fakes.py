"""Fake gadgetfs and fake hal for melodious-usbd's host tests.

FakeGadgetFS models the 6.18 legacy gadgetfs (drivers/usb/gadget/legacy/inode.c)
as far as the daemon can observe it: the five ep0 event types and their queue
rules, the ep0 data/ack/stall semantics while a SETUP is outstanding, the
descriptors the kernel answers by itself (device, configuration, other-speed,
qualifier, GET/SET_CONFIGURATION), and the endpoint files. It talks to the
daemon through tools/usbd-test/usbd_host_shim.h over a Unix socket.

FakeHal models hal's LTCP socket handler on 16716 (spec 5.6, 5.7): the source
byte, the packed to fixed-64 negotiation with the retro-pad of the previous
response, and ping / open / read / close / command (8) / reset (0xFF).
"""
import errno
import json
import os
import select
import socket
import socketserver
import struct
import sys
import threading
import time

EV_NOP, EV_CONNECT, EV_DISCONNECT, EV_SETUP, EV_SUSPEND = range(5)
EL2HLT = 51
ABORT_MARK = -2147483648
ORD = "<" if sys.byteorder == "little" else ">"

GET_DESCRIPTOR_DEVICE = 1
FIFO_STATUS, FIFO_FLUSH, CLEAR_HALT = 0x20006701, 0x20006702, 0x20006703


class Outcome:
    """What the host sees at the end of a control transfer."""

    def __init__(self, kind, data=b""):
        self.kind, self.data = kind, data

    def __repr__(self):
        return f"{self.kind}:{self.data.hex()}"

    def __eq__(self, other):
        return isinstance(other, Outcome) and (self.kind, self.data) == (other.kind, other.data)


STALL = Outcome("stall")
ACK = Outcome("ack")


def data(b):
    return Outcome("data", bytes(b))


class _Ep:
    def __init__(self, name):
        self.name = name
        self.state = "disabled"   # disabled -> ready (open) -> enabled (config)
        self.cfg = None
        self.fifo_status = 0


class FakeGadgetFS:
    def __init__(self, sock_path, udc="ci_hdrc.0"):
        self.sock_path, self.udc = sock_path, udc
        self.cv = threading.Condition()
        self.dev_state = "disabled"
        self.events = []
        self.setup = None          # outstanding delegated request
        self.setup_done = None     # Outcome once the daemon completed it
        self.setup_abort = False
        self.usermode_setup = False
        self.current_config = 0
        self.device_blob = None    # the 104-byte write, as received
        self.config_blob = None
        self.device_desc = None
        self.eps = {"ep1in": _Ep("ep1in"), "ep2out": _Ep("ep2out")}
        self.out_q, self.in_q = [], []
        self.wake = []             # wake sockets for ep0 pollers
        self.ioctl_log = []
        self.ep_cfg_writes = []
        self.ep0_open = False
        self.closed = False
        self.speed = 3
        self.ops = []
        self.server = None
        self._tl = threading.local()

    # ---- server ------------------------------------------------------
    def start(self):
        outer = self

        class H(socketserver.StreamRequestHandler):
            def handle(self):
                outer._conn(self.request)

        if os.path.exists(self.sock_path):
            os.unlink(self.sock_path)
        self.server = socketserver.ThreadingUnixStreamServer(self.sock_path, H)
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        return self

    def stop(self):
        with self.cv:
            self.closed = True
            self.cv.notify_all()
        if self.server:
            self.server.shutdown()
            self.server.server_close()

    # ---- connection handling -------------------------------------------
    @staticmethod
    def _recvn(s, n):
        buf = b""
        while len(buf) < n:
            c = s.recv(n - len(buf))
            if not c:
                raise EOFError
            buf += c
        return buf

    def _conn(self, s):
        try:
            line = b""
            while not line.endswith(b"\n"):
                line += self._recvn(s, 1)
            kind, _, name = line.decode().strip().partition(" ")
            if kind == "WAKE":
                with self.cv:
                    self.wake.append(s)
                    if self.events:      # poll() on ep0 is level-triggered
                        s.sendall(b"x")
                    self.cv.notify_all()
                try:
                    while s.recv(1):
                        pass
                except OSError:
                    pass
                return
            res, fid = self._open(name)
            s.sendall(struct.pack("<i", res))
            if res < 0:
                return
            while True:
                hdr = self._recvn(s, 9)
                op, arg, ln = hdr[0], *struct.unpack("<II", hdr[1:])
                payload = self._recvn(s, ln) if ln else b""
                if op == 5:
                    s.sendall(struct.pack("<iI", ABORT_MARK, 0))
                    continue
                if op == 4:
                    self._close(fid)
                    s.sendall(struct.pack("<iI", 0, 0))
                    return
                self._tl.abort_seen = False
                res, out = self._dispatch(s, fid, op, arg, payload)
                s.sendall(struct.pack("<iI", res, len(out)) + out)
                if self._tl.abort_seen:
                    s.sendall(struct.pack("<iI", ABORT_MARK, 0))
        except (EOFError, OSError):
            pass

    def _wait(self, s, cond, timeout=None):
        """Wait for cond() (cv held). Returns False if the daemon aborted the request."""
        end = None if timeout is None else time.time() + timeout
        while not cond():
            if self.closed:
                return False
            self.cv.release()
            try:
                r, _, _ = select.select([s], [], [], 0.02)
                if r and s.recv(1, socket.MSG_PEEK) == b"\x05":
                    self._recvn(s, 9)
                    self._tl.abort_seen = True
                    return False
            finally:
                self.cv.acquire()
            if end is not None and time.time() > end:
                return False
        return True

    # ---- file operations -------------------------------------------------
    def _open(self, name):
        with self.cv:
            self.ops.append(("open", name))
            if name == self.udc:
                if self.dev_state != "disabled" and self.ep0_open:
                    return -errno.EBUSY, None
                self.ep0_open = True
                self.dev_state = "opened"
                return 0, "ep0"
            if name in self.eps:
                if self.dev_state in ("disabled", "opened", "unbound"):
                    return -errno.ENOENT, None
                ep = self.eps[name]
                if ep.state != "disabled":
                    return -errno.EBUSY, None
                ep.state = "ready"
                return 0, name
        return -errno.ENOENT, None

    def _close(self, fid):
        with self.cv:
            self.ops.append(("close", fid))
            if fid == "ep0":
                self.ep0_open = False
                self.dev_state = "disabled"
                for w in self.wake:
                    try:
                        w.shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass
                self.wake = []
            else:
                self.eps[fid].state = "disabled"
            self.cv.notify_all()

    def _notify_ep0(self):
        for w in list(self.wake):
            try:
                w.sendall(b"x")
            except OSError:
                self.wake.remove(w)

    def _dispatch(self, s, fid, op, arg, payload):
        with self.cv:
            if fid == "ep0":
                return self._ep0(s, op, arg, payload)
            return self._ep(s, self.eps[fid], op, arg, payload)

    # ---- ep0 -------------------------------------------------------------
    def _ep0(self, s, op, arg, payload):
        if op == 3:
            self.ioctl_log.append(("ep0", arg))
            return -errno.ENOTTY, b""    # no UDC ioctl op: stock ath and ci_hdrc alike
        if op == 2:
            return self._ep0_write(payload)
        nonblock = bool(arg & 0x80000000)
        ln = arg & 0x7fffffff
        if self.dev_state in ("disabled", "opened"):
            return -errno.EINVAL, b""
        if self.setup_abort:
            self.setup_abort = False
            return -errno.EIDRM, b""
        if self.dev_state == "setup":
            st = self.setup
            if st["in"]:
                self.setup_done = STALL
                self.dev_state = "connected"
                self.cv.notify_all()
                return -EL2HLT, b""
            if ln == 0:
                self.setup_done = ACK
                self.dev_state = "connected"
                self.cv.notify_all()
                return 0, b""
            return -errno.EOPNOTSUPP, b""   # the daemon never reads OUT data
        if ln < 12:
            return -errno.EINVAL, b""
        self.usermode_setup = True
        if not self.events:
            return -errno.EAGAIN, b""
        n = min(ln // 12, len(self.events))
        for i in range(n):
            if self.events[i][0] == EV_SETUP:
                self.dev_state = "setup"
                n = i + 1
                break
        out = b""
        for typ, body in self.events[:n]:
            out += body.ljust(8, b"\0") + struct.pack(ORD + "I", typ)
        del self.events[:n]
        if self.events:
            self._notify_ep0()
        return len(out), out

    def _ep0_write(self, payload):
        if self.dev_state == "opened":
            return self._config_write(payload)
        if self.setup_abort:
            self.setup_abort = False
            return -errno.EIDRM, b""
        if self.dev_state != "setup":
            return -errno.ESRCH, b""
        st = self.setup
        n = min(len(payload), st["wlength"])
        if st["in"]:
            self.setup_done = data(payload[:n])
            self.dev_state = "connected"
            self.cv.notify_all()
            return n, b""
        if st["can_stall"]:
            self.setup_done = STALL
            self.dev_state = "connected"
            self.cv.notify_all()
            return -EL2HLT, b""
        return -errno.ESRCH, b""        # "bogus ep0out stall"

    def _config_write(self, blob):
        self.device_blob = bytes(blob)
        if len(blob) < 31 or struct.unpack("<I", blob[:4])[0] != 0:
            return -errno.EINVAL, b""
        body = blob[4:]
        if body[:2] != b"\x09\x02":
            return -errno.EINVAL, b""
        wtl = body[2] | body[3] << 8
        self.config_blob = bytes(body[:wtl])
        rest = body[wtl:]
        if rest[:2] == b"\x09\x02":
            wtl2 = rest[2] | rest[3] << 8
            rest = rest[wtl2:]
        if len(rest) != 18 or rest[:2] != b"\x12\x01":
            return -errno.EINVAL, b""
        d = bytearray(rest)
        d[2:4] = b"\x00\x02"            # gadgetfs patches bcdUSB to 2.00
        d[7] = 64                        # and bMaxPacketSize0
        self.device_desc = bytes(d)
        self.dev_state = "unconnected"
        return len(blob), b""

    # ---- endpoints -------------------------------------------------------
    def _ep(self, s, ep, op, arg, payload):
        if op == 3:
            self.ioctl_log.append((ep.name, arg))
            if arg == FIFO_STATUS:
                return ep.fifo_status, b""
            return 0, b""
        if op == 2:
            if ep.state == "ready":
                if len(payload) != 18 or struct.unpack("<I", payload[:4])[0] != 1:
                    return -errno.EINVAL, b""
                ep.cfg = bytes(payload)
                self.ep_cfg_writes.append((ep.name, bytes(payload)))
                ep.state = "enabled"
                self.cv.notify_all()
                return len(payload), b""
            if ep.state != "enabled":
                return -errno.ESHUTDOWN, b""
            if ep.name != "ep1in":
                return -errno.EBADF, b""
            self.in_q.append(bytes(payload))
            self.cv.notify_all()
            return len(payload), b""
        if ep.state != "enabled":
            return -errno.EBADF if ep.state == "ready" else -errno.ESHUTDOWN, b""
        if ep.name != "ep2out":
            return -errno.EBADF, b""
        if not self._wait(s, lambda: bool(self.out_q) or ep.state != "enabled"):
            return -errno.EINTR, b""
        if ep.state != "enabled":
            return -errno.ESHUTDOWN, b""
        pkt = self.out_q.pop(0)
        return min(len(pkt), arg), pkt[:arg]

    # ---- host side ---------------------------------------------------------
    def _queue_event(self, typ, body=b""):
        if typ in (EV_DISCONNECT, EV_CONNECT):
            if typ == EV_DISCONNECT and self.dev_state == "setup":
                self.setup_abort = True
            self.events.clear()
        elif typ in (EV_SETUP, EV_SUSPEND):
            self.events = [e for e in self.events if e[0] != typ]
        self.events.append((typ, body))
        self._notify_ep0()
        self.cv.notify_all()

    def host_connect(self, speed=3):
        with self.cv:
            self.speed = speed
            if self.dev_state == "unconnected":
                self.dev_state = "connected"
            self._queue_event(EV_CONNECT, struct.pack(ORD + "I", speed))

    def host_disconnect(self):
        with self.cv:
            if self.dev_state not in ("disabled", "opened"):
                self.dev_state = "unconnected"
            self._queue_event(EV_DISCONNECT)
            self.current_config = 0

    def host_suspend(self):
        with self.cv:
            self._queue_event(EV_SUSPEND)

    def host_control(self, bm, req, wvalue, windex, wlength, timeout=8.0):
        """One control transfer. Returns an Outcome."""
        setup = bytes([bm, req, wvalue & 255, wvalue >> 8, windex & 255, windex >> 8,
                       wlength & 255, wlength >> 8])
        with self.cv:
            if self.dev_state in ("disabled", "opened", "unbound"):
                return Outcome("nak")
            if self.dev_state == "unconnected":
                self.dev_state = "connected"
                self._queue_event(EV_CONNECT, struct.pack(ORD + "I", self.speed))
            kind = wvalue >> 8
            if bm == 0x80 and req == 6:
                if kind == 1:
                    return data(self.device_desc[:wlength])
                if kind in (2, 7):
                    if wvalue & 255:
                        return STALL
                    blob = bytearray(self.config_blob)
                    blob[1] = kind
                    return data(bytes(blob)[:wlength])
                if kind == 6:
                    d = self.device_desc
                    return data((b"\x0a\x06\x00\x02" + d[4:8] + b"\x01\x00")[:wlength])
                if kind != 3:
                    return STALL
            elif req == 9 and bm == 0:
                ok = False
                if wvalue & 255 == 0:
                    self.current_config, ok = 0, True
                elif wvalue & 255 == self.config_blob[5]:
                    self.current_config, ok = self.config_blob[5], True
                if not ok:
                    return STALL
                if not self.usermode_setup:
                    return ACK
                return self._delegate(setup, can_stall=False, timeout=timeout)
            elif req == 0 and bm in (0x80, 0x81, 0x82):
                return data(b"\x00\x00"[:wlength])
            elif req == 8 and bm == 0x80:
                return data(bytes([self.current_config])[:wlength])
            if not self.usermode_setup:
                return STALL
            return self._delegate(setup, can_stall=True, timeout=timeout)

    def _delegate(self, setup, can_stall, timeout):
        wl = setup[6] | setup[7] << 8
        self.setup = {"in": bool(setup[0] & 0x80), "wlength": wl, "can_stall": can_stall,
                      "raw": setup}
        self.setup_done = None
        self._queue_event(EV_SETUP, setup)
        end = time.time() + timeout
        while self.setup_done is None:
            if time.time() > end:
                self.setup = None
                self.events = [e for e in self.events if e[0] != EV_SETUP]
                return Outcome("timeout")
            self.cv.wait(0.05)
        out = self.setup_done
        self.setup = None
        return out

    def host_out(self, report):
        """An OUT report on EP2. False when the endpoint is not enabled (host sees NAK)."""
        with self.cv:
            if self.eps["ep2out"].state != "enabled":
                return False
            self.out_q.append(bytes(report))
            self.cv.notify_all()
            return True

    def host_in(self, timeout=3.0):
        with self.cv:
            end = time.time() + timeout
            while not self.in_q:
                left = end - time.time()
                if left <= 0:
                    return None
                self.cv.wait(left)
            return self.in_q.pop(0)

    def ep_state(self, name):
        with self.cv:
            return self.eps[name].state

    def wait_ep(self, name, state, timeout=5.0):
        with self.cv:
            end = time.time() + timeout
            while self.eps[name].state != state:
                left = end - time.time()
                if left <= 0:
                    return False
                self.cv.wait(left)
            return True


# =============================================================================
# hal
# =============================================================================

def frame(b):
    return bytes(b).ljust(64, b"\0")


class _TapSock:
    def __init__(self, sock, tx):
        self._s, self._tx = sock, tx

    def sendall(self, b):
        self._tx.extend(b)
        self._s.sendall(b)

    def __getattr__(self, n):
        return getattr(self._s, n)


class _Conn:
    def __init__(self, sock, tap=None):
        self.sock = sock
        self.tap = tap
        self.buf = b""
        self.source = None
        self.fixed64 = False
        self.last_len = 0
        self.seq_out = 0
        self.cmds = []
        self.counted = 0
        self.closed = False
        self.lazy = True

    def wait_new_data(self):
        """Spec TV-DATA-1 models a packed-mode hal as not touching the leftover pad until the next report
        arrives. (A real hal reading its ring could flush at once; the daemon is a passthrough either way.)"""
        if self.buf and not self.fixed64 and self.lazy and not any(self.buf):
            r, _, _ = select.select([self.sock._s if hasattr(self.sock, "_s") else self.sock], [], [])
            more = self.sock.recv(4096)
            if not more:
                raise EOFError
            if self.tap is not None:
                self.tap.extend(more)
            self.buf += more

    def byte(self):
        if not self.buf:
            self.buf = self.sock.recv(4096)
            if not self.buf:
                raise EOFError
            if self.tap is not None:
                self.tap.extend(self.buf)
        b, self.buf = self.buf[0], self.buf[1:]
        self.counted += 1
        return b


class FakeHal:
    """LTCP over 127.0.0.1, with hal's fixed-64 negotiation (spec 5.6)."""

    FILE = {"/rf/deviceinfo": bytes(range(256)) * 4}

    def __init__(self, port=0):
        self.srv = socket.socket()
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(("127.0.0.1", port))
        self.srv.listen(8)
        self.port = self.srv.getsockname()[1]
        self.conns = []
        self.sources = []
        self.reboots = []
        self.error_on_cmd = False
        self.files = dict(self.FILE)
        self.up = True
        self.lock = threading.Lock()
        self.rx = bytearray()
        self.tx = bytearray()
        self.wire_in = []
        self.written = {}
        self._t = threading.Thread(target=self._accept, daemon=True)
        self._t.start()

    def _accept(self):
        while True:
            try:
                s, _ = self.srv.accept()
            except OSError:
                return
            if not self.up:
                s.close()
                continue
            self.rx, self.tx = bytearray(), bytearray()
            c = _Conn(_TapSock(s, self.tx), self.rx)
            c.raw = s
            with self.lock:
                self.conns.append(c)
            threading.Thread(target=self._serve, args=(c,), daemon=True).start()

    def kill_connections(self):
        with self.lock:
            cs, self.conns = self.conns, []
        for c in cs:
            c.closed = True
            try:
                c.sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            c.sock.close()

    def go_down(self):
        """hal stops: no listener and no connections."""
        self.up = False
        try:
            self.srv.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.srv.close()
        self._t.join()
        self.kill_connections()

    def come_up(self):
        self.srv = socket.socket()
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(("127.0.0.1", self.port))
        self.srv.listen(8)
        self.up = True
        self._t = threading.Thread(target=self._accept, daemon=True)
        self._t.start()

    def close(self):
        self.go_down()

    @property
    def connection_count(self):
        return len(self.sources)

    # ---- LTCP -----------------------------------------------------------
    def _send(self, c, payload):
        """hal's response writer (FUN_00418830): packed, or padded to 64 once fixed."""
        if c.fixed64:
            out = frame(payload)
            c.last_len = 64
        else:
            out = bytes(payload)
            c.last_len = len(out)
        c.sock.sendall(out)

    def _param(self, c):
        tag = c.byte()
        if tag & 0x80:
            if tag == 0x80:
                s = bytearray()
                while True:
                    b = c.byte()
                    if b == 0:
                        return bytes(s)
                    s.append(b)
            return bytes(c.byte() for _ in range(tag & 0x3f))
        return bytes(c.byte() for _ in range(tag))

    def _primary(self, c):
        c.counted = 0
        first = c.byte()
        if first == 0:
            if not c.fixed64 and c.last_len:
                c.sock.sendall(b"\0" * (64 - c.last_len))
                self.wire_in.append(("retro-pad", 64 - c.last_len))
            while first == 0:
                first = c.byte()
            c.fixed64 = True
            c.counted = 1
        if first != 0xFF:
            raise ValueError(f"bad service id {first:#x}")
        cmd, seq, pc = c.byte(), c.byte(), c.byte()
        params = [self._param(c) for _ in range(pc & 0x7f)]
        if c.fixed64:
            for _ in range(64 - c.counted):
                c.byte()
            c.counted = 64
        return cmd, seq, params

    def _serve(self, c):
        try:
            c.source = c.byte()
            with self.lock:
                self.sources.append(c.source)
            while not c.closed:
                c.wait_new_data()
                cmd, seq, params = self._primary(c)
                c.cmds.append((cmd, seq, params))
                self.wire_in.append((cmd, seq, params))
                if not self._handle(c, cmd, seq, params):
                    break
        except (EOFError, OSError, ValueError):
            pass
        finally:
            c.closed = True
            try:
                c.sock.close()
            except OSError:
                pass

    def _handle(self, c, cmd, seq, params):
        ack = bytes([0xFF, cmd, seq | 0x80])
        if cmd == 0:
            n = params[0][0] if params and params[0] else 1
            for i in range(n):
                self._send(c, ack[:2] + bytes([(seq + i) & 0x7f | 0x80, 0x00]))
            return True
        if cmd == 1 and len(params) > 1 and params[1] == b"W":
            c.wbuf = bytearray()
            c.wpath = params[0].decode()
            self._send(c, ack + bytes([2, 1, 2, 4]) + struct.pack(">I", 0))
            return True
        if cmd == 3:
            n = int.from_bytes(params[1], "big") - 1
            for _ in range(n):
                c.counted = 0
                c.byte()
                ln = c.byte()
                c.wbuf.extend(bytes(c.byte() for _ in range(ln)))
                if c.fixed64:
                    for _ in range(64 - c.counted):
                        c.byte()
            self.written[c.wpath] = bytes(c.wbuf)
            self._send(c, ack + bytes([1, 1, 2]))
            return True
        if cmd == 1:
            path = params[0].decode()
            data_ = self.files.get(path)
            if data_ is None:
                self._send(c, bytes([0xFF, 1, 0xFF, 1, 1, 4]))
                return True
            c.cur = data_
            c.pos = 0
            self._send(c, ack + bytes([2, 1, 1, 4]) + struct.pack(">I", len(data_)))
            return True
        if cmd == 4:
            want = params[1][0]
            chunks = []
            while len(chunks) < want and c.pos < len(c.cur):
                chunks.append(c.cur[c.pos:c.pos + 62])
                c.pos += 62
            self._send(c, ack + bytes([2, 1, 1, 1, len(chunks)]))
            for i, ch in enumerate(chunks):
                self._send(c, bytes([0x81 + (i & 0x3f), 0x80 | len(ch)]) + ch)
            return True
        if cmd == 7:
            self._send(c, ack + bytes([1, 1, params[0][0]]))
            return True
        if cmd == 8:
            total = int.from_bytes(params[0], "big")
            body = b""
            for _ in range(total - 1):
                c.counted = 0
                idx, tag = c.byte(), c.byte()
                body += bytes(c.byte() for _ in range(tag & 0x3f))
                if c.fixed64:
                    for _ in range(64 - c.counted):
                        c.byte()
            if self.error_on_cmd:
                self.error_on_cmd = False
                self._send(c, bytes([0xFF, 8, 0xFF, 1, 1, 0x0c]))
                return False
            req = json.loads(body)
            reply = json.dumps({"id": req["id"], "code": 200, "msg": "OK",
                                "data": {"hubId": "fake"}}, separators=(",", ":")).encode()
            chunks = [reply[i:i + 62] for i in range(0, len(reply), 62)]
            self._send(c, bytes([0xFF, 8, seq | 0x80, 1, 2]) + (len(chunks) + 1).to_bytes(2, "big"))
            for i, ch in enumerate(chunks, 1):
                self._send(c, bytes([0x80 | i, 0x80 | len(ch)]) + ch)
            return True
        if cmd == 0xFF:
            c.sock.sendall(frame(b"\xff\xff\x81\x00"))
            arg = params[0][0] if params and len(params[0]) == 1 else None
            if arg not in (0x65, 0x66):
                self.reboots.append(arg)
            return True
        return True
