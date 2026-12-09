#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Listen-only capture of the hub's UART (J2 pad 4 -> adapter RXD). Sends nothing, so it can't
stop U-Boot or type into a shell; only the adapter's RXD wire (and the shared ground from
powering the hub off the same Mac) is needed.

  uart_listen.py [PORT|auto] [--seconds N] [--out FILE] [--say]

--say speaks "connected" when clean text from the hub arrives (a known U-Boot/kernel marker or
a run of printable characters) and "lost connection" after --quiet seconds (default 30, longer
than one restart cycle) without clean text; also when the adapter is unplugged or back.

Prints what arrives (non-printable bytes escaped) and appends the raw bytes to FILE.
"""
import argparse
import glob
import os
import select
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import uboot_ramboot as ub  # noqa: E402  (open_port: 121200 baud, raw, no flow control)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("port", nargs="?", default="auto")
    p.add_argument("--seconds", type=int, default=120)
    p.add_argument("--out", default="uart-listen.raw")
    p.add_argument("--say", action="store_true")
    p.add_argument("--quiet", type=int, default=30)
    a = p.parse_args()
    ub.SAY = a.say
    end = time.monotonic() + a.seconds
    markers = (b"U-Boot", b"ar7240", b"autoboot", b"Booting image", b"Starting kernel", b"Linux version",
               b"Kernel panic", b"Uncompressing", b"DRAM")
    clean, last_clean, window, fd = False, 0.0, b"", None
    with open(a.out, "ab") as raw:
        while time.monotonic() < end:
            if fd is None:
                found = sorted(glob.glob("/dev/cu.usbserial-*")) if a.port == "auto" else [a.port]
                if not found or not os.path.exists(found[0]):
                    time.sleep(0.5)
                    continue
                try:
                    fd = ub.open_port(found[0])
                    ub.say("adapter ready")
                except OSError:
                    time.sleep(0.5)
                    continue
            try:
                r, _, _ = select.select([fd], [], [], 0.5)
                got = os.read(fd, 4096) if r else b""
            except BlockingIOError:
                got = b""
            except OSError:
                os.close(fd)
                fd, clean = None, False
                ub.say("the adapter is unplugged")
                continue
            now = time.monotonic()
            if got:
                raw.write(got)
                raw.flush()
                sys.stdout.write(got.decode("latin-1").replace("\r", ""))
                sys.stdout.flush()
                window = (window + got)[-512:]
                printable = sum(32 <= c < 127 or c in (9, 10, 13) for c in window[-64:])
                if any(m in window for m in markers) or (len(window) >= 64 and printable >= 60):
                    last_clean = now
                    if not clean:
                        clean = True
                        ub.say("connected")
            if clean and now - last_clean > a.quiet:
                clean = False
                ub.say("lost connection")


if __name__ == "__main__":
    main()
