# Activating a factory-fresh hub (no account, no Logitech cloud)

Melodious supports **Windows, Linux and macOS**. Use the
[desktop Setup Wizard](SETUP_GUIDE.md) or the bundled CLI described here.
The wizard is in the Windows and macOS desktop releases from `v2.5.0`;
Linux runs it from source. The CLI in
[`tools/hub-root/`](../tools/hub-root/README.md), followed by
`install_webui.py` (all three platforms) or `install_webui.ps1` (Windows),
works now. Windows uses native `winhid` with no Python USB packages;
Linux and macOS need the tool's Python USB dependencies. For source and
USB prerequisites, see [`desktop/README.md`](../desktop/README.md).

The complete runbook, as executed on hardware 2026-11-11: a second-hand
Harmony Hub (Pimento, skin 106) bound to a stranger's account was updated,
factory-reset over USB, rooted, provisioned on a fresh local account,
installed with Melodious, and paired with a remote running an activity —
no Logitech server contacted at any point, no previous owner's
credentials needed. The tooling lives in `tools/hub-root/`
(`run_harmony_hub_tool.py`); commands below assume it is running from
there with the hub connected over USB (which is also the hub's power
source in this setup — unplugging USB is a power-cycle).

Timings and hashes quoted are from that run; treat them as expectations,
not guarantees.

The chain has since been repeated on four more hubs: three skin 97 units
with 32 MB of RAM and one skin 106 unit with 64 MB, starting from firmware
4.12.36, 4.15.290 and 4.15.600, all on a Linux host. All four ended rooted
on Melodious. What they added is in "USB on Linux, and the rules that
keep the link alive" below and in notes on the individual steps.


## Provenance

The root mechanism this chain builds on is the Harmony Hub root tool by
**Ripthulhu** and contributors (upstream: Ripthulhu/harmony-hub-root). That
tool — persistent key-only root SSH, USB diagnostics, Wi-Fi provisioning,
factory reset, firmware upload — is now **bundled into this repository** at
`tools/hub-root/`, under the upstream all-rights-reserved terms in
`LICENSE` section 1 (see `tools/hub-root/PROVENANCE.md`). Melodious's
additions there are the fresh-hub transports (POST, USB hbus) and the
TDE-gate handling that let the chain start from a blank hub.

## Desktop Setup Wizard (Windows, Linux and macOS)

The desktop app's Setup Wizard runs this chain for you: detect the
hub over USB, check (and, with approval, update) the firmware, reset,
join Wi-Fi, open the TDE gate, provision the local account, seed the
starter config, root, install Melodious, and finish ready to pair a
remote. Windows and macOS releases bundle Python and the USB backend;
on Linux, install the dependencies and run the same wizard from source.
The user guide is [SETUP_GUIDE.md](SETUP_GUIDE.md). This runbook is the
command-line alternative on all three platforms and the historical
hardware reference for what each wizard step does. Commands use `python3`;
on Windows use `python` or `py -3` instead. Steps 0–6 run from
`tools/hub-root/`; Step 7 runs from the repository or extracted hub-release
directory containing `install_webui.py` and `payload/`.

## Before you start: what is irreversible

- **Factory reset erases the hub's data and cache partitions**: account
  binding, all activities/devices/maps, Wi-Fi credentials, and any root
  or custom stack. On this hardware it also cleared the radio's RF
  pairings. If the hub has a setup you care about, capture it first
  (Step 0). Firmware and manufacturing identity survive.
- **The firmware update is one-way in practice.** No hub bundle exists
  to go back to 4.15.330.
- Everything after the reset is reversible by resetting again.

## USB on Linux, and the rules that keep the link alive

- **Linux needs the `hidapi` backend.** The kernel's HID core ignores
  Logitech's Harmony product-ID range (it includes the hub's `046d:c129`),
  so the hub enumerates but never gets a `/dev/hidraw*` node. Install
  `requirements-usb.txt` into a venv and pass `--usb-backend hidapi`
  (libusb) to every USB action.
- **Let the hub settle about 5 minutes after any plug-in or reboot** before
  the first USB call. Calls made a minute or so after plug-in got "write
  returned no bytes" and kept failing.
