#!/usr/bin/env python3
"""HTTP requests from real source addresses in the route-test client namespace.

The hub is 192.168.77.2 on the other end of the veth pair. Each connection
binds its source address, so a reply must use the hub's routing table rather
than a loopback route shared with the client.
"""
import http.client
import json
import os
import sys

HUB = "192.168.77.2"
PORT = 8080
CALL_TIMEOUT = int(os.environ.get("CLOUD_CALL_TIMEOUT", "30"))
CASES = (
    ("LAN source", "192.168.77.50"),
    ("public source", "203.0.113.10"),
    ("VPN source outside 100.64.0.0/10", "100.128.0.10"),
    ("VPN source inside 100.64.0.0/10", "100.64.0.10"),
)

results = []
for label, source in CASES:
    conn = None
    try:
        conn = http.client.HTTPConnection(HUB, PORT, timeout=CALL_TIMEOUT, source_address=(source, 0))
        conn.request("GET", "/api/version")
        response = conn.getresponse()
        body = response.read().decode("utf-8", "replace")
        payload = json.loads(body)
        ok = response.status == 200 and payload.get("ok") is True
        evidence = "source %s, HTTP %d, ok=%r" % (source, response.status, payload.get("ok"))
    except Exception as exc:
        ok = False
        evidence = "source %s, %s: %s" % (source, type(exc).__name__, exc)
    finally:
        if conn is not None:
            conn.close()
    results.append((ok, label, evidence))
    print("%s %s: %s" % ("PASS" if ok else "FAIL", label, evidence), flush=True)

with open("/out/route-report.txt", "w") as report:
    for ok, label, evidence in results:
        report.write("%s %s: %s\n" % ("PASS" if ok else "FAIL", label, evidence))

sys.exit(0 if all(ok for ok, _label, _evidence in results) else 1)
