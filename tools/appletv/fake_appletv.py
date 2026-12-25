#!/usr/bin/env python3
"""Fake Apple TV for testing appletv_worker without a real TV.

Speaks the server side of the AirPlay/HAP pairing, Pair-Verify, RTSP,
event and data channels, and a useful subset of MRP. Standard library plus
`cryptography` only; loopback only. Protocol behaviour is derived from
public protocol facts (HAP/AirPlay, pyatv's .proto field numbers), not
from pyatv code.

The fake has fault knobs (mode file or --flags) so the worker suite can
prove revoked credentials, a dead MRP data channel with healthy /feedback,
malformed frames, unknown protobuf fields, and timeouts.

MIT License, Copyright (c) 2026 Melodious contributors.
"""
from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import os
import plistlib
import socket
import struct
import sys
import threading
import time
from pathlib import Path

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey, Ed25519PublicKey
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305

N = int(
    "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74"
    "020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F143"
    "74FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
    "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05"
    "98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB9"
    "ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3BE3"
    "9E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF69558171839"
    "95497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33A8"
    "5521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7AB"
    "F5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864D8"
    "7602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E208E2"
    "4FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF",
    16,
)
G = 5
NB = 384


def b2i(b: bytes) -> int:
    return int.from_bytes(b, "big")


