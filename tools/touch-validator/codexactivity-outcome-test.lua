-- LuaJIT tests for the #291 activity outcome record in
-- payload/activity/codexactivity.lua: when an activity start or stop ends,
-- the finished hook writes ONE record (never one per step) to a RAM-only file
-- that codexmqtt publishes: activity id and name, start or stop, ok, the
-- engine's error code and text, the failed-step count, and for each failed
-- step the device id and name, the command and its code, plus a timestamp and
-- a sequence number. A failed hub-to-Home-Assistant call adds a record of its
-- own, with the origin only, never the webhook URL.
--
-- No hub is contacted and nothing touches the real disk: files, rename and
-- the clock are in-memory stubs, and the engine modules are faithful
-- miniatures of tasks/harmonyengine/apihandler/activity.lua (see
-- codexactivity-step-logging-test.lua for the same stock shapes).
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-outcome-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local OUTCOME_FILE = "/var/volatile/codex-activity-outcome.json"
local WEBHOOK_ID = "SecretWebhookId0123456789abcdef"
local WEBHOOK = "http://ha.example.lan:8123/api/webhook/" .. WEBHOOK_ID
local WEBHOOK_ORIGIN = "http://ha.example.lan:8123"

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

-- JSON stand-in: sorted-key encoder and a small decoder ----------------------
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
  local n = 0
  for _ in pairs(value) do n = n + 1 end
  if n == 0 then return "{}" end
  local isArr = true
  for i = 1, n do
    if value[i] == nil then isArr = false break end
  end
  if isArr then
    local parts = {}
    for i = 1, n do parts[i] = encodeJson(value[i]) end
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
  assert(type(text) == "string" and #text > 0, "empty json")
  local pos = 1
  local parseValue
  local function skipWs()
    while pos <= #text and text:sub(pos, pos):match("%s") do pos = pos + 1 end
  end
  local function parseString()
    assert(text:sub(pos, pos) == '"', "expected string at " .. pos)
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
        assert(text:sub(pos, pos) == ":", "expected ':'")
        pos = pos + 1
        obj[key] = parseValue()
        skipWs()
        local sep = text:sub(pos, pos)
        if sep == "}" then pos = pos + 1 return obj end
        assert(sep == ",", "expected ',' or '}'")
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
        local sep = text:sub(pos, pos)
        if sep == "]" then pos = pos + 1 return arr end
        assert(sep == ",", "expected ',' or ']'")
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
      assert(num and #num > 0, "invalid json token at " .. pos)
      pos = pos + #num
      return assert(tonumber(num))
    end
  end
  local result = parseValue()
  skipWs()
  assert(pos == #text + 1, "trailing json characters")
  return result
end

-- In-memory disk and clock ---------------------------------------------------
local fs = { files = {}, opened = {}, renames = 0, now = 1763000000 }

local realIo, realOs = io, os
io = setmetatable({
  open = function(path, mode)
    mode = mode or "r"
    if mode:sub(1, 1) == "r" then
      local content = fs.files[path]
      if content == nil then return nil end
      local cursor = 1
      return {
        read = function(_, fmt)
          local rest = content:sub(cursor)
          cursor = #content + 1
          return rest
        end,
        close = function() return true end,
      }
    end
    local buf = ""
    local handle = {}
    function handle:write(...)
      for i = 1, select("#", ...) do buf = buf .. tostring(select(i, ...)) end
      return self
    end
    function handle:close()
      fs.files[path] = buf
      fs.opened[#fs.opened + 1] = path
      return true
    end
    return handle
  end,
}, { __index = realIo })

os = setmetatable({
  time = function(...)
    if select("#", ...) == 0 then return fs.now end
    return realOs.time(...)
  end,
  remove = function(path)
    fs.files[path] = nil
    return true
  end,
  rename = function(oldPath, newPath)
    fs.renames = fs.renames + 1
    fs.files[newPath] = fs.files[oldPath]
    fs.files[oldPath] = nil
    return true
  end,
}, { __index = realOs })

-- Stock engine miniatures ----------------------------------------------------
local function stockFire(attempted, failing)
  return function(commandsList, devices, params, protocols, args)
    for i = 1, #commandsList do
      local command = commandsList[i]
      local device = devices[command.deviceId]
      attempted[#attempted + 1] = { deviceId = command.deviceId, name = command.name }
      if device then
        if params then return true, 200, "OK", command.deviceId end
        if failing and failing[command.name] then
          return nil, failing[command.name], "boom", command.deviceId
        end
      end
    end
    return true, 200, "OK"
  end
end

local function stockGetCommands(self, device, list, stateDelay, helpStage)
  if not device and self.name ~= "SendDelay" then return end
  if self.name == "SendCommand" then
    local command = device.commands[self.parameters.Command]
    if command then list[#list + 1] = { name = self.parameters.Command, deviceId = device.id } end
  elseif self.name == "SendDelay" then
    list[#list + 1] = { delay = self.parameters.DelayValue }
  elseif self.name == "SetValue" then
    local state = device and device.states and device.states[self.parameters.State]
    if state and state.currentDiscreteState ~= self.parameters.Value then
      list[#list + 1] = { name = "power" .. self.parameters.Value:lower(), deviceId = device.id }
    end
    if state then state.currentDiscreteState = self.parameters.Value end
  end
end

local FINISHED = "harmony.engine?startActivityFinished"

-- A start through the real engine's shape: leave steps via fireCommandsList,
-- the power/input pass via device:sendCommand (aborts at the first 503/500),
-- then the EnterActions via fireCommandsList (returns the first failure).
local function makeStockStart(getAccount)
  return function(handler)
    return function(params, clientId, callback)
      if not callback or params.noResponse == true then callback = function() end end
      local account = getAccount()
      local activity = account.activities[params.activityId]
      if not activity then
        return callback(clientId, params.cmd, "567",
          "Activity not found for activity id:" .. tostring(params.activityId),
          "activityId=" .. account.currentActivityId, params.id)
      end
      local devices = account.devices
      local commandsList, leaveCommands = {}, {}
      local leaveActivity = account.activities[account.currentActivityId]
      for _, action in ipairs(leaveActivity and leaveActivity.leaveActions or {}) do
        action:getCommands(devices[action.parameters.DeviceId], leaveCommands, nil, nil)
      end
      for _, action in ipairs(activity.powerActions or {}) do
        action:getCommands(devices[action.parameters.DeviceId], commandsList, nil, nil)
      end
      local ret, err, errStr = handler.fireCommandsList(leaveCommands, devices)
      if err == 503 or err == 500 then
        return callback(nil, FINISHED, nil, nil, "activityId=" .. account.currentActivityId ..
          ":errorCode=" .. err .. ":errorString=" .. errStr, params.id)
      end
      local total = #commandsList
      local lastErr, lastErrStr, lastDeviceId = "200", "OK", nil
      for progress = 1, total do
        local command = commandsList[progress]
        local device = devices[command.deviceId]
        ret, err, errStr = device:sendCommand(command, "fire", nil, nil, { deviceId = device.id })
        lastErr, lastErrStr, lastDeviceId = err, errStr, device.id
        if progress < total then
          local body = "done=" .. progress .. ":total=" .. total .. ":deviceId=" .. device.id
          if not ret then
            callback(clientId, params.cmd, err, errStr, body, params.id)
            if err == 503 or err == 500 then
              return callback(nil, FINISHED, nil, nil, "activityId=" .. account.currentActivityId ..
                ":errorCode=" .. err .. ":errorString=" .. errStr .. ":deviceId=" .. device.id, params.id)
            end
          else
            callback(clientId, params.cmd, "100", "Continue", body, params.id)
          end
        end
      end
      if total > 0 then
        callback(clientId, params.cmd, lastErr, lastErrStr, "done=" .. total .. ":total=" .. total, params.id)
      end
      if lastErr == 503 or lastErr == 500 then
        -- "Error in handling callback 2": the engine finishes 200 here.
        account.currentActivityId = params.activityId
        return callback(nil, FINISHED, nil, nil,
          "errorCode=200:errorString=OK:activityId=" .. account.currentActivityId, params.id)
      end
      local enter = {}
      for _, action in ipairs(activity.enterActions or {}) do
        action:getCommands(devices[action.parameters.DeviceId], enter, nil, nil)
      end
      ret, err, errStr = handler.fireCommandsList(enter, devices, nil, account.protocols)
      account.currentActivityId = params.activityId
      if err == 503 or err == 500 then
        return callback(nil, FINISHED, nil, nil, "activityId=" .. account.currentActivityId ..
          ":errorCode=" .. err .. ":errorString=" .. errStr, params.id)
      end
      return callback(nil, FINISHED, nil, nil,
        "errorCode=200:errorString=OK:activityId=" .. account.currentActivityId, params.id)
    end
  end
end

-- Harness ---------------------------------------------------------------------
local function openHarness(opts)
  opts = opts or {}
  local logs = {}
  local function record(...)
    local parts = {}
    for i = 1, select("#", ...) do parts[#parts + 1] = tostring(select(i, ...)) end
    return table.concat(parts, " ")
  end
  local function logger()
    return {
      notice = function(...) logs[#logs + 1] = { level = "notice", text = record(...) } end,
      warning = function(...) logs[#logs + 1] = { level = "warning", text = record(...) } end,
      error = function(...) logs[#logs + 1] = { level = "error", text = record(...) } end,
      debug = function() end,
    }
  end
  local attempted, sent = {}, {}
  local handler = { fireCommandsList = stockFire(attempted, opts.failing) }
  local actionClass = { getCommands = stockGetCommands }
  local deviceClass = {
    sendCommand = function(self, command, modifier, keyLatency, ipProtocol, args)
      sent[#sent + 1] = { id = self.id, name = command.name }
      local code = opts.sendFails and opts.sendFails[self.id]
      if code then return nil, code, "IR send failed", self.id end
      return true, 200, "OK", self.id
    end,
  }
  local account
  if opts.stockStart then
    handler.startActivity = opts.stockStart(handler)
  else
    handler.startActivity = makeStockStart(function() return account end)(handler)
  end
  local ipBehavior = { send = { true, 200, "OK" }, process = { true, 200, "OK" } }
  local digest = { configVersion = 1, stateVersion = 1, isDummyActivitySet = function() return false end }
  setmetatable(digest, { __index = { saveStateDigest = function() end } })

  for _, name in ipairs({ "system", "json", "log", "codexactivity",
    "tasks.harmonywebservices.core.resourcemanager", "tasks.harmonywebservices.core.statedigest",
    "tasks.connectserver.core.utils", "tasks.harmonyengine.loader.userconfigreader",
    "tasks.harmonyengine.apihandler.activity", "tasks.harmonyengine.model.action",
    "tasks.harmonyengine.model.device", "tasks.harmonyengine.core.ipmanager" }) do
    package.loaded[name] = nil
  end

  local noop = function() end
  package.preload["system"] = function()
    return {
      jiffies = function() return { tomillis = function() return 1000 end } end,
      tiggleWatchDog = noop, yield = noop, blockingSleep = noop, sleep = noop,
      addTask = function() return {} end,
      taskStatus = function() return "dead" end,
      isMessageRegistered = function() return true end,
      sendMessage = function() return true end,
    }
  end
  package.preload["json"] = function() return { null = NULL, decode = decodeJson, encode = encodeJson } end
  package.preload["log"] = function() return { logger = logger } end
  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    return {
      isAnySyncInProgress = function() return false end,
      getResource = function() return nil, "missing" end,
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
  local reader = {}
  function reader.getAutomationConfiguration(jsonData, acct) return true end
  package.preload["tasks.harmonyengine.loader.userconfigreader"] = function() return reader end
  package.preload["tasks.harmonyengine.apihandler.activity"] = function() return handler end
  package.preload["tasks.harmonyengine.model.action"] = function() return actionClass end
  package.preload["tasks.harmonyengine.model.device"] = function() return deviceClass end
  package.preload["tasks.harmonyengine.core.ipmanager"] = function()
    return {
      sendDeviceCommand = function() return ipBehavior.send[1], ipBehavior.send[2], ipBehavior.send[3] end,
      ipProcessCommand = function() return ipBehavior.process[1], ipBehavior.process[2], ipBehavior.process[3] end,
    }
  end

  package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
  local plugin = require("codexactivity")
  plugin:pair("gateway", {})

  local h = {
    plugin = plugin, logs = logs, handler = handler, attempted = attempted, sent = sent,
    ipBehavior = ipBehavior, ip = require("tasks.harmonyengine.core.ipmanager"),
  }
  -- Build the account the stock start reads, and hand it to the plugin the
  -- way the engine does on every MapList load (that is how it learns names).
  function h.setAccount(acct, remember)
    account = acct
    if remember then reader.getAutomationConfiguration(nil, acct) end
  end
  function h.run(activityId)
    local responses = {}
    handler.startActivity({ activityId = activityId, cmd = "harmony.activityengine?runactivity" }, "client",
      function(_, cmd, code, text, body) responses[#responses + 1] = { cmd = cmd, code = code, body = body } end)
    return responses
  end
  function h.blob()
    local parts = {}
    for _, entry in ipairs(logs) do parts[#parts + 1] = entry.level .. ": " .. entry.text end
    return table.concat(parts, "\n")
  end
  return h
end

-- The records in the file, parsed the way the file's layout allows.
local function readRecords()
  local text = fs.files[OUTCOME_FILE]
  if not text then return nil, {} end
  local whole = decodeJson(text) -- the whole file must be valid JSON
  local records = {}
  for line in text:gmatch("[^\n]+") do
    local raw = line:match('^({"seq":%d+,.*}),?$')
    if raw then records[#records + 1] = decodeJson(raw) end
  end
  return whole, records
end

local function devicesWithNames()
  local function device(id, label, states)
    return { id = id, label = label, states = states or {} }
  end
  return {
    ["93945208"] = device("93945208", "Samsung TV"),
    ["80909241"] = device("80909241", "Roku"),
    ["68403411"] = device("68403411", "Receiver", { Power = { currentDiscreteState = "On" } }),
    ["68403367"] = device("68403367", "Amp", { Power = { currentDiscreteState = "On" } }),
  }
end

local function action(h, name, parameters)
  -- Actions get their getCommands from the (wrapped) action class.
  local actionClass = require("tasks.harmonyengine.model.action")
  return setmetatable({ name = name, parameters = parameters }, { __index = actionClass })
end

local function withDeviceMethods(devices)
  local deviceClass = require("tasks.harmonyengine.model.device")
  for _, device in pairs(devices) do setmetatable(device, { __index = deviceClass }) end
  return devices
end

local function startAccount(h)
  local devices = withDeviceMethods(devicesWithNames())
  return {
    currentActivityId = "-1",
    devices = devices,
    protocols = {},
    activities = {
      ["-1"] = { id = "-1", label = "PowerOff", leaveActions = {}, powerActions = {} },
      ["555"] = {
        id = "555", label = "Watch TV", leaveActions = {}, powerActions = {},
        enterActions = {
          action(h, "SendDelay", { DelayValue = 8000 }),
          action(h, "SendCommand", { DeviceId = "93945208", Command = "run" }),
          action(h, "SendCommand", { DeviceId = "80909241", Command = "home" }),
        },
      },
    },
  }, devices
end

local function giveCommands(devices)
  devices["93945208"].commands = { run = true }
  devices["80909241"].commands = { home = true }
end

-- == 1. Before: no record exists without the hook =========================
-- (The same flow on a plugin without the outcome hook writes nothing; the
-- fail-before evidence is that this whole file fails on origin/main.)

-- == 2. A start whose EnterAction fails ===================================
do
  fs.files = {}
  fs.opened = {}
  fs.renames = 0
  local h = openHarness({ failing = { run = 503 } })
  local account, devices = startAccount(h)
  giveCommands(devices)
  h.setAccount(account, true)
  h.run("555")
  local whole, records = readRecords()
  check("start: exactly one record for the whole start (not one per step)",
    #records == 1 and fs.renames == 1, "records=" .. #records .. " renames=" .. fs.renames)
  local r = records[1] or {}
  check("start: the file is valid JSON holding the newest sequence number",
    type(whole) == "table" and whole.seq == 1 and #whole.records == 1)
  check("start: record names the activity, what ran and the engine's error",
    r.type == "activity" and r.what == "start" and r.activityId == "555" and r.activity == "Watch TV" and
    r.ok == false and r.errorCode == 503 and r.error == "boom", encodeJson(r))
  check("start: record carries a sequence number and a timestamp",
    r.seq == 1 and r.ts == fs.now, encodeJson(r))
  check("start: the failed step names device id and name, command and code",
    r.failedSteps == 1 and #r.failed == 1 and r.failed[1].deviceId == "93945208" and
    r.failed[1].device == "Samsung TV" and r.failed[1].command == "run" and r.failed[1].code == 503,
    encodeJson(r))
  check("start: the step after the failure still ran and is not listed as failed",
    #h.attempted == 3 and h.attempted[3].name == "home")
  check("start: the record is written to RAM only",
    #fs.opened >= 1 and (function()
      for _, path in ipairs(fs.opened) do
        if path:sub(1, 14) ~= "/var/volatile/" then return false end
      end
      return true
    end)(), table.concat(fs.opened, ","))
  check("start: no temporary file is left behind", fs.files[OUTCOME_FILE .. ".new"] == nil)
  local warnings = 0
  for _, entry in ipairs(h.logs) do if entry.level ~= "notice" then warnings = warnings + 1 end end
  check("start: no warning or error lines (each writes a crash log on the hub)", warnings == 0, h.blob())
end

-- == 3. A clean start writes ok with no failed steps ======================
do
  fs.files = {}
  fs.renames = 0
  local h = openHarness()
  local account, devices = startAccount(h)
  giveCommands(devices)
  h.setAccount(account, true)
  h.run("555")
  local _, records = readRecords()
  local r = records[1] or {}
  check("clean start: ok with errorCode 200 and no failed steps",
    #records == 1 and r.ok == true and r.errorCode == 200 and r.failedSteps == 0 and
    type(r.failed) == "table" and #r.failed == 0, encodeJson(r))
  check("clean start: the empty failed list is written as a list, not an object",
    fs.files[OUTCOME_FILE]:find('"failed":[]', 1, true) ~= nil, fs.files[OUTCOME_FILE])
  -- A second run appends: sequence 2, both records kept.
  fs.now = fs.now + 30
  h.run("555")
  local whole, again = readRecords()
  check("a second run adds a record with the next sequence number",
    whole.seq == 2 and #again == 2 and again[1].seq == 1 and again[2].seq == 2 and again[2].ts == fs.now)
end

-- A stop as the engine shapes it: the PowerOff activity's powerActions send
-- each power-off from the engine's own loop (device:sendCommand), and the
-- running activity's leaveActions go through fireCommandsList.
local function stopAccount(h, withLeave)
  local devices = withDeviceMethods(devicesWithNames())
  local offs = {
    action(h, "SetValue", { DeviceId = "68403411", State = "Power", Value = "Off" }),
    action(h, "SetValue", { DeviceId = "68403367", State = "Power", Value = "Off" }),
  }
  local leave = {}
  if withLeave then
    leave[1] = action(h, "SetValue", { DeviceId = "93945208", State = "Power", Value = "Off" })
    devices["93945208"].states.Power = { currentDiscreteState = "On" }
  end
  return {
    currentActivityId = "555", devices = devices, protocols = {},
    activities = {
      ["555"] = { id = "555", label = "Watch TV", leaveActions = leave, powerActions = {} },
      ["-1"] = { id = "-1", label = "PowerOff", leaveActions = {}, powerActions = offs },
    },
  }
end

-- == 4. A stop that carried on past a failed power-off ====================
do
  fs.files = {}
  local h = openHarness({ sendFails = { ["68403411"] = 503 } })
  h.setAccount(stopAccount(h), true)
  h.run("-1")
  local _, records = readRecords()
  local r = records[1] or {}
  check("stop: one record, marked as a stop on PowerOff",
    #records == 1 and r.what == "stop" and r.activityId == "-1" and r.activity == "PowerOff", encodeJson(r))
  check("stop: ok is false because a step failed, though the engine ended 200",
    r.ok == false and r.errorCode == 200 and r.failedSteps == 1, encodeJson(r))
  check("stop: the failed power-off is named with device, command and code",
    r.failed and #r.failed == 1 and r.failed[1].deviceId == "68403411" and r.failed[1].device == "Receiver" and
    r.failed[1].command == "poweroff" and r.failed[1].code == 503, encodeJson(r))
  check("stop: the device after the failed one still got its power-off",
    #h.sent == 2 and h.sent[2].id == "68403367")
end

-- == 4b. A stop whose leave step (fireCommandsList) fails =================
do
  fs.files = {}
  local h = openHarness({ failing = { poweroff = 503 } })
  h.setAccount(stopAccount(h, true), true)
  h.run("-1")
  local _, records = readRecords()
  local r = records[1] or {}
  check("stop: a failed leave step is recorded with its device and command",
    #records == 1 and r.what == "stop" and r.ok == false and r.failedSteps == 1 and
    r.failed[1].deviceId == "93945208" and r.failed[1].device == "Samsung TV" and
    r.failed[1].command == "poweroff" and r.failed[1].code == 503, encodeJson(r))
end

-- == 5. A clean stop ======================================================
do
  fs.files = {}
  local h = openHarness()
  h.setAccount(stopAccount(h), true)
  h.run("-1")
  local _, records = readRecords()
  local r = records[1] or {}
  check("clean stop: ok, no failed steps", #records == 1 and r.ok == true and r.failedSteps == 0 and r.what == "stop",
    encodeJson(r))
end

-- == 6. The power/input pass fails: the start ends early ==================
do
  fs.files = {}
  local h = openHarness({ sendFails = { ["68403411"] = 503 } })
  local devices = withDeviceMethods(devicesWithNames())
  devices["68403411"].states.Power.currentDiscreteState = "Off"
  devices["68403367"].states.Power.currentDiscreteState = "Off"
  h.setAccount({
    currentActivityId = "-1", devices = devices, protocols = {},
    activities = {
      ["-1"] = { id = "-1", label = "PowerOff", leaveActions = {}, powerActions = {} },
      ["777"] = {
        id = "777", label = "Listen", leaveActions = {},
        powerActions = {
          action(h, "SetValue", { DeviceId = "68403411", State = "Power", Value = "On" }),
          action(h, "SetValue", { DeviceId = "68403367", State = "Power", Value = "On" }),
        },
      },
    },
  }, true)
  h.run("777")
  local _, records = readRecords()
  local r = records[1] or {}
  check("power pass: the failed power-on is recorded with its command and the engine's 503",
    #records == 1 and r.what == "start" and r.ok == false and r.errorCode == 503 and r.failedSteps == 1 and
    r.failed[1].deviceId == "68403411" and r.failed[1].command == "poweron" and r.failed[1].code == 503,
    encodeJson(r))
  check("power pass: the engine still ends the start at the first failure (behaviour unchanged)",
    #h.sent == 1, tostring(#h.sent))
end

-- == 7. The engine's last send fails but it finishes 200 ===================
do
  fs.files = {}
  local h = openHarness({ sendFails = { ["68403367"] = 500 } })
  local devices = withDeviceMethods(devicesWithNames())
  devices["68403411"].states.Power.currentDiscreteState = "Off"
  devices["68403367"].states.Power.currentDiscreteState = "Off"
  h.setAccount({
    currentActivityId = "-1", devices = devices, protocols = {},
    activities = {
      ["-1"] = { id = "-1", label = "PowerOff", leaveActions = {}, powerActions = {} },
      ["777"] = {
        id = "777", label = "Listen", leaveActions = {},
        powerActions = {
          action(h, "SetValue", { DeviceId = "68403411", State = "Power", Value = "On" }),
          action(h, "SetValue", { DeviceId = "68403367", State = "Power", Value = "On" }),
        },
      },
    },
  }, true)
  h.run("777")
  local _, records = readRecords()
  local r = records[1] or {}
  check("last send fails: ok is false even though the engine finished 200",
    #records == 1 and r.ok == false and r.errorCode == 200 and r.failedSteps == 1 and
    r.failed[1].deviceId == "68403367" and r.failed[1].code == 500, encodeJson(r))
end

-- == 8. The engine gives up before a finished callback ====================
do
  fs.files = {}
  local h = openHarness()
  local account = startAccount(h)
  h.setAccount(account, true)
  h.run("999")
  local _, records = readRecords()
  local r = records[1] or {}
  check("activity not found: the start is recorded as failed with the engine's code",
    #records == 1 and r.what == "start" and r.activityId == "999" and r.ok == false and r.errorCode == 567 and
    r.failedSteps == 0 and r.activity == NULL, encodeJson(r))
end

-- == 9. Error text never carries a URL, and stays short ====================
do
  local function finishWith(errorText)
    fs.files = {}
    local h = openHarness({
      stockStart = function()
        return function(params, clientId, callback)
          return callback(nil, FINISHED, 503, errorText, "activityId=555", params.id)
        end
      end,
    })
    h.setAccount(startAccount(h))
    h.run("555")
    local _, records = readRecords()
    return records[1] or {}, fs.files[OUTCOME_FILE] or ""
  end
  local r, raw = finishWith("Failed to send to " .. WEBHOOK .. " now")
  check("error text: a URL is replaced, so a webhook path can't leave the hub",
    r.error == "Failed to send to <url> now" and not raw:find(WEBHOOK_ID, 1, true), raw)
  local r2 = finishWith("a\nb\tc")
  check("error text: control characters become spaces", r2.error == "a b c", encodeJson(r2))
  local r3 = finishWith(string.rep("x", 500))
  check("error text: the length is capped", type(r3.error) == "string" and #r3.error == 120, encodeJson(r3))
end

-- == 10. The ring keeps the newest records, and the sequence carries on ====
do
  fs.files = {}
  local h = openHarness()
  local account, devices = startAccount(h)
  giveCommands(devices)
  h.setAccount(account, true)
  for _ = 1, 11 do
    fs.now = fs.now + 1
    h.run("555")
  end
  local whole, records = readRecords()
  check("the file keeps only the newest eight records",
    #records == 8 and records[1].seq == 4 and records[8].seq == 11 and whole.seq == 11,
    #records .. " first=" .. tostring(records[1] and records[1].seq))
  -- A plugin restart that leaves the file (not a reboot) carries on from it.
  local h2 = openHarness()
  local account2, devices2 = startAccount(h2)
  giveCommands(devices2)
  h2.setAccount(account2, true)
  h2.run("555")
  local whole2 = readRecords()
  check("after a plugin restart the sequence carries on from the file", whole2.seq == 12, tostring(whole2.seq))
  -- A reboot clears the file: the sequence starts again.
  fs.files = {}
  local h3 = openHarness()
  local account3, devices3 = startAccount(h3)
  giveCommands(devices3)
  h3.setAccount(account3, true)
  h3.run("555")
  local whole3 = readRecords()
  check("after a reboot (no file) the sequence starts again at 1", whole3.seq == 1, tostring(whole3.seq))
end

-- == 11. A failed hub-to-Home-Assistant call ===============================
do
  fs.files = {}
  local h = openHarness()
  local haParams = {
    name = "PowerOn",
    device = { label = "Living Room Lamp", id = 39000001 },
    protocol = { name = "Melodious Home Assistant", controlSection = { Url = WEBHOOK } },
  }
  h.ipBehavior.send = { false, 593, "Failed to send Command / Code for IP device: " .. WEBHOOK }
  h.ip.sendDeviceCommand(haParams, false)
  local whole, records = readRecords()
  local r = records[1] or {}
  check("Home Assistant: a failed call is recorded as its own event",
    #records == 1 and r.type == "ha_call_failed" and r.device == "Living Room Lamp" and
    r.deviceId == "39000001" and r.command == "PowerOn" and r.code == 593, encodeJson(r))
  check("Home Assistant: the record carries the origin only",
    r.origin == WEBHOOK_ORIGIN, encodeJson(r))
  check("Home Assistant: the file holds neither the webhook path nor the ID",
    not fs.files[OUTCOME_FILE]:find("/api/webhook", 1, true) and
    not fs.files[OUTCOME_FILE]:find(WEBHOOK_ID, 1, true), fs.files[OUTCOME_FILE])
  -- The same failure again within two seconds (a held button) is folded.
  fs.now = fs.now + 1
  h.ip.sendDeviceCommand(haParams, false)
  local _, folded = readRecords()
  check("Home Assistant: the same failure within two seconds is recorded once", #folded == 1, #folded)
  fs.now = fs.now + 5
  h.ip.sendDeviceCommand(haParams, false)
  local _, later = readRecords()
  check("Home Assistant: the same failure later is recorded again", #later == 2 and later[2].seq == 2)
  -- A different command is not folded.
  haParams.name = "PowerOff"
  h.ip.sendDeviceCommand(haParams, false)
  local _, other = readRecords()
  check("Home Assistant: a different command is its own record", #other == 3 and other[3].command == "PowerOff")
  -- A discarded call (queued too long) is a failed call too.
  fs.now = fs.now + 5
  h.ipBehavior.process = { false, 595, "IP command discarded" }
  h.ip.ipProcessCommand(haParams)
  local _, discarded = readRecords()
  check("Home Assistant: a discarded call is recorded with code 595",
    #discarded == 4 and discarded[4].type == "ha_call_failed" and discarded[4].code == 595, encodeJson(discarded[4]))
  -- Successful calls and other IP families add nothing.
  local before = #discarded
  h.ipBehavior.send = { true, 200, "OK" }
  h.ip.sendDeviceCommand(haParams, false)
  h.ipBehavior.send = { false, 500, "x" }
  h.ip.sendDeviceCommand({ name = "PowerOn", device = { label = "TV" },
    protocol = { name = "Melodious Android TV", controlSection = { Url = "http://127.0.0.1:8095/cmd" } } }, false)
  local _, unchanged = readRecords()
  check("Home Assistant: successes and other IP families add no record", #unchanged == before)
end

-- == 12. A write that fails never breaks the activity ======================
do
  fs.files = {}
  local h = openHarness({ failing = { run = 503 } })
  local account, devices = startAccount(h)
  giveCommands(devices)
  h.setAccount(account, true)
  local realOpen = io.open
  io.open = function(path, mode)
    if mode and mode:sub(1, 1) == "w" then return nil end
    return realOpen(path, mode)
  end
  local ok, responses = pcall(h.run, "555")
  io.open = realOpen
  local finished = false
  if ok then
    for _, r in ipairs(responses) do if r.cmd == FINISHED then finished = true end end
  end
  check("a failed write is logged and the engine's finished answer still goes out",
    ok and finished and h.blob():find("activity outcome not recorded", 1, true) ~= nil, h.blob())
end

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
