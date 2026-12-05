#!/usr/bin/env python3
"""Sprint1b Gate 2 checks, offline, before any flash write.

    validate.py --out out --backup ~/Repos/harmony/hub2-flash-backup-2026-12-05

Reads (all from build.sh / qemu/qemu_test.sh output in --out):
  harmony-hub-k6s1b.uImage, harmony-hub-k6s1b.config, harmony-hub-k6s1b.System.map,
  config-diff.txt, qemu/fs-test.log, qemu/boot-test.log, qemu/stock-fs.tar
and from --backup: mtd1.bin (the stock kernel U-Boot accepted), hub-info.txt (/proc/mtd).

The device tree checked is the one inside the image (LZMA payload, appended DTB), not a side file.
Prints one line per check and a PASS/FAIL per Gate 2 item; exit status 1 if any item fails.
"""
import argparse
import lzma
import os
import re
import struct
import sys
import tarfile
import zlib

SLOT = 0xF0000
UIMAGE_MAGIC = 0x27051956
IH_OS_LINUX, IH_ARCH_MIPS, IH_TYPE_KERNEL, IH_COMP_LZMA = 5, 5, 2, 3
# partitions that nothing on the new kernel may write (mtd0, mtd2, mtd3, mtd6) and the writable ones
MUST_BE_RO = {'u-boot', 'kernel2', 'root', 'mfg'}
WRITABLE = {'kernel', 'data', 'cache'}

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
    a = ap.parse_args()
    out = a.out
    imgdir = a.image_dir or out

    print('== 1. Image (uImage for mtd1, header vs the stock image U-Boot boots)')
    img = open(os.path.join(imgdir, 'harmony-hub-k6s1b.uImage'), 'rb').read()
    stock = parse_uimage(open(os.path.join(a.backup, 'mtd1.bin'), 'rb').read())
    cand = parse_uimage(img)
    check(1, stock['magic'] == UIMAGE_MAGIC and stock['hcrc_ok'] and stock['dcrc_ok'],
          f"stock mtd1: magic/CRCs valid, '{stock['name']}' load {stock['load']:#x} entry {stock['entry']:#x}")
    check(1, len(img) <= SLOT and 64 + cand['size'] == len(img),
          f"size {len(img)} bytes (header included) <= {SLOT} (mtd1), {SLOT - len(img)} free")
    check(1, cand['magic'] == UIMAGE_MAGIC, f"magic {cand['magic']:#010x}")
    check(1, cand['hcrc_ok'], 'header CRC')
    check(1, cand['dcrc_ok'], 'data CRC')
    for f, want in (('arch', IH_ARCH_MIPS), ('os', IH_OS_LINUX), ('type', IH_TYPE_KERNEL), ('comp', IH_COMP_LZMA)):
        check(1, cand[f] == stock[f] == want, f"{f} {cand[f]} == stock {stock[f]}")
    p, sp = cand['payload'], stock['payload']
    check(1, p[0] == sp[0] == 0x5d and p[1:5] == sp[1:5],
          f"LZMA header like stock: props {p[0]:#x}, dict {struct.unpack('<I', p[1:5])[0]}")
    usize = struct.unpack('<Q', p[5:13])[0]
    check(1, usize != 2**64 - 1, f"LZMA uncompressed size in header: {usize} (stock {struct.unpack('<Q', sp[5:13])[0]})")
    raw = lzma.decompress(p, format=lzma.FORMAT_ALONE)
    check(1, len(raw) == usize, f"payload decompresses to {len(raw)} bytes")
    smap = {}
    for line in open(os.path.join(imgdir, 'harmony-hub-k6s1b.System.map')):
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
        if k.startswith(pnode[0] + '/partition@'):
            off, size = struct.unpack('>II', v['reg'])
            dt_parts.append((off, size, v['label'].rstrip(b'\0').decode(), 'read-only' in v))
    dt_parts.sort()
    stock_parts = stock_mtd(os.path.join(a.backup, 'hub-info.txt'))
    check(2, len(dt_parts) == len(stock_parts) == 7, f"{len(dt_parts)} partitions in DTS, {len(stock_parts)} in /proc/mtd")
    for (n, name, soff, ssize, _), (off, size, label, ro) in zip(stock_parts, dt_parts):
        check(2, (soff, ssize, name) == (off, size, label),
              f"mtd{n} {label:8s} {off:#09x}+{size:#09x} == stock {name} {soff:#09x}+{ssize:#09x}")
        if name in MUST_BE_RO:
            check(2, ro, f"mtd{n} {label} read-only")
        elif name in WRITABLE:
            check(2, not ro, f"mtd{n} {label} writable ({'kernel restore' if name == 'kernel' else 'stock JFFS2'})")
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
    check(4, not re.search(r'jffs2.*(error|failed|Magic bitmask 0x1985 not found|CRC failed)', fs_log, re.I),
          'no JFFS2 errors or CRC failures in the kernel log')
    # who mounts data: not rcS (mount -a: proc, devpts, tmpfs only); the stock kernel's own
    # initramfs /init (in mtd1, replaced by this image) mounts cache, root, data and the unionfs,
    # and holds the factory-reset and OTA paths that erase flash. With root=/dev/mtdblock3 nothing
    # mounts or erases data/cache.
    names_all = set()
    with tarfile.open(os.path.join(out, 'qemu', 'stock-fs.tar')) as t:
        rcs = t.extractfile('root/etc/init.d/rcS').read().decode()
        fstab = t.extractfile('root/etc/fstab').read().decode()
    check(4, not re.search(r'mtdblock|jffs2|flash_erase|mkfs|/dev/mtd', rcs), 'stock rcS mounts and erases no flash partition')
    check(4, not re.search(r'mtdblock|jffs2', fstab), 'stock fstab (mount -a) has no flash partition')

    print('== 5/6. Boot path and console (config, device tree command line)')
    cfg = {}
    for line in open(os.path.join(imgdir, 'harmony-hub-k6s1b.config')):
        m = re.match(r'^(CONFIG_\w+)=(.*)$', line)
        if m:
            cfg[m.group(1)] = m.group(2)
    bootargs = fdt['/chosen']['bootargs'].rstrip(b'\0').decode()
    print(f"  bootargs: {bootargs}")
    args = bootargs.split()
    for want in ('root=/dev/mtdblock3', 'rootfstype=squashfs', 'init=/sbin/init'):
        check(5, want in args, f"bootargs has {want}")
    check(5, not any(x.startswith(('rdinit=', 'initrd=')) for x in args), 'no initrd/rdinit in bootargs')
    check(5, cfg.get('CONFIG_INITRAMFS_SOURCE', '""') == '""', f"no initramfs built in (INITRAMFS_SOURCE={cfg.get('CONFIG_INITRAMFS_SOURCE', 'unset')})")
    check(5, cfg.get('CONFIG_MIPS_CMDLINE_FROM_DTB') == 'y', 'command line from the DTB only (U-Boot console=none ignored)')
    for opt in ('CONFIG_SQUASHFS', 'CONFIG_SQUASHFS_LZMA', 'CONFIG_MTD_BLOCK', 'CONFIG_MTD_OF_PARTS',
                'CONFIG_JFFS2_FS', 'CONFIG_JFFS2_ZLIB', 'CONFIG_JFFS2_RTIME', 'CONFIG_DEVTMPFS'):
        check(5, cfg.get(opt) == 'y', f"{opt}=y")
    boot_log = open(os.path.join(out, 'qemu', 'boot-test.log'), errors='replace').read()
    check(5, re.search(r'VFS: Mounted root \(squashfs filesystem\) readonly on device 31:3', boot_log),
          'QEMU: kernel mounted the stock root from mtdblock3 (31:3)')
    check(5, 'Run /sbin/init as init process' in boot_log, 'QEMU: kernel ran /sbin/init')
    check(5, re.search(r'Loading module|ERROR no bluetooth', boot_log), 'QEMU: stock /etc/init.d/rcS ran (its messages on the console)')
    check(5, 'Kernel panic' not in boot_log, 'QEMU: no kernel panic during the stock boot')
    check(5, 'RESULT boot_partitions_unchanged=YES' in boot_log, 'QEMU: all 7 partitions unchanged after the stock boot')
    console = [x for x in args if x.startswith('console=')]
    check(6, console == ['console=ttyGS0,115200'], f"only console: {console}")
    for opt in ('CONFIG_USB_GADGET', 'CONFIG_USB_G_SERIAL', 'CONFIG_U_SERIAL_CONSOLE', 'CONFIG_USB_U_SERIAL',
                'CONFIG_USB_F_ACM', 'CONFIG_USB_CHIPIDEA', 'CONFIG_USB_CHIPIDEA_UDC',
                'CONFIG_USB_CHIPIDEA_GENERIC', 'CONFIG_PHY_ATH79_USB'):
        check(6, cfg.get(opt) == 'y', f"{opt}=y (built in, no module needed)")
    check(6, cfg.get('CONFIG_HARMONY_GETTY') == 'y', 'CONFIG_HARMONY_GETTY=y: the kernel starts getty on ttyGS0 (stock inittab has none)')
    check(6, 'SHELL-ON-CONSOLE' in boot_log.replace('echo SHELL-ON-CONSOLE', ''),
          'QEMU: the kernel-started getty gave a shell on the console (harmony_getty.tty=ttyS0 there)')
    usb = [v for k, v in fdt.items() if b'chipidea,usb2' in v.get('compatible', b'')]
    check(6, usb and usb[0].get('dr_mode', b'').rstrip(b'\0') == b'peripheral', 'USB controller dr_mode = peripheral')

    print('== 7. Config diff against Harmony-NG v4')
    diff = open(os.path.join(imgdir, 'config-diff.txt')).read().strip().splitlines()
    for line in diff:
        print(f"    {line}")
    check(7, len(diff) > 0, f"{len(diff)} lines in config-diff.txt (each explained in sprint1b.config / README)")

    print('== 8. One-shot (owner-approved): the image clears only its own mtd1 magic')
    one = open(os.path.join(out, 'qemu', 'oneshot-test.log'), errors='replace').read()
    check(8, cfg.get('CONFIG_MTD_HARMONY_ONESHOT') == 'y' and
          cfg.get('CONFIG_MTD_HARMONY_ONESHOT_NAME') == f'"{cand["name"]}"',
          f"CONFIG_MTD_HARMONY_ONESHOT_NAME == uImage name '{cand['name']}'")
    check(8, 'RESULT oneshot=OK' in one, 'QEMU: with this uImage in mtd1, exactly bytes 0x10000-0x10003 became 0')
    check(8, '"Pimento Kernel Image" is not this test image, left alone' in fs_log,
          'QEMU: the stock image in mtd1 is left alone')

    print('== Gate 2')
    names = {1: 'Image', 2: 'Partition map', 3: 'Root', 4: 'Data', 5: 'Boot path', 6: 'Console', 7: 'Config diff',
             8: 'One-shot'}
    ok = True
    for i in sorted(names):
        r = all(results.get(i, [False]))
        ok &= r
        print(f"  {i}. {names[i]:14s} {'PASS' if r else 'FAIL'}")
    print('Gate 2: ' + ('PASS' if ok else 'FAIL'))
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
