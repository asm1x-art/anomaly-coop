#pragma once
#include "../../xrCore/profiler.h"

// GPU time per render stage (console r__gpu_prof 1, off by default): D3D11 timestamp queries around the stages, read
// back a few frames later without waiting. While a prof_stats collection with marks runs, each stage's GPU ms go into
// it as the mark "gpu: <stage>" (calls per frame = how often the stage ran; "gpu: frame" = one frame start to the next).
// A stage's GPU time is the time between the GPU reaching its start and its end: when the GPU has run dry (it waited
// for the CPU, e.g. after an occlusion query wait), the stage shows the CPU's submission time instead.
// Off, a stage costs one flag check.
namespace gpu_prof
{
	extern bool active; // this frame is being timed
	void frame(); // CRender::Render, once per device frame: closes the last frame, reads finished ones, opens this one
	void destroy();
	u32 begin(const char* name);
	void end(u32 idx);

	struct scope
	{
		u32 i;
		IC scope(const char* name) : i(active ? begin(name) : u32(-1)) {}
		IC ~scope() { if (i != u32(-1)) end(i); }
	};
}

// a CPU mark (prof_stats "function: name") and the GPU time of the same block ("gpu: name")
#define R_PROF(name) PROF_EVENT(name); gpu_prof::scope PROF_STAT_CAT(_gpu_prof_, __LINE__)(name)
// the GPU time only (where the function already has its CPU mark)
#define R_GPU(name) gpu_prof::scope PROF_STAT_CAT(_gpu_prof_, __LINE__)(name)
