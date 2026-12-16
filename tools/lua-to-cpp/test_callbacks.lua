-- Native callback dispatcher vs the Lua one (axr_main.make_callback over _g_patches spairs).
-- Loads the real gamedata/scripts/axr_main.script and the spairs code of _g_patches.script with stubs,
-- then compares call order, arguments, mid-dispatch changes and errors, and benchmarks both.
-- Run: tools/lua-to-cpp/run.sh   (arg[1] = gamedata/scripts folder)

local dir = arg[1] or "gamedata/scripts"

local function read(path)
	local f = assert(io.open(path, "rb"))
	local s = f:read("*a")
	f:close()
	return s
end

-- stubs for what axr_main and the spairs block touch while loading
_G.printf = function(fmt, ...)
	local args = {...}
	for i = 1, select("#", ...) do args[i] = tostring(args[i]) end
	_G.last_printf = string.format(fmt, unpack(args, 1, select("#", ...)))
end
_G.callstack = function() end
_G.CALLBACKS_PRE, _G.CALLBACKS_NORMAL, _G.CALLBACKS_POST = 0, 1, 2
_G.ini_file_ex = function()
	return { section_exist = function() return true end, w_value = function() end, save = function() end }
end
_G.get_console = function() return { execute = function() end } end
_G.getFS = function() return { update_path = function() return "" end } end

-- spairs as shipped (_g_patches.script, from _G.nil_func to "Simpler is_empty")
do
	local src = read(dir .. "/_g_patches.script")
	local a = assert(src:find("_G.nil_func", 1, true))
	local b = assert(src:find("-- Simpler is_empty", 1, true))
	local s2 = assert(src:find("-- Generic sorting funcs for spairs", 1, true))
	local e2 = assert(src:find("-- Send additional arguments", 1, true))
	local prelude = "local math_floor, math_min = math.floor, math.min\n"
	assert(loadstring(prelude .. src:sub(a, b - 1) .. src:sub(s2, e2 - 1), "=spairs"))()
end

-- axr_main as a module (own environment over _G, as the engine loads scripts)
local function load_module(name)
	local chunk = assert(loadstring(read(dir .. "/" .. name .. ".script"), "=" .. name))
	local env = setmetatable({}, { __index = _G })
	setfenv(chunk, env)
	chunk()
	_G[name] = env
	return env
end
local axr = load_module("axr_main")
local native = assert(xr_callbacks, "xr_callbacks not opened")

local failures = 0
local function check(ok, what)
	if not ok then
		failures = failures + 1
		print("  FAIL: " .. what)
	end
end

local function run_both(f)
	native.enabled = false
	local a = f()
	native.enabled = true
	local b = f()
	native.enabled = false
	return a, b
end

local function same(a, b)
	if #a ~= #b then return false end
	for i = 1, #a do
		if a[i] ~= b[i] then return false end
	end
	return true
end

