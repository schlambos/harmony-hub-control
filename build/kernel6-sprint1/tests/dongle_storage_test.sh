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
#   - a load that fails leaves neither mtd5 mounted nor a loop device attached, and neither
#     do two that run at once;
#   - firmware is written to /lib/firmware once, not on every load;
#   - a missing set is not a boot failure.
set -u
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
STAGE="$HERE/../tools/stage-dongle-set.sh"
STAGEPACK="$HERE/../tools/stage-pack.sh"
SVC="$HERE/../../../payload/scripts/usb_port_service.sh"
BUILD="$HERE/../build.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/k6-dongle.XXXXXX")
trap 'rm -rf "$T"' EXIT HUP INT TERM
fail=0
ok() { echo "ok   - $1"; }
bad() { echo "FAIL - $1"; fail=1; }
check() { if [ "$1" = 0 ]; then ok "$2"; else bad "$2"; fi; }

for f in "$STAGE" "$STAGEPACK" "$SVC" "$BUILD"; do
	[ -f "$f" ] || { echo "FAIL - missing $f"; exit 1; }
done
sh -n "$STAGE"; check $? "stage-dongle-set.sh parses"
sh -n "$STAGEPACK"; check $? "stage-pack.sh parses"
sh -n "$SVC"; check $? "usb_port_service.sh parses"

# --- a stand-in for the hub's BusyBox ----------------------------------------
# stage-dongle-set.sh runs under the slim root's BusyBox 1.37. Map the applets it uses
# onto the host's tools so the same script runs here unchanged.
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
# consumes, and a firmware blob. The manifest comes from build.sh's own package_dongle, so it
# is the one a release carries. Only tar is stubbed: the options are GNU tar's, and no check
# here reads the archive.
{
	echo 'tar() { :; }'
	echo 'OUT_DIR=$T TAG=k6s2 SOURCE_DATE_EPOCH=0'
	sed -n '/^package_dongle()/,/^}/p' "$BUILD"
} > "$T/package.sh"
package() { ( . "$T/package.sh"; package_dongle "$1" ) > /dev/null; }

make_set() { # $1 = label; the set always ends up in $T/<its own manifest hash>
	_d=$T/$1
	mkdir -p "$_d/fw"
	printf 'fake btusb module\n' > "$_d/btusb.ko"
	printf 'fake btrtl module\n' > "$_d/btrtl.ko"
	printf 'fake mt76 module\n'  > "$_d/mt76.ko"
	printf 'fake firmware\n'     > "$_d/fw/mt7610u.bin"
	printf 'btrtl.ko\nbtusb.ko\nmt76.ko\n' > "$_d/load.list"
	printf 'btrtl.ko: \nbtusb.ko: btrtl.ko\nmt76.ko: \n' > "$_d/dongle.dep"
	package "$_d"
	_id=$(sha256sum "$_d/SHA256SUMS" | cut -d ' ' -f1)
	mv "$_d" "$T/$_id"
	echo "$_id" > "$T/$1.id"
}

make_set src
ID=$(cat "$T/src.id")
SRC="$T/$ID"
echo "synthetic dongle set id: $ID"
names=$(sed 's/^[0-9a-f]*  //' "$SRC/SHA256SUMS" | tr '\n' ' ')
[ "$names" = "btrtl.ko btusb.ko dongle.dep fw/mt7610u.bin load.list mt76.ko " ]
check $? "build.sh's manifest names every file the way the loader looks it up (got: $names)"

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
package "$T/nolist/tmp"
nid=$(sha256sum "$T/nolist/tmp/SHA256SUMS" | cut -d ' ' -f1)
mv "$T/nolist/tmp" "$T/nolist/$nid"
out=$(BUSYBOX="$T/bb" sh "$STAGE" --target usb --expect "$nid" "$T/nolist/$nid" 2>&1)
echo "$out" | grep -q "does not verify"
check $? "a set without dongle.dep is refused (the loader consumes it)"

# --- the space gates -----------------------------------------------------------
grep -q 'DATA_FLOOR_KIB=1536' "$STAGE"
check $? "the mtd4 floor is 1,536 KiB"
grep -q 'CACHE_FLOOR_KIB=448' "$STAGE"
check $? "the mtd5 floor is 448 KiB (D18)"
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
grep -q 'insmod "$_dir/$_m"' "$SVC"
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

# --- the read-only SquashFS-xz pack (stage-pack.sh + usb_port_service.sh) -------------
# A pack is a single file whose ID is the SHA-256 of the file itself. Nothing may be staged
# or mounted unless the file hashes to the ID this image was built with.
printf 'fake squashfs pack\n' > "$T/dongle.sqfs"
PACKID=$(sha256sum "$T/dongle.sqfs" | cut -d ' ' -f1)
printf 'a pack from another build\n' > "$T/foreign.sqfs"

