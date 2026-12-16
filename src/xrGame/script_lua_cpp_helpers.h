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

	// Creates the global table `lua_cpp` and leaves it on the stack.
	inline void open(lua_State* L)
	{
		lua_newtable(L);
		lua_pushcfunction(L, l_alive_within);
		lua_setfield(L, -2, "alive_within");
		lua_pushvalue(L, -1);
		lua_setglobal(L, "lua_cpp");
	}
}
