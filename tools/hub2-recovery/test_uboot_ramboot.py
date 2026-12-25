#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Test uboot_ramboot.py against a mock U-Boot on a pty. No hardware involved.

  A  one line corrupted on the wire (echo shows it): loader must resend and the CRC must pass
  B  one write silently lost (echo looks fine): bootm must say Bad Data CRC, loader must fail
  C  `check` mode: read-only, no mw command may reach the mock
"""
import os
import select
import struct
import subprocess
import sys
import termios
import threading
import time
import tty
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
LOADER = os.path.join(HERE, "uboot_ramboot.py")
IMG = os.path.expanduser("~/Repos/harmony/hub2-flash-backup-2026-12-05/mtd1.bin")
PROMPT = b"ar7240> "


class MockUBoot(threading.Thread):
    def __init__(self, master, flip_at=None, drop_at=None, deaf_at=None, deaf_seconds=3.0, reboot_at=None):
        super().__init__(daemon=True)
        self.master, self.flip_at, self.drop_at = master, flip_at, drop_at
        self.deaf_at, self.deaf_seconds, self.deaf_until, self.went_deaf = deaf_at, deaf_seconds, 0.0, 0
        self.ram, self.mw_lines, self.mw_cmds = {}, 0, 0
        self.flipped = self.dropped = self.interrupts = self.bad_executed = 0
        self.reboot_at, self.rebooted = reboot_at, 0
        self.env = {}
        self.stop = threading.Event()

    def send(self, s):
        os.write(self.master, s if isinstance(s, bytes) else s.encode())

    def bootm(self, addr):
        def word(a):
            return self.ram.get(a, 0xDEADBEEF)
        hdr = b"".join(struct.pack(">I", word(addr + 4 * i)) for i in range(16))
        magic, hcrc, _t, size, _l, _e, dcrc = struct.unpack(">IIIIIII", hdr[:28])
        out = "## Booting image at %08x ...\r\n   Image Name:   %s\r\n" % (addr, hdr[32:64].rstrip(b"\0").decode("latin-1"))
        if magic != 0x27051956:
            return out + "Bad Magic Number\r\n" + PROMPT.decode()
        h = bytearray(hdr)
        h[4:8] = b"\0\0\0\0"
        if zlib.crc32(bytes(h)) != hcrc:
            return out + "Bad Header Checksum\r\n" + PROMPT.decode()
        body = b"".join(struct.pack(">I", word(addr + 64 + 4 * i)) for i in range((size + 3) // 4))[:size]
        out += "   Verifying Checksum ... "
        if zlib.crc32(body) != dcrc:
            return out + "Bad Data CRC\r\n" + PROMPT.decode()
        return out + "OK\r\n   Uncompressing Kernel Image ... OK\r\n\r\nStarting kernel ...\r\n\r\n"

    def execute(self, line):
        out = ""
        for cmd in line.split(";"):
            t = cmd.split()
            if not t:
                continue
            if t[0] == "version":
                out += "\r\nU-Boot 1.1.4-g4fe3722 (MOCK)\r\n"
            elif t[0] == "printenv" and t[1:] == ["bootargs"]:
                out += "bootargs=console=none init=/sbin/init\r\n"
            elif t[0] == "printenv" and len(t) == 2:
                out += ("%s=%s\r\n" % (t[1], self.env[t[1]])) if t[1] in self.env else ('## Error: "%s" not defined\r\n' % t[1])
            elif t[0] == "setenv" and len(t) == 3:
                self.env[t[1]] = t[2]
            elif t[0] == "md.b":
                out += "".join("%08x: %s\r\n" % (int(t[1], 16) + 16 * i, " ".join(["ff"] * 16)) for i in range(4))
            elif t[0] == "md.l":
                a0, cnt = int(t[1], 16), int(t[2], 16)
                for off in range(0, cnt, 4):
                    k = min(4, cnt - off)
                    out += "%08x:%s    ....\r\n" % (a0 + 4 * off, "".join(" %08x" % self.ram.get(a0 + 4 * (off + j), 0xDEADBEEF) for j in range(k)))
            elif t[0] == "mw.l":
                self.mw_cmds += 1
                if self.drop_at is not None and self.mw_cmds == self.drop_at:
                    self.dropped += 1
                    continue
                self.ram[int(t[1], 16)] = int(t[2], 16)
            elif t[0] == "bootm":
                r = self.bootm(int(t[1], 16))
                if "Starting kernel" in r:
                    return r
                out += r[:-len(PROMPT)] if r.endswith(PROMPT.decode()) else r
            else:
                out += "Unknown command '%s' - try 'help'\r\n" % t[0]
        return out + PROMPT.decode()

    def run(self):
        line = b""
        self.send("\r\n" + PROMPT.decode())
        while not self.stop.is_set():
            ready, _, _ = select.select([self.master], [], [], 0.1)
            if not ready:
                continue
            try:
                chunk = os.read(self.master, 4096)
            except OSError:
                return
            if time.monotonic() < self.deaf_until:      # contact lost: hears nothing, says nothing
                line = b""
                continue
            for b in chunk:
                if b == 3:                              # Ctrl-C: throw the line away, run nothing
                    line = b""
                    self.flip_line = False
                    self.interrupts += 1
                    self.send("<INTERRUPT>\r\n" + PROMPT.decode())
                    continue
                if b != 13:
                    # one character damaged on the wire, once: the hub holds (and echoes) the wrong one
                    if (self.flip_at is not None and not self.flipped and line.startswith(b"mw.l")
                            and self.mw_lines + 1 == self.flip_at and len(line) == 20):
                        b = ord("0") if b != ord("0") else ord("1")
                        self.flipped += 1
                        self.flip_line = True
                    line += bytes([b])
                    self.send(bytes([b]))
                    continue
                text = line.decode("latin-1")
                line = b""
                if text.startswith("mw.l"):
                    if getattr(self, "flip_line", False):
                        self.bad_executed += 1          # a damaged line must never reach Enter
                    self.mw_lines += 1
                    if self.reboot_at is not None and self.mw_lines == self.reboot_at and not self.rebooted:
                        self.rebooted += 1              # power cycle: RAM gone, silent while it restarts
                        self.ram.clear()
                        self.env.clear()
                        self.deaf_until = time.monotonic() + 2.0
                        continue
                    if self.deaf_at is not None and self.mw_lines == self.deaf_at and not self.went_deaf:
                        self.went_deaf += 1
                        self.deaf_until = time.monotonic() + self.deaf_seconds
                        continue                        # the Enter and everything after it is lost
                self.flip_line = False
                self.send("\r\r\n")          # what the real hub sends after Enter
                self.send(self.execute(text))


def scenario(mode, **kw):
    master, slave = os.openpty()
    tty.setraw(slave, termios.TCSANOW)  # no tty echo: the mock must not hear its own output
    mock = MockUBoot(master, **kw)
    mock.start()
    try:
        p = subprocess.run([sys.executable, "-I", LOADER, mode, os.ttyname(slave), "--pty", "--image", IMG],
                           capture_output=True, text=True, timeout=600)
    finally:
        mock.stop.set()
        mock.join(2)
        os.close(slave)
        os.close(master)
    return p, mock


def check(name, cond, detail=""):
    print("%-4s %s %s" % ("PASS" if cond else "FAIL", name, detail))
    return cond


ok = True
p, m = scenario("boot", flip_at=1000)
ok &= check("A one character damaged on the wire", m.flipped == 1)
ok &= check("A damaged line was never executed", m.bad_executed == 0 and m.interrupts >= 1, "interrupts=%d" % m.interrupts)
ok &= check("A loader resent it and booted", p.returncode == 0 and "Starting kernel" in p.stdout and "1 lines resent" in p.stdout, "rc=%d" % p.returncode)
p, m = scenario("boot", deaf_at=3000, deaf_seconds=4.0)
ok &= check("D contact lost for 4 s mid-load", m.went_deaf == 1)
ok &= check("D loader waited, resumed and booted", p.returncode == 0 and "lost connection" in p.stdout and "Starting kernel" in p.stdout, "rc=%d" % p.returncode)
p, m = scenario("boot", reboot_at=2500)
ok &= check("E hub power-cycled mid-load", m.rebooted == 1)
ok &= check("E loader noticed, started over and booted", p.returncode == 0 and "starting over" in p.stdout and "Starting kernel" in p.stdout, "rc=%d" % p.returncode)
p, m = scenario("boot", drop_at=5000)
ok &= check("B one write dropped", m.dropped == 1)
ok &= check("B Bad Data CRC and non-zero exit", p.returncode != 0 and "Bad Data CRC" in p.stdout, "rc=%d" % p.returncode)
p, m = scenario("check")
ok &= check("C check mode sent no mw", p.returncode == 0 and m.mw_cmds == 0 and "ar7240> reached" in p.stdout)
print("\nALL PASS" if ok else "\nFAILURES")
sys.exit(0 if ok else 1)
