-- LuaJIT tests for #307: each device's Input remembered across hub reboots,
-- and SetTrackedState, the correction that sends nothing, in
-- payload/activity/codexactivity.lua (remoteMapRepair.trackedState).
--
-- No hub is contacted and nothing is written to a real disk: /data and
-- /var/volatile are an in-memory fake. The engine modules are stubs, but the
-- state and device miniatures below follow the stock code the feature wraps:
--   re/luaworks/tasks/harmonyengine/model/state.lua   getRelativeStateCommands
--                                                      (lines 188-265),
--                                                      getDiscreteStateCommands,
--                                                      getStateIndex, TYPE
--   re/luaworks/tasks/harmonyengine/model/device.lua  getStateCommands (314),
--                                                      forceState (285)
--   re/luaworks/tasks/harmonyengine/loader/userconfigreader.lua
--                                                      getDevicesConfiguration
--   re/luaworks/tasks/harmonyengine/main.lua          updateDeviceStates (221)
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-device-state-test.lua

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

-- == Minimal JSON (test code only) ===========================================
local NULL = setmetatable({}, { __tostring = function() return "null" end })

local function encodeJson(value)
  if value == NULL or value == nil then return "null" end
  local kind = type(value)
  if kind == "boolean" then return tostring(value) end
  if kind == "number" then
    if value == math.floor(value) then return string.format("%d", value) end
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
  if count == 0 then return "{}" end
  if count == #value then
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
        local map = { n = "\n", t = "\t", r = "\r", b = "\b", f = "\f" }
        out[#out + 1] = map[esc] or esc
        pos = pos + 2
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
    end
    local s = text:match("^%-?%d+%.?%d*[eE]?[%-+]?%d*", pos)
    if not s or s == "" then error("bad JSON at " .. pos) end
    pos = pos + #s
    return tonumber(s)
  end
  return parseValue()
end

-- == The fake disk ==========================================================
-- /data and /var/volatile live in memory; everything else is the real disk.
local fs = {
  files = {},       -- path -> text
  reads = {},       -- path -> number of read opens
  writes = 0,       -- every successful publish (the rename onto the file)
  failWrite = false, -- the next write fails part way: an interrupted write
}

local function fsReset()
  fs.files = {}
  fs.reads = {}
  fs.writes = 0
  fs.failWrite = false
end

local function fsSeed(path, text)
  fs.files[path] = text
end

local realOpen, realRemove, realRename = io.open, os.remove, os.rename
local function fakePath(path)
  if type(path) ~= "string" then return nil end
  if path:sub(1, 6) == "/data/" or path:sub(1, 14) == "/var/volatile/" then return path end
  return nil
end

io.open = function(path, mode)
  local fake = fakePath(path)
  if not fake then return realOpen(path, mode) end
  mode = mode or "r"
  if mode:find("r", 1, true) then
    fs.reads[fake] = (fs.reads[fake] or 0) + 1
    local text = fs.files[fake]
    if text == nil then return nil, "no such file" end
    return {
      read = function(_, what) return text end,
      close = function() end,
    }
  end
  if mode:find("a", 1, true) then
    local buffer = { fs.files[fake] or "" }
    return {
      write = function(_, ...) for _, part in ipairs({ ... }) do buffer[#buffer + 1] = part end return true end,
      close = function() fs.files[fake] = table.concat(buffer) end,
    }
  end
  local buffer = {}
  local handle
  handle = {
    write = function(_, ...)
      if fs.failWrite then
        -- Half the bytes reach the disk, then the write fails.
        buffer[#buffer + 1] = "{\"partial"
        fs.files[fake] = table.concat(buffer)
        return nil, "no space left on device"
      end
      for _, part in ipairs({ ... }) do buffer[#buffer + 1] = part end
      return true
    end,
    close = function()
      if not fs.failWrite then fs.files[fake] = table.concat(buffer) end
    end,
  }
  return handle
end

os.remove = function(path)
  local fake = fakePath(path)
  if not fake then return realRemove(path) end
  if fs.files[fake] == nil then return nil, "no such file" end
  fs.files[fake] = nil
  return true
end

os.rename = function(from, to)
  local fakeFrom, fakeTo = fakePath(from), fakePath(to)
  if not fakeFrom or not fakeTo then return realRename(from, to) end
  if fs.files[fakeFrom] == nil then return nil, "no such file" end
  fs.files[fakeTo] = fs.files[fakeFrom]
  fs.files[fakeFrom] = nil
  fs.writes = fs.writes + 1
  return true
end

-- == Stock miniatures =======================================================
local TYPE = { DISCRETE = 1, RELATIVE = 2 }

local function contains(list, value)
  for _, item in ipairs(list) do
    if item == value then return true end
  end
  return false
end

-- model/state.lua getStateIndex
local function getStateIndex(state, stateValue)
  local index = 0
  for i, value in ipairs(state.values) do
    index = index + 1
    if value == stateValue then break end
  end
  return index
end

-- An action: SendCommand queues the device's command, SetValue asks the device
-- for its state commands, ForceValue sets the tracked value (model/action.lua).
local function sendAction(commandName)
  return {
    name = "SendCommand",
    parameters = { Command = commandName },
    getCommands = function(self, device, list)
      if device.commands[self.parameters.Command] then
        list[#list + 1] = { name = self.parameters.Command, deviceId = device.id }
      end
    end,
  }
end

local function setValueAction(stateName, value)
  return {
    name = "SetValue",
    parameters = { State = stateName, Value = value },
    getCommands = function(self, device, list, stateDelay, helpStage)
      device:getStateCommands(self.parameters.State, self.parameters.Value, list, helpStage)
    end,
  }
end

local function forceValueAction(stateName, value)
  return {
    name = "ForceValue",
    parameters = { State = stateName, Value = value },
    getCommands = function(self, device, list, stateDelay, helpStage)
      device:forceState(self.parameters.State, self.parameters.Value)
    end,
  }
end

-- model/state.lua getRelativeStateCommands: the walk a relative-input TV uses
-- (Input, then Up or Down as often as the distance, then OK).
local function getRelativeStateCommands(state, toValue, device, list, helpStage)
  if helpStage and helpStage == "sync" then
    for _, action in ipairs(state.startActions) do action:getCommands(device, list, state.delay) end
    for _, action in ipairs(state.nextActions) do action:getCommands(device, list, state.delay) end
    for _, action in ipairs(state.finishActions) do action:getCommands(device, list, state.delay) end
    state.currentRelativeState = getStateIndex(state, toValue)
    return
  end
  if state.values[state.currentRelativeState] == toValue then
    return
  end
  for _, action in ipairs(state.startActions) do action:getCommands(device, list, state.delay) end
  local toIndex = getStateIndex(state, toValue)
  local nextDistance, prevDistance = 0, 0
  if toIndex > state.currentRelativeState then
    nextDistance = toIndex - state.currentRelativeState
    prevDistance = state.currentRelativeState + #state.values - toIndex
  else
    prevDistance = state.currentRelativeState - toIndex
    nextDistance = #state.values - state.currentRelativeState + toIndex
  end
  if prevDistance < nextDistance and next(state.prevActions) then
    while 0 < prevDistance do
      for _, action in ipairs(state.prevActions) do action:getCommands(device, list, state.delay) end
      prevDistance = prevDistance - 1
    end
  else
    while 0 < nextDistance do
      for _, action in ipairs(state.nextActions) do action:getCommands(device, list, state.delay) end
      nextDistance = nextDistance - 1
    end
  end
  for _, action in ipairs(state.finishActions) do action:getCommands(device, list, state.delay) end
  for _, action in ipairs(state.resetActions) do action:getCommands(device, list, state.delay) end
  state.currentRelativeState = toIndex
end

-- model/state.lua getDiscreteStateCommands (the shape the feature relies on).
local function getDiscreteStateCommands(state, toValue, device, list, helpStage)
  local setActions = state.setActions[toValue]
  if setActions then
    for _, action in ipairs(state.startActions) do action:getCommands(device, list, state.delay) end
    for _, action in ipairs(setActions) do action:getCommands(device, list, state.delay) end
    for _, action in ipairs(state.finishActions) do action:getCommands(device, list, state.delay) end
    state.currentDiscreteState = toValue
    return
  end
  local changeActions = state.changeActions[toValue]
  if changeActions and (state.currentDiscreteState ~= toValue or helpStage) then
    for _, action in ipairs(state.startActions) do action:getCommands(device, list, state.delay) end
    for _, action in ipairs(changeActions) do action:getCommands(device, list, state.delay) end
    for _, action in ipairs(state.finishActions) do action:getCommands(device, list, state.delay) end
    if toValue == "On" and not helpStage then
      for _, action in ipairs(state.powerOnResetActions) do action:getCommands(device, list, nil) end
    end
    state.currentDiscreteState = toValue
    return
  end
  if toValue == "On" or toValue == "Off" then
    state.currentDiscreteState = toValue
  end
end

-- model/device.lua getStateCommands
local function stockGetStateCommands(self, stateId, value, list, helpStage)
  local state = self.states[stateId]
  if state ~= nil and contains(state.values, value) then
    if state.type == TYPE.DISCRETE then
      getDiscreteStateCommands(state, value, self, list, helpStage)
    elseif state.type == TYPE.RELATIVE then
      getRelativeStateCommands(state, value, self, list, helpStage)
    end
  end
end

-- model/device.lua forceState: sets the tracked value, sends nothing.
local function stockForceState(self, stateId, value)
  local state = self.states[stateId]
  if state ~= nil and contains(state.values, value) then
    if state.type == TYPE.DISCRETE then
      state.currentDiscreteState = value
    elseif state.type == TYPE.RELATIVE then
      state.currentRelativeState = getStateIndex(state, value)
    end
    return
  end
  self.invalidStates = (self.invalidStates or 0) + 1
end

local function newState(kind, values, extra)
  local state = {
    type = kind == "relative" and TYPE.RELATIVE or TYPE.DISCRETE,
    TYPE = TYPE,
    values = values,
    delay = 0,
    currentRelativeState = 1,
    currentDiscreteState = "",
    startActions = {},
    finishActions = {},
    nextActions = {},
    prevActions = {},
    resetActions = {},
    powerOnResetActions = {},
    setActions = {},
    changeActions = {},
  }
  for key, value in pairs(extra or {}) do state[key] = value end
  return state
end

-- The reporter's TV: press Input, walk Up or Down, press OK.
local function cycleInputState(values)
  return newState("relative", values, {
    startActions = { sendAction("Input") },
    nextActions = { sendAction("DirectionDown") },
    prevActions = { sendAction("DirectionUp") },
    finishActions = { sendAction("Select") },
  })
end

local function discreteInputState(values)
  local state = newState("discrete", values)
  for _, value in ipairs(values) do
    state.setActions[value] = { sendAction("Input" .. value:gsub("%s", "")) }
  end
  return state
end

local function powerState()
  return newState("discrete", { "Off", "On" }, {
    currentDiscreteState = "Off",
    changeActions = {
      On = { sendAction("PowerOn") },
      Off = { sendAction("PowerOff") },
    },
  })
end

-- == The harness ============================================================
local sent = {}
local logs = {}

local function openHarness(opts)
  opts = opts or {}
  fsReset()
  if opts.stateFile then fsSeed("/data/codex/device-state.json", opts.stateFile) end
  logs = {}
  sent = {}

  local function record(level, ...)
    local parts = {}
    for i = 1, select("#", ...) do parts[#parts + 1] = tostring(select(i, ...)) end
    logs[#logs + 1] = { level = level, text = table.concat(parts, " ") }
  end
  local logger = {
    notice = function(...) record("notice", ...) end,
    error = function(...) record("error", ...) end,
    warning = function(...) record("warning", ...) end,
    debug = function() end,
    info = function() end,
  }

  local deviceClass = {
    getStateCommands = stockGetStateCommands,
    forceState = stockForceState,
    sendCommand = function(self, command, modifier, keyLatency, ipProtocol, args)
      sent[#sent + 1] = { deviceId = self.id, name = command.name }
      return true, 200, "OK", self.id
    end,
  }
  local actionClass = {
    getCommands = function(self, device, list, stateDelay, helpStage)
      if self.getCommands then return self:getCommands(device, list, stateDelay, helpStage) end
    end,
  }
  local handler = {
    fireCommandsList = function(commandsList, devices)
      for _, command in ipairs(commandsList) do
        local device = devices[command.deviceId]
        if device then device:sendCommand(command, "fire", nil, nil, { deviceId = device.id }) end
      end
      return true, 200, "OK"
    end,
    startActivity = function() return true end,
    processButtonCommand = function() return { code = "200" } end,
  }
  local reader = {
    getAutomationConfiguration = function(jsonData, account) return true end,
    -- The stock reader turns DeviceList JSON into devices keyed by id; the
    -- tests hand it the devices they built.
    getDevicesConfiguration = function(jsonData)
      return type(jsonData) == "table" and jsonData.devices or {}
    end,
  }
  local digest = { configVersion = 1, stateVersion = 1, isDummyActivitySet = function() return false end }
  setmetatable(digest, { __index = { saveStateDigest = function() end } })

  for _, name in ipairs({
    "system", "json", "log", "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.statedigest", "tasks.connectserver.core.utils",
    "tasks.harmonyengine.loader.userconfigreader", "tasks.harmonyengine.apihandler.activity",
    "tasks.harmonyengine.model.action", "tasks.harmonyengine.model.device",
    "tasks.harmonyengine.core.ipmanager", "codexactivity",
  }) do
    package.loaded[name] = nil
  end

  local noop = function() end
  package.preload["system"] = function()
    return {
      jiffies = function() return { tomillis = function() return 1000 end } end,
      uuid = function() return "00000000-0000-4000-8000-000000000001" end,
      tiggleWatchDog = noop, yield = noop, blockingSleep = noop, sleep = noop,
      addTask = function() return {} end,
      taskStatus = function() return "dead" end,
      isMessageRegistered = function() return true end,
      sendMessage = function() return true end,
    }
  end
  package.preload["json"] = function()
    return { null = NULL, encode = encodeJson, decode = decodeJson }
  end
  package.preload["log"] = function() return { logger = function() return logger end } end
  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    return {
      isAnySyncInProgress = function() return false end,
      getResource = function() return "404" end,
      getHubEtag = function() return nil end,
      saveResource = function() return nil, "unused" end,
    }
  end
  package.preload["tasks.harmonywebservices.core.statedigest"] = function()
    return { instance = function() return digest end }
  end
  package.preload["tasks.connectserver.core.utils"] = function()
    return { broadcastEvent = noop, createResponse = function() return {} end }
  end
  package.preload["tasks.harmonyengine.loader.userconfigreader"] = function() return reader end
  package.preload["tasks.harmonyengine.apihandler.activity"] = function() return handler end
  package.preload["tasks.harmonyengine.model.action"] = function() return actionClass end
  package.preload["tasks.harmonyengine.model.device"] = function() return deviceClass end
  package.preload["tasks.harmonyengine.core.ipmanager"] = function()
    return {
      sendDeviceCommand = function() return true, 200, "OK" end,
      ipProcessCommand = function() return true, 200, "OK" end,
    }
  end

  package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
  local plugin = require("codexactivity")
  if opts.start ~= false then
    plugin:pair("gateway", {})
  end

  return {
    plugin = plugin,
    reader = reader,
    deviceClass = deviceClass,
    actionClass = actionClass,
    handler = handler,
    logs = logs,
    sent = sent,
  }
end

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

-- A device built the way the engine builds one: methods come from the class.
local function newDevice(class, fields)
  return setmetatable(fields, { __index = class })
end

local function tvDevice(class, id, values, extra)
  return newDevice(class, {
    id = id,
    label = "Denver TV",
    manufacturer = "Denver",
    transport = 1,
    commands = {
      Input = true, DirectionUp = true, DirectionDown = true, Select = true,
      PowerOn = true, PowerOff = true,
    },
    states = {
      Input = cycleInputState(values or { "TV", "HDMI 1", "HDMI 2", "HDMI 3" }),
      Power = powerState(),
    },
  })
end

local function stepNames(list)
  local names = {}
  for _, command in ipairs(list) do
    if command.name == "DirectionDown" or command.name == "DirectionUp" then
      names[#names + 1] = command.name
    end
  end
  return names
end

local STATE_FILE = "/data/codex/device-state.json"

local function storedState()
  local text = fs.files[STATE_FILE]
  if text == nil then return nil end
  local ok, decoded = pcall(decodeJson, text)
  if not ok then return nil, "unreadable" end
  return decoded
end

-- == Before: without the hooks a reboot sends the wrong number of steps ======
do
  local h = openHarness({ start = false })
  local device = tvDevice(h.deviceClass, "111")
  local list = {}
  -- The engine's own belief after a restart: the first input in the list.
  device:getStateCommands("Input", "HDMI 2", list)
  check("before: a fresh boot walks two steps down from the first input",
    #stepNames(list) == 2 and stepNames(list)[1] == "DirectionDown",
    table.concat(stepNames(list), ","))
  check("before: nothing is written to flash", fs.files[STATE_FILE] == nil and fs.writes == 0)
end

-- == Save: only when the tracked input changes ==============================
do
  local h = openHarness({})
  local device = tvDevice(h.deviceClass, "111")
  local list = {}
  device:getStateCommands("Input", "HDMI 2", list)
  local state = storedState()
  check("save: an input change is written to /data/codex/device-state.json",
    fs.writes == 1 and state ~= nil and state["111"] ~= nil and state["111"].Input == "HDMI 2",
    encodeJson(state))
  check("save: the file is small",
    #(fs.files[STATE_FILE] or "") < 200, #(fs.files[STATE_FILE] or ""))

  -- An activity start that leaves the input alone must not write again.
  local before = fs.writes
  local again = {}
  device:getStateCommands("Input", "HDMI 2", again)
  check("save: no write when the input is unchanged", fs.writes == before, tostring(fs.writes - before))
  check("save: an unchanged input sends no walk at all", #again == 0, tostring(#again))

  -- Power alone never writes.
  local power = {}
  device:getStateCommands("Power", "On", power)
  check("save: a power change writes nothing", fs.writes == before, tostring(fs.writes - before))

  -- A second device adds one entry, and only one write.
  local amp = newDevice(h.deviceClass, {
    id = "222", label = "Amp", manufacturer = "Denver", transport = 1,
    commands = { InputHdmi1 = true, InputHdmi2 = true },
    states = { Input = discreteInputState({ "HDMI 1", "HDMI 2" }) },
  })
  local ampList = {}
  amp:getStateCommands("Input", "HDMI 2", ampList)
  state = storedState() or {}
  check("save: a second device is added with one more write",
    fs.writes == before + 1 and state["222"] ~= nil and state["222"].Input == "HDMI 2",
    encodeJson(state))
  check("save: the first device's entry is kept", state["111"] ~= nil and state["111"].Input == "HDMI 2")
end

-- == Save: an interrupted write leaves the old file valid ===================
do
  local h = openHarness({ stateFile = '{"111":{"Input":"HDMI 2"}}' })
  local device = tvDevice(h.deviceClass, "111")
  fs.failWrite = true
  local list = {}
  device:getStateCommands("Input", "HDMI 3", list)
  fs.failWrite = false
  local state, err = storedState()
  check("atomic: an interrupted write leaves the old file readable and unchanged",
    err == nil and state ~= nil and state["111"] ~= nil and state["111"].Input == "HDMI 2",
    tostring(err))
  check("atomic: the half-written temporary file is not left behind",
    fs.files[STATE_FILE .. ".new"] == nil)
  check("atomic: the engine still holds the new input in memory",
    device.states.Input.currentRelativeState == 4, tostring(device.states.Input.currentRelativeState))
end

-- == Restore: a reboot puts the saved input back =============================
do
  local h = openHarness({ stateFile = '{"111":{"Input":"HDMI 2"}}' })
  -- The engine's own load (loader/userconfigreader.lua getDevicesConfiguration).
  local devices = h.reader.getDevicesConfiguration({ devices = { ["111"] = tvDevice(h.deviceClass, "111") } })
  local device = devices["111"]
  check("restore: the reader hands back a device on its saved input",
    device.states.Input.currentRelativeState == 3,
    tostring(device.states.Input.currentRelativeState))
  check("restore: restoring writes nothing", fs.writes == 0, tostring(fs.writes))
end

-- == Restore: the first state command after a restart =======================
-- The hub's engine loads its devices before this plugin starts, so the saved
-- input has to be back before the engine reads the belief.
do
  local h = openHarness({ stateFile = '{"111":{"Input":"HDMI 2"}}' })
  local device = tvDevice(h.deviceClass, "111")
  check("restore: a fresh engine device still starts on the first input",
    device.states.Input.currentRelativeState == 1)
  local list = {}
  device:getStateCommands("Input", "HDMI 2", list)
  check("restore: the saved input is back before the engine builds its commands",
    device.states.Input.currentRelativeState == 3 and #list == 0,
    tostring(#list))
  local next = {}
  device:getStateCommands("Input", "HDMI 1", next)
  check("restore: the next activity walks one step back from HDMI 2, not from TV",
    #stepNames(next) == 1 and stepNames(next)[1] == "DirectionUp",
    table.concat(stepNames(next), ","))
end

-- == Restore: unknown devices, unknown states and removed inputs ============
do
  local h = openHarness({ stateFile = encodeJson({
    ["111"] = { Input = "SCART" },      -- an input the device no longer has
    ["999"] = { Input = "HDMI 2" },     -- a device that is gone
    ["222"] = { Input = "HDMI 2" },     -- a device with no Input state
    ["333"] = { Input = "HDMI 1" },     -- a device that reports its own state
  }) })
  local tv = tvDevice(h.deviceClass, "111")
  local amp = newDevice(h.deviceClass, {
    id = "222", label = "Amp", manufacturer = "Denver", transport = 1,
    commands = { PowerOn = true }, states = { Power = powerState() },
  })
  local net = newDevice(h.deviceClass, {
    id = "333", label = "Sony TV", manufacturer = "Sony", transport = 65,
    commands = { InputHdmi1 = true },
    states = { Input = discreteInputState({ "HDMI 1", "HDMI 2" }) },
  })
  local built = h.reader.getDevicesConfiguration({
    devices = { ["111"] = tv, ["222"] = amp, ["333"] = net },
  })
  check("skip: an input the device no longer has leaves the default belief",
    built["111"].states.Input.currentRelativeState == 1,
    tostring(built["111"].states.Input.currentRelativeState))
  check("skip: a device with no Input state is untouched",
    built["222"].states.Power.currentDiscreteState == "Off")
  check("skip: a device that reports its own state keeps its own belief",
    built["333"].states.Input.currentDiscreteState == "")
  check("skip: nothing is written while restoring", fs.writes == 0, tostring(fs.writes))

  -- The next real change writes a snapshot without the entries that were
  -- dropped, so a removed device or input does not come back on every boot.
  local list = {}
  tv:getStateCommands("Input", "HDMI 1", list)
  local state = storedState() or {}
  check("skip: the dropped entries leave the next snapshot",
    state["111"] ~= nil and state["111"].Input == "HDMI 1" and
    state["999"] == nil and state["333"] == nil and state["222"] == nil,
    encodeJson(state))
  check("skip: a device that reports its own state is never written",
    state["333"] == nil, encodeJson(state))
end

-- == Restore: a corrupt file is ignored =====================================
do
  local h = openHarness({ stateFile = '{"111":{"Input":"HDMI 2"' })
  local device = tvDevice(h.deviceClass, "111")
  local list = {}
  device:getStateCommands("Input", "HDMI 2", list)
  check("corrupt: the engine still starts and the default belief stands",
    #stepNames(list) == 2, tostring(#stepNames(list)))
  local noticed = false
  local loud = false
  for _, line in ipairs(h.logs) do
    if line.text:find("unreadable device state file", 1, true) then noticed = true end
    if line.level == "warning" or line.level == "error" then loud = true end
  end
  check("corrupt: it is logged with log.notice", noticed,
    table.concat((function() local out = {} for _, l in ipairs(h.logs) do out[#out + 1] = l.text end return out end)(), " | "))
  check("corrupt: no warning or error was logged (each one writes a crash log)", not loud)
end

-- == Restore: an oversized file is ignored ==================================
do
  local h = openHarness({ stateFile = string.rep("x", 70000) })
  local device = tvDevice(h.deviceClass, "111")
  local list = {}
  device:getStateCommands("Input", "HDMI 2", list)
  check("oversized: it is ignored and the hub keeps working", #stepNames(list) == 2)
end

-- == A config reload keeps the live belief ==================================
-- The engine changes a device's belief without going through the wrapped
-- functions here (startActivity's zone override writes the state directly), so
-- the saved input and the live one differ: the restore puts the saved input on
-- the new objects, then main.lua updateDeviceStates copies the live value over
-- it, and nothing is written.
do
  local h = openHarness({ stateFile = '{"111":{"Input":"HDMI 2"}}' })
  local live = tvDevice(h.deviceClass, "111")
  local list = {}
  live:getStateCommands("Input", "HDMI 2", list)
  check("reload: the saved input is on the live device", live.states.Input.currentRelativeState == 3)
  live.states.Input.currentRelativeState = 4
  check("reload: the engine then moves it to HDMI 3 on its own",
    live.states.Input.currentRelativeState == 4)

  -- The engine reloads DeviceList: the reader builds new device objects, then
  -- updateDeviceStates copies the live values onto them.
  local built = h.reader.getDevicesConfiguration({ devices = { ["111"] = tvDevice(h.deviceClass, "111") } })
  check("reload: the restore puts the saved input on the new object first",
    built["111"].states.Input.currentRelativeState == 3,
    tostring(built["111"].states.Input.currentRelativeState))
  for id, old in pairs({ ["111"] = live }) do
    local new = built[id]
    if new then
      for stateId, state in pairs(old.states) do
        local newState = new.states[stateId]
        if newState then
          newState.currentRelativeState = state.currentRelativeState
          newState.currentDiscreteState = state.currentDiscreteState
        end
      end
    end
  end
  check("reload: the engine's copy of the live value wins over the saved one",
    built["111"].states.Input.currentRelativeState == 4,
    tostring(built["111"].states.Input.currentRelativeState))
  check("reload: a reload writes nothing", fs.writes == 0, tostring(fs.writes))
end

-- == SetTrackedState: set and save, send nothing ============================
do
  local h = openHarness({})
  local processRequest = findUpvalue(h.plugin.discover, "processRequest")
  local device = tvDevice(h.deviceClass, "111")
  local account = { devices = { ["111"] = device } }
  h.reader.getAutomationConfiguration({}, account)

  local response = processRequest(encodeJson({
    id = "r1", op = "SetTrackedState", deviceId = "111", state = "Input", value = "HDMI 3",
  }))
  check("set: it answers ok and says nothing was sent",
    response.ok == true and response.sent == false and response.value == "HDMI 3",
    encodeJson(response))
  check("set: the engine's belief is the new input", device.states.Input.currentRelativeState == 4)
  check("set: the snapshot is saved",
    fs.writes == 1 and (storedState() or {})["111"] ~= nil and
    (storedState() or {})["111"].Input == "HDMI 3", encodeJson(storedState()))
  check("set: no infrared or Bluetooth command was sent", #h.sent == 0, tostring(#h.sent))

  local unknownDevice = processRequest(encodeJson({
    id = "r2", op = "SetTrackedState", deviceId = "999", state = "Input", value = "HDMI 1",
  }))
  check("set: an unknown device is refused", unknownDevice.ok == false, encodeJson(unknownDevice))

  local unknownValue = processRequest(encodeJson({
    id = "r3", op = "SetTrackedState", deviceId = "111", state = "Input", value = "SCART",
  }))
  check("set: an input the device does not have is refused",
    unknownValue.ok == false and device.states.Input.currentRelativeState == 4,
    encodeJson(unknownValue))

  local wrongState = processRequest(encodeJson({
    id = "r4", op = "SetTrackedState", deviceId = "111", state = "Power", value = "On",
  }))
  check("set: only the Input state can be set", wrongState.ok == false, encodeJson(wrongState))
  check("set: a refused request writes nothing", fs.writes == 1, tostring(fs.writes))

  -- The correction survives a reload of the belief: the next activity walks
  -- from the corrected input.
  local list = {}
  device:getStateCommands("Input", "HDMI 2", list)
  check("set: the next activity walks one step from the corrected input",
    #stepNames(list) == 1 and stepNames(list)[1] == "DirectionUp",
    table.concat(stepNames(list), ","))
end

-- == SetTrackedState: refused for a device that reports its own state =======
do
  local h = openHarness({})
  local processRequest = findUpvalue(h.plugin.discover, "processRequest")
  local net = newDevice(h.deviceClass, {
    id = "333", label = "Home Assistant TV", manufacturer = "Home Assistant", transport = 64,
    commands = { InputHdmi1 = true },
    states = { Input = discreteInputState({ "HDMI 1", "HDMI 2" }) },
  })
  h.reader.getAutomationConfiguration({}, { devices = { ["333"] = net } })
  local response = processRequest(encodeJson({
    id = "r1", op = "SetTrackedState", deviceId = "333", state = "Input", value = "HDMI 2",
  }))
  check("set: a Home Assistant device is refused", response.ok == false, encodeJson(response))
  check("set: nothing was written", fs.writes == 0)
end

-- == Status: the hub says what it believes ==================================
do
  local h = openHarness({ stateFile = '{"111":{"Input":"HDMI 2"}}' })
  local processRequest = findUpvalue(h.plugin.discover, "processRequest")
  local device = tvDevice(h.deviceClass, "111")
  local amp = newDevice(h.deviceClass, {
    id = "222", label = "Amp", manufacturer = "Denver", transport = 1,
    commands = { InputHdmi1 = true },
    states = { Input = discreteInputState({ "HDMI 1", "HDMI 2" }) },
  })
  h.reader.getAutomationConfiguration({}, { devices = { ["111"] = device, ["222"] = amp } })
  local response = processRequest(encodeJson({ id = "s1", op = "Status" }))
  check("status: it answers with each tracked input",
    type(response.trackedInputs) == "table" and response.trackedInputs["111"] == "HDMI 2",
    encodeJson(response.trackedInputs))
  check("status: a device with no known input is reported as null",
    response.trackedInputs["222"] == NULL, encodeJson(response.trackedInputs))
  check("status: reading writes nothing", fs.writes == 0, tostring(fs.writes))

  -- The Status read also restores, so what it reports is what the next
  -- activity start will use.
  local list = {}
  device:getStateCommands("Input", "HDMI 2", list)
  check("status: the reported belief is the one the engine then uses", #list == 0, tostring(#list))
end

-- == Status before any config load hands over the devices ===================
-- The usual boot order: the engine loads its devices before this plugin
-- starts, so neither capture (the reader's device table, the account) has
-- fired yet. Status must still answer from the file (#307): the saved
-- entries are what the next activity start will restore.
do
  local h = openHarness({ stateFile = '{"111":{"Input":"HDMI 2"},"222":{"Input":"HDMI 1"}}' })
  local processRequest = findUpvalue(h.plugin.discover, "processRequest")
  local response = processRequest(encodeJson({ id = "s0", op = "Status" }))
  check("boot order: status answers from the file before any device table is handed over",
    type(response.trackedInputs) == "table" and response.trackedInputs["111"] == "HDMI 2" and
    response.trackedInputs["222"] == "HDMI 1", encodeJson(response.trackedInputs))
  local tracked = processRequest(encodeJson({ id = "s1", op = "TrackedState" }))
  check("boot order: the TrackedState op answers the same map on its own",
    tracked.ok == true and type(tracked.trackedInputs) == "table" and
    tracked.trackedInputs["111"] == "HDMI 2", encodeJson(tracked.trackedInputs))
  check("boot order: reading writes nothing", fs.writes == 0, tostring(fs.writes))
end

-- == SetTrackedState before any config load ==================================
-- With no live device object to validate against, the correction is saved
-- to the file (nothing sent) and put on the device before its first state
-- command, like every other saved input.
do
  local h = openHarness({})
  local processRequest = findUpvalue(h.plugin.discover, "processRequest")
  local device = tvDevice(h.deviceClass, "111")
  local response = processRequest(encodeJson({
    id = "r0", op = "SetTrackedState", deviceId = "111", state = "Input", value = "HDMI 3",
  }))
  check("boot order set: it answers ok and says nothing was sent",
    response.ok == true and response.sent == false and response.value == "HDMI 3",
    encodeJson(response))
  check("boot order set: the snapshot is saved",
    fs.writes == 1 and (storedState() or {})["111"] ~= nil and
    (storedState() or {})["111"].Input == "HDMI 3", encodeJson(storedState()))
  check("boot order set: no command was sent", #h.sent == 0, tostring(#h.sent))
  local list = {}
  device:getStateCommands("Input", "HDMI 3", list)
  check("boot order set: the next activity start walks from the corrected input",
    #list == 0 and device.states.Input.currentRelativeState == 4, tostring(#list))
end

-- == The device-state file is read once, not once per Status answer ========
-- Status and TrackedState can be asked for on every poll; the file is read
-- the first time and the cached copy answers after that (load() is guarded
-- by ts.loaded, and writes update the cache in persist()).
do
  local h = openHarness({ stateFile = '{"111":{"Input":"HDMI 2"}}' })
  local processRequest = findUpvalue(h.plugin.discover, "processRequest")
  local first = processRequest(encodeJson({ id = "s1", op = "Status" }))
  processRequest(encodeJson({ id = "s2", op = "TrackedState" }))
  processRequest(encodeJson({ id = "s3", op = "Status" }))
  check("read once: the first answer comes from the file",
    type(first.trackedInputs) == "table" and first.trackedInputs["111"] == "HDMI 2",
    encodeJson(first.trackedInputs))
  check("read once: three answers read device-state.json once in all",
    fs.reads[STATE_FILE] == 1, tostring(fs.reads[STATE_FILE]))
end

-- == The hooks install once =================================================
do
  local h = openHarness({})
  local wrapped = h.deviceClass.getStateCommands
  local wrappedForce = h.deviceClass.forceState
  local wrappedReader = h.reader.getDevicesConfiguration
  h.plugin:pair("gateway", {})
  check("install: a second start does not stack another wrapper",
    h.deviceClass.getStateCommands == wrapped and h.deviceClass.forceState == wrappedForce and
    h.reader.getDevicesConfiguration == wrappedReader)
  check("install: the hooks are flagged", h.deviceClass.codexTrackedStateHook == true and
    h.reader.codexTrackedStateHook == true)
end

-- == A hub with no engine modules still starts ==============================
do
  local h = openHarness({})
  local installed = false
  for _, line in ipairs(h.logs) do
    if line.text:find("tracked input hooks installed", 1, true) then installed = true end
  end
  check("start: installing is reported", installed)
end

io.open, os.remove, os.rename = realOpen, realRemove, realRename

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
