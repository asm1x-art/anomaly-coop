////////////////////////////////////////////////////////////////////////////
//	Module 		: script_callbacks_native.cpp
//	Description : Engine side of the native callback dispatcher (script_callbacks_native.h):
//	              switches from [lua_cpp] (mod_system_lua_cpp.ltx), console commands, the per-listener Lua
//	              profiler (lua_prof <seconds>) and listener counts for engine call sites.
////////////////////////////////////////////////////////////////////////////
#include "stdafx.h"
#include "pch_script.h"
#include "script_callbacks_native_api.h"
#include "script_callbacks_native.h"
#include "script_lua_cpp_helpers.h"
#include "Level.h"
#include "Entity.h"
#include "raypick.h"
#include <luabind/detail/convert_to_lua.hpp>
#include "script_engine.h"
#include "ai_space.h"
#include "../xrEngine/xr_ioconsole.h"
#include "../xrEngine/xr_ioc_cmd.h"
#include "../xrCore/profiler.h"

namespace
{
	int g_native_callbacks = 1; // [lua_cpp] native_callbacks, console lua_native_callbacks
	int g_skip_unused = 1;      // [lua_cpp] skip_unused_engine_callbacks, console lua_skip_unused_callbacks
	int g_native_helpers = 1;   // [lua_cpp] native_helpers, console lua_native_helpers: lua_cpp.alive_within
	int g_native_ray = 1;       // [lua_cpp] native_geometry_ray, console lua_native_geometry_ray: geometry_ray:get
	int g_prof_top = 40;        // [lua_cpp] prof_top: lines in a lua_prof report
	bool g_settings_read = false;

	void read_settings()
	{
		if (g_settings_read || !pSettings)
			return;
		g_settings_read = true;
		LPCSTR s = "lua_cpp";
		if (!pSettings->section_exist(s))
			return;
		if (pSettings->line_exist(s, "native_callbacks"))
			g_native_callbacks = pSettings->r_bool(s, "native_callbacks") ? 1 : 0;
		if (pSettings->line_exist(s, "skip_unused_engine_callbacks"))
			g_skip_unused = pSettings->r_bool(s, "skip_unused_engine_callbacks") ? 1 : 0;
		if (pSettings->line_exist(s, "native_helpers"))
			g_native_helpers = pSettings->r_bool(s, "native_helpers") ? 1 : 0;
		if (pSettings->line_exist(s, "native_geometry_ray"))
			g_native_ray = pSettings->r_bool(s, "native_geometry_ray") ? 1 : 0;
		if (pSettings->line_exist(s, "prof_top"))
			g_prof_top = pSettings->r_s32(s, "prof_top");
	}

	lua_State* script_lua()
	{
		return g_ai_space ? ai().script_engine().lua() : nullptr;
	}

	// <table>.<field> = value in the running Lua state
	void set_lua_flag(const char* field, bool value, const char* table = "xr_callbacks")
	{
		lua_State* L = script_lua();
		if (!L)
			return;
		lua_getglobal(L, table);
		if (lua_istable(L, -1))
		{
			lua_pushboolean(L, value);
			lua_setfield(L, -2, field);
		}
		lua_pop(L, 1);
	}

	// ---------------------------------------------------------------- profiler
	struct listener_stat
	{
		shared_str callback;
		shared_str label;
		u64 ticks = 0;
		u64 max_ticks = 0;
		u32 calls = 0;
	};
	xr_map<std::pair<const void*, const void*>, listener_stat> g_stats;
	u32 g_prof_end_time = 0;
	u32 g_prof_start_frame = 0;
	u32 g_prof_start_time = 0;

	unsigned long long prof_now() { return CPU::QPC(); }

	// "file.script:line" of the function at `idx` (pops nothing)
	void function_label(lua_State* L, int idx, string_path& out)
	{
		lua_Debug ar;
		lua_pushvalue(L, idx);
		if (lua_isfunction(L, -1) && lua_getinfo(L, ">S", &ar))
		{
			LPCSTR src = ar.short_src;
			if (LPCSTR slash = strrchr(src, '\\'))
				src = slash + 1;
			if (LPCSTR slash = strrchr(src, '/'))
				src = slash + 1;
			xr_sprintf(out, "%s:%d", src, ar.linedefined);
		}
		else
		{
			lua_pop(L, 1);
			xr_sprintf(out, "%s", lua_typename(L, lua_type(L, idx)));
		}
	}

