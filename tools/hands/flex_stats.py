r"""Flex of every finger joint in the HUD hand animations (degrees relative to the bind pose, about the axes of
[hud_hands_curl] in gamedata/configs/hud_hands.ltx): percentiles over all frames, and the poses of hud_hands.ltx made from them:
relaxed = p25 of the base and middle joints with the median of the tip joints, grip = p75, fist = p95.
  python3 flex_stats.py <game root> <hud_hands.ltx>
"""
import math
import sys
from xrhands import GameFS, read_ogf, read_motions, local, mul, inv43, quat_of, twist_angle, vnorm

root, ltx = sys.argv[1], sys.argv[2]
axes, sect = {}, None
for line in open(ltx, encoding="cp1251"):
    line = line.split(";")[0].strip()
    if line.startswith("["):
        sect = line.strip("[]").split("]")[0]
    elif "=" in line and sect == "hud_hands_curl":
        k, v = line.split("=")
        axes[k.strip()] = vnorm([float(x) for x in v.split(",")])
fs = GameFS(root)
sk = read_ogf(fs.read("meshes/anomaly_weapons/hands/wpn_hand_01.ogf"))
B = {b: sk["bind"][sk["id"][b]] for b in sk["bones"]}
omfs = fs.names(lambda n: n.startswith("meshes/anomaly_weapons/hud_hands_animation/") and n.endswith(".omf"))
vals = {b: [] for b in axes}
for o in omfs[::2]:
    for mot in read_motions(fs.read(o)).values():
        for b in axes:
            L0i = inv43(B[b])
            for f in range(0, mot["len"], 3):
                vals[b].append(math.degrees(twist_angle(quat_of(mul(L0i, local(mot, b, f))), axes[b])))
print(f"{'bone':20s} {'p05':>5s} {'p10':>5s} {'p25':>5s} {'p50':>5s} {'p75':>5s} {'p90':>5s} {'p95':>5s}")
for b in axes:
    v = sorted(vals[b])
    n = len(v)
    print(f"{b:20s} " + " ".join(f"{v[int(p * n)]:5.0f}" for p in (.05, .1, .25, .5, .75, .9, .95)))

fingers = [("thumb", "{s}_finger0", "{s}_finger01", "{s}_finger02")] + [
    (n, f"bip01_{{s}}_finger{i}", f"bip01_{{s}}_finger{i}1", f"bip01_{{s}}_finger{i}2")
    for n, i in (("index", 1), ("middle", 2), ("ring", 3), ("little", 4))]


def pct(b, p):
    v = sorted(vals[b])
    return v[int(p * len(v))]


for pose, ps in (("relaxed", (.25, .25, .5)), ("grip", (.75, .75, .75)), ("fist", (.95, .95, .95))):
    print(f"\n[hud_hands_pose_{pose}]")
    for s in "lr":
        for name, *joints in fingers:
            js = [j.format(s=s) for j in joints]
            print(f"{s}_{name:7s} = " + ", ".join(f"{pct(b, p):.0f}" for b, p in zip(js, ps)))
