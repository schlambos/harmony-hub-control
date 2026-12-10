-- LuaJIT tests for the firmware 4.11.6 network-device send path in
-- payload/activity/codexactivity.lua (HA_FAMILY.ipSend).
--
-- 4.11.6's ipmanager only routes to SSDP plugins, so a TransportType 64
-- command for a device this file writes is queued, answered 200, and then
-- dropped with "no matching plugin found" (issue #326, ha-melodious #36).
-- 4.15.600 renders the protocol's ControlSection into the HTTP request
-- instead. These tests drive both shapes of engine: the 4.11.6 one has to end
-- in a POST to the webhook, the 4.15.600 one has to be left alone.
--
-- No hub is contacted and nothing is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-fw4116-ip-send-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local NULL = setmetatable({}, { __tostring = function() return "null" end })

-- Minimal JSON (test code only), enough for the two resources below.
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

local hub
local function resetHub(state)
  hub = { files = {}, requests = {}, queued = {} }
  for name, value in pairs(state) do
    hub.files[name] = { text = encodeJson(value), etag = '"seed-' .. name .. '"', hetag = "1" }
  end
end

local function noop() return nil end
package.preload["system"] = function()
  return {
    uuid = function() return "00000000-0000-4000-8000-000000000001" end,
    sleep = noop,
    blockingSleep = noop,
    jiffies = function() return { tomillis = function() return 1000 end } end,
    addTask = function(_, fn) fn() return {} end,
    taskStatus = function() return "dead" end,
    isMessageRegistered = function() return true end,
    sendMessage = function() return true end,
  }
end
package.preload["json"] = function()
  -- The plugin decodes a ControlSection Header, e.g. {"Content-Type":"application/json"}.
  local function decode(text)
    local out = {}
    for key, value in text:gmatch('"([^"]-)":%s*"([^"]-)"') do
      out[key] = value
    end
    return out
  end
  return { null = NULL, encode = encodeJson, decode = decode }
end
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
      return "200", file.etag, hub.decoded[name]
    end,
    getHubEtag = function(name) return hub.files[name] and hub.files[name].hetag end,
    saveResource = function() return true end,
  }
end
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function() return { configVersion = 1, stateVersion = 1, saveStateDigest = noop } end }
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

