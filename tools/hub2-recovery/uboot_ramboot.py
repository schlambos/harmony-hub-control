#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""RAM-boot a uImage through the Harmony Hub's U-Boot console. Never writes flash.

U-Boot 1.1.4 on the hub has no loadb/loady and no Ethernet, so the image goes into RAM
with `mw.l` commands (8 per line), each line checked against U-Boot's echo and resent
on a mismatch. `bootm` then checks the whole image's data CRC before it boots anything.

  uboot_ramboot.py check PORT              read-only: prompt, version, bootargs, flash headers
  uboot_ramboot.py load  PORT [--image F]  check, then copy the image into RAM at 0x81000000
  uboot_ramboot.py boot  PORT [--image F]  load, then `bootm` it (RAM only)

Stdlib only (termios), 115200 8N1, no flow control. Python 3.
"""
import argparse
import fcntl
import glob
import os
import re
import select
import struct
import subprocess
import sys
import termios
import time
import tty
import zlib

PROMPT = b"ar7240> "
WORDS_PER_LINE = 8
DEFAULT_IMAGE = os.path.expanduser("~/Repos/harmony/hub2-flash-backup-2026-12-05/mtd1.bin")
RAM_ADDR = 0x81000000
WAIT_FIRST = 10                 # seconds check() waits for a first answer (--wait changes it)
MAX_WAIT = 1800                 # seconds to wait for contact to come back before giving up


# This hub's U-Boot does not talk at 115200: measured on the board, 115200 gives repeatable
# garbage and 121200 (CH340: 12 MHz / 99 = 121,212) decodes its banner 100% clean.
HUB_BAUD = 121200
IOSSIOSPEED = 0x80085402        # macOS: set a non-standard speed on a serial port
TRANSCRIPT = None               # every byte received from the hub is appended here


def open_port(path, pty=False):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    tty.setraw(fd, termios.TCSANOW)     # never wait for output to drain
    a = termios.tcgetattr(fd)
    a[2] &= ~(termios.PARENB | termios.CSTOPB | termios.CSIZE | getattr(termios, "CRTSCTS", 0))
    a[2] |= termios.CS8 | termios.CLOCAL | termios.CREAD
    a[4] = a[5] = termios.B115200
    a[6][termios.VMIN] = 0
    a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)
    if not pty:                 # a test pty has no baud rate; real hardware must take the speed
        fcntl.ioctl(fd, IOSSIOSPEED, struct.pack("L", HUB_BAUD))
        print("port    : %s at %d baud" % (path, HUB_BAUD))
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def write_all(fd, data):
    view = memoryview(data)
    while view:
        try:
            view = view[os.write(fd, view):]
        except BlockingIOError:
            select.select([], [fd], [], 0.5)


def read_until(fd, marker, timeout):
    buf = b""
    end = time.monotonic() + timeout
    while time.monotonic() < end and not buf.endswith(marker):
        ready, _, _ = select.select([fd], [], [], min(0.05, max(0.0, end - time.monotonic())))
        if ready:
            try:
                got = os.read(fd, 4096)
            except BlockingIOError:
                continue
            buf += got
            if TRANSCRIPT is not None:
                TRANSCRIPT.write(got)
                TRANSCRIPT.flush()
    return buf


SAY = False


def say(msg):
    print("status  : %s" % msg, flush=True)
    if SAY:
        try:
            subprocess.Popen(["say", msg], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except OSError:
            pass


def sync(fd, tries=10, wait=1.0):
    """Get a clean prompt. Ctrl-C makes U-Boot throw away whatever is in its line buffer, so a
    half-received line is never executed; a bare Enter could run it."""
    for _ in range(tries):
        termios.tcflush(fd, termios.TCIFLUSH)
        write_all(fd, b"\x03")
        if read_until(fd, PROMPT, wait).endswith(PROMPT):
            return True
    return False


def read_exact(fd, n, timeout):
    buf = b""
    end = time.monotonic() + timeout
    while time.monotonic() < end and len(buf) < n:
        ready, _, _ = select.select([fd], [], [], min(0.05, max(0.0, end - time.monotonic())))
        if ready:
            try:
                got = os.read(fd, 4096)
            except BlockingIOError:
                continue
            buf += got
            if TRANSCRIPT is not None:
                TRANSCRIPT.write(got)
                TRANSCRIPT.flush()
    return buf


def send_verified(fd, line):
    """Type the line, compare U-Boot's echo byte for byte, and only then press Enter.
    Any mismatch: Ctrl-C (line discarded, nothing executed) and the caller sends it again.
    Returns True only when the line was echoed exactly and the prompt came back clean."""
    raw = line.encode()
    termios.tcflush(fd, termios.TCIFLUSH)
    write_all(fd, raw)
    echo = read_exact(fd, len(raw), 0.4 + len(raw) / 5000.0)
    if echo != raw:
        return False
    write_all(fd, b"\r")
    tail = read_until(fd, PROMPT, 2.0)
    # The hub answers Enter with "\r\r\n" then the prompt. Anything else in between (an error, a
    # usage message, stray noise) means the line did not go through cleanly.
    return tail.endswith(PROMPT) and tail[:-len(PROMPT)].strip(b"\r\n") == b""


def run(fd, line, timeout=5.0):
    termios.tcflush(fd, termios.TCIFLUSH)
    write_all(fd, line.encode() + b"\r")
    out = read_until(fd, PROMPT, timeout)
    return out.decode("latin-1").replace("\r", ""), out.endswith(PROMPT)


def load_image(path):
    d = open(path, "rb").read()
    magic, hcrc, _t, size, load, entry, dcrc = struct.unpack(">IIIIIII", d[:28])
    if magic != 0x27051956:
        sys.exit("%s: not a uImage (magic %08x)" % (path, magic))
    hdr = bytearray(d[:64])
    hdr[4:8] = b"\0\0\0\0"
    if zlib.crc32(bytes(hdr)) != hcrc:
        sys.exit("%s: header CRC mismatch" % path)
    body = d[64:64 + size]
    if len(body) != size or zlib.crc32(body) != dcrc:
        sys.exit("%s: data CRC mismatch" % path)
    name = d[32:64].rstrip(b"\0").decode("latin-1")
    img = d[:64 + size]
    img += b"\0" * (-len(img) % 4)
    print("image   : %s (%r), %d bytes, load %08x entry %08x, CRCs OK" % (path, name, 64 + size, load, entry))
    return img


def check(fd):
    if not sync(fd, 3, 0.5):
        print("prompt  : no answer yet; waiting for contact (TXD -> pad 2, RXD -> pad 4, hub powered from the Mac)", flush=True)
        waited = time.monotonic()
        # A booting hub checks for a key only once ("Hit any key to stop autoboot:  0"), and
        # U-Boot resets its UART just before: send Ctrl-C every 20 ms so one lands in that gap.
        buf = b""
        while not buf.endswith(PROMPT):
            if time.monotonic() - waited > WAIT_FIRST:
                sys.exit("no 'ar7240> ' prompt in %d s. Nothing was sent except Ctrl-C." % WAIT_FIRST)
            write_all(fd, b"\x03")
            buf = (buf + read_until(fd, PROMPT, 0.02))[-256:]
        sync(fd, 3, 0.5)
    say("connected")
    print("prompt  : ar7240> reached", flush=True)
    for cmd in ("version", "printenv bootargs", "md.b 9f010000 40", "md.b 9f100000 40"):
        text, ok = run(fd, cmd)
        print("--- %s%s\n%s" % (cmd, "" if ok else "  (NO PROMPT BACK)", text.strip()))
        if cmd == "printenv bootargs" and "factoryreset" in text:
            sys.exit("bootargs contains 'factoryreset' (Pair button held at power-on?). Not going on.")


def read_words(fd, addr, count):
    """Read `count` 32-bit words back from the hub's RAM with md.l (read-only). None if unreadable."""
    text, ok = run(fd, "md.l %08x %x" % (addr, count), 3.0)
    if not ok:
        return None
    words = []
    for ln in text.splitlines():
        m = re.match(r"^[0-9a-f]{8}:((?: [0-9a-f]{8})+)", ln)
        if m:
            words += [int(x, 16) for x in m.group(1).split()]
    return words[:count] if len(words) >= count else None


