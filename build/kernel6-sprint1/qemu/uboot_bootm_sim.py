#!/usr/bin/env python3
"""Faithful simulator of Logitech Harmony Hub AR9330 U-Boot 1.1.4 bootcmd:

    bootcmd = "bootm 0x9f010000 ; bootm 0x9f100000"

Transcribed directly from the verified Hub U-Boot binary (do_bootm @ 0x800137a4,
re/ghidra/c/uboot_stage2_annotated.c:145-237):
  - Full 16 MiB SPI NOR mapped linearly at 0x9f000000..0x9fffffff.
  - Checks 0x27051956 magic, 64-byte header CRC32, full ih_size data CRC32
    (no 960 KiB cap!), ih_arch=MIPS (5), ih_type=Kernel (2), ih_comp=LZMA (3)|NONE (0).
  - Decompresses LZMA1 with explicit 8-byte uncompressed size (<= 16 MiB,
    local_58 = 0x1000000).
  - If bootm 0x9f010000 fails magic/header CRC/data CRC, U-Boot advances to
    bootm 0x9f100000 (Layout R mtd2 recovery, 1,728 KiB).

Usage:
    uboot_bootm_sim.py --flash IMAGE_16MIB [--expect-slot 1|2] [--dump-raw OUT]
"""
import argparse
import lzma
import struct
import sys
import zlib

FLASH_BASE = 0x9F000000
FLASH_SIZE = 0x1000000
MAX_UNCOMP = 0x1000000  # local_58 = 0x1000000 in do_bootm
UIMAGE_MAGIC = 0x27051956


def do_bootm(flash: bytes, addr: int):
    off = addr - FLASH_BASE
    print(f"## Booting image at {addr:08x} ...")
    if off < 0 or off + 64 > len(flash):
        print("Bad Address")
        return None
    hdr = flash[off:off + 64]
    magic, hcrc, _ts, dsize, load, entry, dcrc, os_, arch, typ, comp = struct.unpack('>7I4B', hdr[:32])
    name = hdr[32:64].split(b'\0')[0].decode('latin-1', errors='replace')
    if magic != UIMAGE_MAGIC:
        print(f"Bad Magic Number ({magic:#010x})")
        return None
    h = bytearray(hdr)
    h[4:8] = b'\0\0\0\0'
    if (zlib.crc32(h) & 0xFFFFFFFF) != hcrc:
        print("Bad Header Checksum")
        return None
    if dsize == 0 or off + 64 + dsize > len(flash):
        print(f"Image size {dsize} exceeds mapped 16 MiB NOR")
        return None
    payload = flash[off + 64:off + 64 + dsize]
    print(f"   Image Name:   {name}")
    print(f"   Data Size:    {dsize} Bytes")
    print(f"   Load Address: {load:08x}")
    print(f"   Entry Point:  {entry:08x}")
    print(f"   Verifying Checksum at 0x{addr + 64:08x} ... ", end='')
    if (zlib.crc32(payload) & 0xFFFFFFFF) != dcrc:
        print("Bad Data CRC")
        return None
    print("OK")
    if arch != 5 or os_ != 5 or typ != 2 or comp not in (0, 3):
        print(f"Wrong Image Type/Arch/OS/Comp ({typ}/{arch}/{os_}/{comp})")
        return None
    if comp == 3:
        props = payload[0]
        usize = struct.unpack('<Q', payload[5:13])[0]
        if props >= 225 or usize == 0 or usize == 0xFFFFFFFFFFFFFFFF or usize > MAX_UNCOMP:
            print(f"LZMA ERROR (bad header props={props:#x} usize={usize})")
            return None
        print("   Uncompressing Kernel Image ... ", end='')
        try:
            raw = lzma.decompress(payload, format=lzma.FORMAT_ALONE)
        except lzma.LZMAError as e:
            print(f"LZMA ERROR ({e}) - must RESET board to recover")
            return None
        if len(raw) != usize:
            print(f"LZMA ERROR (size mismatch {len(raw)} != {usize})")
            return None
        print(f"OK ({len(raw)} bytes)")
    else:
        raw = payload
    return {
        'addr': addr, 'name': name, 'dsize': dsize, 'load': load,
        'entry': entry, 'raw': raw, 'uimage_bytes': 64 + dsize,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--flash', required=True, help='16 MiB NOR flash image')
    ap.add_argument('--expect-slot', type=int, choices=(1, 2))
    ap.add_argument('--dump-raw', help='Write decompressed winning kernel binary')
    a = ap.parse_args()

    flash = open(a.flash, 'rb').read()
    if len(flash) != FLASH_SIZE:
        sys.exit(f"Error: flash image is {len(flash)} bytes, expected {FLASH_SIZE}")

    winner = None
    slot = None
    for s, addr in ((1, 0x9F010000), (2, 0x9F100000)):
        res = do_bootm(flash, addr)
        if res is not None:
            winner = res
            slot = s
            break

    if winner is None:
        print("RESULT uboot_sim_slot=NONE")
        sys.exit(1)

    print(f"RESULT uboot_sim_slot={slot}")
    print(f"RESULT uboot_sim_name={winner['name']}")
    print(f"RESULT uboot_sim_uimage_bytes={winner['uimage_bytes']}")
    print(f"RESULT uboot_sim_uncomp_bytes={len(winner['raw'])}")
    if a.dump_raw:
        with open(a.dump_raw, 'wb') as f:
            f.write(winner['raw'])
    if a.expect_slot is not None and slot != a.expect_slot:
        sys.exit(f"Error: expected U-Boot to boot slot {a.expect_slot}, got slot {slot}")
    print("RESULT uboot_sim=OK")


if __name__ == '__main__':
    main()
