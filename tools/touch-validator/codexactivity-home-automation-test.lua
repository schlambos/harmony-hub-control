-- LuaJIT tests for the #301 AutomationConfig home-control repair in
-- payload/activity/codexactivity.lua: when MapList gives a Companion home
-- key (Ha1-Ha4) a Melodious assignment and AutomationConfig.json's "maps"
-- section still binds the same key (a leftover Logitech/Hue binding), the
-- repair deletes only that button's AutomationConfig entry (backed up
-- first) and reloads the engine's AutomationConfig. Keys with only an
-- AutomationConfig binding, ButtonHomeControlAction ("set up elsewhere") keys,
-- and healthy hubs are left byte-identical.
--
-- Same fake-filesystem harness style as codexactivity-remote-map-repair-test
-- (fake io/os over /data paths; in-memory resources store). The plugin is
-- loaded with stub engine modules; the repair table is reached through the
-- plugin's upvalues. No hub is contacted.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-home-automation-test.lua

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

-- A Melodious assignment: a HardRemoteButton with a ButtonCommandAction press.
local function melodiousButton(key)
  return {
    __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 100, ButtonState = 1,
    ButtonKey = key,
    ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = 10, CommandName = "On", ["FunctionId-"] = 0, Order = 0, EventType = 1, Id = 0 },
    ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
  }
end

-- A legacy Logitech binding: a ButtonHomeControlAction press ("set up elsewhere").
local function elsewhereButton(key)
  return {
    __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 101, ButtonState = 1,
    ButtonKey = key,
    ButtonAction = { __type = "ButtonHomeControlAction", ["DeviceId-"] = 55, Order = 0, EventType = 1, Id = 0 },
    ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
  }
end

local function mapListText(rootButtons)
  return encodeJson({
    ButtonMaps = {
      {
        ButtonMapIdentifier = "16422Root",
        Buttons = rootButtons,
        Sequences = {},
      },
    },
  })
end

local function buttonMapText(maps)
  return encodeJson({ ButtonMaps = maps })
end

-- A button whose only owned action is the long press.
local function longOnlyButton(key)
  return {
    __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 102, ButtonState = 1,
    ButtonKey = key,
    ButtonAction = NULL,
    ButtonLongPressAction = { __type = "ButtonCommandAction", ["DeviceId-"] = 10, CommandName = "Off", ["FunctionId-"] = 0, Order = 0, EventType = 2, Id = 0 },
    ButtonDoublePressAction = NULL,
  }
end

-- A button that does nothing in its activity: the map's "Nothing" sequence.
local function nothingButton(key, sequenceId)
  return {
    __type = "HardRemoteButton", FunctionGroupType = 0, ButtonId = 103, ButtonState = 1,
    ButtonKey = key,
    ButtonAction = { __type = "ButtonSequenceAction", SequenceId = sequenceId, Order = 0, EventType = 1, Id = 0 },
    ButtonLongPressAction = NULL, ButtonDoublePressAction = NULL,
  }
end

local function nothingSequence(sequenceId)
  return {
    __type = "Sequence", SequenceId = sequenceId, Name = "Nothing",
    Actions = { { __type = "ButtonDelayAction", Duration = 0, Order = 1 } },
  }
end

local function automationText(bindings)
  return encodeJson({
    id = "hub-1", enableXMPP = 1, devices = {}, programs = {},
    maps = bindings, scenes = {}, scenes2 = {}, groups = {}, gateways = {}, unknownDevices = {},
  })
end

local function hueBinding(key)
  return { press = { targetId = "hue-1", targetType = "device" } }
end

local realIoOpen = io.open
local realOsRemove = os.remove
local realOsRename = os.rename

