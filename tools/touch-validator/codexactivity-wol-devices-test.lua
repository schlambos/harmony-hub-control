-- LuaJIT tests for the Wake on LAN device writer (CommitWolDevices) in
-- payload/activity/codexactivity.lua, and for a WoL Wake command reaching
-- the hub's /api/wol/cmd endpoint through the network-device send path.
--
-- Mirrors codexactivity-switch2-devices-test.lua: stubs hub modules,
-- reaches processRequest through discover()'s upvalues, verifies
-- device/protocol structure, strict MAC validation, Touch screen
-- generation, in-place edit, wake-only CommitDeviceSettings, and isolation
-- from the HA/Switch 2 families. The send section drives the 4.11.6
-- ipSend render (as in codexactivity-fw4116-ip-send-test.lua) with a
-- stubbed socket.http, and the step section drives the wrapped
-- fireCommandsList (as in codexactivity-step-logging-test.lua) to show an
-- activity start/end step and a button press fire Wake, and that a failed
-- Wake does not stop the steps after it.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-wol-devices-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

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
  if count == 0 then return "[]" end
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
      if c == '"' then pos = pos + 1 return table.concat(out)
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
    elseif c == '"' then return parseString()
    elseif text:sub(pos, pos + 3) == "true" then pos = pos + 4 return true
    elseif text:sub(pos, pos + 4) == "false" then pos = pos + 5 return false
    elseif text:sub(pos, pos + 3) == "null" then pos = pos + 4 return NULL
    else
      local num = text:match("^-?%d+%.?%d*[eE]?[+-]?%d*", pos)
      pos = pos + #num
      return tonumber(num)
    end
  end
  return parseValue()
end

local hub = {
  blocker = "1\n",
  files = {},
  messages = {},
  saves = {},
  published = 0,
  configNewResult = true,
  requests = {},
  queued = {},
  status = nil,
}

local noop = function() end
local uuidCounter = 0

