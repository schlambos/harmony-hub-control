# How Melodious works

Melodious runs on a rooted Harmony Hub, next to Logitech's own firmware. It takes over the cloud's
jobs (devices, activities, remote sync) and connects the hub and Home Assistant both ways. This page
covers how the pieces fit, what offline operation means, and how presses, holds and gestures are
timed. For the HTTP API see [API.md](API.md); for the hub's own protocols and ports see
[PROTOCOLS.md](PROTOCOLS.md).

## Overview

```text
Phone or computer
  ├─ web app ─────► http://<hub-ip>:8080 ── codex_webui (one static C binary)
  ├─ Android app ─► the same API, plus the hub's WebSocket on :8088
  └─ desktop app ─► the web app's bundle; only the app itself talks to Logitech

codex_webui
  ├─ codex_hbus ─────────► the hub's activity engine (activities, IR, learning)
  ├─ codexactivity.lua ──► the hub's resource manager (every activity, device,
  │                         Home Assistant and screen save; publishes revisions)
  ├─ plugin-service ─────► network Android/Google TVs (com.melodious.androidtv, compat :8095, BearSSL TLS)
  ├─ codex_hal_ltcp, codex_bthid_keyboard, codex_bt_pair_agent ──► Bluetooth
  └─ JSON files on the hub's flash (/data)

Paired remote ◄── pull sync ── netservicestarter.lua (answers from local files)
Home Assistant ◄── webhook POST ── engine IP commands (Transport 64)
Home Assistant ──► POST /api/ha-state ──► RAM-only live state for the apps
Home Assistant ◄── remote entity ── the Melodious integration (activities and
                                    send_command back to the hub's API)
Home Assistant ◄─► MQTT ── codexmqtt.lua
Logitech cloud ✕  cloud tasks not started, hosts refused, WAN route removed
```

Both sides share the same apps, the same button mapping and the same save path. To the hub, an IR
code, a Bluetooth key and a Home Assistant action are all ordinary device commands.

- **On Logitech's engine:** stock activity engine/resource manager do IR, activities and the remote
  protocol; Melodious saves the engine's own way, so the remote accepts every change.
- **Server:** one static Zig-built MIPS binary (:8080, fork per request) with the framework-free web
  app compiled in (`harmony_shell_assets.h`) — one page, one script, one stylesheet.
