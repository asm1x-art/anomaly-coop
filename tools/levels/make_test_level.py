r"""A synthetic level for the level compilers (xrLC): build.prj as the SDK's Level Editor writes it ("Make Build"),
so the compilers can be run, timed and compared without the SDK or level sources.
  make_test_level.py <out levels dir> [--name NAME] [--grid N] [--cell M] [--boxes K] [--lights L] [--ppm P]
                     [--jitter J] [--seed S]
Writes <out>\<name>\build.prj and build.details (input of xrDO_Light). The scene: a ground grid of N x N cells of M metres, K boxes (hard edges, 6 sides)
on it, L static point lights, one sun and a hemisphere of directional lights; everything in sector 0, one
texture (crete\crete_beton_1, its .thm comes from the game's archives), compile shader "default", game material
materials\concrete (id 3 in Anomaly's gamemtl.xr). The same arguments give the same file byte for byte.
build.details: DETAIL_VERSION 3, one detail object (an empty chunk: xrDO_Light reads only the header and the
slots), a slot per 2 x 2 m over the ground with object 0 in it; xrDO_Light fills in the slots' lighting.
Format: src\xrEngine\xrLevel.h (XRCL_CURRENT_VERSION 18) and the SDK's communicate.h (b_face, b_material, b_params,
b_light_static...), #pragma pack(4).
"""
import argparse
import math
import os
import random
import struct

XRCL_CURRENT_VERSION = 18
(EB_Version, EB_Parameters, EB_Vertices, EB_Faces, EB_Materials, EB_Shaders_Render, EB_Shaders_Compile, EB_Textures,
 EB_Glows, EB_Portals, EB_Light_control, EB_Light_static, EB_Light_dynamic, EB_LOD_models, EB_MU_models, EB_MU_refs,
 EB_SmoothGroups) = range(17)
D3DLIGHT_POINT, D3DLIGHT_DIRECTIONAL = 1, 3
HARD_EDGES = 7  # face_smoth_flags.h: bit i set = edge i is hard
GAME_MTL = 3  # materials\concrete
TEXTURE = "crete\\crete_beton_1"


def chunk(cid, data):
    return struct.pack("<II", cid, len(data)) + data


def name(s, size):
    b = s.encode("cp1251")
    assert len(b) < size
    return b + b"\0" * (size - len(b))


class Mesh:
    def __init__(self):
        self.verts, self.faces, self.smooth = [], [], []

    def vert(self, p):
        self.verts.append(p)
        return len(self.verts) - 1

    def tri(self, a, b, c, uv, outward, flags):
        pa, pb, pc = (self.verts[i] for i in (a, b, c))
        u = [pb[k] - pa[k] for k in range(3)]
        v = [pc[k] - pa[k] for k in range(3)]
        n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
        if sum(n[k] * outward[k] for k in range(3)) < 0:  # xrLC: N = (v1-v0) x (v2-v0)
            b, c, uv = c, b, (uv[0], uv[2], uv[1])
        self.faces.append(((a, b, c), uv))
        self.smooth.append(flags)

    def quad(self, p, uv, outward, flags):
        i = [self.vert(q) for q in p]
        self.tri(i[0], i[1], i[2], (uv[0], uv[1], uv[2]), outward, flags)
        self.tri(i[0], i[2], i[3], (uv[0], uv[2], uv[3]), outward, flags)


