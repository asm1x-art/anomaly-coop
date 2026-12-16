r"""Reading first-person hands from the game files: archives (.db*), loose gamedata, OGF skeletons, OMF motions,
and the bone math the engine uses (xrCore _matrix/_quaternion conventions), all in plain Python.

  from xrhands import GameFS, read_ogf, read_motions, pose
  fs = GameFS("/path/to/game")                     # db/**.db* (mods later override), then loose gamedata/
  sk = read_ogf(fs.read("meshes/anomaly_weapons/hands/wpn_hand_01.ogf"))
  mots = read_motions(fs.read("meshes/anomaly_weapons/hands/wpn_hand_ak74.omf"))
  world = pose(sk, mots["wpn_ak74_idle"], frame=0)  # model-space matrices per bone, like CBoneInstance::mTransform

Matrices are 4x4 lists in xray layout: rows i, j, k, c; a point maps as v.x*i + v.y*j + v.z*k + c,
mul(A, B) applies B first, then A (CKinematics: child = parent * local).
"""
import glob
import math
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "gra"))
from db_list import table  # noqa: E402

try:
    import lzo
except ImportError:  # only needed for packed .omf/.ogf payloads
    lzo = None


class GameFS:
    def __init__(self, root):
        self.idx = {}
        for db in sorted(glob.glob(os.path.join(root, "db", "**", "*.db*"), recursive=True),
                         key=lambda p: ("/mods/" in p, p)):
            for name, real, packed, crc, off in table(db):
                self.idx[name] = ("db", db, real, packed, off)
        loose = os.path.join(root, "gamedata")
        for dp, _, files in os.walk(loose):
            for f in files:
                full = os.path.join(dp, f)
                self.idx[os.path.relpath(full, loose).replace("\\", "/").lower()] = ("file", full)

    def names(self, pred=lambda n: True):
        return sorted(n for n in self.idx if pred(n))

    def exists(self, name):
        return name.lower().replace("\\", "/") in self.idx

    def read(self, name):
        e = self.idx[name.lower().replace("\\", "/")]
        if e[0] == "file":
            with open(e[1], "rb") as f:
                return f.read()
        _, db, real, packed, off = e
        with open(db, "rb") as f:
            f.seek(off)
            raw = f.read(packed)
        if real == packed:
            return raw
        return lzo.decompress(raw, False, real)


def chunks(d, pos=0, end=None):
    end = len(d) if end is None else end
    out = {}
    while pos + 8 <= end:
        cid, size = struct.unpack_from("<II", d, pos)
        out.setdefault(cid & 0x7FFFFFFF, (pos + 8, size))
        pos += 8 + size
    return out


def zstr(d, p):
    e = d.index(b"\0", p)
    return d[p:e].decode("cp1251").lower(), e + 1


# ---- math in xray conventions --------------------------------------------------------------------------------------
def ident():
    return [[1.0, 0, 0, 0], [0, 1.0, 0, 0], [0, 0, 1.0, 0], [0, 0, 0, 1.0]]


def mul(A, B):
    """xray _matrix::mul_43(A, B): B first, then A."""
    R = [[0.0] * 4 for _ in range(4)]
    for r in range(4):
        b = B[r]
        for c in range(3):
            R[r][c] = A[0][c] * b[0] + A[1][c] * b[1] + A[2][c] * b[2] + (A[3][c] * b[3])
        R[r][3] = b[3]
    return R


def mk_xform(q, t):
    """_matrix::mk_xform(Q, V) (vector.h)."""
    x, y, z, w = q
    xx, yy, zz, xy, xz, yz, wx, wy, wz = x * x, y * y, z * z, x * y, x * z, y * z, w * x, w * y, w * z
    return [[1 - 2 * (yy + zz), 2 * (xy - wz), 2 * (xz + wy), 0.0],
            [2 * (xy + wz), 1 - 2 * (xx + zz), 2 * (yz - wx), 0.0],
            [2 * (xz - wy), 2 * (yz + wx), 1 - 2 * (xx + yy), 0.0],
            [t[0], t[1], t[2], 1.0]]


