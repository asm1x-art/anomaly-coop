#!/usr/bin/env python3
"""Generate build.ninja for the engine from src/engine-vs2022.sln, for clang-cl + lld-link on Linux.

The .sln/.vcxproj files stay the source of truth: projects, configurations, sources, defines,
include dirs, libraries, per-file settings and project references are read from them with a small
MSBuild evaluator (properties, imports, conditions, item definitions, items).

Usage (from the repo root):
    python3 tools/linux-build/gen_ninja.py [--config DX11] [--out _build/linux]
    ninja -C _build/linux            # everything: AnomalyDX11.exe
    ninja -C _build/linux xrGame     # one project (its static lib)

Toolchain: LLVM (clang-cl, lld-link, llvm-lib, llvm-rc) and the MSVC CRT + Windows SDK splatted
by xwin into /opt/xwin. The legacy DirectX SDK comes from the repo (sdk/include/dxsdk,
sdk/libraries/x64). The repo must sit on a case-insensitive file system (see CLAUDE.md).
"""
import argparse
import os
import re
import shlex
import sys
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
SRC = os.path.join(ROOT, "src")

# --------------------------------------------------------------------------------------------
# Small MSBuild evaluator
# --------------------------------------------------------------------------------------------

def strip_ns(tag):
    return tag.split("}", 1)[1] if "}" in tag else tag


def winpath(p):
    """MSBuild values use backslashes; turn them into a POSIX path."""
    return p.replace("\\", "/")


def norm(base, p):
    p = winpath(p.strip())
    if not p:
        return p
    if not os.path.isabs(p):
        p = os.path.join(base, p)
    return os.path.normpath(p)


class CondError(Exception):
    pass


def eval_condition(cond, expand):
    """Evaluate an MSBuild condition. expand() substitutes $(Prop) in quoted strings."""
    toks = re.findall(r"'[^']*'|==|!=|<=|>=|<|>|\(|\)|!|,|[A-Za-z_][A-Za-z0-9_.:]*|\$\([^)]*\)|\S", cond)
    pos = [0]

    def peek():
        return toks[pos[0]] if pos[0] < len(toks) else None

    def take():
        t = toks[pos[0]]
        pos[0] += 1
        return t

    def value(t):
        if t.startswith("'"):
            return expand(t[1:-1])
        if t.startswith("$("):
            return expand(t)
        return t

    def primary():
        t = peek()
        if t == "(":
            take()
            v = or_expr()
            if take() != ")":
                raise CondError(cond)
            return v
        if t == "!":
            take()
            return not primary()
        if t and t.lower() in ("exists", "hastrailingslash"):
            fn = take().lower()
            take()  # (
            arg = value(take())
            take()  # )
            if fn == "exists":
                return arg.strip() != "" and os.path.exists(winpath(arg.strip()))
            return arg.endswith(("\\", "/"))
        left = value(take())
        op = peek()
        if op in ("==", "!=", "<", ">", "<=", ">="):
            take()
            right = value(take())
            if op == "==":
                return left.lower() == right.lower()
            if op == "!=":
                return left.lower() != right.lower()
            try:
                a, b = float(left), float(right)
            except ValueError:
                return False
            return {"<": a < b, ">": a > b, "<=": a <= b, ">=": a >= b}[op]
        return left.lower() == "true"

    def and_expr():
        v = primary()
        while peek() and peek().lower() == "and":
            take()
            r = primary()
            v = v and r
        return v

    def or_expr():
        v = and_expr()
        while peek() and peek().lower() == "or":
            take()
            r = and_expr()
            v = v or r
        return v

    return or_expr()


# Default metadata as set by Microsoft.Cpp.Default.props / Microsoft.Cl.Common.props for a
# release (UseDebugLibraries=false) v143 configuration.
DEFAULT_ITEMDEFS = {
    "clcompile": {
        "PrecompiledHeader": "NotUsing",
        "PrecompiledHeaderFile": "stdafx.h",
        "ExceptionHandling": "Sync",
        "RuntimeLibrary": "MultiThreadedDLL",
        "Optimization": "MaxSpeed",
        "TreatWChar_tAsBuiltInType": "true",
        "LanguageStandard": "Default",
        "LanguageStandard_C": "Default",
        "ConformanceMode": "false",
        "BufferSecurityCheck": "true",
        "FloatingPointModel": "Precise",
        "CompileAs": "Default",
        "AdditionalIncludeDirectories": "",
        "PreprocessorDefinitions": "",
        "UndefinePreprocessorDefinitions": "",
        "ForcedIncludeFiles": "",
        "AdditionalOptions": "",
        "DisableSpecificWarnings": "",
        "ExcludedFromBuild": "false",
    },
    "link": {
        "AdditionalDependencies": "kernel32.lib;user32.lib;gdi32.lib;winspool.lib;comdlg32.lib;advapi32.lib;"
                                  "shell32.lib;ole32.lib;oleaut32.lib;uuid.lib;odbc32.lib;odbccp32.lib",
        "AdditionalLibraryDirectories": "",
        "AdditionalOptions": "",
        "IgnoreSpecificDefaultLibraries": "",
        "DelayLoadDLLs": "",
    },
    "lib": {
        "AdditionalDependencies": "",
        "AdditionalLibraryDirectories": "",
        "AdditionalOptions": "",
    },
    "resourcecompile": {
        "PreprocessorDefinitions": "",
        "AdditionalIncludeDirectories": "",
    },
    "projectreference": {},
}