- **Plugins:** `codexactivity.lua` (single writer: activities/devices/HA/screens), `codexmqtt.lua`
  (MQTT), `haautomation.lua` (HA lights/plugs on screen remotes' home-control UI), `plugin-service`
  (the network TV plugins, compat :8095/:8096), `netservicestarter.lua` (cloud block, sync, clock).
- **Transactional saves:** validate → back up → write → read back → reload → publish revision;
  failure restores prior files. Backups kept: 5 resource / 3 handoff
  ([INSTALL.md](INSTALL.md#rolling-back-an-update)). The remote *pulls* revisions, answered locally
  — [TOUCH_EDITOR.md](TOUCH_EDITOR.md). A setup changed since you opened it refuses the save.
- **HA path:** IP commands POST to the integration webhook (instant 200, service after); back the
  other way, a `remote` entity drives the hub API and live state lands in RAM-only `/api/ha-state`
  (stale 90 s). Rules: [HOME_ASSISTANT.md](HOME_ASSISTANT.md) · [API.md](API.md).
- **Network:** apps load nothing online — IRDB is browser-side on click, RemoteCentral fetch is on
  click (route removed by the blocker), Logitech only for catalog lookup.

## Offline operation

- **The cloud is blocked.** Logitech's cloud tasks don't start, Logitech/PubNub requests fail
  cleanly, and the internet route is removed — LAN, SSDP/mDNS discovery, MQTT and Home Assistant
  keep working.
- **The paired remote syncs from the hub.** Each save publishes a new revision, which the remote
  pulls within seconds — no MyHarmony account and no cloud copy to overwrite your edits.
- **Syncs finish offline:** the connectivity, time and device-content checks along the way are all
  answered locally.
- **The hub keeps its own time** over NTP (temporary route per query); set the time zone in System.
  You can choose a custom NTP server instead of the default public ones (System -> Custom NTP
  server, or `--ntp-server <host>`); then only that server is asked.
- **Local edits are protected:** System → Cloud egress turns the blocker on (there's no off
  control), and activity/device edits are refused while it's off.

Offline is the supported mode — Logitech app/cloud use can overwrite local edits
([SECURITY.md](SECURITY.md)).

## Files Melodious writes to hub flash

Everything the hub keeps lives on one 5 MB flash partition (`/data`, mtd4/mtd5) shared with
Logitech's own files — and, through the unionfs write layer, so does every file Melodious replaces
on the read-only root. An uncapped file there eventually fills the partition the hub boots from,
which is #575: rc1's `last-boot.log` trim could not size the file, the log grew until `/data` was
98% full, and the hub rebooted every 2 to 3 minutes (the engine stops touching
`/var/watchdog/luaworks` — OOM or failed saves — and the stock `/usr/bin/watchdog` resets the hub).

So every file Melodious writes to flash has a cap and something that enforces it, and
`tools/ci/check_flash_writers.py` (the `flash-writers` suite) fails when a new flash writer has no
entry. All Melodious *logs* except the breadcrumb live in RAM (`/var/volatile`), capped with one
rotation; the breadcrumb stays on flash because it is the evidence of why a hub rebooted.

| Path | What writes it | Cap | What enforces the cap | When flash is full |
| --- | --- | --- | --- | --- |
| `/data/codex/last-boot.log` | `codex_breadcrumb.sh` (one boot line, batched error flushes) | 32 KB; 256 KB hard limit | Bounded ring-buffer trim before and after every append; **fail-closed** appends (unknown size or failed trim refuses the write); enforced at boot before anything else writes; over the hard limit and untrimmable, the file is dropped and only its kept tail written back | Appends refused; the hub recovers its flash instead of reboot-looping |
| `/data/codex/hub-doctor.log` | The hub doctor (`netservicestarter.lua`, one note per repaired boot) | 16 KB | `doctorNote` drops the old notes past the cap; the diagnostic shows the newest ones | pcall'd: the note is dropped, the repair still runs |
| `/data/codex/hub-doctor-reboot` | The hub doctor (`netservicestarter.lua` `offlineSetup.writeDoctorReboot`) | One line, a few dozen bytes: one JSON object with `rule`, `time`, `uptime`, `skips` | Rewritten whole in place before a capped doctor restart (or a deferred boot), then read back to verify | Read or write fails (full flash): the doctor does not restart |
| Doctor `.bak` copies (`preferences.account.bak`, `preferences.mode<N>.bak[.1]`, `Context.json.doctor.bak`) | The doctor's rules and `routes_remote_diag.c` | The file each rule backs up; at most 2 copies of each | `saveDataFile` overwrite + `.bak`→`.bak.1` rotation; each rule runs once, then restarts the hub | The repair is refused and the original restored |
| `/data/luaworks/...` (statedigest, policymgr, preferences, engine files) | The engine (`saveDataFile`) and the web UI's import (`write_file_atomic_ex`) | Each file written whole from bounded memory; imports bounded by `MAX_IMPORT_BODY` | Engine writes are whole-file; import restores are temp+rename | Import refused/reported; engine saves are pcall'd |
| `/data/codex/statedigest-offer` | `netservicestarter.lua` sync baselines | A fixed ~50-byte record, written only when it changes | `statedigestRecord.write`'s change check | pcall'd: sync falls back to empty baselines |
| `/data/resources/*.json` (devices, activities, maps, protocols) | Web UI saves and imports | `MAX_RESOURCE_FILE` (2 MB) per file | Size-checked before every write; atomic temp+rename | Write fails → error reply; the old file stays |
| `/data/codex/resource-backups/<stamp>` + `settings_<stamp>` | Web UI backup before saves/imports | 4+1 generations per kind, each file ≤ 2 MB | `prune_resource_backups`/`prune_settings_backups` before and after every backup | The copy is skipped; the backup proceeds |
| `/data/codex-backups/webui-handoff-*` | Installers' handoff backups (`create_handoff`, `hub_update.sh` apply) | 3 generations (1 after a low-flash prune), 256 KB of sources | `prune_handoffs` / apply's stamp-ordered prune | Best effort: "handoff discarded" |
| `/data/codex/.hub-update-result` | `hub_update.sh` apply (the ok-reboot result) | Two short lines, overwritten per update | Temp + rename, best effort | Best effort; the app re-verifies after the reboot |
| `/data/codexmqtt/config.json` | Installers and the web UI (System → MQTT) | The form's fixed fields | Written whole, atomically (`write_file_atomic_secret`) | Write fails → error reply; old config stays |
| `/data/codex/ha-automation.json` | `codexactivity.lua` (`HA_FAMILY.automation`) | 128 compact entity specs plus one webhook URL (~24 KB max) | Written whole atomically only when changed; removed when empty | Write fails → rolls back `AutomationConfig` and returns an error |
| `/data/codex/bt-devices.json` | Web UI (Bluetooth devices and scripts) and the pairing agent (`codex_bt_pair_agent`) | 12 devices × 32 commands × 2 KB scripts | The inventory is capped before every save (the agent's writes go through the same store) | Write fails → error reply |
| Small config files: `hub_id`, `cloud_blocker.conf`, `timezone.conf`, `ntp_servers.conf` (3 hosts), `activity-restrictions.json` (16 KB), `webui_auth.conf`, `ssh_key_only.conf`, `two_screen.conf`, `multi_remote.conf`, `remote_models.conf` (6 lines), `bthid_target`, `bthid_profile`, `update_state.conf`, `usb_eth.conf` | Web UI routes (including same-hub bundle restore for `bthid_target`, `bthid_profile` and `usb_eth.conf`; `webui_auth.conf` and `ssh_key_only.conf` are never in a bundle), installers, services | Each is one small fixed-shape file (a form or a line) | Written whole from size-checked requests | Write fails → error reply or the install is refused |
| Flags: `reload_resources`, `repair_remote_maps` | Web UI (`request_resource_reload_names`), installers | A few names / an empty file; consumed and deleted by the engine | Appended by request, then read and removed | The reload is re-asked on the next save |
| Payload: `/data/codex/bin/*`, the payload scripts (`init.sh`, `codex_breadcrumb.sh`, `offline_egress_guard.sh`, …), `rcS.local`, the Dropbear wrappers, `/data/codex/modules` | The installers and `hub_update.sh` apply | The payload's fixed set, each file replaced whole | Capacity planned before any byte is sent; temp+rename; one file at a time; rollback copies in RAM | Refused before writing, or rolled back; a held binary is freed first |
| Two-screen hal patch: `/data/codex/hal_remotes`, `hal_remotes.tries` | The installer; `rcS.local` (tries, and the copy when USB Ethernet needs it) | The fixed patch set / one small counter, deleted once it loads | Replaced whole; appended per failed load | Refused; the retry runs next boot |
| `/cache/codex-install-*`, `/cache/codex-update-*` | Installer and desktop staging on RAM-short hubs | The upload being staged | Swept by `sweep_cache_stages` / `cleanup_stale_stages` on the next run (status runs it first on every desktop update) | Placement falls back to RAM or the install is refused |
| `/cache/bin/bthid_keyboard` | `init.sh`, `hub_update.sh` `start_services`; `codex_webui` only when the link is missing | One symlink | Temp + rename, never `ln -sf` | The old link keeps working |
| `/data/codex/androidtv`, `/data/codex/webos` | Web UI plugin inputs and same-hub bundle restore | Each member ≤ 2 MB | Written whole from size-checked requests; a same-hub restore writes each member whole (0600, folder 0700) from a bundle bounded by the 2 MiB import limit, refusing a bad member without stopping the restore | Write fails → error reply, or the member is named as skipped |
| Files Melodious only removes: `/data/codex/ir-events.log` (pre-2.6), `/data/codex/update-backups`, `/data/rootssh/bin/*`, Harmony-NG files | The legacy cleanups | — | Removed, never written | Nothing new is written |

The doctor's record also enforces the reboot cap: a restart less than an hour
ago skips every repair that needs a restart on that boot, and the remote setup
check hides Repair hub setup while the cap holds. With the clock unset at boot
(1970) the record counts deferred boots instead of trusting the clock, up to a
bounded number of retries.

The two file classes that had **no enforced cap** before #575: `last-boot.log` (its trim failed
open, and its memory was bounded by the file, not the cap) and `hub-doctor.log` (an append with no
size check at all). Everything else in the table already carried its cap.

## What runs while the hub is idle

A hub with 32 MB of RAM idles with only a few MB the system can still hand out, and every process
Melodious leaves running comes out of that. Before 2.6 each new service was started on every hub,
whether or not the setup used it, until an idle 32 MB hub in the hub VM was killing its own
processes for memory. So the rule is: **what the setup doesn't use doesn't run.** A service only
some setups need starts at boot only on a hub that has such a device, and starts the moment the
web app adds or pairs one, with no restart.

| Program | When it runs | Idle RSS (3.0: Linux 6.18, `mem=64M`, QEMU `idle-rss` gate) | What it is |
| --- | --- | ---: | --- |
| `offline_egress_guard.sh monitor` | Always | 852 kB (3.0: 1,592 kB) | The cloud blocker's route guard, with `init.sh`'s respawn shell and its `sleep 2` |
| `recovery_ap.sh monitor` | Always | 628 kB (3.0: 1,028 kB) | Watches the reset button for Wi-Fi recovery, with its `sleep 1`. Every five minutes it also runs the flash breadcrumb's flush, and every five seconds it checks that `codex_webui` is still running (see below) |
| `codex_webui` | Always | 300 kB (3.0: 320 kB) | The web UI and API, with its Touch sync probe child |
| `dropbear` | Always | 208 kB (3.0: 260 kB) | SSH: every install and update arrives over it |
| `plugin-service` | On every hub with at least 48 MB of RAM (it leaves with exit 3 below that) | 3.0: 1,064 kB with `init.sh`'s respawn shell and no plugin installed; a worker is not measured | 3.0 only: runs the device plugins (network Android/Google TVs, LG webOS, Roku, Samsung, Fire TV, Xbox, Denon/HEOS) and their workers, and keeps the compatibility ports 8095 and 8096 the engine sends to. It replaces the two TV services of 2.x |
| `androidtv_service.sh` | Only while its legacy TV is unconverted | Not measured | Keeps the 2.x Android/Google TV daemon working when the repository is offline. Stops after the plugin install |
| `webos_service.sh` | Only while its legacy TV is unconverted | Not measured | Keeps the 2.x LG webOS daemon working when the repository is offline. Stops after the plugin install |
| `hubd_service.sh` with `codex_hubd` | On 3.0 hubs with at least 40,000 kB of RAM (`init.sh` checks) | 3.0: 728 kB, no client connected | The engine and hal connection broker. Below the floor `codex_webui` keeps its in-process client |
| `melodious-usbd` | Always on 3.0 (stock `rcS` starts it as `/usr/bin/usbhid`) | 3.0: 100 kB | The USB port daemon, in place of the stock `usbhid` |
| `/init` | Always on 3.0 | 3.0: 140 kB | The stage-2 image's heartbeat: touches `/var/watchdog/hal` every four seconds |
| `ble_service.sh` with `codex_ble` | Only on Linux 6.18 with `usb_ble_dongle.conf` `ENABLED=1` | Not measured | BLE on the USB dongle. The script leaves at once anywhere else |
| `codex_bthid_keyboard` | Only with a Bluetooth keyboard target | 100 kB | Exact typing for the hub's Bluetooth keyboard. The setup has a target when `bthid_target` or `bthid_profile` is saved, or `bt-devices.json` has a device |
| `codex_bt_pair_agent` | Only with a Bluetooth keyboard target | Not measured | The Bluetooth HID control daemon (same three files). The hub VM has no Bluetooth controller, so its RSS is not in any figure here |
| `usb_eth_service.sh restart` | Only with USB Ethernet switched on | Not measured | The USB Ethernet worker (`usb_eth.conf` `ENABLED=1`) |
| `codex_breadcrumb.sh loop` | Only when the recovery monitor is not running | 680 kB | The breadcrumb's own five-minute timer, with its `sleep 300`. The fallback: normally `recovery_ap.sh monitor` calls the flush |

RSS is `VmRSS` from the Path A hub VM (`tools/hub-vm --kernel 2631`): the hub's 2.6.31 kernel has
no `smaps`, so there is no PSS, and RSS counts pages that processes share. The stock processes
(the engine at about 8 MB, `dbus-daemon`, `syslogd`, `hal`, `bluetoothd`, `wpa_supplicant`) are
Logitech's and not Melodious's to gate.

**How an on-demand service starts.**

- **At boot**, `init.sh` starts it when the setup has such a device. The 3.0 programs in the table
  above (`plugin-service`, `hubd_service.sh`, `ble_service.sh`) carry their own gate: a RAM floor, or
  Linux 6.18 with the dongle switched on, and `tools/ci/check_idle_budget.py` fails when the marker
  that makes them leave goes missing. The network TV workers are plugin workers, started and kept
  by `plugin-service`; only an unconverted legacy TV uses its 2.x service script.
- **After an install or update**, the three installers' restart step follows the same rule, and
  `codex_webui` starts the Bluetooth helpers only when `bt_keyboard_configured()` says so.
- **When a device is added**, with no restart: `codex_webui` starts both Bluetooth helpers when a
  keyboard is paired or connected, and the typing helper when text is sent. A converted network TV
  needs no start: its plugin worker is already under `plugin-service`. Restoring a backup starts whatever
  the restored setup uses.
- **The status polls start nothing.** The apps ask `/api/bt-text-status` on every hub; on a hub
  with no keyboard target it is answered idle (`"state":"no_target"`). `/api/androidtv/status` and
  `/api/webos/status` go to the plugin worker after conversion; an unconverted legacy TV keeps its 2.x service.
- **Removing the last such device does not stop its service at once.** It stops at the next boot or
  update. Stopping it at once would race the common fix of forgetting a TV and pairing it again,
  and the RAM matters at steady state, which the next boot reaches.

**One shell instead of two.** The breadcrumb's flush used to have its own resident shell and
`sleep 300`. The recovery monitor is awake every second anyway, so it now calls
`codex_breadcrumb.sh flush` every 300 passes. The flush itself is unchanged, including the 32 KB
cap and its fail-closed rule (#575); `init.sh` starts the breadcrumb's own loop only when the
recovery monitor is not there. The cloud blocker's guard and its respawn shell are untouched.

**If the web server dies, it comes back.** Nothing restarted `codex_webui` before: on a 32 MB hub
the kernel can kill it when memory runs short, and the hub's whole interface then stayed down
until a power cycle. The same recovery monitor now checks every five passes (about five seconds)
that the server is still running and starts it again — no new resident process, so the idle
budget above does not move. It stands aside while an installer holds it off: the three
installers write `/var/run/codex-webui-hold` (an expiry, uptime + 900 seconds) before an update
can stop the server and again in their restart step, and remove it once the new copy is running,
so the old copy never comes back mid-update; a stale hold expires on its own. With Melodious
turned off (`/etc/melodious-off`) the monitor loop has already exited and the check starts
nothing. A server that dies straight after each restart is not chased forever: tries back off
(10, 20, 40, 80 seconds), and after five in a row that never stayed up for a minute it stops
with one line in `/var/volatile/codex-recovery.log`.

**Measured** on the hub VM, Path A kernel 2.6.31, from Hub 1's flash copy with its Android TV,
LG webOS TV and Bluetooth keyboard setup signals removed (a hub that uses none of the three):
settled, idle for five minutes, then three samples a minute apart. Installer-usable RAM is
`MemFree + Inactive(file) + SReclaimable`, the sum the installers measure.

| Profile | | MemFree kB | Installer-usable kB | Melodious processes, VmRSS sum kB |
| --- | --- | --- | --- | --- |
| `32-tight` (`mem=23M`, MemTotal 19,556 kB) | before | 1,340 / 1,020 / 868 | 3,636 / 3,512 / 3,340 | 3,488 / 3,488 / 3,488 |
| | after | 1,368 / 1,008 / 1,356 | 3,776 / 3,760 / 3,700 | 1,560 / 1,560 / 1,560 |
| `32-real` (`mem=33M`, MemTotal 29,676 kB) | before | 1,404 / 2,688 / 1,476 | 9,212 / 9,016 / 8,896 | 3,500 / 3,500 / 3,724 |
| | after | 1,472 / 1,200 / 1,116 | 9,224 / 9,212 / 9,388 | 1,560 / 1,560 / 1,560 |
| `64` (`mem=64M`, MemTotal 61,196 kB) | before | 18,740 / 18,196 / 16,460 | 38,152 / 37,996 / 37,576 | 3,500 / 3,500 / 3,720 |
| | after | 19,428 / 19,196 / 18,188 | 38,288 / 38,328 / 38,304 | 1,560 / 1,560 / 1,560 |

Three idle samples a minute apart, after five minutes idle. Melodious's own processes shrink by
about 1.9 MB of VmRSS on every profile. Installer-usable RAM rises by less than that, about 0.2 to
0.4 MB at 32 MB (medians), because RSS counts shared pages and the kernel hands freed pages to the
file cache. The plainer gain is in pressure: in an earlier pair of `32-tight` runs, over one idle minute the
kernel's reclaim scanned 19,612 pages before and 256 after, and took 281 major page faults before and 19
after.

A 30-minute idle soak at each 32 MB profile, from the moment the hub reports ready:

| Profile | | OOM kills | Engine pid | Hub restarts | Longest `/var/watchdog/luaworks` gap |
| --- | --- | --- | --- | --- | --- |
| `32-tight` (`mem=23M`) | before | 1 (`dbus-daemon`) | unchanged | 0 | 180 s |
| | after | 0 | unchanged | 0 | 127 s |
| `32-real` (`mem=33M`) | before | 0 | unchanged | 0 | 123 s |
| | after | 0 | unchanged | 0 | 127 s |

The long watchdog gaps fall at the same minutes (15 and 16) in every run, before and after alike:
that is the engine's own work at that point in the VM, where the stock watchdog daemon is absent, so
it is not caused by this change and it is not fixed by it. On a real hub that daemon resets the hub
after 15 s, so it belongs to the boot and long-uptime work that follows this.

`tools/ci/check_idle_budget.py` (the `idle-budget` suite) keeps this table honest. It reads every
place that starts a Melodious program on the hub (`init.sh`, the three installers' restart step,
`codex_webui`'s start-up) and fails when one starts a program the table does not declare, when an
on-demand program is started without its setup gate, or when the always-on rows add up to more
than 2,000 kB. A new always-on program is a decision that costs every 32 MB hub its RSS: measure
it on the hub VM, add its row here and in the check, and raise the budget in the same change.

## What the hub does

A summary of the features each user guide walks through.

**Devices and codes** ([DEVICES_AND_CODES_GUIDE.md](DEVICES_AND_CODES_GUIDE.md))

- **Device settings:** power mode (discrete/toggle/none), warm-up, Always on / Keep on, inputs,
  timing. **Learn a button** from the original remote, then test and save.
- **Import codes** via IRDB search, Flipper `.ir` files, pasted IRDB CSV / `name|mode|code` / Pronto
  hex, a RemoteCentral fetch, or typing a code — NEC, Samsung, Sony, RC5/6 and more converted with
  proper frame timing.
- **Logitech catalog** (Desktop app on Windows, Linux, macOS + Android app): sign in, search
  brand/model, preview (skips explained), import. Credentials never reach the hub. See
  [DESKTOP_APP.md](DESKTOP_APP.md) · [ANDROID_CATALOG.md](ANDROID_CATALOG.md).
- **Find what works:** Send all (dry run, set gap, Stop) or the IR lab scratch device.

**Activities** ([ACTIVITIES_GUIDE.md](ACTIVITIES_GUIDE.md))

- **Setup wizard:** Name → Devices → Inputs → Buttons (36 keys, press + hold) → Review. New
  activities power on Display → Volume → Player with waits between devices (2.5 s TV, 1.5 s
  AVR/soundbar, 1 s player) and get the Touch's number pad and on-screen Home button; existing ones
  keep their saved order/waits.
- **Advanced editor:** roles, per-remote button maps, activity JSON. Android adds **Start and end**
  (power order + start/end commands).
- **Saves are transactions:** validated, written, read back, rolled back on failure; a setup changed
  since opening refuses the save.

**Network TVs** ([ANDROID_TV.md](ANDROID_TV.md))

Android/Google TV over the network, not IR: Devices → + → **Android or Google TV on the network**,
type the on-screen pairing code, name it. Every key then goes over the network (power on from
standby, Wake-on-LAN for deep sleep), PowerOn/Off never toggle wrong, and the TV works in
activities, on buttons and on Touch screens.

**Bluetooth keyboard** ([BLUETOOTH_KEYBOARD.md](BLUETOOTH_KEYBOARD.md)) and **wired Ethernet** over
a self-powered OTG micro-USB Realtek adapter ([USB_ETHERNET.md](USB_ETHERNET.md)).

**More on the hub**

- **Backup/restore:** ten single exports or one owner bundle — pre-checked restores, rolling backups.
- **Wi-Fi recovery:** hold reset → open `Harmony-Recovery-xxxxxx` network, portal at
  `http://192.168.76.1/` ([SECURITY.md](SECURITY.md)).
- **Sign-in** (optional HTTP Basic) and a **local HTTP API** for scripts/automations:
  [API.md](API.md).

## Buttons, gestures and timing

Same behaviour for IR, Bluetooth and Home Assistant commands; timings measured on the Harmony Touch.

### Where a command can go

| Control | What the remote sends | Notes |
| --- | --- | --- |
| Hard keys | `press`, then `hold` every 300 ms, then `release` | The wizard writes the hub's activity map and copies the keys to the remote's map. Only changed keys are copied, so mappings that exist only on the remote survive. |
| On-screen buttons | `press` and `release`, plus `hold` every 300 ms while held | Each button keeps its slot. A new button takes the lowest free slot, and nothing is renumbered unless you move a button. |
| Number pad | A single `fire` per digit | Kept in its own slot space. |
| Gestures (`SwipeUp`, `SwipeDown`, `SwipeLeft`, `SwipeRight`, `Tap`) | Resolved on the remote, against the target device's screen, then sent as an ordinary press | The target device needs a screen with that command. If a gesture resolves to a hard key, the activity must map that key too. |

Edit via Activities → ⋮ → **On-screen buttons** (`#touch/<id>`, one tap from the running activity):
on-screen/hard-key/gesture tabs, hold picker, gesture simulator, device-screen Make/Rebuild/Remove
(HA auto). Android: on-screen/buttons only. Details: **[TOUCH_EDITOR.md](TOUCH_EDITOR.md)**.

### Press modes

| Mode | What happens | Default for |
| --- | --- | --- |
| Standard | Fires on press, then again on every hold, about every 300 ms | Step commands (`VolumeUp`/`Down`, `BrightnessUp`/`Down`, `SpeedUp`/`Down`) and commands that are safe to repeat (`PowerOn`, `Play`) |
| One-shot | Fires once: at release if you let go before about 600 ms, or at about 600 ms if you hold. Later holds are ignored | `PowerToggle`, `PlayPause`, `Mute`, `SkipForward`, `SkipBack`, `Run`, `Activate`, `Press` |
| Short + long | One command for a tap, another for a hold | — |

One-shot reuses the hub's long-press handling so a held toggle fires a single webhook instead of
flipping twice; gestures can't use it, so the editor warns on gesture toggles. The Home Assistant
side of these rules is in [HOME_ASSISTANT.md](HOME_ASSISTANT.md#press-hold-to-ramp-and-one-shot-toggle-semantics).
