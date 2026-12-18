# Xbox

The hub can turn an Xbox One or Xbox Series console on over your network and
tell whether it is awake. It is a first-party device plugin
(`com.melodious.xbox`), installed with the hub update like the webOS and
Android TV plugins. Everything else stays on IR, which every Xbox still
accepts — the Series has an IR receiver beside the bind button.

This is deliberately a small plugin: wake and status only, on the home
network only. There is no encrypted SmartGlass channel in it, and it never
contacts Microsoft or Xbox Live. Turning an Xbox **off** over the network is
not available (on Series consoles that only works through Xbox Live), so the
plugin says so plainly instead of pretending.

## Setting it up

1. Turn the Xbox on, and set its power mode to **Sleep**: Settings →
   General → Power options. Older consoles call this mode **Instant-on**.
   In any other mode the console cannot be turned on over the network.
2. In the Melodious app, add an Xbox device. Pick the console from the list
   the hub found, or type its IPv4 address (Settings → General → Network
   settings shows it).
3. The hub asks the awake console who it is and remembers its Live ID. That
   is the whole pairing — there is nothing to confirm on the console and no
   code to type.
4. Name it and add it, then put it in your activities like any other device.

## Using it with activities

Use this network device for **Power On**, and add the Xbox from the device
catalog as well for everything else (including turning off). Activities ask
this device for power-on only; because it reports awake/asleep status, an
activity does not send Power On to a console that is already on.

## How it works

Over UDP port 5050, in plain text:

- **Discovery** finds awake consoles and gives their name and Live ID (the
  Live ID is read from the console's certificate in the discovery reply and
  kept in the hub's plugin vault).
- **Power On** sends the power-on packet carrying the Live ID to the
  broadcast and multicast addresses and to the console itself, several times,
  as the reference SmartGlass clients do. A console in Sleep/Instant-on
  standby wakes up.
- **Status** is awake or asleep: an awake console answers discovery, a
  sleeping one does not, so its absence means asleep.

Limits worth knowing:

- The console must be in **Sleep** (Instant-on) power mode to accept network
  power-on; in Energy-saving mode it is fully off and unreachable.
- It must be **on** when you add it — a sleeping console cannot answer
  discovery, so the hub cannot learn its Live ID until it is awake.
- **Power Off over the network is unavailable.** Use the IR Xbox device.
- The packets are unauthenticated, like the console's own SmartGlass
  discovery: anything on your LAN that can send UDP to the console could wake
  it. Keep consoles and hub on a trusted network, as you would a hub.

## Credits

Packet formats (discovery and power-on over UDP 5050) follow the public
Xbox SmartGlass documentation (openxbox.org) and the reference project
[`xbox-smartglass-core`](https://github.com/OpenXbox/xbox-smartglass-core-python)
(MIT), used for protocol facts only. The hub worker is new code written for
Melodious; no third-party code is included.
