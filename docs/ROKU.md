# Roku

The hub controls a Roku player (stick or box) or a Roku TV (TCL, Hisense,
Sharp, RCA and others) directly over your network — no Home Assistant in
between. It is a first-party device plugin (`com.melodious.roku`), installed
with the hub update like the webOS and Android TV plugins.

Roku's control protocol is ECP (External Control Protocol): plain HTTP on
port 8060. Keys go to `/keypress/<key>` (with `/keydown` and `/keyup` for
held keys), apps launch with `/launch/<appId>`, and the device answers
`/query/device-info`, `/query/apps` and `/query/active-app`. Nothing goes
to Roku's servers, and there is no pairing secret to enter anywhere.

A Roku already in a hub setup that came from Logitech keeps working exactly
as before on the stock engine's own path; this plugin is how Melodious adds
a *new* Roku, which the stock setup flow (in the retired Logitech apps)
used to do. The two never interfere: a device added here is this plugin's,
a device imported from a stock setup stays the engine's.

## Setting it up

1. On the Roku, turn on **Settings → System → Advanced system settings →
   Control by mobile apps**. Roku OS 14.1 and later reject remote keys
   while it is off — the Roku still answers questions, so the hub can find
   it, but every key is refused. The hub says so plainly if a key is
   rejected.
2. In the Melodious app, add a Roku device. Either pick it up from the
   network search (SSDP, `roku:ecp`), or type its IPv4 address (Settings →
   Network shows it; a static IP or DHCP reservation keeps it reachable).
3. The hub checks the address, learns the installed apps, and creates the
   device with its full command set (navigation, Select, Back, Home, Info,
   the media keys, Search, Instant Replay, and on Roku TVs also volume,
   mute, discrete Power On/Off and the Tuner/HDMI/AV inputs), plus **one
   command per installed app** — launching an app directly beats anything
   IR could do.

## Holds

Keys with a protocol press/release pair (navigation, Select, volume,
channel, forward/rewind) use ECP's `/keydown` and `/keyup`, so holding a
button down on the remote really holds the key on the Roku. A tap sends one
`/keypress`. If a held key's release is ever lost, the hub's lease ends it,
so a Roku is never left with a key stuck down.

## Power

Roku TVs take discrete `PowerOn`/`PowerOff` keys. A player (stick or box)
has no power key of its own: Power Off puts it to sleep and any key press —
including Power On — wakes it. When a Roku TV is fully off and does not
answer at all, Power On sends Wake-on-LAN first if the device's MAC address
is known (the hub usually learns it from the Roku itself when adding it;
you can also set it in the device's details).

Limits worth knowing:

- Volume, mute and the input keys work on Roku TVs. On a player they are
  accepted by the device but do nothing, because a stick has no volume or
  inputs of its own; the commands are declared anyway so one device
  definition covers both.
- `Find Remote` only works when the Roku has a remote that supports it.
- App commands come from the app list at add time. Install a new app on the
  Roku, then use **Refresh apps** on the device page to learn it.
- The Roku must be on the hub's network. ECP has no authentication, so
  anything on your LAN that can reach the Roku can send it keys — the same
  posture as the hub itself. Keep both on a trusted network.

## Credits

The hub side (ECP client, plugin worker, packaging) is new code written for
Melodious from Roku's public [External Control Protocol
documentation](https://developer.roku.com/docs/developer-program/dev-tools/external-control-api.md).
Home Assistant's `rokuecp` library (MIT) — the reference Roku client — was
read for protocol facts only (key names, endpoints, `power-mode` values);
no code was taken from it. ECP itself has been stable for over a decade.