- **Make the first call `--action usb-preflight`** (a raw file read). Only
  after it answers, use hbus calls (sysinfo, Wi-Fi, reset, `lan-root`).
- **The wedge:** an hbus call that comes back with `LTCP hbus error frame
  FF 08 FF 01 01` left the link dead on two hubs: every write then
  "returned no bytes", and re-authorizing the device in sysfs didn't help.
  A USB device-control reboot can't be delivered in that state; **only a
  power-cycle (replug) recovered it.** Then settle and preflight again.
- **Once the hub is on Wi-Fi, prefer the LAN.** Read the firmware version
  from `connect.discoveryinfo?get`. Reboot a provisioned hub with the
  WebSocket's `setup.firmware?reboot`, which never disturbed USB. A USB
  device-control reboot right after provisioning wedged USB once.

## Step 0 — Identify the hub and capture what the reset will destroy

Read-only over USB:

```sh
python3 run_harmony_hub_tool.py --action usb-preflight     # radio identity (/rf/deviceinfo)
python3 run_harmony_hub_tool.py --action usb-sysinfo
python3 run_harmony_hub_tool.py --action usb-hub-id        # provisioned hub ID, if any
python3 run_harmony_hub_tool.py --action usb-wifi-status
```

`usb-sysinfo` reads only the radio file. For the hub itself, the hbus
call `connect.sysinfo?get` over USB works before root and before Wi-Fi.
It reports `ram_size` (`"32MB"` or `"64MB"`), `skin` (`0x61` = 97,
`0x6a` = 106), `fw_ver`, `hw_ver` and `bt_addr` (the label's MAC):

```sh
python3 -c 'import harmony_usb_bridge as b; print(b.UsbHbusTransport(b.parse_args(["--backend","hidapi"])).call("connect.sysinfo?get", {}, 10))'
```

The radio's `Devices` list tells you what remote is paired (`EquadID`:
16414 Smart Control, 16417 a remote with a screen, 16420 keyboard,
16422/16423 Companion), and `connect.discoveryinfo?get` gives the hub's
`friendlyName`. Note both before the reset if you care which retail kit a
hub came from.

Photograph the underside label (model, serial). If the hub is on a LAN,
the current firmware and provisioning state are visible via
`connect.discoveryinfo?get` / `setup.account?getProvisionInfo` on 8088
(and, once you know the hub ID, the config resources `DeviceList`,
`ActivityList`, `MapList` over the WebSocket). Save any capture outside
this repo if it contains the previous owner's email/account ID; mask
those in anything shared. One WebSocket call returns the whole
configuration: `vnd.logitech.harmony/vnd.logitech.harmony.engine?config`.

**Firmware gate: the hub must end this step on 4.15.600.** The hal
patches and this chain are pinned to it. If it already is, skip Step 1.

## Step 1 — Update the firmware to 4.15.600 (official signed bundle)

There is no offline update path through Logitech's cloud in our posture,
but the official signed bundles are publicly indexed:
**github.com/Ripthulhu/harmony-hub-firmware** links each product/skin to
Logitech's own SUS (CloudFront) `.hfw2` file. The hub verifies the
bundle's RSA `sdigest` itself; these are unmodified Logitech images.

1. **Pick the file for your exact hub.** Identify the skin from the
   discovery record (`productId`/skin; our unit: Pimento, skin 106).
   Skins 97, 106 and 109 share the same hub bundle,
   `4.15.600.2987731.hfw2`. If your skin is not listed for that file,
   stop — do not flash another product's bundle.
2. **Download it and record the reference hash.** In our run:
   `4.15.600.2987731.hfw2`, 4,771,065 bytes, SHA-256
   `9eda076d10f32256221fbde3dd3e9ca839a720c2b96939a9c265c198a0f8029d`.
   Recompute and compare on your download; re-check the hash again
   immediately before flashing. The tool also reads the bundle's
   `Description.xml` (intended skins 97/106/109) and verifies each
   image's declared MD5; use `--dry-run` to see that without uploading.
