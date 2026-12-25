#!/bin/sh
# Layout R mtd2 USB CDC-NCM + HTTP + key-only Dropbear recovery /init.
# Runs 100% from RAM (initramfs): mounts flash partitions read-only only long
# enough to copy SSH keys, plus, only when the loader marked this boot as a
# genuine recovery-request handoff, one brief read-write store mount to
# clear the consumed request, then leaves zero MTD filesystems mounted.
export PATH=/sbin:/bin:/usr/sbin:/usr/bin
export HOME=/root

mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
# Guarantee FDs 0, 1, and 2 are open so daemonizing services (dropbear, httpd,
# udhcpd) never receive fd 0 for a listening socket and lose it in daemon().
exec </dev/null >/dev/null 2>&1
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mkdir -p /dev/pts /tmp /var/run /root/.ssh /etc/dropbear /sys/kernel/config /mnt/ro
mount -t devpts devpts /dev/pts
mount -t tmpfs -o mode=1777,size=24m tmpfs /tmp
mount -t configfs none /sys/kernel/config 2>/dev/null || true

log() {
    echo "k6-recovery: $*" > /dev/kmsg 2>/dev/null || echo "k6-recovery: $*"
}

log "Layout R mtd2 USB CDC-NCM recovery starting"

# Find an MTD partition index by exact label in /proc/mtd.
find_mtd() {
    while IFS= read -r _line; do
        case "$_line" in mtd[0-9]*:*) ;; *) continue ;; esac
        _dev=${_line%%:*}
        _lbl=${_line#*\"}
        _lbl=${_lbl%\"*}
        for _want in "$@"; do
            if [ "$_lbl" = "$_want" ]; then
                echo "${_dev#mtd}"
                return 0
            fi
        done
    done < /proc/mtd
    return 1
}

# Derive deterministic locally-administered MAC addresses from mfg Wi-Fi MAC
# (offset 0x1002 in mtd6 "mfg"), falling back to fixed locally-administered MACs.
DEV_MAC="02:48:61:72:6d:01"
HOST_MAC="02:48:61:72:6d:02"
SERIAL="harmony-recovery"
mfg_idx=$(find_mtd mfg 2>/dev/null || true)
if [ -n "$mfg_idx" ] && [ -r "/dev/mtd${mfg_idx}ro" ]; then
    # This BusyBox's od has no -A or -t. -b prints an offset, the six bytes in octal, and the end offset.
    set -- $(dd if="/dev/mtd${mfg_idx}ro" bs=1 skip=4098 count=6 2>/dev/null | od -b)
    hex=$(printf '%02x' "0$2" "0$3" "0$4" "0$5" "0$6" "0$7")
    if [ $# -eq 8 ] && [ "$hex" != "ffffffffffff" ] && [ "$hex" != "000000000000" ]; then
        b2=$(echo "$hex" | cut -c3-4)
        b3=$(echo "$hex" | cut -c5-6)
        b4=$(echo "$hex" | cut -c7-8)
        b5=$(echo "$hex" | cut -c9-10)
        b6=$(echo "$hex" | cut -c11-12)
        DEV_MAC="02:${b2}:${b3}:${b4}:${b5}:${b6}"
        HOST_MAC="06:${b2}:${b3}:${b4}:${b5}:${b6}"
        SERIAL="harmony-${hex}"
    fi
fi

# Configure USB CDC-NCM gadget through configfs with Microsoft OS 1.0 Descriptors
# (WINNCM) so Windows 10 (1903+) and Windows 11 bind UsbNcm.sys with no driver install,
# alongside native AppleUSBNCM (macOS) and cdc_ncm (Linux).
G=/sys/kernel/config/usb_gadget/harmony
if [ -d /sys/kernel/config/usb_gadget ]; then
    mkdir -p "$G"
    echo 0x1d6b > "$G/idVendor"
    echo 0x0104 > "$G/idProduct"
    echo 0x0100 > "$G/bcdDevice"
    echo 0x0200 > "$G/bcdUSB"
    # IAD device class (Miscellaneous / Common Class / IAD) for composite/NCM + OS Desc
    echo 0xef > "$G/bDeviceClass"
    echo 0x02 > "$G/bDeviceSubClass"
    echo 0x01 > "$G/bDeviceProtocol"

    mkdir -p "$G/strings/0x409"
    echo "Melodious" > "$G/strings/0x409/manufacturer"
    echo "Harmony Hub Recovery" > "$G/strings/0x409/product"
    echo "$SERIAL" > "$G/strings/0x409/serialnumber"

    # Microsoft OS 1.0 Descriptors -> WINNCM
    echo 1 > "$G/os_desc/use"
    echo 0xcd > "$G/os_desc/b_vendor_code"
    echo "MSFT100" > "$G/os_desc/qw_sign"

    mkdir -p "$G/functions/ncm.usb0"
    echo "$DEV_MAC" > "$G/functions/ncm.usb0/dev_addr"
    echo "$HOST_MAC" > "$G/functions/ncm.usb0/host_addr"
    if [ -w "$G/functions/ncm.usb0/os_desc/interface.ncm/compatible_id" ]; then
        echo "WINNCM" > "$G/functions/ncm.usb0/os_desc/interface.ncm/compatible_id"
    fi

    mkdir -p "$G/configs/c.1/strings/0x409"
    echo "CDC NCM Recovery" > "$G/configs/c.1/strings/0x409/configuration"
    echo 250 > "$G/configs/c.1/MaxPower"
    ln -s "$G/functions/ncm.usb0" "$G/configs/c.1/"
    ln -s "$G/configs/c.1" "$G/os_desc/"

    udc=$(ls /sys/class/udc 2>/dev/null | head -n 1 || true)
    if [ -n "$udc" ]; then
        echo "$udc" > "$G/UDC"
        log "USB CDC-NCM gadget bound to $udc (Microsoft OS Desc WINNCM)"
    else
        log "USB CDC-NCM configfs prepared (WINNCM); no hardware UDC present"
    fi
fi

# Bring up loopback + recovery network interface at 192.168.76.1/24
ifconfig lo 127.0.0.1 up
NET_IF=""
for _i in 1 2 3 4 5; do
    if [ -d /sys/class/net/usb0 ]; then
        NET_IF=usb0
        break
    fi
    if [ -d /sys/class/net/eth0 ]; then
        NET_IF=eth0
        break
    fi
    if [ -d /sys/class/net/dummy0 ]; then
        NET_IF=dummy0
        break
    fi
    sleep 1
done

if [ -n "$NET_IF" ]; then
    ifconfig "$NET_IF" 192.168.76.1 netmask 255.255.255.0 up
    # Serve DHCP on 192.168.76.100..150 (no default gateway so host keeps internet)
    cat > /etc/udhcpd.conf <<EOF
start 192.168.76.100
end 192.168.76.150
interface $NET_IF
option subnet 255.255.255.0
option lease 300
pidfile /var/run/udhcpd.pid
lease_file /tmp/udhcpd.leases
EOF
    : > /tmp/udhcpd.leases
    udhcpd /etc/udhcpd.conf 2>/dev/null || true
    log "network up on $NET_IF (192.168.76.1/24 + udhcpd)"
else
    log "no usb0/eth0 interface; HTTP still reachable on 127.0.0.1"
fi

# Read SSH keys from flash read-only and unmount immediately (zero MTD mounts kept).
# Key sources when mtd4 is blank or erased:
#   1. mtd4 ("data"): upper/home/root/.ssh/authorized_keys (or flat home/root/.ssh/authorized_keys)
#      + host key from upper/etc/dropbear/... (or flat etc/dropbear/...).
#   2. mtd5 ("store"/"cache"): /kernel6/recovery/authorized_keys (survives mtd4-only factory reset).
#   3. If neither has authorized_keys (blank/erased hub): Dropbear stays disabled (strictly
#      key-only, never password auth or baked-in keys); HTTP remains available without keys.
KEY_SRC="none"
HOST_KEY=""

data_idx=$(find_mtd data 2>/dev/null || true)
if [ -n "$data_idx" ] && mount -t jffs2 -o ro,nodev,nosuid,noexec "/dev/mtdblock${data_idx}" /mnt/ro 2>/dev/null; then
    for k in /mnt/ro/upper/home/root/.ssh/authorized_keys /mnt/ro/home/root/.ssh/authorized_keys; do
        if [ -s "$k" ] && [ ! -L "$k" ]; then
            cp "$k" /root/.ssh/authorized_keys
            chmod 600 /root/.ssh/authorized_keys
            KEY_SRC="mtd4"
            break
        fi
    done
    for hk in \
        /mnt/ro/upper/etc/dropbear/dropbear_ed25519_host_key \
        /mnt/ro/etc/dropbear/dropbear_ed25519_host_key \
        /mnt/ro/upper/etc/dropbear/dropbear_rsa_host_key \
        /mnt/ro/etc/dropbear/dropbear_rsa_host_key; do
        if [ -s "$hk" ] && [ ! -L "$hk" ]; then
            cp "$hk" /etc/dropbear/host_key
            chmod 600 /etc/dropbear/host_key
            HOST_KEY="/etc/dropbear/host_key"
            break
        fi
    done
    umount /mnt/ro 2>/dev/null || true
fi

if [ "$KEY_SRC" = "none" ]; then
    store_idx=$(find_mtd store cache 2>/dev/null || true)
    if [ -n "$store_idx" ] && mount -t jffs2 -o ro,nodev,nosuid,noexec "/dev/mtdblock${store_idx}" /mnt/ro 2>/dev/null; then
        if [ -s /mnt/ro/kernel6/recovery/authorized_keys ] && [ ! -L /mnt/ro/kernel6/recovery/authorized_keys ]; then
            cp /mnt/ro/kernel6/recovery/authorized_keys /root/.ssh/authorized_keys
            chmod 600 /root/.ssh/authorized_keys
            KEY_SRC="mtd5"
        fi
        umount /mnt/ro 2>/dev/null || true
    fi
fi

# Clear the one-shot recovery-request only when the Layout R loader marked
# this boot as a genuine request handoff (k6.recovery_request=1, added by
# the loader only when it honored a readable request on the store). Every
# other entry -- a direct RAM boot over stock or two-slot flash, the Pair
# window, loader fallbacks -- must leave flash read-only: the recovery map
# supplies Layout R labels whatever bytes are on flash, so a label or a
# request file alone never authorizes a writable mount. If clearing fails,
# leave the request in place and log it; repeating recovery is safer than
# an unexpected normal boot.
REQ_HANDOFF=0
for _w in $(cat /proc/cmdline 2>/dev/null); do
    if [ "$_w" = "k6.recovery_request=1" ]; then
        REQ_HANDOFF=1
    fi
done
if [ "$REQ_HANDOFF" = "1" ]; then
    req_idx=$(find_mtd store cache 2>/dev/null || true)
    if [ -n "$req_idx" ] && mount -t jffs2 -o rw,nodev,nosuid,noexec "/dev/mtdblock${req_idx}" /mnt/ro 2>/dev/null; then
        if [ -e /mnt/ro/kernel6/boot/recovery-request ]; then
            if rm -f /mnt/ro/kernel6/boot/recovery-request 2>/dev/null; then
                sync
                log "cleared recovery-request on store (one-shot request consumed)"
            else
                log "could not clear recovery-request on store; leaving it in place"
            fi
        fi
        rm -f /mnt/ro/kernel6/boot/recovery-request.new 2>/dev/null || log "could not remove stale recovery-request.new on store"
        umount /mnt/ro 2>/dev/null || log "could not unmount store after clearing recovery-request"
    else
        log "loader honored a recovery-request but the store could not be mounted read-write to clear it; leaving it in place"
    fi
else
    log "no loader recovery-request handoff; flash left read-only"
fi

chmod 700 /root /root/.ssh

if [ -s /root/.ssh/authorized_keys ] && [ -x /sbin/dropbearmulti ]; then
    if [ -z "$HOST_KEY" ]; then
        HOST_KEY="/etc/dropbear/dropbear_ed25519_host_key"
        /sbin/dropbearmulti dropbearkey -t ed25519 -f "$HOST_KEY" >/dev/null 2>&1 || true
        chmod 600 "$HOST_KEY" 2>/dev/null || true
    fi
    if [ -s "$HOST_KEY" ]; then
        /sbin/dropbearmulti dropbear -s -g -r "$HOST_KEY" -p 22 >/dev/null 2>&1
        echo "enabled:${KEY_SRC}" > /var/run/recovery-ssh-state
        log "key-only Dropbear SSH listening on :22 (keys from ${KEY_SRC})"
    else
        echo "disabled_no_hostkey:${KEY_SRC}" > /var/run/recovery-ssh-state
        log "SSH disabled: host key generation failed"
    fi
else
    echo "disabled_no_keys:none" > /var/run/recovery-ssh-state
    log "SSH disabled (key-only policy, no authorized_keys on mtd4 or mtd5); HTTP active"
fi

# Start BusyBox httpd serving /www/index.html and proxying API routes to /www/cgi-bin/api
cat > /etc/httpd.conf <<'EOF'
I:index.html
P:/status:http://127.0.0.1:80/cgi-bin/api/status
P:/flash/:http://127.0.0.1:80/cgi-bin/api/flash/
P:/restore-stock:http://127.0.0.1:80/cgi-bin/api/restore-stock
P:/reboot:http://127.0.0.1:80/cgi-bin/api/reboot
EOF
httpd -p 80 -h /www -c /etc/httpd.conf
log "BusyBox httpd ready on http://192.168.76.1/"
log "recovery ready (HTTP :80, DHCP, SSH=$(cat /var/run/recovery-ssh-state))"

# On QEMU Malta test boots only (marker /etc/k6-malta-recovery baked only into
# vmlinux-malta-recovery, never into harmony-hub-recovery.uImage), spawn a test
# shell on ttyS1 so automated QEMU checks can drive the recovery guest.
if [ -f /etc/k6-malta-recovery ] && [ -c /dev/ttyS1 ]; then
    setsid sh -c 'exec /bin/sh </dev/ttyS1 >/dev/ttyS1 2>&1' &
fi

# PID 1 never exits (never panics).
while true; do
    sleep 60
done
