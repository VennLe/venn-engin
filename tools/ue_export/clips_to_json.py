#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 SKM_Manny_Simple.glb 里的 20 段 UE 动画提取成 JSON「动画包」。

为什么要有这个文件（2026-11-07，`--ingest-character` 的一部分）：
    AssetC（assetio 层）刻意不链接引擎库（Vulkan 依赖），读不了 glb；
    而「给任意新角色套 UE 动画」需要把 UE 的 clip 搬进新模型的骨架。
    所以把动画做成一个**中间包**：源头仍是 UE .uasset 导出的 glb（真资产，
    与引擎里跑的是同一份），跑一次这个脚本落成 JSON，AssetC 读包按骨名合并。

包格式（assets/ue/mannequin/ue_clips.json）：
    {
      "source": "...glb 的相对路径（溯源用）",
      "sourceHeight": 1.805,        ← Manny 的身高（米），比例补偿的基准
      "armature": {"rotation": [x,y,z,w]},   ← 骨架树根节点（Armature）的
                                               原生局部旋转；消费端把它与
                                               自身的 up 轴修正复合成根骨前缀
      "restPose": [                          ← 每骨 rest 局部 TRS（glb 原生，
        {"name": "pelvis", "parent": -1,       T 在父骨局部空间、R 是绝对
         "t": [0, 0.959, 0.023],               局部旋转 —— 采样器是"覆盖"
         "r": [x,y,z,w]}, ...]                 语义，消费骨架的 rest 旋转必须
      },                                       逐骨一致，直抄才语义正确）
      "clips": [
        { "name": "MM_Idle", "duration": 3.2,
          "tracks": [ { "joint": "pelvis", "path": 1, "step": false,
                        "times": [...], "values": [...] } ] }
      ]
    }
  · joint  = **骨名**（不是下标 —— 每具模型重定向后下标不同，名字才唯一）
  · path   = 与 assetio/引擎同值：0=T 1=R 2=S
  · values = 扁平 float 数组：T/S 是 xyz，R 是 (x,y,z,w) —— glTF 原生顺序
  · 坐标语义：**glb 原生局部空间**（Y-up 树）。消费端是 Z-up 世界时，负责
    做轴修正与根前缀（见 Ingest.cpp adoptUeClips / AutoRig.cpp 写骨架段）；
    engine 的 glb 直读路径保留整棵树，原生局部语义天然成立，无需转换。

用法：
    python tools/ue_export/clips_to_json.py
    python tools/ue_export/clips_to_json.py --glb <path> --out <path>