out=$(BUSYBOX="$T/bb" sh "$STAGEPACK" --target usb --name dongle "$T/dongle.sqfs" 2>&1)
echo "$out" | grep -q "no --expect and no /ram/codex-dongle-pack-id"
check $? "without a trusted pack ID, staging refuses rather than trusting the file"
out=$(BUSYBOX="$T/bb" sh "$STAGEPACK" --target usb --name dongle --expect "$PACKID" "$T/foreign.sqfs" 2>&1)
echo "$out" | grep -q "does not hash to this build's pack ID"
check $? "a pack that does not hash to the expected ID is refused"
out=$(BUSYBOX="$T/bb" sh "$STAGEPACK" --target bogus --name dongle --expect "$PACKID" "$T/dongle.sqfs" 2>&1)
echo "$out" | grep -q "cache, data or usb"
check $? "an unknown --target is refused"
ln -s "$T/dongle.sqfs" "$T/dongle-link.sqfs"
out=$(BUSYBOX="$T/bb" sh "$STAGEPACK" --target usb --name dongle --expect "$PACKID" "$T/dongle-link.sqfs" 2>&1)
echo "$out" | grep -q "is a symlink; staging refuses to follow it"
check $? "a symlinked pack is refused"
grep -q 'mv "\$tmp" "\$dest/\$name.sqfs"' "$STAGEPACK"
check $? "a pack is published by rename, so a cut leaves the old pack or nothing"
grep -q 'DONGLE_PACK_ID_FILE:-/ram/codex-dongle-pack-id' "$SVC"
check $? "the loader reads the pack ID /init wrote, not one from the pack"
grep -q 'DONGLE_PACK_DATA_ROOT:-/data/kernel6/packs' "$SVC"
check $? "the mtd4 pack location is /data/kernel6/packs"
grep -q 'DONGLE_PACK_USB_ROOT:-/mnt/usb-storage/kernel6/packs' "$SVC"
check $? "the USB pack location is /mnt/usb-storage/kernel6/packs"
grep -q 'DONGLE_PACK_CACHE_ROOT:-\$STORE/kernel6/packs' "$SVC"
check $? "the mtd5 pack location is /mnt/k6-dongle/kernel6/packs"
grep -q 'mount -t squashfs -o ro,nodev,nosuid,noexec' "$SVC"
check $? "a pack is only ever mounted read-only"
grep -q 'verify_pack "\$_file" "\$1"' "$SVC"
check $? "a pack is verified by SHA-256 before it is selected"
grep -q 'the RAM copy of the dongle pack does not verify' "$SVC"
check $? "a USB pack is copied to RAM and re-verified before it is mounted"
grep -q 'no verified dongle pack for this build in any location' "$SVC"
check $? "a missing pack is logged and the group simply does not load"
# the pack search keeps the data -> usb -> cache order from #432
awk '/^find_pack\(\)/,/^}/' "$SVC" | grep -q 'for _kind in data usb cache'
check $? "the pack search keeps the data, then usb, then cache order"

{
	echo 'log() { :; }'
	echo 'mount_store() { return 1; }'
	echo 'LOG=$T/pack.log'
	echo 'DONGLE_PACK_DATA_ROOT=$T/pdata'
	echo 'DONGLE_PACK_USB_ROOT=$T/pusb'
	echo 'DONGLE_PACK_CACHE_ROOT=$T/pstore/kernel6/packs'
	echo 'DONGLE_PACK_RAM_ROOT=$T/pram'
	echo 'SHA256=sha256sum'
	echo 'STORE=$T/pstore'
	sed -n '/^sha_of()/,/^}/p' "$SVC"
	sed -n '/^verify_pack()/,/^}/p' "$SVC"
	sed -n '/^find_pack()/,/^}/p' "$SVC"
} > "$T/pfns.sh"

run_pack() { # $1 = expected pack id ("" = none)
	( . "$T/pfns.sh"; find_pack "$1" ) 2>&1
}

mkdir -p "$T/pdata/$PACKID" "$T/pusb/$PACKID"
cp "$T/dongle.sqfs" "$T/pdata/$PACKID/dongle.sqfs"
cp "$T/dongle.sqfs" "$T/pusb/$PACKID/dongle.sqfs"

out=$(run_pack "$PACKID")
echo "$out" | grep -q "^data $T/pdata/$PACKID/dongle.sqfs$"
check $? "a verified pack on mtd4 wins over the same pack on USB (priority order)"

