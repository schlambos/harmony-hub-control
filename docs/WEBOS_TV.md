# Network TVs: LG webOS TV (Hub-Native, Experimental)

> **Experimental.** Hub-native LG control is known to have problems on some
> newer LG TVs, such as 2024 (webOS 24) models: the connection can drop while
> the TV's app list loads, and standby can be reported wrongly. If it doesn't
> behave on your TV, control the TV through Home Assistant's LG webOS
> integration as a [Melodious Home Assistant device](HOME_ASSISTANT.md), or by IR.

Melodious can control an LG webOS TV directly over your LAN — no Home Assistant
bridge and no IR line of sight required. The hub speaks LG's SSAP protocol over
WebSocket (`wss://<tv>:3001` with automatic fallback to `ws://<tv>:3000` for older
webOS generations), uses the TV's pointer-input socket for navigation keys, and
wakes the TV from standby via Wake-on-LAN.

A native LG webOS TV is an ordinary Harmony hub device (`melodious-webos-<id>`),
so it works in activities, on physical remotes, on Touch screens, and in the Web,
Desktop, and Android apps alongside any IR, Bluetooth, Android TV, or Home
Assistant devices.

Nothing leaves your LAN, and the cloud blocker stays on.

## Requirements

- An LG webOS TV on the same LAN as the hub.
- **LG Connect Apps** enabled on the TV (Settings → General → Network → LG Connect Apps, or Settings → General → External Devices → TV On With Mobile / LG Connect Apps depending on webOS version).
- **Fixed IPv4 address** (DHCP reservation on your router) so the hub always finds the TV.
- **For Power On from standby (Wake-on-LAN):**
  - Enable **Mobile TV On** / **Turn on via Wi-Fi** (or **Turn on via Ethernet**) on the TV.
  - Note the TV's **MAC address** (Settings → General → Network → Wi-Fi / Wired Connection, or from your router's DHCP table).
  - Note: LG webOS has **no** discrete `PowerOn` SSAP command. When a MAC address is configured, Melodious wires discrete `PowerOn` (Wake-on-LAN) and `PowerOff` (`ssap://system/turnOff`). Without a MAC address, Melodious does **not** emit a fake `PowerOn`; it wires honest `PowerToggle` instead.

## Add and pair an LG webOS TV

Device creation and pairing live in the **Web and Desktop apps** (the Android app
controls, edits settings on, and includes native LG webOS TVs in activities once
added, matching the Android TV workflow).

1. Power the LG TV **on** (it must be awake to accept pairing).
2. In Melodious Web or Desktop, open **Devices → + → LG webOS TV on the network**.
3. Enter:
   - **TV name** (e.g., *Living Room LG*)
   - **TV IPv4 address** (e.g., `192.168.1.40`)
   - **TV MAC address** (optional, e.g., `AA:BB:CC:11:22:33` — required for discrete Wake-on-LAN `PowerOn`)
4. Tap **Pair with TV**. Melodious connects over `wss://:3001` (falling back to
   `ws://:3000` if needed) and prompts the TV.
5. On the LG TV screen, choose **Accept** using the LG remote.
   - If you choose **Deny** (or cancel), Melodious reports the refusal clearly and
     stores no credential; tap **Pair with TV** to try again.
   - Once accepted, the TV returns a pairing `client-key` that the webOS plugin saves
     privately on the hub (a vault record, mode `0600`, in `/data/codex/plugins/state/com.melodious.webos/vault/`). The key is
     never logged, never written to `DeviceList.json`, and never returned in API
     responses (only `paired: true|false` is exposed).
6. Tap **Refresh inputs & apps** (or let pairing finish populating them) to import
   your TV's stable HDMI ports (`HDMI_1`–`HDMI_4`) and installed launchable apps
   (`App Netflix`, `App Plex`, etc.).
7. Tap **Add LG webOS TV**. The device opens on its page with live connection
   status, tappable commands, and a managed Touch device screen.

## Supported commands

Command names mirror the proven `ha-melodious` webOS profile so native and
HA-bridged LG devices feel identical in activities:

