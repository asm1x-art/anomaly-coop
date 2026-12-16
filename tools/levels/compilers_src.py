r"""Sources of the level compilers (xrLC, xrDO_Light; xrAI later) for a clang-cl build on the server.
  compilers_src.py <dest dir>
The monolith has no level compilers (its xray-monolith upstream never had src\utils). These are abramcumner's
x64 CoP compilers (github.com/abramcumner/xray16, tag 1.7.0.5 -- the last release that ships xrLC/xrAI/xrDO,
multi-threaded light), plus libogg/libvorbis sources from its later master (the SDK's prebuilt .libs are /GL
objects lld-link cannot read). The script exports the needed subset into <dest>, makes it a git repo (commit
"upstream"), applies patches\*.patch (clang-cl fixes, the x64 face-pointer fix) as a second commit and writes
<dest>\compilers.sln with only the compiler projects. Then:
  python3 tools/linux-build/gen_ninja.py --sln <dest>/compilers.sln --config Release --pch-shadow --out <dest>/_build
  flock /tmp/ninja.lock ninja -C <dest>/_build -j4 <dest>/_build/bin/xrLC.exe <dest>/_build/bin/xrDO_Light.exe
Runtime DLLs the compilers need besides the built ones (FreeImage, MagicFM, nvtt, BugTrap) are exported to
<dest>\SDK\binaries\x64\. <dest> must be on the case-insensitive volume (/srv/cf) like the engine.
"""
import os
import re
import subprocess
import sys

UPSTREAM = "https://github.com/abramcumner/xray16"
TAG_COMMIT = "31a27d0410e2104145573d38ea78b8988406b81a"  # tag 1.7.0.5
MASTER_COMMIT = "3bdb944f7870826151725c0bff9c473d48f0147c"  # libogg/libvorbis sources
TAG_PATHS = ["engine.sln", "xray.props", "xray.x64.props", "nvtt.props", "xray/xrCore", "xray/xrCDB", "xray/utils",
             "xray/Include", "xray/common", "xray/xrEngine", "xray/xrServerEntities", "xray/xrXMLParser",
             "xray/xrCPU_Pipe", "xray/Layers/xrAPI", "xray/editors/LevelEditor/Engine/communicate.h",
             "3rd party/luabind", "3rd party/luajit", "3rd party/DxErr", "3rd party/crypto", "SDK/include",
             "SDK/libraries/x64", "SDK/binaries/x64"]
MASTER_PATHS = ["3rd party/libogg-1.1.4", "3rd party/libvorbis-1.2.3"]
PROJECTS = {"DxErr", "luabind.0.9", "xrAPI", "ETools", "xrAI", "xrDO_Light", "DXT", "xrLC", "xrLC_Light", "xrQSlim",
            "xrSE_Factory", "xrCDB", "xrCore", "xrXMLParser"}
MASTER_PROJECTS = {"libogg_static", "libvorbis_static", "libvorbisfile"}
HERE = os.path.dirname(os.path.abspath(__file__))


def run(*cmd, **kw):
    subprocess.run(cmd, check=True, **kw)


def export(cache, commit, paths, dest):
    tar = subprocess.Popen(["tar", "-x", "-C", dest], stdin=subprocess.PIPE)
    run("git", "-C", cache, "archive", commit, *paths, stdout=tar.stdin)
    tar.stdin.close()
    if tar.wait():
        sys.exit("tar failed")


def project_blocks(sln_text, names):
    return [m for m in re.finditer(r'^Project\("\{[^}]+\}"\) = "([^"]+)", "[^"]+", "(\{[^}]+\})".*?^EndProject\r?\n',
                                   sln_text, re.M | re.S) if m.group(1) in names]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    dest = os.path.abspath(sys.argv[1])
    cache = os.path.join(os.path.dirname(dest), ".xray16-upstream.git")
    if not os.path.isdir(cache):
        run("git", "clone", "-q", "--bare", "--filter=blob:none", UPSTREAM, cache)
    for c in (TAG_COMMIT, MASTER_COMMIT):
        if subprocess.run(["git", "-C", cache, "cat-file", "-e", c + "^{commit}"]).returncode:
            run("git", "-C", cache, "fetch", "-q", "origin", c)
    if os.path.exists(dest):
        sys.exit(f"{dest} exists: remove it first")
    os.makedirs(dest)
    export(cache, TAG_COMMIT, TAG_PATHS, dest)
    export(cache, MASTER_COMMIT, MASTER_PATHS, dest)

    # compilers.sln: the tag's projects the compilers need + libogg/libvorbis from master's solution
    sln = open(os.path.join(dest, "engine.sln"), encoding="utf-8-sig").read()
    master = subprocess.run(["git", "-C", cache, "show", MASTER_COMMIT + ":engine.sln"], check=True,
                            capture_output=True).stdout.decode("utf-8-sig")
    out = re.sub(r'^Project\("\{[^}]+\}"\) = "([^"]+)", "[^"]+", "\{[^}]+\}".*?^EndProject\r?\n',
                 lambda m: m.group(0) if m.group(1) in PROJECTS else "", sln, flags=re.M | re.S)
    extra = project_blocks(master, MASTER_PROJECTS)
    guids = [m.group(2) for m in extra]
    cfg = "".join(l for l in master.splitlines(True) if ".Release|x64." in l and any(g in l for g in guids))
    out = out.replace("\nGlobal", "\n" + "".join(m.group(0) for m in extra).rstrip("\r\n") + "\nGlobal", 1)
    out = re.sub(r"(GlobalSection\(ProjectConfigurationPlatforms\) = postSolution\r?\n)", lambda m: m.group(1) + cfg,
                 out, count=1)
    # ETools links libogg/libvorbis by name: order them before it, and drop the SDK's prebuilt /GL copies, which
    # lld-link would otherwise take whenever ours are not built yet
    nl = "\r\n" if "\r\n" in out else "\n"
    section = (f"\tProjectSection(ProjectDependencies) = postProject{nl}"
               + "".join(f"\t\t{g} = {g}{nl}" for g in guids) + f"\tEndProjectSection{nl}")
    out = re.sub(r'(^Project\("\{[^}]+\}"\) = "ETools", [^\r\n]*\r?\n)', lambda m: m.group(1) + section, out,
                 count=1, flags=re.M)
    for lib in ("libogg_static.lib", "libvorbis_static.lib"):  # the SDK's libvorbisfile_static.lib is plain COFF
        os.remove(os.path.join(dest, "SDK", "libraries", "x64", lib))
    with open(os.path.join(dest, "compilers.sln"), "w", encoding="utf-8") as f:
        f.write(out)

    git = ["git", "-C", dest, "-c", "user.name=upstream", "-c", "user.email=upstream@localhost"]
    run(*git, "init", "-q")
    run(*git, "add", "-A")
    run(*git, "commit", "-q", "-m", f"upstream: abramcumner/xray16 {TAG_COMMIT[:8]} (1.7.0.5) + libogg/libvorbis "
                                    f"{MASTER_COMMIT[:8]}")
    patches = sorted(os.path.join(HERE, "patches", p) for p in os.listdir(os.path.join(HERE, "patches"))
                     if p.endswith(".patch"))
    for p in patches:
        run(*git, "apply", "--whitespace=nowarn", p)
    if patches:
        run(*git, "add", "-A")
        run(*git, "commit", "-q", "-m", "patches: " + ", ".join(os.path.basename(p) for p in patches))
    print(f"{dest}: upstream + {len(patches)} patches, compilers.sln with {len(PROJECTS) + len(extra)} projects")


if __name__ == "__main__":
    main()
