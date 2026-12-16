// The few xrCore names the engine's A* headers (src/xrGame/a_star.h and what it includes) and
// level_graph_access_overlay.h use, so that the harness compiles them without the engine.
#pragma once

#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cfloat>
#include <limits>
#include <vector>
#include <algorithm>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;

#define IC inline
#define ICF __forceinline
#define VERIFY(...) ((void)0)
#define VERIFY2(...) ((void)0)
#define THROW(e) do { if (!(e)) { std::fprintf(stderr, "THROW %s\n", #e); std::abort(); } } while (0)
#define THROW2(e, m) do { if (!(e)) { std::fprintf(stderr, "THROW %s: %s\n", #e, m); std::abort(); } } while (0)
#define R_ASSERT(e) THROW(e)
#define NODEFAULT std::abort()
#define type_max(T) (std::numeric_limits<T>::max())
#define flt_max FLT_MAX

template <typename T>
struct xr_vector : public std::vector<T>
{
	using std::vector<T>::vector;
	void clear_not_free() { this->clear(); }
};

template <typename T>
T* xr_alloc(size_t count) { return (T*)std::malloc(count * sizeof(T)); }
template <typename T>
void xr_free(T*& p) { std::free(p); p = nullptr; }
template <typename T, typename... A>
T* xr_new(A&&... a) { return new T(std::forward<A>(a)...); }
template <typename T>
void xr_delete(T*& p) { delete p; p = nullptr; }
