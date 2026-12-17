# Nintendo Wii power (Bluetooth)

`com.melodious.wii` lets a Melodious 3.0 hub power a **Nintendo Wii RVL-001**
on and off through the hub's own Bluetooth Classic radio. The hub impersonates
a paired **Nintendo RVL-CNT-01** Wii Remote; no vendor cloud, Internet route or
Logitech service is used.

## Commands and limits

- **Power On** and **Power Off** are discrete: the worker checks state first
  and sends a power press only when the console needs to change state.
- **Power Toggle** connects and sends the power press without that check.
- **State** distinguishes on from standby by whether the console accepts the
  HID control channel. An absent or unreachable console is reported separately,
  not as proof that it is off.
- The commands are one-shot. The protocol has no press/release stream to hold,
  so holding a Harmony button never repeats a toggle.
- **Not supported:** Wii U, games or navigation, and IR. The Wii has no IR
  receiver; its sensor bar only emits IR for the remote's camera.

The console must remain on mains standby power (red or orange standby LED).
After a full power cut it returns to standby on its own. A smart plug plus this
plugin can therefore cover a full power cycle.

## Requirements

- Melodious **3.0 on Linux 6.18 with Layout R**. There is no stock-2.6.31 path
  for this plugin.
- The hub's working Bluetooth adapter and stock `bluetoothd` (BlueZ 4.101,
  retained on 6.18), within Bluetooth range of the Wii.
- A Wii **RVL-001** and its red **SYNC** button, behind the SD-card door.

The plugin declares the generic `radio` capability. Its worker receives only
ambient `CAP_NET_RAW`, not root or `CAP_NET_ADMIN`. The UID, chroot, 8 MiB
address-space limit, 24-descriptor limit, one-process limit and zero file-size
limit are the same as every other plugin. The supervisor exposes only
bluetoothd's `/var/run/sdp` socket, read-only, in the worker's private mount
namespace.

## Add and pair a Wii

1. Open **Plugins** in the web app (also used by the desktop app) or Android
   app. The install and add screens say **Uses the hub's Bluetooth radio**.
2. Open **Nintendo Wii → Devices → Add device** and enter a device name.
3. **Power the Wii on.** SYNC does nothing while the console is in standby;
   this is a user instruction, not a hub error.
4. Press the Wii's red **SYNC** button, then choose **Find console**. Keep the
   console in SYNC mode while the hub searches and pairs. The generic pairing
   instruction says: “Put the Wii in SYNC mode, then choose Find console.”
5. Wait for the pairing result (up to about two minutes). Review the discovered
   **Wii Bluetooth MAC**, then choose **Add device**. If pairing is refused,
   keep the console in SYNC mode and try again.
6. Test **Power On**, **Power Off** and **State** from the device's Commands
   tab, then add the Wii to an activity if wanted.

Pairing uses HCI Inquiry and the console's connection request. The worker
publishes the Wiimote SDP record, answers the HID control (PSM `0x11`) and
interrupt (PSM `0x13`) channels, and accepts the console's link key. The key is
stored only in the **plugin vault**, one binary record per device, never in
`/var/lib/bluetooth` or the 2.x `/data/codex/wii.json`. Every later connect
preloads that key with `HCI_Write_Stored_Link_Key` before creating the ACL
connection. Unpair removes both the controller key and the vault record.

If the console forgets the hub (a factory reset or more than six paired
remotes), choose **Find console** again. No other Bluetooth keyboard profile
is changed: the existing **Nintendo Wii** text-input keyboard profile keeps its
name. PR #608's rename of that unrelated profile is intentionally not ported.

## How power works

For each operation the worker presents the Wii Remote name, class of device,
LIAC and extended inquiry response (EIR), then restores the adapter's previous
settings on a clean exit. It preserves PR #608's important timings: 15-second
connect windows, 2.5-second role watch, 1.5-second HID channel connects,
1.2-second settled-channel grace and a 120-second pairing window.

- **On/off state check:** open the ACL link and try the HID control channel.
  A running console accepts it; a standby console refuses it.
- **Power press:** open the HID control and interrupt channels like a waking
  remote, allow the session to settle, then send `HCI_Disconnect` with reason
  **`0x15`** (“remote device terminated connection due to power off”). A
  standby console can refuse HID and still wake on that disconnect.
- **SDP:** when bluetoothd owns PSM 1, the 463-byte record is registered through
  `/var/run/sdp` as non-persistent, so closing the session removes it. A private
  SDP listener remains a fallback when PSM 1 is free.

PR #608's 2.x helper listens for connection requests and delegates key preload
to `hciconfig putkey`; its head does not set EIR. The 3.0 worker additionally
issues HCI Inquiry and EIR directly and replaces `hciconfig` with in-process
HCI commands/ioctls, as the jail requires. Adapter address and up/running state
come from `HCIGETDEVINFO`, not sysfs. There is no `fork`, `exec`, `/proc`,
`/dev`, link-key file or worker file write.

The generic 3.0 plugin writer projects the Wii as a plugin/LAN device rather
than PR #608's custom GameConsole family. Its three commands and discrete power
mapping are the same.

## Troubleshooting

- **No Wii answers:** power the console on before pressing SYNC. If the blue
  player LEDs do not flash, SYNC was ignored in standby. Move the hub closer
  and keep the console in SYNC mode for the whole attempt.
- **Radio is off or still starting:** wait for the hub's Bluetooth adapter to
  be `UP RUNNING`, then retry. The plugin does not silently change adapter
  power because its capability is only `CAP_NET_RAW`.
- **Radio is busy:** close other Bluetooth pairing/setup windows and retry.
- **Pairing was refused:** keep SYNC active and retry. A console that found the
  hub but dropped the link before authentication is not marked paired.
- **Commands stopped working after working before:** the Wii may have evicted
  the hub's key when a seventh remote was paired. Pair again.
- **State is unknown or unreachable:** check standby power, range and pairing;
  unknown is not a claim that the console is off.

## Verification and credits

PR #608 was verified by **mohnen** on a real **Wii RVL-001** with the stock
2.6.31 kernel. This separate 3.0/6.18 plugin is **not tested on 6.18**: no owner
Wii or hub was contacted for this build. Host fake-HCI tests cover the exact
SDP/descriptor/EIR bytes, vault encoding, inquiry/pairing, key preload,
state checks and errors; they do not prove physical radio behavior.

Code and protocol tables are adapted from **mohnen**, harmony-hub-control
**PR #608**, branch `wii-bt-power`, head `bab2211d`:
<https://github.com/schlambos/harmony-hub-control/pull/608>.

- **nickbits1024/esp32-wii-controller** — Wiimote emulation and the captured
  SDP/HID request/response tables:
  <https://github.com/nickbits1024/esp32-wii-controller>.
- **rnconrad/WiimoteEmulator** — the 463-byte Wiimote HID service record from
  `sdp.c`: <https://github.com/rnconrad/WiimoteEmulator>.
- **WiiBrew Wiimote and Talk:Wiimote** — `0x15` power semantics and the captured
  remote-wake HCI sequence: <https://wiibrew.org/wiki/Wiimote> and
  <https://wiibrew.org/wiki/Talk:Wiimote>.
- **BlueZ 4.101** — `lib/sdp.c` and `src/sdpd-service.c`, including the local
  registration protocol and non-persistent record lifetime:
  <https://github.com/bluez/bluez>.
