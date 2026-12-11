#!/bin/sh
# Host test of the 6.18 BlueZ "Write Class" fix: /init bind-mounts a wrapper over
# /usr/sbin/bluetoothd that execs the real binary with "-P mgmtops" (BlueZ 4.101's
# --noplugin: drop the mgmtops plugin, keep hciops, which is the 2.6.31 behaviour and
# the one under which hal's Write Class 0x002540 sticks).
#
#   sh build/kernel6-sprint1/tests/bluetoothd_wrapper_test.sh
#
# It checks the contract, not the mount: the wrapper text is extracted from init.c (so
# the test fails if the wrapper changes), it must be a /bin/sh script, it must exec the
# bind-mounted real binary with -P mgmtops first and hal's/rcS's own arguments after,
# and it must not modify the stock squashfs.
set -u
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
INIT="$HERE/../initramfs/init.c"
HDR="$HERE/../initramfs/bluetoothd-wrapper.h"
T=$(mktemp -d "${TMPDIR:-/tmp}/bt-wrapper.XXXXXX")
trap 'rm -rf "$T"' EXIT HUP INT TERM
fail=0
ok() { echo "ok   - $1"; }
bad() { echo "FAIL - $1"; fail=1; }
check() { if [ "$1" = 0 ]; then ok "$2"; else bad "$2"; fi; }

[ -f "$INIT" ] || { echo "FAIL - no $INIT"; exit 1; }
[ -f "$HDR" ] || { echo "FAIL - no $HDR"; exit 1; }

# 1. The wrapper is exactly the bytes init.c writes: read them from the shared header.
sed -n '/^#define BT_WRAPPER_SCRIPT/,/^$/p' "$HDR" |
	sed -e 's/^#define BT_WRAPPER_SCRIPT *\\$//' \
	    -e 's/^[[:space:]]*"//' \
	    -e 's/"[[:space:]]*\\$//' \
	    -e 's/"[[:space:]]*$//' \
	    -e 's/\\n$//' \
	    -e 's/\\"/"/g' |
	grep -v '^$' > "$T/bluetoothd"
chmod 0755 "$T/bluetoothd"
grep -q 'BT_WRAPPER_SCRIPT' "$INIT"
check $? "init.c writes the wrapper from the shared header"

head -1 "$T/bluetoothd" | grep -q '^#!/bin/sh$'
check $? "the wrapper is a /bin/sh script (the stock rootfs has /bin/sh, rcS uses it)"

# 2. It execs the bind-mounted real binary, never the shadowed path.
grep -q '^exec /ram/bluetoothd.real -P mgmtops "\$@"$' "$T/bluetoothd"
check $? 'the wrapper execs /ram/bluetoothd.real -P mgmtops "$@"'

# 3. The real binary is the one bound from the stock squashfs, not a copy: init.c binds
#    /newroot/usr/sbin/bluetoothd to /ram/bluetoothd.real before shadowing it.
grep -q 'mount(BT_TARGET, BT_REAL, NULL, MS_BIND, NULL)' "$INIT"
check $? "the real binary is bind-mounted to a second path before it is shadowed"
grep -q '#define BT_REAL.*"/ram/bluetoothd.real"' "$INIT"
check $? "the wrapper's target is the /ram tmpfs (never flash)"

# 4. Behaviour: exec the wrapper against a fake bluetoothd and read the argv it got.
mkdir -p "$T/ram"
cat > "$T/ram/bluetoothd.real" <<'EOF'
#!/bin/sh
echo "argv:$*"
EOF
chmod 0755 "$T/ram/bluetoothd.real"
sed "s#/ram/bluetoothd.real#$T/ram/bluetoothd.real#" "$T/bluetoothd" > "$T/bt"
chmod 0755 "$T/bt"
got=$(sh "$T/bt" 2>&1)
[ "$got" = "argv:-P mgmtops" ]
check $? "stock rcS's argument-less start becomes '-P mgmtops' (got: $got)"

got=$(sh "$T/bt" -d -n 2>&1)
[ "$got" = "argv:-P mgmtops -d -n" ]
check $? "extra arguments are forwarded after -P mgmtops, in order (got: $got)"

# 5. -P is BlueZ 4.101's --noplugin ("Specify plugins not to load"), so "-P mgmtops"
#    disables mgmtops and leaves hciops. Assert the option table of the stock binary.
BTD=${BLUETOOTHD_BIN:-}
if [ -n "$BTD" ] && [ -f "$BTD" ]; then
	strings "$BTD" | grep -q '^Specify plugins not to load$'
	check $? "$BTD documents -P as noplugin"
	strings "$BTD" | grep -qx '4\.101'
	check $? "$BTD is BlueZ 4.101"
	strings "$BTD" | grep -qx 'mgmtops'
	check $? "$BTD carries the mgmtops plugin that -P disables"
else
	echo "skip - no BLUETOOTHD_BIN; the stock binary's option table was not checked"
fi

# 6. The stock squashfs is never written: only MS_BIND mounts, no open(O_WRONLY) on the
#    target, and the whole thing is skipped on malta and when bluetoothd is absent.
if grep -n 'BT_TARGET' "$INIT" | grep -q 'O_WRONLY\|O_RDWR'; then
	bad "init.c writes to $BT_TARGET"
else
	ok "init.c never opens the stock bluetoothd for writing"
fi
grep -q 'if (malta)' "$INIT"
check $? "the wrapper is skipped on malta (QEMU rootfs has no bluetoothd)"
grep -q 'access(BT_TARGET, F_OK)' "$INIT"
check $? "the wrapper is skipped when the root has no /usr/sbin/bluetoothd"

# 7. It runs before stock init, so bluetoothd never starts in mgmtops mode and never
#    races hal (rcS starts bluetoothd, sleeps 1 s, then starts hal).
awk '/bind_bluetoothd_mgmtops\(malta\);/ { found = 1 }
     /execve\(init_argv\[0\]/ { if (found) exit 0; exit 1 }
     END { if (!found) exit 1 }' "$INIT"
check $? "the wrapper is bound before execve(/sbin/init)"

# 8. hal's own start is untouched: rcS still runs the absolute path.
grep -q '"/usr/sbin/bluetoothd"' "$INIT"
check $? "the shadowed path is the absolute one stock rcS runs"

[ "$fail" = 0 ] && echo "bluetoothd wrapper: all checks passed"
exit "$fail"
