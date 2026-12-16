#include "stdafx.h"
#pragma hdrstop

#include "prof_stats.h"
#include <mutex>
#include <algorithm>
#include <map>

namespace prof_stats
{
	volatile bool on = false;

	static std::mutex g_lock;
	static slot* g_slots = nullptr;
	static DWORD g_main_thread = 0;

	static u64 g_end = 0, g_begin = 0, g_last_frame = 0;
	static u32 g_frames = 0;
	static xr_vector<u64> g_frame_times;
	static u64 g_worst = 0;
	static xr_vector<std::pair<const char*, u64>> g_worst_marks;
	static bool g_pending = false;
	static float g_seconds = 0;
	static bool g_collecting = false; // a prof_stats collection runs (on may also be set by the spike watch)
	// tools/bench: the running collection's label (empty: log only) and whether it times the frames only
	static string128 g_label = "", g_pending_label = "";
	static bool g_frames_only = false, g_pending_frames_only = false;

	// console prof_spikes <ms> (kept in user.ltx, 0 = off): the marks count all the time, and every frame longer than
	// this goes into the log with its main thread marks ("* [prof] spike" lines), to catch rare stalls while playing
	XRCORE_API float spike_ms = 0;
	static u64 g_spike_last = 0;
	static u32 g_spikes = 0;

	slot* register_slot(const char* function, const char* name)
	{
		slot* s = new slot();
		if (name && name[0])
		{
			const size_t n = xr_strlen(function) + xr_strlen(name) + 3;
			char* buf = (char*)malloc(n);
			xr_sprintf(buf, n, "%s: %s", function, name);
			s->name = buf;
		}
		else
			s->name = function;
		std::lock_guard<std::mutex> l(g_lock);
		s->next = g_slots;
		g_slots = s;
		return s;
	}

	slot* named(const char* group, const char* name)
	{
		static std::mutex lock;
		static std::map<std::pair<const void*, const void*>, slot*> slots;
		std::lock_guard<std::mutex> l(lock);
		slot*& s = slots[std::make_pair((const void*)group, (const void*)name)];
		if (!s)
		{
			if (!strncmp(name, "class ", 6))
				name += 6;
			s = register_slot(group, name);
		}
		return s;
	}

	static void bump_max(std::atomic<u64>& m, u64 t)
	{
		u64 cur = m.load(std::memory_order_relaxed);
		while (t > cur && !m.compare_exchange_weak(cur, t, std::memory_order_relaxed)) {}
	}

	void add(slot* s, u64 t)
	{
		if (GetCurrentThreadId() == g_main_thread)
		{
			s->main_t.fetch_add(t, std::memory_order_relaxed);
			s->main_calls.fetch_add(1, std::memory_order_relaxed);
			s->frame_t.fetch_add(t, std::memory_order_relaxed);
			bump_max(s->main_max, t);
		}
		else
		{
			s->other_t.fetch_add(t, std::memory_order_relaxed);
			s->other_calls.fetch_add(1, std::memory_order_relaxed);
			bump_max(s->other_max, t);
		}
	}

	void start(float seconds, const char* label, bool frames_only)
	{
		g_seconds = seconds;
		xr_strcpy(g_pending_label, label ? label : "");
		g_pending_frames_only = frames_only;
		g_pending = true; // begins at the next frame, on the main thread
	}

	void bench_line(const char* line)
	{
		string_path fn;
		FS.update_path(fn, "$app_data_root$", "bench_results.jsonl");
		if (FILE* f = fopen(fn, "ab"))
		{
			fputs(line, f);
			fputs("\n", f);
			fclose(f);
		}
	}

	// a JSON string: the mark names are C++ function and class names, only quotes and backslashes need care
	static void json_str(xr_string& out, const char* v)
	{
		out += '"';
		for (; *v; ++v)
		{
			if (*v == '"' || *v == '\\')
				out += '\\';
			if ((unsigned char)*v >= 32)
				out += *v;
		}
		out += '"';
	}

	static void json_num(xr_string& out, const char* key, double v)
	{
		string128 buf;
		xr_sprintf(buf, ",\"%s\":%.3f", key, v);
		out += buf;
	}

	static double ms(u64 t) { return double(t) * 1000.0 / double(CPU::qpc_freq); }

	static void reset_all()
	{
		std::lock_guard<std::mutex> l(g_lock);
		for (slot* s = g_slots; s; s = s->next)
			s->main_t = s->main_calls = s->main_max = s->other_t = s->other_calls = s->other_max = s->frame_t = 0;
	}

	static double pct(xr_vector<u64>& v, double p)
	{
		if (v.empty())
			return 0.0;
		size_t i = size_t(p * double(v.size()));
		if (i >= v.size())
			i = v.size() - 1;
		return ms(v[i]);
	}

