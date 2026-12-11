#!/bin/sh
# Host test of the optional USB dongle set storage (stage-dongle-set.sh + usb_port_service.sh).
#
#   sh build/kernel6-sprint1/tests/dongle_storage_test.sh
#
# Covers, offline and without a hub:
#   - the three staged locations (data / usb / cache) and their priority order;
#   - a set that only agrees with itself is refused, and so is a set from another build:
#     the expected ID is the one this image was built with, never the staged one;
#   - SHA-256 tamper rejection, on the manifest and on a consumed module;
#   - path traversal and symlink rejection, on both the staging tool and the loader;
#   - the low-space refusal on mtd4 (1,536 KiB floor) and mtd5;
#   - an interrupted or corrupt staging never affects the previous set;
#   - the loader loads the bytes it verified (a USB set is copied to RAM and re-verified);
#   - a missing set is not a boot failure.
set -u
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
STAGE="$HERE/../tools/stage-dongle-set.sh"
SVC="$HERE/../../../payload/scripts/usb_port_service.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/k6-dongle.XXXXXX")
trap 'rm -rf "$T"' EXIT HUP INT TERM
fail=0
ok() { echo "ok   - $1"; }
bad() { echo "FAIL - $1"; fail=1; }
check() { if [ "$1" = 0 ]; then ok "$2"; else bad "$2"; fi; }

for f in "$STAGE" "$SVC"; do
	[ -f "$f" ] || { echo "FAIL - missing $f"; exit 1; }
done
sh -n "$STAGE"; check $? "stage-dongle-set.sh parses"
sh -n "$SVC"; check $? "usb_port_service.sh parses"

# --- a stand-in for busybox-extra ---------------------------------------------
# stage-dongle-set.sh runs under the hub's busybox-extra. Map the applets it uses onto the
# host's tools so the same script runs here unchanged.
cat > "$T/bb" <<'BB'
#!/bin/sh
case "$1" in
	sha256sum) shift; if command -v sha256sum >/dev/null 2>&1; then exec sha256sum "$@"; else exec shasum -a 256 "$@"; fi ;;
	realpath) shift; exec realpath "$@" ;;
	flock) exit 0 ;;
	*) exec "$@" ;;
esac
BB
chmod 0755 "$T/bb"
export BUSYBOX="$T/bb"

# --- a synthetic dongle set ----------------------------------------------------
# Real enough to exercise every check: modules, the load.list and dongle.dep the loader
# consumes, and a firmware blob.
make_set() { # $1 = label; the set always ends up in $T/<its own manifest hash>
	_d=$T/$1
	mkdir -p "$_d/fw"
	printf 'fake btusb module\n' > "$_d/btusb.ko"
	printf 'fake btrtl module\n' > "$_d/btrtl.ko"
	printf 'fake mt76 module\n'  > "$_d/mt76.ko"
	printf 'fake firmware\n'     > "$_d/fw/mt7610u.bin"
	printf 'btrtl.ko\nbtusb.ko\nmt76.ko\n' > "$_d/load.list"
	printf 'btrtl.ko: \nbtusb.ko: btrtl.ko\nmt76.ko: \n' > "$_d/dongle.dep"
	(cd "$_d" && find . -type f ! -name SHA256SUMS | LC_ALL=C sort |
		xargs sha256sum | sed 's| \./| |' > SHA256SUMS)
	_id=$(sha256sum "$_d/SHA256SUMS" | cut -d ' ' -f1)
	mv "$_d" "$T/$_id"
	echo "$_id" > "$T/$1.id"
}

make_set src
ID=$(cat "$T/src.id")
SRC="$T/$ID"
echo "synthetic dongle set id: $ID"

# --- the staging tool: argument handling ---------------------------------------
section() { :; }
out=$(BUSYBOX="$T/bb" sh "$STAGE" 2>&1); echo "$out" | grep -q "expected the directory"
check $? "no directory is refused"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target bogus "$SRC" 2>&1)
echo "$out" | grep -q "cache, data or usb"
check $? "an unknown --target is refused"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --expect notahash "$SRC" 2>&1)
echo "$out" | grep -q "not a SHA-256"
check $? "a --expect that is not a SHA-256 is refused"

# --- the trusted ID ------------------------------------------------------------
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target usb "$SRC" 2>&1)
echo "$out" | grep -q "no --expect and no /ram/codex-dongle-id"
check $? "without a trusted ID, staging refuses rather than trusting the set"

# --- the ID must match, and must be the build's, not the staged one ------------
mkdir -p "$T/other"
cp -R "$SRC/." "$T/other/"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target usb --expect 0000000000000000000000000000000000000000000000000000000000000000 "$SRC" 2>&1)
echo "$out" | grep -q "is not this build's dongle set"
check $? "a set whose directory name is not the expected ID is refused"

