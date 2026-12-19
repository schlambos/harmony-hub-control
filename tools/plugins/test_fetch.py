#!/usr/bin/env python3
"""End-to-end offline test for plugin-service --fetch under QEMU.

Runs inside a disposable Linux container as root with:
  --network none --cap-add NET_ADMIN

It builds a small private CA and per-host leaf certs, places a fake HTTPS
server at 203.0.113.10 (TEST-NET-3, allowed by fetch_address_refused) inside a
separate network namespace (`gw`) behind a veth router `10.200.0.1`, turns on
the real payload/scripts/offline_egress_guard.sh so there is no default route,
and drives the real MIPS test build of plugin-service (built with
tools/plugins/build_test_service.sh and the generated test roots header) via
qemu-mips.

Usage (inside the container):
    python3 tools/plugins/test_fetch.py --service /tmp/plugin-service-fetch-test \
        --mpk /tmp/fixture.mpk --ca-cert /tmp/ca.pem --ca-key /tmp/ca.key \
        [--qemu qemu-mips]

Or generate the CA + test_roots.h first with --gen-ca DIR so the caller can
compile plugin-service-fetch-test against DIR/test_roots.h:
    python3 tools/plugins/test_fetch.py --gen-ca /tmp/fetch-ca
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

REPO_ROOT = Path(__file__).resolve().parents[2]
SERVER_IP = "203.0.113.10"
BLACKHOLE_IP = "203.0.113.20"
STALE_IP = "203.0.113.99"
GW_IP = "10.200.0.1"
HUB_IP = "10.200.0.2"
ALLOWED_HOSTS = (
    "github.com",
    "release-assets.githubusercontent.com",
    "objects.githubusercontent.com",
    "github-releases.githubusercontent.com",
)
ALL_HOSTS = (*ALLOWED_HOSTS, "evil.example")
ROUTE_STATE = Path("/var/volatile/melodious-plugin-fetch.route")
GW_STATE = Path("/var/volatile/codex-default-gateway")
BLOCKER = Path("/data/codex/cloud_blocker.conf")
LAN_DEV = Path("/var/run/codex-lan-dev")
BASE_URL = "https://github.com/schlambos/melodious-plugins/releases/download/v1.0.0/example.mpk"
PLUGIN_ID = "example.fetch"


def run(cmd: list[str], *, check: bool = True, env: dict[str, str] | None = None,
        timeout: int = 30) -> subprocess.CompletedProcess[str]:
    r = subprocess.run(cmd, text=True, capture_output=True, env=env, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError(f"cmd {cmd} failed rc={r.returncode}: stdout={r.stdout!r} stderr={r.stderr!r}")
    return r


def make_ca(out_dir: Path, cn: str = "Melodious Test CA") -> tuple[Path, Path]:
    out_dir.mkdir(parents=True, exist_ok=True)
    key = out_dir / "ca.key"
    cert = out_dir / "ca.pem"
    run([
        "openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
        "-nodes", "-keyout", str(key), "-out", str(cert), "-days", "30",
        "-subj", f"/CN={cn}",
        "-addext", "basicConstraints=critical,CA:TRUE",
        "-addext", "keyUsage=critical,keyCertSign,cRLSign",
    ])
    return cert, key


def generate_ca_and_header(out_dir: Path) -> None:
    cert, _ = make_ca(out_dir)
    header = out_dir / "test_roots.h"
    run([sys.executable, str(REPO_ROOT / "tools/plugins/gen_fetch_roots.py"),
         "--pem", str(cert), "--out", str(header)])
    print(f"generated {cert}, {out_dir / 'ca.key'}, {header}")


def make_leaf(ca_cert: Path, ca_key: Path, out_dir: Path, name: str,
              san_dns: str, *, days: int = 10) -> tuple[Path, Path]:
    key = out_dir / f"{name}.key"
    csr = out_dir / f"{name}.csr"
    cert = out_dir / f"{name}.pem"
    ext = out_dir / f"{name}.ext"
    ext.write_text(
        f"subjectAltName=DNS:{san_dns}\n"
        "basicConstraints=CA:FALSE\n"
        "keyUsage=critical,digitalSignature\n"
        "extendedKeyUsage=serverAuth\n",
        encoding="utf-8",
    )
    run([
        "openssl", "req", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
        "-nodes", "-keyout", str(key), "-out", str(csr), "-subj", f"/CN={san_dns}",
    ])
    run([
        "openssl", "x509", "-req", "-in", str(csr), "-CA", str(ca_cert), "-CAkey", str(ca_key),
        "-CAserial", str(out_dir / "ca.srl"), "-CAcreateserial",
        "-out", str(cert), "-days", str(days), "-extfile", str(ext),
    ])
    return cert, key


def route_lines() -> list[list[str]]:
    lines = []
    for raw in Path("/proc/net/route").read_text(encoding="utf-8").splitlines()[1:]:
        parts = raw.split()
        if len(parts) >= 8:
            lines.append(parts)
    return lines


def ip_to_proc_hex(dotted: str) -> str:
    # /proc/net/route uses host-order little-endian hex on x86_64.
    packed = socket.inet_aton(dotted)
    return f"{int.from_bytes(packed, sys.byteorder):08X}"


def has_default_route() -> bool:
    return any(parts[1] == "00000000" and (int(parts[3], 16) & 0x2) for parts in route_lines())


def has_host_route(dotted: str) -> bool:
    want = ip_to_proc_hex(dotted)
    return any(parts[1] == want and parts[7] == "FFFFFFFF" for parts in route_lines())


def write_hosts(mapping: dict[str, str]) -> None:
    lines = ["127.0.0.1 localhost\n"]
    for host, ip in mapping.items():
        lines.append(f"{ip} {host}\n")
    Path("/etc/hosts").write_text("".join(lines), encoding="utf-8")


def default_hosts(ip: str = SERVER_IP) -> dict[str, str]:
    return {h: ip for h in ALL_HOSTS}


def run_guard(arg: str = "") -> None:
    cmd = ["sh", str(REPO_ROOT / "payload/scripts/offline_egress_guard.sh")]
    if arg:
        cmd.append(arg)
    run(cmd)


def start_server_script(ctrl_dir: Path, mpk: Path, ca_cert: Path, ca_key: Path) -> Path:
    certs_dir = ctrl_dir / "certs"
    certs_dir.mkdir()
    cert_map: dict[str, list[str]] = {}
    for host in ALL_HOSTS:
        c, k = make_leaf(ca_cert, ca_key, certs_dir, host.replace(".", "_"), host)
        cert_map[host] = [str(c), str(k)]
    rogue_cert, rogue_key = make_ca(ctrl_dir / "rogue", cn="Rogue CA")
    rc, rk = make_leaf(rogue_cert, rogue_key, certs_dir, "rogue_github", "github.com")
    cert_map["__rogue__"] = [str(rc), str(rk)]
    wc, wk = make_leaf(ca_cert, ca_key, certs_dir, "wrong_host", "evil.example")
    cert_map["__wrong__"] = [str(wc), str(wk)]

    (ctrl_dir / "certs.json").write_text(json.dumps(cert_map), encoding="utf-8")
    (ctrl_dir / "scenario.json").write_text(json.dumps({"mode": "ok"}), encoding="utf-8")
    (ctrl_dir / "log.jsonl").write_text("", encoding="utf-8")

    server_py = ctrl_dir / "server.py"
    server_py.write_text(r'''
import json, os, socket, ssl, sys, threading, time
from pathlib import Path

ctrl = Path(sys.argv[1])
bind_ip = sys.argv[2]
mpk_bytes = Path(sys.argv[3]).read_bytes()
cert_map = json.loads((ctrl / "certs.json").read_text())
contexts = {}
for name, (cert, key) in cert_map.items():
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    ctx.set_ciphers("ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256")
    ctx.load_cert_chain(cert, key)
    contexts[name] = ctx

log_lock = threading.Lock()
state = {"count": 0}
state_lock = threading.Lock()

def log_event(obj):
    with log_lock:
        with (ctrl / "log.jsonl").open("a") as f:
            f.write(json.dumps(obj) + "\n")

def current_scenario():
    return json.loads((ctrl / "scenario.json").read_text())

def make_sni_ctx():
    base = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    base.minimum_version = ssl.TLSVersion.TLSv1_2
    base.maximum_version = ssl.TLSVersion.TLSv1_2
    base.set_ciphers("ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256")
    base.load_cert_chain(*cert_map["github.com"])
    def pick(ssl_sock, server_name, _orig):
        sc = current_scenario()
        if sc.get("cert") == "rogue":
            ssl_sock.context = contexts["__rogue__"]
        elif sc.get("cert") == "wrong":
            ssl_sock.context = contexts["__wrong__"]
        elif server_name in contexts:
            ssl_sock.context = contexts[server_name]
        ssl_sock._seen_sni = server_name
    base.sni_callback = pick
    return base

sni_ctx = make_sni_ctx()

def handle(raw_conn):
    sc = current_scenario()
    mode = sc["mode"]
    with state_lock:
        state["count"] += 1
        seq = state["count"]
    try:
        conn = sni_ctx.wrap_socket(raw_conn, server_side=True)
    except Exception as exc:
        log_event({"seq": seq, "tls_error": str(exc), "mode": mode})
        try: raw_conn.close()
        except OSError: pass
        return
    try:
        conn.settimeout(10)
        buf = b""
        while b"\r\n\r\n" not in buf and len(buf) < 8192:
            chunk = conn.recv(4096)
            if not chunk:
                break
            buf += chunk
        first = buf.split(b"\r\n", 1)[0].decode("latin1")
        host = ""
        for line in buf.split(b"\r\n")[1:]:
            if line.lower().startswith(b"host:"):
                host = line.split(b":", 1)[1].strip().decode("latin1")
        sni = getattr(conn, "_seen_sni", None)
        log_event({"seq": seq, "mode": mode, "sni": sni, "host": host, "req": first})

        if mode == "redirect_chain":
            if host == "github.com":
                loc = "https://release-assets.githubusercontent.com/a/1?sp=r&sig=abc%3D"
                conn.sendall(f"HTTP/1.1 302 Found\r\nLocation: {loc}\r\nContent-Length: 0\r\n\r\n".encode())
            elif host == "release-assets.githubusercontent.com":
                loc = "https://objects.githubusercontent.com/a/2?token=xyz"
                conn.sendall(f"HTTP/1.1 307 Temporary Redirect\r\nLocation: {loc}\r\nContent-Length: 0\r\n\r\n".encode())
            elif host == "objects.githubusercontent.com":
                loc = "https://github-releases.githubusercontent.com/a/3"
                conn.sendall(f"HTTP/1.1 301 Moved Permanently\r\nLocation: {loc}\r\nContent-Length: 0\r\n\r\n".encode())
            else:
                (ctrl / "in-flight").write_text("1")
                half = len(mpk_bytes) // 2
                conn.sendall(f"HTTP/1.0 200 OK\r\nContent-Length: {len(mpk_bytes)}\r\n\r\n".encode() + mpk_bytes[:half])
                until = time.monotonic() + 10
                while not (ctrl / "release").exists() and time.monotonic() < until:
                    time.sleep(0.05)
                conn.sendall(mpk_bytes[half:])
        elif mode == "redirect_location":
            loc = sc["location"]
            if host == "github.com":
                conn.sendall(f"HTTP/1.1 302 Found\r\nLocation: {loc}\r\nContent-Length: 0\r\n\r\n".encode())
            else:
                conn.sendall(b"HTTP/1.0 200 OK\r\nContent-Length: 0\r\n\r\n")
        elif mode == "redirect_loop":
            loc = f"https://release-assets.githubusercontent.com/hop/{seq}"
            conn.sendall(f"HTTP/1.1 302 Found\r\nLocation: {loc}\r\nContent-Length: 0\r\n\r\n".encode())
        elif mode == "ok":
            conn.sendall(f"HTTP/1.0 200 OK\r\nContent-Length: {len(mpk_bytes)}\r\n\r\n".encode() + mpk_bytes)
        elif mode == "bad_sha":
            bad = bytearray(mpk_bytes)
            bad[-1] ^= 0xFF
            conn.sendall(f"HTTP/1.0 200 OK\r\nContent-Length: {len(bad)}\r\n\r\n".encode() + bytes(bad))
        elif mode == "oversize_header":
            conn.sendall(f"HTTP/1.0 200 OK\r\nContent-Length: {sc['length']}\r\n\r\n".encode())
        elif mode == "oversize_stream":
            conn.sendall(b"HTTP/1.0 200 OK\r\n\r\n" + mpk_bytes + b"X")
        elif mode == "truncated_stream":
            conn.sendall(b"HTTP/1.0 200 OK\r\n\r\n" + mpk_bytes[:-1])
            try:
                conn.settimeout(2)
                conn.unwrap()
            except OSError:
                pass
        elif mode == "chunked":
            conn.sendall(b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\ntest\r\n0\r\n\r\n")
        elif mode == "status":
            code = sc["status"]
            conn.sendall(f"HTTP/1.0 {code} Err\r\nContent-Length: 0\r\n\r\n".encode())
        elif mode == "drop_first":
            if sc.get("_drop_done_file") and not Path(sc["_drop_done_file"]).exists():
                Path(sc["_drop_done_file"]).write_text("1")
                conn.close()
                return
            conn.sendall(f"HTTP/1.0 200 OK\r\nContent-Length: {len(mpk_bytes)}\r\n\r\n".encode() + mpk_bytes)
        elif mode == "hang":
            time.sleep(sc.get("sleep", 3))
    except OSError:
        pass
    finally:
        try: conn.close()
        except OSError: pass

sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
sock.bind((bind_ip, 443))
sock.listen(16)
(ctrl / "ready").write_text("1")
while not (ctrl / "stop").exists():
    sock.settimeout(0.2)
    try:
        c, _ = sock.accept()
    except socket.timeout:
        continue
    threading.Thread(target=handle, args=(c,), daemon=True).start()
sock.close()
''', encoding="utf-8")
    return server_py


def read_log(ctrl_dir: Path) -> list[dict]:
    text = (ctrl_dir / "log.jsonl").read_text(encoding="utf-8").strip()
    if not text:
        return []
    return [json.loads(line) for line in text.splitlines()]


def reset_scenario(ctrl_dir: Path, scenario: dict) -> None:
    (ctrl_dir / "log.jsonl").write_text("", encoding="utf-8")
    for name in ("in-flight", "release", "drop-done"):
        p = ctrl_dir / name
        if p.exists():
            p.unlink()
    (ctrl_dir / "scenario.json").write_text(json.dumps(scenario), encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--gen-ca", type=Path, help="only generate ca.pem, ca.key and test_roots.h in DIR")
    parser.add_argument("--service", type=Path)
    parser.add_argument("--mpk", type=Path)
    parser.add_argument("--ca-cert", type=Path)
    parser.add_argument("--ca-key", type=Path)
    parser.add_argument("--qemu", default="qemu-mips")
    args = parser.parse_args()

    if args.gen_ca:
        generate_ca_and_header(args.gen_ca)
        return 0
    if not (args.service and args.mpk and args.ca_cert and args.ca_key):
        parser.error("--service, --mpk, --ca-cert and --ca-key are required")
    if os.getuid() != 0:
        parser.error("must run as root inside a disposable Linux container")

    mpk_bytes = args.mpk.read_bytes()
    mpk_size = len(mpk_bytes)
    mpk_sha = hashlib.sha256(mpk_bytes).hexdigest()

    saved_hosts = Path("/etc/hosts").read_bytes()
    with tempfile.TemporaryDirectory(prefix="fetch-test-") as tmp_s:
        tmp = Path(tmp_s)
        ctrl = tmp / "ctrl"
        ctrl.mkdir()
        root = Path("/data/codex/plugins")
        root.mkdir(parents=True, mode=0o700, exist_ok=True)
        (root / "registry").mkdir(mode=0o700, exist_ok=True)
        (root / "slots").mkdir(mode=0o700, exist_ok=True)

        for p in (BLOCKER, GW_STATE, LAN_DEV):
            p.parent.mkdir(parents=True, exist_ok=True)
        if LAN_DEV.exists():
            LAN_DEV.unlink()
        off_flag = Path("/etc/melodious-off")
        if off_flag.exists():
            off_flag.unlink()

        # Build isolated hub <-> gw topology.
        run(["ip", "netns", "add", "gw"])
        server_proc = None
        try:
            run(["ip", "link", "add", "ath0", "type", "veth", "peer", "name", "veth-gw"])
            run(["ip", "link", "set", "veth-gw", "netns", "gw"])
            run(["ip", "addr", "add", f"{HUB_IP}/24", "dev", "ath0"])
            run(["ip", "link", "set", "ath0", "up"])
            run(["ip", "netns", "exec", "gw", "ip", "addr", "add", f"{GW_IP}/24", "dev", "veth-gw"])
            run(["ip", "netns", "exec", "gw", "ip", "link", "set", "veth-gw", "up"])
            run(["ip", "netns", "exec", "gw", "ip", "link", "set", "lo", "up"])
            run(["ip", "netns", "exec", "gw", "ip", "addr", "add", f"{SERVER_IP}/32", "dev", "lo"])
            # Blackhole IP: gw routes it to a non-existent ARP neighbour so connect() stalls.
            run(["ip", "netns", "exec", "gw", "ip", "route", "add", f"{BLACKHOLE_IP}/32", "via", "10.200.0.99", "dev", "veth-gw"])
            run(["ip", "netns", "exec", "gw", "sh", "-c", "echo 1 > /proc/sys/net/ipv4/ip_forward || true"])

            # Start with a default route, then let the real guard strip it.
            run(["route", "add", "default", "gw", GW_IP, "dev", "ath0"])
            BLOCKER.write_text("1\n", encoding="utf-8")
            run_guard()
            assert not has_default_route(), "offline_egress_guard.sh did not delete default route"
            assert GW_STATE.read_text(encoding="utf-8").strip() == GW_IP
            assert not has_host_route(SERVER_IP)

            write_hosts(default_hosts())
            server_py = start_server_script(ctrl, args.mpk, args.ca_cert, args.ca_key)
            server_proc = subprocess.Popen(
                ["ip", "netns", "exec", "gw", sys.executable, str(server_py), str(ctrl), SERVER_IP, str(args.mpk)]
            )
            until = time.monotonic() + 10
            while not (ctrl / "ready").exists():
                if server_proc.poll() is not None:
                    raise RuntimeError("fake HTTPS server exited early")
                if time.monotonic() > until:
                    raise RuntimeError("fake HTTPS server did not become ready")
                time.sleep(0.05)

            def fetch(url: str = BASE_URL, sha: str = mpk_sha, size: int = mpk_size,
                      extra_env: dict[str, str] | None = None, timeout: int = 30,
                      ensure: bool = False) -> tuple[int, dict]:
                env = os.environ.copy()
                if extra_env:
                    env.update(extra_env)
                cmd = [args.qemu, str(args.service), "--fetch", url, sha, str(size)]
                if ensure:
                    cmd.append("--ensure")
                r = subprocess.run(cmd, text=True, capture_output=True, env=env, timeout=timeout)
                try:
                    data = json.loads(r.stdout.strip().splitlines()[-1])
                except Exception as exc:
                    raise AssertionError(f"bad output rc={r.returncode} stdout={r.stdout!r} stderr={r.stderr!r}") from exc
                return r.returncode, data

            def check_clean(msg: str) -> None:
                assert not has_host_route(SERVER_IP), f"{msg}: server host route leaked"
                assert not has_host_route(BLACKHOLE_IP), f"{msg}: blackhole host route leaked"
                assert not ROUTE_STATE.exists(), f"{msg}: {ROUTE_STATE} leaked"
                leftovers = [p.name for p in Path("/var/volatile").glob("melodious-plugin-fetch.*") if p.name != "melodious-plugin-fetch.lock"]
                assert not leftovers, f"{msg}: staging leftovers {leftovers}"

            def check_not_installed(msg: str) -> None:
                r = run([args.qemu, str(args.service), "--list"])
                listed = json.loads(r.stdout)
                assert not listed["plugins"], f"{msg}: unexpected install {listed}"

            def remove_plugin() -> None:
                run([args.qemu, str(args.service), "--remove", PLUGIN_ID], check=False)

            # 1. Stale route + staging file sweep, AND 3-redirect chain + guard tick mid-fetch.
            run(["route", "add", "-host", STALE_IP, "gw", GW_IP, "dev", "ath0"])
            packed_ip = int.from_bytes(socket.inet_aton(STALE_IP), "big")
            packed_gw = int.from_bytes(socket.inet_aton(GW_IP), "big")
            ROUTE_STATE.write_text(f"{packed_ip} {packed_gw} ath0\n", encoding="utf-8")
            stale_stage = Path("/var/volatile/melodious-plugin-fetch.stale0")
            stale_stage.write_bytes(b"stale")

            reset_scenario(ctrl, {"mode": "redirect_chain"})
            env = os.environ.copy()
            proc = subprocess.Popen(
                [args.qemu, str(args.service), "--fetch", BASE_URL, mpk_sha, str(mpk_size)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env,
            )
            until = time.monotonic() + 15
            while not (ctrl / "in-flight").exists():
                if proc.poll() is not None:
                    out, err = proc.communicate()
                    raise AssertionError(f"happy-path fetch exited early rc={proc.returncode} out={out!r} err={err!r}")
                if time.monotonic() > until:
                    proc.kill()
                    raise AssertionError("happy-path fetch never reached final hop")
                time.sleep(0.05)

            assert has_host_route(SERVER_IP), "host route was not added for fetch"
            assert not has_default_route(), "fetch added a default route"
            assert ROUTE_STATE.exists(), "route state file missing during fetch"
            assert not has_host_route(STALE_IP), "stale route was not swept"
            assert not stale_stage.exists(), "stale staging file was not swept"
            run_guard("tick")
            assert has_host_route(SERVER_IP), "offline_egress_guard.sh deleted active fetch host route"
            assert not has_default_route(), "offline_egress_guard.sh added a default route"
            (ctrl / "release").write_text("1")
            out, err = proc.communicate(timeout=20)
            assert proc.returncode == 0, f"happy path failed rc={proc.returncode} out={out!r} err={err!r}"
            res = json.loads(out.strip().splitlines()[-1])
            assert res.get("ok") is True, res
            check_clean("happy path")
            logs = read_log(ctrl)
            assert [e["sni"] for e in logs] == list(ALLOWED_HOSTS), logs
            listed = json.loads(run([args.qemu, str(args.service), "--list"]).stdout)
            assert [p["manifest"]["id"] for p in listed["plugins"]] == [PLUGIN_ID], listed
            remove_plugin()
            print("ok: happy path (3 redirects, SNI, route dance with guard active, stale sweep, install)")

            # 1b. Legacy conversion explicitly selects --ensure; ordinary fetch stays --install.
            reset_scenario(ctrl, {"mode": "ok"})
            rc, data = fetch(ensure=True)
            assert rc == 0 and data.get("ok") is True, (rc, data)
            rc, data = fetch(ensure=True)
            assert rc == 0 and data.get("changed") is False, (rc, data)
            check_clean("conversion ensure")
            remove_plugin()
            print("ok: conversion fetch uses --ensure and leaves identical installed bytes unchanged")

            # 2. Entry allowlist refusals.
            reset_scenario(ctrl, {"mode": "ok"})
            for bad_url in (
                "http://github.com/schlambos/melodious-plugins/releases/download/v1.0.0/example.mpk",
                "https://evil.example/schlambos/melodious-plugins/releases/download/v1.0.0/example.mpk",
                "https://github.com/other/melodious-plugins/releases/download/v1.0.0/example.mpk",
                "https://github.com/schlambos/melodious-plugins/releases/download/v1.0.0/example.mpk?x=1",
                "https://github.com/schlambos/melodious-plugins/releases/download/../example.mpk",
                "https://github.com:443/schlambos/melodious-plugins/releases/download/v1.0.0/example.mpk",
            ):
                rc, data = fetch(url=bad_url)
                assert rc != 0 and data.get("error") == "url_refused", (bad_url, data)
            assert read_log(ctrl) == [], "refused entry URL touched server"
            check_clean("entry refusals")
            print("ok: entry allowlist refusals")

            # 3. Redirect refusals.
            for bad_loc in (
                "https://evil.example/example.mpk",
                "http://release-assets.githubusercontent.com/example.mpk",
                "https://github.com/schlambos/melodious-plugins/releases/download/v1.0.0/other.mpk",
            ):
                reset_scenario(ctrl, {"mode": "redirect_location", "location": bad_loc})
                rc, data = fetch()
                assert rc != 0 and data.get("error") == "redirect_refused", (bad_loc, data)
                assert all(e.get("host") == "github.com" for e in read_log(ctrl)), read_log(ctrl)
                check_clean(f"redirect {bad_loc}")
            reset_scenario(ctrl, {"mode": "redirect_loop"})
            rc, data = fetch()
            assert rc != 0 and data.get("error") == "redirect_refused", data
            assert len(read_log(ctrl)) == 4, read_log(ctrl)  # entry + 3 redirects max
            check_clean("redirect loop")
            print("ok: redirect refusals (off-list, http, github.com, >3 hops)")

            # 4. Private / refused resolved addresses.
            for priv in ("127.0.0.1", "10.0.0.1", "172.16.0.1", "192.168.1.1", "169.254.1.1", "0.0.0.0"):
                write_hosts(default_hosts(priv))
                reset_scenario(ctrl, {"mode": "ok"})
                rc, data = fetch()
                assert rc != 0 and data.get("error") == "address_refused", (priv, data)
                assert read_log(ctrl) == [], f"{priv} reached server"
                check_clean(f"private {priv}")
            write_hosts(default_hosts())
            print("ok: private/loopback/link-local/0.0.0.0 resolved address refusals")

            # 5. TLS certificate checks + unset clock.
            for cert_mode in ("rogue", "wrong"):
                reset_scenario(ctrl, {"mode": "ok", "cert": cert_mode})
                rc, data = fetch()
                assert rc != 0 and data.get("error") == "certificate_refused", (cert_mode, data)
                check_clean(f"cert {cert_mode}")
            reset_scenario(ctrl, {"mode": "ok"})
            future = str(int(time.time()) + 365 * 86400)
            rc, data = fetch(extra_env={"MELODIOUS_FETCH_TEST_NOW": future})
            assert rc != 0 and data.get("error") == "certificate_refused", data
            rc, data = fetch(extra_env={"MELODIOUS_FETCH_TEST_NOW": "1000"})
            assert rc != 0 and data.get("error") == "clock_not_set", data
            check_clean("tls/clock")
            print("ok: TLS untrusted CA, wrong hostname, expired cert, unset clock")

            # 6. Bad SHA-256, oversize, size mismatch, chunked.
            reset_scenario(ctrl, {"mode": "bad_sha"})
            rc, data = fetch()
            assert rc != 0 and data.get("error") == "hash_mismatch", data
            check_not_installed("bad_sha")
            check_clean("bad_sha")

            reset_scenario(ctrl, {"mode": "oversize_header", "length": 256 * 1024 + 1})
            rc, data = fetch()
            assert rc != 0 and data.get("error") == "package_too_large", data
            check_not_installed("oversize_header")

            reset_scenario(ctrl, {"mode": "oversize_header", "length": mpk_size + 1})
            rc, data = fetch()
            assert rc != 0 and data.get("error") == "size_mismatch", data

            reset_scenario(ctrl, {"mode": "oversize_stream"})
            rc, data = fetch()
            assert rc != 0 and data.get("error") == "size_mismatch", data

            reset_scenario(ctrl, {"mode": "truncated_stream"})
            rc, data = fetch()
            assert rc != 0 and data.get("error") == "size_mismatch", data

            reset_scenario(ctrl, {"mode": "chunked"})
            rc, data = fetch()
            assert rc != 0 and data.get("error") == "bad_response", data
            check_not_installed("size/chunked")
            check_clean("size/chunked")
            print("ok: bad SHA-256, oversize, size mismatch, truncated, chunked")

            # 7. HTTP error status codes.
            reset_scenario(ctrl, {"mode": "status", "status": 404})
            rc, data = fetch()
            assert rc != 0 and data.get("error") == "not_found", data
            reset_scenario(ctrl, {"mode": "status", "status": 500})
            rc, data = fetch()
            assert rc != 0 and data.get("error") == "http_error" and data.get("status") == 500, data
            check_clean("http errors")
            print("ok: HTTP 404 and 500 handling")

            # 8. Single retry on dropped connection.
            reset_scenario(ctrl, {"mode": "drop_first", "_drop_done_file": str(ctrl / "drop-done")})
            rc, data = fetch()
            assert rc == 0 and data.get("ok") is True, data
            assert len(read_log(ctrl)) == 2, read_log(ctrl)
            remove_plugin()
            check_clean("retry")
            print("ok: single retry on dropped connection")

            # 9. Read timeout and connect timeout.
            reset_scenario(ctrl, {"mode": "hang", "sleep": 4})
            rc, data = fetch(extra_env={"MELODIOUS_FETCH_TEST_TOTAL_MS": "600"}, timeout=15)
            assert rc != 0 and data.get("error") == "timeout", data
            check_clean("read timeout")

            write_hosts(default_hosts(BLACKHOLE_IP))
            reset_scenario(ctrl, {"mode": "ok"})
            rc, data = fetch(extra_env={"MELODIOUS_FETCH_TEST_CONNECT_MS": "300", "MELODIOUS_FETCH_TEST_TOTAL_MS": "1500"}, timeout=15)
            assert rc != 0 and data.get("error") == "timeout", data
            check_clean("connect timeout")
            write_hosts(default_hosts())
            print("ok: read timeout and connect timeout with route cleanup")

            # 10. Blocker off (default route present): fetch succeeds without adding host route.
            BLOCKER.write_text("0\n", encoding="utf-8")
            run_guard()
            assert has_default_route(), "guard did not restore default route when blocker off"
            reset_scenario(ctrl, {"mode": "ok"})
            rc, data = fetch()
            assert rc == 0 and data.get("ok") is True, data
            assert has_default_route()
            check_clean("blocker off")
            remove_plugin()
            print("ok: blocker off (default route untouched)")

            print("fetch e2e: all checks passed")
            return 0
        finally:
            (ctrl / "stop").write_text("1")
            if server_proc is not None:
                try:
                    server_proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    server_proc.kill()
            run(["ip", "netns", "del", "gw"], check=False)
            run(["ip", "link", "del", "ath0"], check=False)
            Path("/etc/hosts").write_bytes(saved_hosts)


if __name__ == "__main__":
    sys.exit(main())
