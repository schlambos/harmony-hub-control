#!/usr/bin/env python3
"""Minimal fake hal daemon for the engine-boot harness.

Listens on 127.0.0.1:16716 (where tasks/hal/main.lua connects), speaks the
stock LTCP framing (tasks/hal/core/ltcp.lua) enough to answer the hbus
commands the software-update check needs: wifi.status and rf.info. Everything
else gets a generic 200 with empty data.
"""
import json
import os
import signal
import socket
import sys
import time

START = time.time()
RESET_FILE = "/out/fake-hal-reset"
WIFI_DELAY_S = float(os.environ.get("FAKE_WIFI_DELAY_S", "0"))
WIFI_DOWN = {"wlan": {"ssid": "", "gateway": "0.0.0.0", "address": "0.0.0.0"}, "servers": {}}
WIFI_STATUS = {
    "wlan": {
        "ssid": "EngineBootTest",
        "gateway": "192.168.77.1",
        "address": "192.168.77.2",
        "state": "connected",
    },
    "servers": {},
}


def read_exact(conn, buf, n):
    while len(buf) < n:
        chunk = conn.recv(65536)
        if not chunk:
            raise ConnectionError("closed")
        buf += chunk
    return buf[:n], buf[n:]


def parse_frame(conn, buf):
    """Return (mid, payload_bytes, rest_buf)."""
    hdr, buf = read_exact(conn, buf, 4)
    service, cmd, mid, nparams = hdr[0], hdr[1], hdr[2], hdr[3] & 63
    if service != 255:
        raise ValueError(f"bad service {service}")
    packets = 0
    for _ in range(nparams):
        b, buf = read_exact(conn, buf, 1)
        length = b[0] & 63
        if length == 0:  # string param, NUL terminated (leading byte included by stock parser)
            while True:
                c, buf = read_exact(conn, buf, 1)
                if c == b"\x00":
                    break
            packets = 0
        else:
            data, buf = read_exact(conn, buf, length)
            packets = int.from_bytes(data, "big")
    payload = b""
    for _ in range(max(0, packets - 1)):
        h, buf = read_exact(conn, buf, 2)
        ln = h[1]
        if ln & 64:
            lsb, buf = read_exact(conn, buf, 1)
            size = ((ln & 63) << 8) | lsb[0]
        else:
            size = ln & 63
        data, buf = read_exact(conn, buf, size)
        payload += data
    return mid, payload, buf


def form_frame(mid, payload: bytes) -> bytes:
    # primary: FF 08 mid|80 01 [01][noPkt]; secondaries: [seq][len...][data]
    chunks = [payload[i : i + 16383] for i in range(0, len(payload), 16383)] or [b""]
    no_pkt = 1 + len(chunks)
    out = bytes([255, 8, mid | 128, 1, 1, no_pkt])
    seq = 0
    for chunk in chunks:
        ln = len(chunk)
        if ln > 63:
            out += bytes([seq & 63, 128 | 64 | ((ln >> 8) & 63), ln & 255])
        else:
            out += bytes([seq & 63, 128 | ln])
        out += chunk
        seq += 1
    return out


def answer(req: dict) -> dict:
    global START
    if os.path.exists(RESET_FILE):
        try:
            os.unlink(RESET_FILE)
        except OSError:
            pass
        START = time.time()
        print("fake_hal: reset wifi delay clock", flush=True)
    cmd = req.get("cmd", "")
    if cmd == "wifi.status":
        data = WIFI_STATUS if time.time() - START >= WIFI_DELAY_S else WIFI_DOWN
    elif cmd == "rf.info":
        data = {"Devices": {}}
    else:
        data = {}
    return {"id": req.get("id"), "code": 200, "data": data}


def serve_conn(conn):
    # hal/main.lua sends a single 0x01 byte right after connect.
    first = conn.recv(1)
    if not first:
        return
    buf = b""
    while True:
        try:
            mid, payload, buf = parse_frame(conn, buf)
        except (ConnectionError, ValueError) as exc:
            print(f"fake_hal: frame end: {exc}", flush=True)
            return
        try:
            req = json.loads(payload.decode("utf-8", "replace"))
        except Exception:
            req = {}
        print(f"fake_hal: cmd={req.get('cmd')}", flush=True)
        resp = json.dumps(answer(req), separators=(",", ":")).encode()
        conn.sendall(form_frame(mid, resp))


def main():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 16716))
    srv.listen(2)
    print("fake_hal: listening on 16716", flush=True)
    while True:
        conn, _ = srv.accept()
        print("fake_hal: engine connected", flush=True)
        try:
            serve_conn(conn)
        except Exception as exc:  # noqa: BLE001
            print(f"fake_hal: conn error: {exc}", flush=True)
        finally:
            conn.close()


if __name__ == "__main__":
    main()
