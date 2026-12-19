-- LuaJIT tests for HA automation projection in payload/activity/codexactivity.lua.
-- Uses tools/touch-validator/fixtures/hub1-AutomationConfig.json to verify
-- Hue coexistence, group seating, reference-safe removal, guardrails, and
-- Hue-race repair.
--
-- Run from the repo root:
--   luajit tools/touch-validator/codexactivity-ha-automation-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

package.path = scriptDir .. "lib/?.lua;" .. package.path
local H = require("engine_harness")
local NULL, encodeJson, decodeJson = H.NULL, H.encodeJson, H.decodeJson

local check, stats = H.newReporter()

local realIoOpen = io.open
local realOsRemove = os.remove
local realOsRename = os.rename

local function readRepoFile(path)
  local f = realIoOpen(path, "rb")
  if not f then return nil end
  local data = f:read("*a")
  f:close()
  return data
end

local HUB1_AUTO = assert(readRepoFile(repoRoot .. "/tools/touch-validator/fixtures/hub1-AutomationConfig.json"))
local HUB1_LAMP = "hue-00:17:88:01:0d:67:e5:c8-0b"
local WEBHOOK = "http://192.168.1.50:8123/api/webhook/test-hook-secret"

local function udnFor(entity)
  local h = 5381
  for i = 1, #entity do
    h = (h * 131 + string.byte(entity, i)) % 4294967296
  end
  return string.format("melha-%08x", h)
end

local F
local disk = {}
local broadcasts = {}
local pluginInitState = {}
local messages = {}
local hubFiles = {}

local function baseFiles()
  return {
    ["/data/resources/DeviceList.json"] = encodeJson({DevicesWithFeatures = {}}),
    ["/data/resources/ProtocolList.json"] = encodeJson({Protocols = {}}),
    ["/data/resources/MapList.json"] = encodeJson({
      ButtonMaps = {{__type = "RootButtonMap", ButtonMapIdentifier = "16417Root", Buttons = {}, Sequences = {}}},
    }),
    ["/data/resources/ActivityList.json"] = encodeJson({Activities = {{["Id-"] = 1001, Name = "Watch TV"}}}),
    ["/data/resources/FunctionList.json"] = encodeJson({Functions = {}}),
    ["/data/resources/AutomationConfig.json"] = HUB1_AUTO,
    ["/data/codex/cloud_blocker.conf"] = "1\n",
  }
end

local function seedResources()
  hubFiles = {}
  for path, text in pairs(disk) do
    local name = path:match("^/data/resources/(.+)%.json$")
    if name then
      hubFiles[name] = {text = text, etag = "e1", hetag = "h1"}
    end
  end
  if F and F.hub then
    F.hub.files = hubFiles
  end
end

