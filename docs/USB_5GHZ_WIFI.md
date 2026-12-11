# USB Wi-Fi (5 GHz over a USB dongle)

The Harmony Hub's built-in radio is 2.4 GHz only. On the **Linux 6.18 kernel
only**, a supported USB Wi-Fi dongle can become the hub's Wi-Fi radio instead,
adding 5 GHz (and dual-band 2.4 GHz) while the built-in radio stands by as the
fallback and the recovery hotspot. The stock 2.6.31 kernel has no USB Wi-Fi
stack: there the feature is shown disabled with "Needs the newer hub kernel",
never hidden, and nothing is written or started for it.

One invariant makes this safe: **the primary client interface is always
`ath0`**, whichever radio holds the name. Stock `hal`, `netmonitor`, DHCP,
the guard scripts and the web UI all keep working unchanged, because they
only ever see `ath0`.

| State | `ath0` | `ath9` |
| --- | --- | --- |
| Dongle enabled, present and healthy | the USB dongle | the built-in radio (standby) |
| Dongle absent, slow, or failing | the built-in radio | — (does not exist) |
| Dongle unplugged mid-run | the built-in radio (automatic fallback) | — |

## Hardware requirement: powered OTG Y-adapter (critical)

**The hub's micro-USB port cannot supply 5 V VBUS power.** A plain dongle
will not power up. You must use a **powered OTG Y-adapter** (or a powered USB
hub): one leg powers the hub, the other powers the dongle. Connect the
adapter, its power and the dongle **before powering the hub on** — hot-plugging
a hungry adapter into a running hub can brown it out (the same warning as
[USB_ETHERNET.md](USB_ETHERNET.md)).

The hub has one micro-USB port: while it is a host, the USB gadget (Setup
Wizard USB steps, the `ttyGS0` console) is unavailable, and the port is
shared — one powered hub can carry the 5 GHz dongle **and** a USB Ethernet
adapter, USB storage or the BLE dongle at the same time, each enabled in its
own setting.

## Supported dongles

The dongle drivers (`mt76x0u`, `mt76x2u`, `rtw88_8822bu`), their approved
firmware (`mt7610u.bin`, `rtw8822b_fw.bin`) and `regulatory.db` ride the
optional dongle module set (kernel Sprint 2); the userspace below is
chip-agnostic and keys only off the interface that appears. Where that set
lives is described in
[Where the dongle set lives](#where-the-dongle-set-lives) below.

| Chip | Driver | Validation |
| --- | --- | --- |
| RTL8822BU | `rtw88_8822bu` | Single-state unit tested on hardware on 2.4 GHz; 5 GHz association is Hub 2 hardware-pending |
| MT7610U (AC600) | `mt76x0u` | Built, firmware staged; awaiting hardware |
| MT7612U (AC1200) | `mt76x2u` | Built, awaiting hardware |

Beware multi-state Realtek dongles (a Windows-driver CD partition that must
be ejected before the Wi-Fi chip appears): use a single-state unit.

## Where the dongle set lives

The dongle set is optional: the hub boots, associates and reaches recovery
with it missing, late, removed or corrupt, and core networking never depends
on it. `usb_port_service.sh` looks for **one** set — the one this image was
built with, named by the SHA-256 of its `SHA256SUMS` and written by `/init`
to `/ram/codex-dongle-id` — in three places, in this order:

| # | Location | Partition / medium | Notes |
| --- | --- | --- | --- |
| 1 | `/data/kernel6/dongle/<id>` | `mtd4` (`data`) | The one-slot location. `stage-dongle-set.sh --target data` refuses to breach the 1,536 KiB `mtd4` floor. |
| 2 | `/mnt/usb-storage/kernel6/dongle/<id>` | USB stick on the powered OTG hub | Needs the storage drivers to be loadable *first* — see the chicken-and-egg note below. Copied to RAM and re-verified before it is loaded. |
| 3 | `/mnt/k6-dongle/kernel6/dongle/<id>` | `mtd5` (`cache`) | Two-slot hubs, and one-slot hubs whose `mtd5` still has room beside stage-2 and the core set. |

Staging, with `k6-stage`:

```sh
BUSYBOX=/data/codex/bin/busybox-extra ./k6-stage ./stage-dongle-set.sh \
    --target data --expect "$(cat out/k6s2-dongle-id)" ./<id>
```

`--expect` defaults to `/ram/codex-dongle-id`. The tool verifies the whole
set — the directory name, the manifest hash, and the hash of every file the
manifest names, including `load.list`, `dongle.dep` and the firmware — and
rejects absolute paths, `..` and symlinks, before it writes anything and
again after. A set from another build, or one that only agrees with itself,
is refused: the expected ID never comes from the set being staged and never
from removable media.

`usb_port_service.sh` then verifies the same way and only ever loads bytes it
has just verified: every module is checked against the manifest immediately
before `insmod`, and a set found on USB is copied to
`/var/volatile/k6-dongle/<id>` and re-verified there, so a stick that changes
under the hub cannot swap a module between the check and the load.

### The USB chicken-and-egg

A set staged on a USB stick needs `usb-storage`, `sd_mod` and `vfat` already
loaded to mount `/mnt/usb-storage` — and those drivers are themselves part of
the dongle set. Measured on the `k6s2` build:

| | raw | JFFS2/zlib estimate |
| --- | ---: | ---: |
| `scsi_common` + `scsi_mod` + `usb-storage` + `sd_mod` + `fat` + `vfat` | 478,832 B | 189 KiB |
| the whole dongle set (41 modules, 3 metadata files, 7 firmware blobs) | 3,117,760 B | 1,251 KiB |

`nls_base`, `nls_cp437`, `nls_iso8859-1` and `crc16` are already in the core
set. Moving the 189 KiB closure into the core set would take `mtd5` from
388 KiB free to about 199 KiB on a full hub — less than a replacement core
set needs beside the running one — and would make core boot depend on modules
that only matter for an optional dongle. **They stay in the dongle set**, so
`--target usb` is a second location for a hub that can already load the
storage drivers (from `data` or `cache`), not a cold-boot location. On a
one-slot hub the supported place is `--target data`.

`--target data` on Hub 2 is expected to be **refused**: `mtd4` there has about
2,460 KiB free, the set needs about 1,251 KiB, and the floor is 1,536 KiB.
That refusal is the gate working, not a bug; use a hub with more `mtd4` free,
or a two-slot hub with `mtd5`.

## How to enable or disable

### In the web/desktop app

1. Connect the powered OTG Y-adapter and the dongle, then power the hub on.
2. Open **Settings → Experimental → External USB Wi-Fi (5 GHz)** and turn the
   switch **on**. The hub writes `/data/codex/usb_wifi_dongle.conf`
   (`ENABLED=1`) and starts the promotion; the Wired Ethernet page's network
   overview shows the active radio (`wifi.radio`: `usb` or `builtin`, with
   the driver/chip) and the same state is in `GET /api/usb-wifi`
   (see [API.md](API.md)).
3. On a stock 2.6.31 hub the switch is disabled with "Needs the newer hub
   kernel" and a POST never writes the conf.

To disable, turn the switch **off**; it takes effect at the next restart.
To switch back right away, unplug the dongle: the fallback below is instant
and physical (no settings change needed to keep using the hub).

### From the command line

- Status: `/data/codex/usb_port_service.sh wifi-status` (or `status`) —
  `wifi_radio=usb|builtin`, `wifi_driver=`, `wifi_chip=`,
  `usb_wifi_enabled=`, `usb_wifi_country=`.
- Enable: `ENABLED=1` in `/data/codex/usb_wifi_dongle.conf`, an optional
  `COUNTRY=DE` (two uppercase letters), then reboot, or run
  `usb_port_service.sh wifi` and `usb_port_service.sh wifi-watchdog`.

## What happens at boot and at runtime

At boot (`payload/scripts/init.sh`, honouring `usb_port.conf`'s policy: gadget
for 15 s first, host only if unconfigured and a host feature is enabled;
`/etc/melodious-off` respected), `/data/codex/usb_port_service.sh wifi`:

1. loads the wifi group from the dongle set and waits, bounded, for a
   non-built-in `wlan*` interface (both `mt76` and `rtw88` names handled);
2. saves the built-in radio's MAC to `/data/codex/builtin_wifi_mac` (once,
   when it changes) — that MAC is the hub's identity, see below;
