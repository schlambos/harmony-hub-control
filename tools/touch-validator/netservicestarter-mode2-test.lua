-- LuaJIT regression tests for #278: a hub that Logitech's cloud activated in
-- mode 2 (Extender) and was rooted afterwards keeps mode 2 in
-- provision/preferences, so the #300 offline seeding (mode 3 only) never ran
-- and a screen remote paired but never synced.
--
-- netservicestarter.lua moves such a hub to mode 3 at boot, with the cloud
-- blocker on: a copy of the file is kept as preferences.mode2.bak, mode 3 is
-- saved through the stock preference manager, the file is read back, and the
-- hub restarts once. This drives payload/scripts/netservicestarter.lua against
-- stubs of the engine and checks every branch: modes 1, 2, 3, the text "2", no
-- mode, with the blocker on and off, and the ways a repair can fail.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-mode2-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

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

local function noop() return nil end
local function anything()
  return setmetatable({}, { __index = function() return noop end })
end

local NULL = {}

local function encode(v)
  local t = type(v)
  if v == NULL then return "null" end
  if t == "string" then return '"' .. v:gsub('[%c"\\]', function(c) return string.format("\\u%04x", c:byte()) end) .. '"' end
  if t == "number" or t == "boolean" then return tostring(v) end
  if t ~= "table" then return "null" end
  if #v > 0 then
    local parts = {}
    for i = 1, #v do parts[i] = encode(v[i]) end
    return "[" .. table.concat(parts, ",") .. "]"
  end
  local keys = {}
  for k in pairs(v) do keys[#keys + 1] = k end
  table.sort(keys)
  local parts = {}
  for _, k in ipairs(keys) do parts[#parts + 1] = encode(k) .. ":" .. encode(v[k]) end
  return "{" .. table.concat(parts, ",") .. "}"
end

local function decodeJson(str)
  local pos = 1
  local function skip() pos = str:match("^%s*()", pos) end
  local parseVal
  local function parseStr()
    pos = pos + 1
    local out = {}
    while pos <= #str do
      local c = str:sub(pos, pos)
      if c == '"' then pos = pos + 1; return table.concat(out) end
      if c == "\\" then
        pos = pos + 1
        local esc = str:sub(pos, pos)
        local map = { ['"'] = '"', ['\\'] = '\\', ['/'] = '/', n = '\n', r = '\r', t = '\t' }
        out[#out + 1] = map[esc] or esc
        pos = pos + 1
      else
        out[#out + 1] = c
        pos = pos + 1
      end
    end
    error("unterminated string")
  end
  local function parseArr()
    pos = pos + 1
    local arr = {}
    skip()
    if str:sub(pos, pos) == "]" then pos = pos + 1; return arr end
    while true do
      skip()
      arr[#arr + 1] = parseVal()
      skip()
      local c = str:sub(pos, pos)
      if c == "]" then pos = pos + 1; return arr end
      assert(c == ",", "expected , in array at " .. pos)
      pos = pos + 1
    end
  end
  local function parseObj()
    pos = pos + 1
    local obj = {}
    skip()
    if str:sub(pos, pos) == "}" then pos = pos + 1; return obj end
    while true do
      skip()
      local k = parseStr()
      skip()
      assert(str:sub(pos, pos) == ":", "expected : at " .. pos)
      pos = pos + 1
      skip()
      obj[k] = parseVal()
      skip()
      local c = str:sub(pos, pos)
      if c == "}" then pos = pos + 1; return obj end
      assert(c == ",", "expected , in object at " .. pos)
      pos = pos + 1
    end
  end
  parseVal = function()
    skip()
    local c = str:sub(pos, pos)
    if c == '"' then return parseStr() end
    if c == "[" then return parseArr() end
    if c == "{" then return parseObj() end
    if str:sub(pos, pos + 3) == "true" then pos = pos + 4; return true end
    if str:sub(pos, pos + 4) == "false" then pos = pos + 5; return false end
    if str:sub(pos, pos + 3) == "null" then pos = pos + 4; return NULL end
    local num, nextPos = str:match("^(-?%d+%.?%d*)()", pos)
    assert(num, "bad json at " .. pos .. ": " .. str:sub(pos, pos + 20))
    pos = nextPos
    return tonumber(num)
  end
  local value = parseVal()
  skip()
  assert(pos > #str, "trailing data at " .. pos)
  return value
end

local PREFS = "/data/luaworks/provision/preferences"
local BACKUP = "/data/luaworks/provision/preferences.mode2.bak"

local function prefsText(mode)
  local body = '"accountId":"10365807","authToken":"tok-1","configStale":true,' ..
    '"discoveryServerUri":"https://svcs.myharmony.com/Discovery/Discovery.svc",' ..
    '"email":"owner@example.com","language":"en","name":"Hub","remoteId":20264150,' ..
    '"subscriptions":{},"susChannel":"stable"'
  if mode == nil then
    return "{" .. body .. "}\n"
  end
  return "{" .. body .. ',"mode":' .. mode .. "}\n"
end

local realOs = os

local function loadEnv(opts)
  opts = opts or {}
  local env = {
    blocker = opts.blocker ~= nil and opts.blocker or "1",
    now = opts.now or 1792850000,
    files = opts.files or {},
    stored = opts.stored or {},
    exec = {},
    logs = {},
    resSaves = {},
    digestSaves = 0,
    prefSaves = 0,
    digest = {
      tz = "EST5EDT,M3.2.0,M11.1.0",
      stateVersion = 55,
      configVersion = 55,
      isSetupComplete = false,
      activitySetupState = false,
      syncStatus = 0,
    },
  }
  env.digest.saveStateDigest = function() env.digestSaves = env.digestSaves + 1 end

  -- The stock preference manager: the module's mode follows the file, and
  -- saveAll is common.preferences.saveAll (load, merge, encode, save).
  local pref = { save = noop }
  local function setValues()
    local text = env.files[PREFS]
    local ok, values = pcall(decodeJson, text or "")
    values = ok and type(values) == "table" and values or {}
    pref.mode = values.mode
    pref.accountId = values.accountId
    pref.remoteId = values.remoteId
    pref.email = values.email
    pref.name = values.name
    pref.language = values.language
    pref.discoveryServerUri = values.discoveryServerUri
    pref.environment = type(values.discoveryServerUri) == "string" and
      values.discoveryServerUri:gsub("^.*://", ""):gsub("/Discovery.*$", "") or nil
  end
  pref.setValues = setValues
  pref.saveAll = function(values)
    if opts.saveAllError then error("disk full") end
    env.prefSaves = env.prefSaves + 1
    local current = decodeJson(env.files[PREFS])
    for k, v in pairs(values) do current[k] = v end
    if opts.saveAllDamage then current.accountId = "changed" end
    env.files[PREFS] = encode(current) .. "\n"
    setValues()
  end
  setValues()
  if opts.modeOverride ~= nil then pref.mode = opts.modeOverride end
  env.pref = pref

  package.loaded["os"] = setmetatable({
    time = function(...)
      if select("#", ...) == 0 then return env.now end
      return realOs.time(...)
    end,
    execute = function(cmd)
      env.exec[#env.exec + 1] = cmd
      return 0
    end,
  }, { __index = realOs })

  for _, mod in ipairs({
    "system", "json", "log", "socket.http", "socket",
    "tasks.connectserver.core.engine", "tasks.connectserver.core.utils",
    "tasks.mfg.core.mfgdata", "tasks.hal.core.hbus",
    "tasks.harmonywebservices.core.preferencemanager",
    "tasks.harmonywebservices.core.resourcemanager",
    "tasks.harmonywebservices.core.statedigest",
    "tasks.harmonywebservices.core.session",
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync",
    "tasks.setup.apihandler.firmware",
    "tasks.harmonyengine.apihandler.harmonyengine",
  }) do
    package.loaded[mod] = nil
  end

  package.preload["system"] = function()
    local s = anything()
    rawset(s, "io", {
      open = function(path)
        if env.files[path] ~= nil then
          local body = env.files[path]
          return {
            read = function() return body end,
            seek = function(_, whence) return whence == "end" and #body or 0 end,
            close = noop,
          }
        end
        if path == "/data/codex/cloud_blocker.conf" and env.blocker ~= nil then
          return { read = function() return env.blocker end, close = noop }
        end
        return nil
      end,
    })
    rawset(s, "getFirmwareVersion", function() return "4.15.600" end)
    rawset(s, "uuid", function() return "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee" end)
    rawset(s, "loadDataFile", function(name, folder) return env.files["/data/" .. folder .. "/" .. name] end)
    rawset(s, "fileExists", function(name, folder) return env.files["/data/" .. folder .. "/" .. name] ~= nil end)
    rawset(s, "saveDataFile", function(name, data, folder)
      if opts.failBackup and name:match("%.mode2%.bak$") then return end
      env.files["/data/" .. folder .. "/" .. name] = data
    end)
    if opts.blockingSleep then rawset(s, "blockingSleep", opts.blockingSleep) end
    env.system = s
    return s
  end
  package.preload["json"] = function() return { encode = encode, decode = decodeJson, null = NULL } end
  package.preload["log"] = function()
    local function capture(level)
      return function(...)
        local parts = {}
        for i = 1, select("#", ...) do parts[#parts + 1] = tostring((select(i, ...))) end
        env.logs[#env.logs + 1] = level .. ": " .. table.concat(parts, " ")
      end
    end
    local logger = {
      notice = capture("notice"), warning = capture("warning"), error = capture("error"),
      debug = noop, info = noop,
    }
    return { logger = function() return logger end }
  end
  package.preload["socket.http"] = function() return { request = noop } end
  package.preload["socket"] = function()
    env.socket = opts.socket or anything()
    return env.socket
  end
  package.preload["tasks.hal.core.hbus"] = function()
    if opts.hbus then return opts.hbus end
    return { instance = function() return anything() end }
  end
  package.preload["tasks.connectserver.core.utils"] = function()
    return {
      createResponse = function(cmd, code, msg, data) return { cmd = cmd, code = code, msg = msg, data = data } end,
      fixHbusData = noop,
    }
  end
  package.preload["tasks.connectserver.core.engine"] = function()
    return { registerMessage = noop, processMessage = noop }
  end
  package.preload["tasks.mfg.core.mfgdata"] = function() return { hasNetwork = false } end
  package.preload["tasks.harmonywebservices.core.preferencemanager"] = function() return env.pref end
  package.preload["tasks.harmonywebservices.core.statedigest"] = function()
    return { instance = function() return env.digest end }
  end
  package.preload["tasks.harmonywebservices.core.resourcemanager"] = function()
    local manager = {
      getResource = function(name, fromhal)
        local entry = env.stored[name]
        if not entry then return nil, "indexInfo not available for the resource " .. name end
        if fromhal then return "200", entry.etag end
        if entry.resource == nil then return nil, "could not read " .. name end
        return "200", entry.etag, entry.resource
      end,
      getHubEtag = function(name) return env.stored[name] and env.stored[name].hetag end,
      getEtag = function(name) return env.stored[name] and env.stored[name].etag end,
      isAnySyncInProgress = function()
        return opts.syncing or false
      end,
      saveResource = function(mime, etag, body, name, _, hetag)
        env.resSaves[#env.resSaves + 1] = { name = name }
        env.stored[name] = { etag = etag, hetag = hetag, resource = decodeJson(body), raw = body }
        env.files["/data/resources/" .. name .. ".json"] = body
        return true
      end,
    }
    env.resources = manager
    return manager
  end
  package.preload["tasks.setup.apihandler.firmware"] = function()
    return { processCmdDefault = function() return { code = "506" } end }
  end
  for _, name in ipairs({
    "tasks.harmonywebservices.apihandler.resource",
    "tasks.setup.apihandler.sync",
    "tasks.harmonywebservices.core.session",
    "tasks.harmonyengine.apihandler.harmonyengine",
  }) do
    package.preload[name] = function() return anything() end
  end

  local chunk = assert(loadfile(repoRoot .. "/payload/scripts/netservicestarter.lua"))
  chunk()
  return env
end

local function hasLog(env, needle)
  for _, line in ipairs(env.logs) do
    if line:find(needle, 1, true) then return true end
  end
  return false
end

local function untouched(env, raw)
  return env.files[PREFS] == raw and env.files[BACKUP] == nil and #env.exec == 0 and env.prefSaves == 0
end

local function seeded(env)
  return env.stored.Context ~= nil and env.stored.Settings ~= nil and env.stored.CapabilityList ~= nil
    and env.digest.isSetupComplete == true
end

-- 1. Mode 2, blocker on (the file absent counts as on, as in cloudBlockerEnabled).
local raw2 = prefsText(2)
local before = decodeJson(raw2)
for _, blocker in ipairs({ "1", "on" }) do
  local env = loadEnv({ blocker = blocker, files = { [PREFS] = raw2 } })
  local after = decodeJson(env.files[PREFS])
  check("mode 2, blocker '" .. blocker .. "': the file now holds the number 3",
    after.mode == 3 and env.pref.mode == 3, tostring(after.mode))
  local same = true
  for key, value in pairs(before) do
    if key ~= "mode" and encode(value) ~= encode(after[key]) then same = false end
  end
  check("mode 2, blocker '" .. blocker .. "': account, remote, discovery server and every other value are unchanged",
    same and after.accountId == "10365807" and after.remoteId == 20264150 and after.authToken == "tok-1"
      and after.discoveryServerUri == "https://svcs.myharmony.com/Discovery/Discovery.svc")
  check("mode 2, blocker '" .. blocker .. "': preferences.mode2.bak is the original text, byte for byte",
    env.files[BACKUP] == raw2)
  check("mode 2, blocker '" .. blocker .. "': the hub restarts once, after a delay",
    #env.exec == 1 and env.exec[1]:find("/sbin/reboot", 1, true) ~= nil and env.exec[1]:find("sleep", 1, true) ~= nil,
    table.concat(env.exec, " | "))
  check("mode 2, blocker '" .. blocker .. "': logged with a notice",
    hasLog(env, "notice: codex hub setup: mode 2 changed to 3"))
  check("mode 2, blocker '" .. blocker .. "': the #300 seeding then ran on mode 3",
    seeded(env), "Context=" .. tostring(env.stored.Context) .. " complete=" .. tostring(env.digest.isSetupComplete))
end
do
  local env = loadEnv({ blocker = nil, files = { [PREFS] = raw2 } })
  check("mode 2, no cloud_blocker.conf (the default is on): repaired",
    decodeJson(env.files[PREFS]).mode == 3 and #env.exec == 1)
end

-- 2. Mode 2, blocker off or Melodious off: not touched, and nothing seeded.
for _, value in ipairs({ "0", "off", "false", "disabled", "allow" }) do
  local env = loadEnv({ blocker = value, files = { [PREFS] = raw2 } })
  check("mode 2, blocker '" .. value .. "': preferences, backup and restart untouched",
    untouched(env, raw2))
  check("mode 2, blocker '" .. value .. "': nothing seeded", env.stored.Context == nil and #env.resSaves == 0)
end
do
  local env = loadEnv({ files = { [PREFS] = raw2, ["/etc/melodious-off"] = "" } })
  check("mode 2, Melodious off: untouched", untouched(env, raw2) and #env.resSaves == 0)
end

-- 3. Mode 3 (the #300 case): never rewritten, seeding as before.
do
  local raw3 = prefsText(3)
  local env = loadEnv({ files = { [PREFS] = raw3 } })
  check("mode 3: preferences, backup and restart untouched", untouched(env, raw3))
  check("mode 3: the #300 seeding still runs", seeded(env))
end

-- 4. The hub doctor's mode rule (Sprint 3): every mode a hub with an account
-- can't serve a remote from is moved to the number 3 the same way, each with
-- its own backup name. Stock handlePimentoProvision accepts only 2 or 3 on a
-- hub, and the remote's autoProvisionFromHub refuses anything but the number 3.
for _, case in ipairs({
  { label = "mode 1", text = prefsText(1), backup = "preferences.mode1.bak" },
  { label = "mode 0", text = prefsText(0), backup = "preferences.mode0.bak" },
  { label = "mode 4", text = prefsText(4), backup = "preferences.mode4.bak" },
  { label = "mode \"3\" (text)", text = prefsText('"3"'), backup = "preferences.modetext3.bak" },
  { label = "no mode", text = prefsText(nil), backup = "preferences.modeunset.bak" },
}) do
  local env = loadEnv({ files = { [PREFS] = case.text } })
  local after = decodeJson(env.files[PREFS])
  local same = true
  for key, value in pairs(decodeJson(case.text)) do
    if key ~= "mode" and encode(value) ~= encode(after[key]) then same = false end
  end
  check(case.label .. ": moved to the number 3, everything else kept",
    after.mode == 3 and type(after.mode) == "number" and same, tostring(after.mode))
  check(case.label .. ": " .. case.backup .. " is the original text",
    env.files["/data/luaworks/provision/" .. case.backup] == case.text)
  check(case.label .. ": restarts once and logs the hub doctor rule",
    #env.exec == 1 and hasLog(env, "codex hub doctor: mode:"))
end
-- Shapes the doctor leaves alone.
for _, case in ipairs({
  { label = "mode \"2\" (text)", text = prefsText('"2"') },
  { label = "mode 7", text = prefsText(7) },
}) do
  local env = loadEnv({ files = { [PREFS] = case.text } })
  check(case.label .. ": preferences, backup and restart untouched", untouched(env, case.text))
  check(case.label .. ": nothing seeded", env.stored.Context == nil)
end
do
  -- No account id: the account rule adds the local one first, then the mode
  -- rule moves mode 0 to 3, with one restart for both.
  local text = prefsText(0):gsub('"accountId":"10365807",', "")
  local env = loadEnv({ files = { [PREFS] = text } })
  local after = decodeJson(env.files[PREFS])
  check("no account id: hub-local-<remoteId> added, mode 0 moved to 3, one restart",
    after.accountId == "hub-local-20264150" and after.mode == 3 and #env.exec == 1 and
    env.files["/data/luaworks/provision/preferences.account.bak"] == text, tostring(after.accountId))
  local three = prefsText(3)
  local env3 = loadEnv({ files = { [PREFS] = three } })
  check("an account id that exists is never replaced",
    decodeJson(env3.files[PREFS]).accountId == "10365807" and
    env3.files["/data/luaworks/provision/preferences.account.bak"] == nil)
  local noRemote = prefsText(3):gsub('"accountId":"10365807",', ""):gsub('"remoteId":20264150,', "")
  local envR = loadEnv({ files = { [PREFS] = noRemote } })
  check("no account id and no remote id: untouched", untouched(envR, noRemote))
  local env1 = loadEnv({ blocker = "0", files = { [PREFS] = prefsText(4) } })
  check("mode 4, blocker off: untouched", untouched(env1, prefsText(4)))
end
do
  local env = loadEnv({ files = {}, modeOverride = 2 })
  check("mode 2 in memory but no preferences file: untouched, no restart",
    env.files[BACKUP] == nil and #env.exec == 0 and env.prefSaves == 0)
  local garbled = "{not json"
  local env2 = loadEnv({ files = { [PREFS] = garbled }, modeOverride = 2 })
  check("mode 2 in memory but the file is not JSON: untouched, no restart",
    env2.files[PREFS] == garbled and env2.files[BACKUP] == nil and #env2.exec == 0 and env2.prefSaves == 0)
  local stale = prefsText(3)
  local env3 = loadEnv({ files = { [PREFS] = stale }, modeOverride = 2 })
  check("mode 2 in memory but the file says 3: untouched, no restart",
    env3.files[PREFS] == stale and env3.files[BACKUP] == nil and #env3.exec == 0 and env3.prefSaves == 0)
end

-- 4b. The hub doctor's session rule: a setup session left open (Type 1)
-- keeps isSetupComplete false at every boot. Type becomes 0 after a copy.
do
  local raw = '{"SetupSession":{"Type":1,"Client":"app"},"Name":"Hub","AccountId-":10365807}'
  local env = loadEnv({ files = { [PREFS] = prefsText(3), ["/data/resources/Context.json"] = raw },
    stored = { Context = { etag = "e1", hetag = "3", resource = decodeJson(raw) } } })
  local ctx = env.stored.Context.resource
  check("session Type 1: set to 0, the rest of Context kept",
    ctx.SetupSession.Type == 0 and ctx.SetupSession.Client == "app" and ctx.Name == "Hub" and ctx["AccountId-"] == 10365807)
  check("session Type 1: Context.json.doctor.bak is the original text",
    env.files["/data/resources/Context.json.doctor.bak"] == raw)
  check("session Type 1: logged as a hub doctor rule", hasLog(env, "codex hub doctor: session:"))
  local env0 = loadEnv({ files = { [PREFS] = prefsText(3), ["/data/resources/Context.json"] = '{"SetupSession":{"Type":0}}' },
    stored = { Context = { etag = "e1", resource = { SetupSession = { Type = 0 } } } } })
  check("session Type 0: untouched", env0.files["/data/resources/Context.json.doctor.bak"] == nil)
end

-- 5. A sync running: not touched.
do
  local env = loadEnv({ files = { [PREFS] = raw2 }, syncing = true })
  check("mode 2 while a sync runs: untouched", untouched(env, raw2))
end

-- 6. A backup from an earlier repair is kept as preferences.mode2.bak.1.
do
  local old = prefsText(2):gsub("Hub", "Older")
  local env = loadEnv({ files = { [PREFS] = raw2, [BACKUP] = old } })
  check("an older preferences.mode2.bak moves to .bak.1, never overwritten unseen",
    env.files[BACKUP .. ".1"] == old and env.files[BACKUP] == raw2 and decodeJson(env.files[PREFS]).mode == 3)
end

-- 7. Failures leave the hub as it was and do not restart it.
do
  local env = loadEnv({ files = { [PREFS] = raw2 }, failBackup = true })
  check("no copy could be kept: preferences untouched, no restart",
    env.files[PREFS] == raw2 and env.prefSaves == 0 and #env.exec == 0 and hasLog(env, "could not keep a copy"))
  local env2 = loadEnv({ files = { [PREFS] = raw2 }, saveAllError = true })
  check("saving mode 3 failed: the original text is back, no restart",
    env2.files[PREFS] == raw2 and #env2.exec == 0 and env2.pref.mode == 2 and hasLog(env2, "preferences put back"))
  local env3 = loadEnv({ files = { [PREFS] = raw2 }, saveAllDamage = true })
  check("the read back shows another value changed: the original text is back, no restart",
    env3.files[PREFS] == raw2 and #env3.exec == 0 and env3.pref.mode == 2 and hasLog(env3, "preferences put back"))
end

-- 8. After the repair the next boot finds mode 3 and does nothing more (no loop).
do
  local env = loadEnv({ files = { [PREFS] = raw2 } })
  local repaired = env.files[PREFS]
  local next = loadEnv({ files = { [PREFS] = repaired, [BACKUP] = env.files[BACKUP] } })
  check("the boot after the repair touches nothing and does not restart again",
    next.files[PREFS] == repaired and next.files[BACKUP] == raw2 and #next.exec == 0 and next.prefSaves == 0
      and next.files[BACKUP .. ".1"] == nil)
end

-- 9. Doctor reboot cap: if something undoes the repair on every boot, at most
-- one doctor reboot happens per hour; nothing needing a restart is modified.
do
  local REBOOT_REC = "/data/codex/hub-doctor-reboot"
  local t0 = 1792850000
  local boot1 = loadEnv({ now = t0, files = { [PREFS] = raw2 } })
  check("reboot cap boot 1: repairs mode 2, records reboot, queues one restart",
    decodeJson(boot1.files[PREFS]).mode == 3 and #boot1.exec == 1 and type(boot1.files[REBOOT_REC]) == "string")

  -- Simulate an external change undoing preferences back to mode 2 on boot 2 (120 s later).
  local boot2Files = { [PREFS] = raw2, [BACKUP] = boot1.files[BACKUP], [REBOOT_REC] = boot1.files[REBOOT_REC] }
  local boot2 = loadEnv({ now = t0 + 120, files = boot2Files })
  check("reboot cap boot 2 (undone after 120 s): no reboot, preferences untouched, no .bak.1",
    #boot2.exec == 0 and boot2.prefSaves == 0 and boot2.files[PREFS] == raw2 and boot2.files[BACKUP .. ".1"] == nil and
    hasLog(boot2, "didn't stick"))

  -- Still undone on boot 3 (3599 s total): still no reboot, nothing applied.
  local boot3 = loadEnv({ now = t0 + 3599, files = { [PREFS] = raw2, [BACKUP] = boot1.files[BACKUP], [REBOOT_REC] = boot1.files[REBOOT_REC] } })
  check("reboot cap boot 3 (3599 s): still capped at one reboot per hour",
    #boot3.exec == 0 and boot3.prefSaves == 0 and boot3.files[PREFS] == raw2)

  -- Un-synced Jan 1 1970 clock resetting below prior uptime on reboot (t = 40 -> t = 15): still capped!
  local unsynced1 = loadEnv({ now = 40, files = { [PREFS] = raw2 } })
  local unsynced2 = loadEnv({ now = 15, files = { [PREFS] = raw2, [REBOOT_REC] = unsynced1.files[REBOOT_REC] } })
  check("reboot cap pre-NTP clock reset (40 -> 15): still capped at one reboot",
    #unsynced1.exec == 1 and #unsynced2.exec == 0 and unsynced2.prefSaves == 0)

  -- Past 1 hour (3601 s): cap lifts and allows one more doctor repair & reboot.
  local boot4 = loadEnv({ now = t0 + 3601, files = { [PREFS] = raw2, [BACKUP] = boot1.files[BACKUP], [REBOOT_REC] = boot1.files[REBOOT_REC] } })
  check("reboot cap boot 4 (3601 s later): cap lifts, repairs and reboots once",
    #boot4.exec == 1 and decodeJson(boot4.files[PREFS]).mode == 3)
end

-- 10. HAL socket timeout & auto-reconnect guard (#567/Sprint 3 follow-up):
-- bounds persistent 127.0.0.1:16716 receives by command type and reconnects
-- on the next send so a wedged HAL cannot hang config_new for >90 s.
do
  local created = {}
  local recvQueue = {}
  local function makeTcpSock()
    local peer = { closed = false, sent = {} }
    local sock = { _peer = peer, _timeout = nil }
    sock.settimeout = function(self, t)
      assert(type(t) == "number", "settimeout must never be called with nil")
      self._timeout = t * 1000
      return 1
    end
    sock.connect = function(self, addr, port)
      self.connectedAddr, self.connectedPort = addr, port
      self.connectTimeoutMs = self._timeout
      return 1
    end
    sock.send = function(self, data)
      self._peer.sent[#self._peer.sent + 1] = data
      return #data
    end
    sock.receive = function(self)
      self.recvTimeouts = self.recvTimeouts or {}
      self.recvTimeouts[#self.recvTimeouts + 1] = { timeout = self._timeout, peer = self._peer }
      local item = table.remove(recvQueue, 1)
      if item then return item[1], item[2], item[3] end
      return "ok", nil
    end
    sock.close = function(self)
      self._peer.closed = true
      return 1
    end
    created[#created + 1] = sock
    return sock
  end

  local sockMod = { tcp = makeTcpSock, bind = noop, udp = noop, dns = { toip = noop } }
  local env = loadEnv({ files = { [PREFS] = prefsText(3) }, socket = sockMod })

  -- Boot probe socket uses explicit settimeout(1); "timeout" must pass through.
  local probe = env.socket.tcp()
  probe:connect("127.0.0.1", 16716)
  probe:settimeout(1)
  recvQueue = { { nil, "timeout" } }
  local pData, pErr = probe:receive("*b")
  check("HAL guard preserves explicit settimeout(1) boot probe timeout",
    pData == nil and pErr == "timeout" and probe._timeout == 1000)

  -- Persistent transaction socket: no settimeout() call, receives default to 5000 ms.
  local sock = env.socket.tcp()
  sock:connect("127.0.0.1", 16716)
  sock:send('{"id":1,"cmd":"sys.led","data":{"action":"config_success"}}')
  recvQueue = { { nil, "timeout" } }
  local d1, e1 = sock:receive("*b")
  check("HAL guard converts hung sys.led timeout after 5000 ms to nil, 'closed' and restores _timeout",
    d1 == nil and e1 == "closed" and sock._timeout == nil and
    sock.recvTimeouts[1].timeout == 5000 and hasLog(env, "timed out after 5000 ms (sys.led)"))

  -- Even after hal.main calls sock:close(), next send reconnects and sends \x01 handshake.
  sock:close()
  local oldPeer = sock._peer
  sock:send("hdr")
  sock:send('{"id":2,"cmd":"rf.info"}')
  recvQueue = { { '{"code":200}', nil } }
  local d2, e2 = sock:receive("*b")
  check("HAL guard transparently reconnects on next send after timeout/close",
    #created == 3 and sock._peer ~= oldPeer and created[3].connectTimeoutMs == 2000 and
    sock._peer.sent[1] == string.char(1) and sock._peer.sent[2] == "hdr" and
    sock._peer.sent[3] == '{"id":2,"cmd":"rf.info"}' and d2 == '{"code":200}' and e2 == nil and
    sock.recvTimeouts[2].timeout == 5000)

  -- Long/interactive commands: ir.cap & rf.pairing stay unlimited; timeout:45000 gets +10s headroom.
  sock:send('{"id":3,"cmd":"ir.cap"}')
  sock:receive("*b")
  sock:send('{"id":4,"cmd":"rf.pairing"}')
  sock:receive("*b")
  sock:send('{"id":5,"cmd":"hot.1.proxy.resource?get","timeout":45000}')
  sock:receive("*b")
  sock:send('{"id":6,"cmd":"rf.info"}')
  sock:receive("*b")
  check("HAL guard leaves ir.cap/rf.pairing unlimited, adds 10s to explicit timeouts, resets for rf.info",
    sock.recvTimeouts[3].timeout == nil and sock.recvTimeouts[4].timeout == nil and
    sock.recvTimeouts[5].timeout == 55000 and sock.recvTimeouts[6].timeout == 5000)

  -- Boot probe when HAL is down escapes retry loop after 5 "closed" receives.
  local halDown = true
  local downSockMod = {
    tcp = function()
      local s = makeTcpSock()
      s.connect = function(self, addr, port)
        if halDown then return nil, "connection refused" end
        self.connectedAddr, self.connectedPort = addr, port
        self.connectTimeoutMs = self._timeout
        return 1
      end
      return s
    end,
    bind = noop, udp = noop, dns = { toip = noop },
  }
  local sleepCalls = 0
  local hbusLog = {}
  local fakeHbus
  fakeHbus = {
    instance = function(self) return self end,
    command = function(self, cmd)
      hbusLog[#hbusLog + 1] = "cmd:" .. cmd
      if cmd == "outer" then
        -- While outer command is in flight, a re-entrant notify/command sees halTxnBusy
        -- via coroutine yield; simulate a second fiber waiting inside blockingSleep once.
        local co = coroutine.create(function() fakeHbus:notify("d", "n", {}) end)
        assert(coroutine.resume(co))
        assert(coroutine.status(co) == "suspended")
        -- prevCmd abort bypasses mutex without waiting on blockingSleep.
        self.prevCmd = cmd
        local abortRes = fakeHbus:command("abort")
        self.prevCmd = nil
        hbusLog[#hbusLog + 1] = "co_after_outer"
        return abortRes, co
      end
      return cmd
    end,
    notify = function(self, _, name)
      hbusLog[#hbusLog + 1] = "notify:" .. name
      return true
    end,
  }
  local envDown = loadEnv({
    now = 100,
    files = { [PREFS] = prefsText(3) },
    socket = downSockMod,
    hbus = fakeHbus,
    blockingSleep = function()
      sleepCalls = sleepCalls + 1
      coroutine.yield()
    end,
  })
  local downProbe = envDown.socket.tcp()
  local connOk = downProbe:connect("127.0.0.1", 16716)
  downProbe:settimeout(1)
  local errs = {}
  for i = 1, 5 do
    local _, e = downProbe:receive("*b")
    errs[i] = e
  end
  check("HAL guard escapes HAL boot retry loop on 5th closed probe with 'timeout'",
    connOk == 1 and errs[1] == "closed" and errs[4] == "closed" and errs[5] == "timeout")

  -- Persistent socket when HAL is down fails fast, throttles reconnect for 5s, then recovers.
  local pSock = envDown.socket.tcp()
  pSock:connect("127.0.0.1", 16716)
  local beforeCount = #created
  pSock:send('{"id":1,"cmd":"sys.led"}') -- attempt at t=100 (fails)
  local after1 = #created
  local rD1, rE1 = pSock:receive("*b")
  envDown.now = 103
  pSock:send('{"id":2,"cmd":"rf.info"}') -- throttled (<5s), no new socket attempt
  local afterThrottled = #created
  envDown.now = 106
  halDown = false
  pSock:send('{"id":3,"cmd":"rf.info"}') -- >=5s elapsed and HAL back -> reconnects!
  local afterRecovered = #created
  local rD2, rE2 = pSock:receive("*b")
  check("HAL guard fails fast while HAL is down, throttles <5s, and reconnects once HAL returns",
    after1 == beforeCount + 1 and rD1 == nil and rE1 == "closed" and
    afterThrottled == after1 and afterRecovered == after1 + 1 and
    rD2 == "ok" and rE2 == nil)

  -- hbus.command and hbus.notify serialize via blockingSleep while prevCmd bypasses cleanly.
  local outerRes, blockedCo = fakeHbus:command("outer")
  local coDone, coErr = coroutine.resume(blockedCo)
  check("HAL guard serializes concurrent hbus calls via blockingSleep and allows prevCmd bypass",
    outerRes == "abort" and sleepCalls >= 1 and coDone and coErr == nil and
    hbusLog[1] == "cmd:outer" and hbusLog[2] == "cmd:abort" and
    hbusLog[3] == "co_after_outer" and hbusLog[4] == "notify:n",
    table.concat(hbusLog, ","))
end

print(string.format("%d/%d checks passed", count - failures, count))
if failures > 0 then os.exit(1) end
