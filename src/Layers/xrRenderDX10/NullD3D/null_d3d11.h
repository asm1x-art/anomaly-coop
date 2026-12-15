// Null renderer (-null_render): a D3D11 device and DXGI factory that need no GPU.
// Every resource, view, shader and state is a plain object that keeps its desc; nothing is drawn, nothing is
// uploaded. Buffers and textures get CPU memory only when the engine maps them. With it the engine runs on a
// machine without a video card (a server under Wine): models, skeletons and levels still load, because they
// live in the render layer, while textures and shaders are skipped (see dx10Texture.cpp, r4.cpp).
#pragma once

#ifdef USE_DX11
#include <d3d11_1.h>
#include <dxgi1_4.h>

namespace NullD3D
{
HRESULT CreateFactory(IDXGIFactory2** factory);
HRESULT CreateDevice(ID3D11Device** device, ID3D11DeviceContext** context, D3D_FEATURE_LEVEL* level);
// A texture with the size, format, mips and kind (2D, cube, volume) read from a DDS header; no pixels
ID3D11Resource* CreateTextureFromDDS(const void* data, size_t size, u32& mip_count);
// A blob of zeros: the input signature of a shader that was never compiled
ID3DBlob* CreateBlob(size_t size);
}
#endif