def marker_ok(fd, token):
    """Has the hub kept running since the load began? A RAM-only U-Boot variable is set when the
    load starts; a restart wipes it (this U-Boot keeps no environment on flash and nothing here
    ever saves one). True = still there, False = hub restarted, None = could not ask."""
    for _ in range(3):
        text, ok = run(fd, "printenv ldmark", 3.0)
        if ok and ("ldmark=" + token) in text:
            return True
        if ok and "not defined" in text:
            return False
        if ok and "ldmark=" in text:
            return False            # a marker from some other image
        sync(fd, 1, 0.5)
    return None


def wait_contact(fd, i):
    say("lost connection")
    print("load    : waiting at word %d" % i, flush=True)
    waited = time.monotonic()
    while not sync(fd, 1, 0.5):
        if time.monotonic() - waited > MAX_WAIT:
            sys.exit("no contact for %d s at word %d: rerun with --start-word %d" % (MAX_WAIT, i, i))
    say("connected")


def set_marker(fd, token):
    while True:
        if send_verified(fd, "setenv ldmark " + token) and marker_ok(fd, token):
            return
        if not sync(fd, 2, 0.5):
            wait_contact(fd, 0)


def load_ram(fd, img, state):
    words = [struct.unpack(">I", img[i:i + 4])[0] for i in range(0, len(img), 4)]
    token = "%08x" % (zlib.crc32(img) & 0xFFFFFFFF)
    n, i, t0, last = len(words), state["word"], time.monotonic(), -1
    first = i
    need_check = True           # also on a resume: prove the hub has not restarted since
    while i < n:
        if need_check:
            intact = marker_ok(fd, token) if i > 0 else False
            if intact is None:
                wait_contact(fd, i)
                continue
            if not intact:
                if i > 0:
                    say("the hub restarted. starting over")
                i = first = state["word"] = 0
                t0, last = time.monotonic(), -1
                set_marker(fd, token)
            need_check = False
        chunk = words[i:i + WORDS_PER_LINE]
        line = ";".join("mw.l %08x %08x" % (RAM_ADDR + 4 * (i + k), w) for k, w in enumerate(chunk))
        if not send_verified(fd, line):
            # Nothing half-typed can run (Ctrl-C discards it). Get the prompt back, make sure the
            # hub is the same boot as before, then send this line again.
            state["resent"] += 1
            if not sync(fd, 2, 0.5):
                wait_contact(fd, i)
            need_check = True
            continue
        i += len(chunk)
        state["word"] = i
        pct = 100 * i // n
        if pct != last:
            last = pct
            rate = (i - first) / max(time.monotonic() - t0, 1e-9)
            print("load    : %3d%%  word %d/%d  resent %d  eta %ds" % (pct, i, n, state["resent"], (n - i) / rate), flush=True)
            if pct and pct % 25 == 0 and pct < 100:
                say("%d percent" % pct)
    if marker_ok(fd, token) is not True:
        sys.exit("the hub restarted at the very end of the load; run it again")
    print("load    : done, %d lines resent" % state["resent"], flush=True)
    say("load complete")