package.preload["system"] = function()
  return {
    uuid = function()
      uuidCounter = uuidCounter + 1
      return string.format("00000000-0000-4000-8000-%012d", uuidCounter)
    end,
    sleep = noop,
    blockingSleep = noop,
    jiffies = function() return { tomillis = function() return 1000 end } end,
    addTask = function(_, fn) fn() return {} end,
    taskStatus = function() return "dead" end,
    isMessageRegistered = function() return true end,
    sendMessage = function(name, args)
      if name == "config_new" then
        hub.messages[#hub.messages + 1] = type(args) == "table" and table.concat(args, ",") or tostring(args)
        return hub.configNewResult
      end
      return true
    end,
  }
end
package.preload["json"] = function() return { null = NULL, encode = encodeJson, decode = decodeJson } end
local capturedLogs = {}
package.preload["log"] = function()
  local function record(...)
    local parts = {}
    for i = 1, select("#", ...) do parts[#parts + 1] = tostring(select(i, ...)) end
    capturedLogs[#capturedLogs + 1] = table.concat(parts, " ")
  end
  local logger = { notice = record, error = record, warning = record, debug = noop, info = noop }
  return { logger = function() return logger end }
end
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return {
    isAnySyncInProgress = function() return false end,
    getResource = function(name)
      local file = hub.files[name]
      if not file then return "404" end
      return "200", file.etag, decodeJson(file.text)
    end,
    getHubEtag = function(name) return hub.files[name] and hub.files[name].hetag end,
    saveResource = function(_, etag, value, name, _, hetag)
      hub.saves[#hub.saves + 1] = name
      hub.files[name] = {
        text = type(value) == "string" and value or encodeJson(value),
        etag = etag,
        hetag = hetag,
      }
      return true
    end,
  }
end
local digest = { configVersion = 7, stateVersion = 3 }
function digest.saveStateDigest() hub.published = hub.published + 1 end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function() return digest end }
end
package.preload["tasks.connectserver.core.utils"] = function()
  return { broadcastEvent = noop }
end
package.preload["socket.http"] = function()
  return {
    request = function(request)
      local body
      if request.source then
        local chunks = {}
        while true do
          local chunk = request.source()
          if not chunk then break end
          chunks[#chunks + 1] = chunk
        end
        body = table.concat(chunks)
      end
      hub.requests[#hub.requests + 1] = {
        url = request.url, method = request.method, body = body,
        headers = request.headers, timeout = request.timeout,
      }
      return 1, hub.status or 200, {}
    end,
  }
end
package.preload["ltn12"] = function()
  return {
    sink = { table = function(t) return function(chunk) if chunk then t[#t + 1] = chunk end return 1 end end },
    source = { string = function(s)
      local done = false
      return function() if done then return nil end done = true return s end
    end },
  }
end
-- The 4.11.6 engine shape: no sendDeviceCommand, and an ipProcessCommand
-- that can only answer a plugin (as in the fw4116 ip-send test).
package.preload["tasks.harmonyengine.core.ipmanager"] = function()
  return {
    ipManagerQueue = function(params)
      hub.queued[#hub.queued + 1] = params
      return true, 200, "OK"
    end,
    ipProcessCommand = function()
      return false, 592, "UID is missing plugin prefix"
    end,
  }
end
package.preload["tasks.harmonyengine.model.device"] = function()
  return {
    sendIpCommand = function(self, command, modifier)
      local ip = require("tasks.harmonyengine.core.ipmanager")
      return ip.ipManagerQueue({
        uid = self.properties and self.properties.uId,
        command = command.code,
        action = modifier,
      })
    end,
  }
end

local realOpen = io.open
io.open = function(path, mode)
  local text
  if path == "/data/resources/DeviceList.json" then
    text = hub.files.DeviceList and hub.files.DeviceList.text
  elseif path == "/data/codex/cloud_blocker.conf" then
    text = hub.blocker
  else
    return realOpen(path, mode)
  end
  if not text then return nil end
  return { read = function() return text end, close = noop }
end

package.path = repoRoot .. "/payload/activity/?.lua;" .. package.path
local plugin = require("codexactivity")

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

local processRequest = assert(findUpvalue(plugin.discover, "processRequest"), "could not reach processRequest")
local families = findUpvalue(plugin.discover, "HA_FAMILY")
assert(type(families) == "table" and type(families.ipSend) == "table", "could not reach HA_FAMILY.ipSend")
local ipSend = families.ipSend

local function setResource(name, value, etag)
  hub.files[name] = { text = encodeJson(value), etag = etag or "et-0", hetag = "h-0" }
end

local function getResource(name)
  return decodeJson(hub.files[name].text)
end

local function resetStore()
  hub.messages = {}
  hub.saves = {}
  hub.published = 0
  hub.requests = {}
  hub.queued = {}
  hub.status = nil
  setResource("DeviceList", {
    DevicesWithFeatures = {
      {
        Device = {
          ["Id-"] = 39000001,
          Name = "Living Room Light",
          Transport = 64,
          AutoDetectedDevice = { Id = "melodious-ha-39000001" },
          Tokens = { Parameters = {{ Key = "{d}", Value = "light.living_room" }} }
        },
        Commands = {{ Name = "PowerOn", ["Id-"] = 39000002, TransportType = 64 }},
        DeviceFeatures = {}
      }
    }
  })
  setResource("ProtocolList", { Protocols = {} })
  setResource("ActivityList", { Activities = {{ ["Id-"] = 100, Name = "Watch TV", Roles = {} }} })
  setResource("FunctionList", { FunctionMaps = {{ ["ActivityId-"] = 100, __type = "ActivityFunctionMap", FunctionGroups = {} }} })
  setResource("MapList", {
    ButtonMaps = {
      {
        __type = "ActivityButtonMap",
        ["ButtonMapId-"] = 40560730,
        ["ActivityId-"] = 100,
        ["SurfaceId-"] = 1,
        ["RemoteId-"] = 2,
        ButtonMapIdentifier = "16417Activity100",
        Buttons = {}
      }
    }
  })
end

local passed, failed = 0, 0
local function check(name, cond, detail)
  if not cond then
    io.stderr:write("FAIL: " .. name .. (detail and (" — " .. tostring(detail)) or "") .. "\n")
    failed = failed + 1
  else
    passed = passed + 1
  end
end

local function call(req)
  return processRequest(encodeJson(req))
end

resetStore()

-- 1. Add a Wake on LAN device
local res = call({
  id = "wol-1",
  op = "CommitWolDevices",
  set = {
    devices = {
      {
        entity = "wol1a2b3c4d",
        name = "Living Room PC",
        mac = "aa:bb:cc:11:22:33"
      }
    }
  }
})
check("add succeeds", res.ok == true, res.error)
check("added list names the target", res.added and res.added[1] == "Living Room PC")
local wolId = res.devices[1].deviceId
check("assigned deviceId", tonumber(wolId) ~= nil)

-- Verify DeviceList entry
local dl = getResource("DeviceList").DevicesWithFeatures
check("HA device untouched alongside WoL", #dl == 2)
local wolEntry = dl[2]
check("Transport = 64", wolEntry.Device.Transport == 64)
check("AutoDetectedDevice tag", wolEntry.Device.AutoDetectedDevice.Id == "melodious-wol-" .. wolId)
local tok = {}
for _, p in ipairs(wolEntry.Device.Tokens.Parameters) do tok[p.Key] = p.Value end
check("tokens carry id and canonical MAC",
  tok["{d}"] == "wol1a2b3c4d" and tok["{mac}"] == "AA:BB:CC:11:22:33")
check("single Wake command", #wolEntry.Commands == 1 and wolEntry.Commands[1].Name == "Wake")
local pf = wolEntry.DeviceFeatures[1]
check("PowerFeature discrete Wake on, empty off",
  pf.__type == "PowerFeature" and pf.PowerTypeId == 1 and
  pf.PowerOnActions[1].IRCommandName == "Wake" and #pf.PowerOffActions == 0)

-- Verify ProtocolList entry
local proto = getResource("ProtocolList").Protocols[1]
check("protocol name and local URL",
  proto.Name == "Melodious Wake on LAN" and
  proto.ControlSection.Url == "http://127.0.0.1:8080/api/wol/cmd")
check("protocol body substitutes id, command and MAC",
  proto.ControlSection.Body == '{"device":"{d}","command":"{c}","mac":"{mac}"}')
check("protocol timeout bounds the send", proto.ControlSection.Timeout == "2")

-- Verify Touch device screen built with one-shot Wake button
local screen
for _, m in ipairs(getResource("MapList").ButtonMaps) do
  if m.ButtonMapIdentifier == "16417Device" .. wolId then screen = m end
end
check("Touch device screen created", screen ~= nil and #screen.Buttons == 1)
check("Touch Wake button has one-shot self-long",
  screen.Buttons[1].TextOnRemote == "Wake" and
  screen.Buttons[1].ButtonLongPressAction ~= NULL and
  screen.Buttons[1].ButtonLongPressAction.CommandName == "Wake")

-- 2. In-place edit keeps DeviceId and updates name and MAC
local editRes = call({
  id = "wol-2",
  op = "CommitWolDevices",
  set = {
    devices = {
      {
        entity = "wol1a2b3c4d",
        name = "Desk PC",
        mac = "11-22-33-44-55-66"
      }
    }
  }
})
check("edit succeeds", editRes.ok == true, editRes.error)
check("edit preserves DeviceId", editRes.devices[1].deviceId == wolId)
check("edit recorded in updated", editRes.updated[1] == "Desk PC")
local editedTok = {}
for _, p in ipairs(getResource("DeviceList").DevicesWithFeatures[2].Device.Tokens.Parameters) do
  editedTok[p.Key] = p.Value
end
check("edit stores the new canonical MAC", editedTok["{mac}"] == "11:22:33:44:55:66")

-- 3. Wake-only CommitDeviceSettings succeeds with empty off
local setRes = call({
  id = "wol-3",
  op = "CommitDeviceSettings",
  deviceId = wolId,
  settings = {
    interKeyDelayMs = 100,
    interDeviceDelayMs = 500,
    repeats = 0,
    power = {
      type = "discrete",
      on = "Wake",
      off = NULL,
      toggle = NULL,
      delayMs = 1000,
      alwaysOn = false,
      onBetweenActivities = false
    }
  }
})
check("CommitDeviceSettings allows wake-only empty off", setRes.ok == true, setRes.error)

-- 4. An invalid MAC cannot be saved, and the stored target is unchanged
for _, badMac in ipairs({
  "00:00:00:00:00:00", "FF:FF:FF:FF:FF:FF", "AA:BB-CC:11:22:33",
  "GG:BB:CC:11:22:33", "AA:BB:CC:11:22", "", "not-a-mac"
}) do
  local bad = call({
    id = "wol-bad",
    op = "CommitWolDevices",
    set = {
      devices = {{
        entity = "wol1a2b3c4d", name = "Desk PC", mac = badMac
      }}
    }
  })
  check("rejects invalid MAC " .. string.format("%q", badMac), bad.ok == false)
end
local afterBadTok = {}
for _, p in ipairs(getResource("DeviceList").DevicesWithFeatures[2].Device.Tokens.Parameters) do
  afterBadTok[p.Key] = p.Value
end
check("stored MAC unchanged after rejected saves", afterBadTok["{mac}"] == "11:22:33:44:55:66")

-- 5. The saved target's Wake reaches /api/wol/cmd with its MAC (the send an
-- activity step or a button press makes: device command -> ip queue -> render)
check("the send path installs", ipSend.install() == true)
local ip = require("tasks.harmonyengine.core.ipmanager")
local deviceClass = require("tasks.harmonyengine.model.device")
local protocolId = tostring(getResource("ProtocolList").Protocols[1]["Id-"])
local function fireWake()
  local device = { id = wolId, properties = { uId = "melodious-wol-" .. wolId } }
  local command = { name = "Wake", code = "", transport = 64, protocolId = protocolId }
  deviceClass.sendIpCommand(device, command, "fire")
  local params = hub.queued[#hub.queued]
  return ip.ipProcessCommand(params)
end
local okFire, codeFire = fireWake()
check("Wake answers 200", okFire == true and codeFire == 200, tostring(codeFire))
local req1 = hub.requests[1]
check("Wake posts to the hub Wake on LAN endpoint",
  req1 ~= nil and req1.url == "http://127.0.0.1:8080/api/wol/cmd", req1 and req1.url)
check("Wake body carries the target id, command and saved MAC",
  req1 ~= nil and req1.body == '{"device":"wol1a2b3c4d","command":"Wake","mac":"11:22:33:44:55:66"}',
  req1 and req1.body)
check("Wake is a POST bounded by the protocol timeout",
  req1 ~= nil and req1.method == "POST" and req1.timeout == 2)
hub.status = 500
capturedLogs = {}
local okFail, codeFail = fireWake()
check("a failed Wake send is reported with its status, not hidden",
  okFail == false and codeFail == 500, tostring(codeFail))
check("4.11.6 render logs device and command on failed Wake",
  table.concat(capturedLogs, "\n"):find("Wake on LAN call failed: " .. wolId .. " command Wake: 500", 1, true) ~= nil,
  table.concat(capturedLogs, " | "))
hub.status = nil

-- 6. Remove cleanly (and leaves HA device intact)
local remRes = call({
  id = "wol-7",
  op = "CommitWolDevices",
  set = { devices = {} }
})
check("remove succeeds", remRes.ok == true, remRes.error)
check("HA device still present", #getResource("DeviceList").DevicesWithFeatures == 1)
check("WoL protocol removed", #getResource("ProtocolList").Protocols == 0)

-- 7. Real stock device.lua + ipmanager.lua queue + activity.lua fireCommandsList
-- (skipped only in CI checkouts without re/luaworks). Covers 200, HTTP 500,
-- connection refused (593), and >500 ms queue discard (595) on both 4.15.600
-- and the 4.11.6 ipSend fallback: the caller always sees immediate 200 on
-- enqueue, later steps still run, and failures/discards are logged with the
-- device and command (never a blank command on discard).
local function findReRoot()
  local envDir = os.getenv("STOCK_LUAWORKS_DIR")
  local candidates = { repoRoot .. "/re/luaworks", repoRoot .. "/../re/luaworks" }
  if envDir and envDir ~= "" then table.insert(candidates, 1, envDir) end
  for _, dir in ipairs(candidates) do
    local f = io.open(dir .. "/tasks/harmonyengine/core/ipmanager.lua", "r")
    if f then f:close() return dir end
  end
  return nil
end

local reRoot = findReRoot()
if not reRoot then
  print("SKIP: re/luaworks not present in this checkout (stock queue tests skipped)")
else
  local function runQueueCase(mode, outcome)
    local nowMs = 1000
    local function makeJiffies(ms)
      return setmetatable({ ms = ms }, {
        __sub = function(a, b) return { tomillis = function() return a.ms - b.ms end } end,
        __index = { tomillis = function(self) return self.ms end },
      })
    end
    local logs, queued, httpCalls, cbCalls = {}, {}, 0, {}
    local tvRan = 0
    local wolProto = {
      ["Id-"] = "proto-wol",
      Name = "Melodious Wake on LAN",
      ControlSection = {
        Url = "http://127.0.0.1:8080/api/wol/cmd",
        Method = "POST",
        Header = '{"Content-Type":"application/json"}',
        Body = '{"device":"{d}","command":"{c}","mac":"{mac}"}',
        Timeout = "2",
      },
    }
    local rawDeviceList = {
      DevicesWithFeatures = {
        {
          Device = {
            ["Id-"] = "39000010",
            Name = "Living Room PC",
            Transport = 64,
            AutoDetectedDevice = { Id = "melodious-wol-39000010" },
            Tokens = { Parameters = { { Key = "{d}", Value = "wol1a2b3c4d" }, { Key = "{mac}", Value = "AA:BB:CC:11:22:33" } } },
          },
          Commands = {
            { Name = "Wake", KeyCode = "", Raw = NULL, TransportType = 64, ProtocolId = "proto-wol", Parameters = { { Key = "{c}", Value = "Wake" } } },
          },
        },
      },
    }
    local rawProtocolList = { Protocols = { wolProto } }

    local savedPath = package.path
    local savedTasks = _G.tasks
    _G.tasks = nil
    package.path = reRoot .. "/?.lua;" .. repoRoot .. "/payload/activity/?.lua"
    for _, mod in ipairs({
      "system", "json", "log", "base64", "common.preferences", "works.base",
      "socket.http", "ltn12",
      "tasks.harmonywebservices.core.common",
      "tasks.harmonywebservices.core.statedigest",
      "tasks.harmonywebservices.core.session",
      "tasks.harmonywebservices.core.preferencemanager",
      "tasks.harmonywebservices.core.resourcemanager",
      "tasks.connectserver.core.utils",
      "tasks.connectserver.core.engine",
      "tasks.connectserver.apihandler.ssdp",
      "tasks.crashlog.apihandler.usagelog",
      "tasks.eventqueue.core.actionqueue",
      "tasks.eventqueue.core.haactionqueue",
      "tasks.eventqueue.core.ipactionqueue",
      "tasks.eventqueue.model.event",
      "tasks.automation.core.hamanager",
      "tasks.harmonyengine.apihandler.sleeptimer",
      "tasks.harmonyengine.model.action",
      "tasks.harmonyengine.model.command",
      "tasks.harmonyengine.model.state",
      "tasks.harmonyengine.core.bthidmanager",
      "tasks.harmonyengine.core.irmanager",
      "tasks.harmonyengine.core.kbdhidmanager",
      "tasks.harmonyengine.core.ipmanager",
      "tasks.harmonyengine.model.device",
      "tasks.harmonyengine.apihandler.activity",
      "tasks.harmonyengine.loader.userconfigreader",
      "codexactivity",
    }) do
      package.loaded[mod] = nil
      package.preload[mod] = nil
    end
    local function tableContains(list, value)
      for _, item in pairs(list) do
        if item == value then return true end
      end
      return false
    end
    local oldContains = table.contains
    local oldTableLog = table.log
    table.contains = tableContains
    table.log = noop

    local function recordLog(tag)
      return function(...)
        local parts = { tag }
        for i = 1, select("#", ...) do parts[#parts + 1] = tostring(select(i, ...)) end
        logs[#logs + 1] = table.concat(parts, " ")
      end
    end
    local loggerObj = function(name)
      return {
        notice = recordLog("NOTICE[" .. tostring(name) .. "]:"),
        warning = recordLog("WARN[" .. tostring(name) .. "]:"),
        error = recordLog("ERROR[" .. tostring(name) .. "]:"),
        debug = noop,
        info = noop,
        loggly = {},
      }
    end
    local digestObj = {
      configVersion = 1, stateVersion = 1,
      isDummyActivitySet = function() return false end,
      saveStateDigest = noop,
    }
    package.preload["system"] = function()
      return {
        jiffies = function() return makeJiffies(nowMs) end,
        log = { loggly = {} },
        safeCall = pcall,
        blockingSleep = noop, sleep = noop, tiggleWatchDog = noop, yield = noop,
        addTask = function() return {} end, killTask = noop, taskStatus = function() return "dead" end,
        isMessageRegistered = function() return true end, sendMessage = function() return true end,
      }
    end
    package.preload["json"] = function()
      return {
        null = NULL,
        encode = encodeJson,
        decode = function(text)
          if type(text) ~= "string" then return nil end
          local out = {}
          for k, v in text:gmatch('"([^"]-)":%s*"([^"]-)"') do out[k] = v end
          return out
        end,
      }
    end
    package.preload["log"] = function() return { logger = loggerObj } end
    package.preload["base64"] = function() return { encode = function(s) return s end } end
    package.preload["common.preferences"] = function() return { get = function() return nil end } end
    package.preload["works.base"] = function()
      return {
        class = function(tbl)
          return setmetatable(tbl, {
            __call = function(cls, ...) return cls.__init(cls, ...) end,
          })
        end,
        rawnew = function(cls, obj) return setmetatable(obj or {}, { __index = cls }) end,
      }
    end
    package.preload["socket.http"] = function()
      return {
        request = function()
          httpCalls = httpCalls + 1
          if outcome == "200" then return 1, 200, {}, '{"ok":true}' end
          if outcome == "500" then return 1, 500, {}, '{"ok":false}' end
          return nil, "connection refused"
        end,
      }
    end
    local oldLtn12 = _G.ltn12
    _G.ltn12 = {
      sink = { table = function() return function() return 1 end end },
      source = { string = function(s) local done return function() if done then return nil end done = true return s end end },
    }
    package.preload["ltn12"] = function() return _G.ltn12 end
    package.preload["tasks.harmonywebservices.core.common"] = function() return {} end
    package.preload["tasks.harmonywebservices.core.statedigest"] = function() return { instance = function() return digestObj end } end
    package.preload["tasks.harmonywebservices.core.session"] = function() return { getAccount = function() return {} end } end
    package.preload["tasks.harmonywebservices.core.preferencemanager"] = function() return { getPreference = function() return nil end } end
    package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
      return {
        isAnySyncInProgress = function() return false end,
        getResource = function(name)
          if name == "DeviceList" then return "200", '"dl"', rawDeviceList end
          if name == "ProtocolList" then return "200", '"pl"', rawProtocolList end
          return "404"
        end,
        getHubEtag = function() return "1" end,
        saveResource = function() return false, "readonly" end,
      }
    end
    package.preload["tasks.connectserver.core.utils"] = function()
      return { broadcastEvent = noop, sendResponse = noop, createResponse = function() return {} end }
    end
    package.preload["tasks.connectserver.core.engine"] = function() return { getDevice = function() return nil end } end
    package.preload["tasks.connectserver.apihandler.ssdp"] = function()
      return {
        instance = function() return { refreshIpAddress = function() return nil end, scan = noop, lastScanResults = function() return {} end } end,
        lastScanResults = function() return {} end,
      }
    end
    package.preload["tasks.crashlog.apihandler.usagelog"] = function() return { postAnalyticEvent = noop } end
    package.preload["tasks.eventqueue.core.actionqueue"] = function() return { push = noop } end
    package.preload["tasks.eventqueue.core.haactionqueue"] = function() return { push = noop } end
    package.preload["tasks.eventqueue.core.ipactionqueue"] = function()
      return {
        pushBack = function(event) queued[#queued + 1] = event end,
        popFront = function() return table.remove(queued, 1) end,
      }
    end
    package.preload["tasks.automation.core.hamanager"] = function() return {} end
    package.preload["tasks.harmonyengine.apihandler.sleeptimer"] = function() return {} end
    package.preload["tasks.harmonyengine.model.action"] = function() return { getCommands = function() end } end
    package.preload["tasks.harmonyengine.model.command"] = function() return {} end
    package.preload["tasks.harmonyengine.model.state"] = function() return {} end
    package.preload["tasks.harmonyengine.core.bthidmanager"] = function() return { instance = function() return {} end } end
    package.preload["tasks.harmonyengine.core.irmanager"] = function() return { instance = function() return {} end } end
    package.preload["tasks.harmonyengine.core.kbdhidmanager"] = function() return { instance = function() return {} end } end
    package.preload["tasks.harmonyengine.loader.userconfigreader"] = function()
      return { getAutomationConfiguration = function() return true end }
    end

    local ip = require("tasks.harmonyengine.core.ipmanager")
    local deviceClass = require("tasks.harmonyengine.model.device")
    local act = require("tasks.harmonyengine.apihandler.activity")
    if mode == "4.11.6" then
      local stock415 = ip.ipProcessCommand
      ip.sendDeviceCommand = nil
      ip.ipProcessCommand = function(params)
        -- Real 4.11.6 keeps dummy + 500 ms discard, then returns 592 instead of calling sendDeviceCommand.
        local savedProto = params and params.protocol
        if savedProto then params.protocol = nil end
        local ok, code, msg = stock415(params)
        if savedProto then params.protocol = savedProto end
        return ok, code, msg
      end
    end

    local plugin2 = require("codexactivity")
    plugin2:pair("gateway", {})

    local wolDev = deviceClass:__init()
    wolDev.id = "39000010"
    wolDev.label = "Living Room PC"
    wolDev.transport = 64
    wolDev.isIpIRSupported = false
    wolDev.properties = { uId = "melodious-wol-39000010" }
    wolDev.tokens = { Parameters = { { Key = "{d}", Value = "wol1a2b3c4d" }, { Key = "{mac}", Value = "AA:BB:CC:11:22:33" } } }
    wolDev.localTokens = {}
    wolDev.commands = {
      ["1wake"] = { name = "wake", code = "", transport = 64, protocolId = "proto-wol", parameters = { { Key = "{c}", Value = "Wake" } } },
    }
    wolDev.delayRequired = function() return nil end
    wolDev.updateDelay = noop

    local tvDev = {
      id = "200", label = "TV", transport = 1,
      delayRequired = function() return nil end,
      sendCommand = function() tvRan = tvRan + 1 return true, 200, "OK" end,
    }
    local devices = { ["39000010"] = wolDev, ["200"] = tvDev }
    local protocols = {
      ["proto-wol"] = {
        name = "Melodious Wake on LAN",
        controlSection = wolProto.ControlSection,
      },
    }
    local stepList = {
      { deviceId = "39000010", name = "wake", code = "", transport = 64, protocolId = "proto-wol", parameters = { { Key = "{c}", Value = "Wake" } } },
      { deviceId = "200", name = "home", transport = 1 },
    }
    local btnArgs = {
      clientId = "c1", cmd = "press", deviceId = "39000010", id = "1",
      callback = function(_, _, code) cbCalls[#cbCalls + 1] = tonumber(code) or code end,
    }
    local syncOk, syncCode = act.fireCommandsList(stepList, devices, nil, protocols)
    local btnOk, btnCode = act.fireCommandsList({ stepList[1] }, devices, { buttonStatus = "fire" }, protocols, btnArgs)

    local drained = {}
    if outcome == "595" then nowMs = nowMs + 501 end
    for _, ev in ipairs(queued) do
      local okEv, codeEv, msgEv = ev.actionCallback(ev.parameters, ev.clientId, ev.callback)
      drained[#drained + 1] = { ok = okEv, code = codeEv, msg = msgEv }
    end

    package.path = savedPath
    _G.tasks = savedTasks
    table.contains = oldContains
    table.log = oldTableLog
    _G.ltn12 = oldLtn12
    return {
      syncOk = syncOk, syncCode = syncCode,
      btnOk = btnOk, btnCode = btnCode,
      tvRan = tvRan, httpCalls = httpCalls,
      drained = drained, cbCalls = cbCalls,
      logs = table.concat(logs, "\n"),
    }
  end

  for _, mode in ipairs({ "4.15.600", "4.11.6" }) do
    for _, spec in ipairs({
      { outcome = "200", wantCode = 200, wantOk = true, wantHttp = 2, logNeed = nil },
      { outcome = "500", wantCode = 500, wantOk = false, wantHttp = 2, logNeed = "Wake on LAN call failed: Living Room PC command wake: 500" },
      { outcome = "593", wantCode = 593, wantOk = false, wantHttp = 2, logNeed = "Wake on LAN call failed: Living Room PC command wake: 593" },
      { outcome = "595", wantCode = 595, wantOk = false, wantHttp = 0, logNeed = "Wake on LAN call discarded: Living Room PC command wake:" },
    }) do
      local r = runQueueCase(mode, spec.outcome)
      local label = mode .. " " .. spec.outcome
      check(label .. ": activity caller sees immediate 200 and later step runs",
        r.syncOk == true and r.syncCode == 200 and r.tvRan == 1,
        string.format("syncOk=%s syncCode=%s tvRan=%d", tostring(r.syncOk), tostring(r.syncCode), r.tvRan))
      check(label .. ": button press caller sees immediate 200",
        r.btnOk == true and r.btnCode == 200,
        string.format("btnOk=%s btnCode=%s", tostring(r.btnOk), tostring(r.btnCode)))
      check(label .. ": queued ipProcessCommand returns " .. spec.wantCode,
        #r.drained == 2 and r.drained[1].ok == spec.wantOk and tonumber(r.drained[1].code) == spec.wantCode and
        r.httpCalls == spec.wantHttp,
        string.format("n=%d ok=%s code=%s http=%d", #r.drained,
          tostring(r.drained[1] and r.drained[1].ok), tostring(r.drained[1] and r.drained[1].code), r.httpCalls))
      if spec.logNeed then
        check(label .. ": failure/discard logged with device and command",
          r.logs:find(spec.logNeed, 1, true) ~= nil, r.logs)
      end
      if spec.outcome == "595" then
        check(label .. ": stock discard log does not print a blank command",
          r.logs:find("IP command:  fire discarded", 1, true) == nil and
          r.logs:find("IP command: wake fire discarded", 1, true) ~= nil, r.logs)
      end
    end
  end
end

if failed > 0 then
  io.stderr:write(string.format("FAIL codexactivity-wol-devices-test (%d failed, %d passed)\n", failed, passed))
  os.exit(1)
end
print(string.format("PASS codexactivity-wol-devices-test (%d checks)", passed))
