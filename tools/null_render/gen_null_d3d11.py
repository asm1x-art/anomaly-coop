#!/usr/bin/env python3
"""Generate do-nothing base classes for the D3D11/DXGI interfaces the null renderer (-null_render) fakes.

Reads the C++ interface declarations of the Windows SDK headers and writes
src/Layers/xrRenderDX10/NullD3D/null_d3d11_stubs.h: for each interface a class NullBase_<I> that implements
every method (own and inherited): refcounting, QueryInterface over the interface chain, and defaults
(HRESULT -> S_OK, other results -> zero, out pointers -> null/zeroed). null_d3d11.cpp derives from them and
fills in what the engine needs (descs, Map memory, the device's Create* calls).

    python3 tools/null_render/gen_null_d3d11.py [--sdk /opt/xwin/sdk/include]

The interfaces used here are frozen (D3D11.1, DXGI 1.4), so the output does not depend on the SDK version.
"""
import argparse, os, re, sys

HEADERS = ['um/d3dcommon.h', 'um/d3d11.h', 'um/d3d11_1.h', 'shared/dxgi.h', 'shared/dxgi1_2.h',
           'shared/dxgi1_3.h', 'shared/dxgi1_4.h']

INTERFACES = [
    'ID3D10Blob',
    'ID3D11DepthStencilState', 'ID3D11BlendState', 'ID3D11BlendState1', 'ID3D11RasterizerState',
    'ID3D11RasterizerState1', 'ID3D11SamplerState',
    'ID3D11Buffer', 'ID3D11Texture1D', 'ID3D11Texture2D', 'ID3D11Texture3D',
    'ID3D11ShaderResourceView', 'ID3D11RenderTargetView', 'ID3D11DepthStencilView', 'ID3D11UnorderedAccessView',
    'ID3D11VertexShader', 'ID3D11HullShader', 'ID3D11DomainShader', 'ID3D11GeometryShader', 'ID3D11PixelShader',
    'ID3D11ComputeShader', 'ID3D11InputLayout', 'ID3D11Query', 'ID3D11Predicate', 'ID3D11Counter',
    'ID3D11ClassInstance', 'ID3D11ClassLinkage', 'ID3D11CommandList', 'ID3DDeviceContextState',
    'ID3D11DeviceContext1', 'ID3D11Device1', 'ID3DUserDefinedAnnotation',
    'IDXGIFactory2', 'IDXGIAdapter1', 'IDXGIOutput', 'IDXGISwapChain3', 'IDXGIDevice',
]


def parse(sdk):
    decls = {}
    pat = re.compile(r'MIDL_INTERFACE\("([0-9a-fA-F-]+)"\)\s*\n\s*(\w+)\s*:\s*public\s+(\w+)\s*\{\s*public:(.*?)\n    \};', re.S)
    for h in HEADERS:
        text = open(os.path.join(sdk, h), encoding='utf-8', errors='replace').read()
        text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
        for m in pat.finditer(text):
            name, base, body = m.group(2), m.group(3), m.group(4)
            methods = []
            for mm in re.finditer(r'virtual\s+(.*?)\s+STDMETHODCALLTYPE\s+(\w+)\s*\((.*?)\)\s*=\s*0\s*;', body, re.S):
                ret, mname, params = mm.group(1).strip(), mm.group(2), ' '.join(mm.group(3).split())
                methods.append((ret, mname, '' if params == 'void' else params))
            decls.setdefault(name, (base, methods))
    return decls


def param_list(params):
    out, depth, cur = [], 0, ''
    for ch in params:
        if ch == ',' and depth == 0:
            out.append(cur.strip()); cur = ''; continue
        depth += ch == '('; depth -= ch == ')'
        cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def param_name(p):
    p = p.split('[')[0].strip()
    return re.findall(r'(\w+)\s*$', p)[0]


