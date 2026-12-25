-- LuaJIT tests for Touch device screens in payload/activity/codexactivity.lua:
-- CommitDeviceScreen (one device's screen, made, rebuilt or removed) and the
-- screens CommitHaDevices keeps for the Home Assistant devices it owns.
--
-- Same loading pattern as codexactivity-ha-devices-test.lua: stub the hub
-- modules, reach processRequest through discover()'s upvalues, and keep the
-- resources in an in-memory fake with etags. No hub is contacted and nothing
-- is written.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-device-screens-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

-- Minimal JSON (test code only). null decodes to the sentinel the plugin
-- sees as json.null.
package.path = scriptDir .. "lib/?.lua;" .. package.path
local H = require("engine_harness")
local NULL, encodeJson, decodeJson = H.NULL, H.encodeJson, H.decodeJson

local F = H.newActivityFixture({
  hubFields = {
    -- hal's rf.info Devices: a paired screen remote (every screen skin
    -- sends EquadID 16417; 102 is the reporter's in #297). false makes
    -- rf.info fail.
    rfDevices = { { EquadID = "16417", DeviceIndex = "1", RFID = "111", SkinId = "102" } },
  },
  stubs = {
    ["tasks.hal.core.hbus"] = function(F)
      return { instance = function()
        return { command = function(_, name)
          if name ~= "rf.info" or F.hub.rfDevices == false then return { code = 500 } end
          return { code = 200, data = { EquadID = "13", Devices = F.hub.rfDevices } }
        end }
      end }
    end,
  },
})
local hub
local function resetHub(state) hub = F.reset(state) end
local plugin, processRequest = F.plugin, F.processRequest
local digest = F.digest

local check, stats = H.newReporter()

local requestCounter = 0
local function request(op, fields)
  requestCounter = requestCounter + 1
  local raw = { id = "r" .. requestCounter, op = op }
  for key, value in pairs(fields) do raw[key] = value end
  return processRequest(encodeJson(raw))
end
local function screen(fields) return request("CommitDeviceScreen", fields) end
local function stored(name) return decodeJson(hub.files[name].text) end
local function screenOf(deviceId)
  for i, map in ipairs(stored("MapList").ButtonMaps) do
    if map.ButtonMapIdentifier == "16417Device" .. deviceId then return map, i end
  end
end

local function hardButton(map, key)
  for _, button in ipairs(map.Buttons) do
    if button.ButtonKey == key then return button end
  end
end

-- A hub with a Touch: one Logitech device screen, one activity screen.
local function touchMaps()
  return { ButtonMaps = {
    { __type = "RootButtonMap", ButtonMapIdentifier = "16414Root", ["ButtonMapId-"] = 40550459,
      ["SurfaceId-"] = 13151460, ["ButtonMapSurfaceId-"] = 13151460, ["RemoteId-"] = 12345678, Buttons = {} },
    { __type = "DeviceButtonMap", ButtonMapIdentifier = "16417Device200", ["ButtonMapId-"] = 46597140,
      ["DeviceId-"] = 200, ["SurfaceId-"] = 14551427, ["ButtonMapSurfaceId-"] = 14551427,
      ["RemoteId-"] = 12345678, Sequences = NULL, Buttons = {
        { __type = "SoftRemoteButton", ButtonId = 1604611466, FunctionGroupType = 0,
          MenuItem = { IndexInMenu = 0, MenuName = "Device.200" }, TextOnRemote = "Home",
          ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = 200, CommandName = "Home" } },
      } },
    { __type = "ActivityButtonMap", ButtonMapIdentifier = "16417Activity1", ["ButtonMapId-"] = 52944093,
      ["ActivityId-"] = 1, ["SurfaceId-"] = 14551427, ["ButtonMapSurfaceId-"] = 14551427,
      ["RemoteId-"] = 12345678, Buttons = {
        { __type = "HardRemoteButton", ButtonId = 1878029700, ButtonKey = "VolumeUp",
          ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = 100, CommandName = "VolumeUp" } },
      } },
  } }
end

local function ampCommands()
  local names = { "1", "PowerToggle", "VolumeUp", "VolumeDown", "Mute", "Return", "Display", "DmRewind", "InputTv" }
  local commands = {}
  for i, name in ipairs(names) do
    commands[i] = { ["Id-"] = 39000100 + i, Name = name, TransportType = 1, ProtocolId = 2,
      FunctionId = name == "PowerToggle" and 116 or NULL }
  end
  return commands
end

local function seedState(maps)
  return {
    DeviceList = { DevicesWithFeatures = {
      { Device = { ["Id-"] = 100, Name = "Amp", Transport = 1, Manufacturer = "Sony" },
        Commands = ampCommands(), DeviceFeatures = {} },
      { Device = { ["Id-"] = 200, Name = "TV", Transport = 1, Manufacturer = "LG" },
        Commands = { { ["Id-"] = 39000005, Name = "Home", TransportType = 1, ProtocolId = 2 } },
        DeviceFeatures = {} },
    } },
    ProtocolList = { Protocols = { { ["Id-"] = 2, Name = "Sony 12 Bit", __type = "IrProtocol" } } },
    ActivityList = { Activities = { { ["Id-"] = 1, Name = "Listen", Roles = {
      { ["DeviceId-"] = 100, __type = "VolumeActivityRole" } } } } },
    MapList = maps or touchMaps(),
    FunctionList = { FunctionMaps = { { __type = "ActivityFunctionMap", ["ActivityId-"] = 1, FunctionGroups = {} } } },
  }
end

-- Refusals --------------------------------------------------------------------
resetHub(seedState())
local refusals = {
  { "a deviceId that is not a number", { deviceId = "amp" } },
  { "a device the hub doesn't have", { deviceId = "300" } },
  { "rebuilding a screen Logitech made", { deviceId = "200" } },
  { "removing a screen Logitech made", { deviceId = "200", remove = true } },
}
for _, case in ipairs(refusals) do
  local response = screen(case[2])
  check("refuses " .. case[1], response.ok == false and #hub.saves == 0 and #hub.messages == 0,
    response.error)
