////////////////////////////////////////////////////////////////////////////
//	Module 		: ai_path_jobs.h
//	Description : NPC path searches as jobs on the thread pool (console ai_mt_paths)
////////////////////////////////////////////////////////////////////////////

#pragma once

// Online NPCs ask for paths from their movement manager (CMovementManager::update_path, main thread). With mt_level_path
// / mt_detail_path the builders (level_path_builder.h, detail_path_builder.h) put themselves into Device.seqParallel,
// and the device's second thread runs them one after another while the main thread renders.
//
// ai_mt_paths 1 keeps that window but runs the level graph A* searches and the detail path builds of all NPCs of the
// frame at once on the TBB pool. The builders become jobs of one batch, and the batch is one seqParallel delegate (at
// the place of the first job). The batch runs in five phases:
//   1. prepare, on the thread of the batch, in the order of the requests: the start and dest vertices, the cached
//      failure, and the NPC's restriction borders and obstacles recorded into the job (add_border/remove_border with an
//      access overlay set, see CLevelGraph::CAccessOverlay). Restrictions initialise lazily and share CSpaceRestriction
//      objects between NPCs: that's why this phase is single-threaded.
//   2. search, on the pool: each job its own A* (one per thread: tbb::enumerable_thread_specific) and its borders in
//      the thread's access overlay. A job reads only the level graph (nodes, the level's access mask, which nobody
//      writes meanwhile), its NPC's path evaluator (only read) and the job itself; it writes only the job.
//   3. commit of the level searches, on the thread of the batch, in the order of the requests: what
//      CLevelPathBuilder::process_impl does after its search (the delay after a failure with ::Random, the detail
//      path set up), and for each detail path to build (after a found level path, or a detail-only request) its
//      borders recorded as in phase 1 (the ones build_smooth_path sets: the level path's ends).
//   4. detail builds (ai_mt_paths_detail 1: on the pool): CDetailPathManager::build_path of each NPC with its borders
//      in the thread's overlay (border_in_overlay: no add_border inside). It writes only its NPC's detail manager.
//   5. commit of the detail builds, in the order of the requests: on_build_path and the path state.
// Nothing of an NPC that its own steps don't change is touched between the phases; across NPCs the order differs
// from the old one-after-another (all level searches, then all detail builds), but an NPC's search and build read
// nothing another NPC's steps write (the shared mask is back as it was after each add/remove_border pair).
// An A* gives the same path for the same inputs on any thread, and the commits come in the order of the requests in
// the same frame as before: what an NPC does doesn't depend on thread timing. In co-op only the level's authority
// (the host's sim) thinks for its NPCs; the others get positions from its stream (coop_npc.h), so path jobs change
// nothing there either. ai_mt_paths_verify 1 searches and builds every job again the old way and logs any difference.
//
// Rules for anything that runs in phases 2 and 4 (path_manager_level*, graph_engine A*, detail_path_manager_smooth,
// level_graph const queries):
// - no Lua, no ai().graph_engine() (one shared instance), no Device.Statistic timers (CLevelGraph::vertex(id, pos)
//   has one), no ::Random, no restriction calls (add_border, accessible: lazy init, shared CSpaceRestriction), no
//   writes outside the job and its own NPC's path manager; prof_stats marks and Msg are thread-safe;
// - CLevelGraph::is_accessible/set_mask/clear_mask go through the thread's access overlay, never the shared mask.
// Main-thread rules: jobs are added and removed on the main thread only, never while a batch runs (the batch runs in
// the second-thread window, or in the device's fallback on the main thread itself).

class CLevelPathBuilder;
class CDetailPathBuilder;

namespace ai_path_jobs
{
	extern int mode;      // ai_mt_paths: 0 off (builders are seqParallel delegates), 1 pool, 2 jobs on one thread (test)
	extern int min_batch; // ai_mt_paths_min: fewer level searches in a frame than this: searched on the batch's thread
	extern int threads;   // ai_mt_paths_threads: pool threads for the searches, 0 = all
	extern int detail;    // ai_mt_paths_detail: detail paths built on the pool too (0: on the batch's thread)
	extern int verify;    // ai_mt_paths_verify: search every job the old way too and compare

	// a level search of one batch (filled in phase 1, searched in phase 2, applied in phase 3)
	struct level_job
	{
		CLevelPathBuilder* builder;
		u32 start_vertex_id;
		u32 dest_vertex_id;
		bool search;            // false: the cached failure for this start and dest, no search
		bool failed;
		xr_vector<u32> masked;  // the NPC's borders and obstacles at its start and dest
		xr_vector<u32> path;
	};

	// a detail path build of one batch: after a level job's success, or a detail-only request
	struct detail_job
	{
		CDetailPathBuilder* builder; // a CLevelPathBuilder is its own detail builder too
		bool build;                  // false: its level search failed, nothing to build
		xr_vector<u32> masked;       // the NPC's borders at the level path's ends, as build_smooth_path sets them
	};

	IC bool enabled() { return (mode != 0); }
	void add(CLevelPathBuilder* builder);  // main thread
	void add(CDetailPathBuilder* builder); // main thread
	void remove(const void* builder);      // main thread: the NPC goes away or resets its movement
	void on_level_unload();                // drops the jobs and the per-thread search data
}
