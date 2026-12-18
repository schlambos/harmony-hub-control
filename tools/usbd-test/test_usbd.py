#!/usr/bin/env python3
"""Host tests for melodious-usbd: every vector of re/reports/usbhid-spec.md section 12.

The real daemon source runs on the host, built with -DUSBD_HOST_TEST, against
FakeGadgetFS (the 6.18 legacy gadgetfs as the daemon sees it) and FakeHal
(hal's LTCP socket handler on loopback). Run: python3 tools/usbd-test/test_usbd.py

The bytes the daemon sends are compared with what the spec records for stock
usbhid (the literals in STOCK_* below are the spec's, not computed from the
daemon). Where ours differs on purpose (the wedge fix, the clean logs), the
test says so. The wedge is also run against a build with -DUSBD_STOCK_LATCH,
which keeps stock's latch, to show that the recovery tests fail without the fix.
"""
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "tools", "hub-root"))

from fakes import ACK, STALL, Outcome, FakeGadgetFS, FakeHal, data, frame  # noqa: E402
import harmony_usb_bridge as bridge  # noqa: E402

SRC = os.path.join(ROOT, "payload", "source", "usbd", "melodious_usbd.c")
COMMON = os.path.join(ROOT, "payload", "source", "common")
COMMON_SRC = [os.path.join(COMMON, "hub_io.c"), os.path.join(COMMON, "hub_ltcp_wire.c")]
BUILD = tempfile.mkdtemp(prefix="usbd-build.")
BINS = {}


def build(name, *defs):
    out = os.path.join(BUILD, name)
    cmd = ["cc", "-O0", "-g", "-DUSBD_HOST_TEST", "-I", HERE, "-I", COMMON,
           "-I", os.path.join(ROOT, "payload", "source"),
           "-Wall", "-o", out, SRC, *COMMON_SRC, "-lpthread"]
    cmd[1:1] = [f"-D{d}" for d in defs]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(r.stderr)
    BINS[name] = out
    return out


def tearDownModule():
    shutil.rmtree(BUILD, ignore_errors=True)


# ---- what the spec records for stock (sections 3, 12) ------------------------------------------
CFG = bytes.fromhex(
    "09 02 29 00 01 01 04 80 fa"
    "09 04 00 00 02 03 00 00 05"
    "09 21 00 01 00 01 22 21 00"
    "07 05 81 03 40 00 01"
    "07 05 02 03 40 00 01")
STOCK_TV_ENUM_1 = bytes(4) + CFG + CFG + bytes.fromhex("12 01 10 01 00 00 00 00 6d 04 29 c1 97 10 01 02 00 01")
STOCK_DEVICE = bytes.fromhex("12 01 00 02 00 00 00 40 6d 04 29 c1 97 10 01 02 00 01")
STOCK_QUALIFIER = bytes.fromhex("0a 06 00 02 00 00 00 40 01 00")
STOCK_HID = bytes.fromhex("09 21 00 01 00 01 22 21 00")
STOCK_REPORT = bytes.fromhex(
    "06 00 ff 09 01 a1 01 15 00 26 ff 00 75 08 a1 02 09 02 95 40 81 06 c0 a1 02 09 05 95 40 91 02 c0 c0")
STOCK_EP_CFG = {
    "ep1in": struct.pack("=I", 1) + bytes.fromhex("07 05 81 03 40 00 01") * 2,
    "ep2out": struct.pack("=I", 1) + bytes.fromhex("07 05 02 03 40 00 01") * 2,
}


def ustr(s):
    b = s.encode("utf-16-le")
    return bytes([2 + len(b), 3]) + b


STOCK_STRINGS = {0: bytes.fromhex("04 03 09 04"), 1: ustr("Logitech"), 2: ustr("Harmony Remote"),
                 4: ustr("Harmony Link V1.0"), 5: ustr("HID: Ep1 IN, Ep2 OUT")}


def mfg_image(records, magic=b"harmony!"):
    body = magic
    for k, v in records:
        body += struct.pack(">I", len(k)) + k + struct.pack(">I", len(v)) + v
    body += struct.pack(">I", 0)
    return body


