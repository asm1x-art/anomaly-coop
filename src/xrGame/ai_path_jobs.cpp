////////////////////////////////////////////////////////////////////////////
//	Module 		: ai_path_jobs.cpp
//	Description : NPC path searches as jobs on the thread pool (console ai_mt_paths); the rules are in ai_path_jobs.h
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "ai_path_jobs.h"
#include "custommonster.h"
#include "level_path_builder.h"
#include "detail_path_builder.h"
#include "ai_space.h"
#include "level_graph.h"
#include "graph_engine.h"
#include "../xrCore/profiler.h"

#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include <tbb/task_arena.h>
#include <tbb/enumerable_thread_specific.h>
#include <atomic>

namespace coop
{
	extern int debug_mode; // coop_debug (coop_net.h): the 5 s summary below
}

namespace ai_path_jobs
{
	int mode = 0;
	int min_batch = 2;
	int threads = 0;
	int detail = 1;
	int verify = 0;
}

using namespace ai_path_jobs;

namespace
{
	// one per thread that searches (the pool's and the batch's own): its A* and its access overlay
	struct worker
	{
		CGraphEngine::CAlgorithm* algorithm = nullptr;
		u32 vertex_count = 0;
		CLevelGraph::CAccessOverlay overlay;

		worker() = default;
		worker(const worker&) = delete;
		worker& operator=(const worker&) = delete;
		~worker() { xr_delete(algorithm); }

		// the A* as ai().graph_engine() makes it (graph_engine_inline.h), sized for this level
		void ensure(u32 count)
		{
			if (algorithm && vertex_count == count)
				return;
			xr_delete(algorithm);
			algorithm = xr_new<CGraphEngine::CAlgorithm>(count);
			algorithm->data_storage().set_min_bucket_value(_dist_type(0));
			algorithm->data_storage().set_max_bucket_value(_dist_type(2000));
			vertex_count = count;
			overlay.begin(count);
		}
	};

	typedef tbb::enumerable_thread_specific<worker> workers_t;
	workers_t* g_workers = nullptr; // made on the first batch, dropped with the level

	worker& this_worker()
	{
		return (g_workers->local());
	}

	struct entry
	{
		CLevelPathBuilder* level;
		CDetailPathBuilder* detail;
	};

	struct statistics
	{
		u32 batches = 0, level = 0, cached = 0, detail = 0, pool_batches = 0, pool_jobs = 0, verified = 0, differ = 0;
		u32 next_report = 0;
	};

	struct batch_runner
	{
		xrCriticalSection lock;
		xr_vector<entry> pending; // main thread adds and removes
		bool scheduled = false;   // run() is in Device.seqParallel for pending
		xr_vector<entry> running; // the batch's thread only, while run() runs
		xr_vector<level_job> level_jobs;
		xr_vector<detail_job> detail_jobs; // one per entry, in the order of the entries
		tbb::task_arena* arena = nullptr;
		int arena_threads = -1;
		statistics stats;

		void add(const entry& e)
		{
			xrCriticalSectionGuard guard(lock);
			VERIFY(std::find_if(pending.begin(), pending.end(), [&](const entry& p)
			{
				return (p.level == e.level && p.detail == e.detail);
			}) == pending.end());
			pending.push_back(e);
			if (scheduled)
				return;
			scheduled = true;
			Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(this, &batch_runner::run));
		}

		void remove(const void* builder)
		{
			xrCriticalSectionGuard guard(lock);
			pending.erase(std::remove_if(pending.begin(), pending.end(), [&](const entry& p)
			{
				return (p.level == builder || p.detail == builder);
			}), pending.end());
		}

