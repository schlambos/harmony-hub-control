# Changes since 2.6.0-rc3

Collected here for the next release notes.

- **Nintendo Wii power over Bluetooth** (experimental): a Wii can be added as
  a device (**Devices → + → Nintendo Wii (Bluetooth power)**) and powered on
  and off from activities or its Commands tab — the hub's Bluetooth radio
  emulates a paired Wii Remote (`connect` + `HCI_Disconnect(0x15)`; power off
  opens the HID control channel and waits for sniff mode first). One-time
  pairing with the console's SYNC button; the link key is stored on the hub.
  See [WII_POWER.md](WII_POWER.md).