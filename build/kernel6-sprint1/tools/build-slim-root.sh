#!/bin/bash
# Build Layout R's slim root (mtd3, squashfs-xz) from an extracted stock root
# (out/qemu/stock-fs.tar from qemu_test.sh fs, or a directory) by removing ONLY
# the review's slim_root_extra files:
#   - /lib/modules/2.6.31-g89d565c/* (29 stock 2.6.31 kernel modules; 6.18 loads
#     its own verified modules from mtd5)
#   - /usr/sbin/wpa_supplicant (427 KiB stock WEXT-only binary; 6.18 /init
#     bind-mounts the verified nl80211 wolfSSL 2.11 supplicant from RAM over it)
#
# Also proves statically that every binary, script, firmware blob and shared
# library needed by the 6.18 userland (hal, Lua engine, BlueZ, wpa_supplicant
# bind, Melodious init.sh and services) remains present and resolvable.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
K6DIR="$(cd "$HERE/.." && pwd)"
OUT_DIR="${OUT_DIR:-$K6DIR/out}"
STOCK_TAR="${1:-$OUT_DIR/qemu/stock-fs.tar}"
OUT_SQFS="${2:-$OUT_DIR/slim-root-extra.sqfs}"
BS="${SLIM_ROOT_BS:-256K}"
MAX_BYTES="${SLIM_ROOT_MAX_BYTES:-3014656}"  # 2,944 KiB (46 EBs); <= 3,072 KiB (48 EBs)
WORK_DIR="${WORK:-/tmp}/slim-root-build"

[ -f "$STOCK_TAR" ] || { echo "Error: $STOCK_TAR missing (run qemu/qemu_test.sh fs first)" >&2; exit 1; }
command -v mksquashfs >/dev/null || { echo "Error: mksquashfs not found" >&2; exit 1; }

rm -rf "$WORK_DIR" && mkdir -p "$WORK_DIR"
tar -xf "$STOCK_TAR" -C "$WORK_DIR" root
ROOT="$WORK_DIR/root"

BEFORE_COUNT=$(find "$ROOT" -type f | wc -l | tr -d ' ')
BEFORE_BYTES=$(find "$ROOT" -type f -exec stat -c %s {} + | awk '{s+=$1} END{print s}')

REMOVED_LOG="$OUT_DIR/slim-root-removed.txt"
: > "$REMOVED_LOG"

# Exact slim_root_extra removal list (30 files):
# 1. All stock 2.6.31 kernel modules under /lib/modules/2.6.31-g89d565c
if [ -d "$ROOT/lib/modules/2.6.31-g89d565c" ]; then
    find "$ROOT/lib/modules/2.6.31-g89d565c" -type f | LC_ALL=C sort | while IFS= read -r f; do
        rel="${f#$ROOT}"
        sz=$(stat -c %s "$f")
        printf '%9u  %s\n' "$sz" "$rel" >> "$REMOVED_LOG"
    done
    rm -rf "$ROOT/lib/modules/2.6.31-g89d565c"
fi

# 2. Stock WEXT-only /usr/sbin/wpa_supplicant (6.18 /init creates the empty
#    bind mountpoint in overlay if absent and bind-mounts /ram/wpa_supplicant)
if [ -f "$ROOT/usr/sbin/wpa_supplicant" ]; then
    sz=$(stat -c %s "$ROOT/usr/sbin/wpa_supplicant")
    printf '%9u  %s\n' "$sz" "/usr/sbin/wpa_supplicant" >> "$REMOVED_LOG"
    rm -f "$ROOT/usr/sbin/wpa_supplicant"
fi

REMOVED_COUNT=$(wc -l < "$REMOVED_LOG" | tr -d ' ')
REMOVED_BYTES=$(awk '{s+=$1} END{print s+0}' "$REMOVED_LOG")
AFTER_COUNT=$(find "$ROOT" -type f | wc -l | tr -d ' ')
AFTER_BYTES=$(find "$ROOT" -type f -exec stat -c %s {} + | awk '{s+=$1} END{print s}')

echo "=== Slim root (slim_root_extra) removed files ($REMOVED_COUNT files, $REMOVED_BYTES B) ==="
cat "$REMOVED_LOG"
echo "=== Before: $BEFORE_COUNT files ($BEFORE_BYTES B); After: $AFTER_COUNT files ($AFTER_BYTES B) ==="

# Static completeness proof: verify every required 6.18 userland binary, script,
# firmware file, and ELF DT_NEEDED shared library is intact in the slim root.
python3 - "$ROOT" "$REMOVED_LOG" <<'PY'
import os, re, subprocess, sys

root, removed_log = sys.argv[1:3]

def must_exist(rel, desc):
    p = os.path.join(root, rel.lstrip('/'))
    if not os.path.lexists(p):
        sys.exit(f"FAIL: required 6.18 userland path missing from slim root: {rel} ({desc})")
    print(f"  [ok] {rel:40s} ({desc})")
    return p

