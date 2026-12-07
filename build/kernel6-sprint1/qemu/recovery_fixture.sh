#!/bin/sh
# Prepare a private mtd4 copy with the recovery services' real inputs and test-only keys.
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
: > .restore-stock-data
sync
cd /
umount /mnt/data
echo 'RESULT recovery_fixture=OK'
while :; do sleep 60; done