class Rig:
    def __init__(self, test, binary="usbd", role="gadget", udc="ci_hdrc.0", mfg=None, hal_up=True, mtd_proc=None,
                 args=("-v",)):
        self.test = test
        self.tmp = tempfile.mkdtemp(prefix="usbd-rig.")
        test.addCleanup(shutil.rmtree, self.tmp, True)
        r = self.tmp
        for d in ("proc", "dev/gadget", "sys/class/udc", "sys/bus/platform/devices/1b000000.usb/ci_hdrc.0"):
            os.makedirs(os.path.join(r, d))
        self.role_file = os.path.join(r, "sys/bus/platform/devices/1b000000.usb/ci_hdrc.0/role")
        self.set_role(role)
        open(os.path.join(r, "sys/class/udc", udc), "w").close()
        open(os.path.join(r, "dev/gadget", udc), "w").close()
        if mfg is not None:
            with open(os.path.join(r, "proc/mtd"), "w") as f:
                f.write('dev:    size   erasesize  name\nmtd0: 00010000 00010000 "u-boot"\n'
                        'mtd6: 00010000 00010000 "mfg"\n' if mtd_proc is None else mtd_proc)
            with open(os.path.join(r, "dev/mtd6"), "wb") as f:
                f.write(b"\xff" * 0x9000 + mfg)
        self.sock = os.path.join(r, "gfs.sock")
        self.gfs = FakeGadgetFS(self.sock, udc).start()
        test.addCleanup(self.gfs.stop)
        self.hal = FakeHal()
        test.addCleanup(self.hal.close)
        if not hal_up:
            self.hal.go_down()
        env = dict(os.environ, USBD_ROOT=r, USBD_FAKE_SOCK=self.sock, USBD_HAL_PORT=str(self.hal.port))
        self.log = open(os.path.join(r, "usbd.log"), "w+")
        self.binary, self.args, self.env = BINS[binary], args, env
        self.proc = None
        test.addCleanup(self.kill)

    def set_role(self, role):
        with open(self.role_file, "w") as f:
            f.write(role + "\n")

    def start(self):
        self.proc = subprocess.Popen([self.binary, *self.args], env=self.env, stderr=self.log, stdout=self.log)
        return self.proc

    def kill(self):
        if self.proc and self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()

    def logtext(self):
        self.log.flush()
        self.log.seek(0)
        return self.log.read()

    def until(self, cond, timeout=8.0, what="condition"):
        end = time.time() + timeout
        while time.time() < end:
            if cond():
                return True
            time.sleep(0.02)
        self.test.fail(f"timed out waiting for {what}\n--- daemon log ---\n{self.logtext()}")

    def enumerate(self):
        """Start, wait for the descriptor write, connect the host and wait until ep0 is being read."""
        self.start()
        self.until(lambda: self.gfs.device_blob is not None, what="descriptor write")
        self.gfs.host_connect()
        self.until(lambda: self.gfs.usermode_setup, what="ep0 first read")

    def configure(self, value=1):
        out = self.gfs.host_control(0x00, 9, value, 0, 0)
        return out

    def start_configured(self):
        self.enumerate()
        self.test.assertEqual(self.configure(1), ACK)
        self.until(lambda: self.gfs.ep_state("ep1in") == "enabled" and self.gfs.ep_state("ep2out") == "enabled",
                   what="both endpoints enabled")

    # ---- LTCP over the 64-byte pipe ------------------------------------------------------------
    def send(self, frames):
        for f in frames:
            self.until(lambda: self.gfs.host_out(f), what="OUT endpoint accepting a report")

    def recv(self, n, timeout=4.0):
        out = []
        for _ in range(n):
            r = self.gfs.host_in(timeout)
            if r is None:
                return out
            out.append(r)
        return out

    def ping(self, seq, count=None):
        params = [] if count is None else [bridge.raw_param_byte(count)]
        self.send(bridge.raw_primary_frames(0, seq, params))

    def enter_fixed64(self):
        """The dance of spec 5.6 / TV-DATA-1: the second ping flushes the first response."""
        self.ping(1)
        self.ping(2)
        got = self.recv(2)
        return got


def setUpModule():
    build("usbd")
    build("usbd_stock_latch", "USBD_STOCK_LATCH")


