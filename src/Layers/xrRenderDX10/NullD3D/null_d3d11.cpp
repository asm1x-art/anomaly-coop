// Null renderer (-null_render): see null_d3d11.h
#include "stdafx.h"
#pragma hdrstop

#ifdef USE_DX11
#include "null_d3d11.h"
#include "null_d3d11_stubs.h"

namespace
{
ID3D11Device* g_device = nullptr; // the one null device; resources report it from GetDevice

// CPU memory a resource gets the first time it is mapped (nothing else ever reads or writes it)
struct NullMem
{
	void* ptr = nullptr;
	size_t size = 0;
	~NullMem() { free(ptr); }
	void* get(size_t n)
	{
		if (n > size)
		{
			free(ptr);
			ptr = calloc(1, n);
			size = ptr ? n : 0;
		}
		return ptr;
	}
};

template <class I, class C>
HRESULT give(I** out, C* obj)
{
	if (!out)
	{
		obj->Release();
		return S_FALSE; // D3D11: a Create* call without an out pointer only validates
	}
	*out = obj;
	return S_OK;
}

u32 full_mips(u32 w, u32 h = 1, u32 d = 1)
{
	u32 m = 1, s = _max(w, _max(h, d));
	while (s > 1)
	{
		s >>= 1;
		++m;
	}
	return m;
}

template <class Base, class Desc>
class WithDesc : public Base
{
public:
	Desc m_desc;
	explicit WithDesc(const Desc* d)
	{
		if (d)
			m_desc = *d;
		else
			memset(&m_desc, 0, sizeof(m_desc));
	}
	void STDMETHODCALLTYPE GetDesc(Desc* pDesc) override
	{
		if (pDesc)
			*pDesc = m_desc;
	}
};

class NullBuffer : public WithDesc<NullBase_ID3D11Buffer, D3D11_BUFFER_DESC>
{
public:
	NullMem mem;
	using WithDesc::WithDesc;
	void STDMETHODCALLTYPE GetType(D3D11_RESOURCE_DIMENSION* t) override { *t = D3D11_RESOURCE_DIMENSION_BUFFER; }
};

class NullTexture1D : public WithDesc<NullBase_ID3D11Texture1D, D3D11_TEXTURE1D_DESC>
{
public:
	NullMem mem;
	explicit NullTexture1D(const D3D11_TEXTURE1D_DESC* d) : WithDesc(d)
	{
		if (!m_desc.MipLevels)
			m_desc.MipLevels = full_mips(m_desc.Width);
	}
	void STDMETHODCALLTYPE GetType(D3D11_RESOURCE_DIMENSION* t) override { *t = D3D11_RESOURCE_DIMENSION_TEXTURE1D; }
};

class NullTexture2D : public WithDesc<NullBase_ID3D11Texture2D, D3D11_TEXTURE2D_DESC>
{
public:
	NullMem mem;
	explicit NullTexture2D(const D3D11_TEXTURE2D_DESC* d) : WithDesc(d)
	{
		if (!m_desc.MipLevels)
			m_desc.MipLevels = full_mips(m_desc.Width, m_desc.Height);
	}
	void STDMETHODCALLTYPE GetType(D3D11_RESOURCE_DIMENSION* t) override { *t = D3D11_RESOURCE_DIMENSION_TEXTURE2D; }
};

class NullTexture3D : public WithDesc<NullBase_ID3D11Texture3D, D3D11_TEXTURE3D_DESC>
{
public:
	NullMem mem;
	explicit NullTexture3D(const D3D11_TEXTURE3D_DESC* d) : WithDesc(d)
	{
		if (!m_desc.MipLevels)
			m_desc.MipLevels = full_mips(m_desc.Width, m_desc.Height, m_desc.Depth);
	}
	void STDMETHODCALLTYPE GetType(D3D11_RESOURCE_DIMENSION* t) override { *t = D3D11_RESOURCE_DIMENSION_TEXTURE3D; }
};

DXGI_FORMAT resource_format(ID3D11Resource* r, D3D11_RESOURCE_DIMENSION& dim)
{
	r->GetType(&dim);
	switch (dim)
	{
	case D3D11_RESOURCE_DIMENSION_TEXTURE1D: return static_cast<NullTexture1D*>(static_cast<ID3D11Texture1D*>(r))->m_desc.Format;
	case D3D11_RESOURCE_DIMENSION_TEXTURE2D: return static_cast<NullTexture2D*>(static_cast<ID3D11Texture2D*>(r))->m_desc.Format;
	case D3D11_RESOURCE_DIMENSION_TEXTURE3D: return static_cast<NullTexture3D*>(static_cast<ID3D11Texture3D*>(r))->m_desc.Format;
	default: return DXGI_FORMAT_UNKNOWN;
	}
}

// A view keeps its resource alive and answers GetResource/GetDesc; without a desc it gets the resource's format
template <class Base, class Desc>
class NullView : public WithDesc<Base, Desc>
{
public:
	ID3D11Resource* m_res;
	NullView(ID3D11Resource* res, const Desc* d) : WithDesc<Base, Desc>(d), m_res(res)
	{
		if (m_res)
		{
			m_res->AddRef();
			if (!d)
			{
				D3D11_RESOURCE_DIMENSION dim;
				this->m_desc.Format = resource_format(m_res, dim);
			}
		}
	}
	~NullView() override
	{
		if (m_res)
			m_res->Release();
	}
	void STDMETHODCALLTYPE GetResource(ID3D11Resource** ppResource) override
	{
		*ppResource = m_res;
		if (m_res)
			m_res->AddRef();
	}
};

typedef NullView<NullBase_ID3D11ShaderResourceView, D3D11_SHADER_RESOURCE_VIEW_DESC> NullSRV;
typedef NullView<NullBase_ID3D11RenderTargetView, D3D11_RENDER_TARGET_VIEW_DESC> NullRTV;
typedef NullView<NullBase_ID3D11DepthStencilView, D3D11_DEPTH_STENCIL_VIEW_DESC> NullDSV;
typedef NullView<NullBase_ID3D11UnorderedAccessView, D3D11_UNORDERED_ACCESS_VIEW_DESC> NullUAV;

class NullQuery : public WithDesc<NullBase_ID3D11Query, D3D11_QUERY_DESC>
{
public:
	using WithDesc::WithDesc;
	UINT STDMETHODCALLTYPE GetDataSize() override { return 8; }
};

class NullPredicate : public WithDesc<NullBase_ID3D11Predicate, D3D11_QUERY_DESC>
{
public:
	using WithDesc::WithDesc;
	UINT STDMETHODCALLTYPE GetDataSize() override { return sizeof(BOOL); }
};

class NullBlob : public NullBase_ID3D10Blob
{
public:
	NullMem mem;
	size_t m_size;
	explicit NullBlob(size_t size) : m_size(size) { mem.get(_max(size, size_t(16))); }
	LPVOID STDMETHODCALLTYPE GetBufferPointer() override { return mem.ptr; }
	SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return m_size; }
};