	void record(lua_State* L, LPCSTR callback, const void* name_ptr, int key_idx, LPCSTR prefix, u64 ticks)
	{
		listener_stat& s = g_stats[std::make_pair(name_ptr, lua_topointer(L, key_idx))];
		if (!s.calls)
		{
			string_path label;
			if (lua_isfunction(L, key_idx))
				function_label(L, key_idx, label);
			else
			{
				// table/userdata listener: obj[callback] is the method
				lua_pushstring(L, callback);
				lua_gettable(L, key_idx);
				string_path method;
				function_label(L, lua_gettop(L), method);
				lua_pop(L, 1);
				xr_sprintf(label, "obj %s", method);
			}
			string_path full;
			xr_sprintf(full, "%s%s", prefix, label);
			s.callback = callback;
			s.label = full;
		}
		++s.calls;
		s.ticks += ticks;
		// prof_spikes: a listener over 1 ms is named in a long frame's list
		if (prof_stats::events_on && ticks * 1000 > CPU::qpc_freq)
		{
			string_path ev;
			xr_sprintf(ev, "%s %s", s.callback.c_str(), s.label.c_str());
			prof_stats::event("lua", ev, ticks);
		}
		if (ticks > s.max_ticks)
			s.max_ticks = ticks;
	}

	void on_call(lua_State* L, int name_idx, int key_idx, unsigned long long ticks)
	{
		LPCSTR name = lua_tostring(L, name_idx);
		record(L, name ? name : "?", name, key_idx, "", ticks);
	}

	void on_missing(lua_State* L, const char* name)
	{
		Msg("![axr_main make_callback] can't make callback to non existing intercept %s!", name);
		ai().script_engine().print_stack();
	}