class EnumerationTests(unittest.TestCase):
    def test_tv_enum_1_descriptor_write_bytes(self):
        """TV-ENUM-1: the 104-byte write equals the spec's, byte for byte."""
        rig = Rig(self)
        rig.start()
        rig.until(lambda: rig.gfs.device_blob is not None, what="descriptor write")
        self.assertEqual(rig.gfs.device_blob, STOCK_TV_ENUM_1)
        self.assertEqual(len(rig.gfs.device_blob), 104)

    def test_tv_enum_1_musb_variant(self):
        rig = Rig(self, udc="musb-hdrc")
        rig.start()
        rig.until(lambda: rig.gfs.device_blob is not None, what="descriptor write")
        want = bytearray(STOCK_TV_ENUM_1)
        want[4 + 7] = want[4 + 41 + 7] = 0xc0
        want[-8:-6] = b"\x2b\xc1"
        want[-6:-4] = b"\x99\x10"
        self.assertEqual(rig.gfs.device_blob, bytes(want))

    def test_tv_enum_1_unknown_udc_gets_ath_defaults(self):
        """ci_hdrc.0 is neither ath_udc nor musb-hdrc: PID C129, skin 0x97, never exit -19 (spec 10.5.1)."""
        rig = Rig(self, udc="ci_hdrc.0")
        rig.start()
        rig.until(lambda: rig.gfs.device_blob is not None)
        self.assertEqual(rig.gfs.device_blob[-18:], STOCK_TV_ENUM_1[-18:])
        self.assertIsNone(rig.proc.poll())

    def test_tv_enum_1_endpoint_config_writes(self):
        """The 18-byte endpoint writes: native u32 1 plus the FS and HS endpoint descriptors."""
        rig = Rig(self)
        rig.start_configured()
        writes = dict(rig.gfs.ep_cfg_writes)
        self.assertEqual(writes, STOCK_EP_CFG)
        self.assertEqual(sorted(n for n, _ in rig.gfs.ep_cfg_writes), ["ep1in", "ep2out"])

    def test_tv_enum_2_host_visible(self):
        """TV-ENUM-2 and TV-EP0 1-8: what the host reads, answered by the kernel layer and the daemon."""
        rig = Rig(self)
        rig.enumerate()
        g = rig.gfs
        self.assertEqual(g.host_control(0x80, 6, 0x0100, 0, 18), data(STOCK_DEVICE))                   # TV-EP0-1
        self.assertEqual(g.host_control(0x80, 6, 0x0200, 0, 9), data(CFG[:9]))                          # TV-EP0-2
        self.assertEqual(g.host_control(0x80, 6, 0x0200, 0, 41), data(CFG))
        other = bytearray(CFG)
        other[1] = 7
        self.assertEqual(g.host_control(0x80, 6, 0x0700, 0, 41), data(bytes(other)))                    # TV-EP0-3
        self.assertEqual(g.host_control(0x80, 6, 0x0600, 0, 10), data(STOCK_QUALIFIER))                 # TV-EP0-4
        self.assertEqual(g.host_control(0x81, 6, 0x2100, 0, 9), data(STOCK_HID))                        # TV-EP0-5
        self.assertEqual(g.host_control(0x81, 6, 0x2100, 0, 4), data(STOCK_HID[:4]), "wLength truncates on the wire")
        self.assertEqual(g.host_control(0x81, 6, 0x2200, 0, 33), data(STOCK_REPORT))                    # TV-EP0-6
        self.assertEqual(len(STOCK_REPORT), 33)
        self.assertEqual(g.host_control(0x80, 8, 0, 0, 1), data(b"\x00"))                              # TV-EP0-8 before
        self.assertEqual(rig.configure(1), ACK)
        self.assertEqual(g.host_control(0x80, 8, 0, 0, 1), data(b"\x01"))                              # after

    def test_tv_ep0_7_strings(self):
        rig = Rig(self)
        rig.enumerate()
        g = rig.gfs
        self.assertEqual(g.host_control(0x80, 6, 0x0300, 0, 255), data(STOCK_STRINGS[0]))
        for idx in (1, 2, 4, 5):
            self.assertEqual(g.host_control(0x80, 6, 0x0300 | idx, 0x0409, 255), data(STOCK_STRINGS[idx]), idx)
            self.assertEqual(g.host_control(0x80, 6, 0x0300 | idx, 0x0409, 4), data(STOCK_STRINGS[idx][:4]),
                             "strings honour wLength")
        self.assertEqual(STOCK_STRINGS[1], bytes.fromhex("12 03") + "Logitech".encode("utf-16-le"))
        self.assertEqual(len(STOCK_STRINGS[2]), 30)
        self.assertEqual(len(STOCK_STRINGS[4]), 36)
        self.assertEqual(len(STOCK_STRINGS[5]), 42)
        self.assertEqual(g.host_control(0x80, 6, 0x0303, 0x0409, 255), STALL, "index 3")
        self.assertEqual(g.host_control(0x80, 6, 0x0306, 0x0409, 255), STALL, "index 6")
        self.assertEqual(g.host_control(0x80, 6, 0x0301, 0x0809, 255), STALL, "wrong language")

    def test_tv_ep0_9_to_17_stalls_and_edge_cases(self):
        rig = Rig(self)
        rig.enumerate()
        g = rig.gfs
        # TV-EP0-9: SET_INTERFACE alt 0. Stock's dev_ioctl returns ENOTTY, so stock stalls; 6.18 ci_hdrc
        # has no ioctl op either (fake: ENOTTY), and the daemon keeps the same path, so it stalls.
        self.assertEqual(g.host_control(0x01, 11, 0, 0, 0), STALL)
        self.assertIn(("ep0", 0x20006703), g.ioctl_log, "CLEAR_HALT is tried on the ep0 fd")
        self.assertEqual(g.host_control(0x81, 10, 0, 0, 1), data(b"\x00"))                              # TV-EP0-10
        self.assertEqual(g.host_control(0x81, 10, 0, 0, 2), STALL)
        self.assertEqual(g.host_control(0xa1, 1, 0x0100, 0, 64), STALL)                                 # TV-EP0-13
        self.assertEqual(g.host_control(0x21, 10, 0, 0, 0), STALL)                                      # TV-EP0-14
        self.assertEqual(g.host_control(0xc0, 0xff, 0, 0, 0), STALL)                                    # TV-EP0-15
        self.assertEqual(g.host_control(0x40, 0xff, 0, 0, 0), STALL, "vendor OUT")
        self.assertEqual(g.host_control(0x80, 0, 0, 0, 2), data(b"\0\0"))                               # TV-EP0-16
        self.assertEqual(g.host_control(0x81, 0, 0, 0, 2), data(b"\0\0"))
        self.assertEqual(g.host_control(0x82, 0, 0, 0, 2), data(b"\0\0"))
        # TV-EP0-17. The spec writes 0x80 for a HID descriptor request; the interface-recipient form is 0x81,
        # and gadgetfs itself stalls every 0x80 type it does not know, so both are checked.
        self.assertEqual(g.host_control(0x81, 6, 0x2101, 1, 9), STALL, "id != 0 and wIndex != 0")
        self.assertEqual(g.host_control(0x80, 6, 0x2101, 1, 9), STALL)
        self.assertEqual(g.host_control(0x81, 6, 0x2101, 0, 9), data(STOCK_HID), "id != 0 but wIndex == 0 passes (OR)")
        self.assertEqual(g.host_control(0x81, 6, 0x2001, 1, 9), STALL, "an unknown descriptor type")
        self.assertIsNone(rig.proc.poll(), "the daemon survived every stall")

    def test_tv_ep0_11_12_set_configuration(self):
        rig = Rig(self)
        rig.enumerate()
        self.assertEqual(rig.hal.connection_count, 1, "hal is connected once at start-up, before the gadget exists")
        self.assertEqual(rig.hal.sources, [6])
        self.assertEqual(rig.configure(1), ACK)
        rig.until(lambda: rig.hal.connection_count == 2, what="a new source-6 connection on SET_CONFIGURATION(1)")
        self.assertEqual(rig.hal.sources, [6, 6])
        rig.until(lambda: rig.gfs.ep_state("ep2out") == "enabled")
        self.assertEqual(rig.configure(1), ACK)
        time.sleep(0.4)
        self.assertEqual(rig.hal.connection_count, 2, "a repeated SET_CONFIGURATION(1) on a healthy link: no new conn")
        self.assertEqual(rig.configure(0), ACK)
        rig.until(lambda: rig.gfs.ep_state("ep1in") == "disabled" and rig.gfs.ep_state("ep2out") == "disabled",
                  what="threads stopped")
        self.assertEqual(rig.hal.connection_count, 2, "hal connection is left open (stock)")
        self.assertEqual(rig.configure(1), ACK)
        rig.until(lambda: rig.hal.connection_count == 3)

    def test_set_configuration_value_two_is_acknowledged_on_618(self):
        """gadgetfs filters wValue's low byte; 0x0101 reaches the daemon as 257. Stock stalls (and 2.6
        could); 6.18 forbids stalling SET_CONFIGURATION, so the daemon acknowledges. Spec 10.2."""
        rig = Rig(self)
        rig.enumerate()
        self.assertEqual(rig.gfs.host_control(0x00, 9, 0x0101, 0, 0), ACK)
        self.assertIsNone(rig.proc.poll())

    def test_suspend_and_nop_are_harmless(self):
        rig = Rig(self)
        rig.start_configured()
        rig.gfs.host_suspend()
        time.sleep(0.2)
        self.assertEqual(rig.gfs.ep_state("ep1in"), "enabled", "SUSPEND does not stop the threads")


