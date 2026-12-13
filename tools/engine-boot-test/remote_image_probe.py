#!/usr/bin/env python3
"""Fetch a stored remote image through the stock engine's LTCP server.

A screen remote asks the engine for its background on the LTCP transport
(127.0.0.1:16717). This probe makes the same proxy.resource?get call, so it
exercises netservicestarter's local image handler inside the real task
sandbox. A large (multi-chunk) image is served only if the handler tickles
the watchdog and yields with the APIs the sandbox actually provides; the
old `coroutine.running()` reference killed the task before an answer.
"""
import json
import os
import socket
import sys
import time

HOST = "127.0.0.1"
PORT = 16717
IMAGE = os.environ.get("REMOTE_IMAGE_FILE", "/hub/data/resources/bg_engineboot.png")
URI = os.environ.get(
    "REMOTE_IMAGE_URI",
    "https://images.example.invalid/UserImages/105/bg_engineboot.png",
)
REQUEST_ID = "engine-boot-remote-image"
# Stock verifiers.lua numbers its LTCP source table: 1 = luaworks. A remote
# sends the equivalent source for its RF/BT path.
SOURCE = int(os.environ.get("REMOTE_IMAGE_SOURCE", "1"))


def recv_exact(conn, buf, n):
    while len(buf) < n:
        chunk = conn.recv(65536)
        if not chunk:
            raise ConnectionError("closed")
        buf += chunk
    return buf[:n], buf[n:]


def read_packets(conn):
    """Yield each complete LTCP payload from the engine's response."""
    buf = b""
    while True:
        hdr, buf = recv_exact(conn, buf, 4)
        service, command, _mid, nparams = hdr[0], hdr[1], hdr[2], hdr[3] & 63
        if service != 255:
            raise ValueError("bad LTCP service %r" % service)
        packets = 0
        for _ in range(nparams):
            b, buf = recv_exact(conn, buf, 1)
            length = b[0] & 63
            if length == 0:
                while True:
                    c, buf = recv_exact(conn, buf, 1)
                    if c == b"\x00":
                        break
            else:
                data, buf = recv_exact(conn, buf, length)
                packets = int.from_bytes(data, "big")
        payload = b""
        for _ in range(max(0, packets - 1)):
            h, buf = recv_exact(conn, buf, 2)
            ln = h[1]
            if ln & 64:
                lsb, buf = recv_exact(conn, buf, 1)
                size = ((ln & 63) << 8) | lsb[0]
            else:
                size = ln & 63
            data, buf = recv_exact(conn, buf, size)
            payload += data
        yield command, payload


def request_packet(payload, mid):
    """The stock LTCP command request: one packet count, then the data."""
    chunks = [payload[i:i + 16383] for i in range(0, len(payload), 16383)] or [b""]
    primary = bytes([255, 8, mid, 1, 1, 1 + len(chunks)])
    out = bytearray(primary)
    seq = 0
    for chunk in chunks:
        ln = len(chunk)
        if ln > 63:
            out += bytes([seq & 63, 128 | 64 | ((ln >> 8) & 63), ln & 255])
        else:
            out += bytes([seq & 63, 128 | ln])
        out += chunk
        seq += 1
    return bytes(out)


def main():
    with open(IMAGE, "rb") as f:
        image = f.read()
    body = json.dumps(
        {
            "id": REQUEST_ID,
            "cmd": "proxy.resource?get",
            "source": SOURCE,
            "params": {"uri": URI},
        },
        separators=(",", ":"),
    ).encode()

    deadline = time.time() + 30
    while True:
        try:
            conn = socket.create_connection((HOST, PORT), timeout=5)
            break
        except OSError:
            if time.time() > deadline:
                raise
            time.sleep(0.5)
    with conn:
        conn.settimeout(20)
        conn.sendall(request_packet(body, 7))
        payload = None
        for _command, candidate in read_packets(conn):
            payload = candidate
            break
    if payload is None:
        raise SystemExit("FAIL no answer to proxy.resource?get")

    text = payload.decode("latin1")
    try:
        head, offset = json.JSONDecoder().raw_decode(text)
    except ValueError as exc:
        raise SystemExit("FAIL answer is not JSON plus a binary tail: %r" % text[:200]) from exc
    data = head.get("data") if isinstance(head, dict) else None
    if not isinstance(data, dict) or data.get("code") != "200":
        raise SystemExit("FAIL image not served: %s" % text[:300])
    if head.get("id") != REQUEST_ID:
        raise SystemExit("FAIL wrong response id: %r" % head.get("id"))
    try:
        served = text[offset:].encode("latin1")
    except UnicodeEncodeError as exc:
        raise SystemExit("FAIL binary tail is not byte-preserving") from exc
    if served != image:
        raise SystemExit(
            "FAIL served image differs: expected %d bytes, got %d" % (len(image), len(served))
        )
    print(
        "PASS proxy.resource?get over LTCP served the %d-byte image in %d read chunks"
        % (len(image), (len(image) + 8191) // 8192)
    )
    read_chunks = (len(image) + 8191) // 8192
    expected_yields = read_chunks + 1
    ticks = data.get("probeTicks")
    yields = data.get("probeYields")
    if not isinstance(ticks, int) or ticks < expected_yields:
        raise SystemExit(
            "FAIL keep-alive ran %r times, expected at least %d" % (ticks, expected_yields)
        )
    if not isinstance(yields, int) or yields < expected_yields:
        raise SystemExit(
            "FAIL handler yielded %r times, expected at least %d for %d read chunks"
            % (yields, expected_yields, read_chunks)
        )
    print(
        "PASS the handler yielded %d times while serving the image (watchdog ticks: %d)"
        % (yields, ticks)
    )


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:  # noqa: BLE001 - the harness reports the failure
        print("FAIL remote image probe: %s" % exc)
        sys.exit(1)