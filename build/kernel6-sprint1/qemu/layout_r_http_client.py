#!/usr/bin/env python3
"""Host-side HTTP client driving the live mtd2 recovery BusyBox httpd API
inside QEMU Malta (forwarded from guest 192.168.76.1:80 to 127.0.0.1:<port>).

Tests:
  - GET / (HTML page)
  - GET /status (JSON with Layout R partitions & SSH status)
  - Negative guards: /flash/u-boot (403), /flash/mfg (403), wrong-partition uImage
    on /flash/loader (400), SquashFS without SHA-256 on /flash/root (400), uImage
    on /flash/root (400), corrupt-CRC uImage on /flash/stage2 (400)
  - Positive POST /flash/stage2 with real stage-2 uImage + X-Sha256 (200)
  - POST /reboot (200)
  - Or --mode no-keys (blank mtd4): verifies SSH=disabled_no_keys while HTTP works
"""
import argparse
import hashlib
import http.client
import json
import struct
import sys
import time
import zlib


def fake_uimage(name, payload_len=1024):
    """A small, structurally valid uImage that is the wrong image for a slot.

    Used for the wrong-partition guard: the real stage-2 uImage is larger than
    the 960 KiB loader slot, so the size limit would refuse it before the
    partition check could be shown.
    """
    payload = b'\x42' * payload_len
    hdr = struct.pack('>7I4B32s',
                      0x27051956, 0, 0, len(payload), 0x80060000, 0x80060100,
                      zlib.crc32(payload) & 0xFFFFFFFF,
                      5, 5, 2, 0, name.encode()[:31])
    hdr = hdr[:4] + struct.pack('>I', zlib.crc32(hdr) & 0xFFFFFFFF) + hdr[8:]
    return hdr + payload


def req(port, method, path, body=b'', headers=None):
    hdrs = dict(headers or {})
    if body:
        hdrs['Content-Length'] = str(len(body))
    for attempt in range(10):
        try:
            conn = http.client.HTTPConnection('127.0.0.1', port, timeout=60)
            conn.request(method, path, body=body if body else None, headers=hdrs)
            resp = conn.getresponse()
            data = resp.read().decode('utf-8', errors='replace')
            conn.close()
            return resp.status, data
        except Exception as e:
            if attempt == 9:
                raise
            time.sleep(1)
    raise RuntimeError('unreachable')


def expect(cond, msg, detail=''):
    if not cond:
        sys.stderr.write(f"FAIL: {msg} ({detail})\n")
        sys.exit(1)
    print(f"  [ok] {msg}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port', type=int, required=True)
    ap.add_argument('--mode', choices=('full', 'no-keys'), default='full')
    ap.add_argument('--stage2', help='Valid stage-2 uImage to flash via POST /flash/stage2')
    ap.add_argument('--sqfs', help='Sample SquashFS file for negative /flash/root tests')
    ap.add_argument('--no-reboot', action='store_true',
                    help='Skip POST /reboot so caller can pmemsave flash without racing reboot')
    a = ap.parse_args()

    # Wait briefly for httpd + eth0 to finish settling
    time.sleep(1)

    if a.mode == 'no-keys':
        code, body = req(a.port, 'GET', '/status')
        expect(code == 200, 'GET /status (blank mtd4) returns 200', f'{code} {body}')
        d = json.loads(body)
        expect(d.get('ssh') == 'disabled_no_keys' and d.get('ssh_key_source') == 'none',
               'blank mtd4 disables SSH (key-only) while HTTP stays up', body)
        print('RESULT rec_nokeys_http_ok=OK')
        if not a.no_reboot:
            code, body = req(a.port, 'POST', '/reboot')
            expect(code == 200 and '"rebooting"' in body, 'POST /reboot returns 200', f'{code} {body}')
            print('RESULT rec_http_reboot=OK')
        return

    stage2 = open(a.stage2, 'rb').read()
    stage2_sha = hashlib.sha256(stage2).hexdigest()
    sqfs = open(a.sqfs, 'rb').read()

    # 1. GET /
    code, body = req(a.port, 'GET', '/')
    expect(code == 200 and 'Harmony Hub USB Recovery' in body,
           'GET / serves recovery web UI', f'{code}')
    print('RESULT rec_http_page=OK')

    # 2. GET /status
    code, body = req(a.port, 'GET', '/status')
    expect(code == 200, 'GET /status returns 200', f'{code} {body}')
    d = json.loads(body)
    labels = [p['label'] for p in d.get('partitions', [])]
    expect(d.get('layout') == 'layout-r' and d.get('ssh') == 'enabled' and d.get('ssh_key_source') == 'mtd4',
           'GET /status reports layout-r + SSH enabled from mtd4', body)
    expect(labels == ['u-boot', 'loader', 'recovery', 'root', 'data', 'store', 'mfg'],
           f'GET /status lists all 7 Layout R partitions: {labels}', body)
    print('RESULT rec_http_status=OK')

    # 3. Negative pre-write guards. The protected-partition refusals answer before
    # the body is read, so keep those bodies small: a large one races the close.
    small = fake_uimage('Linux-6.18.65-loader')
    code, body = req(a.port, 'POST', '/flash/u-boot', small)
    expect(code == 403, 'POST /flash/u-boot refused (403)', f'{code} {body}')

    code, body = req(a.port, 'POST', '/flash/mfg', small)
    expect(code == 403, 'POST /flash/mfg refused (403)', f'{code} {body}')

    code, body = req(a.port, 'POST', '/flash/loader', fake_uimage('Linux-6.18.65-k6s2'))
    expect(code == 400 and 'wrong partition' in body,
           'POST /flash/loader refuses stage-2 uImage (wrong partition)', f'{code} {body}')

    code, body = req(a.port, 'POST', '/flash/root', sqfs)
    expect(code == 400 and 'SHA-256' in body,
           'POST /flash/root refuses SquashFS without SHA-256', f'{code} {body}')

    code, body = req(a.port, 'POST', '/flash/root', stage2, {'X-Sha256': stage2_sha})
    expect(code == 400 and 'wrong partition' in body,
           'POST /flash/root refuses uImage (wrong partition)', f'{code} {body}')

    corrupt = bytearray(stage2)
    corrupt[100] ^= 0xFF
    code, body = req(a.port, 'POST', '/flash/stage2', bytes(corrupt))
    expect(code == 400 and 'CRC32' in body,
           'POST /flash/stage2 refuses bad-CRC uImage', f'{code} {body}')
    print('RESULT rec_http_guards=OK')

    # 4. Positive POST /flash/stage2
    code, body = req(a.port, 'POST', '/flash/stage2', stage2, {'X-Sha256': stage2_sha})
    expect(code == 200, 'POST /flash/stage2 accepts verified stage-2 uImage', f'{code} {body}')
    fd = json.loads(body)
    expect(fd.get('ok') is True and fd.get('partition') == 'stage2' and len(fd.get('id', '')) == 64,
           f"POST /flash/stage2 published active id={fd.get('id')}", body)
    print('RESULT rec_http_flash_stage2=OK')

    # 5. POST /reboot (optional when caller pmemsaves flash afterward)
    if not a.no_reboot:
        code, body = req(a.port, 'POST', '/reboot')
        expect(code == 200 and '"rebooting"' in body, 'POST /reboot returns 200', f'{code} {body}')
        print('RESULT rec_http_reboot=OK')
    print('RESULT layout_r_rec_api_done=OK')


if __name__ == '__main__':
    main()