def set_hpb(h, p, b):
    """_matrix::setHPB."""
    _ch, _cp, _cb = math.cos(h), math.cos(p), math.cos(b)
    _sh, _sp, _sb = math.sin(h), math.sin(p), math.sin(b)
    cc, cs, sc, ss = _ch * _cb, _ch * _sb, _sh * _cb, _sh * _sb
    return [[cc - _sp * ss, -_cp * _sb, _sp * cs + sc, 0.0],
            [_sp * sc + cs, _cp * _cb, ss - _sp * cc, 0.0],
            [-_cp * _sh, _sp, _cp * _ch, 0.0],
            [0.0, 0.0, 0.0, 1.0]]


def inv43(M):
    """Inverse of a rigid 4x3 transform."""
    R = [[M[c][r] for c in range(3)] + [0.0] for r in range(3)]
    t = M[3]
    R.append([-(t[0] * R[0][c] + t[1] * R[1][c] + t[2] * R[2][c]) for c in range(3)] + [1.0])
    return R


def vdot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def vnorm(a):
    n = math.sqrt(vdot(a, a)) or 1.0
    return [a[0] / n, a[1] / n, a[2] / n]


# ---- OGF skeleton ---------------------------------------------------------------------------------------------------
def read_ogf(d):
    top = chunks(d)
    sk = {"bones": [], "parent": [], "bind": [], "limits": [], "jtype": [], "refs": []}
    if 13 not in top:
        return sk
    p, _ = top[13]
    n = struct.unpack_from("<I", d, p)[0]
    p += 4
    for _ in range(n):
        bn, p = zstr(d, p)
        par, p = zstr(d, p)
        p += 60  # Fobb
        sk["bones"].append(bn)
        sk["parent"].append(par)
    if 16 in top:
        p, _ = top[16]
        for _ in range(n):
            vers = struct.unpack_from("<I", d, p)[0]
            p += 4
            _, p = zstr(d, p)
            p += 112  # SBoneShape
            jt = struct.unpack_from("<I", d, p)[0]
            p += 4
            lim = [struct.unpack_from("<4f", d, p + 16 * i) for i in range(3)]
            p += 48 + 4 * 5 + (4 if vers > 0 else 0)
            rot = struct.unpack_from("<3f", d, p)
            t = struct.unpack_from("<3f", d, p + 12)
            p += 24 + 4 + 12
            m = set_hpb(-rot[1], -rot[0], -rot[2])
            m[3] = [t[0], t[1], t[2], 1.0]
            sk["bind"].append(m)
            sk["limits"].append([(l[0], l[1]) for l in lim])
            sk["jtype"].append(jt)
    if 24 in top:
        p, _ = top[24]
        cnt = struct.unpack_from("<I", d, p)[0]
        p += 4
        for _ in range(cnt):
            s, p = zstr(d, p)
            sk["refs"].append(s)
    elif 19 in top:
        p, _ = top[19]
        s, _ = zstr(d, p)
        sk["refs"] = [x.strip() for x in s.split(",") if x.strip()]
    sk["id"] = {b: i for i, b in enumerate(sk["bones"])}
    sk["children"] = [[j for j, pp in enumerate(sk["parent"]) if pp == b] for b in sk["bones"]]
    return sk