		// f(i) for i < count: on the pool when allowed and worth it, else here in order
		template <typename F>
		void for_all(u32 count, u32 work, bool pool, const F& f)
		{
			if (pool && mode == 1 && work > 1 && work >= (u32)_max(min_batch, 2))
			{
				if (!arena || arena_threads != threads)
				{
					xr_delete(arena);
					arena = xr_new<tbb::task_arena>(threads > 0 ? threads : int(tbb::task_arena::automatic));
					arena_threads = threads;
				}
				// a separate arena: a thread waiting in another parallel_for (the render pool) doesn't pick up
				// these jobs, and this thread waits only for them
				arena->execute([&]()
				{
					tbb::parallel_for(tbb::blocked_range<u32>(0, count, 1), [&](const tbb::blocked_range<u32>& range)
					{
						for (u32 i = range.begin(); i != range.end(); ++i)
							f(i);
					});
				});
				++stats.pool_batches;
				stats.pool_jobs += work;
				return;
			}

			for (u32 i = 0; i < count; ++i)
				f(i);
		}

		void report()
		{
			if (!coop::debug_mode || Device.dwTimeGlobal < stats.next_report)
				return;
			Msg("[ai_mt_paths] mode %d: %u batches, %u level searches (%u cached failures), %u detail builds, "
			    "%u jobs on the pool in %u runs; verify: %u checked, %u differ",
			    mode, stats.batches, stats.level, stats.cached, stats.detail, stats.pool_jobs, stats.pool_batches,
			    stats.verified, stats.differ);
			const u32 differ = stats.differ;
			stats = statistics();
			stats.differ = differ; // a difference stays in every report until the level changes
			stats.next_report = Device.dwTimeGlobal + 5000;
		}

		// the batch: a seqParallel delegate, so on the device's second thread (or its fallback on the main thread).
		// The phases are described in ai_path_jobs.h.
		void __stdcall run()
		{
			PROF_EVENT("ai_mt_paths: batch");
			{
				xrCriticalSectionGuard guard(lock);
				running.swap(pending);
				pending.clear();
				scheduled = false;
			}
			if (running.empty())
				return;

			if (!g_workers)
				g_workers = xr_new<workers_t>();
			this_worker().ensure(ai().level_graph().header().vertex_count());

			// 1. level searches prepared, in the order of the requests
			u32 level_count = 0;
			for (const entry& e : running)
				if (e.level)
					++level_count;
			level_jobs.resize(level_count);
			u32 searches = 0;
			{
				PROF_EVENT("ai_mt_paths: prepare");
				u32 index = 0;
				for (const entry& e : running)
				{
					if (!e.level)
						continue;
					level_job& job = level_jobs[index++];
					e.level->job_prepare(job);
					if (job.search)
						++searches;
				}
			}

			// 2. level searches
			{
				PROF_EVENT("ai_mt_paths: searches");
				for_all(level_count, searches, true, [&](u32 i) { CLevelPathBuilder::job_search(level_jobs[i]); });
			}

			// 3. level searches applied and detail builds prepared, in the order of the requests
			detail_jobs.resize(running.size());
			u32 builds = 0;
			{
				PROF_EVENT("ai_mt_paths: commit");
				u32 index = 0;
				for (u32 i = 0, n = (u32)running.size(); i < n; ++i)
				{
					const entry& e = running[i];
					detail_job& djob = detail_jobs[i];
					CDetailPathBuilder* detail_builder = e.detail;
					if (e.level)
					{
						level_job& job = level_jobs[index++];
						++stats.level;
						if (!job.search)
							++stats.cached;
						else if (verify)
						{
							++stats.verified;
							if (!e.level->job_verify(job))
								++stats.differ;
						}
						detail_builder = e.level->job_commit(job) ? e.level : nullptr;
					}
					if (!detail_builder)
					{
						djob.builder = nullptr;
						djob.build = false;
						continue;
					}
					detail_builder->job_prepare(djob);
					++builds;
				}
			}

			// 4. detail builds
			{
				PROF_EVENT("ai_mt_paths: details");
				for_all((u32)detail_jobs.size(), builds, !!detail,
				        [&](u32 i) { CDetailPathBuilder::job_build(detail_jobs[i]); });
			}

			// 5. detail builds applied, in the order of the requests
			{
				PROF_EVENT("ai_mt_paths: commit details");
				for (detail_job& job : detail_jobs)
				{
					if (!job.build)
						continue;
					++stats.detail;
					if (verify)
					{
						++stats.verified;
						if (!job.builder->job_verify(job))
							++stats.differ;
					}
					job.builder->job_commit(job);
				}
			}
			running.clear();
			++stats.batches;
			report();
		}

