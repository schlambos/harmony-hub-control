-- LuaJIT tests for an Elite sync over favorite channels the hub wrote
-- (PR #240): with CD_<device>, ContentUser and one stored logo on the hub,
-- every record and image request in the Elite's sequence is served, nothing
-- 404s, and a second identical pass sees the same answers (no sync loop).
-- The PR never writes CS_<id>, so the service record comes from the empty
-- fallback (#300); station logos (content-image://.../station/...) are a
-- follow-up and stay blocked. Elite skins are 111/112; picture size is the
-- remote's own 54x54 request, served from the one stored file.
--
-- Loads payload/scripts/netservicestarter.lua with stubbed hub modules and
-- calls the resource guard directly. No hub is contacted and nothing is
-- written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-elite-favorites-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local blocker = "1"
local handlers = {}

local function noop() return nil end
local function anything()
  return setmetatable({}, { __index = function() return noop end })
end

-- Small JSON encoder (sorted keys) for the responses under test.
local function encode(v)
  local t = type(v)
  if t == "string" then return '"' .. v:gsub('[%c"\\]', function(c) return string.format("\\u%04x", c:byte()) end) .. '"' end
  if t == "number" or t == "boolean" then return tostring(v) end
  if t ~= "table" then return "null" end
  if #v > 0 or next(v) == nil then
    local parts = {}
    for i = 1, #v do parts[i] = encode(v[i]) end
    return "[" .. table.concat(parts, ",") .. "]"
  end
  local keys = {}
  for k in pairs(v) do keys[#keys + 1] = k end
  table.sort(keys)
  local parts = {}
  for _, k in ipairs(keys) do parts[#parts + 1] = encode(k) .. ":" .. encode(v[k]) end
  return "{" .. table.concat(parts, ",") .. "}"
end

-- Files the fake io can open: the blocker flag and one stored logo.
local files = {}
local fakeIo = {
  open = function(path)
    if files[path] then
      local body = files[path]
      return {
        read = function() return body end,
        seek = function(_, whence) return whence == "end" and #body or 0 end,
        close = noop,
      }
    end
    if path ~= "/data/codex/cloud_blocker.conf" then return nil end
    return { read = function() return blocker end, close = noop }
  end,
}

package.preload["system"] = function()
  local s = anything()
  rawset(s, "io", fakeIo)
  rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
  return s
end
package.preload["json"] = function() return { encode = encode, decode = noop, null = {} } end
package.preload["log"] = function()
  local logger = { notice = noop, error = noop, warning = noop, debug = noop, info = noop }
  return { logger = function() return logger end }
end
package.preload["tasks.hal.core.hbus"] = function() return { instance = function() return anything() end } end
package.preload["socket.http"] = function() return { request = noop } end
package.preload["socket"] = function() return anything() end
package.preload["tasks.connectserver.core.utils"] = function()
  return {
    createResponse = function(cmd, code, msg, data, identity, binary)
      return { cmd = cmd, code = code, msg = msg, data = data, identity = identity, binary = binary }
    end,
    fixHbusData = noop,
  }
end
package.preload["tasks.connectserver.core.engine"] = function()
  return { registerMessage = function(mime, _, fn) handlers[mime] = fn end }
end
package.preload["tasks.mfg.core.mfgdata"] = function() return { hasNetwork = false } end
-- Resources the stub resource manager has, by name.
local stored = {}
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return {
    getResource = function(name)
      local entry = stored[name]
      if not entry then return nil, "indexInfo not available for the resource " .. name end
      return "200", entry.etag, entry.resource
    end,
    getHubEtag = function(name) return stored[name] and stored[name].hetag end,
  }
end
for _, name in ipairs({
  "tasks.harmonywebservices.apihandler.resource",
  "tasks.setup.apihandler.sync",
  "tasks.harmonywebservices.core.preferencemanager",
  "tasks.harmonywebservices.core.session",
}) do
  package.preload[name] = function() return anything() end
end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function() return { tz = "EST5EDT,M3.2.0,M11.1.0" } end }
end
package.preload["tasks.harmonyengine.apihandler.harmonyengine"] = function() return anything() end
package.preload["tasks.setup.apihandler.firmware"] = function() return anything() end

local chunk = assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua"))
chunk()

local failures, count = 0, 0
local function check(name, ok, detail)
  count = count + 1
  if ok then
    print("PASS " .. name)
  else
    failures = failures + 1
    print("FAIL " .. name .. (detail and (" (" .. tostring(detail) .. ")") or ""))
  end
end

local getResource = handlers["proxy.resource?get"]
check("registers the resource guard", type(getResource) == "function")
if type(getResource) ~= "function" then
  print(string.format("%d/%d checks passed", count - failures, count))
  os.exit(1)
end

-- Favorites as codexactivity's CommitFavorites wrote them: the tuning
-- device's CD_ record with two dialPositions (one with a logo), the user
-- record repeating the station order, and the stored logo file. No CS_
-- record: the PR never writes one.
local LINEUP = "{11111111-2222-4333-8444-555555555555}"
local LOGO_UUID = "a1b2c3d4-e5f6-47a7-8b8c-9d0e1f2a3b4c"
local png = "\137PNG\r\n\26\n" .. "elite-logo-bytes"

stored.CD_12345 = {
  etag = '"etag-cd"', hetag = "11",
  resource = {
    id = "cd-12345",
    device_profile_uri = "svcs.myharmony.com/res/device/12345-lineup",
    services = {
      [LINEUP] = {
        dialPositions = {
          { number = "4", name = "News", image = LOGO_UUID .. ".png", station = "st-news", added = true },
          { number = "7", name = "Sports", station = "st-sports", added = true },
        },
      },
    },
  },
}
stored.ContentUser = {
  etag = '"etag-user"', hetag = "12",
  resource = {
    id = "user-1",
    user_profile_uri = "svcs.myharmony.com/res//household/9/user/default",
    services = {},
    preferences = {
      ["12345"] = {
        [LINEUP] = { stations = { { id = "st-news" }, { id = "st-sports" } } },
      },
    },
  },
}
stored["ci_" .. LOGO_UUID] = {
  etag = '"etag-logo"', hetag = "13",
  resource = "resources/ci_" .. LOGO_UUID .. ".png",
}
files["/data/resources/ci_" .. LOGO_UUID .. ".png"] = png

-- The Elite's sequence when contentVersion rises: the three records, then
-- each position's picture at the Elite's own 54x54 size.
local requests = {
  { uri = "content://1.0/user", kind = "record" },
  { uri = "content://1.0/device/12345-x", kind = "record" },
  { uri = "content://1.0/service/" .. LINEUP, kind = "record" },
  { uri = "content-image://1.0/image/" .. LOGO_UUID .. ".png;maxX=54;maxY=54", kind = "image" },
}

local function fetch(uri)
  return getResource("proxy.resource?get", nil, { uri = uri })
end

local first = {}
for _, item in ipairs(requests) do
  first[item.uri] = fetch(item.uri)
end

local user = first["content://1.0/user"].data or {}
check("user record: 200 with the stored preferences",
  user.code == "200" and user.etag == '"etag-user"' and
  type(user.resource) == "table" and
  user.resource.preferences["12345"][LINEUP].stations[1].id == "st-news" and
  user.resource.preferences["12345"][LINEUP].stations[2].id == "st-sports",
  encode(user))

local device = first["content://1.0/device/12345-x"].data or {}
local positions = type(device.resource) == "table" and type(device.resource.services) == "table" and
  type(device.resource.services[LINEUP]) == "table" and device.resource.services[LINEUP].dialPositions
check("device record: 200 with the stored dialPositions",
  device.code == "200" and device.etag == '"etag-cd"' and type(positions) == "table" and
  #positions == 2 and positions[1].image == LOGO_UUID .. ".png" and positions[2].station == "st-sports",
  encode(device))

local service = first["content://1.0/service/" .. LINEUP].data or {}
local channels = type(service.resource) == "table" and service.resource.channels
check("service record the PR never writes: empty fallback 200, not 404",
  service.code == "200" and service.resource.id == LINEUP and type(channels) == "table" and
  next(channels) == nil, encode(service))

local logo = first["content-image://1.0/image/" .. LOGO_UUID .. ".png;maxX=54;maxY=54"]
check("stored logo at 54x54: 200 with the PNG as binary payload",
  logo.data.code == "200" and logo.data.etag == '"etag-logo"' and logo.binary == png and
  logo.data.resource == nil, encode(logo.data))

local missing = fetch("content-image://1.0/image/00000000-0000-4000-8000-000000000000.png;maxX=54;maxY=54")
check("logo the hub doesn't hold: 404 with no bytes (the tile shows its number)",
  missing.data.code == "404" and missing.binary == nil, encode(missing.data))

-- The same sequence again: identical answers, so the sync settles instead
-- of looping.
local stable = true
for _, item in ipairs(requests) do
  local before, after = first[item.uri], fetch(item.uri)
  if encode(before.data) ~= encode(after.data) or before.binary ~= after.binary then
    stable = false
  end
end
check("second identical pass: every answer byte-identical (no loop)", stable)

-- A box added in Melodious (#784): its first favorites give it an address, and
-- the remote asks with that address after "device;" and the device's id beside
-- it. A receiver added in Melodious still has no address, and is asked for too.
local BOX_ADDRESS = "svcs.melodious.invalid/res/device/90000005-melodious"
stored.CD_90000005 = {
  etag = '"etag-box"', hetag = "14",
  resource = { id = "cd-box", device_profile_uri = BOX_ADDRESS, services = { [LINEUP] = { dialPositions = {
    { number = "702", name = "News", station = "st-box", added = true },
  } } } },
}
local function fetchDevice(address, deviceId)
  return getResource("proxy.resource?get", nil, { uri = "content://1.0/device;" .. address, deviceId = deviceId }).data
end
local box, receiver = fetchDevice(BOX_ADDRESS, "90000005"), fetchDevice("", "90000006")
check("a local box's address finds its own list", box.code == "200" and box.etag == '"etag-box"' and
  box.resource.services[LINEUP].dialPositions[1].number == "702", encode(box))
check("a local receiver with no address gets an empty record of its own", receiver.code == "200" and
  receiver.resource.id ~= "cd-box" and next(receiver.resource.services) == nil and receiver.uri ~= box.uri, encode(receiver))

-- Nothing stored at all: the three records still answer 200 from the
-- fallbacks, so a fresh hub syncs instead of looping 25% to 58%.
stored.CD_12345, stored.ContentUser, stored["ci_" .. LOGO_UUID] = nil, nil, nil
files["/data/resources/ci_" .. LOGO_UUID .. ".png"] = nil
local bare = true
for _, item in ipairs(requests) do
  if item.kind == "record" and fetch(item.uri).data.code ~= "200" then
    bare = false
  end
end
check("no favorites stored: every record still 200 from its fallback", bare)

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
