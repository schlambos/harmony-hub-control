#!/usr/bin/env python3
"""Off-hub tests for the 5 GHz USB Wi-Fi userspace (docs/USB_5GHZ_WIFI.md).

Drives the real payload/scripts/usb_port_service.sh and recovery_ap.sh
against a fake sysfs net tree with stub ip/ifconfig/wpa_*/udhcpc commands:
promotion (dongle -> ath0, built-in -> ath9), bounded-wait timeout, rename
and DHCP failure rollback, the unplug fallback guard + watchdog, identity
pinning of the recovery SSID, and COUNTRY= validation. No hub, no radio.

Run via tools/ci/run_suites.sh (suite wifi5g-service) or directly.
"""
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
PORT = REPO / "payload" / "scripts" / "usb_port_service.sh"
RECOVERY = REPO / "payload" / "scripts" / "recovery_ap.sh"

BUILTIN = "00:04:20:aa:bb:01"
DONGLE = "00:04:20:dd:ee:02"

STUBS = {
    # ip link set X name Y renames the fake net dir; FAKE_IP_FAIL=<name>
    # makes that rename fail (promotion rollback test).
    "ip": r'''#!/usr/bin/env python3
import os, sys
from pathlib import Path
net = Path(os.environ["FAKE_NETSYS"])
a = sys.argv[1:]
(Path(os.environ["FAKE_DIR"]) / "calls.log").open("a").write("ip " + " ".join(a) + "\n")
if a[:2] == ["link", "set"] and "name" in a:
    src, dst = a[2], a[a.index("name") + 1]
    if os.environ.get("FAKE_IP_FAIL") == dst:
        sys.exit(1)
    os.rename(net / src, net / dst)
''',
    "ifconfig": r'''#!/bin/sh
echo "ifconfig $*" >> "$FAKE_DIR/calls.log"
''',
    "wpa_supplicant": r'''#!/bin/sh
echo "wpa_supplicant $*" >> "$FAKE_DIR/calls.log"
touch "$FAKE_DIR/wpa_supplicant.running"
''',
    "wpa_cli": r'''#!/bin/sh
echo "wpa_state=${FAKE_WPA_STATE:-COMPLETED}"
echo "ssid=Home"
''',
    # Like BusyBox udhcpc: without -q, a lease leaves a client in the
    # background (here a sleeper) that writes its pid to -p's file and
    # keeps renewing; with -q it quits once the lease is taken.
    "udhcpc": r'''#!/bin/sh
echo "udhcpc $*" >> "$FAKE_DIR/calls.log"
[ "$FAKE_DHCP_FAIL" = "1" ] && exit 1
pidf=""; quit=0
while [ $# -gt 0 ]; do
  case "$1" in -p) pidf=$2; shift ;; -q|-[!-]*q*) quit=1 ;; esac
  shift
done
[ "$quit" = 1 ] && exit 0
/bin/sleep 300 </dev/null >/dev/null 2>&1 &
echo $! >> "$FAKE_DIR/udhcpc.pids"
[ -n "$pidf" ] && echo $! > "$pidf"
exit 0
''',
    "killall": r'''#!/bin/sh
echo "killall $*" >> "$FAKE_DIR/calls.log"
for p in "$@"; do rm -f "$FAKE_DIR/$p.running"; done
exit 0
''',
    "pidof": r'''#!/bin/sh
[ -f "$FAKE_DIR/$1.running" ] && { echo 4242; exit 0; }
exit 1
''',
    "netmonitor": r'''#!/bin/sh
echo "netmonitor started" >> "$FAKE_DIR/calls.log"
touch "$FAKE_DIR/netmonitor.running"
''',
    "uname": r'''#!/bin/sh
[ "$1" = "-r" ] && { echo "${FAKE_UNAME_R:-6.18.65-harmony}"; exit 0; }
exec /usr/bin/uname "$@"
''',
    "sleep": r'''#!/bin/sh
exec /bin/sleep 0.05
''',
}


