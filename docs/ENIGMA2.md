# Enigma2 receivers

The hub controls an Enigma2 set-top box (Dreambox, VU+ and others) directly
over your network — no Home Assistant in between. It is a first-party device
plugin (`com.melodious.enigma2`), installed with the hub update like the
webOS, Android TV and Fire TV plugins.

Nothing runs on the receiver. The box itself serves the OpenWebif web
interface, and the hub speaks to that: key presses go to
`/api/remotecontrol`, power to `/api/powerstate` (wake, standby, toggle,
deep standby, reboot and GUI restart), and mute to the volume endpoint.
Plain HTTP on port 80 is the usual case; HTTPS (port 443) works too, and
the receiver's self-signed certificate is accepted. If the receiver's web
interface asks for a login, the username and password are kept in the
hub's plugin vault — they never leave the hub except as Basic Auth to
that receiver.

## Setting it up

1. On the receiver, make sure **OpenWebif** is installed and running
   (it is under Plugins on most images) and note its network address —
   the receiver's IP address, or its hostname if it has one.
2. In the Melodious app, add an Enigma2 receiver device and enter the
   address, the port (80, or 443 with HTTPS), and the OpenWebif username
   and password if it has them. Leave the login blank if it does not ask.
3. **Test connection**: the hub reads the receiver's power state. If it
   answers, add the device with its full command set — power on/off and
   toggle, navigation and OK, menu, exit, back and home, the colour
   keys, channel up/down, volume and mute, the number keys, transport
   and recording keys, guide/info, TV/radio/list/favourites, and the
   rest of the receiver's remote.

A held button becomes a long press: the hub's hold-to-repeat sends the
key once with OpenWebif's `type=long` (the reference behaviour for a
press held about half a second), and the matching release sends nothing,
because OpenWebif has no key-up request — a press is one complete
request either way.

The plugin manifest allows 64 commands per device type, so the full key
set ships as two types for the same receiver: the receiver itself
(above) and an Enigma2 keyboard with the A–Z typing keys, space,
backspace, enter, shift and punctuation, for search boxes on the
receiver. The keyboard type takes the same connection settings.

## Power and deep standby

Power On wakes the receiver from standby and Power Off puts it in
standby; both are hidden behind the usual discrete power pair. In deep
standby the receiver's network interface is off, so nothing can reach
it — not even this plugin — until it is woken with its own remote. The
hub reports that plainly ("couldn't reach the receiver … may be in deep
standby") instead of guessing. A receiver in ordinary standby keeps its
network interface up and answers normally.

## Credits

The behaviour this follows — the OpenWebif keycode numbers, the long
press, the six power states, self-signed HTTPS and Basic Auth — is from
[@gomble's enigma2-remote](https://github.com/gomble/enigma2-remote)
Home Assistant integration (MIT licence). It was read only for those
protocol facts; the hub-side worker, packaging and app flows are new
code written for Melodious, and no code was copied from it.