3. renames the built-in `ath0` → `ath9` and the dongle → `ath0`, restarts
   `wpa_supplicant` on `ath0`, waits for association and DHCP.

If the dongle never appears, a rename fails, or association/DHCP fails, it
**falls back cleanly**: the built-in radio is (again) `ath0` with
`wpa_supplicant` + DHCP running — byte-for-byte today's behaviour.

While enabled, `wifi-watchdog` ticks in RAM (no flash writes per tick). If
`ath0` disappears while `ath9` exists — dongle unplugged or a USB error — it
renames `ath9` → `ath0`, restarts `wpa_supplicant` with
`/etc/wpa_supplicant.conf`, renews DHCP and keeps `netmonitor` cycling.
**Unplugging the dongle is the manual fallback.**

The recovery AP always uses the built-in radio: `recovery_ap.sh` runs it on
`ath9` when a dongle holds `ath0`, else `ath0`, so emergency recovery never
depends on USB or dongle state. With a working dongle link, the recovery
hotspot and the client can coexist on the two radios.

## Hub identity never changes with the radio

Promoting a dongle must not re-key the hub. Everything that derives identity
from the Wi-Fi MAC reads the **built-in** radio's MAC — `ath9` when present,
then the saved `/data/codex/builtin_wifi_mac`, then `ath0` (which is the
built-in whenever no dongle is primary):

- the CSR8811 Bluetooth MAC derivation in `rcS.local` (pairings keep working);
- the hub client ID the web UI sends for device registrations;
- the recovery SSID suffix (`Harmony-Recovery-<MAC suffix>`).

## Regulatory country (`country=`)

With `COUNTRY=DE` in `usb_wifi_dongle.conf` (validated as exactly two
uppercase ASCII letters), `save_wifi` (web UI, Wi-Fi settings form field, and
the recovery portal) writes a global `country=DE` line into
`/etc/wpa_supplicant.conf`, which together with the staged `regulatory.db`
enables active scanning and full 5 GHz power. When unset or invalid the line
is omitted, so existing stock configs remain **byte-identical**.

## Tradeoffs and notes

- **6.18 only.** Nothing here runs on, or changes, the stock 2.6.31 kernel.
- While the dongle is enabled the port is a host: the Setup Wizard's USB
  steps and the serial console are unavailable (on 6.18 the wizard USB path
  is already limited); use Wi-Fi SSH instead, as with USB Ethernet.
- Boot with an enabled-but-absent dongle costs one bounded wait; association
  or DHCP failure returns to the built-in radio automatically.
- `hal` re-attaches its `ath0` control socket through its restart loop after
  a fallback rename; that re-attach, 5 GHz association and the unplug
  fallback on real hardware are the Hub 2 checks still outstanding
  (see the PR description).
