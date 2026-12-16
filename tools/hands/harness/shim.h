// The few xrCore names xrCore/vector.h (Fmatrix, Fvector, Fquaternion) needs outside the engine.
#pragma once
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <string>
#include <algorithm>
#define IC inline
#define ICF __forceinline
#define ICN __declspec(noinline)
#define XRCORE_API
#define VERIFY(...) ((void)0)
#define VERIFY2(...) ((void)0)
#define R_ASSERT(...) ((void)0)
#define _BCL
