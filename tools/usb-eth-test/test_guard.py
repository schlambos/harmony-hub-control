#!/usr/bin/env python3
"""Tests for payload/scripts/offline_egress_guard.sh's USB Ethernet parts.

The guard runs for real under dash (a POSIX shell like the hub's BusyBox
ash) with only the hub's own commands on PATH, against fake route (a
routing table kept in routes.json and printed like `route -n`) and
wpa_cli commands and a temporary /sys tree. It must route the private
ranges and multicast through the interface usb_eth_service.sh names in
codex-lan-dev (only while the service's worker runs and that interface can
actually carry them), and when the worker is gone, have the service hand
everything back to Wi-Fi. GuardAndService runs the guard together with the
real usb_eth_service.sh in test_service.py's sandbox.

Run via tools/usb-eth-test/run_tests.sh (or directly with python3).
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
GUARD = REPO / "payload" / "scripts" / "offline_egress_guard.sh"
SHELL = [shutil.which("dash") or "/bin/sh"]

# The hub's commands (see test_service.py), less those faked here.
HUB_COMMANDS = ("[", "[[", "awk", "cat", "chmod", "cp", "cut", "date", "dirname", "dmesg",
                "echo", "expr", "grep", "hostname", "id", "kill", "ln", "ls", "md5sum",
                "mkdir", "mv", "nice", "pidof", "ps", "renice", "rm", "sed", "sh", "sleep",
                "test", "time", "touch", "tr", "which")

FAKE_ROUTE = r'''#!PYTHON
import json, os, sys
db = os.environ["FAKE_ROUTES"]
routes = json.load(open(db)) if os.path.exists(db) else []
a = sys.argv[1:]
def save(): json.dump(routes, open(db, "w"))
def opt(name, default=None):
    return a[a.index(name) + 1] if name in a else default
if a and a[0] == "-n":
    print("Kernel IP routing table")
    print("Destination     Gateway         Genmask         Flags Metric Ref    Use Iface")
    for r in routes:
        flags = "UG" if r["gw"] != "0.0.0.0" else "U"
        print(f'{r["net"]:<15} {r["gw"]:<15} {r["mask"]:<15} {flags:<5} {r["metric"]:<6} 0        0 {r["dev"]}')
    sys.exit(0)
with open(os.environ["FAKE_LOG"], "a") as f: f.write("route " + " ".join(a) + "\n")
cmd = a[0]
if "default" in a:
    net, mask = "0.0.0.0", "0.0.0.0"
else:
    net = opt("-net") or opt("-host"); mask = opt("netmask", "255.255.255.255")
r = {"net": net, "mask": mask, "gw": opt("gw", "0.0.0.0"), "dev": opt("dev", "?"), "metric": opt("metric", "0")}
if cmd == "add":
    if any(x["net"] == net and x["mask"] == mask and x["dev"] == r["dev"] and x["metric"] == r["metric"] for x in routes):
        sys.exit(1)
    routes.append(r); save()
elif cmd == "del":
    for i, x in enumerate(routes):
        if x["net"] == net and x["mask"] == mask and (r["dev"] == "?" or x["dev"] == r["dev"]) and ("metric" not in a or x["metric"] == r["metric"]):
            del routes[i]; save(); sys.exit(0)
    sys.exit(1)
'''

# ifconfig ath0: Wi-Fi's address while the test writes one to wifi-ip.
FAKE_IFCONFIG = """#!/bin/sh
if [ "$1" = ath0 ] && [ -s "$FAKE_WIFI_IP" ]; then
  echo "ath0      Link encap:Ethernet  HWaddr 00:04:20:00:00:01"
  echo "          inet addr:$(cat "$FAKE_WIFI_IP")  Bcast:192.168.1.255  Mask:255.255.255.0"
fi
"""

FAKE_WPA = """#!/bin/sh
echo "wpa_cli $*" >> "$FAKE_LOG"
[ -f "$FAKE_WPA_FAIL" ] && echo FAIL
exit 0
"""


class GuardHub(unittest.TestCase):
    """A temporary hub: Wi-Fi on 192.168.1.0/24, the cloud blocker on, the
    gateway 192.168.1.1 saved by the guard."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="usbeth-guard-"))
        t = self.tmp
        for d in ("run", "data", "bin", "hubbin", "sys/class/net/ath0"):
            (t / d).mkdir(parents=True, exist_ok=True)
        (t / "data/cloud_blocker.conf").write_text("1\n")
        (t / "run/gateway").write_text("192.168.1.1\n")
        (t / "routes.json").write_text(json.dumps([
            {"net": "192.168.1.0", "mask": "255.255.255.0", "gw": "0.0.0.0", "dev": "ath0", "metric": "0"},
            {"net": "224.0.0.0", "mask": "240.0.0.0", "gw": "0.0.0.0", "dev": "ath0", "metric": "0"},
        ]))
        (t / "wifi-ip").write_text("192.168.1.50\n")
        # The resolvers the guard reads (GUARD_RESOLV) and the host routes it
        # keeps for them (GUARD_DNS_STATE): a router on the LAN, as DHCP usually hands out.
        (t / "resolv.conf").write_text("nameserver 192.168.1.1\n")
        for name, body in (("route", FAKE_ROUTE.replace("#!PYTHON", "#!" + sys.executable, 1)), ("wpa_cli", FAKE_WPA),
                           ("ifconfig", FAKE_IFCONFIG)):
            p = t / "bin" / name
            p.write_text(body)
            p.chmod(0o755)
        for name in HUB_COMMANDS:
            real = shutil.which(name, path="/usr/bin:/bin:/usr/sbin:/sbin")
            if real:
                os.symlink(real, t / "hubbin" / name)
        path = f"{t / 'bin'}:{t / 'hubbin'}"
        self.env = {
            "PATH": path, "USBETH_PATH": path, "USBETH_BLOCKER": str(t / "data/cloud_blocker.conf"),
            "USBETH_SYS": str(t / "sys"), "FAKE_ROUTES": str(t / "routes.json"),
            "FAKE_LOG": str(t / "calls.log"), "FAKE_WPA_FAIL": str(t / "wpa-fails"),
            "FAKE_WIFI_IP": str(t / "wifi-ip"),
            "GUARD_RESOLV": str(t / "resolv.conf"), "GUARD_DNS_STATE": str(t / "run/dns-routes"),
        }
        # usb_eth_service.sh's worker, alive unless a test ends it (kill_worker).
        self.worker = subprocess.Popen(["sleep", "300"])
        self.addCleanup(self._kill_worker_cleanup)
        (t / "run/codex-usb-eth-worker.pid").write_text(f"{self.worker.pid}\n")

    def _kill_worker_cleanup(self):
        try:
            self.worker.kill()
        except (ProcessLookupError, OSError):
            pass
        try:
            self.worker.wait(timeout=10)
        except subprocess.TimeoutExpired:
            try:
                self.worker.kill()
            except (ProcessLookupError, OSError):
                pass
            self.worker.wait(timeout=10)

    def kill_worker(self):
        try:
            self.worker.kill()
        except (ProcessLookupError, OSError):
            pass
        self.worker.wait()

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def routes(self):
        return json.loads((self.tmp / "routes.json").read_text())

    def route_metric(self, net, dev):
        return [r["metric"] for r in self.routes() if r["net"] == net and r["dev"] == dev]

    def plug_adapter(self):
        (self.tmp / "sys/class/net/eth2").mkdir(parents=True, exist_ok=True)

    def wait_for(self, path, seconds=5.0):
        import time
        end = time.time() + seconds
        while time.time() < end:
            if path.exists():
                return True
            time.sleep(0.05)
        return False


