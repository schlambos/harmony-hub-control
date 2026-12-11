#!/usr/bin/env python3
"""Cold-hub end-to-end root test under wedged discovery + forced status 5.

Runs inside the engine-boot container after Stage 1 (wedge_probe.py):
  1. Clears /etc/tdeenable and starts a fresh cold engine (Boot A) with
     maxAge=11s and fake_sus.py empty, forces status 5, and waits until
     fake_discovery_silent.py accepts :443 and wedges Boot A.
  2. Launches the real harmony_xmpp_root_shell.py (--host 192.168.77.1
     --no-shell) with NO manual step against the wedged status-5 hub.
  3. Watches for /out/reboot-requested (or simulates a watchdog reset if
     Boot A is already too wedged to answer reboot) and starts Boot B with
     fake_sus.py empty forcing status 5 again and maxAge=60s so the tool's
     tight 8088 race + full 500-chunk Dropbear upload + port 22 check can
     complete inside qemu-mips.
"""
import os
import signal
import subprocess
import sys
import time

HUB = os.environ.get("HUB", "/hub")
HUB_ID = os.environ.get("HUB_ID", "12345678")
STAGE1_ENGINE_PID = int(os.environ.get("ENGINE_PID", "0") or "0")


def kill_by_name(*names: str) -> None:
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        pid = int(entry)
        if pid == os.getpid():
            continue
        try:
            with open(f"/proc/{pid}/cmdline", "rb") as fh:
                cmd = fh.read().decode("utf-8", "replace")
            if any(name in cmd for name in names):
                os.kill(pid, signal.SIGKILL)
        except OSError:
            pass


def start_engine(log_path: str) -> subprocess.Popen:
    fh = open(log_path, "w")
    return subprocess.Popen(
        ["chroot", HUB, "/bin/sh", "-c", "cd /opt/luaworks && exec ./luaworks --datadir=/data"],
        stdout=fh,
        stderr=subprocess.STDOUT,
    )


def wait_for_log(path: str, needle: str, timeout: float = 30.0) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with open(path, "r", errors="replace") as fh:
                if needle in fh.read():
                    return True
        except OSError:
            pass
        time.sleep(0.2)
    return False


def force_status_5() -> None:
    subprocess.run(
        [
            "chroot",
            HUB,
            "/data/codex/bin/codex_hbus",
            HUB_ID,
            "setup.firmware?check",
            '{"caller":"packagemgr","retryCount":1,"package":["rootcertificates"]}',
        ],
        capture_output=True,
        timeout=8,
        check=False,
    )


def restart_fake_hal(_delay_s: float = 6.0) -> None:
    with open("/out/fake-hal-reset", "w") as fh:
        fh.write("1\n")