# ---- motions (OMF or the OGF's own) --------------------------------------------------------------------------------
def read_motions(d):
    """name -> {"len": frames, "bones": {bone: (qkeys, tkeys)}} with float quaternions (x,y,z,w) and translations."""
    top = chunks(d)
    p, _ = top[15]
    vers, nparts = struct.unpack_from("<HH", d, p)
    p += 4
    order = {}
    for _ in range(nparts):
        _, p = zstr(d, p)
        nb = struct.unpack_from("<H", d, p)[0]
        p += 2
        for _ in range(nb):
            bn, p = zstr(d, p)
            mi = struct.unpack_from("<I", d, p)[0]
            p += 4
            order[mi] = bn
    bones = [order[i] for i in range(len(order))]
    ms, msize = top[14]
    sub = chunks(d, ms, ms + msize)
    cnt = struct.unpack_from("<I", d, sub[0][0])[0]
    out = {}
    for m in range(cnt):
        p, _ = sub[m + 1]
        mname, p = zstr(d, p)
        n = struct.unpack_from("<I", d, p)[0]
        p += 4
        per = {}
        for b in bones:
            fl = d[p]
            p += 1
            if fl & 2:
                rk = [struct.unpack_from("<4h", d, p)]
                p += 8
            else:
                p += 4
                rk = [struct.unpack_from("<4h", d, p + 8 * i) for i in range(n)]
                p += 8 * n
            q = [tuple(c / 32767.0 for c in k) for k in rk]
            if fl & 1:
                p += 4
                if fl & 4:
                    tk = [struct.unpack_from("<3h", d, p + 6 * i) for i in range(n)]
                    p += 6 * n
                else:
                    tk = [struct.unpack_from("<3b", d, p + 3 * i) for i in range(n)]
                    p += 3 * n
                size = struct.unpack_from("<3f", d, p)
                init = struct.unpack_from("<3f", d, p + 12)
                p += 24
                t = [tuple(k[i] * size[i] + init[i] for i in range(3)) for k in tk]
            else:
                t = [struct.unpack_from("<3f", d, p)]
                p += 12
            per[b] = (q, t)
        out[mname] = {"len": n, "bones": per}
    return out


def local(mot, bone, frame):
    q, t = mot["bones"][bone]
    qq = q[frame % len(q)] if len(q) > 1 else q[0]
    tt = t[frame % len(t)] if len(t) > 1 else t[0]
    return mk_xform(qq, tt)  # Fquaternion from CKeyQR is not normalised by the engine either


def pose(sk, mot, frame, override=None):
    """Model-space matrices like CKinematics::Bone_Calculate (no callbacks). override(bone_index, M) may edit."""
    world = [None] * len(sk["bones"])

    def rec(i, parent):
        b = sk["bones"][i]
        L = local(mot, b, frame) if b in mot["bones"] else sk["bind"][i]
        world[i] = mul(parent, L)
        if override:
            override(i, world)
        for c in sk["children"][i]:
            rec(c, world[i])

    root = sk["parent"].index("")
    rec(root, ident())
    return world


def quat_of(M):
    """Inverse of mk_xform's rotation part (xray quaternion layout x, y, z, w)."""
    m = M
    tr = m[0][0] + m[1][1] + m[2][2]
    if tr > 0:
        s = math.sqrt(tr + 1.0) * 2
        w = 0.25 * s
        x = (m[2][1] - m[1][2]) / s
        y = (m[0][2] - m[2][0]) / s
        z = (m[1][0] - m[0][1]) / s
    elif m[0][0] > m[1][1] and m[0][0] > m[2][2]:
        s = math.sqrt(1.0 + m[0][0] - m[1][1] - m[2][2]) * 2
        w = (m[2][1] - m[1][2]) / s
        x = 0.25 * s
        y = (m[0][1] + m[1][0]) / s
        z = (m[0][2] + m[2][0]) / s
    elif m[1][1] > m[2][2]:
        s = math.sqrt(1.0 + m[1][1] - m[0][0] - m[2][2]) * 2
        w = (m[0][2] - m[2][0]) / s
        x = (m[0][1] + m[1][0]) / s
        y = 0.25 * s
        z = (m[1][2] + m[2][1]) / s
    else:
        s = math.sqrt(1.0 + m[2][2] - m[0][0] - m[1][1]) * 2
        w = (m[1][0] - m[0][1]) / s
        x = (m[0][2] + m[2][0]) / s
        y = (m[1][2] + m[2][1]) / s
        z = 0.25 * s
    return (x, y, z, w)


def twist_angle(q, a):
    """Swing-twist: angle (rad, -pi..pi) of the twist part of q about unit axis a."""
    p = q[0] * a[0] + q[1] * a[1] + q[2] * a[2]
    w = q[3]
    if w < 0:
        p, w = -p, -w
    return 2.0 * math.atan2(p, w)


def rot_angle(M):
    q = quat_of(M)
    return 2.0 * math.acos(min(1.0, abs(q[3])))