local function installFakeFs()
  io.open = function(path, mode)
    mode = mode or "r"
    if mode:find("w") or mode:find("a") then
      local buf = {}
      return {
        write = function(_, ...)
          for i = 1, select("#", ...) do buf[#buf + 1] = tostring(select(i, ...)) end
          return true
        end,
        close = function()
          disk[path] = table.concat(buf)
          return true
        end,
      }
    end
    local text = disk[path]
    if not text then return nil, "no such file" end
    return {
      read = function(_, fmt) if fmt == "*a" then return text end return text end,
      close = function() return true end,
    }
  end
  os.remove = function(path) disk[path] = nil; return true end
  os.rename = function(src, dst)
    if disk[src] == nil then return nil, "missing" end
    disk[dst] = disk[src]
    disk[src] = nil
    return true
  end
  _G.lfs = {
    mkdir = function() return true end,
    dir = function() return function() return nil end end,
    attributes = function(path)
      if disk[path] ~= nil then return {mode = "file", size = #disk[path]} end
      return nil
    end,
  }
end

disk = baseFiles()
seedResources()
installFakeFs()

F = H.newActivityFixture({
  hubFields = {syncInProgress = false, messageRegistered = true},
  stubs = {
    ["system"] = function()
      return {
        uuid = function() return "uuid-1" end,
        sleep = H.noop,
        blockingSleep = H.noop,
        jiffies = function() return {tomillis = function() return 1000 end} end,
        addTask = function(_, fn) fn(); return {} end,
        taskStatus = function() return "dead" end,
        isMessageRegistered = function() return true end,
        sendMessage = function(name, args)
          if name == "config_new" then
            messages[#messages + 1] = type(args) == "table" and table.concat(args, ",") or tostring(args)
            return true
          end
          return true
        end,
        broadcastMessage = function(name, arg)
          broadcasts[#broadcasts + 1] = {name = name, arg = arg}
          return true
        end,
      }
    end,
    ["tasks.automation.apihandler.automation"] = function()
      return {
        isPluginInitialized = function(name) return pluginInitState[name] == true end,
      }
    end,
    ["lfs"] = function()
      return {
        mkdir = function() return true end,
        dir = function() return function() return nil end end,
        attributes = function(path)
          if disk[path] ~= nil then return {mode = "file", size = #disk[path]} end
          return nil
        end,
      }
    end,
    ["tasks.harmonywebservices.core.resourcemanager"] = function()
      return {
        isAnySyncInProgress = function() return false end,
        getResource = function(name)
          local f = hubFiles[name]
          if not f then return "404" end
          return "200", f.etag, decodeJson(f.text)
        end,
        saveResource = function(_, etag, resource, name, _, hetag)
          local encoded = encodeJson(resource)
          hubFiles[name] = {text = encoded, etag = etag, hetag = hetag}
          disk["/data/resources/" .. name .. ".json"] = encoded
          return true
        end,
        getHubEtag = function(name) return hubFiles[name] and hubFiles[name].hetag or nil end,
        updateIndexInfo = H.noop,
      }
    end,
  },
})

installFakeFs()
seedResources()
local processRequest = assert(H.findUpvalue(F.plugin.discover, "processRequest"))
local HA_FAMILY = assert(H.findUpvalue(processRequest, "HA_FAMILY"))
local remoteMapRepair = assert(H.findUpvalue(processRequest, "remoteMapRepair"))

local reqCounter = 0
local function commit(set, dryRun)
  reqCounter = reqCounter + 1
  return processRequest(encodeJson({id = "r" .. reqCounter, op = "CommitHaDevices", set = set, dryRun = dryRun}))
end

local autoCfgBefore = decodeJson(HUB1_AUTO)
local hueCountBefore = 0
for _ in pairs(autoCfgBefore.devices) do hueCountBefore = hueCountBefore + 1 end

-- 1. Validation rejects unsupported domain, dimming switch, bad webhook
local badDomain = commit({webhook = WEBHOOK, devices = {}, automation = {{entity = "climate.living", name = "HVAC"}}})
check("rejects unsupported climate domain", badDomain.ok == false)
local badDim = commit({webhook = WEBHOOK, devices = {}, automation = {{entity = "switch.desk", name = "Desk", dimLevel = true}}})
check("rejects dimLevel true on switch", badDim.ok == false)
local badHook = commit({webhook = "https://example.com/hook", devices = {}, automation = {{entity = "light.kitchen", name = "Kitchen", dimLevel = true}}})
check("rejects non-http webhook for automation-only set", badHook.ok == false)
check("rejected commits do not create ha-automation.json", disk["/data/codex/ha-automation.json"] == nil)

-- 2. Automation-only commit upserts gateway without secret, seats LIGHTS and PLUGS, nudges init_plugin
local items = {
  {entity = "light.kitchen", name = "Kitchen", type = "lamp", class = "bulb", dimLevel = true, model = "light"},
  {entity = "light.closet", name = "Closet", type = "lamp", class = "bulb", dimLevel = false, model = "light"},
  {entity = "switch.desk", name = "Desk", type = "lamp", class = "plug", dimLevel = false, model = "switch"},
  {entity = "input_boolean.guest", name = "Guest", type = "lamp", class = "plug", dimLevel = false, model = "input_boolean"},
}
local res1 = commit({webhook = WEBHOOK, devices = {}, automation = items})
check("automation-only commit succeeds", res1.ok == true and res1.changed == true and res1.automation.count == 4)
local ac1 = decodeJson(disk["/data/resources/AutomationConfig.json"])
local gw = ac1.gateways["melodious-ha"]
check("gateway uses haautomation type without secret or urlBase",
  gw and gw.type == "haautomation" and gw.name == "Home Assistant" and gw.secret == nil and gw.urlBase == nil)
local lamps = {}
for _, id in ipairs(ac1.groups["all-lamps-group"].deviceIds) do lamps[id] = true end
local plugs = {}
for _, id in ipairs(ac1.groups["all-plugs-group"].deviceIds) do plugs[id] = true end
check("dimmable light seated in LIGHTS", lamps[udnFor("light.kitchen")] == true and plugs[udnFor("light.kitchen")] == nil)
check("on/off light, switch, input_boolean seated in PLUGS",
  plugs[udnFor("light.closet")] == true and plugs[udnFor("switch.desk")] == true and plugs[udnFor("input_boolean.guest")] == true)
check("existing Hue devices preserved untouched", ac1.devices[HUB1_LAMP] ~= nil)
check("init_plugin nudged for haautomation",
  #broadcasts >= 1 and broadcasts[#broadcasts].name == "init_plugin" and broadcasts[#broadcasts].arg == "haautomation")

-- 3. Unchanged push is a no-op
messages = {}
local res2 = commit({webhook = WEBHOOK, devices = {}, automation = items})
check("unchanged push reports changed=false and sends no reload",
  res2.ok == true and res2.changed == false and #messages == 0)

-- 4. Guardrails: list/remove/checkIgnored exclude melodious-ha entries
local listed = processRequest(encodeJson({id = "l1", op = "ListAutomationDevices"}))
local foundMel = false
for _, d in ipairs(listed.devices) do
  if d.gatewayId == "melodious-ha" then foundMel = true end
end
check("ListAutomationDevices excludes melodious-ha devices", foundMel == false)
local remRef = processRequest(encodeJson({id = "rm1", op = "CommitRemoveAutomationDevice", deviceId = udnFor("light.kitchen")}))
check("CommitRemoveAutomationDevice refuses melodious-ha device", remRef.ok == false)

disk["/data/codex/home-control-ignored.json"] = encodeJson({
  version = 1,
  devices = {[udnFor("light.kitchen")] = {name = "Kitchen", gatewayId = "melodious-ha"}},
})
remoteMapRepair.automationDevices.ignoredRaw = nil
remoteMapRepair.automationDevices.checkIgnored()
local acAfterSweep = decodeJson(disk["/data/resources/AutomationConfig.json"])
check("checkIgnored never sweeps melodious-ha entries", acAfterSweep.devices[udnFor("light.kitchen")] ~= nil)

-- 5. Switching dimmable light to on/off moves it from LIGHTS to PLUGS
items[1].dimLevel = false
local res3 = commit({webhook = WEBHOOK, devices = {}, automation = items})
local ac3 = decodeJson(disk["/data/resources/AutomationConfig.json"])
local inPlug, inLamp = false, false
for _, id in ipairs(ac3.groups["all-plugs-group"].deviceIds) do if id == udnFor("light.kitchen") then inPlug = true end end
for _, id in ipairs(ac3.groups["all-lamps-group"].deviceIds) do if id == udnFor("light.kitchen") then inLamp = true end end
check("dimmable -> on/off moves light from LIGHTS to PLUGS", res3.ok == true and inPlug and not inLamp)

-- 6. Removal retains referenced device and drops unreferenced devices
ac3.maps = ac3.maps or {}
ac3.maps["16422"] = {buttons = {HOME_CONTROL_0 = {press = {targetType = "device", targetId = udnFor("light.kitchen")}}}}
disk["/data/resources/AutomationConfig.json"] = encodeJson(ac3)
seedResources()
local res4 = commit({webhook = WEBHOOK, devices = {}, automation = {}})
local ac4 = decodeJson(disk["/data/resources/AutomationConfig.json"])
check("referenced kitchen light is retained with usedBy",
  #res4.automation.retained == 1 and res4.automation.retained[1].entity == "light.kitchen" and
  ac4.devices[udnFor("light.kitchen")] ~= nil)
check("unreferenced entities removed and Hue untouched",
  ac4.devices[udnFor("switch.desk")] == nil and ac4.devices[udnFor("light.closet")] == nil and
  ac4.devices[HUB1_LAMP] ~= nil)

-- 7. Hue whole-file PUT race repair restores missing melodious-ha entries
disk["/data/resources/AutomationConfig.json"] = HUB1_AUTO
seedResources()
local repaired = HA_FAMILY.automation.checkRepair()
local ac5 = decodeJson(disk["/data/resources/AutomationConfig.json"])
check("checkRepair restores missing melodious-ha entries after external write",
  repaired and repaired.restored == true and ac5.devices[udnFor("light.kitchen")] ~= nil and
  ac5.gateways["melodious-ha"] ~= nil and ac5.devices[HUB1_LAMP] ~= nil)

-- 8. reportHaCallFailed writes redacted ha_call_failed outcome
F.plugin.reportHaCallFailed({
  device = "Kitchen", deviceId = udnFor("light.kitchen"),
  command = "automation-set", origin = "http://192.168.1.50:8123", code = 500,
})
local outcome = disk["/var/volatile/codex-activity-outcome.json"] or ""
check("reportHaCallFailed appends ha_call_failed record",
  outcome:find('"type":"ha_call_failed"', 1, true) ~= nil and not outcome:find("secret", 1, true))

-- 9. Clearing last unreferenced device removes gateway and ha-automation.json
ac5.maps = {}
disk["/data/resources/AutomationConfig.json"] = encodeJson(ac5)
seedResources()
local res5 = commit({webhook = WEBHOOK, devices = {}, automation = {}})
local ac6 = decodeJson(disk["/data/resources/AutomationConfig.json"])
local hueCountAfter = 0
for _ in pairs(ac6.devices) do hueCountAfter = hueCountAfter + 1 end
check("removing last entity drops gateway and ha-automation.json while keeping Hue count",
  res5.ok == true and ac6.gateways["melodious-ha"] == nil and
  disk["/data/codex/ha-automation.json"] == nil and hueCountAfter == hueCountBefore)

io.open = realIoOpen
os.remove = realOsRemove
os.rename = realOsRename

print(string.format("%d/%d checks passed", stats.count - stats.failures, stats.count))
os.exit(stats.failures == 0 and 0 or 1)
