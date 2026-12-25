# Remote images: activity icons and favorite logos

A Harmony remote with a screen shows an icon next to each activity and a logo
next to each favorite channel. Logitech kept these images in its cloud, and
the remote fetched them through the hub. With the cloud blocked, those
fetches go nowhere and the remote shows blank tiles. Melodious keeps the
images on the hub instead, the same way it keeps
[remote backgrounds](REMOTE_BACKGROUNDS.md).

## Change an activity's icon

1. **Activities → Advanced editor**, then pick the activity.
2. Under **Icon on the remote**, either:
   - choose a symbol and a tile color, then **Use this symbol**; or
   - **Upload image…** and pick any image your browser can open. The
     middle square of it is used.
3. **Save** the activity. Each screen remote shows the new icon after its
   next sync: picking it up is usually enough. If one doesn't, choose
   **Sync remote** on it.

**Remove icon** clears it (save afterwards). The browser draws and scales the
icon, so the hub only receives a 70x70 PNG and its 38x38 thumbnail.

An icon that shows **Not on the hub** was kept by Logitech. Sync it from
Logitech (below), or choose a new one. If the editor says the hub's software
is older than the editor, update the hub first: setting icons needs it.

The Melodious apps show the same icon in their activity lists, and fall back
to a symbol for the activity's kind when it has none or the hub doesn't hold
it.

## Edit favorite channels

A screen remote lists favorite channels in an activity that has a device for
changing channels, or one whose channels come from an IP device (Roku, Sonos,
HEOS), when that activity is its device's tuning default (below). Each
favorite has a channel number, a name and a logo; choosing one sends the
number to that device.

