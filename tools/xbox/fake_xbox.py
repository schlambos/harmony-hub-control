#!/usr/bin/env python3
"""A fake Xbox console for the worker tests: SmartGlass UDP on loopback.

Speaks just enough of the plaintext SmartGlass simple-message protocol
(docs/XBOX.md) for tools/xbox/worker_test.py:

  - DiscoveryRequest (0xDD00) while awake -> DiscoveryResponse (0xDD01) with a
    name, a UUID and a certificate whose subject CN is the console's Live ID
    (the issuer CN is included first, as on the real console, so the worker's
    Live ID scan has to skip it);
  - PowerOnRequest (0xDD02) carrying the right Live ID wakes a sleeping
    console; every packet is recorded so tests can check the bytes.

While asleep the fake does not answer discovery, like a console in Instant-On
standby. `garbage` mode answers discovery with junk instead, to prove the
worker ignores malformed replies.
"""
from __future__ import annotations

import socket
import struct
import threading
import uuid

DD00, DD01, DD02 = 0xDD00, 0xDD01, 0xDD02
LIVEID = "FD0123456789ABCDEF"


def _der(tag: int, content: bytes) -> bytes:
    head = bytes([tag])
    if len(content) < 0x80:
        head += bytes([len(content)])
    elif len(content) < 0x100:
        head += bytes([0x81, len(content)])
    else:
        head += bytes([0x82, (len(content) >> 8) & 0xFF, len(content) & 0xFF])
    return head + content


def _cn_name(cn: str) -> bytes:
    # Name ::= SEQUENCE OF SET OF SEQUENCE { OID 2.5.4.3, UTF8String cn }
    atv = _der(0x30, _der(0x06, b"\x55\x04\x03") + _der(0x0C, cn.encode()))
    return _der(0x30, _der(0x31, atv))


def make_certificate(liveid: str = LIVEID) -> bytes:
    # TBSCertificate-ish: issuer name, then subject name. The worker only reads
    # the CN values, but the nesting is real DER so the shape is honest.
    tbs = _der(0x30, _cn_name("XBL Smart Glass Issuing CA") + _cn_name(liveid))
    return _der(0x30, tbs + _der(0x30, _der(0x06, b"\x2a\x03\x04") + _der(0x05, b"")) + _der(0x03, b"\x00\xaa\xbb"))


def sg_string(value: str) -> bytes:
    raw = value.encode()
    return struct.pack(">H", len(raw)) + raw + b"\x00"


def discovery_response(name: str, liveid: str = LIVEID, serial: int = 7) -> bytes:
    payload = (
        struct.pack(">I", 0x07)                 # primary device flags
        + struct.pack(">H", 0x01)               # type: Xbox One
        + sg_string(name)
        + uuid.UUID(int=serial).bytes           # hardware UUID (16 bytes)
        + struct.pack(">I", 0)                  # last error
    )
    cert = make_certificate(liveid)
    payload += struct.pack(">H", len(cert)) + cert
    return struct.pack(">HHH", DD01, len(payload), 0) + payload


def poweron_liveid(data: bytes) -> str | None:
    if len(data) < 9 or struct.unpack(">H", data[0:2])[0] != DD02:
        return None
    (n,) = struct.unpack(">H", data[6:8])
    if len(data) < 9 + n:
        return None
    return data[8:8 + n].decode("ascii", "replace")


class FakeXbox:
    def __init__(self, port: int, name: str = "Living Room Xbox", liveid: str = LIVEID):
        self.port = port
        self.name = name
        self.liveid = liveid
        self.awake = True
        self.garbage = False
        self.poweron_packets: list[bytes] = []
        self.discovery_requests = 0
        self.events: list[dict] = []
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        # 0.0.0.0 so broadcast discovery packets reach it too, as on a real LAN.
        self.sock.bind(("0.0.0.0", port))
        self.sock.settimeout(0.2)

    def start(self) -> None:
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        if self._thread:
            self._thread.join(timeout=2)
        self.sock.close()

    def count(self, event: str) -> int:
        return sum(1 for e in self.events if e.get("event") == event)

    def _loop(self) -> None:
        while not self._stop.is_set():
            try:
                data, addr = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            except OSError:
                return
            if len(data) < 6:
                continue
            (ptype,) = struct.unpack(">H", data[0:2])
            if ptype == DD00:
                self.discovery_requests += 1
                self.events.append({"event": "discovery", "from": addr[0]})
                if not self.awake:
                    continue
                if self.garbage:
                    self.sock.sendto(b"\xdd\x01garbage-not-a-console", addr)
                    continue
                self.sock.sendto(discovery_response(self.name, self.liveid), addr)
            elif ptype == DD02:
                liveid = poweron_liveid(data)
                self.poweron_packets.append(data)
                self.events.append({"event": "poweron", "liveid": liveid})
                if liveid == self.liveid:
                    self.awake = True
