r"""Flex (curl) axis of every finger joint of the HUD hands, in the bone's own frame, for [hud_hands_curl].
  python3 gen_curl.py <game root> [hands ogf]
The hands' bind pose is not a flat hand and the phalanges' local frames flip between joints, so the axis sign can
not be guessed. Per finger: the joint that bends most in the animations (median signed angle about its local z)
sets the flex direction in model space; every joint gets its local z (or -z), whichever points along it, or, where its z is
not near the axis (|cos| < 0.7), the axis itself in the bone's frame (flexion axes of one finger are parallel). The reference is taken from the middle, ring and little fingers
only and used for the index too: the index often lies straight on the trigger, its own median would read extension
as flexion. Thumbs use the mean rotation axis of their animations instead.
"""
import math
import sys
from xrhands import GameFS, read_ogf, read_motions, local, mul, inv43, quat_of, twist_angle, vnorm, vdot, pose

root = sys.argv[1]
hands = sys.argv[2] if len(sys.argv) > 2 else "meshes/anomaly_weapons/hands/wpn_hand_01.ogf"
fs = GameFS(root)
sk = read_ogf(fs.read(hands))
B = {b: sk["bind"][sk["id"][b]] for b in sk["bones"]}
bind_mot = {"len": 1, "bones": {}}
W = pose(sk, bind_mot, 0)  # bind pose in model space
fingers = [b for b in sk["bones"] if "finger" in b]
omfs = fs.names(lambda n: n.startswith("meshes/anomaly_weapons/hud_hands_animation/") and n.endswith(".omf"))
zs = {b: [] for b in fingers}
rv = {b: [0.0, 0.0, 0.0] for b in fingers}
for o in omfs[::3]:
    for mot in read_motions(fs.read(o)).values():
        for b in fingers:
            L0i = inv43(B[b])
            for f in range(0, mot["len"], 4):
                q = quat_of(mul(L0i, local(mot, b, f)))
                if q[3] < 0:
                    q = tuple(-x for x in q)
                zs[b].append(twist_angle(q, [0, 0, 1]))
                ang = 2 * math.acos(min(1.0, q[3]))
                s = math.sin(ang / 2) or 1.0
                for c in range(3):
                    rv[b][c] += q[c] / s * ang


def med(v):
    v = sorted(v)
    return v[len(v) // 2]


def zworld(b):
    return vnorm(W[sk["id"][b]][2][:3])  # row k = local z in model space


out = {}
for side in "lr":
    pool = [f"bip01_{side}_finger{f}{j}" for f in "234" for j in ("", "1")]
    ref = max(pool, key=lambda b: abs(med(zs[b])))
    flex = [c * (1 if med(zs[ref]) > 0 else -1) for c in zworld(ref)]
    print(f"; {side}: flex axis from {ref}", file=sys.stderr)
    for f in "1234":
        chain = [f"bip01_{side}_finger{f}", f"bip01_{side}_finger{f}1", f"bip01_{side}_finger{f}2"]
        for b in chain:
            d = vdot(zworld(b), flex)
            if abs(d) >= 0.7:
                out[b] = (0.0, 0.0, 1.0 if d > 0 else -1.0)
            else:  # the joint's z is not its hinge: the flex axis itself, in the bone's frame
                M = W[sk["id"][b]]
                out[b] = tuple(round(vdot(M[r][:3], flex), 3) for r in range(3))
            print(f"; {b}: parallel to the finger's flex axis {d:+.2f}, median bend {math.degrees(med(zs[b])):+.0f}",
                  file=sys.stderr)
    for b in [f"{side}_finger0", f"{side}_finger01", f"{side}_finger02"]:
        a = vnorm(rv[b])
        out[b] = tuple(round(x, 3) for x in a)
        print(f"; {b}: mean rotation axis {out[b]}", file=sys.stderr)
for b in fingers:
    print(f"{b:20s} = {out[b][0]:g}, {out[b][1]:g}, {out[b][2]:g}")
