#include "stdafx.h"

#include "fhierrarhyvisual.h"
#include "SkeletonCustom.h"
#include "../../xrEngine/fmesh.h"
#include "../../xrEngine/irenderable.h"

#include "flod.h"
#include "particlegroup.h"
#include "FTreeVisual.h"
#include "../../xrCore/profiler.h"

#if RENDER==R_R4
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#endif

using namespace R_dsgraph;

////////////////////////////////////////////////////////////////////////////////////////////////////
// Scene graph actual insertion and sorting ////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
float r_ssaDISCARD;
float r_ssaDONTSORT;
float r_ssaLOD_A, r_ssaLOD_B;
float r_ssaGLOD_start, r_ssaGLOD_end;
float r_ssaHZBvsTEX;

ICF float CalcSSA(float& distSQ, Fvector& C, dxRender_Visual* V)
{
	float R = V->vis.sphere.R + 0;
	distSQ = Device.vCameraPosition.distance_to_sqr(C) + EPS;
	return R / distSQ;
}

ICF float CalcSSA(float& distSQ, Fvector& C, float R)
{
	distSQ = Device.vCameraPosition.distance_to_sqr(C) + EPS;
	return R / distSQ;
}

void R_dsgraph_structure::r_dsgraph_insert_dynamic(dxRender_Visual* pVisual, Fvector& Center)
{
	CRender& RI = RImplementation;

	if (pVisual->vis.marker == RI.marker) return;
	pVisual->vis.marker = RI.marker;

#if RENDER==R_R1
	if (RI.o.vis_intersect && (pVisual->vis.accept_frame != Device.dwFrame)) return;
	pVisual->vis.accept_frame = Device.dwFrame;
#endif

	float distSQ;
	float SSA = CalcSSA(distSQ, Center, pVisual);
	if (SSA <= r_ssaDISCARD) return;

#if RENDER!=R_R1
	// an overlay (dxRender_Visual::SetOverlayShader) over the visual's own drawing, in the main view only: its first
	// element adds light in the emissive pass (into the accumulator and SSS bloom, so tone mapping, fog, DOF and DLSS
	// take it as part of the lit surface; the G-buffer and its motion vectors stay the visual's own), a distortion
	// l_special goes to the distortion pass
	if (pVisual->shader_fx._get() && RI.phase == CRender::PHASE_NORMAL && !RI.val_bInvisible)
	{
		ShaderElement* fx = &*pVisual->shader_fx->E[0];
		if (fx)
		{
			mapSorted_Node* N = RI.val_bHUD
				? (RI.val_bCamAttached ? mapCamAttachedEmissive.insertInAnyWay(distSQ) : mapHUDEmissive.insertInAnyWay(distSQ))
				: mapEmissive.insertInAnyWay(distSQ);
			N->val.ssa = SSA;
			N->val.pObject = RI.val_pObject;
			N->val.pVisual = pVisual;
			N->val.Matrix = *RI.val_pTransform;
			N->val.se = fx;
		}
		ShaderElement* fx_d = &*pVisual->shader_fx->E[4];
		if (fx_d && fx_d->flags.bDistort && RImplementation.o.distortion)
		{
			mapSorted_T& test = RI.val_bHUD ? mapHUDDistort : mapDistort;
			mapSorted_Node* N = test.insertInAnyWay(distSQ);
			N->val.ssa = SSA;
			N->val.pObject = RI.val_pObject;
			N->val.pVisual = pVisual;
			N->val.Matrix = *RI.val_pTransform;
			N->val.se = fx_d;
		}
	}
#endif

	// Distortive geometry should be marked and R2 special-cases it
	// a) Allow to optimize RT order
	// b) Should be rendered to special distort buffer in another pass
	VERIFY(pVisual->shader._get());
	ShaderElement* sh_d = &*pVisual->shader->E[4];
	if (RImplementation.o.distortion && sh_d && sh_d->flags.bDistort && pmask[sh_d->flags.iPriority / 2])
	{
		mapSorted_T& test = RI.val_bHUD ? mapHUDDistort : mapDistort;
		mapSorted_Node* N = test.insertInAnyWay(distSQ);
		N->val.ssa = SSA;
		N->val.pObject = RI.val_pObject;
		N->val.pVisual = pVisual;
		N->val.Matrix = *RI.val_pTransform;
		N->val.se = sh_d; // 4=L_special
	}

	// Select shader
	ShaderElement* sh = RImplementation.rimp_select_sh_dynamic(pVisual, distSQ);
	if (0 == sh) return;
	if (!pmask[sh->flags.iPriority / 2]) return;

	// Create common node
	// NOTE: Invisible elements exist only in R1
	_MatrixItem item = {SSA, RI.val_pObject, pVisual, *RI.val_pTransform};

#if defined(USE_DX11) //  Redotix99: for 3D Shader Based Scopes 		
	switch (sh->flags.iScopeLense) {	
		case 0:
			break;

		case 1: {
			mapHUD_Node* N = mapHUD.insertInAnyWay(EPS);
			N->val.ssa = SSA;
			N->val.pObject = RI.val_pObject;
			N->val.pVisual = pVisual;
			N->val.Matrix = *RI.val_pTransform;
			N->val.se = sh;

			// SSS: Deprecated
			/*if (!sh->passes[0]->ps->hud_disabled)
			{
				HUDMask_Node* N2 = HUDMask.insertInAnyWay(EPS);
				N2->val.ssa = SSA;
				N2->val.pObject = RI.val_pObject;
				N2->val.pVisual = pVisual;
				N2->val.Matrix = *RI.val_pTransform;
				N2->val.se = sh;
			}*/
			return;
		}

		case 2: {
			mapHUD_Node * N = mapScopeHUD.insertInAnyWay(distSQ);
			N->val.ssa = SSA;
			N->val.pObject = RI.val_pObject;
			N->val.pVisual = pVisual;
			N->val.Matrix = *RI.val_pTransform;
			N->val.se = sh;
			return;
		}

		case 3: {
			mapSorted_Node * N = mapScopeHUDSorted.insertInAnyWay(distSQ);
			N->val.ssa = SSA;
			N->val.pObject = RI.val_pObject;
			N->val.pVisual = pVisual;
			N->val.Matrix = *RI.val_pTransform;
			N->val.se = sh;
			return;
		}
	}
#endif

	// HUD rendering
	if (RI.val_bHUD)
	{
#if defined(USE_DX11)
		// the heat vision draws the picture anew from the G-buffer, and what the forward pass drew under it is gone: a
		// sight's mark is drawn after it instead, with the 3D scopes' reticles (r4_rendertarget_phase_combine.cpp)
		if (sh->flags.bOverHeat && ps_r2_heatvision > 0 && scope_3D_fake_enabled && !RI.val_bCamAttached)
		{
			mapSorted_Node* N = mapScopeHUDSorted.insertInAnyWay(distSQ);
			N->val.ssa = SSA;
			N->val.pObject = RI.val_pObject;
			N->val.pVisual = pVisual;
			N->val.Matrix = *RI.val_pTransform;
			N->val.se = sh;
			return;
		}
#endif
		if (sh->flags.bStrictB2F)
		{
#if RENDER!=R_R1
			if (sh->flags.bEmissive)
			{
				mapSorted_Node* N = RI.val_bCamAttached ? mapCamAttachedEmissive.insertInAnyWay(distSQ) : mapHUDEmissive.insertInAnyWay(distSQ);
				N->val.ssa = SSA;
				N->val.pObject = RI.val_pObject;
				N->val.pVisual = pVisual;
				N->val.Matrix = *RI.val_pTransform;
				N->val.se = &*pVisual->shader->E[4]; // 4=L_special
			}
#endif // RENDER!=R_R1
			mapSorted_Node* N = RI.val_bCamAttached ? mapCamAttachedSorted.insertInAnyWay(distSQ) : mapHUDSorted.insertInAnyWay(distSQ);
			N->val.ssa = SSA;
			N->val.pObject = RI.val_pObject;
			N->val.pVisual = pVisual;
			N->val.Matrix = *RI.val_pTransform;
			N->val.se = sh;
			return;
		}
		else
		{
			mapHUD_Node* N = RI.val_bCamAttached ? mapCamAttached.insertInAnyWay(distSQ) : mapHUD.insertInAnyWay(distSQ);
			N->val.ssa = SSA;
			N->val.pObject = RI.val_pObject;
			N->val.pVisual = pVisual;
			N->val.Matrix = *RI.val_pTransform;
			N->val.se = sh;
			/*
#if RENDER==R_R4
			if (RImplementation.o.ssfx_core && !sh->passes[0]->ps->hud_disabled)
			{
				HUDMask_Node* N2 = val_bCamAttached ? HUDMaskCamAttached.insertInAnyWay(distSQ) : HUDMask.insertInAnyWay(distSQ);
				N2->val.ssa = SSA;
				N2->val.pObject = RI.val_pObject;
				N2->val.pVisual = pVisual;
				N2->val.Matrix = *RI.val_pTransform;
				N2->val.se = sh;
			}
#endif*/

#if RENDER!=R_R1
			if (sh->flags.bEmissive)
			{
				mapSorted_Node* N = RI.val_bCamAttached ? mapCamAttachedEmissive.insertInAnyWay(distSQ) : mapHUDEmissive.insertInAnyWay(distSQ);
				N->val.ssa = SSA;
				N->val.pObject = RI.val_pObject;
				N->val.pVisual = pVisual;
				N->val.Matrix = *RI.val_pTransform;
				N->val.se = &*pVisual->shader->E[4]; // 4=L_special
			}
#endif	//	RENDER!=R_R1
			return;
		}
	}

	// Shadows registering
#if RENDER==R_R1
	RI.L_Shadows->add_element(item);
#endif
	if (RI.val_bInvisible) return;

	// strict-sorting selection
	if (sh->flags.bStrictB2F)
	{
		mapSorted_Node* N = mapSorted.insertInAnyWay(distSQ);
		N->val.ssa = SSA;
		N->val.pObject = RI.val_pObject;
		N->val.pVisual = pVisual;
		N->val.Matrix = *RI.val_pTransform;
		N->val.se = sh;
		return;
	}

#if RENDER!=R_R1
	// Emissive geometry should be marked and R2 special-cases it
	// a) Allow to skeep already lit pixels
	// b) Allow to make them 100% lit and really bright
	// c) Should not cast shadows
	// d) Should be rendered to accumulation buffer in the second pass
	if (sh->flags.bEmissive)
	{
		mapSorted_Node* N = mapEmissive.insertInAnyWay(distSQ);
		N->val.ssa = SSA;
		N->val.pObject = RI.val_pObject;
		N->val.pVisual = pVisual;
		N->val.Matrix = *RI.val_pTransform;
		N->val.se = &*pVisual->shader->E[4]; // 4=L_special
	}
	if (sh->flags.bWmark && pmask_wmark)
	{
		mapSorted_Node* N = mapWmark.insertInAnyWay(distSQ);
		N->val.ssa = SSA;
		N->val.pObject = RI.val_pObject;
		N->val.pVisual = pVisual;
		N->val.Matrix = *RI.val_pTransform;
		N->val.se = sh;
		return;
	}
#endif

	for (u32 iPass = 0; iPass < sh->passes.size(); ++iPass)
	{
		// the most common node
		//SPass&						pass	= *sh->passes.front	();
		//mapMatrix_T&				map		= mapMatrix			[sh->flags.iPriority/2];
		SPass& pass = *sh->passes[iPass];
		mapMatrix_T& map = mapMatrixPasses[sh->flags.iPriority / 2][iPass];


#ifdef USE_RESOURCE_DEBUGGER
#if defined(USE_DX10) || defined(USE_DX11)
		mapMatrixVS::TNode*			Nvs		= map.insert		(pass.vs);
		mapMatrixGS::TNode*			Ngs		= Nvs->val.insert	(pass.gs);
		mapMatrixPS::TNode*			Nps		= Ngs->val.insert	(pass.ps);
#else	//	USE_DX10
		mapMatrixVS::TNode*			Nvs		= map.insert		(pass.vs);
		mapMatrixPS::TNode*			Nps		= Nvs->val.insert	(pass.ps);
#endif	//	USE_DX10
#else
#if defined(USE_DX10) || defined(USE_DX11)
		mapMatrixVS::TNode* Nvs = map.insert(&*pass.vs);
		mapMatrixGS::TNode* Ngs = Nvs->val.insert(pass.gs->gs);
		mapMatrixPS::TNode* Nps = Ngs->val.insert(pass.ps->ps);
#else	//	USE_DX10
		mapMatrixVS::TNode* Nvs = map.insert(pass.vs->vs);
		mapMatrixPS::TNode* Nps = Nvs->val.insert(pass.ps->ps);
#endif	//	USE_DX10
#endif

#ifdef USE_DX11
#	ifdef USE_RESOURCE_DEBUGGER
		Nps->val.hs = pass.hs;
		Nps->val.ds = pass.ds;
		mapMatrixCS::TNode*			Ncs		= Nps->val.mapCS.insert	(pass.constants._get());
#	else
		Nps->val.hs = pass.hs->sh;
		Nps->val.ds = pass.ds->sh;
		mapMatrixCS::TNode* Ncs = Nps->val.mapCS.insert(pass.constants._get());
#	endif
#else
		mapMatrixCS::TNode* Ncs = Nps->val.insert(pass.constants._get());
#endif
		mapMatrixStates::TNode* Nstate = Ncs->val.insert(pass.state->state);
		mapMatrixTextures::TNode* Ntex = Nstate->val.insert(pass.T._get());
		mapMatrixItems& items = Ntex->val;
		items.push_back(item);

		// Need to sort for HZB efficient use
		if (SSA > Ntex->val.ssa)
		{
			Ntex->val.ssa = SSA;
			if (SSA > Nstate->val.ssa)
			{
				Nstate->val.ssa = SSA;
				if (SSA > Ncs->val.ssa)
				{
					Ncs->val.ssa = SSA;
#ifdef USE_DX11
					if (SSA > Nps->val.mapCS.ssa)
					{
						Nps->val.mapCS.ssa = SSA;
#else
					if (SSA > Nps->val.ssa)
					{
						Nps->val.ssa = SSA;
#endif
#if defined(USE_DX10) || defined(USE_DX11)
						if (SSA > Ngs->val.ssa)
						{
							Ngs->val.ssa = SSA;
#endif	//	USE_DX10
						if (SSA > Nvs->val.ssa)
						{
							Nvs->val.ssa = SSA;
#if defined(USE_DX10) || defined(USE_DX11)
							}
						}
					}
				}
			}
		}
#else	//	USE_DX10
						}
					}
				}
			}
		}
