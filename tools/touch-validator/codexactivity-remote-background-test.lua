-- LuaJIT tests for remote backgrounds in payload/activity/codexactivity.lua:
-- CommitRemoteBackground saves an uploaded picture and its thumbnail as images
-- in the resource store, makes it the paired screen remote's background in the
-- Settings resource, keeps its list of pictures to MaxCount (deleting the files
-- of one that drops off), switches to a listed picture or back to Logitech's
-- default, and refuses anything else without writing.
--
-- Same loading pattern as codexactivity-device-screens-test.lua: stub the hub
-- modules, reach processRequest through discover()'s upvalues, and keep the
-- resources in an in-memory fake with etags. No hub is contacted and nothing
-- is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-remote-background-test.lua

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
local function png(width, height, tag, colourType, bitDepth)
  return "\137PNG\r\n\26\n" .. "\0\0\0\13IHDR" .. be32(width) .. be32(height) ..
    string.char(bitDepth or 8, colourType or 6) .. "\0\0\0" .. (tag or "pixels")
end

local STAGED = "/var/volatile/codex-remote-background-4242.png"
local STAGED_SMALL = "/var/volatile/codex-remote-background-4242-small.png"
local F = H.newActivityFixture({
  images = true,
  open = function(F, path, mode)
    local text
    if path == "/data/codex/cloud_blocker.conf" then
      text = F.hub.blocker
    elseif F.hub.staged[path] ~= nil or path:find("^/var/volatile/") then
      text = F.hub.staged[path]
    else
      return F.realOpen(path, mode)
    end
    if not text then return nil end
    return { read = function() return text end, close = H.noop }
  end,
})
local hub
local function resetHub(state) hub = F.reset(state) end
local plugin, processRequest = F.plugin, F.processRequest
local digest = F.digest

local check, stats = H.newReporter()

local requestCounter = 0
local function background(fields)
  requestCounter = requestCounter + 1
  local raw = { id = "r" .. requestCounter, op = "CommitRemoteBackground" }
  if fields.action == "upload" then
    raw.imageFile, raw.thumbnailFile = STAGED, STAGED_SMALL
  end
  for key, value in pairs(fields) do raw[key] = value end
  return processRequest(encodeJson(raw))
end
local function stored(name) return decodeJson(hub.files[name].text) end
local function setting(name)
  for _, entry in ipairs(stored("Settings").Settings) do
    if entry.Name == name then return entry.Values end
  end
end
local function stage(image, small)
  hub.staged[STAGED] = image
  hub.staged[STAGED_SMALL] = small
end

-- A paired Elite's settings, as Logitech left them (made-up picture names).
local DEFAULT = "8d8f352a-0000-4000-8000-000000000001.png"
local function eliteSettings(userImages, current)
  return {
    RemoteName = "Harmony Elite",
    UserImageBucketUri = "https://images.example.invalid/UserImages/111/",
    DefaultImageBucketUri = "https://images.example.invalid/DefaultImages/111/",
    Settings = {
      { SettingId = 1, Name = "UserImages", MaxCount = 5, MinCount = 0, DefaultValue = NULL, Values = userImages or {} },
      { SettingId = 2, Name = "BackgroundImage", MaxCount = 1, MinCount = 0, DefaultValue = DEFAULT,
        Values = current or { DEFAULT } },
      { SettingId = 4, Name = "ScreenBrightness", MaxCount = 1, MinCount = 0, DefaultValue = NULL, Values = { "85" } },
    },
  }
end

-- Upload: both images saved, the picture first in the list and the background.
resetHub({ Settings = eliteSettings() })
stage(png(240, 320, "full"), png(60, 80, "small"))
local before = digest.configVersion
local contentBefore = tonumber(digest.contentVersion) or 0
local r = background({ action = "upload" })
local name = r.saved and r.saved:match("^(.+)%.png$")
check("upload: ok, with the saved picture's name",
  r.ok == true and r.changed == true and type(r.saved) == "string", encodeJson(r))
check("upload: named <account>_<uuid>.png like Logitech's own pictures",
  name and name:match("^12345678_%x+%-%x+%-%x+%-%x+%-%x+$") ~= nil, tostring(r.saved))
