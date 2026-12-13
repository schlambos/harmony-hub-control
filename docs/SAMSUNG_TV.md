# Network TVs: Samsung Tizen TV (Hub-Native)

Melodious can control a Samsung Tizen TV directly over your LAN — no Samsung
account, no SmartThings cloud, and **nothing installed on the TV**. The hub
speaks the TV's own local protocols: the WebSocket remote (`wss://<tv>:8002`,
falling back to `ws://<tv>:8001` on TVs without a secure socket) for remote
keys, Samsung Consumer IP Control (`https://<tv>:1516`, or `:1515` on 2019
Tizen 5.0 TVs) for discrete power, direct input selection and volume, and
Wake-on-LAN for Power On. A Samsung TV is a first-party device plugin
(`com.melodious.samsung`), so it works in activities, on physical remotes, on
Touch screens, and in the Web, Desktop, and Android apps.

Protocol behaviour (ports, method names, key names, pairing, error codes)
follows the reference integration
[molhamalnasr/samsung-tizen-local](https://github.com/molhamalnasr/samsung-tizen-local)
(MIT), credited here as the reference; the hub-side worker
(`payload/source/samsung_worker.c`) is new C written from those protocol
facts. The reference's optional on-TV agent, app telemetry, app killing,
Q-Series soundbar support and SmartThings/cloud features are out of scope.

Nothing leaves your LAN, and the cloud blocker stays on.

## Requirements

- A Samsung Tizen TV on the same LAN as the hub.
- **Fixed IPv4 address** (DHCP reservation on your router) so the hub always
  finds the TV.
- On the TV (menu names vary slightly by Tizen version):
  - **IP Remote: On** (Settings → General → External Device Manager → IP Remote)
  - **Power On with Mobile: On** (Settings → General → Network → Power On with
    Mobile) — required for Wake-on-LAN and for network access in standby.
  - **Access Notification: First Time Only** (Settings → General → External
    Device Manager → Access Notification) so pairing prompts appear.
- **For reliable wake: wired Ethernet.** Wake-on-LAN over Wi-Fi depends on the
  TV keeping its network stack alive in standby, which many models only do
  intermittently. Ethernet is strongly recommended for Power On from standby.

## Add and pair a Samsung TV

Device creation and pairing live in the **Web and Desktop apps** (the Android
app controls Samsung TVs in activities and shows their state once added).

1. Power the Samsung TV **on** (it must be awake to accept pairing prompts).
2. In Melodious Web or Desktop, open **Devices → + → Samsung Tizen TV on the
   network** and work through the checklist of TV settings above.
3. Enter the **TV name** and its **IPv4 address**. The MAC address is optional:
   the hub learns it from the TV during pairing.
4. Tap **Pair with TV**. The hub pairs in two steps, each showing an **Allow**
   prompt on the TV:
   - **IP Control** (`:1516`, or `:1515` on 2019 models — the hub detects the
     port from the TV's model year, then tries the other). This unlocks
     discrete Power On/Off, a direct command per HDMI input and the tuner,
     and exact volume/mute state. If the TV has no IP Control, pairing
     continues without it (or tap **Continue without IP Control**).
   - **Remote** (`wss://:8002`, falling back to `ws://:8001`): the keypad.
   - Choose **Deny** and that step fails cleanly; nothing is stored for it.
5. Tap **Add Samsung TV**. The device is created with its full command set
   (below); pairing tokens stay in the hub's plugin vault (mode `0600`) and
   are never logged or returned by the API — only `paired`/`ipPaired` flags.

Each protocol keeps **one** active token per TV: pairing another controller
(another app or hub) replaces the hub's token, which then shows as a
"rejected pairing" error until you pair again from Edit details.

## Supported commands

- **Power:** Power On (Wake-on-LAN; IP Control power-on when no MAC is known),
  Power Off (discrete via IP Control, otherwise the power key), Power Toggle.
- **Inputs:** Input HDMI 1–4 and Input TV (tuner) — direct commands via IP
  Control where the TV supports it, falling back to the HDMI/TV remote keys.
  These are the commands Harmony activities select inputs with.
- **Volume:** Volume Up/Down (IP Control steps, else `KEY_VOLUP`/`KEY_VOLDOWN`),
  Mute (toggle read from IP Control, else `KEY_MUTE`). Exact volume and mute
  state are read back where IP Control is available.
- **Remote keys:** numbers 0–9 and Dash, Direction Up/Down/Left/Right, Select,
  Back, Home, Menu, Exit, Info, Guide, Source, Tools, Channel Up/Down,
  Channel List, Previous Channel, colour keys (Red/Green/Yellow/Blue), and
  media keys (Play, Pause, Play/Pause, Stop, Fast Forward, Rewind, Record).

A press is one click. The stock engine's hold-to-repeat sends repeated
clicks; an app hold sends one Press and a Release when the button is let go
(the hub synthesises the release if the app disappears).

## What needs IP Control

IP Control is built into Samsung TVs from Tizen 5.0 (2019, port `:1515`) and
Tizen 5.5+ (2020+, port `:1516`). On TVs without it (including pre-2019 sets),
pairing still succeeds over the WebSocket remote: every command works as a
remote key, except that inputs use the HDMI/TV keys instead of direct
selection, volume has no exact readback, and Power Off uses the power key.
Power On still needs Wake-on-LAN (MAC address) either way.

One known gap: some 2019 Tizen 5.0 TVs offer IP Control only with a weak
Diffie–Hellman TLS handshake that this hub's TLS stack (BearSSL) cannot
complete. Those TVs pair over the remote only, as above.

## Limitations and out of scope

- No apps list, app launching/telemetry or force-killing apps — that needs the
  reference's on-TV agent, which is out of scope by decision (D24).
- No Q-Series soundbars, no SmartThings or any cloud control.
- Wake-on-LAN needs the TV's network stack in standby ("Power On with
  Mobile"); a fully cold TV cannot be woken over the network.
- Commands are sent fire-and-forget to the TV as the engine sends them;
  unreachable TVs fail with a clear error rather than pretending success, and
  a command sent right after Power On is held until the TV is back.

## Testing without a real TV

`tools/samsung/samsung_worker_test.sh` builds the worker for the host and
runs it against a fake Samsung TV (`tools/samsung/fake_samsung_tv.py`):
pairing of both protocols, token reuse and revocation, keys including a
hold, each HDMI input, volume/mute, WoL power-on with held commands, and the
unsupported-method and timeout fallbacks. No hub or TV hardware is involved.
