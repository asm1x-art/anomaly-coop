r"""Checks the harness output (harness.cpp) against the animation alone, with this file's own math (xrhands.py),
not the engine's: off = the plain animation; twist mode moves only the twist bones, only about the forearm, and
brings their roll into the configured share of the hand's roll; poses reach their flex; nothing leaves the limits;
no NaN.
  python3 verify.py <game root> <hud_hands.ltx> <in.bin> <out.bin>
"""
import math
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from xrhands import mul, inv43, quat_of, twist_angle, vnorm, ident  # noqa: E402

_, _, ltx, fin, fout = sys.argv[:5]
D = 180 / math.pi
ini, sect = {}, None
for line in open(ltx, encoding="cp1251"):
    line = line.split(";")[0].strip()
    if line.startswith("["):
        sect = line[1:line.index("]")]
        ini[sect] = {}
    elif "=" in line and sect:
        k, v = line.split("=", 1)
        ini[sect][k.strip()] = v.strip()
H = ini["hud_hands"]
smin, smax = float(H["twist_share_min"]), float(H["twist_share_max"])
fade0 = float(H["twist_fade_start"]) / D


def rd(f, fmt):
    return struct.unpack(fmt, f.read(struct.calcsize(fmt)))


def mat(v):
    return [[v[0], v[1], v[2], 0.0], [v[3], v[4], v[5], 0.0], [v[6], v[7], v[8], 0.0], [v[9], v[10], v[11], 1.0]]


fi = open(fin, "rb")
nb = rd(fi, "<I")[0]
parent, bind = [], []
for _ in range(nb):
    parent.append(rd(fi, "<i")[0])
    bind.append(mat(rd(fi, "<12f")))
rd(fi, "<5f")
joints = []  # (side, finger, joint, axis, lo, hi, bone)
for s in range(2):
    for f in range(5):
        for j in range(3):
            v = rd(fi, "<3f2fi")
            joints.append((s, f, j, vnorm(v[:3]), v[3], v[4], v[5]))
poses = [[[list(rd(fi, "<3f")) for f in range(5)] for s in range(2)] for p in range(3)]
rd(fi, "<6f")  # life settings (the harness simulates the spring itself)
nm = rd(fi, "<I")[0]
fo = open(fout, "rb")
nm2, nmodes = rd(fo, "<II")
assert nm == nm2
ARM = {0: (3, 4, 5), 1: (24, 25, 26)}
TWIST = {4, 25}
FINGER = {j[6] for j in joints}
MODES = [("off", None, 0), ("twist", None, 0), ("relaxed", 0, 1.0), ("grip 0.5", 1, 0.5), ("twist+grip", 1, 1.0),
         ("fist+life 34deg", 2, 1.0)]


def roll(Fm, Bm, B0, a):
    Fi = inv43(Fm)
    return twist_angle(quat_of(mul(mul(Fi, Bm), inv43(B0))), a)


def flex(Pm, Bm, b, a):
    return twist_angle(quat_of(mul(inv43(bind[b]), mul(inv43(Pm), Bm))), a)


def diff(A, B):
    return max(abs(A[r][c] - B[r][c]) for r in range(4) for c in range(3))


stats = {"frames": 0, "off_err": 0.0, "nan": 0, "other_bones_moved": 0.0, "twist_axis_moved": 0.0,
         "band_viol": 0.0, "inside_changed": 0.0, "pose_err": 0.0, "grip_err": 0.0, "limit_viol": 0.0,
         "jump_extra": 0.0}