	static void report()
	{
		const double frames = g_frames ? double(g_frames) : 1.0;
		double total_ms = ms(g_last_frame - g_begin);
		if (total_ms <= 0)
			total_ms = 1;
		std::sort(g_frame_times.begin(), g_frame_times.end());
		Msg("* [prof] %u frames in %.1f s: %.1f fps, frame avg %.2f ms, median %.2f, 99%% %.2f, worst %.2f ms", g_frames,
			total_ms / 1000.0, frames * 1000.0 / total_ms, total_ms / frames, pct(g_frame_times, 0.5),
			pct(g_frame_times, 0.99), ms(g_worst));
		// "1% low": the fps of the slowest 1% of the frames (their average frame time), the same for 0.1%
		auto low_fps = [](const xr_vector<u64>& v, double share) {
			if (v.empty())
				return 0.0;
			size_t n = size_t(double(v.size()) * share);
			if (n < 1)
				n = 1;
			u64 sum = 0;
			for (size_t i = v.size() - n; i < v.size(); ++i)
				sum += v[i];
			const double avg = ms(sum) / double(n);
			return avg > 0 ? 1000.0 / avg : 0.0;
		};
		const double median = pct(g_frame_times, 0.5);
		u32 over_2x = 0, over_33 = 0, over_50 = 0, over_100 = 0;
		for (u64 t : g_frame_times)
		{
			const double f = ms(t);
			over_2x += f > 2.0 * median;
			over_33 += f > 33.3;
			over_50 += f > 50.0;
			over_100 += f > 100.0;
		}
		Msg("* [prof] 1%% low %.1f fps, 0.1%% low %.1f fps, frames over 2x median %u, over 33/50/100 ms %u/%u/%u",
			low_fps(g_frame_times, 0.01), low_fps(g_frame_times, 0.001), over_2x, over_33, over_50, over_100);
		xr_string js;
		if (g_label[0])
		{
			js = "{\"type\":\"frames\",\"label\":";
			json_str(js, g_label);
			string256 buf;
			xr_sprintf(buf, ",\"frames\":%u,\"marks\":%s", g_frames, g_frames_only ? "false" : "true");
			js += buf;
			json_num(js, "seconds", total_ms / 1000.0);
			json_num(js, "fps", frames * 1000.0 / total_ms);
			json_num(js, "ms_avg", total_ms / frames);
			json_num(js, "ms_median", median);
			json_num(js, "ms_p99", pct(g_frame_times, 0.99));
			json_num(js, "ms_p999", pct(g_frame_times, 0.999));
			json_num(js, "ms_max", ms(g_worst));
			json_num(js, "low1_fps", low_fps(g_frame_times, 0.01));
			json_num(js, "low01_fps", low_fps(g_frame_times, 0.001));
			xr_sprintf(buf, ",\"over_2x_median\":%u,\"over_33ms\":%u,\"over_50ms\":%u,\"over_100ms\":%u", over_2x, over_33,
				over_50, over_100);
			js += buf;
		}
		if (g_frames_only)
		{
			if (g_label[0])
			{
				js += "}";
				bench_line(js.c_str());
			}
			return;
		}

		xr_vector<slot*> list;
		{
			std::lock_guard<std::mutex> l(g_lock);
			for (slot* s = g_slots; s; s = s->next)
				if (s->main_calls || s->other_calls)
					list.push_back(s);
		}
		// tools/bench: every mark that ran ("main"/"other": ms per frame, calls per frame, longest call ms)
		auto json_marks = [&](const char* key, bool main) {
			if (!g_label[0])
				return;
			js += ",\"";
			js += key;
			js += "\":[";
			bool first = true;
			for (slot* s : list)
			{
				const u64 calls = main ? s->main_calls : s->other_calls;
				if (!calls)
					continue;
				if (!first)
					js += ",";
				first = false;
				js += "[";
				json_str(js, s->name);
				string128 buf;
				xr_sprintf(buf, ",%.4f,%.2f,%.3f]", ms(main ? s->main_t : s->other_t) / frames, double(calls) / frames,
					ms(main ? s->main_max : s->other_max));
				js += buf;
			}
			js += "]";
		};
		std::sort(list.begin(), list.end(), [](slot* a, slot* b) { return a->main_t > b->main_t; });
		Msg("* [prof] main thread: ms per frame (a mark includes the marks inside it) | calls per frame | longest call ms");
		u32 shown = 0;
		for (slot* s : list)
		{
			if (!s->main_calls || shown++ >= 60)
				break;
			Msg("* [prof]   %8.3f | %8.1f | %7.2f  %s", ms(s->main_t) / frames, double(s->main_calls) / frames,
				ms(s->main_max), s->name);
		}
		json_marks("main", true);
		std::sort(list.begin(), list.end(), [](slot* a, slot* b) { return a->other_t > b->other_t; });
		Msg("* [prof] other threads: ms per frame | calls per frame | longest call ms");
		shown = 0;
		for (slot* s : list)
		{
			if (!s->other_calls || shown++ >= 25)
				break;
			Msg("* [prof]   %8.3f | %8.1f | %7.2f  %s", ms(s->other_t) / frames, double(s->other_calls) / frames,
				ms(s->other_max), s->name);
		}
		json_marks("other", false);
		if (g_label[0])
		{
			js += "}";
			bench_line(js.c_str());
		}
		Msg("* [prof] the slowest frame (%.2f ms), main thread marks:", ms(g_worst));
		shown = 0;
		for (auto& m : g_worst_marks)
		{
			if (shown++ >= 25)
				break;
			Msg("* [prof]   %8.3f  %s", ms(m.second), m.first);
		}
	}

