-- LuaJIT regression tests for #219: never-activated Harmony Ultimate (skin 100)
-- offline first sync on a FRESH_HUB_ACTIVATION hub, plus proof that Touch
-- (skin 99) and Elite/950 (skins 111/112) behaviour is unchanged.
--
-- Exercises payload/scripts/netservicestarter.lua directly against fixture
-- stubs modelled on re/luaworks (hub 4.15.600) and re/touch-fw (remote 4.15.330).
-- Also checks the #278 provisioning notices without changing stock replies or setup.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-ultimate-test.lua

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

-- Minimal JSON encoder + decoder sufficient for firmware/resource fixtures.
local function encode(v)
  local t = type(v)
  if t == "string" then return '"' .. v:gsub('[%c"\\]', function(c) return string.format("\\u%04x", c:byte()) end) .. '"' end
  if t == "number" or t == "boolean" then return tostring(v) end
  if t ~= "table" then return "null" end
  if #v > 0 or next(v) == nil then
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
        if esc == "u" then
          local hex = str:sub(pos + 1, pos + 4)
          out[#out + 1] = string.char(tonumber(hex, 16) % 256)
          pos = pos + 5
        else
          local map = { ['"'] = '"', ['\\'] = '\\', ['/'] = '/', n = '\n', r = '\r', t = '\t' }
          out[#out + 1] = map[esc] or esc
          pos = pos + 1
        end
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
    if str:sub(pos, pos + 3) == "null" then pos = pos + 4; return nil end
    local num, nextPos = str:match("^(-?%d+%.?%d*)()", pos)
    assert(num, "bad json at " .. pos .. ": " .. str:sub(pos, pos + 20))
    pos = nextPos
    return tonumber(num)
  end
  return parseVal()
end

local realOs = os

local function loadEnv(opts)
  opts = opts or {}
  local env = {
    blocker = opts.blocker ~= nil and opts.blocker or "1",
    now = opts.now or 1792850000,
    files = opts.files or {},
    stored = opts.stored or {},
    handlers = {},
    nativeFwCalls = {},
    logs = {},
    resSaves = {},
    digestSaves = 0,
    setupUpdates = 0,
    digest = {
      tz = "EST5EDT,M3.2.0,M11.1.0",
      stateVersion = opts.stateVersion or 55,
      configVersion = opts.configVersion or 55,
      isSetupComplete = opts.isSetupComplete == true,
      activitySetupState = false,
      syncStatus = 0,
    },
    pref = {
      mode = opts.mode,
      remoteId = opts.remoteId,
      accountId = opts.accountId,
      name = opts.name,
      email = opts.email,
      language = opts.language,
      save = noop,
    },
  }
  if opts.contentVersion ~= nil then
    env.digest.contentVersion = opts.contentVersion
  end
  env.digest.saveStateDigest = function()
    env.digestSaves = env.digestSaves + 1
  end

  package.loaded["os"] = setmetatable({
    time = function(...)
      if select("#", ...) == 0 then return env.now end
      return realOs.time(...)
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
      env.files["/data/" .. folder .. "/" .. name] = data
      env.dataSaves = (env.dataSaves or 0) + 1
    end)
    return s
  end
  package.preload["json"] = function() return { encode = encode, decode = decodeJson, null = {} } end
  package.preload["log"] = function()
    local function capture(level)
      return function(text)
        env.logs[#env.logs + 1] = level .. ": " .. text
      end
    end
    local logger = {
      notice = capture("notice"), warning = capture("warning"), error = capture("error"),
      debug = noop, info = noop,
    }
    return { logger = function() return logger end }
  end
  package.preload["socket.http"] = function() return { request = noop } end
  package.preload["socket"] = function() return anything() end
  package.preload["tasks.hal.core.hbus"] = function() return { instance = function() return anything() end } end
  package.preload["tasks.connectserver.core.utils"] = function()
    return {
      createResponse = function(cmd, code, msg, data, identity, binary)
        return { cmd = cmd, code = code, msg = msg, data = data, identity = identity, binary = binary }
      end,
      fixHbusData = noop,
    }
  end
  package.preload["tasks.connectserver.core.engine"] = function()
    env.engine = {
      registerMessage = function(mime, _, fn) env.handlers[mime] = fn end,
      processMessage = opts.stockProcessMessage,
    }
    return env.engine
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
        if opts.syncCheckError then error("sync lookup failed") end
        return opts.syncing or false
      end,
      saveResource = function(mime, etag, body, name, _, hetag)
        if opts.failSave and opts.failSave[name] then
          return false, "disk full"
        end
        env.resSaves[#env.resSaves + 1] = {
          mime = mime, etag = etag, body = body, name = name, hetag = hetag
        }
        local decoded = type(body) == "string" and decodeJson(body) or body
        env.stored[name] = { etag = etag, hetag = hetag, resource = decoded, raw = body }
        env.files["/data/resources/" .. name .. ".json"] = type(body) == "string" and body or encode(body)
        return true
      end,
    }
    if opts.stockUpdateSetUpSession then
      -- Stock makes this call during the engine's boot compatibility check and
      -- after a successful sync. It doesn't persist the digest in this function.
      manager.updateSetUpSession = function()
        env.setupUpdates = env.setupUpdates + 1
        local _, _, context = manager.getResource("Context")
        env.digest.isSetupComplete = context ~= nil
          and context.SetupSession ~= nil and context.SetupSession.Type == 0
      end
    end
    env.resources = manager
    return manager
  end
  package.preload["tasks.setup.apihandler.firmware"] = function()
    return {
      processCmdDefault = function(cmd, verb, params)
        env.nativeFwCalls[#env.nativeFwCalls + 1] = { cmd = cmd, verb = verb, params = params }
        return { cmd = cmd, code = "506", msg = '["Wi-Fi is not available"]', native = true }
      end,
    }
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

-- Exact replica of the remote's firmwareCheckCallback decision tree from
-- re/touch-fw appscommon/harmony.lua:5332-5388.
local function simulateRemoteFirmwareCallback(susReply, fwReply)
  local remoteData = susReply and susReply.data or nil
  local hubData = fwReply and (type(fwReply.data) == "string" and decodeJson(fwReply.data) or fwReply.data) or nil
  if not remoteData or not hubData then
    return "aborted"
  end
  if not remoteData.canUpdateOta and not hubData.canUpdateOta then
    if remoteData.isCritical == true and remoteData.canUpdateOta == false then
      return "myharmony_screen"
    end
    if remoteData.status == 0 and hubData.status == 0 then
      return "resync_auto"
    end
    return "stalled"
  end
  return "ota_branch"
end

-- 1. Never-activated Harmony Ultimate (skin 100) on a FRESH_HUB_ACTIVATION hub:
--    has ActivityList/DeviceList/MapList/FunctionList/ProtocolList/AutomationConfig,
--    no Context/Settings/CapabilityList, isSetupComplete=false, mode=3.
local fresh = loadEnv({
  mode = 3,
  remoteId = 20264150,
  accountId = "hub2-local-20261111",
  name = "Hub 2",
  email = "hub2@local",
  language = "en",
  isSetupComplete = false,
  stored = {
    ActivityList = { etag = '"a1"', hetag = "1", resource = { Activities = {} } },
    DeviceList = { etag = '"d1"', hetag = "1", resource = { DevicesWithFeatures = {} } },
    MapList = { etag = '"m1"', hetag = "1", resource = { ButtonMaps = {} } },
    FunctionList = { etag = '"f1"', hetag = "1", resource = { FunctionMaps = {} } },
    ProtocolList = { etag = '"p1"', hetag = "1", resource = { Protocols = {} } },
    AutomationConfig = { etag = '"ac1"', hetag = "1", resource = { id = "20264150" } },
  },
})

check("fresh mode-3 hub: statedigest isSetupComplete is flipped to true and persisted",
  fresh.digest.isSetupComplete == true and fresh.digestSaves == 1,
  "isSetupComplete=" .. tostring(fresh.digest.isSetupComplete) .. " saves=" .. tostring(fresh.digestSaves))

check("fresh mode-3 hub: Context seeded with SetupSession.Type=0 and hyphenated Language",
  fresh.stored.Context ~= nil and
  type(fresh.stored.Context.resource.SetupSession) == "table" and
  fresh.stored.Context.resource.SetupSession.Type == 0 and
  fresh.stored.Context.resource.Language == "en-US" and
  type(fresh.stored.Context.resource["HouseholdId-"]) == "number" and
  fresh.stored.Context.resource["HouseholdId-"] > 0,
  encode(fresh.stored.Context and fresh.stored.Context.resource))

check("fresh mode-3 hub: Settings seeded so remote syncJuniperWithHub does not 404",
  fresh.stored.Settings ~= nil and
  type(fresh.stored.Settings.resource.Settings) == "table" and
  #fresh.stored.Settings.resource.Settings >= 10,
  encode(fresh.stored.Settings))

check("fresh mode-3 hub: CapabilityList seeded on disk for hot.1.data.resource",
  fresh.stored.CapabilityList ~= nil and
  fresh.files["/data/resources/CapabilityList.json"] == '{"MaxActivities":null,"Capabilities":[]}',
  tostring(fresh.files["/data/resources/CapabilityList.json"]))

local getResource = fresh.handlers["proxy.resource?get"]
local fwCheck = fresh.handlers["setup.firmware?check"]
check("setup.firmware?check guard is registered while other firmware commands remain stock",
  type(fwCheck) == "function" and
  fresh.handlers["setup.firmware"] == nil and
  fresh.handlers["harmony.firmware"] == nil)

if type(fwCheck) == "function" then
  -- Exact Ultimate (skin 100) handshake: sus://product/100/... then setup.firmware?check.
  local ultSus = getResource("proxy.resource?get", nil, {
    uri = "sus://product/100/unit/UNIT100/image/latest/SysBuild=4.15.330",
  })
  check("Ultimate (skin 100) sus:// returns stock no-update packageInfo (status=0, no canUpdateOta/isCritical)",
    ultSus.code == "200" and type(ultSus.data) == "table" and
    ultSus.data.status == 0 and ultSus.data.name == "base" and
    ultSus.data.productId == "100" and ultSus.data.currentVersion == "4.15.330" and
    ultSus.data.canUpdateOta == nil and ultSus.data.isCritical == nil,
    encode(ultSus))

  local ultFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
  local ultFwBody = type(ultFw.data) == "string" and decodeJson(ultFw.data) or nil
  check("Ultimate (skin 100) setup.firmware?check returns stock no-update JSON (status=0, packages={})",
    ultFw.code == "200" and type(ultFwBody) == "table" and
    ultFwBody.status == 0 and ultFwBody.currentVersion == "4.15.600" and
    ultFw.data:find('"packages":{}', 1, true) ~= nil and #fresh.nativeFwCalls == 0,
    encode(ultFw))

  check("Ultimate remote firmwareCheckCallback proceeds directly to resync('auto') (no myharmony trap)",
    simulateRemoteFirmwareCallback(ultSus, ultFw) == "resync_auto",
    simulateRemoteFirmwareCallback(ultSus, ultFw))

  -- Verify all 9 resources pulled by syncJuniperWithHub succeed (a missing
  -- InstallerInfo answers 304 "nothing here"; the remote's engine treats any
  -- non-200 as no installer info, #300).
  local pullUris = {
    { uri = "harmony://Account/hub2-local-20261111/ActivityList", expect = "200" },
    { uri = "harmony://Account/hub2-local-20261111/DeviceList", expect = "200" },
    { uri = "harmony://Account/hub2-local-20261111/MapList?excludeFunctionMaps=true", expect = "200" },
    { uri = "harmony://Remote/20264150/Context", expect = "200" },
    { uri = "harmony://Account/hub2-local-20261111/Remote/20264150/Settings", expect = "200" },
    { uri = "dynamite://HomeAutomationService/Config/harmony://Account/hub2-local-20261111", expect = "200" },
    { uri = "harmony://Account/hub2-local-20261111/ProtocolList", expect = "200" },
    { uri = "harmony://Account/hub2-local-20261111/InstallerInfo", expect = "304" },
    { uri = "harmony://Account/hub2-local-20261111/CapabilityList", expect = "200" },
  }
  local allPullOk = true
  for _, item in ipairs(pullUris) do
    local reply = getResource("proxy.resource?get", nil, { uri = item.uri })
    if not (reply and reply.code == "200" and reply.data and reply.data.code == item.expect) then
      allPullOk = false
      print("  pull mismatch for " .. item.uri .. ": " .. encode(reply))
    end
  end
  check("all 9 resources pulled by Ultimate setup.sync?begin resolve as expected", allPullOk)

  local mapList = {
    ButtonMaps = {{
      __type = "DeviceButtonMap", ButtonMapIdentifier = "16417Device10",
      ["ButtonMapId-"] = 52944090, ["DeviceId-"] = 10,
      MelodiousDeviceKeyOverrides = { Menu = "InputHDMI1", Info = false },
      Buttons = {{ __type = "HardRemoteButton", ButtonKey = "Menu",
        ButtonAction = { __type = "ButtonCommandAction", ["DeviceId-"] = 10, CommandName = "InputHDMI1" } }},
    }},
  }
  fresh.stored.MapList = { etag = '"m2"', hetag = "2", resource = mapList }
  local mapReply = getResource("proxy.resource?get", nil, {
    uri = "harmony://Account/hub2-local-20261111/MapList?excludeFunctionMaps=true", encode = true, etag = '"m1"',
  })
  check("Touch MapList pull carries assigned and cleared overrides in the resource unchanged",
    mapReply.data.code == "200" and mapReply.data.etag == '"m2"' and mapReply.data.resource == encode(mapList) and
      encode(fresh.stored.MapList.resource) == encode(mapList))

  -- Single-use token: a second setup.firmware?check without a new skin-100 sus:// falls back to stock.
  local secondFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
  check("second setup.firmware?check without fresh skin-100 sus:// defers to stock handler",
    secondFw.native == true and secondFw.code == "506" and #fresh.nativeFwCalls == 1,
    encode(secondFw))

  -- Touch (skin 99) behaviour MUST NOT change: sus:// -> 304, setup.firmware?check -> stock 506!
  local touchSus = getResource("proxy.resource?get", nil, {
    uri = "sus://product/99/unit/TOUCH99/image/latest/SysBuild=4.15.330",
  })
  check("Touch (skin 99) sus:// unchanged: still bare 304",
    touchSus.code == "200" and touchSus.data.code == "304" and touchSus.data.status == nil,
    encode(touchSus))
  local touchFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
  check("Touch (skin 99) setup.firmware?check unchanged: defers to stock handler (506)",
    touchFw.native == true and touchFw.code == "506" and #fresh.nativeFwCalls == 2,
    encode(touchFw))

  -- Elite (skin 111) and 950 (skin 112) behaviour MUST NOT change!
  for _, skin in ipairs({ "111", "112" }) do
    local s = getResource("proxy.resource?get", nil, {
      uri = "sus://product/" .. skin .. "/unit/U" .. skin .. "/image/latest/SysBuild=4.15.330",
    })
    check("Elite/950 (skin " .. skin .. ") sus:// unchanged: still bare 304",
      s.code == "200" and s.data.code == "304" and s.data.status == nil, encode(s))
    local before = #fresh.nativeFwCalls
    local f = fwCheck("setup.firmware?check", "check", { package = { "base" } })
    check("Elite/950 (skin " .. skin .. ") setup.firmware?check unchanged: defers to stock handler",
      f.native == true and f.code == "506" and #fresh.nativeFwCalls == before + 1, encode(f))
  end

  -- Interleaving: Ultimate sus:// followed by Touch sus:// cancels the Ultimate token!
  getResource("proxy.resource?get", nil, { uri = "sus://product/100/unit/U100/image/latest/SysBuild=4.15.330" })
  getResource("proxy.resource?get", nil, { uri = "sus://product/99/unit/U99/image/latest/SysBuild=4.15.330" })
  local before = #fresh.nativeFwCalls
  local afterInterleave = fwCheck("setup.firmware?check", "check", { package = { "base" } })
  check("Touch sus:// clears a pending Ultimate token so Touch still gets stock 506",
    afterInterleave.native == true and #fresh.nativeFwCalls == before + 1, encode(afterInterleave))

  -- Expired window (> 60s): falls back to stock.
  getResource("proxy.resource?get", nil, { uri = "sus://product/100/unit/U100/image/latest/SysBuild=4.15.330" })
  fresh.now = fresh.now + 61
  before = #fresh.nativeFwCalls
  local expiredFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
  check("expired Ultimate sus:// token (>60s) defers to stock handler",
    expiredFw.native == true and #fresh.nativeFwCalls == before + 1, encode(expiredFw))

  -- Cloud blocker OFF: defers to stock even for skin 100.
  fresh.blocker = "0"
  getResource("proxy.resource?get", nil, { uri = "sus://product/100/unit/U100/image/latest/SysBuild=4.15.330" })
  before = #fresh.nativeFwCalls
  local blockerOffFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
  check("cloud blocker off: setup.firmware?check defers to stock handler",
    blockerOffFw.native == true and #fresh.nativeFwCalls == before + 1, encode(blockerOffFw))

  -- Reviewer finding 1: other remote resource -> Ultimate resource -> other remote fw check -> Ultimate fw check
  -- on the same/unspecified peer must NEVER give Touch (99), Elite (111), or 950 (112) the Ultimate's 200!
  fresh.blocker = "1"
  for _, skin in ipairs({ "99", "111", "112" }) do
    fresh.now = fresh.now + 120
    local otherSus = getResource("proxy.resource?get", nil, {
      uri = "sus://product/" .. skin .. "/unit/OTHER" .. skin .. "/image/latest/SysBuild=4.15.330",
    })
    local ultSus2 = getResource("proxy.resource?get", nil, {
      uri = "sus://product/100/unit/ULT100/image/latest/SysBuild=4.15.330",
    })
    local beforeOther = #fresh.nativeFwCalls
    local otherFw = fwCheck("setup.firmware?check", "check", { package = { "base" } })
    local ultFw2 = fwCheck("setup.firmware?check", "check", { package = { "base" } })
    check("ambiguous interleave (skin " .. skin .. " then 100, shared peer): skin " .. skin .. " gets stock 506",
      otherSus.data.code == "304" and ultSus2.data.status == 0 and
      otherFw.native == true and otherFw.code == "506" and
      ultFw2.native == true and ultFw2.code == "506" and
      #fresh.nativeFwCalls == beforeOther + 2,
      "other=" .. encode(otherFw) .. " ult=" .. encode(ultFw2))
  end

  -- Distinct clientId peers: Touch (c99) and Ultimate (c100) do not interfere with each other.
  fresh.now = fresh.now + 120
  getResource("proxy.resource?get", nil, {
    clientId = "c99",
    uri = "sus://product/99/unit/TOUCH99/image/latest/SysBuild=4.15.330",
  })
  getResource("proxy.resource?get", nil, {
    clientId = "c100",
    uri = "sus://product/100/unit/ULT100/image/latest/SysBuild=4.15.330",
  })
  local beforePeers = #fresh.nativeFwCalls
  local peerTouchFw = fwCheck("setup.firmware?check", "check", { clientId = "c99", package = { "base" } })
  local peerUltFw = fwCheck("setup.firmware?check", "check", { clientId = "c100", package = { "base" } })
  check("distinct clientId peers: Touch gets stock 506 while Ultimate gets 200 status=0",
    peerTouchFw.native == true and peerTouchFw.code == "506" and
    peerUltFw.code == "200" and peerUltFw.native == nil and
    #fresh.nativeFwCalls == beforePeers + 1,
    "touch=" .. encode(peerTouchFw) .. " ult=" .. encode(peerUltFw))
end

-- 2. Already-activated hub (Touch/Elite/950): Context, Settings, CapabilityList
--    and isSetupComplete=true already exist -> ZERO resources written, ZERO digest writes!
local activated = loadEnv({
  mode = 3,
  remoteId = 13279029,
  accountId = "13279029",
  isSetupComplete = true,
  stored = {
    AutomationConfig = { etag = '"ac"', hetag = "1", resource = {} },
    Context = { etag = '"ctx"', hetag = "1", resource = { SetupSession = { Type = 0 } } },
    Settings = { etag = '"set"', hetag = "1", resource = { Settings = {} } },
    CapabilityList = { etag = '"cap"', hetag = "1", resource = { Capabilities = {} } },
  },
})
check("already-activated Touch/Elite hub: boot writes 0 resources and 0 digest saves",
  #activated.resSaves == 0 and activated.digestSaves == 0 and activated.digest.isSetupComplete == true,
  "resSaves=" .. #activated.resSaves .. " digestSaves=" .. activated.digestSaves)

-- 3. Hub where user already placed Context.json (like @jrx-code's experiment)
--    but Settings/CapabilityList are absent and isSetupComplete is still false:
--    existing Context is never overwritten, missing Settings/CapabilityList are
--    seeded, and isSetupComplete flips to true.
local partial = loadEnv({
  mode = 3,
  remoteId = 20264150,
  accountId = "hub2-local",
  isSetupComplete = false,
  files = {
    ["/data/resources/Context.json"] = '{"HouseholdId-":777}',
  },
  stored = {
    AutomationConfig = { etag = '"ac"', hetag = "1", resource = {} },
    Context = { etag = '"user-ctx"', hetag = "2", resource = { ["HouseholdId-"] = 777 } },
  },
})
check("partial hub with existing Context: Context untouched, Settings + CapabilityList seeded, isSetupComplete=true",
  partial.stored.Context.etag == '"user-ctx"' and
  partial.stored.Settings ~= nil and
  partial.stored.CapabilityList ~= nil and
  partial.digest.isSetupComplete == true and partial.digestSaves == 1,
  "saves=" .. #partial.resSaves .. " isSetupComplete=" .. tostring(partial.digest.isSetupComplete))

-- 4. Reviewer finding 2: save failure must NOT mark isSetupComplete=true.
local saveFail = loadEnv({
  mode = 3,
  remoteId = 20264150,
  accountId = "hub2-local",
  isSetupComplete = false,
  failSave = { CapabilityList = true },
  stored = { AutomationConfig = { etag = '"ac"', hetag = "1", resource = {} } },
})
check("save failure on required resource: does NOT mark isSetupComplete=true",
  saveFail.digest.isSetupComplete == false and saveFail.digestSaves == 0,
  "isSetupComplete=" .. tostring(saveFail.digest.isSetupComplete) .. " digestSaves=" .. saveFail.digestSaves)

-- 5. Reviewer finding 2: sync-status lookup error must fail closed (no writes, no isSetupComplete).
local syncErr = loadEnv({
  mode = 3,
  remoteId = 20264150,
  accountId = "hub2-local",
  isSetupComplete = false,
  syncCheckError = true,
  stored = { AutomationConfig = { etag = '"ac"', hetag = "1", resource = {} } },
})
check("sync-status lookup error: fails closed with 0 resource writes and isSetupComplete=false",
  #syncErr.resSaves == 0 and syncErr.digest.isSetupComplete == false and syncErr.digestSaves == 0,
  "resSaves=" .. #syncErr.resSaves .. " isSetupComplete=" .. tostring(syncErr.digest.isSetupComplete))

-- 6. Reviewer finding 2: orphan disk file (not readable via getResource) is preserved,
--    AND does NOT mark isSetupComplete=true.
local orphanFile = loadEnv({
  mode = 3,
  remoteId = 20264150,
  accountId = "hub2-local",
  isSetupComplete = false,
  files = { ["/data/resources/Context.json"] = '{"user":true}' },
  stored = { AutomationConfig = { etag = '"ac"', hetag = "1", resource = {} } },
})
check("orphan disk Context.json without indexed resource: preserved, isSetupComplete stays false",
  orphanFile.files["/data/resources/Context.json"] == '{"user":true}' and
  orphanFile.stored.Context == nil and
  orphanFile.digest.isSetupComplete == false and orphanFile.digestSaves == 0,
  "isSetupComplete=" .. tostring(orphanFile.digest.isSetupComplete))

-- 7. Reviewer finding 2: indexed CapabilityList without disk copy is NOT marked complete.
local noDiskCopy = loadEnv({
  mode = 3,
  remoteId = 20264150,
  accountId = "hub2-local",
  isSetupComplete = false,
  stored = {
    AutomationConfig = { etag = '"ac"', hetag = "1", resource = {} },
    CapabilityList = { etag = '"cap"', hetag = "1", resource = { Capabilities = {} } },
  },
})
check("indexed CapabilityList missing disk copy: preserved, isSetupComplete stays false",
   noDiskCopy.digest.isSetupComplete == false and noDiskCopy.digestSaves == 0,
   "isSetupComplete=" .. tostring(noDiskCopy.digest.isSetupComplete))

-- The captured notice is an allowlist: no request or reply metadata is printed.
local provisionRequest = { id = "request-id", cmd = "setup.account?getProvisionInfo" }
local provisionReply
local dispatches = 0
local function stockProcessMessage(message)
  assert(message == provisionRequest)
  dispatches = dispatches + 1
  return message.id, provisionReply
end
local provision = loadEnv({ stockProcessMessage = stockProcessMessage, blocker = "0" })

local function checkProvision(transport, mode, code, complete, expected)
  provisionRequest.transport = transport
  provisionReply = { data = { errorCode = code, body = {
    mode = mode, accountId = "1234567", email = "test@example.invalid",
    authToken = "secret", discoveryServer = "https://example.invalid/",
  } } }
  local original = encode(provisionReply)
  provision.digest.isSetupComplete = complete
  provision.logs = {}
  local before = dispatches
  local id, reply = provision.engine.processMessage(provisionRequest)
  check(transport .. " provisioning reply unchanged",
    dispatches == before + 1 and id == provisionRequest.id and reply == provisionReply and encode(reply) == original
    and provision.digest.isSetupComplete == complete and provision.digestSaves == 0)
  check(transport .. " provisioning notices",
    table.concat(provision.logs, "\n") == expected, table.concat(provision.logs, "\n"))
end

checkProvision("ltcp", 3, "200", true,
  "notice: codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200")
checkProvision("ltcp", "3", "200", false,
  'notice: codexactivity: getProvisionInfo ltcp mode="3" isSetupComplete=false replyCode=200')
checkProvision("ltcp", nil, "200", false,
  "notice: codexactivity: getProvisionInfo ltcp mode=unset isSetupComplete=false replyCode=200")
checkProvision("ltcp", "test@example.invalid", "501", false,
  "notice: codexactivity: getProvisionInfo ltcp mode=invalid isSetupComplete=false replyCode=501")
checkProvision("websocket", 3, "200", true, "")
checkProvision("hbus_http", 3, "200", true, "")
-- #380: a screen remote compares the hub's statedigest with its own stored
-- provisioning and shows the account-conflict screen when they differ, so the
-- three things it compares are logged (never their values).
provisionRequest.cmd = "connect.statedigest?get"
checkProvision("ltcp", 3, "200", true,
  "notice: codexactivity: statedigest ltcp mode=3 accountId=present discoveryServer=custom isSetupComplete=true replyCode=200")
checkProvision("ltcp", "3", "200", false,
  'notice: codexactivity: statedigest ltcp mode="3" accountId=present discoveryServer=custom isSetupComplete=false replyCode=200')
checkProvision("websocket", 3, "200", true, "")

for _, case in ipairs({
  { name = "valid SetupSession", indexed = true, context = { SetupSession = { Type = 0 } }, complete = true },
  { name = "indexed Context missing on disk", indexed = true, reason = "Context missing on disk while listed in the index" },
  { name = "no SetupSession", indexed = true, context = { Email = "test@example.invalid" }, reason = "no SetupSession" },
  { name = "nonzero SetupSession Type", indexed = true, context = { SetupSession = { Type = 1 } }, reason = "SetupSession.Type is not 0" },
  { name = "string SetupSession Type", indexed = true, context = { SetupSession = { Type = "0" } }, reason = "SetupSession.Type is not 0" },
  { name = "no index entry", reason = "Context not listed in the index" },
}) do
  local path = "/data/resources/Context.json"
  local text = case.context and encode(case.context)
  local entry = case.indexed and { etag = '"ctx"', resource = case.context } or nil
  local boot = loadEnv({
    stockUpdateSetUpSession = true,
    blocker = "0",
    isSetupComplete = not case.complete,
    files = { [path] = text },
    stored = { Context = entry },
  })
  boot.logs = {}
  local resultCount = select("#", boot.resources:updateSetUpSession())
  check(case.name .. ": stock updates the flag without writing any files",
    resultCount == 0 and boot.setupUpdates == 1 and boot.digest.isSetupComplete == (case.complete == true)
    and boot.digest.stateVersion == 55 and boot.digestSaves == 0 and #boot.resSaves == 0
    and boot.stored.Context == entry and boot.files[path] == text)
  local expected = "notice: codexactivity: updateSetUpSession isSetupComplete=" .. tostring(case.complete == true)
  if case.reason then expected = expected .. "; " .. case.reason end
  check(case.name .. ": setup session notice", table.concat(boot.logs, "\n") == expected, table.concat(boot.logs, "\n"))
end

check("missing stock functions: no hook is installed",
  fresh.engine.processMessage == nil and fresh.resources.updateSetUpSession == nil)

-- #525: a remote handed the current digest (200) that never ends a sync and
-- then checks in presenting that same version would be told 304 forever.
-- The hook advances the digest first, so stock answers 200 again; ending a
-- sync, a non-ltcp check, or the blocker being off must not advance it.
local retryHolder = {}
local function stockDigestProcessMessage(message)
  if message.cmd == "connect.statedigest?get" then
    local current = message.params and tonumber(message.params.current_version)
    if current ~= nil and current == tonumber(retryHolder.env.digest.stateVersion) then
      return message.id, { data = { errorCode = "304" } }
    end
    return message.id, { data = { errorCode = "200", body = {
      mode = 3, accountId = "1234567", isSetupComplete = true,
      discoveryServer = "https://svcs.myharmony.com/Discovery/Discovery.svc",
    } } }
  end
  return message.id, { data = { errorCode = "200", body = {} } }
end

local function digestRequest(current, transport, clientId)
  local params = { current_version = current }
  if clientId ~= nil then params.clientId = clientId end
  return {
    id = "retry-request", transport = transport or "ltcp",
    cmd = "connect.statedigest?get", params = params,
  }
end

local function syncEndRequest(clientId)
  local params = {}
  if clientId ~= nil then params.clientId = clientId end
  return {
    id = "retry-end", transport = "ltcp", cmd = "setup.sync?end", params = params,
  }
end

-- Stock mode-4 sync pull (remote luaworks syncJuniperWithHub): one
-- hot.1.proxy.resource?get per resource after the 200 digest; content
-- images arrive the same way with a content-image:// uri.
local function fetchRequest(uri, clientId)
  local params = { uri = uri }
  if clientId ~= nil then params.clientId = clientId end
  return {
    id = "retry-fetch", transport = "ltcp", cmd = "proxy.resource?get", params = params,
  }
end

-- Mirror Melodious bumpRevision (codexactivity.lua): a real change bumps
-- config+state always, content only for a content change, then saves.
local function simulateRealChange(env, contentChanged)
  env.digest.configVersion = (tonumber(env.digest.configVersion) or 0) + 1
  if contentChanged then
    env.digest.contentVersion = (tonumber(env.digest.contentVersion) or 0) + 1
  end
  env.digest.stateVersion = (tonumber(env.digest.stateVersion) or 0) + 1
  env.digest:saveStateDigest()
end

retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local retry = retryHolder.env
local _, reply = retry.engine.processMessage(digestRequest(54))
check("#525: a stale version is handed the digest without advancing it",
  reply.data.errorCode == "200" and retry.digest.stateVersion == 55 and retry.digestSaves == 0)

retry.logs = {}
local _, retryReply = retry.engine.processMessage(digestRequest(55))
check("#525: checking in with the handed version and no ended sync advances the digest",
  retryReply.data.errorCode == "200" and retry.digest.stateVersion == 56 and
  retry.digest.configVersion == 56 and retry.digest.contentVersion == 1 and retry.digestSaves == 1,
  "stateVersion=" .. tostring(retry.digest.stateVersion) .. " saves=" .. retry.digestSaves)
check("#525: the advance is logged",
  table.concat(retry.logs, "\n"):find("never ended its sync", 1, true) ~= nil,
  table.concat(retry.logs, "\n"))

retry.engine.processMessage({
  id = "retry-end", transport = "ltcp", cmd = "setup.sync?end", params = {},
})
local _, afterEndReply = retry.engine.processMessage(digestRequest(56))
check("#525: ending a sync clears the debt, so the current version answers 304",
  afterEndReply.data.errorCode == "304" and retry.digest.stateVersion == 56 and retry.digestSaves == 1)
local _, againReply = retry.engine.processMessage(digestRequest(56))
check("#525: a 304 with nothing outstanding advances nothing",
  againReply.data.errorCode == "304" and retry.digest.stateVersion == 56 and retry.digestSaves == 1)

retry.engine.processMessage(digestRequest(999, "websocket"))
local _, afterWsReply = retry.engine.processMessage(digestRequest(56))
check("#525: a websocket digest answer does not leave a debt",
  afterWsReply.data.errorCode == "304" and retry.digest.stateVersion == 56 and retry.digestSaves == 1)

retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "0", isSetupComplete = true })
local retryOff = retryHolder.env
retryOff.engine.processMessage(digestRequest(54))
local _, offReply = retryOff.engine.processMessage(digestRequest(55))
check("#525: with the blocker off the digest is never advanced",
  offReply.data.errorCode == "304" and retryOff.digest.stateVersion == 55 and retryOff.digestSaves == 0)

-- #525 re-offer loop (rc4): stock Elite/950 (hops) resync sends
-- setup.sync?end only for a "setup" sync, never for manual/auto/wake syncs,
-- so a pending flag cleared only by setup.sync?end sticks in normal use.
-- The re-offer must fire at most once per real change: the 200 caused by
-- our own advance must not arm another re-offer.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local loopEnv = retryHolder.env
loopEnv.engine.processMessage(digestRequest(54))
local _, loopRetryReply = loopEnv.engine.processMessage(digestRequest(55))
check("#525 loop: first check-in with the handed version re-offers once",
  loopRetryReply.data.errorCode == "200" and loopEnv.digest.stateVersion == 56 and loopEnv.digestSaves == 1,
  "stateVersion=" .. tostring(loopEnv.digest.stateVersion) .. " saves=" .. loopEnv.digestSaves)
local _, loopNextReply = loopEnv.engine.processMessage(digestRequest(56))
check("#525 loop: our own retry 200 does not arm another re-offer (next check is 304)",
  loopNextReply.data.errorCode == "304" and loopEnv.digest.stateVersion == 56 and loopEnv.digestSaves == 1,
  "code=" .. tostring(loopNextReply.data.errorCode) .. " stateVersion=" .. tostring(loopEnv.digest.stateVersion))
local _, loopAgainReply = loopEnv.engine.processMessage(digestRequest(56))
check("#525 loop: presenting the re-offered version again stays 304",
  loopAgainReply.data.errorCode == "304" and loopEnv.digest.stateVersion == 56 and loopEnv.digestSaves == 1)

-- A new real change after a re-offer allows one more re-offer; an
-- activity-only change (bumpRevision without contentChanged) must not
-- move contentVersion on the retry, so no image re-fetch is forced.
simulateRealChange(loopEnv, false)
local _, loopNewReply = loopEnv.engine.processMessage(digestRequest(56))
check("#525 loop: a new real change is handed out at the new version",
  loopNewReply.data.errorCode == "200" and loopEnv.digest.stateVersion == 57 and loopEnv.digestSaves == 2,
  "stateVersion=" .. tostring(loopEnv.digest.stateVersion) .. " saves=" .. loopEnv.digestSaves)
local _, loopNewRetryReply = loopEnv.engine.processMessage(digestRequest(57))
check("#525 loop: activity-only re-offer leaves contentVersion alone",
  loopNewRetryReply.data.errorCode == "200" and loopEnv.digest.stateVersion == 58 and
  loopEnv.digest.contentVersion == 1 and loopEnv.digestSaves == 3,
  "contentVersion=" .. tostring(loopEnv.digest.contentVersion) .. " saves=" .. loopEnv.digestSaves)
local _, loopNewNextReply = loopEnv.engine.processMessage(digestRequest(58))
check("#525 loop: the activity-only re-offer is also exactly once",
  loopNewNextReply.data.errorCode == "304" and loopEnv.digest.stateVersion == 58 and loopEnv.digestSaves == 3)

-- Setup path kept separate: a "setup" sync does send setup.sync?end
-- (hops/resync.lua configSyncCallback), and that still consumes the offer.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local endedEnv = retryHolder.env
endedEnv.engine.processMessage(digestRequest(54))
endedEnv.engine.processMessage(syncEndRequest())
local _, endedReply = endedEnv.engine.processMessage(digestRequest(55))
check("#525 loop: a setup sync that ended is never re-offered",
  endedReply.data.errorCode == "304" and endedEnv.digest.stateVersion == 55 and endedEnv.digestSaves == 0)
local _, endedAgainReply = endedEnv.engine.processMessage(digestRequest(55))
check("#525 loop: still 304 on the next check after a setup sync ended",
  endedAgainReply.data.errorCode == "304" and endedEnv.digest.stateVersion == 55 and endedEnv.digestSaves == 0)

-- A content change re-offer does bump contentVersion (images changed).
retryHolder.env = loadEnv({
  stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true, contentVersion = 10,
})
local contentEnv = retryHolder.env
contentEnv.engine.processMessage(digestRequest(54))
contentEnv.engine.processMessage(syncEndRequest())
simulateRealChange(contentEnv, true)
local _, contentHandReply = contentEnv.engine.processMessage(digestRequest(55))
check("#525 loop: a content change is handed out at the new version",
  contentHandReply.data.errorCode == "200" and contentEnv.digest.stateVersion == 56 and
  contentEnv.digest.contentVersion == 11,
  "contentVersion=" .. tostring(contentEnv.digest.contentVersion))
local _, contentRetryReply = contentEnv.engine.processMessage(digestRequest(56))
check("#525 loop: a content-change re-offer bumps contentVersion",
  contentRetryReply.data.errorCode == "200" and contentEnv.digest.stateVersion == 57 and
  contentEnv.digest.contentVersion == 12,
  "contentVersion=" .. tostring(contentEnv.digest.contentVersion))
local _, contentNextReply = contentEnv.engine.processMessage(digestRequest(57))
check("#525 loop: the content re-offer is also exactly once",
  contentNextReply.data.errorCode == "304" and contentEnv.digest.stateVersion == 57)

-- Two remotes identified by the ltcp params.clientId the connector stamps
-- on each connection: one stuck (never fetches), one healthy (pulls its
-- resources after the 200, as a manual/auto sync does, with no
-- setup.sync?end). The healthy remote's fetches must not clear the stuck
-- remote's debt.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local twoEnv = retryHolder.env
twoEnv.engine.processMessage(digestRequest(54, "ltcp", "aaaa"))
twoEnv.engine.processMessage(digestRequest(54, "ltcp", "bbbb"))
twoEnv.engine.processMessage(fetchRequest("harmony://Account/1234567/ActivityList", "bbbb"))
twoEnv.engine.processMessage(fetchRequest("harmony://Account/1234567/MapList?excludeFunctionMaps=true", "bbbb"))
local _, healthyReply = twoEnv.engine.processMessage(digestRequest(55, "ltcp", "bbbb"))
check("#525 healthy: the healthy remote that fetched is not re-offered",
  healthyReply.data.errorCode == "304" and twoEnv.digest.stateVersion == 55 and twoEnv.digestSaves == 0)
local _, stuckReply = twoEnv.engine.processMessage(digestRequest(55, "ltcp", "aaaa"))
check("#525 loop: the stuck remote still gets its one re-offer",
  stuckReply.data.errorCode == "200" and twoEnv.digest.stateVersion == 56 and twoEnv.digestSaves == 1,
  "code=" .. tostring(stuckReply.data.errorCode) .. " stateVersion=" .. tostring(twoEnv.digest.stateVersion))
local _, stuckNextReply = twoEnv.engine.processMessage(digestRequest(56, "ltcp", "aaaa"))
check("#525 loop: the stuck remote is re-offered exactly once",
  stuckNextReply.data.errorCode == "304" and twoEnv.digest.stateVersion == 56 and twoEnv.digestSaves == 1)

-- A reconnect gets a fresh clientId, so the once-per-change global record
-- of the handed version still allows exactly one re-offer.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local reconnEnv = retryHolder.env
reconnEnv.engine.processMessage(digestRequest(54, "ltcp", "aaaa"))
local _, reconnReply = reconnEnv.engine.processMessage(digestRequest(55, "ltcp", "aa99"))
check("#525 loop: a reconnected remote presenting the handed version is re-offered once",
  reconnReply.data.errorCode == "200" and reconnEnv.digest.stateVersion == 56 and reconnEnv.digestSaves == 1)
local _, reconnNextReply = reconnEnv.engine.processMessage(digestRequest(56, "ltcp", "aa99"))
check("#525 loop: the reconnect re-offer does not loop either",
  reconnNextReply.data.errorCode == "304" and reconnEnv.digest.stateVersion == 56 and reconnEnv.digestSaves == 1)

-- Healthy manual/auto sync (realistic flow): 200 digest, then the remote
-- pulls its config resources from the hub (proxy.resource?get) and never
-- sends setup.sync?end. The later check with the same version must be 304,
-- with no advance and no content bump.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local healthyEnv = retryHolder.env
healthyEnv.engine.processMessage(digestRequest(54, "ltcp", "aaaa"))
healthyEnv.engine.processMessage(fetchRequest("harmony://Account/1234567/ActivityList", "aaaa"))
healthyEnv.engine.processMessage(fetchRequest("harmony://Account/1234567/DeviceList", "aaaa"))
healthyEnv.engine.processMessage(fetchRequest("harmony://Remote/8972/Context", "aaaa"))
local _, healthyNextReply = healthyEnv.engine.processMessage(digestRequest(55, "ltcp", "aaaa"))
check("#525 healthy: a manual/auto sync that fetched is not re-offered (no setup.sync?end)",
  healthyNextReply.data.errorCode == "304" and healthyEnv.digest.stateVersion == 55 and
  healthyEnv.digest.configVersion == 55 and healthyEnv.digestSaves == 0,
  "code=" .. tostring(healthyNextReply.data.errorCode) .. " saves=" .. tostring(healthyEnv.digestSaves))
local _, healthyAgainReply = healthyEnv.engine.processMessage(digestRequest(55, "ltcp", "aaaa"))
check("#525 healthy: the fetched sync stays 304 on the next check too",
  healthyAgainReply.data.errorCode == "304" and healthyEnv.digest.stateVersion == 55 and healthyEnv.digestSaves == 0)

-- Wake quick sync with a content change: resume runs resync("auto"); the
-- contentVersion differed so syncConfig pulls, and the new content/images
-- are fetched (content:// and content-image:// proxy gets). No re-offer.
retryHolder.env = loadEnv({
  stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true, contentVersion = 10,
})
local wakeEnv = retryHolder.env
wakeEnv.engine.processMessage(digestRequest(54, "ltcp", "aaaa"))
simulateRealChange(wakeEnv, true)
local _, wakeHandReply = wakeEnv.engine.processMessage(digestRequest(55, "ltcp", "aaaa"))
check("#525 healthy: a wake content change is handed out at the new version",
  wakeHandReply.data.errorCode == "200" and wakeEnv.digest.stateVersion == 56 and
  wakeEnv.digest.contentVersion == 11 and wakeEnv.digestSaves == 1)
wakeEnv.engine.processMessage(fetchRequest("content://1.0/user;http://svcs.myharmony.com/household/3434-3213214/user/default", "aaaa"))
wakeEnv.engine.processMessage(fetchRequest("content-image://1.0/image/12345678-1234-1234-1234-123456789abc.png", "aaaa"))
local _, wakeNextReply = wakeEnv.engine.processMessage(digestRequest(56, "ltcp", "aaaa"))
check("#525 healthy: wake sync that fetched its images is not re-offered",
  wakeNextReply.data.errorCode == "304" and wakeEnv.digest.stateVersion == 56 and
  wakeEnv.digest.contentVersion == 11 and wakeEnv.digestSaves == 1,
  "code=" .. tostring(wakeNextReply.data.errorCode) .. " contentVersion=" .. tostring(wakeEnv.digest.contentVersion))

-- State-only change: an auto sync whose local config/content already match
-- the hub's adopts the new stateVersion alone (hops syncConfig early path)
-- and fetches nothing. That handout is already a success: no re-offer.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local stateEnv = retryHolder.env
stateEnv.engine.processMessage(digestRequest(54, "ltcp", "aaaa"))
stateEnv.engine.processMessage(fetchRequest("harmony://Account/1234567/ActivityList", "aaaa"))
stateEnv.digest.stateVersion = 56
stateEnv.digest:saveStateDigest()
local _, stateHandReply = stateEnv.engine.processMessage(digestRequest(55, "ltcp", "aaaa"))
check("#525 healthy: a state-only change is handed out without advancing",
  stateHandReply.data.errorCode == "200" and stateEnv.digest.stateVersion == 56 and
  stateEnv.digest.configVersion == 55 and stateEnv.digestSaves == 1,
  "saves=" .. tostring(stateEnv.digestSaves))
local _, stateNextReply = stateEnv.engine.processMessage(digestRequest(56, "ltcp", "aaaa"))
check("#525 healthy: the state-only adoption is not re-offered",
  stateNextReply.data.errorCode == "304" and stateEnv.digest.stateVersion == 56 and stateEnv.digestSaves == 1)

-- A fetch can land on a different ltcp connection than the statedigest
-- check (the hal->luaworks socket reconnects with a fresh clientId). The
-- global record then carries the consumption: no needless re-offer.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local reconnFetchEnv = retryHolder.env
reconnFetchEnv.engine.processMessage(digestRequest(54, "ltcp", "aaaa"))
reconnFetchEnv.engine.processMessage(fetchRequest("harmony://Account/1234567/ActivityList", "aa99"))
local _, reconnFetchReply = reconnFetchEnv.engine.processMessage(digestRequest(55, "ltcp", "aa99"))
check("#525 healthy: a fetch on a reconnected connection still consumes the offer",
  reconnFetchReply.data.errorCode == "304" and reconnFetchEnv.digest.stateVersion == 55 and reconnFetchEnv.digestSaves == 0,
  "code=" .. tostring(reconnFetchReply.data.errorCode) .. " saves=" .. tostring(reconnFetchEnv.digestSaves))

-- #163/#306: a restart with nothing changed must not resync a remote that
-- was current. Measured on the 2.6.31 hub VM: before this, the empty RAM
-- baselines after a restart counted config and content as moved, armed a
-- re-offer, and the next check bumped both versions (a full pull).
local OFFER_FILE = "/data/codex/statedigest-offer"
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true,
  contentVersion = 10 })
local beforeRestart = retryHolder.env
beforeRestart.engine.processMessage(digestRequest(54, "ltcp", "aaaa"))
beforeRestart.engine.processMessage(fetchRequest("harmony://Account/1234567/ActivityList", "aaaa"))
check("restart: a consumed offer is kept on flash",
  (beforeRestart.files[OFFER_FILE] or ""):find('"consumed":true', 1, true) ~= nil,
  tostring(beforeRestart.files[OFFER_FILE]))
local savesBefore = beforeRestart.dataSaves or 0
beforeRestart.engine.processMessage(digestRequest(55, "ltcp", "aaaa"))
beforeRestart.engine.processMessage(digestRequest(55, "ltcp", "aaaa"))
check("restart: the record is not rewritten on every check",
  (beforeRestart.dataSaves or 0) == savesBefore, tostring(beforeRestart.dataSaves))

-- The hub restarts: stock resetVersions picks a new random stateVersion,
-- config and content versions survive on flash, RAM state is empty.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true,
  contentVersion = 10, stateVersion = 77, files = { [OFFER_FILE] = beforeRestart.files[OFFER_FILE] } })
local afterRestart = retryHolder.env
local _, rHand = afterRestart.engine.processMessage(digestRequest(55, "ltcp", "bbbb"))
check("restart: the remote is handed the new stateVersion",
  rHand.data.errorCode == "200" and afterRestart.digest.stateVersion == 77)
local _, rNext = afterRestart.engine.processMessage(digestRequest(77, "ltcp", "bbbb"))
check("restart: nothing changed, so the next check is 304 with no advance (no resync)",
  rNext.data.errorCode == "304" and afterRestart.digest.stateVersion == 77 and
  afterRestart.digest.configVersion == 55 and afterRestart.digest.contentVersion == 10 and
  afterRestart.digestSaves == 0,
  "code=" .. tostring(rNext.data.errorCode) .. " config=" .. tostring(afterRestart.digest.configVersion))

-- A restart while a remote still owed the fetch (#525's 32 MB hub
-- restarting mid-sync) keeps the one re-offer.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local owed = retryHolder.env
owed.engine.processMessage(digestRequest(54, "ltcp", "aaaa"))
check("restart: an outstanding offer is kept as not consumed",
  (owed.files[OFFER_FILE] or ""):find('"consumed":false', 1, true) ~= nil, tostring(owed.files[OFFER_FILE]))
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true,
  stateVersion = 80, files = { [OFFER_FILE] = owed.files[OFFER_FILE] } })
local owedAfter = retryHolder.env
owedAfter.engine.processMessage(digestRequest(55, "ltcp", "bbbb"))
local _, owedRetry = owedAfter.engine.processMessage(digestRequest(80, "ltcp", "bbbb"))
check("restart mid-sync: the remote that never fetched still gets its one re-offer",
  owedRetry.data.errorCode == "200" and owedAfter.digest.stateVersion == 81 and owedAfter.digestSaves == 1,
  "code=" .. tostring(owedRetry.data.errorCode))

-- #525 two remotes on hal's one socket (one clientId): remote A is handed
-- the change and fetches it; remote B is handed the same version, already
-- has that config (it adopts the version, fetches nothing). Re-handing the
-- same version must not re-arm the spent offer, or B's next check is
-- re-offered and both remotes resync for nothing.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local shared = retryHolder.env
shared.engine.processMessage(digestRequest(54, "ltcp", "hal1"))
shared.engine.processMessage(fetchRequest("harmony://Account/1234567/ActivityList", "hal1"))
local _, bHand = shared.engine.processMessage(digestRequest(53, "ltcp", "hal1"))
check("#525 shared clientId: the second remote is handed the same version",
  bHand.data.errorCode == "200" and shared.digest.stateVersion == 55)
local _, bNext = shared.engine.processMessage(digestRequest(55, "ltcp", "hal1"))
check("#525 shared clientId: re-handing a spent version does not re-offer it (no resync)",
  bNext.data.errorCode == "304" and shared.digest.stateVersion == 55 and shared.digest.configVersion == 55 and
  shared.digestSaves == 0,
  "code=" .. tostring(bNext.data.errorCode) .. " saves=" .. tostring(shared.digestSaves))

-- A stuck remote on the shared socket still gets its one re-offer when the
-- version was never consumed by anyone.
retryHolder.env = loadEnv({ stockProcessMessage = stockDigestProcessMessage, blocker = "1", isSetupComplete = true })
local sharedStuck = retryHolder.env
sharedStuck.engine.processMessage(digestRequest(54, "ltcp", "hal1"))
sharedStuck.engine.processMessage(digestRequest(53, "ltcp", "hal1"))
local _, stuckRetry = sharedStuck.engine.processMessage(digestRequest(55, "ltcp", "hal1"))
check("#525 shared clientId: an unconsumed change is still re-offered once",
  stuckRetry.data.errorCode == "200" and sharedStuck.digest.stateVersion == 56 and sharedStuck.digestSaves == 1)

print(string.format("%d/%d checks passed", count - failures, count))
if failures > 0 then os.exit(1) end