class MfgTests(unittest.TestCase):
    def dev_tail(self, rig):
        rig.start()
        rig.until(lambda: rig.gfs.device_blob is not None)
        return rig.gfs.device_blob

    def test_tv_mfg_a_no_mfg_line(self):
        rig = Rig(self, mfg=b"", mtd_proc='mtd0: 00010000 00010000 "u-boot"\n')
        self.assertEqual(self.dev_tail(rig), STOCK_TV_ENUM_1)

    def test_tv_mfg_b_bad_magic(self):
        rig = Rig(self, mfg=mfg_image([(b"skin", b"0x6a")], magic=b"nonsense"))
        self.assertEqual(self.dev_tail(rig), STOCK_TV_ENUM_1)

    def test_tv_mfg_c_overrides(self):
        rig = Rig(self, mfg=mfg_image([(b"skin", b"0x6a"), (b"usb_vendor_id", b"0x046d"),
                                       (b"usb_product_id", b"0xc12b")]))
        blob = self.dev_tail(rig)
        self.assertEqual(blob[-18 + 8:-18 + 14], bytes.fromhex("6d 04 2b c1 06 11"), "VID, PID, bcdDevice 0x1106")
        self.assertEqual(blob[4 + 7], 0xc0, "product c12b flips bmAttributes to self-powered")
        self.assertEqual(blob[4 + 41 + 7], 0xc0)

    def test_tv_mfg_skin_double_conversion(self):
        """0x6a is 106 decimal, printed '106', read as hex: 0x106, so bcdDevice is 0x1106, not 0x106a."""
        rig = Rig(self, mfg=mfg_image([(b"skin", b"0x6a")]))
        blob = self.dev_tail(rig)
        self.assertEqual(blob[-18 + 12:-18 + 14], b"\x06\x11")

    def test_tv_mfg_d_product_override_on_musb_goes_back_to_bus_powered(self):
        rig = Rig(self, udc="musb-hdrc", mfg=mfg_image([(b"usb_product_id", b"0xc129")]))
        blob = self.dev_tail(rig)
        self.assertEqual(blob[4 + 7], 0x80)
        self.assertEqual(blob[-18 + 10:-18 + 12], b"\x29\xc1")

    def test_tv_mfg_e_truncated_record_keeps_defaults_and_applies_skin(self):
        img = mfg_image([(b"skin", b"0x6a")])
        img = img[:-4] + struct.pack(">I", 13) + b"usb_vendor_id" + struct.pack(">I", 500)   # value runs off the end
        rig = Rig(self, mfg=img)
        blob = self.dev_tail(rig)
        self.assertEqual(blob[-18 + 8:-18 + 12], bytes.fromhex("6d 04 29 c1"), "VID/PID defaults preserved")
        self.assertEqual(blob[-18 + 12:-18 + 14], b"\x06\x11", "skin applied")
        self.assertIsNone(rig.proc.poll(), "bounded parse: no crash")