	static bool by_time(const std::pair<const char*, u64>& a, const std::pair<const char*, u64>& b)
	{
		return a.second > b.second;
	}

	void frame()
	{
		const u64 now = CPU::QPC();
		const bool watch = spike_ms > 0;
		if (g_pending)
		{
			g_pending = false;
			g_main_thread = GetCurrentThreadId();
			reset_all();
			g_frames = 0;
			g_frame_times.clear();
			g_worst = 0;
			g_worst_marks.clear();
			g_begin = g_last_frame = now;
			g_end = now + u64(double(g_seconds) * double(CPU::qpc_freq));
			xr_strcpy(g_label, g_pending_label);
			g_frames_only = g_pending_frames_only;
			g_collecting = true;
			on = !g_frames_only || watch;
			if (watch)
				g_spike_last = now;
			Msg("* [prof] collecting for %.0f s%s%s%s", g_seconds, g_label[0] ? ": " : "", g_label,
				g_frames_only ? " (frame times only)" : "");
			return;
		}
		if (watch && !on)
		{
			// the spike watch starts: this frame is not timed whole
			g_main_thread = GetCurrentThreadId();
			reset_all();
			g_spike_last = now;
			on = true;
			Msg("* [prof] watching for frames over %.0f ms", spike_ms);
			return;
		}
		if (!on && !g_collecting)
			return;

		// the frame that just ended
		const u64 spike_ft = now - g_spike_last;
		g_spike_last = now;
		const bool spike = watch && ms(spike_ft) > spike_ms;
		u64 ft = 0;
		bool worst = false;
		if (g_collecting)
		{
			ft = now - g_last_frame;
			g_last_frame = now;
			g_frames++;
			g_frame_times.push_back(ft);
			worst = ft > g_worst;
			if (worst)
			{
				g_worst = ft;
				g_worst_marks.clear();
			}
		}
		static xr_vector<std::pair<const char*, u64>> spike_marks;
		spike_marks.clear();
		{
			std::lock_guard<std::mutex> l(g_lock);
			for (slot* s = g_slots; s; s = s->next)
			{
				const u64 t = s->frame_t.exchange(0, std::memory_order_relaxed);
				if (!t)
					continue;
				if (worst)
					g_worst_marks.emplace_back(s->name, t);
				if (spike)
					spike_marks.emplace_back(s->name, t);
			}
		}
		if (worst)
			std::sort(g_worst_marks.begin(), g_worst_marks.end(), by_time);
		if (spike)
		{
			std::sort(spike_marks.begin(), spike_marks.end(), by_time);
			SYSTEMTIME st;
			GetLocalTime(&st);
			Msg("* [prof] spike #%u at %02u:%02u:%02u: a frame of %.1f ms, main thread marks:", ++g_spikes, st.wHour, st.wMinute,
				st.wSecond, ms(spike_ft));
			u32 shown = 0;
			for (auto& m : spike_marks)
			{
				if (shown++ >= 20)
					break;
				Msg("* [prof] spike   %8.3f  %s", ms(m.second), m.first);
			}
			// the marks cover the frame's work (the outermost is on_idle); what they miss went between the frames:
			// window messages, the log written to the disk, the OS
			const double marked = spike_marks.empty() ? 0.0 : ms(spike_marks.front().second);
			if (ms(spike_ft) - marked > 20.0)
				Msg("* [prof] spike   %8.3f  (outside the marks: between frames)", ms(spike_ft) - marked);
		}

		if (g_collecting && now >= g_end)
		{
			g_collecting = false;
			report();
		}
		on = (g_collecting && !g_frames_only) || watch;
	}
}
