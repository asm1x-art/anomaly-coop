#include "StdAfx.h"
#include ".\r__occlusion.h"

#include "QueryHelper.h"
#include "../../xrCore/profiler.h"

R_occlusion::R_occlusion(void)
{
	enabled = TRUE;
}

R_occlusion::~R_occlusion(void)
{
	occq_destroy();
}

void R_occlusion::occq_create(u32 limit)
{
	enabled = strstr(Core.Params, "-no_occq") ? FALSE : TRUE;
	pool.reserve(limit);
	used.reserve(limit);
	fids.reserve(limit);
	for (u32 it = 0; it < limit; it++)
	{
		_Q q;
		q.order = it;
		if (FAILED(CreateQuery(&q.Q, D3DQUERYTYPE_OCCLUSION))) break;
		pool.push_back(q);
	}
	std::reverse(pool.begin(), pool.end());
}

void R_occlusion::occq_destroy()
{
	gen++;
	while (!used.empty())
	{
		_RELEASE(used.back().Q);
		used.pop_back();
	}
	while (!pool.empty())
	{
		_RELEASE(pool.back().Q);
		pool.pop_back();
	}
	used.clear();
	pool.clear();
	fids.clear();
}

u32 R_occlusion::occq_begin(u32& ID)
{
	if (!enabled) return 0;

	//	Igor: prevent release crash if we issue too many queries
	if (pool.empty())
	{
		//		if ((Device.dwFrame % 40) == 0)
		//			Msg(" RENDER [Warning]: Too many occlusion queries were issued(>1536)!!!");
		ID = iInvalidHandle;
		return 0;
	}

	RImplementation.stats.o_queries ++;
	if (!fids.empty())
	{
		ID = fids.back();
		fids.pop_back();
		VERIFY(pool.size());
		used[ID] = pool.back();
	}
	else
	{
		ID = used.size();
		VERIFY(pool.size());
		used.push_back(pool.back());
	}
	pool.pop_back();
	//CHK_DX					(used[ID].Q->Issue	(D3DISSUE_BEGIN));
	CHK_DX(BeginQuery(used[ID].Q));

	// Msg				("begin: [%2d] - %d", used[ID].order, ID);

	return used[ID].order;
}

void R_occlusion::occq_end(u32& ID)
{
	if (!enabled) return;

	//	Igor: prevent release crash if we issue too many queries
	if (ID == iInvalidHandle) return;

	// Msg				("end  : [%2d] - %d", used[ID].order, ID);
	//CHK_DX			(used[ID].Q->Issue	(D3DISSUE_END));
	CHK_DX(EndQuery(used[ID].Q));
}

R_occlusion::occq_result R_occlusion::occq_get(u32& ID)
{
	if (!enabled) return 0xffffffff;

	//	Igor: prevent release crash if we issue too many queries
	if (ID == iInvalidHandle) return 0xFFFFFFFF;

	occq_result fragments = 0;
	HRESULT hr;
	// CHK_DX		(used[ID].Q->GetData(&fragments,sizeof(fragments),D3DGETDATA_FLUSH));
	// Msg			("get  : [%2d] - %d => %d", used[ID].order, ID, fragments);
	CTimer T;
	T.Start();
	Device.Statistic->RenderDUMP_Wait.Begin();
	//while	((hr=used[ID].Q->GetData(&fragments,sizeof(fragments),D3DGETDATA_FLUSH))==S_FALSE) {
	VERIFY2(ID<used.size(), make_string("_Pos = %d, size() = %d ", ID, used.size()));
	{
		// the CPU waits here until the GPU has drawn up to the query (this frame's): calls per frame = results read
		PROF_EVENT("wait");
		while ((hr = GetData(used[ID].Q, &fragments, sizeof(fragments))) == S_FALSE)
		{
			if (!SwitchToThread())
				Sleep(ps_r2_wait_sleep);

			if (T.GetElapsed_ms() > 500)
			{
				fragments = (occq_result)-1; //0xffffffff;
				break;
			}
		}
	}
	Device.Statistic->RenderDUMP_Wait.End();
	if (hr == D3DERR_DEVICELOST) fragments = 0xffffffff;

	if (0 == fragments) RImplementation.stats.o_culled ++;

	occq_release(ID);
	return fragments;
}

// the query back into the pool (sorted, decreasing order) and its ID free
void R_occlusion::occq_release(u32& ID)
{
	_Q& Q = used[ID];
	if (pool.empty()) pool.push_back(Q);
	else
	{
		int it = int(pool.size()) - 1;
		while ((it >= 0) && (pool[it].order < Q.order)) it--;
		pool.insert(pool.begin() + it + 1, Q);
	}

	// remove from used and shrink as nesessary
	used[ID].Q = 0;
	fids.push_back(ID);
	ID = 0;
}

bool R_occlusion::occq_try_get(u32& ID, occq_result& fragments)
{
	if (!enabled || ID == iInvalidHandle)
	{
		fragments = (occq_result)-1;
		return true;
	}
	if (ID >= used.size() || !used[ID].Q)
	{
		fragments = (occq_result)-1; // gone (the queries were re-created): counted as visible
		return true;
	}
	fragments = 0;
	const HRESULT hr = GetData(used[ID].Q, &fragments, sizeof(fragments));
	if (hr == S_FALSE)
		return false;
	if (hr == D3DERR_DEVICELOST || FAILED(hr))
		fragments = (occq_result)-1;
	if (0 == fragments) RImplementation.stats.o_culled ++;
	occq_release(ID);
	return true;
}

void R_occlusion::occq_free(u32& ID)
{
	if (!enabled || ID == iInvalidHandle || ID >= used.size() || !used[ID].Q)
		return;
	occq_release(ID);
}