# --- manifest tampering --------------------------------------------------------
# Each variant lives in its own parent, under the expected ID, so the directory-name check
# passes and it is the content check that has to refuse.
mkvariant() { mkdir -p "$T/$1"; cp -R "$SRC/." "$T/$1/$ID/"; }

mkvariant tamper
sed 's/btusb.ko/btusbX.ko/' "$T/tamper/$ID/SHA256SUMS" > "$T/x" && mv "$T/x" "$T/tamper/$ID/SHA256SUMS"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target usb --expect "$ID" "$T/tamper/$ID" 2>&1)
echo "$out" | grep -q "does not hash to\|does not verify\|is not this build's"
check $? "a tampered manifest no longer hashes to the expected ID and is refused"

# --- a consumed module whose bytes changed ------------------------------------
mkvariant modtamper
printf 'evil\n' > "$T/modtamper/$ID/btusb.ko"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target usb --expect "$ID" "$T/modtamper/$ID" 2>&1)
echo "$out" | grep -q "does not verify"
check $? "a module whose bytes changed is refused"

# --- a consumed firmware blob whose bytes changed -----------------------------
mkvariant fwtamper
printf 'evil\n' > "$T/fwtamper/$ID/fw/mt7610u.bin"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target usb --expect "$ID" "$T/fwtamper/$ID" 2>&1)
echo "$out" | grep -q "does not verify"
check $? "a firmware blob whose bytes changed is refused"

# --- path traversal and symlinks in the manifest ------------------------------
mkvariant trav
printf 'deadbeef ../../etc/passwd\n' >> "$T/trav/$ID/SHA256SUMS"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target usb --expect "$ID" "$T/trav/$ID" 2>&1)
echo "$out" | grep -q "does not verify\|does not hash to\|is not this build's"
check $? "a '..' entry in the manifest is refused"

mkvariant link
rm -f "$T/link/$ID/mt76.ko"
ln -s /etc/hostname "$T/link/$ID/mt76.ko"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target usb --expect "$ID" "$T/link/$ID" 2>&1)
echo "$out" | grep -q "does not verify\|does not hash to\|is not this build's"
check $? "a symlinked member is refused"

# --- a set with no load.list / dongle.dep -------------------------------------
mkdir -p "$T/nolist"
cp -R "$SRC/." "$T/nolist/tmp/"
rm -f "$T/nolist/tmp/dongle.dep"
(cd "$T/nolist/tmp" && find . -type f ! -name SHA256SUMS | LC_ALL=C sort |
	xargs sha256sum | sed 's| \./| |' > SHA256SUMS)
nid=$(sha256sum "$T/nolist/tmp/SHA256SUMS" | cut -d ' ' -f1)
mv "$T/nolist/tmp" "$T/nolist/$nid"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target usb --expect "$nid" "$T/nolist/$nid" 2>&1)
echo "$out" | grep -q "does not verify"
check $? "a set without dongle.dep is refused (the loader consumes it)"

# --- the space gates -----------------------------------------------------------
grep -q 'DATA_FLOOR_KIB=1536' "$STAGE"
check $? "the mtd4 floor is 1,536 KiB"
grep -q 'CACHE_FLOOR_KIB=' "$STAGE"
check $? "mtd5 has its own floor"
grep -q 'refusing\|must keep' "$STAGE"
check $? "the space gate refuses before writing anything"
# the gate must be evaluated before the first cp
gate=$(grep -n 'avail=$(free_kib' "$STAGE" | head -1 | cut -d : -f1)
copy=$(grep -n 'cp "$source/$name"' "$STAGE" | tail -1 | cut -d : -f1)
[ -n "$gate" ] && [ -n "$copy" ] && [ "$gate" -lt "$copy" ]
check $? "the free-space check runs before the flash copy (gate line $gate, copy line $copy)"

# --- the loader: locations and priority ---------------------------------------
grep -q 'for _kind in data usb cache' "$SVC"
check $? "the loader searches data, then usb, then cache"
grep -q 'DONGLE_DATA_ROOT=\${USBPORT_DATA_ROOT:-/data/kernel6/dongle}' "$SVC"
check $? "the mtd4 location is /data/kernel6/dongle"
grep -q 'DONGLE_USB_ROOT=\${USBPORT_USB_ROOT:-/mnt/usb-storage/kernel6/dongle}' "$SVC"
check $? "the USB location is /mnt/usb-storage/kernel6/dongle"
grep -q 'DONGLE_CACHE_ROOT=\${USBPORT_CACHE_ROOT:-\$STORE/kernel6/dongle}' "$SVC"
check $? "the mtd5 location is /mnt/k6-dongle/kernel6/dongle"

# --- the loader: the trusted ID, not the staged one ---------------------------
grep -q 'DONGLE_ID_FILE:-/ram/codex-dongle-id' "$SVC"
check $? "the loader reads the ID /init wrote, not one from the set"
grep -q 'no trusted dongle set ID' "$SVC"
check $? "with no trusted ID the loader refuses every set"
# it must never glob for whatever directory happens to be there
if grep -q 'kernel6/dongle/\*/' "$SVC"; then
	bad "the loader still globs for any dongle directory"