-- The engine the plugin finds. "4116" is the 4.11.6 shape: no
-- sendDeviceCommand, and an ipProcessCommand that can only answer a plugin.
local engine
package.preload["tasks.harmonyengine.core.ipmanager"] = function()
  local ip = {
    ipManagerQueue = function(params)
      hub.queued[#hub.queued + 1] = params
      return true, 200, "OK"
    end,
    ipProcessCommand = function(params)
      -- Stock 4.11.6: no SSDP plugin matches a melodious uid.
      return false, 592, "UID is missing plugin prefix"
    end,
  }
  if engine == "415600" then
    ip.sendDeviceCommand = function() return true, 200, "OK" end
  end
  return ip
end
package.preload["tasks.harmonyengine.model.device"] = function()
  -- Stock 4.11.6 sendIpCommand: uid, code and action, nothing else.
  local class = {
    sendIpCommand = function(self, command, modifier)
      local ip = require("tasks.harmonyengine.core.ipmanager")
      return ip.ipManagerQueue({
        uid = self.properties and self.properties.uId,
        command = command.code,
        action = modifier,
      })
    end,
  }
  return class
end

-- The plugin reads the cloud blocker and DeviceList straight from disk.
local realOpen = io.open
io.open = function(path, mode)
  if path == "/data/codex/cloud_blocker.conf" then
    return { read = function() return "1\n" end, close = noop }
  end
  return realOpen(path, mode)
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

local families = findUpvalue(plugin.discover, "HA_FAMILY")
if type(families) ~= "table" or type(families.ipSend) ~= "table" then
  print("FAIL codexactivity.lua has no HA_FAMILY.ipSend: on 4.11.6 nothing reaches the webhook")
  print("1 checks, 1 failed")
  os.exit(1)
end
local ipSend = families.ipSend

local failures, count = 0, 0
local function check(name, ok, detail)
  count = count + 1
  if ok then
    print("PASS " .. name)
  else
    failures = failures + 1
    print("FAIL " .. name .. (detail ~= nil and (" (" .. tostring(detail) .. ")") or ""))
  end
end

local WEBHOOK = "http://ha.example:8123/api/webhook/melodious-test"

-- Devices and protocols exactly as codexactivity.lua writes them.
local function seedState()
  local state = {
    DeviceList = { DevicesWithFeatures = {
      { Device = { ["Id-"] = 39000001, Name = "Sony-FS-JanWZ", Transport = 64,
          AutoDetectedDevice = { Id = "melodious-ha-39000001" },
          Tokens = { Parameters = { { Key = "{d}", Value = "media_player.sony_fs_janwz_jan_wohn" } } } },
        Commands = {
          { ["Id-"] = 39000101, Name = "PowerOn", KeyCode = "", Raw = NULL, TransportType = 64,
            ProtocolId = 39000011, Parameters = { { Key = "{c}", Value = "PowerOn" } } },
          { ["Id-"] = 39000102, Name = "VolumeUp", KeyCode = "", Raw = NULL, TransportType = 64,
            ProtocolId = 39000011, Parameters = { { Key = "{c}", Value = "VolumeUp" } } },
        },
        DeviceFeatures = {} },
      { Device = { ["Id-"] = 39000002, Name = "Android TV", Transport = 64,
          AutoDetectedDevice = { Id = "melodious-androidtv-39000002" },
          Tokens = { Parameters = { { Key = "{d}", Value = "androidtv1a2b3c4d" } } } },
        Commands = {
          { ["Id-"] = 39000201, Name = "PowerOn", KeyCode = "", Raw = NULL, TransportType = 64,
            ProtocolId = 39000012, Parameters = { { Key = "{c}", Value = "PowerOn" } } },
        },
        DeviceFeatures = {} },
      { Device = { ["Id-"] = 500, Name = "Someone else's IP device", Transport = 64,
          AutoDetectedDevice = { Id = "uuid-of-a-real-device" },
          Tokens = { Parameters = { { Key = "{d}", Value = "other" } } } },
        Commands = {
          { ["Id-"] = 501, Name = "PowerOn", KeyCode = "", Raw = NULL, TransportType = 64,
            ProtocolId = 39000011, Parameters = { { Key = "{c}", Value = "PowerOn" } } },
        },
        DeviceFeatures = {} },
    } },
    ProtocolList = { Protocols = {
      { ["Id-"] = 39000011, Name = "Melodious Home Assistant", __type = "IrProtocol",
        ControlSection = { Url = WEBHOOK, Method = "POST",
          Header = '{"Content-Type":"application/json"}',
          Body = '{"device":"{d}","command":"{c}"}', Timeout = "2" } },
      { ["Id-"] = 39000012, Name = "Melodious Android TV", __type = "IrProtocol",
        ControlSection = { Url = "http://127.0.0.1:8095/cmd", Method = "POST",
          Header = '{"Content-Type":"application/json"}',
          Body = '{"device":"{d}","command":"{c}"}', Timeout = "2" } },
    } },
  }
  return state
end

local function loadHub(shape)
  engine = shape
  local state = seedState()
  resetHub(state)
  hub.decoded = state
  package.loaded["tasks.harmonyengine.core.ipmanager"] = nil
  package.loaded["tasks.harmonyengine.model.device"] = nil
  return require("tasks.harmonyengine.core.ipmanager"),
         require("tasks.harmonyengine.model.device")
end

-- What the engine does with a queued command: the ip queue hands the params
-- to ipProcessCommand.
local function fire(ip, deviceClass, deviceId, uid, commandName, protocolId)
  local device = { id = deviceId, properties = { uId = uid } }
  local command = { name = commandName, code = "", transport = 64, protocolId = protocolId }
  local before = #hub.queued
  deviceClass.sendIpCommand(device, command, "fire")
  local params = hub.queued[#hub.queued]
  if #hub.queued == before then return nil end
  return ip.ipProcessCommand(params)
end

-- 4.11.6: the send path is installed and a Home Assistant command reaches the
-- webhook with {d} from the device Tokens and {c} from the command Parameters.
do
  local ip, deviceClass = loadHub("4116")
  check("4.11.6: the send path installs", ipSend.install() == true)
  check("4.11.6: ipmanager gets a sendDeviceCommand for the call log to wrap",
    type(ip.sendDeviceCommand) == "function")
  local ok, code = fire(ip, deviceClass, "39000001", "melodious-ha-39000001", "poweron", "39000011")
  check("4.11.6: a Home Assistant command answers 200", ok == true and code == 200, tostring(code))
  local request = hub.requests[1]
  check("4.11.6: the webhook is posted to", request ~= nil and request.url == WEBHOOK,
    request and request.url)
  check("4.11.6: the body carries the entity and the command",
    request ~= nil and request.body == '{"device":"media_player.sony_fs_janwz_jan_wohn","command":"PowerOn"}',
    request and request.body)
  check("4.11.6: the method, headers and timeout come from the ControlSection",
    request ~= nil and request.method == "POST" and
      request.headers["Content-Type"] == "application/json" and
      request.headers["content-length"] == tostring(#request.body) and request.timeout == 2,
    request and request.method)
  local okTv, codeTv = fire(ip, deviceClass, "39000002", "melodious-androidtv-39000002", "poweron", "39000012")
  check("4.11.6: an Android TV PowerOn is posted to the hub's TV service",
    okTv == true and codeTv == 200 and hub.requests[2] ~= nil and
      hub.requests[2].url == "http://127.0.0.1:8095/cmd" and
      hub.requests[2].body == '{"device":"androidtv1a2b3c4d","command":"PowerOn"}',
    hub.requests[2] and hub.requests[2].body)
end

-- 4.11.6: a device this file does not own keeps stock behaviour.
do
  local ip, deviceClass = loadHub("4116")
  ipSend.install()
  local before = #hub.requests
  local ok, code = fire(ip, deviceClass, "500", "uuid-of-a-real-device", "poweron", "39000011")
  check("4.11.6: another maker's device is left to the engine",
    ok == false and code == 592 and #hub.requests == before, tostring(code))
end

-- 4.11.6: a release sends nothing, and a failed POST is reported, not hidden.
do
  local ip, deviceClass = loadHub("4116")
  ipSend.install()
  local before = #hub.requests
  local params = { name = "poweron", action = "release", device = { id = "39000001" },
    protocol = { name = "Melodious Home Assistant", controlSection = { Url = WEBHOOK, Method = "POST" } } }
  local ok, code = ip.ipProcessCommand(params)
  check("4.11.6: a release sends nothing", ok == true and code == 200 and #hub.requests == before,
    tostring(code))
  hub.status = 500
  local okFail, codeFail = fire(ip, deviceClass, "39000001", "melodious-ha-39000001", "poweron", "39000011")
  check("4.11.6: a failed POST is reported with its status",
    okFail == false and codeFail == 500, tostring(codeFail))
  hub.status = nil
end

-- 4.15.600: the engine already renders ControlSection, so nothing is installed.
do
  local ip, deviceClass = loadHub("415600")
  local stockSend = deviceClass.sendIpCommand
  local stockProcess = ip.ipProcessCommand
  check("4.15.600: nothing is installed", ipSend.install() == false)
  check("4.15.600: the engine's own send path is untouched",
    deviceClass.sendIpCommand == stockSend and ip.ipProcessCommand == stockProcess and
      deviceClass.codexIpSendHook == nil)
end

print(("%d checks, %d failed"):format(count, failures))
os.exit(failures == 0 and 0 or 1)