class Project:
    def __init__(self, path, config, platform, sln_dir, sln_name):
        self.path = os.path.abspath(path)
        self.dir = os.path.dirname(self.path)
        self.config = config
        self.platform = platform
        stem = os.path.splitext(os.path.basename(self.path))[0]
        self.props = {}
        self.env = {k.lower(): v for k, v in os.environ.items() if k.upper().startswith("XRAY_")}
        for k, v in {
            "Configuration": config,
            "Platform": platform,
            "SolutionDir": sln_dir.replace("/", "\\") + "\\",
            "SolutionName": sln_name,
            "ProjectDir": self.dir.replace("/", "\\") + "\\",
            "MSBuildProjectDirectory": self.dir.replace("/", "\\"),
            "MSBuildProjectName": stem,
            "ProjectName": stem,
            "ProjectFileName": os.path.basename(self.path),
            "VCTargetsPath": "",
            "UserRootDir": "",
            "IncludePath": "",
            "LibraryPath": "",
            "ConfigurationType": "Application",
        }.items():
            self.props[k.lower()] = v
        self.tree = ET.parse(self.path).getroot()
        self._eval_properties(self.tree, self.dir)
        # defaults filled in after the project set its own values
        p = self.props
        p.setdefault("targetname", p["projectname"])
        p.setdefault("outdir", p["solutiondir"] + platform + "\\" + config + "\\")
        p.setdefault("intdir", platform + "\\" + config + "\\")
        self.itemdefs = {k: dict(v) for k, v in DEFAULT_ITEMDEFS.items()}
        self.items = []  # (type, include, metadata)
        self._eval_items(self.tree, self.dir)

    # ---- expansion
    def expand(self, s, meta=None, metaname=None):
        def prop(m):
            name = m.group(1).strip()
            if name.startswith("["):
                return ""  # property functions are not used by these projects
            return self.props.get(name.lower(), self.env.get(name.lower(), ""))

        s = re.sub(r"\$\(([^()]*)\)", prop, s)
        if meta is not None:
            s = re.sub(r"%\(([^)]*)\)", lambda m: meta.get(m.group(1), ""), s)
        return s

    def cond_ok(self, el):
        c = el.get("Condition")
        if not c:
            return True
        return eval_condition(c, self.expand)

    # ---- pass 1: properties and imports
    def _eval_properties(self, root, base):
        for el in root:
            tag = strip_ns(el.tag)
            if not self.cond_ok(el):
                continue
            if tag == "PropertyGroup":
                for p in el:
                    if not isinstance(p.tag, str) or not self.cond_ok(p):
                        continue
                    self.props[strip_ns(p.tag).lower()] = self.expand((p.text or "").strip())
            elif tag == "Import":
                f = self._import_path(el, base)
                if f:
                    self._eval_properties(ET.parse(f).getroot(), os.path.dirname(f))
            elif tag == "ImportGroup":
                for imp in el:
                    if strip_ns(imp.tag) == "Import" and self.cond_ok(imp):
                        f = self._import_path(imp, base)
                        if f:
                            self._eval_properties(ET.parse(f).getroot(), os.path.dirname(f))

    def _import_path(self, el, base):
        raw = self.expand(el.get("Project"))
        if not raw or raw.lower().startswith(("microsoft.", "\\microsoft.")):
            return None  # Visual Studio's own props/targets
        f = norm(base, raw)
        return f if os.path.isfile(f) else None

    # ---- pass 2 + 3: item definitions and items
    def _eval_items(self, root, base):
        imports = []
        self._collect(root, base, imports)
        for kind, el, b in imports:
            if kind == "def":
                for d in el:
                    if not isinstance(d.tag, str) or not self.cond_ok(d):
                        continue
                    t = strip_ns(d.tag).lower()
                    defs = self.itemdefs.setdefault(t, {})
                    for m in d:
                        if not isinstance(m.tag, str) or not self.cond_ok(m):
                            continue
                        name = strip_ns(m.tag)
                        defs[name] = self.expand((m.text or "").strip(), defs)
        for kind, el, b in imports:
            if kind != "items":
                continue
            for it in el:
                if not isinstance(it.tag, str) or not self.cond_ok(it):
                    continue
                t = strip_ns(it.tag)
                inc = it.get("Include")
                if inc is None:
                    continue
                for one in self.expand(inc).split(";"):
                    one = one.strip()
                    if not one:
                        continue
                    meta = dict(self.itemdefs.get(t.lower(), {}))
                    for m in it:
                        if not isinstance(m.tag, str) or not self.cond_ok(m):
                            continue
                        name = strip_ns(m.tag)
                        meta[name] = self.expand((m.text or "").strip(), meta)
                    self.items.append((t, norm(b, one), meta))

    def _collect(self, root, base, out):
        for el in root:
            tag = strip_ns(el.tag)
            if not self.cond_ok(el):
                continue
            if tag == "ItemDefinitionGroup":
                out.append(("def", el, base))
            elif tag == "ItemGroup":
                out.append(("items", el, base))
            elif tag in ("Import", "ImportGroup"):
                imps = [el] if tag == "Import" else [i for i in el if strip_ns(i.tag) == "Import" and self.cond_ok(i)]
                for imp in imps:
                    f = self._import_path(imp, base)
                    if f:
                        self._collect(ET.parse(f).getroot(), os.path.dirname(f), out)

    # ---- helpers
    def prop(self, name, default=""):
        return self.props.get(name.lower(), default)

    def items_of(self, t):
        return [(inc, meta) for (tt, inc, meta) in self.items if tt.lower() == t.lower()]


