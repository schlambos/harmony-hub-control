# Amazon Fire TV

The hub controls a Fire TV (including Fire TV sticks and Fire TV Edition
televisions) directly over your network — no Home Assistant in between. It is
a first-party device plugin (`com.melodious.firetv`), installed with the hub
update like the webOS and Android TV plugins.

Fire OS has no usable remote API: there is no Android TV Remote protocol and
no Amazon network remote. The one door it leaves open is ADB debugging. So the
plugin connects to the TV over ADB (port 5555) with a key the hub generates
once, pushes a tiny on-device helper program to the TV, and sends keys to that
helper. A key then takes about 15 ms, where `adb shell input keyevent` costs
about a second per key.

## Setting it up

1. On the Fire TV, open **Settings → My Fire TV → Developer Options** and turn
   on **ADB debugging**.
2. In the Melodious app, add a Fire TV device and enter the TV's IP address
   (Settings → My Fire TV → About → Network shows it), or pick it up from the
   list of your paired TVs.
3. The hub connects and the TV shows **“Allow USB debugging?”** — accept the
   prompt on the TV. That is the only prompt; the hub's key is remembered by
   the TV from then on.
4. The plugin pushes the helper, starts it, checks it answers, and creates the
   device with its full command set (navigation, OK, Back, Home, Menu,
   Settings, volume, mute, media keys, channel keys, Search, input keys and
   power).

The helper runs as the ADB shell user on the TV (started with `app_process`).
Nothing on the TV can auto-start it — which is why the hub restarts it over
ADB whenever it stops answering, at most once a minute per TV.

## If the TV reboots

ADB debugging survives a reboot, and so does the helper file on the TV, but
the helper process does not. The next key press notices the helper isn't
answering, restarts it over ADB (after checking the file on the TV still
matches the hub's copy), and sends the key. You don't need to do anything;
the first press after a reboot may just take a moment longer.

## Power

Power On sends the TV's power key; Power Off sends its sleep key. The plugin
asks the helper whether the TV is awake (`STATE`) for live power state.

Limits worth knowing:

- A Fire TV in deep sleep with its network off cannot be reached at all until
  it wakes — the hub can send Wake-on-LAN first when the TV's MAC address is
  saved in the device settings, but many Fire TVs ignore it in deep sleep.
  Waking such a TV still takes the TV's own remote.
- The helper listens on TCP port 16999 without authentication, so anything on
  your LAN that can reach the TV can send it keys. That is the upstream
  helper's design; keep the TV on a trusted network, as you would a hub.
- Only tested against Fire OS as shipped on Fire TV Omni models so far. Other
  Fire TV models use the same ADB + `app_process` path, but behaviour may vary.

## Credits

The on-device helper (`InjectServer.java` / `inject.jar`) and the whole
approach are from [@mohnen's ha-firetv-rest-remote](https://github.com/mohnen/ha-firetv-rest-remote)
(MIT licence, © 2026 Markus Mohnen; see
[`third_party/firetv-inject/`](../third_party/firetv-inject/README.md)).
Its author kindly permitted the reuse and offered to review the plugin. The
hub side (ADB client, plugin worker, packaging) is new code written for
Melodious; the Home Assistant integration itself is not ported.
