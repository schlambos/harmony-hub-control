-- LuaJIT tests for the Bluetooth keyboard device writer (CommitBtDevices) in
-- payload/activity/codexactivity.lua, and for its separation from the Home
-- Assistant devices (CommitHaDevices) that share the same writer.
--
-- Same loading pattern as codexactivity-validate-test.lua: stub the hub
-- modules, reach processRequest through discover()'s upvalues. The resource
-- manager is an in-memory fake that keeps etags like the hub's index, so the
-- tests can tell what the Touch would pull. No hub is contacted and nothing
-- is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-bt-devices-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

-- Minimal JSON (test code only). null decodes to the sentinel the plugin
-- sees as json.null.
package.path = scriptDir .. "lib/?.lua;" .. package.path
local H = require("engine_harness")
local NULL, encodeJson, decodeJson = H.NULL, H.encodeJson, H.decodeJson

local F = H.newActivityFixture()
local hub
local function resetHub(state) hub = F.reset(state) end
local plugin, processRequest = F.plugin, F.processRequest

local check, stats = H.newReporter()

local BT_WEBHOOK = "http://127.0.0.1:8080/api/bt-webhook"
local HA_WEBHOOK = "http://ha.example:8123/api/webhook/melodious-test"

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

local function box(extra)
  local device = {
    entity = "bt_1730000000_42",
    name = "Homatics Box",
    model = "Android TV keyboard",
    commands = {
      { name = "Home", value = "tvhome" },
      { name = "Back", value = "tvback" },
      { name = "Select", value = "select" },
      { name = "DirectionUp", value = "directionup" },
    },
  }
  for key, value in pairs(extra or {}) do device[key] = value end
  return device
end

local function lamp()
  return {
    entity = "light.kitchen", name = "Kitchen",
    commands = { { name = "PowerOn", value = "turn_on" }, { name = "PowerOff", value = "turn_off" } },
    power = { on = "PowerOn", off = "PowerOff" },
  }
end

local requestCounter = 0
local function request(op, set, dryRun)
  requestCounter = requestCounter + 1
  return processRequest(encodeJson({ id = "r" .. requestCounter, op = op, set = set, dryRun = dryRun }))
end
local function commitBt(set, dryRun) return request("CommitBtDevices", set, dryRun) end
local function commitHa(set, dryRun) return request("CommitHaDevices", set, dryRun) end

local function stored(name) return decodeJson(hub.files[name].text) end

local function entryBy(manufacturer)
  for _, entry in ipairs(stored("DeviceList").DevicesWithFeatures) do
    if entry.Device.Manufacturer == manufacturer then return entry end
  end
end

local function protocolNamed(name)
  for _, protocol in ipairs(stored("ProtocolList").Protocols) do
    if protocol.Name == name then return protocol end
  end
end

-- Rejected sets ------------------------------------------------------------
resetHub(seedState())
local rejects = {
  { "an entity that is not a saved Bluetooth ID", { devices = { box({ entity = "light.kitchen" }) } } },
  { "a Home Assistant style entity", { devices = { box({ entity = "media_player.box" }) } } },
  { "a value with a brace", { devices = { box({ commands = { { name = "Home", value = "{c}" } } }) } } },
  { "no commands", { devices = { box({ commands = {} }) } } },
}
for _, case in ipairs(rejects) do
  local response = commitBt(case[2])
  check("rejects " .. case[1], response.ok == false and #hub.saves == 0 and #hub.messages == 0,
    response.error)
end

-- Adding a Bluetooth device -------------------------------------------------
local added = commitBt({ webhook = "http://evil.example/steal", devices = { box() } })
check("adds the device", added.ok and added.changed and added.added[1] == "Homatics Box", encodeJson(added))
check("reloads DeviceList (which reloads ProtocolList too)", hub.messages[1] == "DeviceList",
  table.concat(hub.messages, " | "))
local entry = entryBy("Melodious Bluetooth")
local device = entry and entry.Device or {}
check("the device is IP-only", device.Transport == 64)
check("the device is tagged as a Melodious Bluetooth device",
  device.AutoDetectedDevice and device.AutoDetectedDevice.Id == "melodious-bt-" .. tostring(device["Id-"]))
check("the device names its saved Bluetooth target in {d}",
  device.Tokens and device.Tokens.Parameters[1].Key == "{d}" and
    device.Tokens.Parameters[1].Value == "bt_1730000000_42")
