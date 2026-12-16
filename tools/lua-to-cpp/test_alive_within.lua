-- lua_cpp.alive_within vs the monster loop of aaaa_script_fixes_mp.anomaly_restrictor_update (same stub objects).
-- Positions are multiples of 1/4 so float (engine) and double (stub) distances are exact and equal.

local function vec(x, y, z)
	return { x = x, y = y, z = z, distance_to_sqr = function(a, b)
		return (a.x - b.x) ^ 2 + (a.y - b.y) ^ 2 + (a.z - b.z) ^ 2
	end }
end

math.randomseed(11)
local function q() return math.random(-800, 800) / 4 end

local failures, sets = 0, 0
for round = 1, 300 do
	harness_objects = {}
	local db_online_monsters = {}
	local cx, cz = q(), q()
	for i = 1, math.random(0, 80) do
		local id = math.random(1, 70000) -- ids above 65535 too (engine-ids32)
		local near = math.random() < 0.7 -- most around the anomaly, so both checks are exercised near their edges
		local alive, x, y, z = math.random() < 0.8, near and cx + q() / 4 or q(), q() / 8, near and cz + q() / 4 or q()
		harness_objects[id] = { alive, x, y, z }
		db_online_monsters[id] = { alive = function() return alive end, position = function() return vec(x, y, z) end }
	end
	local new_pos, cache_cam_pos = vec(cx, q() / 8, cz), vec(cx + q(), q() / 8, cz + q())
	local radius = math.random(1, 120) / 4 + 20
	local radius_sqr = radius * radius
	local cache_cam_limit_sqr = (150 + radius) * (150 + radius)

	-- Lua, as shipped
	local lua_out = {}
	for id, entity in pairs(db_online_monsters) do
		if entity:alive() then
			local pos = entity:position()
			if pos:distance_to_sqr(new_pos) < radius_sqr then
				if pos:distance_to_sqr(cache_cam_pos) < cache_cam_limit_sqr then
					lua_out[id] = true
				end
			end
		end
	end

	local native_out = { [-1] = true } -- existing entries stay, as in the Lua loop
	local n = lua_cpp.alive_within(db_online_monsters, new_pos.x, new_pos.y, new_pos.z, radius_sqr,
		cache_cam_pos.x, cache_cam_pos.y, cache_cam_pos.z, cache_cam_limit_sqr, native_out)

	native_out[-1] = nil
	local count = 0
	for id in pairs(lua_out) do
		count = count + 1
		if not native_out[id] then failures = failures + 1 end
	end
	for id in pairs(native_out) do
		if not lua_out[id] then failures = failures + 1 end
	end
	if n ~= count then failures = failures + 1 end
	sets = sets + count
end
print(("alive_within: 300 random scenes, %d monsters in range, %d mismatches"):format(sets, failures))
if failures > 0 then error("alive_within differs from the Lua loop") end
print("ALL OK")