class DataPathTests(unittest.TestCase):
    def test_tv_data_1_ping_round_trip_and_fixed64_dance(self):
        rig = Rig(self)
        rig.start_configured()
        rig.ping(1)
        self.assertEqual(rig.recv(1, timeout=0.6), [], "nothing yet: the packed response is stranded in the collector")
        rig.ping(2)
        got = rig.recv(2)
        self.assertEqual(got[0], frame(bytes.fromhex("ff 00 81 00")), "first response flushed by hal's retro-pad")
        self.assertEqual(got[1], frame(bytes.fromhex("ff 00 82 00")))
        self.assertIn(("retro-pad", 60), rig.hal.wire_in)
        rig.ping(3)
        self.assertEqual(rig.recv(1), [frame(bytes.fromhex("ff 00 83 00"))], "steady state: one OUT, one IN")

    def test_tv_data_1_the_daemon_never_strips_padding(self):
        """hal needs the host's zeros: the bytes hal receives are the reports, concatenated, unchanged."""
        rig = Rig(self)
        rig.start_configured()
        sent = bridge.raw_primary_frames(0, 1, []) + bridge.raw_primary_frames(0, 2, [])
        rig.send(sent)
        rig.recv(2)
        rig.until(lambda: len(rig.hal.rx) >= 1 + 128, what="hal received the reports")
        self.assertEqual(bytes(rig.hal.rx), b"\x06" + b"".join(sent), "source byte, then 128 bytes with all padding")

    def test_tv_data_1_ping_with_count(self):
        rig = Rig(self)
        rig.start_configured()
        rig.enter_fixed64()
        self.send_ping_n(rig, 7, 3)

    @staticmethod
    def send_ping_n(rig, seq, n):
        rig.send(bridge.raw_primary_frames(0, seq, [bridge.raw_param_byte(n)]))
        got = rig.recv(3)
        assert got == [frame(bytes([0xff, 0, 0x80 | (seq + i), 0])) for i in range(3)], got
        assert [g[2] for g in got] == [0x87, 0x88, 0x89]

    def test_tv_data_2_hbus_command_round_trip(self):
        rig = Rig(self)
        rig.start_configured()
        rig.enter_fixed64()
        msg = {"id": 1, "cmd": "connect.sysinfo?get", "data": {}, "timeout": 5}
        rig.send(bridge.hbus_command_frames(msg, 3))
        got = rig.recv(2)
        self.assertEqual(len(got), 2)
        parsed = bridge.hbus_response_messages(b"".join(got))
        self.assertEqual(parsed[0]["id"], 1)
        self.assertEqual(parsed[0]["code"], 200)

    def test_tv_data_3_file_read_spanning_frames(self):
        for size in (1000, 100000):
            with self.subTest(size=size):
                rig = Rig(self)
                payload = bytes((i * 7 + 3) & 0xff for i in range(size))
                rig.hal.files["/big"] = payload
                rig.start_configured()
                rig.enter_fixed64()
                rig.send(bridge.raw_primary_frames(1, 5, [bridge.raw_param_string("/big"), bridge.raw_param_string("R")]))
                opened = rig.recv(1)[0]
                self.assertEqual(opened[:3], bytes([0xff, 1, 0x85]))
                handle = opened[5]
                self.assertEqual(int.from_bytes(opened[7:11], "big"), size)
                got = bytearray()
                seq = 6
                while len(got) < size:
                    rig.send(bridge.raw_primary_frames(4, seq, [bridge.raw_param_byte(handle), bridge.raw_param_byte(255)]))
                    head = rig.recv(1)[0]
                    n = head[7]
                    reports = rig.recv(n)
                    self.assertEqual(len(reports), n)
                    for r in reports:
                        self.assertEqual(len(r), 64)
                        got += r[2:2 + (r[1] & 0x3f)]
                    seq += 1
                self.assertEqual(bytes(got), payload)
                import hashlib
                self.assertEqual(hashlib.sha256(bytes(got)).digest(), hashlib.sha256(payload).digest())

    def test_tv_data_4_write_burst_survives_16k_and_keeps_order(self):
        rig = Rig(self)
        rig.start_configured()
        rig.enter_fixed64()
        body = bytes((i * 13) & 0xff for i in range(200000))
        frames = bridge.raw_data_frames(body)
        rig.send(bridge.raw_primary_frames(1, 8, [bridge.raw_param_string("/fw/otaupdate"), bridge.raw_param_string("W"),
                                                  bridge.raw_param_dword_big(len(body))], param_count=3))
        opened = rig.recv(1)[0]
        handle = opened[5]
        rig.send(bridge.raw_primary_frames(3, 9, [bridge.raw_param_byte(handle),
                                                  bridge.raw_param_packet_count_word(len(frames) + 1)]))
        rig.send(frames)
        rig.recv(1, timeout=20)
        self.assertEqual(rig.hal.written.get("/fw/otaupdate"), body, "no loss, no reorder")

    def test_short_out_reports_are_gathered_to_64(self):
        """Spec 5.2: a short OUT packet does not flush; the daemon collects 64 bytes before it sends."""
        rig = Rig(self)
        rig.start_configured()
        full = bridge.raw_primary_frames(0, 1, [])[0]
        for part in (full[:10], full[10:30], full[30:]):
            self.assertTrue(rig.gfs.host_out(part))
        time.sleep(0.3)
        rig.until(lambda: bytes(rig.hal.rx) == b"\x06" + full, what="the gathered report reached hal whole")

    def test_tv_reset_1_reboot_is_passthrough(self):
        """The vendor 0xFF 'device control' reboot is an LTCP primary on the data pipe, not a USB request."""
        rig = Rig(self)
        rig.start_configured()
        rig.enter_fixed64()
        rig.send(bridge.raw_primary_frames(0xFF, 4, [bridge.raw_param_byte(0x00)]))
        self.assertEqual(rig.recv(1), [frame(bytes.fromhex("ff ff 81 00"))])
        rig.until(lambda: rig.hal.reboots == [0], what="hal's reset handler ran")
        rig.send(bridge.raw_primary_frames(0xFF, 5, [bridge.raw_param_byte(0x66)]))
        self.assertEqual(rig.recv(1), [frame(bytes.fromhex("ff ff 81 00"))])
        rig.send(bridge.raw_primary_frames(0xFF, 6, [bridge.raw_param_byte(0x65)]))
        self.assertEqual(rig.recv(1), [frame(bytes.fromhex("ff ff 81 00"))])
        self.assertEqual(rig.hal.reboots, [0], "0x65 and 0x66 do not reboot")
        self.assertEqual(rig.hal.connection_count, 2, "the connection stayed open")
        self.assertEqual(rig.gfs.host_control(0x40, 0xff, 0, 0, 0), STALL, "and no vendor control request exists")


