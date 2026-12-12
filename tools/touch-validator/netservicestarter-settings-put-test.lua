-- LuaJIT test: a remote's own Settings save over proxy.resource?put, in
-- payload/scripts/netservicestarter.lua (#412, extended by #473).
--
-- The remote's own choices live in the device-settings resource
-- (Settings.json): TwelveHourClock (SettingId 3, kept since #412) and, since
-- #473, ScreenBrightness (4), ScreenTimeout (5), ScreenLockFlag (11),
-- EditLock (12), KeyBrightness (13), AccelFlag (16) and TimeZoneFlag (17).
-- A screen remote writes them back with a put when the user changes one on
-- the remote, but the offline guard used to ack every put without storing
-- anything (the clock excepted after #412), so every wake-and-sync
-- re-served the hub's old values and the choices never stuck. The guard
-- must now keep those entries: merge the put's Values into the local
-- Settings through resMgr (new etag, hetag advanced, reported back in the
-- 204), leave hub-owned entries (UserImages 1, BackgroundImage 2,
-- IsWiFiEnabled 6) out, and keep swallowing every other put exactly as
-- before. Nothing is queued for the cloud and no hub-sync-conflict is
-- raised, and no put is stored while a sync is in progress (a save then
-- would land in the sync's tmp folder).
--
-- Loads the script with stubbed hub modules (cloud blocker on), captures
-- the handlers it registers, and drives proxy.resource?put and
-- proxy.resource?get against a fake resource store seeded with a
-- Hub-1-shaped Settings. Also checks the blank-hub seed never overwrites
-- a stored choice: after a put stored "false", a reload in mode 3 (the
-- boot path that seeds Settings only when absent) writes nothing.
-- No hub is contacted and nothing is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-settings-put-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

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

local function noop() return nil end
local function anything()
  return setmetatable({}, { __index = function() return noop end })
end

local JSON_NULL = {}
local function encodeJson(v)
  local t = type(v)
  if t == "string" then
    return '"' .. v:gsub('[%c"\\]', function(c)
      return string.format("\\u%04x", c:byte())
    end) .. '"'
  end
  if t == "number" or t == "boolean" then return tostring(v) end
  if t ~= "table" or v == JSON_NULL then return "null" end
  if #v > 0 or next(v) == nil then
    local parts = {}
    for i = 1, #v do parts[i] = encodeJson(v[i]) end
    return "[" .. table.concat(parts, ",") .. "]"
  end
  local keys = {}
  for k in pairs(v) do keys[#keys + 1] = k end
  table.sort(keys)
  local parts = {}
  for _, k in ipairs(keys) do
    parts[#parts + 1] = encodeJson(k) .. ":" .. encodeJson(v[k])
  end
  return "{" .. table.concat(parts, ",") .. "}"
end

local function decodeJson(text)
  local pos, len = 1, #text
  local parseValue
  local function skipWs()
    while pos <= len and text:sub(pos, pos):match("%s") do pos = pos + 1 end
  end
  local function parseString()
    pos = pos + 1
    local out = {}
    while pos <= len do
      local c = text:sub(pos, pos)
      if c == '"' then
        pos = pos + 1
        return table.concat(out)
      elseif c == "\\" then
        local n = text:sub(pos + 1, pos + 1)
        if n == "u" then
          local code = tonumber(text:sub(pos + 2, pos + 5), 16) or 63
          if code < 128 then
            out[#out + 1] = string.char(code)
          elseif code < 2048 then
            out[#out + 1] = string.char(192 + math.floor(code / 64),
              128 + (code % 64))
          else
            out[#out + 1] = string.char(224 + math.floor(code / 4096),
              128 + (math.floor(code / 64) % 64), 128 + (code % 64))
          end
          pos = pos + 6
        else
          local escapes = { n = "\n", t = "\t", r = "\r", b = "\b", f = "\f" }
          out[#out + 1] = escapes[n] or n
          pos = pos + 2
        end
      else
        out[#out + 1] = c
        pos = pos + 1
      end
    end
    error("unterminated JSON string")
  end
  local function parseObject()
    pos = pos + 1
    local t = {}
    skipWs()
    if text:sub(pos, pos) == "}" then pos = pos + 1 return t end
    while true do
      skipWs()
      local key = parseString()
      skipWs()
      pos = pos + 1
      t[key] = parseValue()
      skipWs()
      local d = text:sub(pos, pos)
      pos = pos + 1
      if d == "}" then return t end
    end
  end
  local function parseArray()
    pos = pos + 1
    local t = {}
    skipWs()
    if text:sub(pos, pos) == "]" then pos = pos + 1 return t end
    while true do
      t[#t + 1] = parseValue()
      skipWs()
      local d = text:sub(pos, pos)
      pos = pos + 1
      if d == "]" then return t end
    end
  end
  parseValue = function()
    skipWs()
    local c = text:sub(pos, pos)
    if c == "{" then return parseObject()
    elseif c == "[" then return parseArray()
    elseif c == '"' then return parseString()
    elseif text:sub(pos, pos + 3) == "true" then pos = pos + 4 return true
    elseif text:sub(pos, pos + 4) == "false" then pos = pos + 5 return false
    elseif text:sub(pos, pos + 3) == "null" then pos = pos + 4 return JSON_NULL
    else
      local s = text:match("^%-?%d+[%d%.eE%+%-]*", pos)
      pos = pos + #s
      return tonumber(s)
    end
  end
  return parseValue()
end

local files = { ["/data/codex/cloud_blocker.conf"] = "1" }
local fakeIo = {
  open = function(path)
    local body = files[path]
    if not body then return nil end
    local pos = 1
    return {
      read = function(_, fmt)
        if fmt ~= "*l" then return body end
        if pos > #body then return nil end
        local nl = body:find("\n", pos, true)
        local line = body:sub(pos, (nl or #body + 1) - 1)
        pos = (nl or #body) + 1
        return line
      end,
      write = noop,
      seek = function(_, whence) return whence == "end" and #body or 0 end,
      close = noop,
    }
  end,
}

-- The fake resource store. saveResource decodes text bodies the way the
-- stock manager's utils.write(..., true) does, so what offlineResourceGet
-- serves afterwards is what a real save would have kept.
local stored, saves = {}, {}
local syncing = false
local resMgrStub = {
  getResource = function(name)
    local entry = stored[name]
    if not entry then
      return nil, "indexInfo not available for the resource " .. tostring(name)
    end
    return "200", entry.etag, entry.resource
  end,
  getEtag = function(name) return stored[name] and stored[name].etag end,
  getHubEtag = function(name) return stored[name] and stored[name].hetag end,
  isAnySyncInProgress = function() return syncing end,
  saveResource = function(mime, etag, body, name, _, hetag)
    saves[#saves + 1] =
      { mime = mime, etag = etag, body = body, name = name, hetag = hetag }
    local resource = body
    if type(body) == "string" then
      local ok, decoded = pcall(decodeJson, body)
      resource = ok and decoded or body
    end
    stored[name] = { etag = etag, hetag = hetag, resource = resource }
    return true
  end,
}

local handlers = {}
local uuidCounter = 0
package.preload["system"] = function()
  local s = anything()
  rawset(s, "io", fakeIo)
  rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
  rawset(s, "uuid", function()
    uuidCounter = uuidCounter + 1
    return string.format("12345678-1234-4234-a234-%012d", uuidCounter)
  end)
  return s
end
package.preload["json"] = function()
  return { encode = encodeJson, decode = decodeJson, null = JSON_NULL }
end
package.preload["log"] = function()
  local logger = { notice = noop, error = noop, warning = noop,
    debug = noop, info = noop }
  return { logger = function() return logger end }
end
package.preload["tasks.hal.core.hbus"] = function()
  return { instance = function() return anything() end }
end
package.preload["socket.http"] = function() return { request = noop } end
package.preload["socket"] = function() return anything() end
package.preload["tasks.connectserver.core.utils"] = function()
  return {
    createResponse = function(cmd, code, msg, data, identity, binary)
      return { cmd = cmd, code = code, msg = msg, data = data,
        identity = identity, binary = binary }
    end,
    fixHbusData = noop,
  }
end
package.preload["tasks.connectserver.core.engine"] = function()
  return { registerMessage = function(mime, _, fn) handlers[mime] = fn end }
end
package.preload["tasks.mfg.core.mfgdata"] = function()
  return { hasNetwork = false }
end
package.preload["tasks.harmonywebservices.core.preferencemanager"] = function()
  return { mode = 0, remoteId = 6105026, accountId = "6105026", save = noop }
end
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return resMgrStub
end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function()
    return { tz = "EST5EDT,M3.2.0,M11.1.0", isSetupComplete = false,
      saveStateDigest = noop }
  end }
end
for _, name in ipairs({
  "tasks.harmonywebservices.apihandler.resource",
  "tasks.setup.apihandler.sync",
  "tasks.harmonywebservices.core.session",
  "tasks.harmonyengine.apihandler.harmonyengine",
  "tasks.setup.apihandler.firmware",
}) do
  package.preload[name] = function() return anything() end
end

-- A Hub-1-shaped Settings (TwelveHourClock "true", stock hetag), the way
-- the hub holds it before any remote put.
local function settingsBody(clock, timeout)
  return {
    RemoteName = "Harmony Touch",
    UserImageBucketUri = "https://example.invalid/UserImages/105/",
    DefaultImageBucketUri = "https://example.invalid/DefaultImages/105/",
    Settings = {
      { SettingId = 1, MaxCount = 5, MinCount = 0,
        Values = { "13279029_abc.png" }, Name = "UserImages",
        DefaultValue = JSON_NULL },
      { SettingId = 2, MaxCount = 1, MinCount = 0,
        Values = { "13279029_abc.png" }, Name = "BackgroundImage",
        DefaultValue = "default.png" },
      { SettingId = 3, MaxCount = 1, MinCount = 0, Values = { clock },
        Name = "TwelveHourClock", DefaultValue = "true" },
      { SettingId = 5, MaxCount = 1, MinCount = 0, Values = { timeout },
        Name = "ScreenTimeout", DefaultValue = JSON_NULL },
    },
  }
end

local function clockOf(resource)
  if type(resource) ~= "table" or type(resource.Settings) ~= "table" then
    return nil
  end
  for _, entry in ipairs(resource.Settings) do
    if type(entry) == "table" and entry.Name == "TwelveHourClock" then
      return entry.Values and entry.Values[1], entry
    end
  end
  return nil
end

local function entryOf(resource, name)
  if type(resource) ~= "table" or type(resource.Settings) ~= "table" then
    return nil
  end
  for _, entry in ipairs(resource.Settings) do
    if type(entry) == "table" and entry.Name == name then return entry end
  end
  return nil
end

local function settingsSaves()
  local out = {}
  for _, save in ipairs(saves) do
    if save.name == "Settings" then out[#out + 1] = save end
  end
  return out
end

stored.Settings = {
  etag = '"13bb05e1-d388-4024-28d2-8630840a07c5"', hetag = "966455558",
  resource = settingsBody("true", "29"),
}
stored.AutomationConfig = {
  etag = '"auto"', hetag = "3", resource = { id = "stored" },
}
stored.Context = { etag = '"ctx"', hetag = "5", resource = { Name = "hub" } }
stored.CapabilityList = {
  etag = '"cap"', hetag = "6", resource = { MaxActivities = JSON_NULL },
}
stored.ActivityList = {
  etag = '"act"', hetag = "42",
  resource = { Activities = { { ["Id-"] = 111, Name = "Watch" } } },
}

local chunk = assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua"))
chunk()

local putResource = handlers["proxy.resource?put"]
local getResource = handlers["proxy.resource?get"]
check("registers proxy.resource?put and proxy.resource?get",
  type(putResource) == "function" and type(getResource) == "function")
if type(putResource) ~= "function" or type(getResource) ~= "function" then
  print(string.format("%d/%d checks passed", count - failures, count))
  os.exit(1)
end

local SETTINGS_URI = "harmony://Account/6105026/Remote/6105026/Settings"

-- The remote's own save: 24-hour ("false") with a ScreenTimeout riding
-- along. The remote's own choices are kept (clock since #446; brightness,
-- timeout and the other remote preferences since #473): both values the
-- remote put are stored, in one save.
saves, syncing = {}, false
local r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI,
  etag = '"13bb05e1-d388-4024-28d2-8630840a07c5"', hetag = "966455558",
  resource = settingsBody("false", "99"),
})
local clock = clockOf(stored.Settings.resource)
local clockEntry = entryOf(stored.Settings.resource, "TwelveHourClock")
local timeoutEntry = entryOf(stored.Settings.resource, "ScreenTimeout")
local kept = settingsSaves()
check("settings put: 204 ack carrying the stored etag and advanced hetag",
  r.code == "200" and r.data.code == "204" and r.data.uri == SETTINGS_URI and
  #kept == 1 and r.data.etag == kept[1].etag and r.data.etag == stored.Settings.etag and
  r.data.hetag == "966455559" and r.data.hetag == stored.Settings.hetag,
  encodeJson(r.data) .. " saves=" .. #kept)
check("settings put: saved through resMgr as application/json under Settings",
  #kept == 1 and kept[1].mime == "application/json" and
  type(kept[1].etag) == "string" and kept[1].etag:match("^\"") ~= nil,
  encodeJson(kept))
check("settings put: TwelveHourClock \"false\" is stored",
  clock == "false" and clockEntry.SettingId == 3 and
  #clockEntry.Values == 1, encodeJson(stored.Settings.resource))
check("settings put: the remote's ScreenTimeout choice is kept too (#473)",
  timeoutEntry.Values[1] == "99", encodeJson(timeoutEntry))

-- The next sync serves the stored value, with the stored etag and hetag.
r = getResource("proxy.resource?get", "get", { uri = SETTINGS_URI })
check("next served settings carry the stored clock choice",
  r.code == "200" and r.data.code == "200" and
  r.data.etag == stored.Settings.etag and r.data.hetag == "966455559" and
  clockOf(r.data.resource) == "false", encodeJson(r.data))

-- The same put again (its recorded etag/hetag now stale): nothing changes,
-- nothing is re-saved, so the sync cannot loop on its own save.
saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI, etag = '"stale"', hetag = "966455558",
  resource = settingsBody("false", "99"),
})
check("repeated identical clock put: acked with the stored etag/hetag, not re-saved",
  r.data.code == "204" and r.data.etag == stored.Settings.etag and
  r.data.hetag == "966455559" and #settingsSaves() == 0 and
  clockOf(stored.Settings.resource) == "false", encodeJson(r.data))

-- Putting it back to 12-hour stores that too.
saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI, resource = settingsBody("true", "99"),
})
check("clock put back to \"true\": stored, hetag advanced again",
  r.data.code == "204" and r.data.hetag == "966455560" and
  clockOf(stored.Settings.resource) == "true" and #settingsSaves() == 1,
  encodeJson(r.data))

-- The same save as a JSON text body (the other shape a put can arrive in).
saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI, resource = encodeJson(settingsBody("false", "99")),
})
check("settings put as JSON text: decoded, stored, hetag advanced",
  r.data.code == "204" and r.data.hetag == "966455561" and
  clockOf(stored.Settings.resource) == "false", encodeJson(r.data))

-- A put with no usable clock choice is swallowed as before.
for i, bad in ipairs({
  { Values = {} },
  { Values = { "yes" } },
  { Values = { "false", "true" } },
}) do
  local body = settingsBody("false", "99")
  for _, entry in ipairs(body.Settings) do
    if entry.Name == "TwelveHourClock" then entry.Values = bad.Values end
  end
  saves = {}
  r = putResource("proxy.resource?put", "put", { uri = SETTINGS_URI, resource = body })
  check("unusable clock put #" .. i .. ": swallowed, stored choice untouched",
    r.data.code == "204" and #settingsSaves() == 0 and
    clockOf(stored.Settings.resource) == "false", encodeJson(r.data))
end

-- While a sync is in progress a save would land in the sync's tmp folder:
-- swallow the put instead of storing into the sync.
saves, syncing = {}, true
r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI, resource = settingsBody("true", "29"),
})
syncing = false
check("settings put during a sync: swallowed, not stored",
  r.data.code == "204" and #settingsSaves() == 0 and
  clockOf(stored.Settings.resource) == "false", encodeJson(r.data))

-- The remote's other own choices (#473): ScreenBrightness (4),
-- ScreenTimeout (5), ScreenLockFlag (11), EditLock (12), KeyBrightness
-- (13), AccelFlag (16) and TimeZoneFlag (17) are kept the same way, in one
-- save. UserImages (1), BackgroundImage (2) and IsWiFiEnabled (6) stay the
-- hub's: merging them would let a stale remote snapshot clobber a
-- background the web app just set.
local function fullSettingsBody(values)
  values = values or {}
  local function entry(id, name, fallback)
    local v = values[name .. "Values"] or { values[name] or fallback }
    return { SettingId = id, MaxCount = name == "UserImages" and 5 or 1, MinCount = 0,
      Values = v, Name = name, DefaultValue = JSON_NULL }
  end
  return {
    RemoteName = "Harmony Touch",
    Settings = {
      entry(1, "UserImages", "13279029_abc.png"),
      entry(2, "BackgroundImage", "13279029_abc.png"),
      entry(3, "TwelveHourClock", "false"),
      entry(4, "ScreenBrightness", "35"),
      entry(5, "ScreenTimeout", "99"),
      entry(6, "IsWiFiEnabled", "true"),
      entry(11, "ScreenLockFlag", "true"),
      entry(12, "EditLock", "false"),
      entry(13, "KeyBrightness", "35"),
      entry(16, "AccelFlag", "true"),
      entry(17, "TimeZoneFlag", "true"),
    },
  }
end
local function valueOf(name)
  local entry = entryOf(stored.Settings.resource, name)
  return entry and entry.Values and entry.Values[1]
end

local hetagBefore = stored.Settings.hetag
saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI,
  resource = fullSettingsBody({
    ScreenBrightness = "80", ScreenTimeout = "45", ScreenLockFlag = "false",
    EditLock = "true", KeyBrightness = "50", AccelFlag = "false",
    TimeZoneFlag = "false", IsWiFiEnabled = "false",
    BackgroundImage = "evil.png", UserImages = "evil.png",
  }),
})
local brightness = entryOf(stored.Settings.resource, "ScreenBrightness")
check("remote choices put: one save, new etag and hetag advanced by one",
  r.data.code == "204" and #settingsSaves() == 1 and
  r.data.etag == settingsSaves()[1].etag and r.data.etag == stored.Settings.etag and
  r.data.hetag == tostring(tonumber(hetagBefore) + 1) and
  r.data.hetag == stored.Settings.hetag,
  encodeJson(r.data) .. " saves=" .. #settingsSaves())
check("remote choices put: brightness, timeout and flags stored from the remote",
  valueOf("ScreenBrightness") == "80" and valueOf("ScreenTimeout") == "45" and
  valueOf("ScreenLockFlag") == "false" and valueOf("EditLock") == "true" and
  valueOf("KeyBrightness") == "50" and valueOf("AccelFlag") == "false" and
  valueOf("TimeZoneFlag") == "false" and valueOf("TwelveHourClock") == "false",
  encodeJson(stored.Settings.resource))
check("remote choices put: an entry the hub lacked is appended whole",
  brightness ~= nil and brightness.SettingId == 4 and brightness.Name == "ScreenBrightness" and
  #brightness.Values == 1, encodeJson(brightness or {}))
check("remote choices put: hub-owned entries are not merged (1, 2 and 6)",
  valueOf("BackgroundImage") == "13279029_abc.png" and
  valueOf("UserImages") == "13279029_abc.png" and
  entryOf(stored.Settings.resource, "IsWiFiEnabled") == nil,
  encodeJson(stored.Settings.resource))

-- The same choices again: nothing changes, nothing is re-saved.
saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI,
  resource = fullSettingsBody({
    ScreenBrightness = "80", ScreenTimeout = "45", ScreenLockFlag = "false",
    EditLock = "true", KeyBrightness = "50", AccelFlag = "false",
    TimeZoneFlag = "false", IsWiFiEnabled = "false",
    BackgroundImage = "evil.png", UserImages = "evil.png",
  }),
})
check("repeated remote choices: acked with the stored etag/hetag, not re-saved",
  r.data.code == "204" and #settingsSaves() == 0 and
  r.data.etag == stored.Settings.etag and r.data.hetag == stored.Settings.hetag,
  encodeJson(r.data))

-- Unusable values ride along in a put: those entries are skipped, the
-- usable ones in the same put are still kept.
saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI,
  resource = fullSettingsBody({
    ScreenBrightnessValues = { "" }, KeyBrightnessValues = { string.rep("x", 65) },
    AccelFlagValues = { 123 }, ScreenTimeout = "60",
  }),
})
check("unusable remote choices: skipped, usable ones in the same put kept",
  #settingsSaves() == 1 and valueOf("ScreenTimeout") == "60" and
  valueOf("ScreenBrightness") == "80" and valueOf("KeyBrightness") == "50" and
  valueOf("AccelFlag") == "false", encodeJson(stored.Settings.resource))

-- The clock stays strict: an unusable clock value is not kept, and does
-- not stop the other choices in the same put.
saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI,
  resource = fullSettingsBody({
    TwelveHourClock = "yes", ScreenBrightness = "80", ScreenTimeout = "61",
    ScreenLockFlag = "false", EditLock = "true", KeyBrightness = "50",
    AccelFlag = "false", TimeZoneFlag = "false",
  }),
})
check("unusable clock in a choices put: clock kept, timeout still stored",
  #settingsSaves() == 1 and valueOf("TwelveHourClock") == "false" and
  valueOf("ScreenTimeout") == "61", encodeJson(stored.Settings.resource))

