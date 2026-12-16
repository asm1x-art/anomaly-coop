-- `for id = 1, 65534 do local se = sim:object(id) ...` vs `for _, id in ipairs(sim:object_ids(false, false))`
-- on a stub alife with the engine's semantics: object_ids = registry ids ascending without the actor (id 0),
-- release removes the object and its children. Same visits, same releases, as long as ids stay below 65535;
-- ids above it are now seen too (engine-ids32).

local function make_world(seed, max_id)
	math.randomseed(seed)
	local objs = {}
	for i = 0, 3000 do
		local id = i == 0 and 0 or math.random(1, max_id)
		objs[id] = { id = id, parent_id = 65535, section = "s" .. math.random(1, 30) }
	end
	-- some children (items in boxes)
	local ids = {}
	for id in pairs(objs) do if id ~= 0 then ids[#ids + 1] = id end end
	for i = 1, #ids, 7 do
		local p = ids[math.random(1, #ids)]
		if p ~= ids[i] then objs[ids[i]].parent_id = p end
	end
	local sim = {}
	function sim:object(id) return objs[id] end
	function sim:object_ids(keytable, with_actor)
		assert(keytable == false and with_actor == false)
		local t = {}
		for id in pairs(objs) do if id ~= 0 then t[#t + 1] = id end end
		table.sort(t)
		return t
	end
	function sim:release(se)
		for id, o in pairs(objs) do if o.parent_id == se.id then objs[id] = nil end end
		objs[se.id] = nil
	end
	return sim, objs
end

-- loop bodies like the repo's: find first, release all matching (with children), collect children of a box
local bodies = {
	first = function(sim, id, log)
		local se = sim:object(id)
		if se and se.section == "s7" then log[#log + 1] = id; return true end
	end,
	release_all = function(sim, id, log)
		local se = sim:object(id)
		if se and (se.section == "s3" or se.section == "s4") then log[#log + 1] = id; sim:release(se) end
	end,
	children = function(sim, id, log)
		local se = sim:object(id)
		if se and se.parent_id ~= 65535 then log[#log + 1] = id .. ">" .. se.parent_id end
	end,
}

local failures, runs = 0, 0
for seed = 1, 20 do
	for name, body in pairs(bodies) do
		local sim1 = make_world(seed, 65534)
		local a = {}
		for id = 1, 65534 do if body(sim1, id, a) then break end end
		local sim2 = make_world(seed, 65534)
		local b = {}
		for _, id in ipairs(sim2:object_ids(false, false)) do if body(sim2, id, b) then break end end
		runs = runs + 1
		if table.concat(a, ",") ~= table.concat(b, ",") then
			failures = failures + 1
			print("  FAIL " .. name .. " seed " .. seed)
		end
	end
end
-- ids above 65534: the old loop misses them, the new one does not
local sim3, objs3 = make_world(5, 200000)
local high, seen = 0, 0
for id in pairs(objs3) do if id > 65534 then high = high + 1 end end
for _, id in ipairs(sim3:object_ids(false, false)) do if id > 65534 then seen = seen + 1 end end
print(("id sweeps: %d runs identical to 1..65534 (%d differ); ids above 65534: %d of %d seen"):format(runs - failures, failures, seen, high))
if failures > 0 or seen ~= high then error("id sweep differs") end
print("ALL OK")