	void prof_report()
	{
		const u32 frames = std::max(1u, Device.dwFrame - g_prof_start_frame);
		const float seconds = float(Device.dwTimeGlobal - g_prof_start_time) / 1000.f;
		const double us_per_tick = 1e6 / double(CPU::qpc_freq);

		xr_vector<const listener_stat*> rows;
		xr_map<shared_str, std::pair<u64, u32>> per_callback;
		u64 total = 0;
		for (const auto& it : g_stats)
		{
			rows.push_back(&it.second);
			auto& c = per_callback[it.second.callback];
			c.first += it.second.ticks;
			c.second += it.second.calls;
			total += it.second.ticks;
		}
		std::sort(rows.begin(), rows.end(), [](const listener_stat* a, const listener_stat* b) { return a->ticks > b->ticks; });

		Msg("* [luaprof] %.1f s, %u frames: Lua listeners %.3f ms/frame (%u listeners seen)", seconds, frames,
		    total * us_per_tick / 1000.0 / frames, (u32)rows.size());
		Msg("* [luaprof] by callback (ms/frame, calls/frame):");
		xr_vector<std::pair<u64, shared_str>> cbs;
		for (const auto& c : per_callback)
			cbs.emplace_back(c.second.first, c.first);
		std::sort(cbs.begin(), cbs.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		for (const auto& c : cbs)
			Msg("* [luaprof]   %8.3f  %7.2f  %s", c.first * us_per_tick / 1000.0 / frames,
			    float(per_callback[c.second].second) / frames, c.second.c_str());
		Msg("* [luaprof] top listeners (ms/frame, share, calls/frame, avg us, max us, callback, function):");
		const int top = std::min((int)rows.size(), std::max(1, g_prof_top));
		for (int i = 0; i < top; ++i)
		{
			const listener_stat& s = *rows[i];
			Msg("* [luaprof]   %8.3f %5.1f%% %7.2f %8.1f %8.1f  %s  %s", s.ticks * us_per_tick / 1000.0 / frames,
			    total ? 100.0 * s.ticks / total : 0.0, float(s.calls) / frames, s.ticks * us_per_tick / s.calls,
			    s.max_ticks * us_per_tick, s.callback.c_str(), s.label.c_str());
		}
		FlushLog();
	}

	class prof_timer : public pureFrame
	{
	public:
		bool active = false;
		virtual void _BCL OnFrame()
		{
			if (Device.dwTimeGlobal < g_prof_end_time)
				return;
			script_callbacks_native::hooks().profiling = false;
			set_lua_flag("profiling", false);
			prof_report();
			g_stats.clear();
			active = false;
			Device.seqFrame.Remove(this);
		}
	} g_prof_timer;

	void prof_start(float seconds)
	{
		g_stats.clear();
		g_prof_start_frame = Device.dwFrame;
		g_prof_start_time = Device.dwTimeGlobal;
		g_prof_end_time = Device.dwTimeGlobal + u32(seconds * 1000.f);
		script_callbacks_native::hooks().profiling = true;
		set_lua_flag("profiling", true);
		if (!g_prof_timer.active)
		{
			g_prof_timer.active = true;
			Device.seqFrame.Add(&g_prof_timer, REG_PRIORITY_LOW);
		}
		Msg("* [luaprof] profiling Lua callbacks for %.0f s (native dispatcher %s)", seconds,
		    g_native_callbacks ? "on" : "OFF: only time events are measured");
	}

	// xr_callbacks.prof_call(label, f, ...): f(...) with its time recorded under "time_event" while profiling
	int l_prof_call(lua_State* L)
	{
		const int nargs = lua_gettop(L) - 2;
		if (!script_callbacks_native::hooks().profiling)
		{
			lua_call(L, nargs, LUA_MULTRET);
			return lua_gettop(L) - 1;
		}
		lua_pushvalue(L, 2);
		lua_insert(L, 1); // f copy at 1: [f, label, f, args...]
		const u64 t0 = CPU::QPC();
		lua_call(L, nargs, LUA_MULTRET);
		const u64 dt = CPU::QPC() - t0;
		// [f, label, results...]
		string_path prefix;
		xr_sprintf(prefix, "%s @ ", lua_isstring(L, 2) ? lua_tostring(L, 2) : "?");
		static const char time_event[] = "time_event";
		record(L, time_event, time_event, 1, prefix, dt);
		return lua_gettop(L) - 2;
	}

	// the lua_cpp helpers' switches: lua_cpp.<flag> = value
	struct helper_flag_t
	{
		const char* flag;
		const int* value;
	};
	const helper_flag_t helper_flags[] = {{"alive_within_on", &g_native_helpers}, {"geometry_ray_on", &g_native_ray}};

	void set_helper_flags(lua_State* L, int table)
	{
		for (const helper_flag_t& f : helper_flags)
		{
			lua_pushboolean(L, !!*f.value);
			lua_setfield(L, table, f.flag);
		}
	}

	// online object by id for lua_cpp helpers
	bool lookup_object(double id, script_lua_cpp::object_info& out)
	{
		if (!g_pGameLevel || id < 0)
			return false;
		CObject* obj = Level().Objects.net_Find((xr_object_id)id);
		if (!obj)
			return false;
		CEntity* entity = smart_cast<CEntity*>(obj);
		out.alive = entity && entity->g_Alive();
		const Fvector& p = obj->Position();
		out.x = p.x;
		out.y = p.y;
		out.z = p.z;
		return true;
	}

	// luabind value at a stack index (a ray_pick, a vector)
	template <class T>
	T stack_cast(lua_State* L, int idx)
	{
		lua_pushvalue(L, idx);
		::luabind::detail::lua_reference ref;
		ref.set(L);
		::luabind::object o(L, ref, true);
		return ::luabind::object_cast<T>(o);
	}

	bool ray_query(lua_State* L, int ray_idx, const float pos[3], const float dir[3], float& raw)
	{
		CRayPick* pick = stack_cast<CRayPick*>(L, ray_idx);
		Fvector p = {pos[0], pos[1], pos[2]}, d = {dir[0], dir[1], dir[2]};
		pick->set_position(p);
		pick->set_direction(d);
		const bool ok = pick->query();
		raw = pick->get_distance();
		return ok;
	}

	void ray_read_vec(lua_State* L, int idx, float out[3])
	{
		const Fvector v = stack_cast<Fvector>(L, idx);
		out[0] = v.x;
		out[1] = v.y;
		out[2] = v.z;
	}

	void ray_push_vec(lua_State* L, const float v[3])
	{
		::luabind::detail::convert_to_lua(L, Fvector().set(v[0], v[1], v[2]));
	}

	void ray_set_result_fields(lua_State* L, int ray_idx, int t)
	{
		CRayPick* pick = stack_cast<CRayPick*>(L, ray_idx);
		if (CScriptGameObject* o = pick->get_object())
		{
			::luabind::detail::convert_to_lua(L, o);
			lua_setfield(L, t, "object");
		}
		lua_pushinteger(L, pick->get_element());
		lua_setfield(L, t, "element");
		::luabind::detail::convert_to_lua(L, pick->get_result());
		lua_setfield(L, t, "result");
	}

	// ---------------------------------------------------------------- console
	class CCC_LuaNativeCallbacks : public CCC_Integer
	{
	public:
		CCC_LuaNativeCallbacks(LPCSTR N) : CCC_Integer(N, &g_native_callbacks, 0, 1) {}
		virtual void Execute(LPCSTR args)
		{
			CCC_Integer::Execute(args);
			set_lua_flag("enabled", !!g_native_callbacks);
		}
	};

	// a lua_cpp helper switch: the console variable and lua_cpp.<flag> in the running state
	class CCC_LuaHelperFlag : public CCC_Integer
	{
		const char* m_flag;
	public:
		CCC_LuaHelperFlag(LPCSTR N, int* v, const char* flag) : CCC_Integer(N, v, 0, 1), m_flag(flag) {}
		virtual void Execute(LPCSTR args)
		{
			CCC_Integer::Execute(args);
			set_lua_flag(m_flag, !!*value, "lua_cpp");
		}
	};

	class CCC_LuaProf : public IConsole_Command
	{
	public:
		CCC_LuaProf(LPCSTR N) : IConsole_Command(N) { bEmptyArgsHandled = TRUE; }
		virtual void Execute(LPCSTR args)
		{
			float seconds = 10.f;
			if (args && args[0])
				seconds = (float)atof(args);
			clamp(seconds, 1.f, 600.f);
			prof_start(seconds);
		}
		virtual void Info(TInfo& I) { xr_strcpy(I, "Lua callback listeners profile of the next <seconds> into the log, \"* [luaprof]\" lines"); }
	};
}

namespace script_callbacks_native
{
	void register_lua(lua_State* L)
	{
		read_settings();
		hooks_t& h = hooks();
		h.now = prof_now;
		h.on_call = on_call;
		h.on_missing = on_missing;

		open(L); // xr_callbacks on the stack
		lua_pushboolean(L, !!g_native_callbacks);
		lua_setfield(L, -2, "enabled");
		lua_pushboolean(L, h.profiling);
		lua_setfield(L, -2, "profiling");
		lua_pushcfunction(L, l_prof_call);
		lua_setfield(L, -2, "prof_call");
		lua_pop(L, 1);

		script_lua_cpp::lookup() = lookup_object;
		script_lua_cpp::ray_hooks() = {ray_query, ray_read_vec, ray_push_vec, ray_set_result_fields};
		script_lua_cpp::open(L); // lua_cpp on the stack
		set_helper_flags(L, lua_gettop(L));
		lua_pop(L, 1);
	}

