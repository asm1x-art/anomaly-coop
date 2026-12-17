#pragma once
#include <atomic>

// Frame profile summary in the log (console: prof_stats <seconds>). Every PROF_EVENT / START_PROFILE mark also counts
// its time here while a collection runs; the summary gives each mark's ms per frame on the main thread and on the
// others, its calls per frame, its longest call, and the marks of the slowest frame. Off, a mark costs one flag check.
namespace prof_stats
{
	struct slot
	{
		const char* name;
		std::atomic<u64> main_t{ 0 }, main_calls{ 0 }, main_max{ 0 }, other_t{ 0 }, other_calls{ 0 }, other_max{ 0 };
		std::atomic<u64> frame_t{ 0 }; // main thread, this frame (for the slowest frame)
		std::atomic<u64> oframe_t{ 0 }; // other threads, this frame (prof_spikes)
		slot* next = nullptr;
	};

	XRCORE_API extern volatile bool on;
	XRCORE_API slot* register_slot(const char* function, const char* name);
	XRCORE_API void add(slot* s, u64 t);
	// a mark named at run time (by the class of an object, say): one slot per (group, name) pair of stable strings
	XRCORE_API slot* named(const char* group, const char* name);

	// console: start a collection of `seconds`; the summary goes to the log when it ends. With a label (tools/bench) the
	// summary also goes as one JSON line into $app_data_root$\bench_results.jsonl; frames_only: frame times without the
	// marks (no per-mark cost while measuring FPS)
	XRCORE_API void start(float seconds, const char* label = nullptr, bool frames_only = false);
	// one line appended to $app_data_root$\bench_results.jsonl (tools/bench)
	XRCORE_API void bench_line(const char* line);
	// the main thread, once per frame (CRenderDevice::on_idle)
	XRCORE_API void frame();

	// hitch attribution (on while prof_spikes watches): what happened in a frame besides the marks, by kind (texture,
	// visual, sound, shader, spawn, destroy, alife online/offline, lua gc) and name; a frame over prof_spikes lists them
	XRCORE_API extern volatile bool events_on;
	// set by the engine before frame(): the frame that just ended was drawn under the loading screen (the player does not
	// see it stall); a spike says so in the log and in its bench line ("hidden")
	XRCORE_API extern volatile bool frame_hidden;
	XRCORE_API void event(const char* kind, const char* name, u64 t);

	struct event_scope
	{
		const char* kind;
		const char* name;
		u64 t0;
		IC event_scope(const char* _kind, const char* _name) : kind(_kind), name(events_on ? _name : nullptr), t0(name ? CPU::QPC() : 0) {}
		IC ~event_scope() { if (name) event(kind, name, CPU::QPC() - t0); }
	};

	struct scope
	{
		slot* s;
		u64 t0;
		IC scope(slot* _s) : s(on ? _s : nullptr), t0(s ? CPU::QPC() : 0) {}
		IC ~scope() { if (s) add(s, CPU::QPC() - t0); }
	};
}

// time a call under a run-time name while a collection runs: PROF_STAT_NAMED("shedule", typeid(*o).name(), o->shedule_Update(dt));
#define PROF_STAT_NAMED(group, name, call) \
	do { if (prof_stats::on) { prof_stats::scope _prof_named_scope(prof_stats::named(group, name)); call; } else { call; } } while (0)

#define PROF_STAT_CAT2(a, b) a##b
#define PROF_STAT_CAT(a, b) PROF_STAT_CAT2(a, b)
// PROF_HITCH_EVENT("texture", name): the rest of the scope is one event of the frame (prof_spikes on), the name is copied
#define PROF_HITCH_EVENT(kind, name) prof_stats::event_scope PROF_STAT_CAT(_prof_event_, __LINE__)(kind, name)
// PROF_STAT_SCOPE() names the mark by the function, PROF_STAT_SCOPE("x") by "function: x"
#define PROF_STAT_SCOPE(...) \
	static prof_stats::slot* PROF_STAT_CAT(_prof_slot_, __LINE__) = prof_stats::register_slot(__FUNCTION__, "" __VA_ARGS__); \
	prof_stats::scope PROF_STAT_CAT(_prof_scope_, __LINE__)(PROF_STAT_CAT(_prof_slot_, __LINE__))
