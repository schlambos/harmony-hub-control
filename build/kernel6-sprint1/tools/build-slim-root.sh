#!/bin/bash
# Build Layout R's slim root (mtd3, squashfs-xz) from an extracted stock root
# (out/qemu/stock-fs.tar from qemu_test.sh fs, or a directory) by removing ONLY
# the review's slim_root_extra files:
#   - /lib/modules/2.6.31-g89d565c/* (29 stock 2.6.31 kernel modules; 6.18 loads
#     its own verified modules from mtd5)
#   - /usr/sbin/wpa_supplicant (427 KiB stock WEXT-only binary; 6.18 /init
#     bind-mounts the verified nl80211 wolfSSL 2.11 supplicant from RAM over it)
#
# It also replaces the stock BusyBox 1.13.4 with the complete BusyBox 1.37
# (payload/bin/busybox-extra's successor, built from third_party/busybox-1.37.0)
# and installs every applet link the stock image does not already have, using
# the stock link locations. 3.0 has one BusyBox: PID 1, the stock rcS/inittab/
# udhcpc scripts and every Melodious script use it.
#
# The stock usbhid is not in the slim root either: melodious-usbd (a 3.0 sidecar
# on mtd4, /data/codex/bin) replaces it. The stock, unedited /etc/init.d/rcS
# runs "[ -x /usr/bin/usbhid ] && /usr/bin/usbhid -s &", so /usr/bin/usbhid
# becomes a symlink to the daemon: rcS starts it with no script in between, and
# stock usbhid never runs. /opt/luaworks/works/usbmgr.lua is replaced by the
# stub in slim-root-files/ (the stock one kills usbhid on first require).
# The stock 2.6.31 module lists (/etc/modules, /etc/modules.wlan) are replaced
# by no-op files from slim-root-files/ as well: rcS and rcS.local would insmod
# every name in them from /lib/modules/$(uname -r), which 6.18 does not have.
#
# Finally it proves statically that every binary, script, firmware blob and
# shared library needed by the 6.18 userland (hal, Lua engine, BlueZ,
# wpa_supplicant bind, Melodious init.sh and services) remains present and
# resolvable, and that the new BusyBox is the only one.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
K6DIR="$(cd "$HERE/.." && pwd)"
OUT_DIR="${OUT_DIR:-$K6DIR/out}"
STOCK_TAR="${1:-$OUT_DIR/qemu/stock-fs.tar}"
OUT_SQFS="${2:-$OUT_DIR/slim-root-extra.sqfs}"
BS="${SLIM_ROOT_BS:-256K}"
# Layout R mtd3 is 3,136 KiB (49 x 64 KiB erase blocks): 2,944 KiB + 3 blocks
# (the trimmed BusyBox 1.37 build needs about 160 KiB compressed, plus one
# block of margin). mtd4 keeps 5,696 KiB (89 EBs); the measured Hub 1 budget
# still falls below the 1,536 KiB floor even before plugins (README).
MAX_BYTES="${SLIM_ROOT_MAX_BYTES:-3211264}"  # 3,136 KiB (49 EBs)
BUSYBOX="${SLIM_ROOT_BUSYBOX:-$OUT_DIR/busybox}"
APPLETS="${SLIM_ROOT_APPLETS:-$(dirname "$BUSYBOX")/applets.txt}"
WORK_DIR="${WORK:-/tmp}/slim-root-build"

[ -f "$STOCK_TAR" ] || { echo "Error: $STOCK_TAR missing (run qemu/qemu_test.sh fs first)" >&2; exit 1; }
[ -f "$BUSYBOX" ] || { echo "Error: $BUSYBOX missing (build the complete BusyBox 1.37: build/build_harmony_tools_kali.sh)" >&2; exit 1; }
[ -f "$APPLETS" ] || { echo "Error: $APPLETS missing (the applet link list that ships with the BusyBox build)" >&2; exit 1; }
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

# 3. Stock usbhid (20,624 B): melodious-usbd replaces it. The symlink keeps the
#    stock rcS line working and dangles harmlessly until the sidecar is installed.
if [ -f "$ROOT/usr/bin/usbhid" ]; then
    USBHID_BYTES=$(stat -c %s "$ROOT/usr/bin/usbhid")
    rm -f "$ROOT/usr/bin/usbhid"
    ln -s /data/codex/bin/melodious-usbd "$ROOT/usr/bin/usbhid"
    echo "  [ok] stock usbhid ($USBHID_BYTES B) replaced by /usr/bin/usbhid -> /data/codex/bin/melodious-usbd"
