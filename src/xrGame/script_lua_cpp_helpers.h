////////////////////////////////////////////////////////////////////////////
//	Module 		: script_lua_cpp_helpers.h
//	Description : Hot Lua loops moved into C++ (engine task 7), global table `lua_cpp`. Each helper does exactly
//	              what the Lua loop it replaces did; the script keeps its Lua loop and picks by a flag
//	              (lua_cpp.<helper>_on, from [lua_cpp] in mod_system_lua_cpp.ltx).
//
//	Pure Lua C API plus an object lookup hook: the engine glue (script_callbacks_native.cpp) looks objects up in
//	the level, the server-side harness (tools/lua-to-cpp/) in a stub table. Include lua.h before it.
////////////////////////////////////////////////////////////////////////////
#pragma once

namespace script_lua_cpp
{
	struct object_info
	{
		bool alive;
		float x, y, z;
	};
	// id -> online object's state; false when there is no such object
	typedef bool (*lookup_fn)(double id, object_info& out);
	inline lookup_fn& lookup()
	{
		static lookup_fn f = nullptr;
		return f;
	}

	inline float dist_sqr(float ax, float ay, float az, float bx, float by, float bz)
	{
		// as Fvector::distance_to_sqr: in float
		const float dx = ax - bx, dy = ay - by, dz = az - bz;
		return dx * dx + dy * dy + dz * dz;
	}

	// lua_cpp.alive_within(ids, cx, cy, cz, radius_sqr, kx, ky, kz, cam_sqr, out) -> number of ids set in out
	// For every key `id` of `ids` (values are not read): if the object is alive, within sqrt(radius_sqr) of c and
	// within sqrt(cam_sqr) of k, out[id] = true. aaaa_script_fixes_mp.anomaly_restrictor_update's monster loop
	// (entity:alive(), entity:position():distance_to_sqr(...) twice: four engine calls and a vector per monster).
	inline int l_alive_within(lua_State* L)
	{
		luaL_checktype(L, 1, LUA_TTABLE);
		const float cx = (float)luaL_checknumber(L, 2), cy = (float)luaL_checknumber(L, 3), cz = (float)luaL_checknumber(L, 4);
		const lua_Number radius_sqr = luaL_checknumber(L, 5);
		const float kx = (float)luaL_checknumber(L, 6), ky = (float)luaL_checknumber(L, 7), kz = (float)luaL_checknumber(L, 8);
		const lua_Number cam_sqr = luaL_checknumber(L, 9);
		luaL_checktype(L, 10, LUA_TTABLE);
		lookup_fn find = lookup();
		int count = 0;
		lua_settop(L, 10);
		lua_pushnil(L);
		while (lua_next(L, 1))
		{
			lua_pop(L, 1); // value
			object_info o;
			if (lua_type(L, -1) == LUA_TNUMBER && find && find(lua_tonumber(L, -1), o) && o.alive &&
			    (lua_Number)dist_sqr(o.x, o.y, o.z, cx, cy, cz) < radius_sqr &&
			    (lua_Number)dist_sqr(o.x, o.y, o.z, kx, ky, kz) < cam_sqr)
			{
				lua_pushvalue(L, -1);
				lua_pushboolean(L, 1);
				lua_rawset(L, 10);
				++count;
			}
		}
		lua_pushinteger(L, count);
		return 1;
	}

	// ---------------------------------------------------------------- geometry_ray:get
	// demonized_geometry_ray.geometry_ray:get(position, direction) in one engine call instead of ~10 (two vector
	// copies, set_position, set_direction, query, get_distance x2, get_object, get_element, get_result).
	// The engine glue does the ray_pick parts (luabind types), the harness stubs them.
	struct ray_hooks_t
	{
		// sets position/direction on the ray_pick at ray_idx and queries it; raw = its get_distance() afterwards
		bool (*query)(lua_State* L, int ray_idx, const float pos[3], const float dir[3], float& raw);
		void (*read_vec)(lua_State* L, int idx, float out[3]); // a vector argument
		void (*push_vec)(lua_State* L, const float v[3]);       // a new vector
		// table at table_idx gets object, element and result of the ray_pick at ray_idx
		void (*set_result_fields)(lua_State* L, int ray_idx, int table_idx);
	};
	inline ray_hooks_t& ray_hooks()
	{
		static ray_hooks_t h = {nullptr, nullptr, nullptr, nullptr};
		return h;
	}

	// lua_cpp.geometry_ray_get(ray_pick, position, direction, ray_range, contact_range, distance_offset) -> result
	// table as geometry_ray:get builds it: in_contact, position, distance, raw_distance, success, object, element, result
	inline int l_geometry_ray_get(lua_State* L)
	{
		const ray_hooks_t& h = ray_hooks();
		const lua_Number ray_range = luaL_checknumber(L, 4);
		const lua_Number contact_range = luaL_checknumber(L, 5);
		const lua_Number offset = luaL_checknumber(L, 6);
		float pos[3], dir[3], raw = 0.f;
		h.read_vec(L, 2, pos);
		h.read_vec(L, 3, dir);
		const bool success = h.query(L, 1, pos, dir, raw);
		const lua_Number distance = success ? (lua_Number)raw : ray_range;

		lua_createtable(L, 0, 8);
		const int t = lua_gettop(L);
		lua_pushboolean(L, distance <= contact_range);
		lua_setfield(L, t, "in_contact");
		// position:add(direction:mul(distance + offset)), in float as Fvector does
		// (two statements: no fused multiply-add, Fvector::mul and ::add round each step)
		const float k = (float)(distance + offset);
		float end[3];
		for (int i = 0; i < 3; ++i)
		{
			const float m = dir[i] * k;
			end[i] = pos[i] + m;
		}
		h.push_vec(L, end);
		lua_setfield(L, t, "position");
		lua_pushnumber(L, distance);
		lua_setfield(L, t, "distance");
		lua_pushnumber(L, (lua_Number)raw);
		lua_setfield(L, t, "raw_distance");
		lua_pushboolean(L, success);
		lua_setfield(L, t, "success");
		h.set_result_fields(L, 1, t);
		return 1;
	}

	// Creates the global table `lua_cpp` and leaves it on the stack.
	inline void open(lua_State* L)
	{
		lua_newtable(L);
		lua_pushcfunction(L, l_alive_within);
		lua_setfield(L, -2, "alive_within");
		if (ray_hooks().query)
		{
			lua_pushcfunction(L, l_geometry_ray_get);
			lua_setfield(L, -2, "geometry_ray_get");
		}
		lua_pushvalue(L, -1);
		lua_setglobal(L, "lua_cpp");
	}
}