def i2b(i: int, length: int = 0) -> bytes:
    if length:
        return i.to_bytes(length, "big")
    return i.to_bytes(max(1, (i.bit_length() + 7) // 8), "big")


def H(*parts: bytes) -> bytes:
    h = hashlib.sha512()
    for p in parts:
        h.update(p)
    return h.digest()


def hkdf(salt: bytes, info: bytes, ikm: bytes) -> bytes:
    prk = hmac.new(salt, ikm, hashlib.sha512).digest()
    return hmac.new(prk, info + b"\x01", hashlib.sha512).digest()[:32]


def pad(i: int) -> bytes:
    return i2b(i, NB)


def tlv_encode(items) -> bytes:
    out = bytearray()
    for tag, value in items:
        pos = 0
        while True:
            chunk = value[pos:pos + 255]
            out += bytes([tag, len(chunk)]) + chunk
            pos += len(chunk)
            if pos >= len(value):
                break
    return bytes(out)


def tlv_decode(data: bytes) -> dict[int, bytes]:
    out: dict[int, bytes] = {}
    pos = 0
    while pos < len(data):
        if pos + 2 > len(data):
            raise ValueError("short TLV")
        tag, ln = data[pos], data[pos + 1]
        if pos + 2 + ln > len(data):
            raise ValueError("short TLV value")
        out[tag] = out.get(tag, b"") + data[pos + 2:pos + 2 + ln]
        pos += 2 + ln
    return out


def aead_encrypt(key: bytes, nonce8: bytes, plain: bytes, aad: bytes = b"") -> bytes:
    nonce = b"\x00" * 4 + nonce8
    return ChaCha20Poly1305(key).encrypt(nonce, plain, aad)


def aead_decrypt(key: bytes, nonce8: bytes, data: bytes, aad: bytes = b"") -> bytes:
    nonce = b"\x00" * 4 + nonce8
    return ChaCha20Poly1305(key).decrypt(nonce, data, aad)


def ed_public(seed: bytes) -> bytes:
    return Ed25519PrivateKey.from_private_bytes(seed).public_key().public_bytes(
        serialization.Encoding.Raw, serialization.PublicFormat.Raw)


def ed_sign(seed: bytes, msg: bytes) -> bytes:
    return Ed25519PrivateKey.from_private_bytes(seed).sign(msg)


def ed_verify(pub: bytes, sig: bytes, msg: bytes) -> bool:
    try:
        Ed25519PublicKey.from_public_bytes(pub).verify(sig, msg)
        return True
    except Exception:
        return False


def read_exact(sock: socket.socket, n: int) -> bytes | None:
    out = b""
    while len(out) < n:
        chunk = sock.recv(n - len(out))
        if not chunk:
            return None
        out += chunk
    return out


def read_until(sock: socket.socket, marker: bytes, cap: int = 65536) -> bytes | None:
    out = b""
    while marker not in out:
        chunk = sock.recv(4096)
        if not chunk:
            return None
        out += chunk
        if len(out) > cap:
            return None
    return out


def parse_http(data: bytes):
    head, _, rest = data.partition(b"\r\n\r\n")
    lines = head.split(b"\r\n")
    parts = lines[0].decode("latin1").split(" ", 2)
    headers = {}
    for line in lines[1:]:
        k, _, v = line.partition(b":")
        headers[k.decode("latin1").strip().lower()] = v.decode("latin1").strip()
    return parts, headers, rest, head + b"\r\n\r\n"


def http_response(status: int, reason: str, body: bytes = b"", extra: dict | None = None) -> bytes:
    lines = [f"HTTP/1.1 {status} {reason}"]
    for k, v in (extra or {}).items():
        lines.append(f"{k}: {v}")
    lines.append(f"Content-Length: {len(body)}")
    return ("\r\n".join(lines) + "\r\n\r\n").encode("latin1") + body


class HapReader:
    """HAP session framing for one direction."""

    def __init__(self, key: bytes):
        self.key = key
        self.seq = 0
        self.buf = b""
        self.enabled = True

    def encrypt(self, data: bytes, aad_prefix: bytes = b"") -> bytes:
        if not self.enabled:
            return data
        out = bytearray()
        while data:
            chunk, data = data[:1024], data[1024:]
            length = struct.pack("<H", len(chunk))
            nonce = b"\x00" * 4 + struct.pack("<Q", self.seq)
            self.seq += 1
            out += length + ChaCha20Poly1305(self.key).encrypt(nonce, chunk, length + aad_prefix)
        return bytes(out)

    def feed(self, data: bytes) -> bytes:
        if not self.enabled:
            return data
        self.buf += data
        out = bytearray()
        while len(self.buf) >= 2:
            n = int.from_bytes(self.buf[:2], "little")
            if len(self.buf) < n + 18:
                break
            aad = self.buf[:2]
            block = self.buf[2:2 + n + 16]
            nonce = b"\x00" * 4 + struct.pack("<Q", self.seq)
            self.seq += 1
            out += ChaCha20Poly1305(self.key).decrypt(nonce, block, aad)
            self.buf = self.buf[2 + n + 16:]
        return bytes(out)


def pb_varint(v: int) -> bytes:
    out = bytearray()
    while v >= 0x80:
        out.append((v & 0x7F) | 0x80)
        v >>= 7
    out.append(v)
    return bytes(out)


def pb_key(field: int, wire: int) -> bytes:
    return pb_varint((field << 3) | wire)


def pb_uint(field: int, value: int) -> bytes:
    return pb_key(field, 0) + pb_varint(value)


def pb_bytes(field: int, value: bytes) -> bytes:
    return pb_key(field, 2) + pb_varint(len(value)) + value


def pb_scan(data: bytes):
    pos = 0
    while pos < len(data):
        key = 0
        shift = 0
        while True:
            c = data[pos]
            pos += 1
            key |= (c & 0x7F) << shift
            if not c & 0x80:
                break
            shift += 7
        num, wire = key >> 3, key & 7
        if wire == 0:
            v = 0
            shift = 0
            while True:
                c = data[pos]
                pos += 1
                v |= (c & 0x7F) << shift
                if not c & 0x80:
                    break
                shift += 7
            yield num, wire, v
        elif wire == 2:
            ln = 0
            shift = 0
            while True:
                c = data[pos]
                pos += 1
                ln |= (c & 0x7F) << shift
                if not c & 0x80:
                    break
                shift += 7
            yield num, wire, data[pos:pos + ln]
            pos += ln
        elif wire == 1:
            yield num, wire, data[pos:pos + 8]
            pos += 8
        elif wire == 5:
            yield num, wire, data[pos:pos + 4]
            pos += 4
        else:
            raise ValueError("unsupported wire")


def pb_find(data: bytes, num: int, wire: int = 0):
    for n, w, v in pb_scan(data):
        if n == num and (wire == 0 or w == wire):
            return v
    return None


def pb_nested(data: bytes, *path: int):
    cur = data
    for num in path:
        found = pb_find(cur, num, 2)
        if found is None:
            return None
        cur = found
    return cur


def df_frame(mtype: bytes, command: bytes, seq: int, payload: bytes) -> bytes:
    total = 32 + len(payload)
    return (struct.pack(">I", total) + mtype + command
            + struct.pack(">Q", seq) + b"\x00" * 4 + payload)


def df_next(data: bytes):
    if len(data) < 32:
        return None
    total = struct.unpack(">I", data[:4])[0]
    if total < 32 or total > len(data):
        return None
    return {
        "type": data[4:8],
        "command": data[16:20],
        "seq": struct.unpack(">Q", data[20:28])[0],
        "payload": data[32:total],
        "rest": data[total:],
        "consumed": total,
    }


def mrp_wrap(messages: list[bytes]) -> bytes:
    data = b"".join(pb_varint(len(m)) + m for m in messages)
    return plistlib.dumps({"params": {"data": data}}, fmt=plistlib.FMT_BINARY)


def mrp_unwrap(payload: bytes) -> list[bytes]:
    obj = plistlib.loads(payload)
    data = obj["params"]["data"]
    out = []
    while data:
        n = 0
        shift = 0
        pos = 0
        while True:
            c = data[pos]
            pos += 1
            n |= (c & 0x7F) << shift
            if not c & 0x80:
                break
            shift += 7
        out.append(data[pos:pos + n])
        data = data[pos + n:]
    return out


def msg_type(msg: bytes):
    return pb_find(msg, 1) or 0


def msg_identifier(msg: bytes):
    return pb_find(msg, 2, 2) or b""


def devinfo_msg(name: str = "Living Room", uid: str = "FAKE-ATV", count: int = 1,
                extra_unknown: bool = False) -> bytes:
    body = b"".join([
        pb_bytes(1, uid.encode()),
        pb_bytes(2, name.encode()),
        pb_bytes(3, b"Apple TV 4K"),
        pb_bytes(4, b"23J349"),
        pb_bytes(5, b"com.apple.TVRemote"),
        pb_bytes(6, b"344.28"),
        pb_uint(7, 1),
        pb_uint(8, 108),
        pb_uint(9, 1),
        pb_uint(10, 1),
        pb_uint(11, 1),
        pb_bytes(12, b"com.apple.TVMusic"),
        pb_uint(13, 1),
        pb_uint(14, 1),
        pb_uint(15, 1),
        pb_uint(17, 2),
        pb_uint(21, 4),
        pb_uint(22, count),
    ])
    msg = pb_uint(1, 15) + pb_bytes(20, body)
    if extra_unknown:
        # Unknown fields before/after known ones, incl. wire types 1 and 5.
        msg = pb_uint(99, 123456) + pb_bytes(98, b"\x00" * 64) + msg
        msg += pb_uint(7, 0) + pb_bytes(78, b"future") + pb_uint(8, 0)
    return msg


def devinfo_update_msg(count: int) -> bytes:
    return pb_uint(1, 37) + pb_bytes(20, pb_uint(22, count))


def set_state_msg(playback: int = 0) -> bytes:
    return pb_uint(1, 4) + pb_bytes(9, pb_uint(6, playback) if playback else b"")


def set_now_playing_client_msg(bundle: str, name: str) -> bytes:
    client = pb_bytes(2, bundle.encode()) + pb_bytes(7, name.encode())
    return pb_uint(1, 46) + pb_bytes(50, pb_bytes(1, client))


def set_now_playing_player_msg(bundle: str, name: str) -> bytes:
    client = pb_bytes(2, bundle.encode()) + pb_bytes(7, name.encode())
    player_path = pb_bytes(2, client) + pb_bytes(3, pb_bytes(1, b"player-id"))
    return pb_uint(1, 47) + pb_bytes(51, pb_bytes(1, player_path))


def command_result_msg(identifier: bytes) -> bytes:
    return pb_uint(1, 2) + pb_bytes(2, identifier) + pb_bytes(10, b"")


class FakeAppleTV:
    def __init__(self, host: str = "127.0.0.1", port: int = 0,
                 pin: str = "3939", name: str = "Living Room",
                 mode_file: str | None = None,
                 events_log=None):
        self.host = host
        self.pin = pin
        self.name = name
        self.mode_file = Path(mode_file) if mode_file else None
        self.events_log = events_log
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind((host, port))
        self.sock.listen(16)
        self.port = self.sock.getsockname()[1]
        self.running = True
        self.threads = []
        self.atv_seed = hashlib.sha256(b"fake-atv-ed25519-seed").digest()
        self.atv_pub = ed_public(self.atv_seed)
        self.atv_id = b"FAKE-ATV-ID"
        self.client_id = b""
        self.client_pub = b""
        self.paired = False
        self.revoked = False
        self.pin_shown = 0
        self.pin_start_headers = []
        self.pair_setup_headers = []
        self.pair_setup_a = []  # the client public value A from each M3, as sent
        self.hid_events = []
        self.mrp_types = []
        self.feedback_count = 0
        self.data_channel_down = False
        self.send_unknown_fields = False
        self.send_27_2_player_only = False
        self.drop_next_rtsp = False
        self.malformed_frame_next = False
        self.unknown_field_next = False
        self.state_event = threading.Event()
        self.lock = threading.Lock()
        self.data_conn = None
        self.event_conn = None
        self.data_conn_count = 0
        self.session_count = 0
        self.last_hid_down = None
        self.power_count = 1
        self.mrp_lock = threading.Lock()
        self.listener = threading.Thread(target=self._accept_loop, daemon=True)
        self.listener.start()
        self.emit("listening", port=self.port)

    def emit(self, event: str, **kw):
        rec = {"event": event, "time": time.time(), **kw}
        if self.events_log:
            self.events_log.write(json.dumps(rec) + "\n")
            self.events_log.flush()
        with self.lock:
            if not hasattr(self, "events"):
                self.events = []
            self.events.append(rec)

    def mode(self, key: str, default=False):
        if not self.mode_file or not self.mode_file.exists():
            return default
        try:
            data = json.loads(self.mode_file.read_text())
            return data.get(key, default)
        except Exception:
            return default

    def _accept_loop(self):
        while self.running:
            try:
                conn, addr = self.sock.accept()
            except OSError:
                return
            t = threading.Thread(target=self._connection, args=(conn, addr), daemon=True)
            t.start()
            self.threads.append(t)

    def _connection(self, conn: socket.socket, addr):
        conn.settimeout(30.0)
        first = read_until(conn, b"\r\n\r\n")
        if first is None:
            conn.close()
            return
        try:
            parts, headers, rest, _ = parse_http(first)
        except Exception:
            conn.close()
            return
        method, path = parts[0], parts[1]
        body = rest
        length = int(headers.get("content-length", "0"))
        while len(body) < length:
            chunk = conn.recv(4096)
            if not chunk:
                conn.close()
                return
            body += chunk
        body = body[:length]
        if path == "/pair-pin-start":
            self.pin_start_headers.append(headers)
            if "x-apple-client-name" not in headers:
                # tvOS 27: no client name, no PIN. The dialog is suppressed.
                self.emit("pin_suppressed")
                conn.sendall(http_response(470, "Connection Refused"))
                conn.close()
                return
            self.pin_shown += 1
            self.emit("pin_shown", pin=self.pin)
            conn.sendall(http_response(200, "OK"))
            # Pairing continues over the same connection.
            self._pairing_connection(conn, rest)
            return
        if path == "/pair-setup":
            self._pairing_connection(conn, first)
            return
        if path == "/pair-verify":
            self.handle_verified_connection(conn, first)
            return
        conn.close()

    def _read_request(self, conn: socket.socket, buf: bytes = b""):
        data = buf
        while b"\r\n\r\n" not in data:
            try:
                chunk = conn.recv(4096)
            except socket.timeout:
                return None
            if not chunk:
                return None
            data += chunk
        head, _, rest = data.partition(b"\r\n\r\n")
        lines = head.split(b"\r\n")
        parts = lines[0].decode("latin1").split(" ", 2)
        headers = {}
        for line in lines[1:]:
            k, _, v = line.partition(b":")
            headers[k.decode("latin1").strip().lower()] = v.decode("latin1").strip()
        length = int(headers.get("content-length", "0"))
        while len(rest) < length:
            chunk = conn.recv(4096)
            if not chunk:
                return None
            rest += chunk
        return parts, headers, rest[:length], rest[length:]

    def _pairing_connection(self, conn: socket.socket, buf: bytes, initial=None):
        salt = bytes.fromhex("00112233445566778899aabbccddeeff")
        b_priv = b2i(hashlib.sha512(b"fake-srp-b").digest())
        verifier = pow(G, b2i(H(salt + H(b"Pair-Setup:" + self.pin.encode()))), N)
        b_pub = (b2i(H(pad(N) + pad(G))) * verifier + pow(G, b_priv, N)) % N
        session_key = None
        request = initial
        while True:
            if request is None:
                request = self._read_request(conn, buf)
                if request is None:
                    conn.close()
                    return
                buf = b""
            parts, headers, body, rest = request
            request = None
            method, path = parts[0], parts[1]
            self.pair_setup_headers.append(headers)
            tlv = tlv_decode(body) if body else {}
            seq = tlv.get(6, b"\x00")[0]
            if seq == 1:
                resp = tlv_encode([(2, salt), (3, i2b(b_pub, NB))])
                conn.sendall(http_response(200, "OK", resp))
            elif seq == 3:
                if self.mode("wrong_pin_470"):
                    conn.sendall(http_response(470, "Connection Refused"))
                    conn.close()
                    return
                self.pair_setup_a.append(tlv[3])
                a_pub = b2i(tlv[3])
                client_proof = tlv[4]
                u = b2i(H(pad(a_pub) + pad(b_pub)))
                x = b2i(H(salt + H(b"Pair-Setup:" + self.pin.encode())))
                s_premaster = pow((a_pub * pow(verifier, u, N)) % N, b_priv, N)
                key = H(i2b(s_premaster))
                hn = H(i2b(N))
                hg = H(i2b(G))
                proof = H(bytes(a ^ b for a, b in zip(hn, hg)) + H(b"Pair-Setup") + salt + i2b(a_pub) + i2b(b_pub) + key)
                if not hmac.compare_digest(proof, client_proof):
                    conn.sendall(http_response(200, "OK", tlv_encode([(6, b"\x04"), (7, b"\x02"), (8, b"\x00")])))
                    conn.close()
                    return
                session_key = hkdf(b"Pair-Setup-Encrypt-Salt", b"Pair-Setup-Encrypt-Info", key)
                server_proof = H(i2b(a_pub) + client_proof + key)
                conn.sendall(http_response(200, "OK", tlv_encode([(6, b"\x04"), (4, server_proof)])))
            elif seq == 5:
                enc = tlv[5]
                plain = aead_decrypt(session_key, b"PS-Msg05", enc)
                inner = tlv_decode(plain)
                self.client_id = inner[1]
                self.client_pub = inner[3]
                sig = inner[10]
                ios_x = hkdf(b"Pair-Setup-Controller-Sign-Salt", b"Pair-Setup-Controller-Sign-Info",
                             H(i2b(s_premaster)))
                if not ed_verify(self.client_pub, sig, ios_x + self.client_id + self.client_pub):
                    conn.sendall(http_response(200, "OK", tlv_encode([(6, b"\x06"), (7, b"\x02")])))
                    conn.close()
                    return
                self.paired = True
                self.revoked = False
                self.emit("paired", client_id=self.client_id.decode(errors="replace"))
                accessory_x = hkdf(b"Pair-Setup-Accessory-Sign-Salt", b"Pair-Setup-Accessory-Sign-Info",
                                   H(i2b(s_premaster)))
                accessory_sig = ed_sign(self.atv_seed, accessory_x + self.atv_id + self.atv_pub)
                inner_out = tlv_encode([(1, self.atv_id), (3, self.atv_pub), (10, accessory_sig)])
                enc_out = aead_encrypt(session_key, b"PS-Msg06", inner_out)
                conn.sendall(http_response(200, "OK", tlv_encode([(6, b"\x06"), (5, enc_out)])))
                conn.close()
                return
            else:
                conn.sendall(http_response(200, "OK", tlv_encode([(6, bytes([seq])), (7, b"\x01")])))
                conn.close()
                return
            buf = rest

    # -- Pair-Verify and RTSP -------------------------------------------------
    def handle_verified_connection(self, conn: socket.socket, buf: bytes):
        req = self._read_request(conn, buf)
        if req is None:
            conn.close()
            return
        parts, headers, body, rest = req
        tlv = tlv_decode(body)
        if tlv.get(6, b"")[0] != 1:
            conn.close()
            return
        client_pub = tlv[3]
        priv = X25519PrivateKey.generate()
        server_pub = priv.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
        shared = priv.exchange(X25519PublicKey.from_public_bytes(client_pub))
        session_key = hkdf(b"Pair-Verify-Encrypt-Salt", b"Pair-Verify-Encrypt-Info", shared)
        device_info = server_pub + self.atv_id + client_pub
        sig = ed_sign(self.atv_seed, device_info)
        inner = tlv_encode([(1, self.atv_id), (10, sig)])
        enc = aead_encrypt(session_key, b"PV-Msg02", inner)
        if self.revoked:
            conn.sendall(http_response(470, "Connection Refused"))
            conn.close()
            return
        conn.sendall(http_response(200, "OK", tlv_encode([(6, b"\x02"), (3, server_pub), (5, enc)])))
        req2 = self._read_request(conn, rest)
        if req2 is None:
            conn.close()
            return
        parts2, headers2, body2, rest2 = req2
        tlv2 = tlv_decode(body2)
        plain = aead_decrypt(session_key, b"PV-Msg03", tlv2[5])
        inner2 = tlv_decode(plain)
        if inner2[1] != self.client_id:
            conn.sendall(http_response(470, "Connection Refused"))
            conn.close()
            return
        sig2 = inner2[10]
        info = client_pub + self.client_id + server_pub
        if not ed_verify(self.client_pub, sig2, info):
            conn.sendall(http_response(470, "Connection Refused"))
            conn.close()
            return
        conn.sendall(http_response(200, "OK"))
        self.emit("verified")
        out_key = hkdf(b"Control-Salt", b"Control-Read-Encryption-Key", shared)
        in_key = hkdf(b"Control-Salt", b"Control-Write-Encryption-Key", shared)
        reader = HapReader(in_key)
        writer = HapReader(out_key)
        self._rtsp_loop(conn, rest2, reader, writer, shared)

    def _rtsp_loop(self, conn: socket.socket, buf: bytes, reader: HapReader,
                   writer: HapReader, shared: bytes):
        plain = b""
        self.session_count += 1
        self.emit("session", count=self.session_count)
        while self.running:
            if b"\r\n\r\n" not in plain:
                try:
                    chunk = conn.recv(8192)
                except socket.timeout:
                    continue
                except OSError:
                    return
                if not chunk:
                    return
                try:
                    plain += reader.feed(chunk)
                except Exception:
                    return
                continue
            head, _, rest = plain.partition(b"\r\n\r\n")
            lines = head.split(b"\r\n")
            parts = lines[0].decode("latin1").split(" ", 2)
            headers = {}
            for line in lines[1:]:
                k, _, v = line.partition(b":")
                headers[k.decode("latin1").strip().lower()] = v.decode("latin1").strip()
            length = int(headers.get("content-length", "0"))
            if len(rest) < length:
                try:
                    chunk = conn.recv(8192)
                except socket.timeout:
                    continue
                except OSError:
                    return
                if not chunk:
                    return
                try:
                    plain += reader.feed(chunk)
                except Exception:
                    return
                continue
            body, plain = rest[:length], rest[length:]
            method, uri = parts[0], parts[1]
            cseq = headers.get("cseq", "0")
            if method == "POST" and uri == "/feedback":
                self.feedback_count += 1
                self.emit("feedback", count=self.feedback_count)
                if self.mode("drop_rtsp"):
                    conn.close()
                    return
                conn.sendall(writer.encrypt(b"RTSP/1.0 200 OK\r\nCSeq: " + cseq.encode() + b"\r\nContent-Length: 0\r\n\r\n"))
                continue
            if method == "SETUP":
                obj = plistlib.loads(body) if body else {}
                if "streams" in obj:
                    seed = obj["streams"][0]["seed"]
                    data_port = self._ensure_data_listener(shared, seed)
                    reply = plistlib.dumps({"streams": [{"dataPort": data_port, "type": 130}]},
                                           fmt=plistlib.FMT_BINARY)
                    self.emit("data_setup", seed=seed, dataPort=data_port)
                else:
                    event_port = self._ensure_event_listener(shared)
                    reply = plistlib.dumps({"eventPort": event_port}, fmt=plistlib.FMT_BINARY)
                    self.emit("event_setup", eventPort=event_port)
                resp = (b"RTSP/1.0 200 OK\r\nCSeq: " + cseq.encode()
                        + b"\r\nContent-Type: application/x-apple-binary-plist\r\nContent-Length: "
                        + str(len(reply)).encode() + b"\r\n\r\n" + reply)
                conn.sendall(writer.encrypt(resp))
                continue
            if method == "RECORD":
                conn.sendall(writer.encrypt(b"RTSP/1.0 200 OK\r\nCSeq: " + cseq.encode()
                                           + b"\r\nSession: 1\r\nContent-Length: 0\r\n\r\n"))
                self.emit("record")
                continue
            conn.sendall(writer.encrypt(b"RTSP/1.0 200 OK\r\nCSeq: " + cseq.encode()
                                       + b"\r\nContent-Length: 0\r\n\r\n"))

    def _ensure_event_listener(self, shared: bytes) -> int:
        if self.event_conn is not None:
            try:
                self.event_conn.close()
            except OSError:
                pass
            self.event_conn = None
        ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        ls.bind((self.host, 0))
        ls.listen(4)
        self.event_port = ls.getsockname()[1]
        write_key = hkdf(b"Events-Salt", b"Events-Write-Encryption-Key", shared)
        read_key = hkdf(b"Events-Salt", b"Events-Read-Encryption-Key", shared)
        threading.Thread(target=self._event_accept, args=(ls, write_key, read_key), daemon=True).start()
        return self.event_port

    def _event_accept(self, ls, write_key, read_key):
        conn, _ = ls.accept()
        ls.close()
        self.event_conn = conn
        reader = HapReader(read_key)
        writer = HapReader(write_key)
        req = (b"RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Type: application/x-apple-binary-plist"
               b"\r\nContent-Length: 10\r\n\r\nsystem-info")
        conn.sendall(writer.encrypt(req))
        self.emit("event_system_info")
        try:
            data = conn.recv(65536)
            plain = reader.feed(data)
            if b"200 OK" in plain:
                self.emit("event_ack")
        except OSError:
            pass

    def _ensure_data_listener(self, shared: bytes, seed: int) -> int:
        if self.data_conn is not None:
            try:
                self.data_conn.close()
            except OSError:
                pass
            self.data_conn = None
        ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        ls.bind((self.host, 0))
        ls.listen(4)
        self.data_port = ls.getsockname()[1]
        salt = f"DataStream-Salt{seed}".encode()
        write_key = hkdf(salt, b"DataStream-Input-Encryption-Key", shared)
        read_key = hkdf(salt, b"DataStream-Output-Encryption-Key", shared)
        threading.Thread(target=self._data_accept, args=(ls, write_key, read_key), daemon=True).start()
        return self.data_port

    def _data_accept(self, ls, write_key, read_key):
        conn, _ = ls.accept()
        ls.close()
        self.data_conn = conn
        self.data_conn_count += 1
        reader = HapReader(read_key)
        writer = HapReader(write_key)
        self.emit("data_connected", count=self.data_conn_count)
        buf = b""
        while self.running:
            if self.data_channel_down or self.mode("dead_data"):
                time.sleep(0.2)
                continue
            try:
                chunk = conn.recv(65536)
            except socket.timeout:
                continue
            except OSError:
                return
            if not chunk:
                return
            try:
                buf += reader.feed(chunk)
            except Exception:
                return
            while True:
                frame = df_next(buf)
                if frame is None:
                    break
                buf = frame["rest"]
                payload = frame["payload"]
                if frame["type"].startswith(b"sync"):
                    conn.sendall(writer.encrypt(df_frame(b"rply" + b"\x00" * 8,
                                                         b"\x00" * 4, frame["seq"], b"")))
                if not payload:
                    continue
                try:
                    messages = mrp_unwrap(payload)
                except Exception:
                    continue
                for msg in messages:
                    self._handle_mrp(conn, writer, msg)
            if self.data_channel_down or self.mode("data_down"):
                # Simulate the tvOS silent-session defect: stop reading MRP
                # (and stop replying to pings), while /feedback keeps working.
                time.sleep(0.05)
                continue

    def _handle_mrp(self, conn, writer, msg):
        t = msg_type(msg)
        ident = msg_identifier(msg)
        self.mrp_types.append(t)
        self.emit("mrp", type=t)
        if t == 15:  # DeviceInfo -> reply DeviceInfo
            with self.mrp_lock:
                extra = self.send_unknown_fields or self.mode("unknown_fields")
                reply = devinfo_msg(self.name, "FAKE-ATV", self.power_count, extra_unknown=extra)
            conn.sendall(writer.encrypt(df_frame(b"sync" + b"\x00" * 8, b"comm",
                                                 int(time.time() * 1000) & 0xFFFFFFFF,
                                                 mrp_wrap([reply]))))
        elif t == 38:  # SetConnectionState
            self.emit("connected_state")
        elif t == 16:  # ClientUpdatesConfig
            self.emit("client_updates")
            # tvOS 27.2 behaviour: only playerPath, no client message.
            if self.send_27_2_player_only or self.mode("player_27_2"):
                conn.sendall(writer.encrypt(df_frame(
                    b"sync" + b"\x00" * 8, b"comm", int(time.time() * 1000) & 0xFFFFFFFF,
                    mrp_wrap([set_now_playing_player_msg("com.netflix.Netflix", "Netflix"),
                              set_state_msg(1)]))))
            else:
                conn.sendall(writer.encrypt(df_frame(
                    b"sync" + b"\x00" * 8, b"comm", int(time.time() * 1000) & 0xFFFFFFFF,
                    mrp_wrap([set_now_playing_client_msg("com.apple.TVWatchList", "TV"),
                              set_state_msg(2)]))))
        elif t == 24:  # GetKeyboardSession -> reply
            conn.sendall(writer.encrypt(df_frame(
                b"sync" + b"\x00" * 8, b"comm", int(time.time() * 1000) & 0xFFFFFFFF,
                mrp_wrap([pb_uint(1, 24)]))))
        elif t == 8:  # SendHIDEvent
            inner = pb_find(msg, 13, 2)
            payload = pb_find(inner, 1, 2) if inner else None
            if payload and len(payload) >= 6:
                page = int.from_bytes(payload[-17:-15], "big") if len(payload) >= 17 else 0
                usage = int.from_bytes(payload[-15:-13], "big") if len(payload) >= 15 else 0
                # Our 60-byte template: 43 prefix bytes then page/usage/down.
                page = int.from_bytes(payload[43:45], "big")
                usage = int.from_bytes(payload[45:47], "big")
                down = int.from_bytes(payload[47:49], "big")
                self.last_hid_down = down
                self.hid_events.append((page, usage, down))
                self.emit("hid", page=page, usage=usage, down=down)
            conn.sendall(writer.encrypt(df_frame(
                b"sync" + b"\x00" * 8, b"comm", int(time.time() * 1000) & 0xFFFFFFFF,
                mrp_wrap([command_result_msg(ident)]))))
        elif t == 41:  # WakeDevice
            self.power_count = 1
            self.emit("wake")
        elif t == 42:  # GenericMessage ping -> reply GenericMessage
            conn.sendall(writer.encrypt(df_frame(
                b"sync" + b"\x00" * 8, b"comm", int(time.time() * 1000) & 0xFFFFFFFF,
                mrp_wrap([pb_uint(1, 42)]))))

    def close(self):
        self.running = False
        try:
            self.sock.close()
        except OSError:
            pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=0)
    ap.add_argument("--pin", default="3939")
    ap.add_argument("--name", default="Living Room")
    ap.add_argument("--mode-file")
    ap.add_argument("--events")
    args = ap.parse_args()
    log = open(args.events, "w", buffering=1) if args.events else None
    tv = FakeAppleTV(args.host, args.port, args.pin, args.name, args.mode_file, log)
    # The first control connection may start with pair-pin-start. Other
    # connections start with Pair-Verify: dispatch by sniffing the path.
    print(json.dumps({"event": "ready", "port": tv.port}), flush=True)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        tv.close()


if __name__ == "__main__":
    main()