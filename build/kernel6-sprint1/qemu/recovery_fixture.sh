#!/bin/sh
# Prepare a private mtd4 copy with the recovery services' real inputs and test-only keys,
# plus recursive directory merge, overlayfs 0:0 whiteout, and trusted.overlay.* xattr fixtures.
set -eu
export PATH=/bin
if [ "${1:-restore}" != network-only ]; then
    mount -t proc proc /proc
    mount -t devtmpfs dev /dev
fi
mount -t jffs2 /dev/mtdblock4 /mnt/data
cd /mnt/data
if [ ! -d upper ]; then
    mkdir upper work
    for name in * .[!.]* ..?*; do
        [ -e "$name" ] || [ -L "$name" ] || continue
        case "$name" in upper|work) continue ;; esac
        mv "$name" upper/
    done
fi

mkdir -p upper/home/root/.ssh upper/etc/dropbear
cat > upper/etc/wpa_supplicant.conf <<'EOF'
ctrl_interface=/var/run/wpa_supplicant
network={
    ssid="Sprint1f-QEMU"
    psk="sprint1f-fixture-only"
    proto=RSN
}
EOF
db=/fixture/dropbearmulti
"$db" dropbearkey -t ed25519 -f upper/.qemu-client-key > /tmp/client-key
grep '^ssh-ed25519 ' /tmp/client-key > upper/home/root/.ssh/authorized_keys
rm -f upper/etc/dropbear/dropbear_ed25519_host_key
"$db" dropbearkey -t ed25519 -f upper/etc/dropbear/dropbear_ed25519_host_key > /tmp/host-key
mkdir -p upper/data/rootssh/bin
rm -f upper/data/rootssh/bin/dropbearmulti
cp "$db" upper/data/rootssh/bin/dropbearmulti

if [ "${1:-restore}" = network-only ]; then
    sync
    cd /
    umount /mnt/data
    exit 0
fi

# One entry fully moved and one rename with both links surviving, as after an interrupted move.
echo completed > .qemu-already-flat
echo resume > upper/.qemu-resume
ln upper/.qemu-resume .qemu-resume
ln -s /nonexistent upper/.qemu-dangling
echo upper > upper/.qemu-collision
echo top > .qemu-collision

# Recursive directory merge + nested collision + overlayfs 0:0 whiteout + trusted.overlay.* xattrs.
mkdir -p etc upper/etc/nested upper/etc/.qemu-opaque-dir
echo from-top > etc/.qemu-top-file
echo from-upper > upper/etc/.qemu-upper-file
echo deep > upper/etc/nested/deep.txt
echo nested-top > etc/.qemu-nested-collision
echo nested-upper > upper/etc/.qemu-nested-collision
mknod upper/etc/.qemu-wh-target c 0 0
echo inside-opaque > upper/etc/.qemu-opaque-dir/inside.txt
/fixture/xattr-check set upper/etc/.qemu-opaque-dir trusted.overlay.opaque y
/fixture/xattr-check set upper/etc trusted.overlay.impure y
/fixture/xattr-check set upper/etc/.qemu-upper-file trusted.overlay.origin test

: > .restore-stock-data
sync
cd /
umount /mnt/data
echo 'RESULT recovery_fixture=OK'
while :; do sleep 60; done
