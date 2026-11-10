#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""数值诊断：把 UE 动画包的 restPose 当作一棵真骨架做 FK，
判定 glb 原生 Y-up 空间里角色朝哪、以及 Y-up→Z-up 该用哪个根变换。

输出：
  · rest / MM_Idle 首帧下 head、pelvis、foot_l、hand_r 的世界位置
  · 对每个候选根变换 C，算变换后 head.z - foot.z（>0 = 正立）
  · 世界增量 D_frame0 = W(t0) · W(rest)^-1 的角度（姿势相对 rest 有多大）
"""
import json
import math

ROOT = r"E:\code\cpp\venn-engin"
PKG = ROOT + r"\assets\ue\mannequin\ue_clips.json"


def qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def qinv(q):
    return (-q[0], -q[1], -q[2], q[3])


def qrot(q, v):
    x, y, z, w = q
    # t = 2 * cross(q.xyz, v); v' = v + w*t + cross(q.xyz, t)
    tx = 2 * (y * v[2] - z * v[1])
    ty = 2 * (z * v[0] - x * v[2])
    tz = 2 * (x * v[1] - y * v[0])
    return (v[0] + w * tx + y * tz - z * ty,
            v[1] + w * ty + z * tx - x * tz,
            v[2] + w * tz + x * ty - y * tx)


def qmat(q):
    x, y, z, w = q
    n = math.sqrt(sum(t * t for t in q)) or 1
    x, y, z, w = x / n, y / n, z / n, w / n
    return [[1 - 2 * (y*y + z*z), 2*(x*y - w*z), 2*(x*z + w*y)],
            [2*(x*y + w*z), 1 - 2*(x*x + z*z), 2*(y*z - w*x)],
            [2*(x*z - w*y), 2*(y*z + w*x), 1 - 2*(x*x + y*y)]]


def matvec(M, v):
    return tuple(M[r][0]*v[0] + M[r][1]*v[1] + M[r][2]*v[2] for r in range(3))


def ang(q):
    return math.degrees(2 * math.acos(max(-1, min(1, abs(q[3])))))


def axis_rot_x(deg):
    r = math.radians(deg) / 2
    return (math.sin(r), 0.0, 0.0, math.cos(r))


def main():
    pkg = json.load(open(PKG, encoding="utf-8"))
    rp = pkg["restPose"]
    names = [e["name"] for e in rp]
    idx = {n: i for i, n in enumerate(names)}
    parent = []
    for e in rp:
        p = e["parent"]
        parent.append(idx.get(p, -1) if p is not None else -1)
    restR = [tuple(e["r"]) for e in rp]
    restT = [tuple(e["t"]) for e in rp]

    clip = next(c for c in pkg["clips"] if c["name"] == "MM_Idle")
    first = {}
    for t in clip["tracks"]:
        if t["path"] == 1 and t["joint"] not in first and t["times"]:
            first[t["joint"]] = tuple(t["values"][:4])

    def fk(localR):
        """返回每骨 (世界位置, 世界旋转四元数)。"""
        W = [None] * len(rp)
        P = [None] * len(rp)
        for i, e in enumerate(rp):
            p = parent[i]
            if p < 0:
                W[i] = localR[i]
                P[i] = restT[i]
            else:
                W[i] = qmul(W[p], localR[i])
                P[i] = tuple(P[p][k] + qrot(W[p], restT[i])[k] for k in range(3))
        return P, W

    Prest, Wrest = fk(restR)
    R0 = [first.get(n, restR[i]) for i, n in enumerate(names)]
    P0, W0 = fk(R0)

    watch = ["root", "pelvis", "spine_03", "head", "hand_r", "hand_l",
             "thigh_l", "foot_l", "ball_l"]
    print("=== glb 原生（Y-up）FK 世界位置 ===")
    print("%-12s %-28s %-28s" % ("bone", "rest", "MM_Idle t0"))
    for n in watch:
        if n not in idx:
            continue
        i = idx[n]
        print("%-12s (%7.3f,%7.3f,%7.3f)   (%7.3f,%7.3f,%7.3f)" %
              (n, *Prest[i], *P0[i]))

    print("\n=== 候选根变换 C 下的 head.z - foot.z（>0 = 正立）===")
    for deg in (90, -90, 180, 0):
        C = axis_rot_x(deg)
        M = qmat(C)
        h = matvec(M, Prest[idx["head"]])
        f = matvec(M, Prest[idx["foot_l"]])
        print("  C = 绕 X %+4d° : head=(%6.3f,%6.3f,%6.3f) foot=(%6.3f,%6.3f,%6.3f)  Δz=%+.3f" %
              (deg, *h, *f, h[2] - f[2]))

    print("\n=== 首帧相对 rest 的世界增量 D = W(t0)·W(rest)^-1 ===")
    for n in watch:
        if n not in idx:
            continue
        i = idx[n]
        D = qmul(W0[i], qinv(Wrest[i]))
        print("  %-12s %6.1f°" % (n, ang(D)))

    print("\n=== 首帧相对 rest 的局部增量 d = r_rest^-1 · r(t0) ===")
    for n in watch:
        if n not in idx:
            continue
        i = idx[n]
        d = qmul(qinv(restR[i]), R0[i])
        print("  %-12s %6.1f°" % (n, ang(d)))


if __name__ == "__main__":
    main()