def parse_sln(sln, sln_config):
    text = open(sln, encoding="utf-8-sig").read()
    projects = {}
    deps = {}  # ProjectDependencies: build order only (MSVC links such libs by name, #pragma comment)
    for m in re.finditer(r'^Project\("\{[^}]+\}"\) = "([^"]+)", "([^"]+)", "(\{[^}]+\})"(.*?)^EndProject', text, re.M | re.S):
        name, rel, guid, body = m.groups()
        if rel.endswith(".vcxproj"):
            projects[guid.upper()] = (name, norm(os.path.dirname(sln), rel))
            deps[guid.upper()] = [g.upper() for g in re.findall(r"^\s*(\{[^}]+\}) = \{", body, re.M)]
    cfg = {}
    for m in re.finditer(r"^\s*(\{[^}]+\})\.%s\.(ActiveCfg|Build\.0) = ([^|\r\n]+)\|(\S+)" % re.escape(sln_config), text, re.M):
        guid, kind, c, p = m.groups()
        e = cfg.setdefault(guid.upper(), {"build": False})
        e["config"], e["platform"] = c.strip(), p.strip()
        if kind == "Build.0":
            e["build"] = True
    return projects, cfg, deps


# --------------------------------------------------------------------------------------------
# Flags
# --------------------------------------------------------------------------------------------

def split_list(v):
    return [x.strip() for x in v.split(";") if x.strip() and not x.strip().startswith("%(")]


def bool_meta(meta, name, default=False):
    v = meta.get(name, "").strip().lower()
    if v == "":
        return default
    return v == "true"


# clang errors that MSVC only warns about (or accepts): demoted, so the code builds unchanged.
CLANG_COMPAT = [
    # typo correction "fixes" MSVC-style unqualified use of dependent-base types (const_reference
    # in xr_vector) into std::is_reference and fails; without it -fms-compatibility resolves them
    "/clang:-fno-spell-checking",
    # the engine checks `this` against null (Shader/ShaderElement::equal, DetailManager, operator_abstract,
    # GameObject...); clang drops those checks as always false unless null checks are kept, MSVC keeps them
    "/clang:-fno-delete-null-pointer-checks",
    "-Wno-error",
    "-Wno-c++11-narrowing",
    "-Wno-register",
    "-Wno-invalid-offsetof",
    "-Wno-reserved-user-defined-literal",
    "-Wno-microsoft-template",
    "-Wno-microsoft-template-shadow",
    "-Wno-microsoft-include",
    "-Wno-microsoft-cast",
    "-Wno-microsoft-goto",
    "-Wno-microsoft-exception-spec",
    "-Wno-dynamic-exception-spec",
    "-Wno-incompatible-ms-struct",
    "-Wno-int-conversion",
    "-Wno-incompatible-pointer-types",
    "-Wno-implicit-function-declaration",
    "-Wno-implicit-int",
    "-Wno-return-type",
    "-Wno-enum-constexpr-conversion",
    "-Wno-missing-template-arg-list-after-template-kw",
    # MSVC pastes `a ## [` / `"x" ## "y"` into two plain tokens; clang errors by default
    "-Wno-invalid-token-paste",
    # &temporary: MSVC extension, the temporary lives to the end of the full expression
    "-Wno-address-of-temporary",
]


