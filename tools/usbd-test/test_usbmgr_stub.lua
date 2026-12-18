-- Test of the 3.0 usbmgr stub (build/kernel6-sprint1/slim-root-files/opt/luaworks/works/usbmgr.lua).
--   luajit tools/usbd-test/test_usbmgr_stub.lua [path/to/stock/usbmgr.lua]
-- Lua 5.1 semantics, like luaworks. Requiring the stub must run no shell command and
-- read no hostname; the two real callers (accountmanager, packagemgr) must cope with nil.
local root = arg[0]:match("^(.*)/tools/usbd%-test/") or "."
local stub = root .. "/build/kernel6-sprint1/slim-root-files/opt/luaworks/works/usbmgr.lua"
local stock = arg[1]

local failed = 0
local function check(ok, what)
  print((ok and "ok   - " or "FAIL - ") .. what)
  if not ok then failed = failed + 1 end
end

-- A world where every way of running a command or asking for the hostname is recorded.
local function world(hostname)
  local w = { commands = {}, hostname_reads = 0, logs = {} }
  local function ran(name) return function(cmd) w.commands[#w.commands + 1] = name .. ": " .. tostring(cmd); return 1 end end
  local env = setmetatable({}, { __index = _G })
  env.os = setmetatable({ execute = ran("os.execute"), exit = ran("os.exit") }, { __index = os })
  env.io = setmetatable({ popen = ran("io.popen") }, { __index = io })
  local system = {
    execute = ran("system.execute"), execCmd = function(c) w.commands[#w.commands + 1] = "system.execCmd: " .. c; return "6.18.65\n" end,
    broadcastMessageNoWarning = function() end,
    getHostName = function() w.hostname_reads = w.hostname_reads + 1; return hostname end,
    io = { open = function() return nil end },
  }
  local loaded = {
    ["log"] = { logger = function() return setmetatable({}, { __index = function() return function(...) w.logs[#w.logs + 1] = table.concat({ ... }, " ") end end }) end },
    ["works.system"] = system, ["string"] = string,
  }
  env.require = function(n) return loaded[n] or error("unexpected require " .. n) end
  env.module = function(name, ...)
    local m = {}
    env._M = m
    setfenv(2, setmetatable(m, { __index = env }))
    package.loaded[name] = m
  end
  env.package = { seeall = true, loaded = {} }
  w.env, w.system = env, system
  return w
end

local function load_module(path, hostname)
  local w = world(hostname)
  local f = assert(loadfile(path))
  setfenv(f, w.env)
  local m = f("works.usbmgr")
  return w, w.env._M
end

-- 1. The stub: requiring it on the hostname that triggered the stock auto-swap runs nothing.
local w, m = load_module(stub, "pimentoblue")
check(#w.commands == 0, "requiring the stub runs no shell command (" .. #w.commands .. " ran)")
check(w.hostname_reads == 0, "requiring the stub does not read the hostname")
check(m.getUSBMode() == "usbhid", 'getUSBMode() == "usbhid"')
check(m.isUSBActive() == true, "isUSBActive() == true")
check(m.getUSBDeviceInfo("046d", "c12[ef]") == nil, "getUSBDeviceInfo() == nil")
check(m.getSerial("moosehead") == nil, "getSerial() == nil")
check(m.MSG_USBMGR_MODE_CHANGED == "w.usbmgr_mode_changed", "MSG_USBMGR_MODE_CHANGED is still exported")
for _, fn in ipairs({ "loadUSBDevice", "loadUSBNetDevice", "loadUSBHost", "autoUSBSwap" }) do
  check(type(m[fn]) == "function", fn .. " exists")
  m[fn]()
end
check(#w.commands == 0, "the load/swap functions are no-ops: no command ran")
check(#w.logs >= 4, "and each one logged that it was ignored (" .. #w.logs .. " lines)")
check(m.getUSBMode() == "usbhid" and m.isUSBActive() == true, "state is unchanged after the no-ops")
local src = assert(io.open(stub)):read("*a")
check(not src:find("system%.execute") and not src:find("os%.execute") and not src:find("popen") and not src:find("killall"),
  "the stub's source names no way to run a command")

-- 2. The two real callers, verbatim from accountmanager.lua:96-98 and packagemgr.lua:361-363.
local function account_manager_caller(usbmgr)
  local deviceInfoList = usbmgr.getUSBDeviceInfo("046d", "c12[ef]")
  local mooseheadSerial = deviceInfoList and deviceInfoList[1] and deviceInfoList[1].SerialNumber
  return mooseheadSerial
end
local function package_mgr_check_moosehead(usbmgr)
  local deviceInfoList = usbmgr.getUSBDeviceInfo("046d", "c12[ef]")
  local mooseheadSerial = deviceInfoList and deviceInfoList[1] and deviceInfoList[1].SerialNumber
  if not mooseheadSerial then return "moosehead not detected" end
  return "detected"
end
check(account_manager_caller(m) == nil, "accountmanager: nil device info -> no SkinId 110 pseudo-device, no error")
check(package_mgr_check_moosehead(m) == "moosehead not detected", "packagemgr.checkMoosehead: nil device info -> 'not detected', no error")
check(select(2, pcall(account_manager_caller, m)) == nil and pcall(package_mgr_check_moosehead, m), "neither caller raises")

-- 3. Teeth: the stock module, in the same world, does run commands (so the check above can fail).
if stock then
  local sw = load_module(stock, "pimentoblue")
  check(#sw.commands > 0, "control: the stock usbmgr.lua runs " .. #sw.commands .. " commands on require (killall usbhid ...)")
  local hit = false
  for _, c in ipairs(sw.commands) do if c:find("killall usbhid") then hit = true end end
  check(hit, "control: and one of them is killall usbhid")
end

print(failed == 0 and "RESULT usbmgr_stub=OK" or ("RESULT usbmgr_stub=FAIL (" .. failed .. ")"))
os.exit(failed == 0 and 0 or 1)
