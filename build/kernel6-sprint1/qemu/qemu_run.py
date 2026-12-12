#!/usr/bin/env python3
"""Run QEMU with the serial console on stdio, log it, type timed input, and at the end save a
guest physical memory range (the flash dump loaded with -device loader) through the monitor.

    qemu_run.py --log L --seconds N [--send SEC:TEXT ...] [--expect TEXT] \
                [--pmemsave ADDR:SIZE:FILE] -- qemu-system-mips ...

--send: TEXT ('\\r' for Enter) typed SEC seconds after the start, or SEC seconds after --expect
was seen if SEC starts with '+'. Exits when QEMU exits or after N seconds.
"""
import argparse
import os
import select
import socket
import subprocess
import sys
import tempfile
import time


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--log', required=True)
    ap.add_argument('--seconds', type=float, required=True)
    ap.add_argument('--send', action='append', default=[])
    ap.add_argument('--expect')
    ap.add_argument('--exec-on-expect', help='Run shell command once --expect is seen; fail if non-zero.')
    ap.add_argument('--finish-on', help='Stop at this serial output, saving flash first if requested.')
    ap.add_argument('--pmemsave')
    ap.add_argument('qemu', nargs=argparse.REMAINDER)
    a = ap.parse_args()
    cmd = a.qemu[1:] if a.qemu and a.qemu[0] == '--' else a.qemu
    mon = None
    if a.pmemsave:
        # The output log can be on a macOS Docker bind mount, which cannot host
        # QEMU's UNIX socket. Keep it on the actual Linux filesystem.
        monitor_dir = tempfile.TemporaryDirectory(prefix='k6-qemu-')
        mon = os.path.join(monitor_dir.name, 'monitor.sock')
        cmd += ['-monitor', f'unix:{mon},server,nowait']
    sends = []
    for s in a.send:
        when, text = s.split(':', 1)
        sends.append([when, text.replace('\\r', '\r').replace('\\n', '\n')])
    p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    start = time.time()
    seen_at = None
    finished = False
    exec_proc = None
    exec_rc = 0
    buf = b''
    with open(a.log, 'wb') as log:
        while time.time() - start < a.seconds and p.poll() is None:
            r, _, _ = select.select([p.stdout], [], [], 0.5)
            if r:
                data = os.read(p.stdout.fileno(), 65536)
                if not data:
                    break
                log.write(data)
                log.flush()
                buf = (buf + data)[-65536:]
                if a.expect and seen_at is None and a.expect.encode() in buf:
                    seen_at = time.time()
                    if a.exec_on_expect:
                        exec_proc = subprocess.Popen(a.exec_on_expect, shell=True)
                if a.finish_on and a.finish_on.encode() in buf:
                    finished = True
                    break
            if exec_proc is not None and exec_proc.poll() is not None:
                exec_rc = exec_proc.returncode
                if not a.finish_on:
                    finished = (exec_rc == 0)
                    break
                exec_proc = None
            now = time.time()
            for s in sends:
                when, text = s
                if text is None or (when.startswith('+') and seen_at is None):
                    continue
                due = (seen_at + float(when[1:])) if when.startswith('+') else (start + float(when))
                if now >= due:
                    p.stdin.write(text.encode())
                    p.stdin.flush()
                    s[1] = None
        if mon and p.poll() is None:
            addr, size, out = a.pmemsave.split(':', 2)
            try:
                c = socket.socket(socket.AF_UNIX)
                c.connect(mon)
                c.sendall(f'stop\npmemsave {addr} {size} "{out}"\n'.encode())
                time.sleep(3)
                c.sendall(b'quit\n')
                time.sleep(1)
                c.close()
            except OSError as e:
                print(f'qemu_run: monitor: {e}')
        elif mon:
            print('qemu_run: QEMU already exited, no memory saved')
        elif finished and p.poll() is None:
            p.terminate()
        try:
            p.wait(timeout=10)
        except subprocess.TimeoutExpired:
            p.kill()
        rest = p.stdout.read() or b''
        if rest and buf and not buf.endswith(b'\n'):
            # QEMU's shutdown message would otherwise land on the last guest
            # line, and a line-anchored grep ("^RESULT ...=OK$") would miss it.
            log.write(b'\n')
        log.write(rest)
    if exec_proc is not None:
        if exec_proc.poll() is None:
            exec_proc.terminate()
            try:
                exec_proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                exec_proc.kill()
        exec_rc = exec_proc.returncode
    print(f'qemu_run: {time.time() - start:.0f} s, expect {"seen" if seen_at else "not seen"}')
    if mon:
        monitor_dir.cleanup()
        if not os.path.isfile(a.pmemsave.split(':', 2)[2]):
            return 1
    if exec_rc != 0:
        return exec_rc
    return int(bool((a.expect and seen_at is None) or (a.finish_on and not finished)))


if __name__ == '__main__':
    sys.exit(main())