3. **Flash it** (hub on the USB cable, cable secured, do not disconnect
   anything during the flash):

   ```sh
   python3 run_harmony_hub_tool.py --action usb-flash-firmware --firmware-file 4.15.600.2987731.hfw2
   ```

   Type `YES` at the prompt (or pass `--yes` when scripting; without a
   terminal the prompt fails with "EOF when reading a line" before
   anything is written). Agree a stall timeout before starting
   (we used 15 minutes); do not interrupt a flash that is merely slow.

   **A `'u'` checksum result is normal.** On both later hubs we flashed
   (from 4.12.36 and from 4.15.290), the checksum step returned
   `0x75/'u'` rather than `'m'`. The tool then skips its own USB commit,
   as the bundle's XML says to, and hands off to the boot updater
   (`resultMode: bootUpdaterHandoff`, `committed: false`). The hub rebooted
   by itself and reported 4.15.600 about 90 seconds later. Judge the flash
   by the version after the reboot, not by `committed`.
4. **Verify.** After the reboot, `connect.discoveryinfo?get` must report
   `current_fw_version` **4.15.600**. In our run the update preserved
   provisioning, Wi-Fi, the RF pairing and all config resources
   byte-identical. `/etc/version` and the hal md5 can only be confirmed
   after root (Step 6); the stock hal on 4.15.600 is md5
   `a3fdd823440c43f36e235fe51c45f008`.

## Step 2 — Factory reset over USB

```sh
python3 run_harmony_hub_tool.py --action usb-factory-reset
```

This sends the reset marker (`sys.factoryreset` body `"1"` — **not**
`"all"`, which additionally chip-erases the radio) and asks for `YES`.
The marker write is acknowledged by hal; the erase itself happens in the
initramfs on the next boot, which fast-blinks the red LED while it wipes
the data and cache partitions.

**What actually happened on our hub, so it does not surprise you:**

- The marker was accepted but the tool's `/sys/reboot` did **not** reboot
  the hub (it stayed up, still provisioned). A USB device-control reboot
  (operation `0xFF`, arg `0x00`, the same one used after firmware work)
  took it down.
- The hub then stayed absent from USB, still fast-blinking, past a
  10-minute watch. That is longer than the erase can plausibly take.
- **This is the normal path, not a one-off.** All four later hubs did the
  same: `/sys/reboot` left them up, the device-control reboot took them
  down, and they never came back by themselves (Linux logs `device
  descriptor read/64, error -71` for the port). Plan to power-cycle as soon
  as the hub drops off USB.
- **Recovery (worked first try): power-cycle = pull the USB cable**,
  wait 15 seconds, plug it back in. USB re-enumerated at **+9.6 s** and
  stayed stable. Do not pull power *while* a flash (Step 1) might be
  writing; for this reset step, after a long stall, the power-cycle is
  the recovery, and the wipe is idempotent.
- Fallback if a power-cycle ever leaves it blinking with no USB after
  ~5 minutes: hold the pair/reset button while plugging USB in (~5 s);
  U-Boot re-triggers the wipe. Not needed in our run.
- The steady fast red blink that remains afterwards is the hub's normal
  **"no config yet"** light on a fresh hub, not an error.

**Verify the fresh shape** (after Step 3 rejoins Wi-Fi):
`getProvisionInfo` returns only `discoveryServer`/`se` keys,
`setup.account?isprovisioned` → **551**, port 5222 closed, 8088
WebSocket → **401**, RF slot table empty. Anything else means the reset
did not take.

## Step 3 — Rejoin Wi-Fi

Check the exact SSID spelling first (a typo'd SSID cost us a round trip;
the hub reports a generic association error):

```sh
python3 run_harmony_hub_tool.py --action usb-wifi-scan --show-ssids
python3 run_harmony_hub_tool.py --action usb-provision-wifi --ssid "Your Wi-Fi"
```

Password at the hidden prompt. Note the hub's LAN address for later
steps (ours: 192.168.0.235).

## Step 4 — Why a fresh hub is a dead end, and the TDE gate that opens it

