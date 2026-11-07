"""把多个 UE 导出的动画 glb 合并进一个带网格的 base glb。

背景：UE 5.8 的 glTF 导出器一次只出一个 AnimSequence，而每个导出的文件
都**自带整份预览网格**（22 MB × 20 = 440 MB，其中 99% 是重复的）。
glTF 的 animation 数据本身很小（267 通道 × 几十帧），所以这里做的是纯搬运：

  · 数据从各动画 glb 的 BIN 里按 accessor 取出，重打包成紧凑格式；
  · 追加到 base 的 BIN 末尾，新建 bufferView/accessor 指过去；
  · channel 的 `target.node` 按**节点名**重映射到 base 的下标
    （两个文件的节点顺序不保证一致，按下标搬会让动画错骨）；
  · 其余（网格、骨架、材质）一律用 base 的。

用法：
  py -3.12 tools/ue_export/merge_glb.py
"""
import json
import os
import struct
import sys

RAW = "E:/code/cpp/venn-engin/assets/ue/mannequin/raw"
BASE = os.path.join(RAW, "SKM_Manny_Simple.glb")
OUT = "E:/code/cpp/venn-engin/assets/ue/mannequin/SKM_Manny_Simple.glb"

# 导出顺序刻意与 UE 的目录一致：Idle → Walk 8 向 → Jog 8 向 → Jump 三段
ANIMS = ["MM_Idle"] + [
    "MF_Unarmed_Walk_" + d for d in
    ("Fwd", "Fwd_Left", "Left", "Bwd_Left", "Bwd", "Bwd_Right", "Right", "Fwd_Right")
] + [
    "MF_Unarmed_Jog_" + d for d in
    ("Fwd", "Fwd_Left", "Left", "Bwd_Left", "Bwd", "Bwd_Right", "Right", "Fwd_Right")
] + ["MM_Jump", "MM_Fall_Loop", "MM_Land"]

COMP_SIZE = {5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4}
TYPE_NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4,
              "MAT2": 4, "MAT3": 9, "MAT4": 16}


def read_glb(path):
    b = open(path, "rb").read()
    magic, ver, total = struct.unpack_from("<III", b, 0)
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


def write_glb(path, js, bin_):
    jb = json.dumps(js, separators=(",", ":")).encode("utf-8")
    jb += b" " * ((4 - len(jb) % 4) % 4)
    bb = bin_ + b"\0" * ((4 - len(bin_) % 4) % 4)
    total = 12 + 8 + len(jb) + (8 + len(bb) if bb else 0)
    out = struct.pack("<III", 0x46546C67, 2, total)
    out += struct.pack("<II", len(jb), 0x4E4F534A) + jb
    if bb:
        out += struct.pack("<II", len(bb), 0x004E4942) + bb
    os.makedirs(os.path.dirname(path), exist_ok=True)
    open(path, "wb").write(out)


def accessor_bytes(js, bin_, idx):
    """把 accessor 读成**紧凑**字节串（丢掉 byteStride 的填充）。"""
    acc = js["accessors"][idx]
    if "bufferView" not in acc:
        raise ValueError("accessor %d has no bufferView (sparse?)" % idx)
    bv = js["bufferViews"][acc["bufferView"]]
    ncomp = TYPE_NCOMP[acc["type"]]
    csize = COMP_SIZE[acc["componentType"]]
    elem = ncomp * csize
    stride = bv.get("byteStride") or elem
    base = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
    if stride == elem:
        return bin_[base:base + elem * acc["count"]]
    out = bytearray()
    for i in range(acc["count"]):
        o = base + i * stride
        out += bin_[o:o + elem]
    return bytes(out)


