-- Repo-wide guard test (A5):
-- On Logitech's luaworks engine, log.error, log.warning and log.information
-- send SIGUSR2 to libcrashlog, writing a ~275 KB JSON crash log + fsync to
-- flash and stalling the engine ~0.45 s each time. Calling any of them inside
-- a repeating task loop (while/repeat + sleep/yield wait) turns a persistent
-- error into gigabytes/day of flash writes.
--
-- Scans every .lua file under payload/ and fails if log.error, log.warning or
-- log.information appears inside any repeating task loop.
--
-- Run from the repo root:
--   luajit tools/touch-validator/lua-repeating-log-guard-test.lua

local scriptDir = debug.getinfo(1, "S").source:match("^@(.*/)") or "./"
local repoRoot = scriptDir .. "../.."

-- Tokenize Lua 5.1 source while stripping comments and string literals,
-- preserving 1-based line numbers on every emitted token.
local function tokenize(src)
  local tokens = {}
  local i, n, line = 1, #src, 1

  local function skipLongBracket(pos)
    if src:sub(pos, pos) ~= "[" then return nil end
    local eqStart = pos + 1
    local eqEnd = eqStart
    while eqEnd <= n and src:sub(eqEnd, eqEnd) == "=" do
      eqEnd = eqEnd + 1
    end
    if src:sub(eqEnd, eqEnd) ~= "[" then return nil end
    local closing = "]" .. string.rep("=", eqEnd - eqStart) .. "]"
    local closeStart, closeEnd = src:find(closing, eqEnd + 1, true)
    local target = closeEnd or n
    for j = pos, target do
      if src:sub(j, j) == "\n" then line = line + 1 end
    end
    return target + 1
  end

  while i <= n do
    local c = src:sub(i, i)
    if c == "\n" then
      line = line + 1
      i = i + 1
    elseif c:match("%s") then
      i = i + 1
    elseif c == "-" and src:sub(i + 1, i + 1) == "-" then
      local afterLong = skipLongBracket(i + 2)
      if afterLong then
        i = afterLong
      else
        local nl = src:find("\n", i + 2, true)
        if nl then
          line = line + 1
          i = nl + 1
        else
          i = n + 1
        end
      end
    elseif c == '"' or c == "'" then
      local quote = c
      i = i + 1
      while i <= n do
        local ch = src:sub(i, i)
        if ch == "\\" then
          if src:sub(i + 1, i + 1) == "\n" then line = line + 1 end
          i = i + 2
        elseif ch == quote then
          i = i + 1
          break
        else
          if ch == "\n" then line = line + 1 end
          i = i + 1
        end
      end
      tokens[#tokens + 1] = { kind = "str", text = "", line = line }
    elseif c == "[" and (src:sub(i + 1, i + 1) == "[" or src:sub(i + 1, i + 1) == "=") then
      local afterLong = skipLongBracket(i)
      if afterLong then
        tokens[#tokens + 1] = { kind = "str", text = "", line = line }
        i = afterLong
      else
        tokens[#tokens + 1] = { kind = "sym", text = "[", line = line }
        i = i + 1
      end
    elseif c:match("[%a_]") then
      local j = i + 1
      while j <= n and src:sub(j, j):match("[%w_]") do
        j = j + 1
      end
      tokens[#tokens + 1] = { kind = "word", text = src:sub(i, j - 1), line = line }
      i = j
    elseif c:match("%d") then
      local j = i + 1
      while j <= n and src:sub(j, j):match("[%w%.]") do
        j = j + 1
      end
      tokens[#tokens + 1] = { kind = "num", text = src:sub(i, j - 1), line = line }
      i = j
    elseif c == "." then
      if src:sub(i, i + 2) == "..." then
        tokens[#tokens + 1] = { kind = "sym", text = "...", line = line }
        i = i + 3
      elseif src:sub(i, i + 1) == ".." then
        tokens[#tokens + 1] = { kind = "sym", text = "..", line = line }
        i = i + 2
      else
        tokens[#tokens + 1] = { kind = "sym", text = ".", line = line }
        i = i + 1
      end
    else
      tokens[#tokens + 1] = { kind = "sym", text = c, line = line }
      i = i + 1
    end
  end
  return tokens
end

local SLEEP_CALLS = {
  sleep = true,
  blockingSleep = true,
  sleepUntil = true,
  blockingSleepUntil = true,
  waitForMessage = true,
  yieldSocketRecv = true,
  yieldSocketSend = true,
  yieldMessage = true,
  yield = true,
}

local FORBIDDEN_LOG_LEVELS = {
  error = true,
  warning = true,
  information = true,
}

local function scanSource(src, label)
  local tokens = tokenize(src)
  local stack = {}
  local violations = {}
  local loopsChecked = 0
  local i, m = 1, #tokens

  local function markEnclosingLoopsSleep()
    for s = #stack, 1, -1 do
      if stack[s].kind == "while" or stack[s].kind == "repeat" then
        stack[s].hasSleep = true
      end
    end
  end

  local function recordEnclosingLoopsCrashLog(tokLine, callName)
    for s = #stack, 1, -1 do
      if stack[s].kind == "while" or stack[s].kind == "repeat" then
        stack[s].crashLogs[#stack[s].crashLogs + 1] = {
          line = tokLine,
          call = callName,
        }
        break
      end
    end
  end

  local function closeLoop(blk)
    if blk.hasSleep then
      loopsChecked = loopsChecked + 1
      for _, hit in ipairs(blk.crashLogs) do
        violations[#violations + 1] = string.format(
          "%s:%d: %s inside repeating %s loop (started at line %d)",
          label, hit.line, hit.call, blk.kind, blk.line
        )
      end
    end
  end

  while i <= m do
    local t = tokens[i]
    local prev = tokens[i - 1]
    local isField = prev and (prev.text == "." or prev.text == ":")

    if t.kind == "word" and not isField then
      if t.text == "while" then
        stack[#stack + 1] = {
          kind = "while",
          line = t.line,
          header = true,
          hasSleep = false,
          crashLogs = {},
        }
      elseif t.text == "for" then
        stack[#stack + 1] = { kind = "for", line = t.line, header = true }
      elseif t.text == "do" then
        local top = stack[#stack]
        if top and top.header then
          top.header = false
        else
          stack[#stack + 1] = { kind = "do", line = t.line }
        end
      elseif t.text == "if" or t.text == "function" then
        stack[#stack + 1] = { kind = t.text, line = t.line }
      elseif t.text == "repeat" then
        stack[#stack + 1] = {
          kind = "repeat",
          line = t.line,
          hasSleep = false,
          crashLogs = {},
        }
      elseif t.text == "until" then
        while #stack > 0 do
          local top = table.remove(stack)
          if top.kind == "repeat" then
            closeLoop(top)
            break
          end
        end
      elseif t.text == "end" then
        local top = table.remove(stack)
        if top and top.kind == "while" then
          closeLoop(top)
        end
      elseif t.text == "system" and i + 2 <= m and tokens[i + 1].text == "." and
          tokens[i + 2].kind == "word" and SLEEP_CALLS[tokens[i + 2].text] then
        markEnclosingLoopsSleep()
      elseif (t.text == "log" or t.text == "logger") and i + 3 <= m and
          tokens[i + 1].text == "." and tokens[i + 2].kind == "word" and
          FORBIDDEN_LOG_LEVELS[tokens[i + 2].text] and tokens[i + 3].text == "(" then
        recordEnclosingLoopsCrashLog(t.line, t.text .. "." .. tokens[i + 2].text)
      end
    end
    i = i + 1
  end

  assert(#stack == 0, string.format("%s: unbalanced block stack (%d open, top=%s:%s)",
    label, #stack, stack[#stack] and stack[#stack].kind or "?",
    stack[#stack] and tostring(stack[#stack].line) or "?"))
  return violations, loopsChecked
end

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

-- 1. Self-tests: prove the guard catches all forbidden levels and loop forms,
--    and ignores comments, string literals, non-sleeping loops, and boot paths.
do
  local v1 = scanSource([[
    local function t()
      while true do
        log.error("boom")
        system.sleep(5000)
      end
    end
  ]], "self:while-true-error")
  check("self-test: catches log.error in while true + sleep", #v1 == 1, v1[1])

  local v2 = scanSource([[
    while true do
      log.warning("warn")
      system.blockingSleep(1000)
    end
  ]], "self:while-true-warning")
  check("self-test: catches log.warning in while true + blockingSleep", #v2 == 1, v2[1])

  local v3 = scanSource([[
    while true do
      log.information("info")
      system.sleep(1000)
    end
  ]], "self:while-true-information")
  check("self-test: catches log.information in while true + sleep", #v3 == 1, v3[1])

  local v4 = scanSource([[
    while not stopRequested and not melodiousOff() do
      local ok, err = pcall(function()
        log.error("inside closure")
      end)
      system.sleep(250)
    end
  ]], "self:while-cond-closure")
  check("self-test: catches log.error inside while-not-stopRequested + closure + sleep", #v4 == 1, v4[1])

  local v5 = scanSource([[
    repeat
      log.warning("repeat warn")
      system.sleep(500)
    until stopRequested
  ]], "self:repeat-until")
  check("self-test: catches log.warning in repeat..until + sleep", #v5 == 1, v5[1])

  local v6 = scanSource([[
    -- Boot-time log.error outside repeating loop is allowed.
    log.error("boot failure")
    while true do
      -- log.error("commented out")
      local msg = "log.warning('in string')"
      local longMsg = [=[ log.information("in long string") ]=]
      log.notice("ok")
      system.sleep(5000)
    end
    while true do
      log.error("no sleep in this finite loop")
      break
    end
  ]], "self:clean")
  check("self-test: allows comments, strings, log.notice, boot log.error, and non-sleeping loops",
    #v6 == 0, table.concat(v6, "; "))
end

-- 2. Scan every .lua file under payload/.
local p = assert(io.popen('find "' .. repoRoot .. '/payload" -type f -name "*.lua" | sort'))
local files = {}
for path in p:lines() do
  files[#files + 1] = path
end
p:close()

check("discovered payload Lua files", #files >= 3, tostring(#files))

local totalLoops = 0
for _, path in ipairs(files) do
  local f = assert(io.open(path, "r"))
  local src = f:read("*a")
  f:close()
  local rel = path:gsub("^.*" .. "/payload/", "payload/")
  local violations, loops = scanSource(src, rel)
  totalLoops = totalLoops + loops
  check(rel .. ": zero log.error/warning/information in repeating loops (" .. loops .. " loops checked)",
    #violations == 0, table.concat(violations, "\n  "))
end

check("repo scan checked repeating loops across payload Lua", totalLoops >= 5, tostring(totalLoops))

print(string.format("%d/%d checks passed", count - failures, count))
os.exit(failures == 0 and 0 or 1)