#endif	//	USE_DX10
	}

#if RENDER!=R_R1
	if (val_recorder)
	{
		Fbox3 temp;
		Fmatrix& xf = *RI.val_pTransform;
		temp.xform(pVisual->vis.box, xf);
		val_recorder->push_back(temp);
	}
#endif
}

void R_dsgraph_structure::r_dsgraph_insert_static(dxRender_Visual* pVisual)
{
	CRender& RI = RImplementation;

	if (pVisual->vis.marker == RI.marker) return;
	pVisual->vis.marker = RI.marker;

#if RENDER==R_R1
	if (RI.o.vis_intersect && (pVisual->vis.accept_frame != Device.dwFrame)) return;
	pVisual->vis.accept_frame = Device.dwFrame;
#endif

	float distSQ;
	float SSA = CalcSSA(distSQ, pVisual->vis.sphere.P, pVisual);
	if (SSA <= r_ssaDISCARD) return;

	// Distortive geometry should be marked and R2 special-cases it
	// a) Allow to optimize RT order
	// b) Should be rendered to special distort buffer in another pass
	VERIFY(pVisual->shader._get());
	ShaderElement* sh_d = &*pVisual->shader->E[4];
	if (RImplementation.o.distortion && sh_d && sh_d->flags.bDistort && pmask[sh_d->flags.iPriority / 2])
	{
		mapSorted_Node* N = mapDistort.insertInAnyWay(distSQ);
		N->val.ssa = SSA;
		N->val.pObject = NULL;
		N->val.pVisual = pVisual;
		N->val.Matrix = Fidentity;
		N->val.se = &*pVisual->shader->E[4]; // 4=L_special
	}

	// Select shader
	ShaderElement* sh = RImplementation.rimp_select_sh_static(pVisual, distSQ);
	if (0 == sh) return;
	if (!pmask[sh->flags.iPriority / 2]) return;

	// Water rendering
#if RENDER==R_R4
	if (sh->flags.isWater && RImplementation.o.ssfx_water)
	{
		mapWater_Node* N = mapWater.insertInAnyWay(distSQ);
		N->val.ssa = SSA;
		N->val.pObject = NULL;
		N->val.pVisual = pVisual;
		N->val.Matrix = Fidentity;
		N->val.se = sh;
		return;
	}
#endif

	// strict-sorting selection
	if (sh->flags.bStrictB2F)
	{
		mapSorted_Node* N = mapSorted.insertInAnyWay(distSQ);
		N->val.pObject = NULL;
		N->val.pVisual = pVisual;
		N->val.Matrix = Fidentity;
		N->val.se = sh;
		return;
	}

#if RENDER!=R_R1
	// Emissive geometry should be marked and R2 special-cases it
	// a) Allow to skeep already lit pixels
	// b) Allow to make them 100% lit and really bright
	// c) Should not cast shadows
	// d) Should be rendered to accumulation buffer in the second pass
	if (sh->flags.bEmissive)
	{
		mapSorted_Node* N = mapEmissive.insertInAnyWay(distSQ);
		N->val.ssa = SSA;
		N->val.pObject = NULL;
		N->val.pVisual = pVisual;
		N->val.Matrix = Fidentity;
		N->val.se = &*pVisual->shader->E[4]; // 4=L_special
	}
	if (sh->flags.bWmark && pmask_wmark)
	{
		mapSorted_Node* N = mapWmark.insertInAnyWay(distSQ);
		N->val.ssa = SSA;
		N->val.pObject = NULL;
		N->val.pVisual = pVisual;
		N->val.Matrix = Fidentity;
		N->val.se = sh;
		return;
	}
#endif

	if (val_feedback && counter_S == val_feedback_breakp) val_feedback->rfeedback_static(pVisual);

	counter_S ++;

	if (sh->flags.bLandscape && RI.phase == CRender::PHASE_NORMAL)
	{
		mapLandscape_Node* N = mapLandscape.insertInAnyWay(distSQ);
		N->val.ssa = SSA;
		N->val.pObject = NULL;
		N->val.pVisual = pVisual;
		N->val.Matrix = Fidentity;
		N->val.se = sh;
		return;
	}

	for (u32 iPass = 0; iPass < sh->passes.size(); ++iPass)
	{
		//SPass&						pass	= *sh->passes.front	();
		//mapNormal_T&				map		= mapNormal			[sh->flags.iPriority/2];
		SPass& pass = *sh->passes[iPass];
		mapNormal_T& map = mapNormalPasses[sh->flags.iPriority / 2][iPass];

		//#ifdef USE_RESOURCE_DEBUGGER
		//	mapNormalVS::TNode*			Nvs		= map.insert		(pass.vs);
		//	mapNormalPS::TNode*			Nps		= Nvs->val.insert	(pass.ps);
		//#else
		//#if defined(USE_DX10) || defined(USE_DX11)
		//	mapNormalVS::TNode*			Nvs		= map.insert		(&*pass.vs);
		//#else	//	USE_DX10
		//	mapNormalVS::TNode*			Nvs		= map.insert		(pass.vs->vs);
		//#endif	//	USE_DX10
		//	mapNormalPS::TNode*			Nps		= Nvs->val.insert	(pass.ps->ps);
		//#endif

#ifdef USE_RESOURCE_DEBUGGER
#	if defined(USE_DX10) || defined(USE_DX11)
		mapNormalVS::TNode*			Nvs		= map.insert		(pass.vs);
		mapNormalGS::TNode*			Ngs		= Nvs->val.insert	(pass.gs);
		mapNormalPS::TNode*			Nps		= Ngs->val.insert	(pass.ps);
#	else	//	USE_DX10
		mapNormalVS::TNode*			Nvs		= map.insert		(pass.vs);
		mapNormalPS::TNode*			Nps		= Nvs->val.insert	(pass.ps);
#	endif	//	USE_DX10
#else // USE_RESOURCE_DEBUGGER
#	if defined(USE_DX10) || defined(USE_DX11)
		mapNormalVS::TNode* Nvs = map.insert(&*pass.vs);
		mapNormalGS::TNode* Ngs = Nvs->val.insert(pass.gs->gs);
		mapNormalPS::TNode* Nps = Ngs->val.insert(pass.ps->ps);
#	else	//	USE_DX10
		mapNormalVS::TNode* Nvs = map.insert(pass.vs->vs);
		mapNormalPS::TNode* Nps = Nvs->val.insert(pass.ps->ps);
#	endif	//	USE_DX10
#endif // USE_RESOURCE_DEBUGGER

#ifdef USE_DX11
#	ifdef USE_RESOURCE_DEBUGGER
		Nps->val.hs = pass.hs;
		Nps->val.ds = pass.ds;
		mapNormalCS::TNode*			Ncs		= Nps->val.mapCS.insert	(pass.constants._get());
#	else
		Nps->val.hs = pass.hs->sh;
		Nps->val.ds = pass.ds->sh;
		mapNormalCS::TNode* Ncs = Nps->val.mapCS.insert(pass.constants._get());
#	endif
#else
		mapNormalCS::TNode* Ncs = Nps->val.insert(pass.constants._get());
#endif
		mapNormalStates::TNode* Nstate = Ncs->val.insert(pass.state->state);
		mapNormalTextures::TNode* Ntex = Nstate->val.insert(pass.T._get());
		mapNormalItems& items = Ntex->val;
		_NormalItem item = {SSA, pVisual};
		items.push_back(item);

		// Need to sort for HZB efficient use
		if (SSA > Ntex->val.ssa)
		{
			Ntex->val.ssa = SSA;
			if (SSA > Nstate->val.ssa)
			{
				Nstate->val.ssa = SSA;
				if (SSA > Ncs->val.ssa)
				{
					Ncs->val.ssa = SSA;
#ifdef USE_DX11
					if (SSA > Nps->val.mapCS.ssa)
					{
						Nps->val.mapCS.ssa = SSA;
#else
					if (SSA > Nps->val.ssa)
					{
						Nps->val.ssa = SSA;
#endif
						//	if (SSA>Nvs->val.ssa)		{ Nvs->val.ssa = SSA;
						//	} } } } }
#if defined(USE_DX10) || defined(USE_DX11)
						if (SSA > Ngs->val.ssa)
						{
							Ngs->val.ssa = SSA;
#endif	//	USE_DX10
						if (SSA > Nvs->val.ssa)
						{
							Nvs->val.ssa = SSA;
#if defined(USE_DX10) || defined(USE_DX11)
							}
						}
					}
				}
			}
		}
#else	//	USE_DX10
						}
					}
				}
			}
		}