Three stock behaviours conspire: XMPP only starts when an
`AutomationConfig` resource exists (none does); the WebSocket needs the
provisioned hub ID (none exists); and `harmony.log?put` — the stock
chain's file write — returns 200 but saves nothing unless the hub is
already provisioned mode 3, so the TDE marker never lands and the file
APIs stay at 594.

The gate that does open pre-provisioning is hal's own `/tde/enable`:

- Read-back starts `"0"`. Write `"1"` **with the secondary-packet length
  byte set to the data length (`0x01`)**. Length `0x00` means "remove
  the marker" to hal's `libhal_tde_enable_write`, so a zero-length write
  is silently discarded (this cost us a session).
- Correct write → read-back `"1"`, `/etc/tdeenable` created,
  `connect.jsonfiletransfer` goes 594 → 200. Root file staging is now
  possible. No reboot is needed (the write takes effect immediately), and a
  `/sys/reboot` write by itself does not reboot the hub on 4.15.600 (see
  Step 2); the final `0x7E` done packet is firmware-flash framing and is not
  part of this control-file write, which is proven without it.
- **The marker file can be empty.** On one later hub the gate opened
  (read-back `"1"`, file API 200) but `/etc/tdeenable` read back as 598
  "Empty file". `lan-root`'s TDE pre-check reads that file and wants a
  `1`, so it stopped with "TDE gate failed". The fix, once the hub is
  provisioned (Step 5): over the WebSocket,
  `connect.jsonfiletransfer?put`
  `{"path":"../../etc","file":"tdeenable","content":1}`. It answers 500,
  but the file then reads `1`. Writing it this way before every `lan-root`
  let the other three hubs run straight through.

## Step 5 — Provision locally (no cloud)

Stock mode-3 provisioning calls Logitech. Instead, write the
provisioning preferences directly through the now-unlocked JSON file
API, at `/data/luaworks/provision/preferences`:

```json
{
  "accountId": "hub2-local-20261111",
  "authToken": "local",
  "configStale": true,
  "mode": 3,
  "name": "Hub 2",
  "susChannel": "",
  "remoteId": 20261111,
  "discoveryServerUri": "https://svcs.myharmony.com/Discovery/Discovery.svc",
  "discoveryServerUriCF": "https://svcs.myharmony.com/Discovery/Discovery.svc",
  "email": "hub2@local",
  "language": "en"
}
```

Details that bite:

- `remoteId` **must be a JSON number**. As a string, the WebSocket
  gate's `tonumber()` comparison never matches and every handshake is
  401, even with the right ID and domain. Pick an ID different from any
  other hub you own; it becomes the hub ID for the installer.
- Keep the default discovery URIs: the host part becomes `environment`,
  which must match what clients send.

Reboot (USB device-control reboot works). Verify `getProvisionInfo`
reports mode 3 with your account/remoteId and `isprovisioned` → 200
(over the WebSocket; on 8088 POST, mode 3 only allows
`getProvisionInfo`, so a 417 there is expected, not a failure).

## Step 6 — Seed AutomationConfig, then root