share_before, share_after = [], []
per_motion = []
for m in range(nm):
    ln = rd(fi, "<I")[0]
    name = fi.read(ln).decode()
    frames = rd(fi, "<I")[0]
    ln2 = rd(fo, "<I")[0]
    assert fo.read(ln2).decode() == name
    assert rd(fo, "<I")[0] == frames
    xs, ya, yb = {0: [], 1: []}, {0: [], 1: []}, {0: [], 1: []}
    for fr in range(frames):
        loc = [mat(rd(fi, "<12f")) for _ in range(nb)]
        # reference: the plain hierarchy, in Python
        W = [None] * nb
        for b in range(nb):  # parents precede children in this skeleton
            W[b] = mul(W[parent[b]] if parent[b] >= 0 else ident(), loc[b])
        out = []
        for md in range(nmodes):
            Ms = [mat(rd(fo, "<12f")) for _ in range(nb)]
            rd(fo, "<6f")
            for M in Ms:
                for r in M:
                    if any(x != x or abs(x) > 1e6 for x in r):
                        stats["nan"] += 1
            out.append(Ms)
        stats["frames"] += 1
        off, tw = out[0], out[1]
        stats["off_err"] = max(stats["off_err"], max(diff(off[b], W[b]) for b in range(nb)))
        # twist: only the twist bones change, their position and the forearm axis stay
        stats["other_bones_moved"] = max(stats["other_bones_moved"],
                                         max(diff(tw[b], off[b]) for b in range(nb) if b not in TWIST))
        for s, (fa, tb, hb) in ARM.items():
            a = vnorm(bind[hb][3][:3])
            hr = roll(off[fa], off[hb], bind[hb], a)
            t0 = roll(off[fa], off[tb], bind[tb], a)
            t1 = roll(tw[fa], tw[tb], bind[tb], a)
            # the twist bone keeps its place and its swing: in the forearm's frame it turns about its own image of
            # the forearm axis only, so where that axis points stays
            def swing_dir(M):
                R = mul(mul(inv43(M[fa]), M[tb]), inv43(bind[tb]))
                return [sum(a[k] * R[k][c] for k in range(3)) for c in range(3)]
            d0, d1 = swing_dir(off), swing_dir(tw)
            stats["twist_axis_moved"] = max(stats["twist_axis_moved"], max(abs(off[tb][3][c] - tw[tb][3][c]) for c in range(3)),
                                            max(abs(d0[c] - d1[c]) for c in range(3)))
            if abs(hr) <= fade0:
                lo, hi = sorted((hr * smin, hr * smax))
                v = max(0.0, lo - t1, t1 - hi)
                stats["band_viol"] = max(stats["band_viol"], v * D)
                if lo <= t0 <= hi:
                    stats["inside_changed"] = max(stats["inside_changed"], abs(t1 - t0) * D)
            xs[s].append(hr)
            ya[s].append(t0)
            yb[s].append(t1)
        # poses
        for (s, f, j, a, lo, hi, b) in joints:
            fa = flex(off[parent[b]], off[b], b, a)
            fr_ = flex(out[2][parent[b]], out[2][b], b, a)
            want = min(max(poses[0][s][f][j], min(lo, fa)), max(hi, fa))
            stats["pose_err"] = max(stats["pose_err"], abs(fr_ - want) * D)
            fg = flex(out[3][parent[b]], out[3][b], b, a)
            want = min(max(fa + 0.5 * (poses[1][s][f][j] - fa), min(lo, fa)), max(hi, fa))
            stats["grip_err"] = max(stats["grip_err"], abs(fg - want) * D)
            fl = flex(out[5][parent[b]], out[5][b], b, a)
            v = max(0.0, min(lo, fa) - fl, fl - max(hi, fa))
            stats["limit_viol"] = max(stats["limit_viol"], v * D)
        for md in (2, 3, 5):
            stats["other_bones_moved"] = max(stats["other_bones_moved"],
                                             max(diff(out[md][b], off[b]) for b in range(nb)
                                                 if b not in FINGER and parent[b] not in FINGER))
    for s in range(2):
        # frame-to-frame jumps of the twist roll beyond what the animation itself does
        for i in range(1, len(yb[s])):
            w = lambda d: (d + math.pi) % (2 * math.pi) - math.pi
            extra = abs(w(yb[s][i] - yb[s][i - 1])) - abs(w(ya[s][i] - ya[s][i - 1]))
            dh = abs(w(xs[s][i] - xs[s][i - 1]))
            stats["jump_extra"] = max(stats["jump_extra"], (extra - smax * dh) * D)
        if max(abs(x) for x in xs[s]) * D > 20:
            sxx = sum(x * x for x in xs[s])
            share_before.append(sum(x * y for x, y in zip(xs[s], ya[s])) / sxx)
            share_after.append(sum(x * y for x, y in zip(xs[s], yb[s])) / sxx)

print(f"motions {nm}, frames {stats['frames']}")
print(f"off vs plain animation (Python): max diff {stats['off_err']:.2e}")
print(f"NaN/inf values: {stats['nan']}")
print(f"bones outside the layer's reach moved by: {stats['other_bones_moved']:.2e}")
print(f"twist bone position / swing moved by: {stats['twist_axis_moved']:.2e}")
print(f"twist roll outside [{smin}, {smax}] x hand roll (|hand roll| <= fade start): max {stats['band_viol']:.3f} deg")
print(f"twist roll changed where the animation was already inside: max {stats['inside_changed']:.3f} deg")
print(f"twist roll frame-to-frame jump beyond the animation's own (+ share_max x hand step): max "
      f"{stats['jump_extra']:.2f} deg")
for nm_, v in (("before", share_before), ("after", share_after)):
    v = sorted(v)
    n = len(v)
    print(f"twist share {nm_}: arms rolling > 20 deg {n}, under 0.25: {sum(1 for x in v if x < .25)} "
          f"({100 * sum(1 for x in v if x < .25) / n:.0f}%), p10 {v[n // 10]:.2f} median {v[n // 2]:.2f} p90 {v[9 * n // 10]:.2f}")
print(f"pose 'relaxed' w=1: max flex error {stats['pose_err']:.3f} deg")
print(f"pose 'grip' w=0.5: max flex error {stats['grip_err']:.3f} deg")
print(f"pose 'fist' + 34 deg life: max flex outside the limits {stats['limit_viol']:.3f} deg")
