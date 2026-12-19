-- LuaJIT unit tests for payload/haautomation/haautomation.lua.
-- No hub is contacted and no files on disk are touched.
--
-- Run from the repo root:
--   luajit tools/touch-validator/haautomation-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

package.path = scriptDir .. "lib/?.lua;" .. package.path
local H = require("engine_harness")
local encodeJson, decodeJson = H.encodeJson, H.decodeJson

local check, stats = H.newReporter()

local files = {}
local writes = {}
local broadcasts = {}
local httpCalls = {}
local httpBehavior = {ok = 1, code = 200}
local reportedFailures = {}
local tasks = {}
local clockMs = 10000
local clockSec = 1000

local realIoOpen = io.open
local realLfs = _G.lfs

io.open = function(path, mode)
  mode = mode or "r"
  if mode:find("w") or mode:find("a") then
    writes[#writes + 1] = path
    return nil, "writes forbidden in haautomation"
  end
  local data = files[path]
  if data == nil then
    return nil, "no such file"
  end
  return {
    read = function(_, fmt)
      if fmt == "*a" then return data end
      return data
    end,
    close = function() return true end,
  }
end

_G.lfs = {
  attributes = function(path)
    if files[path] == nil then return nil end
    return {modification = clockSec, size = #files[path]}
  end,
}

local realOsTime = os.time
os.time = function() return clockSec end

package.loaded["json"] = {encode = encodeJson, decode = decodeJson}
package.loaded["log"] = {
  logger = function()
    return {notice = H.noop, warning = H.noop, error = H.noop, information = H.noop, debug = H.noop}
  end,
}
package.loaded["system"] = {
  jiffies = function()
    return {tomillis = function() return clockMs end}
  end,
  sleep = function() end,
  addTask = function(name, fn)
    local t = {name = name, fn = fn, status = "running"}
    tasks[#tasks + 1] = t
    fn()
    t.status = "dead"
    return t
  end,
  taskStatus = function(t) return t and t.status or "dead" end,
}
package.loaded["tasks.connectserver.core.utils"] = {
  broadcastEvent = function(cmd, body)
    broadcasts[#broadcasts + 1] = {cmd = cmd, body = decodeJson(body)}
  end,
}
package.loaded["ltn12"] = {
  source = {string = function(s) return s end},
  sink = {table = function(t) return t end},
}
package.loaded["socket.http"] = {
  request = function(req)
    httpCalls[#httpCalls + 1] = req
    return httpBehavior.ok, httpBehavior.code
  end,
}
package.loaded["codexactivity"] = {
  reportHaCallFailed = function(info)
    reportedFailures[#reportedFailures + 1] = info
    return true
  end,
}

local function loadPlugin()
  package.loaded["haautomation"] = nil
  local chunk = assert(loadfile(repoRoot .. "/payload/haautomation/haautomation.lua"))
  chunk("haautomation")
  return assert(package.loaded["haautomation"]):instance()
end

local function udnFor(entity)
  local h = 5381
  for i = 1, #entity do
    h = (h * 131 + string.byte(entity, i)) % 4294967296
  end
  return string.format("melha-%08x", h)
end

local LAMP_UDN = udnFor("light.kitchen")
local PLUG_UDN = udnFor("switch.desk")
local WEBHOOK = "http://192.168.1.50:8123/api/webhook/secret-token-123"

local function seedConfig()
  files["/data/codex/ha-automation.json"] = encodeJson({
    version = 1,
    webhook = WEBHOOK,
    devices = {
      {entity = "light.kitchen", name = "Kitchen", type = "lamp", class = "bulb", dimLevel = true, model = "light"},
      {entity = "switch.desk", name = "Desk", type = "lamp", class = "plug", dimLevel = false, model = "switch"},
    },
  })
  files["/data/resources/AutomationConfig.json"] = encodeJson({
    gateways = {
      ["melodious-ha"] = {id = "melodious-ha", udn = "melodious-ha", type = "haautomation", name = "Home Assistant", status = "ok"},
    },
    devices = {
      [LAMP_UDN] = {
        type = "lamp", gatewayId = "melodious-ha", name = "Kitchen",
        gatewayDeviceId = "light.kitchen",
        capabilities = {class = "bulb", dimLevel = true, dimUpDown = false, battery = false, edit = 0},
      },
      [PLUG_UDN] = {
        type = "lamp", gatewayId = "melodious-ha", name = "Desk",
        gatewayDeviceId = "switch.desk",
        capabilities = {class = "plug", dimLevel = false, dimUpDown = false, battery = false, edit = 0},
      },
    },
  })
end

-- 1. Unconfigured discover returns {}
local plugin = loadPlugin()
check("discover returns empty table when unconfigured", next(plugin:discover()) == nil)

-- 2. Configured discover returns melodious-ha gateway
seedConfig()
local disc = plugin:discover()
check("discover returns melodious-ha when configured",
  disc["melodious-ha"] and disc["melodious-ha"].type == "haautomation" and
  disc["melodious-ha"].name == "Home Assistant")

-- 3. Off marker suppresses discover and setState
files["/etc/melodious-off"] = "1\n"
check("discover returns empty when melodious-off is present", next(plugin:discover()) == nil)
check("setState returns false when melodious-off is present", plugin:setState(LAMP_UDN, {on = true}) == false)
files["/etc/melodious-off"] = nil

-- 4. getState before first snapshot returns notrdy without HTTP call
local pre = plugin:getState("melodious-ha", nil, true)
check("getState before snapshot marks lamp notrdy",
  pre[LAMP_UDN] and pre[LAMP_UDN].status == 2 and pre[LAMP_UDN].statusMsg == "notrdy")
check("getState forceUpdate never makes HTTP call", #httpCalls == 0)

-- 5. Fresh snapshot populates lamp and plug
files["/var/volatile/codex-ha-state.json"] = encodeJson({
  version = 1, received = clockSec, rates = {}, states = {},
  automation = {
    ["light.kitchen"] = {on = true, brightness254 = 127},
    ["switch.desk"] = {on = false},
  },
})
check("refresh returns true", plugin:refresh() == true)
local st = plugin:getState("melodious-ha", nil, false)
check("dimmable lamp state decoded", st[LAMP_UDN].on == true and st[LAMP_UDN].brightness == 127 and st[LAMP_UDN].status == 0)
check("plug state decoded without brightness", st[PLUG_UDN].on == false and st[PLUG_UDN].brightness == nil and st[PLUG_UDN].status == 0)
check("initial fresh snapshot broadcasts both devices", #broadcasts == 2)

-- 6. Unchanged heartbeat sends zero broadcasts
broadcasts = {}
clockSec = clockSec + 10
clockMs = clockMs + 10000
files["/var/volatile/codex-ha-state.json"] = encodeJson({
  version = 2, received = clockSec, rates = {}, states = {},
  automation = {
    ["light.kitchen"] = {on = true, brightness254 = 127},
    ["switch.desk"] = {on = false},
  },
})
plugin:refresh()
check("unchanged snapshot broadcasts nothing", #broadcasts == 0)

-- 7. Per-device rate limit coalesces rapid ramps and flushes trailing state
broadcasts = {}
clockMs = clockMs + 1000
files["/var/volatile/codex-ha-state.json"] = encodeJson({
  version = 3, received = clockSec, rates = {}, states = {},
  automation = {["light.kitchen"] = {on = true, brightness254 = 20}, ["switch.desk"] = {on = false}},
})
plugin:refresh()
check("first ramp step broadcasts immediately", #broadcasts == 1 and broadcasts[1].body[LAMP_UDN].brightness == 20)

clockMs = clockMs + 100
files["/var/volatile/codex-ha-state.json"] = encodeJson({
  version = 4, received = clockSec, rates = {}, states = {},
  automation = {["light.kitchen"] = {on = true, brightness254 = 50}, ["switch.desk"] = {on = false}},
})
plugin:refresh()
check("rapid intermediate step is coalesced", #broadcasts == 1)
check("getState still reflects latest confirmed 50", plugin:getState(nil, LAMP_UDN, false).brightness == 50)

clockMs = clockMs + 100
files["/var/volatile/codex-ha-state.json"] = encodeJson({
  version = 5, received = clockSec, rates = {}, states = {},
  automation = {["light.kitchen"] = {on = true, brightness254 = 80}, ["switch.desk"] = {on = false}},
})
plugin:refresh()
check("second rapid step stays coalesced inside 500ms", #broadcasts == 1)

clockMs = clockMs + 400
plugin:refresh()
check("trailing settled value 80 broadcasts once interval elapses",
  #broadcasts == 2 and broadcasts[2].body[LAMP_UDN].brightness == 80)

-- 8. Unavailable entity shows nodev (never fake off)
broadcasts = {}
clockMs = clockMs + 1000
files["/var/volatile/codex-ha-state.json"] = encodeJson({
  version = 6, received = clockSec, rates = {}, states = {},
  automation = {["light.kitchen"] = {available = false}, ["switch.desk"] = {on = false}},
})
plugin:refresh()
local unavail = plugin:getState(nil, LAMP_UDN, false)
check("unavailable entity marked nodev with no on field",
  unavail.status == 2 and unavail.statusMsg == "nodev" and unavail.on == nil)

-- 9. Stale snapshot (> 90 s) broadcasts nocon once and recovers cleanly
broadcasts = {}
clockSec = clockSec + 95
clockMs = clockMs + 95000
plugin:refresh()
check("stale snapshot marks lamp nocon", plugin:getState(nil, LAMP_UDN, false).statusMsg == "nocon")
check("stale snapshot broadcasts nocon for both devices once", #broadcasts == 2)
broadcasts = {}
clockSec = clockSec + 10
clockMs = clockMs + 10000
plugin:refresh()
check("continuing stale state does not re-broadcast", #broadcasts == 0)

files["/var/volatile/codex-ha-state.json"] = encodeJson({
  version = 7, received = clockSec, rates = {}, states = {},
  automation = {["light.kitchen"] = {on = true, brightness254 = 200}, ["switch.desk"] = {on = true}},
})
plugin:refresh()
check("recovery from stale restores live state",
  plugin:getState(nil, LAMP_UDN, false).on == true and plugin:getState(nil, LAMP_UDN, false).brightness == 200)

-- 10. setState NEVER mutates store, filters plug brightness, posts webhook
httpCalls = {}
check("setState lamp brightness accepted", plugin:setState(LAMP_UDN, {brightness = 300}) == true)
check("setState does not mutate confirmed RAM store", plugin:getState(nil, LAMP_UDN, false).brightness == 200)
local sentBody = decodeJson(httpCalls[1].source)
check("webhook payload uses entity id and clamps brightness to 254",
  httpCalls[1].url == WEBHOOK and sentBody.device == "light.kitchen" and
  sentBody.command == "automation-set" and sentBody.state.brightness == 254)

httpCalls = {}
check("setState plug ignores brightness and refuses empty filtered state",
  plugin:setState(PLUG_UDN, {brightness = 100}) == false and #httpCalls == 0)
check("setMultiState enqueues multiple devices",
  plugin:setMultiState({[LAMP_UDN] = {on = false}, [PLUG_UDN] = {on = true}, count = 2}) == true and #httpCalls == 2)

-- 11. Webhook failure reports ha_call_failed without leaking webhook secret
reportedFailures = {}
httpBehavior = {ok = nil, code = "connection refused"}
plugin:setState(LAMP_UDN, {on = false})
check("webhook failure calls reportHaCallFailed with origin only",
  #reportedFailures == 1 and reportedFailures[1].origin == "http://192.168.1.50:8123" and
  reportedFailures[1].deviceId == LAMP_UDN and not tostring(reportedFailures[1].origin):find("secret", 1, true))

-- 12. Never writes flash
check("haautomation never opened any file for writing", #writes == 0)

io.open = realIoOpen
os.time = realOsTime
_G.lfs = realLfs

print(string.format("%d/%d checks passed", stats.count - stats.failures, stats.count))
os.exit(stats.failures == 0 and 0 or 1)