fi
# 4. The usbmgr stub (same API; no shell command, no hostname check).
install -m 0644 "$K6DIR/slim-root-files/opt/luaworks/works/usbmgr.lua" "$ROOT/opt/luaworks/works/usbmgr.lua"
# 5. The stock 2.6.31 module lists, replaced by the no-op files in slim-root-files/:
#    rcS and rcS.local insmod from /lib/modules/$(uname -r), which 6.18 does not
#    have (the verified mtd5 sets are loaded by /init before the overlay).
install -m 0644 "$K6DIR/slim-root-files/etc/modules" "$ROOT/etc/modules"
install -m 0644 "$K6DIR/slim-root-files/etc/modules.wlan" "$ROOT/etc/modules.wlan"

REMOVED_COUNT=$(wc -l < "$REMOVED_LOG" | tr -d ' ')
REMOVED_BYTES=$(awk '{s+=$1} END{print s+0}' "$REMOVED_LOG")

# The image size before the BusyBox swap, for the report: the same removals,
# the same mksquashfs options, the stock /bin/busybox still in place.
BEFORE_SQFS="$WORK_DIR/before-busybox.sqfs"
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1796428800}"
mksquashfs "$ROOT" "$BEFORE_SQFS" -b "$BS" -comp xz -noappend -all-root -no-xattrs -no-exports \
    -processors 1 > "$WORK_DIR/mksquashfs-before.log" 2>&1 || {
        tail -n 20 "$WORK_DIR/mksquashfs-before.log" >&2; exit 1; }
BEFORE_IMAGE_BYTES=$(stat -c %s "$BEFORE_SQFS")
rm -f "$BEFORE_SQFS"

# Replace the stock BusyBox 1.13.4 with the complete BusyBox 1.37, then add
# every applet link the stock image does not already have. The link list is
# generated from the built binary (make install CONFIG_PREFIX=...), so the
# script never guesses an applet name or its stock location.
python3 - "$ROOT" "$BUSYBOX" "$APPLETS" <<'PY'
import os, shutil, sys

root, busybox, applets = sys.argv[1:4]
dst = os.path.join(root, 'bin/busybox')
if not os.path.exists(dst):
    sys.exit("FAIL: the stock root has no /bin/busybox to replace")
shutil.copyfile(busybox, dst)
os.chmod(dst, 0o755)

added = kept = 0
for line in open(applets):
    rel = line.strip()
    if not rel:
        continue
    if not rel.startswith('/'):
        sys.exit(f"FAIL: applet list entry is not an absolute path: {rel!r}")
    p = os.path.join(root, rel.lstrip('/'))
    if os.path.lexists(p):
        kept += 1
        continue
    os.makedirs(os.path.dirname(p), exist_ok=True)
    target = os.path.relpath(dst, os.path.dirname(p))
    os.symlink(target, p)
    added += 1
print(f"  [ok] BusyBox 1.37 installed as /bin/busybox ({os.path.getsize(dst)} B); "
      f"{added} applet links added, {kept} stock links kept")
PY

AFTER_COUNT=$(find "$ROOT" -type f | wc -l | tr -d ' ')
AFTER_BYTES=$(find "$ROOT" -type f -exec stat -c %s {} + | awk '{s+=$1} END{print s}')

echo "=== Slim root (slim_root_extra) removed files ($REMOVED_COUNT files, $REMOVED_BYTES B) ==="
cat "$REMOVED_LOG"
echo "=== Files before: $BEFORE_COUNT ($BEFORE_BYTES B); after: $AFTER_COUNT ($AFTER_BYTES B) ==="
echo "=== Slim-root image before the BusyBox swap: $BEFORE_IMAGE_BYTES B; after it will be reported below ==="

# Static completeness proof: verify every required 6.18 userland binary, script,
# firmware file, and ELF DT_NEEDED shared library is intact in the slim root.
python3 - "$ROOT" "$REMOVED_LOG" "$APPLETS" <<'PY'
import os, re, struct, subprocess, sys

root, removed_log, applets = sys.argv[1:4]

def must_exist(rel, desc):
    p = os.path.join(root, rel.lstrip('/'))
    if not os.path.lexists(p):
        sys.exit(f"FAIL: required 6.18 userland path missing from slim root: {rel} ({desc})")
    print(f"  [ok] {rel:40s} ({desc})")
    return p

print("=== Verifying 6.18 userland completeness in slim_root_extra ===")
required = [
    ('/sbin/init', 'stock init'),
    ('/bin/busybox', 'complete BusyBox 1.37'),
    ('/bin/sh', 'shell (BusyBox ash)'),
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
    ('/opt/luaworks/works/usbmgr.lua', 'usbmgr stub (no shell-outs)'),
]
for rel, desc in required:
    must_exist(rel, desc)