class NullContext : public NullBase_ID3D11DeviceContext1
{
public:
	const D3D11_DEVICE_CONTEXT_TYPE m_type;
	explicit NullContext(D3D11_DEVICE_CONTEXT_TYPE type) : m_type(type) {}

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
	{
		if (riid == __uuidof(ID3DUserDefinedAnnotation))
		{
			*ppv = static_cast<ID3DUserDefinedAnnotation*>(new NullBase_ID3DUserDefinedAnnotation());
			return S_OK;
		}
		return NullBase_ID3D11DeviceContext1::QueryInterface(riid, ppv);
	}

	D3D11_DEVICE_CONTEXT_TYPE STDMETHODCALLTYPE GetType() override { return m_type; }

	HRESULT STDMETHODCALLTYPE Map(ID3D11Resource* pResource, UINT Subresource, D3D11_MAP MapType, UINT MapFlags,
	                              D3D11_MAPPED_SUBRESOURCE* pMapped) override
	{
		if (!pResource || !pMapped)
			return E_INVALIDARG;
		D3D11_RESOURCE_DIMENSION dim;
		pResource->GetType(&dim);
		NullMem* mem = nullptr;
		size_t row = 0, slice = 0, total = 0;
		// mip 0 at up to 16 bytes a texel covers every subresource of every format
		switch (dim)
		{
		case D3D11_RESOURCE_DIMENSION_BUFFER:
		{
			NullBuffer* b = static_cast<NullBuffer*>(static_cast<ID3D11Buffer*>(pResource));
			mem = &b->mem;
			row = slice = total = _max(b->m_desc.ByteWidth, UINT(1));
			break;
		}
		case D3D11_RESOURCE_DIMENSION_TEXTURE1D:
		{
			NullTexture1D* t = static_cast<NullTexture1D*>(static_cast<ID3D11Texture1D*>(pResource));
			mem = &t->mem;
			row = slice = total = size_t(_max(t->m_desc.Width, UINT(1))) * 16;
			break;
		}
		case D3D11_RESOURCE_DIMENSION_TEXTURE2D:
		{
			NullTexture2D* t = static_cast<NullTexture2D*>(static_cast<ID3D11Texture2D*>(pResource));
			mem = &t->mem;
			row = size_t(_max(t->m_desc.Width, UINT(1))) * 16;
			slice = total = row * _max(t->m_desc.Height, UINT(1));
			break;
		}
		case D3D11_RESOURCE_DIMENSION_TEXTURE3D:
		{
			NullTexture3D* t = static_cast<NullTexture3D*>(static_cast<ID3D11Texture3D*>(pResource));
			mem = &t->mem;
			row = size_t(_max(t->m_desc.Width, UINT(1))) * 16;
			slice = row * _max(t->m_desc.Height, UINT(1));
			total = slice * _max(t->m_desc.Depth, UINT(1));
			break;
		}
		default:
			return E_INVALIDARG;
		}
		pMapped->pData = mem->get(total);
		pMapped->RowPitch = UINT(row);
		pMapped->DepthPitch = UINT(slice);
		return pMapped->pData ? S_OK : E_OUTOFMEMORY;
	}