check("upload: the picture and its thumbnail are images in the store",
  name and hub.files[name] and hub.files[name].image and hub.files[name].bytes == png(240, 320, "full") and
  hub.files[name .. "_small"] and hub.files[name .. "_small"].bytes == png(60, 80, "small"))
check("upload: it's the background and first in the list",
  setting("BackgroundImage")[1] == r.saved and setting("UserImages")[1] == r.saved and
  #setting("UserImages") == 1, encodeJson(stored("Settings")))
check("upload: other settings untouched",
  setting("ScreenBrightness")[1] == "85" and stored("Settings").RemoteName == "Harmony Elite")
check("upload: one revision published", hub.published == 1 and digest.configVersion == before + 1 and
  r.configVersion == digest.configVersion)
-- A screen remote fetches its pictures only when contentVersion moves
-- (#462), so every background change must move it, not just configVersion.
check("upload: contentVersion moves so the remote fetches the picture",
  digest.contentVersion == contentBefore + 1 and r.contentVersion == digest.contentVersion, encodeJson(r))

-- A full list: the oldest picture drops off and loses its files.
local five = {}
for i = 1, 5 do five[i] = "old_" .. i .. ".png" end
resetHub({ Settings = eliteSettings(five, { "old_2.png" }) })
for i = 1, 5 do
  hub.files["old_" .. i] = { bytes = "x", etag = '"o' .. i .. '"', hetag = "1", image = true }
  hub.files["old_" .. i .. "_small"] = { bytes = "x", etag = '"s' .. i .. '"', hetag = "1", image = true }
end
stage(png(240, 320), png(60, 80))
r = background({ action = "upload" })
local list = setting("UserImages")
check("full list: kept to MaxCount, newest first, oldest gone",
  #list == 5 and list[1] == r.saved and list[2] == "old_1.png" and list[5] == "old_4.png", encodeJson(list))
check("full list: the dropped picture's files are deleted, nothing else",
  #hub.deleted == 2 and hub.deleted[1] == "old_5" and hub.deleted[2] == "old_5_small", encodeJson(hub.deleted))

-- Select a listed picture; selecting it again changes nothing.
resetHub({ Settings = eliteSettings({ "a.png", "b.png" }, { "a.png" }) })
contentBefore = tonumber(digest.contentVersion) or 0
r = background({ action = "select", image = "b.png" })
check("select: switches the background", r.ok and r.changed and setting("BackgroundImage")[1] == "b.png" and
  hub.published == 1, encodeJson(r))
check("select: contentVersion moves so the remote fetches the picture",
  digest.contentVersion == contentBefore + 1 and r.contentVersion == digest.contentVersion, encodeJson(r))
check("select: the list is unchanged", encodeJson(setting("UserImages")) == '["a.png","b.png"]')
r = background({ action = "select", image = "b.png" })
check("select again: unchanged, nothing saved or published", r.ok and r.changed == false and hub.published == 1 and
  digest.contentVersion == contentBefore + 1, encodeJson(r))

r = background({ action = "select", image = "c.png" })
check("select a picture that isn't listed: refused", r.ok == false and setting("BackgroundImage")[1] == "b.png",
  encodeJson(r))

-- Back to Logitech's default background.
contentBefore = tonumber(digest.contentVersion) or 0
r = background({ action = "default" })
check("default: the remote's own default picture", r.ok and setting("BackgroundImage")[1] == DEFAULT and
  encodeJson(setting("UserImages")) == '["a.png","b.png"]', encodeJson(r))
check("default: contentVersion moves so the remote fetches the picture",
  digest.contentVersion == contentBefore + 1 and r.contentVersion == digest.contentVersion, encodeJson(r))

-- Bad uploads: nothing saved, nothing published.
local function refused(label, image, small, pattern)
  resetHub({ Settings = eliteSettings() })
  stage(image, small)
  local reply = background({ action = "upload" })
  local images = 0
  for _, file in pairs(hub.files) do if file.image then images = images + 1 end end
  check(label, reply.ok == false and reply.error:find(pattern, 1, true) ~= nil and images == 0 and
    hub.published == 0 and setting("BackgroundImage")[1] == DEFAULT, encodeJson(reply))
end
refused("upload of the wrong size: refused", png(320, 240), png(60, 80), "must be 240x320")
refused("thumbnail of the wrong size: refused", png(240, 320), png(80, 60), "must be 60x80")
refused("upload that isn't a PNG: refused", "GIF89a" .. string.rep("x", 40), png(60, 80), "isn't a PNG")
refused("upload without its thumbnail: refused", png(240, 320), nil, "thumbnail wasn't received")
refused("upload over 512 KB: refused", png(240, 320, string.rep("x", 512 * 1024)), png(60, 80), "larger than 32 KB")
-- A background is stored small enough that a screen remote can fetch it
-- well inside the hub watchdog's 15 s (#463): over 32 KB is refused even
-- though the picture is a fine PNG.
refused("upload over 32 KB: refused", png(240, 320, string.rep("x", 32 * 1024)), png(60, 80), "larger than 32 KB")
-- Remotes don't show every PNG kind (#238, #462): an 8-bit RGBA picture (what
-- a browser canvas writes) and an 8-bit palette picture (what the Elite
-- shows) are accepted; RGB stays blank on a screen remote, so it is refused.
refused("upload of an RGB PNG: refused", png(240, 320, "rgb", 2), png(60, 80), "8-bit RGBA or palette")
refused("upload of a 16-bit PNG: refused", png(240, 320, "deep", 6, 16), png(60, 80), "8-bit RGBA or palette")
resetHub({ Settings = eliteSettings() })
stage(png(240, 320, "palette", 3), png(60, 80, "palette", 3))
r = background({ action = "upload" })
check("upload of a palette PNG: accepted", r.ok == true and r.changed == true, encodeJson(r))

resetHub({ Settings = eliteSettings() })
r = background({ action = "rotate" })
check("unknown action: refused", r.ok == false and hub.published == 0, encodeJson(r))

-- Only codex_webui's own staging files are read.
resetHub({ Settings = eliteSettings() })
hub.staged["/var/volatile/other.png"] = png(240, 320)
stage(png(240, 320), png(60, 80))
r = background({ action = "upload", imageFile = "/var/volatile/other.png" })
check("upload from a path outside codex_webui's staging names: refused",
  r.ok == false and r.error:find("wasn't received", 1, true) ~= nil and hub.published == 0, encodeJson(r))
r = background({ action = "upload", imageFile = "/data/resources/Settings.json" })
check("upload from a resource file: refused", r.ok == false and hub.published == 0, encodeJson(r))

-- No remote with a screen has synced with this hub yet.
resetHub({})
stage(png(240, 320), png(60, 80))
r = background({ action = "upload" })
check("no remote settings: refused, says why", r.ok == false and r.error:find("pair one", 1, true) ~= nil and
  next(hub.files) == nil, encodeJson(r))

-- Cloud blocker off: refused.
resetHub({ Settings = eliteSettings() })
hub.blocker = "0\n"
stage(png(240, 320), png(60, 80))
r = background({ action = "upload" })
check("cloud blocker off: refused", r.ok == false and r.error:find("cloud blocker", 1, true) ~= nil and
  hub.published == 0, encodeJson(r))

-- Settings can't be written: restored, and the new picture's files removed.
resetHub({ Settings = eliteSettings({ "a.png" }, { "a.png" }) })
local seedEtag = hub.files.Settings.etag
stage(png(240, 320), png(60, 80))
hub.failSave = "Settings"
r = background({ action = "upload" })
check("Settings save fails: rolled back with its old etag",
  r.ok == false and r.rolledBack == true and hub.files.Settings.etag == seedEtag and
  setting("BackgroundImage")[1] == "a.png" and encodeJson(setting("UserImages")) == '["a.png"]', encodeJson(r))
check("Settings save fails: the new picture's files are deleted, nothing published",
  #hub.deleted == 2 and hub.published == 0, encodeJson(hub.deleted))

-- A hub that doesn't know its account: the uuid alone.
F.account = nil
resetHub({ Settings = eliteSettings() })
stage(png(240, 320), png(60, 80))
r = background({ action = "upload" })
check("no account id: named <uuid>.png",
  r.ok and r.saved:match("^%x+%-%x+%-%x+%-%x+%-%x+%.png$") ~= nil, tostring(r.saved))

print(string.format("%d/%d checks passed", stats.count - stats.failures, stats.count))
os.exit(stats.failures == 0 and 0 or 1)
