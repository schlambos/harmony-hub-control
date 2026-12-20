-- Stock-engine proof for the #308 follow-up (Bluetooth pairing-record repair):
-- Loads Logitech's stock harmonyengine/main.lua + common/preferences.lua from
-- re/luaworks/ (when present locally; skipped in CI where re/ is untracked)
-- with stubs for the resource reader, sync proxy, HAL and system runtime, and
-- proves the reload path the repair now uses:
--
-- 1. The engine starts and its initial postLoad applies only the DeviceList
--    fallback address; the settings file has no btAddresses yet.
-- 2. An external writer (codex_webui's repair) then writes btAddresses into
--    the settings file. The engine does NOT see it yet: nothing re-reads the
--    file in harmonyengine except postLoad, so its in-memory device keeps the
--    stale fallback address. (This is the "second reboot" state way-lo hit.)
-- 3. A config_new {"DeviceList"} table message -- exactly what codexactivity
--    sends when codex_webui leaves "DeviceList" in /data/codex/reload_resources
--    after writing the file -- makes stock main.lua reload DeviceList and run
--    postLoad, which re-reads the settings file, applies the repaired
--    btAddresses entry to the in-memory device, and saves the map back
--    (pruning the entry for the unknown device 999). No reboot.
--
-- Run from repo root:
--   luajit tools/touch-validator/stock-engine-bt-repair-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local function fileExists(path)
  local f = io.open(path, "r")
  if f then f:close() return true end
  return false
end

local candidates = {
  repoRoot .. "/re/luaworks",
  repoRoot .. "/../re/luaworks",
}
local envDir = os.getenv("STOCK_LUAWORKS_DIR")
if envDir and envDir ~= "" then
  table.insert(candidates, 1, envDir)
end
local reRoot
for _, dir in ipairs(candidates) do
  if dir and fileExists(dir .. "/tasks/harmonyengine/main.lua") then
    reRoot = dir
    break
  end
end

if not reRoot then
  print("SKIP: re/luaworks not present in this checkout")
  os.exit(0)
end

package.path = reRoot .. "/?.lua;" .. package.path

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

local noop = function() end
local NULL = setmetatable({}, { __tostring = function() return "null" end })

-- Stock Lua runtime extensions main.lua relies on (works.table).
table.contains = function(t, v)
  for _, x in ipairs(t) do if x == v then return true end end
  return false
end
table.delete = function(t, v)
  for i = #t, 1, -1 do
    if t[i] == v then table.remove(t, i) return true end
  end
  return false
end

-- Minimal JSON codec for the settings fixture (stock engine uses a C json
-- module; the shape here is flat objects, strings and one number).
local json = {}
do
  local function parseString(s, i)
    local out, j = {}, i + 1
    while j <= #s do
      local c = s:sub(j, j)
      if c == '"' then return table.concat(out), j + 1 end
      if c == "\\" then
        local e = s:sub(j + 1, j + 1)
        if e == "n" then out[#out + 1] = "\n"
        elseif e == "t" then out[#out + 1] = "\t"
        elseif e == "r" then out[#out + 1] = "\r"
        elseif e == "u" then
          out[#out + 1] = utf8 and utf8.char(tonumber(s:sub(j + 2, j + 5), 16) or 63) or "?"
          j = j + 4
        else out[#out + 1] = e end
        j = j + 2
      else
        out[#out + 1] = c
        j = j + 1
      end
    end
    error("unterminated string")
  end
  local parseValue
  local function skipWs(s, i)
    while s:sub(i, i):match("%s") do i = i + 1 end
    return i
  end
  parseValue = function(s, i)
    i = skipWs(s, i)
    local c = s:sub(i, i)
    if c == "{" then
      local t, j = {}, i + 1
      j = skipWs(s, j)
      if s:sub(j, j) == "}" then return t, j + 1 end
      while true do
        local k
        k, j = parseString(s, skipWs(s, j))
        j = skipWs(s, j)
        assert(s:sub(j, j) == ":")
        local v
        v, j = parseValue(s, j + 1)
        t[k] = v
        j = skipWs(s, j)
        if s:sub(j, j) == "}" then return t, j + 1 end
        assert(s:sub(j, j) == ",")
        j = j + 1
      end
    elseif c == "[" then
      local t, j = {}, i + 1
      j = skipWs(s, j)
      if s:sub(j, j) == "]" then return t, j + 1 end
      while true do
        local v
        v, j = parseValue(s, j)
        t[#t + 1] = v
        j = skipWs(s, j)
        if s:sub(j, j) == "]" then return t, j + 1 end
        assert(s:sub(j, j) == ",")
        j = j + 1
      end
    elseif c == '"' then
      return parseString(s, i)
    elseif s:sub(i, i + 3) == "true" then
      return true, i + 4
    elseif s:sub(i, i + 4) == "false" then
      return false, i + 5
    elseif s:sub(i, i + 3) == "null" then
      return NULL, i + 4
    else
      local num = s:match("^%-?%d+[%d%.eE%+%-]*", i)
      assert(num, "bad json at " .. i)
      return tonumber(num), i + #num
    end
  end
  json.decode = function(s)
    local v = parseValue(s, 1)
    return v
  end
  local encodeValue
  encodeValue = function(v)
    if v == NULL then return "null" end
    local tv = type(v)
    if tv == "string" then
      return '"' .. v:gsub('[%z\1-\31\\"]', function(c)
        if c == '"' then return '\\"' end
        if c == "\\" then return "\\\\" end
        return string.format("\\u%04x", c:byte())
      end) .. '"'
    elseif tv == "number" or tv == "boolean" then
      return tostring(v)
    elseif tv == "table" then
      local isArray = #v > 0
      if isArray then
        local parts = {}
        for i = 1, #v do parts[#parts + 1] = encodeValue(v[i]) end
        return "[" .. table.concat(parts, ",") .. "]"
      end
      local parts = {}
      for k, x in pairs(v) do
        parts[#parts + 1] = encodeValue(tostring(k)) .. ":" .. encodeValue(x)
      end
      return "{" .. table.concat(parts, ",") .. "}"
    end
    return "null"
  end
  json.encode = encodeValue
end
package.preload["json"] = function() return json end

-- Virtual /data/luaworks tree behind stock works.system file access, as used
-- by the real common/preferences.lua.
local vfs = {
  ["luaworks/harmonyengine/settings"] = '{"other":1}\n',
}
package.preload["works.system"] = function()
  return {
    fileExists = function(file, folder) return vfs[folder .. "/" .. file] ~= nil end,
    loadDataFile = function(file, folder) return vfs[folder .. "/" .. file] end,
    saveDataFile = function(file, data, folder)
      vfs[folder .. "/" .. file] = data
      return true, #data
    end,
  }
end

local bit = require("bit")
package.preload["bit"] = function() return bit end

package.preload["log"] = function()
  local logger = setmetatable({ loggly = {} }, { __index = function() return noop end })
  return { logger = function() return logger end }
end

-- Device 201 as the stock reader would build it from DeviceList: the
-- DeviceList BTAddress is only a fallback (userconfigreader.lua:619-620).
local STALE = "10:00:00:00:00:01"
local REPAIRED = "AA:BB:CC:DD:EE:01"
local function freshDevices()
  return {
    ["201"] = {
      id = "201", transport = 32, manufacturer = "Microsoft", model = "WindowsPC",
      properties = { btAddress = STALE },
      commands = {}, states = { Power = { changeActions = {} } },
    },
  }
end

package.preload["tasks.harmonywebservices.proxy.sync"] = function()
  return {
    getDevice = function() return {} end,
    getActivity = function() return {} end,
    getButtonMap = function() return {} end,
    getProtocol = function() return {} end,
    getAutomationConfig = function() return nil end,
    getContext = function() return nil end,
  }
end
package.preload["tasks.harmonyengine.loader.userconfigreader"] = function()
  return {
    getDevicesConfiguration = function() return freshDevices() end,
    getActivitiesConfiguration = function() return {} end,
    getButtonMaps = function() return {} end,
    getProtocols = function() return {} end,
    getAutomationConfiguration = function() return {} end,
  }
end
package.preload["tasks.harmonyengine.model.account"] = function()
  return function()
    return { devices = {}, activities = {}, buttonMaps = {}, protocols = {},
             currentActivityId = "-1" }
  end
end
package.preload["tasks.harmonyengine.model.activity"] = function()
  return function() return { powerActions = {} } end
end
package.preload["tasks.harmonyengine.model.action"] = function()
  return function() return { name = "SetValue", parameters = {} } end
end
package.preload["tasks.harmonyengine.core.backwardcompatibility"] = function()
  return { check = noop }
end
package.preload["tasks.harmonyengine.apihandler.activity"] = function()
  return { setKeyboardDevice = noop }
end
package.preload["tasks.hal.core.utils"] = function()
  return { resetHidDeviceState = noop, setLedAction = function(a) return a end }
end
package.preload["tasks.automation.core.hamanager"] = function()
  return { updateAutomationConfig = noop }
end
package.preload["tasks.hal.core.hbus"] = function()
  return { instance = function() return { command = function() return nil end } end }
end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function()
    return { saveStateDigest = noop, activityId = "-1", stateVersion = 1,
             activityStatus = 0, runningZoneList = {} }
  end }
end
package.preload["tasks.harmonywebservices.core.preferencemanager"] = function()
  return { mode = 3 }
end
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return { isAnySyncInProgress = function() return false end, syncInProgress = false }
end
local capturedAccount
package.preload["tasks.harmonywebservices.core.session"] = function()
  return {
    setAccount = function(a) capturedAccount = a end,
    getAccount = function() return capturedAccount end,
  }
end
package.preload["tasks.connectserver.apihandler.ssdp"] = function()
  return { instance = function()
    return { lastScanResults = function() return {} end }
  end }
end
package.preload["lfs"] = function()
  return {
    attributes = function() return nil end,
    mkdir = noop,
    dir = function() return function() return nil end end,
  }
end

-- Scripted engine message loop: snapshot the in-memory btAddress at each
-- delivery point, write the repaired settings file between the initial load
-- and the reload, then stop the (otherwise endless) stock loop with a
-- sentinel error the pcall below recognises.
local snapshots, broadcasts = {}, {}
local yieldCalls = 0
local function snapshot(tag)
  local dev = capturedAccount and capturedAccount.devices["201"]
  snapshots[#snapshots + 1] = { tag = tag, btAddress = dev and dev.properties.btAddress }
end
local function yieldMessage()
  yieldCalls = yieldCalls + 1
  if yieldCalls == 1 then
    snapshot("after-initial-load")
    vfs["luaworks/harmonyengine/settings"] =
      '{"other":1,"btAddresses":{"201":"' .. REPAIRED .. '","999":"11:22:33:44:55:66"}}\n'
    return "set_remote_time_from_hub", {}
  elseif yieldCalls == 2 then
    snapshot("file-repaired-not-yet-reloaded")
    return "config_new", { { "DeviceList" } }
  end
  snapshot("after-config_new-DeviceList")
  error("__BT_REPAIR_TEST_DONE__", 0)
end

package.preload["system"] = function()
  return {
    gc = noop, gcSetPause = noop, gcMemCheck = noop,
    addTask = function() return {} end,
    addTaskWithDelay = function() return {} end,
    isMessageRegistered = function() return true end,
    yield = noop, blockingSleep = noop, sleep = noop,
    listenMessage = noop,
    getFirmwareVersion = function() return "4.15.0" end,
    broadcastMessage = function(name) broadcasts[#broadcasts + 1] = name end,
    yieldMessage = yieldMessage,
    tiggleWatchDog = noop,
    io = io,
    log = { loggly = {} },
  }
end

local ok, err = pcall(dofile, reRoot .. "/tasks/harmonyengine/main.lua")
check("stock main.lua ran to the scripted end", not ok and err == "__BT_REPAIR_TEST_DONE__",
  tostring(err))
check("engine loaded device 201 at boot", capturedAccount ~= nil and
  capturedAccount.devices["201"] ~= nil)
check("at boot the device carries only the DeviceList fallback address",
  snapshots[1] and snapshots[1].btAddress == STALE,
  snapshots[1] and tostring(snapshots[1].btAddress))
check("after the repair writes the file the engine still serves the stale address",
  snapshots[2] and snapshots[2].btAddress == STALE,
  snapshots[2] and tostring(snapshots[2].btAddress))
check("config_new {DeviceList} makes the engine apply the repaired btAddresses",
  snapshots[3] and snapshots[3].btAddress == REPAIRED,
  snapshots[3] and tostring(snapshots[3].btAddress))

local saved = json.decode(vfs["luaworks/harmonyengine/settings"] or "{}")
check("postLoad saved the repaired record back", saved.btAddresses and
  saved.btAddresses["201"] == REPAIRED)
check("postLoad pruned the entry for the unavailable device",
  not (saved.btAddresses and saved.btAddresses["999"]))
check("the engine's other settings survive the reload", saved.other == 1)

print(string.format("%d/%d stock-engine bt-repair proofs passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