class Sandbox:
    def __init__(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="wifi5g-"))
        self.net = self.tmp / "net"
        self.bin = self.tmp / "bin"
        self.net.mkdir()
        self.bin.mkdir()
        for name, body in STUBS.items():
            f = self.bin / name
            f.write_text(body)
            f.chmod(0o755)
        (self.tmp / "wpa_supplicant.conf").write_text('network={\n\tssid="Home"\n}\n')
        self.conf = self.tmp / "usb_wifi_dongle.conf"
        self.conf.write_text("ENABLED=1\n")

    def iface(self, name, mac, driver=None):
        d = self.net / name
        (d / "device").mkdir(parents=True, exist_ok=True)
        (d / "address").write_text(mac + "\n")
        if driver:
            drv = self.tmp / "drivers" / driver
            drv.mkdir(parents=True, exist_ok=True)
            (d / "device" / "driver").symlink_to(drv)

    def mac(self, name):
        p = self.net / name / "address"
        return p.read_text().strip() if p.exists() else None

    def env(self, **over):
        env = dict(os.environ)
        env.update({
            "FAKE_DIR": str(self.tmp),
            "FAKE_NETSYS": str(self.net),
            "USBPORT_PATH": f"{self.bin}:/usr/bin:/bin",
            "USBPORT_LOG": str(self.tmp / "log"),
            "USBPORT_WIFI_CONF": str(self.conf),
            "USBPORT_BUILTIN_MAC_FILE": str(self.tmp / "builtin_wifi_mac"),
            "USBPORT_NETSYS": str(self.net),
            "USBPORT_WPA_CONF": str(self.tmp / "wpa_supplicant.conf"),
            "USBPORT_WPA_SUPPLICANT": str(self.bin / "wpa_supplicant"),
            "USBPORT_NETMONITOR": str(self.bin / "netmonitor"),
            "USBPORT_STATE": str(self.tmp / "state"),
            "USBPORT_PROMOTING": str(self.tmp / "promoting"),
            "USBPORT_WATCH_PID": str(self.tmp / "watch.pid"),
            "USBPORT_WIFI_WAIT": "2",
            "USBPORT_ASSOC_WAIT": "2",
            "USBPORT_FALLBACK_DEBOUNCE": "0",
            "USBPORT_WATCH_POLL": "1",
            "USBPORT_RUN_DIR": str(self.tmp),
        })
        env.update({k: str(v) for k, v in over.items()})
        return env

    def run(self, script, *args, **over):
        return subprocess.run(["sh", str(script), *args], env=self.env(**over),
                              capture_output=True, text=True, timeout=30)

    def port(self, *args, **over):
        return self.run(PORT, *args, **over)

    def calls(self):
        p = self.tmp / "calls.log"
        return p.read_text() if p.exists() else ""

    def dhcp_pid(self, iface="ath0"):
        p = self.tmp / f"udhcpc.{iface}.pid"
        return int(p.read_text().strip()) if p.exists() else None

    @staticmethod
    def alive(pid):
        try:
            os.kill(pid, 0)
            return True
        except (ProcessLookupError, PermissionError):
            return False

    def kill_clients(self):
        p = self.tmp / "udhcpc.pids"
        for line in (p.read_text().split() if p.exists() else []):
            try:
                os.kill(int(line), 9)
            except ProcessLookupError:
                pass


