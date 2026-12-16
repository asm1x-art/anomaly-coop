////////////////////////////////////////////////////////////////////////////
//	Module 		: script_callbacks_native.h
//	Description : Native dispatcher for axr_main script callbacks (SendScriptCallback / make_callback).
//
//	The Lua version (axr_main.make_callback over spairs) collects and heap-sorts the listener keys on every
//	call: a keys table, two closures and ~2 log2(n) comparator calls per listener, every frame for
//	actor_on_update and once per NPC update for npc_on_update. Here the sorted listener list is cached per
//	callback and rebuilt only when axr_main reports a change, so a dispatch allocates nothing.
//
//	Semantics kept from the Lua version: order by the priority axr_main stores as the value in
//	intercepts[name]; a listener removed during a dispatch is skipped if it has not run yet; a listener added
//	during a dispatch runs from the next dispatch on; tables/userdata are called as obj[name](obj, ...); an error
//	in a listener stops the dispatch and goes up to the caller.
//
//	Pure Lua C API (no engine types): the engine glue (script_callbacks_native.cpp) and the server-side test
//	harness (tools/lua-to-cpp/) both include this file. Include lua.h before it.
////////////////////////////////////////////////////////////////////////////
#pragma once

#include <vector>
#include <algorithm>
#include <atomic>
#include <cstring>

namespace script_callbacks_native
{
	// Filled in by the engine glue; null in the harness.
	struct hooks_t
	{
		bool profiling;                                          // time every listener call
		unsigned long long (*now)();                             // ticks for profiling
		// one listener call took `ticks`; name at name_idx, listener (function/table/userdata) at key_idx
		void (*on_call)(lua_State* L, int name_idx, int key_idx, unsigned long long ticks);
		// make_callback for a callback that was never added (the Lua version printf()s and prints a stack)
		void (*on_missing)(lua_State* L, const char* name);
	};

	inline hooks_t& hooks()
	{
		static hooks_t h = {false, nullptr, nullptr, nullptr};
		return h;
	}

	inline void* registry_key()
	{
		static char key;
		return &key;
	}

	// Callbacks whose listener count the engine reads without touching Lua (bullet callbacks run in the second
	// frame thread, mtBullets): kept up to date by bind/changed on the script thread; -1 = unknown.
	struct watched_t
	{
		const char* name;
		std::atomic<int> count;
	};
	inline watched_t* watched()
	{
		static watched_t w[] = {{"bullet_on_init", {-1}}, {"bullet_on_update", {-1}}, {"bullet_on_impact", {-1}},
		                        {"bullet_on_remove", {-1}}, {nullptr, {-1}}};
		return w;
	}
	inline watched_t* find_watched(const char* name)
	{
		if (name)
			for (watched_t* w = watched(); w->name; ++w)
				if (!strcmp(w->name, name))
					return w;
		return nullptr;
	}

	// entry = { [1] = intercepts[name], [2] = sorted listener array or false }
	enum { ENTRY_TABLE = 1, ENTRY_LIST = 2 };

	// Pushes the sorted listener array of the entry at `entry` (intercept table at `tbl`) and stores it in the entry.
	inline void rebuild(lua_State* L, int entry, int tbl)
	{
		struct item_t
		{
			lua_Number priority;
			int index;
		};
		std::vector<item_t> items;

		lua_newtable(L); // keys by index
		const int keys = lua_gettop(L);
		lua_pushnil(L);
		while (lua_next(L, tbl))
		{
			// the Lua version compares the values with `<`: only numbers are priorities
			if (lua_type(L, -1) == LUA_TNUMBER)
			{
				const int index = (int)items.size() + 1;
				items.push_back({lua_tonumber(L, -1), index});
				lua_pushvalue(L, -2);
				lua_rawseti(L, keys, index);
			}
			lua_pop(L, 1);
		}
		std::stable_sort(items.begin(), items.end(),
		                 [](const item_t& a, const item_t& b) { return a.priority < b.priority; });

		lua_createtable(L, (int)items.size(), 0);
		const int list = lua_gettop(L);
		for (size_t i = 0; i < items.size(); ++i)
		{
			lua_rawgeti(L, keys, items[i].index);
			lua_rawseti(L, list, (int)i + 1);
		}
		lua_pushvalue(L, list);
		lua_rawseti(L, entry, ENTRY_LIST);
		lua_remove(L, keys); // list stays on top
	}

