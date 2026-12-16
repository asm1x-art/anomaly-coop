// Server-side test harness for the native Lua helpers (task 7): runs a test script under LuaJIT with the
// engine's native modules opened exactly as the engine does. Build and run: tools/lua-to-cpp/run.sh
#include <lua.hpp>
#include <chrono>
#include <cstdio>
#include <cstring>

#include "../../src/xrGame/script_callbacks_native.h"
#include "../../src/xrGame/script_lua_cpp_helpers.h"

// stub level for lua_cpp helpers: harness_objects[id] = {alive, x, y, z}
static lua_State* g_L = nullptr;
static bool stub_lookup(double id, script_lua_cpp::object_info& out)
{
	lua_getglobal(g_L, "harness_objects");
	lua_pushnumber(g_L, id);
	lua_gettable(g_L, -2);
	const bool found = lua_istable(g_L, -1);
	if (found)
	{
		lua_rawgeti(g_L, -1, 1);
		out.alive = lua_toboolean(g_L, -1) != 0;
		lua_rawgeti(g_L, -2, 2);
		out.x = (float)lua_tonumber(g_L, -1);
		lua_rawgeti(g_L, -3, 3);
		out.y = (float)lua_tonumber(g_L, -1);
		lua_rawgeti(g_L, -4, 4);
		out.z = (float)lua_tonumber(g_L, -1);
		lua_pop(g_L, 4);
	}
	lua_pop(g_L, 2);
	return found;
}

// stub ray hooks for lua_cpp.geometry_ray_get: the ray is a test table with :harness_query(px,py,pz,dx,dy,dz)
// -> success, raw distance and fields _object/_element/_result; vectors are tables {x,y,z} made by harness_vector
static bool stub_ray_query(lua_State* L, int ray, const float p[3], const float d[3], float& raw)
{
	lua_getfield(L, ray, "harness_query");
	lua_pushvalue(L, ray);
	for (int i = 0; i < 3; ++i)
		lua_pushnumber(L, p[i]);
	for (int i = 0; i < 3; ++i)
		lua_pushnumber(L, d[i]);
	lua_call(L, 7, 2);
	const bool ok = lua_toboolean(L, -2) != 0;
	raw = (float)lua_tonumber(L, -1);
	lua_pop(L, 2);
	return ok;
}
static void stub_read_vec(lua_State* L, int idx, float out[3])
{
	const char* k[3] = {"x", "y", "z"};
	for (int i = 0; i < 3; ++i)
	{
		lua_getfield(L, idx, k[i]);
		out[i] = (float)lua_tonumber(L, -1);
		lua_pop(L, 1);
	}
}
static void stub_push_vec(lua_State* L, const float v[3])
{
	lua_getglobal(L, "harness_vector");
	for (int i = 0; i < 3; ++i)
		lua_pushnumber(L, v[i]);
	lua_call(L, 3, 1);
}
static void stub_set_result_fields(lua_State* L, int ray, int t)
{
	const char* f[3][2] = {{"_object", "object"}, {"_element", "element"}, {"_result", "result"}};
	for (auto& x : f)
	{
		lua_getfield(L, ray, x[0]);
		lua_setfield(L, t, x[1]);
	}
}

static unsigned long long now_ticks()
{
	return (unsigned long long)std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

static unsigned long long g_profiled_calls = 0, g_profiled_ticks = 0;
static void on_call(lua_State*, int, int, unsigned long long ticks)
{
	++g_profiled_calls;
	g_profiled_ticks += ticks;
}

static void on_missing(lua_State* L, const char* name)
{
	lua_getglobal(L, "on_native_missing");
	if (lua_isfunction(L, -1))
	{
		lua_pushstring(L, name);
		lua_call(L, 1, 0);
	}
	else
		lua_pop(L, 1);
}

static int l_clock(lua_State* L)
{
	lua_pushnumber(L, (lua_Number)now_ticks() / 1e6); // ms
	return 1;
}

static int l_set_profiling(lua_State* L)
{
	script_callbacks_native::hooks().profiling = lua_toboolean(L, 1) != 0;
	return 0;
}

static int l_watched(lua_State* L)
{
	lua_pushinteger(L, script_callbacks_native::watched_count(luaL_checkstring(L, 1)));
	return 1;
}

static int l_profiled(lua_State* L)
{
	lua_pushnumber(L, (lua_Number)g_profiled_calls);
	return 1;
}

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		fprintf(stderr, "usage: harness <test.lua> [args...]\n");
		return 2;
	}
	lua_State* L = luaL_newstate();
	luaL_openlibs(L);

	auto& h = script_callbacks_native::hooks();
	h.now = now_ticks;
	h.on_call = on_call;
	h.on_missing = on_missing;
	script_callbacks_native::open(L);
	lua_pop(L, 1);
	g_L = L;
	script_lua_cpp::lookup() = stub_lookup;
	script_lua_cpp::ray_hooks() = {stub_ray_query, stub_read_vec, stub_push_vec, stub_set_result_fields};
	script_lua_cpp::open(L);
	lua_pop(L, 1);

	lua_register(L, "harness_clock", l_clock);
	lua_register(L, "harness_set_profiling", l_set_profiling);
	lua_register(L, "harness_profiled_calls", l_profiled);
	lua_register(L, "harness_watched", l_watched);

	lua_newtable(L);
	for (int i = 2; i < argc; ++i)
	{
		lua_pushstring(L, argv[i]);
		lua_rawseti(L, -2, i - 1);
	}
	lua_setglobal(L, "arg");

	if (luaL_dofile(L, argv[1]))
	{
		fprintf(stderr, "FAIL: %s\n", lua_tostring(L, -1));
		lua_close(L);
		return 1;
	}
	lua_close(L);
	return 0;
}