# The one BusyBox: the binary is a static MIPS ELF, every applet link in the
# build's list exists and resolves to it, and the retired busybox-extra is
# gone from the image.
bb = os.path.join(root, 'bin/busybox')
with open(bb, 'rb') as f:
    hdr = f.read(20)
if hdr[:4] != b'\x7fELF' or len(hdr) < 20:
    sys.exit("FAIL: /bin/busybox is not an ELF binary")
e_machine = struct.unpack('>H', hdr[18:20])[0]
if e_machine != 8:  # EM_MIPS
    sys.exit(f"FAIL: /bin/busybox is not a MIPS ELF (e_machine={e_machine})")
print(f"  [ok] /bin/busybox is a MIPS ELF ({os.path.getsize(bb)} B)")

missing_links = []
def resolve_in_root(rel):
    import posixpath
    seen = 0
    cur = rel
    while seen < 8:
        p = os.path.join(root, cur.lstrip('/'))
        if not os.path.islink(p):
            return cur
        t = os.readlink(p)
        cur = t if t.startswith('/') else posixpath.normpath(posixpath.join(posixpath.dirname(cur), t))
        seen += 1
    return None

for line in open(applets):
    rel = line.strip()
    if not rel:
        continue
    p = os.path.join(root, rel.lstrip('/'))
    if not os.path.lexists(p):
        missing_links.append(rel)
    elif resolve_in_root(rel) != '/bin/busybox':
        missing_links.append(f"{rel} -> {os.readlink(p)}")
if missing_links:
    sys.exit(f"FAIL: applet links missing or not pointing at /bin/busybox: {missing_links[:10]}")
print(f"  [ok] applet links resolve to /bin/busybox: {sum(1 for l in open(applets) if l.strip())} checked")

for extra in ('/data/codex/bin/busybox-extra', '/bin/busybox-extra'):
    if os.path.lexists(os.path.join(root, extra.lstrip('/'))):
        sys.exit(f"FAIL: retired {extra} is still in the slim root")
print("  [ok] busybox-extra is absent from the slim root")

# melodious-usbd replaces usbhid: the stock binary is gone, the link is what rcS starts,
# and the usbmgr in the image is the stub (it must run no command and kill nothing).
usbhid = os.path.join(root, 'usr/bin/usbhid')
if not os.path.islink(usbhid) or os.readlink(usbhid) != '/data/codex/bin/melodious-usbd':
    sys.exit("FAIL: /usr/bin/usbhid is not the link to melodious-usbd (stock usbhid would run)")
print("  [ok] /usr/bin/usbhid -> /data/codex/bin/melodious-usbd; the stock binary is not in the image")
mgr = open(os.path.join(root, 'opt/luaworks/works/usbmgr.lua'), errors='replace').read()
for bad in ('execute', 'os.execute', 'killall', 'getHostName', 'rmmod', 'insmod'):
    if bad in mgr.replace('-- ', ''):
        sys.exit(f"FAIL: usbmgr.lua still mentions {bad!r}: the stock module, not the stub")
print("  [ok] usbmgr.lua is the stub")

# The stock 2.6.31 module lists must load nothing: rcS's load_modules insmods
# every name in them from /lib/modules/$(uname -r), which 6.18 does not have.
for rel in ('/etc/modules', '/etc/modules.wlan'):
    listed = [line.split()[0] for line in open(os.path.join(root, rel.lstrip('/')), errors='replace')
              if line.strip() and not line.lstrip().startswith('#')]
    if listed:
        sys.exit(f"FAIL: {rel} still lists modules to load: {listed[:5]}")
print("  [ok] /etc/modules and /etc/modules.wlan list no modules")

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
echo "slim-root-extra.sqfs (-b $BS): before the BusyBox swap $BEFORE_IMAGE_BYTES bytes ($(( (BEFORE_IMAGE_BYTES + 1023) / 1024 )) KiB); after $SIZE bytes ($(( (SIZE + 1023) / 1024 )) KiB), +$(( SIZE - BEFORE_IMAGE_BYTES )) B; limit $MAX_BYTES bytes ($((MAX_BYTES - SIZE)) B spare), sha256=$SHA"
if [ "$SIZE" -gt "$MAX_BYTES" ]; then
    echo "Error: slim-root-extra.sqfs exceeds mtd3 limit ($SIZE > $MAX_BYTES)" >&2
    exit 2
fi
rm -rf "$WORK_DIR"
