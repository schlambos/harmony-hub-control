# Denon, Marantz and HEOS

The hub controls a Denon or Marantz AV receiver — and HEOS players —
directly over your network, no Home Assistant in between. It is a
first-party device plugin (`com.melodious.denon`), installed with the hub
update like the webOS, Android TV and Fire TV plugins. One plugin, two
device kinds: receivers (telnet line protocol) and HEOS players (the
HEOS CLI).

A HEOS device imported from a stock Logitech setup keeps working exactly
as before on the stock engine's own path — but that support came as a
Logitech download that new hubs can no longer fetch, which is what this
plugin replaces. The two never interfere: a device added here is this
plugin's, a device imported from a stock setup stays the engine's.

## Setting up a receiver

1. On the receiver, set **Network Control** (called **IP Control** on
   some models) to **Always On**: Setup → Network → Network Control.
   Without it the receiver's network card sleeps in standby and nothing
   — this plugin included — can turn it on from standby. The add flow
   says this too, and errors name it when the receiver can't be reached.
2. In the Melodious app, add a Denon / Marantz receiver. Either pick it
   up from the network search, or type its IPv4 address (a static IP or
   DHCP reservation keeps it reachable).
3. The hub checks the address, reads the receiver's own input list —
   including your renamed inputs — and creates the device with discrete
   Power On/Off, one command per input under those names, volume and
   mute (on and off separately), the sound modes, and Zone 2 and Zone 3
   power, volume and mute.

The receiver protocol is the long-lived line protocol on TCP port 23:
`PWON`/`PWSTANDBY`, `SI<input>`, `MV` volume, `MUON`/`MUOFF`, `MS` sound
modes, `Z2`/`Z3` zones. The worker opens a short connection per command,
sends, reads the receiver's confirmation lines back into its state, and
disconnects — many receivers allow only one telnet client at a time, and
the hub only needs the answer, not a held session. (The reference
library keeps a persistent session for its live event stream; the hub
polls state on demand instead.) Renamed and hidden inputs are read over
HTTP from the receiver's own `/goform/` pages at add time, the same
fallback the reference uses.

## Setting up a HEOS player

1. In the Melodious app, add a HEOS player, or type its IPv4 address. To
   use favourites, sign the player in to HEOS in the HEOS app first —
   the hub lists its favourites only then, and says so plainly if it
   can't.
2. The hub finds the player on TCP port 1255, reads its favourites, and
   creates the device with Play, Pause, Play/Pause, Stop, Next,
   Previous, volume, mute, one command per preset (1–6) and **one
   command per favourite**. Presets are also its inputs, so an activity
   can pick a preset the way it picks an input.

A HEOS player has no discrete power on the wire: Play wakes it, and Stop
is what an activity sends at the end. If a favourite list changes, use
**Refresh favourites** on the device page to learn it.

## Holds

The protocols have no key-down/key-up pair: each volume step is one
command. A held Volume Up/Down therefore repeats one step at a time
while the button is held, and stops at once on release or when the
hub's lease ends — a receiver volume is never left running away.

Limits worth knowing:

- Zone 2/3 commands are declared on every receiver; on a single-zone
  model the receiver simply ignores them.
- Sound modes are the long-standing `MS` set (Direct, Pure Direct,
  Stereo, Movie, Music, Game). Exotic modes a given receiver offers
  beyond these are not exposed.
- The receiver controls have no authentication, like the hub itself:
  anything on your LAN that can reach the receiver can send it commands.
  Keep both on a trusted network.
- If Power On can't reach the receiver and its MAC address is known,
  the hub sends Wake-on-LAN first and tries again — with Network
  Control set to Always On the telnet connection normally just works.

## Credits

The hub side (telnet and HEOS CLI clients, plugin worker, packaging) is
new code written for Melodious from the public Denon/Marantz AVR control
protocol documents and the public HEOS CLI specification. Home
Assistant's `denonavr` library (MIT) — the reference Denon client — was
read for protocol facts only (ports, `/goform/` paths, command and key
names, the SSDP targets); no code was taken from it.
