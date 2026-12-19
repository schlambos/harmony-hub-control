# Melodious 2.6.0

Melodious 2.6.0 includes changes since [2.6.0-rc6](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0-rc6). The hub software, desktop app and Android app are rebuilt for this release. The iOS app is unchanged since 2.6.0-rc4.

## What changed

- The Advanced Editor saves only what changed, so large setups save again. An unchanged save sends nothing.
- Hubs with no FunctionList derive it automatically from functions inside MapList.
- Screen remotes show the hub's saved time zone after a sync.
- Favourite channel logos upload at the size the remote asks for.
- Backup files compact embedded JSON and use consistent slashes, and an edited backup can be restored.
- The Activities pane gives the running activity the same menu, with Delete guarded until the activity is stopped.
- The editor builds a missing remote's button map automatically.
- Bluetooth commands no longer stall behind a reconnect, and queued presses keep their order.
- The cloud blocker blocks Logitech while the hub keeps its routes for VPN, LAN and forwarded ports.
- The desktop app can import the hub SSH key, so a second PC can update the hub.
- Sign-in can offer Harmony's terms acceptance when an account never accepted them.
- Roku channel icons convert from WebP and resize correctly.
- **Send hub account** works during a setup check and asks the remote to resync.
- Setup diagnostics no longer report completed syncs as failed or cut-off syncs as completed.
- Activity icons can be black or have no background.
- The hub light recovers after a save.
- The System page Reboot button works.
- The editor keeps button mappings for devices missing from the hub device list until you remove them.
- When you swap a device in an activity role, the editor can move matching button actions, sequences and control groups to the new device.

## How to update

Back up your hub first. Your devices, activities, buttons and settings are kept.

1. **Desktop app.** Download the macOS or Windows app and `melodious-hub-2.6.0.zip` from this release. Install the app over your old one, then use **Reinstall / Repair Hub Software...**, **Choose a Hub Zip...** in the **Melodious** menu on Mac or **File** menu on Windows and Linux. On a second computer, use **Choose SSH Key...** when asked and select the hub's private SSH key.
2. **Windows.** The Windows app is unsigned, so SmartScreen warns before the first launch. The Windows downloads do not contain Dropbear. See [ANTIVIRUS.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ANTIVIRUS.md) for earlier detections and how to check a download.
3. **Android.** Install `melodious-2.6.0.apk` over an earlier 2.6.0 candidate. If you are still on 2.5.0, uninstall 2.5.0 first. The signing key changed at rc1, and saved hubs in the app are cleared. Nothing on the hub changes.
4. **iPhone and iPad.** The iOS app is unchanged since 2.6.0-rc4. Keep `melodious-ios-2.6.0-rc4.ipa` (experimental; see [IOS_APP.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/IOS_APP.md)).
5. **Command line.** Unzip `melodious-hub-2.6.0.zip` and run its installer. It needs internet once to fetch Dropbear, or you can give it a local `dropbearmulti` file.