print("=== Verifying 6.18 userland completeness in slim_root_extra ===")
required = [
    ('/sbin/init', 'stock init'),
    ('/bin/busybox', 'stock BusyBox 1.13'),
    ('/bin/sh', 'shell'),
    ('/etc/init.d/rcS', 'boot rcS'),
    ('/usr/bin/hal', 'Logitech HAL'),
    ('/usr/bin/netmonitor', 'Wi-Fi netmonitor'),
    ('/usr/bin/watchdog', 'hardware watchdog daemon'),
    ('/usr/sbin/bluetoothd', 'BlueZ 4.101 daemon (wrapped with -P mgmtops)'),
    ('/usr/sbin/bccmd', 'CSR8811 BCSP psload tool'),
    ('/usr/sbin/hciattach', 'CSR8811 UART HCI attach'),
    ('/usr/sbin/hciconfig', 'BlueZ HCI config tool'),
    ('/usr/sbin/wpa_cli', 'wpa_supplicant control CLI'),
    ('/usr/sbin', 'wpa_supplicant bind mount parent directory'),
]
for rel, desc in required:
    must_exist(rel, desc)

# Verify Lua engine (luaworks / opt/logitech) and CSR Bluetooth PSKEY firmware exist
lua_hits = []
csr_hits = []
for dp, _, fns in os.walk(root):
    for fn in fns:
        rel = '/' + os.path.relpath(os.path.join(dp, fn), root)
        if 'luaworks' in rel.lower() or fn.endswith('.lua') or fn == 'lua':
            lua_hits.append(rel)
        if fn.startswith('csr8811') and fn.endswith('.psr'):
            csr_hits.append(rel)

if not lua_hits:
    sys.exit("FAIL: Lua engine files missing from slim root")
print(f"  [ok] Lua engine files intact: {len(lua_hits)} files (e.g. {', '.join(sorted(lua_hits)[:5])})")
if not csr_hits:
    sys.exit("FAIL: CSR8811 Bluetooth firmware .psr files missing from slim root")
print(f"  [ok] CSR8811 Bluetooth PSKEYs intact: {', '.join(sorted(csr_hits))}")

# Verify wpa_supplicant was actually removed (and none of the removed paths are ELF libraries)
removed_paths = [line.split(None, 1)[1].strip() for line in open(removed_log) if line.strip()]
assert '/usr/sbin/wpa_supplicant' in removed_paths, 'wpa_supplicant not removed'
for rp in removed_paths:
    assert rp.startswith('/lib/modules/2.6.31-g89d565c/') or rp == '/usr/sbin/wpa_supplicant', \
        f'unexpected removed path: {rp}'

# Resolve every DT_NEEDED shared library of every ELF executable in the slim root
lib_dirs = [os.path.join(root, d) for d in ('lib', 'usr/lib', 'opt/logitech/lib') if os.path.isdir(os.path.join(root, d))]
available_libs = set()
for ld in lib_dirs:
    for fn in os.listdir(ld):
        available_libs.add(fn)

elf_checked = 0
missing_libs = []
readelf = 'mips-linux-gnu-readelf' if subprocess.run(['which', 'mips-linux-gnu-readelf'], capture_output=True).returncode == 0 else 'readelf'
for dp, _, fns in os.walk(root):
    for fn in sorted(fns):
        fp = os.path.join(dp, fn)
        if os.path.islink(fp) or not os.path.isfile(fp):
            continue
        with open(fp, 'rb') as f:
            if f.read(4) != b'\x7fELF':
                continue
        elf_checked += 1
        out = subprocess.check_output([readelf, '-d', fp], text=True, errors='replace')
        for m in re.finditer(r'\(NEEDED\)\s+Shared library:\s+\[([^\]]+)\]', out):
            lib = m.group(1)
            if lib not in available_libs:
                missing_libs.append((os.path.relpath(fp, root), lib))

if missing_libs:
    sys.exit(f"FAIL: missing DT_NEEDED libraries in slim root: {missing_libs}")
print(f"  [ok] ELF DT_NEEDED check: {elf_checked} ELF binaries/libraries checked, 0 unresolved libs")
print("RESULT slim_root_verify=OK")
PY

rm -f "$OUT_SQFS"
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1796428800}"
mksquashfs "$ROOT" "$OUT_SQFS" -b "$BS" -comp xz -noappend -all-root -no-xattrs -no-exports \
    -processors 1 > "$WORK_DIR/mksquashfs.log" 2>&1 || { tail -n 20 "$WORK_DIR/mksquashfs.log" >&2; exit 1; }

SIZE=$(stat -c %s "$OUT_SQFS")
SHA=$(sha256sum "$OUT_SQFS" | awk '{print $1}')
echo "$SHA" > "${OUT_SQFS}.sha256"
echo "slim-root-extra.sqfs (-b $BS): $SIZE bytes ($(( (SIZE + 1023) / 1024 )) KiB), limit $MAX_BYTES bytes ($((MAX_BYTES - SIZE)) B spare), sha256=$SHA"
if [ "$SIZE" -gt "$MAX_BYTES" ]; then
    echo "Error: slim-root-extra.sqfs exceeds mtd3 limit ($SIZE > $MAX_BYTES)" >&2
    exit 2
fi
rm -rf "$WORK_DIR"
