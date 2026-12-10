# Melodious 2.6.0-rc1

Melodious 2.6.0-rc1 is the first release candidate for 2.6.0. The feature list is frozen, and any
later candidates will fix bugs found in this build.
[Melodious 2.5.0](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0) stays the
stable release. This release adds custom activity icons, favorite channels and action tiles for
screen remotes, sequences on hard keys and in the web editor, held activity start steps, custom
device-screen rows and keys that survive rebuilds, remembered device inputs across reboots, full
v3 backup and restore across hubs and on Android, a hub switcher, a faster in-process web remote,
logs moved to RAM with a flash breadcrumb, and fixes across Bluetooth, Logitech catalog imports,
firmware 4.11.6 network devices, LG webOS TVs, and rooting hubs stuck on 203.

Some parts are experimental or only checked by automated tests. Each one is labelled where it is
described, and [Known limitations](#known-limitations) lists what has not yet been tested on real
hardware.

## What you will notice

- **More control over your remote buttons.** Assign activities and sequences to hard-key presses
  or holds (#369), and hold commands on digit and hard keys (#248). Edit sequence steps, waits
  and timed holds (0.5 to 5 s for IR and Bluetooth) from the web and desktop apps as well as
  Android, with edits reaching every remote that runs the sequence.
- **Activity icons, favorite channels and action tiles.** Set custom icons for activities and edit
  favorite TV channels with uploaded logos (@mirsadone, #240), or add an action tile that runs a
  device command from the favorites grid (@HGBaum, #310). The on-screen button picker now shows
  previews of the 98 icons drawn by a Harmony Elite (@HGBaum, #310).
- **Device screens and keys keep your edits.** Rename, reorder, hide and choose icons for device
  screen rows (#310), and set custom device-mode hard keys (#276), without losing them when a
  screen rebuilds or Home Assistant updates its devices.
- **Back up and restore from Android, web or desktop.** Export and restore full v3 backups from
  the same hub or move a setup to another hub (#360). Restore reports what it skips, and bringing
  over Logitech account files from another hub is optional and off by default.
- **Switch hubs in the desktop and Android apps.** Save multiple hubs, give them names and switch
  between them without re-entering addresses, with each hub's sign-in kept separate (#282).
- **Faster web remote and fewer flash writes.** The web server talks to `hal` and the Harmony
  engine directly in-process instead of spawning helper processes per tap and poll, fixes a
  60-second engine freeze, and moves routine logs to RAM with a 32 KB flash breadcrumb across
  reboots.
- **Android signing key changed.** This build uses a new Android release key (certificate SHA-256
  starting `b2215874`). You must uninstall 2.5.0 before installing 2.6.0-rc1, which clears saved
  hubs and settings inside the app.

## What's new

### Setup and install

- **Rooting hubs stuck on 203 or empty TDE markers.** The root tool fills an empty `/etc/tdeenable`
  marker, retries `203 Firmware download in progress` replies, clears stale `/cache/tempOta*.zip`
  packages blocking recovery, and adds `--action usb-tde-enable` to the standalone CLI. On the hub,
  Melodious also settles the stock software-update status offline when the cloud blocker is active
  (#377). Not yet confirmed on hardware. See
  [Fresh hub activation](https://github.com/schlambos/harmony-hub-control/blob/main/docs/FRESH_HUB_ACTIVATION.md).
- **Coming from Harmony-NG.** Both installers now scan for leftover Harmony-NG files before making
  changes, back up and remove the `/usr/sbin/dropbearkey` symlink that blocked installs (#303),
  and stop cleanly with instructions if Harmony-NG is still active. See
  [Coming from Harmony-NG](https://github.com/schlambos/harmony-hub-control/blob/main/docs/INSTALL.md#coming-from-harmony-ng).
- **Key-only SSH.** Pass `--ssh-key-only on` (`-SshKeyOnly on` on Windows) to start Dropbear with
  password logins disabled (`-s -g`). Reboots and updates preserve the setting; password logins
  stay on by default (#299). See
  [Security](https://github.com/schlambos/harmony-hub-control/blob/main/docs/SECURITY.md#ssh-logins).
- **Logs in RAM and a flash breadcrumb.** Melodious's own startup, recovery AP, Bluetooth keyboard
  and IR event logs now live in `/var/volatile` with size caps and one rotation instead of wearing
  hub flash. A 32 KB flash breadcrumb (`/data/codex/last-boot.log`) records one line per boot plus
  error-level lines in batched five-minute flushes, shown on **System → Logs** under **Before the
  last reboot**. Not yet checked on a real hub.
- **Backup and restore v3.** Full backups (`formatVersion: 3`) include hub settings, NTP servers,
  two-screen and multi-remote flags, remote backgrounds and remote images. Raw JSON restores
  (`POST /api/import`) accept bundles up to 2 MiB with lower memory use, detect same-hub versus
  other-hub restores, skip hardware-specific files on another hub, and keep Logitech account files
  off by default (#360). Covered by automated and emulator tests only.
- **Ubuntu Setup Wizard confirmation and Gentoo packaging.** The Linux Setup Wizard and desktop
  app ran end to end on Ubuntu across three hubs (@apnar, #302), so the "Not fully tested, needs
  confirmation" label is removed (Linux desktop still runs from source). Added a Gentoo ebuild for
  2.5.0 (@SDNick484, #281, #313, not run on Gentoo).

### Remotes

- **Activity icons and Logitech image sync.** Set an activity's icon on the remote from a symbol
  and color or an uploaded image in **Activities → Advanced editor**, and sync existing activity
  icons and channel logos from Logitech in desktop **Settings → Logitech account → Sync user images
  from Logitech** (@mirsadone; tested on Hub 4.15.600 with two Harmony Ultimates and a Companion).
  See [Remote images](https://github.com/schlambos/harmony-hub-control/blob/main/docs/REMOTE_IMAGES.md).
- **Favorite channels and action tiles.** Edit favorite TV channels and upload logos (scaled to
  108x108) in web, desktop and Android, served offline from the hub (@mirsadone, #240; tested on
  two Harmony Ultimates for adding, reordering and logos; tuning a newly added favorite and Touch
  are untested). **Action tiles** let a favorite run a device command instead of tuning a channel
  (@HGBaum, #310; automated and stock-engine proof only, not yet tried on a real remote). Favorites
  appear on the remote only in the hub's default Watch TV activity.
- **Elite icon picker.** The icon picker for on-screen buttons and device screen rows shows all 98
  CC0 icons redrawn by @HGBaum with descriptions (#310), compiled into the apps so no extra hub
  requests are sent.
- **Device-screen row editor and persistent hard keys.** **Remote screen rows** on a device's menu
  (web, desktop and Android) lets you rename, reorder, hide and pick icons for rows (#310). **Remote
  screen keys** saves custom device-mode hard-key assignments and explicit clears (#276). Both
  survive screen rebuilds and Home Assistant pushes. Automated tests only.
- **Sequences on hard keys and web sequence editor.** Assign sequences to hard-key presses or
  holds on remotes with and without screens (#369), create sequences on hubs without a screen
  remote, and edit sequence steps, waits (0.5 to 30 s) and timed holds (0.5 to 5 s for IR and
  Bluetooth) in the web and desktop **Sequences** tab. Edits and deletes reach every remote's copy.
  Automated tests only.
- **Held actions on digits and start/end steps.** Separate Hold / Custom Hold on ordinary
  on-screen buttons and Smart Control or Companion hard keys (including `0` to `9` digits) can
  start an activity or run a sequence (#248). Activity start and end steps can also hold an IR or
  Bluetooth command for 0.5 to 5 s (for example LG webOS Quick Access app shortcuts), with a guided
  Start & end editor in the web/desktop activity wizard. Automated tests only. See
  [Hold a command as a start step](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ACTIVITIES_GUIDE.md#hold-a-command-as-a-start-step)
  and [Touch editor](https://github.com/schlambos/harmony-hub-control/blob/main/docs/TOUCH_EDITOR.md).
- **Official firmware index.** Added a pointer to `Ripthulhu/harmony-hub-firmware` for official
  Logitech hub and remote firmware files in
  [Compatibility](https://github.com/schlambos/harmony-hub-control/blob/main/docs/COMPATIBILITY.md#remote-and-hub-firmware-files).

### Devices

- **Remembered device inputs across reboots.** The hub saves each tracked device's input across
  reboots (writing only when an input changes) and lets you correct what the hub believes without
  sending any IR, Bluetooth or network command, in **Fix it** on web, desktop and Android (#307).
  Automated tests only.
- **Remove Logitech home-control devices.** Devices added in the Logitech app (such as Hue lamps
  and scenes in `AutomationConfig.json`) appear under **Home control (added in the Logitech app)**
  with a **Remove** button that clears their activity and Home Control bindings (#352). Removing one
  device on a bridge lasts until the next reboot or automation refresh unless the last device on the
  bridge is removed. Automated tests only. See
  [Devices guide](https://github.com/schlambos/harmony-hub-control/blob/main/docs/DEVICES_AND_CODES_GUIDE.md#remove-a-light-or-scene-added-in-the-logitech-app).
- **Web device pairing and send status.** Pair a Sony TV, NVIDIA Shield, network TV or stock
  Bluetooth device again from its device page, see pairing status, and get honest command send
  results (@apnar, #290, #315; Shield and Sony Bravia tested by @apnar).

### Activities

- **Power-only job ("Also turn on with this activity").** Add devices that only follow activity
  power on and off without taking volume, input or channel duties, in the web/desktop wizard,
  Android editor and Advanced editor (#292). Automated and stock-loader tests only; not yet checked
  on a real screen remote. See
  [Activities guide](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ACTIVITIES_GUIDE.md#step-2-pick-devices-and-give-each-one-a-job).
- **MQTT start and stop outcomes.** The MQTT bridge publishes each finished activity start and stop
  outcome (activity id, name, `ok`, `errorCode`, `error` and failed steps) to
  `<base>/activity/outcome` and `lastOutcome` in `<base>/state` (#291). Automated tests only. See
  [Home Assistant and MQTT](https://github.com/schlambos/harmony-hub-control/blob/main/docs/HOME_ASSISTANT.md#start-and-stop-outcomes).

### Apps

- **Hub switcher in desktop and Android.** Save multiple hubs, see online status, rename or remove
  hubs, and switch via the top-right switcher in desktop or dropdown in Android, with an
  unsaved-changes prompt (#282). Automated two-hub tests only. See
  [Desktop app](https://github.com/schlambos/harmony-hub-control/blob/main/docs/DESKTOP_APP.md).
- **Android Back up and restore and Favorites editors.** Added **Settings → Back up and restore** to
  save and restore hub backups, and **Activities → ⋮ → Favorite channels** (plus a ⋮ menu on the
  running activity card) for favorites and action tiles. Automated and Robolectric tests only.
- **Optional Docker web gateway.** Added a separate Python 3.15 containerized browser remote
  (`web-gateway/`) sharing one persistent HBus connection across browsers, with repeat-tap and hold
  smoothing for Apple TV (@DonPablo1010, #320, #332; tested on AMD64 with a real iPhone and Apple
  TV; ARM64 untested; no built-in authentication, so run only on a trusted network or behind an
  authenticating reverse proxy). See
  [web-gateway/README.md](https://github.com/schlambos/harmony-hub-control/blob/main/web-gateway/README.md).
- **Faster web remote.** The hub web server runs `hal` and HBus engine calls in-process with hard
  deadlines and direct `/proc`/system reads instead of forking helper commands on every button tap
  and status poll. Automated and emulator tests only.

### Home Assistant

- The [integration](https://github.com/schlambos/ha-melodious) is at **0.7.8** (opt-in pre-release
  in HACS), adding visible hub-to-HA webhook dispatch/skip/error logs, webhook target mismatch
  warnings, redacted webhook IDs in logs and notifications, and Home Assistant diagnostics with
  secrets redacted. The fix for firmware 4.11.6 hubs dropping Home Assistant commands is on the hub
  side in 2.6.0-rc1.

## What's fixed

### Saving and editing

- Imported Logitech catalog devices that require an IR protocol not yet on the hub or account now
  preview only importable commands (#289, @timothyallan), and, with your approval on an account
  with an active hub, temporarily add the device to your Logitech account, read the protocol and
  delete the temporary device (#285, @smokeymount; #325, @jeffp92; also @jongyrocka). Live probe
  verified; full account-add round trip automated-only.
- Editing or deleting a sequence in the Android app now updates every remote's copy of that
  sequence instead of leaving Smart Control or Companion keys running the old steps.
- Fixed a hub 32 KB reply limit that hid the Logitech home-control device list on hubs with many
  lights (#352).

### Remotes

- **Bluetooth pairing record repair.** Screen remotes (such as Harmony Touch) no longer refuse
  stock Bluetooth devices with "You have to use the Harmony App to pair this device", and D-pad
  handling on Fire TV Bluetooth targets is bounded (#308 @way-lo, #288 @KlausFindus; follow-up #368
  creates `/data/luaworks/harmonyengine/` and reloads the engine, automated-only).
- **Bluetooth keyboard on Android 14.** Kept Android 14 hosts working with the `btkeyboard`
  profile by stripping HID battery reports and repairing ATT records (@OrganoidSchnitzel, #264,
  #280, #122; tested on Hub 4.15.600 with a Homatics box).
- **Screen remote sync loops and setup screen.** Fixed `content://1.0/service/...` sync loops
  (#300, @Lupick) and offline `setup.account?autoProvisionFromHub` setup hangs (#296, @poudenes),
  and added provisioning and statedigest diagnostics for open issues #278 (@keanemachine) and #380
  (@davidh62). Automated tests only; not yet confirmed on a real remote.
- **Device-mode and device-screen maps.** Built `16417Device<id>` maps on IR creation, learning
  and imports, and supported creating device screens on hubs paired to a screen remote without a
  Harmony Touch template map (#297, @gaetan-petit). Automated tests only.
- **Home Control button precedence.** Melodious Home Control bindings now win over leftover
  `AutomationConfig` entries from Logitech (#301, @saucep).
- **Android activity keys and Bluetooth parity.** Made number and color keys reachable in the
  Android activity remote (#277, #337, @jluc2808; #384 remains open for follow-up reports), and
  brought Android's Bluetooth keyboard setup to parity with web (all five profiles, `"Harmony
  Keyboard"` pairing name, start/stop pairing, link status, BLE/classic scan and connect) (#287,
  @KlausFindus).

### Devices

- **Network-device commands on firmware 4.11.6.** Installed a `4.15.600`-compatible `ipmanager`
  send path on firmware `4.11.6` so Home Assistant, Android TV, webOS, Switch 2 and Bluetooth
  keyboard commands are actually sent instead of dropped with `no matching plugin found` (#326,
  ha-melodious#36, @jupbek). Tested under `qemu-mips` with @jupbek's 4.11.6 Lua tree; not yet
  confirmed on a real 4.11.6 hub.
- **LG webOS TVs (experimental).** Tested live on a real `OLED65C4PUA` (webOS 24): switched app
  discovery from `listApps` to `listLaunchPoints`, discarded oversized WebSocket frames without
  dropping the connection (#335, @cweihrauch01; C6H oversized `launchPoints` frame drop
  automated-only), detected Quick Start+ standby via `power/getPowerState`, refused non-power keys
  while off, and held commands during Wake-on-LAN wakeup so inputs are not lost.
- **Network TV wake and Roku transport.** Added `KEYCODE_POWER` wake fallback for Sony BRAVIA
  Android TVs from standby (#326, @jupbek), stopped Roku and other network devices from falling
  back to IR (#324, @tbowmo), and stopped labelling stock IP devices as Home Assistant devices
  (@apnar, #286). Automated tests only for #326/#324.
- **IR learning (`ir.cap`).** Captured timings directly via `hal`, rejected timing-less status
  replies instead of saving broken Raw commands, and fixed mark-inclusive space subtraction and
  carrier rounding (ha-melodious#30, @migsun). Automated tests only.
- **Hide IR command editor for Home Assistant devices.** Prevented editing, deleting, learning or
  importing IR commands on Home Assistant devices in web, desktop and Android (ha-melodious#32,
  @EDelsman).

### Hub and installers

- **60-second hub engine freeze and crash-log noise.** Made `broadcastEvent` fire-and-forget to
  stop 60-second engine stalls, replaced repeating LAN advertise `log.error` crash logs, slowed
  the `workerLoop` poll from 100 ms to 500 ms, and fixed `rawget`/`rawset` startup errors on the
  hub engine (#362, @jluc2808). Tested under `qemu-mips` with stock Lua.
- **Activity start/stop step errors.** Activity start and stop lists no longer abort remaining
  steps when one step fails, and routine step lines no longer emit crash-log warnings (#294,
  @jluc2808).
- **Security hardening.** Added same-origin `Origin` vs `Host` checking on web POST routes,
  fail-closed secret redaction so secrets never leak into backups or downloads, bounded request and
  JSON parsing, `0600` permissions with pruning to 5 settings backups, per-hub credential isolation
  in desktop and Android (#282), and an unsigned accumulator fix for base64 decoding.
- **Docker/Unraid reverse proxy.** Updated the Docker nginx config (`docker/manager.py`) to pass
  the browser's original `Host` header through (`$http_host`) so saving works with the cross-site
  `Origin` check.
- **Restore and installer reliability.** Waited for hub readiness before restoring resources
  (@apnar, #283; tested on a 64 MB hub), fixed `restore_backup` rollback on stock `ash` (tested on
  Hub 2) and PowerShell `restore_backup.ps1` (`head` and `$B` expansion, #300), waited for the
  target firmware version in the Setup Wizard (#334, @davidh62), cleared desktop RAM staging on
  refused or rolled-back updates (@mirsadone, #338; memory refusal tested on Hub 4.15.600) and on
  status checks, accepted older wizard payloads in the 2.6 hub ZIP, and fixed Linux Setup Wizard
  SSID pre-fill and erase warning wording (#302, @apnar).

### Home Assistant

- Hub-to-Home Assistant webhook calls log failure reasons and echo the hub's stored webhook target
  on device commit (ha-melodious#36, @jupbek).
- See [ha-melodious 0.7.8](https://github.com/schlambos/ha-melodious/releases) for the integration
  side.

### Apps

- **Android build JDK detection.** Updated `Android/deploy_to_phone.sh` (`jdk_env.sh`) to select
  a working JDK 17 or 21 automatically when building from source (#391, @nephster13).

## rc1: please test

Save a full backup from your current hub before upgrading. Download the candidate directly from the
[v2.6.0-rc1 release page](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc1).
Pre-releases are hidden from the desktop and Android auto-update checks unless you install them
manually.

- **Hub and remote:** After upgrading from 2.5.0, restart the hub. Start and stop an activity,
  then try taps, holds, sequences, remembered inputs and Bluetooth pairing. Check that your existing
  button assignments still work. If you run firmware 4.11.6, test Home Assistant or network TV
  commands.
- **Elite or other screen remote:** Save and sync a changed screen, custom device-screen rows and
  custom device-mode hard keys. On an Elite, try a channel favorite and an action tile in the
  activity marked as the default for watching TV.
- **Apps:** Switch between saved hubs if you have more than one. On Android, try exporting and
  restoring a backup, including a backup from another hub if you have a spare.
- **Firmware 4.11.6, rooting and webOS:** If you hit a 203 error rooting an unrooted hub, or have
  a 2024+ LG webOS TV or firmware 4.11.6 hub, report what happens.

Report problems by commenting on an open issue or opening a new one in
[GitHub Issues](https://github.com/schlambos/harmony-hub-control/issues). Include the candidate
version (`2.6.0-rc1`), app and OS, hub firmware, remote model, and steps to reproduce. If logs
help, include the relevant lines from **System → Logs** (including **Before the last reboot**) with
passwords, account files and webhook URLs removed.

## How to update

Your devices, activities, button assignments and settings are kept.

1. **Hub.** Download `melodious-hub-2.6.0-rc1.zip` from the
   [release page](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc1), unzip
   it, and run the installer:
   - Windows: double-click `Install_Harmony_Control.cmd`, or run
     `.\install_webui.ps1 -HubHost <hub-ip>`.
   - Linux and macOS: `python3 install_webui.py --hub-host <hub-ip>`.

   The hub restarts once at the end. If the installer stops with `BLOCKED_CAPACITY`, see
   [If the hub's flash is full](https://github.com/schlambos/harmony-hub-control/blob/main/docs/INSTALL.md#if-the-hubs-flash-is-full).
2. **Desktop app.** Install the 2.6.0-rc1 app over the old one (`Melodious-2.6.0-rc1-win-x64-setup.exe`
   or `.zip` on Windows; `Melodious-2.6.0-rc1-arm64.dmg` or `x64.dmg` on macOS; run from source on
   Linux). To update the hub from the app instead of step 1, install the 2.6.0-rc1 app first, then
   use **Settings → Updates → Update hub…** with `melodious-hub-2.6.0-rc1.zip`.
3. **Android app (important: uninstall 2.5.0 first).** This build is signed with a new release key
   (certificate SHA-256 starting `b2215874`, because the previous key was lost). Android refuses to
   install `melodious-2.6.0-rc1.apk` over 2.5.0. **Uninstall the 2.5.0 app first, then install
   `melodious-2.6.0-rc1.apk` fresh.** Uninstalling clears saved hubs and app settings inside the
   Android app, so you will sign in to your hubs again; it does not change anything on the hubs
   themselves. Every release from 2.6.0-rc1 onward uses this new key.
4. **Home Assistant.** Enable pre-releases for Melodious in HACS and update to **0.7.8**.

[INSTALL.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/INSTALL.md#updating)
has the details, and how to roll back.

## Upgrade notes

- **Android signing key change:** The previous Android release signing key was lost. Starting with
  2.6.0-rc1, all future APK releases are signed with the new key (certificate SHA-256 starting
  `b2215874`). You must uninstall 2.5.0 before installing 2.6.0-rc1; saved hubs and settings in the
  app are lost when uninstalling, while hub configurations remain intact.
- **First-boot log migration:** On first boot after updating, Melodious folds the last 32 KB of
  old flash logs (`/cache/codex-init.log`, `/cache/codex-recovery.log`,
  `/cache/codex-bthid-keyboard.log`, `/data/codex/ir-events.log`) into
  `/data/codex/last-boot.log` and deletes the old flash log files, freeing space on `mtd4` and
  `mtd5`.
- **Windows antivirus and Dropbear:** Some antivirus scanners flag the Windows download because it
  contains `dropbearmulti`, a build of the open-source Dropbear SSH server. The Windows installer
  only copies it to the Harmony Hub so the installer and your computer can connect over SSH; it is
  not malware. The Windows installer is unsigned, so SmartScreen can also warn on first launch. See
  [ANTIVIRUS.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ANTIVIRUS.md) for
  source details and how to verify the file.
- **Going back to 2.5.0:**
  1. Download `melodious-hub-2.5.0.zip` from the
     [2.5.0 release](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.5.0), extract
     it, run its installer against the same hub, and restart the hub. Restore the backup you saved
     on 2.5.0 if you need to undo configuration changes.
  2. On macOS or Windows, quit the candidate desktop app and replace it with the 2.5.0 app.
  3. On Android, uninstall the candidate first (Android blocks downgrading an APK), then install
     `melodious-2.5.0.apk`. Uninstalling clears saved hubs and settings in the app, not on the hub.

## Known limitations

**Labels in this release**

| Feature | Status |
| --- | --- |
| Desktop app and Setup Wizard on Windows and macOS | Tested |
| Desktop app and Setup Wizard on Linux | Tested from source |
| Nintendo Switch 2 wake | Tested (custom PIDs untested) |
| LG webOS TVs over the network | Experimental |
| `--turn-off` and `--turn-on` | Experimental |
| Multi-remote | Experimental |
| USB Ethernet | Experimental |
| iPhone and iPad app | Experimental, sideload only |
| Docker web gateway | Optional (AMD64 and iPhone tested; ARM64 untested; no built-in auth) |

**Checked by automated tests only, not yet on real hardware**

- Held start/end steps, held sequence steps, and activity/sequence holds on digits and hard keys
  (#248), plus sequences assigned to hard keys (#369) and the web/desktop **Sequences** editor.
- Action tiles (#310) and @HGBaum's 98 Elite icon previews on a real Harmony Elite or Android
  phone, and pressing a newly added favorite channel to tune on a real remote.
- Custom device-mode hard keys (#276) and **Remote screen rows** edits surviving rebuilds and HA
  pushes (#310).
- Backup and restore v3 (same hub and another hub) on a real hub (#360), and the Android **Back up
  and restore** and **Favorite channels** screens on a real phone.
- Hub switcher and per-hub sign-in isolation across multiple real hubs (#282).
- Remembered device inputs across real hub reboots (#307).
- Power-only activity job ("Also turn on with this activity") on a real screen remote (#292).
- MQTT activity start/stop outcomes on a real hub and broker (#291).
- RAM logs and the `/data/codex/last-boot.log` flash breadcrumb on a real hub.
- In-process `hal`/engine web remote calls, the 60-second stall fix (`broadcastEvent`
  fire-and-forget), and engine boot fixes on a real hub.
- Sending network-device commands on firmware 4.11.6 (#326, ha-melodious#36).
- Rooting a hub stuck on 203 or an empty `/etc/tdeenable` marker (#377).
- Bluetooth pairing record folder creation and engine reload (#308 follow-up), Android 14
  `btkeyboard` gate cleanup, screen-remote sync loop (#300) and setup screen (#296) fixes, and
  device screens on paired remotes without a Touch map (#297).
- Network TV wake fallback (#326), Roku keeping network transport (#324), IR capture (`ir.cap`)
  decoder fixes (ha-melodious#30), removing Logitech home-control devices (#352), catalog
  temporary-device protocol fetch (#285), Harmony-NG migration (#303) and `--ssh-key-only` (#299),
  Docker proxy `Host` pass-through, and Android number/color key updates (#277, #337).

**Other limits**

- Open issues still under investigation: Elite/Android number and color keys (#384), screen remote
  "Account conflict" after a hub reset (#380), Elite RF pairing link collapses (#278), and showing
  favorites only in the default Watch TV activity (#387).
- LG webOS: after a long time in standby, Wake-on-LAN may still leave the screen off on 2024
  models (TV-side behavior), and oversized `launchPoints` frame recovery for C6H (#335) is
  automated-only. Use Home Assistant or IR if native control misbehaves.
- USB Ethernet: hot-plugging a Realtek RTL8153 adapter into a running hub restarted the hub in
  testing.
- iPhone and iPad app: 7-day free-account sideload expiry and 3-app limit; AltStore/SideStore
  installation has not been checked end to end.
- Docker web gateway has no built-in authentication; expose it only on a trusted LAN or behind an
  authenticating reverse proxy.

## Credits

Thank you to everyone who sent code, tested builds or reported a problem for this release:

@apnar, @AXEBro, @cweihrauch01, @davidh62, @DonPablo1010, @EDelsman, @Fietspomp86, @gaetan-petit,
@HGBaum, @jeffp92, @jluc2808, @jongyrocka, @jupbek, @keanemachine, @KlausFindus, @Lupick, @migsun,
@mirsadone, @nephster13, @OrganoidSchnitzel, @papillou, @PlastikSchmelzer, @poudenes, @raffe1234,
@saucep, @SDNick484, @simoncarrington1973-maker, @smokeymount, @tbowmo, @timothyallan, @way-lo,
@yoyotogblo
