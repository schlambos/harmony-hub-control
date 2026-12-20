-- LuaJIT tests for removing a home-control device added in the Logitech app
-- (#352) in payload/activity/codexactivity.lua:
-- remoteMapRepair.automationDevices.list() names every device in
-- AutomationConfig.json with what a removal would clear, and .remove() clears
-- the device and every reference to it, removes the bridge or account entry
-- when nothing is left on it, rolls everything back when a save or the engine
-- reload fails, and refuses while the cloud blocker is off.
--
-- The real-data cases run against Hub 1's AutomationConfig.json
-- (tools/touch-validator/fixtures/hub1-AutomationConfig.json, the hub's own
-- file with its account URI and SmartThings secret redacted). The remaining
-- cases use small synthetic configs so each reference type can be isolated.
--
-- Same fake-filesystem harness style as codexactivity-home-automation-test
-- (fake io/os over /data paths; in-memory resources store). The plugin is
-- loaded with stub engine modules; the op table is reached through the
-- plugin's upvalues. No hub is contacted.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-automation-devices-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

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

local HUB1 = readRepoFile(repoRoot ..
  "/tools/touch-validator/fixtures/hub1-AutomationConfig.json")
assert(HUB1, "missing tools/touch-validator/fixtures/hub1-AutomationConfig.json")

-- A lamp on the Hue bridge, a scene on the same bridge, and the bridge itself.
local HUB1_LAMP = "hue-00:17:88:01:0d:67:e5:c8-0b"
local HUB1_SCENE = "hueScene-dbXMkIRGTkJMEMJ"
local HUB1_BRIDGE = "2f402f80-da50-11e1-9b23-0017884d56a3"

local function mapListText(buttons)
  return encodeJson({
    ButtonMaps = {
      {
        __type = "RootButtonMap",
        ButtonMapIdentifier = "16417Root",
        Buttons = buttons or {},
        Sequences = {},
      },
    },
  })
end

-- One synthetic config that carries every reference type the op has to clear.
local function fullConfigText()
  return encodeJson({
    id = "hub-1", enableXMPP = 1, account_uri = "redacted",
    unknownDevices = {}, scenes = {},
    gateways = {
      ["gw-hue"] = { type = "hue", name = "Philips hue", status = "ok", udn = "gw-hue" },
      ["gw-other"] = { type = "smartthings", name = "SmartThings", status = "ok", udn = "gw-other" },
    },
    devices = {
      ["hue-lamp"] = {
        type = "lamp", name = "Living Room Lamp", gatewayId = "gw-hue",
        manufacturer = "Philips", model = "LCA007", gatewayDeviceId = "1",
        capabilities = { dimLevel = true },
      },
      ["hue-other"] = {
        type = "lamp", name = "Kitchen Lamp", gatewayId = "gw-hue",
        manufacturer = "Philips", model = "LCA007", gatewayDeviceId = "2",
      },
      ["st-plug"] = {
        type = "lamp", name = "Desk Plug", gatewayId = "gw-other",
        manufacturer = "SmartThings", model = "plug",
      },
      ["hue-scene"] = {
        type = "extScene", name = "Movie Time", gatewayId = "gw-hue",
        manufacturer = "Philips", model = "hue", gatewayDeviceId = "hue-scene",
        data = { cmds = {}, hueAppVersion = "2" },
      },
    },
    scenes2 = {
      ["hue-scene"] = { name = "Movie Time", type = "external", image = NULL },
    },
    programs = {
      ["hue-scene"] = {
        activityId = "hue-scene", disabled = false, devices = { "hue-scene" },
        ["start-end-1"] = {
          start = { ["hue-scene"] = { on = true } },
          ["end"] = { ["hue-scene"] = { on = false } },
        },
      },
      ["100"] = {
        activityId = "100", disabled = false,
        devices = { "hue-lamp", "hue-other" },
        ["start-end-1"] = {
          start = {
            ["hue-lamp"] = { on = true },
            ["hue-other"] = { on = true },
            triggers = {
              { state = { deviceId = "hue-lamp", property = "on" } },
              { state = { deviceId = "hue-other", property = "on" } },
            },
          },
          ["end"] = {
            ["hue-lamp"] = { on = false },
            triggers = {
              { timer = { when = { state = { deviceId = "hue-lamp" } } } },
            },
          },
          triggers = {
            { state = { deviceId = "hue-lamp", property = "on" } },
          },
        },
      },
    },
    groups = {
      ["all-lamps-group"] = {
        type = "lamp", groupType = "lamp", name = "LIGHTS", all = true, auto = true,
        sceneIds = {}, deviceIds = { "hue-lamp", "hue-other", "st-plug" },
      },
      ["all-plugs-group"] = {
        type = "lamp", groupType = "plug", name = "PLUGS", all = true, auto = true,
        sceneIds = {}, deviceIds = {},
      },
      ["all-extScenes-group"] = {
        type = "extScene", groupType = "extScene", name = "SCENES", all = true, auto = true,
        sceneIds = {}, deviceIds = { "hue-scene" },
      },
      ["custom-group"] = {
        type = "lamp", groupType = "lamp", name = "Downstairs", all = false, auto = false,
        sceneIds = {}, deviceIds = { "hue-lamp" },
      },
    },
    maps = {
      ["16417"] = {
        buttons = {
          HOME_CONTROL_1 = { press = { targetId = "hue-lamp", targetType = "device" } },
          HOME_CONTROL_2 = { press = { targetId = "hue-other", targetType = "device" } },
        },
      },
      ["16422"] = {
        buttons = {
          HOME_CONTROL_0 = {
            press = { targetId = "custom-group", targetType = "group" },
          },
        },
      },
    },
  })
end

local function fullMapListText()
  return encodeJson({
    ButtonMaps = {
      {
        __type = "RootButtonMap",
        ButtonMapIdentifier = "16417Root",
        Sequences = {},
        Buttons = {
          {
            __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 1, ButtonState = 1,
            ButtonKey = "HomeControl1",
            ButtonAction = {
              __type = "ButtonHomeControlAction", Order = 0, EventType = 1, Id = 0,
              DeviceId = "hue-lamp", GroupId = NULL, SubDeviceId = NULL,
              Value = NULL, Property = NULL, ChangeType = NULL, Targets = {},
            },
            ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
          },
          {
            __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 2, ButtonState = 1,
            ButtonKey = "HomeControlPlus",
            ButtonAction = {
              __type = "ButtonHomeControlAction", Order = 0, EventType = 1, Id = 0,
              DeviceId = NULL, GroupId = NULL, SubDeviceId = NULL,
              Value = NULL, Property = NULL, ChangeType = NULL,
              Targets = {
                {
                  Id = "9E485CE1-27B2-4C7D-B4C9-760BB2CA9566", DeviceId = "hue-lamp",
                  GroupId = NULL, SubDeviceId = NULL, Property = NULL, ChangeType = NULL,
                  PositiveValue = NULL, NegativeValue = NULL, IsPositive = true,
                },
              },
            },
            ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
          },
          {
            __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 3, ButtonState = 1,
            ButtonKey = "HomeControl2",
            ButtonAction = {
              __type = "ButtonHomeControlAction", Order = 0, EventType = 1, Id = 0,
              DeviceId = NULL, GroupId = "custom-group", SubDeviceId = NULL,
              Value = NULL, Property = NULL, ChangeType = NULL, Targets = {},
            },
            ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
          },
          {
            __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 4, ButtonState = 1,
            ButtonKey = "HomeControl3",
            ButtonAction = {
              __type = "ButtonProgramAction", Order = 0, EventType = 1, Id = 0,
              ProgramId = "hue-scene",
            },
            ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
          },
          {
            __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 5, ButtonState = 1,
            ButtonKey = "HomeControl4",
            ButtonAction = {
              __type = "ButtonCommandAction", Order = 0, EventType = 1, Id = 0,
              ["DeviceId-"] = 10, CommandName = "PowerToggle",
            },
            ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
          },
        },
      },
    },
  })
end

local function activityListText()
  return encodeJson({
    Activities = {
      { ["Id-"] = 100, Name = "Watch TV", ActivityDisplayName = "Watch TV", ActivityGroup = 1, Type = 1 },
    },
  })
end

-- A MapList the size of Hub 1's real one (24 maps, 744 buttons, about
-- 286 KB of JSON on the hub) with home-control and program actions mixed
-- in, so the per-device planning cost of list() is the Hub 1 cost (#352).
local function hub1SizedMapListText(deviceIds)
  local skins = {"16417", "16422", "16414", "16420"}
  local maps = {}
  local n = 0
  for mapIndex = 1, 24 do
    local buttons = {}
    for _ = 1, 31 do
      n = n + 1
      local action
      if n % 4 == 0 then
        action = {
          __type = "ButtonHomeControlAction", Order = 0, EventType = 1, Id = 0,
          DeviceId = deviceIds[(math.floor(n / 4) % #deviceIds) + 1],
          GroupId = NULL, SubDeviceId = NULL, Value = NULL, Property = NULL,
          ChangeType = NULL, Targets = {},
        }
      elseif n % 4 == 1 then
        action = {
          __type = "ButtonProgramAction", Order = 0, EventType = 1, Id = 0,
          ProgramId = deviceIds[(math.floor(n / 4) % #deviceIds) + 1],
        }
      else
        action = {
          __type = "ButtonCommandAction", Order = 0, EventType = 1, Id = 0,
          ["DeviceId-"] = 10, CommandName = "PowerToggle",
        }
      end
      buttons[#buttons + 1] = {
        __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = n,
        ButtonState = 1, ButtonKey = "Key" .. n,
        ButtonAction = action,
        ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
      }
    end
    maps[#maps + 1] = {
      __type = "RootButtonMap",
      ButtonMapIdentifier = skins[(mapIndex - 1) % #skins + 1] .. "Root",
      Sequences = {}, Buttons = buttons,
    }
  end
  return encodeJson({ButtonMaps = maps})
end

-- One harness per scenario: fresh fake filesystem + resources, plugin loaded
-- against it, worker started. Returns state plus the op table.
local function makeHarness(opts)
  opts = opts or {}
  local fs = {
    ["/data/codex/cloud_blocker.conf"] = opts.blocker == false and "0\n" or "1\n",
    ["/data/resources/MapList.json"] = opts.mapList or mapListText(),
    ["/data/resources/AutomationConfig.json"] = opts.config or HUB1,
    ["/data/resources/ActivityList.json"] = opts.activityList or '{"Activities":[]}',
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
  local state = {
    fs = fs, dirs = dirs, index = index,
    saves = {}, reloads = {}, broadcasts = {}, yields = 0,
    failReloadOnce = opts.failReloadOnce or false,
    failSaveOnce = opts.failSaveOnce or false,
    failSaveNamed = opts.failSaveNamed,
    digest = setmetatable({
      configVersion = opts.configVersion or 1, stateVersion = 1, contentVersion = 1,
    }, { __index = { saveStateDigest = function() end } }),
  }

  io.open = function(p, m)
    m = m or "r"
    if p:sub(1, 5) == "/data" or p:sub(1, 4) == "/var" or p:sub(1, 6) == "/cache" or p:sub(1, 4) == "/etc" then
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

  package.loaded["lfs"] = nil
  package.loaded["system"] = nil
  package.loaded["json"] = nil
  package.loaded["log"] = nil
  package.loaded["tasks.harmonywebservices.core.resourcemanager"] = nil
  package.loaded["tasks.harmonywebservices.core.statedigest"] = nil
  package.loaded["tasks.connectserver.core.utils"] = nil
  package.loaded["tasks.harmonyengine.loader.userconfigreader"] = nil
  package.loaded["tasks.harmonyengine.apihandler.activity"] = nil
  package.loaded["codexactivity"] = nil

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
      yield = function() state.yields = state.yields + 1 end,
      blockingSleep = function() end,
      sleep = function() end,
      addTask = function(name, fn)
        -- The worker is stepped by the test; a helper task (the bounded
        -- engine reload) runs to its end, as the hub's scheduler would.
        if name == "codexactivity" then workerFn = fn else fn() end
        return {}
      end,
      taskStatus = function() return "dead" end,
      isMessageRegistered = function(name) return name == "config_new" end,
      sendMessage = function(name, args)
        if name == "config_new" then
          local label = type(args) == "table" and table.concat(args, ",") or tostring(args)
          state.reloads[#state.reloads + 1] = label
          if state.failReloadOnce then
            state.failReloadOnce = false
            return false
          end
        end
        return true
      end,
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
        if state.failSaveOnce or (state.failSaveNamed and state.failSaveNamed == name) then
          state.failSaveOnce = false
          state.failSaveNamed = nil
          return nil, "disk full"
        end
        state.saves[#state.saves + 1] = name
        fs["/data/resources/" .. name .. ".json"] = type(value) == "string" and value or encodeJson(value)
        index[name] = { etag = etag, hetag = hetag }
        return true
      end,
    }
  end
  package.preload["tasks.harmonywebservices.core.statedigest"] = function()
    return { instance = function() return state.digest end }
  end
  package.preload["tasks.connectserver.core.utils"] = function()
    return {
      broadcastEvent = function(cmd) state.broadcasts[#state.broadcasts + 1] = tostring(cmd) end,
      createResponse = function() return {} end,
    }
  end

  local reader = {}
  function reader.getAutomationConfiguration(jsonData, account)
    return true
  end
  package.preload["tasks.harmonyengine.loader.userconfigreader"] = function() return reader end
  local handler = {}
  function handler.processButtonCommand(cmd, verb, params) return { code = "200" } end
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
    error("could not reach the home-control device op in codexactivity.lua")
  end
  local harness = repair.automationDevices

  local function cleanup()
    io.open, os.remove, os.rename = realIoOpen, realOsRemove, realOsRename
  end
  state._cleanup = cleanup
  return state, harness
end

local function configOf(fs)
  return decodeJson(fs["/data/resources/AutomationConfig.json"])
end

local function mapsOf(fs)
  return decodeJson(fs["/data/resources/MapList.json"])
end

local function countOf(list)
  local n = 0
  for _ in pairs(list or {}) do n = n + 1 end
  return n
end

local function has(list, value)
  for _, item in ipairs(list or {}) do
    if tostring(item) == tostring(value) then return true end
  end
  return false
end

local function labelFor(plan, kind)
  for _, reference in ipairs(plan.references or {}) do
    if reference.kind == kind then return reference.label end
  end
  return nil
end

local function hasLabel(plan, kind, wanted)
  for _, reference in ipairs(plan.references or {}) do
    if reference.kind == kind and reference.label == wanted then return true end
  end
  return false
end

-- == Hub 1 real data: a lamp =================================================

do
  local state, harness = makeHarness({})
  local before = decodeJson(HUB1)
  local res = harness.remove({deviceId = HUB1_LAMP})
  local after = configOf(state.fs)
  check("Hub 1: removing a lamp succeeds and reloads",
    res.ok == true and res.reloaded == true, tostring(res and res.error))
  check("Hub 1: the lamp entry is gone", after.devices[HUB1_LAMP] == nil)
  check("Hub 1: every other device stays",
    countOf(after.devices) == countOf(before.devices) - 1)
  check("Hub 1: the lamp leaves its group",
    not has(after.groups["all-lamps-group"].deviceIds, HUB1_LAMP))
  check("Hub 1: the group keeps its other lamps",
    #after.groups["all-lamps-group"].deviceIds ==
    #before.groups["all-lamps-group"].deviceIds - 1)
  check("Hub 1: the scene group and programs are untouched",
    #after.groups["all-extScenes-group"].deviceIds ==
    #before.groups["all-extScenes-group"].deviceIds and
    countOf(after.programs) == countOf(before.programs) and
    countOf(after.scenes2) == countOf(before.scenes2))
  check("Hub 1: the bridge stays while other devices are on it",
    after.gateways[HUB1_BRIDGE] ~= nil and res.gatewayRemoved == nil)
  check("Hub 1: only AutomationConfig is saved, then each resource reloads",
    #state.saves == 1 and state.saves[1] == "AutomationConfig" and
    #state.reloads == 2 and state.reloads[1] == "MapList" and
    state.reloads[2] == "AutomationConfig",
    table.concat(state.saves, ",") .. " / " .. table.concat(state.reloads, ","))
  check("Hub 1: a new config revision is published",
    state.digest.configVersion == 2 and #state.broadcasts >= 1)
  check("Hub 1: a backup holds the pre-edit AutomationConfig",
    res.backupDir ~= nil and
    state.fs[res.backupDir .. "/AutomationConfig.json"] == HUB1)
  state._cleanup()
end

-- == Hub 1 real data: a scene ===============================================

do
  local state, harness = makeHarness({})
  local before = decodeJson(HUB1)
  local res = harness.remove({deviceId = HUB1_SCENE})
  local after = configOf(state.fs)
  check("Hub 1: removing a scene succeeds", res.ok == true, tostring(res and res.error))
  check("Hub 1: the scene's device, scenes2 entry and program all go",
    after.devices[HUB1_SCENE] == nil and after.scenes2[HUB1_SCENE] == nil and
    after.programs[HUB1_SCENE] == nil)
  check("Hub 1: the scene leaves the SCENES group",
    not has(after.groups["all-extScenes-group"].deviceIds, HUB1_SCENE) and
    #after.groups["all-extScenes-group"].deviceIds ==
    #before.groups["all-extScenes-group"].deviceIds - 1)
  check("Hub 1: the lamps are untouched",
    countOf(after.devices) == countOf(before.devices) - 1 and
    #after.groups["all-lamps-group"].deviceIds ==
    #before.groups["all-lamps-group"].deviceIds)
  state._cleanup()
end

-- == Every reference type, synthetic ========================================

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  local res = harness.remove({deviceId = "hue-lamp"})
  local after = configOf(state.fs)
  local maps = mapsOf(state.fs)
  local root = maps.ButtonMaps[1]
  check("every reference: the removal succeeds", res.ok == true, tostring(res and res.error))
  check("every reference: the device entry is gone", after.devices["hue-lamp"] == nil)
  check("every reference: the Ha2 binding is gone",
    after.maps["16417"].buttons.HOME_CONTROL_1 == nil)
  check("every reference: an unrelated Ha3 binding stays",
    after.maps["16417"].buttons.HOME_CONTROL_2 ~= nil)
  check("every reference: the emptied custom group and its binding go",
    after.groups["custom-group"] == nil and after.maps["16422"] == nil)
  check("every reference: the lamp leaves LIGHTS and the group survives",
    not has(after.groups["all-lamps-group"].deviceIds, "hue-lamp") and
    has(after.groups["all-lamps-group"].deviceIds, "hue-other"))
  check("every reference: the activity start step is gone",
    after.programs["100"]["start-end-1"].start["hue-lamp"] == nil)
  check("every reference: an unrelated start step stays",
    after.programs["100"]["start-end-1"].start["hue-other"] ~= nil)
  check("every reference: the start trigger watching the lamp is gone",
    #after.programs["100"]["start-end-1"].start.triggers == 1 and
    after.programs["100"]["start-end-1"].start.triggers[1].state.deviceId == "hue-other")
  check("every reference: the end step and its timer trigger are gone",
    after.programs["100"]["start-end-1"]["end"] == nil)
  check("every reference: the program's own trigger list is gone",
    after.programs["100"]["start-end-1"].triggers == nil)
  check("every reference: the program device list drops the lamp",
    not has(after.programs["100"].devices, "hue-lamp") and
    has(after.programs["100"].devices, "hue-other"))
  check("every reference: the MapList DeviceId action is cleared",
    root.Buttons[1].ButtonAction == NULL)
  check("every reference: the MapList Targets action is cleared",
    root.Buttons[2].ButtonAction == NULL)
  check("every reference: the MapList group action is cleared",
    root.Buttons[3].ButtonAction == NULL)
  check("every reference: an unrelated command action stays",
    root.Buttons[5].ButtonAction.__type == "ButtonCommandAction")
  check("every reference: the scene's own program action stays",
    root.Buttons[4].ButtonAction.__type == "ButtonProgramAction")
  check("every reference: both resources are saved",
    #state.saves == 2 and state.saves[1] == "AutomationConfig" and
    state.saves[2] == "MapList", table.concat(state.saves, ","))
  check("every reference: the bridge stays while other devices are on it",
    after.gateways["gw-hue"] ~= nil)
  state._cleanup()
end

-- == The plan names what a removal clears ===================================

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  local plan = harness.plan(
    configOf(state.fs), mapsOf(state.fs), decodeJson(state.fs["/data/resources/ActivityList.json"]),
    "hue-lamp")
  check("the plan names the Ha binding", hasLabel(plan, "maps", "Ha2 on the Elite"),
    tostring(labelFor(plan, "maps")))
  check("the plan names the binding to the group it empties",
    hasLabel(plan, "maps", "Ha1 on the Companion"))
  check("the plan names the activity start step",
    hasLabel(plan, "activity",
      "the Watch TV start step that turns on Living Room Lamp"),
    tostring(labelFor(plan, "activity")))
  check("the plan names a trigger", labelFor(plan, "trigger") ~= nil)
  check("the plan names the group", labelFor(plan, "group") ~= nil)
  check("the plan names a MapList button", labelFor(plan, "button") ~= nil)
  check("the plan keeps the bridge while other devices are on it",
    plan.gatewayLastDevice == false and labelFor(plan, "gateway") == nil)
  state._cleanup()
end

-- == list() is read-only and names the devices ==============================

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
  local beforeMaps = state.fs["/data/resources/MapList.json"]
  local res = harness.list()
  local found
  for _, device in ipairs(res.devices or {}) do
    if device.id == "hue-lamp" then found = device end
  end
  check("list: every home-control device is named",
    res.ok == true and #(res.devices or {}) == 4, tostring(#(res.devices or {})))
  check("list: a device carries its name, type and bridge",
    found ~= nil and found.name == "Living Room Lamp" and found.type == "lamp" and
    found.gatewayId == "gw-hue")
  check("list: a device carries what a removal would clear",
    found ~= nil and #(found.alsoClears or {}) >= 4, tostring(found and #(found.alsoClears or {})))
  check("list: writes nothing",
    #state.saves == 0 and #state.reloads == 0 and
    state.fs["/data/resources/AutomationConfig.json"] == beforeConfig and
    state.fs["/data/resources/MapList.json"] == beforeMaps)
  state._cleanup()
end

-- == list() agrees with plan() for every device =============================
-- The one-pass list must name exactly what the per-device plan names, in
-- the plan's order, or the confirm sheet and the removal would drift.

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  local config = configOf(state.fs)
  local maps = mapsOf(state.fs)
  local activities = decodeJson(state.fs["/data/resources/ActivityList.json"])
  local listed = {}
  for _, device in ipairs(harness.list().devices or {}) do
    listed[device.id] = device
  end
  local allSame = true
  local detail = ""
  for id in pairs(config.devices) do
    local plan = harness.plan(config, maps, activities, id)
    local want = {}
    for _, reference in ipairs(plan.references) do
      want[#want + 1] = reference.label
    end
    local got = listed[id] and listed[id].alsoClears or {}
    if #got ~= #want then
      allSame = false
      detail = id .. ": list has " .. #got .. ", plan has " .. #want
    else
      for i = 1, #want do
        if got[i] ~= want[i] then
          allSame = false
          detail = id .. " #" .. i .. ": list " .. tostring(got[i]) ..
            " != plan " .. tostring(want[i])
        end
      end
    end
    if listed[id] == nil or listed[id].name ~= plan.name or
        listed[id].gatewayId ~= plan.gatewayId or
        listed[id].gatewayLastDevice ~= plan.gatewayLastDevice then
      allSame = false
      detail = id .. ": list fields differ from the plan"
    end
  end
  check("list: alsoClears matches plan() for every synthetic device", allSame, detail)
  state._cleanup()
end

-- == Hub 1 sized list fits the time budget (#352) ============================
-- list() used to plan every device separately: 59 scans of a 286 KB
-- MapList (744 buttons) and the program list, each scan yielding to the
-- scheduler per button. On Hub 1 that ran past the web UI's 120 s wait
-- with the writer lock held. The counters here are the budget: no
-- per-device plan calls, and scheduler yields in the hundreds, not the
-- tens of thousands. The clock check is a loose backstop only.

do
  local hub1 = decodeJson(HUB1)
  local deviceIds = {}
  for id in pairs(hub1.devices) do
    deviceIds[#deviceIds + 1] = id
  end
  table.sort(deviceIds)
  local state, harness = makeHarness({
    mapList = hub1SizedMapListText(deviceIds),
    activityList = activityListText(),
  })
  local planCalls = 0
  local originalPlan = harness.plan
  harness.plan = function(...)
    planCalls = planCalls + 1
    return originalPlan(...)
  end
  -- Inside a coroutine, as the worker runs it on the hub, so keepAlive()
  -- really yields: each yield is a scheduler turn there, and the old
  -- per-device planning yielded once per button per device.
  local res
  local co = coroutine.create(function() res = harness.list() end)
  local started = os.clock()
  local coOk, coErr = coroutine.resume(co)
  local elapsed = os.clock() - started
  if not coOk then error(coErr) end
  check("Hub 1 sized: the list names every device",
    res.ok == true and #(res.devices or {}) == #deviceIds,
    tostring(#(res.devices or {})))
  check("Hub 1 sized: the list plans no device separately",
    planCalls == 0, tostring(planCalls) .. " plan calls")
  check("Hub 1 sized: the list yields hundreds of times, not tens of thousands",
    state.yields < 5000, tostring(state.yields) .. " yields")
  check("Hub 1 sized: the list is fast on the host clock",
    elapsed < 2, string.format("%.3fs", elapsed))
  print(string.format("INFO Hub 1 sized list: %.3fs, %d yields, %d plan calls",
    elapsed, state.yields, planCalls))
  state._cleanup()
end

-- == The real Hub 1 list fits one writer reply ==============================
-- codex_webui reads the writer's response file with a 32 KB cap, so the list
-- for a hub as large as Hub 1 has to fit inside it.

do
  local state, harness = makeHarness({})
  local res = harness.list()
  local encoded = encodeJson(res)
  check("Hub 1: the list names all 57 home-control devices",
    res.ok == true and #(res.devices or {}) == 57, tostring(#(res.devices or {})))
  check("Hub 1: the list fits the writer's 32 KB reply",
    #encoded < 32768, tostring(#encoded))
  state._cleanup()
end

-- == Last device on a bridge removes the bridge =============================

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  local res = harness.remove({deviceId = "st-plug"})
  local after = configOf(state.fs)
  check("last device: the plug is gone", res.ok == true and after.devices["st-plug"] == nil)
  check("last device: its bridge entry goes with it",
    after.gateways["gw-other"] == nil and res.gatewayRemoved == "gw-other")
  check("last device: the other bridge is untouched", after.gateways["gw-hue"] ~= nil)
  check("last device: the confirm text names the bridge",
    res.alsoClears ~= nil and
    (function()
      for _, label in ipairs(res.alsoClears) do
        if string.find(label, "SmartThings", 1, true) then return true end
      end
      return false
    end)(), table.concat(res.alsoClears or {}, ", "))
  state._cleanup()
end

-- == Removing the last Hue device leaves no stale group =====================

do
  local state, harness = makeHarness({
    config = encodeJson({
      id = "hub-1", enableXMPP = 1, unknownDevices = {}, scenes = {}, scenes2 = {}, programs = {},
      gateways = { ["gw"] = { type = "hue", name = "Philips hue", status = "ok", udn = "gw" } },
      devices = {
        ["only"] = { type = "lamp", name = "Only Lamp", gatewayId = "gw" },
      },
      groups = {
        ["all-lamps-group"] = {
          type = "lamp", groupType = "lamp", name = "LIGHTS", all = true, auto = true,
          sceneIds = {}, deviceIds = { "only" },
        },
        ["all-plugs-group"] = {
          type = "lamp", groupType = "plug", name = "PLUGS", all = true, auto = true,
          sceneIds = {}, deviceIds = {},
        },
      },
      maps = {},
    }),
  })
  local res = harness.remove({deviceId = "only"})
  local after = configOf(state.fs)
  check("last Hue device: the device and its bridge both go",
    res.ok == true and after.devices["only"] == nil and after.gateways["gw"] == nil)
  check("last Hue device: the now-empty LIGHTS and PLUGS groups go too",
    after.groups["all-lamps-group"] == nil and after.groups["all-plugs-group"] == nil)
  state._cleanup()
end

-- == Rollback on a failed save ==============================================

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
    failSaveNamed = "MapList",
  })
  local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
  local beforeMaps = state.fs["/data/resources/MapList.json"]
  local res = harness.remove({deviceId = "hue-lamp"})
  check("rollback: a failed MapList save reports the failure",
    res.ok == false and res.rolledBack == true, tostring(res and res.error))
  check("rollback: AutomationConfig is put back byte-identical",
    state.fs["/data/resources/AutomationConfig.json"] == beforeConfig)
  check("rollback: MapList is put back byte-identical",
    state.fs["/data/resources/MapList.json"] == beforeMaps)
  check("rollback: the revision is put back", state.digest.configVersion == 1)
  state._cleanup()
end

-- == Rollback on a rejected reload ==========================================

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
    failReloadOnce = true,
  })
  local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
  local res = harness.remove({deviceId = "hue-lamp"})
  check("rollback: a rejected reload rolls AutomationConfig back",
    res.ok == false and res.rolledBack == true and
    state.fs["/data/resources/AutomationConfig.json"] == beforeConfig,
    tostring(res and res.error))
  state._cleanup()
end

-- == Refusal while the cloud blocker is off =================================

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
    blocker = false,
  })
  local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
  local res = harness.remove({deviceId = "hue-lamp"})
  check("refusal: the blocker being off refuses the removal",
    res.ok == false and res.localOnly == true and
    string.find(tostring(res.error), "cloud blocker", 1, true) ~= nil,
    tostring(res and res.error))
  check("refusal: nothing is written or reloaded",
    #state.saves == 0 and #state.reloads == 0 and
    state.fs["/data/resources/AutomationConfig.json"] == beforeConfig)
  state._cleanup()
end

-- == An unknown id changes nothing ==========================================

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
  local beforeMaps = state.fs["/data/resources/MapList.json"]
  local res = harness.remove({deviceId = "not-a-device"})
  check("unknown id: the removal is a no-op", res.ok == true and res.noOp == true)
  check("unknown id: nothing is written, backed up or reloaded",
    #state.saves == 0 and #state.reloads == 0 and
    state.fs["/data/resources/AutomationConfig.json"] == beforeConfig and
    state.fs["/data/resources/MapList.json"] == beforeMaps and
    next(state.dirs) ~= nil and state.fs["/data/codex/resource-backups"] == nil)
  check("unknown id: a missing deviceId is refused",
    harness.remove({}).ok == false)
  state._cleanup()
end

-- == dryRun shows the plan and writes nothing ===============================

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
  local res = harness.remove({deviceId = "hue-lamp", dryRun = true})
  check("dryRun: the plan comes back", res.ok == true and res.dryRun == true and
    #(res.alsoClears or {}) >= 4)
  check("dryRun: nothing is written or reloaded",
    #state.saves == 0 and #state.reloads == 0 and
    state.fs["/data/resources/AutomationConfig.json"] == beforeConfig)
  state._cleanup()
end

-- == A hub with no AutomationConfig =========================================

do
  local state, harness = makeHarness({})
  state.fs["/data/resources/AutomationConfig.json"] = nil
  local res = harness.remove({deviceId = "hue-lamp"})
  check("no AutomationConfig: the removal is a quiet no-op",
    res.ok == true and res.noOp == true and #state.saves == 0)
  local list = harness.list()
  check("no AutomationConfig: the list is empty and quiet",
    list.ok == true and #(list.devices or {}) == 0)
  state._cleanup()
end

-- == A removal sticks across a Hue re-discovery (#504) =======================
-- The stock Hue plugin re-adds every lamp the bridge reports on every start
-- (hue.lua getAllDevicesAndStates -> device:addToAutomationConfig ->
-- common.addDevice, which also puts the lamp in LIGHTS), so a plain removal
-- came back at the next reboot. The removal now records the device on a
-- persisted ignore list, and a sweep after the plugin's re-discovery removes
-- it again; restoring clears the record and brings the device back.
-- simulateHueRediscovery replays the stock add-to-config half of that flow:
-- the device entry goes back into AutomationConfig and into its auto group.

local IGNORED_FILE = "/data/codex/home-control-ignored.json"

local function ignoredOf(fs)
  local text = fs[IGNORED_FILE]
  if not text then return nil, nil end
  local decoded = decodeJson(text)
  return type(decoded) == "table" and decoded.devices or nil, decoded
end

local function simulateHueRediscovery(fs, originalText, id)
  local original = decodeJson(originalText)
  local device = original.devices[id]
  assert(device, "no such device in the original config: " .. id)
  local config = configOf(fs)
  config.devices = config.devices or {}
  config.devices[id] = device
  config.groups = config.groups or {}
  -- common.lua addDevice: group type follows the device type, with a
  -- non-dimmable lamp (capabilities present, dimLevel off) landing in PLUGS.
  local groupType = device.type
  if groupType == "lamp" and type(device.capabilities) == "table" and
      not device.capabilities.dimLevel then
    groupType = "plug"
  end
  local names = {lamp = "LIGHTS", plug = "PLUGS", extScene = "SCENES"}
  local uid = "all-" .. groupType .. "s-group"
  if type(config.groups[uid]) ~= "table" then
    config.groups[uid] = {
      type = groupType, groupType = groupType, name = names[groupType] or "PLACEHOLDER",
      all = true, auto = true, sceneIds = {}, deviceIds = {},
    }
    if uid == "all-lamps-group" then
      config.groups["all-plugs-group"] = {
        type = "lamp", groupType = "plug", name = "PLUGS",
        all = true, auto = true, sceneIds = {}, deviceIds = {},
      }
    elseif uid == "all-plugs-group" then
      config.groups["all-lamps-group"] = {
        type = "lamp", groupType = "lamp", name = "LIGHTS",
        all = true, auto = true, sceneIds = {}, deviceIds = {},
      }
    end
  end
  local group = config.groups[uid]
  group.deviceIds = group.deviceIds or {}
  if not has(group.deviceIds, id) then
    table.insert(group.deviceIds, id)
  end
  fs["/data/resources/AutomationConfig.json"] = encodeJson(config)
end

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  if type(harness.checkIgnored) == "function" and type(harness.restore) == "function" then
    local res = harness.remove({deviceId = "hue-lamp"})
    local ignored = ignoredOf(state.fs)
    check("504: removal records the lamp on the ignore list",
      res.ok == true and ignored ~= nil and type(ignored["hue-lamp"]) == "table" and
      ignored["hue-lamp"].name == "Living Room Lamp",
      tostring(res and res.error))
    check("504: the lamp is gone before the re-discovery",
      configOf(state.fs).devices["hue-lamp"] == nil)

    simulateHueRediscovery(state.fs, fullConfigText(), "hue-lamp")
    local rediscovered = configOf(state.fs)
    check("504: the stock re-discovery brings the lamp and its LIGHTS seat back",
      rediscovered.devices["hue-lamp"] ~= nil and
      has(rediscovered.groups["all-lamps-group"].deviceIds, "hue-lamp"))

    local swept = harness.checkIgnored()
    local after = configOf(state.fs)
    check("504: the sweep after the re-discovery removes the lamp again",
      swept ~= nil and swept.ok == true and after.devices["hue-lamp"] == nil,
      tostring(swept and swept.error))
    check("504: the swept lamp is out of LIGHTS, its neighbour stays",
      not has(after.groups["all-lamps-group"].deviceIds, "hue-lamp") and
      has(after.groups["all-lamps-group"].deviceIds, "hue-other"))
    check("504: the sweep leaves the bridge in place",
      after.gateways["gw-hue"] ~= nil)

    local savesBefore = #state.saves
    check("504: a second sweep with nothing to do writes nothing",
      harness.checkIgnored() == nil and #state.saves == savesBefore)

    local restored = harness.restore({deviceId = "hue-lamp"})
    local ignoredAfter = ignoredOf(state.fs)
    local back = configOf(state.fs)
    check("504: restoring clears the ignore record and brings the lamp back",
      restored.ok == true and restored.restored == true and
      (ignoredAfter == nil or ignoredAfter["hue-lamp"] == nil) and
      back.devices["hue-lamp"] ~= nil and
      back.devices["hue-lamp"].name == "Living Room Lamp",
      tostring(restored and restored.error))
    check("504: the restored lamp is back in LIGHTS",
      has(back.groups["all-lamps-group"].deviceIds, "hue-lamp"))

    simulateHueRediscovery(state.fs, fullConfigText(), "hue-lamp")
    harness.checkIgnored()
    local again = configOf(state.fs)
    local seats = 0
    for _, member in ipairs(again.groups["all-lamps-group"].deviceIds) do
      if member == "hue-lamp" then seats = seats + 1 end
    end
    check("504: after a restore the re-discovery changes nothing",
      again.devices["hue-lamp"] ~= nil and seats == 1)
  else
    check("504: the ignore sweep and restore ops exist (synthetic)", false)
  end
  state._cleanup()
end

do
  -- #549: the sweep must not starve the writer requests the worker loop
  -- exists to answer. A queued request goes first, and a successful sweep
  -- cools down so a bridge that re-adds the device on every refresh cannot
  -- chain backup + saves + engine reloads pass after pass.
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  if type(harness.checkIgnored) == "function" and type(harness.restore) == "function" then
    local res = harness.remove({deviceId = "hue-lamp"})
    check("549 setup: the lamp removal recorded the ignore entry", res.ok == true)
    simulateHueRediscovery(state.fs, fullConfigText(), "hue-lamp")

    state.fs["/var/volatile/codex-activity-request.json"] =
      '{"id":"probe","op":"ListAutomationDevices"}'
    local savesBefore = #state.saves
    check("549: the sweep waits behind a queued writer request",
      harness.checkIgnored() == nil and #state.saves == savesBefore and
      configOf(state.fs).devices["hue-lamp"] ~= nil)
    state.fs["/var/volatile/codex-activity-request.json"] = nil

    local swept = harness.checkIgnored()
    check("549: the sweep runs once the request queue is clear",
      swept ~= nil and swept.ok == true and
      configOf(state.fs).devices["hue-lamp"] == nil,
      tostring(swept and swept.error))

    simulateHueRediscovery(state.fs, fullConfigText(), "hue-lamp")
    savesBefore = #state.saves
    check("549: a successful sweep cools down instead of repeating next pass",
      harness.checkIgnored() == nil and #state.saves == savesBefore)
    harness.sweepCooldownTicks = 0
    local again = harness.checkIgnored()
    check("549: the sweep runs again once the cooldown expires",
      again ~= nil and again.ok == true and
      configOf(state.fs).devices["hue-lamp"] == nil,
      tostring(again and again.error))
  else
    check("549: the ignore sweep op exists (synthetic)", false)
  end
  state._cleanup()
end

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  if type(harness.checkIgnored) == "function" and type(harness.restore) == "function" then
    local res = harness.remove({deviceId = "st-plug"})
    local afterRemove = configOf(state.fs)
    check("504 bridge: removing the last device still removes the bridge",
      res.ok == true and afterRemove.gateways["gw-other"] == nil and
      res.gatewayRemoved == "gw-other")

    simulateHueRediscovery(state.fs, fullConfigText(), "st-plug")
    harness.checkIgnored()
    local afterSweep = configOf(state.fs)
    check("504 bridge: the sweep removes the re-added plug without the bridge",
      afterSweep.devices["st-plug"] == nil and afterSweep.gateways["gw-other"] == nil and
      not has(afterSweep.groups["all-lamps-group"].deviceIds, "st-plug"))

    local restored = harness.restore({deviceId = "st-plug"})
    local back = configOf(state.fs)
    check("504 bridge: restoring brings the device and its bridge back",
      restored.ok == true and back.devices["st-plug"] ~= nil and
      back.gateways["gw-other"] ~= nil and
      has(back.groups["all-lamps-group"].deviceIds, "st-plug"),
      tostring(restored and restored.error))
  else
    check("504 bridge: the ignore sweep and restore ops exist", false)
  end
  state._cleanup()
end

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
    failSaveNamed = "MapList",
  })
  if type(harness.checkIgnored) == "function" and type(harness.restore) == "function" then
    local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
    local beforeIgnored = state.fs[IGNORED_FILE]
    local res = harness.remove({deviceId = "hue-lamp"})
    local ignored = ignoredOf(state.fs)
    check("504 rollback: a failed removal does not record an ignore",
      res.ok == false and res.rolledBack == true and
      state.fs["/data/resources/AutomationConfig.json"] == beforeConfig and
      state.fs[IGNORED_FILE] == beforeIgnored and
      (ignored == nil or ignored["hue-lamp"] == nil),
      tostring(res and res.error))
  else
    check("504 rollback: the ignore sweep and restore ops exist", false)
  end
  state._cleanup()
end

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  if type(harness.checkIgnored) == "function" and type(harness.restore) == "function" then
    harness.remove({deviceId = "hue-lamp"})
    local function listed(id)
      for _, device in ipairs(harness.list().devices or {}) do
        if device.id == id then return device end
      end
      return nil
    end
    local ignoredEntry = listed("hue-lamp")
    check("504 list: a removed lamp stays listed as ignored",
      ignoredEntry ~= nil and ignoredEntry.ignored == true and
      ignoredEntry.name == "Living Room Lamp" and
      ignoredEntry.gatewayId == "gw-hue")
    check("504 list: a kept lamp is not marked ignored",
      listed("hue-other") ~= nil and listed("hue-other").ignored ~= true)
    harness.restore({deviceId = "hue-lamp"})
    local backEntry = listed("hue-lamp")
    check("504 list: a restored lamp lists as a normal device again",
      backEntry ~= nil and backEntry.ignored ~= true)
  else
    check("504 list: the ignore sweep and restore ops exist", false)
  end
  state._cleanup()
end

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  if type(harness.checkIgnored) == "function" and type(harness.restore) == "function" then
    harness.remove({deviceId = "hue-lamp"})
    local savesAfterRemove = #state.saves
    state.fs["/data/codex/cloud_blocker.conf"] = "0\n"
    simulateHueRediscovery(state.fs, fullConfigText(), "hue-lamp")
    local swept = harness.checkIgnored()
    check("504 blocker: with the blocker off the sweep leaves the hub alone",
      swept == nil and #state.saves == savesAfterRemove and
      configOf(state.fs).devices["hue-lamp"] ~= nil)
    check("504 blocker: with the blocker off a restore is refused",
      harness.restore({deviceId = "hue-lamp"}).ok == false)
  else
    check("504 blocker: the ignore sweep and restore ops exist", false)
  end
  state._cleanup()
end

do
  local state, harness = makeHarness({})
  if type(harness.checkIgnored) == "function" and type(harness.restore) == "function" then
    local before = decodeJson(HUB1)
    local res = harness.remove({deviceId = HUB1_LAMP})
    check("504 Hub 1: the removal records the lamp as ignored",
      res.ok == true and (ignoredOf(state.fs) or {})[HUB1_LAMP] ~= nil,
      tostring(res and res.error))
    simulateHueRediscovery(state.fs, HUB1, HUB1_LAMP)
    harness.checkIgnored()
    local after = configOf(state.fs)
    check("504 Hub 1: after the re-discovery the lamp is gone again",
      after.devices[HUB1_LAMP] == nil and
      countOf(after.devices) == countOf(before.devices) - 1)
    check("504 Hub 1: the lamp is out of LIGHTS and the bridge stays",
      not has(after.groups["all-lamps-group"].deviceIds, HUB1_LAMP) and
      after.gateways[HUB1_BRIDGE] ~= nil)
  else
    check("504 Hub 1: the ignore sweep and restore ops exist", false)
  end
  state._cleanup()
end

-- == Add back after removing the only lamp recreates LIGHTS/PLUGS (#506) =====
-- remove() deletes empty LIGHTS and PLUGS groups; restore() used to read a
-- nil global `deviceType` instead of device.type, crashing after it had
-- already cleared the ignore record, so the lamp was neither ignored nor
-- back in AutomationConfig.

-- A crash inside restore() is reported as a failed restore instead of
-- aborting the whole suite, so the old code fails these checks outright.
local function restoreForTest(harness, id)
  local ok, result = pcall(harness.restore, {deviceId = id})
  if not ok then
    return {ok = false, crashed = true, error = tostring(result)}
  end
  return result
end

do
  local state, harness = makeHarness({
    config = encodeJson({
      id = "hub-1", enableXMPP = 1, unknownDevices = {}, scenes = {}, scenes2 = {}, programs = {},
      gateways = { ["gw"] = { type = "hue", name = "Philips hue", status = "ok", udn = "gw" } },
      devices = {
        ["only"] = {
          type = "lamp", name = "Only Lamp", gatewayId = "gw",
          capabilities = { dimLevel = true },
        },
      },
      groups = {
        ["all-lamps-group"] = {
          type = "lamp", groupType = "lamp", name = "LIGHTS", all = true, auto = true,
          sceneIds = {}, deviceIds = { "only" },
        },
        ["all-plugs-group"] = {
          type = "lamp", groupType = "plug", name = "PLUGS", all = true, auto = true,
          sceneIds = {}, deviceIds = {},
        },
      },
      maps = {},
    }),
  })
  local res = harness.remove({deviceId = "only"})
  local afterRemove = configOf(state.fs)
  local ignoredBefore = state.fs[IGNORED_FILE]
  check("506: removing the only lamp deletes LIGHTS and PLUGS",
    res.ok == true and afterRemove.groups["all-lamps-group"] == nil and
    afterRemove.groups["all-plugs-group"] == nil and
    (ignoredOf(state.fs) or {}).only ~= nil,
    tostring(res and res.error))

  local restored = restoreForTest(harness, "only")
  local back = configOf(state.fs)
  local ignoredAfter = ignoredOf(state.fs)
  check("506: add back after the groups were deleted succeeds",
    restored.ok == true and restored.restored == true and
    back.devices.only ~= nil and back.gateways.gw ~= nil and
    (ignoredAfter == nil or ignoredAfter.only == nil),
    tostring(restored and restored.error))
  check("506: add back recreates LIGHTS and seats the lamp in it",
    back.groups["all-lamps-group"] ~= nil and
    back.groups["all-lamps-group"].name == "LIGHTS" and
    back.groups["all-lamps-group"].groupType == "lamp" and
    has(back.groups["all-lamps-group"].deviceIds, "only"))
  check("506: add back recreates the PLUGS companion group",
    back.groups["all-plugs-group"] ~= nil and
    back.groups["all-plugs-group"].name == "PLUGS" and
    back.groups["all-plugs-group"].groupType == "plug")
  check("506: the restored lamp is back in the list as a normal device",
    (function()
      for _, device in ipairs(harness.list().devices or {}) do
        if device.id == "only" then return device.ignored ~= true end
      end
      return false
    end)())
  state._cleanup()
end

-- A failure partway through a restore must leave the device ignored and the
-- config untouched (#506): the ignore record used to be cleared before the
-- failing work, so the device disappeared from both. Forcing an error in the
-- group-recreation step is the exact shape of the crash.

do
  local state, harness = makeHarness({
    config = encodeJson({
      id = "hub-1", enableXMPP = 1, unknownDevices = {}, scenes = {}, scenes2 = {}, programs = {},
      gateways = { ["gw"] = { type = "hue", name = "Philips hue", status = "ok", udn = "gw" } },
      devices = {
        ["only"] = {
          type = "lamp", name = "Only Lamp", gatewayId = "gw",
          capabilities = { dimLevel = true },
        },
      },
      groups = {
        ["all-lamps-group"] = {
          type = "lamp", groupType = "lamp", name = "LIGHTS", all = true, auto = true,
          sceneIds = {}, deviceIds = { "only" },
        },
        ["all-plugs-group"] = {
          type = "lamp", groupType = "plug", name = "PLUGS", all = true, auto = true,
          sceneIds = {}, deviceIds = {},
        },
      },
      maps = {},
    }),
  })
  harness.remove({deviceId = "only"})
  local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
  local beforeSaves = #state.saves
  local beforeReloads = #state.reloads
  harness.addToAutoGroup = function() error("forced mid-restore failure") end
  local res = restoreForTest(harness, "only")
  check("506 failure: a mid-restore error reports a failed restore",
    res.ok == false and
    string.find(tostring(res.error),
      "could not restore the device into the home%-control configuration", 1) ~= nil and
    string.find(tostring(res.error), "forced mid%-restore failure", 1) ~= nil,
    tostring(res and res.error))
  check("506 failure: the ignore record is intact",
    (ignoredOf(state.fs) or {}).only ~= nil)
  check("506 failure: AutomationConfig is unchanged",
    state.fs["/data/resources/AutomationConfig.json"] == beforeConfig)
  check("506 failure: nothing is saved or reloaded",
    #state.saves == beforeSaves and #state.reloads == beforeReloads)
  check("506 failure: the device is still listed as ignored",
    (function()
      for _, device in ipairs(harness.list().devices or {}) do
        if device.id == "only" then return device.ignored == true end
      end
      return false
    end)())
  state._cleanup()
end

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  harness.remove({deviceId = "hue-lamp"})
  state.failSaveNamed = "AutomationConfig"
  local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
  local beforeIgnored = state.fs[IGNORED_FILE]
  local beforeReloads = #state.reloads
  local res = restoreForTest(harness, "hue-lamp")
  check("506 rollback: a failed restore reports the failure",
    res.ok == false and res.rolledBack == true, tostring(res and res.error))
  check("506 rollback: the ignore record is intact",
    (ignoredOf(state.fs) or {})["hue-lamp"] ~= nil and
    ignoredOf(state.fs)["hue-lamp"].name == "Living Room Lamp")
  check("506 rollback: AutomationConfig is unchanged",
    state.fs["/data/resources/AutomationConfig.json"] == beforeConfig)
  check("506 rollback: the rollback reloads each resource once",
    #state.reloads == beforeReloads + 2 and
    state.reloads[beforeReloads + 1] == "MapList" and
    state.reloads[beforeReloads + 2] == "AutomationConfig",
    table.concat(state.reloads, ","))
  check("506 rollback: the device is still listed as ignored",
    (function()
      for _, device in ipairs(harness.list().devices or {}) do
        if device.id == "hue-lamp" then return device.ignored == true end
      end
      return false
    end)())
  state._cleanup()
end

-- The same all-or-nothing rule for the engine refusing the config_new reload.

do
  local state, harness = makeHarness({
    config = fullConfigText(),
    mapList = fullMapListText(),
    activityList = activityListText(),
  })
  harness.remove({deviceId = "hue-lamp"})
  state.failReloadOnce = true
  local beforeConfig = state.fs["/data/resources/AutomationConfig.json"]
  local beforeIgnored = state.fs[IGNORED_FILE]
  local res = restoreForTest(harness, "hue-lamp")
  check("506 rollback: a rejected reload rolls the restore back",
    res.ok == false and res.rolledBack == true, tostring(res and res.error))
  check("506 rollback: a rejected reload leaves the ignore record intact",
    (ignoredOf(state.fs) or {})["hue-lamp"] ~= nil and
    ignoredOf(state.fs)["hue-lamp"].name == "Living Room Lamp")
  check("506 rollback: a rejected reload leaves AutomationConfig unchanged",
    state.fs["/data/resources/AutomationConfig.json"] == beforeConfig)
  state._cleanup()
end

io.open, os.remove, os.rename = realIoOpen, realOsRemove, realOsRename
print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