#endif	//	USE_DX10
	}

#if RENDER!=R_R1
	if (val_recorder)
	{
		val_recorder->push_back(pVisual->vis.box);
	}
#endif
}

// Static geometry optimization
#define O_S_L1_S_LOW    10.f // geometry 3d volume size
#define O_S_L1_D_LOW    150.f // distance, after which it is not rendered
#define O_S_L2_S_LOW    100.f
#define O_S_L2_D_LOW    200.f
#define O_S_L3_S_LOW    500.f
#define O_S_L3_D_LOW    250.f
#define O_S_L4_S_LOW    2500.f
#define O_S_L4_D_LOW    350.f
#define O_S_L5_S_LOW    7000.f
#define O_S_L5_D_LOW    400.f

#define O_S_L1_S_MED    25.f
#define O_S_L1_D_MED    50.f
#define O_S_L2_S_MED    200.f
#define O_S_L2_D_MED    150.f
#define O_S_L3_S_MED    1000.f
#define O_S_L3_D_MED    200.f
#define O_S_L4_S_MED    2500.f
#define O_S_L4_D_MED    300.f
#define O_S_L5_S_MED    7000.f
#define O_S_L5_D_MED    400.f

#define O_S_L1_S_HII    50.f
#define O_S_L1_D_HII    50.f
#define O_S_L2_S_HII    400.f
#define O_S_L2_D_HII    150.f
#define O_S_L3_S_HII    1500.f
#define O_S_L3_D_HII    200.f
#define O_S_L4_S_HII    5000.f
#define O_S_L4_D_HII    300.f
#define O_S_L5_S_HII    20000.f
#define O_S_L5_D_HII    350.f