	HRESULT STDMETHODCALLTYPE FinishCommandList(BOOL RestoreDeferredContextState, ID3D11CommandList** ppCommandList) override
	{
		return give(ppCommandList, new NullBase_ID3D11CommandList());
	}
};

HRESULT dxgi_device(REFIID riid, void** ppv); // the device's IDXGIDevice side (ImGui's DX11 backend asks for it)

class NullDevice : public NullBase_ID3D11Device1
{
public:
	NullContext* m_immediate = new NullContext(D3D11_DEVICE_CONTEXT_IMMEDIATE);

	~NullDevice() override
	{
		m_immediate->Release();
		if (g_device == this)
			g_device = nullptr;
	}

	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
	{
		if (riid == __uuidof(IDXGIDevice))
			return dxgi_device(riid, ppv);
		return NullBase_ID3D11Device1::QueryInterface(riid, ppv);
	}

	HRESULT STDMETHODCALLTYPE CreateBuffer(const D3D11_BUFFER_DESC* pDesc, const D3D11_SUBRESOURCE_DATA*,
	                                       ID3D11Buffer** pp) override
	{
		return give(pp, new NullBuffer(pDesc)); // the data is not kept: nothing reads a buffer back
	}
	HRESULT STDMETHODCALLTYPE CreateTexture1D(const D3D11_TEXTURE1D_DESC* pDesc, const D3D11_SUBRESOURCE_DATA*,
	                                          ID3D11Texture1D** pp) override
	{
		return give(pp, new NullTexture1D(pDesc));
	}
	HRESULT STDMETHODCALLTYPE CreateTexture2D(const D3D11_TEXTURE2D_DESC* pDesc, const D3D11_SUBRESOURCE_DATA*,
	                                          ID3D11Texture2D** pp) override
	{
		return give(pp, new NullTexture2D(pDesc));
	}
	HRESULT STDMETHODCALLTYPE CreateTexture3D(const D3D11_TEXTURE3D_DESC* pDesc, const D3D11_SUBRESOURCE_DATA*,
	                                          ID3D11Texture3D** pp) override
	{
		return give(pp, new NullTexture3D(pDesc));
	}
	HRESULT STDMETHODCALLTYPE CreateShaderResourceView(ID3D11Resource* r, const D3D11_SHADER_RESOURCE_VIEW_DESC* d,
	                                                   ID3D11ShaderResourceView** pp) override
	{
		return give(pp, new NullSRV(r, d));
	}
	HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D11Resource* r, const D3D11_UNORDERED_ACCESS_VIEW_DESC* d,
	                                                    ID3D11UnorderedAccessView** pp) override
	{
		return give(pp, new NullUAV(r, d));
	}
	HRESULT STDMETHODCALLTYPE CreateRenderTargetView(ID3D11Resource* r, const D3D11_RENDER_TARGET_VIEW_DESC* d,
	                                                 ID3D11RenderTargetView** pp) override
	{
		return give(pp, new NullRTV(r, d));
	}
	HRESULT STDMETHODCALLTYPE CreateDepthStencilView(ID3D11Resource* r, const D3D11_DEPTH_STENCIL_VIEW_DESC* d,
	                                                 ID3D11DepthStencilView** pp) override
	{
		return give(pp, new NullDSV(r, d));
	}
	HRESULT STDMETHODCALLTYPE CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC*, UINT, const void*, SIZE_T,
	                                            ID3D11InputLayout** pp) override
	{
		return give(pp, new NullBase_ID3D11InputLayout());
	}
	HRESULT STDMETHODCALLTYPE CreateVertexShader(const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11VertexShader** pp) override
	{
		return give(pp, new NullBase_ID3D11VertexShader());
	}
	HRESULT STDMETHODCALLTYPE CreateGeometryShader(const void*, SIZE_T, ID3D11ClassLinkage*,
	                                               ID3D11GeometryShader** pp) override
	{
		return give(pp, new NullBase_ID3D11GeometryShader());
	}
	HRESULT STDMETHODCALLTYPE CreateGeometryShaderWithStreamOutput(const void*, SIZE_T, const D3D11_SO_DECLARATION_ENTRY*,
	                                                               UINT, const UINT*, UINT, UINT, ID3D11ClassLinkage*,
	                                                               ID3D11GeometryShader** pp) override
	{
		return give(pp, new NullBase_ID3D11GeometryShader());
	}
	HRESULT STDMETHODCALLTYPE CreatePixelShader(const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader** pp) override
	{
		return give(pp, new NullBase_ID3D11PixelShader());
	}
	HRESULT STDMETHODCALLTYPE CreateHullShader(const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11HullShader** pp) override
	{
		return give(pp, new NullBase_ID3D11HullShader());
	}
	HRESULT STDMETHODCALLTYPE CreateDomainShader(const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11DomainShader** pp) override
	{
		return give(pp, new NullBase_ID3D11DomainShader());
	}
	HRESULT STDMETHODCALLTYPE CreateComputeShader(const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11ComputeShader** pp) override
	{
		return give(pp, new NullBase_ID3D11ComputeShader());
	}
	HRESULT STDMETHODCALLTYPE CreateClassLinkage(ID3D11ClassLinkage** pp) override
	{
		return give(pp, new NullBase_ID3D11ClassLinkage());
	}
	HRESULT STDMETHODCALLTYPE CreateBlendState(const D3D11_BLEND_DESC* d, ID3D11BlendState** pp) override
	{
		return give(pp, new WithDesc<NullBase_ID3D11BlendState, D3D11_BLEND_DESC>(d));
	}
	HRESULT STDMETHODCALLTYPE CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC* d, ID3D11DepthStencilState** pp) override
	{
		return give(pp, new WithDesc<NullBase_ID3D11DepthStencilState, D3D11_DEPTH_STENCIL_DESC>(d));
	}
	HRESULT STDMETHODCALLTYPE CreateRasterizerState(const D3D11_RASTERIZER_DESC* d, ID3D11RasterizerState** pp) override
	{
		return give(pp, new WithDesc<NullBase_ID3D11RasterizerState, D3D11_RASTERIZER_DESC>(d));
	}
	HRESULT STDMETHODCALLTYPE CreateSamplerState(const D3D11_SAMPLER_DESC* d, ID3D11SamplerState** pp) override
	{
		return give(pp, new WithDesc<NullBase_ID3D11SamplerState, D3D11_SAMPLER_DESC>(d));
	}
	HRESULT STDMETHODCALLTYPE CreateBlendState1(const D3D11_BLEND_DESC1*, ID3D11BlendState1** pp) override
	{
		return give(pp, new NullBase_ID3D11BlendState1());
	}
	HRESULT STDMETHODCALLTYPE CreateRasterizerState1(const D3D11_RASTERIZER_DESC1*, ID3D11RasterizerState1** pp) override
	{
		return give(pp, new NullBase_ID3D11RasterizerState1());
	}
	HRESULT STDMETHODCALLTYPE CreateQuery(const D3D11_QUERY_DESC* d, ID3D11Query** pp) override
	{
		return give(pp, new NullQuery(d));
	}
	HRESULT STDMETHODCALLTYPE CreatePredicate(const D3D11_QUERY_DESC* d, ID3D11Predicate** pp) override
	{
		return give(pp, new NullPredicate(d));
	}
	HRESULT STDMETHODCALLTYPE CreateCounter(const D3D11_COUNTER_DESC*, ID3D11Counter** pp) override
	{
		return give(pp, new NullBase_ID3D11Counter());
	}
	HRESULT STDMETHODCALLTYPE CreateDeferredContext(UINT, ID3D11DeviceContext** pp) override
	{
		return give(pp, new NullContext(D3D11_DEVICE_CONTEXT_DEFERRED));
	}
	HRESULT STDMETHODCALLTYPE CreateDeferredContext1(UINT, ID3D11DeviceContext1** pp) override
	{
		return give(pp, new NullContext(D3D11_DEVICE_CONTEXT_DEFERRED));
	}
	HRESULT STDMETHODCALLTYPE OpenSharedResource(HANDLE, REFIID, void** pp) override
	{
		if (pp)
			*pp = nullptr;
		return E_NOTIMPL;
	}
	HRESULT STDMETHODCALLTYPE CheckFormatSupport(DXGI_FORMAT, UINT* pFormatSupport) override
	{
		*pFormatSupport = 0xffffffff; // everything: nothing is ever drawn with it
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels(DXGI_FORMAT, UINT SampleCount, UINT* pNumQualityLevels) override
	{
		*pNumQualityLevels = 1;
		return S_OK;
	}
	D3D_FEATURE_LEVEL STDMETHODCALLTYPE GetFeatureLevel() override { return D3D_FEATURE_LEVEL_11_0; }
	void STDMETHODCALLTYPE GetImmediateContext(ID3D11DeviceContext** pp) override
	{
		m_immediate->AddRef();
		*pp = m_immediate;
	}
	void STDMETHODCALLTYPE GetImmediateContext1(ID3D11DeviceContext1** pp) override
	{
		m_immediate->AddRef();
		*pp = m_immediate;
	}
};

