-- End-to-end LuaJIT test for #291: the REAL payload/activity/codexactivity.lua
-- (writer) and the REAL payload/mqtt/codexmqtt.lua (publisher) run in one
-- process over a shared in-memory disk and a fake broker socket. An activity
-- start or stop goes through the wrapped engine miniatures, the writer leaves
-- its record in /var/volatile, and the bridge's poll loop puts it on the wire:
-- <base>/activity/outcome (live, not retained) and lastOutcome in the
-- retained <base>/state.
--
-- No hub, no broker, no network, nothing written to the real disk.
-- Run from the repo root:
--   luajit tools/touch-validator/codexoutcome-e2e-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local OUTCOME_FILE = "/var/volatile/codex-activity-outcome.json"
local WEBHOOK_ID = "SecretWebhookId0123456789abcdef"
local WEBHOOK = "http://ha.example.lan:8123/api/webhook/" .. WEBHOOK_ID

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

-- JSON stand-in ---------------------------------------------------------------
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

-- MQTT wire helpers (a fake broker only needs to read what the bridge sends)
local function u16(n) return string.char(math.floor(n / 256) % 256, n % 256) end
local function mqttPacket(headerByte, body)
  local out, n = "", #body
  repeat
    local digit = n % 128
    n = math.floor(n / 128)
    if n > 0 then digit = digit + 128 end
    out = out .. string.char(digit)
  until n == 0
  return string.char(headerByte) .. out .. body
end

local function publishedPackets(raw)
  local list = {}
  local i = 1
  while i <= #raw do
    local b1 = raw:byte(i)
    i = i + 1
    local mult, len = 1, 0
    repeat
      local digit = raw:byte(i)
      i = i + 1
      len = len + (digit % 128) * mult
      mult = mult * 128
    until digit < 128
    local body = raw:sub(i, i + len - 1)
    i = i + len
    if math.floor(b1 / 16) == 3 then
      local tLen = body:byte(1) * 256 + body:byte(2)
      list[#list + 1] = {
        topic = body:sub(3, 2 + tLen), payload = body:sub(3 + tLen), retain = (b1 % 2) == 1,
      }
    end
  end
  return list
end

-- Shared in-memory disk, clock and fake broker -------------------------------
local hub = { files = {}, nowSec = 1763000000, tasks = {}, sockets = {} }

local realIo, realOs = io, os
io = setmetatable({
  open = function(path, mode)
    mode = mode or "r"
    if mode:sub(1, 1) == "r" then
      local content = hub.files[path]
      if content == nil then return nil end
      local cursor = 1
      return {
        read = function()
          local rest = content:sub(cursor)
          cursor = #content + 1
          return rest
        end,
        seek = function() return #content end,
        close = function() return true end,
      }
    end
    local buf = mode:sub(1, 1) == "a" and (hub.files[path] or "") or ""
    local handle = {}
    function handle:write(...)
      for i = 1, select("#", ...) do buf = buf .. tostring(select(i, ...)) end
      return self
    end
    function handle:close()
      hub.files[path] = buf
      return true
    end
    return handle
  end,
}, { __index = realIo })

os = setmetatable({
  time = function(...)
    if select("#", ...) == 0 then return hub.nowSec end
    return realOs.time(...)
  end,
  remove = function(path) hub.files[path] = nil return true end,
  rename = function(oldPath, newPath)
    hub.files[newPath] = hub.files[oldPath]
    hub.files[oldPath] = nil
    return true
  end,
}, { __index = realOs })

