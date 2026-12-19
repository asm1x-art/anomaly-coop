#include "StdAfx.h"
#include "../xrRender/light.h"
#include "../../xrEngine/cl_intersect.h"
#include "../../xrCore/profiler.h"

const u32 delay_small_min = 1;
const u32 delay_small_max = 3;
const u32 delay_large_min = 10;
const u32 delay_large_max = 20;
const u32 cullfragments = 4;

void light::vis_prepare()
{
	if (int(indirect_photons) != ps_r2_GI_photons) gi_generate();

	//	. test is sheduled for future	= keep old result
	//	. test time comes :)
	//		. camera inside light volume	= visible,	shedule for 'small' interval
	//		. perform testing				= ???,		pending

	u32 frame = Device.dwFrame;
	// r__occq_nowait: the last test's result has not come back yet, it is read first (the light counts as visible)
	if (vis.pending && ps_r__occq_nowait && vis.query_gen == RImplementation.HWOCC.generation()) return;
	if (frame < vis.frame2test) return;

	float safe_area = VIEWPORT_NEAR;
	{
		float a0 = deg2rad(Device.fFOV * Device.fASPECT / 2.f);
		float a1 = deg2rad(Device.fFOV / 2.f);
		float x0 = VIEWPORT_NEAR / _cos(a0);
		float x1 = VIEWPORT_NEAR / _cos(a1);
		float c = _sqrt(x0 * x0 + x1 * x1);
		safe_area = _max(_max(VIEWPORT_NEAR, _max(x0, x1)), c);
	}

	//Msg	("sc[%f,%f,%f]/c[%f,%f,%f] - sr[%f]/r[%f]",VPUSH(spatial.center),VPUSH(position),spatial.radius,range);
	//Msg	("dist:%f, sa:%f",Device.vCameraPosition.distance_to(spatial.center),safe_area);
	bool skiptest = false;
	if (ps_r2_ls_flags.test(R2FLAG_EXP_DONT_TEST_UNSHADOWED) && !flags.bShadow) skiptest = true;
	if (ps_r2_ls_flags.test(R2FLAG_EXP_DONT_TEST_SHADOWED) && flags.bShadow) skiptest = true;
	//if (ps_ssfx_volumetric.x > 0 && flags.bShadow) skiptest = true; // Temp Fix

	vis.distance = Device.vCameraPosition.distance_to(spatial.sphere.P);

	if (skiptest || vis.distance <= (spatial.sphere.R * 1.01f + safe_area))
	{
		// small error
		vis.visible = true;
		vis.pending = false;
		vis.frame2test = frame + ::Random.randI(delay_small_min, delay_small_max);
		return;
	}

	// testing
	PROF_EVENT("count: occlusion query"); // calls per frame: lights tested
	vis.pending = true;
	xform_calc();
	RCache.set_xform_world(m_xform);
	vis.query_order = RImplementation.occq_begin(vis.query_id);
	vis.query_gen = RImplementation.HWOCC.generation();
	//	Hack: Igor. Light is visible if it's frutum is visible. (Only for volumetric)
	//	Hope it won't slow down too much since there's not too much volumetric lights
	//	TODO: sort for performance improvement if this technique hurts
	if ((flags.type == IRender_Light::SPOT) && flags.bShadow && flags.bVolumetric)
		RCache.set_Stencil(FALSE);
	else
		RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
	RImplementation.Target->draw_volume(this);
	RImplementation.occq_end(vis.query_id);
}

void light::vis_update()
{
	//	. not pending	->>> return (early out)
	//	. test-result:	visible:
	//		. shedule for 'large' interval
	//	. test-result:	invisible:
	//		. shedule for 'next-frame' interval

	if (!vis.pending) return;

	u32 frame = Device.dwFrame;
	u64 fragments;
	if (ps_r__occq_nowait)
	{
		// no wait for the GPU: not back yet = visible for now (drawing a hidden light changes no pixel), asked again
		// in the next call; a query from before the queries were re-created is void (visible)
		if (vis.query_gen != RImplementation.HWOCC.generation())
			fragments = u64(-1);
		else if (!RImplementation.HWOCC.occq_try_get(vis.query_id, fragments))
		{
			PROF_EVENT("count: occlusion result late"); // calls per frame: lights drawn without their result
			vis.visible = true;
			return;
		}
	}
	else
		fragments = RImplementation.occq_get(vis.query_id);

	vis.visible = (fragments > cullfragments);
	vis.pending = false;
	if (vis.visible)
	{
		vis.frame2test = frame + ::Random.randI(delay_large_min, delay_large_max);
	}
	else
	{
		PROF_EVENT("count: occluded"); // calls per frame: lights found hidden
		vis.frame2test = frame + 1;
	}
}