def main() -> int:
    # Stop Stage 1 engine and reset to a cold unrooted hub.
    if STAGE1_ENGINE_PID > 0:
        try:
            os.kill(STAGE1_ENGINE_PID, signal.SIGKILL)
        except OSError:
            pass
    kill_by_name("luaworks", "qemu-mips-static")
    time.sleep(0.5)
    tde_path = os.path.join(HUB, "etc/tdeenable")
    if os.path.exists(tde_path):
        os.remove(tde_path)
    reboot_flag = "/out/reboot-requested"
    if os.path.exists(reboot_flag):
        os.remove(reboot_flag)

    reboot_script = os.path.join(HUB, "sbin/reboot")
    if os.path.islink(reboot_script) or os.path.exists(reboot_script):
        os.unlink(reboot_script)
    with open(reboot_script, "w") as fh:
        fh.write("#!/bin/sh\ntouch /out/reboot-requested\nkillall luaworks 2>/dev/null || true\n")
    os.chmod(reboot_script, 0o755)
    restart_fake_hal(6.0)

    rc_path = os.path.join(HUB, "data/discovery/RuntimeConfig.json")
    with open("/seed/discovery/RuntimeConfig.json", "r") as fh:
        rc_text = fh.read()
    with open(rc_path, "w") as fh:
        fh.write(rc_text)

    # Boot A: force status 5 and let fake_discovery_silent.py wedge it.
    boot_a_log = "/out/engine-bootA.log"
    eng_a = start_engine(boot_a_log)
    if not wait_for_log(boot_a_log, "hbushttpserverconnector", 30.0):
        print("Boot A did not open 8088", flush=True)
        return 1
    # Wait briefly for discoveryTimer (5s) + Wi-Fi check, then force status 5.
    wait_for_log(boot_a_log, "resetTime value is changed", 15.0)
    force_status_5()

    # Wait for fake_discovery_silent to accept a new :443 connection (Boot A wedged).
    disc_log = "/out/fake-discovery.log"
    before_lines = 0
    if os.path.exists(disc_log):
        with open(disc_log, "r", errors="replace") as fh:
            before_lines = fh.read().count("accept :443")
    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline:
        with open(disc_log, "r", errors="replace") as fh:
            if fh.read().count("accept :443") > before_lines:
                break
        time.sleep(0.5)
    time.sleep(1.0)

    # Prepare dummy SSH keypair + stub ssh-keygen (not installed in the minimal image).
    priv = "/tmp/wedge_key"
    pub = "/tmp/wedge_key.pub"
    pub_line = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA wedge-test\n"
    with open(priv, "w") as fh:
        fh.write("dummy-private-key\n")
    with open(pub, "w") as fh:
        fh.write(pub_line)
    bin_dir = "/tmp/wedge_bin"
    os.makedirs(bin_dir, exist_ok=True)
    sk = os.path.join(bin_dir, "ssh-keygen")
    with open(sk, "w") as fh:
        fh.write(f"#!/bin/sh\nprintf '%s' '{pub_line.strip()}\\n'\n")
    os.chmod(sk, 0o755)
    tool_env = dict(os.environ)
    tool_env["PATH"] = bin_dir + ":" + tool_env.get("PATH", "")

    tool_log = open("/out/root-tool.log", "w")
    tool = subprocess.Popen(
        [
            sys.executable,
            "-u",
            "/src/harmony_xmpp_root_shell.py",
            "--host",
            "192.168.77.1",
            "--hub-id",
            HUB_ID,
            "--no-shell",
            "--ssh-wait",
            "45",
            "--dropbearmulti",
            "/src/dropbearmulti",
            "--private-key",
            priv,
            "--pubkey",
            pub,
        ],
        stdout=tool_log,
        stderr=subprocess.STDOUT,
        env=tool_env,
    )

    # Wait until the tool enters reboot-race recovery, then simulate the watchdog/reboot into Boot B.
    deadline = time.monotonic() + 35.0
    while tool.poll() is None and time.monotonic() < deadline:
        if os.path.exists(reboot_flag):
            break
        try:
            with open("/out/root-tool.log", "r", errors="replace") as fh:
                if "restarting it to catch" in fh.read():
                    time.sleep(1.5)
                    break
        except OSError:
            pass
        time.sleep(0.3)

    eng_a.kill()
    eng_a.wait()
    kill_by_name("luaworks", "qemu-mips-static")

    # Boot B: still running fake_sus.py empty + fake_discovery_silent.py, with maxAge=60
    # so the full 500-chunk Dropbear upload + discovery install finishes under qemu-mips.
    with open(rc_path, "w") as fh:
        fh.write(rc_text.replace('"maxAge":11', '"maxAge":60').replace('"maxAge":86400', '"maxAge":60'))
    restart_fake_hal(6.0)

    boot_b_log = "/out/engine-bootB.log"
    eng_b = start_engine(boot_b_log)
    if wait_for_log(boot_b_log, "hbushttpserverconnector", 25.0):
        # Wait for discoveryTimer (5s) or force status 5 via SUS right away.
        wait_for_log(boot_b_log, "resetTime value is changed", 10.0)
        force_status_5()

    rc = tool.wait(timeout=120)
    tool_log.close()
    eng_b.kill()
    eng_b.wait()
    kill_by_name("luaworks", "dropbear", "qemu-mips-static")

    with open("/out/root-tool.log", "r", errors="replace") as fh:
        out = fh.read()
    print(out, flush=True)
    if rc != 0:
        print(f"wedge_root_test: tool exited {rc}", flush=True)
        return 1
    if "ssh_port_22_open=True" not in out:
        print("wedge_root_test: ssh_port_22_open=True missing", flush=True)
        return 1
    if "Caught the startup window on boot" not in out:
        print("wedge_root_test: reboot-race recovery line missing", flush=True)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
