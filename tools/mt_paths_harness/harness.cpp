// Path jobs test harness (task 6, ai_mt_paths): the engine's own A* (src/xrGame/a_star.h with the level graph's
// data storage, vertex manager and allocator, as CGraphEngine::CAlgorithm) and the engine's own access overlay
// (src/xrGame/level_graph_access_overlay.h) on a synthetic grid level, no game files needed.
//
// For thousands of searches, each with its own "restriction border" (vertices masked around the search, set and
// cleared the way CSpaceRestriction/CRestrictedObjectObstacle do it, overlapping sets included), it compares
//   the old way: borders written into the one shared mask, one A* for all, one search after another, with
//   the job way: borders recorded through the overlay on one thread, searches on the TBB pool in their own arena,
//                one A* and one overlay per thread (enumerable_thread_specific), results applied in order.
// Every path must be identical, vertex for vertex, for every thread count and every repeat, and the shared mask
// must stay untouched. Build and run: tools/mt_paths_harness/run.sh (clang-cl + xwin, Wine).

#include "shim.h"

#include "a_star.h"
#include "data_storage_bucket_list.h"
#include "vertex_manager_fixed.h"
#include "vertex_allocator_fixed.h"
#include "path_manager_generic.h"
#include "path_manager_params.h"
#include "level_graph_access_overlay.h"

#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include <tbb/task_arena.h>
#include <tbb/enumerable_thread_specific.h>

#include <chrono>
#include <random>
#include <thread>

typedef float _dist_type;
typedef u32 _index_type;
typedef u32 _iteration_type;

// as CGraphEngine (graph_engine.h)
typedef CDataStorageBucketList<u32, u32, 8 * 1024, false> CPriorityQueue;
typedef CVertexManagerFixed<u32, u32, 8> CVertexManager;
typedef CVertexAllocatorFixed<64 * 1024> CVertexAllocator;
typedef CAStar<_dist_type, CPriorityQueue, CVertexManager, CVertexAllocator> CAlgorithm;
typedef SBaseParameters<_dist_type, _index_type, _iteration_type> CParameters;

static thread_local CLevelGraphAccessOverlay* t_access_overlay = nullptr;

// a level graph stand-in: 4 links per vertex like level.ai, walls are missing vertices
struct grid_graph
{
	typedef const u32* const_iterator;

	u32 w, h;
	xr_vector<u8> wall;
	xr_vector<float> cost;
	xr_vector<bool> access_mask; // the shared mask, xr_vector<bool> as in CLevelGraph

	bool valid_vertex_id(u32 v) const { return (v < w * h); }

	// CLevelGraph::is_accessible / set_mask_no_check / clear_mask_no_check, line for line
	bool is_accessible(u32 v) const
	{
		if (!valid_vertex_id(v) || wall[v] || !access_mask[v])
			return (false);
		const CLevelGraphAccessOverlay* overlay = t_access_overlay;
		return (!overlay || !overlay->blocked[v]);
	}
	void set_mask(u32 v)
	{
		if (CLevelGraphAccessOverlay* overlay = t_access_overlay)
			overlay->set(v);
		else
			access_mask[v] = false;
	}
	void clear_mask(u32 v)
	{
		if (CLevelGraphAccessOverlay* overlay = t_access_overlay)
			overlay->clear(v);
		else
			access_mask[v] = true;
	}

	// links like level.ai's: the iterator walks them (the generic path manager's get_value may not look at the vertex)
	xr_vector<u32> links;
	void build_links()
	{
		links.resize(4 * w * h);
		for (u32 v = 0; v < w * h; ++v)
		{
			const u32 x = v % w, y = v / w;
			links[4 * v + 0] = x + 1 < w ? v + 1 : u32(-1);
			links[4 * v + 1] = y + 1 < h ? v + w : u32(-1);
			links[4 * v + 2] = x > 0 ? v - 1 : u32(-1);
			links[4 * v + 3] = y > 0 ? v - w : u32(-1);
		}
	}
	void begin(u32 v, const_iterator& b, const_iterator& e) const { b = &links[4 * v]; e = b + 4; }
	u32 value(u32, const_iterator i) const { return (*i); }
	float get_edge_weight(u32 a, u32 b, const_iterator) const { return (0.5f * (cost[a] + cost[b])); }
};

// the generic path manager with an admissible estimate, so the A* (not Dijkstra) runs
template <typename _DataStorage>
struct path_manager : public CPathManagerGeneric<grid_graph, _DataStorage, CParameters, _dist_type, _index_type,
                                                 _iteration_type>
{
	_dist_type estimate(const _index_type& v) const
	{
		const u32 w = this->graph->w;
		const int dx = int(v % w) - int(this->goal_node_index % w);
		const int dz = int(v / w) - int(this->goal_node_index / w);
		return (_dist_type(std::abs(dx) + std::abs(dz)) * 0.5f); // costs are >= 0.5
	}
};
typedef path_manager<CAlgorithm::CDataStorage> CPathManager;