const DXGI_MODE_DESC null_modes[] = {
	{640, 480, {60, 1}}, {800, 600, {60, 1}}, {1024, 768, {60, 1}}, {1280, 720, {60, 1}}, {1920, 1080, {60, 1}},
};

class NullOutput : public NullBase_IDXGIOutput
{
public:
	HRESULT STDMETHODCALLTYPE GetDesc(DXGI_OUTPUT_DESC* pDesc) override
	{
		memset(pDesc, 0, sizeof(*pDesc));
		wcscpy_s(pDesc->DeviceName, L"\\\\.\\NULL");
		pDesc->DesktopCoordinates.right = 640;
		pDesc->DesktopCoordinates.bottom = 480;
		pDesc->AttachedToDesktop = TRUE;
		pDesc->Rotation = DXGI_MODE_ROTATION_IDENTITY;
		POINT pt = {0, 0};
		pDesc->Monitor = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetDisplayModeList(DXGI_FORMAT EnumFormat, UINT, UINT* pNumModes, DXGI_MODE_DESC* pDesc) override
	{
		const UINT n = sizeof(null_modes) / sizeof(null_modes[0]);
		if (!pDesc)
		{
			*pNumModes = n;
			return S_OK;
		}
		const UINT c = _min(*pNumModes, n);
		for (UINT i = 0; i < c; ++i)
		{
			pDesc[i] = null_modes[i];
			pDesc[i].Format = EnumFormat;
		}
		*pNumModes = c;
		return c < n ? DXGI_ERROR_MORE_DATA : S_OK;
	}
	HRESULT STDMETHODCALLTYPE FindClosestMatchingMode(const DXGI_MODE_DESC* pModeToMatch, DXGI_MODE_DESC* pClosestMatch,
	                                                  IUnknown*) override
	{
		*pClosestMatch = *pModeToMatch;
		pClosestMatch->RefreshRate.Numerator = 60;
		pClosestMatch->RefreshRate.Denominator = 1;
		return S_OK;
	}
};

class NullAdapter : public NullBase_IDXGIAdapter1
{
public:
	HRESULT STDMETHODCALLTYPE EnumOutputs(UINT Output, IDXGIOutput** ppOutput) override
	{
		if (Output)
		{
			*ppOutput = nullptr;
			return DXGI_ERROR_NOT_FOUND;
		}
		*ppOutput = new NullOutput();
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_ADAPTER_DESC1* pDesc) override
	{
		memset(pDesc, 0, sizeof(*pDesc));
		wcscpy_s(pDesc->Description, L"Null renderer (-null_render)");
		pDesc->DedicatedVideoMemory = size_t(1024) * 1024 * 1024;
		pDesc->Flags = DXGI_ADAPTER_FLAG_SOFTWARE;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetDesc(DXGI_ADAPTER_DESC* pDesc) override
	{
		DXGI_ADAPTER_DESC1 d;
		GetDesc1(&d);
		memcpy(pDesc, &d, sizeof(*pDesc)); // DXGI_ADAPTER_DESC1 is DXGI_ADAPTER_DESC plus Flags
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** ppParent) override; // the factory
};

class NullSwapChain : public NullBase_IDXGISwapChain3
{
public:
	DXGI_SWAP_CHAIN_DESC1 m_desc;
	DXGI_SWAP_CHAIN_FULLSCREEN_DESC m_fs;
	HWND m_hwnd;

