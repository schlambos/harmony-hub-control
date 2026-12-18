<p align="center">
  <img src="desktop/resources/icon.png" alt="Melodious" width="112">
</p>

<h1 align="center">Melodious</h1>

<p align="center">
  Keep your Harmony remote, as you know it today, forever.<br>
  Local control for the Logitech Harmony Hub and its remotes, with two-way Home Assistant support and no Logitech cloud needed.
</p>

<p align="center"><a href="#start-here">Start here</a> · <a href="#what-it-does">What it does</a> · <a href="#requirements-and-compatibility">Requirements</a> · <a href="#the-apps">Apps</a> · <a href="#install-update-and-roll-back">Install</a> · <a href="#guides-and-reference">Docs</a></p>

With Melodious, you keep your Harmony remote as you know it today, and it keeps working for good.
Melodious runs on a rooted hub beside Logitech's own firmware, without reflashing or replacing it.
You keep the same remote, screens, activities, buttons, Home Control buttons, local sync and feel.
(Melodious is the project and the apps; this repository is named `harmony-hub-control`.)

Your existing devices, activities and remote button bindings carry over unchanged, including setups
made in the Logitech app. Running the hub, editing your setup and syncing remotes need no Logitech
account or cloud, so your remotes keep working after Logitech's servers are gone. Your setup lives
in local files: the hub backs them up before every save, and the Backup page downloads a full copy.
Melodious can be turned off to return the hub to Logitech's own software without deleting your
files (experimental, back up first; [Install, update and roll back](#install-update-and-roll-back)).

The desktop Setup Wizard can also set up a new or reset hub from scratch with no Logitech account.
Use Melodious from the hub's web app, the desktop app, the Android app or the iOS / iPadOS app
(experimental).

<p align="center">
  <img src="docs/screenshots/ios/ipad-remote.png" alt="The iPad app, showing activities, devices, the remote and the extra keys on one screen" height="420">
  <img src="docs/screenshots/android/remote.png" alt="The Android app's remote on a phone" height="420">
  <br><sub>The iPad app (left, experimental) and the Android app on a phone (right)</sub>
</p>

<a id="quick-start"></a>

## Start here

New to Melodious? Follow the three guides in order:

1. **[Set up your hub](docs/SETUP_GUIDE.md):** the desktop Setup Wizard roots the hub and installs
   Melodious over Wi-Fi or USB.
2. **[Add devices & import IR codes](docs/DEVICES_AND_CODES_GUIDE.md)** — Logitech catalog, IRDB
   and other imports, learning, and the power, input and timing settings activities need.
3. **[Create activities & customize your remote](docs/ACTIVITIES_GUIDE.md)** — the activity wizard,
   button maps, screen and Home Control buttons, and troubleshooting.

Then open `http://<hub-ip>:8080/` on your phone or computer.

## What it does

**Your hub, no Logitech needed**

- Set up a new or reset hub with no Logitech account ([setup guide](docs/SETUP_GUIDE.md)).
- Runs fully offline, with Logitech's cloud blocked.
- Backs up your setup before every save, and the Backup page downloads a full copy.

**Remotes**

- Any command on any button or gesture, plus screen buttons and sequences ([activities guide](docs/ACTIVITIES_GUIDE.md)).
- Home Control buttons on the Companion, 950 and Elite ([Home Control buttons](docs/HOME_CONTROL_BUTTONS.md)).
- Two remotes with screens on one hub ([two remotes with screens](docs/TWO_SCREEN_REMOTES.md)).
- More than one remote of the same model, for remotes without screens (experimental, [multiple remotes](docs/MULTI_REMOTE.md)).
- Your own backgrounds on remotes with screens ([remote backgrounds](docs/REMOTE_BACKGROUNDS.md)).

**Devices and activities**

- Codes from the Logitech catalog, IRDB, Flipper or Pronto, or learned from the original remote ([devices and codes guide](docs/DEVICES_AND_CODES_GUIDE.md)).
- Activities that handle power order and inputs for you ([activities guide](docs/ACTIVITIES_GUIDE.md)).

**Beyond infrared**

- Android and Google TV over the network ([Android TV](docs/ANDROID_TV.md)).
- LG webOS TVs over the network (experimental, [LG webOS](docs/WEBOS_TV.md)).
- The hub as a Bluetooth keyboard, with saved scripts ([Bluetooth keyboard](docs/BLUETOOTH_KEYBOARD.md)).
- Wake a Nintendo Switch 2 ([Switch 2 wake](docs/SWITCH2_WAKE.md)).
- A wired network through a USB Ethernet adapter (experimental, [USB Ethernet](docs/USB_ETHERNET.md)).

**Smart home**

- Home Assistant both ways: control HA devices from Harmony, control the hub from HA, and see hub devices in HA ([Home Assistant](docs/HOME_ASSISTANT.md)).
- Live power, input and volume state from HA, so activities skip commands that aren't needed ([smart startup](docs/HOME_ASSISTANT.md#redundant-commands-are-skipped-smart-startup)).
- MQTT and a local HTTP API ([API](docs/API.md)).

**Apps**

- The hub's own web app, Android, iPhone and iPad (experimental), and a desktop app for macOS, Windows and Linux ([the apps](#the-apps)).

How the pieces fit, and how presses and gestures are timed: [ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Requirements and compatibility

- **Harmony Hub** on firmware 4.15.600 or 4.11.6 (tested and contributed by @jupbek), rooted by
  the Setup Wizard or the bundled root tool ([COMPATIBILITY.md](docs/COMPATIBILITY.md)).
- **A computer** to install from: macOS, Windows or Linux, using the desktop app, PowerShell or
  Python 3.10+, or Docker/Unraid ([UNRAID.md](UNRAID.md)).
- **A trusted home network:** the web app is plain HTTP ([SECURITY.md](docs/SECURITY.md)).
- **Home Assistant** (optional), with [HACS](https://hacs.xyz/).
- **Android 8.0+** or the **Desktop app** (optional).

Validated on the Harmony Touch, 950, Smart Control and Companion; users confirm the Elite and the
Ultimate, and other remotes that pair with the hub are expected to work. Remote details, flash and
SSH-key needs, and tested hardware: **[COMPATIBILITY.md](docs/COMPATIBILITY.md)**.

<a id="the-macos-app"></a>

## The apps

One hub, four apps, one design ([DESIGN.md](DESIGN.md)):

- **Web app** — served by the hub at `http://<hub-ip>:8080/`, in any browser on your network:
  [MELODIOUS_WEB_UI.md](docs/MELODIOUS_WEB_UI.md).
- **Android app** — the release's `melodious-<version>.apk`, adding a touchpad, sleep timer, phone
  extras and catalog lookup: [Android/README.md](Android/README.md) ·
  [ANDROID_CATALOG.md](docs/ANDROID_CATALOG.md).
- **Desktop app (macOS, Windows, and Linux from source)** — the web app
  plus the Setup Wizard and Logitech catalog lookup: [DESKTOP_APP.md](docs/DESKTOP_APP.md) ·
  [desktop/README.md](desktop/README.md).
- **iOS / iPadOS app (experimental)** — native SwiftUI remote for iPhone and iPad, sideloaded via
  AltStore/SideStore (`melodious-ios-<version>.ipa`) or Xcode: [IOS_APP.md](docs/IOS_APP.md).
- **Web Gateway (Docker, community)** — a browser remote for phones, tablets and computers that shares one connection to the hub. Maintained by [@DonPablo1010](https://github.com/DonPablo1010) as a container distribution: [melodious-web-gateway](https://github.com/DonPablo1010/melodious-web-gateway).

## Install, update and roll back

Download the desktop app from the
[latest release](https://github.com/schlambos/harmony-hub-control/releases/latest) and open it.
Its Setup Wizard roots the hub and installs Melodious
(**[Setup Guide](docs/SETUP_GUIDE.md)**).

- **macOS:** `Melodious-<v>-arm64.dmg` (Apple silicon) or `Melodious-<v>-x64.dmg` (Intel).
- **Windows:** `Melodious-<v>-win-x64-setup.exe`.
- **Linux:** run from source ([DESKTOP_APP.md](docs/DESKTOP_APP.md)).

**Updating:** use the desktop app's **Update hub…** in App Settings.

**Windows antivirus:** your antivirus may flag or quarantine a download because of Dropbear,
the SSH server Melodious installs on the hub. Releases up to 2.6.0-rc3 (including 2.5.0) include
it; from 2.6.0-rc4 the downloads do not, and Melodious fetches it only when a hub needs it.
Read [Antivirus detections](docs/ANTIVIRUS.md) before allowing a flagged file: it lists what is
detected and how to check a download's checksum.

**[INSTALL.md](docs/INSTALL.md)** covers every flag, a full flash, turning Melodious off and on
(`--turn-off`/`--turn-on`, experimental), rolling back and Docker/Unraid. The
**[2.5 release notes](docs/RELEASE_NOTES_2_5.md)** list what changed and what to check after
updating. To test the next release, see the
**[2.6.0-rc5 release notes](docs/RELEASE_NOTES_2_6_0_RC5.md)**.

### From the command line

Root the hub with [`tools/hub-root/`](tools/hub-root/README.md), then from the unzipped
[release](https://github.com/schlambos/harmony-hub-control/releases/latest) or a clone:

```bash
python3 install_webui.py --hub-host <hub-ip> --hub-id <hub-id>
```

On Windows, double-click `Install_Harmony_Control.cmd` or run
`.\install_webui.ps1 -HubHost <hub-ip> -HubId <hub-id>`.

Re-run the installer to update.

## Guides and reference

| Category | Documents |
| --- | --- |
| **User guides** | [Setup Guide](docs/SETUP_GUIDE.md) · [Devices & codes](docs/DEVICES_AND_CODES_GUIDE.md) · [Activities](docs/ACTIVITIES_GUIDE.md) · [Install, update, roll back](docs/INSTALL.md) · [Home Assistant](docs/HOME_ASSISTANT.md) · [Web app](docs/MELODIOUS_WEB_UI.md) · [Android app](Android/README.md) · [Android catalog](docs/ANDROID_CATALOG.md) · [Desktop app](docs/DESKTOP_APP.md) · [iOS app (experimental)](docs/IOS_APP.md) · [Bluetooth keyboard](docs/BLUETOOTH_KEYBOARD.md) · [USB Bluetooth LE](docs/USB_BLUETOOTH_BLE.md) · [Network TVs](docs/ANDROID_TV.md) · [LG webOS TV (experimental)](docs/WEBOS_TV.md) · [Switch 2 wake](docs/SWITCH2_WAKE.md) · [Remote backgrounds](docs/REMOTE_BACKGROUNDS.md) · [Activity icons and favorite logos](docs/REMOTE_IMAGES.md) · [Docker and Unraid](UNRAID.md) · [Web gateway (optional)](web-gateway/README.md) |
| **Common problems** | [Hub power and USB](docs/INSTALL.md#power-the-hub-from-its-own-adapter) · [A remote with a screen won't finish setup](docs/SETUP_GUIDE.md#pairing-a-remote-with-a-screen-in-this-order) · [A remote on old firmware](docs/COMPATIBILITY.md#a-remote-on-old-firmware) · [Logitech catalog unavailable](docs/DEVICES_AND_CODES_GUIDE.md#if-logitechs-catalog-is-unavailable) · [Antivirus flags a download](docs/ANTIVIRUS.md) |
| **Remotes & hardware** | [Compatibility](docs/COMPATIBILITY.md) · [Home control buttons](docs/HOME_CONTROL_BUTTONS.md) · [Two remotes with screens](docs/TWO_SCREEN_REMOTES.md) · [Multiple remotes (experimental)](docs/MULTI_REMOTE.md) · [Fresh hub activation](docs/FRESH_HUB_ACTIVATION.md) · [Root tool](tools/hub-root/README.md) · [USB Ethernet (experimental)](docs/USB_ETHERNET.md) · [BusyBox](docs/BUSYBOX.md) |
| **Technical reference** | [Architecture](docs/ARCHITECTURE.md) · [HTTP API](docs/API.md) · [Protocols](docs/PROTOCOLS.md) · [Security](docs/SECURITY.md) · [Antivirus detections](docs/ANTIVIRUS.md) · [Touch editor](docs/TOUCH_EDITOR.md) · [Design system](DESIGN.md) · [Catalog CLI](tools/catalog/README.md) · [HA devices design](docs/HA_DEVICES_DESIGN.md) |
| **Development** | [Building](docs/BUILD.md) · [CI](docs/CI.md) · [CI/build/release design](docs/CI_BUILD_RELEASE_DESIGN.md) · [Releasing](docs/RELEASING.md) · [Desktop app source](desktop/README.md) · [Simulator](tools/webui-sim/README.md) · [Hub emulator](tools/hub-emu/README.md) · [Hardware regression](tools/hw-regression/README.md) · [Contributing](CONTRIBUTING.md) |

No hub is needed to develop: run the simulator with `node tools/webui-sim/server.mjs`
(`http://127.0.0.1:8787/#remote`), or the real binaries under QEMU with the hub emulator.

## Contributing, credits and license

Contributions are welcome, and so are reports from owners of remotes other than the Harmony Touch.
Keep changes small and scoped, and add a short test note. Never commit SSH keys, MQTT passwords,
tokens, hub backups, firmware dumps or rooting tools. Read [CONTRIBUTING.md](CONTRIBUTING.md) and
[docs/SECURITY.md](docs/SECURITY.md) first. This repository contains no private keys or personal
backups.

- **Rooting the hub:** [harmony-hub-root](https://github.com/Ripthulhu/harmony-hub-root) by
  Ripthulhu and contributors, bundled in [`tools/hub-root/`](tools/hub-root/README.md) (see
  [PROVENANCE.md](tools/hub-root/PROVENANCE.md)).
- **Home Assistant integration:**
  [schlambos/ha-melodious](https://github.com/schlambos/ha-melodious) (0.7.1+ for mirror
  devices).
- **Third-party code** (each with its licence):
  - Material Icons (Apache-2.0): [`third_party/material-icons/`](third_party/material-icons/);
  - the on-screen button icon pictures by [@HGBaum](https://github.com/HGBaum) (CC0 1.0):
    [`third_party/hgbaum-screen-icons/`](third_party/hgbaum-screen-icons/);
  - Dropbear SSH: [`third_party/dropbear-2025.89/`](third_party/dropbear-2025.89/);
  - BusyBox 1.37.0 (GPL-2.0), the slim root's `/bin/busybox` in 3.0, with its patch, configuration, applet links and how to
    rebuild it: [`third_party/busybox-1.37.0/`](third_party/busybox-1.37.0/);
  - wolfSSL 5.9.4 (GPL-3.0), built into the `wpa_supplicant` of the experimental Linux 6.18 hub
    image (WPA3/SAE), with its pinned source and how to rebuild it:
    [`third_party/wolfssl-5.9.4/`](third_party/wolfssl-5.9.4/README.md);
  - BearSSL 0.6 (MIT), built into `codex_androidtv` and the webOS plugin (`payload/plugins/com.melodious.webos.mpk`): [`third_party/bearssl-0.6/`](third_party/bearssl-0.6/);
  - the Fire TV key-inject helper by [@mohnen](https://github.com/mohnen/ha-firetv-rest-remote)
    (MIT), pushed to the TV by the Fire TV plugin: [`third_party/firetv-inject/`](third_party/firetv-inject/README.md);
  - the Linux kernel 2.6.31 (GPL-2.0), from Logitech's published hub kernel archive, built into
    `asix.ko` with two upstream Linux 3.1 patches by Marek Vasut; config, patches and how to rebuild:
    [`third_party/linux-2.6.31-harmony/`](third_party/linux-2.6.31-harmony/README.md).

**Contributors.** Thank you to everyone who has contributed code, pull requests, testing and issue
reports so far: [@Ripthulhu](https://github.com/Ripthulhu),
[@s7thamon](https://github.com/s7thamon), [@danielvijge](https://github.com/danielvijge),
[@Bergasha](https://github.com/Bergasha), [@apnar](https://github.com/apnar),
[@Mugga6315](https://github.com/Mugga6315), [@OrganoidSchnitzel](https://github.com/OrganoidSchnitzel),
[@jupbek](https://github.com/jupbek), [@jrx-code](https://github.com/jrx-code),
[@mirsadone](https://github.com/mirsadone), [@roosen5](https://github.com/roosen5),
[@NemoN](https://github.com/NemoN), [@Tezzlicious](https://github.com/Tezzlicious),
[@AXEBro](https://github.com/AXEBro), [@dramatic-paws](https://github.com/dramatic-paws),
[@sumps71](https://github.com/sumps71), [@boomfunks](https://github.com/boomfunks),
[@nohjyk-art](https://github.com/nohjyk-art), [@mfazio11](https://github.com/mfazio11),
[@StreneSaco](https://github.com/StreneSaco), [@legoleigh](https://github.com/legoleigh),
[@keanemachine](https://github.com/keanemachine), [@thre3eye](https://github.com/thre3eye),
[@TOMSTR3](https://github.com/TOMSTR3), [@uefigs139](https://github.com/uefigs139),
[@jluc2808](https://github.com/jluc2808), [@iranl](https://github.com/iranl),
[@Triskae](https://github.com/Triskae), [@deluxestyle](https://github.com/deluxestyle),
[@Thorhammer1967](https://github.com/Thorhammer1967) and
[@jdeath](https://github.com/jdeath).

**License**: see [LICENSE](LICENSE). Melodious code, meaning every change after this fork's upstream
commit `d87ceba`, is under the MIT License. Code from the upstream project,
Ripthulhu/harmony-hub-control, is all rights reserved by its authors. Third-party components keep
their own licences.