def cl_flags(p, meta, opts):
    f = []
    for d in split_list(meta.get("AdditionalIncludeDirectories", "")):
        f.append("/I" + norm(p.dir, d))
    for d in split_list(p.prop("IncludePath")):
        f.append("/I" + norm(p.dir, d))
    # Windows resolves `..` in an include path lexically, so "../../script_game_object.h" is found
    # through an /I dir that does not exist (xrGame/OpenAutomate/inc). POSIX needs the dir: create
    # missing ones inside the repo (empty, git does not see them).
    for x in f:
        d = x[2:]
        if d.startswith(ROOT + os.sep) and not os.path.exists(d):
            os.makedirs(d, exist_ok=True)
    undef = set(split_list(meta.get("UndefinePreprocessorDefinitions", "")))
    for d in split_list(meta.get("PreprocessorDefinitions", "")):
        if d.split("=")[0] in undef:
            continue
        f.append("/D" + d)
    for u in sorted(undef):
        f.append("/U" + u)
    cs = p.prop("CharacterSet")
    if cs == "Unicode":
        f += ["/D_UNICODE", "/DUNICODE"]
    elif cs == "MultiByte":
        f += ["/D_MBCS"]
    for fi in split_list(meta.get("ForcedIncludeFiles", "")):
        f.append("/FI" + (norm(p.dir, fi) if ("/" in fi or "\\" in fi) else fi))

    eh = meta.get("ExceptionHandling", "Sync").strip()
    if eh == "":  # an empty <ExceptionHandling /> in a configuration means no /EH flag, as false
        eh = "false"
    # ExceptionHandling=false: MSVC still compiles try/throw (warning C4530) and leaves _CPPUNWIND
    # undefined (xrCore.h insists on that in release). clang refuses try/throw with exceptions off,
    # so such projects get /EHsc with _CPPUNWIND undefined again (destructors also run on unwind).
    if eh == "false":
        f += ["/EHsc", "/U_CPPUNWIND"]
    else:
        f.append({"Sync": "/EHsc", "SyncCThrow": "/EHs", "Async": "/EHa"}.get(eh, "/EHsc"))
    rt = meta.get("RuntimeLibrary", "MultiThreadedDLL")
    f.append({"MultiThreaded": "/MT", "MultiThreadedDLL": "/MD", "MultiThreadedDebug": "/MTd",
              "MultiThreadedDebugDLL": "/MDd"}.get(rt, "/MD"))
    if opts.optimize == "none":
        f.append("/Od")
    else:
        f.append({"Disabled": "/Od", "MinSpace": "/O1", "MaxSpeed": "/O2", "Full": "/Ox"}.get(meta.get("Optimization"), "/O2"))
        if bool_meta(meta, "IntrinsicFunctions"):
            f.append("/Oi")
        if bool_meta(meta, "OmitFramePointers"):
            f.append("/Oy")
    if bool_meta(meta, "StringPooling"):
        f.append("/GF")
    if bool_meta(meta, "FunctionLevelLinking"):
        f.append("/Gy")
    if not bool_meta(meta, "BufferSecurityCheck", True):
        f.append("/GS-")
    if not bool_meta(meta, "TreatWChar_tAsBuiltInType", True):
        f.append("/Zc:wchar_t-")
    # MSVC's default is permissive (C++ operator names like `or` are plain identifiers)
    f.append("/permissive-" if bool_meta(meta, "ConformanceMode") else "/permissive")
    f.append({"Precise": "/fp:precise", "Fast": "/fp:fast", "Strict": "/fp:strict"}.get(meta.get("FloatingPointModel"), "/fp:precise"))
    isa = meta.get("EnableEnhancedInstructionSet", "")
    if isa in ("AdvancedVectorExtensions", "AdvancedVectorExtensions2", "AdvancedVectorExtensions512"):
        f.append({"AdvancedVectorExtensions": "/arch:AVX", "AdvancedVectorExtensions2": "/arch:AVX2",
                  "AdvancedVectorExtensions512": "/arch:AVX512"}[isa])
    if bool_meta(meta, "OpenMPSupport"):
        f.append("/openmp")
    if opts.lto and bool_meta(meta, "WholeProgramOptimization", p.prop("WholeProgramOptimization") == "true"):
        f.append("-flto=thin")
    if opts.pdb:
        f.append("/Z7")
    for w in split_list(meta.get("DisableSpecificWarnings", "")):
        f.append("/wd" + w)
    # pass through AdditionalOptions that clang-cl understands
    for o in shlex.split(meta.get("AdditionalOptions", "").replace("\\", "/")):
        if o.startswith("%("):
            continue
        if o in ("/Ob3",):
            o = "/Ob2"
        if o.lower().startswith(("/mp", "/bigobj", "/zc:__cplusplus", "/d2", "/qpar", "/cgthreads", "/fs")):
            continue
        f.append(o)
    return f


def lang_flags(meta, is_c):
    if is_c:
        s = meta.get("LanguageStandard_C", "Default")
        return ["/TC"] + ({"stdc11": ["/std:c11"], "stdc17": ["/std:c17"]}.get(s, []))
    s = meta.get("LanguageStandard", "Default")
    return ["/TP", {"stdcpp14": "/std:c++14", "stdcpp17": "/std:c++17", "stdcpp20": "/std:c++20",
                    "stdcpplatest": "/std:c++latest"}.get(s, "/std:c++14")]


def resolve_include(src, hdr, incdirs):
    """Where `#include "...<hdr>"` (the first include naming hdr) in src resolves: own dir, then /I."""
    name = hdr
    try:
        with open(src, encoding="latin-1") as fh:
            for line in fh:
                m = re.match(r'\s*#\s*include\s*"([^"]+)"', line)
                if m and os.path.basename(winpath(m.group(1))).lower() == os.path.basename(hdr).lower():
                    name = winpath(m.group(1))
                    break
    except OSError:
        pass
    for d in [os.path.dirname(src)] + incdirs:
        c = os.path.join(d, name)
        if os.path.isfile(c):
            return c
    return None


def ninja_escape(s):
    return s.replace("$", "$$").replace(" ", "$ ").replace(":", "$:")