1. On **Activities**, open the activity's **⋮** menu and choose **Favorite
   channels** (the running activity's card has a star button for it). An
   activity with no such role has no such entry, as it has no favorites on
   the remote.
2. **Add a favorite**, or choose one to edit its name, channel number and
   logo. The arrows reorder the list; the bin deletes a favorite.
3. **Upload logo…** takes any image your browser can open. It is scaled to
   fit a 54x54 square, nothing is cropped, and transparent parts stay
   transparent. **Remove logo** leaves the favorite without one.
4. **Save to hub**. Each screen remote shows the list after its next sync.

The Android app has the same editor: **Activities → ⋮ → Favorite channels**
(the running activity's card has it in its own ⋮ menu).

- **Where the remote shows them.** Stock remote code builds a favorites
  grid for every activity that is its device's tuning default
  (`IsTuningDefault`) and has a role for the device doing the tuning:
  `ChannelChangingActivityRole`, `ControlsRokuActivityRole`,
  `ControlsSonosActivityRole` or `ControlsSpeakerActivityRole`, keyed by
  activity id (`appscommon/favoritesmanager.lua`, `updateInfoFromActivity`
  and `populateList`, in the Touch/Ultimate remote software). There can be
  several: a PVR activity and a Roku activity can both be defaults, one per
  device. An activity without `IsTuningDefault` gets none, whatever its
  role. So Roku and Sonos activities have favorites too, even though they
  have no channel-changing role. Only one grid is on screen at a time: the
  running activity's when that activity is one of these, otherwise a
  Watch TV activity's (`getFirstActivityId`). The editor offers the menu
  in the same role activities, and its hint says whether this one is its
  device's default and so whether the remote shows these there. (On an
  Elite, @HGBaum (#310) saw the grid follow the one activity he had
  flagged; the Elite's hops skin shares this same favorites manager, so
  stock code has no Elite-only one-grid limit.)
- **The list belongs to the device, not the activity.** Tuning-default
  activities that tune the same device show the same favorites; the page
  names the other activities on that device.
- **Which resource.** The device's `ContentProfileKey` names the resource,
  not its id: `CD_<ContentProfileKey>` (`favoritesmanager.lua:172-200,
  417-433`; the hub resolves the same key in
  `harmonywebservices/proxy/sync.lua:1733-1742` and
  `getResourceName`, `sync.lua:1145`). A device whose key is another
  device's id keeps its favorites there, so the editor follows the key.
- **Which service, and what is shown.** The remote takes the service id
  from `ContentUser.preferences[<ContentProfileKey>]` (the first one, not
  the first service in `CD_`) and then reads, in order:
  `ContentUser.preferences[key][service].stations` as the list
  (`favoritesmanager.lua:355-389`). For provider-lineup favourites,
  `CS_<service>.channels` supplies chosen stations and their fallback numbers
  and names; `CD_<key>.services[service].dialPositions` holds sparse overrides
  for number, name, image, action and the `added` flag
  (`favoritesmanager.lua:435-458`, `appscommon/harmony.lua:1800-1835`). An
  override wins for the fields it contains; a missing number or name uses the
  lineup value. A dial position absent from `stations` is not shown. `added` is
  not a display filter: it only says a channel was added by hand (or, for Roku,
  came from the Roku rather than a provider lineup), and affects where its
  name and image come from. Roku favorites are the `RokuApps` service; its
  `dialPositions` are the apps the hub's Roku plugin read from the player
  (`harmonyengine/plugins/roku.lua:380-410`).
- **Logos are only uploaded.** There are no built-in symbols for channels.
  Logos Logitech's app set up stay as they are until you replace them, and
  can be synced from Logitech (below).
- **Roku pictures come from the Roku.** A Roku favorite's tile picture is
  the app's own icon, which the stick itself serves; Logitech never held
  these, so syncing them from Logitech could only fail. The hub lists each
  Roku app's icon at the stick's own address (the address the hub already
  knows for that Roku from its usual device scan), and the desktop app
  fetches it from the stick and stores it on the hub under the name the
  favorite asks for. A Roku favorite with no picture recorded yet is stored
  as `ci_roku<app id>` and gets that name recorded on it, so the remote
  asks for it from then on. If the hub has not seen the Roku since it
  started (it was off), turn the Roku on once and let the hub find it,
  then sync again. A Roku icon that isn't a PNG (sticks also serve JPEG
  and WebP icons) is changed to a PNG by the desktop app; when it cannot,
  the sync says so for that favorite instead of storing anything.
- **How a Roku list is edited.** The stock remote edits which apps
  (or Sonos/HEOS favorites) are shown and their order, in
  `ContentUser.preferences[deviceId][service].stations`; it does not
  remove them from `CD_<key>.services[service].dialPositions`, which the
  next sync from the device rebuilds
  (`juniper/favoritechannel.lua`, `removeIPDevFavoriteChannel`;
  `setup/apihandler/content.lua:88-106`). Melodious edits the same way:
  reorder, hide/show, rename and give logos to entries, while the app
  records the device reported are kept. Names and logos travel with the
  dial-position entry.
- **Where the editor still can't edit.** A first list is refused, with the
  reason, when another device uses the same channel list or when the hub has
  favorites for the device that it can't read. A list whose service
  is not named in `ContentUser` has nothing the remote shows yet: the
  editor says that instead of showing a list the remote does not use.

## Action tiles

An action tile is a favorite that runs a device command instead of tuning:
a tile in the TV favorites grid, with its own picture, that switches on a
light or starts a Home Assistant script. The idea, the hub hook and the
first test on a Harmony Elite are @HGBaum's (#310).

1. In **Favorite channels**, choose **Add action tile**.
2. Give it a name and a picture (**Upload picture…**), then pick a device
   and one of its commands.
3. **Done**, then **Save to hub**.

- **Its number is chosen for you.** The remote only ever sends a favorite's
  number, so a tile gets one no channel uses: the lowest from 900 up that
  no favorite in the list has. A tile and another favorite can't share a
  number.
- **What happens on the remote:** it sends the tile's number as a channel
  change, as for any favorite. The hub sees that this favorite is a tile,
  sends the command as one press and release, and leaves the tuner alone.
- **If the command can't be run** (its device or command is gone, or the
  hub hits an error), the hub tunes to the number instead, as it would
  without Melodious. With a number from 900 up, that usually does nothing.
- **Any device and command works**, not only Home Assistant ones.
- A hub with older software has no **Add action tile**; update the hub.
- Tiles are in a backup with the rest of the favorites.

Not yet tried on a real remote by the project: the hook is the one @HGBaum
tested on his Elite, and here the action is stored in the favorite itself,
which the remote also reads.

## Sync user images from Logitech

Activities and favorites set up with Logitech's app point at images in
Logitech's cloud: activity icons and favorite channel logos. Melodious calls
them user images. The hub can't reach Logitech, so the Melodious desktop app
syncs them for it:

1. Update the hub's software to this version (it receives and serves the
   images).
2. In the **desktop** app, open **Settings** (from the top menu bar, not side bar :: Melodious/Settings on Mac; File/Settings on Windows). Under **Logitech account**, the
   **User images** row shows **Missing: N of M**, or **Fully synced**.
3. Choose **Sync user images from Logitech**.
4. Pick up each screen remote. Its next sync fetches the images. A remote
   that doesn't show them needs **Sync remote** once.

- **The hub stays offline.** The desktop app downloads each image from
  Logitech and sends it to the hub over your network. The hub needs no
  internet access.
- **No Logitech sign-in.** Logitech serves these images as plain files.
- **What is synced.** The list comes from the hub: every activity icon
  with its thumbnail, and every favorite's logo, for every device. Each
  image is stored under the name the remote already asks for. Nothing in
  the activities or favorites changes.
- **What isn't.** The app only downloads Logitech activity icons
  (`https://*.myharmony.com/Activity/<name>.png`) and channel logos (from
  the logo address in the hub's discovery data), plus Roku app icons from
  the Roku itself (`http://<that Roku's address>:8060/query/icon/<app id>`,
  only at the address the hub listed for that Roku).
- **Images that are gone.** An image Logitech no longer has is reported
  and skipped; the rest are still synced. Give such an activity a new icon
  in the editor. A Roku icon that can't be fetched (the stick is off, the
  app was removed from the stick, or the stick refuses network control) is
  reported with the favorite's name and the reason, and the rest are still
  synced.
- **Right after a hub restart** the row can stay on "Checking…" for up to
  two minutes, until the hub has finished starting. Normally it takes under
  a second.
- **Once is enough.** Images stay on the hub. Sync again only after adding
  activities or favorites that use Logitech images.
- The activity editor shows how many user images are missing and points
  here; in a plain browser it points to the desktop app, because only the
  app can reach Logitech.

## Adding a second screen remote

With [two-screen mode](TWO_SCREEN_REMOTES.md) on, a second screen remote
takes the hub's setup, but its images have to come from somewhere. The
first remote may still show icons and logos it cached while Logitech's
cloud was reachable; a newly paired remote has none, and with the cloud
blocked it shows blank tiles.

Remotes never copy anything from each other. Each one fetches the images
from the hub, so once they are on the hub every screen remote gets them:

1. Turn two-screen on and pair the second remote.
2. In the desktop app, **Settings**, then **Sync user images from
   Logitech** (once; skip it when the row already says **Fully synced**).
3. Sync the new remote (pick it up, or **Sync remote**). It shows the same
   activity icons and favorite logos as the first one.

Icons set in the activity editor are on the hub already, so they need no
step 2.

## How it works

- **What the remote asks for.**
  - Activity icons: `<BaseImageUri>Activity/<name>.png` and
    `<name>_small.png`, where `Activity/<name>.png` is the activity's
    `ImageKey`.
  - Favorite logos: `content-image://1.0/image/<uuid>.png;maxX=..;maxY=..`,
    where `<uuid>.png` is the `image` of a `dialPositions` entry in the
    favorites resource of the device (`CD_<deviceId>`).
- **Where the hub keeps them.** In its resource store, the same place as
  remote backgrounds:
  - an activity icon as `<name>.png` and `<name>_small.png`;
  - a logo as `ci_<uuid>.png`. One logo answers every size the remote asks
    for.