def build(args):
    rnd = random.Random(args.seed)
    m = Mesh()
    n, s = args.grid, args.cell
    half = n * s / 2.0
    # ground: shared vertices, soft edges, a little relief so the light is not flat
    hgt = [[0.4 * math.sin(i * 0.7) * math.cos(j * 0.5) for j in range(n + 1)] for i in range(n + 1)]
    base = len(m.verts)
    for i in range(n + 1):
        for j in range(n + 1):
            m.vert((i * s - half, hgt[i][j], j * s - half))
    uvt = s / 4.0  # texture every 4 m
    for i in range(n):
        for j in range(n):
            a, b = base + i * (n + 1) + j, base + (i + 1) * (n + 1) + j
            c, d = b + 1, a + 1
            uv = ((i * uvt, j * uvt), ((i + 1) * uvt, j * uvt), ((i + 1) * uvt, (j + 1) * uvt), (i * uvt, (j + 1) * uvt))
            m.tri(a, b, c, (uv[0], uv[1], uv[2]), (0, 1, 0), 0)
            m.tri(a, c, d, (uv[0], uv[2], uv[3]), (0, 1, 0), 0)
    # boxes: own vertices per side, hard edges
    for _ in range(args.boxes):
        w, d, h = rnd.uniform(2, 8), rnd.uniform(2, 8), rnd.uniform(2, 10)
        x, z = rnd.uniform(-half + 6, half - 6), rnd.uniform(-half + 6, half - 6)
        y0 = -0.5
        x0, x1, z0, z1, y1 = x - w / 2, x + w / 2, z - d / 2, z + d / 2, y0 + h
        sides = [
            ((0, 1, 0), [(x0, y1, z0), (x1, y1, z0), (x1, y1, z1), (x0, y1, z1)], (w, d)),
            ((0, 0, -1), [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0)], (w, h)),
            ((0, 0, 1), [(x1, y0, z1), (x0, y0, z1), (x0, y1, z1), (x1, y1, z1)], (w, h)),
            ((-1, 0, 0), [(x0, y0, z1), (x0, y0, z0), (x0, y1, z0), (x0, y1, z1)], (d, h)),
            ((1, 0, 0), [(x1, y0, z0), (x1, y0, z1), (x1, y1, z1), (x1, y1, z0)], (d, h)),
        ]
        for outward, quad, (su, sv) in sides:
            su, sv = su / 4.0, sv / 4.0
            m.quad(quad, ((0, sv), (su, sv), (su, 0), (0, 0)), outward, HARD_EDGES)
    return m


def flight(ltype, diffuse, position, direction, rng, att=(1.0, 0.0, 0.0)):
    return struct.pack("<I4f4f4f3f3f7f", ltype, *diffuse, 1.0, 0, 0, 0, 0, 0, 0, 0, 0, *position, *direction,
                       rng, 1.0, att[0], att[1], att[2], 0.0, 0.0)


def lights(args, half):
    rnd = random.Random(args.seed + 1)
    static = []  # (controller, Flight)
    hemi, sun, pts = [], [], []
    # hemisphere: rings of directional lights pointing down (LE makes them from the sky colour)
    dirs = []
    for ring, (elev, cnt) in enumerate(((80, 1), (55, 8), (30, 12), (10, 16))):
        for k in range(cnt):
            az = 2 * math.pi * (k + 0.5 * ring) / cnt
            e = math.radians(elev)
            dirs.append((-math.cos(e) * math.cos(az), -math.sin(e), -math.cos(e) * math.sin(az)))
    for dvec in dirs:
        hemi.append(flight(D3DLIGHT_DIRECTIONAL, (0.9 / len(dirs), 0.95 / len(dirs), 1.0 / len(dirs)), (0, 0, 0),
                           dvec, 1000.0))
    sd = (-0.4, -0.8, -0.45)
    ln = math.sqrt(sum(c * c for c in sd))
    sun.append(flight(D3DLIGHT_DIRECTIONAL, (1.0, 0.95, 0.85), (0, 0, 0), tuple(c / ln for c in sd), 1000.0))
    for _ in range(args.lights):
        p = (rnd.uniform(-half, half), rnd.uniform(1.5, 4.0), rnd.uniform(-half, half))
        col = (rnd.uniform(0.6, 1.0), rnd.uniform(0.5, 0.9), rnd.uniform(0.3, 0.7))
        pts.append(flight(D3DLIGHT_POINT, col, p, (0, -1, 0), 12.0, (1.0, 0.1, 0.02)))
    layers = [("$static", pts), ("$sun", sun), ("$hemi", hemi)]
    control = b"".join(name(nm, 64) + struct.pack("<I", 0) for nm, _ in layers)
    static = b"".join(struct.pack("<I", ci) + L for ci, (_, ls) in enumerate(layers) for L in ls)
    return control, static