-- 1. random registrations: order, tiers, before/after, table listeners, arguments with nil holes
do
	math.randomseed(7)
	local log = {}
	local n_cb = 0
	for round = 1, 60 do
		local name = "test_cb_" .. round
		axr.callback_add(name)
		local funcs = {}
		local count = math.random(0, 40)
		for i = 1, count do
			local f
			if math.random() < 0.2 then
				f = {}
				f[name] = function(self, ...) log[#log + 1] = ("t%d:%d:%s"):format(i, select("#", ...), tostring((select(2, ...)))) end
			else
				f = function(...) log[#log + 1] = ("f%d:%d:%s"):format(i, select("#", ...), tostring((select(2, ...)))) end
			end
			funcs[i] = f
			local before, after
			if i > 1 and math.random() < 0.3 then before = { funcs[math.random(1, i - 1)] } end
			if i > 1 and math.random() < 0.2 then after = funcs[math.random(1, i - 1)] end
			local tier = ({ CALLBACKS_PRE, CALLBACKS_NORMAL, CALLBACKS_POST, nil })[math.random(1, 4)]
			pcall(axr.callback_set, name, f, before, after, tier)
		end
		-- some removals and re-registrations
		for i = 1, count do
			if math.random() < 0.15 then axr.callback_unset(name, funcs[i]) end
			if math.random() < 0.05 then pcall(axr.callback_set, name, funcs[i]) end
		end
		local a, b = run_both(function()
			log = {}
			axr.make_callback(name, "x", nil, 3, nil)
			return log
		end)
		check(#a == #b and same(a, b), "random order " .. name .. " lua=" .. #a .. " native=" .. #b)
		check(native.count(name) == #a, "count " .. name)
		n_cb = n_cb + #a
	end
	print(("1. random registries: 60 callbacks, %d listener calls compared"):format(n_cb))
end

-- 2. changes during a dispatch
do
	local log = {}
	local name = "test_mid"
	axr.callback_add(name)
	local f1, f2, f3, f4, late
	late = function() log[#log + 1] = "late" end
	f1 = function() log[#log + 1] = "f1"; axr.callback_unset(name, f3) end            -- removes a later one
	f2 = function() log[#log + 1] = "f2"; axr.callback_set(name, late) end           -- adds one
	f3 = function() log[#log + 1] = "f3" end
	f4 = function() log[#log + 1] = "f4"; axr.callback_unset(name, f4) end           -- removes itself
	local function setup()
		for _, f in ipairs({ f1, f2, f3, f4, late }) do axr.callback_unset(name, f) end
		for _, f in ipairs({ f1, f2, f3, f4 }) do axr.callback_set(name, f) end
	end
	local a, b = run_both(function()
		setup()
		log = {}
		axr.make_callback(name)
		log[#log + 1] = "|"
		axr.make_callback(name)
		return log
	end)
	check(same(a, b), "mid-dispatch changes: lua=" .. table.concat(a, ",") .. " native=" .. table.concat(b, ","))
	print("2. changes during a dispatch: " .. table.concat(b, ","))
end

-- 3. error in a listener stops the dispatch and reaches the caller
do
	local log = {}
	local name = "test_err"
	axr.callback_add(name)
	axr.callback_set(name, function() log[#log + 1] = "a" end)
	axr.callback_set(name, function() error("boom") end)
	axr.callback_set(name, function() log[#log + 1] = "c" end)
	local a, b = run_both(function()
		log = {}
		local ok, err = pcall(axr.make_callback, name)
		log[#log + 1] = tostring(ok) .. ":" .. tostring(err):match("boom")
		return log
	end)
	check(same(a, b), "error: lua=" .. table.concat(a, ",") .. " native=" .. table.concat(b, ","))
	print("3. error in a listener: " .. table.concat(b, ","))
end

-- 4. callback that was never added
do
	local missing
	_G.on_native_missing = function(name) missing = name end
	native.enabled = false
	_G.last_printf = nil
	axr.make_callback("no_such_cb")
	local lua_msg = _G.last_printf
	native.enabled = true
	axr.make_callback("no_such_cb")
	native.enabled = false
	check(lua_msg and lua_msg:find("no_such_cb", 1, true) and missing == "no_such_cb", "missing callback reported")
	check(native.count("no_such_cb") == -1, "count of a missing callback")
	print("4. missing callback: lua printf + native hook, count -1")
end

-- 5. profiling path gives the same results
do
	local log = {}
	local name = "test_prof"
	axr.callback_add(name)
	for i = 1, 5 do axr.callback_set(name, function(x) log[#log + 1] = i * x end) end
	harness_set_profiling(true)
	local before = harness_profiled_calls()
	local a, b = run_both(function() log = {}; axr.make_callback(name, 2); return log end)
	harness_set_profiling(false)
	check(same(a, b), "profiling order")
	check(harness_profiled_calls() - before == 5, "profiling hook called once per listener")
	print("5. profiling: same order, hook called per listener")
end

-- 5b. listener counts the engine reads without Lua (bullet callbacks, second frame thread)
do
	check(harness_watched("bullet_on_update") == -1, "watched count unknown before the callback exists")
	axr.callback_add("bullet_on_update")
	check(harness_watched("bullet_on_update") == 0, "watched count 0 after callback_add")
	local f = function() end
	axr.callback_set("bullet_on_update", f)
	check(harness_watched("bullet_on_update") == 1, "watched count 1 after callback_set")
	axr.callback_unset("bullet_on_update", f)
	check(harness_watched("bullet_on_update") == 0, "watched count 0 after callback_unset")
	check(harness_watched("actor_on_update") == -1, "not watched: -1")
	print("5b. watched listener counts follow callback_add/set/unset")
end

-- 6. benchmark: actor_on_update-like (70 listeners), npc_on_update-like (1), bullet_on_update-like (0)
do
	local sink = 0
	local function bench(label, listeners, iters)
		local name = "bench_" .. label
		axr.callback_add(name)
		for i = 1, listeners do
			axr.callback_set(name, function(a, b) sink = sink + 1 end)
		end
		local res = {}
		for _, mode in ipairs({ false, true, false, true }) do
			native.enabled = mode
			collectgarbage("collect")
			collectgarbage("stop")
			local m0 = collectgarbage("count")
			local t0 = harness_clock()
			for k = 1, iters do axr.make_callback(name, k, 0.016) end
			local t = harness_clock() - t0
			local kb = collectgarbage("count") - m0
			collectgarbage("restart")
			res[mode] = { t * 1000 / iters, kb * 1024 / iters } -- us per dispatch, bytes per dispatch
		end
		native.enabled = false
		print(("   %-16s %3d listeners: lua %8.2f us %6d B/call | native %7.2f us %4d B/call | x%.1f"):format(
			label, listeners, res[false][1], res[false][2], res[true][1], res[true][2], res[false][1] / res[true][1]))
		return res
	end
	print("6. benchmark (LuaJIT, JIT on, garbage per dispatch):")
	bench("actor_on_update", 70, 20000)
	bench("npc_on_update", 1, 200000)
	bench("bullet_on_update", 0, 200000)
	jit.off()
	print("   JIT off:")
	bench("actor_on_upd_nj", 70, 5000)
	bench("npc_on_upd_nj", 1, 100000)
	jit.on()
end

if failures > 0 then
	error(failures .. " check(s) failed")
end
print("ALL OK")