#define O_S_L1_S_ULT    50.f
#define O_S_L1_D_ULT    35.f
#define O_S_L2_S_ULT    500.f
#define O_S_L2_D_ULT    125.f
#define O_S_L3_S_ULT    1750.f
#define O_S_L3_D_ULT    175.f
#define O_S_L4_S_ULT    5250.f
#define O_S_L4_D_ULT    250.f
#define O_S_L5_S_ULT    25000.f
#define O_S_L5_D_ULT    300.f

// Dyn geometry optimization

#define O_D_L1_S_LOW    1.f // geometry 3d volume size
#define O_D_L1_D_LOW    80.f // distance, after which it is not rendered
#define O_D_L2_S_LOW    3.f
#define O_D_L2_D_LOW    150.f
#define O_D_L3_S_LOW    4000.f
#define O_D_L3_D_LOW    250.f

#define O_D_L1_S_MED    1.f
#define O_D_L1_D_MED    40.f
#define O_D_L2_S_MED    4.f
#define O_D_L2_D_MED    100.f
#define O_D_L3_S_MED    4000.f
#define O_D_L3_D_MED    200.f

#define O_D_L1_S_HII    1.4f
#define O_D_L1_D_HII    30.f
#define O_D_L2_S_HII    4.f
#define O_D_L2_D_HII    80.f
#define O_D_L3_S_HII    4000.f
#define O_D_L3_D_HII    150.f

#define O_D_L1_S_ULT    2.0f
#define O_D_L1_D_ULT    30.f
#define O_D_L2_S_ULT    8.f
#define O_D_L2_D_ULT    50.f
#define O_D_L3_S_ULT    4000.f
#define O_D_L3_D_ULT    110.f

Fvector4 o_optimize_static_l1_dist = {O_S_L1_D_LOW, O_S_L1_D_MED, O_S_L1_D_HII, O_S_L1_D_ULT};
Fvector4 o_optimize_static_l1_size = {O_S_L1_S_LOW, O_S_L1_S_MED, O_S_L1_S_HII, O_S_L1_S_ULT};
Fvector4 o_optimize_static_l2_dist = {O_S_L2_D_LOW, O_S_L2_D_MED, O_S_L2_D_HII, O_S_L2_D_ULT};
Fvector4 o_optimize_static_l2_size = {O_S_L2_S_LOW, O_S_L2_S_MED, O_S_L2_S_HII, O_S_L2_S_ULT};
Fvector4 o_optimize_static_l3_dist = {O_S_L3_D_LOW, O_S_L3_D_MED, O_S_L3_D_HII, O_S_L3_D_ULT};
Fvector4 o_optimize_static_l3_size = {O_S_L3_S_LOW, O_S_L3_S_MED, O_S_L3_S_HII, O_S_L3_S_ULT};
Fvector4 o_optimize_static_l4_dist = {O_S_L4_D_LOW, O_S_L4_D_MED, O_S_L4_D_HII, O_S_L4_D_ULT};
Fvector4 o_optimize_static_l4_size = {O_S_L4_S_LOW, O_S_L4_S_MED, O_S_L4_S_HII, O_S_L4_S_ULT};
Fvector4 o_optimize_static_l5_dist = {O_S_L5_D_LOW, O_S_L5_D_MED, O_S_L5_D_HII, O_S_L5_D_ULT};
Fvector4 o_optimize_static_l5_size = {O_S_L5_S_LOW, O_S_L5_S_MED, O_S_L5_S_HII, O_S_L5_S_ULT};

Fvector4 o_optimize_dynamic_l1_dist = {O_D_L1_D_LOW, O_D_L1_D_MED, O_D_L1_D_HII, O_D_L1_D_ULT};
Fvector4 o_optimize_dynamic_l1_size = {O_D_L1_S_LOW, O_D_L1_S_MED, O_D_L1_S_HII, O_D_L1_S_ULT};
Fvector4 o_optimize_dynamic_l2_dist = {O_D_L2_D_LOW, O_D_L2_D_MED, O_D_L2_D_HII, O_D_L2_D_ULT};
Fvector4 o_optimize_dynamic_l2_size = {O_D_L2_S_LOW, O_D_L2_S_MED, O_D_L2_S_HII, O_D_L2_S_ULT};
Fvector4 o_optimize_dynamic_l3_dist = {O_D_L3_D_LOW, O_D_L3_D_MED, O_D_L3_D_HII, O_D_L3_D_ULT};
Fvector4 o_optimize_dynamic_l3_size = {O_D_L3_S_LOW, O_D_L3_S_MED, O_D_L3_S_HII, O_D_L3_S_ULT};

#define BASE_FOV 67.f

IC float GetDistFromCamera(const Fvector& from_position)
// Aproximate, adjusted by fov, distance from camera to position (For right work when looking though binoculars and scopes)
{
	float distance = Device.vCameraPosition.distance_to(from_position);
	float fov_K = BASE_FOV / Device.fFOV;
	float adjusted_distane = distance / fov_K;

	return adjusted_distane;
}

