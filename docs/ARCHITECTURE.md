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
  ├─ codex_androidtv ────► network Android/Google TVs (127.0.0.1:8095, BearSSL TLS)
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
  (MQTT), `codex_androidtv` (network TVs, BearSSL :8095), `netservicestarter.lua` (cloud block,
  sync, clock).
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
| `/data/codex/bt-devices.json` | Web UI (Bluetooth devices and scripts) and the pairing agent (`codex_bt_pair_agent`) | 12 devices × 32 commands × 2 KB scripts | The inventory is capped before every save (the agent's writes go through the same store) | Write fails → error reply |
| Small config files: `hub_id`, `cloud_blocker.conf`, `timezone.conf`, `ntp_servers.conf` (3 hosts), `activity-restrictions.json` (16 KB), `webui_auth.conf`, `ssh_key_only.conf`, `two_screen.conf`, `multi_remote.conf`, `bthid_target`, `bthid_profile`, `update_state.conf`, `usb_eth.conf` | Web UI routes (including same-hub bundle restore for `bthid_target`, `bthid_profile` and `usb_eth.conf`; `webui_auth.conf` and `ssh_key_only.conf` are never in a bundle), installers, services | Each is one small fixed-shape file (a form or a line) | Written whole from size-checked requests | Write fails → error reply or the install is refused |
| Flags: `reload_resources`, `repair_remote_maps` | Web UI (`request_resource_reload_names`), installers | A few names / an empty file; consumed and deleted by the engine | Appended by request, then read and removed | The reload is re-asked on the next save |
| Payload: `/data/codex/bin/*`, the payload scripts (`init.sh`, `codex_breadcrumb.sh`, `offline_egress_guard.sh`, …), `rcS.local`, the Dropbear wrappers, `/data/codex/modules` | The installers and `hub_update.sh` apply | The payload's fixed set, each file replaced whole | Capacity planned before any byte is sent; temp+rename; one file at a time; rollback copies in RAM | Refused before writing, or rolled back; a held binary is freed first |
| Two-screen hal patch: `/data/codex/hal_remotes`, `hal_remotes.tries` | The installer; `rcS.local` (tries) | The fixed patch set / one small counter, deleted once it loads | Replaced whole; appended per failed load | Refused; the retry runs next boot |
| `/cache/codex-install-*`, `/cache/codex-update-*` | Installer and desktop staging on RAM-short hubs | The upload being staged | Swept by `sweep_cache_stages` / `cleanup_stale_stages` on the next run (status runs it first on every desktop update) | Placement falls back to RAM or the install is refused |
| `/cache/bin/bthid_keyboard` | `init.sh`, `hub_update.sh` `start_services` | One symlink | Temp + rename, never `ln -sf` | The old link keeps working |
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
