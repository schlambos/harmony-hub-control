# Requirements and compatibility

What Melodious needs, which Harmony remotes work with it, and the hardware it has been verified
against. The short version is in the [README](../README.md#requirements-and-compatibility).

## Requirements

| Requirement | Details |
| --- | --- |
| Harmony Hub | Firmware 4.15.600 or 4.11.6 (4.11.6 tested and contributed by @jupbek, #176), rooted. `hal` patches such as `--two-screen` and `--multi-remote` require 4.15.600. The desktop Setup Wizard roots and installs Melodious on existing, new or reset hubs. It's available in macOS and Windows releases from `v2.5.0` and [from source on Linux](SETUP_GUIDE.md). The bundled CLI, [`tools/hub-root/`](../tools/hub-root/README.md), works on all three platforms now; then run `install_webui.ps1` or `install_webui.py` ([fresh-hub CLI guide](FRESH_HUB_ACTIVATION.md)). The web and Android apps don't root hubs. |
| SSH key & Hub ID | Created automatically by the Setup Wizard, or printed/saved by the root CLI (`harmony_owner_*` in `~/.ssh` or `%USERPROFILE%\.ssh` on Windows, plus the numeric Hub ID — never guess the Hub ID). |
| Free flash | About 1.2–1.6 MB free on the hub's data flash (~0.65 MB for updates), checked automatically before writing anything — see [if the hub's flash is full](INSTALL.md#if-the-hubs-flash-is-full). |
| Computer or host | macOS (Desktop app or Python 3.10+), Windows (Desktop app or PowerShell), Linux (Desktop app from source or Python 3.10+), or Docker/Unraid ([UNRAID.md](../UNRAID.md)). CLI installs need only `ssh`, not `scp` or `sftp`. |
| Network | A trusted home network. The web app is plain HTTP. |
| Home Assistant (optional) | Any recent Home Assistant with [HACS](https://hacs.xyz/), reachable from the hub over plain `http://`. An MQTT broker is needed only for the MQTT bridge. |
| Android app (optional) | Android 8.0 or later ([`Android/README.md`](../Android/README.md) for source builds). |
| Desktop app (optional) | macOS 13+ (Apple silicon or Intel), Windows 10/11 x64 (unsigned), or [Linux from source](../desktop/README.md#linux-from-source). Windows downloads and the Windows/macOS Setup Wizard start in `v2.5.0`. Catalog lookup needs a Logitech account; source build prerequisites are in [`desktop/README.md`](../desktop/README.md) and [BUILD.md](BUILD.md). |

## Remotes

Designed for any remote that pairs with the hub; **validated on the Harmony Touch and Smart Control,
and a user reports the Harmony Elite works.**

| Remote | Status |
| --- | --- |
| Harmony Touch | Validated, with stock remote firmware: offline sync, hard keys, on-screen buttons, the number pad, gestures, device screens and press modes. |
| Harmony Smart Control remote | Validated, paired next to a Touch: pairing on the hub with no cloud (Settings → Remotes), its keys driving the same devices as the Touch's, and its activity buttons. It keeps no setup of its own; its buttons live on the hub. If it stops responding, take its coin cell out for 10 seconds, then pair it again. |
| Harmony Elite | Works, community-tested: pairing with no cloud and offline sync. A remote moved from another hub needs a factory reset and a restart before it pairs ([ACTIVITIES_GUIDE.md](ACTIVITIES_GUIDE.md#moving-a-remote-with-a-screen-to-a-new-hub)). Its home control buttons can be set like the Companion's, labeled by the Elite's light and plug icons (Light 1, Plug 1, Light 2, Plug 2), and are hardware-confirmed on a real Elite — all four icon buttons and + / − tested by @StreneSaco (#154), and assignment, sync to the physical remote and operation (including with no activity running) confirmed by @MiQ71 (#445) — as they are on a 950 ([HOME_CONTROL_BUTTONS.md](HOME_CONTROL_BUTTONS.md#harmony-elite-and-950)). |
| Harmony Companion remote | Supported: activity buttons and per-activity keys in its own maps, edited the same way as the Smart Control's, and its home control buttons (Light 1, Light 2, Plug 1, Plug 2, + / −), each a command, an activity or a sequence with a long press and + / −, for all activities or one ([HOME_CONTROL_BUTTONS.md](HOME_CONTROL_BUTTONS.md)). Community-tested. |
| Harmony 950 | Works next to a Touch on one hub ([TWO_SCREEN_REMOTES.md](TWO_SCREEN_REMOTES.md)). Its home control buttons can be set like the Companion's, labeled as physical dots (`• 1 dot`–`•••• 4 dots`): all four dot buttons and + / − are validated on a 950; a long press and one activity's own buttons are not yet ([HOME_CONTROL_BUTTONS.md](HOME_CONTROL_BUTTONS.md#harmony-elite-and-950)). |
| Harmony Ultimate | Community-confirmed in a dual-Ultimate + Companion setup ([TWO_SCREEN_REMOTES.md](TWO_SCREEN_REMOTES.md)). A never-activated Ultimate must sit on its cradle before its first offline sync so `setup.account?getProvisionInfo` succeeds; waking it near the hub isn't enough. |
| Other remotes that pair with the hub | Expected to work, but not yet tested. Features that need a screen apply only to remotes that have one. To see which model a paired remote is, look up its `EquadID` and `SkinId` in [API.md](API.md#rf-remotes). |
| Phones, tablets and computers | The web, Android and desktop apps. |

### A remote on old firmware

Melodious can't update a remote's firmware, and it has no step that applies a firmware file to a
remote. With the cloud blocker on, the hub answers a remote's own update check with "no update", so
a remote never receives a new version from the hub. Old firmware on a remote with a screen can stop
its first sync; the Remotes page and the Setup Wizard say so when pairing stalls ("Melodious does not
update remote firmware. Old remote firmware can stop the first sync, and only Logitech software can
update it"). If your remote stays on its setup screen after the
[pairing steps](SETUP_GUIDE.md#pairing-a-remote-with-a-screen-in-this-order) and
[Remote setup diagnostics](ACTIVITIES_GUIDE.md#if-the-remote-says-place-remote-on-cradle-or-account-conflict),
old firmware is one possible cause, and Melodious can't fix it for you.

### Remote and hub firmware files

If you need Logitech's official firmware files, for a remote or a hub, they are indexed at
[github.com/Ripthulhu/harmony-hub-firmware](https://github.com/Ripthulhu/harmony-hub-firmware), with
links to Logitech's own download servers. Every remote with a screen (Touch, Ultimate, Ultimate One,
Ultimate Home, Elite, 950) uses the same 4.15.330 file, SHA-256
`9bc098744943e86d8b6ddbbd75633ca2bc05970eaa42787b81fa8aa6ef1ed652`. Melodious doesn't download or
apply them for you.

Two or more remotes of the same model (e.g. two Smart Controls) can share a hub: turn on
**Settings → Experimental → Multiple remotes of one model** (or install with `--multi-remote on`).
They share one button setup. See [MULTI_REMOTE.md](MULTI_REMOTE.md).

Two remotes with screens (Touch, Ultimate, Elite, 950) can share a hub too and stay in sync: an
activity started on one shows on both. It is off unless you turn it on (`--two-screen once` in
`install_webui.py` or `-TwoScreen once` in `install_webui.ps1`, firmware 4.15.600) and was run on a
Touch with a 950 and confirmed on two Ultimates with a Companion. See
[TWO_SCREEN_REMOTES.md](TWO_SCREEN_REMOTES.md).

A lost or unused remote can be unpaired in **Settings → Remotes**: every radio slot has its own
**Unpair** button.

No remote needs modified firmware; reports for other remotes welcome
([CONTRIBUTING.md](../CONTRIBUTING.md)).

## 32 MB hubs

A Harmony Hub with 32 MB of RAM runs Melodious, with little memory to spare while idle. Melodious
starts only the services a setup uses: the network TV services and the Bluetooth keyboard helpers
run only on a hub that has such a device, and start as soon as one is added. What runs, what each
costs, and the measured idle memory before and after that change are in
[ARCHITECTURE.md](ARCHITECTURE.md#what-runs-while-the-hub-is-idle). The System page also displays
the hub's total memory size in plain words (for example `32 MB (30036 kB)` or `64 MB (62524 kB)`).

**How 32 MB hubs are tested (no real 32 MB hub was used):** all 2.6 verification at 32 MB comes
from the Path A hub VM (`tools/hub-vm`, Linux 2.6.31 kernel on QEMU Malta with Hub 1's flash
partition layout), **not** a real 32 MB Harmony Hub. Two VM memory profiles are exercised:

- `32-real` (`mem=33M`, `MemTotal` ~29,676 kB, within 2% of real 32 MB hubs' 30,036 kB): runtime,
  idle-memory, heavy-flow, and install/update verification.
- `32-tight` (`mem=23M`, `MemTotal` ~19,556 kB, calibrated to #453's installer-measured usable RAM
  floor): tight installer-capacity and memory-pressure (`hog`) verification.

Installs and updates at 32 MB are verified across all three installers (`install_webui.py`,
`install_webui.ps1` via `pwsh`, and the desktop updater `desktop/src/hub-update.js` +
`hub_update.sh`) using `tools/hub-vm/matrix.sh`: at `32-real` (`mem=33M`) from both `2.5.0` and
`2.6.0-rc3` across first install, update, reinstall, normal flash, and `106 KB` free, and at
`32-tight` (`mem=23M`) from `2.5.0` across normal flash, `184 KB` free, `106 KB` free, and
low-RAM pressure (`hog`) (`2.6.0-rc3` predates Stage 2's idle RAM reduction, so it OOM-kills at
`mem=23M` during test setup before the updater runs). On every release build, CI's
`payload-budget` check (`tools/ci/check_payload_budget.py`) verifies that upgrading from `2.5.0`
still fits the tightest supported 32 MB hub (`5,384 kB` usable RAM, `4,336 KB` `/cache`, `656 KB`
`/data` after automatic backup cleanup; current payload needs `641 KB` of `/data` with ~`48 KB` /
`2.8%` flash headroom), and `InstallerParityContract` asserts all three installers agree on
`tools/capacity_vectors.json`.

Heavy work is admitted the same way: a save, picture, favourite, Home Assistant or
remote-image change that would make the hub's engine decode its setup is refused
before anything is written when the hub does not have the free memory to do it
safely, with a message saying nothing was changed and to try again in a moment.
Without that check, a 32 MB hub under memory pressure does not fail the change:
the kernel kills other hub processes instead. The heavy flows (every editor's
save, picture uploads, backup download and restore, remote sync, Home Assistant
pushes, IR learn, Bluetooth, catalog import, the Logs/System pages, an engine
reload, and an activity start during a save) are exercised at 32 MB by
`tools/hub-vm/test_heavy_32mb.py`.

## Hardware tested with Melodious

Verified on a live hub, across hub control (IR/Bluetooth/network) and the HA integration:

| Hardware | How it's controlled |
| --- | --- |
| Harmony Hub, firmware 4.15.600 | Live 64 MB hub (62 MB reported) verified on hardware (firmware 4.11.6 also works, tested by @jupbek); 2.6 32 MB verification ran on the Path A hub VM (`32-real` `mem=33M` and `32-tight` `mem=23M`), not on a real 32 MB hub |
| Harmony Touch, Harmony Smart Control | Paired remotes (the Harmony Elite is community-tested too; see [Remotes](#remotes)) |
| LG webOS OLED TV (`OLED65C4PUA`) | Via Home Assistant `webostv` with Wake-on-LAN: stable HDMI 1–4 port switching and live theater/ARC state; also by IR. Hub-native LAN control (the webOS plugin, `wss:3001`/`ws:3000` + WoL, no HA required) is **experimental**: it has known problems on this webOS 24 TV (app-list disconnects, standby detection) — see [WEBOS_TV.md](WEBOS_TV.md) |
| Hisense Google TV (`75U8H`) | Natively over the network (the Android TV plugin, TLS) with Wake-on-LAN — see [ANDROID_TV.md](ANDROID_TV.md) |
| SEI Robotics Google TV box (`Box R 4K Plus`) | Via Home Assistant `androidtv_remote` (merged `media_player` + `remote`), and as a Bluetooth HID keyboard/remote target |
| Chromecast with Google TV | Bluetooth HID, including the consumer-page Home/Back and TV keys ([BLUETOOTH_KEYBOARD.md](BLUETOOTH_KEYBOARD.md)) |
| Chromecast Audio | Via Home Assistant (`cast`) |
| Nakamichi Shockwafe soundbar | By IR, linked to the LG's HDMI ARC port for theater state |
| Philips Hue lights | Via Home Assistant (`light`) |
| Nintendo Switch 2 | BLE wake only, **tested** (custom controller PIDs untested; [SWITCH2_WAKE.md](SWITCH2_WAKE.md)); Switch 1 wake and Switch controller input are not supported |