def body_for(iface, ret, name, params):
    lines = []
    for p in param_list(params):
        n = param_name(p)
        sal = ' '.join(re.findall(r'\b_[A-Z]\w*', p))
        decl = re.sub(r'\b_[A-Z]\w*_(\([^()]*(\([^()]*\))*[^()]*\))?', '', p)
        count = re.search(r'_Out_writes\w*\(\s*(\w+)\s*\)', p)
        if re.search(r'\*\s*\*\s*\w+\s*$', decl) and 'const' not in decl.split('*')[0] and count:
            lines.append('if (%s) for (UINT i = 0; i < %s; ++i) %s[i] = nullptr;' % (n, count.group(1), n))
        elif re.search(r'\*\s*\*\s*\w+\s*$', decl) and 'const' not in decl.split('*')[0] and ('Out' in sal or 'out' in sal):
            lines.append('if (%s) *%s = nullptr;' % (n, n))
        elif re.search(r'\bvoid\s*\*\s*\w+\s*$', decl) and re.search(r'_Out_writes_bytes\w*\(\s*(\w+)\s*\)', p):
            size = re.search(r'_Out_writes_bytes\w*\(\s*(\w+)\s*\)', p).group(1)
            lines.append('if (%s) memset(%s, 0, %s);' % (n, n, size))
        elif 'Get' in name and 'Inout' in sal and re.search(r'\bUINT\s*\*\s*pNum\w*\s*$', decl):
            lines.append('if (%s) *%s = 0;' % (n, n))
        elif count and re.search(r'^\s*(?!const\b)(?!void\b)(\w[\w\s]*?)\s*\*\s*\w+\s*$', decl):
            lines.append('if (%s) memset(%s, 0, sizeof(*%s) * %s);' % (n, n, n, count.group(1)))
        elif re.search(r'^\s*(?!const\b)(?!void\b)(\w[\w\s]*?)\s*\*\s*\w+\s*$', decl) and 'Out' in sal and 'Inout' not in sal:
            lines.append('if (%s) memset(%s, 0, sizeof(*%s));' % (n, n, n))
    if name == 'GetDevice' and 'ID3D11Device' in params:
        n = param_name(param_list(params)[0])
        lines = ['nulld3d_get_device(%s);' % n]
    if name == 'GetPrivateData':
        lines.append('if (pDataSize) *pDataSize = 0;')
        lines.append('return DXGI_ERROR_NOT_FOUND;')
    elif ret == 'HRESULT' and (name == 'GetParent' or (name == 'GetDevice' and 'REFIID' in params)):
        lines.append('return E_NOINTERFACE;')
    elif ret == 'HRESULT':
        lines.append('return S_OK;')
    elif ret != 'void':
        lines.append('return {};')
    return ' '.join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--sdk', default='/opt/xwin/sdk/include')
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument('--out', default=os.path.join(here, '..', '..', 'src', 'Layers', 'xrRenderDX10', 'NullD3D',
                                                  'null_d3d11_stubs.h'))
    a = ap.parse_args()
    decls = parse(a.sdk)
    o = ['// Generated by tools/null_render/gen_null_d3d11.py from the Windows SDK headers. Do not edit.',
         '// Do-nothing implementations of the D3D11/DXGI interfaces the null renderer (-null_render) fakes;',
         '// null_d3d11.cpp derives from them.', '#pragma once', '',
         'void nulld3d_get_device(ID3D11Device** out);', '']
    for iface in INTERFACES:
        chain, cur = [], iface
        while cur != 'IUnknown':
            if cur not in decls:
                sys.exit('interface %s not found' % cur)
            chain.append(cur); cur = decls[cur][0]
        seen = set()
        o.append('class NullBase_%s : public %s' % (iface, iface))
        o.append('{')
        o.append('public:')
        o.append('\tvolatile LONG m_ref = 1;')
        o.append('\tvirtual ~NullBase_%s() {}' % iface)
        qi = ' || '.join('riid == __uuidof(%s)' % c for c in ['IUnknown'] + chain[::-1])
        o.append('\tHRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override')
        o.append('\t{ if (%s) { *ppv = static_cast<%s*>(this); AddRef(); return S_OK; } *ppv = nullptr; return E_NOINTERFACE; }' % (qi, iface))
        o.append('\tULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }')
        o.append('\tULONG STDMETHODCALLTYPE Release() override { const LONG r = InterlockedDecrement(&m_ref); if (!r) delete this; return (ULONG)r; }')
        for c in chain[::-1]:
            for ret, name, params in decls[c][1]:
                key = (name, params)
                if key in seen:
                    continue
                seen.add(key)
                o.append('\t%s STDMETHODCALLTYPE %s(%s) override { %s }' % (ret, name, params, body_for(iface, ret, name, params)))
        o.append('};')
        o.append('')
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, 'w', newline='\n') as f:
        f.write('\n'.join(o) + '\n')
    print('wrote', a.out, len(INTERFACES), 'interfaces')


main()
