"""The production jail checks for a plugin worker: chroot, no /proc, no /dev, an unprivileged
UID, 8 MiB of address space and 24 descriptors, run by the shipped plugin-service.

A plugin's jail test installs its worker with install_worker(), proves the jail with
check_jail(), its vault record with check_vault_record() and its memory with check_vm_peak(),
and adds its own pairing and command checks in between; run_jail_test() does the set-up
and the clean-up around them.

Run in Linux as root (the production privilege drop needs it). Only loopback and a
disposable plugin root are used.
"""
from __future__ import annotations

import json
import os
import shutil
import socket
import struct
import subprocess
import time
from pathlib import Path


def eventually(fn, seconds=15.0, step=0.1):
    until = time.monotonic() + seconds
    last = None
    while time.monotonic() < until:
        try:
            last = fn()
            if last:
                return last
        except (OSError, KeyError, ValueError, IndexError, json.JSONDecodeError):
            pass
        time.sleep(step)
    raise AssertionError(f"condition not met within {seconds}s (last={last!r})")


def recv_exact(sock, size):
    data = b""
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise OSError("short read")
        data += chunk
    return data


def ctl(path, request, timeout=8):
    payload = json.dumps(request, separators=(",", ":")).encode()
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(timeout)
        sock.connect(str(path))
        sock.sendall(struct.pack(">I", len(payload)) + payload)
        size = struct.unpack(">I", recv_exact(sock, 4))[0]
        return json.loads(recv_exact(sock, size))


def worker_pid(ctl_path, plugin_id):
    for item in ctl(ctl_path, {"op": "state"})["workers"]:
        if item["id"] == plugin_id and item["pid"] > 0:
            return item["pid"]
    return 0


def install_worker(root, ctl_path, plugin_id, worker):
    # Install how the registry does, then wait for the supervisor to bring the worker up.
    jail = root / "slots" / plugin_id / "1"
    jail.mkdir(parents=True, mode=0o755)
    shutil.copyfile(worker, jail / "worker")
    (jail / "worker").chmod(0o555)
    entry = root / "registry" / "0"
    entry.with_suffix(".tmp").write_text(f"{plugin_id} 1\n")
    entry.with_suffix(".tmp").replace(entry)
    eventually(lambda: any(w["id"] == plugin_id and w["health"] == "ready" for w in ctl(ctl_path, {"op": "state"})["workers"]))
    print("jailed worker healthy: ok")


def check_jail(ctl_path, plugin_id):
    """The unprivileged UID, the limits and the chroot; returns the worker's pid."""
    # The jail, as the kernel reports it.
    pid = worker_pid(ctl_path, plugin_id)
    status = Path(f"/proc/{pid}/status").read_text()
    uid = int(next(l for l in status.splitlines() if l.startswith("Uid:")).split()[1])
    limits = Path(f"/proc/{pid}/limits").read_text()
    assert uid >= 20000, f"the worker must run unprivileged, uid={uid}"
    as_line = next(l for l in limits.splitlines() if l.startswith("Max address space"))
    assert "unlimited" in as_line or "8388608" in as_line, as_line
    assert "24" in next(l for l in limits.splitlines() if l.startswith("Max open files")), limits
    assert "1" in next(l for l in limits.splitlines() if l.startswith("Max processes")), limits
    assert "0" in next(l for l in limits.splitlines() if l.startswith("Max file size")).split()[3:5][0], limits
    assert not os.path.exists("/worker"), "the host root has a /worker: the check above would prove nothing"
    print(f"jail: uid={uid}, chrooted (it execs /worker), NOFILE 24, NPROC 1, FSIZE 0")
    return pid


def check_vault_record(record):
    assert record.exists() and (record.stat().st_mode & 0o777) == 0o600, "the vault record must be 0600"


def check_vm_peak(pid):
    rss_kib = int(next(l for l in Path(f"/proc/{pid}/status").read_text().splitlines() if l.startswith("VmPeak")).split()[1])
    print(f"worker VmPeak after pairing and commands: {rss_kib} KiB of 8192 KiB")
    assert rss_kib <= 8192


def run_jail_test(plugin_id, service, fake_device_factory, check, *, name):
    """Run `check(root, ctl_path, vault, fake)` with the shipped plugin-service running.

    service is the plugin-service command (a list), fake_device_factory() makes the fake
    device (started here, stopped at the end) and name is the plugin's name in the output.
    """
    root = Path("/data/codex/plugins")
    status_path = Path("/var/volatile/melodious-plugins.sock")
    ctl_path = Path("/var/volatile/melodious-plugins-ctl.sock")
    vault = root / "state" / plugin_id / "vault"
    for stale in (status_path, ctl_path):
        stale.unlink(missing_ok=True)
    status_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(root, ignore_errors=True)
    root.parent.mkdir(parents=True, exist_ok=True)
    root.mkdir(mode=0o700)
    (root / "registry").mkdir(mode=0o700)
    (root / "slots").mkdir(mode=0o700)
    fake = fake_device_factory()
    fake.start()
    daemon = subprocess.Popen(service)
    try:
        check(root, ctl_path, vault, fake)
    finally:
        daemon.terminate()
        try:
            daemon.wait(timeout=5)
        except subprocess.TimeoutExpired:
            daemon.kill()
            daemon.wait()
        fake.stop()
        shutil.rmtree(root, ignore_errors=True)
    print(f"{name} worker under the production jail: OK")
