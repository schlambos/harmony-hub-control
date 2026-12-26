# Melodious 2.6.1

Melodious 2.6.1 includes changes since [2.6.0](https://github.com/schlambos/harmony-hub-control/releases/tag/v2.6.0). The hub software, desktop app and Android app are rebuilt for this release. The iOS app is unchanged since 2.6.0-rc4.

## What changed

- **Wake on LAN** targets can be added as devices and used in activity start and end steps, sequences and buttons.
- Each saved Bluetooth device has a **Key press duration** setting, from 5 to 500 ms.
- Text typed in the Android app's Bluetooth keyboard reaches the TV as you type, so Backspace and Delete arrive in order.
- With USB Ethernet on and Wi-Fi turned off for the cable, the remote's Sync Remote connects through the cable. The hub prepares this itself at the next restart after an update or after turning USB Ethernet on in the web app, and the Wired Ethernet page says so until then.
- The hub restarts its Wi-Fi network services if they stop, so it no longer loses its address until a power cycle.
- A screen remote's model can be set by hand in **Settings, Remotes**. The hub also corrects a screen remote's stored model when the remote contacts it.
- Cable boxes added in Melodious can have favorite channels.
- Favorite action tiles run on devices controlled by both IR and network, and on activities that use a Roku, Sonos, app or speaker device.
- Apple TV Select, Play and Pause work for devices added from the catalog.
- Sequence steps with a hold keep the button held for the stored time.
- **Custom Hold** stays selected in the key editor until a hold is picked.
- Hard keys can be edited for Home Assistant, Android TV, Switch 2, webOS and Bluetooth devices.
- The activity editor shows number buttons that live on the screen remote's number pad.
- A device used only by an activity's Extra buttons can have its buttons moved to another device.
- Reordering activities saves once, when you press **Apply**.
- Saving device settings keeps stored power sequences, such as a press, a wait and a second press.
- Importing a device file from the community IR archive keeps each command's name.
- Android TV Back is sent as a press and a release, and a quiet connection is checked before it is dropped.
- The web app loads faster from the hub.
- A hub install that was cut off can be retried.
- The command-line catalog helper offers Harmony's terms acceptance and explains a refused sign-in.

## How to update

Back up your hub first. Your devices, activities, buttons and settings are kept.

1. **Desktop app.** Download the macOS or Windows app and `melodious-hub-2.6.1.zip` from this release. Install the app over your old one, then use **Reinstall / Repair Hub Software...**, **Choose a Hub Zip...** in the **Melodious** menu on Mac or **File** menu on Windows and Linux.
2. **Windows.** The Windows app is unsigned, so SmartScreen warns before the first launch.

   **Windows antivirus:** some antivirus products flag or quarantine the
   Windows download because it bundles the Dropbear SSH server. See
   [ANTIVIRUS.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/ANTIVIRUS.md) for what is flagged and how to check a
   download before you allow it.
3. **Android.** Install `melodious-2.6.1.apk` over 2.6.0. If you are still on 2.5.0, uninstall 2.5.0 first, and saved hubs in the app are cleared. Nothing on the hub changes.
4. **iPhone and iPad.** The iOS app is unchanged since 2.6.0-rc4. Keep `melodious-ios-2.6.0-rc4.ipa` (experimental; see [IOS_APP.md](https://github.com/schlambos/harmony-hub-control/blob/main/docs/IOS_APP.md)).
5. **Command line.** Unzip `melodious-hub-2.6.1.zip` and run its installer. It needs internet once to fetch Dropbear, or you can give it a local `dropbearmulti` file.
