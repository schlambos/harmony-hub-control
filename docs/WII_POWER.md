# Nintendo Wii Power (Bluetooth)

Melodious can power a **Nintendo Wii (RVL-001)** on and off directly from the
Harmony Hub over Bluetooth Classic when you start an activity, or from the
device's **Commands** tab. The hub's CSR8811 Bluetooth radio plays the part of
a paired Wii Remote: the console's Bluetooth module stays powered in standby
and watches for that pattern.

## What it does (and does not do)

- **Supported — Wii power on/off:** Sends the same HCI sequence a paired Wii
  Remote sends — an ACL connection followed by `HCI_Disconnect` with reason
  `0x15` ("remote device terminated connection due to power off"). Power off
  additionally opens the HID control channel and waits for the console's
  sniff-mode handshake, exactly like a real remote's power button.
- **Supported — power state:** The **State** command reports `on`, `off`, or
  `unreachable` using the same connect probe the power sequence uses.
- **Not supported — Wii U:** the Wii U GamePad pairing and power protocol is
  different and untested.
- **Not supported — remote/game control:** This feature is power-only. Point
  your Wii Remote at the sensor bar to play.
- **Not supported — IR:** the Wii has no infrared receiver; the "sensor bar"
  only emits IR for the remote's camera.

## Requirements

- A **Nintendo Wii (RVL-001)** on standby power (mains connected; red or
  orange standby LED — after a full power cut the console returns to standby
  on its own, so a smart plug plus this feature gives complete control).
- The **Wii's red SYNC button** (behind the SD-card door on the console front)
  for a one-time pairing.
- Your **Harmony Hub** within Bluetooth range of the Wii.

## Setup in Melodious

1. Open the **Web app** (`http://<hub-ip>:8080/`) or **Desktop app** and go to
   **Devices → + (Add a device)**.
2. Choose **Nintendo Wii (Bluetooth power)**.
3. Press the **red SYNC button on the Wii**, then tap **Discover** in the
   sheet. While the Wii is in sync mode the hub listens for the console's
   paging and reports its Bluetooth MAC (up to ~30 seconds). The discovered
   **Wii Bluetooth MAC** is filled in for you.
4. Tap **Pair**. Keep the Wii in sync mode (press SYNC again if the pairing
   search ended); the hub advertises itself as `Nintendo RVL-CNT-01`, answers
   the console's SDP requests, exchanges the link key the console derives
   from its own address, and stores it. This takes up to ~90 seconds the
   first time.
5. Save the device. Open the device's **Commands** tab and test **Power On**
   and **Power Off**.
6. Add the device to an activity (for example under **Plays games**). Starting
   the activity powers the Wii on; ending it powers the Wii off again.

Pairing is one-time: the link key is stored on the hub
(`/var/lib/bluetooth/<addr>/linkkeys`, plus the bookkeeping record in
`/data/codex/wii.json`) and survives reboots. If the console ever forgets the
hub (factory reset, or the pairing list fills up with real remotes — the Wii
keeps at most 6), run **Pair** again.

## Finding the Wii's Bluetooth MAC without Discover

If **Discover** does not catch the console, the Wii's Bluetooth MAC is also
printed in the console's own pairing traffic — any BT Classic sniffer (for
example `hcitool -i hci0 scan` on the hub while the Wii is in sync mode) can
reveal it. Enter it in normal order, e.g. `AA:BB:CC:11:22:33`.

## How it works

- The hub does not run `bluetoothd`; `codex_wii` drives `hci0` directly over a
  raw HCI socket for commands and events, and uses kernel L2CAP sockets for
  the SDP and HID channels the console opens during pairing and power-off.
- `on`, `off`, `power`, and `state` are serialized per console under
  `/var/run/codex_wii.lock`; the engine's presses from 127.0.0.1 need no Web
  UI credentials, like `/api/switch2/cmd`.
- **Power on** is `connect` + `HCI_Disconnect(0x15)`. **Power off** is
  `connect`, open the HID control channel (PSM `0x11`), wait for the console
  to move the link into sniff mode (the same signal that completes pairing),
  then `HCI_Disconnect(0x15)`. **PowerToggle** sends the toggle pattern.
- The hub's public Bluetooth MAC and existing pairings are untouched — the
  helper impersonates `RVL-CNT-01` only while pairing/discovery runs, and
  restores the adapter afterwards.

## Troubleshooting

- **Discover finds nothing:** the Wii only pages for remotes while its sync
  search runs. Press the console's SYNC button first, then Discover. Metal
  racks or cabinets can attenuate Bluetooth — keep the hub near the Wii.
- **Pair times out:** keep the console in sync mode for the whole attempt;
  press SYNC again partway if needed. Retry once — the Wii only accepts a few
  pairing candidates at a time.
- **Power commands do nothing after pairing worked before:** the console may
  have evicted the hub's link key when you paired a seventh remote. Run
  **Pair** again.
- **Commands fail with an HCI error:** check `hciconfig hci0` on the hub is
  `UP RUNNING`. The helper restores the adapter's name, class and scan
  settings even when a flow fails.
