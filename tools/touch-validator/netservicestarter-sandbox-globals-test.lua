-- LuaJIT test: payload/scripts/netservicestarter.lua may only use the globals
-- the hub engine's task sandbox provides (issue #362).
--
-- The engine loads every task file (tasks/<name>/*.lua, so our
-- netservicestarter.lua) through works/sandbox.lua, which setfenv's the chunk
-- to a short table. rawget, rawset, setmetatable, getmetatable, string, table,
-- math, io, os, print, loadstring, coroutine and the rest of _G are not in
-- it: reading one gives nil, and calling it kills the task. netservicestarter
-- is the task that starts the hub's network services, so the hub then stays on
-- a red light with nothing listening on 8088. The other netservicestarter
-- suites load the file with this machine's whole _G, so they cannot see that.
--
-- This reads every global access out of the compiled file (all functions, all
-- branches, whether or not a test reaches them) and fails on any name the
-- sandbox lacks. Libraries are fine when they come from require(), as the file
-- already does for string, json, system and the rest.
--
-- Not covered here: payload/activity/codexactivity.lua and
-- payload/mqtt/codexmqtt.lua. The engine loads those with require() as
-- module(..., package.seeall) plugins, so they see the real _G.
-- tools/engine-boot-test/run.sh boots all three in the real engine.
--
-- Run from the repo root:
--   luajit tools/touch-validator/netservicestarter-sandbox-globals-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

local okUtil, jutil = pcall(require, "jit.util")
local okBc, bc = pcall(require, "jit.bc")
if not okUtil or not okBc then
  print("FAIL this test needs LuaJIT (jit.util and jit.bc)")
  os.exit(1)
end

-- Every name works/sandbox.lua (firmware 4.15.600) puts in a task's
-- environment: the env table, plus env.loadfile, env.deftestcase and env._G.
local SANDBOX_GLOBALS = {
  "arg", "assert", "error", "lunit", "ipairs", "next", "pairs", "pcall",
  "select", "tonumber", "tostring", "type", "unpack", "_VERSION", "xpcall",
  "module", "require", "loadfile", "deftestcase", "_G",
}

-- The task files this repository installs into /opt/luaworks/tasks.
local SANDBOXED_TASK_FILES = {
  "payload/scripts/netservicestarter.lua",
}

local failures, count = 0, 0
local function check(name, cond, detail)
  count = count + 1
  if cond then
    print("PASS " .. name)
  else
    failures = failures + 1
    print("FAIL " .. name .. (detail ~= nil and (" (" .. tostring(detail) .. ")") or ""))
  end
end

local function setOf(list)
  local set = {}
  for _, name in ipairs(list) do set[name] = true end
  return set
end

-- Calls visit(op, name, line) for every global read (GGET) and write (GSET)
-- in func and in every function nested in it.
local function walkGlobals(func, visit)
  for n = -1, -1000000000, -1 do
    local k = jutil.funck(func, n)
    if k == nil then break end
    if type(k) == "proto" then walkGlobals(k, visit) end
  end
  for pc = 1, 1000000000 do
    local line = bc.line(func, pc)
    if not line then break end
    local op, name = line:match("%s(G[GS]ET)%s+%d+%s+%d+%s+; \"(.-)\"")
    if op then
      visit(op, name, jutil.funcinfo(func, pc).currentline)
    end
  end
end

-- Returns a sorted list of "name (line a, b)" for globals the chunk reads but
-- the sandbox does not provide and the chunk itself never assigns.
local function outsideSandbox(chunk)
  local allowed = setOf(SANDBOX_GLOBALS)
  local reads, order = {}, {}
  walkGlobals(chunk, function(op, name)
    if op == "GSET" then allowed[name] = true end
  end)
  walkGlobals(chunk, function(op, name, line)
    if op == "GGET" and not allowed[name] then
      if not reads[name] then
        reads[name] = {}
        order[#order + 1] = name
      end
      table.insert(reads[name], tostring(line))
    end
  end)
  table.sort(order)
  local out = {}
  for _, name in ipairs(order) do
    out[#out + 1] = name .. " (line " .. table.concat(reads[name], ", ") .. ")"
  end
  return out
end

-- Self-tests: the reader has to see what it claims to see.
do
  local hits = outsideSandbox(assert(loadstring([[
    local t = {}
    if rawget(t, "k") == true then return end
    rawset(t, "k", true)
  ]])))
  check("self-test: rawget and rawset are flagged",
    #hits == 2 and hits[1]:find("^rawget %(line 2%)") and hits[2]:find("^rawset %(line 3%)"),
    table.concat(hits, "; "))

  hits = outsideSandbox(assert(loadstring([[
    local function outer()
      return function(s)
        if never then return setmetatable({}, {}) end
        return string.format("%s", s)
      end
    end
    return outer
  ]])))
  check("self-test: globals in nested functions and untaken branches are flagged",
    #hits == 3 and hits[1]:find("^never") and hits[2]:find("^setmetatable") and hits[3]:find("^string"),
    table.concat(hits, "; "))

  hits = outsideSandbox(assert(loadstring([[
    local string = require("string")
    local system = require("system")
    MY_MESSAGE = "name"
    local ok = pcall(function() return type(tostring(tonumber("1"))), MY_MESSAGE end)
    for _, v in ipairs({}) do local _ = v end
    for _, v in pairs({}) do local _ = next({}) end
    return string.format("%s", ok), system, select("#", unpack({})), xpcall, assert, error
  ]])))
  check("self-test: sandbox globals, required libraries and the file's own globals pass",
    #hits == 0, table.concat(hits, "; "))
end

-- The model above against the firmware's own sandbox.lua, when it is here
-- (re/ is never in the repository or CI).
do
  local candidates = {
    repoRoot .. "/re/luaworks/works/sandbox.lua",
    repoRoot .. "/../re/luaworks/works/sandbox.lua",
  }
  local envDir = os.getenv("STOCK_LUAWORKS_DIR")
  if envDir and envDir ~= "" then
    table.insert(candidates, 1, envDir .. "/works/sandbox.lua")
  end
  local text
  for _, path in ipairs(candidates) do
    local f = io.open(path, "r")
    if f then
      text = f:read("*a")
      f:close()
      break
    end
  end
  if not text then
    print("NOTE: re/luaworks/works/sandbox.lua not present; using the built-in list of sandbox globals")
  else
    local stock = {}
    local envBlock = text:match("local env = (%b{})")
    for name in (envBlock or ""):gmatch("([%a_][%w_]*)%s*=") do stock[name] = true end
    for name in text:gmatch("function env%.([%a_][%w_]*)%s*%(") do stock[name] = true end
    if text:find("env%._G%s*=") then stock._G = true end
    local model = setOf(SANDBOX_GLOBALS)
    local diff = {}
    for name in pairs(stock) do
      if not model[name] then diff[#diff + 1] = "+" .. name end
    end
    for name in pairs(model) do
      if not stock[name] then diff[#diff + 1] = "-" .. name end
    end
    table.sort(diff)
    check("the built-in list matches the firmware's works/sandbox.lua",
      envBlock ~= nil and #diff == 0, table.concat(diff, " "))
  end
end

for _, rel in ipairs(SANDBOXED_TASK_FILES) do
  local chunk, err = loadfile(repoRoot .. "/" .. rel)
  check(rel .. " compiles", chunk ~= nil, err)
  if chunk then
    local hits = outsideSandbox(chunk)
    check(rel .. " uses only globals the engine's task sandbox provides",
      #hits == 0, "not in the sandbox: " .. table.concat(hits, "; "))
  end
end

print(string.format("%d checks, %d failed", count, failures))
os.exit(failures == 0 and 0 or 1)