class WedgeTests(unittest.TestCase):
    """TV-FAIL-1 and spec 7.2. 'stock' = the build with -DUSBD_STOCK_LATCH, the stock behaviour."""

    def hbus_error_then_close(self, rig):
        rig.enter_fixed64()
        rig.hal.error_on_cmd = True
        msg = {"id": 9, "cmd": "connect.sysinfo?get", "data": {}, "timeout": 5}
        rig.send(bridge.hbus_command_frames(msg, 4))
        err = rig.recv(1)
        self.assertEqual(err, [frame(bytes.fromhex("ff 08 ff 01 01 0c"))], "the host does get the error frame")
        with self.assertRaises(Exception):
            bridge.hbus_response_messages(b"".join(err))

    def test_error_frame_recovers_without_replug(self):
        rig = Rig(self)
        rig.start_configured()
        self.hbus_error_then_close(rig)
        rig.until(lambda: rig.hal.connection_count == 3, 10, "the daemon reconnecting to hal by itself")
        rig.until(lambda: rig.gfs.ep_state("ep2out") == "enabled" and rig.gfs.ep_state("ep1in") == "enabled",
                  what="threads restarted")
        self.assertEqual(rig.hal.sources, [6, 6, 6])
        self.assertEqual(len(rig.enter_fixed64()), 2, "a fresh fixed-64 negotiation works on the new connection")
        self.assertIn("hal closed the connection", rig.logtext())

    def test_hal_restart_mid_session_recovers_without_replug(self):
        """TV-FAIL-1, the wedge fix: stock never reconnects; ours does, with no SET_CONFIGURATION from the host."""
        rig = Rig(self)
        rig.start_configured()
        self.assertEqual(len(rig.enter_fixed64()), 2)
        rig.hal.kill_connections()
        rig.until(lambda: rig.hal.connection_count == 3, 10, "a new hal connection")
        rig.until(lambda: rig.gfs.ep_state("ep2out") == "enabled", what="sink restarted")
        self.assertEqual(len(rig.enter_fixed64()), 2)
        self.assertEqual(rig.configure(1), ACK)
        time.sleep(0.3)
        self.assertEqual(rig.hal.connection_count, 3, "and an extra SET_CONFIGURATION(1) on a healthy link adds none")

    def test_hal_down_then_up_recovers_with_backoff(self):
        rig = Rig(self)
        rig.start_configured()
        self.assertEqual(len(rig.enter_fixed64()), 2)
        rig.hal.go_down()
        time.sleep(1.5)
        self.assertIsNone(rig.proc.poll(), "the daemon does not spin or die while hal is down")
        rig.hal.come_up()
        rig.until(lambda: rig.hal.connection_count >= 1 and rig.gfs.ep_state("ep2out") == "enabled", 15,
                  "reconnect after hal returns")
        self.assertEqual(len(rig.enter_fixed64()), 2)

    def test_repeated_set_configuration_recovers_a_dead_link(self):
        """A repeated SET_CONFIGURATION(1) must recover a dead link instead of acknowledging and doing nothing."""
        rig = Rig(self)
        rig.start_configured()
        rig.hal.go_down()
        rig.until(lambda: rig.gfs.ep_state("ep1in") == "disabled", 8, "the dead link's endpoints closed")
        rig.hal.come_up()
        self.assertEqual(rig.configure(1), ACK)
        rig.until(lambda: rig.gfs.ep_state("ep2out") == "enabled", 10, "threads rebuilt")
        self.assertEqual(len(rig.enter_fixed64()), 2)

    def test_stock_latch_does_not_recover_and_a_0_to_1_does(self):
        """The same sequences against the stock behaviour (before the fix): no reconnect, 1->1 does nothing,
        0->1 recovers. This is what the recovery tests above fail on."""
        rig = Rig(self, binary="usbd_stock_latch")
        rig.start_configured()
        self.assertEqual(len(rig.enter_fixed64()), 2)
        rig.hal.kill_connections()
        time.sleep(2.5)
        self.assertEqual(rig.hal.connection_count, 2, "stock: hal restart, no new connection")
        self.assertEqual(rig.configure(1), ACK)
        time.sleep(0.5)
        self.assertEqual(rig.hal.connection_count, 2, "stock: SET_CONFIGURATION 1->1 acks and does nothing")
        self.assertFalse(rig.gfs.host_out(frame(b"\xff\x00\x01\x00")) and rig.gfs.host_in(0.8) is not None,
                         "stock: the pipe stays dead")
        self.assertEqual(rig.configure(0), ACK)
        self.assertEqual(rig.configure(1), ACK)
        rig.until(lambda: rig.hal.connection_count == 3, what="stock recovers on 0->1")

    def test_tv_fail_2_hal_down_at_set_configuration(self):
        rig = Rig(self, hal_up=False)
        with self.assertRaises(OSError):
            with socket.create_connection(("127.0.0.1", rig.hal.port), timeout=0.2):
                pass
        rig.start()
        time.sleep(1.0)
        self.assertIsNone(rig.gfs.device_blob, "hal not up at boot: the gadget does not exist yet (stock order)")
        rig.hal.come_up()
        rig.until(lambda: rig.gfs.device_blob is not None, 8, "descriptor write after hal arrives")
        rig.gfs.host_connect()
        rig.until(lambda: rig.gfs.usermode_setup)
        rig.hal.go_down()
        rig.until(lambda: True)
        result = {}
        t0 = time.time()
        th = threading.Thread(target=lambda: result.update(out=rig.configure(1), at=time.time() - t0))
        th.start()
        time.sleep(2.0)
        self.assertTrue(th.is_alive(), "no ack within 2 s: the status stage waits for hal (spec 4.3)")
        rig.hal.come_up()
        th.join(10)
        self.assertEqual(result["out"], ACK)
        self.assertGreaterEqual(result["at"], 2.0)
        self.assertEqual(rig.hal.sources[-1], 6)
        self.assertIsNone(rig.proc.poll())


