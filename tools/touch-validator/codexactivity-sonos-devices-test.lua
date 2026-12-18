-- LuaJIT regression test for the Sonos device writer (CommitSonosDevices).
-- Sonos has no power commands: Play, Stop and Favourites remain ordinary
-- commands, and an activity must not get Play/Stop as implicit power actions.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-sonos-devices-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
package.path = scriptDir .. "lib/?.lua;" .. package.path
local H = require("engine_harness")
local encodeJson = H.encodeJson

local F = H.newActivityFixture({ store = true, assertProcessRequest = true })
local processRequest = F.processRequest
local setResource, getResource = F.setResource, F.getResource
local check, stats = H.newFailFastReporter(" — ")

setResource("DeviceList", { DevicesWithFeatures = {} })
setResource("ProtocolList", { Protocols = {} })
setResource("ActivityList", { Activities = {} })
setResource("FunctionList", { FunctionMaps = {} })
setResource("MapList", { ButtonMaps = {} })

local function call(id, name, favourites)
  return processRequest(encodeJson({
    id = id,
    op = "CommitSonosDevices",
    set = { devices = {{
      entity = "sonos1a2b3c4d",
      name = name,
      favourites = favourites,
    }} },
  }))
end

local function sonosEntry()
  return getResource("DeviceList").DevicesWithFeatures[1]
end

local function powerFeature(entry)
  for _, feature in ipairs(entry.DeviceFeatures) do
    if feature.__type == "PowerFeature" then return feature end
  end
  return nil
end

local function hasCommand(entry, name)
  for _, command in ipairs(entry.Commands) do
    if command.Name == name then return true end
  end
  return false
end

local favourites = {{ name = "Favourite BBC Radio 2", id = "1" }}
local added = call("sonos-1", "Kitchen Sonos", favourites)
check("add succeeds", added.ok == true, added.error)
local entry = sonosEntry()
local power = powerFeature(entry)
check("Sonos has no activity power commands",
  power and power.PowerTypeId == 0 and
  #power.PowerOnActions == 0 and #power.PowerOffActions == 0 and #power.PowerToggleActions == 0)
check("Play, Stop and Favourites stay ordinary commands",
  hasCommand(entry, "Play") and hasCommand(entry, "Stop") and
  hasCommand(entry, "Favourite BBC Radio 2"))

-- Re-committing an existing speaker must clear any old power actions too,
-- while the Favourite-preserving writer keeps its dynamic commands.
power.PowerTypeId = 1
power.PowerOnActions = {{ IRCommandName = "Play" }}
power.PowerOffActions = {{ IRCommandName = "Stop" }}
setResource("DeviceList", { DevicesWithFeatures = { entry } })
local updated = call("sonos-2", "Kitchen Sonos")
check("re-commit succeeds", updated.ok == true, updated.error)
entry = sonosEntry()
power = powerFeature(entry)
check("re-commit keeps power empty",
  power and power.PowerTypeId == 0 and
  #power.PowerOnActions == 0 and #power.PowerOffActions == 0 and #power.PowerToggleActions == 0)
check("re-commit keeps the Favourite command", hasCommand(entry, "Favourite BBC Radio 2"))

print(string.format("PASS codexactivity-sonos-devices-test (%d checks)", stats.passed))