check("the model is kept", device.Model == "Android TV keyboard")
local valuesOk = entry ~= nil and #entry.Commands == 4
for i, command in ipairs(entry and entry.Commands or {}) do
  valuesOk = valuesOk and command.TransportType == 64 and command.Parameters[1].Key == "{c}" and
    command.Parameters[1].Value == box().commands[i].value
end
check("each command carries its key name in {c}", valuesOk)
local protocol = protocolNamed("Melodious Bluetooth keyboard")
check("the protocol posts to codex_webui on the hub, not to the requested URL",
  protocol and protocol.ControlSection.Url == BT_WEBHOOK and
    protocol.ControlSection.Body == '{"device":"{d}","command":"{c}"}',
  protocol and protocol.ControlSection.Url)
check("commands use the Bluetooth protocol",
  entry and entry.Commands[1].ProtocolId == protocol["Id-"])
check("no power feature is set",
  (function()
    for _, feature in ipairs(entry and entry.DeviceFeatures or {}) do
      if feature.__type == "PowerFeature" then return feature.PowerTypeId == 0 end
    end
    return true
  end)())

-- The two owners leave each other alone -------------------------------------
local ha = commitHa({ webhook = HA_WEBHOOK, devices = { lamp() } })
check("a Home Assistant commit adds its device", ha.ok and ha.added[1] == "Kitchen", encodeJson(ha))
check("a Home Assistant commit keeps the Bluetooth device and protocol",
  entryBy("Melodious Bluetooth") ~= nil and protocolNamed("Melodious Bluetooth keyboard") ~= nil)
local sameBt = commitBt({ devices = { box() } })
check("the same Bluetooth set again saves nothing", sameBt.ok and sameBt.changed == false,
  encodeJson(sameBt))
local clash = commitBt({ devices = { box({ name = "Kitchen" }) } })
check("a Bluetooth device cannot take a Home Assistant device's name",
  clash.ok == false and string.find(clash.error or "", "Kitchen", 1, true) ~= nil, clash.error)
local haEmpty = commitHa({ devices = {} })
check("an empty Home Assistant set keeps the Bluetooth device",
  haEmpty.ok and haEmpty.removed[1] == "Kitchen" and entryBy("Melodious Bluetooth") ~= nil and
    protocolNamed("Melodious Bluetooth keyboard") ~= nil and protocolNamed("Melodious Home Assistant") == nil,
  encodeJson(haEmpty))

-- Updating and removing -------------------------------------------------------
local idBefore = device["Id-"]
local updated = commitBt({ devices = { box({ commands = {
  { name = "Home", value = "tvhome" }, { name = "Back", value = "tvback" },
  { name = "Select", value = "select" }, { name = "DirectionUp", value = "directionup" },
  { name = "Mute", value = "mute" } } }) } })
