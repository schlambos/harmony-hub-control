-- LuaJIT tests for the per-device IR output (Device.ControlPort) handled by
-- CommitDeviceSettings in payload/activity/codexactivity.lua.
--
-- Harness copied from codexactivity-switch2-devices-test.lua.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-ir-output-test.lua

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
        Device = { ["Id-"] = 39000010, Name = "TV", Transport = 1, ControlPort = 1 },
        Commands = {
          { Name = "PowerOn", ["Id-"] = 39000011, TransportType = 1 },
          { Name = "PowerOff", ["Id-"] = 39000012, TransportType = 1 }
        },
        DeviceFeatures = {}
      },
      {
        Device = { ["Id-"] = 39000020, Name = "Light", Transport = 64, ControlPort = 7 },
        Commands = {{ Name = "PowerOn", ["Id-"] = 39000021, TransportType = 64 }},
        DeviceFeatures = {}
      },
      {
        Device = { ["Id-"] = 39000030, Name = "Old Amp", ControlPort = 1 },
        Commands = {{ Name = "PowerOn", ["Id-"] = 39000031, TransportType = 1 }},
        DeviceFeatures = {}
      },
      -- Transport is a bitmask: a stock Sony TV is 65, IP with an IR fallback.
      {
        Device = { ["Id-"] = 39000040, Name = "Sony TV", Transport = 65, ControlPort = 7 },
        Commands = {{ Name = "PowerOn", ["Id-"] = 39000041, TransportType = 1 }},
        DeviceFeatures = {}
      },
      {
        Device = { ["Id-"] = 39000050, Name = "Shield", Transport = 32, ControlPort = 7 },
        Commands = {{ Name = "Home", ["Id-"] = 39000051, TransportType = 32 }},
        DeviceFeatures = {}
      },
      {
        Device = { ["Id-"] = 39000060, Name = "Console", Transport = 33, ControlPort = 7 },
        Commands = {{ Name = "PowerOn", ["Id-"] = 39000061, TransportType = 1 }},
        DeviceFeatures = {}
      },
      -- Neither a fraction nor text is a bitmask; the web app reads them the same way.
      {
        Device = { ["Id-"] = 39000070, Name = "Fraction", Transport = 65.5, ControlPort = 7 },
        Commands = {{ Name = "PowerOn", ["Id-"] = 39000071, TransportType = 1 }},
        DeviceFeatures = {}
      },
      {
        Device = { ["Id-"] = 39000080, Name = "Text", Transport = "65", ControlPort = 7 },
        Commands = {{ Name = "PowerOn", ["Id-"] = 39000081, TransportType = 1 }},
        DeviceFeatures = {}
      },
      -- #324: a Roku over TCP/IP, its commands sent over the network.
      {
        Device = { ["Id-"] = 39000090, Name = "Roku 4", Manufacturer = "Roku", Transport = 64, ControlPort = 7 },
        Commands = {
          { Name = "Home", ["Id-"] = 39000091, TransportType = 64, ProtocolId = 77,
            Parameters = {{ Key = "{c}", Value = "Home" }} },
          { Name = "Select", ["Id-"] = 39000092, TransportType = 64, ProtocolId = 77,
            Parameters = {{ Key = "{c}", Value = "Select" }} }
        },
        DeviceFeatures = {}
      }
    }
  })
  setResource("ProtocolList", { Protocols = {} })
  setResource("ActivityList", { Activities = {} })
  setResource("FunctionList", { FunctionMaps = {} })
  setResource("MapList", { ButtonMaps = {} })
end

local check, stats = H.newFailFastReporter(" - ")

local n = 0
local function commit(deviceId, irOutput, on)
  n = n + 1
  return processRequest(encodeJson({
    id = "ir-" .. n,
    op = "CommitDeviceSettings",
    deviceId = deviceId,
    settings = {
      interKeyDelayMs = 100,
      interDeviceDelayMs = 500,
      repeats = 0,
      irOutput = irOutput,
      power = {
        type = on and "discrete" or "none",
        on = on or NULL, off = on and "PowerOff" or NULL, toggle = NULL,
        delayMs = 1000, alwaysOn = false, onBetweenActivities = false
      }
    }
  }))