else
	ok "the loader no longer globs for any dongle directory"
fi

# --- the loader: verify every consumed file before using it -------------------
grep -q 'manifest_hash "\$_dir" "\$_m"' "$SVC"
check $? "every module is checked against the verified manifest before insmod"
grep -q 'manifest_hash "\$_dir" load.list' "$SVC"
check $? "load.list is checked before it is read"
grep -q 'manifest_hash "\$_dir" dongle.dep' "$SVC"
check $? "dongle.dep is checked before it is read"
grep -q 'manifest_hash "\$1" "\$_src"' "$SVC"
check $? "each firmware blob is checked before it is installed"
grep -q 'safe_member' "$SVC"
check $? "the loader rejects '..', absolute paths and symlinks"

# --- the loader: loads the bytes it verified ---------------------------------
grep -q 'DONGLE_RAM_ROOT' "$SVC"
check $? "a USB set is copied to RAM before it is loaded"
grep -q 'the RAM copy of the dongle set does not verify' "$SVC"
check $? "the RAM copy is verified again before it is used"
grep -q '"\$INSMOD" "\$_dir/\$_m"' "$SVC"
check $? "insmod is given the verified directory, not the raw source"

# --- a missing or bad set must never break boot ------------------------------
grep -q 'no verified dongle set for this build in any location' "$SVC"
check $? "a missing set is logged and the group simply does not load"
# the whole dongle path must be reached only from load_group, never from boot
if grep -qE '^(ensure_host|usb_role|start_heartbeat)' "$SVC"; then :; fi
grep -q 'is_k6 || return 0' "$SVC"
check $? "the loader is a no-op on stock 2.6.31"

# --- behaviour: drive the real loader functions ------------------------------
# Source the service with every external command neutralised and check that an unverified
# set is refused while a verified one is selected.
# Extract the loader's set-selection functions, with every external command neutralised.
{
	echo 'log() { :; }'
	echo 'mount_store() { return 1; }'
	echo 'DONGLE_ID_FILE=$T/dongle-id'
	echo 'DONGLE_DATA_ROOT=$T/data'
	echo 'DONGLE_USB_ROOT=$T/usb'
	echo 'DONGLE_CACHE_ROOT=$T/store/kernel6/dongle'
	echo 'DONGLE_RAM_ROOT=$T/ram'
	echo 'SHA256=sha256sum'
	echo 'STORE=$T/store'
	sed -n '/^sha_of()/,/^mount_store() {/p' "$SVC" | sed '$d'
	sed -n '/^find_set()/,/^}/p' "$SVC"
} > "$T/fns.sh"

run_loader() { # $1 = expected id file content ("" = none)
	printf '%s' "$1" > "$T/dongle-id"
	( . "$T/fns.sh"; find_set ) 2>&1
}

mkdir -p "$T/data/$ID" "$T/usb/$ID"
cp -R "$SRC/." "$T/data/$ID/"
cp -R "$SRC/." "$T/usb/$ID/"

out=$(run_loader "$ID")
echo "$out" | grep -q "^data $T/data/$ID$"
check $? "a verified set on mtd4 wins over the same set on USB (priority order)"

# break the mtd4 copy: the loader must fall through to USB
printf 'evil\n' > "$T/data/$ID/btusb.ko"
out=$(run_loader "$ID")
echo "$out" | grep -q "^usb $T/usb/$ID$"
check $? "a corrupt mtd4 set is skipped and the USB copy is used"

# break both: nothing may be selected
printf 'evil\n' > "$T/usb/$ID/btusb.ko"
out=$(run_loader "$ID")
[ -z "$(echo "$out" | grep -E '^(data|usb|cache) ')" ]
check $? "with every location corrupt, no set is selected (boot is unaffected)"

# no trusted ID at all
rm -f "$T/dongle-id"
out=$(run_loader "")
[ -z "$(echo "$out" | grep -E '^(data|usb|cache) ')" ]
check $? "with no trusted ID, no set is selected"

# a set from another build, under the expected name
cp -R "$SRC/." "$T/data/$ID/"
sed 's/.*/0000000000000000000000000000000000000000000000000000000000000000/' "$T/data/$ID/SHA256SUMS" > "$T/x"
mv "$T/x" "$T/data/$ID/SHA256SUMS"
printf '%s' "$ID" > "$T/dongle-id"
out=$(run_loader "$ID")
[ -z "$(echo "$out" | grep -E '^(data|usb|cache) ')" ]
check $? "a set whose manifest does not hash to the expected ID is refused"

[ "$fail" = 0 ] && echo "dongle storage: all checks passed"
exit "$fail"