local after = entryBy("Melodious Bluetooth")
check("adding a command keeps the device ID",
  updated.ok and updated.updated[1] == "Homatics Box" and after.Device["Id-"] == idBefore and
    #after.Commands == 5, encodeJson(updated))
-- Power added to the existing device keeps every ID ---------------------------
local idsBefore = {}
for _, command in ipairs(after.Commands) do idsBefore[command.Name] = command["Id-"] end
local powered = commitBt({ devices = { box({
  power = { on = "PowerOn", off = "PowerOff" },
  commands = {
    { name = "PowerOn", value = "tvwake" }, { name = "PowerOff", value = "tvsleep" },
    { name = "PowerToggle", value = "tvpower" },
    { name = "Home", value = "tvhome" }, { name = "Back", value = "tvback" },
    { name = "Select", value = "select" }, { name = "DirectionUp", value = "directionup" },
    { name = "Mute", value = "mute" } } }) } })
local poweredEntry = entryBy("Melodious Bluetooth")
local keptIds = poweredEntry ~= nil and poweredEntry.Device["Id-"] == idBefore
for _, command in ipairs(poweredEntry and poweredEntry.Commands or {}) do
  if idsBefore[command.Name] then keptIds = keptIds and command["Id-"] == idsBefore[command.Name] end
end
check("adding power commands keeps the device ID and every existing command ID",
  powered.ok and powered.updated[1] == "Homatics Box" and keptIds and #poweredEntry.Commands == 8,
  encodeJson(powered))
local powerFeature
for _, feature in ipairs(poweredEntry and poweredEntry.DeviceFeatures or {}) do
  if feature.__type == "PowerFeature" then powerFeature = feature end
end
check("the device gets discrete power from PowerOn and PowerOff",
  powerFeature ~= nil and powerFeature.PowerTypeId == 1 and
    powerFeature.PowerOnActions[1].IRCommandName == "PowerOn" and
    powerFeature.PowerOffActions[1].IRCommandName == "PowerOff" and
    #powerFeature.PowerToggleActions == 0, encodeJson(powerFeature))
local badPower = commitBt({ devices = { box({ power = { on = "PowerOn", off = "Nope" } }) } })
check("refuses power that names a command the device lacks",
  badPower.ok == false, badPower.error)

local cleared = commitBt({ devices = {} })
check("an empty Bluetooth set removes the device and its protocol",
  cleared.ok and cleared.removed[1] == "Homatics Box" and entryBy("Melodious Bluetooth") == nil and
    protocolNamed("Melodious Bluetooth keyboard") == nil and #stored("DeviceList").DevicesWithFeatures == 1,
  encodeJson(cleared))

-- Saved keyboard-script commands (#114 follow-up) ---------------------------
resetHub(seedState())
local function laptopWith(extraCommands)
  local cmds = {
    { name = "PowerOn", value = "tvwake" },
    { name = "PowerOff", value = "tvsleep" },
    { name = "Home", value = "tvhome" },
  }
  for _, c in ipairs(extraCommands or {}) do cmds[#cmds + 1] = c end
  return {
    entity = "bt_1730000099_1",
    name = "Work Laptop",
    model = "Android TV keyboard",
    power = { on = "PowerOn", off = "PowerOff" },
    commands = cmds,
  }
end

local savedInitial = commitBt({ devices = { laptopWith({
  { name = "Wake and Sign In", value = "saved57616b6520616e64205369676e20496e" },
  { name = "Deverrouiller Cafe", value = "saved44c3a9766572726f75696c6c657220436166c3a9" },
  { name = "Home Saved", value = "saved486f6d65" },
  { name = "Wake Laptop And Enter Sign In Password On Lock S", value = "savedh0123456789abcdef0039" },
}) } })
local laptopEntry = entryBy("Melodious Bluetooth")
local laptopByName = {}
for _, c in ipairs(laptopEntry and laptopEntry.Commands or {}) do
  laptopByName[c.Name] = { id = c["Id-"], value = c.Parameters and c.Parameters[1] and c.Parameters[1].Value }
end
check("accepts saved-command names (spaced, transliterated, disambiguated, over-long hash)",
  savedInitial.ok and laptopEntry ~= nil and #laptopEntry.Commands == 7 and
    laptopByName["Wake and Sign In"] and laptopByName["Wake and Sign In"].value == "saved57616b6520616e64205369676e20496e" and
    laptopByName["Deverrouiller Cafe"] and laptopByName["Deverrouiller Cafe"].value == "saved44c3a9766572726f75696c6c657220436166c3a9" and
    laptopByName["Home Saved"] and laptopByName["Home Saved"].value == "saved486f6d65" and
    laptopByName["Wake Laptop And Enter Sign In Password On Lock S"] and
    laptopByName["Wake Laptop And Enter Sign In Password On Lock S"].value == "savedh0123456789abcdef0039",
  encodeJson(savedInitial))

local laptopDevId = laptopEntry and laptopEntry.Device["Id-"]
local wakeIdBefore = laptopByName["Wake and Sign In"] and laptopByName["Wake and Sign In"].id
local renamedUnused = commitBt({ devices = { laptopWith({
  { name = "Wake and Sign In", value = "saved57616b6520616e64205369676e20496e" },
  { name = "Unlock Laptop", value = "saved556e6c6f636b204c6170746f70" },
}) } })
local afterRename = entryBy("Melodious Bluetooth")
local afterRenameByName = {}
for _, c in ipairs(afterRename and afterRename.Commands or {}) do
  afterRenameByName[c.Name] = { id = c["Id-"], value = c.Parameters and c.Parameters[1] and c.Parameters[1].Value }
end
check("re-commit after rename and delete removes unused saved commands and keeps existing IDs",
  renamedUnused.ok and afterRename ~= nil and afterRename.Device["Id-"] == laptopDevId and
    #afterRename.Commands == 5 and
    afterRenameByName["Wake and Sign In"] and afterRenameByName["Wake and Sign In"].id == wakeIdBefore and
    afterRenameByName["Unlock Laptop"] ~= nil and
    afterRenameByName["Deverrouiller Cafe"] == nil and afterRenameByName["Home Saved"] == nil,
  encodeJson(renamedUnused))

-- Deleting/renaming a saved command still used by an activity or button must
-- retain it (no dangling reference, push not refused), then drop it once unused.
local unlockIdBefore = afterRenameByName["Unlock Laptop"] and afterRenameByName["Unlock Laptop"].id
local actState = stored("ActivityList")
actState.Activities[1].EnterActions = {
  { __type = "DelayActivityAction", Duration = 5, ActionOrder = 0 },
  { __type = "CommandActivityAction", ["DeviceId-"] = laptopDevId, CommandName = "Wake and Sign In", ActionOrder = 1 },
}
hub.files.ActivityList.text = encodeJson(actState)
local mapState = {
  ButtonMaps = {
    {
      __type = "ActivityButtonMap",
      ButtonMapIdentifier = "16414Activity1",
      Buttons = {
        {
          ButtonAction = {
            __type = "ButtonCommandAction",
            ["DeviceId-"] = laptopDevId,
            CommandName = "Unlock Laptop",
          },
        },
      },
    },
  },
}
hub.files.MapList.text = encodeJson(mapState)

local deleteUsed = commitBt({ devices = { laptopWith({
  { name = "Open Desk", value = "saved4f70656e204465736b" },
}) } })
local afterDeleteUsed = entryBy("Melodious Bluetooth")
local usedByName = {}
for _, c in ipairs(afterDeleteUsed and afterDeleteUsed.Commands or {}) do
  usedByName[c.Name] = { id = c["Id-"], value = c.Parameters and c.Parameters[1] and c.Parameters[1].Value }
end
local retainedNames = {}
local retainedTokens = {}
for _, r in ipairs(deleteUsed.retainedCommands or {}) do
  retainedNames[#retainedNames + 1] = r.command
  retainedTokens[r.command] = r.value
  check("retained command identifies its saved Bluetooth target", r.entity == "bt_1730000099_1", encodeJson(r))
end
table.sort(retainedNames)
check("deleting/renaming a command still used by an activity or button is not refused and retains it without dangling refs",
  deleteUsed.ok == true and afterDeleteUsed ~= nil and
    usedByName["Open Desk"] ~= nil and
    usedByName["Wake and Sign In"] ~= nil and
    usedByName["Wake and Sign In"].id == wakeIdBefore and
    usedByName["Wake and Sign In"].value == "saved57616b6520616e64205369676e20496e" and
    usedByName["Unlock Laptop"] ~= nil and
    usedByName["Unlock Laptop"].id == unlockIdBefore and
    usedByName["Unlock Laptop"].value == "saved556e6c6f636b204c6170746f70" and
    #retainedNames == 2 and retainedNames[1] == "Unlock Laptop" and retainedNames[2] == "Wake and Sign In" and
    retainedTokens["Unlock Laptop"] == "saved556e6c6f636b204c6170746f70" and
    retainedTokens["Wake and Sign In"] == "saved57616b6520616e64205369676e20496e",
  encodeJson(deleteUsed))

-- Once the activity and button no longer reference them, re-commit drops them cleanly.
actState.Activities[1].EnterActions = {}
hub.files.ActivityList.text = encodeJson(actState)
hub.files.MapList.text = encodeJson({ ButtonMaps = {} })
local cleanupUsed = commitBt({ devices = { laptopWith({
  { name = "Open Desk", value = "saved4f70656e204465736b" },
}) } })
local afterCleanup = entryBy("Melodious Bluetooth")
local cleanupByName = {}
for _, c in ipairs(afterCleanup and afterCleanup.Commands or {}) do
  cleanupByName[c.Name] = c["Id-"]
end
check("once no longer referenced, retained Bluetooth saved commands are dropped on the next commit",
  cleanupUsed.ok == true and cleanupUsed.changed == true and
    cleanupByName["Open Desk"] ~= nil and
    cleanupByName["Wake and Sign In"] == nil and
    cleanupByName["Unlock Laptop"] == nil and
    (cleanupUsed.retainedCommands == nil or #cleanupUsed.retainedCommands == 0),
  encodeJson(cleanupUsed))

-- Reviewer finding: [Café, Cafe] maps to [Cafe -> T1, Cafe 2 -> T2].
-- Deleting Café (T1) while a button references "Cafe" MUST retain "Cafe" -> T1
-- and keep Cafe (T2) on "Cafe 2" (never redirect the button to T2).
-- Deleting Cafe (T2) while a button references "Cafe 2" MUST retain "Cafe 2" -> T2
-- and keep Café (T1) on "Cafe".
local collInit = commitBt({ devices = { laptopWith({
  { name = "Cafe", value = "savedidc1" },
  { name = "Cafe 2", value = "savedidc2" },
}) } })
local collDev = entryBy("Melodious Bluetooth")
local collDevId = collDev and collDev.Device["Id-"]
hub.files.MapList.text = encodeJson({
  ButtonMaps = {
    {
      __type = "ActivityButtonMap",
      ButtonMapIdentifier = "16414Activity1",
      Buttons = {
        { ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = collDevId, CommandName = "Cafe" } },
        { ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = collDevId, CommandName = "Cafe 2" } },
      },
    },
  },
})
-- Delete Café (T1): C planner now proposes Cafe -> T2.
local deleteFirst = commitBt({ devices = { laptopWith({
  { name = "Cafe", value = "savedidc2" },
}) } })
local afterDelFirst = entryBy("Melodious Bluetooth")
local delFirstByName = {}
for _, c in ipairs(afterDelFirst and afterDelFirst.Commands or {}) do
  delFirstByName[c.Name] = c.Parameters and c.Parameters[1] and c.Parameters[1].Value
end
check("deleting first side of collision retains bound Cafe -> T1 and keeps T2 on Cafe 2",
  collInit.ok and deleteFirst.ok and
    delFirstByName["Cafe"] == "savedidc1" and
    delFirstByName["Cafe 2"] == "savedidc2" and
    deleteFirst.retainedCommands ~= nil and #deleteFirst.retainedCommands == 1 and
    deleteFirst.retainedCommands[1].command == "Cafe",
  encodeJson(delFirstByName) .. " " .. encodeJson(deleteFirst.retainedCommands))

-- Reset to [Cafe -> T1, Cafe 2 -> T2] and delete second side (Cafe / T2).
commitBt({ devices = { laptopWith({
  { name = "Cafe", value = "savedidc1" },
  { name = "Cafe 2", value = "savedidc2" },
}) } })
local deleteSecond = commitBt({ devices = { laptopWith({
  { name = "Cafe", value = "savedidc1" },
}) } })
local afterDelSecond = entryBy("Melodious Bluetooth")
local delSecondByName = {}
for _, c in ipairs(afterDelSecond and afterDelSecond.Commands or {}) do
  delSecondByName[c.Name] = c.Parameters and c.Parameters[1] and c.Parameters[1].Value
end
check("deleting second side of collision keeps Cafe -> T1 and retains bound Cafe 2 -> T2",
  deleteSecond.ok and
    delSecondByName["Cafe"] == "savedidc1" and
    delSecondByName["Cafe 2"] == "savedidc2" and
    deleteSecond.retainedCommands ~= nil and #deleteSecond.retainedCommands == 1 and
    deleteSecond.retainedCommands[1].command == "Cafe 2",
  encodeJson(delSecondByName) .. " " .. encodeJson(deleteSecond.retainedCommands))
hub.files.MapList.text = encodeJson({ ButtonMaps = {} })

-- A set file from codex_webui (tools/bt_harmony_webui_smoke.py) ------------
if arg and arg[1] then
  local file = assert(io.open(arg[1], "r"))
  local fromWebui = decodeJson(file:read("*a"))
  file:close()
  resetHub(seedState())
  local committed = commitBt(fromWebui)
  local entry = entryBy("Melodious Bluetooth")
  check("the writer accepts codex_webui's set",
    committed.ok and committed.added[1] == fromWebui.devices[1].name and entry ~= nil and
      #entry.Commands == #fromWebui.devices[1].commands, encodeJson(committed))
  local power
  for _, feature in ipairs(entry and entry.DeviceFeatures or {}) do
    if feature.__type == "PowerFeature" then power = feature end
  end
  check("codex_webui's set gives the device discrete power",
    power ~= nil and power.PowerTypeId == 1 and
      power.PowerOnActions[1].IRCommandName == "PowerOn" and
      power.PowerOffActions[1].IRCommandName == "PowerOff",
    encodeJson(power))
end

print(string.format("%d/%d checks passed", stats.count - stats.failures, stats.count))
os.exit(stats.failures == 0 and 0 or 1)