package.preload["socket"] = function()
  return {
    tcp = function()
      local s = { tx = "", rx = "", closed = false }
      function s:settimeout() end
      function s:connect()
        self.rx = self.rx .. mqttPacket(0x20, string.char(0, 0))
        return 1
      end
      function s:send(data)
        if self.closed then return nil, "closed" end
        self.tx = self.tx .. data
        return #data
      end
      function s:receive(n)
        if self.closed then return nil, "closed" end
        if #self.rx < n then return nil, "timeout" end
        local chunk = self.rx:sub(1, n)
        self.rx = self.rx:sub(n + 1)
        return chunk
      end
      function s:close() self.closed = true end
      hub.sockets[#hub.sockets + 1] = s
      return s
    end,
  }
end

local noop = function() end
package.preload["system"] = function()
  return {
    safeCall = function(fn, ...) return pcall(fn, ...) end,
    jiffies = function() return { tomillis = function() return hub.nowSec * 1000 end } end,
    getFirmwareVersion = function() return "4.15.600" end,
    getHostName = function() return "Harmony-Test" end,
    getNetworkAttribute = function() return "192.168.1.50" end,
    broadcastMessage = noop,
    tiggleWatchDog = noop, yield = noop, blockingSleep = noop,
    isMessageRegistered = function() return true end,
    sendMessage = function() return true end,
    addTask = function(name, fn)
      local handle = { name = name, co = coroutine.create(fn) }
      hub.tasks[#hub.tasks + 1] = handle
      return handle
    end,
    taskStatus = function(handle)
      if not handle or not handle.co then return "dead" end
      return coroutine.status(handle.co)
    end,
    sleep = function(ms) coroutine.yield("sleep", ms) end,
  }
end
package.preload["json"] = function() return { null = NULL, decode = decodeJson, encode = encodeJson } end
local logs = {}
package.preload["log"] = function()
  local function record(...)
    local parts = {}
    for i = 1, select("#", ...) do parts[#parts + 1] = tostring(select(i, ...)) end
    logs[#logs + 1] = table.concat(parts, " ")
  end
  local logger = { notice = record, warning = record, error = record, info = noop, debug = noop }
  return { logger = function() return logger end }
end

-- Engine side: the stock start/stop miniatures the activity writer wraps -----
local attempted = {}
local failing = {}
local handler = {}
function handler.fireCommandsList(commandsList, devices, params, protocols, args)
  for i = 1, #commandsList do
    local command = commandsList[i]
    local device = devices[command.deviceId]
    attempted[#attempted + 1] = command.name
    if device and failing[command.name] then
      return nil, failing[command.name], "boom", command.deviceId
    end
  end
  return true, 200, "OK"
end
local actionClass = {
  getCommands = function(self, device, list)
    if self.name == "SendCommand" and device and device.commands[self.parameters.Command] then
      list[#list + 1] = { name = self.parameters.Command, deviceId = device.id }
    elseif self.name == "SetValue" and device then
      local state = device.states[self.parameters.State]
      if state and state.currentDiscreteState ~= self.parameters.Value then
        list[#list + 1] = { name = "power" .. self.parameters.Value:lower(), deviceId = device.id }
      end
      state.currentDiscreteState = self.parameters.Value
    end
  end,
}
local deviceClass = {
  sendCommand = function(self, command)
    if failing[command.name] then return nil, failing[command.name], "IR send failed", self.id end
    return true, 200, "OK", self.id
  end,
}
local ipBehavior = { send = { true, 200, "OK" } }
local account

local FINISHED = "harmony.engine?startActivityFinished"
handler.startActivity = function(params, clientId, callback)
  callback = callback or noop
  local devices = account.devices
  local commandsList = {}
  local activity = account.activities[params.activityId]
  for _, action in ipairs(activity.powerActions or {}) do
    action:getCommands(devices[action.parameters.DeviceId], commandsList)
  end
  local total = #commandsList
  local err, errStr = "200", "OK"
  for progress = 1, total do
    local command = commandsList[progress]
    local device = devices[command.deviceId]
    local ret
    ret, err, errStr = device:sendCommand(command, "fire", nil, nil, { deviceId = device.id })
    if not ret and (err == 503 or err == 500) and progress < total then
      return callback(nil, FINISHED, nil, nil, "activityId=" .. account.currentActivityId ..
        ":errorCode=" .. err .. ":errorString=" .. errStr .. ":deviceId=" .. device.id, params.id)
    end
  end
  local enter = {}
  for _, action in ipairs(activity.enterActions or {}) do
    action:getCommands(devices[action.parameters.DeviceId], enter)
  end
  local _, ferr, ferrStr = handler.fireCommandsList(enter, devices, nil, account.protocols)
  account.currentActivityId = params.activityId
  if ferr == 503 or ferr == 500 then
    return callback(nil, FINISHED, nil, nil, "activityId=" .. account.currentActivityId ..
      ":errorCode=" .. ferr .. ":errorString=" .. ferrStr, params.id)
  end
  return callback(nil, FINISHED, nil, nil,
    "errorCode=200:errorString=OK:activityId=" .. account.currentActivityId, params.id)
end

local digest = {
  activityId = "-1", activityStatus = 0, stateVersion = 1, configVersion = 1,
  isDummyActivitySet = function() return false end,
  saveStateDigest = noop,
}
local reader = { getAutomationConfiguration = function() return true end }

package.preload["tasks.connectserver.core.engine"] = function()
  return { processMessage = function() return true, { code = 200 } end }
end
package.preload["tasks.harmonywebservices.core.session"] = function()
  return { getAccount = function() return account end }
end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function() return digest end }
end
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return {
    isAnySyncInProgress = function() return false end,
    getResource = function() return nil, "missing" end,
    getHubEtag = function() return nil end,
    saveResource = function() return nil, "unused" end,
  }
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
    sendDeviceCommand = function() return ipBehavior.send[1], ipBehavior.send[2], ipBehavior.send[3] end,
    ipProcessCommand = function() return true, 200, "OK" end,
  }
end

package.path = repoRoot .. "/payload/activity/?.lua;" .. repoRoot .. "/payload/mqtt/?.lua;" .. package.path
local activityPlugin = require("codexactivity"):instance()
local mqttPlugin = require("codexmqtt"):instance()

local function newAction(name, parameters)
  return setmetatable({ name = name, parameters = parameters }, { __index = actionClass })
end

local function buildAccount()
  local function device(id, label, extra)
    local d = setmetatable({ id = id, label = label, states = {}, commands = {} }, { __index = deviceClass })
    for k, v in pairs(extra or {}) do d[k] = v end
    return d
  end
  local tv = device("93945208", "Samsung TV", { commands = { run = true } })
  local roku = device("80909241", "Roku", { commands = { home = true } })
  local amp = device("68403367", "Amp", { states = { Power = { currentDiscreteState = "On" } } })
  return {
    currentActivityId = "-1", protocols = {},
    devices = { [tv.id] = tv, [roku.id] = roku, [amp.id] = amp },
    activities = {
      ["-1"] = { id = "-1", label = "PowerOff", leaveActions = {},
        powerActions = { newAction("SetValue", { DeviceId = "68403367", State = "Power", Value = "Off" }) } },
      ["555"] = { id = "555", label = "Watch TV", leaveActions = {}, powerActions = {},
        enterActions = {
          newAction("SendCommand", { DeviceId = "93945208", Command = "run" }),
          newAction("SendCommand", { DeviceId = "80909241", Command = "home" }),
        } },
    },
  }
end

local function runActivity(id)
  handler.startActivity({ activityId = id, cmd = "harmony.activityengine?runactivity" }, "client", noop)
end

local function stepBridge()
  for i = #hub.tasks, 1, -1 do
    if hub.tasks[i].name == "codexmqtt" then
      local ok, why = coroutine.resume(hub.tasks[i].co)
      assert(ok, tostring(why))
      return
    end
  end
  error("no codexmqtt task")
end

local function tick(seconds)
  hub.nowSec = hub.nowSec + (seconds or 1)
  stepBridge()
end

local function onTopic(topic, sock)
  local out = {}
  for _, p in ipairs(publishedPackets(sock.tx)) do
    if p.topic == topic then out[#out + 1] = p end
  end
  return out
end

-- Boot: engine hooks installed, bridge connected with no outcome file --------
account = buildAccount()
activityPlugin:pair("gateway", {})
-- The engine hands its account to the reader on every config load; that is
-- how the writer learns activity names.
reader.getAutomationConfiguration(nil, account)
hub.files["/data/codexmqtt/config.json"] = encodeJson({
  enabled = true, baseTopic = "harmony/e2e", pollSeconds = 10, haDiscovery = false,
  broker = { host = "192.168.1.10", port = 1883 },
})
mqttPlugin:discover()
stepBridge()
local sock = hub.sockets[1]
local TOPIC = "harmony/e2e/activity/outcome"
local STATE = "harmony/e2e/state"

check("e2e: the bridge connects and publishes a state with no lastOutcome",
  sock ~= nil and #onTopic(STATE, sock) == 1 and decodeJson(onTopic(STATE, sock)[1].payload).lastOutcome == nil)

-- A start with a failing EnterAction ------------------------------------------
failing = { run = 503 }
sock.tx = ""
runActivity("555")
check("e2e: the writer left the file in RAM and the bridge has not sent it yet",
  hub.files[OUTCOME_FILE] ~= nil and #onTopic(TOPIC, sock) == 0)
tick(1)
local live = onTopic(TOPIC, sock)
local record = live[1] and decodeJson(live[1].payload) or {}
check("e2e: the start's outcome goes out once on <base>/activity/outcome, not retained",
  #live == 1 and live[1].retain == false, #live)
check("e2e: the record names the activity, the failed device, the command and the code",
  record.type == "activity" and record.what == "start" and record.activity == "Watch TV" and
    record.ok == false and record.errorCode == 503 and record.failedSteps == 1 and
    record.failed[1].deviceId == "93945208" and record.failed[1].device == "Samsung TV" and
    record.failed[1].command == "run" and record.failed[1].code == 503, live[1] and live[1].payload)
local stateWithOutcome = onTopic(STATE, sock)
check("e2e: the retained state carries the same record as lastOutcome",
  #stateWithOutcome == 1 and stateWithOutcome[1].retain == true and
    decodeJson(stateWithOutcome[1].payload).lastOutcome.seq == record.seq and
    decodeJson(stateWithOutcome[1].payload).lastOutcome.failed[1].command == "run",
  stateWithOutcome[1] and stateWithOutcome[1].payload)
sock.tx = ""
tick(1)
tick(1)
check("e2e: nothing is published again for the same outcome", #publishedPackets(sock.tx) == 0)

-- A clean stop ---------------------------------------------------------------
failing = {}
sock.tx = ""
runActivity("-1")
tick(1)
local stopLive = onTopic(TOPIC, sock)
local stopRecord = stopLive[1] and decodeJson(stopLive[1].payload) or {}
check("e2e: a clean stop is published with ok and no failed steps",
  #stopLive == 1 and stopRecord.what == "stop" and stopRecord.activity == "PowerOff" and
    stopRecord.ok == true and stopRecord.failedSteps == 0 and stopRecord.seq == record.seq + 1,
  stopLive[1] and stopLive[1].payload)

-- A failed hub-to-Home-Assistant call ----------------------------------------

local ip = require("tasks.harmonyengine.core.ipmanager")
ipBehavior.send = { false, 593, "Failed to send Command / Code for IP device: " .. WEBHOOK }
sock.tx = ""
ip.sendDeviceCommand({
  name = "PowerOn", device = { label = "Living Room Lamp", id = "39000001" },
  protocol = { name = "Melodious Home Assistant", controlSection = { Url = WEBHOOK } },
}, false)
tick(1)
local haLive = onTopic(TOPIC, sock)
local haRecord = haLive[1] and decodeJson(haLive[1].payload) or {}
check("e2e: a failed Home Assistant call is published as ha_call_failed with the origin only",
  #haLive == 1 and haRecord.type == "ha_call_failed" and haRecord.device == "Living Room Lamp" and
    haRecord.command == "PowerOn" and haRecord.origin == "http://ha.example.lan:8123" and
    haRecord.code == 593, haLive[1] and haLive[1].payload)
check("e2e: the webhook ID is nowhere in the file or on the wire",
  not hub.files[OUTCOME_FILE]:find(WEBHOOK_ID, 1, true) and not sock.tx:find(WEBHOOK_ID, 1, true))
check("e2e: the failure event leaves lastOutcome on the last start or stop",
  #onTopic(STATE, sock) == 0)
local blob = table.concat(logs, "\n")
check("e2e: no webhook ID in the logs either", not blob:find(WEBHOOK_ID, 1, true))

-- A hub reboot clears RAM: the next state has no lastOutcome ------------------
hub.files[OUTCOME_FILE] = nil
sock.tx = ""
tick(1)
local afterReboot = onTopic(STATE, sock)
check("e2e: after the file is gone the retained state loses lastOutcome",
  #afterReboot == 1 and afterReboot[1].retain == true and
    decodeJson(afterReboot[1].payload).lastOutcome == nil,
  afterReboot[1] and afterReboot[1].payload)

mqttPlugin:exit()

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