	NullSwapChain(HWND hwnd, const DXGI_SWAP_CHAIN_DESC1* d, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fs) : m_hwnd(hwnd)
	{
		m_desc = *d;
		if (fs)
			m_fs = *fs;
		else
		{
			memset(&m_fs, 0, sizeof(m_fs));
			m_fs.Windowed = TRUE;
		}
		fix_size();
	}
	void fix_size()
	{
		if (m_desc.Width && m_desc.Height)
			return;
		RECT rc = {0, 0, 640, 480};
		if (m_hwnd)
			GetClientRect(m_hwnd, &rc);
		m_desc.Width = rc.right > 0 ? rc.right : 640;
		m_desc.Height = rc.bottom > 0 ? rc.bottom : 480;
	}

	HRESULT STDMETHODCALLTYPE GetBuffer(UINT, REFIID riid, void** ppSurface) override
	{
		D3D11_TEXTURE2D_DESC t;
		memset(&t, 0, sizeof(t));
		t.Width = m_desc.Width;
		t.Height = m_desc.Height;
		t.MipLevels = 1;
		t.ArraySize = 1;
		t.Format = m_desc.Format;
		t.SampleDesc.Count = 1;
		t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		NullTexture2D* tex = new NullTexture2D(&t);
		const HRESULT hr = tex->QueryInterface(riid, ppSurface);
		tex->Release();
		return hr;
	}
	HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* pDesc) override
	{
		memset(pDesc, 0, sizeof(*pDesc));
		pDesc->BufferDesc.Width = m_desc.Width;
		pDesc->BufferDesc.Height = m_desc.Height;
		pDesc->BufferDesc.RefreshRate = m_fs.RefreshRate;
		pDesc->BufferDesc.Format = m_desc.Format;
		pDesc->SampleDesc = m_desc.SampleDesc;
		pDesc->BufferUsage = m_desc.BufferUsage;
		pDesc->BufferCount = m_desc.BufferCount;
		pDesc->OutputWindow = m_hwnd;
		pDesc->Windowed = m_fs.Windowed;
		pDesc->SwapEffect = m_desc.SwapEffect;
		pDesc->Flags = m_desc.Flags;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* pDesc) override
	{
		*pDesc = m_desc;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pDesc) override
	{
		*pDesc = m_fs;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetHwnd(HWND* pHwnd) override
	{
		*pHwnd = m_hwnd;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat,
	                                        UINT SwapChainFlags) override
	{
		if (BufferCount)
			m_desc.BufferCount = BufferCount;
		m_desc.Width = Width;
		m_desc.Height = Height;
		if (NewFormat != DXGI_FORMAT_UNKNOWN)
			m_desc.Format = NewFormat;
		m_desc.Flags = SwapChainFlags;
		fix_size();
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** ppOutput) override
	{
		*ppOutput = new NullOutput();
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE, UINT* pSupport) override
	{
		*pSupport = DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT;
		return S_OK;
	}
};

class NullFactory : public NullBase_IDXGIFactory2
{
public:
	HRESULT STDMETHODCALLTYPE EnumAdapters(UINT Adapter, IDXGIAdapter** ppAdapter) override
	{
		*ppAdapter = Adapter ? nullptr : new NullAdapter();
		return Adapter ? DXGI_ERROR_NOT_FOUND : S_OK;
	}
	HRESULT STDMETHODCALLTYPE EnumAdapters1(UINT Adapter, IDXGIAdapter1** ppAdapter) override
	{
		*ppAdapter = Adapter ? nullptr : new NullAdapter();
		return Adapter ? DXGI_ERROR_NOT_FOUND : S_OK;
	}
	HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown*, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** pp) override
	{
		DXGI_SWAP_CHAIN_DESC1 d;
		memset(&d, 0, sizeof(d));
		d.Width = pDesc->BufferDesc.Width;
		d.Height = pDesc->BufferDesc.Height;
		d.Format = pDesc->BufferDesc.Format;
		d.SampleDesc = pDesc->SampleDesc;
		d.BufferUsage = pDesc->BufferUsage;
		d.BufferCount = pDesc->BufferCount;
		d.SwapEffect = pDesc->SwapEffect;
		d.Flags = pDesc->Flags;
		DXGI_SWAP_CHAIN_FULLSCREEN_DESC fs;
		memset(&fs, 0, sizeof(fs));
		fs.RefreshRate = pDesc->BufferDesc.RefreshRate;
		fs.Windowed = pDesc->Windowed;
		return give(pp, new NullSwapChain(pDesc->OutputWindow, &d, &fs));
	}
	HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IUnknown*, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc,
	                                                 const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
	                                                 IDXGIOutput*, IDXGISwapChain1** pp) override
	{
		return give(pp, new NullSwapChain(hWnd, pDesc, pFullscreenDesc));
	}
	BOOL STDMETHODCALLTYPE IsCurrent() override { return TRUE; }
};