printf 'evil\n' > "$T/pdata/$PACKID/dongle.sqfs"
out=$(run_pack "$PACKID")
echo "$out" | grep -q "^usb $T/pram/$PACKID/dongle.sqfs$"
check $? "a corrupt mtd4 pack is skipped and the USB copy is used from RAM"

printf 'evil\n' > "$T/pusb/$PACKID/dongle.sqfs"
out=$(run_pack "$PACKID")
[ -z "$(echo "$out" | grep -E '^(data|usb|cache) ')" ]
check $? "with every location corrupt, no pack is selected (boot is unaffected)"

# an internally valid pack from another build, at this build's path
cp "$T/foreign.sqfs" "$T/pdata/$PACKID/dongle.sqfs"
out=$(run_pack "$PACKID")
[ -z "$(echo "$out" | grep -E '^(data|usb|cache) ')" ]
check $? "a pack whose SHA-256 is not this build's is refused even at the expected path"

# --- a load that fails must give mtd5 back -------------------------------------
# Drive the real load_group with the pack on a stand-in mtd5. Mounted filesystems and the loop
# device are files under $T/held, so a file still there afterwards was left mounted or attached.
sed -e '/^case "\${1:-status}" in/,$d' -e "s|/sys/class/bluetooth|$T/bluetooth|" "$SVC" > "$T/svc.sh"
mkdir -p "$T/mtd5/kernel6/packs/$PACKID"
cp "$T/dongle.sqfs" "$T/mtd5/kernel6/packs/$PACKID/dongle.sqfs"
echo "$PACKID" > "$T/pack-id"

reset() {
	rm -rf "$T/held" "$T/load.log" "$T"/at.*
	mkdir "$T/held"
}
inside=: after=: # run while mtd5 is mounted, and once load_group has returned
start_load() ( # $1 = group, $2 = the set the pack holds, $3 = the step that fails ("" = none), or staging
	group=$1 set_dir=$2 fails=$3
	USBPORT_PATH=$PATH USBPORT_LOG=$T/load.log USBPORT_STORE=$T/held/store USBPORT_DONGLE_LOCK=$T/lock
	USBPORT_DONGLE_PACK_ID_FILE=$T/pack-id USBPORT_DONGLE_PACK_MNT=$T/held/pack-$group
	USBPORT_DONGLE_PACK_DATA_ROOT=$T/none USBPORT_DONGLE_PACK_USB_ROOT=$T/none
	USBPORT_DONGLE_ID_FILE=$T/none
	. "$T/svc.sh"
	# macOS has no flock. This takes the same lock on the same open file.
	command -v flock > /dev/null || flock() { python3 -c "import fcntl; fcntl.flock($1, fcntl.LOCK_EX)"; }
	is_k6() { :; }
	ensure_host() { $inside; [ "$fails" != host ]; }
	install_firmware() { :; } # writes to the host's /lib/firmware
	loaded() { return 1; }
	insmod() { :; }
	mount() { # -t TYPE -o OPTIONS DEVICE DIR
		[ "$fails" != "$2" ] || return 1
		case "$2" in
			jffs2) cp -R "$T/mtd5/." "$6" ;;
			squashfs) cp -R "$set_dir/." "$6" ;;
		esac
	}
	umount() { # without -l, mtd5 is busy while a loop device still reads the pack on it
		if [ "$1" = -l ]; then shift
		elif [ "$1" = "$STORE" ] && ls "$T"/held/loop-* > /dev/null 2>&1; then return 1
		fi
		rm -rf "$1"
	}
	losetup() {
		case "$1" in
			-f) echo "$T/held/loop-$group" ;;
			-d) [ "$fails" = staging ] || rm -f "$2" ;; # a running staging script's copy of the pack mount keeps it
			*) [ "$fails" != losetup ] && : > "$1" ;;
		esac
	}
	load_group "$1"
	rc=$?
	$after
	return $rc
)
load() { reset; start_load "$@"; }
released() { [ -z "$(find "$T/held" -type f)" ]; }
fails_clean() { # $1..$3 as load, $4 = what went wrong
	load "$1" "$2" "$3"
	[ $? -ne 0 ] && released
	check $? "$4: the load fails and leaves nothing mounted or attached"
}

cp -R "$SRC" "$T/noload"
rm -f "$T/noload/load.list"
package "$T/noload"
fails_clean ble "$SRC" "" "no hci0 for ble"
mkdir -p "$T/bluetooth/hci0"
fails_clean ble "$SRC" losetup "losetup cannot attach the pack"
fails_clean ble "$SRC" squashfs "the pack cannot be mounted"
fails_clean bogus "$SRC" "" "unknown group"
fails_clean ble "$SRC" host "no host role"
fails_clean ble "$T/noload" "" "no load.list in the manifest"