class PromotionTests(unittest.TestCase):
    def setUp(self):
        self.sb = Sandbox()
        self.addCleanup(self.sb.kill_clients)
        self.sb.iface("ath0", BUILTIN, "ath9k")
        self.sb.iface("wlan1", DONGLE, "mt76x0u")

    def test_promotion_promotes_dongle_and_pins_builtin(self):
        r = self.sb.port("wifi-promote")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(self.sb.mac("ath0"), DONGLE)
        self.assertEqual(self.sb.mac("ath9"), BUILTIN)
        saved = (self.sb.tmp / "builtin_wifi_mac").read_text().strip()
        self.assertEqual(saved, BUILTIN)
        self.assertIn("wpa_supplicant -s -iath0", self.sb.calls())
        self.assertIn("-i ath0", self.sb.calls())
        st = self.sb.port("wifi-status").stdout
        self.assertIn("wifi_radio=usb", st)
        self.assertIn("wifi_driver=mt76x0u", st)
        self.assertIn("wifi_chip=MT7610U", st)
        self.assertIn(f"wifi_builtin_mac={BUILTIN}", st)

    def test_rtw88_dongle_name_and_driver(self):
        # A dongle that enumerates as wlan0 (rtw88) is found the same way.
        import shutil
        shutil.rmtree(self.sb.net / "wlan1")
        self.sb.iface("wlan0", DONGLE, "rtw88_8822bu")
        r = self.sb.port("wifi-promote")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(self.sb.mac("ath0"), DONGLE)
        st = self.sb.port("wifi-status").stdout
        self.assertIn("wifi_chip=RTL8822BU", st)

    def test_dongle_absent_timeout_keeps_builtin_ath0(self):
        import shutil
        shutil.rmtree(self.sb.net / "wlan1")
        r = self.sb.port("wifi-promote")
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(self.sb.mac("ath0"), BUILTIN)
        self.assertFalse((self.sb.net / "ath9").exists())
        # The fallback path ensures the client is running on the built-in.
        self.assertIn("wpa_supplicant -s -iath0", self.sb.calls())

    def test_dhcp_failure_rolls_back_to_builtin(self):
        r = self.sb.port("wifi-promote", FAKE_DHCP_FAIL="1")
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(self.sb.mac("ath0"), BUILTIN)
        self.assertEqual(self.sb.mac("wlan1"), DONGLE)
        self.assertFalse((self.sb.net / "ath9").exists())
        self.assertIn("wifi: DHCP on ath0 failed", (self.sb.tmp / "log").read_text())
        self.assertIsNone(self.sb.dhcp_pid())

    def test_promotion_leaves_a_renewing_dhcp_client(self):
        # The built-in's boot client (ifup's pid file) is replaced, not
        # joined, and the dongle's lease is kept by a client that stays up.
        boot = subprocess.Popen(["sleep", "300"])
        self.addCleanup(boot.wait)
        self.addCleanup(boot.kill)
        (self.sb.tmp / "udhcpc.ath0.pid").write_text(f"{boot.pid}\n")
        r = self.sb.port("wifi-promote")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        boot.wait(timeout=5)
        dhcp = [l for l in self.sb.calls().splitlines() if l.startswith("udhcpc ")]
        self.assertEqual(len(dhcp), 1, dhcp)
        self.assertNotIn(" -q", dhcp[0])
        self.assertIn("-n", dhcp[0])
        self.assertIn(f"-p {self.sb.tmp}/udhcpc.ath0.pid", dhcp[0])
        pid = self.sb.dhcp_pid()
        self.assertIsNotNone(pid)
        self.assertTrue(self.sb.alive(pid), "no DHCP client left to renew the lease")

    def test_rename_failure_restores_client(self):
        r = self.sb.port("wifi-promote", FAKE_IP_FAIL="ath9")
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(self.sb.mac("ath0"), BUILTIN)
        time.sleep(0.3)  # the restored supplicant is started in the background
        self.assertIn("wpa_supplicant -s -iath0", self.sb.calls())

    def test_country_validation(self):
        self.sb.conf.write_text("ENABLED=1\nCOUNTRY=DE\n")
        self.assertIn("usb_wifi_country=DE", self.sb.port("wifi-status").stdout)
        for bad in ("de", "D1", "DEU", "D"):
            self.sb.conf.write_text(f"ENABLED=1\nCOUNTRY={bad}\n")
            self.assertIn("usb_wifi_country=\n", self.sb.port("wifi-status").stdout, bad)


