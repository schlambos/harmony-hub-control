-- LuaJIT tests for the Home Assistant device writer (CommitHaDevices) in
-- payload/activity/codexactivity.lua.
--
-- Same loading pattern as codexactivity-validate-test.lua: stub the hub
-- modules, reach processRequest through discover()'s upvalues. The resource
-- manager is an in-memory fake that keeps etags like the hub's index, so the
-- tests can tell what the Touch would pull. No hub is contacted and nothing
-- is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-ha-devices-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

-- Minimal JSON (test code only). null decodes to the sentinel the plugin
-- sees as json.null.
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
      if c == '"' then
        pos = pos + 1
        return table.concat(out)
      elseif c == "\\" then
        local esc = text:sub(pos + 1, pos + 1)
        if esc == "u" then
          local code = tonumber(text:sub(pos + 2, pos + 5), 16) or 0
          if code < 0x80 then
            out[#out + 1] = string.char(code)
          elseif code < 0x800 then
            out[#out + 1] = string.char(0xc0 + math.floor(code / 0x40), 0x80 + (code % 0x40))
          else
            out[#out + 1] = string.char(
              0xe0 + math.floor(code / 0x1000),
              0x80 + (math.floor(code / 0x40) % 0x40),
              0x80 + (code % 0x40))
          end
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
    end
    local s = text:match("^%-?%d+%.?%d*[eE]?[%-+]?%d*", pos)
    if not s or s == "" then error("bad JSON at " .. pos) end
    pos = pos + #s
    return tonumber(s)
  end
  return parseValue()
end

-- The fake hub: resources with etags, the files the plugin reads directly,
-- and a record of every reload and publish.
local hub
local workerCo
local uuidCounter = 0
local function resetHub(state)
  hub = {
    files = {}, -- name -> { text, etag, hetag }
    blocker = "1\n",
    messages = {},
    published = 0,
    saves = {},
    failSave = nil,
    configNewResult = true,
    syncInProgress = false,
    messageRegistered = true,
    onBeforeSave = nil,
  }
  for name, value in pairs(state) do
    uuidCounter = uuidCounter + 1
    hub.files[name] = { text = encodeJson(value), etag = '"seed-' .. uuidCounter .. '"', hetag = tostring(uuidCounter) }
  end
end

local function noop() return nil end
package.preload["system"] = function()
  return {
    uuid = function()
      uuidCounter = uuidCounter + 1
      return string.format("00000000-0000-4000-8000-%012d", uuidCounter)
    end,
    sleep = function()
      if coroutine.running() ~= nil then coroutine.yield("slept") end
    end,
    blockingSleep = noop,
    jiffies = function() return { tomillis = function() return 1000 end } end,
    -- The engine barrier answers at once; the worker loop yields per pass.
    addTask = function(name, fn)
      if name == "codexactivity" then
        workerCo = coroutine.create(fn)
        return workerCo
      end
      fn()
      return {}
    end,
    taskStatus = function() return "dead" end,
    isMessageRegistered = function()
      if hub.onCheckReady then
        local fn = hub.onCheckReady
        hub.onCheckReady = nil
        fn()
      end
      return hub.messageRegistered
    end,
    sendMessage = function(name, args)
      if name == "config_new" then
        hub.messages[#hub.messages + 1] = type(args) == "table" and table.concat(args, ",") or tostring(args)
        return hub.configNewResult
      end
      return true
    end,
  }
end
package.preload["json"] = function()
  return { null = NULL, encode = encodeJson, decode = decodeJson }
end
local capturedLogs = {}
local capturedLogLevels = {}
package.preload["log"] = function()
  local function record(level, ...)
    local parts = {}
    for i = 1, select("#", ...) do parts[#parts + 1] = tostring(select(i, ...)) end
    local text = table.concat(parts, " ")
    capturedLogs[#capturedLogs + 1] = text
    capturedLogLevels[#capturedLogLevels + 1] = { level = level, text = text }
  end
  local logger = {
    notice = function(...) record("notice", ...) end,
    error = function(...) record("error", ...) end,
    warning = function(...) record("warning", ...) end,
    information = function(...) record("information", ...) end,
    debug = noop,
    info = noop,
  }
  return { logger = function() return logger end }
end
-- The stock ipmanager the call-logging hook wraps; tests drive its answers.
local ipBehavior = { send = { true, 200, "OK" }, process = { true, 200, "OK" } }
package.preload["tasks.harmonyengine.core.ipmanager"] = function()
  return {
    sendDeviceCommand = function(params, fallback)
      return ipBehavior.send[1], ipBehavior.send[2], ipBehavior.send[3]
    end,
    ipProcessCommand = function(params)
      return ipBehavior.process[1], ipBehavior.process[2], ipBehavior.process[3]
    end,
  }
end
package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
  return {
    isAnySyncInProgress = function() return hub.syncInProgress end,
    getResource = function(name)
      local file = hub.files[name]
      if not file then return "404" end
      return "200", file.etag, decodeJson(file.text)
    end,
    getHubEtag = function(name) return hub.files[name] and hub.files[name].hetag end,
    saveResource = function(_, etag, value, name, _, hetag)
      if hub.onBeforeSave then
        local hook = hub.onBeforeSave
        hub.onBeforeSave = nil
        hook(name)
      end
      if hub.failSave == name then
        hub.failSave = nil -- one failed write; the restore after it succeeds
        return nil, "disk full"
      end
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
local digest = setmetatable({ configVersion = 7, stateVersion = 3 }, {
  __index = { saveStateDigest = function() hub.published = hub.published + 1 end }
})
package.preload["tasks.harmonywebservices.core.statedigest"] = function()
  return { instance = function() return digest end }
end
package.preload["tasks.connectserver.core.utils"] = function()
  return { broadcastEvent = noop }
end
package.preload["tasks.hal.core.hbus"] = function()
  return { instance = function() return { command = function() return { code = 200, data = { Devices = {} } } end } end }
end

-- The plugin reads DeviceList's text and the cloud blocker straight from disk.
local realOpen = io.open
io.open = function(path, mode)
  local text
  if path == "/data/resources/DeviceList.json" then
    text = hub.files.DeviceList and hub.files.DeviceList.text
  elseif path == "/data/codex/cloud_blocker.conf" then
    text = hub.blocker
  elseif hub.openList and path:find("^/data/resources/CD_") then
    return hub.openList(path)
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

local processRequest = findUpvalue(plugin.discover, "processRequest")
if type(processRequest) ~= "function" then
  io.stderr:write("could not reach processRequest in codexactivity.lua\n")
  os.exit(2)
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

local WEBHOOK_ORIGIN = "http://ha.example:8123"
local WEBHOOK_ID = "melodious-test"
local WEBHOOK = WEBHOOK_ORIGIN .. "/api/webhook/" .. WEBHOOK_ID

local function seedState()
  return {
    DeviceList = { DevicesWithFeatures = {
      { Device = { ["Id-"] = 100, Name = "TV", Transport = 1, Manufacturer = "LG" },
        Commands = { { ["Id-"] = 39000005, Name = "PowerOn", TransportType = 1, ProtocolId = 2 } },
        DeviceFeatures = {} },
    } },
    ProtocolList = { Protocols = { { ["Id-"] = 2, Name = "Toshiba 32 Bit", __type = "IrProtocol" } } },
    ActivityList = { Activities = { { ["Id-"] = 1, Name = "Watch", Roles = {
      { ["DeviceId-"] = 100, __type = "DisplayActivityRole" } } } } },
    MapList = { ButtonMaps = {} },
    FunctionList = { FunctionMaps = {} },
  }
end

local function lamp(extra)
  local device = {
    entity = "light.kitchen",
    name = "Kitchen",
    commands = {
      { name = "PowerOn", value = "turn_on" },
      { name = "PowerOff", value = "turn_off" },
      { name = "InputHdmi1", value = "select_source:HDMI 1" },
    },
    power = { on = "PowerOn", off = "PowerOff" },
    inputs = { { name = "HDMI 1", command = "InputHdmi1" } },
  }
  for key, value in pairs(extra or {}) do device[key] = value end
  return device
end

local requestCounter = 0
local function commit(set, dryRun)
  requestCounter = requestCounter + 1
  local raw = encodeJson({ id = "r" .. requestCounter, op = "CommitHaDevices", set = set, dryRun = dryRun })
  local response = processRequest(raw)
  return response
end

local function stored(name) return decodeJson(hub.files[name].text) end

local function haEntry()
  for _, entry in ipairs(stored("DeviceList").DevicesWithFeatures) do
    if entry.Device.Manufacturer == "Home Assistant" then return entry end
  end
end

local function haProtocol()
  for _, protocol in ipairs(stored("ProtocolList").Protocols) do
    if protocol.Name == "Melodious Home Assistant" then return protocol end
  end
end

local function featureOf(entry, kind)
  for _, feature in ipairs(entry.DeviceFeatures) do
    if feature.__type == kind then return feature end
  end
end

-- Rejected sets ------------------------------------------------------------
resetHub(seedState())
local rejects = {
  { "no webhook", { devices = { lamp() } } },
  { "https webhook", { webhook = "https://ha.example/api/webhook/x", devices = { lamp() } } },
  { "webhook with a placeholder", { webhook = "http://ha.example/api/webhook/{d}", devices = { lamp() } } },
  { "bad entity", { webhook = WEBHOOK, devices = { lamp({ entity = "Kitchen Light" }) } } },
  { "quote in a value", { webhook = WEBHOOK, devices = { lamp({ commands = { { name = "A", value = 'a"b' } }, power = NULL, inputs = NULL }) } } },
  { "percent in a value", { webhook = WEBHOOK, devices = { lamp({ commands = { { name = "A", value = "50%" } }, power = NULL, inputs = NULL }) } } },
  { "brace in a value", { webhook = WEBHOOK, devices = { lamp({ commands = { { name = "A", value = "{d}" } }, power = NULL, inputs = NULL }) } } },
  { "command listed twice", { webhook = WEBHOOK, devices = { lamp({ commands = {
    { name = "PowerOn", value = "a" }, { name = "poweron", value = "b" } }, power = NULL, inputs = NULL }) } } },
  { "power names a missing command", { webhook = WEBHOOK, devices = { lamp({ power = { on = "PowerOn", off = "Nope" } }) } } },
  { "input names a missing command", { webhook = WEBHOOK, devices = { lamp({ inputs = { { name = "HDMI 2", command = "Nope" } } }) } } },
  { "entity listed twice", { webhook = WEBHOOK, devices = { lamp(), lamp({ name = "Other" }) } } },
  { "name taken by another device", { webhook = WEBHOOK, devices = { lamp({ name = "tv" }) } } },
}
for _, case in ipairs(rejects) do
  local response = commit(case[2])
  check("rejects " .. case[1], response.ok == false and #hub.saves == 0 and #hub.messages == 0,
    response.error)
end

hub.blocker = "0\n"
local blocked = commit({ webhook = WEBHOOK, devices = { lamp() } })
check("refuses while the cloud blocker is off", blocked.ok == false and #hub.saves == 0, blocked.error)
hub.blocker = "1\n"

-- A dry run plans without writing -------------------------------------------
local plan = commit({ webhook = WEBHOOK, devices = { lamp() } }, true)
check("a dry run reports the device it would add",
  plan.ok and plan.dryRun and plan.changed and plan.added[1] == "Kitchen" and
    #hub.saves == 0 and #hub.messages == 0 and hub.published == 0,
  encodeJson(plan))

-- Adding a device -----------------------------------------------------------
local before = { devices = hub.files.DeviceList.etag, protocols = hub.files.ProtocolList.etag }
local added = commit({ webhook = WEBHOOK, devices = { lamp() } })
check("adds the device", added.ok and added.changed and added.added[1] == "Kitchen", encodeJson(added))
check("saves both lists with new etags",
  hub.files.DeviceList.etag ~= before.devices and hub.files.ProtocolList.etag ~= before.protocols)
check("saves the protocol before the device",
  hub.saves[1] == "ProtocolList" and hub.saves[2] == "DeviceList", table.concat(hub.saves, ","))
check("reloads DeviceList (which reloads ProtocolList too)", hub.messages[1] == "DeviceList",
  table.concat(hub.messages, " | "))
check("publishes a new revision", hub.published == 1 and digest.configVersion == 8 and
  added.configVersion == 8, digest.configVersion)

local entry = haEntry()
local protocol = haProtocol()
local device = entry and entry.Device or {}
local deviceId = device["Id-"]
check("the device is IP-only", device.Transport == 64)
check("the device has a uid the engine can clear",
  device.AutoDetectedDevice and device.AutoDetectedDevice.Id == "melodious-ha-" .. tostring(deviceId))
check("the device names its entity in {d}",
  device.Tokens and device.Tokens.Parameters[1].Key == "{d}" and
    device.Tokens.Parameters[1].Value == "light.kitchen")
check("the device has a new ID above every other", type(deviceId) == "number" and deviceId > 39000005,
  deviceId)
check("the device ID is its added device ID", added.devices[1].deviceId == tostring(deviceId))

local commandsOk = entry and #entry.Commands == 3
for _, command in ipairs(entry and entry.Commands or {}) do
  commandsOk = commandsOk and command.TransportType == 64 and command.Raw == NULL and
    command.KeyCode == "" and command.ProtocolId == protocol["Id-"] and
    command.Parameters[1].Key == "{c}"
end
check("each command is IP with Raw null and its value in {c}", commandsOk)
check("Raw is written as null, not left out",
  select(2, hub.files.DeviceList.text:gsub('"Raw":null', "")) == 3)
check("the input command carries its value",
  entry.Commands[3].Parameters[1].Value == "select_source:HDMI 1")

check("the protocol loads as an IR protocol",
  protocol and protocol.__type == "IrProtocol" and protocol.CarrierFrequency == 38000 and
    protocol.KeyCode == NULL and type(protocol.IRSegments) == "table" and
    type(protocol.CodeSegments) == "table")
local control = protocol and protocol.ControlSection or {}
check("the protocol posts to the webhook",
  control.Url == WEBHOOK and control.Method == "POST" and
    control.Body == '{"device":"{d}","command":"{c}"}' and
    decodeJson(control.Header)["Content-Type"] == "application/json")

local power = featureOf(entry, "PowerFeature")
check("power uses the on and off commands",
  power and power.PowerTypeId == 1 and power.PowerOnActions[1].IRCommandName == "PowerOn" and
    power.PowerOffActions[1].IRCommandName == "PowerOff")
local input = featureOf(entry, "InputFeature")
check("the input selects its command",
  input and input.Inputs[1].InputName == "HDMI 1" and
    input.Inputs[1].Actions[1].IRCommandName == "InputHdmi1")

local tv = stored("DeviceList").DevicesWithFeatures[1]
check("other devices are left alone", tv.Device.Name == "TV" and tv.Commands[1]["Id-"] == 39000005)
check("DeviceList keeps Device before Commands for codex_webui",
  hub.files.DeviceList.text:find('"Device":', 1, true) < hub.files.DeviceList.text:find('"Commands":', 1, true))

-- The same set again changes nothing ----------------------------------------
local savesBefore, etagBefore = #hub.saves, hub.files.DeviceList.etag
local again = commit({ webhook = WEBHOOK, devices = { lamp() } })
check("the same set again saves nothing",
  again.ok and again.changed == false and again.unchanged[1] == "Kitchen" and
    #hub.saves == savesBefore and hub.files.DeviceList.etag == etagBefore and hub.published == 1,
  encodeJson(again))

-- Only the webhook changes --------------------------------------------------
local moved = commit({ webhook = "http://10.0.0.5:8123/api/webhook/other", devices = { lamp() } })
check("a new webhook saves only ProtocolList",
  moved.ok and moved.changed and hub.saves[#hub.saves] == "ProtocolList" and
    hub.files.DeviceList.etag == etagBefore and haProtocol().ControlSection.Url:find("10.0.0.5", 1, true),
  table.concat(hub.saves, ","))

-- Updating keeps IDs --------------------------------------------------------
local oldIds = {}
for _, command in ipairs(haEntry().Commands) do oldIds[command.Name] = command["Id-"] end
local renamed = lamp({ name = "Kitchen lamp" })
renamed.commands[#renamed.commands + 1] = { name = "Dim", value = "brightness_step:-10" }
local updated = commit({ webhook = WEBHOOK, devices = { renamed } })
entry = haEntry()
local idsKept = entry.Device["Id-"] == deviceId
for _, command in ipairs(entry.Commands) do
  if oldIds[command.Name] then idsKept = idsKept and command["Id-"] == oldIds[command.Name] end
end
check("an update keeps the device and command IDs",
  updated.ok and updated.updated[1] == "Kitchen lamp" and idsKept and #entry.Commands == 4,
  encodeJson(updated))

-- Devices and commands in use are kept --------------------------------------
local activities = stored("ActivityList")
activities.Activities[1].Roles[2] = { ["DeviceId-"] = deviceId, __type = "VolumeActivityRole",
  SelectedInput = { Name = "HDMI 1" } }
hub.files.ActivityList.text = encodeJson(activities)
local maps = { ButtonMaps = { { __type = "ActivityButtonMap", Buttons = { { ButtonAction = {
  __type = "ButtonCommandAction", ["DeviceId-"] = deviceId, CommandName = "Dim" } } } } } }
hub.files.MapList.text = encodeJson(maps)
savesBefore = #hub.saves

local gone = commit({ webhook = WEBHOOK, devices = {} })
check("retains a device an activity uses instead of aborting the push",
  gone.ok == true and gone.changed == false and #gone.retained == 1 and
    gone.retained[1].name == "Kitchen lamp" and
    table.concat(gone.retained[1].usedBy, ", ") == "ActivityList, MapList" and
    haEntry() ~= nil and haProtocol() ~= nil and #hub.saves == savesBefore,
  encodeJson(gone))
local noDim = lamp({ name = "Kitchen lamp" })
local noDimResponse = commit({ webhook = WEBHOOK, devices = { noDim } })
check("refuses to drop a command a button uses",
  noDimResponse.ok == false and noDimResponse.error:find("dim", 1, true) and #hub.saves == savesBefore,
  noDimResponse.error)
local noInput = lamp({ name = "Kitchen lamp", inputs = NULL })
noInput.commands[#noInput.commands + 1] = { name = "Dim", value = "x" }
local noInputResponse = commit({ webhook = WEBHOOK, devices = { noInput } })
check("refuses to drop an input an activity selects",
  noInputResponse.ok == false and noInputResponse.error:find("HDMI 1", 1, true) and
    #hub.saves == savesBefore, noInputResponse.error)

-- A failed save rolls back --------------------------------------------------
hub.files.ActivityList.text = encodeJson(seedState().ActivityList)
hub.files.MapList.text = encodeJson({ ButtonMaps = {} })
local protocolBefore = { etag = hub.files.ProtocolList.etag, text = hub.files.ProtocolList.text }
local deviceBefore = hub.files.DeviceList.text
hub.failSave = "DeviceList"
local failed = commit({ webhook = WEBHOOK, devices = {} })
check("a failed DeviceList save restores ProtocolList",
  failed.ok == false and failed.rolledBack == true and
    hub.files.ProtocolList.etag == protocolBefore.etag and
    hub.files.ProtocolList.text == protocolBefore.text and hub.files.DeviceList.text == deviceBefore,
  encodeJson(failed))

hub.configNewResult = false
local rejected = commit({ webhook = WEBHOOK, devices = {} })
hub.configNewResult = true
check("a reload the engine rejects restores both lists",
  rejected.ok == false and rejected.rolledBack == true and haEntry() ~= nil and haProtocol() ~= nil,
  encodeJson(rejected))

-- Removing every device removes the protocol too ----------------------------
local cleared = commit({ webhook = WEBHOOK, devices = {} })
check("an empty set removes the devices and the protocol",
  cleared.ok and cleared.removed[1] == "Kitchen lamp" and haEntry() == nil and haProtocol() == nil and
    #stored("DeviceList").DevicesWithFeatures == 1 and #stored("ProtocolList").Protocols == 1,
  encodeJson(cleared))
local clearedAgain = commit({ devices = {} })
check("an empty set needs no webhook and is a no-op the second time",
  clearedAgain.ok and clearedAgain.changed == false, encodeJson(clearedAgain))

-- Unreadable requests still answer with their id ----------------------------
local broken = processRequest('{"id":"x42","op":"CommitHaDevices","set":{')
check("a request that is not JSON is answered with its id",
  broken.ok == false and broken.id == "x42", encodeJson(broken))

-- Spec v2: one Harmony device from N entities ------------------------------
local function merged(extra)
  local device = {
    key = "media_player.living_room_tv",
    name = "Living Room TV",
    model = "Google TV",
    entities = {
      { alias = "media_player.living_room_tv", entity = "media_player.living_room_tv" },
      { alias = "remote.living_room_tv", entity = "remote.living_room_tv" },
    },
    commands = {
      { name = "PowerOn", value = "media_player.living_room_tv:turn_on" },
      { name = "PowerOff", value = "media_player.living_room_tv:turn_off" },
      { name = "DirectionUp", value = "remote.living_room_tv:send_command:DPAD_UP" },
    },
    power = { on = "PowerOn", off = "PowerOff" },
    inputs = {},
  }
  for key, value in pairs(extra or {}) do device[key] = value end
  return device
end

resetHub(seedState())
local v2rejects = {
  { "unknown alias in a v2 value", { webhook = WEBHOOK, devices = { merged({ commands = {
    { name = "PowerOn", value = "media_player.other:turn_on" } }, power = NULL }) } } },
  { "v2 value without an action", { webhook = WEBHOOK, devices = { merged({ commands = {
    { name = "PowerOn", value = "media_player.living_room_tv:" } }, power = NULL }) } } },
  { "v2 entities listed twice", { webhook = WEBHOOK, devices = { merged({ entities = {
    { alias = "media_player.living_room_tv", entity = "media_player.living_room_tv" },
    { alias = "media_player.living_room_tv", entity = "light.other" } } }) } } },
  { "v2 entity in two devices", { webhook = WEBHOOK, devices = {
    merged(), merged({ key = "media_player.other", name = "Other" }) } } },
}
for _, case in ipairs(v2rejects) do
  local response = commit(case[2])
  check("v2 rejects " .. case[1], response.ok == false and #hub.saves == 0, response.error)
end

local v2added = commit({ webhook = WEBHOOK, devices = { merged() } })
check("v2 adds the merged device",
  v2added.ok and v2added.changed and v2added.added[1] == "Living Room TV", encodeJson(v2added))
check("v2 reports the key and entities",
  v2added.devices[1].key == "media_player.living_room_tv" and
    #v2added.devices[1].entities == 2, encodeJson(v2added.devices[1]))
local v2entry
for _, entry in ipairs(stored("DeviceList").DevicesWithFeatures) do
  if entry.Device.Manufacturer == "Home Assistant" then v2entry = entry end
end
check("v2 stores the key in {d}",
  v2entry.Device.Tokens.Parameters[1].Value == "media_player.living_room_tv")
local v2deviceId = v2entry.Device["Id-"]
check("v2 keeps {c} values opaque",
  v2entry.Commands[3].Parameters[1].Value == "remote.living_room_tv:send_command:DPAD_UP")

-- v1 -> v2 migration preserves the device and command IDs -------------------
local oldIds = {}
for _, command in ipairs(v2entry.Commands) do oldIds[command.Name] = command["Id-"] end
resetHub(seedState())
local v1first = commit({ webhook = WEBHOOK, devices = { {
  entity = "media_player.living_room_tv", name = "Living Room TV",
  commands = {
    { name = "PowerOn", value = "turn_on" },
    { name = "PowerOff", value = "turn_off" },
    { name = "DirectionUp", value = "send_command:DPAD_UP" },
  },
  power = { on = "PowerOn", off = "PowerOff" }, inputs = {},
} } })
check("v1 seed succeeds", v1first.ok, encodeJson(v1first))
local v1entry
for _, entry in ipairs(stored("DeviceList").DevicesWithFeatures) do
  if entry.Device.Manufacturer == "Home Assistant" then v1entry = entry end
end
local v1deviceId = v1entry.Device["Id-"]
local v1cmdIds = {}
for _, command in ipairs(v1entry.Commands) do v1cmdIds[command.Name] = command["Id-"] end
local migrated = commit({ webhook = WEBHOOK, devices = { merged({
  commands = {
    { name = "PowerOn", value = "media_player.living_room_tv:turn_on" },
    { name = "PowerOff", value = "media_player.living_room_tv:turn_off" },
    { name = "DirectionUp", value = "remote.living_room_tv:send_command:DPAD_UP" },
  }, power = { on = "PowerOn", off = "PowerOff" } }) } })
local migratedEntry
for _, entry in ipairs(stored("DeviceList").DevicesWithFeatures) do
  if entry.Device.Manufacturer == "Home Assistant" then migratedEntry = entry end
end
local migratedCmdIds = {}
for _, command in ipairs(migratedEntry.Commands) do migratedCmdIds[command.Name] = command["Id-"] end
check("v1->v2 keeps the device ID",
  migrated.ok and migratedEntry.Device["Id-"] == v1deviceId, encodeJson(migrated))
check("v1->v2 keeps command IDs",
  migratedCmdIds.PowerOn == v1cmdIds.PowerOn and
    migratedCmdIds.PowerOff == v1cmdIds.PowerOff and
    migratedCmdIds.DirectionUp == v1cmdIds.DirectionUp,
  encodeJson(migratedCmdIds))
check("v1->v2 reports what it migrated",
  migrated.devices[1].migratedFrom == "media_player.living_room_tv", encodeJson(migrated.devices[1]))
check("v1->v2 re-sends the same {d} after migration",
  migratedEntry.Device.Tokens.Parameters[1].Value == "media_player.living_room_tv")

-- Absorbed referenced devices are retained -----------------------------------
local activities = stored("ActivityList")
local secondId
do
  local second = commit({ webhook = WEBHOOK, devices = {
    merged({
      entities = {
        { alias = "media_player.living_room_tv", entity = "media_player.living_room_tv" },
      },
      commands = {
        { name = "PowerOn", value = "media_player.living_room_tv:turn_on" },
        { name = "PowerOff", value = "media_player.living_room_tv:turn_off" },
      },
    }),
    {
      entity = "remote.living_room_tv", name = "Living Room Remote",
      commands = { { name = "Press", value = "press" } }, power = NULL, inputs = {},
    },
  } })
  check("pre-absorption seed succeeds", second.ok, encodeJson(second))
  for _, device in ipairs(second.devices) do
    if device.name == "Living Room Remote" then secondId = device.deviceId end
  end
end
activities = stored("ActivityList")
activities.Activities[1].Roles[2] = { ["DeviceId-"] = tonumber(secondId), __type = "VolumeActivityRole" }
hub.files.ActivityList.text = encodeJson(activities)
local absorbed = commit({ webhook = WEBHOOK, devices = { merged({
  commands = {
    { name = "PowerOn", value = "media_player.living_room_tv:turn_on" },
    { name = "DirectionUp", value = "remote.living_room_tv:send_command:DPAD_UP" },
    { name = "Press", value = "remote.living_room_tv:press" },
  }, power = NULL }) } })
check("a referenced absorbed device is retained, not deleted",
  absorbed.ok and #absorbed.retained == 1 and
    absorbed.retained[1].name == "Living Room Remote", encodeJson(absorbed))
local stillThere = false
for _, entry in ipairs(stored("DeviceList").DevicesWithFeatures) do
  if tostring(entry.Device["Id-"]) == tostring(secondId) then stillThere = true end
end
check("the retained device is still in DeviceList", stillThere)
local unchangedV2 = commit({ webhook = WEBHOOK, devices = { merged({
  commands = {
    { name = "PowerOn", value = "media_player.living_room_tv:turn_on" },
    { name = "DirectionUp", value = "remote.living_room_tv:send_command:DPAD_UP" },
    { name = "Press", value = "remote.living_room_tv:press" },
  }, power = NULL }) } })
check("an unchanged v2 set saves nothing",
  unchangedV2.changed == false and unchangedV2.devices[1].migratedFrom == nil,
  encodeJson(unchangedV2))

-- Issue #162: unpushed referenced HA device ("Salon") is retained while
-- new single entities/scripts still commit cleanly, and UTF-8 labels work.
resetHub(seedState())
local salonSpec = {
  key = "light.salon",
  name = "Salon",
  model = "Pièce Hue",
  entities = {
    { alias = "light.salon", entity = "light.salon" },
    { alias = "select.salon_scene", entity = "select.salon_scene" },
  },
  commands = {
    { name = "PowerOn", value = "light.salon:turn_on" },
    { name = "PowerOff", value = "light.salon:turn_off" },
    { name = "Input Detente", value = "select.salon_scene:select_option:Détente" },
    { name = "Input Eclairage", value = "select.salon_scene:select_option:Éclairage" },
  },
  power = { on = "PowerOn", off = "PowerOff" },
  inputs = {
    { name = "Détente", command = "Input Detente" },
    { name = "Éclairage", command = "Input Eclairage" },
  },
}
local salonAdded = commit({ webhook = WEBHOOK, devices = { salonSpec } })
check("issue #162: adds French Hue room with UTF-8 model, input labels and values",
  salonAdded.ok and salonAdded.changed and salonAdded.added[1] == "Salon",
  encodeJson(salonAdded))
local salonId = salonAdded.devices and salonAdded.devices[1] and salonAdded.devices[1].deviceId
local salonEntry
for _, e in ipairs(stored("DeviceList").DevicesWithFeatures) do
  if tostring(e.Device["Id-"]) == tostring(salonId) then salonEntry = e end
end
check("issue #162: preserves UTF-8 model, input name and command value",
  salonEntry ~= nil and salonEntry.Device.Model == "Pièce Hue" and
    salonEntry.Commands[3].Parameters[1].Value == "select.salon_scene:select_option:Détente" and
    featureOf(salonEntry, "InputFeature").Inputs[1].InputName == "Détente",
  encodeJson(salonEntry))
-- Command names stay ASCII (Touch/Elite 14-byte split) and UTF-8 byte limits hold.
local badAccentCmd = commit({ webhook = WEBHOOK, devices = { {
  entity = "script.bad_cmd", name = "Bad Cmd",
  commands = { { name = "Input Détente", value = "turn_on" } },
} } })
check("issue #162: rejects non-ASCII command name",
  badAccentCmd.ok == false and badAccentCmd.error:find("needs a name of letters", 1, true),
  encodeJson(badAccentCmd))
local over64BytesName = commit({ webhook = WEBHOOK, devices = { {
  entity = "script.long_utf8", name = string.rep("é", 33),
  commands = { { name = "Run", value = "turn_on" } },
} } })
check("issue #162: rejects device name exceeding 64 UTF-8 bytes",
  over64BytesName.ok == false and over64BytesName.error:find("1-64", 1, true),
  encodeJson(over64BytesName))

-- Assign Salon to an activity button in MapList, then push a single script
-- without Salon (e.g. after recreating the HA hub entry or unticking Salon).
hub.files.MapList.text = encodeJson({ ButtonMaps = { {
  __type = "ActivityButtonMap",
  Buttons = { { ButtonAction = {
    __type = "ButtonCommandAction",
    ["DeviceId-"] = tonumber(salonId),
    CommandName = "PowerOn",
  } } },
} } })
local scriptSpec = {
  entity = "script.bonne_nuit",
  name = "Entrée",
  commands = { { name = "Run", value = "turn_on" } },
}
local pushScript = commit({ webhook = WEBHOOK, devices = { scriptSpec } })
check("issue #162: single script commits even while unpushed Salon is used by MapList",
  pushScript.ok == true and pushScript.changed == true and
    pushScript.added[1] == "Entrée" and #pushScript.retained == 1 and
    pushScript.retained[1].name == "Salon" and
    pushScript.retained[1].deviceId == salonId and
    table.concat(pushScript.retained[1].usedBy, ",") == "MapList",
  encodeJson(pushScript))
local foundSalon, foundScript = false, false
for _, e in ipairs(stored("DeviceList").DevicesWithFeatures) do
  if tostring(e.Device["Id-"]) == tostring(salonId) then foundSalon = true end
  if e.Device.Name == "Entrée" then foundScript = true end
end
check("issue #162: both retained Salon and newly added script are in DeviceList",
  foundSalon and foundScript and haProtocol() ~= nil)

savesBefore = #hub.saves
local pushScriptAgain = commit({ webhook = WEBHOOK, devices = { scriptSpec } })
check("issue #162: repeating push with retained Salon is a no-op with zero saves",
  pushScriptAgain.ok == true and pushScriptAgain.changed == false and
    #pushScriptAgain.retained == 1 and pushScriptAgain.retained[1].name == "Salon" and
    #hub.saves == savesBefore,
  encodeJson(pushScriptAgain))

local emptyWhileReferenced = commit({ devices = {} })
check("issue #162: empty set removes unreferenced script, retains Salon, and keeps protocol",
  emptyWhileReferenced.ok == true and emptyWhileReferenced.removed[1] == "Entrée" and
    #emptyWhileReferenced.retained == 1 and emptyWhileReferenced.retained[1].name == "Salon" and
    haProtocol() ~= nil,
  encodeJson(emptyWhileReferenced))

-- Once Salon is removed from MapList, the next push removes it and the protocol.
hub.files.MapList.text = encodeJson({ ButtonMaps = {} })
local cleanupSalon = commit({ devices = {} })
check("issue #162: once MapList reference is cleared, Salon and protocol are removed",
  cleanupSalon.ok == true and cleanupSalon.removed[1] == "Salon" and
    #cleanupSalon.retained == 0 and haEntry() == nil and haProtocol() == nil,
  encodeJson(cleanupSalon))

-- #552: a script, scene or button device is one action with no power. The
-- integration sends it with power null; written as "no power" the stock reader
-- marks it ManualPower and an activity that lists it never runs it. It is
-- written with its one action as Power On instead (Off is a no-op), and only
-- when the command really is that domain's one action.
resetHub(seedState())
do
  local function powerOf(deviceName)
    for _, e in ipairs(stored("DeviceList").DevicesWithFeatures) do
      if e.Device.Name == deviceName then return featureOf(e, "PowerFeature") end
    end
  end
  local response = commit({ webhook = WEBHOOK, devices = {
    { entity = "script.sound_out", name = "Sound Out", commands = { { name = "Set Sound Out", value = "turn_on" } } },
    { entity = "scene.movie", name = "Movie Scene", commands = { { name = "Activate", value = "turn_on" } }, power = NULL },
    { entity = "button.doorbell", name = "Doorbell", commands = { { name = "Press", value = "press" } } },
    { entity = "input_button.reset", name = "Reset", commands = { { name = "Press Reset", value = "press" } } },
    { entity = "script.two", name = "Two Actions", commands = {
      { name = "Run", value = "turn_on" }, { name = "Stop", value = "turn_off" } } },
    { entity = "script.wrong", name = "Wrong Action", commands = { { name = "Off", value = "turn_off" } } },
    { entity = "media_player.lonely", name = "Lonely Player", commands = { { name = "Turn On", value = "turn_on" } } },
    { entity = "remote.lonely", name = "Lonely Remote", commands = { { name = "Press", value = "press" } } },
    { entity = "script.explicit", name = "Explicit", commands = {
      { name = "Run", value = "turn_on" }, { name = "Quit", value = "turn_on" } },
      power = { on = "Run", off = "Quit" } },
  } })
  check("#552: the one-action set commits", response.ok == true, encodeJson(response))
  local script = powerOf("Sound Out")
  check("#552: a script's one command is its Power On, with no Power Off",
    script and script.PowerTypeId == 1 and #script.PowerOnActions == 1 and
      script.PowerOnActions[1].IRCommandName == "Set Sound Out" and
      #script.PowerOffActions == 0 and #script.PowerToggleActions == 0,
    encodeJson(script))
  check("#552: power is not manual: the stock reader reads type 1, not 0",
    script and script.PowerTypeId ~= 0)
  local scene = powerOf("Movie Scene")
  check("#552: a scene sent with power null is a Power On too",
    scene and scene.PowerTypeId == 1 and scene.PowerOnActions[1].IRCommandName == "Activate",
    encodeJson(scene))
  local button = powerOf("Doorbell")
  check("#552: a button is a Power On",
    button and button.PowerTypeId == 1 and button.PowerOnActions[1].IRCommandName == "Press",
    encodeJson(button))
  local inputButton = powerOf("Reset")
  check("#552: an input_button is a Power On",
    inputButton and inputButton.PowerTypeId == 1 and inputButton.PowerOnActions[1].IRCommandName == "Press Reset",
    encodeJson(inputButton))
  local two = powerOf("Two Actions")
  check("#552: a script with two commands stays without power (no way to pick one)",
    two and two.PowerTypeId == 0 and #two.PowerOnActions == 0, encodeJson(two))
  local wrong = powerOf("Wrong Action")
  check("#552: a script whose one command is not its run action stays without power",
    wrong and wrong.PowerTypeId == 0 and #wrong.PowerOnActions == 0, encodeJson(wrong))
  local player = powerOf("Lonely Player")
  check("#552: other domains keep no power (a lone media_player turn_on is not a script)",
    player and player.PowerTypeId == 0 and #player.PowerOnActions == 0, encodeJson(player))
  local remote = powerOf("Lonely Remote")
  check("#552: a remote entity's press keeps no power",
    remote and remote.PowerTypeId == 0 and #remote.PowerOnActions == 0, encodeJson(remote))
  local explicit = powerOf("Explicit")
  check("#552: power the integration did send is left as sent",
    explicit and explicit.PowerTypeId == 1 and explicit.PowerOnActions[1].IRCommandName == "Run" and
      explicit.PowerOffActions[1].IRCommandName == "Quit", encodeJson(explicit))

  -- Merged (v2) devices: the value is alias:action, and the alias names the entity.
  resetHub(seedState())
  local v2 = commit({ webhook = WEBHOOK, devices = {
    { key = "script.night", name = "Night Script", model = "Script",
      entities = { { alias = "script.night", entity = "script.night" } },
      commands = { { name = "Run Night", value = "script.night:turn_on" } }, power = NULL, inputs = {} },
    { key = "script.bad_alias", name = "Bad Alias", model = "Script",
      entities = { { alias = "s", entity = "media_player.tv" } },
      commands = { { name = "Run Bad", value = "s:turn_on" } }, power = NULL, inputs = {} },
  } })
  check("#552: the merged set commits", v2.ok == true, encodeJson(v2))
  check("#552: a merged device that is one script is a Power On",
    powerOf("Night Script") and powerOf("Night Script").PowerTypeId == 1 and
      powerOf("Night Script").PowerOnActions[1].IRCommandName == "Run Night",
    encodeJson(powerOf("Night Script")))
  check("#552: a merged device whose entity is not a one-action domain keeps no power",
    powerOf("Bad Alias") and powerOf("Bad Alias").PowerTypeId == 0, encodeJson(powerOf("Bad Alias")))

  -- A device already on the hub with no power is repaired by the next push.
  resetHub(seedState())
  commit({ webhook = WEBHOOK, devices = { { entity = "script.sound_out", name = "Sound Out",
    commands = { { name = "Set Sound Out", value = "turn_on" } } } } })
  local rewritten = stored("DeviceList")
  for _, e in ipairs(rewritten.DevicesWithFeatures) do
    if e.Device.Name == "Sound Out" then
      local feature = featureOf(e, "PowerFeature")
      feature.PowerTypeId = 0
      feature.PowerOnActions = {}
    end
  end
  hub.files.DeviceList.text = encodeJson(rewritten)
  local repair = commit({ webhook = WEBHOOK, devices = { { entity = "script.sound_out", name = "Sound Out",
    commands = { { name = "Set Sound Out", value = "turn_on" } } } } })
  check("#552: the next push repairs a script written before, with its command IDs kept",
    repair.ok and repair.changed and repair.updated[1] == "Sound Out" and
      powerOf("Sound Out").PowerTypeId == 1 and powerOf("Sound Out").PowerOnActions[1].IRCommandName == "Set Sound Out",
    encodeJson(repair))
end

-- #36: the commit answers with the full webhook URL. Hub logs show only
-- its origin, including when a failed or discarded call is reported.
resetHub(seedState())
capturedLogs = {}
local echoCommit = commit({ webhook = WEBHOOK, devices = { lamp() } })
check("#36: commit answers with the stored webhook target",
  echoCommit.ok == true and echoCommit.webhook == WEBHOOK,
  encodeJson(echoCommit))
local function logContains(needle)
  for _, line in ipairs(capturedLogs) do
    if line:find(needle, 1, true) then return true end
  end
  return false
end
check("#36: commit logs the webhook origin",
  logContains("Home Assistant webhook target is " .. WEBHOOK_ORIGIN .. " ("))

local haFamily = findUpvalue(plugin.discover, "HA_FAMILY")
check("#36: call logging installs on the stock ipmanager",
  type(haFamily) == "table" and haFamily.callLog.install() == true)
local ipManager = require("tasks.harmonyengine.core.ipmanager")
local haParams = {
  name = "PowerOn",
  device = { label = "Sony-FS-JanWZ", id = 39000001 },
  protocol = { name = "Melodious Home Assistant", controlSection = { Url = WEBHOOK } },
}
local sendError = "Failed to send Command / Code for IP device: " .. WEBHOOK
ipBehavior.send = { false, 593, sendError }
local sendOk, sendCode, sendMessage = ipManager.sendDeviceCommand(haParams, false)
check("#36: a failed Home Assistant call logs the origin and status code",
  sendOk == false and sendCode == 593 and sendMessage == sendError and
    logContains("Home Assistant call failed: Sony-FS-JanWZ command PowerOn to " .. WEBHOOK_ORIGIN .. ": 593"),
  table.concat(capturedLogs, "\n"))
local logCount = #capturedLogs
ipManager.sendDeviceCommand({
  name = "PowerOn", device = { label = "TV" },
  protocol = { name = "Melodious Android TV", controlSection = { Url = "http://127.0.0.1:8095/cmd" } },
}, false)
check("#36: other IP families are not logged as Home Assistant calls",
  #capturedLogs == logCount, table.concat(capturedLogs, "\n"))
ipBehavior.process = { false, 595, "IP command discarded" }
local processOk, processCode = ipManager.ipProcessCommand(haParams)
check("#36: a discarded Home Assistant call logs the origin and why it was never sent",
  processOk == false and processCode == 595 and
    logContains("Home Assistant call discarded: Sony-FS-JanWZ command PowerOn to " ..
      WEBHOOK_ORIGIN .. ": queued too long on the hub, never sent"),
  table.concat(capturedLogs, "\n"))
check("#36: captured logs contain neither the webhook path nor the ID",
  not logContains("/api/webhook/") and not logContains(WEBHOOK_ID))

-- == #552 follow-up: one-time hub repair for existing HA one-action devices ==
do
  local function oldOneActionFixture()
    -- Build an old pre-fix fixture by forcing PowerTypeId = 0 on one-action
    -- devices alongside non-HA devices and other HA devices.
    resetHub(seedState())
    local r = commit({ webhook = WEBHOOK, devices = {
      { entity = "script.sound_out", name = "Sound Out", commands = { { name = "Set Sound Out", value = "turn_on" } } },
      { entity = "scene.movie", name = "Movie Scene", commands = { { name = "Activate", value = "turn_on" } } },
      { entity = "button.doorbell", name = "Doorbell", commands = { { name = "Press", value = "press" } } },
      { entity = "input_button.reset", name = "Reset", commands = { { name = "Press Reset", value = "press" } } },
      { key = "script.night", name = "Night Script", model = "Script",
        entities = { { alias = "script.night", entity = "script.night" } },
        commands = { { name = "Run Night", value = "script.night:turn_on" } }, power = NULL, inputs = {} },
      { entity = "script.two", name = "Two Actions", commands = {
        { name = "Run", value = "turn_on" }, { name = "Stop", value = "turn_off" } } },
      { entity = "script.wrong", name = "Wrong Action", commands = { { name = "Off", value = "turn_off" } } },
      { entity = "media_player.lonely", name = "Lonely Player", commands = { { name = "Turn On", value = "turn_on" } } },
      { key = "script.bad_alias", name = "Bad Alias", model = "Script",
        entities = { { alias = "s", entity = "media_player.tv" } },
        commands = { { name = "Run Bad", value = "s:turn_on" } }, power = NULL, inputs = {} },
      { entity = "script.explicit", name = "Explicit", commands = {
        { name = "Run", value = "turn_on" }, { name = "Quit", value = "turn_on" } },
        power = { on = "Run", off = "Quit" } },
    } })
    assert(r.ok, "fixture commit failed")
    local list = stored("DeviceList")
    -- Also add non-HA devices (an IR device and a Switch 2 / Android TV device)
    -- with PowerTypeId = 0 and a single command to verify they are untouched.
    list.DevicesWithFeatures[1].DeviceFeatures = { {
      __type = "PowerFeature", ["DeviceId-"] = 100, PowerTypeId = 0,
      PowerOnActions = {}, PowerOffActions = {}, PowerToggleActions = {},
    } }
    list.DevicesWithFeatures[#list.DevicesWithFeatures + 1] = {
      Device = { ["Id-"] = 500, Name = "Switch 2", Transport = 64, Manufacturer = "Nintendo",
        AutoDetectedDevice = { Id = "melodious-switch2-500" },
        Tokens = { Parameters = { { Key = "{d}", Value = "switch2abc" } } } },
      Commands = { { ["Id-"] = 501, Name = "Wake", TransportType = 64,
        Parameters = { { Key = "{c}", Value = "Wake" } } } },
      DeviceFeatures = { { __type = "PowerFeature", ["DeviceId-"] = 500, PowerTypeId = 0,
        PowerOnActions = {}, PowerOffActions = {}, PowerToggleActions = {} } },
    }
    list.DevicesWithFeatures[#list.DevicesWithFeatures + 1] = {
      Device = { ["Id-"] = 502, Name = "Living Room Android", Transport = 64, Manufacturer = "Android TV",
        AutoDetectedDevice = { Id = "melodious-androidtv-502" },
        Tokens = { Parameters = { { Key = "{d}", Value = "androidtvabc" } } } },
      Commands = { { ["Id-"] = 503, Name = "PowerOn", TransportType = 64,
        Parameters = { { Key = "{c}", Value = "turn_on" } } } },
      DeviceFeatures = { { __type = "PowerFeature", ["DeviceId-"] = 502, PowerTypeId = 0,
        PowerOnActions = {}, PowerOffActions = {}, PowerToggleActions = {} } },
    }
    local expectedByName = {}
    for _, entry in ipairs(list.DevicesWithFeatures) do
      local name = entry.Device.Name
      if name == "Sound Out" or name == "Movie Scene" or name == "Doorbell" or
          name == "Reset" or name == "Night Script" then
        local feature = featureOf(entry, "PowerFeature")
        expectedByName[name] = decodeJson(encodeJson(feature))
        feature.PowerTypeId = 0
        feature.PowerOnActions = {}
      end
    end
    hub.files.DeviceList.text = encodeJson(list)
    hub.files.DeviceList.etag = '"old-etag"'
    hub.files.DeviceList.hetag = "42"
    hub.saves = {}
    hub.messages = {}
    hub.published = 0
    capturedLogs = {}
    capturedLogLevels = {}
    return expectedByName
  end

  local function entryByName(name)
    for _, e in ipairs(stored("DeviceList").DevicesWithFeatures) do
      if e.Device.Name == name then return e end
    end
  end

  -- 1. Boot repair runs via discover() -> workerLoop() pass 1 and rewrites
  --    old HA one-action devices exactly as CommitHaDevices writes them.
  local expected = oldOneActionFixture()
  local beforeText = hub.files.DeviceList.text
  local discovered = plugin:discover()
  check("#552 repair: discover starts the worker task", type(discovered["codex-activity"]) == "table" and workerCo ~= nil)
  local ok1, why1 = coroutine.resume(workerCo)
  check("#552 repair: workerLoop pass 1 completes cleanly", ok1 and why1 == "slept", tostring(why1))

  for name, expectedFeature in pairs(expected) do
    local entry = entryByName(name)
    local actualFeature = entry and featureOf(entry, "PowerFeature")
    check("#552 repair: " .. name .. " rewritten identically to new push path",
      actualFeature and encodeJson(actualFeature) == encodeJson(expectedFeature),
      encodeJson(actualFeature))
  end

  -- Non-HA and non-one-action HA devices remain untouched.
  for _, untouched in ipairs({
    "TV", "Switch 2", "Living Room Android",
    "Two Actions", "Wrong Action", "Lonely Player", "Bad Alias",
  }) do
    local f = featureOf(entryByName(untouched), "PowerFeature")
    check("#552 repair: " .. untouched .. " left at PowerTypeId 0",
      f and f.PowerTypeId == 0 and #f.PowerOnActions == 0, encodeJson(f))
  end
  local expFeature = featureOf(entryByName("Explicit"), "PowerFeature")
  check("#552 repair: Explicit keeps its explicit On and Off actions",
    expFeature and expFeature.PowerTypeId == 1 and
      expFeature.PowerOnActions[1].IRCommandName == "Run" and
      expFeature.PowerOffActions[1].IRCommandName == "Quit",
    encodeJson(expFeature))

  -- Safe-write invariants: new etag/hetag, Device before Commands, config_new reload,
  -- revision published, log.notice used, zero crash-level logs.
  check("#552 repair: saved only DeviceList once with a new etag and hetag",
    #hub.saves == 1 and hub.saves[1] == "DeviceList" and
      hub.files.DeviceList.etag ~= '"old-etag"' and hub.files.DeviceList.hetag ~= "42",
    encodeJson(hub.saves))
  check("#552 repair: DeviceList keeps Device before Commands for codex_webui",
    hub.files.DeviceList.text:find('"Device":{', 1, true) <
      hub.files.DeviceList.text:find('"Commands":[', 1, true))
  check("#552 repair: reloaded DeviceList and published a new revision",
    #hub.messages == 1 and hub.messages[1] == "DeviceList" and hub.published == 1,
    encodeJson(hub.messages))
  local hasNotice, hasCrashLog = false, false
  for _, entry in ipairs(capturedLogLevels) do
    if entry.level == "notice" and entry.text:find("repaired Power On", 1, true) then
      hasNotice = true
    end
    if entry.level == "error" or entry.level == "warning" or entry.level == "information" then
      hasCrashLog = true
    end
  end
  check("#552 repair: logs repair via log.notice with zero warning/error logs",
    hasNotice and not hasCrashLog, table.concat(capturedLogs, " | "))
  check("#552 repair: actually changed DeviceList from the old fixture",
    hub.files.DeviceList.text ~= beforeText)

  -- 2. Idempotency: a second worker pass and a fresh boot check on the repaired
  --    DeviceList are both complete no-ops (zero saves, reloads, publishes, logs).
  hub.saves = {}
  hub.messages = {}
  hub.published = 0
  capturedLogs = {}
  local ok2, why2 = coroutine.resume(workerCo)
  check("#552 repair: second worker pass is a no-op",
    ok2 and why2 == "slept" and #hub.saves == 0 and #hub.messages == 0 and
      hub.published == 0 and #capturedLogs == 0)
  haFamily.oneAction.bootChecked = false
  local ok3, why3 = coroutine.resume(workerCo)
  check("#552 repair: re-running checkAuto on repaired DeviceList is a no-op",
    ok3 and why3 == "slept" and #hub.saves == 0 and #hub.messages == 0 and
      hub.published == 0 and #capturedLogs == 0)

  -- 3. Cloud blocker off refuses/defers; once active, repair runs.
  oldOneActionFixture()
  hub.blocker = "0\n"
  haFamily.oneAction.bootChecked = false
  coroutine.resume(workerCo)
  check("#552 repair: cloud blocker off writes nothing",
    #hub.saves == 0 and featureOf(entryByName("Sound Out"), "PowerFeature").PowerTypeId == 0)
  hub.blocker = "1\n"
  coroutine.resume(workerCo)
  check("#552 repair: once cloud blocker is back on, repair runs",
    #hub.saves == 1 and featureOf(entryByName("Sound Out"), "PowerFeature").PowerTypeId == 1)

  -- 4. Sync in progress defers; once sync finishes, repair runs.
  oldOneActionFixture()
  hub.syncInProgress = true
  haFamily.oneAction.bootChecked = false
  coroutine.resume(workerCo)
  check("#552 repair: sync in progress defers without writing",
    #hub.saves == 0 and featureOf(entryByName("Sound Out"), "PowerFeature").PowerTypeId == 0)
  hub.syncInProgress = false
  coroutine.resume(workerCo)
  check("#552 repair: once sync finishes, repair runs",
    #hub.saves == 1 and featureOf(entryByName("Sound Out"), "PowerFeature").PowerTypeId == 1)

  -- 5. Concurrent DeviceList change mid-repair aborts safely without clobbering.
  oldOneActionFixture()
  local preFailText = hub.files.DeviceList.text
  hub.failSave = "DeviceList"
  local failRes = haFamily.oneAction.repair()
  check("#552 repair: save failure rolls back DeviceList to exact old text and etags",
    not failRes.ok and failRes.rolledBack == true and
      hub.files.DeviceList.text == preFailText and
      hub.files.DeviceList.etag == '"old-etag"' and hub.files.DeviceList.hetag == "42" and
      #hub.messages == 0 and hub.published == 0,
    encodeJson(failRes))

  oldOneActionFixture()
  local concurrentText = '{"DevicesWithFeatures":[{"Device":{"Id-":999,"Name":"Concurrent"}}]}'
  hub.onCheckReady = function()
    hub.files.DeviceList.text = concurrentText
  end
  local staleRes = haFamily.oneAction.repair()
  check("#552 repair: concurrent DeviceList change mid-repair defers without overwriting",
    not staleRes.ok and staleRes.deferred == true and
      hub.files.DeviceList.text == concurrentText and
      #hub.saves == 0 and #hub.messages == 0 and hub.published == 0,
    encodeJson(staleRes))

  oldOneActionFixture()
  local preRejectText = hub.files.DeviceList.text
  hub.configNewResult = false
  local rejectRes = haFamily.oneAction.repair()
  check("#552 repair: engine reload rejection rolls back DeviceList and reloads old config",
    not rejectRes.ok and rejectRes.rolledBack == true and
      hub.files.DeviceList.text == preRejectText and
      hub.files.DeviceList.etag == '"old-etag"' and hub.files.DeviceList.hetag == "42" and
      #hub.messages == 2 and hub.published == 0,
    encodeJson(rejectRes))
  hub.configNewResult = true

  -- Stop the worker coroutine cleanly.
  plugin:exit()
  coroutine.resume(workerCo)
end

-- #784: a deleted device leaves its channel list (CD_<number>) on the hub, so
-- a new device must not get that number, nor one the hub can't check.
do
  local ENOENT, EIO, EMFILE = 2, 5, 24
  local lists, lookups, stuck, folder
  -- lists: number -> its text, or the error its file gives when opened.
  -- stuck: the error every lookup gives. folder: what lists the files' names.
  local function freshHub(left)
    resetHub(seedState())
    lists, lookups, stuck, folder = left or {}, 0, nil, nil
    hub.openList = function(path)
      lookups = lookups + 1
      if lookups > 1000 then error("still looking for a number") end
      local list = stuck or lists[path:match("CD_(%d+)%.json$")] or ENOENT
      if type(list) == "number" then return nil, path .. ": error " .. list, list end
      return { read = function() return list end, close = noop }
    end
  end
  package.loaded["lfs"] = { dir = function(path)
    if not folder then error("cannot open " .. path .. ": Too many open files") end
    local i = 0
    return function() i = i + 1 return folder[i] end
  end }
  local function send(op, set)
    requestCounter = requestCounter + 1
    return processRequest(encodeJson({ id = "r" .. requestCounter, op = op, set = set }))
  end
  local function newest()
    local list = stored("DeviceList").DevicesWithFeatures
    return list[#list]
  end
  local families = {
    { "Home Assistant", "CommitHaDevices", { webhook = WEBHOOK, devices = { lamp() } } },
    { "network", "CommitWolDevices", { devices = { { entity = "wol1a2b3c4d", name = "PC", mac = "aa:bb:cc:11:22:33" } } } },
    { "Bluetooth", "CommitBtDevices", { devices = { { entity = "bt_1730000000_42", name = "Box",
      commands = { { name = "Home", value = "tvhome" } } } } } },
  }
  for _, family in ipairs(families) do
    local label, op, set = family[1], family[2], family[3]
    freshHub()
    local r = send(op, set)
    local free = r.ok and tonumber(r.devices[1].deviceId)
    check(label .. ": with no list left behind the number is the next one, after the protocol's",
      free == 39000007 and newest().Commands[1]["Id-"] == 39000008, encodeJson(r))

    freshHub({ ["39000007"] = "a deleted box's list", ["39000008"] = "another's" })
    r = send(op, set)
    local entry = newest()
    check(label .. ": a new device passes over numbers whose list is still there",
      r.ok and r.devices[1].deviceId == "39000009" and entry.Device["Id-"] == 39000009 and
        entry.Device.ContentProfileKey == 39000009 and entry.Commands[1]["Id-"] == 39000010, encodeJson(r))
    check(label .. ": the lists stay, and nothing is written but the device's own records",
      lists["39000007"] == "a deleted box's list" and lists["39000008"] == "another's" and
        table.concat(hub.saves, ","):find("CD_", 1, true) == nil, table.concat(hub.saves, ","))

    freshHub({ ["39000007"] = EIO })
    folder = { ".", "..", "DeviceList.json", "CD_39000007.json" }
    r = send(op, set)
    check(label .. ": a list that is there but won't open keeps its number too",
      r.ok and r.devices[1].deviceId == "39000008", encodeJson(r))

    freshHub()
    stuck, folder = EMFILE, { ".", "..", "DeviceList.json" }
    r = send(op, set)
    check(label .. ": when no file opens, a number with no list in the folder is still the next one",
      r.ok and r.devices[1].deviceId == "39000007" and lookups == 1, encodeJson(r))

    freshHub()
    stuck = EMFILE
    local before = hub.files.DeviceList.text
    r = send(op, set)
    check(label .. ": while the hub can't check any number the device isn't added",
      r.ok == false and type(r.error) == "string" and #hub.saves == 0 and #hub.messages == 0 and
        hub.published == 0 and hub.files.DeviceList.text == before and lookups < 10, encodeJson(r))
    stuck = nil
    r = send(op, set)
    check(label .. ": and it is once the hub can", r.ok and r.devices[1].deviceId == "39000007", encodeJson(r))
  end

  -- A device the hub already has keeps its number, whatever the lookup says.
  freshHub()
  local first = commit({ webhook = WEBHOOK, devices = { lamp() } })
  stuck, lookups = EMFILE, 0
  local kept = commit({ webhook = WEBHOOK, devices = { lamp({ name = "Kitchen lamp" }) } })
  check("an existing device is updated under its number, with no lookup",
    kept.ok and kept.updated[1] == "Kitchen lamp" and
      kept.devices[1].deviceId == first.devices[1].deviceId and lookups == 0, encodeJson(kept))
  package.loaded["lfs"] = nil
end

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
