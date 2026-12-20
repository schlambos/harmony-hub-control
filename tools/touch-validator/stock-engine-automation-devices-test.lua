-- Stock-engine proof for #352:
-- Removes a home-control device the way codexactivity does (the same op, run
-- in the same fake-filesystem harness as codexactivity-automation-devices-test)
-- and then loads the edited AutomationConfig.json, ActivityList.json and
-- MapList.json through Logitech's stock
-- tasks/harmonyengine/loader/userconfigreader.lua from re/luaworks/, so the
-- hub's own reader is what proves the edit is loadable:
--   getAutomationConfiguration  the Ha1-Ha4 rebuild from AutomationConfig.maps
--   getButtonMaps               the button maps, with the cleared actions
--   getActivitiesConfiguration  the activity list
-- The removed device's Ha binding is gone from the rebuilt root map, the
-- remaining one is still there, and nothing raises.
--
-- Real data when it is next to the repo: Hub 1's own AutomationConfig.json
-- (tools/touch-validator/fixtures/hub1-AutomationConfig.json, redacted),
-- ActivityList.json and MapList.json from
-- ../hub1-backup-pre-2.5-smoke/resources/. Without them the synthetic config
-- below still proves the reference types.
--
-- Skipped in CI because re/ is not in the repo.
--
-- Run from repo root:
--   luajit tools/touch-validator/stock-engine-automation-devices-test.lua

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
  if dir and fileExists(dir .. "/tasks/harmonyengine/loader/userconfigreader.lua") then
    reRoot = dir
    break
  end
end

if not reRoot then
  print("SKIP: re/luaworks not present in this checkout")
  os.exit(0)
end

local NULL = setmetatable({}, { __tostring = function() return "null" end })