class FallbackTests(unittest.TestCase):
    def setUp(self):
        self.sb = Sandbox()
        self.addCleanup(self.sb.kill_clients)
        self.sb.iface("ath9", BUILTIN, "ath9k")
        self.sb.iface("ath0", DONGLE, "mt76x0u")

    def test_unplug_fallback_once(self):
        import shutil
        shutil.rmtree(self.sb.net / "ath0")  # dongle unplugged
        r = self.sb.port("wifi-fallback")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(self.sb.mac("ath0"), BUILTIN)
        self.assertIn("wpa_supplicant -s -iath0", self.sb.calls())
        time.sleep(0.3)  # netmonitor is restarted in the background
        self.assertIn("netmonitor started", self.sb.calls())

    def test_unplug_fallback_replaces_the_dongle_client(self):
        import shutil
        old = subprocess.Popen(["sleep", "300"])
        self.addCleanup(old.wait)
        self.addCleanup(old.kill)
        (self.sb.tmp / "udhcpc.ath0.pid").write_text(f"{old.pid}\n")
        shutil.rmtree(self.sb.net / "ath0")
        r = self.sb.port("wifi-fallback")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        old.wait(timeout=5)
        pid = self.sb.dhcp_pid()
        self.assertNotEqual(pid, old.pid)
        self.assertTrue(self.sb.alive(pid), "no DHCP client left to renew the lease")

    def test_fallback_dhcp_failure_is_logged_and_kept_up(self):
        import shutil
        shutil.rmtree(self.sb.net / "ath0")
        r = self.sb.port("wifi-fallback", FAKE_DHCP_FAIL="1")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(self.sb.mac("ath0"), BUILTIN)
        self.assertIn("DHCP on ath0 failed (supplicant keeps retrying)",
                      (self.sb.tmp / "log").read_text())

    def test_fallback_noop_while_ath0_present(self):
        r = self.sb.port("wifi-fallback")
        self.assertEqual(r.returncode, 0)
        self.assertEqual(self.sb.mac("ath0"), DONGLE)
        self.assertEqual(self.sb.mac("ath9"), BUILTIN)

    def test_watchdog_recovers_after_unplug(self):
        proc = subprocess.Popen(
            ["sh", str(PORT), "wifi-watchdog"], env=self.sb.env(),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            time.sleep(0.4)
            import shutil
            shutil.rmtree(self.sb.net / "ath0")
            deadline = time.time() + 10
            while time.time() < deadline:
                if self.sb.mac("ath0") == BUILTIN:
                    break
                time.sleep(0.1)
            self.assertEqual(self.sb.mac("ath0"), BUILTIN)
        finally:
            proc.terminate()
            proc.wait(timeout=5)


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        self.sb = Sandbox()
        self.sb.iface("ath0", DONGLE, "mt76x0u")
        self.sb.iface("ath9", BUILTIN, "ath9k")
        (self.sb.net / "ath9" / "phy80211").write_text("")

    def env(self, **over):
        env = self.sb.env()
        env.update({
            "RECOVERY_PATH": env["USBPORT_PATH"],
            "RECOVERY_SYS_NET": str(self.sb.net),
            "RECOVERY_BUILTIN_MAC_FILE": str(self.sb.tmp / "builtin_wifi_mac"),
            "RECOVERY_LOG": str(self.sb.tmp / "recovery.log"),
            "RECOVERY_WPA_SUPPLICANT": str(self.sb.bin / "wpa_supplicant"),
        })
        env.update(over)
        return env

    def test_ssid_suffix_is_builtin_not_dongle(self):
        r = subprocess.run(["sh", str(RECOVERY), "ssid"], env=self.env(),
                           capture_output=True, text=True, timeout=10)
        self.assertEqual(r.stdout.strip(), "Harmony-Recovery-" + BUILTIN.replace(":", "")[-6:])
        self.assertNotIn(DONGLE.replace(":", "")[-6:], r.stdout)

    def test_ssid_falls_back_to_saved_mac(self):
        import shutil
        shutil.rmtree(self.sb.net / "ath9")
        shutil.rmtree(self.sb.net / "ath0")
        (self.sb.tmp / "builtin_wifi_mac").write_text(BUILTIN + "\n")
        r = subprocess.run(["sh", str(RECOVERY), "ssid"], env=self.env(),
                           capture_output=True, text=True, timeout=10)
        self.assertIn(BUILTIN.replace(":", "")[-6:], r.stdout)

    def test_ap_runs_on_ath9_while_ath0_exists(self):
        r = subprocess.run(["sh", str(RECOVERY), "start"], env=self.env(),
                           capture_output=True, text=True, timeout=15)
        calls = self.sb.calls()
        self.assertIn("-iath9", calls)
        self.assertNotIn("-iath0", calls)



class OverviewTests(unittest.TestCase):
    """usb_eth_service.sh overview carries the radio lines the API/UI read."""

    def test_overview_reports_usb_radio_and_country(self):
        sb = Sandbox()
        sb.iface("ath0", DONGLE, "mt76x0u")
        sb.iface("ath9", BUILTIN, "ath9k")
        for name, body in {
            "wpa_cli": "#!/bin/sh\necho 'wpa_state=COMPLETED'\necho 'ssid=Home'\n",
            "iwconfig": "#!/bin/sh\necho 'ath0 IEEE 802.11ac Frequency:5.18 GHz'\n",
            "ifconfig": "#!/bin/sh\necho \"$1 Link encap:Ethernet\"\necho ' inet addr:192.168.1.50 Mask:255.255.255.0'\necho ' UP BROADCAST RUNNING'\n",
            "route": "#!/bin/sh\necho 'Kernel IP routing table'\necho 'Destination Gateway Genmask Flags Metric Ref Use Iface'\necho '192.168.1.0 0.0.0.0 255.255.255.0 U 0 0 0 ath0'\n",
        }.items():
            f = sb.bin / name
            f.write_text(body)
            f.chmod(0o755)
        sb.conf.write_text("ENABLED=1\nCOUNTRY=DE\n")
        (sb.tmp / "resolv.conf").write_text("nameserver 192.168.1.1\n")
        env = sb.env()
        env.update({
            "USBETH_SYS_NET": str(sb.net),
            "USBETH_USB_WIFI_CONF": str(sb.conf),
            "USBETH_CONF": str(sb.tmp / "usb_eth.conf"),
            "USBETH_RUN_DIR": str(sb.tmp),
            "USBETH_RESOLV": str(sb.tmp / "resolv.conf"),
            "USBETH_BLOCKER": str(sb.tmp / "no-blocker"),
            "USBETH_GATEWAY_STATE": str(sb.tmp / "no-gateway"),
            "USBETH_HELPER": str(sb.tmp / "no-helper"),
            "PATH": env["USBPORT_PATH"],
            "USBETH_PATH": env["USBPORT_PATH"],
        })
        service = REPO / "payload" / "scripts" / "usb_eth_service.sh"
        r = subprocess.run(["sh", str(service), "overview"], env=env,
                           capture_output=True, text=True, timeout=15)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("wifi_radio=usb", r.stdout)
        self.assertIn("wifi_driver=mt76x0u", r.stdout)
        self.assertIn("wifi_chip=MT7610U", r.stdout)
        self.assertIn("usb_wifi_enabled=1", r.stdout)
        self.assertIn("usb_wifi_supported=1", r.stdout)
        self.assertIn("usb_wifi_country=DE", r.stdout)
        # Without ath9 the same overview reports the built-in radio.
        import shutil
        shutil.rmtree(sb.net / "ath9")
        shutil.rmtree(sb.net / "ath0")
        sb.iface("ath0", BUILTIN, "ath9k")
        r = subprocess.run(["sh", str(service), "overview"], env=env,
                           capture_output=True, text=True, timeout=15)
        self.assertIn("wifi_radio=builtin", r.stdout)


if __name__ == "__main__":
    unittest.main()
