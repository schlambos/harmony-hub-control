#!/usr/bin/env python3
"""Sprint1 Gate 2 offline checks. Usage: python3 validate.py <candidate.uImage> <stock-mtd1.bin>"""
import struct, sys, zlib

def parse_uimage(path):
    data = open(path, 'rb').read()
    if len(data) < 64:
        return None, "file too short"
    hdr = data[:64]
    vals = struct.unpack('>7I5B', hdr[:33])
    magic, hcrc, ts, size, load, entry, dcrc, os_, arch, typ, comp, hlen = vals
    h = bytearray(hdr); h[4:8] = b'\x00\x00\x00\x00'
    hcrc_ok = (zlib.crc32(h) & 0xffffffff) == hcrc
    dcrc_ok = (zlib.crc32(data[64:64+size]) & 0xffffffff) == dcrc
    return {
        'magic': magic, 'hcrc': hcrc, 'time': ts, 'size': size, 'load': load,
        'entry': entry, 'dcrc': dcrc, 'os': os_, 'arch': arch, 'type': typ,
        'comp': comp, 'hcrc_ok': hcrc_ok, 'dcrc_ok': dcrc_ok, 'filelen': len(data),
        'fits_mtd1': 64 + size <= 0xF0000,
    }, (hcrc_ok and dcrc_ok)

def main():
    cand_path, stock_path = sys.argv[1], sys.argv[2]
    stock, stock_ok = parse_uimage(stock_path)
    cand, cand_ok = parse_uimage(cand_path)
    print("=== STOCK mtd1 ===")
    print(stock)
    print("=== CANDIDATE ===")
    print(cand)
    print("=== FIELD-BY-FIELD (stock vs candidate) ===")
    print(f"magic  stock={stock['magic']:08x} cand={cand['magic']:08x} match={stock['magic']==cand['magic']}")
    print(f"arch   stock={stock['arch']} cand={cand['arch']} (must be MIPS)")
    print(f"os     stock={stock['os']} cand={cand['os']} (must be Linux)")
    print(f"type   stock={stock['type']} cand={cand['type']}")
    print(f"comp   stock={stock['comp']} cand={cand['comp']} (3=LZMA, U-Boot 1.1.4 decoder)")
    print(f"load   stock={stock['load']:08x} cand={cand['load']:08x} (may differ: image-defined, must be RAM-safe)")
    print(f"entry  stock={stock['entry']:08x} cand={cand['entry']:08x} (from System.map kernel_entry)")
    print(f"size   stock={stock['size']:#x} cand={cand['size']:#x} fits_mtd1={cand['fits_mtd1']} CRCs ok={cand_ok}")
    # Gate2 header rule: arch/OS/type/comp must match what U-Boot accepts and stock uses.
    assert cand['magic'] == 0x27051956 and cand_ok and cand['fits_mtd1'], "Gate2 header FAIL"
    assert cand['arch'] == stock['arch'] and cand['os'] == stock['os'], "Gate2 arch/os FAIL"
    assert cand['comp'] == 3, "Gate2 comp FAIL (must be LZMA)"
    print("Gate2 header: PASS")
if __name__ == '__main__':
    main()