- **Power:** `PowerOn` (Wake-on-LAN, only emitted when MAC is configured), `PowerOff` (`ssap://system/turnOff`), `PowerToggle`
- **Volume:** `VolumeUp`, `VolumeDown`, `Mute` (toggle via `getVolume` + `setMute`)
- **Inputs:** `Input HDMI 1`–`Input HDMI 4` (stable `HDMI_1`–`HDMI_4` port IDs via `tv/switchInput`, never fragile CEC labels)
- **Apps:** `App <Name>` commands for the TV's home-screen apps, discovered via `com.webos.applicationManager/listLaunchPoints` and launched via `com.webos.applicationManager/launch` (`listApps` is not used: on webOS 24 it also lists every hidden system app and runs ~170 KB)
- **Sound output:** `SoundOutput <Name>` commands, such as `SoundOutput TV Speaker` or `SoundOutput HDMI ARC`, for each output your TV has used (see [Sound output](#sound-output)), sent via `com.webos.service.apiadapter/audio/changeSoundOutput`
- **Transport:** `Play`, `Pause`, `PlayPause`, `Stop` (`ssap://media.controls/*`)
- **Navigation & remote keys (via pointer-input socket):** `DirectionUp`, `DirectionDown`, `DirectionLeft`, `DirectionRight`, `Select`, `Back`, `Home`, `Exit`, `Menu`, `Guide`, `Info`, `ChannelUp`, `ChannelDown`, `Red`, `Green`, `Yellow`, `Blue`, `0`–`9`, `Dash`, `Record`

When the TV is unreachable or turned off, non-power commands fail immediately with
a clear error rather than succeeding silently. Newer TVs with Quick Start+ keep
the network session open in standby, so the webOS plugin subscribes to the TV's
power state (`com.webos.service.tvpower/power/getPowerState`) and treats
`Active Standby`, `Suspend` and `Power Off` as off: commands fail with "off
(standby)" and `PowerOn` still sends Wake-on-LAN. Once the TV wakes or comes back on
the LAN, the plugin reconnects automatically using the stored `client-key`.

## Sound output
Melodious can switch the TV between its sound outputs: for example the TV
speakers for everyday viewing and a soundbar on HDMI ARC for movies. The TV
has no way to list the outputs it has, so Melodious only offers an output
after it has seen the TV use it. That way you never get a command for a
soundbar or headphones you don't have.

To add your sound outputs:
1. Turn the TV on. Melodious notes the output it is using now.
2. With the LG remote, switch to each other output you want once. On most
   LG TVs this is **Settings → Sound → Sound Out**. Melodious notes each one
   as the TV changes to it.
3. In Melodious Web or Desktop, open the TV under **Devices** and tap
   **Refresh inputs & apps**. Each output becomes a command, such as
   `SoundOutput TV Speaker`, `SoundOutput HDMI ARC`, `SoundOutput Optical`
   or `SoundOutput Bluetooth`. The TV's status line shows the output in use
   (for example `Sound: HDMI ARC`).
4. Use the commands like any other: as activity steps (for example, a Movie
   activity that ends its start sequence with `SoundOutput HDMI ARC`), on
   remote buttons, or on the TV's Touch screen.

Notes:
- **Do steps 2 and 3 in one go.** The webOS plugin keeps the outputs it has
  seen in memory, so a hub or plugin restart forgets the ones not yet added.
  Outputs already added as commands stay: a later Refresh only ever adds
  outputs, it never removes them.
- **Adding a new output later**, such as a new soundbar: switch to it once
  with the LG remote, then tap **Refresh inputs & apps** again.
- **Refresh needs Web or Desktop**, like adding the TV. Android uses the
  commands once they exist.
- If a sound output command goes quiet, the TV has switched to an output
  with nothing playing on it, such as HDMI ARC with the soundbar unplugged
  or off; the status line shows the new output. An output the TV doesn't
  have at all is refused and nothing changes. The engine doesn't wait for
  the TV's answer, so no error appears in the app.

## Native vs Home Assistant webOS bridge

Both paths coexist independently — you can run a native LG webOS TV and an
HA-bridged LG webOS TV on the same hub (with distinct names) without conflict.

| Capability | Hub-native (webOS plugin) | HA-bridged (`ha-melodious` + HA `webostv`) |
| --- | --- | --- |
| Requires Home Assistant | **No** (hub talks directly to TV on LAN) | Yes |
| Power On (WoL) & Power Off (`turnOff`) | Yes | Yes |
| Volume, Mute, HDMI 1–4, App launch, Transport | Yes | Yes |
| Sound output (TV speaker, HDMI ARC, optical, Bluetooth, …) | Yes, for outputs the TV has used | Yes (`webostv.select_sound_output`, typed by hand) |
| D-pad / Select / Back / Home / Exit | Yes (pointer-input socket) | Yes (`webostv.button`) |
| Live theater / ARC / CEC signal strip | Not in scope | Yes (via HA `WebOSObservations`) |
| Media artwork / now-playing | Not in scope | Via HA |

## Transport design (`wss://:3001` and `ws://:3000`)

Modern LG webOS TVs (webOS 6 / 2022+) require TLS WebSocket (`wss://<tv>:3001`
with a self-signed TV certificate) and reject or redirect plaintext port 3000.
Older LG webOS TVs (webOS 3–5) serve plaintext `ws://<tv>:3000`.

The plugin's worker links BearSSL 0.6 (already vendored for `codex_androidtv`) and
defaults to `auto` transport: it tries `wss://<tv>:3001` first (accepting the
TV's self-signed RSA or ECDSA certificate while authenticating with the paired
`client-key`), automatically falls back to `ws://<tv>:3000` if port 3001 refuses
or fails, and remembers whichever transport succeeded.

## How it works on the hub

LG webOS control is a first-party device plugin, `com.melodious.webos`
([PLUGINS.md](PLUGINS.md)). It replaced the `codex_webos` daemon: the same SSAP,
pointer-socket and Wake-on-LAN behaviour, now as a supervised worker.

```text
Harmony engine ──HTTP POST 127.0.0.1:8096/cmd──► plugin-service ──fd 3──► webOS worker ──wss:3001 / ws:3000──► LG TV
 (the record the 2.x writer made, unchanged)      (answers 200 at once)       │   └──pointer WebSocket──────► LG TV
                                                                              └─ system.wol / system.arp ──► plugin-service ──UDP WoL──► LAN
web/desktop app ──/api/webos/*──► codex_webui ──control socket RPC──► plugin-service ──► webOS worker
```

- **The worker** (`payload/source/webos_worker.c`, BearSSL 0.6, 197,240 bytes) runs as
  an unprivileged user in an empty chroot. It never opens a file or a raw
  socket: its TV list and pairing keys go through the hub's vault, and
  Wake-on-LAN and ARP lookups are requests the hub makes for it. Packaged as an
  `MPK1` (201,036 bytes of the 262,144-byte cap).
- **Port 8096** belongs to `plugin-service` while the plugin is installed. It
  answers the engine's `{"device","command"}` POST with `200 {"ok":true}` at once
  and hands the command to the worker, so a restarting worker never stalls the
  engine. It never takes the port from a legacy daemon that still holds it.
- **Storage:** the vault record `tvs.tsv` (mode `0600`) holds each TV's id,
  host, MAC, transport preference, name and `client-key`. Nothing else holds a key.
  The sound outputs a TV has used are kept in the worker's memory only; the
  `SoundOutput` commands made from them live in `DeviceList.json`.
- **Devices:** `codexactivity`'s `CommitWebOsDevices` is unchanged. It creates
  `Television` (`Transport = 64`) devices with
  `AutoDetectedDevice.Id = melodious-webos-<id>` and `{d}`, `{host}`, `{mac}`,
  `{keySlot}` tokens, never the `client-key`. Existing devices, activities and
  button maps keep working with no change.
- **`/api/webos/*`** keep their request and response shapes; each is one RPC on
  the plugin service's root-only control socket.
- **Android gap:** Adding, editing network host/MAC, and pairing native LG webOS
  TVs is currently Web/Desktop-only (same as Android TV). Once added, Android
  fully supports the TV in activities, remote/command screens, badges, and
  Device Settings.

### Upgrading from the `codex_webos` daemon (2.x)

When the hub has a 2.x store, plugin state, or a `melodious-webos-` device tag,
every update path fetches `com.melodious.webos` from the plugin repository and
installs it before retiring the old daemon. The hub copies
`/data/codex/webos/tvs.tsv` into the plugin's vault, starts the worker, and only
after the new software has started and answered does it stop and delete
`codex_webos` and `webos_service.sh`. A paired TV is **not** re-paired and is not
asked to accept anything: the worker reconnects with the stored key. A hub with
none of those signals gets no plugin, and an installed plugin is left alone.

- **Offline or refused conversion:** the update continues without the plugin.
  `codex_webos` and `webos_service.sh` stay in place and `init.sh` keeps the
  daemon starting, so the TV still answers. A later update, app upload or
  repository fetch finishes the conversion without re-pairing.
- **Flash:** only this conversion uses the legacy swap margin, the package size
  plus 128 KiB while both exist. Every user install keeps the 1,536 KiB floor.
  See [PLUGINS.md](PLUGINS.md#first-party-plugins-and-legacy-tv-conversion).
- **The 2.x store stays** at `/data/codex/webos/tvs.tsv`, untouched, as it was
  at the moment of the upgrade.
- **A TV paired after the upgrade lives only in the plugin.** If the plugin is
  later removed (Settings, Plugins), its state is deleted with it, every TV
  paired through it, the migrated ones included. Reinstalling re-migrates the
  2.x store, so only the TVs that were paired before the upgrade come back; any
  TV paired afterwards must be paired again. There is no write-back to the 2.x
  store.

## Limitations and out of scope

- Magic Remote cursor/pointer movement, voice search, TV toast notifications,
  media artwork/now-playing state, and broadcast channel tuning beyond
  `ChannelUp`/`ChannelDown`/digits are intentionally out of scope.
- Adding and pairing LG webOS TVs is Web/Desktop-only; Android controls existing
  paired devices.
- Wake-on-LAN requires the TV's MAC address and the TV's *Mobile TV On* setting
  enabled; some TVs disable Wi-Fi WoL in deep energy-saving standby (wired
  Ethernet or disabling Quick Start+ restrictions helps).

## Testing without a real TV

Build the worker for your host with BearSSL 0.6 and run the unit tests and the
behaviour suites against the mock TV. The worker needs the hub's supervisor, so
the suites use `tools/webos/worker_hub.py`, a stand-in that speaks the same
protocol, brokers the vault, ARP and Wake-on-LAN calls (nothing is sent on a
network), and returns the replies `/api/webos/*` returns:

```sh
sh tools/webos/wol_test.sh            # MAC, SSRF guard, PowerOn honesty, brokered WoL
sh tools/webos/webos_worker_test.sh   # builds the worker, runs the protocol spike and the full behaviour suite
sh tools/ci/run_suites.sh plugin-broker plugin-vault plugin-test-switch
```

The real MIPS worker, the real supervisor and the real `codex_webui`, together,
are exercised by `tools/hub-emu/webos-qa.mjs` (see `tools/hub-emu/README.md`).
