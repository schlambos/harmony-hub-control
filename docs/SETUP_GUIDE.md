# Setting up your Harmony Hub with Melodious

Set up your Harmony Hub with Melodious on **macOS, Windows, or Linux**.
This guide follows the desktop app's built-in Setup Wizard from first
launch to a hub running Melodious, with your remote paired. Packaged
Windows and macOS apps need no commands; Linux runs the same app from source.

> **Availability.** The built-in Setup Wizard is in the Windows and macOS
> desktop releases from `v2.5.0`. The `v2.1.0` app and older don't have
> it. Linux uses the desktop app from
> source. The bundled CLI works on all three platforms now:
> [`tools/hub-root/`](../tools/hub-root/README.md) for rooting, then
> `install_webui.ps1` (Windows) or `install_webui.py` (all three) for installation.
> See [INSTALL.md](INSTALL.md) for an existing Harmony setup, or
> [FRESH_HUB_ACTIVATION.md](FRESH_HUB_ACTIVATION.md) for a new, reset or used hub.

The screenshots come from a simulated hub, so the addresses and network
names in them are examples.

## Contents

- [Before you start](#before-you-start)
- [Step 0: Open Melodious](#step-0-open-melodious)
- [Choose your path](#choose-your-path)
- [Path A: Already set up in the Harmony app](#path-a-already-set-up-in-the-harmony-app)
- [Path B: Brand new, factory reset, or bought used](#path-b-brand-new-factory-reset-or-bought-used)
- [When setup finishes](#when-setup-finishes)
- [Questions and troubleshooting](#questions-and-troubleshooting)

## Before you start

You need:

- **A computer:** Windows 10/11 x64, macOS 13 or later (Apple silicon or
  Intel), or Linux with the [source prerequisites](../desktop/README.md#linux-from-source).
  Windows needs its OpenSSH Client optional feature (`ssh.exe` and
  `ssh-keygen.exe`); enable it in Windows Settings if it is missing.
- **A micro-USB data cable** for a new, reset or second-hand hub (Path B).
  Many cables that came with phones or lights only carry power and can't
  talk to the hub. If the wizard can't see a hub that's plugged in, try a
  different cable first.
- **Good power for the hub.** Use the hub's own power adapter, or a phone
  charger, for everything except the USB steps of Path B. A hub powered from a
  monitor's or laptop's USB port can restart in the middle of a save, or fail
  to appear over USB after an erase. For the USB steps, plug the cable straight
  into the computer, not through a monitor, dock or USB hub
  ([details](INSTALL.md#power-the-hub-from-its-own-adapter)).
- **Your Wi-Fi name and password, on a 2.4 GHz network.** Harmony Hubs
  can't join 5 GHz-only networks. Most home routers broadcast both bands,
  often under the same name.
- **About 10 minutes.**

Install the app from the
[releases page](https://github.com/schlambos/harmony-hub-control/releases):

| Platform | Install and first launch |
| --- | --- |
| **Windows** | Download `Melodious-<version>-win-x64-setup.exe` and run it, or extract `Melodious-<version>-win-x64.zip` and open `Melodious.exe`. The app is unsigned; if SmartScreen warns, choose **More info → Run anyway** after checking the download's source. Python and the USB backend are bundled; no Python installation or HID driver replacement is needed. |
| **macOS** | Download `Melodious-<version>-arm64.dmg` (Apple silicon) or `Melodious-<version>-x64.dmg` (Intel), open it and drag **Melodious** into **Applications**. The app has no Apple Developer ID: Control-click → **Open**, or **System Settings → Privacy & Security → Open Anyway**. Choose **Allow** when asked for local-network access. Python and the USB backend are bundled. |
| **Linux** | Run the desktop app from source using [`desktop/README.md`](../desktop/README.md#linux-from-source). Install Python, the USB dependencies and USB access permissions first. No Linux desktop download is published. Or use the bundled CLI in [`tools/hub-root/`](../tools/hub-root/README.md), followed by `install_webui.py`. |

## Step 0: Open Melodious

The first time you open Melodious, it goes straight to the Setup Wizard.

![The Welcome screen with the two setup choices](screenshots/desktop/wizard/01-welcome-oob.png)

To start the wizard again later, for a second hub or a reset one, use
either of these:

- The menu bar: **File → Set Up a New Harmony Hub…** (Windows/Linux) or
  **Melodious → Set Up a New Harmony Hub…** (macOS).
- **App Settings** (File → App Settings… on Windows/Linux, or Melodious → App Settings…
  on macOS): **Set up or re-root a hub**, in its own **Hub setup** section
  right below **Current hub**.

![App Settings with "Set up or re-root a hub" in the Hub setup section below Current hub](screenshots/desktop/wizard/03-settings-top-entry.png)

**If your hub already runs Melodious**, you don't need the wizard. Click
**My hub already runs Melodious — Connect →**. The Connect screen lists
hubs it finds on your network, or you can type the hub's address. The card
at the top takes you back to the wizard.

![The Connect screen with the setup card at the top](screenshots/desktop/wizard/02-connect-fallback.png)

## Choose your path

On the Welcome screen, pick the choice that describes your hub:

| Your hub | Choose | What happens |
| --- | --- | --- |
| Set up with the Logitech Harmony app, and you want to keep your devices, activities and remote buttons | **Already set up in the Harmony app** (Path A) | Melodious is added next to what's there. Everything you set up stays. Usually over Wi-Fi, no cable needed. |
| New in the box, factory reset, or bought second-hand | **Brand new, factory reset, or bought used** (Path B) | The hub is set up from scratch over a USB cable, completely offline: no Logitech account or cloud. |

Not sure? Pick either and click **Find My Hub**. The wizard checks the
hub, and if it looks different from what you picked, it says so and
offers the right path before changing anything.

## Path A: Already set up in the Harmony app

### A1. Find your hub

Make sure the hub is powered on and on the same Wi-Fi as your computer, choose
**Already set up in the Harmony app**, and click **Find My Hub**.

When the hub is ready, you'll see **Harmony Hub found on Wi-Fi and ready**.
Click **Continue →**.

![Harmony Hub found on Wi-Fi and ready](screenshots/desktop/wizard/04a-prov-detect-ready.png)

If the wizard can't find the hub, open **Can't find it? Enter IP address**
and type the address your router shows for the hub.

### A2. If you see "Turn on local access in the Harmony app"

The wizard reaches a hub that's set up in the Harmony app through XMPP, a
local connection the Harmony app can switch on. If it's off, the wizard
shows how to turn it on:

1. Open the **Harmony app** on your phone.
2. Go to **Menu → Harmony Setup → Remote & Hub → Enable XMPP**.
3. Confirm in the app, then click **Check Again** in the wizard.

![Turn on local access in the Harmony app](screenshots/desktop/wizard/05a-prov-xmpp-closed.png)

If you can't use the Harmony app any more, click **Set Up Over USB
Instead** and plug the hub into your computer with a micro-USB data cable. Your
devices and activities are still kept.

### A3. Install Melodious

The Install screen lists the four things that happen. Your existing
devices and activities are kept. Click **Install Melodious**.

![Install Melodious, ready to start](screenshots/desktop/wizard/06a-prov-install-ready.png)

Each line gets a check mark as it finishes. It takes about 2 minutes;
keep the hub plugged into power until it's done.

![Install in progress, setting up local hub access](screenshots/desktop/wizard/07a-prov-installing.png)

When it's finished, the wizard moves to the
[final screen](#when-setup-finishes) on its own.

## Path B: Brand new, factory reset, or bought used

This path works offline. It doesn't need the Harmony app, a Logitech
account or Logitech's servers.

### B1. Plug in and find your hub

1. Connect the hub to your computer with a **micro-USB data cable**. The cable
   also powers the hub.
2. Wait about 3 minutes for the hub's light to settle after plugging in.
3. Choose **Brand new, factory reset, or bought used** and click
   **Find My Hub**.

When the hub is ready, you'll see **Harmony Hub found over USB and ready
for setup**. Click **Continue →** and go to [B4](#b4-connect-your-hub-to-wi-fi).

![Harmony Hub found over USB and ready for setup](screenshots/desktop/wizard/04b-fresh-detect-ready.png)

### B2. If the hub still has an old setup (or already runs Melodious)

A second-hand hub may already be configured:

- **Melodious is already installed on this hub:** shown if Melodious is
  already running on the hub. Choose **Open Melodious →** to use it as-is, or
  **Erase & set up from scratch…** to wipe it and start over.
- **Old setup found on this hub:** shown if the hub carries a previous setup
  without Melodious running:
  - **Keep Existing Setup** keeps its devices and activities and switches to
    Path A. Choose this if the setup is yours — or if you are resuming a
    partially completed Path B setup after reopening the app.
  - **Erase Hub & Start Fresh** removes the old Logitech account, devices,
    activities and Wi-Fi settings. Choose this for a hub you bought used or
    want to start over with. Your Harmony remote isn't harmed; you pair it
    again at the end.

![Old setup found: keep it or erase it](screenshots/desktop/wizard/05b-fresh-mismatch-erase.png)

After **Erase Hub & Start Fresh** (or **Erase & set up from scratch…**), the
wizard explains what is erased. Click **Erase Hub**. When it's done, finish
restarting the hub:

1. **Unplug the USB cable from your computer for 15 seconds.** Wait until the
   fast-blinking red light stops first.
2. **Plug it back in, wait about 3 minutes** for the blinking red light to
   settle, then click **Check Hub**.
3. **If Check Hub still doesn't see the hub over USB** after ~3 minutes (even
   with the red light blinking), unplug the USB cable for 15 seconds and plug
   it back in a **second time**, then wait briefly and click **Check Hub**
   again. Some hubs need a second replug before USB comes back.

![Finish restarting your hub: the 15-second unplug](screenshots/desktop/wizard/06b-fresh-factory-reset.png)

The 15 seconds matter. The cable is also the hub's power, and a full
power-off is what lets your computer see the freshly erased hub again.

### B3. If the hub needs a software update

Melodious needs the hub on Harmony software **4.15.600**, the version it's
built and tested against. The wizard checks this and only shows the
update screen when your hub is older.

![Software update needed before setup](screenshots/desktop/wizard/07b-fresh-firmware-update.png)

Click **Choose Update File (.hfw2)…** and pick the official 4.15.600 file
for your hub. Where to get it, and how to check you have the right one, is
in [FRESH_HUB_ACTIVATION.md, Step 1](FRESH_HUB_ACTIVATION.md#step-1--update-the-firmware-to-415600-official-signed-bundle).
The update takes 2–3 minutes and restarts the hub. Keep the cable plugged
in until it finishes. There's no going back to an older version afterwards.

### B4. Connect your hub to Wi-Fi

The wizard lists the 2.4 GHz networks the hub can see, with how strong
each one is. Pick yours (or type its name), enter the password, and click
**Connect to Wi-Fi**.

![Connect your hub to Wi-Fi](screenshots/desktop/wizard/08b-fresh-wifi.png)

When the hub has joined, the wizard shows **Connected to** your network
and the hub's address. Click **Continue →**.

If your network doesn't appear, click **Scan Again**, or type the name.
For an open network with no password, choose it under **Network security
options**.

After setup you can change the security mode on the hub's Wi-Fi page
(web app **Settings → Wi-Fi**): WPA2, or — on a hub running the newer
Linux 6.18 kernel, which the hub detects itself — WPA2/WPA3 transition
(the default for a newly entered network) or WPA3-only. On a
stock-kernel hub those WPA3 choices are greyed out ("WPA3 needs the
newer hub kernel") and the hub stays on WPA2. One caution with
**WPA3-only**: the hub's built-in emergency-recovery Wi-Fi is WPA2-only
and cannot join a WPA3-only network, so if one fails, recovery relies
on the button-started recovery hotspot.

### B5. Install Melodious

Click **Install Melodious**. Keep the USB cable plugged in. The hub
restarts twice, and it takes about 2–3 minutes.

![Install Melodious, ready to start](screenshots/desktop/wizard/09b-fresh-install-ready.png)

What the four lines mean:

1. **Preparing hub for offline use** sets the hub up with a local account
   instead of a Logitech one, so it never needs Logitech's servers.
2. **Setting up local hub access** gives your computer a secure key to the hub,
   so Melodious can be installed and updated.
3. **Downloading and installing Melodious** downloads the latest Melodious
   release for the hub, checks it and installs it.
4. **Restarting hub and checking connection** waits for the hub to come
   back with Melodious running.

![Install in progress](screenshots/desktop/wizard/10b-fresh-installing.png)

**Advanced options** (hub name, a specific Hub ID, or installing from a
`.zip` you downloaded yourself) can be left alone.

## When setup finishes

The wizard shows **Your Harmony Hub is ready!**, with the hub's address and
the Melodious version it's running.

![Your Harmony Hub is ready!](screenshots/desktop/wizard/11-done-ready.png)

Click **Open Melodious →**. The app opens your hub's own Melodious
screens: Remote, Activities, Devices and Settings. The same screens are on
any phone or computer on your network at `http://<hub address>:8080/`.

A hub you set up with Path A already has your devices and activities.
For a new hub, do these three things:

1. **[Add your TV and devices](DEVICES_AND_CODES_GUIDE.md).** Follow
   **Adding Devices & Importing IR Codes** for the Desktop app on Windows,
   Linux and macOS, the Web UI, and Android: choose the right device type,
   import or learn commands, then configure power, inputs and timing.

   ![Devices → Add a device](screenshots/desktop/wizard/12-hub-add-device.png)

2. **[Create an activity](ACTIVITIES_GUIDE.md).** Follow **Creating
   Activities & Customizing Your Remote** to choose devices and inputs,
   set up press/hold actions, screen and Home control buttons, and test an
   activity such as "Watch TV" from start to finish.
3. **Pair your remote.** Go to **Settings → Remotes** and click **Open
   pairing window**. On a Harmony Smart Control, hold **Menu** and **Mute**
   together for about 5 seconds. Other remotes use their own pairing steps.
   **A remote with a screen (Touch, Ultimate, Elite, 950) needs one more
   thing after it pairs: its charging cradle. Follow
   [the order below](#pairing-a-remote-with-a-screen-in-this-order).**

   ![Settings → Remotes → Pair a remote](screenshots/desktop/wizard/13-hub-pair-remote.png)

   (This screenshot is from a simulated hub that already has remotes
   paired.)

**Home Assistant (optional).** To control the hub from Home Assistant and
use Home Assistant devices on your remote, see
[Set up Home Assistant](HOME_ASSISTANT.md#setup).

**Updates.** When a newer Melodious is out, **Update hub…** in the desktop
app's App Settings window (Melodious menu → App Settings… on a Mac, File menu →
App Settings… on Windows and Linux) installs it. It uses the key the wizard created on
your computer (`~/.ssh/harmony_owner_ed25519`, or
`%USERPROFILE%\.ssh\harmony_owner_ed25519` on Windows), so keep that file.

### Pairing a remote with a screen in this order

> **A Touch, Ultimate, Elite or 950 does not finish setup just by pairing.**
> After it pairs, it shows a screen such as **Set up remote using Harmony
> app**, or a laptop with `myharmony.com` under it. Without Logitech's cloud
> that screen is normal: the remote is waiting to take its setup from this
> hub, and it only asks for it when it feels charger power arrive. Do these
> steps in this order:
>
> 1. **Pair it** from **Settings → Remotes → Open pairing window**.
> 2. **Hold Off for about 15 seconds** until the remote restarts.
> 3. **Set it on its charging cradle, with the cradle powered, close to the
>    hub**, and leave it there. A few seconds after it feels power, it asks
>    the hub for its setup and syncs. If it was already on the cradle, lift it
>    off first, then set it back, so it sees the power arrive.
>
> A **never-activated Harmony Ultimate** has to do step 3: waking it near the
> hub isn't enough for its first sync (`setup.account?getProvisionInfo`
> must succeed). A 950 stuck on the `myharmony.com` screen
> ([#422](https://github.com/schlambos/harmony-hub-control/issues/422))
> turned out to need the cradle.

If nothing happens after a few minutes, power-cycle the hub, repeat steps 2
and 3, and then watch **Settings → Remotes → Remote setup diagnostics**,
which says where setup stops
([ACTIVITIES_GUIDE.md](ACTIVITIES_GUIDE.md#if-the-remote-says-place-remote-on-cradle-or-account-conflict)).
A remote that was set up on another hub needs a factory reset first
([steps](ACTIVITIES_GUIDE.md#moving-a-remote-with-a-screen-to-a-new-hub)). A
remote on very old firmware can also stall here, and Melodious can't update
it ([COMPATIBILITY.md](COMPATIBILITY.md#a-remote-on-old-firmware)).

## Questions and troubleshooting

**The wizard can't find my hub over USB.**
Most often the cable only carries power. Try another micro-USB cable,
plugged straight into the computer (not a monitor's USB port, a USB hub or a
dock), and wait about 3 minutes after plugging in before clicking **Find My
Hub** again.

**The hub restarts while I save, or doesn't come back over USB after an
erase.**
Check how the hub is powered. A monitor's or laptop's USB port can't always
give it enough power while it writes to its flash, so it restarts and the
change is lost, or it never reappears over USB. Run it from its own power
adapter or a phone charger, and for the USB steps plug it straight into the
computer. See [Power the hub from its own adapter](INSTALL.md#power-the-hub-from-its-own-adapter).

**My Wi-Fi network isn't in the list.**
The hub only sees 2.4 GHz networks. If your router has separate 2.4 GHz
and 5 GHz names, pick the 2.4 GHz one. If it has a 5 GHz-only mode,
turn on 2.4 GHz in the router's settings.

**The wizard says "Your hub needs a 15-second power reset", or setup
stops partway.**
The USB link to the hub sometimes stops responding, especially after
an erase or a restart. Unplug the USB cable **at the computer end** for 15
seconds, plug it back in, wait about 3 minutes for the light to settle,
then click **Try Again** or **Find My Hub**. If the hub still doesn't appear
over USB after waiting, try the 15-second unplug a second time. In the same
session, **Try Again** picks up where setup left off. If you closed and
reopened Melodious after Steps 1–2 (local account and root access) already
finished, **Find My Hub** on Path B sees that local setup and shows **Old
setup found on this hub** — click **Keep Existing Setup** (not **Erase Hub &
Start Fresh**) to keep what's already done and continue at Step 3.

**Setup paused with an error.**
The step that stopped is marked, with a plain-English hint. Follow it and
click **Try Again**. **Show technical details** reveals the log if someone
helping you asks for it.

**A box asks to "Trust & Continue" about a security key.**
This can appear when you run setup on a hub your computer has connected to
before, and the hub's security key no longer matches the one your computer
saved. That's normal after a reset or a re-setup. If you reset or set up
this hub again yourself, click **Trust & Continue**. If you didn't,
cancel and check that you have the right hub.

**Does Melodious erase my devices and activities?**
Not on Path A, and not on Path B unless you click **Erase Hub & Start
Fresh**. The wizard never erases anything without that click.

**Someone helping me asked for "Troubleshooting tools".**
That link is at the bottom of every wizard screen. It holds individual
setup steps for diagnosing a problem. You don't need it for a normal
setup.

**Do I need Python or a terminal?**
Not with a Windows or macOS release that includes the wizard: Python is
bundled. Linux source users need Python and USB dependencies installed
first. If you prefer commands on any platform, use
[INSTALL.md](INSTALL.md) and [FRESH_HUB_ACTIVATION.md](FRESH_HUB_ACTIVATION.md).

**Linux sees the hub but can't use USB.**
Install `tools/hub-root/requirements-usb.txt` in the tool's `.venv` and
make sure your user has access to the USB device (see the
[USB setup instructions](../tools/hub-root/README.md#usb-setup-and-diagnostics)). Linux
needs the `hidapi` backend; a missing `/dev/hidraw*` node is expected for
Harmony Hubs. Don't run the desktop app as root.
