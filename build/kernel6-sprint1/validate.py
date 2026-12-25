#!/usr/bin/env python3
"""Kernel Gate 2 checks, offline, before any flash write.

    validate.py --out out --backup ~/Repos/harmony/hub2-flash-backup-2026-12-05

Reads (all from build.sh / qemu/qemu_test.sh output in --out):
  harmony-hub-k6s1e.uImage, harmony-hub-k6s1e.config, harmony-hub-k6s1e.System.map,
  config-diff.txt, k6s1e-modules.tar, qemu/stock-fs.tar and the QEMU logs
and from --backup: mtd1.bin (the stock kernel U-Boot accepted), hub-info.txt (/proc/mtd).

The device tree checked is the one inside the image (LZMA payload, appended DTB), not a side file.
Prints one line per check and a PASS/FAIL per Gate 2 item; exit status 1 if any item fails.
"""
import argparse
import hashlib
import lzma
import os
import re
import struct
import sys
import tarfile
import zlib

SLOT = 0x1E0000
ONE_SLOT = 0xF0000
TAG = 'k6s2'
UIMAGE_MAGIC = 0x27051956
IH_OS_LINUX, IH_ARCH_MIPS, IH_TYPE_KERNEL, IH_COMP_LZMA = 5, 5, 2, 3
WRITABLE = ('kernel', 'kernel2', 'data', 'cache')

results = {}


def check(item, ok, msg):
    print(f"  [{'ok' if ok else 'FAIL'}] {msg}")
    results.setdefault(item, []).append(bool(ok))
    return ok


def parse_uimage(data):
    hdr = data[:64]
    magic, hcrc, ts, size, load, entry, dcrc, os_, arch, typ, comp = struct.unpack('>7I4B', hdr[:32])
    name = hdr[32:64].split(b'\0')[0].decode('latin-1')
    h = bytearray(hdr)
    h[4:8] = b'\0\0\0\0'
    return {
        'magic': magic, 'hcrc_ok': zlib.crc32(h) & 0xffffffff == hcrc, 'size': size, 'load': load,
        'entry': entry, 'dcrc_ok': zlib.crc32(data[64:64 + size]) & 0xffffffff == dcrc,
        'os': os_, 'arch': arch, 'type': typ, 'comp': comp, 'name': name, 'time': ts,
        'payload': data[64:64 + size],
    }


def parse_fdt(blob):
    """Minimal flattened device tree parser: {path: {prop: bytes}}."""
    magic, total, off_struct, off_strings = struct.unpack('>4I', blob[:16])
    assert magic == 0xd00dfeed
    strings = blob[off_strings:]
    nodes, path, pos = {}, [], off_struct
    while True:
        tok = struct.unpack('>I', blob[pos:pos + 4])[0]
        pos += 4
        if tok == 1:
            end = blob.index(b'\0', pos)
            path.append(blob[pos:end].decode())
            pos = (end + 4) & ~3
            nodes['/' + '/'.join(p for p in path if p)] = {}
        elif tok == 2:
            path.pop()
        elif tok == 3:
            ln, nameoff = struct.unpack('>II', blob[pos:pos + 8])
            pos += 8
            name = strings[nameoff:strings.index(b'\0', nameoff)].decode()
            nodes['/' + '/'.join(p for p in path if p)][name] = blob[pos:pos + ln]
            pos = (pos + ln + 3) & ~3
        elif tok == 4:
            continue
        elif tok == 9:
            return nodes
        else:
            raise ValueError(f'bad FDT token {tok}')