	bool g_hitch_profiling = false; // the listeners are timed for prof_spikes, not for lua_prof

	void hitch_watch()
	{
		if (g_prof_timer.active)
			return; // lua_prof keeps its own switch while it runs
		if (prof_stats::events_on)
		{
			if (!script_callbacks_native::hooks().profiling)
			{
				script_callbacks_native::hooks().profiling = true;
				set_lua_flag("profiling", true);
			}
			g_hitch_profiling = true;
		}
		else if (g_hitch_profiling)
		{
			g_hitch_profiling = false;
			script_callbacks_native::hooks().profiling = false;
			set_lua_flag("profiling", false);
			g_stats.clear();
		}
	}

	void register_console()
	{
		read_settings();
		CMD1(CCC_LuaNativeCallbacks, "lua_native_callbacks");
		CMD4(CCC_Integer, "lua_skip_unused_callbacks", &g_skip_unused, 0, 1);
		{
			static CCC_LuaHelperFlag helpers("lua_native_helpers", &g_native_helpers, "alive_within_on");
			static CCC_LuaHelperFlag ray("lua_native_geometry_ray", &g_native_ray, "geometry_ray_on");
			Console->AddCommand(&helpers);
			Console->AddCommand(&ray);
		}
		CMD1(CCC_LuaProf, "lua_prof");
	}

	bool unused(const char* name)
	{
		// no Lua here: the bullet manager calls this from the second frame thread (mtBullets)
		return g_skip_unused && watched_count(name) == 0;
	}
}
