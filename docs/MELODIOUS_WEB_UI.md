# Melodious web UI

The hub web UI follows the native Android app (`Android/`, Kotlin + Jetpack
Compose, Material 3, dark): it looks, navigates and feels like it, under one
brand. It's a full interface port (layout, navigation, components, type,
colour, icons, motion), not a recolour.

Limits:
- The backend doesn't change: same hub routes and request shapes, no new C
  routes.
- Everything stays embedded in `codex_webui`: no CDN, no web fonts, no new
  served files.

## Brand

- **Product name: Melodious** (it matches the app's
  `app_name`, its package `app.melodious` and the branding files).
- Where it appears in the web UI: page title, header, per-view titles
  (`Remote · Melodious`), meta description, the default Bluetooth keyboard
  name shown on the TV, and `DESIGN.md`.
- Unchanged:
  - "Harmony Hub" and "Harmony Touch" as device names;
  - the repo `schlambos/harmony-hub-control`, binaries, paths, API routes;
  - the installers, `README.md` (they name the project, not the product);
  - the legacy page built into `codex_webui.c`.
- Icon: made from `Android/branding/melodious-icon-source.jpg` using the same
  numpy glyph extraction as `build_icon.py`: the neon glyph on the charcoal
  tile with rounded corners. Only the output PNGs come into the repo, not
  the scripts or the artwork.
  - Favicon: 64 px PNG, about 3.7 KB, inlined in the page head (about 5 KB
    as a data URI).
  - Optional home-screen icon (`apple-touch-icon` for iOS "Add to Home
    Screen"; Chrome for Android can fall back to it): 180 px, about 15.7 KB
    (about 21 KB inline).
  - No PWA manifest. It would need its own route, and the hub sends every
    asset `no-store` and uncompressed, so anything inlined is paid on every
    page load.

## Navigation

Four tabs, as in the app. Phones get a bottom navigation bar. Screens
840 px and wider get a Material navigation rail on the left, with the
content centred.

| Tab | Hash | What it holds | Old hashes that land here |
| --- | --- | --- | --- |
| Remote | `#remote` | "Everything's off" picker, running-activity remote | `#control`, `#home` |
| Activities | `#activities` | list, setup wizard (`#wizard`), advanced editor (`#editor`) | (unchanged) |
| Devices | `#devices` | device list, then a device page (remote, commands, settings, learn, import) and the IR tools | `#ir` |
| Settings | `#settings` | hub status, Remotes, Bluetooth, MQTT, Wi-Fi, Backup, System | `#bluetooth` `#mqtt` `#wifi` `#backup` `#system`, kept as sub-pages; `#remotes` is new |

- Sub-pages get the app's top bar (back arrow and title). Back returns to
  the tab they belong to.
- Old hashes keep working, so bookmarks survive.
- The router has path arguments: `#devices/<id>`, `#devices/<id>/settings`,
  `#devices/<id>/sweep`, `#devices/lab`, `#remote/<activityId>`,
  `#wizard/<id>`, `#homebuttons/<activityId>`.

## Screen map

| Android (`ui/…`) | Web after the port |
| --- | --- |
| `remote/RemoteScreen` OffState | Remote tab when nothing runs: "Everything's off · What do you want to do?" with one card per activity (tap starts it). Replaces Home's Start tiles. |
| BusyState | Remote tab while starting or stopping ("Starting Watch TV…") |
| ActivityRemote + RemoteHeader | Running activity: name (tap opens a switch-activity sheet with "Turn everything off"), device line with live dot, power button |
| RemoteModeTabs + ButtonsSurface | Buttons surface: transport row, D-pad, VOL and CH rockers, Back/Menu/Exit/Mute |
| MoreKeysSheet + AllCommandsPage | "More keys" sheet: this activity's on-screen buttons; Guide/Info/DVR/Exit; Record/Stop and colour keys; number pad; all device commands |
| TouchpadSurface | — (not chosen) |
| KeyboardSurface | Keyboard tab: text and keys to the hub's Bluetooth keyboard (`/api/bt-text`, `/api/bt-call`, the same as the Bluetooth page) |
| FixItSheet | Fix-it sheet: per-device "It's off" / "Switch to HDMI 1" resend through `/api/ir-send` |
| SleepTimerPill/Sheet | — (Android-only, see below) |
| `devices/DevicesScreen` DevicesTab | Devices tab: search devices or commands; grouped list with icon, model, command count and IR/Bluetooth badge |
| DeviceDetailScreen | Device page with Remote and Commands tabs (tap a command to send it; search); ⋮ Make, Rebuild or Remove Touch screen |
| Learn and Import sheets | Learn a button, Import codes (Find codes, Paste, Type a code) |
| `devices/DeviceSettingsScreen` | Device settings page: Power, Turning on, Inputs (web-only), IR output, Timing |
| `activities/ActivitiesScreen` | Activities tab: running card, rows with Start and a ⋮ menu (Edit, Set up buttons, Try the buttons, Advanced editor, Move up / down, Delete) |
| ActivityEditor (5 steps) | Wizard restyled as the app's step screens: Name, Devices, Inputs, Buttons, Review. The app's "Start & end" step is parity item P2, not part of the port. |
| TouchScreenEditor | — (parity item P3; the advanced editor still covers on-screen buttons) |
| `settings/SettingsScreen` | Settings tab: hub card, then rows for Bluetooth keyboard, MQTT, Wi-Fi, Backup, System |
| BluetoothScreen | Bluetooth page |
| AdvancedScreen | Hub status → System page. Recent commands → send log. IR sweep → Devices. |
| HubConnectScreen / ConnectGate | — (the hub serves the page; there's nothing to discover) |

## Tokens: `MelodiousTheme.kt` → `tokens.css`

| Compose | Value | CSS custom property |
| --- | --- | --- |
| `MelodiousColors.Canvas` (background, surface) | `#0E1014` | `--canvas` |
| `NavBar` (surfaceContainerLow) | `#15181D` | `--nav-bar` |
| `Card` (surfaceContainer) | `#171A20` | `--card` |
| `Key` (surfaceVariant) | `#1F232B` | `--key` |
| `KeyRaised` | `#2A2F39` | `--key-raised` |
| `DPadRing` | `#1A1E25` | `--dpad-ring` |
| `Divider` | `#22262E` | `--divider` |
| `Live` | `#6FD3A8` | `--live` |
| `Warning` | `#F2C48D` | `--warning` |
| `PowerContainer` / `OnPowerContainer` | `#3A1F1F` / `#FFB4AB` | `--power-container` / `--on-power-container` |
| `RunningCard` | `#1D2840` | `--running-card` |
| `KeyRed` `KeyGreen` `KeyYellow` `KeyBlue` | `#F06A6A` `#5FD08B` `#F2D25C` `#6AA2F5` | `--key-red` … `--key-blue` |
| primary / onPrimary | `#9DB8FF` / `#0B1A3A` | `--primary` / `--on-primary` |
| primaryContainer / on | `#2B3A5E` / `#D9E2FF` | `--primary-container` / `--on-primary-container` |
| secondary / onSecondary | `#BEC6DC` / `#283141` | `--secondary` / `--on-secondary` |
| tertiary / onTertiary | `#8FE0BC` / `#003828` | `--tertiary` / `--on-tertiary` |
| onSurface / onSurfaceVariant | `#E7E9EE` / `#A3AAB7` | `--on-surface` / `--on-surface-variant` |
| surfaceContainerLowest / High / Highest | `#0A0B0E` / `#1A1D23` / `#262A33` | `--surface-lowest` / `--surface-high` / `--surface-highest` |
| outline / outlineVariant | `#4A505C` / `#343A46` | `--outline` / `--outline-variant` |
| error / onError | `#FFB4AB` / `#690005` | `--error` / `--on-error` |
| inverseSurface / inverseOnSurface / inversePrimary | `#E2E2E9` / `#2F3036` / `#3F5A9A` | `--inverse-surface` / `--inverse-on-surface` / `--inverse-primary` |
| Shapes xs/sm/md/lg/xl | 8 / 12 / 16 / 24 / 28 dp | `--shape-xs` … `--shape-xl`, plus `--shape-full` |

Colours the screens use inline (icon tiles `#262A33` on `#C3C8D2`, activity
tiles `#23302A` on `#A8E6C8`, the hub tile `#1E3329`, the sheet key
`#262A33`, the keyboard warning `#2E2718`) get named tokens too.

The old token names (`--surface-*`, `--accent-*`, `--status-*`, `--key-face`
…) stay as aliases onto the new palette until every view is ported, then
they're removed.

Type uses the system font stack: Roboto on Android (the app's own font), SF
on Apple, Segoe on Windows. That costs 0 bytes. Sizes follow the app:

| Use | Size and weight |
| --- | --- |
| Screen title | 28/36 medium |
| Remote title | 24 medium |
| Card title | 22 medium |
| Sheet title | 20 medium |
| Row title | 16–18 |
| Buttons | 15 |
| Section label | 14 medium, primary |
| Subtitle | 13 |
| Caption | 12 |
| Overline | 11–12 semibold, +0.8 tracking ("RUNNING NOW", "VOL") |

## Components

| Compose | Web |
| --- | --- |
| ScreenTitle, SectionLabel | `.m-title` (28 px, optional subtitle and action), `.m-section` |
| ListGroup / ListRow / GroupDivider / SwitchRow | `.m-list` (24 px radius on `--card`, hairline dividers), `.m-row` (min 64 px, chevron), `.m-switch` (a checkbox with `role="switch"`) |
| IconTile, StatusDot, PowerButton | `.m-tile`, `.m-dot`, `.m-power` |
| Buttons: filled, tonal, outlined, text, icon | `.btn` family restyled as pills (40–52 px); the `.btn-primary` etc. class names stay so unported views follow |
| DetailPage / TopAppBar | shell top bar for sub-pages |
| ModalBottomSheet | `<dialog class="m-sheet">`: 28 px top corners, drag handle, scrim, Esc and scrim-tap close it; centred card on wide screens |
| ConfirmDialog | `<dialog class="m-dialog">` through `confirmDialog()`; Cancel has focus first. The existing inline danger guards stay where a typed phrase is needed. |
| DropdownMenu | `<dialog class="m-menu">` through `openMenu()`: dropped from its button, arrow keys move, Esc and a click outside close it |
| Snackbar | `.m-snackbar` (inverse surface), errors linger |
| FilterChip / AssistChip | `.m-chip` |
| EmptyState | `.m-empty` |
| KeyButton, IconKey, TextKey, CaptionKey, DPad, Rocker, ColorKey | `.rk-*` remote keys (a native keypad, no photo) |
| Material icons | inline SVG paths for the roughly 40 Material Symbols the app uses (Apache-2.0; licence goes in `third_party/`) |

## Behaviour carried over

- Plain keys fire on release.
- Keys with a hold action fire it after 500 ms (the web used 550 ms).
- Unmapped keys dim to 35% and do nothing.
- Volume, channel and the
  D-pad fire on touch-down and, held, repeat through the hub's native
  press-and-hold: `/api/ir-send` with `status` press, hold every 200 ms and
  release, and a `holdId`. The hub runs the hold over one engine connection
  and repeats from 380 ms, as the app does.
- Menu or Exit is relabelled "Home" when it really sends Home.
- The remote's Back key is stored as `PrevChannel`, and the wizard lets you
  set it like any other key, as the app does (approved 2026-10-21).
- Phones get a short vibration where the browser supports it; desktops get a
  pressed state.
- Errors show as a snackbar, in plain words: a tap the engine refused shows as
  failed (the hub's `"sent": false`), and an engine code becomes a sentence,
  not the engine's JSON ([API: Send failures](API.md#send-failures)).
- A device whose send fails because it needs pairing with the hub again (a
  Sony TV that no longer knows the hub, a Bluetooth device that won't connect)
  gets a banner on the remote (or the "Everything's off" screen, after a start
  that failed) and on its own page. It stays until the command that failed
  works again or it is dismissed; another command working proves little, since
  a Sony TV's IR commands keep working while its IP ones are refused.
- A device that pairs with the hub shows how it stands on its own page: a
  network TV's line has **Pair again…** (the same TV keeps its id, so its
  activities keep working; a different or reset TV is refused and nothing
  changes), an LG webOS TV keeps **Pair / Edit**, and a Sony TV or a stock
  Bluetooth device (a Shield) says whether the hub's files show it paired and
  has **Pair again…** too ([API: Pairing](API.md#pairing)). A Sony TV: the hub
  looks for it on the network (or takes a typed address), the TV shows a
  4-digit code, and the hub stores the registration where the engine keeps
  it. A Bluetooth device: the hub forgets its old pairing and shows up on the
  device as "Harmony Keyboard" to pick. The banner's **Pair now** opens the
  same sheet.
- Devices lists the devices that need pairing with this hub now (not paired,
  or a send said so), each with **Pair…**: after a restore or a hub swap,
  that's the way back. After restoring a backup with devices, the Backup page
  lists every device that pairs with the hub itself, since pairings aren't in
  a backup.
- The web's resolved "device · command" line stays as a quiet status line
  under the mode tabs. On desktop it also shows a preview on hover or focus.
- Keyboard and screen readers: every key and row is a real button with a
  label and a visible focus ring. Sheets trap focus and close on Esc.
- With `prefers-reduced-motion`, sheets and views appear without sliding.

## Android-only (not portable to a web page)

- Home-screen widget, Quick Settings tile, notification remote, lock-screen
  controls, `melodious://` deep links.
- Phone volume rocker, and the "This phone" settings that go with it.
- The app's keyboard and voice drawer. The web keyboard surface uses the
  phone's own keyboard, whose mic button dictates.
- SSH recovery (`core-ssh`); hub discovery and the connect screen.
- Anything else on the stock :8088 bus: "Resend everything" (hub Help),
  instant state push. (Native press-and-hold now goes through
  `/api/ir-send`, which relays it to the bus.) That bus wants a Logitech
  `Origin` header, which a browser can't send. The web keeps polling
  `/api/state`.
- The sleep timer's screen. The hub relays the stock timer to the browser
  at `/api/sleep-timer` (set, cancel, read; see `API.md`), so a web control
  needs no hub change, but the web app has no control for it yet.

## Web-only (the app lacks these; they stay, restyled)

- **Settings pages:**
  - Wi-Fi;
  - MQTT;
  - Backup: owner bundle, single exports, restore with typed guards; a bundle or resource restore stays locked until the hub has finished starting (`GET /api/config-ready`), with "Restore without waiting" for a hub that never gets there;
  - System: status, logs, cloud blocker, time zone, custom NTP server, sign-in,
    software update, HA rediscovery, reboot.
- **IR tools:**
  - add, edit and delete devices;
  - add, edit and delete commands, including signal details;
  - capture, test and save (Learn);
  - batch sweep with dry run and cancel;
  - Find codes (IRDB search and preview, file drop);
  - paste import; RemoteCentral fetch; the IR lab.
- **Bluetooth:** scan, connect, disconnect, adapter status, 30 quick keys
  and custom combos, saved devices with keyboard-script commands.
- **Home control buttons** (`#homebuttons`, `#homebuttons/<activityId>`,
  from the Companion's section on Remotes): the Companion's Light 1,
  Light 2, Plug 1, Plug 2 and + / −, globally and per activity.
- **Activities:**
  - reorder (Move up and Move down in the ⋮ menu);
  - the advanced editor (`js/views/advanced-editor*.js`);
  - pressing a non-running activity's keys. This stays as "Try the buttons"
    in the activity menu, which opens `#remote/<id>` without starting it.
- **Remote:** the send log, the resolved command for every key, and "All
  commands".
- **Wizard:**
  - the review step;
  - "Don't switch" among a device's inputs;
  - a key's hold action (a Press / Hold tab in the button picker);
  - the wait after a device turns on, on the Devices step. The app keeps
    it in its "Start & end" step, which is parity item P2.

## Web app user guide (tab by tab)

The hub serves the web app to any browser on your network, and nothing
loads from the internet. It has four tabs: Remote, Activities, Devices
and Settings. On phones they're a bottom bar; on screens 840 px and
wider they're a navigation rail. Every screen has its own address,
such as `#devices/<id>`, so you can bookmark it.

<p align="center"><img src="screenshots/web/desktop-remote.png" alt="The web app on a computer, with the navigation rail and More keys beside the remote"><br><sub>On a computer: the navigation rail, with More keys beside the remote</sub></p>

**Remote**

- With nothing running, the tab shows "Everything's off" and a card for
  each activity. While an activity runs, it shows that activity's
  remote, and the header has a direct **On-screen buttons** shortcut
  (`#touch/<activityId>`) for it.
- The power button turns everything off at once, without asking, like
  the physical remote.
- **Keyboard** sends text and keys to the TV through the hub's
  Bluetooth keyboard.
- **More keys** has the activity's on-screen buttons, the colour keys
  and the number pad, "All device commands…", and the send log.
- **Fix it** resends a device's power or input command when something
  didn't turn on or switch input.
- A status line shows what each key sends, as "key → device · command".
- **Key timing:** keys fire when you lift your finger, and sliding off
  cancels. A key with a hold action fires that action after 500 ms.
  Volume, channel and the D-pad fire on touch and repeat while held;
  the hub keeps the command going until you let go.

<table>
<tr><td align="center"><img src="screenshots/web/remote.png" alt="The web app's remote with an activity running" width="200"><br><sub>Remote</sub></td><td align="center"><img src="screenshots/web/remote-more-keys.png" alt="The More keys sheet with on-screen buttons, colour keys and the number pad" width="200"><br><sub>More keys</sub></td><td align="center"><img src="screenshots/web/remote-fix-it.png" alt="The Fix it sheet with power and input resends for each device" width="200"><br><sub>Fix it</sub></td><td align="center"><img src="screenshots/web/remote-switch.png" alt="The Switch activity sheet with Turn everything off" width="200"><br><sub>Switch activity</sub></td></tr>
</table>

**Activities**

- The running activity's card has On-screen buttons, Open remote and
  Turn off. Each other activity's row has Start and a ⋮ menu: Edit, Set
  up buttons, On-screen buttons, Favorite channels (only for an activity
  that changes channels on a device; see
  [REMOTE_IMAGES.md](REMOTE_IMAGES.md#edit-favorite-channels)), Try the
  buttons (its remote, without starting it), Advanced editor, Move up, Move
  down and Delete.
- **+** opens the setup wizard.

<table>
<tr><td align="center"><img src="screenshots/web/activities.png" alt="The Activities tab with the running activity's card" width="200"><br><sub>Activities</sub></td><td align="center"><img src="screenshots/web/activity-menu.png" alt="An activity's menu" width="200"><br><sub>Activity menu</sub></td><td align="center"><img src="screenshots/web/wizard-devices.png" alt="The setup wizard's Devices step" width="200"><br><sub>Wizard: Devices</sub></td><td align="center"><img src="screenshots/web/wizard-buttons.png" alt="The setup wizard's Buttons step" width="200"><br><sub>Wizard: Buttons</sub></td></tr>
<tr><td align="center"><img src="screenshots/web/wizard-dash-enter.png" alt="The Numbers group of the Buttons step, with Dash (–) and Enter (E)" width="200"><br><sub>Wizard: Dash and Enter</sub></td><td align="center"><img src="screenshots/web/time-restrictions.png" alt="The Time restrictions sheet for an activity" width="200"><br><sub>Time restrictions</sub></td><td></td><td></td></tr>
</table>

**Devices**

- Search the list by device or command. **+** adds a device, and Tools
  opens the IR lab.
- A device page has Remote and Commands tabs. Its remote sends straight
  to the device, outside any activity. On the Commands tab, tap a
  command to send it; Learn a button, Import codes and Send all are
  there too.
- The ⋮ menu has Edit details, Delete device and the device screen
  actions (Make, Rebuild or Remove Touch screen). Make shows when the
  hub has a Touch map or a paired remote with a screen, so a hub set up
  offline gets it too. A device that is
  still in use can't be deleted, and the page says where it's used.

<table>
<tr><td align="center"><img src="screenshots/web/devices.png" alt="The Devices tab" width="200"><br><sub>Devices</sub></td><td align="center"><img src="screenshots/web/device-commands.png" alt="A device's Commands tab" width="200"><br><sub>Commands</sub></td><td align="center"><img src="screenshots/web/import-find.png" alt="The Import codes sheet" width="200"><br><sub>Import codes</sub></td><td align="center"><img src="screenshots/web/device-settings.png" alt="A device's settings" width="200"><br><sub>Device settings</sub></td></tr>
<tr><td align="center"><img src="screenshots/web/devices-ha.png" alt="Devices with Home Assistant, Network, Bluetooth and IR badges" width="200"><br><sub>Devices (HA)</sub></td><td align="center"><img src="screenshots/web/add-device-androidtv.png" alt="Add a device: Android TV network pairing" width="200"><br><sub>Add: Android TV</sub></td><td align="center"><img src="screenshots/web/device-live-state.png" alt="A device with live power, input, and volume state from Home Assistant" width="200"><br><sub>Live state</sub></td><td align="center"><img src="screenshots/web/remote-fix-it-state.png" alt="Fix it sheet showing live device state" width="200"><br><sub>Fix it (live)</sub></td></tr>
<tr><td align="center"><img src="screenshots/web/androidtv-inputs.png" alt="A network TV's inputs with Try buttons" width="200"><br><sub>Network TV inputs</sub></td><td align="center"><img src="screenshots/web/androidtv-inputs-try.png" alt="Asking whether the TV switched after Try" width="200"><br><sub>Inputs: Try</sub></td><td align="center"><img src="screenshots/web/device-ir-output.png" alt="An IR device's IR output setting" width="200"><br><sub>IR output</sub></td><td align="center"><img src="screenshots/web/bluetooth-saved.png" alt="A saved Bluetooth keyboard device" width="200"><br><sub>Bluetooth: saved device</sub></td></tr>
</table>

**Settings**

- **Hub**: whether the hub is connected, and its activity and device
  counts.
- **Remotes**: the remotes paired with the hub and a pairing window for
  one more, with no cloud. The hub keeps one remote of each kind, so a
  Smart Control joins a Touch but replaces an older Smart Control. Each
  paired remote gets the same section: its buttons for each activity,
  opening the same editor for every remote (a remote without a screen,
  such as the Smart Control or Companion, also has its activity
  buttons; the Companion also has its home control buttons; a remote with
  a screen also has its Background, a picture framed in the browser and
  saved on the hub — [REMOTE_BACKGROUNDS.md](REMOTE_BACKGROUNDS.md)). Every
  remote's keys stay the same: a key you change goes on all of them
  unless you set it for one remote only, and each activity row says where
  they differ.
- **Bluetooth keyboard**: pairing and saved devices.
- **MQTT**: the broker, Home Assistant discovery and the topics.
- **Wi-Fi**: the network the hub joins. Changes take effect after a
  reboot. On hubs running the newer Linux 6.18 kernel (feature-detected,
  never assumed), a password network can be **WPA2/WPA3 transition** (the
  default for a newly entered network: the hub prefers WPA3/SAE with
  protected management frames where the router offers it and falls back
  to WPA2), **WPA3-only**, or plain **WPA2**; open networks work as
  before, and a network saved before this setting existed keeps its
  mode. On a stock-kernel hub the WPA3 options are greyed out with
  "WPA3 needs the newer hub kernel" and the hub keeps writing plain
  WPA2. **Rescue limitation:** the hub's built-in emergency-recovery
  Wi-Fi is WPA2-only, so with **WPA3-only** it cannot join that network —
  if a WPA3-only network fails, recovery relies on the button-started
  recovery hotspot. The Wi-Fi page says so when you pick WPA3-only.
- **Backup**: downloads and restore.
- **System**: status and logs, the cloud blocker, the time zone, the
  custom NTP server, sign-in, the hub's software version, Home Assistant
  discovery and reboot.

### Reading the logs

The System page's **Logs** section shows the hub's own logs, which live in RAM
(`/var/volatile`) and are capped with one rotation each — so they only cover
the current boot:

| Section | Path | Cap |
| --- | --- | --- |
| Startup log | `/var/volatile/codex-init.log` | 32 KiB + `.1` |
| Recovery log | `/var/volatile/codex-recovery.log` | 32 KiB + `.1` |
| Bluetooth keyboard log | `/var/volatile/codex-bthid-keyboard.log` | 32 KiB + `.1` |
| IR event log | `/var/volatile/codex-ir-events.log` | 64 KiB + `.1` |
| Local service syslog | the hub's 256 KiB syslog ring | ring |

**Before the last reboot** is the one file Melodious keeps on flash,
`/data/codex/last-boot.log` (32 KiB): a line per boot (time, Melodious
version, kernel) and every error-level Melodious line, appended in batches.
That is where to look when a hub restarted and the RAM logs are empty — it is
the evidence that would otherwise be lost with them. It is never written on an
IR send or a state poll, so an idle hub writes nothing between boots. See
[API.md](API.md#where-melodious-logs).

### Saving says "cross-site request refused"

Every save is refused with this (HTTP 403) only when the web app is reached
through your own reverse proxy and the proxy rewrites the `Host` header:
the hub compares the browser's `Origin` with the `Host` it receives, and
the two no longer match. Make the proxy pass the original `Host` through
unchanged — with nginx, `proxy_set_header Host $host;` (use `$http_host`
when your proxy address carries a non-standard port). Opening the web app
directly at the hub's own address (`http://<hub>:8080`) always works. The
shipped Docker/Unraid container already passes `Host` through (older
container builds rewrote it, so update the container if saves fail there).
The [gateway README](../web-gateway/README.md) covers the same point for
proxying to the hub.
For the maintained Docker images, see [DonPablo1010/melodious-web-gateway](https://github.com/DonPablo1010/melodious-web-gateway).

<table>
<tr><td align="center"><img src="screenshots/web/remotes-pairing.png" alt="Remotes page with paired Smart Control and Touch, showing the pairing UI" width="200"><br><sub>Remotes</sub></td><td align="center"><img src="screenshots/web/onscreen-buttons.png" alt="The on-screen buttons editor for Touch" width="200"><br><sub>On-screen buttons</sub></td><td align="center"><img src="screenshots/web/hold-command-picker.png" alt="The hold-command picker with device chips and command search" width="200"><br><sub>Hold command</sub></td><td align="center"><img src="screenshots/web/two-screen-remotes.png" alt="A Harmony Touch and a Harmony 950 paired at the same time" width="200"><br><sub>Two remotes with screens</sub></td></tr>
<tr><td align="center"><img src="screenshots/web/home-control-buttons.png" alt="A Harmony 950's dot buttons and + / − rocker" width="200"><br><sub>Home control buttons</sub></td><td align="center"><img src="screenshots/web/remote-background.png" alt="A screen remote's Background card" width="200"><br><sub>Background</sub></td><td align="center"><img src="screenshots/web/remotes-add-keys.png" alt="A remote with no keys for some activities, with Add its keys" width="200"><br><sub>Add its keys</sub></td><td align="center"><img src="screenshots/web/system-ntp.png" alt="The time zone and custom NTP server on the System page" width="200"><br><sub>Time zone and NTP</sub></td></tr>
</table>

<details>
<summary>More web app screenshots</summary>

<table>
<tr><td align="center"><img src="screenshots/web/remote-keyboard.png" alt="The Keyboard tab" width="200"><br><sub>Keyboard</sub></td><td align="center"><img src="screenshots/web/wizard-name.png" alt="The wizard's Name step" width="200"><br><sub>Wizard: Name</sub></td><td align="center"><img src="screenshots/web/wizard-inputs.png" alt="The wizard's Inputs step" width="200"><br><sub>Wizard: Inputs</sub></td><td align="center"><img src="screenshots/web/wizard-review.png" alt="The wizard's Review step" width="200"><br><sub>Wizard: Review</sub></td></tr>
<tr><td align="center"><img src="screenshots/web/device-remote.png" alt="A device's own remote" width="200"><br><sub>Device remote</sub></td><td align="center"><img src="screenshots/web/learn.png" alt="The Learn a button sheet" width="200"><br><sub>Learn a button</sub></td><td align="center"><img src="screenshots/web/import-paste.png" alt="Import codes: Paste" width="200"><br><sub>Import: Paste</sub></td><td align="center"><img src="screenshots/web/send-all.png" alt="The Send all commands page" width="200"><br><sub>Send all</sub></td></tr>
<tr><td align="center"><img src="screenshots/web/ir-lab.png" alt="The IR lab" width="200"><br><sub>IR lab</sub></td><td align="center"><img src="screenshots/web/settings.png" alt="The Settings tab" width="200"><br><sub>Settings</sub></td><td align="center"><img src="screenshots/web/bluetooth.png" alt="The Bluetooth keyboard page" width="200"><br><sub>Bluetooth</sub></td><td align="center"><img src="screenshots/web/mqtt.png" alt="The MQTT page" width="200"><br><sub>MQTT</sub></td></tr>
<tr><td align="center"><img src="screenshots/web/backup.png" alt="The Backup page" width="200"><br><sub>Backup</sub></td><td align="center"><img src="screenshots/web/system.png" alt="The System page" width="200"><br><sub>System</sub></td><td align="center"><img src="screenshots/web/wifi.png" alt="The Wi-Fi page" width="200"><br><sub>Wi-Fi</sub></td><td></td></tr>
</table>

<p align="center"><img src="screenshots/web/desktop-editor.png" alt="The advanced editor on a computer"><br><sub>The advanced editor</sub></p>

</details>
