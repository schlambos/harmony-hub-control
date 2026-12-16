# Creating Activities & Customizing Your Remote

An activity is a recipe for the whole room. **Watch a movie**, for example,
turns on the TV, receiver and streamer, waits for them to wake, selects the
right inputs, and gives each remote button a job. Volume can go to the
receiver while the arrow keys go to the streamer.

Start with [Adding Devices & Importing IR Codes](DEVICES_AND_CODES_GUIDE.md).
Get each device's power, inputs and timing working directly first. An
activity cannot fix an incorrect code or an input that was never configured.

This guide covers the **Desktop app** on macOS, Windows, and Linux (from
source), the **Android app**, and **browsers** on all four platforms. Screenshots are
simulator examples; they do not certify real equipment or remote hardware.

## Contents

- [How activities work](#how-activities-work)
- [Create your first activity](#create-your-first-activity)
- Optional customization (skip until needed):
  - [On-screen buttons and gestures](#on-screen-buttons-and-gestures)
  - [Home control buttons and dimming](#home-control-buttons-and-dimming)
  - [Power order and extra start/end steps](#power-order-and-extra-startend-steps)
  - [Time restrictions and paired remotes](#time-restrictions-and-paired-remotes)
- [Everyday troubleshooting](#everyday-troubleshooting)

## How activities work

When you start an activity, the hub manages the needed devices' power,
startup order, waits and inputs. When you switch activities, shared devices
can stay on, while devices no longer needed turn off unless their power
settings say to keep them on. Buttons are resolved using the new
activity's maps. **Turn off** ends the running activity; devices configured
Always on or with no power control are exceptions.

Most IR devices cannot report whether a command worked. The hub remembers
what it asked them to do. Using the original remote, HDMI-CEC, or a front
power button can change the real state without telling the hub. Devices
with network/Home Assistant state can give more accurate feedback.
Prefer separate On/Off and direct input commands wherever possible.

### Which editor should I use?

| Task | Desktop on Windows / Linux / macOS and Web UI | Native Android app |
| --- | --- | --- |
| Create an activity | **Name → Devices → Inputs → Buttons → Review** | **Name → Devices → Inputs → Start & end → Buttons**, then **Save activity** |
| Assign ordinary buttons | 36-key wizard, with **Press** and **Hold** picker | Wizard button picker (Press and Hold, command or sequence) |
| Add custom holds, edit per-remote differences | Web/Desktop Hard keys editor or **Settings → Remotes** button editor | Open the hub's Web UI in your phone's browser for per-remote differences |
| On-screen buttons | **On-screen buttons** editor | **Buttons & sequences** |
| Create or edit sequences | **On-screen buttons** editor → **Sequences** tab → **New sequence**, for any remote | **Buttons & sequences** → **New sequence**, for any remote |
| Remote screen gestures and Home control buttons | Web/Desktop editors | Use the phone's browser |
| Reorder power and add start/end steps | Guided in the wizard's **Inputs** step; raw JSON in the **Advanced editor** | Guided **Start & end** step |
| Time restrictions and remote pairing | Web/Desktop | Use the phone's browser |

The Web UI is `http://<hub address>:8080/` on your local network. The same
screens work on an Android browser; you do not need a computer to reach
the web-only editors. All clients change the same hub configuration.

## Create your first activity

Our example is a streamer connected to a receiver, with the receiver's
output connected to **HDMI 2 on the TV**. The receiver uses **HDMI 2** for
the streamer too. Your wiring may be different: write yours down first.

In **Activities**, click **+** to add an activity. Web/Desktop calls the
icon **New activity**; an empty list offers **Create an activity**. This
opens the guided wizard. To change an existing activity, use its **⋮ →
Edit**, or its pencil icon if it is running.

### Step 1: Name and activity type

1. In **Name**, enter a short name you will recognize, such as `Watch a movie`.
2. Under **What kind of activity is it?**, choose **Watch TV**, **Watch a
   movie**, **Play a game**, or **Listen to music**.
3. Choose **Next: devices**.

The type helps describe the activity; it does not discover HDMI wiring or
make missing commands appear. A music activity need not include a screen.

![New activity name and the four activity types](screenshots/guides/wizard-name-1280.png)

### Step 2: Pick devices and give each one a job

The heading is **Which device does what?** Check the suggested devices
rather than accepting the first TV or receiver automatically.

1. Tap the **Screen** row and choose the TV or projector.
2. Tap **Sound / volume** and choose the receiver, soundbar, or TV whose
   speakers you use.
3. Choose **Add another job → Plays movies & shows** for a streamer or
   Blu-ray player, then choose that device. A game or music player has its
   own **Plays games** or **Plays music & media** job.
4. Add **Changes channels** when a cable box/tuner supplies channels, and
   **Keyboard / typing** if you use a compatible typing device.
5. For a device that should simply follow the activity, choose **Add another
   job → Also turn on with this activity**, then choose that device. It turns
   on when the activity starts and off when it ends, with no input switching
   and no button suggestions. You can add as many of these as you need, for
   example a Philips TV's Ambilight exposed through Home Assistant plus a
   bias light. They turn on last.
6. Check **Turning on** in Web/Desktop. New activities normally start the
   screen, then sound, then player. Use the **− / +** controls to adjust
   waits between devices. These are separate from each device's Warm-up
   time. Existing activities keep their saved order/waits.
7. Choose **Next: inputs**.

![Devices step with Screen, Sound / volume, player and startup waits](screenshots/guides/wizard-devices-1280.png)

One device can have several jobs: a TV using its own speakers can be both
Screen and Sound / volume. A device is still powered only once.

| Job | What it helps assign |
| --- | --- |
| **Screen** | Picture device and its selected input; fallback for controls without a more specific job |
| **Sound / volume** | Volume up/down and mute |
| **Plays movies & shows**, **Plays games**, **Plays music & media** | Player navigation, menu/back and appropriate playback controls |
| **Changes channels** | Channel up/down and number buttons; explicitly check Guide because it may follow the player instead |
| **Keyboard / typing** | The device for keyboard entry |
| **Also turn on with this activity** | Power only: turns on/off with the activity, no input, no button suggestions; reusable for many devices |

These are suggestions based on the commands that actually exist. Check
the Buttons step: an unmapped key is not proof the role was saved wrongly.
It may simply need a different command name or an explicit assignment.

### Step 3: Choose every input in the signal path

1. On the TV card, choose the socket carrying the picture: **HDMI 2** in
   this example.
2. On the receiver card, choose the input carrying the streamer: **HDMI 2**
   in this example, not necessarily the same number in your room.
3. Choose **Don't switch** only when you deliberately want to leave that
   device's input unchanged. A player with no selectable inputs needs none.
4. Choose **Next: buttons** in Web/Desktop, or **Next: start & end** on Android.

![Inputs step with TV and receiver source choices](screenshots/guides/wizard-inputs-1280.png)

**Missing HDMI choices?** Stop and configure **Devices → your device →
settings → Inputs** in Web/Desktop. Merely importing `InputHdmi2` does not
necessarily create a named activity input. Return to the activity editor
after saving the device settings. See the
[device settings walkthrough](DEVICES_AND_CODES_GUIDE.md#do-not-skip-device-settings).

**Android's next step:** use **Start & end** to check power order and waits;
leave extra commands empty for your first activity. Then choose **Next:
buttons**. [Extra start/end steps](#power-order-and-extra-startend-steps)
below explains that screen.

### Step 4: Customize buttons, including Press and Hold

The heading is **Check the buttons**. Scroll through **Volume & channel**,
**Navigation**, **Playback**, **Colour keys**, and **Numbers**.
**Numbers** includes **Dash (–)** and **Enter (E)**, the `--` and `E` keys
either side of 0 on the Smart Control and Companion. The wizard never fills
these two in for you; pick what they send. Remotes with a screen don't have
them, so they stay off the Touch and Elite.

<p align="center"><img src="screenshots/web/wizard-dash-enter.png" alt="The Numbers group of Check the buttons, with Dash (–) after 9 and Enter (E) after 0" width="260"><br><sub>Dash (–) and Enter (E) in the Numbers group</sub></p>

![Buttons step showing the automatically suggested command assignments](screenshots/guides/wizard-buttons-1280.png)

**Ordinary press, all platforms:**

1. Tap a button row, such as **Volume up**.
2. Choose the correct device chip, then the command. Use **Search commands**
   if the list is long. Volume should target your receiver, not your streamer.
3. Repeat for **OK**, arrows, Back, Menu, Guide, play/pause and any other
   controls you use. A row saying **Not set** needs an assignment only if
   you want to use it.
4. On Android, the wizard picker has **Press** and **Hold** chips. The
   press-behavior choices below (Standard, One-shot) are Web/Desktop only,
   including the hub's Web UI on your Android phone.

**Different action on a hold, Web/Desktop:**

1. Open a mapped key, for example **Guide**. Set its **Press** action first.
2. Select the **Hold** tab, choose the device, and choose a different
   command such as the streamer's `Home`.
3. The picker stays open, so you can check both tabs. Press **Done** to
   close it. This remains a draft until **Save activity**.

On Android, picking the first press for a key keeps the sheet open, so
you can pick the **Hold** chip straight away. After that, picking closes
the sheet.

![Guide button's Hold tab with a search for Home](screenshots/guides/wizard-hold-1280.png)

Choose press behavior deliberately:

- **Standard (hold repeats)** is useful for volume or brightness steps.
- **One-shot (no double-toggle)** sends a toggle once even when held; use
  it for commands such as Mute or PlayPause when repeating would undo them.
- A distinct **Hold** command gives a short action when you release early
  and a long action when held. **No hold action** removes a custom hold;
  do not confuse that with disabling normal repeat behavior.

The wizard covers **36 ordinary hard-key positions**, not every physical
button on every remote. In particular, **Power and activity shortcuts are
not among those 36 keys**. To change an activity shortcut's short/long
action, use **Settings → Remotes → Activity buttons** for that remote.
Do not try to turn the system Off button into an ordinary wizard key.

In Web/Desktop, a command from a device outside the activity is marked
**Extra**. It can control a lamp without making the activity power that
lamp on or off. Android's wizard picker lists the activity's devices.

The wizard picker assigns commands; it is not a test/send button.
Save first, then use the activity's **Try the buttons** or running remote
for live tests. Even Try the buttons sends real commands; it does not
start the complete power/input recipe.

### Step 5: Review, save and try the whole activity

**Web/Desktop:** choose **Next: review**. Check **Name**, **Devices**
(including waits), **Inputs**, and **Buttons**. Click a summary row to
correct it, then return and click **Save activity**.

![Review step with device roles, inputs, mapped-key count and Save activity](screenshots/guides/wizard-review-1280.png)

**Android:** there is no separate Review page. Check the earlier steps
with **Back**, then tap **Save activity** from **Buttons** (`Step 5 of 5`).

<p align="center"><img src="screenshots/android/editor-buttons.png" alt="Android activity editor's Check the buttons step (Step 5 of 5) with Save activity at the bottom" width="320"><br><sub>Android Step 5 of 5: Check the buttons and Save activity</sub></p>

Wait for confirmation. A successful save publishes a new configuration
revision. Remotes with screens pick up the changed configuration
automatically; screenless remotes use the saved hub map immediately. A
save confirmation is not a guarantee that a sleeping screen remote has
finished syncing yet.

Now test in the room:

1. Begin with devices off, except those intentionally always on.
2. In **Activities**, choose **Start** next to the new activity.
3. Wait through startup without pressing extra keys. Check picture, sound
   and both the TV and receiver inputs.
4. Test volume/mute, arrows/OK/Back, playback, numbers if needed, and each
   custom short/long press, using both the app and physical remote.
5. Switch to another activity sharing the TV/receiver, then back. Check
   that shared devices stay on and the right inputs change.
6. Use **Turn off** and check the expected devices turn off.

If the hub refuses a save because something changed elsewhere, reopen the
latest activity and reapply the edit. Do not keep saving an old editor
over work made from another app. Avoid simultaneous edits while learning.

> **Milestone — your basic activity is complete!**
> Once that room test passes, your activity is ready for everyday use (take a quick backup in Web/Desktop's **Settings → Backup**). If a device missed power or an input during testing, jump straight to **[Everyday troubleshooting](#everyday-troubleshooting)**.
>
> Everything between here and Troubleshooting is **optional customization** — skip it for now, or come back anytime for the specific feature you want:
> - **[On-screen buttons and gestures](#on-screen-buttons-and-gestures)** (screen remotes: Touch, Ultimate, Elite, 950)
> - **[Home control buttons and dimming](#home-control-buttons-and-dimming)** (Companion, Elite, 950)
> - **[Power order and extra start/end steps](#power-order-and-extra-startend-steps)** (custom startup/shutdown order or extra commands)
> - **[Time restrictions and paired remotes](#time-restrictions-and-paired-remotes)** (quiet hours, remote pairing, per-remote overrides)

---

## On-screen buttons and gestures

These are for remotes with screens: **Touch, Ultimate, Elite and 950**.
Hardware validation varies by model; see [Touch editor](TOUCH_EDITOR.md)
and [two remotes with screens](TWO_SCREEN_REMOTES.md). Screenless remotes do not
gain a touchscreen by adding these buttons.

### Add useful screen buttons

1. In Web/Desktop, open **Activities → your activity's ⋮ → On-screen
   buttons**. The running activity has a direct On-screen buttons icon.
2. Stay on **On-screen**, choose **Add a button**, pick a device/command,
   and give it a short label you will recognize, such as `Subtitles`.
3. Finish the picker with **Done**, arrange the rows with their move
   controls, and choose **Save to hub**.
4. Let the physical remote finish its automatic sync, then test the button.

![On-screen button editor, with On-screen, Hard keys and Gestures tabs](screenshots/guides/onscreen-buttons-1280.png)

Choose **One-shot** for toggles, **Standard** for repeatable steps, or
**Separate Hold** for a distinct hold action.

**Sequences (several commands with waits between them):**
- **Native Android app (`melodious-*.apk`):** open **Activities → your
  activity's ⋮ → Buttons & sequences**, scroll to **Sequences**, use
  **New sequence** to
  add commands and waits, then use **Add button** → **Run a sequence** and
  **Save**. Sequences work on every remote, screen or not: on a hub with
  no screen remote they are stored in the activity's hard-key map. The
  activity wizard's button picker also offers **Run a sequence** as a
  hard key's press or hold. Gestures are edited in the Web/Desktop editor.
- **Web UI (including Chrome or another browser on Android) and Desktop app
  (macOS, Windows, Linux):** the **On-screen buttons** editor (**Remote & HA
  controls**) has a **Sequences** tab. **New sequence** opens the step
  editor: **+ Command** and **+ Wait** add steps, the arrows reorder them,
  a wait steps by half a second, and **Hold for** keeps a command pressed
  (see below). Tap a sequence to edit or delete it; deleting one also
  removes the buttons and keys that ran it. To run a sequence, pick **Run a
  sequence** as a hard key's press or hold in the **Hard keys** tab (or the
  activity wizard's button picker), as an on-screen button's hold, or
  under **Settings → Remotes → Home control buttons**. **Add a button**
  itself offers single-command presses only; an on-screen button whose
  press runs a sequence is made in the Android app. Nothing reaches the
  hub until **Save to hub**.
- **iOS app (experimental baseline):** control only; no on-screen button or
  sequence editor.

**Number pad and long-press digits (such as LG webOS Quick Access):**
New activities automatically seed the remote's `123` number-pad screen
whenever any activity device has digit commands (`0`–`9`), even if a
streaming player without digits handles the main navigation keys. Because
the physical remote's `123` number-pad firmware sends single-tap `fire`
events only (never `press`/`hold`), holding a key on the `123` pad cannot
trigger a long-press. The number pad can't do a long press. Add an on-screen button with the digit instead.
- **Ordinary on-screen button (Touch, Ultimate, Elite, 950):**
  choose **Add a button**, pick the digit (`1`–`9`) as the press command,
  select **Separate Hold**, and pick a device command (such as
  `App Netflix` or `Input HDMI 2`), **Start an activity**, or **Run a
  sequence** as the hold action. A short tap sends the digit; holding
  ≥ 600 ms runs the hold action.
- **Hard number keys (Smart Control, Companion):** open the remote's
  **Hard keys** editor, pick a number key (`Number0`–`Number9`), and set
  **Custom Hold** to a device command, **Start an activity**, or **Run a
  sequence**. The press itself can also be **Run a sequence**, on any
  hard key, in the Hard keys editor or the activity wizard's button
  picker.
- **IR-controlled TV detecting a held digit directly:** choose the TV's
  digit command (`1`–`9`) with **Standard** press behavior so holding the
  on-screen button transmits a continuous IR hold to the TV.

### Swipes and taps on the physical remote

1. In Web/Desktop's On-screen buttons editor, select **Gestures**.
2. Edit an existing swipe/tap, or use **Add a gesture** for an unused one.
3. Choose the target device and command, finish the picker, and **Save to hub**.
4. Read any device-screen warnings and test on the physical remote after sync.

![Gestures tab for the activity's physical screen remote](screenshots/guides/gestures-1280.png)

The remote resolves gestures against the target device's own screen.
That screen must contain the command; if the gesture resolves to a hard
key, that key must also be mapped in the activity. Use the editor's device
screen tools/warnings and [Touch editor](TOUCH_EDITOR.md) to check this.
Prefer separate On/Off or Up/Down commands; gestures cannot use the hub's
one-shot protection for toggles. Android's **Touchpad** mode is a phone
control surface, not this editor for physical-remote gestures.

## Home control buttons and dimming

For **Companion, Elite and 950**, use Web/Desktop or an Android browser:

1. Open **Settings → Remotes**. In the relevant remote's **Home control
   buttons** card, choose **Every activity** for global controls, or a
   specific activity for its own overrides.
2. Select a button. **Follow what is printed on your remote:** the
   Companion uses **Light 1**, **Light 2**, **Plug 1** and **Plug 2**; the
   Elite shows its light-bulb and plug icons (**Light 1**, **Plug 1**,
   **Light 2**, **Plug 2**, top-left to bottom-right as printed); the 950
   uses physical-dot labels **• 1 dot** through **•••• 4 dots**.
3. On **Press**, choose a Home Assistant light/plug command, activity or
   sequence. Set **Long press** only after setting a press action.
4. On that button's **+** and **−** tabs, choose commands such as
   `BrightnessUp` and `BrightnessDown` for the same light.
5. Click **Done**, then **Save to hub**. Test the physical button, then +/−.

![Home control buttons page for a screen remote](screenshots/guides/home-control-1280.png)

![Home control picker with Press, Long press, plus and minus tabs](screenshots/guides/home-control-picker-1280.png)

The rocker follows the last Home control button you pressed. Its own
standalone +/− rows are the fallback when that button has no dimming
assignment. An activity-specific setting overrides the whole global
button for that activity. **Same as global** follows the global setting;
**Nothing in this activity** deliberately disables it there.

The native Android app has no Home control editor. A missing card can
mean that remote is not paired or has not synced maps with the hub yet.
For model-specific behavior and tested limits (including 950 long-press
and per-activity caveats), see [Home control buttons](HOME_CONTROL_BUTTONS.md).

## Power order and extra start/end steps

Make a backup in Web/Desktop's **Settings → Backup** first. Power/input
commands already belong to the device's power/input recipe: do not add
another PowerToggle as an "extra" or you may turn it off again. For native
network TVs such as [Android TV](ANDROID_TV.md) or [LG webOS TV](WEBOS_TV.md) (experimental),
configure the TV's MAC address for Wake-on-LAN `PowerOn` when using discrete
power. For wake-only devices such as a [Nintendo Switch 2](SWITCH2_WAKE.md), Power On
fires the BLE wake burst at activity start while Power Off is a no-op
(sleep is handled by TV HDMI-CEC standby or the console itself).

A start or end step can use any device on the hub, not only the activity's
own: under **+ Command** the activity's devices come first and the rest are
under **Other devices**. A device used only in a step isn't turned on or off
by the activity. End steps run when you turn everything off and also when
you switch to another activity.

### Android: guided Start & end

Open the activity's editor and go to **Start and end** (`Step 4 of 5`, reached via **Next: start & end**):

<p align="center"><img src="screenshots/android/editor-start-end.png" alt="Android activity editor's Start and end screen (Step 4 of 5) showing Turn on in this order, waits, Turn off in the same order, and start/end commands" width="320"><br><sub>Android Step 4 of 5: guided Start and end</sub></p>

1. Under **Turn on in this order**, move devices with the up/down arrows.
   Adjust **then wait** with −/+, for example to let a slow receiver wake
   before starting the streamer.
2. Keep **Turn off in the same order**, or turn it off to choose a separate
   **Turn off in this order** shutdown sequence.
3. Under **When this activity starts**, use **+ Command** for an extra
   non-power/input command (such as a sound mode) and **+ Wait** for a delay.
   These extras run **after** devices are on and on the right inputs.
4. Under **When this activity ends**, add extras that must run **before**
   devices turn off. Put each wait next to the command that needs it.
5. Tap **Next: buttons**, then **Save activity**, and test a complete start/end.

### Web/Desktop: Advanced editor

1. Open **Activities → your activity's ⋮ → Advanced editor**, then select
   the activity in the list (on a phone it is one line you can swipe).
2. On **Setup**, each device has **Turns on step N** and **Turns off step
   N** with arrows, and **Wait after turning on (ms)** with − and +. These
   are the activity's order and waits between devices; **1,000 ms = 1
   second**. Moving a device renumbers the others.
3. On **Buttons**, choose a remote (Smart Control, Touch screen, Companion,
   Keyboard), then tap a key's **Press**, **Hold** or **Double press** to
   pick a command or a sequence. Prefer **Settings → Remotes** for guided
   per-remote key edits.
4. For extra start/end commands the guided way is the wizard, not this
   editor: **Setup** lists the steps and links to **Edit in Activity
   setup**. **Edit as JSON** opens the **JSON (expert)** tab, where
   `EnterActions` and `LeaveActions` are in **The activity**. Do not invent
   device/function IDs or replace a whole object with an example from
   another hub.
5. JSON goes into the activity as you type it, so there is no Apply button.
   While a pane holds JSON that isn't valid, its error shows below it with
   the line and column, and Save waits.
6. Press **Save** or **Save & refresh remote**. What happened shows next to
   the button: "Saving… this can take 20 seconds", then "Saved at 14:02",
   or why it didn't save. Keep the backup until you have tested both start
   and end.

When Save is blocked by something that would break a remote (a device the
hub no longer has, a button with no ID or nothing to do, a missing remote
map or keyboard map, a press of a sequence its map doesn't have, a missing
control-group map), **Fix and save…** lists every change it will make,
including any in other activities, and makes them only if you confirm.
Opening an activity never changes anything.

![Fix and save listing each change, with the blocked reason in the save bar behind it](screenshots/guides/advanced-fix-and-save-1280.png)

Each activity needs its own name: Home Assistant and MQTT find activities
by name, so an empty name or one another activity has (in any case) blocks
Save, with **Rename**. **⋮ → Duplicate** names the copy "Name (2)".

The editor has no **New blank activity**: make new activities with
**Activity setup**, or duplicate one here.

![Advanced editor with its Setup, Buttons, Control groups and JSON tabs](screenshots/guides/advanced-editor-1280.png)

### Hold a command as a start step

Some commands only work held down. An LG webOS TV, for example, opens the
app assigned to a Quick Access slot when you hold a digit key (1 to 9) on
its own remote. The hub can send that held digit by itself when an
activity starts, with no other system in the middle:

1. Assign the app to a digit on the TV first, with the TV's own remote
   (LG Quick Access: open the app, then hold the digit to save it there).
2. Add the digit as a start step. On Android that is **When this activity
   starts → + Command** on the **Start and end** step; on Web/Desktop it
   is the same list on the wizard's **Inputs** step. Pick the TV's digit
   command, for example `1`.
3. On that step, step **Hold for** up to about **1.5 s**.
4. Save and start the activity. After the TV is on and on the right
   input, the hub holds the digit and the TV opens the app.

Hold for runs from 0.5 to 5 seconds in half-second steps, on start steps,
end steps and sequence steps.
The hub stays busy for the whole hold, which is why 5 seconds is the cap.
It works with IR and Bluetooth devices. A network device (Home
Assistant, Android TV, native webOS, Switch 2 wake) cannot be held this
way, so the stepper is turned off there: for the LG example, use the
TV's IR or Bluetooth device in Melodious, not the native webOS network
device. If 1.5 s does not open the app, add a **+ Wait** before the held
digit so the TV has finished booting, then try a little more or less
hold time.

### When a start step sometimes does not run

Extra start (/end) steps run in order after the devices are on. On the hub,
`logread` records each step of an activity start as `codexactivity: activity
step started: step <n>/<m> ...`, with `sleeping <ms> ms` for a wait step and
the step's `sent` line afterwards. These lines name silent skips:

- `activity step failed` (with its `err=` and `continuing`): a step returned
  503/500/507. The remaining steps still run; in stock code the first such
  failure would have dropped them.
- `activity step skipped` / `activity delay step zeroed by dummy activity`:
  the step's device or command was not found, or a configured wait was
  skipped because the hub booted with a previous activity in error status
  (all waits fire immediately in that window).
- `activity step no change: SetValue Power=Off ... (already Off)`: normal.
  When an activity ends, the hub asks every device for Power=Off a second
  time after it has already turned it off.
- `activity step no change: SetValue ... (skipped: <reason>)`: the device was
  in the activity but the hub had nothing to send for it, and the reason says
  why. `the device's power is manual` means the device has no power-on
  command, so listing it in the activity ("turns on last", "Also turn on with
  this activity") runs nothing. A Home Assistant script, scene or button uses
  its one action as its power-on automatically (existing ones are repaired
  on hub start), so it runs each time an activity starts with it and not
  when the activity ends.

Ending an activity logs `activity stop requested`, one `activity stop step
sent` per power-off, and `activity stop finished` with the error code. If a
power-off fails, `activity stop step failed ... continuing` names the device
and the other devices are still turned off (stock code stopped at the first
failure and left the old activity showing an error). Every start and stop
also ends with an `activity start finished` / `activity stop finished` line.

All of these are notice lines: on the hub a warning also writes a crash log,
which stalls the engine for about half a second each time.

If a Home Assistant command (for example an HK script) did not run, the hub
queues it over HTTP and the engine logs any webhook failure in its own
ipmanager lines; there is no retry, so restart Home Assistant before
retrying a start that was missed there.

## Time restrictions and paired remotes

### Prevent accidental late-night starts

In Web/Desktop, use **Activities → ⋮ → Time restrictions → Add a time**.
Choose days, **From** and **Until**, then **Save**. These are times the
activity **cannot start**, not allowed hours, and they apply to all remotes
and apps using the hub's time zone. An activity already running is not
stopped when a restriction begins. For a scheduled shutdown, Android has
a **Sleep timer**; restrictions are not a substitute for one.

<p align="center"><img src="screenshots/web/time-restrictions.png" alt="Time restrictions sheet for Nintendo Switch with one time: Saturday and Sunday, 06:00 to 09:00" width="260"><br><sub>Activities → ⋮ → Time restrictions</sub></p>

### Pair and customize remotes

Open **Settings → Remotes** in Web/Desktop. Choose **Open pairing window**,
then put the physical remote into its model's pairing mode. For Smart
Control, hold **Menu + Mute** for about five seconds. Do not apply that
button combination to every model; follow the page's instructions.

#### Moving a remote with a screen to a new hub

A Touch, Elite, Ultimate or 950 remembers the hub it was set up with. On a new
hub it shows **Unable to reach hub** and doesn't pair: it keeps looking for
the old one. These steps got a Harmony Elite (remote firmware 4.15.330) that
had been set up on another hub paired and synced on a Melodious hub:

1. Factory-reset the remote. On the Elite, hold **Off** and **Menu** together
   for about 20 seconds. It comes back on **Set up remote using Harmony app**,
   and its buttons do nothing. **This erases the setup stored on the remote**;
   the hub keeps its own copy.
2. Restart it: hold **Off** for about 15 seconds, until it reboots.
3. Open the pairing window in **Settings → Remotes** and hold **Menu + Mute**
   on the remote, near the hub.
4. It pairs, then pulls the hub's activities, devices and button maps on its
   own.

Don't skip step 2. Right after a factory reset the remote either doesn't
answer the pairing window, or it pairs and then stays on **Set up remote using
Harmony app**, asking the hub only for its provisioning info. Putting it on
its cradle doesn't help; the 15-second restart does, and the sync starts. This
happened the same way with the hub's minimal `Settings` and `CapabilityList`
and with copies from a hub set up by Logitech, so those resources aren't what
the remote waits for.

Each paired remote has activity/button editing entries. Use **Activity
buttons** for a screenless remote's activity shortcuts, and the relevant
activity's key editor for ordinary keys. Shared edits normally keep maps
alike; **Only this remote** makes a deliberate override. Existing
differences are shown so you do not overwrite them accidentally.

A remote with keys that has no button setup for some activities is flagged
on that page, with an **Add its keys** button. Hub updates and pairing
normally add these on their own; the button is the manual fallback.

<p align="center"><img src="screenshots/web/remotes-add-keys.png" alt="Settings → Remotes: a Harmony Companion with no keys for five activities, and the Add its keys button" width="260"><br><sub>A newly paired Companion, with Add its keys</sub></p>

- [Multiple remotes of one model](MULTI_REMOTE.md): opt-in; same-model
  remotes share a button setup, not independent maps per physical unit.
- [Two remotes with screens](TWO_SCREEN_REMOTES.md): a separate opt-in
  feature with prerequisites and hardware coverage described in that guide.
- [Touch editor](TOUCH_EDITOR.md): map sharing, overrides and local sync.

#### If the remote says "Place remote on cradle" or "account conflict"

Start with the normal order for a new remote with a screen: pair it, hold
**Off** for about 15 seconds to restart it, then set it on its powered
cradle near the hub ([SETUP_GUIDE.md](SETUP_GUIDE.md#pairing-a-remote-with-a-screen-in-this-order)).
The rest of this section is for when that doesn't work.

A screen remote that was set up on another hub, or that has never
finished its first sync with this one, can pair over the radio and
then refuse to go further. Depending on the model it sits on **Place
remote on cradle**, **Set up remote using Harmony app**, or **An
account conflict between your Harmony Remote and hub has been
detected**. All three mean the same thing: the remote is still
holding the old hub's setup (or none) and won't pull this hub's.
Re-pairing with Menu + Mute doesn't clear that. Work through the four
steps above instead — factory-reset the remote, restart it with the
15-second **Off** hold, then pair — and let it sit near the hub (on
its cradle is fine) while it pulls the hub's activities and maps on
its first sync. For a never-activated Harmony Ultimate the cradle is
required for that first sync, not just convenient
([SETUP_GUIDE.md](SETUP_GUIDE.md)).

If it still won't finish, **Settings → Remotes → Remote setup diagnostics**
checks the hub's saved setup, then watches for five minutes what the remote
asks the hub for and says where setup stops: the remote never asked, the hub
answered and the remote stopped, the remote and hub disagree about the
account, something failed while it synced, or it completed. A hub that
Logitech's cloud set up (as an Extender, setup mode 2) and that was rooted
afterwards shows its setup mode as the problem: **Repair hub setup** in that
card saves a copy of the hub's setup file, changes the mode to 3 and restarts
the hub once — with the cloud blocker on, which the card checks first. Click **Start
5-minute check**, lift the remote off its powered cradle for 15 seconds, set it
back, and watch. **Download redacted diagnostics** saves one text file to
attach to a GitHub issue; the hub masks email addresses, Wi-Fi names and
passwords, MAC and IP addresses and account, remote and webhook ids before
anything is kept. No SSH or log capture is needed.

## Everyday troubleshooting

### Something did not turn on or switch input: Fix it

1. Open **Remote** while the activity is running.
2. Tap the tool/wrench icon (**Fix it**).
3. Find the device that is wrong. **It's off** resends its On command;
   **Switch to HDMI …** resends the selected input. **Press power** is a
   toggle: use it only when the device's real state needs reversing.
4. Check the room after each correction. Fix it resends commands; it does
   not rewrite device settings or start a different activity.

![Fix it sheet with individual power and input corrections](screenshots/guides/fix-it-1280.png)

For all-discrete setups, Web/Desktop may offer **Resend power and inputs
for everything**. Android also has **Resend everything**; its state checks
avoid unnecessary resends where possible. With a toggle-only device,
prefer a targeted correction rather than repeatedly replaying startup.

### Picture missing, but selecting HDMI by hand works

Check both TV and receiver input choices. Raise the TV's **Warm-up time**
in device settings if the switch works once it has been on for a while
but fails from standby. Increase **Wait after switching input** if later
commands arrive too soon. For cycling inputs, verify the exact order and
**Input after power-on**. Test a cold start again after saving.

### Power is backwards

Use Fix it once, looking at the actual device. Then try to stop mixing
control methods that change power behind the hub's back. If you can find
and test separate `PowerOn`/`PowerOff` commands, choose **Separate On and
Off commands** in device settings. Renaming a toggle command does not
make it discrete.

### App changed, but the physical remote still has old buttons

Let a screen remote finish its automatic pull sync, near the hub and
**without a USB cable attached**. During sync, old labels may run newly
saved actions, so do not rapidly tap a moved screen button. If needed,
open **Advanced editor → Refresh remote** to republish the stored
configuration without changing it. Check pairing/connectivity if nothing
changes; see [local sync details](TOUCH_EDITOR.md#how-the-touch-gets-its-screens).

### A button does nothing only during this activity

Test the command directly from **Devices → Commands**. If that works,
check the activity's Buttons assignment, the target device, Press versus
Hold, and the physical remote's own map/override. A number or screen-only
command may be under **More keys** in the app rather than on the main pad.
For a gesture, also check its target device screen. A direct device test
working does not automatically create an activity mapping.

### One tap acts twice, or holding mute undoes itself

For double menu steps on a short tap, reduce device **Repeats** and retest.
For toggles that fire again while held, choose **One-shot** instead of
Standard. Keep volume/brightness on a repeatable setting if you want them
to ramp while held.

### Save fails or Start is refused

Wait for a clear save confirmation. If another client edited the setup,
reopen the latest version and retry your changes. If starting is refused
only at certain times, inspect **Time restrictions** and the hub's time
zone. If the hub restarts about 20 seconds after Save and the old setting comes
back, check its power: a monitor's or laptop's USB port can't always feed it
while it writes ([INSTALL.md](INSTALL.md#power-the-hub-from-its-own-adapter)).
Do not reset/reinstall the hub to solve a button map or timing issue.

When everything works, take a new backup and keep a note of the working
input choices. Your activity is ready for everyday use.