"""

import argparse
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
DEFAULT_GLB = os.path.join(ROOT, "assets", "ue", "mannequin",
                           "SKM_Manny_Simple.glb")
DEFAULT_OUT = os.path.join(ROOT, "assets", "ue", "mannequin",
                           "ue_clips.json")

COMP_SIZE = {5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4}
TYPE_NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4,
              "MAT2": 4, "MAT3": 9, "MAT4": 16}
PATH_ID = {"translation": 0, "rotation": 1, "scale": 2}


def read_glb(path):
    b = open(path, "rb").read()
    magic, _ver, _total = struct.unpack_from("<III", b, 0)
    if magic != 0x46546C67:
        raise ValueError("not a glb: " + path)
    off, js, bin_ = 12, None, b""
    while off < len(b):
        clen, ctype = struct.unpack_from("<II", b, off)
        off += 8
        if ctype == 0x4E4F534A:
            js = json.loads(b[off:off + clen].decode("utf-8"))
        elif ctype == 0x004E4942:
            bin_ = b[off:off + clen]
        off += clen
    return js, bin_


def accessor_elems(js, bin_, idx):
    """accessor → list of tuples（丢 byteStride 填充）。"""
    acc = js["accessors"][idx]
    if "bufferView" not in acc:
        raise ValueError("accessor %d has no bufferView (sparse?)" % idx)
    bv = js["bufferViews"][acc["bufferView"]]
    ncomp = TYPE_NCOMP[acc["type"]]
    csize = COMP_SIZE[acc["componentType"]]
    elem = ncomp * csize
    stride = bv.get("byteStride") or elem
    base = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
    fmt = "<" + {1: "b", 2: "H", 4: "f"}[csize] * ncomp
    out = []
    for i in range(acc["count"]):
        o = base + i * stride
        out.append(struct.unpack_from(fmt, bin_, o))
    return out, acc.get("interpolation", "LINEAR")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--glb", default=DEFAULT_GLB)
    ap.add_argument("--out", default=DEFAULT_OUT)
    a = ap.parse_args()

    js, bin_ = read_glb(a.glb)
    nodes = js.get("nodes", [])
    anims = js.get("animations", [])
    if not anims:
        print("glb 里没有 animation:", a.glb)
        return 2

    # 身高：skin 上蒙皮网格节点的世界包围。glb 的 asset 层没有身高，用
    # primitives 的 accessor min/max（POSITION）沿 Y 取 —— merge_glb 造的
    # 层级里 mesh 在 node0（identity），所以 accessor 的 min/max 就是
    # 模型空间的，而这份 glb 的网格在 Y-up 模型空间（Z-up 是引擎侧转换）。
    lo_y, hi_y = None, None
    for mesh in js.get("meshes", []):
        for prim in mesh.get("primitives", []):
            acc = js["accessors"][prim["attributes"]["POSITION"]]
            if "min" in acc and "max" in acc:
                lo_y = acc["min"][1] if lo_y is None else min(lo_y, acc["min"][1])
                hi_y = acc["max"][1] if hi_y is None else max(hi_y, acc["max"][1])
    height = round(hi_y - lo_y, 4) if lo_y is not None else 0.0

    # ---- 骨架 rest 数据（消费端做"rest 旋转照抄 + 根前缀"桥接的原料）----
    # parent 关系隐含在 nodes[].children 里，先全树建 parent 映射。
    parent_of = {}
    for ni, n in enumerate(nodes):
        for c in n.get("children", []):
            parent_of[c] = ni
    # 骨集 = 所有 skin 的 joints 并集（去重保序）。
    bone_idx = []
    seen = set()
    for sk in js.get("skins", []):
        for j in sk.get("joints", []):
            if j not in seen:
                seen.add(j)
                bone_idx.append(j)
    if not bone_idx:
        print("glb 里没有 skin/joints，restPose 跳过")
    bone_set = set(bone_idx)

    def quat_of(ni):
        r = nodes[ni].get("rotation")
        return [round(float(x), 7) for x in r] if r else [0.0, 0.0, 0.0, 1.0]

    def trans_of(ni):
        t = nodes[ni].get("translation")
        return [round(float(x), 6) for x in t] if t else [0.0, 0.0, 0.0]

    def name_of(ni):
        return nodes[ni].get("name", "node%d" % ni)

    rest_pose = []
    for ni in bone_idx:
        p = parent_of.get(ni, -1)
        rest_pose.append({
            "name": name_of(ni),
            # 骨集内的父骨名；根骨（父不在骨集）记 None。
            "parent": name_of(p) if p in bone_set else None,
            "t": trans_of(ni),
            "r": quat_of(ni),
        })

    # 根骨之上的祖先链旋转复合（Armature 层）。消费端把它与自己的
    # up 轴修正复合成根骨前缀 q_pref —— 见 Ingest.cpp adoptUeClips。
    arm_chain = [0.0, 0.0, 0.0, 1.0]
    roots = [ni for ni in bone_idx if parent_of.get(ni, -1) not in bone_set]
    if roots:
        chain = []
        p = parent_of.get(roots[0], -1)
        while p != -1:
            chain.append(p)
            p = parent_of.get(p, -1)
        for ni in reversed(chain):   # 场景根 → 骨架根：自顶向下复合
            qa = arm_chain
            qb = quat_of(ni)
            ax, ay, az, aw = qa
            bx, by, bz, bw = qb
            # 四元数乘法（Hamilton 积）：arm_chain = arm_chain * q_node
            arm_chain = [
                aw * bx + ax * bw + ay * bz - az * by,
                aw * by - ax * bz + ay * bw + az * bx,
                aw * bz + ax * by - ay * bx + az * bw,
                aw * bw - ax * bx - ay * by - az * bz,
            ]
    pkg_armature = {"rotation": [round(float(x), 7) for x in arm_chain]}

    clips = []
    for anim in anims:
        tracks = []
        duration = 0.0
        for ch in anim.get("channels", []):
            tgt = ch.get("target", {})
            ni = tgt.get("node")
            pth = tgt.get("path")
            if ni is None or pth not in PATH_ID:
                continue
            sm = anim["samplers"][ch["sampler"]]
            times, interp = accessor_elems(js, bin_, sm["input"])
            values, _ = accessor_elems(js, bin_, sm["output"])
            if interp == "CUBICSPLINE":
                # UE 导出不会出现；出现了宁可报错也不静默出坏动画
                raise ValueError("clip '%s' 用了 CUBICSPLINE，包格式不支持"
                                 % anim.get("name", "?"))
            name = nodes[ni].get("name", "node%d" % ni) if ni < len(nodes) \
                else "node%d" % ni
            flat = []
            for v in values:
                flat.extend(round(float(x), 6) for x in v)
            # times 是 SCALAR accessor → [(t,), ...]。别用 zip(times, range(0))
            # 这类写法：range(0) 恒空会把整包的关键帧时间戳抹成 []，
            # 消费端 n=min(times,values)=0 → 每条轨道 0 帧 → 采样器
            # 永远回落 rest（角色静止在绑姿，看起来像"动画坏了"）。
            keyn = len(values)
            stamps = [round(float(t[0]), 6) for t in times]
            if len(stamps) != keyn:
                raise ValueError(
                    "clip '%s' 骨 '%s' path=%s 时间轴 %d 帧 != 数值 %d 帧"
                    % (anim.get("name", "?"), name, pth, len(stamps), keyn))
            tracks.append({
                "joint": name,
                "path": PATH_ID[pth],
                "step": interp == "STEP",
                "times": stamps,
                "values": flat,
            })
            if times:
                duration = max(duration, float(times[-1][0]))
        clips.append({"name": anim.get("name", "clip%d" % len(clips)),
                      "duration": round(duration, 6),
                      "tracks": tracks})

    pkg = {"source": os.path.relpath(a.glb, ROOT).replace("\\", "/"),
           "sourceHeight": height,
           "armature": pkg_armature,
           "restPose": rest_pose,
           "clips": clips}
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w", encoding="utf-8") as f:
        json.dump(pkg, f, ensure_ascii=False, separators=(",", ":"))

    n_tr = sum(len(c["tracks"]) for c in clips)
    print("OK %d clips / %d tracks / sourceHeight=%s / restPose=%d / "
          "armature=%s -> %s"
          % (len(clips), n_tr, height, len(rest_pose),
             pkg_armature["rotation"], os.path.relpath(a.out, ROOT)))
    print("clip 名:", ", ".join(c["name"] for c in clips))
    return 0


if __name__ == "__main__":
    sys.exit(main())
