// HOM.h: interface for the CHOM class.
//
//////////////////////////////////////////////////////////////////////
#pragma once

#include "../../xrEngine/IGame_Persistent.h"
#include <atomic>

class occTri;

class CHOM
#ifdef DEBUG
	: public pureRender
#endif
{
private:
	xrXRC xrc;
	CDB::MODEL* m_pModel;
	occTri* m_pTris;
	BOOL bEnabled;
	Fmatrix m_xform;
	Fmatrix m_xform_01;
#ifdef DEBUG
	u32						tris_in_frame_visible	;
	u32						tris_in_frame			;
#endif

	xrCriticalSection MT;
	// the frame whose occlusion raster is complete. Stored (release) after the raster is written, so a thread that
	// loads (acquire) this frame's number may read the raster without the MT lock (MT_SYNC, r__mt_cull workers)
	std::atomic<u32> MT_frame_rendered;

	void Render_DB(CFrustum& base);
public:
	void Load();
	void Unload();
	void Render(CFrustum& base);
	void Render_ZB();
	//	void					Debug		();

	void occlude(Fbox2& space)
	{
	}

	void Disable();
	void Enable();

	void __stdcall MT_RENDER();
	ICF void MT_SYNC()
	{
		if (g_pGamePersistent->m_pMainMenu && g_pGamePersistent->m_pMainMenu->IsActive())
			return;
		// the raster of this frame is ready: no lock (render pool threads test from here at the same time)
		if (MT_frame_rendered.load(std::memory_order_acquire) == Device.dwFrame)
			return;

		MT_RENDER();
	}

	BOOL IsEnabled() const { return bEnabled; }

	// The render pool's threads (r__mt_cull) mark themselves for the time of their task: visible() then draws its
	// re-test delay from a random generator of the thread's own, not from the engine-wide ::Random
	struct worker_scope
	{
		worker_scope();
		~worker_scope();
	};

	BOOL visible(vis_data& vis);
	BOOL visible(Fbox3& B);
	BOOL visible(sPoly& P);
	BOOL visible(Fbox2& B, float depth); // viewport-space (0..1)

	CHOM();
	~CHOM();

#ifdef DEBUG
	virtual void			OnRender	();
			void			stats		();
#endif
};
