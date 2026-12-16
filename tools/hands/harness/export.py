r"""Input for the hands harness: a hands skeleton, the layer's settings from hud_hands.ltx and the local bone
transforms of HUD motions, frame by frame, as the engine's animation produces them (before any bone callback).
  python3 export.py <game root> <hud_hands.ltx> <out.bin> [omf filter...]
Binary, little endian. Header: u32 bones; per bone: i32 parent, 12 f32 bind local (rows i, j, k, c).
Settings: 5 f32 twist (share min, max, fade start, fade end (rad), weight); per side, finger, joint: 3 f32 flex
axis, f32 lo, f32 hi (rad), i32 bone; poses relaxed, grip, fist: per side, finger, joint f32 flex (rad); life: gain,
w0 (rad/s), damping, max (rad), speed max (m/s), finger length (m).
Then u32 motions; per motion: u32 name length, name, u32 frames, frames x bones x 12 f32 local transforms.
"""
import math
import struct
import sys

sys.path.insert(0, __import__("os").path.join(__import__("os").path.dirname(__file__), ".."))
from xrhands import GameFS, read_ogf, read_motions, local  # noqa: E402

root, ltx, out = sys.argv[1], sys.argv[2], sys.argv[3]
filters = sys.argv[4:] or ["wpn_hand_ak74_hud", "dev_hand_detector_1", "wpn_hand_pda", "dev_hand_bolt", "wpn_hand_pm_hud",
                           "wpn_hand_knife", "wpn_hand_other_hud"]

ini, sect = {}, None
for line in open(ltx, encoding="cp1251"):
    line = line.split(";")[0].strip()
    if line.startswith("["):
        sect = line[1:line.index("]")]
        ini[sect] = {}
    elif "=" in line and sect:
        k, v = line.split("=", 1)
        ini[sect][k.strip()] = v.strip()


def vec(s):
    return [float(x) for x in s.split(",")]


fs = GameFS(root)
sk = read_ogf(fs.read("meshes/anomaly_weapons/hands/wpn_hand_01.ogf"))
n = len(sk["bones"])
f = open(out, "wb")
f.write(struct.pack("<I", n))
for i in range(n):
    par = sk["parent"][i]
    f.write(struct.pack("<i", sk["id"][par] if par else -1))
    m = sk["bind"][i]
    f.write(struct.pack("<12f", *(m[r][c] for r in range(4) for c in range(3))))
H = ini["hud_hands"]
d2r = math.pi / 180
f.write(struct.pack("<5f", float(H["twist_share_min"]), float(H["twist_share_max"]), float(H["twist_fade_start"]) * d2r,
                    float(H["twist_fade_end"]) * d2r, float(H["twist_weight"])))
fingers = ["thumb", "index", "middle", "ring", "little"]
lo = [vec(H["limits_thumb_lo"])] + [vec(H["limits_finger_lo"])] * 4
hi = [vec(H["limits_thumb_hi"])] + [vec(H["limits_finger_hi"])] * 4
for s in "lr":
    for fi in range(5):
        for j in range(3):
            if fi == 0:
                b = f"{s}_finger0" + ["", "1", "2"][j]
            else:
                b = f"bip01_{s}_finger{fi}" + ["", "1", "2"][j]
            ax = vec(ini["hud_hands_curl"][b])
            f.write(struct.pack("<3f2fi", *ax, lo[fi][j] * d2r, hi[fi][j] * d2r, sk["id"][b]))
poses = [p for p in ("relaxed", "grip", "fist")]
for p in poses:
    P = ini["hud_hands_pose_" + p]
    for s in "lr":
        for fi in range(5):
            f.write(struct.pack("<3f", *(x * d2r for x in vec(P[f"{s}_{fingers[fi]}"]))))
f.write(struct.pack("<6f", float(H["life_gain"]), float(H["life_frequency"]) * 2 * math.pi, float(H["life_damping"]),
                    float(H["life_max"]) * d2r, float(H["life_speed_max"]), float(H["finger_length"])))
omfs = fs.names(lambda x: x.startswith("meshes/anomaly_weapons/hud_hands_animation/") and x.endswith(".omf")
                and any(t in x for t in filters))
mots = []
for o in omfs:
    for name, mot in read_motions(fs.read(o)).items():
        mots.append((o.split("/")[-1][:-4] + ":" + name, mot))
f.write(struct.pack("<I", len(mots)))
for name, mot in mots:
    nb = name.encode()
    f.write(struct.pack("<I", len(nb)) + nb + struct.pack("<I", mot["len"]))
    for fr in range(mot["len"]):
        for i in range(n):
            b = sk["bones"][i]
            m = local(mot, b, fr) if b in mot["bones"] else sk["bind"][i]
            f.write(struct.pack("<12f", *(m[r][c] for r in range(4) for c in range(3))))
f.close()
print(f"{len(mots)} motions, {sum(m['len'] for _, m in mots)} frames -> {out}")
