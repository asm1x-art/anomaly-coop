r"""Wrist roll vs forearm-twist roll in the HUD hand animations, per motion (relative to the model's bind pose).
  python3 analyze_twist.py <game root> [omf name filter]
For each motion where the hand rolls more than 20 deg about the forearm axis: the share the twist bone takes
(least-squares slope twist/hand over frames), and the peak roll. Summary per side at the end.
"""
import math
import sys
from xrhands import GameFS, read_ogf, read_motions, local, mul, inv43, quat_of, twist_angle, vnorm

root = sys.argv[1]
flt = sys.argv[2] if len(sys.argv) > 2 else ""
fs = GameFS(root)
sk = read_ogf(fs.read("meshes/anomaly_weapons/hands/wpn_hand_01.ogf"))
B = {b: sk["bind"][sk["id"][b]] for b in sk["bones"]}
omfs = fs.names(lambda n: n.startswith("meshes/anomaly_weapons/hud_hands_animation/") and n.endswith(".omf") and flt in n)
summary = {"l": [], "r": []}
peak_hist = {"l": [0] * 19, "r": [0] * 19}
for o in omfs:
    try:
        mots = read_motions(fs.read(o))
    except Exception as e:  # noqa
        print("skip", o, e)
        continue
    for mn, mot in mots.items():
        for s in "lr":
            hb, tb = f"{s}_hand", f"{s}_forearm_twist"
            if hb not in mot["bones"] or tb not in mot["bones"]:
                continue
            a = vnorm(B[hb][3][:3])
            H0i, T0i = inv43(B[hb]), inv43(B[tb])
            xs, ys = [], []
            for f in range(mot["len"]):
                th = twist_angle(quat_of(mul(local(mot, hb, f), H0i)), a)
                tt = twist_angle(quat_of(mul(local(mot, tb, f), T0i)), a)
                xs.append(th)
                ys.append(tt)
            peak = max(abs(x) for x in xs)
            peak_hist[s][min(18, int(math.degrees(peak) // 10))] += 1
            if math.degrees(peak) < 20:
                continue
            sxx = sum(x * x for x in xs)
            share = sum(x * y for x, y in zip(xs, ys)) / sxx if sxx else 0
            summary[s].append((share, math.degrees(peak), o.split("/")[-1], mn))
for s in "lr":
    v = sorted(summary[s])
    if not v:
        continue
    n = len(v)
    q = lambda p: v[min(n - 1, int(p * n))][0]
    print(f"{s}: motions with hand roll > 20 deg: {n}; twist share p10 {q(.1):.2f} p25 {q(.25):.2f} median {q(.5):.2f} "
          f"p75 {q(.75):.2f} p90 {q(.9):.2f}; share < 0.25: {sum(1 for x in v if x[0] < .25)} ({100 * sum(1 for x in v if x[0] < .25) // n}%)")
    print(f"   peak roll histogram (10 deg bins, all motions): {peak_hist[s]}")
    print("   largest rolls:", [(round(p), m, round(sh, 2)) for sh, p, _, m in sorted(v, key=lambda x: -x[1])[:6]])