def add_armature_node(js):
    """把「mesh 节点 → 骨骼根」的怪结构改成标准 glTF 结构。

    UE 5.8 导出来的层级是：

        node0 (mesh, skin=0, identity)      ← mesh 节点是骨架的**父**
          └── node1 root → pelvis → …

    而 Blender / Maya（以及 glTF 生态的常规做法）是：

        Armature (+90°X)
          ├── root → pelvis → …             ← 骨骼
          └── Mesh (mesh, skin=0)           ← 网格与骨骼**平级**

    前者会让引擎的蒙皮公式 `invMeshNode * jointWorld * invBind` 里
    `invMeshNode` 把根轴的旋转重复抵消一次，结果是角色平躺 / 倒立
    （实测：先躺、再倒立，怎么调都不对）。

    这里插一个带 +90°X 的 `Armature` 当根，把 mesh 挪成它的子节点：
    骨骼与网格从此共用同一个祖先变换，和 Blender 资产走完全同一条路径。
    网格节点追加在数组**末尾**，已有节点下标（动画 channel 的 target）不变。
    """
    nodes = js["nodes"]
    mesh_idx = next((i for i, n in enumerate(nodes) if n.get("mesh") is not None), -1)
    if mesh_idx < 0:
        return False
    if any(n.get("name") == "Armature" for n in nodes):
        return False
    kids = nodes[mesh_idx].get("children", [])
    if len(kids) != 1:
        return False
    root_idx = kids[0]
    if nodes[root_idx].get("name") != "root":
        return False

    src = nodes[mesh_idx]
    new_mesh_idx = len(nodes)
    nodes.append({
        "name": "MannyMesh",
        "mesh": src["mesh"],
        "skin": src.get("skin", 0),
    })
    # 原 mesh 节点就地变成 Armature
    src.pop("mesh", None)
    src.pop("skin", None)
    src["name"] = "Armature"
    src["rotation"] = [0.7071067811865476, 0.0, 0.0, 0.7071067811865476]
    src["children"] = [root_idx, new_mesh_idx]
    return True


def main():
    base_js, base_bin = read_glb(BASE)
    buf = bytearray(base_bin)
    base_node = {n.get("name"): i for i, n in enumerate(base_js["nodes"])}

    if add_armature_node(base_js):
        print("inserted Armature (+90deg X) between mesh node and bone root")
        base_node = {n.get("name"): i for i, n in enumerate(base_js["nodes"])}

    base_js.setdefault("animations", [])
    kept, skipped = [], []
    for name in ANIMS:
        src = os.path.join(RAW, name + ".glb")
        if not os.path.exists(src):
            skipped.append(name)
            continue
        ajs, abin = read_glb(src)
        if not ajs.get("animations"):
            skipped.append(name)
            continue
        ganim = ajs["animations"][0]
        src_node = {n.get("name"): i for i, n in enumerate(ajs["nodes"])}
        # 源下标 → base 下标
        remap = {}
        for nm, si in src_node.items():
            if nm in base_node:
                remap[si] = base_node[nm]

        # 每个源 accessor 只搬一次（sampler 之间可能共用）
        acc_cache = {}
        new_samplers = []
        for sm in ganim["samplers"]:
            sampler = {}
            for key in ("input", "output"):
                si = sm[key]
                if si not in acc_cache:
                    data = accessor_bytes(ajs, abin, si)
                    while len(buf) % 4:
                        buf.append(0)
                    bv_idx = len(base_js["bufferViews"])
                    base_js["bufferViews"].append(
                        {"buffer": 0, "byteOffset": len(buf),
                         "byteLength": len(data)})
                    buf += data
                    src_acc = ajs["accessors"][si]
                    nacc = {"bufferView": bv_idx, "byteOffset": 0,
                            "componentType": src_acc["componentType"],
                            "count": src_acc["count"],
                            "type": src_acc["type"]}
                    if "min" in src_acc:
                        nacc["min"] = src_acc["min"]
                    if "max" in src_acc:
                        nacc["max"] = src_acc["max"]
                    acc_cache[si] = len(base_js["accessors"])
                    base_js["accessors"].append(nacc)
                sampler[key] = acc_cache[si]
            if "interpolation" in sm:
                sampler["interpolation"] = sm["interpolation"]
            new_samplers.append(sampler)

        new_channels, dropped = [], 0
        for ch in ganim["channels"]:
            tgt = ch.get("target", {})
            si = tgt.get("node")
            if si not in remap:
                dropped += 1
                continue
            new_channels.append({"sampler": ch["sampler"],
                                 "target": {"node": remap[si],
                                            "path": tgt.get("path", "rotation")}})
        if not new_channels:
            skipped.append(name + "(no channel)")
            continue
        base_js["animations"].append({"name": name,
                                      "samplers": new_samplers,
                                      "channels": new_channels})
        kept.append("%s:%d" % (name, len(new_channels)))
        if dropped:
            print("WARN %s dropped %d channels" % (name, dropped))

    # buffer 长度要跟着改
    while len(buf) % 4:
        buf.append(0)
    base_js["buffers"][0]["byteLength"] = len(buf)
    write_glb(OUT, base_js, bytes(buf))

    print("kept %d anims: %s" % (len(kept), ", ".join(kept)))
    if skipped:
        print("skipped: %s" % ", ".join(skipped))
    print("out %s (%.1f MB)" % (OUT, os.path.getsize(OUT) / 1e6))
    return 0 if kept else 1


if __name__ == "__main__":
    sys.exit(main())
