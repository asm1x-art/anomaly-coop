#pragma once
// Engine-facing part of the native callback dispatcher (script_callbacks_native.cpp); no Lua headers needed.
struct lua_State;

namespace script_callbacks_native
{
	// xr_callbacks table in a fresh script state (export_classes)
	void register_lua(lua_State* L);
	// lua_native_callbacks, lua_skip_unused_callbacks, lua_prof
	void register_console();
	// true when the axr_main callback `name` (one of the watched ones in script_callbacks_native.h: bullet_on_*)
	// has no listeners and skipping is on ([lua_cpp] skip_unused_engine_callbacks): the call site may skip building
	// its Lua arguments. Any thread: reads a counter, no Lua.
	bool unused(const char* name);
}