		void clear()
		{
			xrCriticalSectionGuard guard(lock);
			pending.clear();
			scheduled = false;
			stats = statistics();
			xr_delete(arena);
			arena_threads = -1;
		}
	};

	batch_runner g_batch;
}

void ai_path_jobs::add(CLevelPathBuilder* builder)
{
	g_batch.add({builder, nullptr});
}

void ai_path_jobs::add(CDetailPathBuilder* builder)
{
	g_batch.add({nullptr, builder});
}

void ai_path_jobs::remove(const void* builder)
{
	g_batch.remove(builder);
}

void ai_path_jobs::on_level_unload()
{
	g_batch.clear();
	xr_delete(g_workers);
}

////////////////////////////////////////////////////////////////////////////
// CLevelPathBuilder's side: process_impl split around its search
////////////////////////////////////////////////////////////////////////////

// phase 1 (the batch's thread): what build_path does before its search, the borders recorded instead of applied
void CLevelPathBuilder::job_prepare(level_job& job)
{
	CMovementManager::CLevelPathManager& level_path = m_object->level_path();
	job.builder = this;
	job.start_vertex_id = m_start_vertex_id;
	job.dest_vertex_id = m_dest_vertex_id;
	job.failed = false;
	job.masked.clear();
	job.path.clear();

	THROW(ai().level_graph().valid_vertex_id(m_start_vertex_id) && ai().level_graph().valid_vertex_id(m_dest_vertex_id));

	job.search = !level_path.build_path_failed_before(m_start_vertex_id, m_dest_vertex_id);

	// add_border/remove_border as around the search (they also keep the restriction's own state), into this thread's
	// overlay: the shared mask stays untouched
	CLevelGraph::CAccessOverlay& recorder = this_worker().overlay;
	CLevelGraph::access_overlay_scope scope(&recorder);
	level_path.before_search(m_start_vertex_id, m_dest_vertex_id);
	if (job.search)
		recorder.snapshot(job.masked);
	level_path.after_search();
	recorder.reset();
}

// phase 2 (any pool thread): the A* of CGraphEngine::search with this thread's A* and the job's borders
void CLevelPathBuilder::job_search(level_job& job)
{
	if (!job.search)
		return;

	PROF_EVENT("ai_mt_paths: search");
	const CLevelGraph& graph = ai().level_graph();
	worker& w = this_worker();
	w.ensure(graph.header().vertex_count());

	typedef SBaseParameters<_dist_type, _index_type, _iteration_type> parameters_t;
	typedef CPathManager<CLevelGraph, CGraphEngine::CAlgorithm::CDataStorage, parameters_t, _dist_type, _index_type,
	                     _iteration_type> path_manager_t;

	const parameters_t& parameters = *job.builder->m_object->level_path().evaluator(); // only read
	w.overlay.apply(job.masked);
	{
		CLevelGraph::access_overlay_scope scope(&w.overlay);
		path_manager_t path_manager;
		path_manager.setup(&graph, &w.algorithm->data_storage(), &job.path, job.start_vertex_id, job.dest_vertex_id,
		                   parameters);
		job.failed = !w.algorithm->find(path_manager);
	}
	w.overlay.reset();
}

// phase 3 (the batch's thread): the rest of build_path and of process_impl up to its detail build
bool CLevelPathBuilder::job_commit(level_job& job)
{
	m_object->m_wait_for_distributed_computation = false;
	m_object->level_path().build_path_result(job.start_vertex_id, job.dest_vertex_id, job.search,
	                                         job.search ? job.failed : true, job.path);
	return (level_path_result());
}

