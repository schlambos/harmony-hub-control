# USB Bluetooth LE (BLE) through a dongle

Melodious can add modern Bluetooth Low Energy to a hub through a USB
Bluetooth dongle, while the hub's built-in Bluetooth stays exactly as it
was. This is for BLE HID keyboards/remotes (modern Apple TV, Google TV,
Fire TV, HTPCs) and custom BLE GATT devices that the classic hub
Bluetooth cannot talk to.

## What you need

- A hub running the **newer hub kernel (Linux 6.18)**. On the stock
  kernel the Bluetooth LE settings are shown disabled with "Needs the
  newer hub kernel" — they are never hidden, they just cannot work
  there (the stock kernel has no USB Bluetooth host support, no
  `HCI_CHANNEL_USER`, and no LE Secure Connections).
- A supported USB Bluetooth dongle:
  - **Realtek RTL8761BU** (Bluetooth 5.0/5.3; for example TP-Link UB500,
    ASUS USB-BT500) — the recommended target.
  - **Realtek RTL8822BU combo** chips (Wi-Fi + Bluetooth) — supported by
    the same driver set.
  - CSR clones and Intel/Broadcom dongles are not supported.
- A **powered OTG hub or Y-adapter**, connected before power-on. The
  hub cannot power the dongle from its USB port; an unpowered adapter
  can brown-out the hub. This is the same power rule as USB Ethernet
  and the USB Wi-Fi dongles.

## How it works

- The built-in CSR8811 stays `hci0`, owned by the hub's own software as
  always. Nothing about classic Bluetooth, the hub keyboard, or paired
  remotes changes.
- The dongle becomes `hci1`. A small daemon, `codex_ble`, claims `hci1`
  directly (`HCI_CHANNEL_USER`), which removes it from the stock
  Bluetooth stack's view: the old stack never sees the dongle and
  cannot interfere with it.
- On Linux 6.18 the hub runs the stock BlueZ 4.101 `bluetoothd` with its
  `mgmtops` plugin disabled (`-P mgmtops`), so it uses `hciops` — the
  2.6.31 behaviour. That is what makes the hub keyboard's device class
  (`0x002540`) stick instead of being reverted to `0x000100`. `hciops`
  takes an exclusive `HCI_CHANNEL_RAW` open of any adapter it *enables*,
  and it only enables adapters that are already up, so `usb_port_service.sh
  ble` brings `hci1` down as soon as it appears and `codex_ble` binds it.
  If `hciconfig hci1 down` fails — which would mean `bluetoothd` already
  holds `hci1` — the service now **reports it** and returns an error
  instead of leaving a half-claimed dongle.
- `codex_ble` speaks BLE itself (Apache Mynewt NimBLE): scanning,
  LE Secure Connections bonding, resolvable private addresses, a BLE
  HID keyboard/remote (HOGP, service `0x1812`), and GATT client
  operations for custom devices and future device plugins.
- Bond keys are stored only in `/data/codex/ble/bonds.tsv` (owner-only,
  mode `0600`). They are never part of a device backup export and never
  appear in the web UI or the apps.
- BLE devices appear in Harmony as `melodious-ble-` devices
  (Transport 64), like the hub's other network devices. Power On/Off,
  directions, playback and number keys are sent as BLE HID reports;
  custom GATT devices can be driven by device plugins through the same
  daemon.
- A Nintendo Switch 2 wake can go out through the dongle's better
  external antenna when the dongle is active; without it, the existing
  built-in Bluetooth wake path is used unchanged.

## Turning it on

1. Plug the powered OTG hub and the dongle in before powering the hub.
2. In the Web/Desktop app or Android: **Settings → Bluetooth**, turn on
   **USB Bluetooth LE dongle**, then restart the hub.
3. The panel shows whether the dongle is answering on `hci1`. Scan,
   pair, and add bonded devices as Harmony devices from the same panel.

On the hub, the switch writes `/data/codex/usb_ble_dongle.conf`
(`ENABLED=1`); `ble_service.sh` only starts `codex_ble` on the 6.18
kernel with that switch on, and a failed start never blocks boot,
Wi-Fi, or the built-in Bluetooth.

## For plugin authors

`codex_ble` serves JSON on `127.0.0.1:8098` on the hub (the hub API
proxies it under `/api/ble/*`): `/status`, `/scan`, `/pair`, `/unpair`,
`/bonds`, `/hogp/start|stop|key`, `/gatt/connect|disconnect|services|
read|write|subscribe`, and `/cmd` for engine commands. Device plugins
(W5) should use the GATT primitives rather than opening the controller
themselves: `codex_ble` arbitrates the single `hci1` radio.

## Offline proof

No hub is needed to check any of this: `sh tools/ci/run_suites.sh
codex-ble lua-ble-devices` runs the big-endian and bond-store unit tests
plus the Lua device-writer test, and
`build/kernel6-sprint1/qemu/qemu_test.sh ble` boots the test kernel with
two virtual controllers (`hci_vhci`) and proves `codex_ble` claims
`hci1` while `hci0` stays up, with scan/pair/GATT/HOGP round-trips
against a userspace peer simulator. Hardware testing with a real
RTL8761BU/RTL8822BU dongle and a real BLE target is the remaining step.