def q(s):
    return shlex.quote(s)


def rsp(paths):
    """Response file content for llvm-lib/lld-link: double-quoted, ninja-escaped."""
    return " ".join('"%s"' % x for x in paths).replace("$", "$$")


# --------------------------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sln", default=os.path.join(SRC, "engine-vs2022.sln"))
    ap.add_argument("--config", default="DX11", help="solution configuration (CI builds DX11, DX10, ... DX11-AVX)")
    ap.add_argument("--platform", default="x64")
    ap.add_argument("--out", default=os.path.join(ROOT, "_build", "linux"))
    ap.add_argument("--xwin", default="/opt/xwin")
    ap.add_argument("--llvm", default="", help="LLVM bin dir (default: newest /usr/lib/llvm-*/bin)")
    ap.add_argument("--no-pch", action="store_true", help="compile without precompiled headers")
    ap.add_argument("--pch-shadow", action="store_true",
                    help="a /Yu source whose stdafx.h is another project's header gets the creator's PCH, as with MSVC "
                         "(the level compilers need it; the engine builds such files without PCH)")
    ap.add_argument("--lto", action="store_true", help="honour WholeProgramOptimization with ThinLTO (slow link)")
    ap.add_argument("--pdb", action="store_true", help="emit debug info and a PDB")
    ap.add_argument("--optimize", choices=["project", "none"], default="project",
                    help="'none' compiles with /Od for quick compile checks")
    ap.add_argument("--warnings", action="store_true", help="show compiler warnings (default: /w)")
    ap.add_argument("--only-warning", action="append", default=[], metavar="NAME",
                    help="show just this clang warning, e.g. implicit-int-conversion (repeatable)")
    opts = ap.parse_args()

    out = os.path.abspath(opts.out)
    os.makedirs(os.path.join(out, "lib"), exist_ok=True)  # /libpath dirs are kept only if they exist
    sln = os.path.abspath(opts.sln)
    sln_dir = os.path.dirname(sln)
    sln_name = os.path.splitext(os.path.basename(sln))[0]
    projects, cfg, sln_deps = parse_sln(sln, opts.config + "|" + opts.platform)

    loaded = {}
    by_path = {}
    for guid, (name, path) in projects.items():
        c = cfg.get(guid)
        if not c or not c["build"]:
            continue
        p = Project(path, c["config"], c["platform"], sln_dir, sln_name)
        p.guid, p.slnname = guid, name
        loaded[guid] = p
        by_path[os.path.normcase(p.path)] = p

    def refs(p):
        r = []
        for inc, meta in p.items_of("ProjectReference"):
            g = (meta.get("Project") or "").upper()
            q_ = loaded.get(g) or by_path.get(os.path.normcase(inc))
            if q_:
                r.append(q_)
        return r

    xw = opts.xwin
    sys_inc = [f"{xw}/crt/include", f"{xw}/sdk/include/ucrt", f"{xw}/sdk/include/um",
               f"{xw}/sdk/include/shared", f"{xw}/sdk/include/winrt"]
    sys_lib = [f"{xw}/crt/lib/x86_64", f"{xw}/sdk/lib/um/x86_64", f"{xw}/sdk/lib/ucrt/x86_64"]
    shim = os.path.join(HERE, "shim")
    gen = os.path.join(out, "gen")

    llvm = opts.llvm
    if not llvm:
        import glob
        cands = sorted(glob.glob("/usr/lib/llvm-*/bin/clang-cl"), key=lambda x: int(re.search(r"llvm-(\d+)", x).group(1)))
        if not cands:
            sys.exit("no clang-cl found: install LLVM from apt.llvm.org or pass --llvm")
        llvm = os.path.dirname(cands[-1])
    base_cflags = ["--target=x86_64-pc-windows-msvc", "-fms-compatibility-version=19.44", "/nologo",
                   "-fms-compatibility", "-fms-extensions"]
    base_cflags += ["/imsvc" + d for d in sys_inc]
    # headers older MSVC had and xwin's does not (typeinfo.h): searched after the real system headers
    base_cflags.append("/imsvc" + os.path.join(HERE, "shim", "include"))
    base_cflags += CLANG_COMPAT
    if opts.only_warning:
        base_cflags.append("-Wno-everything")
        base_cflags += ["-W" + w for w in opts.only_warning]
    elif not opts.warnings:
        base_cflags.append("/w")

    n = []
    n.append("# generated by tools/linux-build/gen_ninja.py -- do not edit\n")
    n.append(f"ninja_required_version = 1.10\n")
    n.append(f"cc = {llvm}/clang-cl\nlib = {llvm}/llvm-lib\nlink = {llvm}/lld-link\nrc = {llvm}/llvm-rc\n")
    n.append("cbase = " + " ".join(q(x) for x in base_cflags) + "\n\n")
    n.append("rule cc\n  command = $cc $cbase $flags /showIncludes /c $in /Fo$out\n  deps = msvc\n  description = CC $out\n\n")
    n.append("rule pch\n  command = $cc $cbase $flags /showIncludes /c $in /Fo$obj\n  deps = msvc\n  description = PCH $out\n\n")
    n.append("rule ar\n  command = rm -f $out && $lib /nologo /out:$out @$out.rsp\n  rspfile = $out.rsp\n  rspfile_content = $rsp\n  description = LIB $out\n\n")
    n.append("rule link\n  command = $link /nologo $ldflags /out:$out @$out.rsp\n  rspfile = $out.rsp\n  rspfile_content = $rsp\n  description = LINK $out\n\n")
    n.append("rule copy\n  command = cp $in $out\n  description = COPY $out\n\n")
    n.append("rule rc\n  command = $rc /nologo $rcflags /FO $out $in\n  description = RC $out\n\n")
    n.append("rule luajit_gen\n  command = bash " + q(os.path.join(HERE, "luajit_gen.sh")) + " $srcdir $gendir\n  description = LuaJIT buildvm\n  restat = 1\n\n")
    n.append(f"rule regen\n  command = python3 {q(os.path.abspath(__file__))} " + " ".join(q(a) for a in sys.argv[1:]) + "\n  generator = 1\n  description = regenerate build.ninja\n\n")

    vcxprojs = [p.path for p in loaded.values()]
    n.append("build build.ninja: regen " + " ".join(ninja_escape(x) for x in [os.path.abspath(__file__), sln] + vcxprojs
                                                  + [os.path.join(SRC, "Common.props")]) + "\n\n")

    lib_outputs = {}
    lib_extra = {}  # project -> extra .lib inputs for the final link
    phony_all = []
    exe_projects = []

    for p in sorted(loaded.values(), key=lambda x: x.slnname.lower()):
        ctype = p.prop("ConfigurationType")
        pname = p.slnname
        objdir = os.path.join(out, "obj", pname)
        objs = []
        gen_deps = []
        extra_inc = []

        is_luajit = os.path.basename(p.path).lower() == "luajit.vcxproj"
        if is_luajit:
            lgen = os.path.join(gen, "luajit")
            lj_out = [os.path.join(lgen, x) for x in ("lj_vm.obj", "lj_bcdef.h", "lj_ffdef.h", "lj_libdef.h",
                                                      "lj_recdef.h", "lj_folddef.h")]
            ins = [os.path.join(p.dir, x) for x in ("vm_x86.dasc", "host/buildvm.c", "host/minilua.c",
                                                    "lj_opt_fold.c", "lib_base.c", "lib_ffi.c")]
            n.append(f"build {' '.join(ninja_escape(x) for x in lj_out)}: luajit_gen {' '.join(ninja_escape(x) for x in ins)}\n"
                     f"  srcdir = {q(p.dir)}\n  gendir = {q(lgen)}\n\n")
            gen_deps = lj_out
            extra_inc = ["/I" + lgen]

        pch_creators = {}
        sources = []
        for inc, meta in p.items_of("ClCompile"):
            if bool_meta(meta, "ExcludedFromBuild"):
                continue
            sources.append((inc, meta))
            if not opts.no_pch and meta.get("PrecompiledHeader") == "Create":
                pch_creators[meta.get("PrecompiledHeaderFile", "stdafx.h").lower()] = (inc, meta)

        pch_files = {}
        for hdr, (inc, meta) in pch_creators.items():
            rel = os.path.relpath(inc, p.dir).replace("../", "__/")
            pchf = os.path.join(objdir, os.path.splitext(rel)[0] + ".pch")
            obj = os.path.join(objdir, os.path.splitext(rel)[0] + ".obj")
            is_c = inc.lower().endswith(".c") or meta.get("CompileAs") == "CompileAsC"
            fl = cl_flags(p, meta, opts) + extra_inc + lang_flags(meta, is_c)
            fl += [f"/Yc{meta.get('PrecompiledHeaderFile', 'stdafx.h')}", f"/Fp{pchf}"]
            n.append(f"build {ninja_escape(pchf)} {ninja_escape(obj)}: pch {ninja_escape(inc)}"
                     + (" | " + " ".join(ninja_escape(x) for x in gen_deps) if gen_deps else "") + "\n"
                     f"  flags = {' '.join(q(x) for x in fl)}\n  obj = {q(obj)}\n\n")
            pch_files[hdr] = (pchf, is_c)
            objs.append(obj)

        for inc, meta in sources:
            if not opts.no_pch and meta.get("PrecompiledHeader") == "Create":
                continue
            rel = os.path.relpath(inc, p.dir).replace("../", "__/")
            obj = os.path.join(objdir, os.path.splitext(rel)[0] + ".obj")
            is_c = inc.lower().endswith(".c") or meta.get("CompileAs") == "CompileAsC"
            if meta.get("CompileAs") == "CompileAsCpp":
                is_c = False
            fl = cl_flags(p, meta, opts) + extra_inc + lang_flags(meta, is_c)
            implicit = list(gen_deps)
            if not opts.no_pch and meta.get("PrecompiledHeader") == "Use":
                hdr = meta.get("PrecompiledHeaderFile", "stdafx.h")
                pf = pch_files.get(hdr.lower())
                if pf and pf[1] == is_c:
                    # MSVC /Yu skips the source up to the include of <hdr> whatever file that
                    # resolves to; clang resolves it first. Files whose include does not reach the
                    # creator's header (xrPhysics/tri-colliderknoopc/...: with the PCH clang hangs
                    # for minutes there) get no PCH and find the creator's header through /I.
                    cinc, cmeta = pch_creators[hdr.lower()]
                    want = resolve_include(cinc, hdr, [x[2:] for x in cl_flags(p, cmeta, opts) if x.startswith("/I")])
                    got = resolve_include(inc, hdr, [x[2:] for x in fl if x.startswith("/I")])
                    src = inc
                    if opts.pch_shadow and got and want and not os.path.samefile(got, want):
                        # the include finds another project's header of that name next to the source
                        # (xrLC compiles ../../xrEngine/xrLoadSurface.cpp, whose "stdafx.h" is xrEngine's):
                        # compile a copy from outside that directory, so it reaches the creator's
                        # header through /I as MSVC's PCH did, and the source's own dir comes after it
                        src = os.path.join(gen, "pch_shadow", pname, rel)
                        n.append(f"build {ninja_escape(src)}: copy {ninja_escape(inc)}\n")
                        fl = ["/I" + os.path.dirname(want)] + fl + ["/I" + os.path.dirname(inc)]
                        got = want
                    if got and want and os.path.samefile(got, want):
                        fl += [f"/Yu{hdr}", f"/Fp{pf[0]}"]
                        implicit.append(pf[0])
                    elif not got:
                        fl.append("/I" + os.path.dirname(want or cinc))
                    inc = src
            n.append(f"build {ninja_escape(obj)}: cc {ninja_escape(inc)}"
                     + (" | " + " ".join(ninja_escape(x) for x in implicit) if implicit else "") + "\n"
                     f"  flags = {' '.join(q(x) for x in fl)}\n")
            objs.append(obj)
        n.append("\n")

        res = []
        if ctype in ("Application", "DynamicLibrary"):
            for inc, meta in p.items_of("ResourceCompile"):
                if bool_meta(meta, "ExcludedFromBuild"):
                    continue
                r = os.path.join(objdir, os.path.splitext(os.path.basename(inc))[0] + ".res")
                rf = ["/I" + norm(p.dir, d) for d in split_list(meta.get("AdditionalIncludeDirectories", ""))]
                rf += ["/I" + p.dir, "/I" + shim] + ["/I" + d for d in sys_inc]
                rf += ["/D" + d for d in split_list(meta.get("PreprocessorDefinitions", ""))]
                n.append(f"build {ninja_escape(r)}: rc {ninja_escape(inc)}\n  rcflags = {' '.join(q(x) for x in rf)}\n\n")
                res.append(r)

        if ctype == "StaticLibrary":
            libmeta = p.itemdefs.get("lib", {})
            extra_objs, extra_libs = [], []
            for d in split_list(libmeta.get("AdditionalDependencies", "")):
                if d.lower().endswith(".obj"):
                    if is_luajit and os.path.basename(d).lower() == "lj_vm.obj":
                        extra_objs.append(os.path.join(gen, "luajit", "lj_vm.obj"))
                    else:
                        extra_objs.append(norm(p.dir, d))
                else:
                    extra_libs.append(d)
            for inc, meta in p.items_of("Library"):
                extra_libs.append(inc)
            target = os.path.join(out, "lib", p.prop("TargetName") + ".lib")
            n.append(f"build {ninja_escape(target)}: ar {' '.join(ninja_escape(x) for x in objs + extra_objs)}\n"
                     f"  rsp = {rsp(objs + extra_objs)}\n")
            n.append(f"build {pname}: phony {ninja_escape(target)}\n\n")
            lib_outputs[p.guid] = target
            lib_extra[p.guid] = (extra_libs, [norm(p.dir, d) for d in split_list(libmeta.get("AdditionalLibraryDirectories", ""))])
            phony_all.append(pname)
        else:
            exe_projects.append((p, objs, res))

    # a DLL's import library (MSBuild: $(OutDir)$(TargetName).lib) is what projects referencing it link
    for p, _, _ in exe_projects:
        if p.prop("ConfigurationType") == "DynamicLibrary":
            lib_outputs[p.guid] = os.path.join(out, "lib", p.prop("TargetName") + ".lib")

    for p, objs, res in exe_projects:
        pname = p.slnname
        ctype = p.prop("ConfigurationType")
        link = p.itemdefs.get("link", {})
        # every static library reachable through project references; a referenced DLL gives its import
        # library and ends the walk there (its own libraries are linked into the DLL)
        seen, order, stack = set(), [], list(refs(p))
        while stack:
            r = stack.pop(0)
            if r.guid in seen:
                continue
            seen.add(r.guid)
            order.append(r)
            if r.prop("ConfigurationType") != "DynamicLibrary":
                stack.extend(refs(r))
        libs = [lib_outputs[r.guid] for r in order if r.guid in lib_outputs]
        # libraries the .sln only orders before this project (linked by name through #pragma comment
        # or AdditionalDependencies): implicit inputs, so a clean build has them before the link
        seen, stack, after = set(), list(sln_deps.get(p.guid, [])), []
        for r in order:
            stack.extend(sln_deps.get(r.guid, []))
        while stack:
            g = stack.pop(0)
            if g in seen:
                continue
            seen.add(g)
            if g in lib_outputs and lib_outputs[g] not in libs:
                after.append(lib_outputs[g])
            stack.extend(sln_deps.get(g, []))
        libpaths = [os.path.join(out, "lib")]
        extra = []
        for r in order:
            if r.guid in lib_extra:
                el, ld = lib_extra[r.guid]
                for x in el:
                    extra.append(x if not ("/" in x or "\\" in x) else norm(r.dir, x))
                libpaths += ld
        libpaths += [norm(p.dir, d) for d in split_list(link.get("AdditionalLibraryDirectories", ""))]
        libpaths += [norm(p.dir, d) for d in split_list(p.prop("LibraryPath"))]
        libpaths += sys_lib
        deps = split_list(link.get("AdditionalDependencies", "")) + extra
        ld = ["/machine:x64"]
        ld += [f"/libpath:{d}" for d in dict.fromkeys(libpaths) if os.path.isdir(d)]
        ss = link.get("SubSystem", "")
        if ss and ss != "NotSet":
            ld.append("/subsystem:" + ss.lower())
        elif ctype == "Application":
            # NotSet: link.exe infers it from the entry points of the linked objects, lld-link also
            # counts lazy archive members (libjpeg.lib carries the jpeg tools' main) and picks console
            for inc, meta in p.items_of("ClCompile"):
                try:
                    with open(inc, encoding="latin-1") as fh:
                        if re.search(r"\bw?WinMain\s*\(", fh.read()):
                            ld.append("/subsystem:windows")
                            break
                except OSError:
                    pass
        if bool_meta(link, "LargeAddressAware"):
            ld.append("/largeaddressaware")
        if link.get("RandomizedBaseAddress", "").lower() == "false":
            ld.append("/dynamicbase:no")
        if bool_meta(link, "OptimizeReferences"):
            ld.append("/opt:ref")
        if bool_meta(link, "EnableCOMDATFolding"):
            ld.append("/opt:icf")
        if link.get("StackReserveSize"):
            ld.append("/stack:" + link["StackReserveSize"])
        if link.get("EntryPointSymbol"):
            ld.append("/entry:" + link["EntryPointSymbol"])
        for x in split_list(link.get("IgnoreSpecificDefaultLibraries", "")):
            ld.append("/nodefaultlib:" + x)
        dl = split_list(link.get("DelayLoadDLLs", ""))
        for x in dl:
            ld.append("/delayload:" + x)
        if dl:
            deps.append("delayimp.lib")
        if link.get("ModuleDefinitionFile"):
            ld.append("/def:" + norm(p.dir, link["ModuleDefinitionFile"]))
        implib = []
        if ctype == "DynamicLibrary":
            ld.append("/dll")
            implib = [lib_outputs[p.guid]]
            ld.append("/implib:" + implib[0])
        ld.append("/debug" if opts.pdb else "/debug:none")
        man = [norm(p.dir, m) for m in split_list(p.itemdefs.get("manifest", {}).get("AdditionalManifestFiles", ""))]
        if man:
            ld.append("/manifest:embed")
            ld += ["/manifestinput:" + m for m in man]
        else:
            ld.append("/manifest:no")
        for o in shlex.split(link.get("AdditionalOptions", "").replace("\\", "/")):
            if o.lower().startswith(("/ltcg", "%(")):
                continue
            ld.append(o)
        ext = ".dll" if ctype == "DynamicLibrary" else ".exe"
        target = os.path.join(out, "bin", p.prop("TargetName") + ext)
        ld.append("/map:" + target + ".map")  # function addresses for crash traces (no PDB without --pdb)
        n.append(f"build {ninja_escape(target)}{''.join(' | ' + ninja_escape(x) for x in implib)}: link "
                 f"{' '.join(ninja_escape(x) for x in objs + res)} | "
                 f"{' '.join(ninja_escape(x) for x in libs + after)}\n"
                 f"  ldflags = {' '.join(q(x) for x in ld)}\n"
                 f"  rsp = {rsp(objs + res + libs + list(dict.fromkeys(deps)))}\n")
        n.append(f"build {pname}: phony {ninja_escape(target)}\n\n")
        phony_all.append(pname)

    n.append("build all: phony " + " ".join(phony_all) + "\n")
    n.append("default " + " ".join(p.slnname for p, _, _ in exe_projects) + "\n")
    with open(os.path.join(out, "build.ninja"), "w") as fh:
        fh.write("".join(n))
    print(f"{len(loaded)} projects, configuration {opts.config}|{opts.platform} -> {out}/build.ninja")
    for p in sorted(loaded.values(), key=lambda x: x.slnname.lower()):
        print(f"  {p.slnname:22} {p.config:12} {p.prop('ConfigurationType'):15} {len([1 for i, m in p.items_of('ClCompile') if not bool_meta(m, 'ExcludedFromBuild')])} sources")


if __name__ == "__main__":
    main()