class SignalAndRoleTests(unittest.TestCase):
    def test_tv_fail_3_usr1_int_term(self):
        rig = Rig(self)
        rig.start_configured()
        rig.proc.send_signal(signal.SIGUSR1)
        time.sleep(0.3)
        self.assertIsNone(rig.proc.poll(), "USR1: the process lives")
        self.assertEqual(len(rig.enter_fixed64()), 2, "and the ping still works")
        rig.proc.send_signal(signal.SIGINT)
        self.assertEqual(rig.proc.wait(5), 0, "INT: exit 0")
        self.assertEqual(rig.gfs.dev_state, "disabled", "ep0 closed: the gadget is gone")

        rig2 = Rig(self)
        rig2.start_configured()
        rig2.proc.send_signal(signal.SIGTERM)
        self.assertEqual(rig2.proc.wait(5), -signal.SIGTERM, "TERM: killed by the signal (143 from a shell)")

    def test_tv_618_3_role_to_host_exits_and_back_restarts(self):
        rig = Rig(self)
        rig.start_configured()
        t0 = time.time()
        rig.set_role("host")
        self.assertEqual(rig.proc.wait(5), 0, "exit 0 when the role leaves gadget")
        self.assertLess(time.time() - t0, 2.5, "within 2 s, no spin")
        self.assertIn("role is no longer gadget", rig.logtext())
        # the service restarts it when the role returns to gadget
        rig.set_role("gadget")
        rig.gfs.dev_state = "disabled"
        rig.gfs.ep0_open = False
        for ep in rig.gfs.eps.values():
            ep.state = "disabled"
        rig.gfs.device_blob = None
        rig.hal.sources.clear()
        rig.start()
        rig.until(lambda: rig.gfs.device_blob == STOCK_TV_ENUM_1, what="re-enumerating")
        rig.gfs.host_connect()
        rig.until(lambda: rig.gfs.usermode_setup)
        self.assertEqual(rig.gfs.host_control(0x80, 6, 0x0100, 0, 18), data(STOCK_DEVICE))

    def test_tv_618_1_role_starts_host_waits_without_exit_loop(self):
        rig = Rig(self, role="host")
        rig.start()
        time.sleep(1.5)
        self.assertIsNone(rig.proc.poll(), "waiting, not exiting")
        self.assertIsNone(rig.gfs.device_blob)
        rig.set_role("gadget")
        rig.until(lambda: rig.gfs.device_blob is not None, 5, "enumerating after the role flips")
        self.assertEqual(rig.gfs.device_blob, STOCK_TV_ENUM_1)
        self.assertIn("waiting for role gadget", rig.logtext())

    def test_disconnect_event_stops_threads_and_keeps_hal(self):
        rig = Rig(self)
        rig.start_configured()
        rig.gfs.host_disconnect()
        rig.until(lambda: rig.gfs.ep_state("ep1in") == "disabled" and rig.gfs.ep_state("ep2out") == "disabled")
        self.assertEqual(rig.hal.connection_count, 2)
        rig.gfs.host_connect()
        self.assertEqual(rig.configure(1), ACK)
        rig.until(lambda: rig.hal.connection_count == 3)


class LogTests(unittest.TestCase):
    def test_no_per_byte_descriptor_lines_and_valid_levels(self):
        rig = Rig(self, args=("-vv",))
        rig.enumerate()
        rig.gfs.host_control(0x81, 6, 0x2100, 0, 9)
        rig.gfs.host_control(0x81, 6, 0x2200, 0, 33)
        time.sleep(0.2)
        self.assertNotRegex(rig.logtext(), r"^ ?0x[0-9a-f]+ ?$", "no per-byte descriptor lines (spec 4.4)")
        src = open(SRC).read()
        import re
        for m in re.finditer(r"say\((LOG_[A-Z]+)", src):
            self.assertIn(m.group(1), {"LOG_ERR", "LOG_WARNING", "LOG_NOTICE", "LOG_INFO", "LOG_DEBUG"})
        self.assertNotRegex(src, r"say\(\s*(?:[89]|1[0-9])\s*,")


if __name__ == "__main__":
    unittest.main(verbosity=2)
