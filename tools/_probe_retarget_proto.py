#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""世界增量重定向原型（Python 版，验证算法后再移植到 Ingest.cpp）。

思路：UE 动画的 R 轨道是「UE 骨架局部轴系下的绝对局部旋转」，
直抄到拓扑不同的目标骨架（23 骨简化链 / 312 骨源骨架）必然分叉。
重定向应该搬的是**每根骨相对自身 rest 的世界旋转增量**：

    D_ue(i,t) = W_ue(i,t) · W_ue_rest(i)^-1        （Y-up 世界系）
    D_z(i,t)  = C · D_ue · C^-1                     （共轭到 Z-up）
    W_ours(i,t) = D_z(i,t) · W_ours_rest(i)
    r_ours(i,t) = W_ours(parent,t)^-1 · W_ours(i,t)（target 父链反解）

输出：重定向后目标骨架 FK 的关键骨世界位置，判断姿势是否自然站立。
"""
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _probe_ingest_dump import load_vmesh                      # noqa: E402
from _probe_ue_fk import qmul, qinv, qrot, ang, axis_rot_x     # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PKG = os.path.join(ROOT, "assets", "ue", "mannequin", "ue_clips.json")
VMESH = os.path.join(ROOT, "assets", "models", "characters",
                      "anime_girl_rerig.vmesh")


def sample_q(times, vals, t):
    """线性 + 归一化（原型用 nlerp 足够；C++ 用引擎的 slerp）。"""
    n = len(times)
    if n == 0:
        return None
    if t <= times[0]:
        return tuple(vals[0:4])
    if t >= times[-1]:
        return tuple(vals[(n-1)*4:n*4])
    lo, hi = 0, n - 1
    while lo + 1 < hi:
        mid = (lo + hi) // 2
        if times[mid] <= t:
            lo = mid
        else:
            hi = mid
    f = (t - times[lo]) / max(1e-9, times[hi] - times[lo])
    a = vals[lo*4:lo*4+4]
    b = vals[hi*4:hi*4+4]
    q = tuple(a[k] + (b[k] - a[k]) * f for k in range(4))
    nn = math.sqrt(sum(x*x for x in q)) or 1.0
    return tuple(x / nn for x in q)


def main():
    pkg = json.load(open(PKG, encoding="utf-8"))
    rp = pkg["restPose"]
    names = [e["name"] for e in rp]
    idx = {n: i for i, n in enumerate(names)}
    parent = [idx.get(e["parent"], -1) if e["parent"] else -1 for e in rp]
    restR = [tuple(e["r"]) for e in rp]
    restT = [tuple(e["t"]) for e in rp]

    clip = next(c for c in pkg["clips"] if c["name"] == "MM_Idle")
    ueR = {}                      # bone -> (times, values)
    for tr in clip["tracks"]:
        if tr["path"] == 1 and tr["joint"] not in ueR:
            ueR[tr["joint"]] = (tr["times"], tr["values"])
    times = ueR["pelvis"][0]

    def ue_fk(t):
        """UE 全骨世界旋转（Y-up）。"""
        W = [None] * len(rp)
        P = [None] * len(rp)
        for i in range(len(rp)):
            q = sample_q(*ueR[names[i]], t) if names[i] in ueR else restR[i]
            p = parent[i]
            if p < 0:
                W[i] = q
                P[i] = restT[i]
            else:
                W[i] = qmul(W[p], q)
                P[i] = tuple(P[p][k] + qrot(W[p], restT[i])[k] for k in range(3))
        return W, P

    Wrest, _ = ue_fk(times[0])
    # 真正的 rest 世界旋转（用 restR 全链）
    RrestWorld = [None] * len(rp)
    for i in range(len(rp)):
        p = parent[i]
        RrestWorld[i] = restR[i] if p < 0 else qmul(RrestWorld[p], restR[i])

    # ---- 目标骨架 ----
    buf, m = load_vmesh(VMESH)
    J = m["joints"]
    from _probe_fk import mat3_to_quat, quat_to_mat3, compose_trs, mat_mul
    trestR = [mat3_to_quat(j["rest"]) for j in J]
    # 目标 rest 世界旋转（沿 target 父链累乘）
    TWrest = [None] * len(J)
    for i, j in enumerate(J):
        p = j["parent"]
        TWrest[i] = trestR[i] if p < 0 else qmul(TWrest[p], trestR[i])

    C = axis_rot_x(90)
    Ci = qinv(C)
    tnames = [j["name"] for j in J]

    print("UE 骨数=%d / target 骨数=%d / 帧数=%d" % (len(rp), len(J), len(times)))
    print("target 有 UE 对应名的骨: %d" % sum(n in idx for n in tnames))
    print("target 缺对应名的骨:", [n for n in tnames if n not in idx])

    for t in (0.0, times[len(times)//3], times[2*len(times)//3]):
        Wu, _ = ue_fk(t)
        # 世界增量共轭到 Z-up
        Dz = {}
        for n in tnames:
            if n not in idx:
                continue
            i = idx[n]
            D = qmul(Wu[i], qinv(RrestWorld[i]))
            Dz[n] = qmul(qmul(C, D), Ci)
        # 目标世界旋转 + 反解局部旋转（按 target topoOrder）
        TW = [None] * len(J)
        TR = [None] * len(J)
        for i, j in enumerate(J):
            p = j["parent"]
            n = tnames[i]
            Wo = qmul(Dz[n], TWrest[i]) if n in Dz else TWrest[i]
            TW[i] = Wo
            TR[i] = Wo if p < 0 else qmul(qinv(TW[p]), Wo)
        # FK 目标世界位置
        worlds = [None] * len(J)
        for i, j in enumerate(J):
            p = j["parent"]
            loc = compose_trs((j["rest"][0][3], j["rest"][1][3], j["rest"][2][3]),
                             TR[i])
            worlds[i] = mat_mul(worlds[p], loc) if p >= 0 else loc
        def pos(n):
            if n not in tnames:
                return None
            i = tnames.index(n)
            return (worlds[i][0][3], worlds[i][1][3], worlds[i][2][3])
        print("\nt=%.3f" % t)
        for n in ("pelvis", "head", "hand_l", "hand_r", "foot_l", "ball_l"):
            p = pos(n)
            if p:
                print("  %-10s (%7.3f,%7.3f,%7.3f)" % (n, *p))
        # 与静止帧比较
        restW = [None] * len(J)
        for i, j in enumerate(J):
            p = j["parent"]
            loc = compose_trs((j["rest"][0][3], j["rest"][1][3], j["rest"][2][3]),
                             trestR[i])
            restW[i] = mat_mul(restW[p], loc) if p >= 0 else loc
        worst = (0, "")
        for i, n in enumerate(tnames):
            a = (restW[i][0][3], restW[i][1][3], restW[i][2][3])
            b = (worlds[i][0][3], worlds[i][1][3], worlds[i][2][3])
            d = math.sqrt(sum((a[k]-b[k])**2 for k in range(3)))
            if d > worst[0]:
                worst = (d, n)
        print("  最大位移 %.3f m (%s)" % worst)


if __name__ == "__main__":
    main()
