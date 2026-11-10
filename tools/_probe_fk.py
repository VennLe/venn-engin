#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""离线 FK 体检：直接读 .vmesh 的 SKEL + ANIM，按引擎采样语义
（setRest 分解 restLocal → 轨道值覆盖 Pose 分量 → composeLocalTRS →
沿父链累乘）算出每根骨的世界位置，判断动画姿势是否合理。

用法：py -3.12 tools/_probe_fk.py <vmesh> [clipName]

判定：静止帧骨链应等于 restLocal 累乘（探针自检）；MM_Idle 各帧
pelvis/head/foot 的世界位置不应飞出静止帧附近 ±0.3 m。
"""
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _probe_ingest_dump import load_vmesh, mat_mul, mat_apply  # noqa: E402


# ---------- 四元数 / 矩阵工具（行视图 4x4，M[r][c]） ----------
def mat3_to_quat(M):
    m00, m01, m02 = M[0][0], M[0][1], M[0][2]
    m10, m11, m12 = M[1][0], M[1][1], M[1][2]
    m20, m21, m22 = M[2][0], M[2][1], M[2][2]
    tr = m00 + m11 + m22
    if tr > 0:
        s = math.sqrt(tr + 1.0) * 2
        w, x, y, z = 0.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s
    elif m00 > m11 and m00 > m22:
        s = math.sqrt(1.0 + m00 - m11 - m22) * 2
        w, x = (m21 - m12) / s, 0.25 * s
        y, z = (m01 + m10) / s, (m02 + m20) / s
    elif m11 > m22:
        s = math.sqrt(1.0 + m11 - m00 - m22) * 2
        w, x, y = (m02 - m20) / s, (m01 + m10) / s, 0.25 * s
        z = (m12 + m21) / s
    else:
        s = math.sqrt(1.0 + m22 - m00 - m11) * 2
        w, x, y, z = (m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25 * s
    n = math.sqrt(w * w + x * x + y * y + z * z) or 1.0
    return (x / n, y / n, z / n, w / n)


def quat_to_mat3(q):
    x, y, z, w = q
    n = math.sqrt(sum(v * v for v in q)) or 1.0
    x, y, z, w = x / n, y / n, z / n, w / n
    return [[1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
            [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
            [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)]]


def compose_trs(t, q):
    """glm: translate(T) * mat4_cast(q) * scale(1) —— 行视图"""
    R = quat_to_mat3(q)
    M = [[R[r][c] for c in range(3)] + [t[r]] for r in range(3)]
    M.append([0.0, 0.0, 0.0, 1.0])
    return M


def slerp(qa, qb, f):
    x, y, z, w = qa
    X, Y, Z, W = qb
    d = x * X + y * Y + z * Z + w * W
    if d < 0:
        X, Y, Z, W, d = -X, -Y, -Z, -W, -d
    if d > 0.9995:
        r = (x + (X - x) * f, y + (Y - y) * f, z + (Z - z) * f, w + (W - w) * f)
        n = math.sqrt(sum(v * v for v in r)) or 1.0
        return tuple(v / n for v in r)
    th = math.acos(max(-1.0, min(1.0, d)))
    s = math.sin(th)
    a, b = math.sin((1 - f) * th) / s, math.sin(f * th) / s
    return (x * a + X * b, y * a + Y * b, z * a + Z * b, w * a + W * b)


def sample(times, vals, t, ncomp, is_rot):
    """线性（旋转用 slerp）；端点钳制。vals 是扁平数组。"""
    n = len(times)
    if n == 0:
        return None
    if t <= times[0]:
        i0 = i1 = 0
        f = 0.0
    elif t >= times[-1]:
        i0 = i1 = n - 1
        f = 0.0
    else:
        lo, hi = 0, n - 1
        while lo + 1 < hi:
            mid = (lo + hi) // 2
            if times[mid] <= t:
                lo = mid
            else:
                hi = mid
        i0, i1 = lo, hi
        span = times[i1] - times[i0]
        f = 0.0 if span <= 0 else (t - times[i0]) / span
    a = vals[i0 * ncomp:(i0 + 1) * ncomp]
    b = vals[i1 * ncomp:(i1 + 1) * ncomp]
    if is_rot:
        return slerp(a, b, f)
    return tuple(a[k] + (b[k] - a[k]) * f for k in range(ncomp))


# ---------- ANIM 区块解析 ----------
def parse_anim(buf, model):
    off, size, _ = model["secs"][3]
    p = off
    ver, cn = struct.unpack_from("<II", buf, p)
    p += 8
    clips = {}
    for _ in range(cn):
        ni, tn = struct.unpack_from("<II", buf, p)
        p += 8
        dur = struct.unpack_from("<f", buf, p)[0]
        p += 4
        tracks = []
        for _ in range(tn):
            joint = struct.unpack_from("<i", buf, p)[0]
            path = buf[p + 4]
            p += 8
            k = struct.unpack_from("<I", buf, p)[0]
            p += 4
            times = list(struct.unpack_from("<%df" % k, buf, p))
            p += 4 * k
            vals = list(struct.unpack_from("<%df" % (4 * k), buf, p))
            p += 16 * k
            tracks.append(dict(joint=joint, path=path, times=times, vals=vals))
        clips[model["strs"][ni]] = dict(dur=dur, tracks=tracks)
    return clips


# ---------- FK ----------
def fk(joints, tracks_by_joint, t, overrides=None):
    """返回每根骨的世界矩阵（行视图）。overrides: {jointIdx: (T,R)} 调试用。"""
    n = len(joints)
    world = [None] * n
    for i, j in enumerate(joints):
        rest = j["rest"]
        T0 = (rest[0][3], rest[1][3], rest[2][3])
        R0 = mat3_to_quat(rest)
        T, R = T0, R0
        for tr in tracks_by_joint.get(i, []):
            # 落盘时每个 key 恒写 vec4（T/S 的 w 是 1.0 填充），
            # 所以步长恒 4；path=0 只取前 3 个分量。
            v = sample(tr["times"], tr["vals"], t, 4,
                       tr["path"] == 1)
            if v is None:
                continue
            if tr["path"] == 0:
                T = (v[0], v[1], v[2])
            elif tr["path"] == 1:
                R = (v[0], v[1], v[2], v[3])
        if overrides and i in overrides:
            T, R = overrides[i]
        local = compose_trs(T, R)
        par = j["parent"]
        world[i] = mat_mul(world[par], local) if (par >= 0 and par < i) else local
    return world


def pos(world, i):
    return (world[i][0][3], world[i][1][3], world[i][2][3])


WATCH = ["pelvis", "spine_01", "spine_03", "neck_01", "head", "head_top",
         "clavicle_l", "upperarm_l", "lowerarm_l", "hand_l",
         "thigh_l", "calf_l", "foot_l", "ball_l",
         "clavicle_r", "upperarm_r", "hand_r", "foot_r", "ball_r"]


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else \
        "assets/models/characters/anime_girl_rerig.vmesh"
    want = sys.argv[2] if len(sys.argv) > 2 else "MM_Idle"
    buf, model = load_vmesh(path)
    joints = model["joints"]
    clips = parse_anim(buf, model)
    print("文件: %s" % path)
    print("骨数=%d  clip 数=%d  skelRef=%s" %
          (len(joints), len(clips), model.get("skelRef", "(内嵌)")))
    print("clips:", ", ".join(list(clips)[:8]), "...")

    idx = {j["name"]: i for i, j in enumerate(joints)}
    watch = [(n, idx[n]) for n in WATCH if n in idx]
    if not watch:
        watch = [(j["name"], i) for i, j in enumerate(joints)][:20]

    # 静止帧（无轨道）自检
    restw = fk(joints, {}, 0.0)
    print("\n--- 静止帧（setRest）骨链世界位置 ---")
    for n, i in watch:
        print("  %-14s %s" % (n, "(%.3f, %.3f, %.3f)" % pos(restw, i)))

    if want not in clips:
        print("\n找不到 clip: %s" % want)
        return
    clip = clips[want]
    by = {}
    for tr in clip["tracks"]:
        by.setdefault(tr["joint"], []).append(tr)
    print("\n--- %s (dur=%.3f, %d tracks) ---" %
          (want, clip["dur"], len(clip["tracks"])))
    print("轨道覆盖骨:", ", ".join(
        joints[j]["name"] for j in sorted(by))[:400])

    print("\n%-6s | %-16s %-16s %-16s %-16s" %
          ("t", "pelvis", "head", "hand_l", "foot_l"))
    for t in (0.0, clip["dur"] * 0.25, clip["dur"] * 0.5, clip["dur"] * 0.75):
        w = fk(joints, by, t)
        def s(name):
            if name not in idx:
                return "-"
            return "(%.2f,%.2f,%.2f)" % pos(w, idx[name])
        print("%-6.3f | %-16s %-16s %-16s %-16s" %
              (t, s("pelvis"), s("head"), s("hand_l"), s("foot_l")))

    # 最大漂移：每根骨动画帧 vs 静止帧
    print("\n--- 各帧相对静止帧的最大位移 ---")
    for t in (0.0, clip["dur"] * 0.25, clip["dur"] * 0.5, clip["dur"] * 0.75):
        w = fk(joints, by, t)
        worst = (0.0, "")
        for i, j in enumerate(joints):
            a, b = pos(restw, i), pos(w, i)
            d = math.sqrt(sum((a[k] - b[k]) ** 2 for k in range(3)))
            if d > worst[0]:
                worst = (d, j["name"])
        print("  t=%.3f  最大位移 %.3f m  骨=%s" % (t, worst[0], worst[1]))


if __name__ == "__main__":
    main()
