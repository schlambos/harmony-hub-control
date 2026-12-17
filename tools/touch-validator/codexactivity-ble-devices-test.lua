-- LuaJIT tests for the Bluetooth LE device writer (CommitBleDevices,
-- HA_FAMILY.ble) in payload/activity/codexactivity.lua (W7).
--
-- Mirrors codexactivity-switch2-devices-test.lua: stubs hub modules,
-- reaches processRequest through discover()'s upvalues, verifies the
-- melodious-ble- device/protocol structure (Transport 64, codex_ble on
-- 127.0.0.1:8098), strict device-ID validation, Touch screen generation,
-- in-place edit, and isolation from the HA family. Bond key material is
-- never part of a device set (it lives in codex_ble's bonds.tsv).
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-ble-devices-test.lua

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
        hub.messages[#hub.messages + 1] = table.concat(args, ",")
        return hub.configNewResult
      end
      return true
    end,
  }
end
package.preload["json"] = function() return { null = NULL, encode = encodeJson, decode = decodeJson } end
package.preload["log"] = function()
  local logger = { notice = noop, error = noop, warning = noop, debug = noop, info = noop }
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

local passed = 0
local function check(name, cond, detail)
  if not cond then
    io.stderr:write("FAIL: " .. name .. (detail and (" — " .. tostring(detail)) or "") .. "\n")
    os.exit(1)
  end
  passed = passed + 1
end

local function call(req)
  return processRequest(encodeJson(req))
end

resetStore()

-- 1. Add a BLE HOGP remote device
local res = call({
  id = "ble-1",
  op = "CommitBleDevices",
  set = {
    devices = {
      {
        entity = "bleaabbccddeeff",
        name = "Living Room BLE Remote"
      }
    }
  }
})
check("add succeeds", res.ok == true, res.error)
check("added list names the device", res.added and res.added[1] == "Living Room BLE Remote")
local bleId = res.devices[1].deviceId
check("assigned deviceId", tonumber(bleId) ~= nil)

-- Verify DeviceList entry
local dl = getResource("DeviceList").DevicesWithFeatures
check("HA device untouched alongside BLE", #dl == 2)
local bleEntry = dl[2]
check("Transport = 64", bleEntry.Device.Transport == 64)
check("DeviceType = 44 Home Appliance", bleEntry.Device.DeviceType == 44 and bleEntry.Device.DeviceTypeDisplayName == "Home Appliance")
check("AutoDetectedDevice tag", bleEntry.Device.AutoDetectedDevice.Id == "melodious-ble-" .. bleId)
local tok = {}
for _, p in ipairs(bleEntry.Device.Tokens.Parameters) do tok[p.Key] = p.Value end
check("device token is the BLE id", tok["{d}"] == "bleaabbccddeeff")
local cmdNames = {}
for _, c in ipairs(bleEntry.Commands) do cmdNames[c.Name] = true end
check("HOGP command set present",
  cmdNames["Select"] and cmdNames["DirectionUp"] and cmdNames["VolumeUp"] and
  cmdNames["PlayPause"] and cmdNames["Number9"] and cmdNames["PowerOn"])
local pf = bleEntry.DeviceFeatures[1]
check("PowerFeature discrete PowerOn/PowerOff",
  pf.__type == "PowerFeature" and pf.PowerTypeId == 1 and
  pf.PowerOnActions[1].IRCommandName == "PowerOn")

-- Verify ProtocolList entry: straight at codex_ble, no bond material
local proto = getResource("ProtocolList").Protocols[1]
check("protocol name and codex_ble URL",
  proto.Name == "Melodious Bluetooth LE" and
  proto.ControlSection.Url == "http://127.0.0.1:8098/cmd")
check("protocol body is device+command only",
  proto.ControlSection.Body == '{"device":"{d}","command":"{c}"}')

-- Verify Touch device screen built
local screen
for _, m in ipairs(getResource("MapList").ButtonMaps) do
  if m.ButtonMapIdentifier == "16417Device" .. bleId then screen = m end
end
check("Touch device screen created", screen ~= nil and #screen.Buttons > 0)

-- 2. In-place edit keeps DeviceId
local editRes = call({
  id = "ble-2",
  op = "CommitBleDevices",
  set = {
    devices = {
      {
        entity = "bleaabbccddeeff",
        name = "BLE Remote Renamed"
      }
    }
  }
})
check("edit succeeds", editRes.ok == true, editRes.error)
check("edit preserves DeviceId", editRes.devices[1].deviceId == bleId)
check("edit recorded in updated", editRes.updated[1] == "BLE Remote Renamed")

-- 3. Validation rejections: the id must be ble + lowercase hex
local badId = call({
  id = "ble-3",
  op = "CommitBleDevices",
  set = {
    devices = {{
      entity = "AA:BB:CC:DD:EE:FF", name = "Bad"
    }}
  }
})
check("rejects a MAC as the device id", badId.ok == false)

local badId2 = call({
  id = "ble-4",
  op = "CommitBleDevices",
  set = {
    devices = {{
      entity = "bleXYZ", name = "Bad"
    }}
  }
})
check("rejects non-hex id suffix", badId2.ok == false)

-- 4. Remove cleanly (and leaves HA device intact)
local remRes = call({
  id = "ble-5",
  op = "CommitBleDevices",
  set = { devices = {} }
})
check("remove succeeds", remRes.ok == true, remRes.error)
check("HA device still present", #getResource("DeviceList").DevicesWithFeatures == 1)
check("BLE protocol removed", #getResource("ProtocolList").Protocols == 0)

-- The generic LAN family uses the same transaction, with opaque command and
-- configuration IDs instead of a URL or LAN address from the descriptor.
do
  local dimmer = {
    entity = "dev1", typeId = "dimmer", name = "Kitchen Dimmer", revision = "rev1",
    commands = {
      {name = "Toggle light", value = "toggle", mode = "once"},
      {name = "Dim Up", value = "raise", mode = "repeatStep"}
    },
    inputs = {}, power = {mode = "toggle", toggle = "Toggle light"}
  }
  local function save(id, device)
    return call({id = id, op = "CommitPluginDevices",
      set = {pluginId = "example.dimmer", devices = {device}}})
  end
  local projection = save("plugin-1", dimmer)
  check("plugin projection succeeds", projection.ok == true, projection.error)
  local deviceId = projection.devices[1].deviceId
  local entry = getResource("DeviceList").DevicesWithFeatures[2]
  check("plugin owns its stable tag and transport", entry.Device.Transport == 64 and
    entry.Device.AutoDetectedDevice.Id == "melodious-plugin-example.dimmer:" .. deviceId)
  check("plugin command has an opaque token, raw null, and one-shot mode",
    entry.Commands[1].Parameters[1].Value == "toggle" and entry.Commands[1].Raw == NULL and
    entry.Commands[1].Parameters[2].Value == "once")
  local protocol = getResource("ProtocolList").Protocols[1]
  check("plugin target is only the loopback ingress with a revision",
    protocol.ControlSection.Url == "http://127.0.0.1:8097/cmd" and
    protocol.ControlSection.Body:find('"{pluginRevision}"', 1, true))
  local other = decodeJson(encodeJson(dimmer))
  other.entity, other.name = "dev2", "Den Dimmer"
  check("add another instance", save("plugin-2", other).ok == true)
  dimmer.revision = "rev2"
  check("duplicate create cannot overwrite existing instance", save("plugin-3", dimmer).ok == false)
  dimmer.expectedRevision = "rev1"
  dimmer.commands[1].name = "Toggle renamed"
  dimmer.power.toggle = "Toggle renamed"
  check("settings edit preserves symbolic command identity", save("plugin-4", dimmer).ok == true)
  local all = getResource("DeviceList").DevicesWithFeatures
  local seen
  for _, current in ipairs(all) do
    if tostring(current.Device["Id-"]) == tostring(deviceId) then seen = current end
  end
  check("settings edit keeps other devices and old command labels",
    #all == 3 and seen and seen.Commands[1]["Id-"] == entry.Commands[1]["Id-"] and
    seen.Commands[1].Name == "Toggle light")
  check("stale settings cannot overwrite an edit", save("plugin-5", dimmer).ok == false)
end

-- Row-backed plugin commands keep identity in the stable slot, not the row
-- position or label. References in every engine resource follow a rename.
do
  resetStore()
  local spec = {
    entity = "row1", typeId = "rowfixture", name = "Row Device", revision = "r1",
    commands = {
      {name = "Power On", value = "poweron", mode = "once"},
      {name = "Power Off", value = "poweroff", mode = "once"},
      {name = "Alpha", value = "cmd1", mode = "once", rowCommand = true},
      {name = "Beta", value = "cmd2", mode = "once", rowCommand = true}
    },
    inputs = {}, power = {mode = "discrete", on = "Power On", off = "Power Off"}
  }
  local function save(id, device)
    return call({id = id, op = "CommitPluginDevices",
      set = {pluginId = "example.rowcommands", devices = {device}}})
  end
  local created = save("row-1", spec)
  check("row fixture projection succeeds", created.ok == true, created.error)
  local deviceId = created.devices[1].deviceId
  local function entry()
    for _, item in ipairs(getResource("DeviceList").DevicesWithFeatures) do
      local detected = item.Device.AutoDetectedDevice and item.Device.AutoDetectedDevice.Id
      if detected == "melodious-plugin-example.rowcommands:" .. deviceId then return item end
    end
  end
  local function command(value)
    for _, item in ipairs(entry().Commands) do
      for _, param in ipairs(item.Parameters or {}) do
        if param.Key == "{c}" and param.Value == value then return item end
      end
    end
  end
  local ids = {}
  for _, value in ipairs({"poweron", "poweroff", "cmd1", "cmd2"}) do
    ids[value] = command(value) and command(value)["Id-"]
  end
  check("unused slots are absent", command("cmd3") == nil and #entry().Commands == 4)
  local function screen()
    for _, map in ipairs(getResource("MapList").ButtonMaps) do
      if map.ButtonMapIdentifier == "16417Device" .. deviceId then return map end
    end
  end
  local function screenButton(name)
    for _, button in ipairs(screen().Buttons or {}) do
      local action = button.ButtonAction
      if action and action.CommandName == name then return button end
    end
  end
  local oldScreenButton = screenButton("Alpha")
  check("row command has a device-screen button", oldScreenButton ~= nil)
  local oldButtonId = oldScreenButton and oldScreenButton.ButtonId

  local activities = getResource("ActivityList")
  activities.Activities[1].Roles[#activities.Activities[1].Roles + 1] = {
    ["DeviceId-"] = tonumber(deviceId), __type = "VolumeActivityRole", CommandName = "Alpha"
  }
  hub.files.ActivityList.text = encodeJson(activities)
  local maps = getResource("MapList")
  local activityMap = maps.ButtonMaps[1]
  activityMap.Buttons[#activityMap.Buttons + 1] = {
    __type = "SoftRemoteButton", ButtonId = 777001, MenuItem = {IndexInMenu = 0},
    ButtonAction = {__type = "ButtonCommandAction", ["DeviceId-"] = tonumber(deviceId), CommandName = "Alpha"}
  }
  activityMap.Sequences = {{SequenceId = 77, Actions = {
    {__type = "ButtonCommandAction", ["DeviceId-"] = tonumber(deviceId), CommandName = "Alpha"},
    {__type = "ButtonCommandAction", ["DeviceId-"] = tonumber(deviceId), CommandName = "Beta"}
  }}}
  hub.files.MapList.text = encodeJson(maps)
  local functions = getResource("FunctionList")
  functions.FunctionMaps[1].FunctionGroups[#functions.FunctionMaps[1].FunctionGroups + 1] = {
    Functions = {{__type = "ButtonCommandAction", ["DeviceId-"] = tonumber(deviceId), CommandName = "Alpha"}}
  }
  hub.files.FunctionList.text = encodeJson(functions)

  local edit = decodeJson(encodeJson(spec))
  edit.revision, edit.expectedRevision = "r2", "r1"
  edit.commands[3].name = "Alpha Renamed"
  edit.commands[#edit.commands + 1] = {name = "Gamma", value = "cmd3", mode = "once", rowCommand = true}
  local renamed = save("row-2", edit)
  check("rename and add succeed", renamed.ok == true, renamed.error)
  check("rename keeps slot and numeric command ID", command("cmd1").Name == "Alpha Renamed" and
    command("cmd1")["Id-"] == ids.cmd1 and command("cmd1").Parameters[1].Value == "cmd1")
  check("adding a row adds only its slot", command("cmd3") ~= nil and command("cmd2")["Id-"] == ids.cmd2 and
    #entry().Commands == 5)
  activities = getResource("ActivityList")
  check("activity reference follows the rename",
    activities.Activities[1].Roles[#activities.Activities[1].Roles].CommandName == "Alpha Renamed")
  maps = getResource("MapList")
  check("button reference follows the rename",
    maps.ButtonMaps[1].Buttons[#maps.ButtonMaps[1].Buttons].ButtonAction.CommandName == "Alpha Renamed")
  check("sequence references follow the rename independently",
    maps.ButtonMaps[1].Sequences[1].Actions[1].CommandName == "Alpha Renamed" and
    maps.ButtonMaps[1].Sequences[1].Actions[2].CommandName == "Beta")
  functions = getResource("FunctionList")
  local groups = functions.FunctionMaps[1].FunctionGroups
  check("function reference follows the rename",
    groups[#groups].Functions[1].CommandName == "Alpha Renamed")
  local renamedScreenButton = screenButton("Alpha Renamed")
  check("device-screen button keeps its ID and follows the rename",
    renamedScreenButton ~= nil and renamedScreenButton.ButtonId == oldButtonId)
  local saves = table.concat(hub.saves, ",")
  check("all changed reference resources are saved", saves:find("ActivityList", 1, true) and
    saves:find("FunctionList", 1, true) and saves:find("MapList", 1, true))

  local removed = decodeJson(encodeJson(edit))
  removed.revision, removed.expectedRevision = "r3", "r2"
  table.remove(removed.commands, 5)
  local removal = save("row-3", removed)
  check("removing an unused row removes its command", removal.ok == true and command("cmd3") == nil and
    #entry().Commands == 4, removal.error)
  check("removal does not renumber existing slots", command("cmd1")["Id-"] == ids.cmd1 and
    command("cmd2")["Id-"] == ids.cmd2)

  local refusedEdit = decodeJson(encodeJson(removed))
  refusedEdit.revision, refusedEdit.expectedRevision = "r4", "r3"
  table.remove(refusedEdit.commands, 4)
  local refused = save("row-4", refusedEdit)
  check("a referenced row cannot be removed or redirected", refused.ok == false and
    refused.error:find("Beta", 1, true) and command("cmd2") ~= nil, refused.error)

  local reordered = decodeJson(encodeJson(removed))
  reordered.revision, reordered.expectedRevision = "r4", "r3"
  reordered.commands[3], reordered.commands[4] = reordered.commands[4], reordered.commands[3]
  local reorderedResult = save("row-5", reordered)
  check("reordering rows preserves command identity and references", reorderedResult.ok == true and
    command("cmd1")["Id-"] == ids.cmd1 and command("cmd2")["Id-"] == ids.cmd2 and
    entry().Commands[3].Parameters[1].Value == "cmd2" and
    entry().Commands[4].Parameters[1].Value == "cmd1" and
    screenButton("Alpha Renamed") ~= nil, reorderedResult.error)

  local bad = decodeJson(encodeJson(reordered))
  bad.revision, bad.expectedRevision = "r5", "r4"
  bad.commands[3].name = "Bad!"
  check("writer rejects a bad row label", save("row-6", bad).ok == false)
  bad = decodeJson(encodeJson(reordered))
  bad.revision, bad.expectedRevision = "r5", "r4"
  bad.commands[3].name = string.rep("a", 49)
  check("writer rejects a long row label", save("row-7", bad).ok == false)
  bad = decodeJson(encodeJson(reordered))
  bad.revision, bad.expectedRevision = "r5", "r4"
  bad.commands[4].name = "beta"
  check("writer rejects a duplicate row label", save("row-8", bad).ok == false)
end

print(string.format("PASS codexactivity-ble-devices-test (%d checks)", passed))
