-- LuaJIT tests for the Nintendo Switch 2 wake device writer
-- (CommitSwitch2Devices) in payload/activity/codexactivity.lua.
--
-- Mirrors codexactivity-androidtv-devices-test.lua: stubs hub modules,
-- reaches processRequest through discover()'s upvalues, verifies device/protocol
-- structure, strict MAC/PID validation, Touch screen generation, in-place edit,
-- wake-only CommitDeviceSettings, and isolation from HA/Android TV families.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-switch2-devices-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

package.path = scriptDir .. "lib/?.lua;" .. package.path
local H = require("engine_harness")
local NULL, encodeJson, decodeJson = H.NULL, H.encodeJson, H.decodeJson

local F = H.newActivityFixture({ store = true, assertProcessRequest = true })
local hub = F.hub
local plugin, processRequest = F.plugin, F.processRequest
local setResource, getResource = F.setResource, F.getResource

local function resetStore()
  F.resetStore()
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

local check, stats = H.newFailFastReporter(" — ")

local function call(req)
  return processRequest(encodeJson(req))
end

resetStore()

-- 1. Add a Switch 2 wake device
local res = call({
  id = "s2-1",
  op = "CommitSwitch2Devices",
  set = {
    devices = {
      {
        entity = "switch2a1b2c3d4",
        name = "Nintendo Switch 2",
        switch2Mac = "d8:6b:83:f0:42:fd",
        controllerMac = "bc-89-a6-1f-ca-5b",
        pid = "66 20"
      }
    }
  }
})
check("add succeeds", res.ok == true, res.error)
check("added list names Switch 2", res.added and res.added[1] == "Nintendo Switch 2")
local s2Id = res.devices[1].deviceId
check("assigned deviceId", tonumber(s2Id) ~= nil)

-- Verify DeviceList entry
local dl = getResource("DeviceList").DevicesWithFeatures
check("HA device untouched alongside Switch 2", #dl == 2)
local s2Entry = dl[2]
check("Transport = 64", s2Entry.Device.Transport == 64)
check("DeviceType = 23 GameConsole", s2Entry.Device.DeviceType == 23 and s2Entry.Device.DeviceTypeDisplayName == "GameConsole")
check("AutoDetectedDevice tag", s2Entry.Device.AutoDetectedDevice.Id == "melodious-switch2-" .. s2Id)
local tok = {}
for _, p in ipairs(s2Entry.Device.Tokens.Parameters) do tok[p.Key] = p.Value end
check("tokens normalized",
  tok["{d}"] == "switch2a1b2c3d4" and
  tok["{s2mac}"] == "D8:6B:83:F0:42:FD" and
  tok["{cmac}"] == "BC:89:A6:1F:CA:5B" and
  tok["{pid}"] == "6620")
check("single Wake command", #s2Entry.Commands == 1 and s2Entry.Commands[1].Name == "Wake")
local pf = s2Entry.DeviceFeatures[1]
check("PowerFeature discrete Wake on, empty off",
  pf.__type == "PowerFeature" and pf.PowerTypeId == 1 and
  pf.PowerOnActions[1].IRCommandName == "Wake" and #pf.PowerOffActions == 0)

-- Verify ProtocolList entry
local proto = getResource("ProtocolList").Protocols[1]
check("protocol name and local URL",
  proto.Name == "Melodious Switch 2 Wake" and
  proto.ControlSection.Url == "http://127.0.0.1:8080/api/switch2/cmd" and
  proto.ControlSection.Timeout == "6")
check("protocol body substitutes all 4 tokens",
  proto.ControlSection.Body == '{"device":"{d}","command":"{c}","switch2Mac":"{s2mac}","controllerMac":"{cmac}","pid":"{pid}"}')

-- Verify Touch device screen built with one-shot Wake button
local screen
for _, m in ipairs(getResource("MapList").ButtonMaps) do
  if m.ButtonMapIdentifier == "16417Device" .. s2Id then screen = m end
end
check("Touch device screen created", screen ~= nil and #screen.Buttons == 1)
check("Touch Wake button has one-shot self-long",
  screen.Buttons[1].TextOnRemote == "Wake" and
  screen.Buttons[1].ButtonLongPressAction ~= NULL and
  screen.Buttons[1].ButtonLongPressAction.CommandName == "Wake")

-- 2. In-place edit keeps DeviceId and updates PID/MAC
local editRes = call({
  id = "s2-2",
  op = "CommitSwitch2Devices",
  set = {
    devices = {
      {
        entity = "switch2a1b2c3d4",
        name = "Switch 2 Pro Wake",
        switch2Mac = "D86B83F042FD",
        controllerMac = "BC:89:A6:1F:CA:5B",
        pid = "6920"
      }
    }
  }
})
check("edit succeeds", editRes.ok == true, editRes.error)
check("edit preserves DeviceId", editRes.devices[1].deviceId == s2Id)
check("edit recorded in updated", editRes.updated[1] == "Switch 2 Pro Wake")

-- 3. Wake-only CommitDeviceSettings succeeds with empty off
local setRes = call({
  id = "s2-3",
  op = "CommitDeviceSettings",
  deviceId = s2Id,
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

-- 4. Validation rejections
local badMac = call({
  id = "s2-4",
  op = "CommitSwitch2Devices",
  set = {
    devices = {{
      entity = "switch2a1b2c3d4", name = "Bad",
      switch2Mac = "00:00:00:00:00:00", controllerMac = "BC:89:A6:1F:CA:5B", pid = "6620"
    }}
  }
})
check("rejects all-zero switch2Mac", badMac.ok == false)

local sameMac = call({
  id = "s2-5",
  op = "CommitSwitch2Devices",
  set = {
    devices = {{
      entity = "switch2a1b2c3d4", name = "Same",
      switch2Mac = "D8:6B:83:F0:42:FD", controllerMac = "D8:6B:83:F0:42:FD", pid = "6620"
    }}
  }
})
check("rejects identical switch2Mac and controllerMac", sameMac.ok == false)

local badPid = call({
  id = "s2-6",
  op = "CommitSwitch2Devices",
  set = {
    devices = {{
      entity = "switch2a1b2c3d4", name = "BadPid",
      switch2Mac = "D8:6B:83:F0:42:FD", controllerMac = "BC:89:A6:1F:CA:5B", pid = "66;id"
    }}
  }
})
check("rejects shell injection in PID", badPid.ok == false)

-- 5. Remove cleanly (and leaves HA device intact)
local remRes = call({
  id = "s2-7",
  op = "CommitSwitch2Devices",
  set = { devices = {} }
})
check("remove succeeds", remRes.ok == true, remRes.error)
check("HA device still present", #getResource("DeviceList").DevicesWithFeatures == 1)
check("Switch 2 protocol removed", #getResource("ProtocolList").Protocols == 0)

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

print(string.format("PASS codexactivity-switch2-devices-test (%d checks)", stats.passed))