end

local function controlPort(index)
  return getResource("DeviceList").DevicesWithFeatures[index].Device.ControlPort
end

resetStore()

for _, port in ipairs({7, 0, 2, 4, 1}) do
  local res = commit(39000010, port, "PowerOn")
  check("accepts irOutput " .. port, res.ok == true, res.error)
  check("writes ControlPort " .. port, controlPort(1) == port, controlPort(1))
end

local keep = commit(39000010, nil, "PowerOn")
check("absent irOutput succeeds", keep.ok == true, keep.error)
check("absent irOutput keeps ControlPort", controlPort(1) == 1, controlPort(1))

for _, bad in ipairs({3, 5, 8, -1, 1.5}) do
  local res = commit(39000010, bad, "PowerOn")
  check("rejects irOutput " .. bad, res.ok == false)
end
check("rejections leave ControlPort", controlPort(1) == 1, controlPort(1))

local bt = commit(39000020, 2, nil)
check("rejects irOutput on a non-IR device", bt.ok == false)
check("non-IR ControlPort untouched", controlPort(2) == 7, controlPort(2))

local noTransport = commit(39000030, 4, nil)
check("missing Transport counts as IR", noTransport.ok == true, noTransport.error)
check("missing Transport writes ControlPort", controlPort(3) == 4, controlPort(3))

local sony = commit(39000040, 2, nil)
check("a device with the IR bit (Sony's 65) takes an output", sony.ok == true, sony.error)
check("65 writes ControlPort", controlPort(4) == 2, controlPort(4))

local shield = commit(39000050, 2, nil)
check("rejects irOutput on a Bluetooth-only device (32)", shield.ok == false)
check("32 ControlPort untouched", controlPort(5) == 7, controlPort(5))

local console = commit(39000060, 1, nil)
check("Bluetooth with the IR bit (33) takes an output", console.ok == true, console.error)
check("33 writes ControlPort", controlPort(6) == 1, controlPort(6))

for index, id in pairs({ [7] = 39000070, [8] = 39000080 }) do
  local res = commit(id, 2, nil)
  check("rejects irOutput on Transport " .. tostring(getResource("DeviceList").DevicesWithFeatures[index].Device.Transport), res.ok == false)
  check("ControlPort untouched " .. index, controlPort(index) == 7, controlPort(index))
end

-- #324: saving a network device's settings keeps it a network device, and a
-- reload reads back the same Transport and the same network commands.
do
  local before = getResource("DeviceList").DevicesWithFeatures[9]
  local res = commit(39000090, nil, nil)
  check("a Roku's settings save", res.ok == true, res.error)
  local after = getResource("DeviceList").DevicesWithFeatures[9]
  check("the Roku keeps Transport 64 through save and reload", after.Device.Transport == 64, after.Device.Transport)
  check("the Roku keeps its commands", #after.Commands == #before.Commands, #after.Commands)
  for i, command in ipairs(before.Commands) do
    check("command " .. command.Name .. " keeps TransportType 64",
      after.Commands[i].TransportType == 64, after.Commands[i].TransportType)
    check("command " .. command.Name .. " keeps its network parameters",
      encodeJson(after.Commands[i].Parameters) == encodeJson(command.Parameters) and
      after.Commands[i].ProtocolId == command.ProtocolId, encodeJson(after.Commands[i]))
  end
  local rejected = commit(39000090, 2, nil)
  check("a Roku without the IR bit still takes no IR output", rejected.ok == false)
  check("the refused save leaves it a network device",
    getResource("DeviceList").DevicesWithFeatures[9].Device.Transport == 64)
end

print(string.format("PASS codexactivity-ir-output-test (%d checks)", stats.passed))
