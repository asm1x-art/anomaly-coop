#ifndef xrMemoryH
#define xrMemoryH
#pragma once

#include "memory_monitor.h"

#ifdef USE_MEMORY_MONITOR
# define DEBUG_MEMORY_NAME
#endif // USE_MEMORY_MONITOR

#ifndef M_BORLAND
# if 0//def DEBUG
# define DEBUG_MEMORY_MANAGER
# endif // DEBUG
#endif // M_BORLAND

#ifdef DEBUG_MEMORY_MANAGER
XRCORE_API extern BOOL g_bMEMO;
# ifndef DEBUG_MEMORY_NAME
# define DEBUG_MEMORY_NAME
# endif // DEBUG_MEMORY_NAME
extern XRCORE_API void dump_phase ();
# define DUMP_PHASE do {dump_phase();} while (0)
#else // DEBUG_MEMORY_MANAGER
# define DUMP_PHASE do {} while (0)
#endif // DEBUG_MEMORY_MANAGER

#include "xrMemory_pso.h"
#include "xrMemory_POOL.h"

class XRCORE_API xrMemory
{
public:
	struct mdbg
	{
		void* _p;
		size_t _size;
		const char* _name;
		u32 _dummy;
	};

public:
	xrMemory();
	void _initialize(BOOL _debug_mode = FALSE);
	void _destroy();

#ifdef DEBUG_MEMORY_MANAGER
    BOOL debug_mode;
    xrCriticalSection debug_cs;
    std::vector<mdbg> debug_info;
    u32 debug_info_update;
    u32 stat_strcmp ;
    u32 stat_strdock ;
#endif // DEBUG_MEMORY_MANAGER

	u32 stat_calls;
	s32 stat_counter;
public:
	void dbg_register(void* _p, size_t _size, const char* _name);
	void dbg_unregister(void* _p);
	void dbg_check();

	size_t mem_usage();
	void mem_compact();
	void mem_counter_set(u32 _val) { stat_counter = _val; }
	u32 mem_counter_get() { return stat_counter; }

#ifdef DEBUG_MEMORY_NAME
    void mem_statistic(LPCSTR fn);
    void* mem_alloc(size_t size, const char* _name);
    void* mem_realloc(void* p, size_t size, const char* _name);
#else // DEBUG_MEMORY_NAME
	void* mem_alloc(size_t size);
	void* mem_realloc(void* p, size_t size);
#endif // DEBUG_MEMORY_NAME
	void mem_free(void* p);

	pso_MemCopy* mem_copy;
	pso_MemFill* mem_fill;
	pso_MemFill32* mem_fill32;
};

extern XRCORE_API xrMemory Memory;

#undef ZeroMemory
#undef CopyMemory
#undef FillMemory
#define ZeroMemory(a,b) Memory.mem_fill(a,0,b)
#define CopyMemory(a,b,c) memcpy(a,b,c) //. CopyMemory(a,b,c)
#define FillMemory(a,b,c) Memory.mem_fill(a,c,b)

// delete
#ifdef __BORLANDC__
#include "xrMemory_subst_borland.h"
#else
#include "xrMemory_subst_msvc.h"
#endif

// generic "C"-like allocations/deallocations
#ifdef DEBUG_MEMORY_NAME
#include "typeinfo"

template <class T>
IC T* xr_alloc(u32 count) { return (T*)Memory.mem_alloc(count*sizeof(T), typeid(T).name()); }
template <class T>
IC void xr_free(T*& P) { if (P) { Memory.mem_free((void*)P); P = NULL; }; }
IC void* xr_malloc(size_t size) { return Memory.mem_alloc(size, "xr_malloc"); }
IC void* xr_realloc(void* P, size_t size) { return Memory.mem_realloc(P, size, "xr_realloc"); }
#else // DEBUG_MEMORY_NAME
template <class T>
IC T* xr_alloc(u32 count) { return (T*)Memory.mem_alloc(count * sizeof(T)); }

template <class T>
IC void xr_free(T*& P)
{
	if (P)
	{
		Memory.mem_free((void*)P);
		P = NULL;
	};
}

IC void* xr_malloc(size_t size) { return Memory.mem_alloc(size); }
IC void* xr_realloc(void* P, size_t size) { return Memory.mem_realloc(P, size); }
#endif // DEBUG_MEMORY_NAME

XRCORE_API char* xr_strdup(const char* string);

// Global new/delete override. clang (unlike MSVC) emits no out-of-line copy of these inline replacements and calls
// the C++14 sized delete: every delete it does not inline, and all new/delete of code that does not include this
// header (OpenAL, NVTT...), would bind to the CRT's new/delete (HeapAlloc/HeapFree) and mix them with xr memory.
// So under clang every TU keeps a copy (the linker then takes ours over the CRT's) and the sized forms are replaced
// too. MSVC compiles exactly what it did before.
#ifdef __clang__
# define XR_NEW_IC IC __attribute__((used))
#else
# define XR_NEW_IC IC
#endif
#if defined(__clang__) && !(defined(__BORLANDC__) || defined(NO_XRNEW))
XR_NEW_IC void operator delete(void* p, size_t) { xr_free(p); }
XR_NEW_IC void operator delete[](void* p, size_t) { xr_free(p); }
#endif
#ifdef DEBUG_MEMORY_NAME
# if !(defined(__BORLANDC__) || defined(NO_XRNEW))
XR_NEW_IC void* operator new (size_t size) {return Memory.mem_alloc(size ? size : 1, "C++ NEW");}
XR_NEW_IC void operator delete (void* p) { xr_free(p); }
XR_NEW_IC void* operator new[](size_t size) { return Memory.mem_alloc(size ? size : 1, "C++ NEW"); }
XR_NEW_IC void operator delete[](void* p) { xr_free(p); }
# endif
#else // DEBUG_MEMORY_NAME
# if !(defined(__BORLANDC__) || defined(NO_XRNEW))
XR_NEW_IC void* operator new(size_t size) { return Memory.mem_alloc(size ? size : 1); }
XR_NEW_IC void operator delete(void* p) { xr_free(p); }
XR_NEW_IC void* operator new[](size_t size) { return Memory.mem_alloc(size ? size : 1); }
XR_NEW_IC void operator delete[](void* p) { xr_free(p); }
# endif
#endif // DEBUG_MEMORY_MANAGER


// POOL-ing
const u32 mem_pools_count = 64;
const u32 mem_pools_ebase = 32;
const u32 mem_generic = mem_pools_count + 1;
extern MEMPOOL mem_pools[mem_pools_count];
extern BOOL mem_initialized;

XRCORE_API void vminfo(size_t* _free, size_t* reserved, size_t* committed);
XRCORE_API void log_vminfo();

// load_mem_stats 1: the loading stages, a save, the main menu and the file system log the heap's size ("phase cmem",
// stat_memory). Off by default: each figure is a walk over the whole heap under its lock, 0.2-0.6 s with a level
// loaded, ~20 of them per level load. `stat_memory` typed in the console still reports.
extern XRCORE_API int g_load_mem_stats;

#endif // xrMemoryH