template <class C>
HRESULT give_as(C* obj, REFIID riid, void** ppv)
{
	const HRESULT hr = obj->QueryInterface(riid, ppv);
	obj->Release();
	return hr;
}

HRESULT STDMETHODCALLTYPE NullAdapter::GetParent(REFIID riid, void** ppParent)
{
	return give_as(new NullFactory(), riid, ppParent);
}

class NullDXGIDevice : public NullBase_IDXGIDevice
{
public:
	HRESULT STDMETHODCALLTYPE GetAdapter(IDXGIAdapter** pAdapter) override
	{
		*pAdapter = new NullAdapter();
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** ppParent) override
	{
		return give_as(new NullAdapter(), riid, ppParent);
	}
};

HRESULT dxgi_device(REFIID riid, void** ppv)
{
	return give_as(new NullDXGIDevice(), riid, ppv);
}

// DDS header fields the null texture needs (DirectXTex DDS.h layout)
const u32 DDS_MAGIC = 0x20534444; // "DDS "
const u32 DDSCAPS2_CUBEMAP = 0x200;
const u32 DDSCAPS2_VOLUME = 0x200000;
const u32 DDPF_FOURCC = 0x4;

u32 fourcc(char a, char b, char c, char d) { return u32(u8(a)) | (u32(u8(b)) << 8) | (u32(u8(c)) << 16) | (u32(u8(d)) << 24); }