class EgressGuardLanDevice(GuardHub):
    """offline_egress_guard.sh routes through the LAN device usb_eth_service.sh names,
    and reconnects Wi-Fi if the service turned it off and its worker is gone."""

    def guard(self, **extra):
        e = dict(self.env, GUARD_USBETH_WIFI_OFF=str(self.tmp / "run/codex-usb-eth-wifi-off"),
                 GUARD_USBETH_PID=str(self.tmp / "run/codex-usb-eth-worker.pid"),
                 GUARD_USBETH_SERVICE=str(self.tmp / "no-usb_eth_service.sh"))
        e.update(extra)
        e = dict(e, GUARD_PATH=self.env["USBETH_PATH"], GUARD_BLOCKER=self.env["USBETH_BLOCKER"],
                 GUARD_GATEWAY_STATE=str(self.tmp / "run/gateway"), GUARD_PID_FILE=str(self.tmp / "run/guard.pid"),
                 GUARD_LAN_DEV_FILE=str(self.tmp / "run/codex-lan-dev"), GUARD_SYS=self.env["USBETH_SYS"],
                 GUARD_LOG=str(self.tmp / "guard.log"))
        return subprocess.run(SHELL + [str(GUARD)], env=e, capture_output=True, text=True, timeout=30)

    def private(self):
        return sorted((r["net"], r["gw"], r["dev"]) for r in self.routes() if r["net"] in ("10.0.0.0", "172.16.0.0", "192.168.0.0"))

    def test_private_routes_follow_the_lan_device(self):
        r = self.routes()
        r.append({"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.1", "dev": "ath0", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.guard()
        # The default route stays; private ranges use the saved gateway on Wi-Fi.
        self.assertEqual(self.route_metric("0.0.0.0", "ath0"), ["0"])
        self.assertEqual({d for _, _, d in self.private()}, {"ath0"})
        self.assertEqual(len(self.private()), 3)
        # The adapter takes over: the guard moves them (and multicast) to eth2.
        self.plug_adapter()
        r = self.routes()
        r.append({"net": "192.168.1.0", "mask": "255.255.255.0", "gw": "0.0.0.0", "dev": "eth2", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        (self.tmp / "run/codex-lan-dev").write_text("eth2\n")
        self.guard()
        self.assertEqual({d for _, _, d in self.private()}, {"eth2"})
        self.assertEqual(len(self.private()), 3)
        self.assertEqual(self.route_metric("224.0.0.0", "eth2"), ["0"])
        self.assertEqual(self.route_metric("224.0.0.0", "ath0"), [])
        # Adapter gone: back to Wi-Fi.
        (self.tmp / "run/codex-lan-dev").unlink()
        self.guard()
        self.assertEqual({d for _, _, d in self.private()}, {"ath0"})
        self.assertEqual(self.route_metric("224.0.0.0", "ath0"), ["0"])

    def test_an_adapter_without_an_address_or_off_the_gateways_subnet_is_ignored(self):
        r = self.routes()
        r.append({"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.1", "dev": "ath0", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.guard()
        self.plug_adapter()
        (self.tmp / "run/codex-lan-dev").write_text("eth2\n")
        # eth2 exists but has no address (no connected route): nothing moves.
        self.guard()
        self.assertEqual({d for _, _, d in self.private()}, {"ath0"})
        self.assertEqual(self.route_metric("224.0.0.0", "ath0"), ["0"])
        # An address on another subnet than the saved gateway: still nothing moves.
        r = self.routes()
        r.append({"net": "10.9.8.0", "mask": "255.255.255.0", "gw": "0.0.0.0", "dev": "eth2", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.guard()
        self.assertEqual({d for _, _, d in self.private()}, {"ath0"})
        self.assertEqual(len(self.private()), 3)
        self.assertEqual(self.route_metric("224.0.0.0", "ath0"), ["0"])

    def guard_env(self):
        return dict(GUARD_USBETH_WIFI_OFF=str(self.tmp / "run/codex-usb-eth-wifi-off"),
                    GUARD_USBETH_PID=str(self.tmp / "run/codex-usb-eth-worker.pid"))

    def test_reconnects_wifi_if_the_service_worker_is_gone(self):
        state = self.tmp / "run/codex-usb-eth-wifi-off"
        state.write_text("")
        # A live worker: leave Wi-Fi to it.
        live = subprocess.Popen(["sleep", "30"])
        def _cleanup_live():
            try:
                live.kill()
            except (ProcessLookupError, OSError):
                pass
            try:
                live.wait(timeout=10)
            except subprocess.TimeoutExpired:
                live.wait(timeout=10)
        self.addCleanup(_cleanup_live)
        (self.tmp / "run/codex-usb-eth-worker.pid").write_text(f"{live.pid}\n")
        self.guard(**self.guard_env())
        self.assertTrue(state.exists())
        self.assertNotIn("wpa_cli", (self.tmp / "calls.log").read_text() if (self.tmp / "calls.log").exists() else "")
        # The worker is gone: the guard reconnects Wi-Fi.
        live.kill()
        live.wait()
        self.guard(**self.guard_env())
        self.assertFalse(state.exists())
        self.assertIn("wpa_cli -i ath0 reconnect", (self.tmp / "calls.log").read_text())
        self.assertIn("reconnected Wi-Fi", (self.tmp / "guard.log").read_text())

    def test_a_running_guard_announces_its_watchdog(self):
        caps = self.tmp / "run/guard.caps"
        e = dict(self.env, GUARD_PATH=self.env["USBETH_PATH"], GUARD_BLOCKER=self.env["USBETH_BLOCKER"],
                 GUARD_GATEWAY_STATE=str(self.tmp / "run/gateway"), GUARD_PID_FILE=str(self.tmp / "run/guard.pid"),
                 GUARD_LAN_DEV_FILE=str(self.tmp / "run/codex-lan-dev"), GUARD_SYS=self.env["USBETH_SYS"],
                 GUARD_LOG=str(self.tmp / "guard.log"), GUARD_CAPS_FILE=str(caps),
                 GUARD_USBETH_WIFI_OFF=str(self.tmp / "run/codex-usb-eth-wifi-off"),
                 GUARD_USBETH_PID=str(self.tmp / "run/codex-usb-eth-worker.pid"))
        g = subprocess.Popen(SHELL + [str(GUARD), "monitor"], env=e, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        def _cleanup_guard():
            try:
                if g.poll() is None:
                    g.kill()
            except (ProcessLookupError, OSError):
                pass
            try:
                g.wait(timeout=10)
            except subprocess.TimeoutExpired:
                try:
                    g.kill()
                except (ProcessLookupError, OSError):
                    pass
                g.wait(timeout=10)
        self.addCleanup(_cleanup_guard)
        self.assertTrue(self.wait_for(caps))
        self.assertEqual(caps.read_text().strip(), "wifi-watchdog")
        self.assertEqual((self.tmp / "run/guard.pid").read_text().strip(), str(g.pid))
        # A hangup (the end of the SSH session an installer started it from)
        # leaves it running: until the next boot nothing would restart it.
        import time, signal
        g.send_signal(signal.SIGHUP)
        time.sleep(1.5)
        self.assertIsNone(g.poll(), "the guard exited on SIGHUP")
        self.assertTrue(caps.exists())
        g.terminate()
        g.wait(timeout=10)
        self.assertFalse(caps.exists(), "the guard left its caps file behind")

    def test_with_the_blocker_off_the_default_route_decides_like_the_service(self):
        # A gateway saved back when the blocker was on (another network) must
        # not keep multicast on Wi-Fi while the service uses the cable.
        (self.tmp / "data/cloud_blocker.conf").write_text("0\n")
        (self.tmp / "run/gateway").write_text("10.0.0.1\n")
        self.plug_adapter()
        r = self.routes()
        r += [{"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.1", "dev": "ath0", "metric": "0"},
              {"net": "192.168.1.0", "mask": "255.255.255.0", "gw": "0.0.0.0", "dev": "eth2", "metric": "0"}]
        (self.tmp / "routes.json").write_text(json.dumps(r))
        (self.tmp / "run/codex-lan-dev").write_text("eth2\n")
        self.guard()
        self.assertEqual(self.route_metric("224.0.0.0", "eth2"), ["0"])
        self.assertEqual(self.route_metric("224.0.0.0", "ath0"), [])

    def test_the_watchdog_keeps_trying_if_the_reconnect_fails(self):
        self.kill_worker()
        state = self.tmp / "run/codex-usb-eth-wifi-off"
        state.write_text("")
        (self.tmp / "wpa-fails").write_text("")
        self.guard()
        self.assertTrue(state.exists(), "the state went although the reconnect failed")
        (self.tmp / "wpa-fails").unlink()
        self.guard()
        self.assertFalse(state.exists())

    def test_a_cable_on_another_network_never_becomes_the_gateway(self):
        # The guard leaves the adapter's default route for usb_eth_service.sh
        # to demote; its router is never saved as the hub's gateway.
        self.plug_adapter()
        r = self.routes()
        r += [{"net": "10.9.0.0", "mask": "255.255.255.0", "gw": "0.0.0.0", "dev": "eth2", "metric": "0"},
              {"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "10.9.0.1", "dev": "eth2", "metric": "0"}]
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.guard()
        self.assertEqual((self.tmp / "run/gateway").read_text().strip(), "192.168.1.1")
        self.assertEqual(self.route_metric("0.0.0.0", "eth2"), ["0"], "the guard changed the adapter's default route")
        self.assertEqual({d for _, _, d in self.private()}, {"ath0"})
        # Wi-Fi's own default route is still learned.
        r = self.routes() + [{"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.254", "dev": "ath0", "metric": "0"}]
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.guard()
        self.assertEqual((self.tmp / "run/gateway").read_text().strip(), "192.168.1.254")

    def test_a_hub_on_the_cable_alone_learns_its_gateway_from_it(self):
        (self.tmp / "wifi-ip").write_text("")
        (self.tmp / "run/gateway").unlink()
        self.plug_adapter()
        r = self.routes() + [{"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.1", "dev": "eth2", "metric": "0"}]
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.guard()
        self.assertEqual((self.tmp / "run/gateway").read_text().strip(), "192.168.1.1")

    def test_the_installers_replace_a_guard_from_before_the_watchdog(self):
        # The old guard traps TERM to remove its pid file and keeps looping.
        sys.path.insert(0, str(REPO))
        import importlib.util
        spec = importlib.util.spec_from_file_location("install_webui_snippets", REPO / "install_webui.py")
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        pidf = self.tmp / "run/old-guard.pid"
        old = self.tmp / "old_guard.sh"
        old.write_text(f'#!/bin/sh\necho $$ > {pidf}\ntrap \'rm -f "{pidf}"\' 0 1 2 15\nwhile :; do sleep 1; done\n')
        g = subprocess.Popen(SHELL + [str(old)], env=self.env)
        def _cleanup_old():
            try:
                if g.poll() is None:
                    g.kill()
            except (ProcessLookupError, OSError):
                pass
            try:
                g.wait(timeout=10)
            except subprocess.TimeoutExpired:
                try:
                    g.kill()
                except (ProcessLookupError, OSError):
                    pass
                g.wait(timeout=10)
        self.addCleanup(_cleanup_old)
        self.assertTrue(self.wait_for(pidf))
        snippet = mod.GUARD_REPLACE.replace("/var/run/codex-offline-egress.pid", str(pidf))
        subprocess.run(SHELL + ["-c", snippet], env=self.env, timeout=30)
        import time
        time.sleep(0.3)
        self.assertIsNotNone(g.poll(), "the old guard survived the installer's replacement")
        self.assertFalse(pidf.exists())

    def test_a_running_guard_puts_back_its_pid_file(self):
        caps = self.tmp / "run/guard.caps"
        pidf = self.tmp / "run/guard.pid"
        e = dict(self.env, GUARD_PATH=self.env["USBETH_PATH"], GUARD_BLOCKER=self.env["USBETH_BLOCKER"],
                 GUARD_GATEWAY_STATE=str(self.tmp / "run/gateway"), GUARD_PID_FILE=str(pidf),
                 GUARD_LAN_DEV_FILE=str(self.tmp / "run/codex-lan-dev"), GUARD_SYS=self.env["USBETH_SYS"],
                 GUARD_LOG=str(self.tmp / "guard.log"), GUARD_CAPS_FILE=str(caps))
        g = subprocess.Popen(SHELL + [str(GUARD), "monitor"], env=e, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        def _cleanup_guard2():
            try:
                if g.poll() is None:
                    g.kill()
            except (ProcessLookupError, OSError):
                pass
            try:
                g.wait(timeout=10)
            except subprocess.TimeoutExpired:
                try:
                    g.kill()
                except (ProcessLookupError, OSError):
                    pass
                g.wait(timeout=10)
        self.addCleanup(_cleanup_guard2)
        self.assertTrue(self.wait_for(pidf))
        pidf.unlink()
        self.assertTrue(self.wait_for(pidf, 6), "the guard didn't put its pid file back")
        self.assertEqual(pidf.read_text().strip(), str(g.pid))
        g.terminate()
        g.wait(timeout=10)

    def test_the_installers_keep_a_new_guards_pid_file(self):
        # init.sh's loop may start the new guard while the installer waits for
        # the old one to go: its pid file must survive the installer's cleanup.
        import importlib.util
        spec = importlib.util.spec_from_file_location("install_webui_snippets2", REPO / "install_webui.py")
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        pidf = self.tmp / "run/guard2.pid"
        old = subprocess.Popen(["sleep", "30"])
        new = subprocess.Popen(["sleep", "30"])
        def _cleanup_old_new():
            for p in (old, new):
                try:
                    p.kill()
                except (ProcessLookupError, OSError):
                    pass
            for p in (old, new):
                try:
                    p.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    try:
                        p.kill()
                    except (ProcessLookupError, OSError):
                        pass
                    p.wait(timeout=10)
        self.addCleanup(_cleanup_old_new)
        pidf.write_text(f"{old.pid}\n")
        # The new guard writes its pid while the snippet sleeps after killing the old one.
        snippet = mod.GUARD_REPLACE.replace("/var/run/codex-offline-egress.pid", str(pidf))
        snippet = snippet.replace("sleep 1;", f"sleep 1; echo {new.pid} > {pidf};", 1)
        subprocess.run(SHELL + ["-c", snippet], env=self.env, timeout=30)
        self.assertTrue(pidf.exists(), "the installer removed the new guard's pid file")
        self.assertEqual(pidf.read_text().strip(), str(new.pid))

    def fake_service(self, rc=0):
        """A usb_eth_service.sh that logs `recover` and, if rc is 0, clears codex-lan-dev."""
        svc = self.tmp / "usb_eth_service.sh"
        svc.write_text(f"""#!/bin/sh
echo "service $*" >> "{self.tmp / 'calls.log'}"
[ {rc} = 0 ] || exit {rc}
rm -f "{self.tmp / 'run/codex-lan-dev'}" "{self.tmp / 'run/codex-usb-eth-wifi-off'}"
echo recovered
""")
        svc.chmod(0o755)
        return svc

    def cable_carrying_lan(self):
        self.plug_adapter()
        r = self.routes()
        r.append({"net": "192.168.1.0", "mask": "255.255.255.0", "gw": "0.0.0.0", "dev": "eth2", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        (self.tmp / "run/codex-lan-dev").write_text("eth2\n")

    def test_a_dead_workers_lan_device_is_ignored_and_handed_back(self):
        # The adapter keeps its link and address, but nothing watches it any more.
        self.cable_carrying_lan()
        self.guard(GUARD_USBETH_SERVICE=str(self.fake_service(rc=1)))
        self.assertEqual(self.route_metric("224.0.0.0", "eth2"), ["0"], "a live worker's cable wasn't used")
        self.assertNotIn("service", (self.tmp / "calls.log").read_text())
        self.kill_worker()
        self.guard(GUARD_USBETH_SERVICE=str(self.fake_service(rc=1)))
        # recover couldn't finish (lock busy): the guard still keeps off the cable, and asks again next time.
        self.assertEqual(self.route_metric("224.0.0.0", "ath0"), ["0"])
        self.assertEqual(self.route_metric("224.0.0.0", "eth2"), [])
        self.assertEqual({d for _, _, d in self.private()}, {"ath0"})
        self.assertTrue((self.tmp / "run/codex-lan-dev").exists())
        self.guard(GUARD_USBETH_SERVICE=str(self.fake_service()))
        self.assertEqual((self.tmp / "calls.log").read_text().count("service recover"), 2)
        self.assertFalse((self.tmp / "run/codex-lan-dev").exists())
        self.assertIn("restored local traffic on Wi-Fi", (self.tmp / "guard.log").read_text())

    def test_wifi_comes_back_even_if_recover_cant_run(self):
        self.cable_carrying_lan()
        state = self.tmp / "run/codex-usb-eth-wifi-off"
        state.write_text("")
        self.kill_worker()
        self.guard(GUARD_USBETH_SERVICE=str(self.fake_service(rc=1)))
        self.assertFalse(state.exists())
        self.assertIn("wpa_cli -i ath0 reconnect", (self.tmp / "calls.log").read_text())

    def test_a_bogus_lan_device_falls_back_to_wifi(self):
        for bogus in ("eth9", "br0; reboot", "../ath0"):
            (self.tmp / "run/codex-lan-dev").write_text(bogus + "\n")
            self.guard()
            self.assertEqual(self.route_metric("224.0.0.0", "ath0"), ["0"], bogus)

    def test_the_guard_is_ipv4_only(self):
        ip = self.tmp / "bin/ip"
        ip.write_text('#!/bin/sh\necho "ip $*" >> "$FAKE_LOG"\n')
        ip.chmod(0o755)
        accept_ra = self.tmp / "ipv6/conf/all/accept_ra"
        accept_ra.parent.mkdir(parents=True)
        accept_ra.write_text("0\n")
        self.assertEqual(self.guard(GUARD_IPV6_SYS=str(self.tmp / "ipv6")).returncode, 0)
        self.assertEqual(accept_ra.read_text(), "0\n")
        log = self.tmp / "calls.log"
        self.assertNotIn("ip -6", log.read_text() if log.exists() else "")


class EgressGuardDnsRoutes(GuardHub):
    """With no default route, public resolvers get host routes through the
    saved gateway so DNS and NTP keep working (#551). The default route stays
    when present, and the existing resolver-route behavior is preserved."""

    guard = EgressGuardLanDevice.guard

    def resolv(self, *lines):
        (self.tmp / "resolv.conf").write_text("".join(line + "\n" for line in lines))

    def host_routes(self):
        return sorted((r["net"], r["gw"], r["dev"]) for r in self.routes() if r["mask"] == "255.255.255.255")

    def calls(self, prefix):
        log = self.tmp / "calls.log"
        return [l for l in (log.read_text().splitlines() if log.exists() else []) if l.startswith(prefix)]

    def routed(self, ip):
        """True when a route other than the default one covers ip: what the
        hub's kernel needs to send it a packet while the default route is gone."""
        def num(a):
            p = [int(x) for x in a.split(".")]
            return ((p[0] * 256 + p[1]) * 256 + p[2]) * 256 + p[3]
        for r in self.routes():
            if r["mask"] != "0.0.0.0" and num(ip) & num(r["mask"]) == num(r["net"]):
                return True
        return False

    def test_a_public_resolver_gets_a_host_route_through_the_saved_gateway(self):
        self.resolv("search local", "nameserver 8.8.8.8", "nameserver 1.1.1.1")
        self.assertFalse(self.routed("8.8.8.8"))
        self.guard()
        self.assertEqual(self.host_routes(), [("1.1.1.1", "192.168.1.1", "ath0"), ("8.8.8.8", "192.168.1.1", "ath0")])
        self.assertTrue(self.routed("8.8.8.8") and self.routed("1.1.1.1"))
        self.assertIn("DNS server 8.8.8.8", (self.tmp / "guard.log").read_text())

    def test_the_default_route_stays_and_the_resolver_route_is_kept(self):
        self.resolv("nameserver 8.8.8.8")
        r = self.routes()
        r.append({"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.1", "dev": "ath0", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.guard()
        self.assertEqual(self.route_metric("0.0.0.0", "ath0"), ["0"])
        self.assertEqual(self.host_routes(), [("8.8.8.8", "192.168.1.1", "ath0")])

    def test_resolvers_the_hub_already_reaches_get_no_route(self):
        # On the LAN, in another private range the guard routes, loopback, and on
        # a public-numbered subnet the interface itself is connected to.
        r = self.routes()
        r.append({"net": "203.0.113.0", "mask": "255.255.255.0", "gw": "0.0.0.0", "dev": "ath0", "metric": "0"})
        r.append({"net": "127.0.0.0", "mask": "255.0.0.0", "gw": "0.0.0.0", "dev": "lo", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.resolv("nameserver 192.168.1.1", "nameserver 10.5.5.5", "nameserver 203.0.113.9")
        self.guard()
        self.assertEqual(self.host_routes(), [])
        self.resolv("nameserver 172.20.0.2", "nameserver 192.168.7.7", "nameserver 127.0.0.1")
        self.guard()
        self.assertEqual(self.host_routes(), [])
        self.assertEqual(self.calls("route add -host"), [])

    def test_only_valid_resolvers_the_libc_would_ask_are_routed(self):
        self.resolv("# nameserver 9.9.9.9", "nameserver 999.1.1.1", "nameserver 0.0.0.0", "nameserver fe80::1",
                    "nameserver 8.8.8.8 # comment", "\tnameserver\t1.1.1.1", "nameserver 8.8.4.4", "nameserver 9.9.9.9",
                    "nameserver", "nameserver abc")
        self.guard()
        # resolv.conf's MAXNS is 3: the first three valid addresses.
        self.assertEqual([h[0] for h in self.host_routes()], ["1.1.1.1", "8.8.4.4", "8.8.8.8"])

    def test_a_dhcp_renewal_that_changes_the_resolvers_moves_the_routes(self):
        self.resolv("nameserver 8.8.8.8")
        self.guard()
        self.guard()  # a second tick changes nothing
        self.assertEqual(len(self.calls("route add -host 8.8.8.8")), 1)
        self.resolv("search local", "nameserver 1.1.1.1", "nameserver 192.168.1.1")
        self.guard()
        self.assertEqual(self.host_routes(), [("1.1.1.1", "192.168.1.1", "ath0")])
        self.assertIn("removed route to DNS server 8.8.8.8", (self.tmp / "guard.log").read_text())

    def test_the_moment_udhcpc_truncates_resolv_conf_keeps_the_routes(self):
        self.resolv("nameserver 8.8.8.8")
        self.guard()
        (self.tmp / "resolv.conf").write_text("")
        self.guard()
        self.assertEqual(self.host_routes(), [("8.8.8.8", "192.168.1.1", "ath0")])
        (self.tmp / "resolv.conf").unlink()
        self.guard()
        self.assertEqual(self.host_routes(), [("8.8.8.8", "192.168.1.1", "ath0")])
        self.assertEqual(len(self.calls("route add -host 8.8.8.8")), 1)

    def test_a_route_the_kernel_dropped_is_put_back(self):
        self.resolv("nameserver 8.8.8.8")
        self.guard()
        # Wi-Fi went down and up: the kernel flushed the routes through ath0.
        (self.tmp / "routes.json").write_text(json.dumps([x for x in self.routes() if x["mask"] != "255.255.255.255"]))
        self.guard()
        self.assertEqual(self.host_routes(), [("8.8.8.8", "192.168.1.1", "ath0")])

    def test_a_new_gateway_replaces_the_routes_through_the_old_one(self):
        self.resolv("nameserver 8.8.8.8")
        self.guard()
        (self.tmp / "run/gateway").write_text("192.168.1.254\n")
        self.guard()
        self.assertEqual(self.host_routes(), [("8.8.8.8", "192.168.1.254", "ath0")])

    def test_the_routes_follow_a_usb_ethernet_adapter_and_back(self):
        self.resolv("nameserver 8.8.8.8")
        self.guard()
        self.assertEqual(self.host_routes(), [("8.8.8.8", "192.168.1.1", "ath0")])
        self.plug_adapter()
        r = self.routes()
        r.append({"net": "192.168.1.0", "mask": "255.255.255.0", "gw": "0.0.0.0", "dev": "eth2", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        (self.tmp / "run/codex-lan-dev").write_text("eth2\n")
        self.guard()
        self.assertEqual(self.host_routes(), [("8.8.8.8", "192.168.1.1", "eth2")])
        (self.tmp / "run/codex-lan-dev").unlink()
        self.guard()
        self.assertEqual(self.host_routes(), [("8.8.8.8", "192.168.1.1", "ath0")])

    def test_a_guard_that_restarts_still_removes_the_routes_it_left(self):
        self.resolv("nameserver 8.8.8.8")
        self.guard()
        # (a new process reads its state from the file the old one wrote)
        self.resolv("nameserver 1.1.1.1")
        self.guard()
        self.assertEqual(self.host_routes(), [("1.1.1.1", "192.168.1.1", "ath0")])

    def test_with_the_blocker_off_the_default_route_carries_dns_and_the_routes_go(self):
        self.resolv("nameserver 8.8.8.8")
        self.guard()
        self.assertEqual(len(self.host_routes()), 1)
        (self.tmp / "data/cloud_blocker.conf").write_text("0\n")
        self.guard()
        self.assertEqual(self.host_routes(), [])
        self.assertEqual(self.route_metric("0.0.0.0", "ath0"), ["0"])
        self.guard()
        self.assertEqual(self.host_routes(), [])

    def test_a_temporary_route_the_engine_added_is_left_alone(self):
        # netservicestarter.lua adds -host <ntp ip> gw <gateway> for one query.
        r = self.routes()
        r.append({"net": "162.159.200.1", "mask": "255.255.255.255", "gw": "192.168.1.1", "dev": "ath0", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.resolv("nameserver 8.8.8.8")
        self.guard()
        self.guard()
        self.assertEqual(self.host_routes(), [("162.159.200.1", "192.168.1.1", "ath0"), ("8.8.8.8", "192.168.1.1", "ath0")])
        self.resolv("nameserver 1.1.1.1")
        self.guard()
        self.assertEqual(self.host_routes(), [("1.1.1.1", "192.168.1.1", "ath0"), ("162.159.200.1", "192.168.1.1", "ath0")])

    def test_without_a_saved_gateway_nothing_is_routed(self):
        (self.tmp / "run/gateway").unlink()
        self.resolv("nameserver 8.8.8.8")
        self.guard()
        self.assertEqual(self.host_routes(), [])


class EgressGuardVpnRange(GuardHub):
    """The shared address range router VPNs and Tailscale hand out
    (100.64.0.0/10) keeps its explicit route while the blocker is on. The
    default route also stays, covering public and other VPN clients."""

    guard = EgressGuardLanDevice.guard

    def vpn_routes(self):
        return sorted((r["net"], r["mask"], r["gw"], r["dev"]) for r in self.routes() if r["net"] == "100.64.0.0")

    def test_the_vpn_client_range_is_routed_through_the_saved_gateway(self):
        self.guard()
        self.assertEqual(self.vpn_routes(), [("100.64.0.0", "255.192.0.0", "192.168.1.1", "ath0")])

    def test_the_vpn_client_range_route_goes_when_the_blocker_turns_off(self):
        self.guard()
        self.assertEqual(len(self.vpn_routes()), 1)
        (self.tmp / "data/cloud_blocker.conf").write_text("0\n")
        self.guard()
        self.assertEqual(self.vpn_routes(), [])

    def test_a_public_range_uses_the_default_route(self):
        r = self.routes()
        r.append({"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.1", "dev": "ath0", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.guard()
        self.assertEqual(self.route_metric("0.0.0.0", "ath0"), ["0"])
        self.assertEqual(sorted((r["net"], r["mask"]) for r in self.routes()),
                         [("0.0.0.0", "0.0.0.0"), ("10.0.0.0", "255.0.0.0"),
                          ("100.64.0.0", "255.192.0.0"), ("172.16.0.0", "255.240.0.0"),
                          ("192.168.0.0", "255.255.0.0"), ("192.168.1.0", "255.255.255.0"),
                          ("224.0.0.0", "240.0.0.0")])

    def test_a_vpn_range_outside_100_64_uses_the_default_route(self):
        r = self.routes()
        r.append({"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.1", "dev": "ath0", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.guard()
        self.assertEqual(self.route_metric("0.0.0.0", "ath0"), ["0"])
        self.assertFalse(any(r["net"] == "100.128.0.0" for r in self.routes()))
        self.assertEqual(self.vpn_routes(), [("100.64.0.0", "255.192.0.0", "192.168.1.1", "ath0")])


# wpa_cli for WifiLinkWatchdog: "status" reports the wpa_state in FAKE_WPA_STATE.
FAKE_WPA_STATUS = """#!/bin/sh
echo "wpa_cli $*" >> "$FAKE_LOG"
case " $* " in
  *" status "*) echo "bssid=00:11:22:33:44:55"; echo "wpa_state=$(cat "$FAKE_WPA_STATE")" ;;
  *) echo OK ;;
esac
exit 0
"""

# The hub's BusyBox ping without options: one echo request, "is alive!" or,
# after 5 s, "No response from". Answers while FAKE_PING_ALIVE exists.
FAKE_PING = """#!/bin/sh
echo "ping $*" >> "$FAKE_LOG"
if [ -f "$FAKE_PING_ALIVE" ]; then echo "$1 is alive!"; exit 0; fi
echo "No response from $1"
exit 1
"""


class WifiLinkWatchdog(GuardHub):
    """#202: the guard keeps its saved-gateway check while the blocker is on.
    The default route also remains available to the stock netmonitor."""

    def setUp(self):
        super().setUp()
        self.kill_worker()  # no USB Ethernet: Wi-Fi carries local traffic
        for name, body in (("wpa_cli", FAKE_WPA_STATUS), ("ping", FAKE_PING)):
            p = self.tmp / "bin" / name
            p.write_text(body)
            p.chmod(0o755)
        (self.tmp / "wpa-state").write_text("COMPLETED\n")
        (self.tmp / "ping-alive").write_text("")
        self.uptime = 1000

    def tick(self, seconds=2):
        """One pass of the monitor loop, `seconds` after the last one."""
        self.uptime += seconds
        (self.tmp / "uptime").write_text(f"{self.uptime}.42 1234.56\n")
        e = dict(self.env, GUARD_PATH=self.env["USBETH_PATH"], GUARD_BLOCKER=self.env["USBETH_BLOCKER"],
                 GUARD_GATEWAY_STATE=str(self.tmp / "run/gateway"), GUARD_PID_FILE=str(self.tmp / "run/guard.pid"),
                 GUARD_LAN_DEV_FILE=str(self.tmp / "run/codex-lan-dev"), GUARD_SYS=self.env["USBETH_SYS"],
                 GUARD_LOG=str(self.tmp / "guard.log"),
                 GUARD_USBETH_WIFI_OFF=str(self.tmp / "run/codex-usb-eth-wifi-off"),
                 GUARD_USBETH_PID=str(self.tmp / "run/codex-usb-eth-worker.pid"),
                 GUARD_USBETH_SERVICE=str(self.tmp / "no-usb_eth_service.sh"),
                 GUARD_LINK_STATE=str(self.tmp / "run/wifi-link"), GUARD_UPTIME=str(self.tmp / "uptime"),
                 FAKE_WPA_STATE=str(self.tmp / "wpa-state"), FAKE_PING_ALIVE=str(self.tmp / "ping-alive"))
        r = subprocess.run(SHELL + [str(GUARD), "tick"], env=e, capture_output=True, text=True, timeout=30)
        self.assertEqual(r.returncode, 0, r.stderr)

    def calls(self, prefix):
        log = self.tmp / "calls.log"
        return [l for l in (log.read_text().splitlines() if log.exists() else []) if l.startswith(prefix)]

    def reassociations(self):
        return len(self.calls("wpa_cli -i ath0 reassociate"))

    def test_the_blocker_leaves_netmonitor_its_gateway(self):
        r = self.routes()
        r.append({"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.1", "dev": "ath0", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        self.tick()
        # The stock /usr/bin/netmonitor's gateway lookup, on the table the guard leaves.
        table = subprocess.run([str(self.tmp / "bin/route"), "-n"], env=self.env, capture_output=True, text=True).stdout
        gateway = subprocess.run(["awk", '{if($1=="0.0.0.0") print $2}'], input=table, capture_output=True, text=True).stdout
        self.assertEqual(gateway.strip(), "192.168.1.1")

    def test_reassociates_after_five_missed_pings_once_the_gateway_answered(self):
        self.tick()
        self.assertEqual(len(self.calls("ping 192.168.1.1")), 1)
        (self.tmp / "ping-alive").unlink()  # the access point stops passing traffic
        self.tick(30)
        for _ in range(3):
            self.tick()
        self.assertEqual(self.reassociations(), 0, "reassociated before the fifth miss")
        self.tick()
        self.assertEqual(self.reassociations(), 1)
        self.assertIn("reassociated Wi-Fi (gateway 192.168.1.1 stopped answering)", (self.tmp / "guard.log").read_text())
        # Then it waits 30 s before checking again, and counts five more misses.
        self.tick()
        self.assertEqual(len(self.calls("ping")), 6)
        self.tick(30)
        for _ in range(4):
            self.tick()
        self.assertEqual(self.reassociations(), 2)

    def test_a_gateway_that_answers_again_resets_the_count(self):
        self.tick()
        (self.tmp / "ping-alive").unlink()
        self.tick(30)
        self.tick()
        self.tick()
        (self.tmp / "ping-alive").write_text("")
        self.tick()
        (self.tmp / "ping-alive").unlink()
        self.tick(30)
        self.tick()
        self.tick()
        self.tick()
        self.assertEqual(self.reassociations(), 0)

    def test_checks_every_thirty_seconds_while_the_gateway_answers(self):
        self.tick()
        for _ in range(14):
            self.tick()
        self.assertEqual(len(self.calls("ping")), 1)
        self.tick()
        self.assertEqual(len(self.calls("ping")), 2)

    def test_a_gateway_that_never_answered_never_triggers_it(self):
        (self.tmp / "ping-alive").unlink()  # a router that ignores ping
        for _ in range(12):
            self.tick(30)
        self.assertEqual(self.reassociations(), 0)

    def test_leaves_a_link_that_is_down_to_wpa_supplicant(self):
        self.tick()
        (self.tmp / "ping-alive").unlink()
        (self.tmp / "wpa-state").write_text("SCANNING\n")
        for _ in range(8):
            self.tick(30)
        self.assertEqual(self.reassociations(), 0)
        self.assertEqual(len(self.calls("ping")), 1, "pinged while not associated")

    def test_stays_out_of_the_way_with_the_blocker_off(self):
        # The default route stays, so netmonitor does this itself.
        (self.tmp / "data/cloud_blocker.conf").write_text("0\n")
        r = self.routes()
        r.append({"net": "0.0.0.0", "mask": "0.0.0.0", "gw": "192.168.1.1", "dev": "ath0", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        (self.tmp / "ping-alive").unlink()
        for _ in range(8):
            self.tick(30)
        self.assertEqual(self.calls("ping"), [])
        self.assertEqual(self.reassociations(), 0)
        self.assertFalse((self.tmp / "run/wifi-link").exists())

    def test_stays_out_of_the_way_while_usb_ethernet_has_wifi_off(self):
        live = subprocess.Popen(["sleep", "60"])
        self.addCleanup(lambda: (live.kill(), live.wait()))
        (self.tmp / "run/codex-usb-eth-worker.pid").write_text(f"{live.pid}\n")
        (self.tmp / "run/codex-usb-eth-wifi-off").write_text("")
        (self.tmp / "ping-alive").unlink()
        for _ in range(8):
            self.tick(30)
        self.assertEqual(self.calls("ping"), [])


# wpa_cli for NetworkSupervision: "status" reports the wpa_state in
# FAKE_WPA_STATE, and fails outright (no reply, as from a dead supplicant's
# missing control interface) while FAKE_SUPP_DEAD exists.
FAKE_WPA_SUPERVISION = """#!/bin/sh
echo "wpa_cli $*" >> "$FAKE_LOG"
[ -f "$FAKE_SUPP_DEAD" ] && exit 1
case " $* " in
  *" status "*) echo "bssid=00:11:22:33:44:55"; echo "wpa_state=$(cat "$FAKE_WPA_STATE")" ;;
  *) echo OK ;;
esac
exit 0
"""

# udhcpc for NetworkSupervision: logs the start, takes the lease (ath0's
# address appears in FAKE_WIFI_IP, as its default.script would configure)
# and stays alive as the client, its pid in the pid file being watched.
FAKE_UDHCPC_CLIENT = """#!/bin/sh
echo "192.168.1.50" > "$FAKE_WIFI_IP"
echo $$ > "$FAKE_UDHCPC_PID"
echo "udhcpc $*" >> "$FAKE_LOG"
exec sleep 300
"""

# wpa_supplicant for NetworkSupervision: logs the start and answers
# wpa_cli again (its control interface is back and association completes).
FAKE_WPA_SUPPLICANT = """#!/bin/sh
rm -f "$FAKE_SUPP_DEAD"
echo COMPLETED > "$FAKE_WPA_STATE"
echo $$ > "$FAKE_SUPP_PID"
echo "wpa_supplicant $*" >> "$FAKE_LOG"
exec sleep 300
"""


class NetworkSupervision(GuardHub):
    """wpa_supplicant and udhcpc.ath0 start once at boot and are supervised
    by nobody: a dead DHCP client leaves the hub associated with no address
    until a power cycle. The guard checks every 30 s while Wi-Fi carries
    local traffic and restarts each the way boot starts it, rate-limited
    (one DHCP client restart per 300 s, one supplicant restart per 600 s).
    A wired hub, whose service runs its own client, is not disturbed."""

    def setUp(self):
        super().setUp()
        self.kill_worker()  # no USB Ethernet: Wi-Fi carries local traffic
        for name, body in (("wpa_cli", FAKE_WPA_SUPERVISION), ("ping", FAKE_PING),
                           ("udhcpc", FAKE_UDHCPC_CLIENT), ("wpa_supplicant", FAKE_WPA_SUPPLICANT)):
            p = self.tmp / "bin" / name
            p.write_text(body)
            p.chmod(0o755)
        (self.tmp / "wpa-state").write_text("COMPLETED\n")
        (self.tmp / "ping-alive").write_text("")
        # The DHCP client boot started: alive, ath0 holding its lease.
        self.client = subprocess.Popen(["sleep", "300"])
        self.addCleanup(self._reap, self.client)
        (self.tmp / "run/udhcpc.ath0.pid").write_text(f"{self.client.pid}\n")
        self.addCleanup(self._kill_started)
        self.uptime = 1000

    @staticmethod
    def _reap(proc):
        try:
            proc.kill()
        except (ProcessLookupError, OSError):
            pass
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.wait(timeout=10)

    def _kill_started(self):
        # The fake udhcpc/wpa_supplicant the guard started (sleepers whose
        # pids the fakes recorded).
        for name in ("run/udhcpc.ath0.pid", "supp.pid"):
            f = self.tmp / name
            if f.exists():
                try:
                    os.kill(int(f.read_text().strip()), 9)
                except (ValueError, ProcessLookupError, OSError):
                    pass

    def tick(self, seconds=30):
        """One pass of the monitor loop, `seconds` after the last one."""
        self.uptime += seconds
        (self.tmp / "uptime").write_text(f"{self.uptime}.42 1234.56\n")
        e = dict(self.env, GUARD_PATH=self.env["USBETH_PATH"], GUARD_BLOCKER=self.env["USBETH_BLOCKER"],
                 GUARD_GATEWAY_STATE=str(self.tmp / "run/gateway"), GUARD_PID_FILE=str(self.tmp / "run/guard.pid"),
                 GUARD_LAN_DEV_FILE=str(self.tmp / "run/codex-lan-dev"), GUARD_SYS=self.env["USBETH_SYS"],
                 GUARD_LOG=str(self.tmp / "guard.log"),
                 GUARD_USBETH_WIFI_OFF=str(self.tmp / "run/codex-usb-eth-wifi-off"),
                 GUARD_USBETH_PID=str(self.tmp / "run/codex-usb-eth-worker.pid"),
                 GUARD_USBETH_SERVICE=str(self.tmp / "no-usb_eth_service.sh"),
                 GUARD_LINK_STATE=str(self.tmp / "run/wifi-link"), GUARD_UPTIME=str(self.tmp / "uptime"),
                 GUARD_NETWATCH_STATE=str(self.tmp / "run/network-watch"),
                 GUARD_UDHCPC_PID=str(self.tmp / "run/udhcpc.ath0.pid"),
                 FAKE_WPA_STATE=str(self.tmp / "wpa-state"), FAKE_PING_ALIVE=str(self.tmp / "ping-alive"),
                 FAKE_SUPP_DEAD=str(self.tmp / "supp-dead"), FAKE_SUPP_PID=str(self.tmp / "supp.pid"),
                 FAKE_UDHCPC_PID=str(self.tmp / "run/udhcpc.ath0.pid"))
        r = subprocess.run(SHELL + [str(GUARD), "tick"], env=e, capture_output=True, text=True, timeout=30)
        self.assertEqual(r.returncode, 0, r.stderr)

    def calls(self, prefix):
        log = self.tmp / "calls.log"
        return [l for l in (log.read_text().splitlines() if log.exists() else []) if l.startswith(prefix)]

    def dhcp_starts(self):
        return self.calls("udhcpc ")

    def supplicant_starts(self):
        return self.calls("wpa_supplicant ")

    def guard_log(self):
        log = self.tmp / "guard.log"
        return log.read_text() if log.exists() else ""

    def wait_calls(self, prefix, count, seconds=5.0):
        # A restarted daemon runs in the background: wait for its start to
        # be logged before counting starts.
        import time
        end = time.time() + seconds
        while time.time() < end:
            if len(self.calls(prefix)) >= count:
                return True
            time.sleep(0.05)
        return False

    def kill_dhcp_client(self):
        # The client dies and its deconfig clears the address; the stale
        # pid file stays behind, as on the hub.
        pid = int((self.tmp / "run/udhcpc.ath0.pid").read_text().strip())
        try:
            os.kill(pid, 9)
        except (ProcessLookupError, OSError):
            pass
        if pid == self.client.pid:
            self.client.wait(timeout=10)
        (self.tmp / "wifi-ip").write_text("")

    def live_worker(self):
        live = subprocess.Popen(["sleep", "300"])
        self.addCleanup(self._reap, live)
        (self.tmp / "run/codex-usb-eth-worker.pid").write_text(f"{live.pid}\n")
        return live

    def test_a_killed_dhcp_client_is_restarted_and_the_address_returns(self):
        self.tick()
        self.assertEqual(self.dhcp_starts(), [])
        self.kill_dhcp_client()
        self.tick()
        self.assertTrue(self.wait_calls("udhcpc ", 1), "the restarted client never started")
        starts = self.dhcp_starts()
        self.assertEqual(len(starts), 1, starts)
        self.assertIn("-i ath0", starts[0])
        self.assertIn("-bS -t5 -T2 -A20", starts[0])
        self.assertIn("restarted the Wi-Fi DHCP client", self.guard_log())
        self.assertIn("300 seconds", self.guard_log())
        # The restarted client took its lease again.
        self.assertEqual((self.tmp / "wifi-ip").read_text().strip(), "192.168.1.50")
        self.tick()
        self.tick()
        self.assertEqual(len(self.dhcp_starts()), 1)

    def test_a_second_kill_inside_300_seconds_waits_for_the_window(self):
        self.kill_dhcp_client()
        self.tick()
        self.assertTrue(self.wait_calls("udhcpc ", 1))
        self.assertEqual(len(self.dhcp_starts()), 1)
        self.kill_dhcp_client()
        for _ in range(9):  # 270 s of checks inside the window
            self.tick()
        self.assertEqual(len(self.dhcp_starts()), 1)
        self.tick()  # 300 s after the restart: restarted again
        self.assertTrue(self.wait_calls("udhcpc ", 2))
        self.assertEqual(len(self.dhcp_starts()), 2)

    def test_a_live_client_without_an_address_is_left_to_retry(self):
        # The client is alive and retrying on its own (a slow server):
        # restarting it would gain nothing.
        (self.tmp / "wifi-ip").write_text("")
        for _ in range(4):
            self.tick()
        self.assertEqual(self.dhcp_starts(), [])

    def test_no_dhcp_restart_while_not_associated(self):
        (self.tmp / "wpa-state").write_text("SCANNING\n")
        self.kill_dhcp_client()
        for _ in range(4):
            self.tick()
        self.assertEqual(self.dhcp_starts(), [])
        self.assertEqual(self.supplicant_starts(), [])

    def test_a_dead_supplicant_is_restarted_at_most_once_per_600_seconds(self):
        (self.tmp / "supp-dead").write_text("")
        self.tick()
        self.assertTrue(self.wait_calls("wpa_supplicant ", 1), "the supplicant was never restarted")
        starts = self.supplicant_starts()
        self.assertEqual(len(starts), 1, starts)
        self.assertIn("-s -iath0 -c /etc/wpa_supplicant.conf", starts[0])
        self.assertIn("restarted wpa_supplicant", self.guard_log())
        self.assertIn("600 seconds", self.guard_log())
        # It dies again at once: inside 600 s the guard does not restart it.
        (self.tmp / "supp-dead").write_text("")
        for _ in range(19):  # 570 s of checks inside the window
            self.tick()
        self.assertEqual(len(self.supplicant_starts()), 1)
        self.tick()  # 600 s after the restart: restarted again
        self.assertTrue(self.wait_calls("wpa_supplicant ", 2))
        self.assertEqual(len(self.supplicant_starts()), 2)

    def test_a_healthy_night_restarts_nothing_and_logs_nothing(self):
        for _ in range(120):  # an hour of 30 s checks, all healthy
            self.tick()
        self.assertEqual(self.dhcp_starts(), [])
        self.assertEqual(self.supplicant_starts(), [])
        self.assertNotIn("DHCP client", self.guard_log())
        self.assertNotIn("wpa_supplicant", self.guard_log())
        # The checks did run: wpa_cli status was asked every 30 s.
        self.assertGreaterEqual(len(self.calls("wpa_cli -i ath0 status")), 100)

    def test_a_wired_hub_is_not_disturbed(self):
        # USB Ethernet carries local traffic; its service runs its own
        # DHCP client, so a dead Wi-Fi client and supplicant are not
        # this guard's to restart.
        self.live_worker()
        self.plug_adapter()
        r = self.routes()
        r.append({"net": "192.168.1.0", "mask": "255.255.255.0", "gw": "0.0.0.0", "dev": "eth2", "metric": "0"})
        (self.tmp / "routes.json").write_text(json.dumps(r))
        (self.tmp / "run/codex-lan-dev").write_text("eth2\n")
        self.kill_dhcp_client()
        (self.tmp / "supp-dead").write_text("")
        for _ in range(4):
            self.tick()
        self.assertEqual(self.dhcp_starts(), [])
        self.assertEqual(self.supplicant_starts(), [])

    def test_wifi_off_for_usb_ethernet_is_not_disturbed(self):
        self.live_worker()
        (self.tmp / "run/codex-usb-eth-wifi-off").write_text("")
        self.kill_dhcp_client()
        (self.tmp / "supp-dead").write_text("")
        for _ in range(4):
            self.tick()
        self.assertEqual(self.dhcp_starts(), [])
        self.assertEqual(self.supplicant_starts(), [])


class GuardAndService(unittest.TestCase):
    """The egress guard and the real usb_eth_service.sh together, in
    test_service.py's sandbox: the worker dies while the cable carries local
    traffic, Wi-Fi is off and the adapter keeps its link and address."""

    def setUp(self):
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import test_service
        self.ts = test_service
        self.sb = test_service.Sandbox({"bound": True, "wifi_ip": "192.168.0.50"})
        self.addCleanup(self.sb.close)  # kills what the service started, then removes it
        (self.sb.dir / "sys/class/net/eth2").mkdir(parents=True)
        (self.sb.dir / "sys/class/net/ath0").mkdir(parents=True)
        p = f"{self.sb.bin}:{self.sb.hubbin}"
        self.path = {"USBETH_PATH": p, "PATH": p}
        self.procs = []

    def tearDown(self):
        try:
            self.sb.run("stop", **self.path)
        except Exception:
            pass
        for proc in self.procs:
            try:
                if proc.poll() is None:
                    proc.kill()
            except (ProcessLookupError, OSError):
                pass
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                try:
                    proc.kill()
                except (ProcessLookupError, OSError):
                    pass
                proc.wait(timeout=10)

    def wait(self, cond, timeout=20.0):
        import time
        end = time.time() + timeout
        while time.time() < end:
            if cond():
                return True
            time.sleep(0.05)
        return False

    def lan_dev(self):
        p = self.sb.run_dir / "codex-lan-dev"
        return p.read_text().strip() if p.exists() else "ath0"

    def calls(self):
        return self.sb.calls().splitlines()

    def led(self):
        return [c for c in self.calls() if c.startswith("hal ")]

    def led_file(self):
        f = self.sb.run_dir / "codex-usb-eth-led"
        return f.read_text().strip() if f.exists() else ""

    def cable_settled(self):
        # The cable took local traffic and the worker finished that pass: the
        # gateway checks and (with WIFI_OFF) the Wi-Fi-off minute were timed
        # from the clock as it was, and the LED went last. Moving the clock
        # before then starts those timers late, and the test waits forever.
        if self.lan_dev() != "eth2" or self.led_file() != "1":
            return False
        if "WIFI_OFF=1" not in (self.sb.dir / "usb_eth.conf").read_text():
            return True
        return (self.sb.run_dir / "codex-usb-eth-wired-since").exists()

    def test_the_guard_hands_everything_back_when_the_worker_dies(self):
        sb, run = self.sb, self.sb.run_dir
        (sb.dir / "usb_eth.conf").write_text("ENABLED=1\nWIFI_OFF=1\n")
        env = sb.env(**self.path)
        env.update(GUARD_PATH=self.path["PATH"], GUARD_BLOCKER=str(sb.dir / "cloud_blocker.conf"),
                   GUARD_GATEWAY_STATE=str(sb.dir / "gateway"), GUARD_PID_FILE=str(sb.dir / "guard.pid"),
                   GUARD_CAPS_FILE=str(sb.dir / "guard.caps"), GUARD_LAN_DEV_FILE=str(run / "codex-lan-dev"),
                   GUARD_SYS=str(sb.dir / "sys"), GUARD_LOG=str(sb.dir / "guard.log"),
                   GUARD_USBETH_WIFI_OFF=str(run / "codex-usb-eth-wifi-off"),
                   GUARD_USBETH_PID=str(run / "codex-usb-eth-worker.pid"), GUARD_USBETH_SERVICE=str(self.ts.SERVICE),
                   GUARD_RESOLV=str(sb.dir / "resolv.conf"), GUARD_DNS_STATE=str(run / "dns-routes"))
        guard = subprocess.Popen(SHELL + [str(GUARD), "monitor"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.procs.append(guard)
        self.assertTrue(self.wait(lambda: (sb.dir / "guard.caps").exists()))
        worker = sb.popen(["sh", str(self.ts.SERVICE), "worker"], env=sb.env(**self.path),
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.procs.append(worker)
        lan = run / "codex-lan-dev"
        wifi_off = run / "codex-usb-eth-wifi-off"
        multicast = lambda dev: any(r["net"] == "224.0.0.0" and r["dev"] == dev for r in sb.read_fake().get("extra_routes", []))
        self.assertTrue(self.wait(self.cable_settled), self.led())
        self.assertTrue(self.wait(lambda: multicast("eth2")), "the guard didn't follow the cable")
        _utmp = sb.dir / "uptime.tmp"
        _utmp.write_text("1061.00 0.00\n")
        import os as _os
        _os.replace(_utmp, sb.dir / "uptime")
        self.assertTrue(self.wait(lambda: wifi_off.exists() and "Wi-Fi off: the cable works" in sb.log.read_text()))
        # The worker dies; the adapter keeps carrier and its address.
        worker.kill()
        worker.wait()
        self.assertTrue(self.wait(lambda: not lan.exists()), "codex-lan-dev still names the cable")
        self.assertTrue(self.wait(lambda: not wifi_off.exists()), "Wi-Fi stayed off")
        self.assertTrue(self.wait(lambda: multicast("ath0") and not multicast("eth2")), "multicast stayed on the cable")
        self.assertTrue(self.wait(lambda: (sb.dir / "guard.log").exists() and "restored local traffic on Wi-Fi" in (sb.dir / "guard.log").read_text()), "recover never finished")
        calls = sb.calls()
        self.assertIn("wpa_cli -i ath0 reconnect", calls)
        self.assertIn("net-remove eth2 ath0", calls)
        self.assertEqual((sb.dir / "ipv4conf" / "eth2" / "arp_ignore").read_text().strip(), "0")
        self.assertEqual((sb.state().get("state"), sb.state().get("reason")), ("failed", "worker_stopped"))
        self.assertIn("restored local traffic on Wi-Fi", (sb.dir / "guard.log").read_text())
        privates = lambda: [r for r in sb.read_fake().get("extra_routes", [])
                            if r["net"] in ("10.0.0.0", "172.16.0.0", "192.168.0.0") and r["mask"] != "255.255.255.0"]
        self.assertTrue(self.wait(lambda: len(privates()) == 3 and {r["dev"] for r in privates()} == {"ath0"}), privates())


if __name__ == "__main__":
    unittest.main(verbosity=1)
