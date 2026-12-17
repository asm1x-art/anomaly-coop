#include "stdafx.h"
#include "r4_gpu_prof.h"

// r4_gpu_prof.h. A ring of frames: each timed frame has a disjoint query (the GPU clock's frequency, and whether it
// stayed valid) and up to max_q timestamps. A frame is read once the GPU has finished it, with DONOTFLUSH and never a
// wait; when the ring is full the frame is simply not timed.
namespace gpu_prof
{
	bool active = false;

	static const u32 ring_n = 6;
	static const u32 max_q = 512;
	static const char* k_group = "gpu";

	struct entry
	{
		const char* name;
		u32 q0, q1;
	};

	struct frame_slot
	{
		ID3D11Query* disjoint = nullptr;
		ID3D11Query* q[max_q] = {};
		xr_vector<entry> entries;
		u32 used = 0;
		bool pending = false; // closed, waiting for the GPU
	};

	static frame_slot g_ring[ring_n];
	static u32 g_cur = 0;
	static u32 g_last_frame = u32(-1);
	static bool g_created = false;

	static ID3D11Query* timestamp(frame_slot& s, u32 i)
	{
		if (!s.q[i])
		{
			D3D11_QUERY_DESC d = { D3D11_QUERY_TIMESTAMP, 0 };
			if (FAILED(HW.pDevice->CreateQuery(&d, &s.q[i])))
				s.q[i] = nullptr;
		}
		return s.q[i];
	}

	void destroy()
	{
		active = false;
		for (frame_slot& s : g_ring)
		{
			_RELEASE(s.disjoint);
			for (ID3D11Query*& q : s.q)
				_RELEASE(q);
			s.entries.clear();
			s.used = 0;
			s.pending = false;
		}
		g_created = false;
	}

	static bool create()
	{
		for (frame_slot& s : g_ring)
		{
			D3D11_QUERY_DESC d = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
			if (FAILED(HW.pDevice->CreateQuery(&d, &s.disjoint)) || !s.disjoint)
			{
				destroy();
				return false;
			}
		}
		g_created = true;
		return true;
	}

	u32 begin(const char* name)
	{
		frame_slot& s = g_ring[g_cur];
		if (s.used + 2 > max_q)
			return u32(-1);
		ID3D11Query* q = timestamp(s, s.used);
		if (!q)
			return u32(-1);
		HW.pContext->End(q);
		s.entries.push_back({ name, s.used++, u32(-1) });
		return u32(s.entries.size() - 1);
	}

	void end(u32 idx)
	{
		frame_slot& s = g_ring[g_cur];
		if (!active || idx >= s.entries.size() || s.used >= max_q)
			return;
		ID3D11Query* q = timestamp(s, s.used);
		if (!q)
			return;
		HW.pContext->End(q);
		s.entries[idx].q1 = s.used++;
	}

	// false: the GPU has not finished this frame yet
	static bool read(frame_slot& s)
	{
		D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {};
		const HRESULT hr = HW.pContext->GetData(s.disjoint, &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH);
		if (hr == S_FALSE)
			return false;
		// prof_stats::on: a collection with marks runs (the results of frames timed before it ended are dropped)
		if (hr == S_OK && !dj.Disjoint && dj.Frequency && prof_stats::on)
		{
			const double k = double(CPU::qpc_freq) / double(dj.Frequency);
			for (const entry& e : s.entries)
			{
				if (e.q1 == u32(-1))
					continue;
				UINT64 t0 = 0, t1 = 0;
				if (HW.pContext->GetData(s.q[e.q0], &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
					HW.pContext->GetData(s.q[e.q1], &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || t1 < t0)
					continue;
				prof_stats::add(prof_stats::named(k_group, e.name), u64(double(t1 - t0) * k));
			}
		}
		s.entries.clear();
		s.used = 0;
		s.pending = false;
		return true;
	}

	void frame()
	{
		if (Device.dwFrame == g_last_frame)
			return; // a second viewport (3D scope): one timed frame per device frame
		g_last_frame = Device.dwFrame;

		if (active)
		{
			frame_slot& s = g_ring[g_cur];
			end(0); // "frame": the last frame's start to this one's
			HW.pContext->End(s.disjoint);
			s.pending = true;
			active = false;
			g_cur = (g_cur + 1) % ring_n;
		}

		// the finished frames, oldest first (g_cur is the oldest when the ring is full)
		for (u32 k = 0; k < ring_n; ++k)
		{
			frame_slot& s = g_ring[(g_cur + k) % ring_n];
			if (s.pending && !read(s))
				break;
		}

		if (!ps_r__gpu_prof || !prof_stats::on)
			return;
		if (!g_created && !create())
		{
			Msg("! r__gpu_prof: no timestamp queries on this device");
			ps_r__gpu_prof = 0;
			return;
		}
		frame_slot& s = g_ring[g_cur];
		if (s.pending)
			return; // the GPU is more than ring_n frames behind: this frame is not timed
		HW.pContext->Begin(s.disjoint);
		active = true;
		begin("frame");
	}
}
