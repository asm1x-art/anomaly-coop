r"""The wrist watch's game model (scripts\coop_watch.script, src\xrGame\player_hud_watch.h) from the Blender work:
  python tools\watch\make_watch.py [--assets X:\coop\assets\watch]
Reads <assets>\watch_mesh.npz (the low poly body, already in X-Ray's frame and metres: Blender script 13_export.py;
its screen disk is not used, it sat 3.3 mm off the bezel's centre) and the bakes <assets>\tex\watch_diffuse.png, watch_normal.png (tangent space, OpenGL),
watch_rough.png; writes into this worktree's gamedata:
  meshes\dynamics\coop\coop_watch.ogf        body (models\model) + screen (watch_screen: the face UI's picture)
  textures\coop\coop_watch.dds               colour, the strap's colours taken out (the source's painted spots)
  textures\coop\coop_watch_bump.dds, _bump#  X-Ray's bump pair (R gloss, G z, B y, A x; DirectX y), .ltx turns it on
Model frame: +y out of the face, +z toward 3 o'clock (the hand), +x toward 6 o'clock, origin in the strap loop.
"""
import argparse
import os
import shutil
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools", "shelter"))
import ogf  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--assets", default=r"X:\coop\assets\watch")
ap.add_argument("--texconv", default=r"H:\stalker-test\tools-ext\texconv\texconv.exe")
ap.add_argument("--size", type=int, default=2048)
a = ap.parse_args()

HEAD_Y = 0.0151  # m: above this (toward the face) is the watch's case, below the strap
GLOSS_MAX = 0.6
# the display, fitted to the body's bezel (circles through its crest and inner wall every 2 deg, a plane through the
# crest: r 19.1 and 18.5 mm, the same centre within 0.06 mm, level within 0.05 deg)
BEZEL = (0.00075, 0.0)  # m: x, z of the bezel's axis
SCREEN_R = 0.0186  # the edge just inside the bezel's inner wall, no gap at its foot
SCREEN_Y = 0.0308  # just above the glass left in the body (30.6), below the crest (31.3)
WALL_R = 0.0190  # the inner wall up to here: painted with the source's face
GLASS = (12, 15, 18)
# the strap's inner line as modelled, mm (x, y): the pin at 6 o'clock, round the arm, the pin at 12 o'clock. A bone in each
# point: the engine puts them round the sleeve (player_hud_watch.cpp fit_strap)
STRAP = np.array([
    (22.3, 20.1), (25.8, 15.8), (28.5, 11.1), (30.1, 5.9), (30.4, 0.5), (29.4, -4.9), (27.4, -10.0), (24.5, -14.6),
    (20.8, -18.6), (16.4, -21.8), (11.5, -24.2), (6.3, -25.8), (1.1, -24.2), (-4.1, -22.8), (-9.2, -21.6), (-14.5, -20.4),
    (-18.5, -17.0), (-23.5, -14.7), (-26.9, -10.6), (-29.0, -5.6), (-29.9, -0.2), (-29.4, 5.3), (-27.7, 10.4),
    (-25.0, 15.2), (-21.6, 19.4)]) / 1000

d = np.load(os.path.join(a.assets, "watch_mesh.npz"))
body = [d["body_" + k] for k in ("P", "N", "UV", "I")]
# the scan's lumps under the display (its painted face, in relief) would come through it
rv = np.hypot(body[0][:, 0] - BEZEL[0], body[0][:, 2] - BEZEL[1])
under = (rv < SCREEN_R - 0.0005) & (body[0][:, 1] > 0.029)
body[3] = body[3][~under[body[3]].all(1)]
# the display: u toward 3 o'clock, v toward 6 o'clock, 0..1 over the face's square
RIM = 64
t = np.arange(RIM) * 2 * np.pi / RIM
disk = np.concatenate([[[0.0, 0.0]], np.stack([np.sin(t), -np.cos(t)], 1)])  # right, down
sp = np.stack([BEZEL[0] + disk[:, 1] * SCREEN_R, np.full(RIM + 1, SCREEN_Y), BEZEL[1] + disk[:, 0] * SCREEN_R], 1)
si = np.stack([np.zeros(RIM, int), 1 + np.arange(RIM), 1 + (np.arange(RIM) + 1) % RIM], 1)
old = [d["screen_" + k] for k in ("P", "N", "UV", "I")]


def winding(p, i):
    return np.sign(np.cross(p[i[0, 1]] - p[i[0, 0]], p[i[0, 2]] - p[i[0, 0]])[1])


if winding(sp, si) != winding(old[0], old[3]):
    si = si[:, [0, 2, 1]]
screen = [sp.astype(old[0].dtype), np.tile([0, 1, 0], (RIM + 1, 1)).astype(old[1].dtype),
          (disk * 0.5 + 0.5).astype(old[2].dtype), si.astype(old[3].dtype)]
work = os.path.join(a.assets, "game")
os.makedirs(work, exist_ok=True)

