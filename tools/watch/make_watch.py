r"""The wrist watch's game model (scripts\coop_watch.script, src\xrGame\player_hud_watch.h) from the Blender work:
  python tools\watch\make_watch.py [--assets X:\coop\assets\watch]
Reads <assets>\watch_mesh.npz (the low poly body and the screen disk, already in X-Ray's frame and metres: Blender
script 13_export.py) and the bakes <assets>\tex\watch_diffuse.png, watch_normal.png (tangent space, OpenGL),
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
RING_R = 0.0188  # m from the screen's axis: the bezel's inner wall, painted with the source's face
GLASS = (12, 15, 18)

d = np.load(os.path.join(a.assets, "watch_mesh.npz"))
body = [d["body_" + k] for k in ("P", "N", "UV", "I")]
screen = [d["screen_" + k] for k in ("P", "N", "UV", "I")]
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
# the source's painted face around the live screen (arcs, a clock) on the bezel's inner wall: dark glass there
sc = screen[0].mean(0)
fc = P[I].mean(1)
rr = np.hypot(fc[:, 0] - sc[0], fc[:, 2] - sc[2])
ring = Image.new("L", (S, S), 0)
draw = ImageDraw.Draw(ring)
for tri in I[(rr < RING_R) & (fc[:, 1] > HEAD_Y)]:
    draw.polygon([(float(UV[v, 0] * S), float(UV[v, 1] * S)) for v in tri], fill=255)
ring = np.asarray(ring.filter(ImageFilter.MaxFilter(9))) > 0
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

mesh_out = os.path.join(ROOT, "gamedata", "meshes", "dynamics", "coop")
os.makedirs(mesh_out, exist_ok=True)
lo, hi = body[0].min(0), body[0].max(0)
size = ogf.write(os.path.join(mesh_out, "coop_watch.ogf"),
                 [("coop\\coop_watch", *body, "models\\model"), ("coop\\coop_watch", *screen, "watch_screen")],
                 [((lo + hi) / 2, (hi - lo) / 2, 0.1)], "coop wrist watch", "objects\\large_metal_trash")
print("coop_watch.ogf %d bytes, body %d tris, screen %d tris, size %s m" % (size, len(body[3]), len(screen[3]), hi - lo))