	// xr_callbacks.dispatch(name, ...): the native make_callback
	inline int l_dispatch(lua_State* L)
	{
		const int top = lua_gettop(L);
		const int nargs = top - 1;

		lua_pushvalue(L, 1);
		lua_rawget(L, lua_upvalueindex(1));
		if (!lua_istable(L, -1))
		{
			if (hooks().on_missing)
				hooks().on_missing(L, lua_isstring(L, 1) ? lua_tostring(L, 1) : "nil");
			return 0;
		}
		const int entry = top + 1;
		lua_rawgeti(L, entry, ENTRY_TABLE);
		const int tbl = top + 2;
		lua_rawgeti(L, entry, ENTRY_LIST);
		if (!lua_istable(L, -1))
		{
			lua_pop(L, 1);
			rebuild(L, entry, tbl);
		}
		const int list = top + 3;
		const int n = (int)lua_objlen(L, list);
		if (!n)
			return 0;
		luaL_checkstack(L, nargs + 8, "xr_callbacks.dispatch");

		const hooks_t& h = hooks();
		for (int i = 1; i <= n; ++i)
		{
			lua_rawgeti(L, list, i);
			const int key = list + 1;
			lua_pushvalue(L, key);
			lua_rawget(L, tbl);
			const bool registered = !lua_isnil(L, -1);
			lua_pop(L, 1);
			if (!registered)
			{
				lua_settop(L, list);
				continue;
			}

			int call_args;
			if (lua_type(L, key) == LUA_TFUNCTION)
			{
				lua_pushvalue(L, key);
				call_args = nargs;
			}
			else
			{
				lua_pushvalue(L, 1);
				lua_gettable(L, key); // obj[name], metamethods included as in Lua
				if (!lua_toboolean(L, -1))
				{
					lua_settop(L, list);
					continue;
				}
				lua_pushvalue(L, key);
				call_args = nargs + 1;
			}
			for (int a = 2; a <= top; ++a)
				lua_pushvalue(L, a);

			if (h.profiling && h.now && h.on_call)
			{
				const unsigned long long t0 = h.now();
				lua_call(L, call_args, 0);
				h.on_call(L, 1, key, h.now() - t0);
			}
			else
				lua_call(L, call_args, 0);
			lua_settop(L, list);
		}
		return 0;
	}

	inline int count_at(lua_State* L, int cbt, int name_idx);

	// recounts a watched callback (name at name_idx) after bind/changed
	inline void update_watched(lua_State* L, int name_idx)
	{
		if (lua_type(L, name_idx) != LUA_TSTRING)
			return;
		if (watched_t* w = find_watched(lua_tostring(L, name_idx)))
			w->count.store(count_at(L, lua_upvalueindex(1), name_idx));
	}

	// xr_callbacks.bind(name, intercept_table or nil)
	inline int l_bind(lua_State* L)
	{
		lua_settop(L, 2);
		if (lua_isnil(L, 1))
			return 0;
		lua_pushvalue(L, 1);
		if (lua_istable(L, 2))
		{
			lua_createtable(L, 2, 0);
			lua_pushvalue(L, 2);
			lua_rawseti(L, -2, ENTRY_TABLE);
			lua_pushboolean(L, 0);
			lua_rawseti(L, -2, ENTRY_LIST);
		}
		else
			lua_pushnil(L);
		lua_rawset(L, lua_upvalueindex(1));
		update_watched(L, 1);
		return 0;
	}

	// xr_callbacks.changed(name): listeners or priorities of `name` changed
	inline int l_changed(lua_State* L)
	{
		lua_settop(L, 1);
		lua_pushvalue(L, 1);
		lua_rawget(L, lua_upvalueindex(1));
		if (lua_istable(L, -1))
		{
			lua_pushboolean(L, 0);
			lua_rawseti(L, -2, ENTRY_LIST);
		}
		lua_settop(L, 1);
		update_watched(L, 1);
		return 0;
	}

	// Number of listeners of `name` at stack top table `cbt`; -1 if the callback does not exist. Leaves the stack as it was.
	inline int count_at(lua_State* L, int cbt, int name_idx)
	{
		const int top = lua_gettop(L);
		lua_pushvalue(L, name_idx);
		lua_rawget(L, cbt);
		if (!lua_istable(L, -1))
		{
			lua_settop(L, top);
			return -1;
		}
		const int entry = lua_gettop(L);
		lua_rawgeti(L, entry, ENTRY_TABLE);
		lua_rawgeti(L, entry, ENTRY_LIST);
		if (!lua_istable(L, -1))
		{
			lua_pop(L, 1);
			rebuild(L, entry, entry + 1);
		}
		const int n = (int)lua_objlen(L, -1);
		lua_settop(L, top);
		return n;
	}

	// xr_callbacks.count(name): listeners of `name` (-1: no such callback)
	inline int l_count(lua_State* L)
	{
		lua_settop(L, 1);
		lua_pushinteger(L, count_at(L, lua_upvalueindex(1), 1));
		return 1;
	}

	// For the engine, any thread: listeners of a watched callback, -1 when unknown (not watched, not bound yet).
	inline int watched_count(const char* name)
	{
		watched_t* w = find_watched(name);
		return w ? w->count.load() : -1;
	}

	// Creates the registry table and the functions; leaves the global table `xr_callbacks` on the stack.
	inline void open(lua_State* L)
	{
		for (watched_t* w = watched(); w->name; ++w)
			w->count.store(-1); // a fresh state: unknown until axr_main binds
		lua_pushlightuserdata(L, registry_key());
		lua_newtable(L);
		lua_rawset(L, LUA_REGISTRYINDEX);

		lua_newtable(L);
		const struct
		{
			const char* name;
			lua_CFunction f;
		} funcs[] = {{"dispatch", l_dispatch}, {"bind", l_bind}, {"changed", l_changed}, {"count", l_count}};
		for (const auto& f : funcs)
		{
			lua_pushlightuserdata(L, registry_key());
			lua_rawget(L, LUA_REGISTRYINDEX);
			lua_pushcclosure(L, f.f, 1);
			lua_setfield(L, -2, f.name);
		}
		lua_pushvalue(L, -1);
		lua_setglobal(L, "xr_callbacks");
	}
}
