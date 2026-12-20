#!/usr/bin/env python3
"""Fake Logitech cloud for the engine-boot harness (run.sh --cloud hang|refuse).

The point of the run is the owner's requirement: Logitech's servers being
slow, hanging or gone must never affect a hub running Melodious. So the fake
network has to be worse than a real outage:

  hang    every cloud host accepts the connection and never answers, and the
          resolver never answers. Nothing in the engine may wait on it.
  refuse  every cloud host refuses instantly (nothing is listening) and the
          resolver answers NXDOMAIN instantly: the cloud is simply gone.

What listens here is only reached by code that already decided to talk to the
cloud, which is what the blocker is supposed to prevent. The DNS half is the
part the HTTP guard cannot see: the stock online check resolves
ping.myharmony.com itself, so that name is deliberately left OUT of the
harness's /etc/hosts and has to go to this resolver.
"""
import socket
import struct
import sys
import threading
import time

MODE = sys.argv[1] if len(sys.argv) > 1 else "hang"
ADDR = "192.168.77.1"
PORTS = (80, 443, 5222, 8080, 18080)


def log(*a):
    print("fake_cloud[%s]:" % MODE, *a, flush=True)


# ------------------------------------------------------------------- TCP
def serve_forever(port):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((ADDR, port))
    srv.listen(64)
    log("listening on", port)
    while True:
        conn, peer = srv.accept()
        log("ACCEPT", port, peer)
        # hold it open and never write a byte, for as long as the harness runs
        threading.Thread(target=hold, args=(conn,), daemon=True).start()


def hold(conn):
    try:
        while True:
            time.sleep(3600)
    except Exception:
        pass
    finally:
        try:
            conn.close()
        except Exception:
            pass


# ------------------------------------------------------------------- DNS
def qname(query):
    """The first question's name, for the log."""
    try:
        labels = []
        i = 12
        while i < len(query) and query[i] != 0:
            n = query[i]
            labels.append(query[i + 1:i + 1 + n].decode("ascii", "replace"))
            i += n + 1
        return ".".join(labels)
    except Exception:
        return "?"


def dns_udp():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((ADDR, 53))
    log("dns udp up")
    while True:
        data, peer = sock.recvfrom(2048)
        log("DNS query for", qname(data), "from", peer)
        if MODE == "hang":
            continue  # never answer
        try:
            sock.sendto(nxdomain(data), peer)
        except Exception as exc:  # noqa: BLE001
            log("dns reply failed", exc)


def nxdomain(query):
    """A minimal NXDOMAIN reply echoing the question section."""
    tid = query[:2]
    # QR=1, AA=0, TC=0, RD=1, RA=1, RCODE=3 (NXDOMAIN)
    flags = struct.pack(">H", 0x8183)
    counts = struct.pack(">HHHH", 1, 0, 0, 0)
    # question section: copy from the query, from the 12-byte header on
    body = query[12:]
    end = 12
    while end < len(query) and query[end] != 0:
        end += query[end] + 1
    end += 5  # null label + qtype + qclass
    return tid + flags + counts + query[12:end]


def dns_tcp():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((ADDR, 53))
    srv.listen(16)
    log("dns tcp up")
    while True:
        conn, peer = srv.accept()
        log("DNS tcp", peer)
        if MODE == "hang":
            threading.Thread(target=hold, args=(conn,), daemon=True).start()
            continue
        try:
            conn.recv(2)
            query = conn.recv(2048)
            conn.sendall(struct.pack(">H", len(nxdomain(query))) + nxdomain(query))
        except Exception:
            pass
        finally:
            conn.close()


if __name__ == "__main__":
    log("starting")
    if MODE == "hang":
        for port in PORTS:
            threading.Thread(target=serve_forever, args=(port,), daemon=True).start()
    else:
        log("refuse mode: nothing listens on", PORTS)
    threading.Thread(target=dns_udp, daemon=True).start()
    threading.Thread(target=dns_tcp, daemon=True).start()
    while True:
        time.sleep(3600)
