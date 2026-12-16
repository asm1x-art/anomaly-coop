-- weapon_cover_tilt's per-section SYS_GetParam cache vs SYS_GetParam itself (Anomaly's semantics on a stub ini):
-- the cache code is taken from the script as shipped.

local dir = arg[1] or "gamedata/scripts"
local f = assert(io.open(dir .. "/weapon_cover_tilt.script", "rb"))
local src = f:read("*a")
f:close()
local a = assert(src:find("local param_none = {}", 1, true))
local b = assert(src:find("\nend\n", a, true))

-- stub ini and SYS_GetParam as in Anomaly's _g (0: string, 2: number; missing -> def)
local ini = {
	wpn_ak = { hud = "wpn_ak_hud", class = "WP_AK74", kind = "w_rifle", inv_weight = "3.5", empty = "" },
	wpn_ak_hud = { fire_bone = "wpn_body", fire_point = "0,0.1,0.4", zoom_rotate_time = "0.3", bad = "x1" },
	wpn_binoc = { class = "WP_BINOC", ammo_class = "ammo_binoc" },
}
local calls = 0
_G.SYS_GetParam = function(typ, sec, key, def)
	calls = calls + 1
	local s = sec and ini[sec]
	local v = s and s[key]
	if v == nil then return def end
	if typ == 2 then return tonumber(v) or def end
	return v
end

local cached = assert(loadstring(src:sub(a, b + 4) .. "\nreturn SYS_GetParam", "=param_cache"))()

local secs = { "wpn_ak", "wpn_ak_hud", "wpn_binoc", "no_such", nil }
local keys = { "hud", "class", "kind", "inv_weight", "empty", "fire_bone", "fire_point", "zoom_rotate_time", "bad", "ammo_class", "missing" }
local defs = { nil, "", "def", 0, 0.25, "wpn_body" }
local failures, n = 0, 0
for round = 1, 3 do
	for _, typ in ipairs({ 0, 2 }) do
		for si = 1, #secs + 1 do
			for _, key in ipairs(keys) do
				for di = 1, #defs + 1 do
					local sec, def = secs[si], defs[di]
					local want = _G.SYS_GetParam(typ, sec, key, def)
					local got = cached(typ, sec, key, def)
					n = n + 1
					if want ~= got then
						failures = failures + 1
						print("  FAIL", typ, sec, key, def, want, got)
					end
				end
			end
		end
	end
end
calls = 0
for i = 1, 1000 do cached(0, "wpn_ak", "hud"); cached(2, "wpn_ak_hud", "zoom_rotate_time", 0.25) end
print(("param cache: %d lookups identical (%d differ); 2000 repeated reads -> %d SYS_GetParam calls"):format(n - failures, failures, calls))
if failures > 0 or calls > 0 then error("param cache differs") end
print("ALL OK")