def details(args):
    n = int(args.grid * args.cell / 2.0)  # slots of 2 m (DETAIL_SLOT_SIZE)
    header = struct.pack("<IIiiII", 3, 1, n // 2, n // 2, n, n)  # version, object_count, offs_x, offs_z, size_x, size_z
    slots = []
    for _z in range(n):
        for _x in range(n):
            y_base = int((-1.0 + 200) / 0.2)  # slot from y = -1 m ...
            y_height = 20  # ... 2 m high (0.1 m units): the ground relief is +-0.4 m
            lo = y_base | (y_height << 12) | (0 << 20) | (0x3F << 26)  # id0 = object 0, id1..id3 empty
            hi = 0x3F | (0x3F << 6)  # id2, id3 empty; lighting (c_dir, c_hemi, c_r, c_g, c_b) = 0, xrDO fills it
            slots.append(struct.pack("<II4H", lo, hi, 0xFFFF, 0, 0, 0))
    return chunk(0, header) + chunk(1, chunk(0, b"")) + chunk(2, b"".join(slots))


def write(args):
    m = build(args)
    half = args.grid * args.cell / 2.0
    params = struct.pack("<fffIIIHH6f", 75.0, 0.005, args.ppm, args.jitter, 4, 4, 1, 0, *([0.0] * 6))
    verts = b"".join(struct.pack("<3f", *v) for v in m.verts)
    faces = b"".join(struct.pack("<3I6fHxxI", *f[0], *(c for uv in f[1] for c in uv), 0, GAME_MTL) for f in m.faces)
    # b_material: surfidx, shader, shader_xrlc, sector, reserved, (pad), internal_max_area
    materials = struct.pack("<HHHHHxxI", 0, 0, 0, 0, 0, 0)
    shaders_render = name("default", 128)
    shaders_compile = name("default", 128)
    textures = name(TEXTURE, 128) + struct.pack("<IIiI", 1024, 1024, 0, 0)  # help_b_texture (x64 compilers)
    control, static = lights(args, half)
    data = b"".join([
        chunk(EB_Version, struct.pack("<I", XRCL_CURRENT_VERSION)),
        chunk(EB_Parameters, params),
        chunk(EB_Vertices, verts),
        chunk(EB_Faces, faces),
        chunk(EB_Materials, materials),
        chunk(EB_Shaders_Render, shaders_render),
        chunk(EB_Shaders_Compile, shaders_compile),
        chunk(EB_Textures, textures),
        chunk(EB_Glows, b""),
        chunk(EB_Portals, b""),
        chunk(EB_Light_control, control),
        chunk(EB_Light_static, static),
        chunk(EB_Light_dynamic, b""),
        chunk(EB_LOD_models, b""),
        chunk(EB_MU_models, b""),
        chunk(EB_MU_refs, b""),
        chunk(EB_SmoothGroups, b"".join(struct.pack("<I", f) for f in m.smooth)),
    ])
    out = os.path.join(args.out, args.name)
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "build.prj"), "wb") as f:
        f.write(data)
    with open(os.path.join(out, "build.details"), "wb") as f:
        f.write(details(args))
    print(f"{out}/build.prj: {len(m.verts)} vertices, {len(m.faces)} faces, {args.lights} point lights, "
          f"{len(data)} bytes")


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--name", default="lc_test")
    ap.add_argument("--grid", type=int, default=32)
    ap.add_argument("--cell", type=float, default=4.0)
    ap.add_argument("--boxes", type=int, default=24)
    ap.add_argument("--lights", type=int, default=8)
    ap.add_argument("--ppm", type=float, default=4.0, help="lightmap pixels per metre (LE: draft 0.1, high 10)")
    ap.add_argument("--jitter", type=int, default=4, help="lightmap jitter samples 1/4/9")
    ap.add_argument("--seed", type=int, default=1)
    write(ap.parse_args())