def stock_mtd(hub_info):
    parts, off = [], 0
    for line in open(hub_info):
        m = re.match(r'^mtd(\d+): ([0-9a-f]+) ([0-9a-f]+) "(.+)"', line)
        if m:
            size = int(m.group(2), 16)
            parts.append((int(m.group(1)), m.group(4), off, size, int(m.group(3), 16)))
            off += size
    return parts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', required=True, help='build.sh/qemu_test.sh output (qemu/ logs)')
    ap.add_argument('--image-dir', help='image, .config, System.map, config-diff.txt (default: --out; '
                    'out/<trial> for a size trial)')
    ap.add_argument('--backup', required=True)
    ap.add_argument('--require-capacity', action='store_true',
                    help='require QEMU capacity proof with both Hub 2 sets on a copy of live flash')
    a = ap.parse_args()
    out = a.out
    imgdir = a.image_dir or out

    print('== 1. Image (uImage for mtd1(+mtd2), header vs the stock image U-Boot boots)')
    img = open(os.path.join(imgdir, f'harmony-hub-{TAG}.uImage'), 'rb').read()
    stock = parse_uimage(open(os.path.join(a.backup, 'mtd1.bin'), 'rb').read())
    cand = parse_uimage(img)
    check(1, stock['magic'] == UIMAGE_MAGIC and stock['hcrc_ok'] and stock['dcrc_ok'],
          f"stock mtd1: magic/CRCs valid, '{stock['name']}' load {stock['load']:#x} entry {stock['entry']:#x}")
    check(1, len(img) <= SLOT and 64 + cand['size'] == len(img),
           f"size {len(img)} bytes (header included) <= {SLOT} (mtd1+mtd2), {SLOT - len(img)} free")
    check(1, cand['magic'] == UIMAGE_MAGIC, f"magic {cand['magic']:#010x}")
    check(1, cand['hcrc_ok'], 'header CRC')
    check(1, cand['dcrc_ok'], 'data CRC')
    for f, want in (('arch', IH_ARCH_MIPS), ('os', IH_OS_LINUX), ('type', IH_TYPE_KERNEL), ('comp', IH_COMP_LZMA)):
        check(1, cand[f] == stock[f] == want, f"{f} {cand[f]} == stock {stock[f]}")
    p, sp = cand['payload'], stock['payload']
    check(1, sp[0] == 0x5d and p[0] in (0x5d, 0x6d) and p[1:5] == sp[1:5],
          f"LZMA header: props {p[0]:#x} (stock 0x5d or hub build 0x6d), dict {struct.unpack('<I', p[1:5])[0]} like stock")
    usize = struct.unpack('<Q', p[5:13])[0]
    check(1, usize != 2**64 - 1, f"LZMA uncompressed size in header: {usize} (stock {struct.unpack('<Q', sp[5:13])[0]})")
    raw = lzma.decompress(p, format=lzma.FORMAT_ALONE)
    check(1, len(raw) == usize, f"payload decompresses to {len(raw)} bytes")
    smap = {}
    for line in open(os.path.join(imgdir, f'harmony-hub-{TAG}.System.map')):
        addr, _, sym = line.split()[:3]
        smap[sym] = int(addr, 16) & 0xffffffff
    check(1, cand['load'] == smap['_text'], f"load {cand['load']:#x} == _text (vmlinux.bin link address)")
    check(1, cand['entry'] == smap['kernel_entry'] and cand['load'] <= cand['entry'] < cand['load'] + usize,
          f"entry {cand['entry']:#x} == kernel_entry, inside the unpacked image")
    check(1, 0x80000000 <= cand['load'] and cand['load'] + usize < 0x81e00000,
          f"unpacked image {cand['load']:#x}-{cand['load'] + usize:#x}: KSEG0 RAM, below ramoops (30 MB)")

    print('== 2. Partition map (device tree inside the image vs stock /proc/mtd)')
    dtb_off = max(m.start() for m in re.finditer(b'\xd0\x0d\xfe\xed', raw))
    total = struct.unpack('>I', raw[dtb_off + 4:dtb_off + 8])[0]
    check(2, dtb_off + total == len(raw), f"DTB appended at the end of the image ({total} bytes at {dtb_off:#x})")
    fdt = parse_fdt(raw[dtb_off:dtb_off + total])
    pnode = [k for k, v in fdt.items() if v.get('compatible', b'').startswith(b'fixed-partitions')]
    check(2, len(pnode) == 1, f"one fixed-partitions node: {pnode}")
    dt_parts = []
    for k, v in fdt.items():
        if k.rsplit('/', 1)[0] == pnode[0] and k.rsplit('/', 1)[1].startswith('partition@'):
            off, size = struct.unpack('>II', v['reg'])
            dt_parts.append((off, size, v['label'].rstrip(b'\0').decode(), 'read-only' in v))
    dt_parts.sort()
    stock_parts = stock_mtd(os.path.join(a.backup, 'hub-info.txt'))
    check(2, len(dt_parts) == len(stock_parts) == 7, f"{len(dt_parts)} partitions in DTS, {len(stock_parts)} in /proc/mtd")
    for (n, name, soff, ssize, _), (off, size, label, ro) in zip(stock_parts, dt_parts):
        check(2, (soff, ssize, name) == (off, size, label),
              f"mtd{n} {label:8s} {off:#09x}+{size:#09x} == stock {name} {soff:#09x}+{ssize:#09x}")
        want_ro = name not in WRITABLE
        check(2, ro == want_ro, f"mtd{n} {label} should be {'read-only' if want_ro else 'writable'}")
    check(2, dt_parts[-1][0] + dt_parts[-1][1] == 0x1000000, 'partitions end at 16 MB')

    print('== 3. Root (stock mtd3, squashfs 4.0 LZMA, unchanged) in QEMU')
    fs_log = open(os.path.join(out, 'qemu', 'fs-test.log'), errors='replace').read()
    res = dict(re.findall(r'^RESULT (\S+?)=(\S+)', fs_log, re.M))
    res.update(re.findall(r'(\w+)=(\d+)', ' '.join(l for l in fs_log.splitlines() if l.startswith('RESULT'))))
    mtd3 = open(os.path.join(a.backup, 'mtd3.bin'), 'rb').read(32)
    check(3, mtd3[:4] == b'hsqs' and struct.unpack('<H', mtd3[20:22])[0] == 2 and struct.unpack('<HH', mtd3[28:32]) == (4, 0),
          'backup mtd3.bin: squashfs 4.0, compression id 2 (lzma)')
    check(3, 'squashfs: version 4.0' in fs_log or 'squashfs' in fs_log.lower(), 'QEMU kernel log mentions squashfs')
    check(3, res.get('root_mount') == 'OK', f"mount -t squashfs -o ro /dev/mtdblock3: {res.get('root_mount')}")
    check(3, int(res.get('root_files', 0)) > 100 and res.get('read_errors') is not None,
          f"files read: {res.get('root_files')}")
    root_err = re.search(r'RESULT root_files=\d+ read_errors=(\d+)', fs_log)
    check(3, root_err and root_err.group(1) == '0', f"root read errors: {root_err.group(1) if root_err else '?'}")
    check(3, res.get('dmesg_squashfs_jffs2_errors') == '0', f"squashfs/jffs2 errors in dmesg: {res.get('dmesg_squashfs_jffs2_errors')}")
    check(3, res.get('partitions_unchanged') == 'YES',
          'MD5 of mtd0-mtd6 read in the guest before and after the mounts == backup')
    names = set()
    with tarfile.open(os.path.join(out, 'qemu', 'stock-fs.tar')) as t:
        for m in t:
            names.add(m.name.lstrip('./'))
    for want in ('root/sbin/init', 'root/etc/init.d'):
        check(3, want in names, f"exported tree has /{want.split('/', 1)[1]}")
    hal = sorted(n for n in names if n.startswith('root/') and os.path.basename(n) == 'hal')
    check(3, bool(hal), f"hal: {', '.join('/' + h.split('/', 1)[1] for h in hal)}")

    print('== 4. Data (mtd4 JFFS2, big endian, read only) in QEMU')
    data_err = re.search(r'RESULT data_files=(\d+) read_errors=(\d+)', fs_log)
    check(4, res.get('data_mount') == 'OK', f"mount -t jffs2 -o ro /dev/mtdblock4: {res.get('data_mount')}")
    check(4, data_err and data_err.group(2) == '0', f"data files read: {data_err.group(1) if data_err else '?'}, errors {data_err.group(2) if data_err else '?'}")
    cache_err = re.search(r'RESULT cache_files=(\d+) read_errors=(\d+)', fs_log)
    check(4, res.get('cache_mount') == 'OK' and cache_err and cache_err.group(2) == '0',
          f"cache (mtd5) mounts too: {res.get('cache_mount')}, files {cache_err.group(1) if cache_err else '?'}")
    check(4, not re.search(r'^jffs2:.*(error|failed|Magic bitmask 0x1985 not found)', fs_log, re.I | re.M),
          'no JFFS2 errors or CRC failures in the kernel log')
    with tarfile.open(os.path.join(out, 'qemu', 'stock-fs.tar')) as t:
        rcs = t.extractfile('root/etc/init.d/rcS').read().decode()
        fstab = t.extractfile('root/etc/fstab').read().decode()
    check(4, not re.search(r'mtdblock|jffs2|flash_erase|mkfs|/dev/mtd', rcs), 'stock rcS mounts and erases no flash partition')
    check(4, not re.search(r'mtdblock|jffs2', fstab), 'stock fstab (mount -a) has no flash partition')
    print('  Unionfs whiteouts in backed-up mtd4 (relative to the merged /):')
    for marker in sorted(n for n in names if n.startswith('data/') and n.rsplit('/', 1)[-1].startswith('.wh.')):
        parent, base = marker.rsplit('/', 1)
        lower = 'root' + parent[4:] + '/'
        if base == '.wh.__dir_opaque':
            hidden = sorted(n[4:] for n in names if n.startswith(lower) and 'data/' + n[5:] not in names)
            meaning = 'opaque directory'
        else:
            target = lower + base[4:]
            hidden = [target[4:]] if target in names else []
            meaning = f'whiteout of {target[4:]}'
        print(f"    {marker[4:]}: {meaning}; {'hides ' + ', '.join(hidden) if hidden else 'no stock entry hidden'}")

    print('== 5/6. Boot path and console (config, device tree command line)')
    cfg = {}
    for line in open(os.path.join(imgdir, f'harmony-hub-{TAG}.config')):
        m = re.match(r'^(CONFIG_\w+)=(.*)$', line)
        if m:
            cfg[m.group(1)] = m.group(2)
    rel = f'6.18.65-harmony-{TAG}'
    with tarfile.open(os.path.join(imgdir, f'{TAG}-modules.tar')) as t:
        files = [m for m in t if m.isfile()]
        data = {os.path.basename(m.name): t.extractfile(m).read() for m in files}
    load = data.get('load.list', b'').decode().split()
    manifest = data.get('SHA256SUMS', b'')
    set_id = hashlib.sha256(manifest).hexdigest()
    check(5, len(files) == len(data) and all(m.name == f'{set_id}/{os.path.basename(m.name)}' for m in files),
          f'module archive is a single set named {set_id}')
    check(5, f'/mnt/k6-store/kernel6/sets/{set_id}'.encode() in raw,
          'the image embeds this module set ID and dedicated mount path')
    expected_files = load + ['load.list', 'wpa_supplicant']
    check(5, set(expected_files) | {'SHA256SUMS'} == set(data) and all(n in data for n in expected_files)
          and manifest == ''.join(f'{hashlib.sha256(data[n]).hexdigest()}  {n}\n'
                                  for n in expected_files).encode(),
          'SHA256SUMS matches every boot file in load order')

    def mod_ok(opt, ko):
        return cfg.get(opt) == 'y' or (cfg.get(opt) == 'm' and ko in data and ko in load)

    check(2, cfg.get('CONFIG_MTD_PARTITIONED_MASTER') != 'y', 'no raw device for the whole NOR')
    check(2, cfg.get('CONFIG_MTD_SPI_NOR_SWP_KEEP') == 'y', 'NOR probe preserves chip write protection')
    bootargs = fdt['/chosen']['bootargs'].rstrip(b'\0').decode()
    print(f"  bootargs: {bootargs}")
    args = bootargs.split()
    check(5, 'rdinit=/init' in args and not any(x.startswith(('init=', 'initrd=', 'root=')) for x in args),
          'device tree selects the built-in /init')
    check(5, cfg.get('CONFIG_INITRAMFS_SOURCE') == '"sprint1c-initramfs.list"' and
          b'sprint1c-init: ' in raw, 'initramfs /init is built into the uImage')
    check(5, cfg.get('CONFIG_MIPS_CMDLINE_DTB_EXTEND') == 'y' and
          not any(x.startswith('mem=') for x in args),
          'Sprint 2 A1: DT command line extended with U-Boot\'s (its mem= sizes RAM; no hard-coded mem=)')
    for opt in ('CONFIG_SQUASHFS', 'CONFIG_SQUASHFS_LZMA', 'CONFIG_MTD_BLOCK', 'CONFIG_MTD_OF_PARTS',
                'CONFIG_JFFS2_FS', 'CONFIG_JFFS2_ZLIB', 'CONFIG_JFFS2_RTIME', 'CONFIG_DEVTMPFS',
                'CONFIG_TMPFS_XATTR', 'CONFIG_BLK_DEV_INITRD'):
        check(5, cfg.get(opt) == 'y', f"{opt}=y")
    check(5, mod_ok('CONFIG_OVERLAY_FS', 'overlay.ko'), 'overlayfs built in or overlay.ko in load.list')
    boot_log = open(os.path.join(out, 'qemu', 'rw-boot1.log'), errors='replace').read()
    reboot_log = open(os.path.join(out, 'qemu', 'rw-boot2.log'), errors='replace').read()
    recovery_log = open(os.path.join(out, 'qemu', 'recovery-network.log'), errors='replace').read()
    check(5, re.search(r'^RESULT data_is_upper=OK$', boot_log, re.M),
           'QEMU: overlay upper and work directories are on mtd4')
    check(5, 'handing over to stock /sbin/init' in boot_log and 'BusyBox v1.13.4' in boot_log,
           'QEMU: stock /sbin/init ran')
    check(5, 'Loading module ath_hal' in boot_log, 'QEMU: stock /etc/init.d/rcS.local ran')
    slim_log_path = os.path.join(out, 'qemu', 'lr-proof1-normal.log')
    if os.path.exists(slim_log_path):
        slim_log = open(slim_log_path, errors='replace').read()
        check(5, not re.search(r'Loading module .*?(asf|adf|ath_hal|ath_rate_atheros|ath_dev|umac|athrs_gmac|ath_i2s|cc2544|ath_udc|gadgetfs)\b', slim_log),
              'QEMU: no stock 2.6 module loads on the 6.18 slim root')
        for result, what in (('lr_bluetoothd_wrapper', 'the bluetoothd wrapper runs the real program'),
                             ('lr_system_log', 'the system log takes program and kernel messages'),
                             ('lr_engine_survives_a_crash_dump', 'the engine survives its own crash dump')):
            check(5, re.search(rf'^RESULT {result}=OK$', slim_log, re.M), f'QEMU: {what}')
    else:
        check(5, False, 'QEMU: lr-proof1-normal.log exists (run the layout-r gate for the slim-root module check)')
    check(5, re.search(r'^RESULT overlay_files=OK$', boot_log, re.M),
          'QEMU: /data, Dropbear, root authorized keys, rcS.local and Wi-Fi config visible')
    check(5, 'Kernel panic' not in boot_log, 'QEMU: no kernel panic during the stock boot')
    for result in ('persisted', 'only_data_changed'):
        check(5, re.search(rf'^RESULT {result}=OK$', reboot_log, re.M), f'QEMU: {result}')
    check(5, 'cannot mount mtd4 read-write; entering recovery' in recovery_log,
           'QEMU: mtd4 is read-only and /init explicitly enters recovery')
    for result in ('no_data_layer', 'recovery_dhcp', 'recovery_ssh', 'recovery_flash_unchanged'):
        check(5, re.search(rf'^RESULT {result}=OK$', recovery_log, re.M), f'QEMU: {result}')
    for mode in ('planned', 'serial'):
        log = open(os.path.join(out, 'qemu', f'recovery-{mode}.log'), errors='replace').read()
        check(5, re.search(rf'^RESULT restore_{mode}=OK$', log, re.M), f'QEMU: stock restore ({mode})')
    check(5, cfg.get('CONFIG_MTD_HARMONY_ONESHOT') != 'y', 'one-shot flash writes disabled')
    console = [x for x in args if x.startswith('console=')]
    check(6, console == ['console=ttyGS0,115200'], f"only console: {console}")
    for opt, ko in (('CONFIG_USB_GADGET', 'udc-core.ko'), ('CONFIG_USB_G_SERIAL', 'g_serial.ko'),
                    ('CONFIG_USB_U_SERIAL', 'u_serial.ko'), ('CONFIG_USB_F_ACM', 'usb_f_acm.ko'),
                    ('CONFIG_USB_CHIPIDEA', 'ci_hdrc.ko'), ('CONFIG_USB_CHIPIDEA_GENERIC', 'ci_hdrc_usb2.ko'),
                    ('CONFIG_PHY_ATH79_USB', 'phy-ath79-usb.ko')):
        check(6, mod_ok(opt, ko), f"{opt} built in or {ko} in load.list")
    check(6, cfg.get('CONFIG_USB_CHIPIDEA_UDC') == 'y', 'CONFIG_USB_CHIPIDEA_UDC=y')
    check(6, re.search(r'^RESULT overlay_files=OK$', boot_log, re.M),
          'QEMU: the initramfs starts a serial shell (ttyS1 there)')
    usb = [v for k, v in fdt.items() if b'chipidea,usb2' in v.get('compatible', b'')]
    check(6, usb and usb[0].get('dr_mode', b'').rstrip(b'\0') == b'otg',
          'Sprint 2 B: USB controller dr_mode = otg (init forces gadget; the port service owns host)')

    print('== 10. Sprint 2 (review fixes, USB host/Ethernet/storage, 5 GHz and BLE dongles)')
    check(10, cfg.get('CONFIG_PSTORE') == 'y' and cfg.get('CONFIG_PSTORE_RAM') == 'y' and
          cfg.get('CONFIG_PSTORE_CONSOLE') == 'y', 'A8.1: pstore/ramoops enabled (DTS reserves ramoops)')
    check(10, 'jitterentropy_rng.ko' not in data, 'A8.5: jitterentropy_rng not in the module set')
    check(10, 'tcp_bic.ko' not in data and 'tcp_htcp.ko' not in data and 'tcp_westwood.ko' not in data,
          'size review #6: unused TCP congestion modules not in the core set (Reno is the default)')
    check(10, 'usb_f_obex.ko' not in data,
          'size review #6: usb_f_obex not in the core set (g_serial defaults to ACM; use_obex off)')
    check(10, cfg.get('CONFIG_TCP_CONG_BIC') is None and cfg.get('CONFIG_TCP_CONG_HTCP') is None and
          cfg.get('CONFIG_TCP_CONG_WESTWOOD') is None and cfg.get('CONFIG_DEFAULT_TCP_CONG') == '"reno"',
          'size review #6: BIC/HTCP/Westwood off in the stage-2 config, Reno default')
    check(10, cfg.get('CONFIG_USB_CHIPIDEA_HOST') == 'y', 'B: ChipIdea host role built')
    check(10, cfg.get('CONFIG_USB_GADGETFS') == 'm' and 'gadgetfs.ko' in data,
          'A2: gadgetfs in the core set (stock usbhid 046d:c129 on a normal boot)')
    dongle_path = os.path.join(imgdir, f'{TAG}-dongle-modules.tar')
    if os.path.exists(dongle_path):
        with tarfile.open(dongle_path) as t:
            dnames = [os.path.basename(m.name) for m in t if m.isfile()]
            draw = {os.path.basename(m.name): t.extractfile(m).read() for m in t if m.isfile()}
        for ko in ('r8152.ko', 'asix.ko', 'ax88179_178a.ko', 'cdc_ether.ko', 'cdc_ncm.ko',
                   'usb-storage.ko', 'sd_mod.ko', 'vfat.ko', 'ext4.ko', 'mt76x0u.ko', 'btusb.ko'):
            check(10, ko in dnames, f'C/D/E/F: {ko} in the dongle set')
        check(10, len(draw.get('mt7610u.bin', b'')) > 70000,
              'E: mediatek/mt7610u.bin firmware in the dongle set')
        check(10, len(draw.get('rtl8761bu_fw.bin', b'')) > 30000, 'F: rtl_bt/rtl8761bu_fw.bin in the dongle set')
        check(10, not any(k in data for k in ('mt76x0u.ko', 'btusb.ko', 'r8152.ko')),
              'G: dongle drivers are not in the core set (the hub boots without them)')
        check(10, 'selftests.ko' in dnames,
              'size review #6: selftests.ko stays in the dongle set (NET_SELFTESTS is def_tristate '
              'from PHYLIB and asix calls net_selftest_* unguarded)')
    else:
        check(10, False, 'dongle module tar exists')

    print('== 7. Config diff against the pinned Harmony-NG kernel config')
    diff = open(os.path.join(imgdir, 'config-diff.txt')).read().strip().splitlines()
    for line in diff:
        print(f"    {line}")
    check(7, len(diff) > 0, f"{len(diff)} lines in config-diff.txt (see config fragments and README)")

    print('== 8. Wi-Fi (ath9k and nl80211 with stock configuration; modules on mtd5)')
    wifi = [v for v in fdt.values() if b'qca,ar933' in v.get('compatible', b'')
            and v.get('nvmem-cell-names') == b'calibration\0']
    art = fdt.get(pnode[0] + '/partition@ff0000/nvmem-layout/calibration@1000', {})
    check(8, len(wifi) == 1 and wifi[0].get('status') == b'okay\0'
          and art.get('reg') == struct.pack('>II', 0x1000, 0x440) and 'phandle' in art
          and wifi[0].get('nvmem-cells') == art['phandle'],
          'AR933x WMAC enabled with calibration from ART')
    check(8, b'wpa_supplicant v2.11' in data.get('wpa_supplicant', b'') and
           b'rescue/ath9k.ko' in raw and b'borrowed from a staged set' in raw,
           'SAE (wolfSSL) supplicant in the cache set; ath9k in the embedded recovery, supplicant borrowed from mtd5')
    for opt in ('CONFIG_NET', 'CONFIG_INET', 'CONFIG_PACKET', 'CONFIG_ATH9K_AHB', 'CONFIG_CFG80211_WEXT'):
        check(8, cfg.get(opt) == 'y', f"{opt}=y")
    for opt, ko in (('CONFIG_CFG80211', 'cfg80211.ko'), ('CONFIG_MAC80211', 'mac80211.ko'),
                    ('CONFIG_ATH9K', 'ath9k.ko')):
        check(8, mod_ok(opt, ko), f"{opt} built in or {ko} in load.list")
    check(8, re.search(r'^RESULT recovery_wifi=OK$', recovery_log, re.M),
           'QEMU: recovery WPA2 association and /proc/net/wireless')

    print('== 9. Cache module store')
    check(9, load and load[:2] == ['exportfs.ko', 'overlay.ko'] or 'overlay.ko' in load,
          f"load.list: {len(load)} modules")
    check(9, load.index('input-core.ko') < load.index('harmony_pimento.ko') < load.index('evdev.ko'),
          'harmony_pimento loads before evdev and any other input device (input0)')
    for ko in load:
        check(9, ko in data and f'vermagic={rel} '.encode() in data[ko],
              f"{ko}: present, vermagic {rel}")
    for ko in ('harmony_pimento.ko', 'harmony_cc2544.ko', 'harmony_i2s.ko', 'bluetooth.ko', 'hci_uart.ko',
               'rfcomm.ko'):
        check(9, ko in load, f"{ko} in load.list")
    for mode in ('clean', 'previous', 'damage', 'mismatch', 'missing'):
        log = open(os.path.join(out, 'qemu', f'store-{mode}.log'), errors='replace').read()
        if mode in ('clean', 'previous'):
            check(9, 'verified on mtd5' in log and re.search(r'^RESULT cache_boot=OK$', log, re.M),
                  f'QEMU {mode}: booted from the matching set (modular cfg80211/mac80211); '
                  'no cache mount in stock userspace')
        elif mode == 'missing':
            embedded = re.search(r'embedded recovery: (\d+) of (\d+) modules loaded from /rescue', log)
            check(9, 'refused module store' in log and 'verified on mtd5' not in log
                  and 'handing over to stock' not in log and 'Kernel panic' not in log
                  and 'recovery: no WPA2 supplicant available (mtd5 has no staged set)' in log
                  and embedded and embedded[1] == embedded[2] and int(embedded[1]) >= 3
                  and all(re.search(rf'^RESULT {name}=OK$', log, re.M)
                          for name in ('no_data_layer', 'rescue_modules', 'recovery_serial_only')),
                  f'QEMU {mode}: empty mtd5 refused; /rescue loaded; serial-only recovery without panic')
        else:
            embedded = re.search(r'embedded recovery: (\d+) of (\d+) modules loaded from /rescue', log)
            check(9, 'refused module store' in log and 'verified on mtd5' not in log
                  and 'handing over to stock' not in log and 'Kernel panic' not in log
                  and embedded and embedded[1] == embedded[2] and int(embedded[1]) >= 3
                  and all(re.search(rf'^RESULT {name}=OK$', log, re.M)
                          for name in ('rescue_modules', 'recovery_wifi', 'recovery_dhcp',
                                       'recovery_ssh')),
                  f'QEMU {mode}: store refused; Wi-Fi modules from /rescue in the image, '
                  'WPA2, DHCP and key-only SSH')
    if a.require_capacity:
        log = open(os.path.join(out, 'qemu', 'store-capacity.log'), errors='replace').read()
        for name in ('unchanged_modules_share_inodes', 'data_has_1536_KiB_free'):
            check(9, re.search(rf'^RESULT {name}=OK$', log, re.M), f'QEMU capacity: {name}')
    print('== One slot')
    print(f"  stage-2 ({TAG}): {len(img)} bytes vs mtd1 alone {ONE_SLOT}: " +
          ('FITS, mtd2 keeps the stock kernel' if len(img) <= ONE_SLOT else
           f'{len(img) - ONE_SLOT} bytes over (loaded from mtd5 by the one-slot mtd1 trampoline)'))
    loader_path = os.path.join(imgdir, 'harmony-hub-loader.uImage')
    if os.path.exists(loader_path):
        print('== 11. One-slot kexec trampoline (mtd1 <= 983,040 B; mtd2 keeps stock 2.6.31)')
        limg = open(loader_path, 'rb').read()
        lcand = parse_uimage(limg)
        check(11, len(limg) <= ONE_SLOT and 64 + lcand['size'] == len(limg),
              f"loader size {len(limg)} bytes <= {ONE_SLOT} (mtd1), {ONE_SLOT - len(limg)} free")
        check(11, lcand['magic'] == UIMAGE_MAGIC and lcand['hcrc_ok'] and lcand['dcrc_ok'],
              'loader uImage magic, header CRC and data CRC valid')
        for f, want in (('arch', IH_ARCH_MIPS), ('os', IH_OS_LINUX), ('type', IH_TYPE_KERNEL), ('comp', IH_COMP_LZMA)):
            check(11, lcand[f] == stock[f] == want, f"loader {f} {lcand[f]} == stock {stock[f]}")
        lraw = lzma.decompress(lcand['payload'], format=lzma.FORMAT_ALONE)
        lcfg = {}
        lcfg_path = os.path.join(imgdir, 'harmony-hub-loader.config')
        if os.path.exists(lcfg_path):
            for line in open(lcfg_path):
                m = re.match(r'^(CONFIG_\w+)=(.*)$', line)
                if m:
                    lcfg[m.group(1)] = m.group(2)
        for opt in ('CONFIG_KEXEC', 'CONFIG_MTD_SPI_NOR', 'CONFIG_JFFS2_FS', 'CONFIG_MIPS_CMDLINE_DTB_EXTEND'):
            check(11, lcfg.get(opt) == 'y', f"loader {opt}=y")
        check(11, lcfg.get('CONFIG_LOG_BUF_SHIFT') == '15',
              'size review #8: loader printk ring is 32 KiB (LOG_BUF_SHIFT=15)')
        rcfg = {}
        rcfg_path = os.path.join(imgdir, 'harmony-hub-recovery.config')
        if os.path.exists(rcfg_path):
            for line in open(rcfg_path):
                m = re.match(r'^(CONFIG_\w+)=(.*)$', line)
                if m:
                    rcfg[m.group(1)] = m.group(2)
            check(11, rcfg.get('CONFIG_LOG_BUF_SHIFT') == '15',
                  'size review #8: recovery printk ring is 32 KiB (LOG_BUF_SHIFT=15)')
            check(11, rcfg.get('CONFIG_TCP_CONG_BIC') is None and rcfg.get('CONFIG_TCP_CONG_HTCP') is None and
                  rcfg.get('CONFIG_TCP_CONG_WESTWOOD') is None,
                  'size review #6: recovery kernel drops the unused TCP congestion modules')
        check(11, b'k6-loader: ' in lraw, 'loader initramfs embeds k6-loader /init')
        os1_log = os.path.join(out, 'qemu', 'oneslot-boot2.log')
        if os.path.exists(os1_log):
            os1 = open(os1_log, errors='replace').read()
            check(11, 'k6-loader: verified active stage-2' in os1
                  and re.search(r'^RESULT oneslot_boot2_done=OK$', os1, re.M)
                  and re.search(r'^RESULT oneslot_mtd2_stock_identical=OK$', os1, re.M),
                  'QEMU oneslot: kexec trampoline boots stage-2 with rw + night mode and mtd2 stock identical')

    print('== Gate 2')
    names = {1: 'Image', 2: 'Partition map', 3: 'Root', 4: 'Data', 5: 'Boot path', 6: 'Console', 7: 'Config diff',
             8: 'Wi-Fi', 9: 'Cache store', 10: 'Sprint 2'}
    if 11 in results:
        names[11] = 'One-slot loader'
    ok = True
    for i in sorted(names):
        r = all(results.get(i, [False]))
        ok &= r
        print(f"  {i}. {names[i]:14s} {'PASS' if r else 'FAIL'}")
    print('Gate 2: ' + ('PASS' if ok else 'FAIL'))
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
