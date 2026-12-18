# Sonos

The hub controls a Sonos speaker directly over your network — no Home
Assistant in between, and nothing talks to Sonos cloud services. It is a
first-party device plugin (`com.melodious.sonos`), installed with the hub
update like the webOS, Android TV and Fire TV plugins.

Sonos speakers expose local UPnP control on port 1400: AVTransport for
play, pause, stop, next and previous; RenderingControl for volume and
mute; and the Favourites list (ContentDirectory `FV:2`) that the Sonos app
maintains. Discovery is SSDP (`ZonePlayer:1`). There is no pairing secret
and nothing to confirm on the speaker.

A Sonos already in a hub setup that came from Logitech keeps working
exactly as before on the stock engine's own path; this plugin is how
Melodious adds a *new* Sonos speaker, which the stock setup flow (in the
retired Logitech apps) used to do. The two never interfere: a device added
here is this plugin's, a device imported from a stock setup stays the
engine's.

## Setting it up

1. In the Melodious app, add a Sonos speaker. Either pick it up from
   the network search (SSDP), or type its IPv4 address (the Sonos app shows
   it under Settings → System → About My System; a static IP or DHCP
   reservation keeps it reachable).
2. The hub checks the address, learns the speaker's room name, model,
   group coordinator and Favourites, and creates the device with its full
   command set (Play, Pause, Stop, Next, Previous, Volume Up/Down, Mute,
   Line-In and TV inputs where the speaker has them), plus **one command
   per Sonos Favourite**.

No setting on the speaker needs changing. Grouping, queues and
music-service browsing are deliberately out of scope: the hub never joins,
leaves or changes groups, and never calls Sonos's cloud Control API. (When
a Favourite is a playlist or album, the worker uses the speaker's queue
internally to play it — the stock engine did the same — but no queue
commands are exposed.)

## Groups

If the speaker is grouped with others, transport commands (play, pause,
stop, next, previous, Favourites, Line-In, TV) go to the **group
coordinator**, which the worker finds by reading the topology
(`GetZoneGroupState`, read-only). Volume and mute act on the configured
speaker itself. Add one device per speaker you want on a remote; grouped
speakers share one transport.

## Power and holds

Sonos speakers have no power switch, so activities do not send power commands
to them. To start music with an activity, add **Play** or a **Favourite** as a
start step. A speaker that is asleep still answers on the network, so no wake
step is needed.

UPnP has no press/release pair. A tap sends one command; holding Volume
Up or Down repeats the relative-volume step (+3/−3) for as long as the
button is held, through the hub's normal repeat handling. Mute toggles:
the worker reads the current mute state and flips it.

## Limits worth knowing

- Line-In is offered on speakers that have one (Five, Play:5, Connect,
  Amp, Port and legacy ZonePlayers); TV input on soundbars (Arc, Beam,
  Playbar, Playbase, Ray, Amp). On a speaker without the input the command
  is refused with a plain explanation instead of failing silently. The
  command set is declared for every speaker so one definition covers all
  models.
- Favourites come from the list at add time. Add or rename a Favourite in
  the Sonos app, then use **Refresh favourites** on the device page to
  learn it. Playing a playlist Favourite replaces the speaker's current
  queue, as it does in the stock engine.
- Sonos's local UPnP API is undocumented and has changed before. If a
  Sonos update breaks something, commands fail with a plain error naming
  the speaker's reply code rather than hanging or failing silently.
- The commands are unauthenticated, like the hub itself: anything on your
  LAN that can reach the speaker can control it. Keep both on a trusted
  network.
- Stereo-pair satellites and bonded subwoofers are not separate devices:
  configure the primary speaker (for a home-theatre set, the soundbar).

## Credits

The hub side (UPnP/SOAP client, plugin worker, packaging) is new code
written for Melodious. Protocol facts — service paths and URNs, SOAP action
and argument names, UPnP error codes, the `FV:2` Favourites shape including
its nested reference metadata, the line-in and TV stream URIs, and the
soundbar model names — were read from SoCo (MIT), Home Assistant's Sonos
library, and from the stock engine's own Sonos plugin in this project's
firmware extracts. No code was taken from either.
