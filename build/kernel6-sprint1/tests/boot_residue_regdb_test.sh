#!/bin/sh
# Host test of the two 6.18 boot fixes (audit WP4 and WP3):
#   * regulatory.db is in the stage-2 initramfs at /lib/firmware, where cfg80211
#     asks for it at module init, before /init pivots to the overlay;
#   * the stock 2.6.31 module lists and the normal-boot ifup eth1 / wlanconfig
#     lines do nothing on 6.x and are unchanged on 2.6.31.
#
#   sh build/kernel6-sprint1/tests/boot_residue_regdb_test.sh
#
# It fails on next before the fix (the three lines run on 6.18, the slim root
# keeps the 2.6.31 lists, the initramfs has no /lib/firmware) and passes after.
set -u
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
K6="$HERE/.."
REPO="$K6/../.."
RCS="$REPO/payload/scripts/rcS.local"
LIST="$K6/initramfs/init.list"
BUILD="$K6/build.sh"
SLIM="$K6/tools/build-slim-root.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/boot-residue.XXXXXX")
trap 'rm -rf "$T"' EXIT HUP INT TERM
fail=0
ok() { echo "ok   - $1"; }
bad() { echo "FAIL - $1"; fail=1; }
check() { if [ "$1" = 0 ]; then ok "$2"; else bad "$2"; fi; }

[ -f "$RCS" ] || { echo "FAIL - no $RCS"; exit 1; }
[ -f "$LIST" ] || { echo "FAIL - no $LIST"; exit 1; }

# 1. WP4: the stage-2 initramfs carries regulatory.db where the kernel's
#    firmware loader looks for it (the initramfs is still the root when
#    cfg80211 is loaded).
grep -q '^dir /lib/firmware ' "$LIST"
check $? "init.list creates /lib/firmware in the stage-2 initramfs"
grep -q '^file /lib/firmware/regulatory.db regulatory.db ' "$LIST"
check $? "init.list carries regulatory.db at /lib/firmware"

# 2. WP4: every initramfs build stages the file init.list names into the build
#    directory (the kernel's gen_init_cpio reads it from there).
awk '/^build_initramfs\(\) \{/ { in_fn = 1 }
     in_fn && /^[[:space:]]*fetch_regdb "\$b"$/ { found = 1 }
     in_fn && /^\}/ { if (found) exit 0; exit 1 }
     END { if (!in_fn) exit 1 }' "$BUILD"
check $? "build.sh stages regulatory.db into the build dir of every initramfs"
grep -q 'cp "\$DL/fw-regulatory.db" "\$1/regulatory.db"' "$BUILD"
check $? "fetch_regdb copies the pinned regulatory.db under the name init.list asks for"

# 3. WP3: the slim root's /etc/modules and /etc/modules.wlan list no module, and
#    build-slim-root.sh installs them over the stock 2.6.31 lists.
for f in etc/modules etc/modules.wlan; do
	if [ ! -f "$K6/slim-root-files/$f" ]; then
		bad "slim-root-files/$f is missing"
		continue
	fi
	listed=$(grep -v '^[[:space:]]*#' "$K6/slim-root-files/$f" | grep -c '[^[:space:]]')
	[ "$listed" = 0 ]
	check $? "slim-root-files/$f lists no module"
	grep -q "install -m 0644 \"\$K6DIR/slim-root-files/$f\" \"\$ROOT/$f\"" "$SLIM"
	check $? "build-slim-root.sh installs slim-root-files/$f over the stock list"
done

# 4. WP3: the normal boot path of rcS.local, run under /bin/sh with the commands
#    it calls stubbed. On 6.x the stock 2.6.31 module list, the MadWifi
#    wlanconfig and eth1 are skipped; on 2.6.31 all three still run.
sed -n '/# start ethernet dhcp for development boards/,/\/usr\/bin\/netmonitor &/p' "$RCS" > "$T/block.raw"
[ -s "$T/block.raw" ]
check $? "rcS.local's normal boot path was found"
sed -e "s#/sbin/wlanconfig#$T/wlanconfig#" \
    -e "s#/usr/sbin/wpa_supplicant#$T/wpa_supplicant#" \
    -e "s#/usr/bin/netmonitor#$T/netmonitor#" "$T/block.raw" > "$T/block"
for c in wlanconfig wpa_supplicant netmonitor; do
	printf '#!/bin/sh\necho "%s $*" >> "%s/log"\n' "$c" "$T" > "$T/$c"
	chmod 0755 "$T/$c"
done

run() { # $1 kernel release
	: > "$T/log"
	cat > "$T/run.sh" <<EOF
uname() { echo "$1"; }
ifup() { echo "ifup \$*" >> "$T/log"; }
load_modules() { echo "load_modules \$*" >> "$T/log"; }
. "$T/block"
wait
EOF
	sh "$T/run.sh" > /dev/null 2>&1
}

run 6.18.65-harmony-k6s2
! grep -q '^ifup eth1' "$T/log"
check $? "6.18: no ifup eth1 in the normal boot path"
! grep -q '^load_modules /etc/modules.wlan' "$T/log"
check $? "6.18: no load_modules /etc/modules.wlan in the normal boot path"
! grep -q '^wlanconfig ' "$T/log"
check $? "6.18: no wlanconfig in the normal boot path"
grep -q '^wpa_supplicant ' "$T/log" && grep -q '^netmonitor ' "$T/log"
check $? "6.18: the supplicant and netmonitor still start"

run 2.6.31-g89d565c
grep -q '^ifup eth1' "$T/log"
check $? "2.6.31: ifup eth1 still runs"
grep -q '^load_modules /etc/modules.wlan' "$T/log"
check $? "2.6.31: load_modules /etc/modules.wlan still runs"
grep -q '^wlanconfig ath0 create wlandev wifi0 wlanmode sta' "$T/log"
check $? "2.6.31: wlanconfig still runs"

[ "$fail" = 0 ] && echo "boot residue and regulatory.db: all checks passed"
exit "$fail"