DXGI_FORMAT dds_format(u32 pf_flags, u32 cc)
{
	if (!(pf_flags & DDPF_FOURCC))
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	if (cc == fourcc('D', 'X', 'T', '1')) return DXGI_FORMAT_BC1_UNORM;
	if (cc == fourcc('D', 'X', 'T', '2') || cc == fourcc('D', 'X', 'T', '3')) return DXGI_FORMAT_BC2_UNORM;
	if (cc == fourcc('D', 'X', 'T', '4') || cc == fourcc('D', 'X', 'T', '5')) return DXGI_FORMAT_BC3_UNORM;
	if (cc == fourcc('A', 'T', 'I', '1') || cc == fourcc('B', 'C', '4', 'U')) return DXGI_FORMAT_BC4_UNORM;
	if (cc == fourcc('A', 'T', 'I', '2') || cc == fourcc('B', 'C', '5', 'U')) return DXGI_FORMAT_BC5_UNORM;
	if (cc == 113) return DXGI_FORMAT_R16G16B16A16_FLOAT; // D3DFMT_A16B16G16R16F
	if (cc == 116) return DXGI_FORMAT_R32G32B32A32_FLOAT; // D3DFMT_A32B32G32R32F
	return DXGI_FORMAT_R8G8B8A8_UNORM;
}
} // namespace