def boot(fd, delay_seconds=0):
    # No `sleep` in this U-Boot: a memory dump printed before bootm is the delay (about 155
    # lines a second at this baud). It gives time to lift the TXD wire before the kernel runs.
    cmd = "bootm %08x" % RAM_ADDR
    if delay_seconds:
        cmd = "md.b %08x %x;%s" % (RAM_ADDR, delay_seconds * 155 * 16, cmd)
        print("boot    : sent '%s' -- about %d s of memory dump, then bootm" % (cmd, delay_seconds), flush=True)
    write_all(fd, (cmd + "\r").encode())
    if delay_seconds:
        say("Lift the T X D wire off pad 2 now. The kernel starts in %d seconds." % (delay_seconds - 3))
    out = read_until(fd, b"Starting kernel", 90 + delay_seconds)
    out = out[out.rfind(b"## Booting"):] if b"## Booting" in out else out[-600:]
    text = out.decode("latin-1").replace("\r", "")
    print(text.strip())
    if b"Starting kernel" not in out:
        out2 = read_until(fd, PROMPT, 5)
        print(out2.decode("latin-1").replace("\r", "").strip())
        sys.exit("bootm did not start the kernel (see output above). Nothing was written to flash.")
    print("U-Boot handed over to the kernel. No console output is expected (console=none).")


def main():
    global TRANSCRIPT, WORDS_PER_LINE, SAY, WAIT_FIRST
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("mode", choices=("check", "load", "boot", "bootonly"))
    p.add_argument("port")
    p.add_argument("--image", default=DEFAULT_IMAGE)
    p.add_argument("--start-word", type=int, default=0)
    p.add_argument("--words-per-line", type=int, default=WORDS_PER_LINE)
    p.add_argument("--say", action="store_true", help="speak status changes (macOS `say`)")
    p.add_argument("--wait", type=int, default=WAIT_FIRST, help="seconds to wait for first contact")
    p.add_argument("--delay-seconds", type=int, default=0, help="memory-dump delay before bootm")
    p.add_argument("--pty", action="store_true", help="test only: the port is a pty, do not set a baud rate")
    p.add_argument("--transcript", help="append every byte received from the hub to this file")
    a = p.parse_args()
    WORDS_PER_LINE = a.words_per_line
    SAY, WAIT_FIRST = a.say, a.wait
    if a.transcript:
        TRANSCRIPT = open(a.transcript, "ab")
    img = load_image(a.image) if a.mode in ("load", "boot") else None
    state = {"word": a.start_word, "resent": 0}
    while True:
        fd = None
        try:
            port = a.port
            if port == "auto" or not os.path.exists(port):
                found = sorted(glob.glob("/dev/cu.usbserial-*"))
                if not found:
                    raise OSError("no /dev/cu.usbserial-* device")
                port = found[0]
            fd = open_port(port, a.pty)
            if a.mode == "bootonly":        # the image is already in RAM from an earlier `load`
                if not sync(fd):
                    sys.exit("no 'ar7240> ' prompt came back; nothing sent")
                boot(fd, a.delay_seconds)
                return
            check(fd)
            if a.mode == "check":
                return
            load_ram(fd, img, state)
            if a.mode == "boot":
                boot(fd, a.delay_seconds)
            return
        except OSError as e:
            # The USB adapter went away (cable pulled). The hub keeps what is in its RAM as long as
            # it stays powered; reopen the adapter when it is back and carry on from state["word"].
            say("the adapter is unplugged")
            print("port    : %s; waiting for the adapter (progress kept: word %d)" % (e, state["word"]), flush=True)
            if fd is not None:
                try:
                    os.close(fd)
                except OSError:
                    pass
            while not glob.glob("/dev/cu.usbserial-*") and not a.pty:
                time.sleep(0.5)
            time.sleep(1.5)
            a.port = "auto"

if __name__ == "__main__":
    main()
