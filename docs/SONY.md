# Sony Bravia TV

The hub controls a Sony Bravia TV directly over your network — no Home
Assistant in between. It is a first-party device plugin
(`com.melodious.sony`), installed with the hub update like the webOS,
Android TV and Fire TV plugins.

Bravia's control protocol is Sony's ScalarWebAPI on port 80: JSON-RPC
calls to `/sony/system`, `/sony/avContent` and `/sony/audio` give
discrete power, discrete inputs, volume and mute, and a SOAP endpoint
(`/sony/ircc`) sends remote buttons. Every call carries the pre-shared
key you set on the TV in the `X-Auth-PSK` header. Nothing goes to Sony's
servers.

A Sony TV already in a hub setup that came from Logitech keeps working
as it did; this plugin is how Melodious adds a *new* Bravia. The two
never interfere: a device added here is this plugin's, a device imported
from a stock setup stays the engine's.

## Setting it up

1. On the TV, under **Settings → Network → IP control**, set
   Authentication to **Normal and Pre-Shared Key** and enter a
   pre-shared key of your choosing. Also turn on **Remote start** in the
   network settings, so the hub can wake the TV from standby.
2. In the Melodious app, add a Sony Bravia TV. Either pick it up from
   the network search (SSDP), or type its IPv4 address (a static IP or
   DHCP reservation keeps it reachable). Enter the same pre-shared key.
3. The hub checks the key against the TV, learns the TV's own button
   codes and input list, and creates the device with its full command
   set: discrete Power On/Off, Volume Up/Down and Mute, one input
   command per HDMI port and the tuner (named from the TV's own input
   list where it provides names), numbers, directions, Guide, media
   keys, colour buttons and the rest of the remote.

Older Bravias that pair with a PIN shown on screen are not supported by
this plugin: the pre-shared-key mode covers 2019-and-later models, and
the PIN mode needs a session the hub does not keep. If your TV only
offers PIN pairing, keep using it over IR.

## Buttons and holds

Buttons are the IRCC codes the TV itself reports. A Bravia reports well
over a hundred names including aliases (the same code under several
names) and demo/partner-app entries; the hub declares the useful,
deduped set (63 commands, the most a device may carry) and resolves
each one to the code your TV reported. If a declared button is one your
TV did not report, the hub says so plainly instead of guessing.

IRCC has no press-and-release of its own — each send is one momentary
button press, like a tap on the physical remote. Holding a button down
therefore repeats the press: direction keys, channel and volume are
declared for the hub's hold-to-repeat handling, and a release simply
stops the repeats, so a key is never left stuck. (The app's
press/hold/release gestures behave the same way: press and hold each
send one press, release sends nothing.)

## Power and inputs

Power On works from standby two ways at once: the hub sends a
Wake-on-LAN packet to the TV's MAC address (learned from the TV when
added, editable in the device settings), then asks the TV over the
network to turn on, falling back to its WakeUp button code. That needs
**Remote start** on — with it off and the TV fully powered down, no
network command can reach it and the hub says so.

Inputs switch with the discrete `setPlayContent` call using the exact
URIs from the TV's own `getCurrentExternalInputsStatus` list, so
HDMI 1–4 and the tuner land directly instead of cycling. Input names
shown on the device page come from that same list (including labels you
renamed on the TV). After changing inputs or renaming them on the TV,
use **Refresh buttons and inputs** on the device page to relearn them.

Limits worth knowing:

- The pre-shared key is stored only in the plugin worker's vault (the
  hub's 0600 credential store). It is never shown in the app again —
  the device page says only that a key is configured. Changing the key
  on the TV means re-checking the address with the new key.
- The TV must be on the hub's network. The API is plain HTTP protected
  only by that key, so keep the TV on a trusted LAN, like the hub
  itself.
- Some sets report no tuner entry in their external-input list; for
  those, the tuner command falls back to the TV's own TV-input button
  code.

## Credits

The hub side (ScalarWebAPI/IRCC client, plugin worker, packaging) is
new code written for Melodious from Sony's public Bravia control
documentation. Home Assistant's `braviatv` integration and its
`pybravia` library (MIT) — the reference Bravia client — were read for
protocol facts only (endpoints, method and key names, `X-Auth-PSK` and
error strings such as "not power-on"); no code was taken from them.