void nulld3d_get_device(ID3D11Device** out)
{
	if (!out)
		return;
	*out = g_device;
	if (g_device)
		g_device->AddRef();
}

namespace NullD3D
{
HRESULT CreateFactory(IDXGIFactory2** factory)
{
	*factory = new NullFactory();
	return S_OK;
}

HRESULT CreateDevice(ID3D11Device** device, ID3D11DeviceContext** context, D3D_FEATURE_LEVEL* level)
{
	NullDevice* d = new NullDevice();
	g_device = d;
	*device = d;
	d->GetImmediateContext(context);
	*level = D3D_FEATURE_LEVEL_11_0;
	return S_OK;
}

ID3D11Resource* CreateTextureFromDDS(const void* data, size_t size, u32& mip_count)
{
	const u32* h = (const u32*)data; // h[0] magic, h[1..31] DDS_HEADER
	u32 width = 4, height = 4, depth = 1, mips = 1, caps2 = 0, array_size = 1;
	DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
	bool cube = false, volume = false;
	if (size >= 128 && h[0] == DDS_MAGIC)
	{
		height = _max(h[3], u32(1));
		width = _max(h[4], u32(1));
		depth = _max(h[6], u32(1));
		mips = _max(h[7], u32(1));
		const u32 pf_flags = h[20], cc = h[21];
		caps2 = h[28];
		format = dds_format(pf_flags, cc);
		cube = !!(caps2 & DDSCAPS2_CUBEMAP);
		volume = !!(caps2 & DDSCAPS2_VOLUME);
		if ((pf_flags & DDPF_FOURCC) && cc == fourcc('D', 'X', '1', '0') && size >= 148)
		{
			// DDS_HEADER_DXT10: format, dimension, misc flag, array size
			format = DXGI_FORMAT(h[32]);
			volume = h[33] == D3D11_RESOURCE_DIMENSION_TEXTURE3D;
			cube = !!(h[34] & D3D11_RESOURCE_MISC_TEXTURECUBE);
			array_size = _max(h[35], u32(1));
		}
	}
	mip_count = mips;
	ID3D11Device* dev = g_device;
	if (volume)
	{
		D3D11_TEXTURE3D_DESC d;
		memset(&d, 0, sizeof(d));
		d.Width = width;
		d.Height = height;
		d.Depth = depth;
		d.MipLevels = mips;
		d.Format = format;
		d.Usage = D3D11_USAGE_IMMUTABLE;
		d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		ID3D11Texture3D* t = nullptr;
		dev->CreateTexture3D(&d, nullptr, &t);
		return t;
	}
	D3D11_TEXTURE2D_DESC d;
	memset(&d, 0, sizeof(d));
	d.Width = width;
	d.Height = height;
	d.MipLevels = mips;
	d.ArraySize = cube ? 6 * array_size : array_size;
	d.Format = format;
	d.SampleDesc.Count = 1;
	d.Usage = D3D11_USAGE_IMMUTABLE;
	d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	d.MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
	ID3D11Texture2D* t = nullptr;
	dev->CreateTexture2D(&d, nullptr, &t);
	return t;
}

ID3DBlob* CreateBlob(size_t size)
{
	return new NullBlob(size);
}
} // namespace NullD3D
#endif // USE_DX11
