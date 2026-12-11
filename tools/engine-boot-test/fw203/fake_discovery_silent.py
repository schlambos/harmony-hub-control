#!/usr/bin/env python3
"""Silent Logitech discovery server for the engine-boot harness.

Binds 192.168.77.1:443 (the harness veth gateway; the engine resolves
svcs.myharmony.com there through the seeded /etc/hosts) and 192.168.77.1:80.
Accepts every TCP connection, logs it with a timestamp, and never sends a
byte: the dead-cloud shape behind #402/#377, where the hub's service
discovery (tasks/harmonywebservices/proxy/discovery.lua getRunTimeConfig,
via common.makeJsonRequest with no timeout argument) waits on a server
that never answers.

Each accepted connection is one populate attempt from the engine, so the
log shows the engine's retry cadence against a silent server.
"""
import socket
import threading
import time

START = time.time()


def hold(conn, peer, port):
    print(f"fake_discovery: t={time.time() - START:7.1f}s accept :{port} from {peer}", flush=True)
    try:
        while True:
            time.sleep(3600)
    except Exception:  # noqa: BLE001
        pass
    finally:
        try:
            conn.close()
        except Exception:  # noqa: BLE001
            pass


def serve(port):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("192.168.77.1", port))
    srv.listen(16)
    print(f"fake_discovery: listening on 192.168.77.1:{port} (silent)", flush=True)
    while True:
        conn, peer = srv.accept()
        threading.Thread(target=hold, args=(conn, peer, port), daemon=True).start()


if __name__ == "__main__":
    for p in (443, 80):
        threading.Thread(target=serve, args=(p,), daemon=True).start()
    while True:
        time.sleep(3600)