end
hub.blocker = "0\n"
local blocked = screen({ deviceId = "100" })
check("refuses while the cloud blocker is off", blocked.ok == false and #hub.saves == 0, blocked.error)
hub.blocker = "1\n"

resetHub(seedState({ ButtonMaps = { touchMaps().ButtonMaps[1] } }))
hub.rfDevices = { { EquadID = "16414", DeviceIndex = "1", RFID = "222", SkinId = "0" } }
local noTouch = screen({ deviceId = "100" })
check("refuses on a hub with no screen maps and no screen remote paired",
  noTouch.ok == false and noTouch.error == "no remote with a screen is paired to this hub" and
    #hub.saves == 0, noTouch.error)
hub.rfDevices = false
local noRadio = screen({ deviceId = "100" })
check("refuses, and says why, when hal can't list the paired remotes",
  noRadio.ok == false and noRadio.error:find("couldn't check which remotes are paired", 1, true) and
    #hub.saves == 0, noRadio.error)

-- A paired screen remote with no 16417 map to copy (#297) ---------------------
-- A hub set up offline: no cloud sync ever wrote a Logitech 16417 map. The
-- first fixture has none at all; the second is the reporter's hub, where the
-- wizard gave the remote activity maps with null surface IDs (#219/#226).
local function nullSurfaceActivityMap()
  local map = touchMaps().ButtonMaps[3]
  map["SurfaceId-"], map["ButtonMapSurfaceId-"], map["RemoteId-"] = NULL, NULL, NULL
  return map
end
for _, fixture in ipairs({
  { label = "no 16417 maps", maps = { touchMaps().ButtonMaps[1] } },
  { label = "only null-surface 16417 activity maps", maps = { touchMaps().ButtonMaps[1], nullSurfaceActivityMap() } },
}) do
  resetHub(seedState({ ButtonMaps = fixture.maps }))
  local dry = screen({ deviceId = "100", dryRun = true })
  check("skin 102, " .. fixture.label .. ": a dry run succeeds and writes nothing",
    dry.ok == true and dry.dryRun == true and dry.changed == true and dry.onScreen == 3 and
      #hub.saves == 0 and hub.published == 0, encodeJson(dry))
  local real = screen({ deviceId = "100" })
  local built = screenOf(100)
  check("skin 102, " .. fixture.label .. ": a real run saves, reloads and publishes the screen",
    real.ok == true and real.changed == true and real.reloaded == true and
      table.concat(hub.saves, ",") == "MapList" and hub.messages[1] == "MapList" and hub.published == 1,
    encodeJson(real))
  check("skin 102, " .. fixture.label .. ": the screen is the device's map, with null surface IDs",
    built and built.__type == "DeviceButtonMap" and built["DeviceId-"] == 100 and
      built["ButtonMapId-"] > 52944089 and built["SurfaceId-"] == NULL and
      built["ButtonMapSurfaceId-"] == NULL and built["RemoteId-"] == NULL and
      #built.Buttons == 11, encodeJson(built))
  local again = screen({ deviceId = "100" })
  check("skin 102, " .. fixture.label .. ": rebuilding it unchanged saves nothing",
    again.ok == true and again.changed == false and #hub.saves == 1, encodeJson(again))
end

-- A Touch map to copy still wins when a screen remote is paired too.
resetHub(seedState())
screen({ deviceId = "100" })
local copied = screenOf(100)
check("with a Touch map to copy, the screen still takes its surface and remote",
  copied and copied["SurfaceId-"] == 14551427 and copied["ButtonMapSurfaceId-"] == 14551427 and
    copied["RemoteId-"] == 12345678, copied and encodeJson(copied))

-- A dry run plans without writing ---------------------------------------------
resetHub(seedState())
local plan = screen({ deviceId = "100", dryRun = true })
check("a dry run reports the keys and buttons it would make",
  plan.ok and plan.dryRun and plan.changed and plan.onScreen == 3 and
    table.concat(plan.hardKeys, ",") == "Rewind,Info,Exit,VolumeUp,VolumeDown,VolumeMute,PrevChannel" and
    #hub.saves == 0 and hub.published == 0,
  encodeJson(plan))

-- Making a screen ---------------------------------------------------------------
local before = { maps = hub.files.MapList.etag, devices = hub.files.DeviceList.etag,
  activities = hub.files.ActivityList.etag }
local made = screen({ deviceId = "100" })
check("makes the screen", made.ok and made.changed and made.reloaded, encodeJson(made))
check("saves only MapList, with a new etag",
  table.concat(hub.saves, ",") == "MapList" and hub.files.MapList.etag ~= before.maps and
    hub.files.DeviceList.etag == before.devices and hub.files.ActivityList.etag == before.activities,
  table.concat(hub.saves, ","))
check("reloads MapList and publishes a new revision",
  hub.messages[1] == "MapList" and hub.published == 1 and made.configVersion == digest.configVersion,
  hub.messages[1])

local map, at = screenOf(100)
check("the screen sits after the other device screens", at == 3, at)
check("the screen is a device map for the device",
  map and map.__type == "DeviceButtonMap" and map["DeviceId-"] == 100 and map.Sequences == NULL)
check("the screen copies the Touch's surface and remote",
  map["SurfaceId-"] == 14551427 and map["ButtonMapSurfaceId-"] == 14551427 and map["RemoteId-"] == 12345678)
check("the screen has a new map ID above Logitech's", map["ButtonMapId-"] == 52944094, map["ButtonMapId-"])

local soft, pad, hard, ids, idsOk = {}, {}, {}, {}, true
local numpad
for _, button in ipairs(map.Buttons) do
  idsOk = idsOk and type(button.ButtonId) == "number" and button.ButtonId > 1878029713 and not ids[button.ButtonId]
  ids[button.ButtonId] = true
  if button.__type == "HardRemoteButton" then
    hard[#hard + 1] = button
  elseif button.FunctionGroupType == 2 then
    pad[#pad + 1] = button
  elseif button.ButtonAction.ActionName == "Numpad" then
    numpad = button
  else
    soft[#soft + 1] = button
  end
end
check("every button has its own new ID above Logitech's", idsOk)
local slotsOk = #soft == 2 and #pad == 1 and numpad ~= nil
for i, button in ipairs(soft) do
  slotsOk = slotsOk and button.MenuItem.IndexInMenu == i - 1 and button.MenuItem.MenuName == "Device.100" and
    button.FunctionGroupType == 0 and button.TextOnRemote == button.ButtonAction.CommandName and
    button.ButtonAction.EventType == 0 and button.ButtonAction["DeviceId-"] == 100
end
check("ordinary rows, the pad and 123 take their own slots", slotsOk)
local softNames = {}
for _, button in ipairs(soft) do softNames[#softNames + 1] = button.TextOnRemote end
check("commands on hard keys and pad digits stay off ordinary rows",
  table.concat(softNames, ",") == "PowerToggle,InputTv",
  table.concat(softNames, ","))
check("the power command keeps its function ID", soft[1].ButtonAction["FunctionId-"] == 116 and
  soft[2].ButtonAction["FunctionId-"] == 0 and pad[1].ButtonAction["FunctionId-"] == 0)
local keys = {}
for _, button in ipairs(hard) do keys[button.ButtonKey] = button.ButtonAction end
check("hard keys use wizard aliases and obvious fallbacks",
  keys.VolumeUp.CommandName == "VolumeUp" and keys.VolumeMute.CommandName == "Mute" and
    keys.PrevChannel.CommandName == "Return" and keys.Rewind.CommandName == "DmRewind" and
    keys.Info.CommandName == "Display" and keys.Exit.CommandName == "Return" and
    keys.VolumeUp.EventType == 1)
check("other maps are left alone", stored("MapList").ButtonMaps[2].Buttons[1].TextOnRemote == "Home" and
  #stored("MapList").ButtonMaps == 4)

-- The same screen again changes nothing ----------------------------------------
local savesBefore = #hub.saves
local again = screen({ deviceId = "100" })
check("rebuilding an unchanged device saves nothing",
  again.ok and again.changed == false and #hub.saves == savesBefore and hub.published == 1, encodeJson(again))

-- A rebuild keeps IDs ---------------------------------------------------------
local devices = stored("DeviceList")
table.insert(devices.DevicesWithFeatures[1].Commands, 3,
  { ["Id-"] = 39000200, Name = "Sleep", TransportType = 1, ProtocolId = 2 })
hub.files.DeviceList.text = encodeJson(devices)
local oldIds = {}
for _, button in ipairs(map.Buttons) do oldIds[button.ButtonKey or button.TextOnRemote] = button.ButtonId end
local rebuilt = screen({ deviceId = "100" })
local newMap = screenOf(100)
local kept, sleepSlot = newMap["ButtonMapId-"] == map["ButtonMapId-"], nil
for _, button in ipairs(newMap.Buttons) do
  local name = button.ButtonKey or button.TextOnRemote
  if oldIds[name] then kept = kept and button.ButtonId == oldIds[name] end
  if name == "Sleep" then sleepSlot = button.MenuItem.IndexInMenu end
end
check("a rebuild keeps the map and button IDs and adds the new command at the end",
  rebuilt.ok and rebuilt.changed and kept and sleepSlot == 3 and rebuilt.onScreen == 4, encodeJson(rebuilt))

-- Removing a screen -------------------------------------------------------------
local removed = screen({ deviceId = "100", remove = true })
check("removes the screen", removed.ok and removed.removed and screenOf(100) == nil and
  #stored("MapList").ButtonMaps == 3 and hub.messages[#hub.messages] == "MapList", encodeJson(removed))
savesBefore = #hub.saves
local removedAgain = screen({ deviceId = "100", remove = true })
check("removing a missing screen saves nothing",
  removedAgain.ok and removedAgain.changed == false and #hub.saves == savesBefore, encodeJson(removedAgain))

-- Failures roll back -------------------------------------------------------------
local mapsBefore = { etag = hub.files.MapList.etag, text = hub.files.MapList.text }
hub.failSave = "MapList"
local failed = screen({ deviceId = "100" })
check("a failed save restores MapList",
  failed.ok == false and failed.rolledBack == true and hub.files.MapList.etag == mapsBefore.etag and
    hub.files.MapList.text == mapsBefore.text, encodeJson(failed))
hub.configNewResult = false
local rejected = screen({ deviceId = "100" })
hub.configNewResult = true
check("a reload the engine rejects restores MapList",
  rejected.ok == false and rejected.rolledBack == true and hub.files.MapList.etag == mapsBefore.etag and
    screenOf(100) == nil, encodeJson(rejected))

-- Home Assistant devices get screens with the device set ------------------------
do
  resetHub(seedState())
  screen({ deviceId = "100" })
  local original = screenOf(100)
  local originalMuteId = hardButton(original, "VolumeMute").ButtonId
  local savedEtag = hub.files.MapList.etag
  local edit = screen({ deviceId = "100", hardKeys = {
    Menu = { command = "PowerToggle" },
    VolumeMute = { command = "InputTv" },
    PrevChannel = { clear = true },
  } })
  local edited = screenOf(100)
  local menu = hardButton(edited, "Menu")
  local mute = hardButton(edited, "VolumeMute")
  check("one key patch saves MapList once, updates the etag, reloads and publishes",
    edit.ok and edit.changed and #hub.saves == 2 and hub.files.MapList.etag ~= savedEtag and
      hub.messages[2] == "MapList" and hub.published == 2, encodeJson(edit))
  check("assigns a new key and uses DeviceList's function ID and one-shot long press",
    menu and menu.ButtonId > 1878029713 and menu.ButtonAction.CommandName == "PowerToggle" and
      menu.ButtonAction["DeviceId-"] == 100 and menu.ButtonAction["FunctionId-"] == 116 and
      menu.ButtonLongPressAction.EventType == 2 and menu.ButtonLongPressAction.CommandName == "PowerToggle")
  check("reassigns an existing key without changing its ID and clears the previous key",
    mute and mute.ButtonId == originalMuteId and mute.ButtonAction.CommandName == "InputTv" and
      mute.ButtonLongPressAction == NULL and not hardButton(edited, "PrevChannel"))
  check("an explicit clear is stored even with no hard button",
    edited.MelodiousDeviceKeyOverrides and edited.MelodiousDeviceKeyOverrides.PrevChannel == false)

  local secondPatch = { deviceId = "100", hardKeys = { Info = { command = "Display" } } }
  local second = screen(secondPatch)
  local retry = screen(secondPatch)
  check("a later patch merges with existing choices and retrying it does not write again",
    second.changed and not retry.changed and #hub.saves == 3 and
      hardButton(screenOf(100), "Menu") and hardButton(screenOf(100), "Info"))

  savesBefore = #hub.saves
  for _, case in ipairs({
    { "foreign command", { deviceId = "100", hardKeys = { Menu = { command = "Home" }, Info = { clear = true } } } },
    { "screenless remote key", { deviceId = "100", hardKeys = { Number1 = { command = "InputTv" } } } },
    { "conflicting choices", { deviceId = "100", hardKeys = { Menu = { command = "InputTv", clear = true } } } },
    { "client function ID", { deviceId = "100", hardKeys = { Menu = { command = "InputTv", functionId = 999 } } } },
    { "edit and reset in one call", { deviceId = "100", hardKeys = { Menu = { clear = true } }, resetKeys = true } },
    { "a Logitech screen edit", { deviceId = "200", hardKeys = { Menu = { clear = true } } } },
  }) do
    local refusal = screen(case[2])
    check("refuses " .. case[1] .. " without saving", not refusal.ok and #hub.saves == savesBefore, refusal.error)
  end

  local updated = stored("DeviceList")
  table.insert(updated.DevicesWithFeatures[1].Commands, { Name = "Sleep" })
  hub.files.DeviceList.text = encodeJson(updated)
  local rederived = screen({ deviceId = "100" })
  local rebuiltMap = screenOf(100)
  check("explicit Rebuild keeps per-key choices and derives new soft buttons",
    rederived.ok and menu and encodeJson(hardButton(rebuiltMap, "Menu")) == encodeJson(menu) and
      not hardButton(rebuiltMap, "PrevChannel") and rederived.onScreen == 4,
    encodeJson(rederived))

  -- IDs are retained when possible. Compare key/command assignments to a
  -- fresh build; row places are separate edits and stay as they are.
  local function assignments(map)
    local rows = {}
    for _, button in ipairs(map.Buttons) do
      rows[#rows + 1] = {
        button.ButtonKey or button.ButtonAction.CommandName or "123",
        button.ButtonAction.CommandName or "Numpad",
      }
    end
    table.sort(rows, function(a, b)
      if a[1] == b[1] then return tostring(a[2]) < tostring(b[2]) end
      return tostring(a[1]) < tostring(b[1])
    end)
    return encodeJson(rows)
  end
  local reset = screen({ deviceId = "100", resetKeys = true })
  local defaults = screenOf(100)
  resetHub(seedState())
  hub.files.DeviceList.text = encodeJson(updated)
  screen({ deviceId = "100" })
  check("Reset drops the markers and restores the same assignments as a fresh Make",
    reset.ok and reset.changed and not defaults.MelodiousDeviceKeyOverrides and
      assignments(defaults) == assignments(screenOf(100)))

  screen({ deviceId = "100", hardKeys = { Menu = { command = "InputTv" } } })
  updated.DevicesWithFeatures[1].Commands = {}
  hub.files.DeviceList.text = encodeJson(updated)
  local resetEmpty = screen({ deviceId = "100", resetKeys = true })
  check("Reset still works after all commands have been deleted from a manually built screen",
    resetEmpty.ok and resetEmpty.changed and not screenOf(100).MelodiousDeviceKeyOverrides and
      #screenOf(100).Buttons == 0)
end

local WEBHOOK = "http://ha.example:8123/api/webhook/melodious-test"
local function lamp(commands)
  local list = {}
  for i, name in ipairs(commands or { "PowerOn", "PowerOff", "BrightnessUp", "BrightnessDown" }) do
    list[i] = { name = name, value = string.lower(name) }
  end
  return { entity = "light.kitchen", name = "Kitchen", commands = list, power = { on = "PowerOn", off = "PowerOff" } }
end
local function ha(devices, dryRun)
  return request("CommitHaDevices", { set = { webhook = WEBHOOK, devices = devices }, dryRun = dryRun })
end

resetHub(seedState())
local added = ha({ lamp() })
local lampId = added.devices and added.devices[1].deviceId
local lampMap = lampId and screenOf(lampId)
check("a new Home Assistant device gets a screen",
  added.ok and added.screensChanged and lampMap ~= nil, encodeJson(added))
check("the screen is saved after the device and reloaded with it",
  table.concat(hub.saves, ",") == "ProtocolList,DeviceList,MapList" and
    table.concat(hub.messages, ",") == "DeviceList,MapList", table.concat(hub.saves, ","))
local lampKeys, lampSoft = {}, {}
for _, button in ipairs(lampMap and lampMap.Buttons or {}) do
  if button.ButtonKey then lampKeys[button.ButtonKey] = button.ButtonAction.CommandName
  else lampSoft[#lampSoft + 1] = button.TextOnRemote end
end
check("a lamp's brightness is on the volume keys and power is on screen",
  lampKeys.VolumeUp == "BrightnessUp" and lampKeys.VolumeDown == "BrightnessDown" and
    lampKeys.DirectionRight == nil and table.concat(lampSoft, ",") == "PowerOn,PowerOff",
  encodeJson(lampKeys))

savesBefore = #hub.saves
local same = ha({ lamp() })
check("the same set again saves nothing", same.ok and same.changed == false and #hub.saves == savesBefore,
  encodeJson(same))

local fewer = ha({ lamp({ "PowerOn", "PowerOff", "BrightnessUp" }) })
local fewerMap = screenOf(lampId)
check("dropping a command only its own screen uses is allowed, and the screen follows",
  fewer.ok and fewer.screensChanged and #fewerMap.Buttons == 3 and
    fewerMap["ButtonMapId-"] == lampMap["ButtonMapId-"], fewer.error or encodeJson(fewerMap))

local managedEdit = screen({ deviceId = lampId, hardKeys = { Menu = { command = "PowerOn" } } })
local managedEditedMap = screenOf(lampId)
local managedEditedMenu = managedEditedMap and hardButton(managedEditedMap, "Menu")
check("a managed device's hard-key edit saves and round-trips",
  managedEdit.ok and managedEdit.keysEdited and managedEditedMenu and
    managedEditedMenu.ButtonAction.CommandName == "PowerOn" and
    managedEditedMap.MelodiousDeviceKeyOverrides and
    managedEditedMap.MelodiousDeviceKeyOverrides.Menu == "PowerOn",
  managedEdit.error or encodeJson(managedEdit))
local managedPush = ha({ lamp({ "PowerOn", "PowerOff", "BrightnessUp" }) })
local managedPushedMap = screenOf(lampId)
local managedPushedMenu = managedPushedMap and hardButton(managedPushedMap, "Menu")
check("a managed device's key choice survives a Home Assistant push",
  managedPush.ok and managedPushedMenu and managedPushedMenu.ButtonAction.CommandName == "PowerOn",
  managedPush.error or encodeJson(managedPushedMap))
local managedReset = screen({ deviceId = lampId, resetKeys = true })
local managedResetMap = screenOf(lampId)
check("a managed device's keys reset to default",
  managedReset.ok and managedReset.keysEdited and managedResetMap and
    not managedResetMap.MelodiousDeviceKeyOverrides and not hardButton(managedResetMap, "Menu"),
  managedReset.error or encodeJson(managedReset))

-- A saved/imported override must also survive a managed writer rebuild.
local managedMaps = stored("MapList")
for _, candidate in ipairs(managedMaps.ButtonMaps) do
  if candidate.ButtonMapIdentifier == "16417Device" .. lampId then
    candidate.MelodiousDeviceKeyOverrides = { Menu = "PowerOn", VolumeUp = false }
  end
end
hub.files.MapList.text = encodeJson(managedMaps)
local managedRebuild = ha({ lamp({ "PowerOn", "PowerOff", "BrightnessUp", "NightMode" }) })
local managedMap = screenOf(lampId)
local managedMenu = hardButton(managedMap, "Menu")
check("CommitHaDevices reapplies stored key choices while deriving new soft buttons",
  managedRebuild.ok and managedMenu and managedMenu.ButtonAction.CommandName == "PowerOn" and
    not hardButton(managedMap, "VolumeUp") and managedMap.Buttons[3].TextOnRemote == "NightMode")

local maps = stored("MapList")
maps.ButtonMaps[4].Buttons[2] = { __type = "HardRemoteButton", ButtonId = 1878029701, ButtonKey = "VolumeMute",
  ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = tonumber(lampId), CommandName = "PowerOn" } }
hub.files.MapList.text = encodeJson(maps)
savesBefore = #hub.saves
local inUse = ha({})
check("a device an activity button uses is retained with its screen intact",
  inUse.ok == true and inUse.changed == false and #inUse.retained == 1 and
    inUse.retained[1].name == "Kitchen" and
    table.concat(inUse.retained[1].usedBy, ",") == "MapList" and
    screenOf(lampId) ~= nil and #hub.saves == savesBefore,
  encodeJson(inUse))
local withNew = ha({ {
  entity = "script.movie",
  name = "Movie",
  commands = { { name = "Run", value = "turn_on" } },
} })
local movieId = withNew.devices and withNew.devices[1] and withNew.devices[1].deviceId
check("adding another device while Kitchen is retained builds the new screen and keeps Kitchen's",
  withNew.ok == true and withNew.changed == true and withNew.added[1] == "Movie" and
    #withNew.retained == 1 and withNew.retained[1].name == "Kitchen" and
    screenOf(lampId) ~= nil and movieId ~= nil and screenOf(movieId) ~= nil,
  encodeJson(withNew))
maps = stored("MapList")
for _, m in ipairs(maps.ButtonMaps) do
  if m.__type == "ActivityButtonMap" then m.Buttons[2] = nil end
end
hub.files.MapList.text = encodeJson(maps)

local cleared = ha({})
check("removing devices removes their screens",
  cleared.ok and #cleared.removed == 2 and screenOf(lampId) == nil and screenOf(movieId) == nil and
    #stored("MapList").ButtonMaps == 3 and
    table.concat(hub.messages, ","):sub(-#("DeviceList,MapList")) == "DeviceList,MapList",
  cleared.error or encodeJson(cleared))

resetHub(seedState({ ButtonMaps = { touchMaps().ButtonMaps[1] } }))
hub.rfDevices = {}
local noTouchHa = ha({ lamp() })
check("a hub without a Touch gets the device and no screen",
  noTouchHa.ok and noTouchHa.screensChanged == false and table.concat(hub.saves, ",") == "ProtocolList,DeviceList" and
    table.concat(hub.messages, ",") == "DeviceList", encodeJson(noTouchHa))

-- Device-screen rows keep their edits across a rebuild (#310) ----------------
local function fixture(name)
  local file = io.open(scriptDir .. "fixtures/" .. name, "r")
  if not file then return nil end
  local text = file:read("*a")
  file:close()
  return text
end

-- "0 Screen->Display icon 195 | 1 1->1 icon 0 | ..." for the soft rows.
local function describe(map)
  local parts = {}
  for _, button in ipairs(map and map.Buttons or {}) do
    if not button.ButtonKey and button.FunctionGroupType ~= 2 and button.ButtonAction.CommandName then
      parts[#parts + 1] = string.format("%d %s->%s icon %d", button.MenuItem.IndexInMenu,
        button.TextOnRemote, button.ButtonAction.CommandName, button.ButtonAction["FunctionId-"])
    end
  end
  return table.concat(parts, " | ")
end

do
  -- The checked-in map is the old builder's output. Migration polishes it
  -- without discarding its existing rows, then an unchanged rebuild is a no-op.
  resetHub(seedState())
  hub.files.MapList.text = fixture("device-screen-unedited-main.json")
  local migrated = screen({ deviceId = "100" })
  local madeText = hub.files.MapList.text
  check("an old unedited map migrates without dropping its rows",
    migrated.ok and migrated.changed and migrated.onScreen == 5 and
      describe(screenOf(100)) == "0 PowerToggle->PowerToggle icon 116 | 1 Display->Display icon 0 | " ..
        "2 DmRewind->DmRewind icon 0 | 3 InputTv->InputTv icon 0",
    describe(screenOf(100)))
  local untouched = screen({ deviceId = "100" })
  check("an unedited rebuild saves nothing and is byte-identical after migration",
    untouched.ok and untouched.changed == false and madeText == hub.files.MapList.text,
    describe(screenOf(100)))

  -- Rename, give an icon, reorder and hide in one save.
  local edited = screen({ deviceId = "100", rows = {
    { commandName = "InputTv", index = 0, text = "TV", functionId = 88 },
    { commandName = "PowerToggle", index = 1 },
    { commandName = "Display", index = 2, functionId = 195 },
    { commandName = "DmRewind", hidden = true },
  } })
  local editedMap = screenOf(100)
  check("a row edit renames, gives an icon to, reorders and hides rows",
    edited.ok and edited.changed and edited.rowsEdited == true and edited.onScreen == 4 and
      describe(editedMap) == "0 TV->InputTv icon 88 | 1 PowerToggle->PowerToggle icon 116 | " ..
        "2 Display->Display icon 195",
    edited.error or describe(editedMap))
  check("a hidden row is recorded on the map, not on the screen",
    editedMap.MelodiousDeviceHiddenRows and editedMap.MelodiousDeviceHiddenRows.dmrewind and
      editedMap.MelodiousDeviceHiddenRows.dmrewind.hidden == true and
      not describe(editedMap):find("DmRewind", 1, true),
    encodeJson(editedMap.MelodiousDeviceHiddenRows))

  -- A rebuild from the device's commands keeps every edit.
  local rebuilt = screen({ deviceId = "100" })
  check("a rebuild keeps the name, icon, place and hidden rows",
    rebuilt.ok and rebuilt.changed == false and describe(screenOf(100)) == describe(editedMap),
    describe(screenOf(100)))

  -- A new command goes at the end; a gone command drops out.
  local devices = stored("DeviceList")
  table.insert(devices.DevicesWithFeatures[1].Commands, { ["Id-"] = 39000200, Name = "Sleep",
    TransportType = 1, ProtocolId = 2 })
  hub.files.DeviceList.text = encodeJson(devices)
  local grown = screen({ deviceId = "100" })
  check("a new command is added at the end with a default row",
    grown.ok and grown.changed and grown.onScreen == 5 and
      describe(screenOf(100)) == "0 TV->InputTv icon 88 | 1 PowerToggle->PowerToggle icon 116 | " ..
        "2 Display->Display icon 195 | 4 Sleep->Sleep icon 0",
    describe(screenOf(100)))
  devices = stored("DeviceList")
  local without = {}
  for _, command in ipairs(devices.DevicesWithFeatures[1].Commands) do
    if command.Name ~= "1" then without[#without + 1] = command end
  end
  devices.DevicesWithFeatures[1].Commands = without
  hub.files.DeviceList.text = encodeJson(devices)
  local shrunk = screen({ deviceId = "100" })
  check("a command that is gone drops its row and the rest keep their look",
    shrunk.ok and shrunk.changed and shrunk.onScreen == 4 and
      describe(screenOf(100)) == "0 TV->InputTv icon 88 | 1 PowerToggle->PowerToggle icon 116 | " ..
        "2 Display->Display icon 195 | 3 Sleep->Sleep icon 0",
    describe(screenOf(100)))

  -- Showing a hidden row again gives it a default row back in its own place.
  local shown = screen({ deviceId = "100", rows = { { commandName = "DmRewind", hidden = false } } })
  check("showing a hidden row brings it back with a default look",
    shown.ok and shown.changed and shown.onScreen == 5 and
      describe(screenOf(100)) == "0 TV->InputTv icon 88 | 1 PowerToggle->PowerToggle icon 116 | " ..
        "2 Display->Display icon 195 | 3 DmRewind->DmRewind icon 0 | 4 Sleep->Sleep icon 0" and
      screenOf(100).MelodiousDeviceHiddenRows == nil,
    describe(screenOf(100)))

  -- Refusals: nothing is saved.
  savesBefore = #hub.saves
  for _, case in ipairs({
    { "rows that are not an array", { deviceId = "100", rows = "nope" } },
    { "a row edit that is not an object", { deviceId = "100", rows = { "Display" } } },
    { "an unexpected field", { deviceId = "100", rows = { { commandName = "Display", colour = "red" } } } },
    { "a row edit with no command", { deviceId = "100", rows = { { text = "Screen" } } } },
    { "a command the device doesn't have", { deviceId = "100", rows = { { commandName = "Nope", text = "x" } } } },
    { "a command that is on a hard key", { deviceId = "100", rows = { { commandName = "VolumeUp", text = "Up" } } } },
    { "an empty text", { deviceId = "100", rows = { { commandName = "Display", text = "" } } } },
    { "a text with a control character", { deviceId = "100", rows = { { commandName = "Display", text = "a\nb" } } } },
    { "a text that is too long", { deviceId = "100", rows = { { commandName = "Display", text = string.rep("x", 65) } } } },
    { "a function ID that is not a number", { deviceId = "100", rows = { { commandName = "Display", functionId = "195" } } } },
    { "a function ID above 300", { deviceId = "100", rows = { { commandName = "Display", functionId = 301 } } } },
    { "a function ID that is not an integer", { deviceId = "100", rows = { { commandName = "Display", functionId = 1.5 } } } },
    { "a hidden value that is not a boolean", { deviceId = "100", rows = { { commandName = "Display", hidden = "yes" } } } },
    { "an index past the last row", { deviceId = "100", rows = { { commandName = "Display", index = 9 } } } },
    { "two rows on one index", { deviceId = "100", rows = {
      { commandName = "Display", index = 0 }, { commandName = "Sleep", index = 0 } } } },
    { "the same command twice", { deviceId = "100", rows = {
      { commandName = "Display", text = "a" }, { commandName = "display", text = "b" } } } },
    { "an edit that changes nothing", { deviceId = "100", rows = { { commandName = "Display" } } } },
    { "rows with a remove", { deviceId = "100", remove = true, rows = { { commandName = "Display", text = "x" } } } },
    { "rows with a key reset", { deviceId = "100", resetKeys = true, rows = { { commandName = "Display", text = "x" } } } },
    { "rows on a screen Logitech made", { deviceId = "200", rows = { { commandName = "Home", text = "x" } } } },
    { "rows on a device with no screen", { deviceId = "300", rows = { { commandName = "Home", text = "x" } } } },
  }) do
    local refusal = screen(case[2])
    check("refuses " .. case[1] .. " without saving", not refusal.ok and #hub.saves == savesBefore, refusal.error)
  end

  -- A key edit and a row edit in one save are both edits.
  local both = screen({ deviceId = "100", hardKeys = { Menu = { command = "Sleep" } },
    rows = { { commandName = "Display", text = "Screen" } } })
  check("a key edit and a row edit go in one save",
    both.ok and both.keysEdited == true and both.rowsEdited == true and
      hardButton(screenOf(100), "Menu") ~= nil and describe(screenOf(100)):find("Screen->Display", 1, true) ~= nil,
    describe(screenOf(100)))
end

-- The first row edit of a screen keeps the rows that are on it now and
-- hides the commands that were never on it (#310 finding 3): a device with
-- 18 commands whose screen shows 9 gets its first rename without the other
-- 9 suddenly appearing at the end.
do
  resetHub(seedState())
  screen({ deviceId = "100" })
  local made = screenOf(100)
  local madeCount = 0
  for _, button in ipairs(made.Buttons) do
    if not button.ButtonKey and button.FunctionGroupType ~= 2 then madeCount = madeCount + 1 end
  end
  -- The device gains a command its screen never had.
  local devices = stored("DeviceList")
  table.insert(devices.DevicesWithFeatures[1].Commands, { ["Id-"] = 39000201, Name = "SleepTight",
    TransportType = 1, ProtocolId = 2 })
  hub.files.DeviceList.text = encodeJson(devices)

  local edited = screen({ deviceId = "100", rows = { { commandName = "InputTv", text = "TV" } } })
  local after = screenOf(100)
  check("first row edit: the rows on screen stay, a never-on-screen command is hidden, not appended",
    edited.ok and edited.changed and edited.onScreen == madeCount and
      after.MelodiousDeviceHiddenRows and after.MelodiousDeviceHiddenRows.sleeptight ~= nil and
      after.MelodiousDeviceHiddenRows.sleeptight.hidden == true and
      not describe(after):find("SleepTight", 1, true) ~= nil and
      describe(after):find("TV->InputTv", 1, true) ~= nil,
    edited.error or describe(after))

  -- A plain rebuild afterwards keeps it hidden instead of resurrecting it.
  local rebuilt = screen({ deviceId = "100" })
  check("a later rebuild keeps the never-on-screen command hidden",
    rebuilt.ok and rebuilt.onScreen == madeCount and
      screenOf(100).MelodiousDeviceHiddenRows.sleeptight ~= nil,
    rebuilt.error or describe(screenOf(100)))
end

-- A Home Assistant push leaves the edits alone ---------------------------------
do
  resetHub(seedState())
  local added = ha({ lamp() })
  local lampId = added.devices and added.devices[1].deviceId
  local edited = screen({ deviceId = lampId, rows = {
    { commandName = "PowerOff", text = "Lights off", functionId = 145, index = 0 },
    { commandName = "PowerOn", hidden = true },
  } })
  check("a managed device's rows can be edited",
    edited.ok and edited.rowsEdited == true and edited.onScreen == 1 and
      describe(screenOf(lampId)) == "0 Lights off->PowerOff icon 145",
    edited.error or describe(screenOf(lampId)))
  local pushed = ha({ lamp({ "PowerOn", "PowerOff", "BrightnessUp", "BrightnessDown", "NightMode" }) })
  check("a Home Assistant push leaves the row edits intact",
    pushed.ok and pushed.screensChanged == true and
      describe(screenOf(lampId)) == "0 Lights off->PowerOff icon 145 | 1 NightMode->NightMode icon 0" and
      screenOf(lampId).MelodiousDeviceHiddenRows.poweron ~= nil,
    describe(screenOf(lampId)))
end

-- The firmware's own label split, used to check what the remote will draw.
local function remoteLabelLines(text)
  if text ~= "TiVo" and text ~= "SetUp" then
    text = text:gsub("(%l)(%u)", "%1 %2")
  end
  if #text > 14 then
    local rest = text:sub(15):gsub("^%s*(.-)%s*$", "%1")
    text = text:sub(1, 14) .. "\n" .. rest
  end
  local lines = {}
  for line in (text .. "\n"):gmatch("(.-)\n") do
    line = line:gsub("^%s+", ""):gsub("%s+$", ""):upper()
    lines[#lines + 1] = line
  end
  return lines
end

-- Stock number pad, polished labels and hard-key fallbacks -------------------
do
  resetHub(seedState())
  local devices = stored("DeviceList")
  local names = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0",
    "NumberPlus", "Enter", "InputComponent1", "AllSurroundDown",
    "Supercalifragilistic", "PlayPause", "Display", "DmRewind",
    "ChannelPrev", "List", "Home"}
  local commands = {}
  for i, name in ipairs(names) do
    commands[i] = {["Id-"] = 39000300 + i, Name = name, TransportType = 1, ProtocolId = 2}
  end
  devices.DevicesWithFeatures[1].Commands = commands
  hub.files.DeviceList.text = encodeJson(devices)

  local made = screen({deviceId = "100"})
  local built = screenOf(100)
  check("the polished device screen passes the engine validator", made.ok and built ~= nil,
    made.error or encodeJson(made))

  local padSlots, ordinary, nonPadSeen, padSeen = {}, {}, {}, {}
  local numpad, nonPadUnique, padUnique, padCount = nil, true, true, 0
  for _, button in ipairs(built and built.Buttons or {}) do
    local action = type(button.ButtonAction) == "table" and button.ButtonAction or {}
    local index = type(button.MenuItem) == "table" and button.MenuItem.IndexInMenu or nil
    if button.FunctionGroupType == 2 then
      padCount = padCount + 1
      padSlots[action.CommandName] = index
      if padSeen[index] then padUnique = false end
      padSeen[index] = true
    elseif action.ActionName == "Numpad" then
      numpad = button
      if nonPadSeen[index] then nonPadUnique = false end
      nonPadSeen[index] = true
    elseif not button.ButtonKey then
      ordinary[action.CommandName] = button
      if nonPadSeen[index] then nonPadUnique = false end
      nonPadSeen[index] = true
    end
  end
  check("digits and pad variants use the stock FGT 2 slots",
    padCount == 12 and padSlots["1"] == 0 and padSlots["9"] == 8 and
      padSlots.NumberPlus == 9 and padSlots["0"] == 10 and padSlots.Enter == 11 and padUnique,
    encodeJson(padSlots))
  check("123 is the stock FGT 36 client row and all indexes are unique",
    numpad and numpad.FunctionGroupType == 36 and numpad.TextOnRemote == "123" and
      numpad.ButtonAction.__type == "ButtonClientAction" and nonPadUnique,
    numpad and encodeJson(numpad) or "missing 123")

  local rewind = built and hardButton(built, "Rewind")
  local info = built and hardButton(built, "Info")
  local play = built and hardButton(built, "Play")
  local pause = built and hardButton(built, "Pause")
  local previous = built and hardButton(built, "PrevChannel")
  local menu = built and hardButton(built, "Menu")
  local dvr = built and hardButton(built, "DVR")
  check("otherwise dead hard keys use obvious fallback aliases",
    rewind and rewind.ButtonAction.CommandName == "DmRewind" and
      info and info.ButtonAction.CommandName == "Display" and
      play and play.ButtonAction.CommandName == "PlayPause" and
      pause and pause.ButtonAction.CommandName == "PlayPause" and
      previous and previous.ButtonAction.CommandName == "ChannelPrev" and
      menu == nil and dvr and dvr.ButtonAction.CommandName == "List",
    encodeJson(built and built.Buttons or {}))

  local inputText = ordinary.InputComponent1 and ordinary.InputComponent1.TextOnRemote or ""
  local surroundText = ordinary.AllSurroundDown and ordinary.AllSurroundDown.TextOnRemote or ""
  local inputLabel = table.concat(remoteLabelLines(inputText), "|")
  local surroundLabel = table.concat(remoteLabelLines(surroundText), "|")
  local longLabel = ordinary.Supercalifragilistic and ordinary.Supercalifragilistic.TextOnRemote or ""
  check("long labels break at words before the firmware splits at 14, using printable text",
    inputLabel == "INPUT|COMPONENT1" and surroundLabel == "ALL SURROUND|DOWN" and
      not inputText:find("%c") and not surroundText:find("%c"),
    inputLabel .. " / " .. surroundLabel)
  check("an overlong single word is abbreviated instead of wrapped mid-word",
    #longLabel == 14 and longLabel:sub(-1) == ".", longLabel)

  -- An old default label is polished on rebuild; a custom name is not rewritten.
  local labelMaps = stored("MapList")
  for _, candidate in ipairs(labelMaps.ButtonMaps) do
    if candidate.ButtonMapIdentifier == "16417Device100" then
      for _, button in ipairs(candidate.Buttons) do
        if button.ButtonAction.CommandName == "InputComponent1" then
          button.TextOnRemote = "InputComponent1"
        elseif button.ButtonAction.CommandName == "AllSurroundDown" then
          button.TextOnRemote = "My Surround"
        end
      end
    end
  end
  hub.files.MapList.text = encodeJson(labelMaps)
  local relabelled = screen({deviceId = "100"})
  local migratedInput, migratedCustom = "", ""
  for _, button in ipairs(screenOf(100).Buttons) do
    if button.ButtonAction.CommandName == "InputComponent1" then
      migratedInput = table.concat(remoteLabelLines(button.TextOnRemote), "|")
    elseif button.ButtonAction.CommandName == "AllSurroundDown" then
      migratedCustom = button.TextOnRemote
    end
  end
  check("a rebuild polishes old default labels and keeps custom names",
    relabelled.ok and migratedInput == "INPUT|COMPONENT1" and migratedCustom == "My Surround",
    migratedInput .. " / " .. migratedCustom)

  local hiddenPad = screen({deviceId = "100", rows = {{commandName = "2", hidden = true}}})
  local hiddenMap = screenOf(100)
  local hiddenAgain = screen({deviceId = "100"})
  local visibleHiddenPad = false
  for _, button in ipairs(screenOf(100).Buttons) do
    if button.FunctionGroupType == 2 and button.ButtonAction.CommandName == "2" then
      visibleHiddenPad = true
    end
  end
  local hiddenMeta = hiddenMap.MelodiousDeviceHiddenRows
  local afterMeta = screenOf(100).MelodiousDeviceHiddenRows
  check("a hidden pad digit keeps its marker and stays out of the pad on rebuild",
    hiddenPad.ok and hiddenAgain.ok and hiddenAgain.changed == false and not visibleHiddenPad and
      hiddenMeta and hiddenMeta["2"] and hiddenMeta["2"].pad == 1 and
      afterMeta and afterMeta["2"] and afterMeta["2"].pad == 1,
    encodeJson(afterMeta))

  -- Simulate the remote's Edit -> drag -> DONE PUT: FGT 0/36 rows are
  -- renumbered in their new order and marked ButtonState 3. FGT 2 is untouched.
  local maps = stored("MapList")
  local remoteMap
  for _, candidate in ipairs(maps.ButtonMaps) do
    if candidate.ButtonMapIdentifier == "16417Device100" then remoteMap = candidate end
  end
  local rows = {}
  for _, button in ipairs(remoteMap.Buttons) do
    if button.__type == "SoftRemoteButton" and
        (button.FunctionGroupType == 0 or button.FunctionGroupType == 36) and button.ButtonState ~= 4 then
      rows[#rows + 1] = button
    end
  end
  table.sort(rows, function(a, b) return a.MenuItem.IndexInMenu < b.MenuItem.IndexInMenu end)
  local expected = {}
  for i = #rows, 1, -1 do
    local button = rows[i]
    button.MenuItem.IndexInMenu = #expected
    button.ButtonState = 3
    expected[#expected + 1] = button.ButtonAction.CommandName or "123"
  end
  hub.files.MapList.text = encodeJson(maps)
  devices = stored("DeviceList")
  table.insert(devices.DevicesWithFeatures[1].Commands,
    {["Id-"] = 39000399, Name = "Sleep", TransportType = 1, ProtocolId = 2})
  hub.files.DeviceList.text = encodeJson(devices)
  expected[#expected + 1] = "Sleep"

  local rebuilt = screen({deviceId = "100"})
  local after = screenOf(100)
  local actual = {}
  local afterRows = {}
  for _, button in ipairs(after and after.Buttons or {}) do
    if button.__type == "SoftRemoteButton" and
        (button.FunctionGroupType == 0 or button.FunctionGroupType == 36) and button.ButtonState ~= 4 then
      afterRows[#afterRows + 1] = button
    end
  end
  table.sort(afterRows, function(a, b) return a.MenuItem.IndexInMenu < b.MenuItem.IndexInMenu end)
  for _, button in ipairs(afterRows) do
    actual[#actual + 1] = button.ButtonAction.CommandName or "123"
  end
  check("a rebuild preserves a detectable on-remote reorder and appends new commands",
    rebuilt.ok and table.concat(actual, ",") == table.concat(expected, ","),
    rebuilt.error or (table.concat(actual, ",") .. " ~= " .. table.concat(expected, ",")))
end

print(string.format("%d/%d checks passed", stats.count - stats.failures, stats.count))
os.exit(stats.failures == 0 and 0 or 1)