# the strap's texels: its triangles drawn in UV space
P, N, UV, I = body
S = a.size
mask = Image.new("L", (S, S), 0)
draw = ImageDraw.Draw(mask)
centre_y = P[I].mean(1)[:, 1]
for tri in I[centre_y < HEAD_Y]:
    draw.polygon([(float(UV[v, 0] * S), float(UV[v, 1] * S)) for v in tri], fill=255)
mask = np.asarray(mask.filter(ImageFilter.MaxFilter(17))) > 0

col = np.asarray(Image.open(os.path.join(a.assets, "tex", "watch_diffuse.png")).convert("RGB").resize((S, S), Image.LANCZOS)).astype(np.float32)
lum = col @ np.array([0.299, 0.587, 0.114], np.float32)
sat = col.max(2) - col.min(2)
strap_tint = np.median(col[mask & (sat < 20)], axis=0)  # the strap's own (greyish) colour
strap_tint = strap_tint / max(strap_tint @ np.array([0.299, 0.587, 0.114]), 1)
grey = np.clip(lum[..., None] * strap_tint[None, None, :], 0, 255)
# coloured spots on the strap -> its own grey; the case keeps its colours (buttons, marks)
w = np.clip((sat - 25) / 30, 0, 1)[..., None] * mask[..., None]
col = col * (1 - w) + grey * w
# the source's painted face (arcs, a clock) left on the bezel's inner wall: dark glass there, texel by texel (the
# triangles reach over the crest)
ring = np.zeros((S, S), bool)
for tri in I[(rv[I].min(1) < WALL_R) & (P[I][:, :, 1].min(1) > HEAD_Y)]:
    u, v = UV[tri, 0] * S, UV[tri, 1] * S
    x0, x1 = max(int(u.min()) - 1, 0), min(int(u.max()) + 2, S)
    y0, y1 = max(int(v.min()) - 1, 0), min(int(v.max()) + 2, S)
    det = (v[1] - v[2]) * (u[0] - u[2]) + (u[2] - u[1]) * (v[0] - v[2])
    if x1 <= x0 or y1 <= y0 or abs(det) < 1e-9:
        continue
    gx, gy = np.meshgrid(np.arange(x0, x1) + 0.5, np.arange(y0, y1) + 0.5)
    wa = ((v[1] - v[2]) * (gx - u[2]) + (u[2] - u[1]) * (gy - v[2])) / det
    wb = ((v[2] - v[0]) * (gx - u[2]) + (u[0] - u[2]) * (gy - v[2])) / det
    wc = 1 - wa - wb
    p = wa[..., None] * P[tri[0]] + wb[..., None] * P[tri[1]] + wc[..., None] * P[tri[2]]
    r = np.hypot(p[..., 0] - BEZEL[0], p[..., 2] - BEZEL[1])
    inside = np.minimum(np.minimum(wa, wb), wc) > -0.15  # a texel's margin over the seams
    ring[y0:y1, x0:x1] |= inside & (r < WALL_R)
col[ring] = GLASS
Image.fromarray(np.clip(col + 0.5, 0, 255).astype(np.uint8)).save(os.path.join(work, "coop_watch.png"))

# bump: normal (OpenGL -> DirectX y), gloss from the roughness
nrm = np.asarray(Image.open(os.path.join(a.assets, "tex", "watch_normal.png")).convert("RGB").resize((S, S), Image.LANCZOS)).astype(np.float32) / 255
n = nrm * 2 - 1
n[..., 1] = -n[..., 1]
n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-6)
rough = np.asarray(Image.open(os.path.join(a.assets, "tex", "watch_rough.png")).convert("L").resize((S, S), Image.LANCZOS)).astype(np.float32) / 255
enc = np.clip((n * 0.5 + 0.5) * 255 + 0.5, 0, 255).astype(np.uint8)
bump = np.empty((S, S, 4), np.uint8)
bump[..., 0] = np.clip((1 - rough) * GLOSS_MAX * 255 + 0.5, 0, 255).astype(np.uint8)
bump[..., 1], bump[..., 2], bump[..., 3] = enc[..., 2], enc[..., 1], enc[..., 0]
Image.fromarray(bump, "RGBA").save(os.path.join(work, "coop_watch_bump.png"))
bx = np.full((S, S, 4), 128, np.uint8)
Image.fromarray(bx, "RGBA").save(os.path.join(work, "coop_watch_bump_x.png"))

