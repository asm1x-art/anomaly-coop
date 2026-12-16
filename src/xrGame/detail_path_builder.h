////////////////////////////////////////////////////////////////////////////
//	Module 		: detail_path_builder.h
//  Modified 	: 21.02.2005
//  Modified 	: 21.02.2005
//	Author		: Dmitriy Iassenev
//	Description : Detail path builder
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "movement_manager.h"
#include "detail_path_manager.h"
#include "ai_path_jobs.h"

class CDetailPathBuilder
{
private:
	typedef CMovementManager::CLevelPathManager CLevelPathManager;
	typedef CLevelPathManager::PATH PATH;
protected:
	CMovementManager* m_object;

private:
	const PATH* m_level_path;
	u32 m_path_vertex_index;

public:
	IC CDetailPathBuilder(CMovementManager* object)
	{
		VERIFY(object);
		m_object = object;
	}

	IC void setup(const PATH& level_path, const u32& path_vertex_index)
	{
		m_level_path = &level_path;
		m_path_vertex_index = path_vertex_index;
	}

	void register_to_process()
	{
		m_object->m_wait_for_distributed_computation = true;
		if (ai_path_jobs::enabled()) // ai_mt_paths: built in this frame's batch, at its place (ai_path_jobs.h)
		{
			ai_path_jobs::add(this);
			return;
		}
		Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(this, &CDetailPathBuilder::process));
	}

	void process_impl(bool separate_computing = true)
	{
		if (separate_computing)
			m_object->m_wait_for_distributed_computation = false;

		m_object->detail().build_path(*m_level_path, m_path_vertex_index);
		on_detail_path();
	}

	// process_impl after the build
	void on_detail_path()
	{
		m_object->on_build_path();

		if (m_object->detail().failed())
			m_object->m_path_state = CMovementManager::ePathStateBuildLevelPath;
		else
			m_object->m_path_state = CMovementManager::ePathStatePathVerification;
	}

	// path jobs (ai_path_jobs.cpp): process_impl(true) split around its build
	void job_prepare(ai_path_jobs::detail_job& job);
	static void job_build(ai_path_jobs::detail_job& job);
	void job_commit(ai_path_jobs::detail_job& job);
	bool job_verify(const ai_path_jobs::detail_job& job); // built again the old way: the same path?

	void __stdcall process()
	{
		process_impl(true);
	}

	IC void remove()
	{
		if (m_object->m_wait_for_distributed_computation)
			m_object->m_wait_for_distributed_computation = false;

		ai_path_jobs::remove(this);

		Device.remove_from_seq_parallel(
			fastdelegate::FastDelegate0<>(
				this,
				&CDetailPathBuilder::process
			)
		);
	}
};