-- A put that changes only hub-owned entries changes nothing here.
saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI,
  resource = fullSettingsBody({
    ScreenBrightness = "80", ScreenLockFlag = "false", EditLock = "true",
    KeyBrightness = "50", AccelFlag = "false", TimeZoneFlag = "false",
    ScreenTimeout = "61", BackgroundImage = "other.png", IsWiFiEnabled = "false",
  }),
})
check("hub-owned-only changes: swallowed, nothing saved",
  r.data.code == "204" and #settingsSaves() == 0 and
  valueOf("BackgroundImage") == "13279029_abc.png", encodeJson(r.data))

-- A non-settings put is still swallowed whole (no save of any kind).
saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = "harmony://Account/6105026/ActivityList", etag = '"act"',
  hetag = "42",
  resource = { Activities = { { ["Id-"] = 111, Name = "Watch" } } },
})
check("activity put: still swallowed and acked with the stored etag/hetag",
  r.data.code == "204" and r.data.etag == '"act"' and r.data.hetag == "42" and
  #saves == 0, encodeJson(r.data) .. " saves=" .. #saves)

saves = {}
r = putResource("proxy.resource?put", "put", {
  uri = "harmony://Account/6105026/SomethingElse",
  resource = { anything = true },
})
check("unknown-resource put: still swallowed",
  r.data.code == "204" and #saves == 0, encodeJson(r.data))

r = putResource("proxy.resource?put", "put", {
  uri = SETTINGS_URI, resource = "not json at all",
})
check("malformed settings put: swallowed, stored choice untouched",
  r.data.code == "204" and clockOf(stored.Settings.resource) == "false",
  encodeJson(r.data))

-- The blank-hub seed (mode 3 boot path) writes only genuinely absent
-- resources: with the stored "false" choice present it must save nothing.
files["/data/resources/Context.json"] = "{}"
files["/data/resources/Settings.json"] = "{}"
files["/data/resources/CapabilityList.json"] = "{}"
files["/data/resources/AutomationConfig.json"] = "{}"
package.loaded["tasks.harmonywebservices.core.preferencemanager"] = nil
package.preload["tasks.harmonywebservices.core.preferencemanager"] = function()
  return { mode = 3, remoteId = 6105026, accountId = "6105026",
    language = "en-US", name = "Harmony Hub", email = "hub@local",
    save = noop }
end
saves = {}
local ok, err = pcall(chunk)
check("mode-3 reload with Settings stored: the chunk loads", ok, err)
check("blank-hub seed: a stored clock choice is never overwritten",
  #saves == 0 and clockOf(stored.Settings.resource) == "false",
  "saves=" .. #saves .. " " .. encodeJson(saves))

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
