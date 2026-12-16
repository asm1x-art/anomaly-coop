////////////////////////////////////////////////////////////////////////////
//	Module 		: level_graph_access_overlay.h
//	Description : A thread's own masked level graph vertices (path jobs, see level_graph.h and ai_path_jobs.h)
////////////////////////////////////////////////////////////////////////////

#pragma once

#include <algorithm>

// CLevelGraph::CAccessOverlay. Self-contained (u8, u32, xr_vector only) so that the path job test harness
// (tools/mt_paths_harness) runs this very code.
struct CLevelGraphAccessOverlay
{
	xr_vector<u8> blocked; // per vertex: 1 = masked on this thread
	xr_vector<u32> touched; // vertices set since the last reset (may repeat)

	// sized for the level, nothing masked
	void begin(u32 vertex_count)
	{
		if (blocked.size() != vertex_count)
		{
			blocked.assign(vertex_count, 0);
			touched.clear();
			return;
		}
		reset();
	}

	void set(u32 vertex_id)
	{
		if (!blocked[vertex_id])
		{
			blocked[vertex_id] = 1;
			touched.push_back(vertex_id);
		}
	}

	void clear(u32 vertex_id) { blocked[vertex_id] = 0; }

	// unmasks everything set since begin/reset
	void reset()
	{
		for (u32 vertex_id : touched)
			blocked[vertex_id] = 0;
		touched.clear();
	}

	// what is masked now, sorted, no repeats
	void snapshot(xr_vector<u32>& masked) const
	{
		masked.clear();
		for (u32 vertex_id : touched)
			if (blocked[vertex_id])
				masked.push_back(vertex_id);
		std::sort(masked.begin(), masked.end());
		masked.erase(std::unique(masked.begin(), masked.end()), masked.end());
	}

	// masks these
	void apply(const xr_vector<u32>& masked)
	{
		for (u32 vertex_id : masked)
			set(vertex_id);
	}
};
