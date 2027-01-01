-- LuaJIT tests for the offline guards in payload/scripts/netservicestarter.lua
-- that answer the Harmony Touch's own Sync: the time is answered locally, the
-- hub firmware check is deliberately left to the stock handler (a successful
-- check strands the Touch on a "myharmony.com" screen offline), a device
-- or user content file the hub doesn't have is answered with an empty record
-- (a 404 aborts every Touch sync, and stalls the Ultimate at 58%, #180), and
-- a remote background saved on the hub is sent as the stock image handler
-- sends one (PNG bytes as the binary payload). Also covers the blank-hub boot
-- fixes (#172): string remoteId normalization and seeding a genuinely absent
-- AutomationConfig.
--
-- Loads the script with stubbed hub modules (mfgData.hasNetwork = false, so
-- it only "loads" its transport tasks), captures what it registers with the
-- engine, and calls the handlers with the cloud blocker on and off and with
-- a sane and an unset clock. No hub is contacted and nothing is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-guards-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local blocker = "1"
local fakeNow = nil
local handlers, nativeCalls = {}, {}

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

-- Files the fake io can open besides the blocker flag (remote images), by path.
local files = {}
local fakeIo = {
  open = function(path)
    if files[path] then
      local body = files[path]
      local pos = 1
      return {
        read = function(_, fmt)
          if type(fmt) == "number" then
            if pos > #body then return nil end
            local chunk = body:sub(pos, pos + fmt - 1)
            pos = pos + #chunk
            return chunk
          end
          if fmt ~= "*l" then return body end
          if pos > #body then return nil end
          local nl = body:find("\n", pos, true)
          local line = body:sub(pos, (nl or #body + 1) - 1)
          pos = (nl or #body) + 1
          return line
        end,
        seek = function(_, whence) return whence == "end" and #body or 0 end,
        close = noop,
      }
    end
    if path ~= "/data/codex/cloud_blocker.conf" or blocker == nil then return nil end
    return { read = function() return blocker end, close = noop }
  end,
}

local realOs = os
package.loaded["os"] = setmetatable({
  time = function(...) if fakeNow and select("#", ...) == 0 then return fakeNow end return realOs.time(...) end,
  date = function(format, when) return realOs.date(format, when or fakeNow or realOs.time()) end,
}, { __index = realOs })

-- Watchdog/yield counters: serving a remote image must tickle the watchdog
-- and yield while it reads, or a slow remote starves /usr/bin/watchdog (#463).
local watchdogTicks, yields = 0, 0
package.preload["system"] = function()
  local s = anything()
  rawset(s, "io", fakeIo)
  rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
  rawset(s, "tiggleWatchDog", function() watchdogTicks = watchdogTicks + 1 end)
  rawset(s, "yield", function() yields = yields + 1 end)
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
  return {
    registerMessage = function(mime, _, fn) handlers[mime] = fn end,
    processMessage = function(message)
      local digest = require("tasks.harmonywebservices.core.statedigest"):instance()
      local current = tonumber(message.params and message.params.current_version)
      local code = current == tonumber(digest.stateVersion) and "304" or "200"
      return message.id, { data = {
        cmd = message.cmd,
        errorCode = code,
        errorString = "OK",
        body = code == "200" and digest or nil,
      } }
    end,
  }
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
package.preload["tasks.harmonyengine.apihandler.harmonyengine"] = function()
  return { processCmdGetTime = function(cmd) nativeCalls[#nativeCalls + 1] = cmd return { native = cmd } end }
end
package.preload["tasks.setup.apihandler.firmware"] = function()
  return { processCmdDefault = function(cmd) nativeCalls[#nativeCalls + 1] = cmd return { native = cmd } end }
end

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

local getTime = handlers["harmony.engine?gettime"]
check("registers the time guard under the stock name", type(getTime) == "function")
local fwCheck = handlers["setup.firmware?check"]
check("registers setup.firmware?check (Ultimate-scoped) while leaving setup.firmware and harmony.firmware stock",
  type(fwCheck) == "function" and handlers["setup.firmware"] == nil and
  handlers["harmony.firmware"] == nil)
nativeCalls = {}
local touchFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
check("setup.firmware?check without a preceding Ultimate sus:// defers to stock",
  touchFw.native == "setup.firmware?check" and #nativeCalls == 1)
if type(getTime) ~= "function" then
  print(string.format("%d/%d checks passed", count - failures, count))
  os.exit(1)
end

-- Blocker on, clock set: the hub answers the time itself.
blocker, fakeNow, nativeCalls = "1", 1792850000, {}
local r = getTime("harmony.engine?getTime", nil, {})
check("blocker on: the time comes from the hub clock",
  r.code == "200" and type(r.data) == "table" and type(r.data.utcTime) == "table" and
  r.data.utcTime.year == 2026 and r.data.tz == "EST5EDT,M3.2.0,M11.1.0" and #nativeCalls == 0,
  encode(r))

-- Blocker on, a zone saved from the web UI: the remote renders utcTime in it,
-- not in statedigest's stock EST5EDT that nothing updates offline.
files["/data/codex/timezone.conf"] = "Europe/Warsaw\nCET-1CEST,M3.5.0,M10.5.0/3"
blocker, fakeNow, nativeCalls = "1", 1792850000, {}
r = getTime("harmony.engine?getTime", nil, {})
check("blocker on, zone saved: the remote gets the saved zone's POSIX rule",
  r.code == "200" and r.data.tz == "CET-1CEST,M3.5.0,M10.5.0/3" and #nativeCalls == 0,
  encode(r))
files["/data/codex/timezone.conf"] = nil

-- Blocker on, clock never set: don't hand the Touch a 1970 date.
blocker, fakeNow, nativeCalls = "1", 3600, {}
r = getTime("harmony.engine?getTime", nil, {})
check("blocker on, clock unset: falls back to the stock answer", r.native ~= nil and #nativeCalls == 1)

-- Blocker off: the stock answer.
blocker, fakeNow, nativeCalls = "0", 1792850000, {}
r = getTime("harmony.engine?getTime", nil, {})
check("blocker off: the time is the stock answer", r.native ~= nil and #nativeCalls == 1)

-- A screen remote compares the state digest's tz/tzOffset before resyncing
-- its clock. Even when the POSIX rule was already saved, a stale zero offset
-- must move the version so the remote receives the digest instead of a 304.
local digestModule = package.loaded["tasks.harmonywebservices.core.statedigest"]
local digestSaved = false
local digest = {
  tz = "CET-1CEST,M3.5.0,M10.5.0/3",
  tzOffset = 0,
  stateVersion = 41,
  configVersion = 1,
  contentVersion = 1,
  isSetupComplete = true,
  saveStateDigest = function() digestSaved = true end,
}
package.loaded["tasks.harmonywebservices.core.statedigest"] = {
  instance = function() return digest end,
}
local previousBlocker, previousNow = blocker, fakeNow
local previousConf = files["/data/codex/timezone.conf"]
blocker, fakeNow = "1", 1794657600 -- 2026-11-14 12:00 UTC, Amsterdam CET
files["/data/codex/timezone.conf"] = "Europe/Amsterdam\nCET-1CEST,M3.5.0,M10.5.0/3"
local engine = require("tasks.connectserver.core.engine")
local _, digestReply = engine.processMessage({
  id = "tz-1",
  transport = "ltcp",
  cmd = "connect.statedigest?get",
  params = { current_version = 41 },
})
local digestBody = type(digestReply.data) == "table" and digestReply.data.body or nil
check("saved Amsterdam winter zone: the digest serves CET and UTC+1 before the version check",
  digestReply.data.errorCode == "200" and type(digestBody) == "table" and
  digestBody.tz == "CET-1CEST,M3.5.0,M10.5.0/3" and digestBody.tzOffset == 3600 and
  digestBody.stateVersion == 42 and digestSaved,
  encode(digestReply))
package.loaded["tasks.harmonywebservices.core.statedigest"] = digestModule
blocker, fakeNow = previousBlocker, previousNow
files["/data/codex/timezone.conf"] = previousConf

-- Device content files (CD_<device>), as the Touch asks for them mid-sync.
local getResource = handlers["proxy.resource?get"]
check("registers the resource guard", type(getResource) == "function")
blocker = "1"
local contentUri = "content://1.0/device/90000017-aBc="

r = getResource("proxy.resource?get", nil, { uri = contentUri })
local d = r.data or {}
local res = type(d.resource) == "table" and d.resource or {}
check("missing device content: answered 200, not 404",
  r.code == "200" and d.code == "200" and d.uri == contentUri, encode(r))
check("missing device content: an empty record for that device",
  res.id == "00000000-0000-4000-8000-000090000017" and
  res.device_profile_uri == "svcs.myharmony.com/res/device/90000017-melodious" and
  type(res.services) == "table" and next(res.services) == nil, encode(res))
local again = getResource("proxy.resource?get", nil, { uri = contentUri })
check("missing device content: the same etag and id every sync",
  type(d.etag) == "string" and d.etag ~= "" and again.data.etag == d.etag and
  again.data.resource.id == res.id, encode(again))

r = getResource("proxy.resource?get", nil, { uri = contentUri, encode = true })
check("missing device content: encoded when the Touch asks for text",
  type(r.data.resource) == "string" and r.data.resource:find('"services":[]', 1, true) ~= nil,
  encode(r))

stored.CD_80000002 = {
  etag = '"etag-2"', hetag = "42",
  resource = { id = "stored-2", device_profile_uri = "svcs.myharmony.com/res/device/80000002-x", services = {} },
}
r = getResource("proxy.resource?get", nil, { uri = "content://1.0/device/80000002-x" })
check("stored device content: the hub's own file, untouched",
  r.data.code == "200" and r.data.etag == '"etag-2"' and r.data.hetag == "42" and
  r.data.resource.id == "stored-2", encode(r))

-- User content (ContentUser), as the Ultimate asks for it mid-sync (#180).
local userUri = "content://1.0/user"

r = getResource("proxy.resource?get", nil, { uri = userUri })
d = r.data or {}
res = type(d.resource) == "table" and d.resource or {}
check("missing user content: answered 200, not 404",
  r.code == "200" and d.code == "200" and d.uri == userUri, encode(r))
check("missing user content: an empty record with the fallback identity",
  res.id == "00000000-0000-4000-8000-000000000000" and
  res.user_profile_uri == "svcs.myharmony.com/res//household/0-melodious/user/default" and
  type(res.services) == "table" and next(res.services) == nil, encode(res))
again = getResource("proxy.resource?get", nil, { uri = userUri })
check("missing user content: the same etag and id every sync",
  d.etag == '"melodious-empty-user-content"' and again.data.etag == d.etag and
  again.data.resource.id == res.id, encode(again))

stored.Context = {
  etag = '"etag-ctx"', hetag = "7",
  resource = {
    ["HouseholdId-"] = 6105026,
    HouseholdUserProfileUri = "svcs.myharmony.com/res//household/6105026-abc/user/default",
  },
}
r = getResource("proxy.resource?get", nil, { uri = userUri })
check("missing user content with Context: identity from the household",
  r.data.code == "200" and
  r.data.resource.id == "00000000-0000-4000-8000-000006105026" and
  r.data.resource.user_profile_uri ==
    "svcs.myharmony.com/res//household/6105026-abc/user/default", encode(r))
stored.Context = nil

r = getResource("proxy.resource?get", nil, { uri = userUri, encode = true })
check("missing user content: encoded when the remote asks for text",
  type(r.data.resource) == "string" and r.data.resource:find('"services":[]', 1, true) ~= nil,
  encode(r))

stored.ContentUser = {
  etag = '"etag-user"', hetag = "9",
  resource = { id = "stored-user", user_profile_uri = "svcs.myharmony.com/res//household/1-x/user/default", services = {} },
}
r = getResource("proxy.resource?get", nil, { uri = userUri })
check("stored user content: the hub's own file, untouched",
  r.data.code == "200" and r.data.etag == '"etag-user"' and r.data.hetag == "9" and
  r.data.resource.id == "stored-user", encode(r))
stored.ContentUser = nil

-- Service content (CS_<id>), as the Elite asks for it mid-sync (#300): the
-- remote asks whenever the digest's contentVersion rises, and a 404 aborts
-- the whole sync (553), so it restarts and loops 25% to 58%. The id is a
-- plain hex string or a UUID with dashes (HGBaum, #300).
local serviceUri = "content://1.0/service/507807e8ae6eba98150213d9"
r = getResource("proxy.resource?get", nil, { uri = serviceUri })
d = r.data or {}
res = type(d.resource) == "table" and d.resource or {}
check("missing service content: answered 200, not 404",
  r.code == "200" and d.code == "200" and d.uri == serviceUri, encode(r))
check("missing service content: an empty record for that service",
  res.id == "507807e8ae6eba98150213d9" and
  type(res.channels) == "table" and next(res.channels) == nil, encode(res))
again = getResource("proxy.resource?get", nil, { uri = serviceUri })
check("missing service content: the same etag and id every sync",
  d.etag == '"melodious-empty-service-507807e8ae6eba98150213d9"' and
  again.data.etag == d.etag and again.data.resource.id == res.id, encode(again))

local uuidUri = "content://1.0/service/1a2b3c4d-1111-2222-3333-444455556666"
r = getResource("proxy.resource?get", nil, { uri = uuidUri })
check("missing service content: a UUID id with dashes maps whole",
  r.data.code == "200" and r.data.resource.id ==
    "1a2b3c4d-1111-2222-3333-444455556666" and
  r.data.etag == '"melodious-empty-service-1a2b3c4d-1111-2222-3333-444455556666"',
  encode(r))

r = getResource("proxy.resource?get", nil, { uri = serviceUri, encode = true })
check("missing service content: encoded when the remote asks for text",
  type(r.data.resource) == "string" and r.data.resource:find('"channels":[]', 1, true) ~= nil,
  encode(r))

stored["CS_1a2b3c4d-1111-2222-3333-444455556666"] = {
  etag = '"etag-svc"', hetag = "11",
  resource = { id = "stored-svc", channels = { { number = 1 } } },
}
r = getResource("proxy.resource?get", nil, { uri = uuidUri })
check("stored service content: the hub's own file, untouched",
  r.data.code == "200" and r.data.etag == '"etag-svc"' and r.data.hetag == "11" and
  r.data.resource.id == "stored-svc", encode(r))
stored["CS_1a2b3c4d-1111-2222-3333-444455556666"] = nil

-- The whole favourites fetch a contentVersion rise triggers, in the order
-- the remote asks for it (submitContentUserRequest -> device -> service,
-- appscommon/harmony.lua): every answer must be 200 or 304 so the sync
-- completes instead of restarting (#300).
local contentSyncUris = {
  "content://1.0/user",
  "content://1.0/device;svcs.myharmony.com/res/device/65521940-dWzsA7gNRFMFWDn6I2m+GBNWwFUsAqJIowSfNmeh0e0=",
  "content://1.0/service/507807e8ae6eba98150213d9",
}
for _, uri in ipairs(contentSyncUris) do
  r = getResource("proxy.resource?get", nil, { uri = uri, deviceId = 65521940 })
  check("contentVersion rise: " .. uri .. " answers 200, never 404",
    r.data.code == "200", encode(r))
end

-- InstallerInfo: the remote pulls it every sync and its engine treats a
-- non-200 as "nothing here" without failing, but a 404 made the guard log
-- "could not serve" on every pass (#300). Answer with the stock nothing-here
-- shape (304, no etag) so the sync continues.
r = getResource("proxy.resource?get", nil, { uri = "harmony://Account/1/InstallerInfo" })
check("missing installer info: answered 304, not 404",
  r.code == "200" and r.data.code == "304" and
  r.data.uri == "harmony://Account/1/InstallerInfo" and r.data.etag == nil,
  encode(r))

stored.InstallerInfo = {
  etag = '"etag-inst"', hetag = "13",
  resource = { installer = "stored" },
}
r = getResource("proxy.resource?get", nil, { uri = "harmony://Account/1/InstallerInfo" })
check("stored installer info: the hub's own file, untouched",
  r.data.code == "200" and r.data.etag == '"etag-inst"' and r.data.hetag == "13" and
  r.data.resource.installer == "stored", encode(r))
stored.InstallerInfo = nil

r = getResource("proxy.resource?get", nil, { uri = "harmony://Account/1/SomethingElse" })
check("other missing resources: still 404", r.data.code == "404", encode(r))

-- Remote backgrounds: the remote fetches <bucket>/UserImages/<skin>/<name>.png
-- and <name>_small.png. A saved image goes back as the stock image handler
-- sends one: no resource in the body, the PNG bytes as the binary payload.
local BUCKET = "https://images.example.invalid/UserImages/111/"
local png = "\137PNG\r\n\26\n" .. string.rep("x", 40)
stored.bg_1 = { etag = '"img-etag"', hetag = "77", resource = "resources/bg_1.png" }
files["/data/resources/bg_1.png"] = png
stored.bg_1_small = { etag = '"small-etag"', hetag = "78", resource = "resources/bg_1_small.png" }
files["/data/resources/bg_1_small.png"] = png .. "s"

r = getResource("proxy.resource?get", nil, { uri = BUCKET .. "bg_1.png" })
check("saved background: 200 with its etag, hetag and a max age",
  r.code == "200" and r.data.code == "200" and r.data.uri == BUCKET .. "bg_1.png" and
  r.data.etag == '"img-etag"' and r.data.hetag == "77" and r.data.maxAge == 86400, encode(r))
check("saved background: the PNG goes as the binary payload, not in the body",
  r.binary == png and r.data.resource == nil, encode(r))

r = getResource("proxy.resource?get", nil, { uri = BUCKET .. "bg_1_small.png" })
check("saved background thumbnail: served the same way",
  r.data.code == "200" and r.data.etag == '"small-etag"' and r.binary == png .. "s", encode(r))

r = getResource("proxy.resource?get", nil, { uri = BUCKET .. "not_saved.png" })
check("background the hub doesn't hold: still blocked (404)",
  r.data.code == "404" and r.binary == nil, encode(r))

stored.bg_gone = { etag = '"gone"', hetag = "1", resource = "resources/bg_gone.png" }
r = getResource("proxy.resource?get", nil, { uri = BUCKET .. "bg_gone.png" })
check("indexed background whose file is missing: 404",
  r.data.code == "404" and r.binary == nil, encode(r))

stored.bg_json = { etag = '"j"', hetag = "1", resource = { not_a = "path" } }
r = getResource("proxy.resource?get", nil, { uri = BUCKET .. "bg_json.png" })
check("a store entry that isn't an image file: 404", r.data.code == "404" and r.binary == nil, encode(r))

-- Serving is capped where a slow remote's fetch stays well inside the hub
-- watchdog's 15 s: at the ~7 KB/s an Elite pulls pictures at, 64 KiB is
-- about 9 s (#463). Bigger than that is not sent at all.
stored.bg_big = { etag = '"big"', hetag = "1", resource = "resources/bg_big.png" }
files["/data/resources/bg_big.png"] = string.rep("x", 64 * 1024 + 1)
r = getResource("proxy.resource?get", nil, { uri = BUCKET .. "bg_big.png" })
check("background over 64 KiB: not sent", r.data.code == "404" and r.binary == nil, encode(r))

stored.bg_mid = { etag = '"mid"', hetag = "1", resource = "resources/bg_mid.png" }
files["/data/resources/bg_mid.png"] = png .. string.rep("y", 40 * 1024)
local ticksBefore, yieldsBefore = watchdogTicks, yields
-- On the hub the handler runs in a luaworks task; yield only counts there.
local resumed, served = coroutine.resume(coroutine.create(function()
  return getResource("proxy.resource?get", nil, { uri = BUCKET .. "bg_mid.png" })
end))
r = resumed and served or r
check("background under the serving cap: sent whole",
  r.data.code == "200" and r.binary == files["/data/resources/bg_mid.png"], encode(r.data))
check("serving a large image tickles the watchdog and yields while reading it",
  watchdogTicks > ticksBefore and yields > yieldsBefore,
  "ticks " .. ticksBefore .. "->" .. watchdogTicks .. ", yields " .. yieldsBefore .. "->" .. yields)

r = getResource("proxy.resource?get", nil, { uri = BUCKET .. "..%2Fbg_1.png" })
check("a name outside [A-Za-z0-9_-]: blocked", r.data.code == "404" and r.binary == nil, encode(r))
r = getResource("proxy.resource?get", nil, { uri = "https://images.example.invalid/DefaultImages/111/bg_1.png" })
check("DefaultImages is not answered", r.data.code == "404" and r.binary == nil, encode(r))

-- Activity icons: the remote fetches <BaseImageUri>Activity/<name>.png and
-- <name>_small.png (the activity's ImageKey), stored as <name>.png.
local ACT = "https://images.example.invalid/Activity/"
stored["1_act-a"] = { etag = '"act"', hetag = "5", resource = "resources/1_act-a.png" }
files["/data/resources/1_act-a.png"] = png .. "a"
stored["1_act-a_small"] = { etag = '"act-s"', hetag = "6", resource = "resources/1_act-a_small.png" }
files["/data/resources/1_act-a_small.png"] = png .. "as"

r = getResource("proxy.resource?get", nil, { uri = ACT .. "1_act-a.png" })
check("saved activity icon: 200 with the PNG as binary payload",
  r.data.code == "200" and r.data.etag == '"act"' and r.data.hetag == "5" and
  r.binary == png .. "a" and r.data.resource == nil, encode(r))
r = getResource("proxy.resource?get", nil, { uri = ACT .. "1_act-a_small.png" })
check("saved activity icon thumbnail: served", r.data.code == "200" and r.binary == png .. "as", encode(r))
r = getResource("proxy.resource?get", nil, { uri = ACT .. "1_not-saved.png" })
check("activity icon the hub doesn't hold: 404", r.data.code == "404" and r.binary == nil, encode(r))
r = getResource("proxy.resource?get", nil, { uri = ACT .. "..%2F1_act-a.png" })
check("activity icon name outside [A-Za-z0-9_-]: blocked", r.data.code == "404" and r.binary == nil, encode(r))
r = getResource("proxy.resource?get", nil, { uri = ACT .. "sub/1_act-a.png" })
check("activity icon in a subfolder: blocked", r.data.code == "404" and r.binary == nil, encode(r))

-- Favorite channel logos: content-image://1.0/image/<uuid>.png;maxX=..;maxY=..
-- stored as ci_<uuid>.png, one file for every requested size.
stored["ci_0bab-11"] = { etag = '"logo"', hetag = "9", resource = "resources/ci_0bab-11.png" }
files["/data/resources/ci_0bab-11.png"] = png .. "l"
r = getResource("proxy.resource?get", nil, { uri = "content-image://1.0/image/0bab-11.png;maxX=54;maxY=54" })
check("saved channel logo with size hints: 200 with the PNG",
  r.data.code == "200" and r.data.etag == '"logo"' and r.binary == png .. "l" and
  r.data.uri == "content-image://1.0/image/0bab-11.png;maxX=54;maxY=54", encode(r))
r = getResource("proxy.resource?get", nil, { uri = "content-image://1.0/image/0bab-11.png" })
check("saved channel logo without size hints: served", r.data.code == "200" and r.binary == png .. "l", encode(r))
r = getResource("proxy.resource?get", nil, { uri = "content-image://1.0/image/ffff-00.png;maxX=54;maxY=54" })
check("channel logo the hub doesn't hold: 404", r.data.code == "404" and r.binary == nil, encode(r))
r = getResource("proxy.resource?get", nil, { uri = "content-image://1.0/image/..%2Fbg_1.png;maxX=54" })
check("channel logo name outside [A-Za-z0-9-]: blocked", r.data.code == "404" and r.binary == nil, encode(r))
r = getResource("proxy.resource?get", nil, { uri = "content-image://1.0/station/0bab-11/image;maxX=40;maxY=40" })
check("other content-image paths: blocked", r.data.code == "404" and r.binary == nil, encode(r))

-- Melodious turned off (/etc/melodious-off, and legacy /data/codex/melodious-off):
-- even with cloud_blocker.conf = "1" and restrictions/timezone files present,
-- zero engine.registerMessage overrides, unpatched http.request, zero
-- background tasks, and cloudapi/pubnub/packagemgr all start on newaddr.
local function runOffCase(markerPath)
  local offFiles = {
    [markerPath] = "off 20261111-120000",
    ["/data/codex/cloud_blocker.conf"] = "1",
    ["/data/codex/timezone.conf"] = "America/New_York\nEST5EDT,M3.2.0,M11.1.0",
    ["/data/codex/activity-restrictions.json"] = '{"activities":{"100":[{"days":["mon"],"start":"00:00","end":"24:00"}]}}',
  }
  local offHandlers, offTasks, cloudStarted, loadedTasks = {}, {}, {}, {}
  local origRequest = function() return "unpatched" end
  local offHttp = { request = origRequest }
  local origStartActivity = function() return "stock-start" end
  local heactivity = { startActivity = origStartActivity }

  for _, mod in ipairs({
    "system", "socket.http", "tasks.connectserver.core.engine", "tasks.mfg.core.mfgdata",
    "tasks.connectserver.transport.cloudapi", "tasks.connectserver.transport.pubnubwrapper",
    "tasks.connectserver.transport.packagemgr", "tasks.harmonyengine.apihandler.activity",
    "tasks.crashlog.apihandler.usagelog",
  }) do
    package.loaded[mod] = nil
  end

  local sentAddr = false
  package.preload["system"] = function()
    local s = anything()
    rawset(s, "io", {
      open = function(path)
        local body = offFiles[path]
        if not body then return nil end
        return { read = function() return body end, close = noop }
      end,
    })
    rawset(s, "addTask", function(name, fn)
      offTasks[#offTasks + 1] = name
      return name
    end)
    rawset(s, "loadTask", function(path)
      loadedTasks[#loadedTasks + 1] = path
      return path
    end)
    rawset(s, "isMessageRegistered", function() return true end)
    rawset(s, "uniqueId", function() return "uuid-1" end)
    rawset(s, "netlinkOpen", function()
      return {
        receive = function()
          if not sentAddr then
            sentAddr = true
            return { { family = "inet", label = "ath0", msgtype = "newaddr", address = "192.0.2.10" } }
          end
          error("STOP_NETLINK_LOOP")
        end,
        close = noop,
      }
    end)
    return s
  end
  package.preload["socket.http"] = function() return offHttp end
  package.preload["tasks.connectserver.core.engine"] = function()
    return {
      registerMessage = function(mime, _, fn)
        offHandlers[#offHandlers + 1] = mime
      end,
    }
  end
  package.preload["tasks.mfg.core.mfgdata"] = function() return { hasNetwork = true } end
  package.preload["tasks.crashlog.apihandler.usagelog"] = function() return anything() end
  for _, spec in ipairs({
    { key = "cloudapi", mod = "tasks.connectserver.transport.cloudapi" },
    { key = "pubnub", mod = "tasks.connectserver.transport.pubnubwrapper" },
    { key = "packagemgr", mod = "tasks.connectserver.transport.packagemgr" },
  }) do
    package.preload[spec.mod] = function()
      return {
        start = function()
          cloudStarted[spec.key] = (cloudStarted[spec.key] or 0) + 1
          return "task-" .. spec.key
        end,
      }
    end
  end
  package.loaded["tasks.harmonyengine.apihandler.activity"] = heactivity

  local ok, err = pcall(assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua")))
  assert(not ok and tostring(err):find("STOP_NETLINK_LOOP", 1, true), "unexpected exit: " .. tostring(err))
  return {
    handlers = offHandlers,
    http = offHttp,
    origRequest = origRequest,
    tasks = offTasks,
    cloudStarted = cloudStarted,
    loadedTasks = loadedTasks,
    heactivity = heactivity,
    origStartActivity = origStartActivity,
  }
end

local off = runOffCase("/etc/melodious-off")
check("melodious-off: 0 engine.registerMessage overrides",
  #off.handlers == 0, table.concat(off.handlers, ","))
check("melodious-off: socket.http.request stays unpatched",
  off.http.request == off.origRequest and off.http.__codexCloudGuard == nil)
check("melodious-off: 0 background tasks and startActivity unwrapped",
  #off.tasks == 0 and off.heactivity.startActivity == off.origStartActivity and
  off.heactivity.__codexTimeRestrictions == nil, table.concat(off.tasks, ","))
check("melodious-off: cloudapi, pubnub, and packagemgr all start despite cloud_blocker.conf=1",
  off.cloudStarted.cloudapi == 1 and off.cloudStarted.pubnub == 1 and
  off.cloudStarted.packagemgr == 1 and #off.loadedTasks == 5,
  encode(off.cloudStarted))

local legacyOff = runOffCase("/data/codex/melodious-off")
check("legacy /data/codex/melodious-off fallback: also skips guards/tasks and starts cloud",
  #legacyOff.handlers == 0 and legacyOff.http.request == legacyOff.origRequest and
  #legacyOff.tasks == 0 and legacyOff.cloudStarted.cloudapi == 1 and
  legacyOff.cloudStarted.pubnub == 1 and legacyOff.cloudStarted.packagemgr == 1)


-- Blank-hub boot fixes (#172): a string remoteId is rewritten as a number
-- before hbushttpserverconnector loads, and a genuinely absent
-- AutomationConfig is seeded so stock automation/main.lua cannot block
-- codexactivity (an automation plugin) from ever starting. Each case
-- reloads the script at boot (mfgData.hasNetwork = false) with its own
-- preference and resource managers and records every write.
local function runBootCase(opts)
  local files = { ["/data/codex/cloud_blocker.conf"] = opts.blocker or "1" }
  if opts.off then files["/etc/melodious-off"] = "off" end
  if opts.autoFile then files["/data/resources/AutomationConfig.json"] = "{}" end
  local prefSaves, resSaves = {}, {}
  local pref = {
    remoteId = opts.remoteId,
    accountId = opts.accountId,
    save = function(key, value)
      prefSaves[#prefSaves + 1] = { key = key, value = value }
    end,
  }
  local res = {
    getResource = function(name)
      if name == "AutomationConfig" and opts.storedAuto then
        return "200", '"etag-auto"', { id = "stored" }
      end
      return nil, "indexInfo not available for the resource " .. name
    end,
    getHubEtag = function(name)
      if name == "AutomationConfig" and opts.autoEtag then return "3" end
      return nil
    end,
    isAnySyncInProgress = function() return opts.syncing or false end,
    saveResource = function(mime, etag, body, name, _, hetag)
      resSaves[#resSaves + 1] =
        { mime = mime, etag = etag, body = body, name = name, hetag = hetag }
      return true
    end,
  }
  for _, mod in ipairs({
    "system", "socket.http", "socket", "tasks.connectserver.core.engine",
    "tasks.mfg.core.mfgdata", "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.session",
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync", "tasks.hal.core.hbus",
    "tasks.connectserver.core.utils",
  }) do
    package.loaded[mod] = nil
  end
  package.preload["system"] = function()
    local s = anything()
    rawset(s, "io", {
      open = function(path)
        local body = files[path]
        if not body then return nil end
        return { read = function() return body end, close = noop }
      end,
    })
    rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
    rawset(s, "uuid", function() return "12345678-1234-4234-a234-1234567890ab" end)
    return s
  end
  package.preload["tasks.harmonywebservices.core.preferencemanager"] =
    function() return pref end
  package.preload["tasks.harmonywebservices.core.resourcemanager"] =
    function() return res end
  package.preload["tasks.mfg.core.mfgdata"] =
    function() return { hasNetwork = false } end
  package.preload["tasks.connectserver.core.engine"] =
    function() return { registerMessage = noop } end
  package.preload["socket.http"] = function() return { request = noop } end
  package.preload["socket"] = function() return anything() end
  package.preload["tasks.hal.core.hbus"] =
    function() return { instance = function() return anything() end } end
  package.preload["tasks.connectserver.core.utils"] = function()
    return {
      createResponse = function(cmd, code, msg, data)
        return { cmd = cmd, code = code, msg = msg, data = data }
      end,
      fixHbusData = noop,
    }
  end
  for _, name in ipairs({
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync",
    "tasks.harmonywebservices.core.session",
  }) do
    package.preload[name] = function() return anything() end
  end

  local ok, err = pcall(assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua")))
  assert(ok, "boot case failed to load: " .. tostring(err))
  return { pref = pref, prefSaves = prefSaves, resSaves = resSaves }
end

local boot = runBootCase({ remoteId = "20264150", accountId = "12345" })
check("string remoteId: rewritten as a number at boot",
  #boot.prefSaves == 1 and boot.prefSaves[1].key == "remoteId" and
  type(boot.prefSaves[1].value) == "number" and boot.prefSaves[1].value == 20264150 and
  boot.pref.remoteId == 20264150, encode(boot.prefSaves))
check("missing AutomationConfig: seeded once at boot",
  #boot.resSaves == 1 and boot.resSaves[1].name == "AutomationConfig" and
  boot.resSaves[1].mime == "application/json" and boot.resSaves[1].hetag == "1" and
  type(boot.resSaves[1].etag) == "string" and boot.resSaves[1].etag ~= "",
  encode(boot.resSaves))
local autoBody = #boot.resSaves == 1 and tostring(boot.resSaves[1].body) or ""
check("seeded AutomationConfig: id, XMPP flag and account uri",
  autoBody:find('"id":"20264150"', 1, true) ~= nil and
  autoBody:find('"enableXMPP":1', 1, true) ~= nil and
  autoBody:find('"account_uri":"harmony://Account/12345"', 1, true) ~= nil, autoBody)
local objectsOk = true
for _, key in ipairs({ "devices", "programs", "maps", "scenes", "scenes2", "groups", "gateways", "unknownDevices" }) do
  if not autoBody:find('"' .. key .. '":{}', 1, true) or
      autoBody:find('"' .. key .. '":[]', 1, true) then
    objectsOk = false
  end
end
check("seeded AutomationConfig: the 8 collections are objects, not arrays",
  objectsOk, autoBody)

boot = runBootCase({ remoteId = "20264150" })
autoBody = #boot.resSaves == 1 and tostring(boot.resSaves[1].body) or ""
check("seeded AutomationConfig without an accountId: hub-local account uri",
  #boot.resSaves == 1 and
  autoBody:find('"account_uri":"harmony://Account/hub-local-20264150"', 1, true) ~= nil,
  autoBody)

boot = runBootCase({ remoteId = 20264150 })
check("numeric remoteId: left alone", #boot.prefSaves == 0, encode(boot.prefSaves))

boot = runBootCase({ remoteId = "not-a-number" })
check("non-numeric remoteId: left alone", #boot.prefSaves == 0, encode(boot.prefSaves))

boot = runBootCase({ remoteId = "0" })
check("zero remoteId: left alone (not a positive integer)",
  #boot.prefSaves == 0, encode(boot.prefSaves))

boot = runBootCase({})
check("missing remoteId: left alone", #boot.prefSaves == 0, encode(boot.prefSaves))

boot = runBootCase({ remoteId = 20264150, storedAuto = true })
check("AutomationConfig in the resource index: never overwritten",
  #boot.resSaves == 0, encode(boot.resSaves))

boot = runBootCase({ remoteId = 20264150, autoFile = true })
check("AutomationConfig.json on disk: never overwritten",
  #boot.resSaves == 0, encode(boot.resSaves))

boot = runBootCase({ remoteId = 20264150, autoEtag = true })
check("AutomationConfig hub etag present: never overwritten",
  #boot.resSaves == 0, encode(boot.resSaves))

boot = runBootCase({ remoteId = 20264150, syncing = true })
check("sync in progress: AutomationConfig is not seeded",
  #boot.resSaves == 0, encode(boot.resSaves))

boot = runBootCase({ remoteId = "20264150", blocker = "0" })
check("blocker off: AutomationConfig is not seeded",
  #boot.resSaves == 0, encode(boot.resSaves))
check("blocker off: a string remoteId is still normalized",
  #boot.prefSaves == 1 and boot.prefSaves[1].value == 20264150, encode(boot.prefSaves))

boot = runBootCase({ remoteId = "20264150", off = true })
check("melodious-off: remoteId untouched and nothing seeded",
  #boot.prefSaves == 0 and #boot.resSaves == 0 and boot.pref.remoteId == "20264150",
  encode(boot.prefSaves))

-- Firmware 4.11.6 (#176): its session module has no getIp/setIp, system has
-- no uniqueId, tasks.crashlog.apihandler.usagelog doesn't exist and the HAL
-- HTTP task is httpserverconnector.lua. Each case reloads the script with
-- either those stubs (stock = false) or 4.15.600's (stock = true) and
-- records the tasks it loads. With network = true a Wi-Fi newaddr and
-- deladdr go through the netlink loop before it is stopped.
local HAL_4156 = "tasks/connectserver/transport/halhttpserverconnector.lua"
local HAL_4116 = "tasks/connectserver/transport/httpserverconnector.lua"
local function runFirmwareCase(opts)
  local caseFiles = { ["/data/codex/cloud_blocker.conf"] = "1" }
  if opts.stock then caseFiles["/opt/luaworks/" .. HAL_4156] = "-- stock" end
  local loaded, usageCalls = {}, {}
  local session, usageLog = {}, nil
  local stockFns = {}
  if opts.stock then
    stockFns.getIp = function() return nil end
    stockFns.setIp = function() end
    stockFns.uniqueId = function() return "uuid-stock" end
    session.getIp, session.setIp = stockFns.getIp, stockFns.setIp
    usageLog = setmetatable({
      setUniqueId = function(kind, id) usageCalls[#usageCalls + 1] = "setUniqueId " .. kind end,
    }, { __index = function() return noop end })
  end
  local events = {
    { family = "inet", label = "ath0", msgtype = "newaddr", address = "192.0.2.10" },
    { family = "inet", label = "ath0", msgtype = "deladdr", address = "192.0.2.10" },
  }
  for _, mod in ipairs({
    "system", "socket.http", "socket", "tasks.connectserver.core.engine",
    "tasks.mfg.core.mfgdata", "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.session", "tasks.crashlog.apihandler.usagelog",
    "tasks.connectserver.transport.cloudapi", "tasks.connectserver.transport.pubnubwrapper",
    "tasks.connectserver.transport.packagemgr",
  }) do
    package.loaded[mod] = nil
    package.preload[mod] = nil
  end
  local systemModule
  package.preload["system"] = function()
    local s = setmetatable({}, { __index = function(_, key)
      if key == "uniqueId" then return nil end -- 4.11.6: absent
      return noop
    end })
    rawset(s, "io", {
      open = function(path)
        local body = caseFiles[path]
        if not body then return nil end
        return { read = function() return body end, close = noop }
      end,
    })
    rawset(s, "getFirmwareVersion", function() return opts.stock and "4.15.600" or "4.11.6" end)
    rawset(s, "uuid", function() return "12345678-1234-4234-a234-1234567890ab" end)
    rawset(s, "isMessageRegistered", function() return true end)
    rawset(s, "loadTask", function(path) loaded[#loaded + 1] = path return path end)
    if stockFns.uniqueId then rawset(s, "uniqueId", stockFns.uniqueId) end
    rawset(s, "netlinkOpen", function()
      local next = 0
      return {
        receive = function()
          next = next + 1
          if events[next] then return { events[next] } end
          error("STOP_NETLINK_LOOP")
        end,
        close = noop,
      }
    end)
    systemModule = s
    return s
  end
  package.preload["tasks.harmonywebservices.core.session"] = function() return session end
  if usageLog then
    package.preload["tasks.crashlog.apihandler.usagelog"] = function() return usageLog end
  end
  package.preload["tasks.harmonywebservices.core.preferencemanager"] =
    function() return { remoteId = 20264150, save = noop } end
  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    return {
      getResource = function() return "200", '"etag"', { id = "stored" } end,
      getHubEtag = noop, isAnySyncInProgress = function() return false end, saveResource = noop,
    }
  end
  package.preload["tasks.mfg.core.mfgdata"] = function() return { hasNetwork = opts.network or false } end
  package.preload["tasks.connectserver.core.engine"] = function() return { registerMessage = noop } end
  package.preload["socket.http"] = function() return { request = noop } end
  package.preload["socket"] = function() return anything() end

  local ok, err = pcall(assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua")))
  if opts.network and not ok and tostring(err):find("STOP_NETLINK_LOOP", 1, true) then
    ok, err = true, nil
  end
  local function hasTask(path)
    for _, p in ipairs(loaded) do if p == path then return true end end
    return false
  end
  return {
    ok = ok, err = err, session = session, system = systemModule, stockFns = stockFns,
    hasTask = hasTask, loaded = loaded, usageCalls = usageCalls,
  }
end

local fw = runFirmwareCase({})
check("4.11.6 compat: the script loads with 4.11.6's modules", fw.ok, fw.err)
local ipRoundTrip = false
if type(fw.session.getIp) == "function" and type(fw.session.setIp) == "function" then
  fw.session.setIp("192.0.2.10")
  local set = fw.session.getIp()
  fw.session.setIp(nil)
  ipRoundTrip = set == "192.0.2.10" and fw.session.getIp() == nil
end
check("4.11.6 compat: session.getIp returns what session.setIp was given, and nil after setIp(nil)",
  ipRoundTrip)
local idA = fw.system and type(fw.system.uniqueId) == "function" and fw.system.uniqueId()
local idB = fw.system and type(fw.system.uniqueId) == "function" and fw.system.uniqueId()
check("4.11.6 compat: system.uniqueId returns a different non-empty string each call",
  type(idA) == "string" and idA ~= "" and type(idB) == "string" and idA ~= idB,
  tostring(idA) .. " " .. tostring(idB))
check("4.11.6 compat: the HAL task loads from httpserverconnector.lua",
  fw.hasTask(HAL_4116) and not fw.hasTask(HAL_4156), table.concat(fw.loaded, ","))

fw = runFirmwareCase({ network = true })
check("4.11.6 compat: a Wi-Fi newaddr and deladdr go through without the usagelog module",
  fw.ok and fw.hasTask(HAL_4116) and fw.session.getIp() == nil, fw.err)

fw = runFirmwareCase({ stock = true, network = true })
check("4.15.600: session.getIp/setIp, system.uniqueId and the stock usagelog are left as they are",
  fw.ok and fw.session.getIp == fw.stockFns.getIp and fw.session.setIp == fw.stockFns.setIp and
  fw.system.uniqueId == fw.stockFns.uniqueId and #fw.usageCalls == 1 and
  fw.usageCalls[1] == "setUniqueId wifi", tostring(fw.err) .. " " .. table.concat(fw.usageCalls, ","))
check("4.15.600: the HAL task still loads from halhttpserverconnector.lua",
  fw.hasTask(HAL_4156) and not fw.hasTask(HAL_4116), table.concat(fw.loaded, ","))

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
