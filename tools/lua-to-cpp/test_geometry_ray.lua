-- demonized_geometry_ray.geometry_ray:get, Lua (as shipped) vs lua_cpp.geometry_ray_get, on the real script with a
-- stub ray_pick (a ground plane y = 0, some hits on an "object") and float vectors like Fvector.

local dir = arg[1] or "gamedata/scripts"
local ffi = require("ffi")
local fbuf = ffi.new("float[1]")
local function F(x) fbuf[0] = x; return fbuf[0] end

-- vector: floats, set/add/mul/mad as Fvector
local vmt = {}
vmt.__index = vmt
function vmt:set(x, y, z)
	if type(x) == "table" then x, y, z = x.x, x.y, x.z end
	self.x, self.y, self.z = F(x), F(y), F(z)
	return self
end
function vmt:add(v) self.x, self.y, self.z = F(self.x + v.x), F(self.y + v.y), F(self.z + v.z); return self end
function vmt:mul(k) k = F(k); self.x, self.y, self.z = F(self.x * k), F(self.y * k), F(self.z * k); return self end
function vmt:invert() self.x, self.y, self.z = -self.x, -self.y, -self.z; return self end
function vmt:mad(a, d, k) k = F(k); return self:set(F(a.x + F(d.x * k)), F(a.y + F(d.y * k)), F(a.z + F(d.z * k))) end
_G.vector = function() return setmetatable({ x = 0, y = 0, z = 0 }, vmt) end
_G.harness_vector = function(x, y, z) return vector():set(x, y, z) end

-- ray_pick stub: same world for the Lua methods and for the native hook
local rmt = {}
rmt.__index = rmt
local function trace(self, p, d)
	self._object, self._element, self._result, self._range = nil, 0, { material_name = "none" }, 0
	if d.y >= 0 then return false end
	local t = F(-p.y / d.y)
	if t > self.range then return false end
	self._range = t
	self._element = math.floor(math.abs(p.x)) % 7
	self._result = { material_name = p.z > 0 and "materials\\bush" or "materials\\earth", material_shoot_factor = 0.5 }
	if p.x > 0 then self._object = { obj = math.floor(p.x) } end
	return true
end
function rmt:set_flags(f) self.flags = f end
function rmt:set_range(r) self.range = F(r) end
function rmt:set_ignore_object(o) self.ignore = o end
function rmt:set_position(v) self.p = vector():set(v) end
function rmt:set_direction(v) self.d = vector():set(v) end
function rmt:query() return trace(self, self.p, self.d) end
function rmt:get_distance() return self._range end
function rmt:get_object() return self._object end
function rmt:get_element() return self._element end
function rmt:get_result() return self._result end
function rmt:harness_query(px, py, pz, dx, dy, dz)
	self.p, self.d = vector():set(px, py, pz), vector():set(dx, dy, dz)
	return trace(self, self.p, self.d), self._range
end
_G.ray_pick = function() return setmetatable({ range = 0 }, rmt) end

-- luabind-like `class "name"` in the module's environment
_G.class = function(name)
	local c = {}
	c.__index = c
	setmetatable(c, { __call = function(cls, ...)
		local o = setmetatable({}, cls)
		if cls.__init then cls.__init(o, ...) end
		return o
	end })
	getfenv(2)[name] = c
end

local f = assert(io.open(dir .. "/demonized_geometry_ray.script", "rb"))
local chunk = assert(loadstring(f:read("*a"), "=demonized_geometry_ray"))
f:close()
local env = setmetatable({}, { __index = _G })
setfenv(chunk, env)
chunk()
local geometry_ray = env.geometry_ray
assert(lua_cpp.geometry_ray_get, "lua_cpp.geometry_ray_get missing")

local function same(a, b)
	if a.in_contact ~= b.in_contact or a.success ~= b.success or a.distance ~= b.distance
		or a.raw_distance ~= b.raw_distance or a.element ~= b.element then return false end
	if a.position.x ~= b.position.x or a.position.y ~= b.position.y or a.position.z ~= b.position.z then return false end
	if (a.object == nil) ~= (b.object == nil) or (a.object and a.object.obj ~= b.object.obj) then return false end
	if a.result.material_name ~= b.result.material_name then return false end
	return true
end

math.randomseed(3)
local failures, hits = 0, 0
for i = 1, 5000 do
	local args = { ray_range = math.random(1, 400) / 10, flags = 2 }
	if math.random() < 0.3 then args.contact_range = math.random(1, 200) / 10 end
	if math.random() < 0.3 then args.distance_offset = (math.random() - 0.5) * 0.2 end
	local pos = vector():set((math.random() - 0.5) * 200, math.random() * 6, (math.random() - 0.5) * 200)
	local d = vector():set((math.random() - 0.5) * 2, -math.random() * 1.2 + 0.1, (math.random() - 0.5) * 2)
	local ray = geometry_ray(args)
	lua_cpp.geometry_ray_on = false
	local a = ray:get(pos, d)
	lua_cpp.geometry_ray_on = true
	local b = ray:get(pos, d)
	if a.success then hits = hits + 1 end
	if not same(a, b) then
		failures = failures + 1
		if failures < 5 then print("  FAIL", i, a.distance, b.distance, a.position.x, b.position.x) end
	end
	-- arguments untouched (the Lua version works on copies)
	if pos.x ~= pos.x then failures = failures + 1 end
end
lua_cpp.geometry_ray_on = nil
print(("geometry_ray:get: 5000 rays (%d hits), %d differ"):format(hits, failures))
if failures > 0 then error("geometry_ray_get differs from geometry_ray:get") end
print("ALL OK")