// ai_mt_paths_verify: the search the old way (borders in the shared mask, ai().graph_engine()), on the batch's thread
// before the job's commit, as process_impl would have made it here
bool CLevelPathBuilder::job_verify(const level_job& job)
{
	CMovementManager::CLevelPathManager& level_path = m_object->level_path();
	xr_vector<u32> path;
	level_path.before_search(job.start_vertex_id, job.dest_vertex_id);
	const bool failed = !ai().graph_engine().search(ai().level_graph(), job.start_vertex_id, job.dest_vertex_id, &path,
	                                                *level_path.evaluator());
	level_path.after_search();

	if (failed == job.failed && (failed || path == job.path))
		return (true);

	Msg("! [ai_mt_paths] path differs for %s: %u -> %u, old way %s %u vertices, job %s %u vertices, %u masked",
	    m_object->object().cName().c_str(), job.start_vertex_id, job.dest_vertex_id, failed ? "failed" : "found",
	    (u32)path.size(), job.failed ? "failed" : "found", (u32)job.path.size(), (u32)job.masked.size());
	return (false);
}

////////////////////////////////////////////////////////////////////////////
// CDetailPathBuilder's side: process_impl(true) split around its build
////////////////////////////////////////////////////////////////////////////

// phase 3 (the batch's thread): the borders build_smooth_path sets (add_border(level path's front, back)), recorded
void CDetailPathBuilder::job_prepare(detail_job& job)
{
	job.builder = this;
	job.build = true;
	job.masked.clear();

	CRestrictedObject* restricted_object = m_object->detail().restricted_object();
	if (!restricted_object || m_level_path->empty())
		return;

	CLevelGraph::CAccessOverlay& recorder = this_worker().overlay;
	CLevelGraph::access_overlay_scope scope(&recorder);
	restricted_object->add_border(m_level_path->front(), m_level_path->back());
	recorder.snapshot(job.masked);
	restricted_object->remove_border();
	recorder.reset();
}

// phase 4 (any pool thread): CDetailPathManager::build_path with the borders in this thread's overlay
void CDetailPathBuilder::job_build(detail_job& job)
{
	if (!job.build)
		return;

	PROF_EVENT("ai_mt_paths: detail build");
	CDetailPathBuilder& builder = *job.builder;
	CDetailPathManager& detail = builder.m_object->detail();
	worker& w = this_worker();
	w.ensure(ai().level_graph().header().vertex_count());
	w.overlay.apply(job.masked);
	{
		CLevelGraph::access_overlay_scope scope(&w.overlay);
		detail.border_in_overlay(true);
		detail.build_path(*builder.m_level_path, builder.m_path_vertex_index);
		detail.border_in_overlay(false);
	}
	w.overlay.reset();
}

// phase 5 (the batch's thread): the rest of process_impl(true)
void CDetailPathBuilder::job_commit(detail_job& job)
{
	m_object->m_wait_for_distributed_computation = false;
	on_detail_path();
}

// ai_mt_paths_verify: the build again the old way (add_border inside, the shared mask) on the batch's thread; its
// result stays (the same, when nothing differs)
bool CDetailPathBuilder::job_verify(const detail_job& job)
{
	CDetailPathManager& detail = m_object->detail();
	const xr_vector<DetailPathManager::STravelPathPoint> built = detail.path();
	const bool built_failed = detail.failed();

	detail.build_path(*m_level_path, m_path_vertex_index);

	const xr_vector<DetailPathManager::STravelPathPoint>& path = detail.path();
	bool same = (built_failed == detail.failed()) && (built.size() == path.size());
	for (u32 i = 0, n = (u32)path.size(); same && i < n; ++i)
		same = built[i].vertex_id == path[i].vertex_id && built[i].velocity == path[i].velocity &&
			built[i].position.x == path[i].position.x && built[i].position.y == path[i].position.y &&
			built[i].position.z == path[i].position.z;
	if (same)
		return (true);

	Msg("! [ai_mt_paths] detail path differs for %s: old way %s %u points, job %s %u points, %u masked",
	    m_object->object().cName().c_str(), detail.failed() ? "failed" : "built", (u32)path.size(),
	    built_failed ? "failed" : "built", (u32)built.size(), (u32)job.masked.size());
	return (false);
}