IC bool IsValuableToRender(dxRender_Visual* pVisual, bool isStatic, bool sm, Fmatrix& transform_matrix)
{
	if ((isStatic && opt_static >= 1) || (!isStatic && opt_dynamic >= 1))
	{
		float sphere_volume = pVisual->getVisData().sphere.volume();

		float adjusted_distane = 0;

		if (isStatic)
			adjusted_distane = GetDistFromCamera(pVisual->vis.sphere.P);
		else
			// dynamic geometry position needs to be transformed by transform matrix, to get world coordinates, dont forget ;)
		{
			Fvector pos;
			transform_matrix.transform_tiny(pos, pVisual->vis.sphere.P);

			adjusted_distane = GetDistFromCamera(pos);
		}

		if (sm && !!psDeviceFlags2.test(rsOptShadowGeom)) // Highest cut off for shadow map
		{
			if (sphere_volume < 50000.f && adjusted_distane > ps_ssfx_shadow_cascades.z)
				// don't need geometry behind the farest sun shadow cascade
				return false;

			if ((sphere_volume < o_optimize_static_l1_size.z) && (adjusted_distane > o_optimize_static_l1_dist.z))
				return false;
			else if ((sphere_volume < o_optimize_static_l2_size.z) && (adjusted_distane > o_optimize_static_l2_dist.z))
				return false;
			else if ((sphere_volume < o_optimize_static_l3_size.z) && (adjusted_distane > o_optimize_static_l3_dist.z))
				return false;
			else if ((sphere_volume < o_optimize_static_l4_size.z) && (adjusted_distane > o_optimize_static_l4_dist.z))
				return false;
			else if ((sphere_volume < o_optimize_static_l5_size.z) && (adjusted_distane > o_optimize_static_l5_dist.z))
				return false;

			return true;
		}

		if (isStatic)
		{

			if (pVisual->Type == MT_LOD || pVisual->Type == MT_TREE_PM || pVisual->Type == MT_TREE_ST)
				return true;

			if (opt_static == 2)
			{
				if ((sphere_volume < o_optimize_static_l1_size.y) && (adjusted_distane > o_optimize_static_l1_dist.y))
					return false;
				else if ((sphere_volume < o_optimize_static_l2_size.y) && (adjusted_distane > o_optimize_static_l2_dist.
					y))
					return false;
				else if ((sphere_volume < o_optimize_static_l3_size.y) && (adjusted_distane > o_optimize_static_l3_dist.
					y))
					return false;
				else if ((sphere_volume < o_optimize_static_l4_size.y) && (adjusted_distane > o_optimize_static_l4_dist.
					y))
					return false;
				else if ((sphere_volume < o_optimize_static_l5_size.y) && (adjusted_distane > o_optimize_static_l5_dist.
					y))
					return false;
			}
			else if (opt_static == 3)
			{
				if ((sphere_volume < o_optimize_static_l1_size.z) && (adjusted_distane > o_optimize_static_l1_dist.z))
					return false;
				else if ((sphere_volume < o_optimize_static_l2_size.z) && (adjusted_distane > o_optimize_static_l2_dist.
					z))
					return false;
				else if ((sphere_volume < o_optimize_static_l3_size.z) && (adjusted_distane > o_optimize_static_l3_dist.
					z))
					return false;
				else if ((sphere_volume < o_optimize_static_l4_size.z) && (adjusted_distane > o_optimize_static_l4_dist.
					z))
					return false;
				else if ((sphere_volume < o_optimize_static_l5_size.z) && (adjusted_distane > o_optimize_static_l5_dist.
					z))
					return false;
			}
			else if (opt_static == 4)
			{
				if ((sphere_volume < o_optimize_static_l1_size.w) && (adjusted_distane > o_optimize_static_l1_dist.w))
					return false;
				else if ((sphere_volume < o_optimize_static_l2_size.w) && (adjusted_distane > o_optimize_static_l2_dist.
					w))
					return false;
				else if ((sphere_volume < o_optimize_static_l3_size.w) && (adjusted_distane > o_optimize_static_l3_dist.
					w))
					return false;
				else if ((sphere_volume < o_optimize_static_l4_size.w) && (adjusted_distane > o_optimize_static_l4_dist.
					w))
					return false;
				else if ((sphere_volume < o_optimize_static_l5_size.w) && (adjusted_distane > o_optimize_static_l5_dist.
					w))
					return false;
			}
			else
			{
				if ((sphere_volume < o_optimize_static_l1_size.x) && (adjusted_distane > o_optimize_static_l1_dist.x))
					return false;
				else if ((sphere_volume < o_optimize_static_l2_size.x) && (adjusted_distane > o_optimize_static_l2_dist.
					x))
					return false;
				else if ((sphere_volume < o_optimize_static_l3_size.x) && (adjusted_distane > o_optimize_static_l3_dist.
					x))
					return false;
				else if ((sphere_volume < o_optimize_static_l4_size.x) && (adjusted_distane > o_optimize_static_l4_dist.
					x))
					return false;
				else if ((sphere_volume < o_optimize_static_l5_size.x) && (adjusted_distane > o_optimize_static_l5_dist.
					x))
					return false;
			}
		}
		else
		{
			if (opt_dynamic == 2)
			{
				if ((sphere_volume < o_optimize_dynamic_l1_size.y) && (adjusted_distane > o_optimize_dynamic_l1_dist.y))
					return false;
				else if ((sphere_volume < o_optimize_dynamic_l2_size.y) && (adjusted_distane >
					o_optimize_dynamic_l2_dist.y))
					return false;
				else if ((sphere_volume < o_optimize_dynamic_l3_size.y) && (adjusted_distane >
					o_optimize_dynamic_l3_dist.y))
					return false;
			}
			else if (opt_dynamic == 3)
			{
				if ((sphere_volume < o_optimize_dynamic_l1_size.z) && (adjusted_distane > o_optimize_dynamic_l1_dist.z))
					return false;
				else if ((sphere_volume < o_optimize_dynamic_l2_size.z) && (adjusted_distane >
					o_optimize_dynamic_l2_dist.z))
					return false;
				else if ((sphere_volume < o_optimize_dynamic_l3_size.z) && (adjusted_distane >
					o_optimize_dynamic_l3_dist.z))
					return false;
			}
			else if (opt_dynamic == 4)
			{
				if ((sphere_volume < o_optimize_dynamic_l1_size.w) && (adjusted_distane > o_optimize_dynamic_l1_dist.w))
					return false;
				else if ((sphere_volume < o_optimize_dynamic_l2_size.w) && (adjusted_distane >
					o_optimize_dynamic_l2_dist.w))
					return false;
				else if ((sphere_volume < o_optimize_dynamic_l3_size.w) && (adjusted_distane >
					o_optimize_dynamic_l3_dist.w))
					return false;
			}
			else
			{
				if ((sphere_volume < o_optimize_dynamic_l1_size.x) && (adjusted_distane > o_optimize_dynamic_l1_dist.x))
					return false;
				else if ((sphere_volume < o_optimize_dynamic_l2_size.x) && (adjusted_distane >
					o_optimize_dynamic_l2_dist.x))
					return false;
				else if ((sphere_volume < o_optimize_dynamic_l3_size.x) && (adjusted_distane >
					o_optimize_dynamic_l3_dist.x))
					return false;
			}
		}
	}

	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
void CRender::add_leafs_Dynamic(dxRender_Visual* pVisual)
{
	if (!pVisual)
		return;

	Flags16& flags = pVisual->flags;

	if (phase != PHASE_NORMAL && !!flags.test(IRenderVisualFlags::eNoShadow))
		return;

	if (!!!flags.test(IRenderVisualFlags::eIgnoreOptimization) && !IsValuableToRender(pVisual, false, phase == 1, *val_pTransform))
		return;

	// Visual is 100% visible - simply add it
	xr_vector<IRenderVisual*>::iterator I, E; // it may be useful for 'hierrarhy' visual

	switch (pVisual->Type)
	{
	case MT_PARTICLE_GROUP:
		{
			// Add all children, doesn't perform any tests
			PS::CParticleGroup* pG = (PS::CParticleGroup*)pVisual;
			for (PS::CParticleGroup::SItemVecIt i_it = pG->items.begin(); i_it != pG->items.end(); ++i_it)
			{
				PS::CParticleGroup::SItem& I = *i_it;
				if (I._effect) add_leafs_Dynamic(I._effect);
				for (xr_vector<dxRender_Visual*>::iterator pit = I._children_related.begin(); pit != I
				                                                                                     ._children_related.
				                                                                                     end(); ++pit)
					add_leafs_Dynamic(*pit);
				for (xr_vector<dxRender_Visual*>::iterator pit = I._children_free.begin(); pit != I._children_free.end()
				     ; ++pit)
					add_leafs_Dynamic(*pit);
			}
		}
		return;
	case MT_HIERRARHY:
		{
			// Add all children, doesn't perform any tests
			FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
			I = pV->children.begin();
			E = pV->children.end();
			for (; I != E; ++I) add_leafs_Dynamic((dxRender_Visual*)*I);
		}
		return;
	case MT_SKELETON_ANIM:
	case MT_SKELETON_RIGID:
		{
			// Add all children, doesn't perform any tests
			CKinematics* pV = (CKinematics*)pVisual;
			BOOL _use_lod = FALSE;
			if (pV->m_lod)
			{
				Fvector Tpos;
				float D;
				val_pTransform->transform_tiny(Tpos, pV->vis.sphere.P);
				float ssa = CalcSSA(D, Tpos, pV->vis.sphere.R / 2.f); // assume dynamics never consume full sphere
				if (ssa < r_ssaLOD_A) _use_lod = TRUE;
			}
			if (_use_lod)
			{
				add_leafs_Dynamic(pV->m_lod);
			}
			else
			{
				pV->CalculateBones(TRUE);
				pV->CalculateWallmarks(); //. bug?
				I = pV->children.begin();
				E = pV->children.end();
				for (; I != E; ++I) add_leafs_Dynamic((dxRender_Visual*)*I);
			}
		}
		return;
	default:
		{
			// General type of visual
			// Calculate distance to it's center
			Fvector Tpos;
			val_pTransform->transform_tiny(Tpos, pVisual->vis.sphere.P);
			r_dsgraph_insert_dynamic(pVisual, Tpos);
		}
		return;
	}
}

void CRender::add_leafs_Static(dxRender_Visual* pVisual)
{
	if (!HOM.visible(pVisual->vis))
		return;

	Flags16& flags = pVisual->dcast_RenderVisual()->flags;

	if (phase != PHASE_NORMAL && !!flags.test(IRenderVisualFlags::eNoShadow))
		return;

	if (!!!flags.test(IRenderVisualFlags::eIgnoreOptimization) && !IsValuableToRender(pVisual, true, phase == 1, *val_pTransform))
		return;

	// Visual is 100% visible - simply add it
	xr_vector<IRenderVisual*>::iterator I, E; // it may be usefull for 'hierrarhy' visuals

	switch (pVisual->Type)
	{
	case MT_PARTICLE_GROUP:
		{
			// Add all children, doesn't perform any tests
			PS::CParticleGroup* pG = (PS::CParticleGroup*)pVisual;
			for (PS::CParticleGroup::SItemVecIt i_it = pG->items.begin(); i_it != pG->items.end(); ++i_it)
			{
				PS::CParticleGroup::SItem& I = *i_it;
				if (I._effect) add_leafs_Dynamic(I._effect);
				for (xr_vector<dxRender_Visual*>::iterator pit = I._children_related.begin(); pit != I
				                                                                                     ._children_related.
				                                                                                     end(); ++pit)
					add_leafs_Dynamic(*pit);
				for (xr_vector<dxRender_Visual*>::iterator pit = I._children_free.begin(); pit != I._children_free.end()
				     ; ++pit)
					add_leafs_Dynamic(*pit);
			}
		}
		return;
	case MT_HIERRARHY:
		{
			// Add all children, doesn't perform any tests
			FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
			I = pV->children.begin();
			E = pV->children.end();
			for (; I != E; ++I) add_leafs_Static((dxRender_Visual*)*I);
		}
		return;
	case MT_SKELETON_ANIM:
	case MT_SKELETON_RIGID:
		{
			// Add all children, doesn't perform any tests
			CKinematics* pV = (CKinematics*)pVisual;
			pV->CalculateBones(TRUE);
			I = pV->children.begin();
			E = pV->children.end();
			for (; I != E; ++I) add_leafs_Static((dxRender_Visual*)*I);
		}
		return;
	case MT_LOD:
		{
			FLOD* pV = (FLOD*)pVisual;
			float D;
			float ssa = CalcSSA(D, pV->vis.sphere.P, pV);
			ssa *= pV->lod_factor;
			if (ssa < r_ssaLOD_A)
			{
				if (ssa < r_ssaDISCARD) return;
				mapLOD_Node* N = mapLOD.insertInAnyWay(D);
				N->val.ssa = ssa;
				N->val.pVisual = pVisual;
			}
#if RENDER!=R_R1
			if (ssa > r_ssaLOD_B || phase == PHASE_SMAP)
#else
			if (ssa > r_ssaLOD_B)
#endif
			{
				// Add all children, doesn't perform any tests
				I = pV->children.begin();
				E = pV->children.end();
				for (; I != E; ++I) add_leafs_Static((dxRender_Visual*)*I);
			}
		}
		return;
	case MT_TREE_PM:
	case MT_TREE_ST:
		{
			if (smap_skip_trees) // only while render_rain fills its map
				return;
			// General type of visual
			r_dsgraph_insert_static(pVisual);
		}
		return;
	default:
		{
			// General type of visual
			r_dsgraph_insert_static(pVisual);
		}
		return;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
BOOL CRender::add_Dynamic(dxRender_Visual* pVisual, u32 planes)
{
	Flags16& flags = pVisual->dcast_RenderVisual()->flags;

	if (phase != PHASE_NORMAL && !!flags.test(IRenderVisualFlags::eNoShadow))
		return FALSE;

	if (!!!flags.test(IRenderVisualFlags::eIgnoreOptimization) && !IsValuableToRender(pVisual, false, phase == 1, *val_pTransform))
		return FALSE;

	// Check frustum visibility and calculate distance to visual's center
	Fvector Tpos; // transformed position
	EFC_Visible VIS;

	val_pTransform->transform_tiny(Tpos, pVisual->vis.sphere.P);
	VIS = View->testSphere(Tpos, pVisual->vis.sphere.R, planes);
	if (fcvNone == VIS) return FALSE;

	// If we get here visual is visible or partially visible
	xr_vector<IRenderVisual*>::iterator I, E; // it may be usefull for 'hierrarhy' visuals

	switch (pVisual->Type)
	{
	case MT_PARTICLE_GROUP:
		{
			// Add all children, doesn't perform any tests
			PS::CParticleGroup* pG = (PS::CParticleGroup*)pVisual;
			for (PS::CParticleGroup::SItemVecIt i_it = pG->items.begin(); i_it != pG->items.end(); i_it++)
			{
				PS::CParticleGroup::SItem& I = *i_it;
				if (fcvPartial == VIS)
				{
					if (I._effect) add_Dynamic(I._effect, planes);
					for (xr_vector<dxRender_Visual*>::iterator pit = I._children_related.begin(); pit != I
					                                                                                     .
					                                                                                     _children_related
					                                                                                     .end(); ++pit)
						add_Dynamic(*pit, planes);
					for (xr_vector<dxRender_Visual*>::iterator pit = I._children_free.begin(); pit != I
					                                                                                  ._children_free.
					                                                                                  end(); ++pit)
						add_Dynamic(*pit, planes);
				}
				else
				{
					if (I._effect) add_leafs_Dynamic(I._effect);
					for (xr_vector<dxRender_Visual*>::iterator pit = I._children_related.begin(); pit != I
					                                                                                     .
					                                                                                     _children_related
					                                                                                     .end(); ++pit)
						add_leafs_Dynamic(*pit);
					for (xr_vector<dxRender_Visual*>::iterator pit = I._children_free.begin(); pit != I
					                                                                                  ._children_free.
					                                                                                  end(); ++pit)
						add_leafs_Dynamic(*pit);
				}
			}
		}
		break;
	case MT_HIERRARHY:
		{
			// Add all children
			FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
			I = pV->children.begin();
			E = pV->children.end();
			if (fcvPartial == VIS)
			{
				for (; I != E; ++I) add_Dynamic((dxRender_Visual*)*I, planes);
			}
			else
			{
				for (; I != E; ++I) add_leafs_Dynamic((dxRender_Visual*)*I);
			}
		}
		break;
	case MT_SKELETON_ANIM:
	case MT_SKELETON_RIGID:
		{
			// Add all children, doesn't perform any tests
			CKinematics* pV = (CKinematics*)pVisual;
			BOOL _use_lod = FALSE;
			if (pV->m_lod)
			{
				Fvector Tpos;
				float D;
				val_pTransform->transform_tiny(Tpos, pV->vis.sphere.P);
				float ssa = CalcSSA(D, Tpos, pV->vis.sphere.R / 2.f); // assume dynamics never consume full sphere
				if (ssa < r_ssaLOD_A) _use_lod = TRUE;
			}
			if (_use_lod)
			{
				add_leafs_Dynamic(pV->m_lod);
			}
			else
			{
				pV->CalculateBones(TRUE);
				pV->CalculateWallmarks(); //. bug?
				I = pV->children.begin();
				E = pV->children.end();
				for (; I != E; ++I) add_leafs_Dynamic((dxRender_Visual*)*I);
			}
			/*
			I = pV->children.begin		();
			E = pV->children.end		();
			if (fcvPartial==VIS) {
				for (; I!=E; I++)	add_Dynamic			(*I,planes);
			} else {
				for (; I!=E; I++)	add_leafs_Dynamic	(*I);
			}
			*/
		}
		break;
	default:
		{
			// General type of visual
			r_dsgraph_insert_dynamic(pVisual, Tpos);
		}
		break;
	}
	return TRUE;
}

void CRender::add_Static(dxRender_Visual* pVisual, u32 planes)
{
	Flags16& flags = pVisual->dcast_RenderVisual()->flags;

	if (phase != PHASE_NORMAL && !!flags.test(IRenderVisualFlags::eNoShadow))
		return;

	if (!!!flags.test(IRenderVisualFlags::eIgnoreOptimization) && !IsValuableToRender(pVisual, true, phase == 1, *val_pTransform))
		return;

	// Check frustum visibility and calculate distance to visual's center
	EFC_Visible VIS;
	vis_data& vis = pVisual->vis;
	VIS = View->testSAABB(vis.sphere.P, vis.sphere.R, vis.box.data(), planes);
	if (VIS == fcvNone)
		return;

	if (!HOM.visible(vis))
		return;

	// If we get here visual is visible or partially visible
	xr_vector<IRenderVisual*>::iterator I, E; // it may be usefull for 'hierrarhy' visuals

	switch (pVisual->Type)
	{
	case MT_PARTICLE_GROUP:
		{
			// Add all children, doesn't perform any tests
			PS::CParticleGroup* pG = (PS::CParticleGroup*)pVisual;
			for (PS::CParticleGroup::SItem& I : pG->items)
			{
				if (fcvPartial == VIS)
				{
					if (I._effect) add_Dynamic(I._effect, planes);

					for (dxRender_Visual* childRelated : I._children_related)
					{
						add_Dynamic(childRelated, planes);
					}

					for (dxRender_Visual* childFree : I._children_free)
					{
						add_Dynamic(childFree, planes);
					}
				}
				else
				{
					if (I._effect) add_leafs_Dynamic(I._effect);

					for (dxRender_Visual* childRelated : I._children_related)
					{
						add_leafs_Dynamic(childRelated);
					}

					for (dxRender_Visual* childFree : I._children_free)
					{
						add_leafs_Dynamic(childFree);
					}
				}
			}
		}
		break;
	case MT_HIERRARHY:
		{
			// Add all children
			FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
			if (VIS == fcvPartial)
			{
				for (IRenderVisual* childRenderable : pV->children)
				{
					add_Static((dxRender_Visual*)childRenderable, planes);
				}
			}
			else
			{
				for (IRenderVisual* childRenderable : pV->children)
				{
					add_leafs_Static((dxRender_Visual*)childRenderable);
				}
			}
		}
		break;
	case MT_SKELETON_ANIM:
	case MT_SKELETON_RIGID:
		{
			// Add all children, doesn't perform any tests
			CKinematics* pV = (CKinematics*)pVisual;
			pV->CalculateBones(TRUE);
			if (VIS == fcvPartial)
			{
				for (IRenderVisual* childRenderable : pV->children)
				{
					add_Static((dxRender_Visual*)childRenderable, planes);
				}
			}
			else
			{
				for (IRenderVisual* childRenderable : pV->children)
				{
					add_leafs_Static((dxRender_Visual*)childRenderable);
				}
			}
		}
		break;
	case MT_LOD:
		{
			FLOD* pV = (FLOD*)pVisual;
			float D;
			float ssa = CalcSSA(D, pV->vis.sphere.P, pV);
			ssa *= pV->lod_factor;
			if (ssa < r_ssaLOD_A)
			{
				if (ssa < r_ssaDISCARD) return;
				mapLOD_Node* N = mapLOD.insertInAnyWay(D);
				N->val.ssa = ssa;
				N->val.pVisual = pVisual;
			}
#if RENDER!=R_R1
			if (ssa > r_ssaLOD_B || phase == PHASE_SMAP)
#else
			if (ssa > r_ssaLOD_B)
#endif
			{
				// Add all children, perform tests
				for (IRenderVisual* childRenderable : pV->children)
				{
					add_leafs_Static((dxRender_Visual*)childRenderable);
				}
			}
		}
		break;
	case MT_TREE_ST:
	case MT_TREE_PM:
		{
			if (smap_skip_trees) // only while render_rain fills its map
				return;
			// General type of visual
			r_dsgraph_insert_static(pVisual);
		}
		return;
	default:
		{
			// General type of visual
			r_dsgraph_insert_static(pVisual);
		}
		break;
	}
}

#if RENDER==R_R4
////////////////////////////////////////////////////////////////////////////////////////////////////
// r__mt_cull: static geometry culling on the render pool (TBB) ////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////
// add_Geometry(sector root) with r__mt_cull 1. The sector's hierarchy is split into subtrees (the frontier, built on
// this thread with the same tests add_Static makes), the subtrees are tested on the pool, each into its own list of
// actions, and the lists are then carried out here in the frontier's order. The dsgraph gets the same inserts in the
// same order as from add_Static: the picture does not change, only where the tests run.
//
// Threading rules (keep them when changing anything here, in add_Static/add_leafs_Static or in CHOM::visible):
// 1. Pool tasks only READ shared state: CRender::phase, smap_skip_trees, val_pTransform, the frustum given (a copy of
//    *View's address, View itself is not read), Device's camera, frame and fov, the console values (opt_static, the
//    o_optimize_* tables, r_ssa*), the visuals' vis/flags/Type/children and HOM's matrices and raster. None of them
//    changes while the tasks run: this thread waits in parallel_for, and the device's second thread (seqParallel: AI,
//    Lua GC, details, the HOM raster) does not write the static hierarchy. The HOM raster of this frame is complete
//    before the tasks start (HOM.MT_SYNC below; MT_frame_rendered is stored with release after the raster).
// 2. A task writes only its own action list and, through CHOM::visible, vis.hom_frame/hom_tested of the visuals it
//    tests. A level's static hierarchy is a tree and one sector frustum is culled at a time, so no visual is tested by
//    two tasks at once. CHOM::visible takes its random delay from a generator of the thread's own in a task
//    (CHOM::worker_scope), never from ::Random.
// 3. Everything else runs here, in the single-threaded order, after the tasks: r_dsgraph_insert_static (vis.marker,
//    shader choice, the maps, val_recorder/val_feedback), mapLOD, and whole skeletons and particle groups found in the
//    static hierarchy (CalculateBones and the particle visuals are not thread-safe): those are not tested by the tasks
//    at all but handed back (SERIAL_*) and go through add_Static/add_leafs_Static at their place.
void CRender::mt_cull(const mt_cull_item& item, const CFrustum& view, xr_vector<mt_cull_action>& out,
                      xr_vector<mt_cull_item>* expand)
{
	dxRender_Visual* pVisual = item.visual;
	switch (pVisual->Type)
	{
	case MT_PARTICLE_GROUP:
	case MT_SKELETON_ANIM:
	case MT_SKELETON_RIGID:
		{
			mt_cull_action a = {item.leafs ? mt_cull_action::SERIAL_LEAFS : mt_cull_action::SERIAL_STATIC, pVisual,
			                    item.planes, 0.f, 0.f};
			out.push_back(a);
		}
		return;
	}

	Flags16& flags = pVisual->dcast_RenderVisual()->flags;
	u32 planes = item.planes;
	EFC_Visible VIS = fcvFully;
	if (item.leafs)
	{
		// the tests of add_leafs_Static, in its order
		if (!HOM.visible(pVisual->vis))
			return;
		if (phase != PHASE_NORMAL && !!flags.test(IRenderVisualFlags::eNoShadow))
			return;
		if (!!!flags.test(IRenderVisualFlags::eIgnoreOptimization) && !IsValuableToRender(pVisual, true, phase == 1, *val_pTransform))
			return;
	}
	else
	{
		// the tests of add_Static, in its order
		if (phase != PHASE_NORMAL && !!flags.test(IRenderVisualFlags::eNoShadow))
			return;
		if (!!!flags.test(IRenderVisualFlags::eIgnoreOptimization) && !IsValuableToRender(pVisual, true, phase == 1, *val_pTransform))
			return;
		vis_data& vis = pVisual->vis;
		VIS = view.testSAABB(vis.sphere.P, vis.sphere.R, vis.box.data(), planes);
		if (VIS == fcvNone)
			return;
		if (!HOM.visible(vis))
			return;
	}

	switch (pVisual->Type)
	{
	case MT_HIERRARHY:
		{
			// add_Static: partly inside -> add_Static for the children, fully -> add_leafs_Static; add_leafs_Static: leafs
			FHierrarhyVisual* pV = (FHierrarhyVisual*)pVisual;
			const bool leafs = item.leafs || VIS != fcvPartial;
			for (IRenderVisual* child : pV->children)
			{
				mt_cull_item c = {(dxRender_Visual*)child, planes, leafs};
				if (expand)
					expand->push_back(c);
				else
					mt_cull(c, view, out, nullptr);
			}
		}
		return;
	case MT_LOD:
		{
			VERIFY(!expand); // only hierarchies are split
			FLOD* pV = (FLOD*)pVisual;
			float D;
			float ssa = CalcSSA(D, pV->vis.sphere.P, pV);
			ssa *= pV->lod_factor;
			if (ssa < r_ssaLOD_A)
			{
				if (ssa < r_ssaDISCARD) return;
				mt_cull_action a = {mt_cull_action::LOD, pVisual, 0, D, ssa};
				out.push_back(a);
			}
			if (ssa > r_ssaLOD_B || phase == PHASE_SMAP)
			{
				for (IRenderVisual* child : pV->children)
				{
					mt_cull_item c = {(dxRender_Visual*)child, 0, true};
					mt_cull(c, view, out, nullptr);
				}
			}
		}
		return;
	case MT_TREE_ST:
	case MT_TREE_PM:
		if (smap_skip_trees) // only while render_rain fills its map
			return;
		break;
	}
	mt_cull_action a = {mt_cull_action::INSERT, pVisual, 0, 0.f, 0.f};
	out.push_back(a);
}

void CRender::mt_cull_replay(const xr_vector<mt_cull_action>& actions)
{
	for (const mt_cull_action& a : actions)
	{
		switch (a.type)
		{
		case mt_cull_action::INSERT:
			r_dsgraph_insert_static(a.visual);
			break;
		case mt_cull_action::LOD:
			{
				mapLOD_Node* N = mapLOD.insertInAnyWay(a.dist);
				N->val.ssa = a.ssa;
				N->val.pVisual = a.visual;
			}
			break;
		case mt_cull_action::SERIAL_STATIC:
			add_Static(a.visual, a.planes); // View is still this sector frustum
			break;
		case mt_cull_action::SERIAL_LEAFS:
			add_leafs_Static(a.visual);
			break;
		}
	}
}

void CRender::add_Static_mt(dxRender_Visual* root, u32 planes)
{
	const CFrustum& view = *View;
	const u32 target = u32(_max(ps_r__mt_cull_items, 8));

	// the tasks read the HOM raster without its lock: it must be this frame's and complete (rule 1)
	if (HOM.IsEnabled())
		HOM.MT_SYNC();

	// Split: replace hierarchies by their visible children, level by level, until there are enough subtrees. The
	// hierarchies split here get add_Static's tests here; nothing else is tested yet.
	mt_cull_frontier.clear();
	mt_cull_item first = {root, planes, false};
	mt_cull_frontier.push_back(first);
	{
		PROF_EVENT("r__mt_cull: split");
		static xr_vector<mt_cull_action> no_actions; // hierarchies give no actions of their own
		for (u32 level = 0; level < 8 && mt_cull_frontier.size() < target; ++level)
		{
			bool split = false;
			mt_cull_next.clear();
			for (const mt_cull_item& it : mt_cull_frontier)
			{
				if (it.visual->Type == MT_HIERRARHY)
				{
					mt_cull(it, view, no_actions, &mt_cull_next);
					split = true;
				}
				else
					mt_cull_next.push_back(it);
			}
			VERIFY(no_actions.empty());
			mt_cull_frontier.swap(mt_cull_next);
			if (!split)
				break;
		}
	}

	const u32 count = u32(mt_cull_frontier.size());
	if (count < target / 4)
	{
		// too few subtrees to pay for the tasks: the single-threaded functions, in the same order
		PROF_EVENT("r__mt_cull: few");
		for (const mt_cull_item& it : mt_cull_frontier)
		{
			if (it.leafs)
				add_leafs_Static(it.visual);
			else
				add_Static(it.visual, it.planes);
		}
		return;
	}

	if (mt_cull_out.size() < count)
		mt_cull_out.resize(count);
	if (ps_r__mt_cull == 2)
	{
		// test mode: the same split, lists and replay with the tasks run one after another here. A picture fault with
		// 1 and not with 2 is a threading fault, with both a fault of the split/replay itself
		PROF_EVENT("r__mt_cull: tasks here");
		for (u32 i = 0; i < count; ++i)
		{
			mt_cull_out[i].clear();
			mt_cull(mt_cull_frontier[i], view, mt_cull_out[i], nullptr);
		}
	}
	else
	{
		PROF_EVENT("r__mt_cull: tasks"); // this thread's wait for the pool, its own share of the tasks included
		tbb::parallel_for(tbb::blocked_range<u32>(0, count, 1), [&](const tbb::blocked_range<u32>& range)
		{
			PROF_EVENT("r__mt_cull: task");
			CHOM::worker_scope hom_worker;
			for (u32 i = range.begin(); i != range.end(); ++i)
			{
				mt_cull_out[i].clear();
				mt_cull(mt_cull_frontier[i], view, mt_cull_out[i], nullptr);
			}
		});
	}
	{
		PROF_EVENT("r__mt_cull: replay");
		for (u32 i = 0; i < count; ++i)
			mt_cull_replay(mt_cull_out[i]);
	}
}
#endif // RENDER==R_R4
