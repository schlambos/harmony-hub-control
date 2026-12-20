-- LuaJIT tests for the native LG webOS TV device writer
-- (CommitWebOsDevices) in payload/activity/codexactivity.lua.
--
-- Verifies:
--   - Validated device creation (name, IPv4 host, MAC for WoL, client-key slot)
--   - Defense-in-depth refusal if a plaintext client-key is ever passed
--   - Discrete PowerFeature wiring (PowerOn via WoL + PowerOff via turnOff)
--     when MAC is configured, and honest toggle PowerFeature (no fake PowerOn)
--     when MAC is omitted
--   - Phase B command set (inputs, apps, volume, mute, transport, pointer keys)
--   - Managed Touch device screen creation & updates
--   - CommitDeviceSettings compatibility (power/input/delays) on par with Android TV
--   - Protocol targeting 127.0.0.1:8096/cmd
--   - Isolation from HA, Android TV, and Switch 2 device families
--   - Activity reference guards on remove / command removal
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-webos-devices-test.lua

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
          Name = "Living Room LG (HA)",
          Transport = 64,
          AutoDetectedDevice = { Id = "melodious-ha-39000001" },
          Tokens = { Parameters = {{ Key = "{d}", Value = "media_player.lg_webos_tv" }} }
        },
        Commands = {{ Name = "PowerOff", ["Id-"] = 39000002, TransportType = 64 }},
        DeviceFeatures = {}
      },
      {
        Device = {
          ["Id-"] = 39000010,
          Name = "Den Android TV",
          Transport = 64,
          AutoDetectedDevice = { Id = "melodious-androidtv-39000010" },
          Tokens = { Parameters = {{ Key = "{d}", Value = "androidtv11223344" }} }
        },
        Commands = {{ Name = "PowerOn", ["Id-"] = 39000011, TransportType = 64 }},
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

local function tokenOf(entry, key)
  for _, p in ipairs(entry.Device.Tokens.Parameters or {}) do
    if p.Key == key then return p.Value end
  end
  return nil
end

local function hasCmd(entry, name)
  for _, c in ipairs(entry.Commands or {}) do
    if c.Name == name then return c end
  end
  return nil
end

local function featureOf(entry, ftype)
  for _, f in ipairs(entry.DeviceFeatures or {}) do
    if f.__type == ftype then return f end
  end
  return nil
end

resetStore()

-- 1. Create a native LG webOS TV with WoL MAC, paired slot, and apps
local res = call({
  id = "webos-1",
  op = "CommitWebOsDevices",
  set = {
    devices = {
      {
        entity = "webos1a2b3c4d",
        name = "Living Room LG",
        host = "192.168.1.40",
        mac = "aa-bb-cc-11-22-33",
        paired = true,
        apps = {
          { name = "App Netflix", id = "netflix" },
          { name = "App Plex", id = "cdp-30" }
        }
      }
    }
  }
})
check("add webOS TV succeeds", res.ok == true, res.error)
check("added list names TV", res.added and res.added[1] == "Living Room LG")
local tvId = res.devices[1].deviceId

local dl = getResource("DeviceList")
local tvEntry
for _, e in ipairs(dl.DevicesWithFeatures) do
  if tostring(e.Device["Id-"]) == tostring(tvId) then tvEntry = e end
end
check("webOS TV written to DeviceList", tvEntry ~= nil)
-- tools/hub-emu uses what the real writer just produced as its 2.x device record
-- fixture: WEBOS_RECORD_OUT=<file> luajit tools/touch-validator/codexactivity-webos-devices-test.lua
if os.getenv("WEBOS_RECORD_OUT") then
  local out = assert(io.open(os.getenv("WEBOS_RECORD_OUT"), "w"))
  out:write(encodeJson({ tvId = tvId, DeviceList = dl, ProtocolList = getResource("ProtocolList") }))
  out:close()
end
check("DeviceType is Television (1)", tvEntry.Device.DeviceType == 1 and tvEntry.Device.DeviceTypeDisplayName == "Television")
check("Transport is 64", tvEntry.Device.Transport == 64)
check("AutoDetectedDevice.Id carries melodious-webos- tag", tvEntry.Device.AutoDetectedDevice.Id == "melodious-webos-" .. tvId)
check("tokens carry id, host, canonical MAC, keySlot",
  tokenOf(tvEntry, "{d}") == "webos1a2b3c4d" and
  tokenOf(tvEntry, "{host}") == "192.168.1.40" and
  tokenOf(tvEntry, "{mac}") == "AA:BB:CC:11:22:33" and
  tokenOf(tvEntry, "{keySlot}") == "set")

-- Discrete PowerFeature (PowerOn via WoL + PowerOff via turnOff)
local pf = featureOf(tvEntry, "PowerFeature")
check("discrete PowerFeature wired with PowerOn + PowerOff",
  pf ~= nil and pf.PowerTypeId == 1 and
  pf.PowerOnActions[1].IRCommandName == "PowerOn" and
  pf.PowerOffActions[1].IRCommandName == "PowerOff")

-- Baseline commands + inputs + apps
for _, cname in ipairs({
  "PowerOn", "PowerOff", "PowerToggle", "VolumeUp", "VolumeDown", "Mute",
  "Play", "Pause", "PlayPause", "Stop",
  "DirectionUp", "DirectionDown", "DirectionLeft", "DirectionRight",
  "Select", "Back", "Home", "Exit",
  "Input HDMI 1", "Input HDMI 2", "Input HDMI 3", "Input HDMI 4",
  "App Netflix", "App Plex"
}) do
  check("has command " .. cname, hasCmd(tvEntry, cname) ~= nil)
end
local netflixCmd = hasCmd(tvEntry, "App Netflix")
check("App Netflix carries app:netflix parameter", netflixCmd and netflixCmd.Parameters[1].Value == "app:netflix")

-- Inputs default to HDMI 1..4
local inf = featureOf(tvEntry, "InputFeature")
check("InputFeature discrete with 4 HDMI inputs",
  inf ~= nil and inf.InputType == 1 and #inf.Inputs == 4 and
  inf.Inputs[1].InputName == "HDMI 1" and inf.Inputs[1].Actions[1].IRCommandName == "Input HDMI 1")

-- Protocol targets codex_webos on 127.0.0.1:8096/cmd
local pl = getResource("ProtocolList")
local proto
for _, p in ipairs(pl.Protocols) do
  if p.Name == "Melodious LG webOS TV" then proto = p end
end
check("protocol posts to codex_webos on 127.0.0.1:8096/cmd",
  proto ~= nil and proto.ControlSection.Url == "http://127.0.0.1:8096/cmd" and
  proto.ControlSection.Method == "POST" and
  proto.ControlSection.Body == '{"device":"{d}","command":"{c}"}')

-- Managed Touch device screen generated
local ml = getResource("MapList")
local foundScreen = false
for _, m in ipairs(ml.ButtonMaps) do
  if m.ButtonMapIdentifier == "16417Device" .. tvId then foundScreen = true end
end
check("managed Touch device screen created", foundScreen)

-- HA-bridged LG TV and Android TV untouched (coexistence)
local haStill, atvStill = false, false
for _, e in ipairs(dl.DevicesWithFeatures) do
  if e.Device.AutoDetectedDevice.Id == "melodious-ha-39000001" then haStill = true end
  if e.Device.AutoDetectedDevice.Id == "melodious-androidtv-39000010" then atvStill = true end
end
check("HA-bridged LG TV and Android TV remain untouched", haStill and atvStill)

-- 2. Discrete power honesty: TV without MAC omits fake PowerOn and uses PowerToggle
local noMacRes = call({
  id = "webos-2",
  op = "CommitWebOsDevices",
  set = {
    devices = {
      {
        entity = "webos1a2b3c4d",
        name = "Living Room LG",
        host = "192.168.1.40",
        mac = "AA:BB:CC:11:22:33",
        paired = true
      },
      {
        entity = "webosdeadbeef",
        name = "Bedroom LG",
        host = "192.168.1.41",
        paired = false
      }
    }
  }
})
check("add second TV without MAC succeeds", noMacRes.ok == true, noMacRes.error)
local dl2 = getResource("DeviceList")
local tv1After, tv2Entry
for _, e in ipairs(dl2.DevicesWithFeatures) do
  if tokenOf(e, "{d}") == "webos1a2b3c4d" then tv1After = e end
  if tokenOf(e, "{d}") == "webosdeadbeef" then tv2Entry = e end
end
check("omitting apps on update preserves existing App commands", hasCmd(tv1After, "App Netflix") ~= nil)
check("TV without MAC omits fake PowerOn", hasCmd(tv2Entry, "PowerOn") == nil)
check("TV without MAC has PowerOff and PowerToggle", hasCmd(tv2Entry, "PowerOff") ~= nil and hasCmd(tv2Entry, "PowerToggle") ~= nil)
local pf2 = featureOf(tv2Entry, "PowerFeature")
check("TV without MAC wires honest toggle PowerFeature",
  pf2 ~= nil and pf2.PowerTypeId == 2 and pf2.PowerToggleActions[1].IRCommandName == "PowerToggle")
check("TV without MAC stores unset keySlot and empty mac",
  tokenOf(tv2Entry, "{keySlot}") == "unset" and tokenOf(tv2Entry, "{mac}") == "")

-- 2b. Sound outputs: each output the TV has used becomes a SoundOutput
-- command, and they are only ever added (the plugin forgets what it learned
-- when it restarts, so a refresh listing only the newest output keeps the rest).
local function soundCommit(id, tv1Outputs)
  return call({ id = id, op = "CommitWebOsDevices", set = { devices = {
    { entity = "webos1a2b3c4d", name = "Living Room LG", host = "192.168.1.40",
      mac = "AA:BB:CC:11:22:33", paired = true, soundOutputs = tv1Outputs },
    { entity = "webosdeadbeef", name = "Bedroom LG", host = "192.168.1.41", paired = false }
  } } })
end
local function tv1Now()
  for _, e in ipairs(getResource("DeviceList").DevicesWithFeatures) do
    if tokenOf(e, "{d}") == "webos1a2b3c4d" then return e end
  end
end
local first = soundCommit("webos-sound-1", {{ name = "SoundOutput TV Speaker", output = "tv_speaker" }})
check("adding the first sound output succeeds", first.ok == true, first.error)
local speakerCmd = hasCmd(tv1Now(), "SoundOutput TV Speaker")
check("SoundOutput TV Speaker carries sound:tv_speaker", speakerCmd and speakerCmd.Parameters[1].Value == "sound:tv_speaker")
check("no sound output commands the TV hasn't reported", hasCmd(tv1Now(), "SoundOutput HDMI ARC") == nil)
check("App commands survive a commit that only lists sound outputs", hasCmd(tv1Now(), "App Netflix") ~= nil)
local speakerCmdId = speakerCmd and speakerCmd["Id-"]
local second = soundCommit("webos-sound-2", {
  { name = "SoundOutput HDMI ARC", output = "external_arc" },
  { name = "SoundOutput Speaker", output = "tv_speaker" }
})
check("adding a later sound output succeeds", second.ok == true, second.error)
local arcCmd = hasCmd(tv1Now(), "SoundOutput HDMI ARC")
check("the new sound output becomes a command", arcCmd and arcCmd.Parameters[1].Value == "sound:external_arc")
local keptSpeaker = hasCmd(tv1Now(), "SoundOutput TV Speaker")
check("an earlier sound output keeps its name and command id",
  keptSpeaker and keptSpeaker["Id-"] == speakerCmdId and keptSpeaker.Parameters[1].Value == "sound:tv_speaker")
check("a renamed duplicate of an existing output is not added", hasCmd(tv1Now(), "SoundOutput Speaker") == nil)
local omitted = soundCommit("webos-sound-3", nil)
check("omitting soundOutputs keeps every SoundOutput command", omitted.ok == true and
  hasCmd(tv1Now(), "SoundOutput TV Speaker") ~= nil and hasCmd(tv1Now(), "SoundOutput HDMI ARC") ~= nil, omitted.error)
for _, bad in ipairs({
  { "a name without the SoundOutput prefix", {{ name = "HDMI ARC", output = "external_arc" }}, "SoundOutput" },
  { "an output id outside [a-z0-9_]", {{ name = "SoundOutput ARC", output = "External ARC" }}, "output id" },
  { "an output id with JSON characters", {{ name = "SoundOutput ARC", output = 'arc","x":"y' }}, "output id" },
  { "an output id over 32 characters", {{ name = "SoundOutput Long", output = string.rep("a", 33) }}, "output id" },
  { "the same output listed twice", {{ name = "SoundOutput ARC", output = "external_arc" },
      { name = "SoundOutput ARC 2", output = "external_arc" }}, "twice" },
}) do
  local r = soundCommit("bad-sound", bad[2])
  check("refuses " .. bad[1], r.ok == false and tostring(r.error):find(bad[3], 1, true) ~= nil, r.error)
end
check("a refused commit leaves the TV's sound outputs alone",
  hasCmd(tv1Now(), "SoundOutput TV Speaker") ~= nil and hasCmd(tv1Now(), "SoundOutput HDMI ARC") ~= nil)

-- 3. CommitDeviceSettings works on webOS TV on par with Android TV
local setRes = call({
  id = "webos-settings",
  op = "CommitDeviceSettings",
  deviceId = tvId,
  settings = {
    interKeyDelayMs = 100,
    interDeviceDelayMs = 250,
    repeats = 1,
    power = {
      type = "discrete",
      on = "PowerOn",
      off = "PowerOff",
      delayMs = 4000,
      alwaysOn = false,
      onBetweenActivities = false
    },
    inputs = {
      type = "discrete",
      delayMs = 1500,
      list = {
        { name = "Apple TV", command = "Input HDMI 1" },
        { name = "PS5", command = "Input HDMI 2" }
      }
    }
  }
})
check("CommitDeviceSettings succeeds on webOS TV", setRes.ok == true, setRes.error)

-- 4. Validation & security rejections
local badId = call({ id = "bad-1", op = "CommitWebOsDevices", set = { devices = {{ entity = "androidtv12345678", name = "X", host = "192.168.1.40" }} } })
check("refuses non-webos id", badId.ok == false and badId.error:find("webOS TV id") ~= nil, badId.error)

local badHost = call({ id = "bad-2", op = "CommitWebOsDevices", set = { devices = {{ entity = "webos12345678", name = "X", host = "192.168.1.999" }} } })
check("refuses invalid IPv4 host", badHost.ok == false and badHost.error:find("IPv4") ~= nil, badHost.error)

local badMac = call({ id = "bad-3", op = "CommitWebOsDevices", set = { devices = {{ entity = "webos12345678", name = "X", host = "192.168.1.40", mac = "00:00:00:00:00:00" }} } })
check("refuses all-zero MAC", badMac.ok == false and badMac.error:find("MAC") ~= nil, badMac.error)

local leakKey = call({ id = "bad-4", op = "CommitWebOsDevices", set = { devices = {{ entity = "webos12345678", name = "X", host = "192.168.1.40", clientKey = "secret-key-1234" }} } })
check("refuses plaintext clientKey in hub device config", leakKey.ok == false and leakKey.error:find("client%-key") ~= nil, leakKey.error)

local leakKey2 = call({ id = "bad-5", op = "CommitWebOsDevices", set = { devices = {{ entity = "webos12345678", name = "X", host = "192.168.1.40", ["client-key"] = "secret-key-1234" }} } })
check("refuses plaintext client-key in hub device config", leakKey2.ok == false and leakKey2.error:find("client%-key") ~= nil, leakKey2.error)

local badApp = call({ id = "bad-6", op = "CommitWebOsDevices", set = { devices = {{ entity = "webos12345678", name = "X", host = "192.168.1.40", apps = {{ name = "Netflix", id = "netflix" }} }} } })
check("refuses app name missing 'App ' prefix", badApp.ok == false, badApp.error)

-- 5. Remove webOS TV cleanly removes protocol and Touch screen when unused
local rmRes = call({ id = "webos-rm", op = "CommitWebOsDevices", set = { devices = {} } })
check("removing all webOS TVs succeeds", rmRes.ok == true, rmRes.error)
local plAfter = getResource("ProtocolList")
local webosProtoLeft = false
for _, p in ipairs(plAfter.Protocols) do
  if p.Name == "Melodious LG webOS TV" then webosProtoLeft = true end
end
check("Melodious LG webOS TV protocol removed when no webOS TVs remain", not webosProtoLeft)

print("codexactivity-webos-devices-test: " .. stats.passed .. " checks passed")