`harmony.automation?discover` refuses (587, "Automation config resource
missing") until an `AutomationConfig` resource and its index entry
exist. Create a minimal one (via `proxy.resource?put`, which writes the
resource and index together, or the JSON file API): an object with
`enableXMPP` set and empty devices/scenes/maps/programs/groups is
enough to satisfy the verifier.

Then reboot the hub (the WebSocket `setup.firmware?reboot` is the
gentlest), let it settle, run `usb-preflight`, and root over USB:

```sh
python3 run_harmony_hub_tool.py --action lan-root --transport usb --hub-host <hub2-ip> --ignore-saved-hub-id
```

(`--transport post` also exists and is smoke-tested on a fresh hub; the
full root run was executed over USB.) **Don't expect XMPP.** On the
locally provisioned hubs, port 5222 stayed closed even after seeding
`AutomationConfig` with `enableXMPP` and rebooting, so the default XMPP
transport can't connect. Pass `--transport usb` (all five runs) or
`post`. Expect 554 payload chunks staged,
`discover` 200, Dropbear listening on 22. **Proof bar:**
`ssh root@<hub2-ip>` gives `uid=0(root)`; `/etc/version` reads
4.15.600; `md5sum /usr/bin/hal` is the stock pin above.

## Step 7 — Install Melodious and pair a remote

```sh
python3 install_webui.py --hub-host <hub2-ip> --hub-id <remoteId> --preflight-only
python3 install_webui.py --hub-host <hub2-ip> --hub-id <remoteId>
```

Do not pass `--skip-cloud-suppression`. Verify: cloud blocker on, web UI
on 8080, `codexactivity`/`codexmqtt` discover lines in
`/var/volatile/codex-init.log`. Then in the web UI author a device and an
activity, open a pairing window (`/api/remote-pair`), and hold the
remote's pairing combo (Smart Control: Menu + Mute ~5 s). Proof: the
remote's press runs the activity (`activityStatus=2`), and the web UI
and state digest follow.

**Never-activated Harmony Ultimate:** after pairing on a fresh offline hub,
place the Ultimate on its charging cradle before its first sync so
`setup.account?getProvisionInfo` returns `200`; waking the remote near the
hub isn't enough on its own.

*(Historical note: the initial 2026-11-11 run hit two blank-hub gaps —
`/api/activity-config` returning `503` on an empty hub and missing
`<EquadID>Root` maps for no-screen remotes. Both are fixed on `main`:
`codexactivity.lua` seeds the empty base resources and reloads the engine
automatically, and the web/desktop activity wizard creates `<EquadID>Root`
maps with the first activity.)*

## Troubleshooting (all observed on the run)

| Symptom | Cause / fix |
|---|---|
| Hub fast-blinking, absent from USB for many minutes after reset | Erase finished but boot hung, or slow erase. Power-cycle via the USB cable (15 s); expect enumeration in ~10–30 s. If USB still doesn't appear after ~3 minutes, unplug for 15 s and replug a second time. Button-held plug-in is the fallback. If the light flashes only once every 20 to 30 seconds instead of blinking fast, the hub is probably starting, losing power and starting again: connect it straight to the computer, not through a monitor, dock or USB hub (a hub on a monitor's USB port behaved this way in #444), or run it from its own adapter first. See [INSTALL.md, power](INSTALL.md#power-the-hub-from-its-own-adapter). |
| `/tde/enable` write accepted, read-back still `"0"`, APIs still 594 | Length byte was `0x00` ("remove marker"). Re-send with length `0x01`. |
| `harmony.log?put` marker write → `203` "Firmware download in progress" (same over WebSocket) | Stock software-update status is 2/4/5: it boots at 4, reads 5 while checking, and only settles to 0/1/3 when the check returns and the engine resets it. With Logitech's cloud gone the check can hang or die on a partial answer first, leaving status 5 for the whole boot with nothing staged (`packageId ""`, `totalBytes 0`); a staged `/cache/tempOta*.zip` instead keeps it at 4. The root tool settles it locally (`setup.firmware?check` as caller `packagemgr` with zero retries — no network request, no files changed); a status of 2 is a real download and is left alone. If it still stays at 203 or the hub stops answering, the tool restarts the hub over XMPP or USB hbus, waits for it to come back, polls 8088 tightly, and fires status, settle and marker back to back inside the startup window (up to 3 boot attempts); if all attempts fail, it reports that the hub is stuck waiting on Logitech's servers, nothing was changed, and to run setup again later. No factory reset needed. The `203` gate is in the engine, so changing transport cannot avoid it. |
| `jsonfiletransfer?put` → 598 "Failed to decode json" | That API only accepts valid JSON content. Lua source cannot be staged through it; provision/seed with JSON (Steps 5–6) and let the mode-3 log writer stage code. |
| WebSocket 401 with the correct hub ID after provisioning | `remoteId` was written as a JSON string. Rewrite preferences with a numeric `remoteId`, reboot. |
| USB HID enumerated but LTCP stops answering after a reboot | Gadget wedge. USB device-control reboot (`0xFF`, arg `0x00`) re-initializes it; `usb-preflight` confirms. If writes "return no bytes" (typically after an `hbus error frame FF 08 FF 01 01`), the reboot can't get through: power-cycle, wait ~5 min, preflight first. |
| Linux: hub enumerates (`046d:c129`) but no `/dev/hidraw*` | The kernel ignores Harmony HID IDs. Use the venv with `requirements-usb.txt` and `--usb-backend hidapi`. |
| `lan-root` stops: "TDE gate failed" although `/tde/enable` reads `"1"` | `/etc/tdeenable` exists but is empty. Write it over the WebSocket after provisioning (Step 4), or use `tools/hub-root/wizard_bridge.py --action usb-tde-enable` / the Setup Wizard, which writes the fallback marker automatically. |
| `lan-root` can't reach port 5222 on a locally provisioned hub | XMPP doesn't start on these. Use `--transport usb` (or `post`). |
| Flash ends `checksumResult 0x75/'u'`, `committed: false` | Normal boot-updater handoff. Check `current_fw_version` after the reboot. |
| Remote paired, hub sees presses, activity never starts | Missing `<EquadID>Root` map (for example, if the first activity was created from an older build or the Android app). Open Settings → Remotes → Activity buttons and assign the activity, or save an activity in the web/desktop wizard. |
| Steady red blink on the fresh hub | Normal "no config yet" indication. Not a fault. |

## Known gaps

### Still open

1. **POST-transport full root run is unproven** (smoke-tested only; still
   requires explicit opt-in via `--allow-unproven-post` in `wizard_bridge.py`).
2. **Standalone `run_harmony_hub_tool.py` CLI parity:** `usb-provision-local`,
   `usb-seed-automation`, and `usb-factory-reset`'s `0xFF/0x00` device-control
   reboot + replug guidance are implemented in
   `tools/hub-root/wizard_bridge.py` (used by the Desktop Setup Wizard), not
   yet wired as standalone actions in `run_harmony_hub_tool.py`.
   `usb-tde-enable` (with the `598` empty-marker fallback) is wired in both.
3. **Android blank-hub root map parity:** the web/desktop activity wizard
   creates `<EquadID>Root` automatically on a blank hub, while Android's
   `ActivityGraphBuilder.kt` does not yet.

### Fixed on `main` (from the original 2026-11-11 run)

- **Blank-hub resource seeding:** fixed in `payload/activity/codexactivity.lua`
  (`seedBlankHub()` + `config_new "all"`) and `netservicestarter.lua` boot
  seeding — `/api/activity-config` no longer 503s on an empty hub.
- **`<EquadID>Root` map creation:** fixed in the web/desktop activity wizard
  (`ensureRootMaps()` in `wizard-model.js`) for Smart Control (`16414`) and
  Companion (`16422`/`16423`).
- **Automated local provisioning and `AutomationConfig` seeding:** implemented
  as `usb-provision-local` (with numeric `remoteId` validation) and
  `usb-seed-automation` in `tools/hub-root/wizard_bridge.py` and the Desktop
  Setup Wizard.
- **Factory-reset reboot and replug guidance:** `wizard_bridge.py`'s
  `usb-factory-reset` now sends the USB device-control reboot (`0xFF/0x00`)
  after `/sys/reboot` and reports explicit power-cycle/replug instructions.
- **TDE `598` empty-marker handling:** `wizard_bridge.py`'s `usb-tde-enable`
  verifies `../../etc/tdeenable` and writes the fallback `"1"` marker
  automatically when the hub returns `598` (empty file).

## Hardware seen so far

| Skin | RAM (`MemTotal`) | SoC | Firmware before | Result |
|---|---|---|---|---|
| 106 | — | — | 4.15.330 | First run (above) |
| 106 | 64 MB (62524 kB) | AR9330 (Hornet) | 4.15.290 | Flashed, rooted, Melodious |
| 97 (×3) | 32 MB (30036 kB) | AR9330 (Hornet) | 4.12.36, 4.15.600 ×2 | Flashed where needed, rooted, Melodious |

The 64 MB unit has the same SoC and the same flash layout (data 5 MB,
cache 5 MB, root 4 MB) as the 32 MB ones; only the RAM differs. With
Melodious running it had about 33 MB free after boot, against about 1 MB
on a 32 MB hub.