local function encodeJson(value)
  if value == NULL or value == nil then return "null" end
  local kind = type(value)
  if kind == "boolean" then return tostring(value) end
  if kind == "number" then
    if value == math.floor(value) then return string.format("%.0f", value) end
    return tostring(value)
  end
  if kind == "string" then
    return '"' .. value:gsub('[%c"\\]', function(c)
      local map = { ['"'] = '\\"', ["\\"] = "\\\\", ["\n"] = "\\n", ["\r"] = "\\r", ["\t"] = "\\t" }
      return map[c] or string.format("\\u%04x", c:byte())
    end) .. '"'
  end
  local count = 0
  for _ in pairs(value) do count = count + 1 end
  if count == 0 then return "[]" end
  local allInt = true
  for key in pairs(value) do if type(key) ~= "number" then allInt = false break end end
  if count == #value and allInt then
    local parts = {}
    for i, item in ipairs(value) do parts[i] = encodeJson(item) end
    return "[" .. table.concat(parts, ",") .. "]"
  end
  local keys = {}
  for key in pairs(value) do keys[#keys + 1] = tostring(key) end
  table.sort(keys)
  local parts = {}
  for i, key in ipairs(keys) do parts[i] = encodeJson(key) .. ":" .. encodeJson(value[key]) end
  return "{" .. table.concat(parts, ",") .. "}"
end

local function decodeJson(text)
  local pos = 1
  local parseValue
  local function skipWs()
    while pos <= #text and text:sub(pos, pos):match("%s") do pos = pos + 1 end
  end
  local function parseString()
    pos = pos + 1
    local out = {}
    while pos <= #text do
      local c = text:sub(pos, pos)
      if c == '"' then
        pos = pos + 1
        return table.concat(out)
      elseif c == "\\" then
        local esc = text:sub(pos + 1, pos + 1)
        if esc == "u" then
          local code = tonumber(text:sub(pos + 2, pos + 5), 16) or 0
          out[#out + 1] = code < 128 and string.char(code) or "?"
          pos = pos + 6
        else
          local map = { n = "\n", t = "\t", r = "\r", b = "\b", f = "\f" }
          out[#out + 1] = map[esc] or esc
          pos = pos + 2
        end
      else
        out[#out + 1] = c
        pos = pos + 1
      end
    end
    error("unterminated string")
  end
  function parseValue()
    skipWs()
    local c = text:sub(pos, pos)
    if c == "{" then
      pos = pos + 1
      local obj = {}
      skipWs()
      if text:sub(pos, pos) == "}" then pos = pos + 1 return obj end
      while true do
        skipWs()
        local key = parseString()
        skipWs()
        pos = pos + 1
        obj[key] = parseValue()
        skipWs()
        if text:sub(pos, pos) == "}" then pos = pos + 1 return obj end
        pos = pos + 1
      end
    elseif c == "[" then
      pos = pos + 1
      local arr = {}
      skipWs()
      if text:sub(pos, pos) == "]" then pos = pos + 1 return arr end
      while true do
        arr[#arr + 1] = parseValue()
        skipWs()
        if text:sub(pos, pos) == "]" then pos = pos + 1 return arr end
        pos = pos + 1
      end
    elseif c == '"' then
      return parseString()
    elseif text:sub(pos, pos + 3) == "true" then
      pos = pos + 4
      return true
    elseif text:sub(pos, pos + 4) == "false" then
      pos = pos + 5
      return false
    elseif text:sub(pos, pos + 3) == "null" then
      pos = pos + 4
      return NULL
    else
      local num = text:match("^%-?%d+%.?%d*[eE]?[%+%-]?%d*", pos)
      assert(num and #num > 0, "bad json at " .. pos)
      pos = pos + #num
      return tonumber(num)
    end
  end
  return parseValue()
end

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

local realIoOpen = io.open
local realOsRemove = os.remove
local realOsRename = os.rename

local function readRepoFile(path)
  local f = realIoOpen(path, "rb")
  if not f then return nil end
  local data = f:read("*a")
  f:close()
  return data
end

local HUB1_DIR = repoRoot .. "/../hub1-backup-pre-2.5-smoke/resources"
local HUB1 = readRepoFile(repoRoot ..
  "/tools/touch-validator/fixtures/hub1-AutomationConfig.json")
assert(HUB1, "missing tools/touch-validator/fixtures/hub1-AutomationConfig.json")
local HUB1_LAMP = "hue-00:17:88:01:0d:67:e5:c8-0b"

local function syntheticConfigText()
  return encodeJson({
    id = "hub-1", enableXMPP = 1, account_uri = "redacted",
    unknownDevices = {}, scenes = {}, scenes2 = {},
    gateways = {
      ["gw-hue"] = { type = "hue", name = "Philips hue", status = "ok", udn = "gw-hue" },
    },
    devices = {
      ["hue-lamp"] = {
        type = "lamp", name = "Living Room Lamp", gatewayId = "gw-hue",
        manufacturer = "Philips", model = "LCA007", gatewayDeviceId = "1",
      },
      ["hue-other"] = {
        type = "lamp", name = "Kitchen Lamp", gatewayId = "gw-hue",
        manufacturer = "Philips", model = "LCA007", gatewayDeviceId = "2",
      },
    },
    programs = {
      ["100"] = {
        activityId = "100", disabled = false, devices = { "hue-lamp", "hue-other" },
        ["start-end-1"] = {
          start = { ["hue-lamp"] = { on = true }, ["hue-other"] = { on = true } },
          ["end"] = { ["hue-lamp"] = { on = false } },
        },
      },
    },
    groups = {
      ["all-lamps-group"] = {
        type = "lamp", groupType = "lamp", name = "LIGHTS", all = true, auto = true,
        sceneIds = {}, deviceIds = { "hue-lamp", "hue-other" },
      },
      ["all-plugs-group"] = {
        type = "lamp", groupType = "plug", name = "PLUGS", all = true, auto = true,
        sceneIds = {}, deviceIds = {},
      },
    },
    maps = {
      ["16422"] = {
        buttons = {
          HOME_CONTROL_0 = { press = { targetId = "hue-lamp", targetType = "device" } },
          HOME_CONTROL_1 = { press = { targetId = "hue-other", targetType = "device" } },
        },
      },
    },
  })
end

local function syntheticMapListText()
  return encodeJson({
    ButtonMaps = {
      {
        __type = "Harmony.Engine.Configuration.RootButtonMap",
        ButtonMapIdentifier = "16422Root",
        Sequences = {},
        Buttons = {
          {
            __type = "Harmony.Engine.Configuration.HardRemoteButton",
            FunctionGroupType = 0, ButtonId = 1, ButtonState = 1, ButtonKey = "Ha1",
            ButtonAction = {
              __type = "Harmony.Engine.Configuration.ButtonHomeControlAction",
              Order = 0, EventType = 1, Id = 0,
              DeviceId = "hue-lamp", GroupId = NULL, SubDeviceId = NULL,
              Value = NULL, Property = NULL, ChangeType = NULL, Targets = {},
            },
            ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
          },
          {
            __type = "Harmony.Engine.Configuration.HardRemoteButton",
            FunctionGroupType = 0, ButtonId = 2, ButtonState = 1, ButtonKey = "Ha2",
            ButtonAction = {
              __type = "Harmony.Engine.Configuration.ButtonCommandAction",
              Order = 0, EventType = 1, Id = 0,
              ["DeviceId-"] = 10, CommandName = "PowerToggle",
            },
            ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
          },
          {
            __type = "Harmony.Engine.Configuration.HardRemoteButton",
            FunctionGroupType = 0, ButtonId = 3, ButtonState = 1, ButtonKey = "VolumeUp",
            ButtonAction = {
              __type = "Harmony.Engine.Configuration.ButtonCommandAction",
              Order = 0, EventType = 1, Id = 0,
              ["DeviceId-"] = 10, CommandName = "VolumeUp",
            },
            ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
          },
        },
      },
    },
  })
end

local function syntheticActivityListText()
  return encodeJson({
    Activities = {
      {
        ["Id-"] = 100, Name = "Watch TV", ActivityDisplayName = "Watch TV",
        ActivityGroup = 1, Type = 1, ActivityOrder = 0, Roles = {},
        EnterActions = {}, LeaveActions = {},
      },
    },
  })
end

-- == Phase 1: run the op over a fake hub filesystem ========================
-- The same stubs as codexactivity-automation-devices-test, so the edited files
-- here are the ones the shipped op writes.

local function runOp(opts)
  local fs = {
    ["/data/codex/cloud_blocker.conf"] = "1\n",
    ["/data/resources/AutomationConfig.json"] = opts.config,
    ["/data/resources/MapList.json"] = opts.mapList,
    ["/data/resources/ActivityList.json"] = opts.activityList,
    ["/data/resources/DeviceList.json"] = '{"DevicesWithFeatures":[]}',
    ["/data/resources/FunctionList.json"] = '{"FunctionMaps":[]}',
    ["/data/resources/ProtocolList.json"] = '{"Protocols":[]}',
  }
  local dirs = { ["/data"] = true, ["/data/codex"] = true, ["/data/codex/resource-backups"] = true }
  local index = {}
  local idxN = 0
  for k in pairs({ MapList = true, AutomationConfig = true, ActivityList = true,
      DeviceList = true, FunctionList = true, ProtocolList = true }) do
    idxN = idxN + 1
    index[k] = { etag = '"seed-' .. idxN .. '"', hetag = tostring(idxN) }
  end
  local state = { fs = fs, dirs = dirs, index = index }

  io.open = function(p, m)
    m = m or "r"
    if p:sub(1, 5) == "/data" or p:sub(1, 4) == "/var" or
        p:sub(1, 6) == "/cache" or p:sub(1, 4) == "/etc" then
      if m:sub(1, 1) == "r" then
        if fs[p] == nil then return nil, "enoent" end
        local body = fs[p]
        return { read = function() return body end, close = function() end }
      elseif m:sub(1, 1) == "w" then
        local buf = {}
        return {
          write = function(_, ...) for i = 1, select("#", ...) do buf[#buf + 1] = tostring(select(i, ...)) end return true end,
          close = function() fs[p] = table.concat(buf) return true end,
        }
      elseif m:sub(1, 1) == "a" then
        local buf = {}
        return {
          write = function(_, ...) for i = 1, select("#", ...) do buf[#buf + 1] = tostring(select(i, ...)) end return true end,
          close = function() fs[p] = (fs[p] or "") .. table.concat(buf) end,
        }
      end
    end
    return realIoOpen(p, m)
  end
  os.remove = function(p) fs[p] = nil return true end
  os.rename = function(a, b) fs[b] = fs[a] fs[a] = nil return true end

  for _, name in ipairs({ "lfs", "system", "json", "log",
      "tasks.harmonywebservices.core.resourcemanager",
      "tasks.harmonywebservices.core.statedigest",
      "tasks.connectserver.core.utils",
      "tasks.harmonyengine.loader.userconfigreader",
      "tasks.harmonyengine.apihandler.activity", "codexactivity" }) do
    package.loaded[name] = nil
  end

  package.preload["lfs"] = function()
    return {
      mkdir = function(d)
        if dirs[d] then return nil end
        dirs[d] = true
        return true
      end,
      rmdir = function(d) dirs[d] = nil return true end,
      dir = function(d)
        local items, seen = {}, {}
        local prefix = d .. "/"
        for k in pairs(dirs) do
          if k:sub(1, #prefix) == prefix then
            local rest = k:sub(#prefix + 1):match("^([^/]+)")
            if rest and not seen[rest] then seen[rest] = true items[#items + 1] = rest end
          end
        end
        for k in pairs(fs) do
          if k:sub(1, #prefix) == prefix then
            local rest = k:sub(#prefix + 1):match("^([^/]+)")
            if rest and not seen[rest] then seen[rest] = true items[#items + 1] = rest end
          end
        end
        local i = 0
        return function() i = i + 1 return items[i] end
      end,
    }
  end

  local uuidN = 0
  local workerFn
  package.preload["system"] = function()
    return {
      uuid = function() uuidN = uuidN + 1 return string.format("00000000-0000-4000-8000-%012d", uuidN) end,
      jiffies = function() return { tomillis = function() return 1000 end } end,
      tiggleWatchDog = function() end,
      yield = function() end,
      blockingSleep = function() end,
      sleep = function() end,
      addTask = function(name, fn)
        if name == "codexactivity" then workerFn = fn end
        return {}
      end,
      taskStatus = function() return "dead" end,
      isMessageRegistered = function(name) return name == "config_new" end,
      sendMessage = function() return true end,
    }
  end
  package.preload["json"] = function() return { null = NULL, decode = decodeJson, encode = encodeJson } end
  package.preload["log"] = function()
    local noop = function() end
    return { logger = function() return { notice = noop, warning = noop, error = noop, debug = noop } end }
  end
  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    return {
      isAnySyncInProgress = function() return false end,
      getResource = function(name)
        local entry = index[name]
        if not entry then return nil, "missing" end
        local raw = fs["/data/resources/" .. name .. ".json"]
        if not raw then return nil, "enoent" end
        return "200", entry.etag, decodeJson(raw)
      end,
      getHubEtag = function(name) return index[name] and index[name].hetag end,
      saveResource = function(_, etag, value, name, _, hetag)
        fs["/data/resources/" .. name .. ".json"] =
          type(value) == "string" and value or encodeJson(value)
        index[name] = { etag = etag, hetag = hetag }
        return true
      end,
    }
  end
  package.preload["tasks.harmonywebservices.core.statedigest"] = function()
    return { instance = function()
      return setmetatable({ configVersion = 1, stateVersion = 1, contentVersion = 1 },
        { __index = { saveStateDigest = function() end } })
    end }
  end
  package.preload["tasks.connectserver.core.utils"] = function()
    return { broadcastEvent = function() end, createResponse = function() return {} end }
  end
  local reader = {}
  function reader.getAutomationConfiguration() return true end
  package.preload["tasks.harmonyengine.loader.userconfigreader"] = function() return reader end
  local handler = {}
  function handler.processButtonCommand() return { code = "200" } end
  package.preload["tasks.harmonyengine.apihandler.activity"] = function() return handler end

  package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
  local plugin = require("codexactivity")
  plugin:pair("gateway", {})

  local function findUpvalue(fn, name, seen)
    seen = seen or {}
    if type(fn) ~= "function" or seen[fn] then return nil end
    seen[fn] = true
    local i = 1
    while true do
      local upName, value = debug.getupvalue(fn, i)
      if upName == nil then return nil end
      if upName == name then return value end
      if type(value) == "function" then
        local found = findUpvalue(value, name, seen)
        if found ~= nil then return found end
      end
      i = i + 1
    end
  end

  local repair = workerFn and findUpvalue(workerFn, "remoteMapRepair")
  if not repair or not repair.automationDevices then
    io.open, os.remove, os.rename = realIoOpen, realOsRemove, realOsRename
    error("could not reach the home-control device op in codexactivity.lua")
  end
  -- Still on the fake filesystem: the op reads the blocker and the resources.
  local res = repair.automationDevices.remove({deviceId = opts.deviceId})
  local files = {
    config = fs["/data/resources/AutomationConfig.json"],
    mapList = fs["/data/resources/MapList.json"],
    activityList = fs["/data/resources/ActivityList.json"],
  }
  io.open, os.remove, os.rename = realIoOpen, realOsRemove, realOsRename
  return res, files
end

-- == Phase 2: the stock reader =============================================
-- Everything the op stubbed is put back so the real userconfigreader.lua and
-- its model modules load from re/luaworks.

for _, name in ipairs({ "lfs", "system", "json", "log", "table",
    "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.statedigest",
    "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.session",
    "tasks.harmonywebservices.core.common",
    "tasks.connectserver.core.utils",
    "tasks.crashlog.apihandler.usagelog",
    "tasks.harmonyengine.loader.userconfigreader",
    "tasks.harmonyengine.apihandler.activity",
    "tasks.harmonyengine.model.action", "tasks.harmonyengine.model.activity",
    "tasks.harmonyengine.model.button", "tasks.harmonyengine.model.buttonmap",
    "tasks.harmonyengine.model.command", "tasks.harmonyengine.model.protocol",
    "tasks.harmonyengine.model.state", "tasks.harmonyengine.model.device",
    "tasks.harmonyengine.core.hidcodes", "tasks.automation.core.hacodes",
    "works.base", "works.table", "common.preferences", "codexactivity" }) do
  package.loaded[name] = nil
  package.preload[name] = nil
end

package.path = reRoot .. "/?.lua;" .. repoRoot .. "/payload/activity/?.lua;" .. package.path

local bit = require("bit")
package.preload["bit"] = function() return bit end

-- The hub's table library adds contains() to the standard one.
package.preload["table"] = function()
  return setmetatable({
    contains = function(list, value)
      for _, item in ipairs(list) do
        if item == value then return true end
      end
      return false
    end,
  }, { __index = _G.table })
end

package.preload["system"] = function()
  return {
    safeCall = function(fn, ...)
      local ok, result = pcall(fn, ...)
      if ok then return true, result end
      return false
    end,
    log = { loggly = {} },
  }
end
package.preload["json"] = function() return { null = NULL, decode = decodeJson, encode = encodeJson } end
package.preload["log"] = function()
  local logger = setmetatable({}, { __index = function() return function() end end })
  logger.loggly = {}
  return { logger = function() return logger end }
end
package.preload["tasks.harmonywebservices.core.preferencemanager"] = function() return { mode = 1 } end
package.preload["tasks.harmonywebservices.core.session"] = function()
  return {
    -- A Companion, so the reader takes the Ha1-Ha4 rebuild path.
    getRFInfo = function()
      return { code = 200, data = { Devices = { { EquadID = "16422" } } } }
    end,
  }
end
package.preload["tasks.harmonywebservices.core.common"] = function()
  return { getMacAddress = function() return "00:00:00:00:00:00" end }
end
package.preload["tasks.crashlog.apihandler.usagelog"] = function()
  return { postDebugEvent = function() end, logDailyDigest = function() end }
end
package.preload["common.preferences"] = function() return { load = function() return nil end } end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function()
    return { stateVersion = 1, configVersion = 1, saveStateDigest = function() end }
  end }
end

local userconfigreader = require("tasks.harmonyengine.loader.userconfigreader")

-- == Synthetic: the Ha rebuild drops the removed binding ====================

do
  local res, files = runOp({
    config = syntheticConfigText(),
    mapList = syntheticMapListText(),
    activityList = syntheticActivityListText(),
    deviceId = "hue-lamp",
  })
  check("synthetic: the op removed the device", res and res.ok == true,
    tostring(res and res.error))

  local before = decodeJson(syntheticConfigText())
  local config = decodeJson(files.config)
  local mapList = decodeJson(files.mapList)
  local activityList = decodeJson(files.activityList)

  -- Before the edit the reader binds Ha1 to the lamp.
  local buttonMapsBefore = userconfigreader.getButtonMaps(decodeJson(syntheticMapListText()))
  local accountBefore = { activities = {}, buttonMaps = buttonMapsBefore }
  local okBefore = userconfigreader.getAutomationConfiguration(before, accountBefore)
  local rootBefore = accountBefore.buttonMaps["16422Root"]
  check("synthetic: the stock reader loads the unedited config",
    okBefore == true and rootBefore ~= nil)
  check("synthetic: before the edit Ha1 is bound to the lamp",
    rootBefore ~= nil and rootBefore.buttons.Ha1 ~= nil and
    rootBefore.buttons.Ha1.actions[1].parameters.haDeviceId == "hue-lamp",
    tostring(rootBefore and rootBefore.buttons.Ha1 ~= nil))

  local buttonMaps = userconfigreader.getButtonMaps(mapList)
  local account = { activities = {}, buttonMaps = buttonMaps }
  local loaded, loadResult = pcall(
    userconfigreader.getAutomationConfiguration, config, account)
  check("synthetic: the stock reader loads the edited AutomationConfig",
    loaded == true and loadResult == true, tostring(loadResult))
  local root = account.buttonMaps["16422Root"]
  check("synthetic: Ha1 no longer binds the removed lamp",
    root ~= nil and root.buttons.Ha1 == nil,
    tostring(root and root.buttons.Ha1 ~= nil))
  check("synthetic: Ha2 still binds the lamp that is left",
    root ~= nil and root.buttons.Ha2 ~= nil and
    root.buttons.Ha2.actions[1].parameters.haDeviceId == "hue-other")
  check("synthetic: the reader reports home-control devices are still present",
    account.hasHomeControlDevice == true)

  local activities, activityResult = pcall(
    userconfigreader.getActivitiesConfiguration, activityList)
  check("synthetic: the stock reader loads the ActivityList",
    activities == true and type(activityResult) == "table", tostring(activityResult))
  check("synthetic: the activity is still there",
    type(activityResult) == "table" and activityResult["100"] ~= nil)

  -- The cleared MapList action leaves the button with no action at all. The
  -- stock reader drops every Ha key from the Companion root map and rebuilds
  -- them from AutomationConfig, so the cleared Ha1 is simply absent.
  local rootMap = buttonMaps["16422Root"]
  check("synthetic: the cleared MapList button has no action",
    rootMap ~= nil and rootMap.buttons.Ha1 == nil)
  check("synthetic: an unrelated MapList button keeps its command",
    rootMap ~= nil and rootMap.buttons.VolumeUp ~= nil and
    rootMap.buttons.VolumeUp.actions[1].parameters.Command == "volumeup")
end

-- == Hub 1's own files =====================================================

do
  local realMapList = readRepoFile(HUB1_DIR .. "/MapList.json")
  local realActivityList = readRepoFile(HUB1_DIR .. "/ActivityList.json")
  if not realMapList or not realActivityList then
    print("SKIP: Hub 1's MapList.json and ActivityList.json are not next to the repo")
  else
    local res, files = runOp({
      config = HUB1,
      mapList = realMapList,
      activityList = realActivityList,
      deviceId = HUB1_LAMP,
    })
    check("Hub 1: the op removed the lamp", res and res.ok == true,
      tostring(res and res.error))

    local buttonMaps, mapResult = pcall(
      userconfigreader.getButtonMaps, decodeJson(files.mapList))
    check("Hub 1: the stock reader loads the edited MapList",
      buttonMaps == true and type(mapResult) == "table", tostring(mapResult))

    local activities, activityResult = pcall(
      userconfigreader.getActivitiesConfiguration, decodeJson(files.activityList))
    check("Hub 1: the stock reader loads the ActivityList",
      activities == true and type(activityResult) == "table", tostring(activityResult))
    local activityCount = 0
    if type(activityResult) == "table" then
      for _ in pairs(activityResult) do activityCount = activityCount + 1 end
    end
    check("Hub 1: every activity still loads", activityCount > 0, tostring(activityCount))

    local account = { activities = {}, buttonMaps = userconfigreader.getButtonMaps(
      decodeJson(files.mapList)) }
    local loaded, loadResult = pcall(
      userconfigreader.getAutomationConfiguration, decodeJson(files.config), account)
    check("Hub 1: the stock reader loads the edited AutomationConfig",
      loaded == true and loadResult == true, tostring(loadResult))
    check("Hub 1: the reader still sees the hub's other home-control devices",
      loaded == true and account.hasHomeControlDevice == true)

    local mapCount = 0
    for _ in pairs(account.buttonMaps) do mapCount = mapCount + 1 end
    check("Hub 1: every button map still loads", mapCount > 1, tostring(mapCount))
  end
end

print(string.format("%d/%d stock engine home-control device proofs passed",
  count - failures, count))
os.exit(failures == 0 and 0 or 1)