// a search's borders: ring + scattered obstacles, set like add_border and cleared like remove_border
struct border
{
	xr_vector<u32> ring;      // set_mask / clear_mask (a restriction border)
	xr_vector<u32> obstacles; // set_mask_no_check / clear_mask_no_check (may overlap the ring and repeat)
};

static void add_border(grid_graph& g, const border& b)
{
	for (u32 v : b.ring)
		g.set_mask(v);
	for (u32 v : b.obstacles)
		g.set_mask(v);
}

static void remove_border(grid_graph& g, const border& b)
{
	for (u32 v : b.ring)
		g.clear_mask(v);
	for (u32 v : b.obstacles)
		g.clear_mask(v);
}

struct job
{
	u32 start, dest;
	CParameters parameters;
	xr_vector<u32> masked;
	xr_vector<u32> path;
	bool failed;
};

struct worker
{
	CAlgorithm* algorithm = nullptr;
	CLevelGraphAccessOverlay overlay;
	worker() = default;
	worker(const worker&) = delete;
	~worker() { xr_delete(algorithm); }
	void ensure(u32 count)
	{
		if (algorithm)
			return;
		algorithm = xr_new<CAlgorithm>(count);
		algorithm->data_storage().set_min_bucket_value(_dist_type(0));
		algorithm->data_storage().set_max_bucket_value(_dist_type(2000));
		overlay.begin(count);
	}
};

static bool search(CAlgorithm& algorithm, const grid_graph& g, const job& j, xr_vector<u32>& path)
{
	CPathManager pm;
	pm.setup(&g, &algorithm.data_storage(), &path, j.start, j.dest, j.parameters);
	return (algorithm.find(pm));
}

