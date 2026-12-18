-- LuaJIT tests for remote images in payload/activity/codexactivity.lua:
-- RemoteImages lists the activity icons (ImageKey and its _small) and
-- favorite channel logos (CD_<deviceId> dialPositions) the hub's data asks
-- for and whether the store holds them; CommitRemoteImages stores only
-- images from that list and publishes one revision; CommitActivityIcon
-- stores a new 70x70 icon and 38x38 thumbnail under a fresh name.
--
-- Same loading pattern as codexactivity-remote-background-test.lua: stub the
-- hub modules, reach processRequest through discover()'s upvalues, and keep
-- the resources in an in-memory fake. No hub is contacted, nothing is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-remote-images-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

package.path = scriptDir .. "lib/?.lua;" .. package.path
local H = require("engine_harness")
local NULL, encodeJson, decodeJson = H.NULL, H.encodeJson, H.decodeJson

-- A PNG header good enough for the plugin's checks: signature, IHDR, size.
local function be32(n)
  return string.char(math.floor(n / 16777216) % 256, math.floor(n / 65536) % 256,
    math.floor(n / 256) % 256, n % 256)
end
local function png(width, height, tag)
  -- 8-bit RGBA, as a browser canvas writes the icon the editor uploads
  -- (exact-size pictures must be a kind a screen remote shows, #462).
  return "\137PNG\r\n\26\n" .. "\0\0\0\13IHDR" .. be32(width) .. be32(height) ..
    "\8\6\0\0\0" .. (tag or "pixels")
end

local F = H.newActivityFixture({ images = true })
local hub
local function resetHub(state) hub = F.reset(state) end
local plugin, processRequest = F.plugin, F.processRequest
local digest = F.digest
local findUpvalue = H.findUpvalue
local function imageFile(i) return "/var/volatile/codex-remote-image-4242-" .. i .. ".png" end
local ICON = "/var/volatile/codex-activity-icon-4242.png"
local ICON_SMALL = "/var/volatile/codex-activity-icon-4242-small.png"

local check, stats = H.newReporter()


local requestCounter = 0
local function call(op, fields)
  requestCounter = requestCounter + 1
  local raw = { id = "r" .. requestCounter, op = op }
  for key, value in pairs(fields or {}) do raw[key] = value end
  return processRequest(encodeJson(raw))
end
local function byName(images)
  local out = {}
  for _, p in ipairs(images or {}) do out[p.name] = p end
  return out
end

-- A hub with two activities (one with a Logitech icon, one without) and a
-- cable box with two favorites (made-up names and ids).
local BASE = "https://images.example.invalid/"
local function seed()
  resetHub({
    ActivityList = { Activities = {
      { ["Id-"] = 100, Name = "Watch TV", ImageKey = "Activity/1_aaaa-01.png", BaseImageUri = BASE },
      { ["Id-"] = 200, Name = "Music", ImageKey = NULL, BaseImageUri = NULL },
      { ["Id-"] = 300, Name = "Copy", ImageKey = "Activity/1_aaaa-01.png", BaseImageUri = BASE },
    } },
    CD_555 = { id = "x", services = { ["{svc}"] = { dialPositions = {
      { number = "2", image = "cccc-02.png", name = "Kids", station = "s1", added = true },
      { number = "3", image = "dddd-03.png", name = "News", station = "s2", added = true },
      { number = "4", image = "dddd-03.png", name = "News HD", station = "s3", added = true },
    } } } },
    Settings = { Settings = {} },
  })
end

-- RemoteImages: the list comes from the hub's own data.
seed()
local r = call("RemoteImages")
local list = byName(r.images)
check("list: ok, icon + thumbnail per activity icon, one per distinct logo, no duplicates",
  r.ok == true and #r.images == 4 and r.missing == 4, encodeJson(r))
check("list: the activity icon and its _small, with the address the remote asks for",
  list["1_aaaa-01"] and list["1_aaaa-01"].kind == "activity" and
  list["1_aaaa-01"].uri == BASE .. "Activity/1_aaaa-01.png" and list["1_aaaa-01"].activityId == "100" and
  list["1_aaaa-01"].activityName == "Watch TV" and
  list["1_aaaa-01_small"] and list["1_aaaa-01_small"].uri == BASE .. "Activity/1_aaaa-01_small.png",
  encodeJson(r.images))
check("list: favorite logos as ci_<uuid> with their content-image address",
  list["ci_cccc-02"] and list["ci_cccc-02"].kind == "logo" and list["ci_cccc-02"].deviceId == "555" and
  list["ci_cccc-02"].channel == "Kids" and list["ci_cccc-02"].number == "2" and
  list["ci_cccc-02"].uri == "content-image://1.0/image/cccc-02.png" and list["ci_dddd-03"] ~= nil,
  encodeJson(r.images))
check("list: nothing stored yet", not list["1_aaaa-01"].stored and not list["ci_cccc-02"].stored)
check("list: read-only, nothing published", hub.published == 0)
check("list: total and not truncated", r.total == 4 and r.truncated == false, encodeJson(r))

-- A hub with very many favorites: the list stops at 100 entries, counts stay whole.
local many = {}
for i = 1, 150 do many[i] = { number = tostring(i), image = string.format("eeee-%04d.png", i), name = "C" .. i } end
resetHub({ ActivityList = { Activities = {} }, CD_777 = { services = { ["{s}"] = { dialPositions = many } } } })
r = call("RemoteImages")
check("list over 100 entries: truncated to 100, total and missing still count all",
  #r.images == 100 and r.total == 150 and r.missing == 150 and r.truncated == true and
  #encodeJson(r) < 32 * 1024, string.format("%d %s %s %d", #r.images, tostring(r.total), tostring(r.missing), #encodeJson(r)))
seed()

-- CommitRemoteImages: stores what the list asks for, then one revision.
hub.staged[imageFile(1)] = png(70, 70, "icon")
hub.staged[imageFile(2)] = png(54, 50, "logo")
local before = digest.configVersion
local contentBefore = tonumber(digest.contentVersion) or 0
r = call("CommitRemoteImages", { images = {
  { name = "1_aaaa-01", file = imageFile(1) },
  { name = "ci_cccc-02", file = imageFile(2) },
} })
check("sync: both saved, nothing failed", r.ok == true and #r.saved == 2 and #r.failed == 0, encodeJson(r))
check("sync: the bytes are in the store under those names",
  hub.files["1_aaaa-01"].image and hub.files["1_aaaa-01"].bytes == png(70, 70, "icon") and
  hub.files["ci_cccc-02"].bytes == png(54, 50, "logo"))
check("sync: one revision published", hub.published == 1 and digest.configVersion == before + 1 and
  r.configVersion == digest.configVersion)
check("sync: contentVersion moves, so a remote's quick sync fetches the images",
  digest.contentVersion == contentBefore + 1, tostring(digest.contentVersion))
r = call("RemoteImages")
list = byName(r.images)
check("list after sync: stored flags and the missing count follow",
  list["1_aaaa-01"].stored == true and list["ci_cccc-02"].stored == true and
  not list["1_aaaa-01_small"].stored and r.missing == 2, encodeJson(r))
check("list after sync: missing images come first, stored ones after",
  r.images[1].stored == false and r.images[2].stored == false and
  r.images[3].stored == true and r.images[4].stored == true, encodeJson(r.images))
check("list without discovery data: no logo host", r.contentImageHost == nil, encodeJson(r))
hub.discovery = encodeJson({ discoveryUrls = {
  { Identifier = "ContentService/config", Address = "https://other.example.invalid/1.0/config" },
  { Identifier = "ContentImageService/Image", Address = "https://logos.example.invalid/1.0/station/{stationId}/image;maxX=40" },
} })
r = call("RemoteImages")
check("list: the logo host from the hub's discovery data", r.contentImageHost == "https://logos.example.invalid",
  tostring(r.contentImageHost))
hub.discovery = "not json"
r = call("RemoteImages")
check("list with broken discovery data: still answers, no logo host", r.ok == true and r.contentImageHost == nil)

-- Only images from the list; bad files are reported per image.
seed()
hub.staged[imageFile(1)] = png(70, 70)
hub.staged[imageFile(2)] = "GIF89a" .. string.rep("x", 40)
hub.staged[imageFile(3)] = png(600, 70)
hub.staged["/var/volatile/other.png"] = png(70, 70)
r = call("CommitRemoteImages", { images = {
  { name = "1_aaaa-01", file = imageFile(1) },
  { name = "Settings", file = imageFile(1) },
  { name = "someone_else", file = imageFile(1) },
  { name = "ci_cccc-02", file = imageFile(2) },
  { name = "ci_dddd-03", file = imageFile(3) },
  { name = "1_aaaa-01_small", file = "/var/volatile/other.png" },
} })
local failedNames = {}
for _, f in ipairs(r.failed or {}) do failedNames[f.name] = f.error end
check("sync mix: only the good, listed image is saved", r.ok == true and #r.saved == 1 and
  r.saved[1] == "1_aaaa-01" and #r.failed == 5, encodeJson(r))
check("sync mix: a resource name that isn't a needed image is refused (Settings untouched)",
  failedNames.Settings and failedNames.Settings:find("not an image", 1, true) and
  not hub.files.Settings.image and failedNames.someone_else ~= nil and hub.files.someone_else == nil)
check("sync mix: not a PNG, too large and a foreign staging path are refused",
  failedNames["ci_cccc-02"]:find("isn't a PNG", 1, true) and failedNames["ci_dddd-03"]:find("at most", 1, true) and
  failedNames["1_aaaa-01_small"]:find("wasn't received", 1, true), encodeJson(failedNames))

seed()
hub.staged[imageFile(1)] = "nope"
r = call("CommitRemoteImages", { images = { { name = "1_aaaa-01", file = imageFile(1) } } })
check("sync with nothing saved: not ok, says why, nothing published",
  r.ok == false and type(r.error) == "string" and hub.published == 0, encodeJson(r))
r = call("CommitRemoteImages", { images = {} })
check("sync with an empty list: refused", r.ok == false and hub.published == 0, encodeJson(r))

seed()
hub.blocker = "0\n"
hub.staged[imageFile(1)] = png(70, 70)
r = call("CommitRemoteImages", { images = { { name = "1_aaaa-01", file = imageFile(1) } } })
check("sync with the cloud blocker off: refused", r.ok == false and r.error:find("cloud blocker", 1, true) and
  not hub.files["1_aaaa-01"], encodeJson(r))

-- CommitActivityIcon: a new 70x70 icon and 38x38 thumbnail under a fresh name.
seed()
hub.staged[ICON] = png(70, 70, "new")
hub.staged[ICON_SMALL] = png(38, 38, "new-small")
r = call("CommitActivityIcon", { imageFile = ICON, thumbnailFile = ICON_SMALL })
check("new icon: ok, named <account>_<uuid>, with its ImageKey",
  r.ok == true and r.name and r.name:match("^12345678_%x+%-%x+%-%x+%-%x+%-%x+$") and
  r.imageKey == "Activity/" .. r.name .. ".png", encodeJson(r))
check("new icon: both sizes in the store", r.name and hub.files[r.name].bytes == png(70, 70, "new") and
  hub.files[r.name .. "_small"].bytes == png(38, 38, "new-small"))
check("new icon: no revision yet (the activity save publishes it)", hub.published == 0)

local function iconRefused(label, image, small, pattern)
  seed()
  hub.staged[ICON] = image
  hub.staged[ICON_SMALL] = small
  local reply = call("CommitActivityIcon", { imageFile = ICON, thumbnailFile = ICON_SMALL })
  local images = 0
  for _, file in pairs(hub.files) do if file.image then images = images + 1 end end
  check(label, reply.ok == false and reply.error:find(pattern, 1, true) ~= nil and images == 0, encodeJson(reply))
end
iconRefused("new icon of the wrong size: refused", png(64, 64), png(38, 38), "must be 70x70")
iconRefused("new icon thumbnail of the wrong size: refused", png(70, 70), png(32, 32), "must be 38x38")
iconRefused("new icon that isn't a PNG: refused", "GIF89a" .. string.rep("x", 40), png(38, 38), "isn't a PNG")
iconRefused("new icon without its thumbnail: refused", png(70, 70), nil, "wasn't received")

seed()
hub.staged["/var/volatile/other.png"] = png(70, 70)
hub.staged[ICON_SMALL] = png(38, 38)
r = call("CommitActivityIcon", { imageFile = "/var/volatile/other.png", thumbnailFile = ICON_SMALL })
check("new icon from a foreign staging path: refused", r.ok == false, encodeJson(r))

seed()
hub.staged[ICON] = png(70, 70)
hub.staged[ICON_SMALL] = png(38, 38)
hub.blocker = "0\n"
r = call("CommitActivityIcon", { imageFile = ICON, thumbnailFile = ICON_SMALL })
check("new icon with the cloud blocker off: refused", r.ok == false and r.error:find("cloud blocker", 1, true),
  encodeJson(r))

-- Long names: the list stays under codex_webui's 32 KB answer limit.
local long = {}
for i = 1, 100 do
  long[i] = { number = tostring(i), image = string.format("ffff-%04d.png", i), name = string.rep("n", 300) }
end
resetHub({ ActivityList = { Activities = {} }, CD_888 = { services = { ["{s}"] = { dialPositions = long } } } })
r = call("RemoteImages")
check("list with long names: cut by size, well under 32 KB, counts whole",
  #r.images < 100 and #r.images > 10 and r.truncated == true and r.total == 100 and r.missing == 100 and
  #encodeJson(r) < 28 * 1024, string.format("%d entries, %d bytes", #r.images, #encodeJson(r)))

-- offset skips that many missing images, so a caller gets past failures.
seed()
r = call("RemoteImages")
local first, third = r.images[1].name, r.images[3].name
r = call("RemoteImages", { offset = 2 })
check("list with offset 2: starts at the third missing image, counts unchanged",
  r.images[1].name == third and r.images[1].name ~= first and #r.images == 2 and
  r.missing == 4 and r.total == 4 and r.offset == 2, encodeJson(r))
r = call("RemoteImages", { offset = 99 })
check("list with an offset past the end: no missing entries listed", #r.images == 0 and r.missing == 4, encodeJson(r))
r = call("RemoteImages", { offset = "junk" })
check("list with a bad offset: treated as 0", #r.images == 4 and r.offset == 0, encodeJson(r))

-- After an activity save, icons only the old list used are deleted.
local images = findUpvalue(plugin.discover, "remoteImages")
check("the image section is reachable", type(images) == "table" and type(images.pruneActivityIcons) == "function")
seed()
for _, name in ipairs({ "old-1", "old-1_small", "keep-2", "keep-2_small", "bg_9" }) do
  hub.files[name] = { bytes = "x", etag = '"e"', hetag = "1", image = true }
end
images.pruneActivityIcons(
  { Activities = {
    { ["Id-"] = 1, ImageKey = "Activity/old-1.png" },
    { ["Id-"] = 2, ImageKey = "Activity/keep-2.png" },
    { ["Id-"] = 3, ImageKey = "Activity/keep-2.png" },
    { ["Id-"] = 4, ImageKey = NULL },
  } },
  { Activities = {
    { ["Id-"] = 1, ImageKey = "Activity/new-5.png" },
    { ["Id-"] = 3, ImageKey = "Activity/keep-2.png" },
  } })
table.sort(hub.deleted)
check("prune: the replaced icon and its thumbnail go, a still used one and other images stay",
  encodeJson(hub.deleted) == '["old-1","old-1_small"]', encodeJson(hub.deleted))
hub.deleted = {}
images.pruneActivityIcons({ Activities = { { ImageKey = "Activity/keep-2.png" } } }, { Activities = {} })
table.sort(hub.deleted)
check("prune: a removed activity's icon goes", encodeJson(hub.deleted) == '["keep-2","keep-2_small"]', encodeJson(hub.deleted))
hub.deleted = {}
images.pruneActivityIcons(nil, { Activities = {} })
images.pruneActivityIcons({ Activities = { { ImageKey = "Activity/../x.png" }, "junk" } }, nil)
check("prune: odd input deletes nothing", #hub.deleted == 0, encodeJson(hub.deleted))

-- Which saves change an icon (and so move contentVersion).
local changed = images.activityIconsChanged
local function list(...) return { Activities = { ... } } end
local a1 = { ["Id-"] = 1, BaseImageUri = "https://h/", ImageKey = "Activity/a.png" }
check("icons: same lists, no change", changed(list(a1), list(a1)) == false)
check("icons: a new ImageKey is a change",
  changed(list(a1), list({ ["Id-"] = 1, BaseImageUri = "https://h/", ImageKey = "Activity/b.png" })) == true)
check("icons: a new BaseImageUri is a change",
  changed(list(a1), list({ ["Id-"] = 1, BaseImageUri = "https://g/", ImageKey = "Activity/a.png" })) == true)
check("icons: an icon cleared to null is a change",
  changed(list(a1), list({ ["Id-"] = 1, BaseImageUri = "https://h/", ImageKey = NULL })) == true)
check("icons: a removed activity with an icon is a change", changed(list(a1), list()) == true)
check("icons: an added activity with an icon is a change", changed(list(), list(a1)) == true)
check("icons: other fields and activities without icons are not a change",
  changed(list(a1, { ["Id-"] = 2 }), list({ ["Id-"] = 1, BaseImageUri = "https://h/", ImageKey = "Activity/a.png",
    Label = "new" }, { ["Id-"] = 3, ImageKey = NULL })) == false)
check("icons: odd input does not throw", changed(nil, "junk") == false and changed(nil, nil) == false and
  changed({ Activities = { "junk", a1 } }, list(a1)) == false)

-- Roku favorites (#614): a RokuApps entry's picture is the stick's own app
-- icon. The hub lists it with the Roku's icon address (from the device's
-- SSDP uid, the way the stock Roku plugin finds it) and that address, keeps
-- the ci_<uuid> name a recorded picture asks for, and records
-- ci_roku<app id> on a favorite that had no picture when its icon lands.
local fakeScanResults = {}
package.preload["tasks.connectserver.apihandler.ssdp"] = function()
  return { lastScanResults = function() return fakeScanResults end }
end

local function seedRoku()
  resetHub({
    ActivityList = { Activities = {} },
    DeviceList = { DevicesWithFeatures = {
      { Device = { ["Id-"] = 556, ContentProfileKey = 556,
          AutoDetectedDevice = { Id = "roku-uid-1" } } },
    } },
    CD_556 = { id = "roku", services = { RokuApps = { dialPositions = {
      { number = "12", name = "Netflix", station = "RokuApps-12", added = false },
      { number = "13", name = "Prime Video", station = "RokuApps-13", added = false, image = "abcd-13.png" },
      { number = "tvinput.dtv", name = "Live TV", station = "RokuApps-tvinput.dtv", added = false },
    } } } },
    Settings = { Settings = {} },
  })
end

seedRoku()
fakeScanResults = {}
r = call("RemoteImages")
list = byName(r.images)
check("roku unseen from the start: only the recorded picture is listed, on its Logitech address",
  #r.images == 1 and list["ci_abcd-13"] ~= nil and
  list["ci_abcd-13"].uri == "content-image://1.0/image/abcd-13.png" and list["ci_roku12"] == nil,
  encodeJson(r.images))

seedRoku()
fakeScanResults = { ["roku-uid-1"] = { ipAddress = "http://192.168.1.50/", plugin = "roku" } }
r = call("RemoteImages")
list = byName(r.images)
check("roku list: the stick's icon address for its apps, the recorded name kept, tv inputs skipped",
  #r.images == 2 and r.missing == 2 and
  list["ci_roku12"] and list["ci_roku12"].uri == "http://192.168.1.50:8060/query/icon/12" and
  list["ci_roku12"].rokuAddress == "192.168.1.50" and list["ci_roku12"].channel == "Netflix" and
  list["ci_abcd-13"] and list["ci_abcd-13"].uri == "http://192.168.1.50:8060/query/icon/13" and
  list["ci_abcd-13"].rokuAddress == "192.168.1.50",
  encodeJson(r.images))

hub.staged[imageFile(7)] = png(144, 144, "roku-icon")
r = call("CommitRemoteImages", { images = { { name = "ci_roku12", file = imageFile(7) } } })
check("roku sync: the icon is stored and recorded on the favorite",
  r.ok == true and #r.saved == 1 and r.saved[1] == "ci_roku12" and
  hub.files["ci_roku12"].bytes == png(144, 144, "roku-icon"), encodeJson(r))
local rokuCd = decodeJson(hub.files["CD_556"].text)
local netflix = rokuCd.services.RokuApps.dialPositions[1]
check("roku sync: the favorite now records roku12.png, so the remote asks for the stored icon",
  netflix.image == "roku12.png", encodeJson(rokuCd))
r = call("RemoteImages")
list = byName(r.images)
check("roku list after sync: stored, and the tv input still has no entry",
  list["ci_roku12"].name == "ci_roku12" and list["ci_roku12"].stored == true and
  list["ci_roku12"].uri == "http://192.168.1.50:8060/query/icon/12" and r.missing == 1,
  encodeJson(r.images))

-- The hub has not seen the stick (no SSDP result): a recorded picture keeps
-- its Logitech address, and a favorite with no picture is not listed until
-- the hub knows the Roku's address.
fakeScanResults = {}
r = call("RemoteImages")
list = byName(r.images)
check("roku unseen: recorded pictures keep the content-image address",
  list["ci_abcd-13"] and list["ci_abcd-13"].uri == "content-image://1.0/image/abcd-13.png" and
  list["ci_abcd-13"].rokuAddress == nil and
  list["ci_roku12"] and list["ci_roku12"].stored == true and
  list["ci_roku12"].uri == "content-image://1.0/image/roku12.png" and r.missing == 1,
  encodeJson(r.images))
seedRoku()
seed()
fakeScanResults = {}

print(string.format("%d/%d checks passed", stats.count - stats.failures, stats.count))
os.exit(stats.failures == 0 and 0 or 1)