- **Answering the remote.** `netservicestarter.lua` answers these fetches
  with the stored image, the way the stock image handler does (the PNG as
  the reply's binary payload). An image the hub doesn't hold stays blocked,
  as before.
- **Which images are needed.** The hub works the list out from its own
  data: every activity's `ImageKey` and every favorite in a `CD_*` resource.
  No remote has to sync first, and a remote added later gets the same
  images. A `RokuApps` favorite is listed with its stick's icon address
  instead of a Logitech one (`rokuAddress` names the stick), because its
  picture is the Roku app's own icon; the hub takes that address from the
  same scan results the stock Roku handling uses.
- **Storing images.** `codexactivity` stores them:
  - `CommitRemoteImages` takes images for names on that list only, as
    PNGs up to 512x512 and 512 KB, then publishes one revision so the remotes
    sync again, and fetch the images. Storing a Roku picture recorded as
    `ci_roku<app id>` also writes `roku<app id>.png` into that favorite, so
    the remote asks for the stored picture.
  - `CommitActivityIcon` stores a new 70x70 icon and its 38x38 thumbnail
    under a fresh `<account id>_<uuid>` name. The activity editor puts
    `Activity/<name>.png` in the activity's `ImageKey` with its next save.
- **Telling the remotes.** A screen remote's quick sync, when it wakes,
  fetches the lists but fetches images only when the hub's
  `contentVersion` (in the state digest) moves, as the stock
  `setup.sync?contentchanged` handler does. Storing synced images, and an
  activity save that changes an icon, move it together with
  `configVersion`. Other saves leave it alone, so a remote doesn't fetch
  every image again after each change.
- **Cleaning up.** When an activity is saved with another icon, without
  one, or is removed, the hub deletes the old icon and its thumbnail unless
  another activity still uses it.
- **Favorites.** `Favorites` reads a device's list and `CommitFavorites`
  replaces it:
  - The list follows the service named by
    `ContentUser.preferences[<ContentProfileKey>]`, in its `stations` order.
    Provider-lineup stations and fallback numbers and names come from
    `CS_<service>.channels`, with
    `CD_<ContentProfileKey>.services[service].dialPositions` as overrides. A
    kept override is named by its `station` and keeps its other fields; a new
    favorite gets a fresh `station`. Saving does not copy unmodified
    lineup-only stations into `CD_`: changing a number or name, or giving an
    image, logo or action, writes an override; removing a station writes none.
    Entries the user's station list does not show are kept after the saved
    overrides; for Roku/Sonos/HEOS services the app records stay in place.
  - An uploaded logo is stored as `ci_<fresh uuid>.png`, so a remote asks
    for it under a name it has never cached. Logos no favorite of any device
    uses any more are deleted.
  - The station ids are repeated, in order, in the `ContentUser` resource
    under both the device id and its `ContentProfileKey`
    (`preferences.<key>.<service>.stations`), as Logitech kept them. A
    hub without that resource gets one with its first favorites.
  - Both resources are written as text: an empty list has to stay a JSON
    array, which the hub's JSON encoder can't promise.
  - A device with no `CD_` resource gets one on the first save, under the
    lineup id the hub's other favorites use, with the device's own profile
    address. A device added in Melodious has none, so that save gives it one:
    `svcs.melodious.invalid/res/device/<ContentProfileKey>-melodious`.
    One revision follows, with `contentVersion`.
- **Action tiles.** A tile's `action` (`{deviceId, command}`) is stored in
  the favorite's own `dialPositions` entry, not in a file of its own: it is
  saved, rolled back, moved and deleted with the favorite, and it is in a
  backup with the `CD_` resource. `codexactivity.lua` wraps the engine's
  `processChangeChannel` (`remoteImages.favoriteActions`):
  - the favorite is looked up by its number in the list of the device the
    remote is showing: the one the request names, else the running
    activity's channel changing device;
  - a favorite with an action runs it through the engine's own
    `processHoldAction` (`pressrelease`) and the request is answered `200`;
  - anything else, and any error, goes to the engine's own handler, which
    tunes. Only `log.notice` is used, because a warning or an error writes a
    crash log on the hub.
- **The hub never fetches an image from the internet.** Syncing images
  that only existed in Logitech's cloud is done by the desktop app, which
  downloads them and sends them to the hub. Roku app icons are the same:
  the desktop app fetches them from the stick on your network (changing a
  JPEG or WebP icon to the PNG the hub stores, when it can) and sends
  them to the hub.

The API is in [API.md](API.md#remote-images-activity-icons-and-favorite-logos)
and [API.md](API.md#favorite-channels).

## Notes

- Every screen remote on the hub reads the same activities and favorites, so
  an image stored once shows on all of them after their next sync.
- The remote only fetches images when it syncs. Waking it is usually
  enough after an icon change or an image sync. With two screen remotes
  woken one after the other, one has been seen to skip that sync; choose
  **Sync remote** on it.
- A remote keeps an image it already has when the hub can't answer for it,
  so an image missing on the hub isn't always visible as a blank tile.