int main(int argc, char** argv)
{
	// 200 x 200: under the A*'s vertex pool (CVertexAllocatorFixed<64K>, 65500 visited at most), as a level's
	// searches mostly are; a few searches get a 4096 limit to fail on it
	const u32 W = 200, H = 200, N = argc > 1 ? (u32)atoi(argv[1]) : 3000, REPEATS = argc > 2 ? (u32)atoi(argv[2]) : 3;
	std::mt19937 rng(20261216);
	grid_graph g;
	g.w = W;
	g.h = H;
	g.wall.resize(W * H);
	g.cost.resize(W * H);
	g.access_mask.assign(W * H, true);
	g.build_links();
	for (u32 v = 0; v < W * H; ++v)
	{
		g.wall[v] = (rng() % 100) < 22;
		g.cost[v] = 0.5f + 0.25f * float(rng() % 4); // many equal costs: ties must break the same way everywhere
	}

	// sanity: an open grid has its corner-to-corner path
	{
		grid_graph open = g;
		std::fill(open.wall.begin(), open.wall.end(), u8(0));
		std::fill(open.cost.begin(), open.cost.end(), 0.5f);
		CAlgorithm a(W * H);
		a.data_storage().set_min_bucket_value(_dist_type(0));
		a.data_storage().set_max_bucket_value(_dist_type(2000));
		job j;
		j.start = 0;
		j.dest = W * H - 1;
		xr_vector<u32> path;
		const bool ok = search(a, open, j, path);
		std::printf("sanity: open grid corner to corner %s, %u vertices (expected %u)\n", ok ? "found" : "FAILED",
		            (u32)path.size(), W + H - 1);
		if (!ok || path.size() != W + H - 1)
			return (1);
	}

	auto free_vertex = [&]()
	{
		for (;;)
		{
			u32 v = rng() % (W * H);
			if (!g.wall[v])
				return (v);
		}
	};

	xr_vector<job> jobs(N);
	xr_vector<border> borders(N);
	for (u32 i = 0; i < N; ++i)
	{
		job& j = jobs[i];
		j.start = free_vertex();
		j.dest = free_vertex();
		if (i % 7 == 0) // short searches too, like most of the game's
			j.dest = std::min(W * H - 1, j.start + (rng() % 20) + W * (rng() % 20));
		j.parameters = CParameters(type_max(_dist_type), _iteration_type(-1), (i % 5 == 0) ? 4096 : 65500);
		// a ring (restriction border) around a random centre, never on start/dest, plus obstacles (some repeated)
		border& b = borders[i];
		const int cx = int(rng() % W), cz = int(rng() % H), r = 5 + int(rng() % 40);
		for (int a = -r; a <= r; ++a)
			for (int s = 0; s < 4; ++s)
			{
				int x = cx + (s < 2 ? a : (s == 2 ? -r : r)), z = cz + (s < 2 ? (s == 0 ? -r : r) : a);
				if (x < 0 || z < 0 || x >= int(W) || z >= int(H))
					continue;
				u32 v = u32(z) * W + u32(x);
				if (v != j.start && v != j.dest && std::find(b.ring.begin(), b.ring.end(), v) == b.ring.end())
					b.ring.push_back(v);
			}
		for (u32 k = 0, n = rng() % 200; k < n; ++k)
		{
			u32 v = rng() % (W * H);
			if (v != j.start && v != j.dest)
				b.obstacles.push_back(v);
		}
	}
	// set_mask on an already masked vertex is what the obstacles do (set_mask_no_check): the shared mask is bool,
	// so set twice + cleared twice = clear; the overlay must behave the same
	auto mask_clean = [&]()
	{
		for (u32 v = 0; v < W * H; ++v)
			if (!g.access_mask[v])
				return (false);
		return (true);
	};

	// the old way
	xr_vector<xr_vector<u32>> ref_path(N);
	xr_vector<char> ref_failed(N);
	CAlgorithm* shared = xr_new<CAlgorithm>(W * H);
	shared->data_storage().set_min_bucket_value(_dist_type(0));
	shared->data_storage().set_max_bucket_value(_dist_type(2000));
	auto t0 = std::chrono::steady_clock::now();
	for (u32 i = 0; i < N; ++i)
	{
		add_border(g, borders[i]);
		ref_failed[i] = !search(*shared, g, jobs[i], ref_path[i]);
		remove_border(g, borders[i]);
	}
	const double serial_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	u32 found = 0;
	for (u32 i = 0; i < N; ++i)
		found += !ref_failed[i];
	std::printf("old way: %u searches, %u found, %.1f ms\n", N, found, serial_ms);
	if (!mask_clean())
	{
		std::printf("FAIL: the old way left the shared mask dirty\n");
		return (1);
	}

	tbb::enumerable_thread_specific<worker> workers;
	u32 failures = 0;
	const int hw = (int)std::thread::hardware_concurrency();
	const int counts[] = {1, 2, 4, 8, 0};
	for (int threads : counts)
	{
		tbb::task_arena arena(threads > 0 ? threads : int(tbb::task_arena::automatic));
		for (u32 rep = 0; rep < REPEATS; ++rep)
		{
			// prepare: borders recorded through this thread's overlay, the shared mask untouched
			worker& self = workers.local();
			self.ensure(W * H);
			for (u32 i = 0; i < N; ++i)
			{
				job& j = jobs[i];
				t_access_overlay = &self.overlay;
				add_border(g, borders[i]);
				self.overlay.snapshot(j.masked);
				remove_border(g, borders[i]);
				self.overlay.reset();
				t_access_overlay = nullptr;
				j.path.clear();
				j.failed = false;
			}
			if (!mask_clean())
			{
				std::printf("FAIL: recording touched the shared mask\n");
				return (1);
			}

			auto t1 = std::chrono::steady_clock::now();
			arena.execute([&]()
			{
				tbb::parallel_for(tbb::blocked_range<u32>(0, N, 1), [&](const tbb::blocked_range<u32>& range)
				{
					worker& w = workers.local();
					w.ensure(W * H);
					for (u32 i = range.begin(); i != range.end(); ++i)
					{
						job& j = jobs[i];
						w.overlay.apply(j.masked);
						t_access_overlay = &w.overlay;
						j.failed = !search(*w.algorithm, g, j, j.path);
						t_access_overlay = nullptr;
						w.overlay.reset();
					}
				});
			});
			const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();

			u32 differ = 0;
			for (u32 i = 0; i < N; ++i)
				if (jobs[i].failed != !!ref_failed[i] || (!jobs[i].failed && jobs[i].path != ref_path[i]))
				{
					if (differ < 5)
						std::printf("  job %u differs: old %s %u, job %s %u\n", i, ref_failed[i] ? "failed" : "found",
						            (u32)ref_path[i].size(), jobs[i].failed ? "failed" : "found", (u32)jobs[i].path.size());
					++differ;
				}
			if (!mask_clean())
				++differ, std::printf("  the shared mask is dirty after the pool searches\n");
			std::printf("jobs: threads %d (hw %d), repeat %u: %.1f ms, %u differ\n", threads, hw, rep, ms, differ);
			failures += differ;
		}
	}
	xr_delete(shared);
	std::printf(failures ? "FAIL: %u differences\n" : "OK: every path identical\n", failures);
	return (failures ? 1 : 0);
}
