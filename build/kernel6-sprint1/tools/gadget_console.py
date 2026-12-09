#!/usr/bin/env python3
"""Gate 3 observer (macOS): log the Hub's USB serial gadget console (/dev/cu.usbmodem*) and,
once it answers, send read-only commands. Standard library only.

    gadget_console.py --log out/gate3-console.log [--minutes 12]

Waits for the device node, reopens it if the Hub re-enumerates, logs every byte (with time marks
on the side in <log>.events). Commands are read-only: uname, dmesg, /proc, mount, ps, ls.
"""
import argparse
import glob
import os
import select
import termios
import time

COMMANDS = [
    'uname -a', 'cat /proc/cmdline', 'cat /proc/mtd', 'mount', 'ps', 'dmesg',
    'cat /proc/uptime', 'ls /dev', 'ls /sys/class/net',
]


def open_port(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0                                            # iflag
    attrs[1] = 0                                            # oflag
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL  # cflag
    attrs[3] = 0                                            # lflag
    attrs[4] = attrs[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--log', required=True)
    ap.add_argument('--minutes', type=float, default=12)
    ap.add_argument('--settle', type=float, default=25, help='seconds after the port opens before commands')
    a = ap.parse_args()
    end = time.time() + a.minutes * 60
    log = open(a.log, 'ab')
    ev = open(a.log + '.events', 'a')

    def event(msg):
        line = f"{time.strftime('%H:%M:%S')} {msg}"
        print(line, flush=True)
        ev.write(line + '\n')
        ev.flush()

    fd, opened, pending = None, 0.0, []
    event('waiting for /dev/cu.usbmodem*')
    while time.time() < end:
        if fd is None:
            ports = sorted(glob.glob('/dev/cu.usbmodem*'))
            if not ports:
                time.sleep(0.5)
                continue
            try:
                fd = open_port(ports[0])
            except OSError as e:
                event(f'open {ports[0]} failed: {e}')
                time.sleep(1)
                continue
            opened = time.time()
            pending = list(COMMANDS)
            event(f'opened {ports[0]}')
        r, _, _ = select.select([fd], [], [], 1.0)
        if r:
            try:
                data = os.read(fd, 4096)
            except OSError as e:
                event(f'port gone: {e}')
                os.close(fd)
                fd = None
                continue
            if data:
                log.write(data)
                log.flush()
        if pending and time.time() - opened > a.settle:
            cmd = pending.pop(0) if (time.time() - opened) > a.settle + 1 else None
            if cmd is not None:
                try:
                    os.write(fd, b'\r' + cmd.encode() + b'\r')
                    event(f'sent: {cmd}')
                except OSError as e:
                    event(f'write failed: {e}')
                opened = time.time() - a.settle + 4  # next command in about 5 s
    event('done')


if __name__ == '__main__':
    main()
