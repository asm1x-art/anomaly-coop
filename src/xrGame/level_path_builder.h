////////////////////////////////////////////////////////////////////////////
//	Module 		: level_path_builder.h
//  Modified 	: 21.02.2005
//  Modified 	: 21.02.2005
//	Author		: Dmitriy Iassenev
//	Description : Level path builder
////////////////////////////////////////////////////////////////////////////

#pragma once

#include "movement_manager.h"
#include "level_path_manager.h"
#include "detail_path_builder.h"
#include "ai_path_jobs.h"

class CLevelPathBuilder : public CDetailPathBuilder
{
private:
	typedef CDetailPathBuilder inherited;

private:
	Fvector m_temp;
	u32 m_start_vertex_id;
	u32 m_dest_vertex_id;
	const Fvector* m_precise_position;
	u32 m_next_retry_time;
	bool m_extrapolate_path;
	bool m_use_delay_after_fail;

private:
	enum
	{
		time_to_wait_after_fail_min = u32(1000),
		time_to_wait_after_fail_max = u32(1500),
	};

public:
	IC CLevelPathBuilder(CMovementManager* object) :
		inherited(object),
		m_next_retry_time(0),
		m_use_delay_after_fail(true)
	{
	}

	IC const u32& dest_vertex_id() const
	{
		return (m_dest_vertex_id);
	}

	IC void use_delay_after_fail(bool const value)
	{
		m_use_delay_after_fail = value;
		if (!value) m_next_retry_time = 0;
	}

	IC void setup(const u32& start_vertex_id, const u32& dest_vertex_id, bool extrapolate_path,
	              const Fvector* precise_position)
	{
		VERIFY(ai().level_graph().valid_vertex_id(start_vertex_id));
		m_start_vertex_id = start_vertex_id;

		VERIFY(ai().level_graph().valid_vertex_id(dest_vertex_id));
		m_dest_vertex_id = dest_vertex_id;

		m_extrapolate_path = extrapolate_path;
		if (!precise_position)
			m_precise_position = 0;
		else
		{
			m_temp = *precise_position;
			m_precise_position = &m_temp;
		}
	}

	void register_to_process()
	{
		// demonized: Move next_retry_time check above m_object->m_wait_for_distributed_computation set to fix never resetting flag leading to stuck monsters
		if (Device.dwTimeGlobal < m_next_retry_time)
			return;

		m_object->m_wait_for_distributed_computation = true;
		if (ai_path_jobs::enabled()) // ai_mt_paths: a job of this frame's batch (ai_path_jobs.h)
		{
			ai_path_jobs::add(this);
			return;
		}
		Device.seqParallel.push_back(fastdelegate::FastDelegate0<>(this, &CLevelPathBuilder::process));
	}

	void process_impl(bool separate_compute = false)
	{
		m_object->m_wait_for_distributed_computation = false;
		m_object->level_path().build_path(m_start_vertex_id, m_dest_vertex_id);
		on_level_path(separate_compute);
	}

	// path jobs (ai_path_jobs.cpp): process_impl split around its search. The job flow bypasses the virtual
	// CMovementManager::build_level_path(bool), which only CMovementManager defines (it just calls process_impl);
	// an override of it would have to be called from here too.
	void job_prepare(ai_path_jobs::level_job& job);
	static void job_search(ai_path_jobs::level_job& job);
	bool job_commit(ai_path_jobs::level_job& job); // true: a detail path to build
	bool job_verify(const ai_path_jobs::level_job& job); // the old search into a scratch path: the same result?

	// process_impl after the level path search
	void on_level_path(bool separate_compute)
	{
		if (level_path_result())
			inherited::process_impl(separate_compute);
	}

	// the level path search's result: after a failure the retry delay and the path state (false), after a success
	// the detail path set up for its build (true)
	bool level_path_result()
	{
		if (m_object->level_path().failed())
		{
			if (m_use_delay_after_fail)
				m_next_retry_time = Device.dwTimeGlobal + Random.randI(time_to_wait_after_fail_min, time_to_wait_after_fail_max);

			m_object->m_path_state = CMovementManager::ePathStateBuildLevelPath;
			return (false);
		}

		m_object->level_path().select_intermediate_vertex();

		m_object->m_path_state = CMovementManager::ePathStateBuildDetailPath;

		m_object->detail().set_state_patrol_path(m_extrapolate_path);
		m_object->detail().set_start_position(m_object->object().Position());
		m_object->detail().set_start_direction(Fvector().setHP(-m_object->m_body.current.yaw, 0));

		if (m_precise_position)
			m_object->detail().set_dest_position(*m_precise_position);

		inherited::setup(m_object->level_path().path(), m_object->level_path().intermediate_index());
		return (true);
	}

	void __stdcall process()
	{
		// demonized: disable the check since we already do it in register_to_process
		/*if (Device.dwTimeGlobal < m_next_retry_time)
			return;*/

		m_object->build_level_path(true);
	}

	IC void remove()
	{
		if (m_object->m_wait_for_distributed_computation)
			m_object->m_wait_for_distributed_computation = false;

		ai_path_jobs::remove(this);

		Device.remove_from_seq_parallel(
			fastdelegate::FastDelegate0<>(
				this,
				&CLevelPathBuilder::process
			)
		);
	}
};