-- One harness per scenario: fresh fake filesystem + resources, plugin loaded
-- against it, worker started. Returns state plus the repair table.
local function makeHarness(opts)
  opts = opts or {}
  local fs = {
    ["/data/codex/cloud_blocker.conf"] = opts.blocker == false and "0\n" or "1\n",
    ["/data/resources/MapList.json"] = opts.buttonMaps and buttonMapText(opts.buttonMaps) or mapListText(opts.rootButtons or {}),
    ["/data/resources/AutomationConfig.json"] = automationText(opts.bindings or {}),
    ["/data/resources/ActivityList.json"] = '{"Activities":[]}',
    ["/data/resources/DeviceList.json"] = '{"DevicesWithFeatures":[]}',
    ["/data/resources/FunctionList.json"] = '{"FunctionMaps":[]}',
    ["/data/resources/ProtocolList.json"] = '{"Protocols":[]}',
  }
  if opts.flag then fs["/data/codex/repair_remote_maps"] = "" end
  local dirs = { ["/data"] = true, ["/data/codex"] = true, ["/data/codex/resource-backups"] = true }
  local index = {}
  local idxN = 0
  for k in pairs({ MapList = true, AutomationConfig = true, ActivityList = true, DeviceList = true, FunctionList = true, ProtocolList = true }) do
    idxN = idxN + 1
    index[k] = { etag = '"seed-' .. idxN .. '"', hetag = tostring(idxN) }
  end
  local state = {
    fs = fs, dirs = dirs, index = index,
    saves = {}, reloads = {},
    failReloadOnce = opts.failReloadOnce or false,
    failSaveOnce = opts.failSaveOnce or false,
    digest = setmetatable({ configVersion = opts.configVersion or 1, stateVersion = 1 }, {
      __index = { saveStateDigest = function() end }
    }),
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
      yield = function() end,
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
        if state.failSaveOnce then
          state.failSaveOnce = false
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
    return { broadcastEvent = function() end, createResponse = function() return {} end }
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
  if not repair or not repair.homeControlAutomation then
    error("could not reach the home-control AutomationConfig repair in codexactivity.lua")
  end
  local harness = repair.homeControlAutomation

  local function cleanup()
    io.open, os.remove, os.rename = realIoOpen, realOsRemove, realOsRename
  end
  state._cleanup = cleanup
  return state, harness
end

local function aclOf(fs)
  local entry = decodeJson(fs["/data/resources/AutomationConfig.json"])
  return entry.maps
end

-- == Pure helper shapes =====================================================

 do
  local state, harness = makeHarness({})
  local keys = harness.melodiousKeys(decodeJson(mapListText({ melodiousButton("Ha1"), elsewhereButton("Ha3") })))
  check("a Melodious press counts as an assignment", keys.Ha1 == true and keys.Ha3 == nil)
  check("an unowned press counts as no assignment",
    next(harness.melodiousKeys({})) == nil)
  local assigned = { Ha1 = true }
  local conflicts = harness.conflicts(
    decodeJson(automationText({ gw = { buttons = { HOME_CONTROL_0 = hueBinding(), HOME_CONTROL_1 = hueBinding() } } })),
    assigned)
  check("conflicts only mention keys Melodious assigns",
    #conflicts == 1 and conflicts[1].key == "Ha1" and conflicts[1].bmapKey == "HOME_CONTROL_0")
  state._cleanup()
end

-- == Conflict: the entry goes, everything else stays ======================

 do
  local state, harness = makeHarness({
    rootButtons = { melodiousButton("Ha1") },
    bindings = { ["hue-gateway"] = { buttons = { HOME_CONTROL_0 = hueBinding(), HOME_CONTROL_1 = hueBinding() } },
                 ["other-gateway"] = { buttons = { HOME_CONTROL_2 = hueBinding() } } },
  })
  local beforeAutomation = state.fs["/data/resources/AutomationConfig.json"]
  local beforeMapList = state.fs["/data/resources/MapList.json"]
  local res = harness.run()
  local maps = aclOf(state.fs)
  check("the conflicting Hue entry is removed", res.ok and maps["hue-gateway"].buttons.HOME_CONTROL_0 == nil, encodeJson(maps))
  check("unrelated entries in the same gateway stay", maps["hue-gateway"].buttons.HOME_CONTROL_1 ~= nil)
  check("other gateways stay untouched", maps["other-gateway"].buttons.HOME_CONTROL_2 ~= nil)
  check("MapList is byte-identical", state.fs["/data/resources/MapList.json"] == beforeMapList)
  check("exactly one AutomationConfig save and one reload",
    #state.saves == 1 and state.saves[1] == "AutomationConfig" and #state.reloads == 1 and state.reloads[1] == "AutomationConfig",
    table.concat(state.saves, ",") .. " / " .. table.concat(state.reloads, ","))
  check("a backup holds the pre-edit AutomationConfig", res.backupDir ~= nil and
    state.fs[res.backupDir .. "/AutomationConfig.json"] == beforeAutomation)
  check("the removed key is reported", res.removed and #res.removed == 1 and res.removed[1] == "Ha1")
  state._cleanup()
end

-- == Only AutomationConfig: untouched ======================================

 do
  local state, harness = makeHarness({
    rootButtons = {},
    bindings = { gw = { buttons = { HOME_CONTROL_1 = hueBinding() } } },
  })
  local beforeAutomation = state.fs["/data/resources/AutomationConfig.json"]
  local res = harness.run()
  check("a binding-only hub is a no-op", res.ok and res.noOp == true and #state.saves == 0 and #state.reloads == 0)
  check("AutomationConfig stays byte-identical",
    state.fs["/data/resources/AutomationConfig.json"] == beforeAutomation)
  state._cleanup()
end

-- == Set up elsewhere: untouched ===========================================

 do
  local state, harness = makeHarness({
    rootButtons = { elsewhereButton("Ha3") },
    bindings = { gw = { buttons = { HOME_CONTROL_2 = hueBinding() } } },
  })
  local res = harness.run()
  check("a ButtonHomeControlAction key is not treated as assigned",
    res.ok and res.noOp == true and #state.saves == 0)
  state._cleanup()
end

-- == Assignment outside 16422Root (#468) =====================================
-- #316 only scanned 16422Root. An assignment saved for one activity, on the
-- other Companion equad (16423, which the stock pass rebuilds just the same),
-- or as a long press only, still conflicts with the leftover binding.

 do
  local state, harness = makeHarness({
    buttonMaps = {
      { ButtonMapIdentifier = "16422Root", Buttons = {}, Sequences = {} },
      { ButtonMapIdentifier = "16422Activity100", Buttons = { melodiousButton("Ha2") }, Sequences = {} },
    },
    bindings = { gw = { buttons = { HOME_CONTROL_0 = hueBinding(), HOME_CONTROL_1 = hueBinding() } } },
  })
  local res = harness.run()
  local maps = aclOf(state.fs)
  check("an activity-only assignment removes its leftover binding",
    res.ok and maps.gw.buttons.HOME_CONTROL_1 == nil and maps.gw.buttons.HOME_CONTROL_0 ~= nil,
    encodeJson(maps))
  state._cleanup()
end

 do
  local state, harness = makeHarness({
    buttonMaps = {
      { ButtonMapIdentifier = "16423Root", Buttons = { melodiousButton("Ha3") }, Sequences = {} },
    },
    bindings = { gw = { buttons = { HOME_CONTROL_2 = hueBinding() } } },
  })
  local res = harness.run()
  local maps = aclOf(state.fs)
  check("a 16423Root assignment removes its leftover binding",
    res.ok and maps.gw.buttons.HOME_CONTROL_2 == nil, encodeJson(maps))
  state._cleanup()
end

 do
  local state, harness = makeHarness({
    buttonMaps = {
      { ButtonMapIdentifier = "16423Activity100", Buttons = { melodiousButton("Ha1") }, Sequences = {} },
    },
    bindings = { gw = { buttons = { HOME_CONTROL_0 = hueBinding() } } },
  })
  local res = harness.run()
  local maps = aclOf(state.fs)
  check("a 16423 activity assignment removes its leftover binding",
    res.ok and maps.gw.buttons.HOME_CONTROL_0 == nil, encodeJson(maps))
  state._cleanup()
end

 do
  local state, harness = makeHarness({
    rootButtons = { longOnlyButton("Ha4") },
    bindings = { gw = { buttons = { HOME_CONTROL_3 = hueBinding() } } },
  })
  local res = harness.run()
  local maps = aclOf(state.fs)
  check("a long-press-only assignment removes its leftover binding",
    res.ok and maps.gw.buttons.HOME_CONTROL_3 == nil, encodeJson(maps))
  state._cleanup()
 end

 do
  local state, harness = makeHarness({
    buttonMaps = {
      { ButtonMapIdentifier = "16422Activity100",
        Buttons = { nothingButton("Ha1", 77) },
        Sequences = { nothingSequence(77) } },
    },
    bindings = { gw = { buttons = { HOME_CONTROL_0 = hueBinding() } } },
  })
  local res = harness.run()
  check("turning a button off in one activity keeps the leftover binding",
    res.ok and res.noOp == true and #state.saves == 0)
  state._cleanup()
end

-- == Healthy hub: byte-identical, no backup ================================

 do
  local state, harness = makeHarness({
    rootButtons = { melodiousButton("Ha1") },
    bindings = {},
  })
  local beforeAutomation = state.fs["/data/resources/AutomationConfig.json"]
  local res = harness.run()
  check("a healthy hub is a no-op", res.ok and res.noOp == true)
  check("a healthy hub writes nothing, not even a backup",
    #state.saves == 0 and #state.reloads == 0 and
    state.fs["/data/resources/AutomationConfig.json"] == beforeAutomation)
  state._cleanup()
end

-- == Rollback on reload rejection ===========================================

 do
  local state, harness = makeHarness({
    rootButtons = { melodiousButton("Ha2") },
    bindings = { gw = { buttons = { HOME_CONTROL_1 = hueBinding() } } },
    failReloadOnce = true,
  })
  local beforeAutomation = state.fs["/data/resources/AutomationConfig.json"]
  local res = harness.run()
  check("a rejected reload rolls AutomationConfig back",
    res.ok == false and res.rolledBack == true and
    state.fs["/data/resources/AutomationConfig.json"] == beforeAutomation,
    tostring(res.error))
  state._cleanup()
end

-- == checkAuto: boot, then new-revision trigger ============================

 do
  local state, harness = makeHarness({
    rootButtons = { melodiousButton("Ha1") },
    bindings = { gw = { buttons = { HOME_CONTROL_0 = hueBinding() } } },
    configVersion = 7,
  })
  harness.bootChecked = true
  harness.lastConfigVersion = 7
  harness.checkAuto()
  check("checkAuto stays idle without a new revision", #state.saves == 0)
  state.digest.configVersion = 8
  harness.checkAuto()
  check("checkAuto repairs right after a new config revision", #state.saves == 1)
  harness.checkAuto()
  check("checkAuto does not rerun on the same revision", #state.saves == 1)
  state._cleanup()
end

 do
  local state, harness = makeHarness({
    rootButtons = { melodiousButton("Ha1") },
    bindings = { gw = { buttons = { HOME_CONTROL_0 = hueBinding() } } },
  })
  harness.checkAuto()
  check("checkAuto repairs the conflict at boot", #state.saves == 1)
  state._cleanup()
end

io.open, os.remove, os.rename = realIoOpen, realOsRemove, realOsRename
print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