tex_out = os.path.join(ROOT, "gamedata", "textures", "coop")
os.makedirs(tex_out, exist_ok=True)
for png, dds, fmt in (("coop_watch.png", "coop_watch.dds", "BC1_UNORM"),
                      ("coop_watch_bump.png", "coop_watch_bump.dds", "BC3_UNORM"),
                      ("coop_watch_bump_x.png", "coop_watch_bump#.dds", "BC3_UNORM")):
    r = subprocess.run([a.texconv, "-nologo", "-y", "-dx9", "-m", "0", "-f", fmt, "-sepalpha", "--ignore-srgb", "-o", work,
                        os.path.join(work, png)], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(r.stdout + r.stderr)
    shutil.move(os.path.join(work, os.path.splitext(png)[0] + ".dds"), os.path.join(tex_out, dds))
with open(os.path.join(tex_out, "coop_watch.ltx"), "w", newline="\r\n") as f:
    f.write("; the bump pair coop_watch_bump / _bump# (tools\\watch\\make_watch.py)\n[texture]\nbump_mode = use\n")

# the strap apart from the case: the body's pieces (not joined to each other) no wider than it
weld = {}
wid = np.array([weld.setdefault(tuple(np.round(p * 2e4).astype(int)), len(weld)) for p in body[0]])
part = np.arange(len(weld))


def head(i):
    while part[i] != i:
        part[i] = part[part[i]]
        i = part[i]
    return i


for tri in wid[body[3]]:
    part[head(tri[1])] = part[head(tri[2])] = head(tri[0])
piece = np.array([head(w) for w in wid[body[3][:, 0]]])
strap = np.zeros(len(piece), bool)
for k in np.unique(piece):
    v = body[0][body[3][piece == k]].reshape(-1, 3)
    low = np.abs(v[:, 2]).max() < 0.0136 and v[:, 1].min() < 0.0183
    lug = np.abs(v[:, 2]).max() < 0.013 and abs(v[:, 0].mean()) > 0.023 and v[:, 1].mean() < 0.024
    strap[piece == k] = low or lug


def cut(tris):
    used, i = np.unique(tris, return_inverse=True)
    return [body[0][used], body[1][used], body[2][used], i.reshape(-1, 3).astype(tris.dtype)]


case, band = cut(body[3][~strap]), cut(body[3][strap])
# each vertex between the two bones it is nearest to
seg = np.diff(STRAP, axis=0)
rel = band[0][:, None, :2] - STRAP[None, :-1]
u = np.clip((rel * seg).sum(2) / (seg ** 2).sum(1), 0, 1)
near = np.linalg.norm(rel - u[..., None] * seg, axis=2).argmin(1)
skin = (near + 1, near + 2, u[np.arange(len(near)), near])  # 0 is the root (the case)
line = STRAP.copy()
for _ in range(2):
    line[1:-1] = (line[:-2] + 2 * line[1:-1] + line[2:]) / 4
turn = np.gradient(line, axis=0)
bones = [("strap_%02d" % i, (*STRAP[i], 0.0), float(np.arctan2(turn[i, 1], turn[i, 0]))) for i in range(len(STRAP))]

# the strap's pieces only touch each other: bent and stretched they open into hairlines. A band inside the strap shows
# there instead of the sleeve, painted with a plain dark spot of the strap
size_px = col.shape[0]
at = np.clip((band[2] * size_px).astype(int), 4, size_px - 5)
spots = np.array([col[v - 4:v + 5, u - 4:u + 5].reshape(-1, 3) @ [0.299, 0.587, 0.114] for u, v in at])
dark = band[2][np.argmin(spots.std(1) + np.abs(spots.mean(1) - np.percentile(spots.mean(1), 25)))]
turn_n = turn / np.linalg.norm(turn, axis=1, keepdims=True)
out = np.stack([-turn_n[:, 1], turn_n[:, 0]], 1)
LINING, LINING_W = 0.0012, 0.0096  # m: off the inner line, half its width
n = len(STRAP)
side = np.repeat([-LINING_W, LINING_W], n)
lp = np.column_stack([np.tile(STRAP + out * LINING, (2, 1)), side])
ln = np.column_stack([np.tile(out, (2, 1)), np.zeros(2 * n)])
i = np.arange(n - 1)
li = np.concatenate([np.stack([i, i + 1, i + n], 1), np.stack([i + 1, i + n + 1, i + n], 1)])
band = [np.concatenate([a, b.astype(a.dtype)]) for a, b in zip(band, (lp, ln, np.tile(dark, (2 * n, 1)), li + len(band[0])))]
own = np.tile(np.minimum(np.arange(n), n - 2), 2)
skin = tuple(np.concatenate([a, b]) for a, b in zip(skin, (own + 1, own + 2, np.tile((np.arange(n) == n - 1).astype(float), 2))))

mesh_out = os.path.join(ROOT, "gamedata", "meshes", "dynamics", "coop")
os.makedirs(mesh_out, exist_ok=True)
lo, hi = body[0].min(0), body[0].max(0)
size = ogf.write(os.path.join(mesh_out, "coop_watch.ogf"),
                 [("coop\\coop_watch", *case, "models\\model"), ("coop\\coop_watch", *screen, "watch_screen"),
                  ("coop\\coop_watch", *band, "models\\model", skin)],
                 [((lo + hi) / 2, (hi - lo) / 2, 0.1)], "coop wrist watch", "objects\\large_metal_trash", bones)
print("coop_watch.ogf %d bytes, case %d tris, strap %d, screen %d, size %s m" % (size, len(case[3]), len(band[3]), len(screen[3]), hi - lo))