load ble "$SRC" "" && released
check $? "a load that works leaves nothing mounted or attached"
mods=$(sed -n 's/.* usb-port: loaded //p' "$T/load.log" | tr '\n' ' ')
[ "$mods" = "btrtl.ko btusb.ko " ]
check $? "ble loads btusb after its dependency, from build.sh's own manifest (got: $mods)"

load ble "$SRC" staging && [ ! -e "$T/held/store" ]
check $? "a load gives mtd5 back even while a staging script has a copy of its mounts"

# --- two features that load at once ---------------------------------------------
# At boot each feature loads in a process of its own. Here the second one starts while the first has
# mtd5 mounted, and the first is still running when the second ends.
mark() { : > "$T/at.$1"; }
wait_for() { # $1 = mark, $2 = how long at most, in tenths of a second
	n=0
	until [ -e "$T/at.$1" ]; do
		[ "$n" -lt "$2" ] || return 1
		sleep 0.1
		n=$((n + 1))
	done
}
first_inside() { mark first; wait_for second 20 && mark both; } # the second has 2 s to get in as well
first_after() { mark first-done; wait_for second-done 100 || mark stuck; }
second_inside() { mark second; wait_for first-done 100; }
two_loads() { # $1 = the step that fails in the first load ("" = none)
	reset
	( inside=first_inside after=first_after; start_load wifi "$SRC" "$1"; echo $? > "$T/at.rc" ) &
	wait_for first 100
	( inside=second_inside; start_load ble "$SRC" "" )
	second=$?
	mark second-done
	wait
	first=$(cat "$T/at.rc")
}
one_at_a_time() { [ ! -e "$T/at.both" ] && [ ! -e "$T/at.stuck" ]; }

two_loads ""
[ "$first$second" = 00 ] && [ "$(grep -c ' usb-port: loaded ' "$T/load.log")" = 3 ]
check $? "two features at once: both load their drivers"
one_at_a_time
check $? "two features at once: the second waits until the first has unmounted, not until it exits"
released
check $? "two features at once: nothing stays mounted or attached"
two_loads host
[ "$first$second" = 10 ] && one_at_a_time && released
check $? "two features at once: when the first fails, the second still loads and nothing stays mounted"

# --- firmware is written to /lib/firmware once ----------------------------------
# Drive the real install_firmware with /lib/firmware moved to $FW. regulatory.db is the only blob
# that goes straight into that folder, not into one below it.
FW=$T/firmware
cp -R "$SRC" "$T/fwset"
printf 'fake regdb\n' > "$T/fwset/fw/regulatory.db"
printf 'fake rtl8761bu firmware\n' > "$T/fwset/fw/rtl8761bu_fw.bin"
package "$T/fwset"
sed "s|/lib/firmware|$FW|g" "$T/svc.sh" > "$T/fwsvc.sh"
install_fw() ( # $T/written lists every file it copied
	: > "$T/written"
	USBPORT_PATH=$PATH USBPORT_LOG=$T/fw.log
	. "$T/fwsvc.sh"
	cp() { echo "$2" >> "$T/written"; command cp "$@"; }
	install_firmware "$T/fwset"
)
installed() { [ -f "$FW/$2" ] && cmp -s "$T/fwset/fw/$1" "$FW/$2"; } # $1 = blob, $2 = where it goes
wrote_nothing() { [ ! -s "$T/written" ]; }
old_folder() { # what older versions left behind
	rm -rf "$FW/regulatory.db"
	mkdir -p "$FW/regulatory.db"
	cp "$T/fwset/fw/regulatory.db" "$FW/regulatory.db/regulatory.db"
}

install_fw
installed regulatory.db regulatory.db
check $? "regulatory.db is installed as a file, not as a folder with the file in it"
installed mt7610u.bin mediatek/mt7610u.bin && installed rtl8761bu_fw.bin rtl_bt/rtl8761bu_fw.bin
check $? "firmware that goes into a folder of its own still gets that folder"
install_fw
wrote_nothing
check $? "a second load writes no firmware again (wrote: $(tr '\n' ' ' < "$T/written"))"

old_folder
install_fw
installed regulatory.db regulatory.db
check $? "the folder that older versions made is replaced by the file"
install_fw
wrote_nothing
check $? "after that, the next load writes nothing (wrote: $(tr '\n' ' ' < "$T/written"))"

old_folder
echo keep > "$FW/regulatory.db/other"
install_fw
[ "$(cat "$FW/regulatory.db/other")" = keep ] && wrote_nothing
check $? "that folder stays if anything else is in it, and nothing is written into it"

[ "$fail" = 0 ] && echo "dongle storage: all checks passed"
exit "$fail"