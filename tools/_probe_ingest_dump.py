"""临时探针：一键接入产物的深度体检。

对 .vmesh（+ 可选 .vskel）dump：
  1. 骨表：名字 / parent / restLocal 平移 / 世界 rest 平移（沿父链累乘）
  2. 每个子网格：顶点 AABB / 关节权重直方图（下标→骨名）/ morph 顶点数
  3. 交叉验证：子网格 bind 几何中心 vs 其主权重骨的世界 rest 位置

用途：定位 anime-girl 两个产物（retarget 版 / rerig 版）渲染异常的根因。

格式见 assetio/MeshFormat.cpp / SkelFormat.cpp（均为列主序 mat4）。
"""
import struct
import sys

def mat_from_flat(m):
    """列主序 flat16 -> 行视图（M[r][c] = m[c*4+r]）"""
    return [[m[c * 4 + r] for c in range(4)] for r in range(4)]

def mat_mul(A, B):
    """C = A*B（glm 列主序语义：C*v = A*(B*v)）"""
    C = [[0.0] * 4 for _ in range(4)]
    for r in range(4):
        for c in range(4):
            C[r][c] = sum(A[r][k] * B[k][c] for k in range(4))
    return C

def mat_apply(M, p):
    x, y, z = p
    return (M[0][0]*x + M[0][1]*y + M[0][2]*z + M[0][3],
            M[1][0]*x + M[1][1]*y + M[1][2]*z + M[1][3],
            M[2][0]*x + M[2][1]*y + M[2][2]*z + M[2][3])

def read_mat4(buf, off):
    return mat_from_flat(struct.unpack_from("<16f", buf, off))

# ---------------- vmesh ----------------
def load_vmesh(path):
    buf = open(path, "rb").read()
    assert buf[:8] == b"VNMESH\x1a\x00"
    ver, flags, src_hash, sec_count, _res = struct.unpack_from("<IIQII", buf, 8)
    secs = {}
    for i in range(sec_count):
        e = 32 + i * 32
        sid, sver, crc, _r, off, size = struct.unpack_from("<IIIIQQ", buf, e)
        secs[sid] = (off, size, sver)

    strs = []
    off, size, _ = secs[5]
    n = struct.unpack_from("<I", buf, off)[0]
    p = off + 4
    for _ in range(n):
        ln = struct.unpack_from("<I", buf, p)[0]; p += 4
        strs.append(buf[p:p + ln].decode("utf-8", "replace")); p += ln

    model = {"strs": strs, "flags": flags, "secs": secs}

    # MESH 区块
    if 1 in secs:
        moff, msize, mver = secs[1]
        _v, sub_n, vsize, idx16 = struct.unpack_from("<IIII", buf, moff)
        subs = []
        for i in range(sub_n):
            e = moff + 16 + i * 112
            name, mat, vc, ic, ofsV, ofsI = struct.unpack_from("<IiiIII", buf, e)
            lo = struct.unpack_from("<3f", buf, e + 24)
            hi = struct.unpack_from("<3f", buf, e + 36)
            subs.append(dict(name=strs[name], mat=mat, vc=vc, ic=ic,
                             voff=moff + ofsV, ioff=moff + ofsI, lo=lo, hi=hi))
        model["submeshes"] = subs
        model["vsize"] = vsize
        model["idx16"] = idx16

    # SKEL 区块（内嵌）
    if 2 in secs:
        soff, ssize, _ = secs[2]
        p = soff
        _v, jn = struct.unpack_from("<II", buf, p); p += 8
        p += 64  # invMeshNode
        joints = []
        for _ in range(jn):
            ni, parent = struct.unpack_from("<Ii", buf, p); p += 8
            rest = read_mat4(buf, p); p += 64
            invb = read_mat4(buf, p); p += 64
            ext = read_mat4(buf, p); p += 64
            joints.append(dict(name=strs[ni], parent=parent, rest=rest, invBind=invb))
        topo_n = struct.unpack_from("<I", buf, p)[0]
        model["joints"] = joints
        model["topoCount"] = topo_n

    # SKELREF
    if 7 in secs:
        roff, rsize, _ = secs[7]
        ni = struct.unpack_from("<I", buf, roff)[0]
        model["skelRef"] = strs[ni] if ni < len(strs) else "?"

    # MORPH 区块存在性
    model["hasMorph"] = 6 in secs
    if model["hasMorph"]:
        model["morphBytes"] = secs[6][1]

    # 材质
    mats = []
    if 4 in secs:
        moff, msize, _ = secs[4]
        mat_ver, cnt = struct.unpack_from("<II", buf, moff)  # 区块内部版本才是 2
        p = moff + 8
        for _ in range(cnt):
            ni, ai, ari, nni, nri = struct.unpack_from("<IIIII", buf, p); p += 20
            p += 16 + 8 + 12 + 4
            if mat_ver >= 2:
                p += 8  # alphaMode + cutoff
            mats.append(dict(name=strs[ni], albedo=strs[ai], normal=strs[nni]))
        model["materials"] = mats
    return buf, model

def dump_weights(buf, model, sub, joints, top_k=6):
    """读一个子网格的全部顶点，统计关节权重直方图与 morph 统计。"""
    vc = sub["vc"]
    voff = sub["voff"]
    stride = model["vsize"]
    hist = {}
    wsum = {}
    pos_min = [1e30] * 3
    pos_max = [-1e30] * 3
    morph_v = 0
    for i in range(vc):
        base = voff + i * stride
        px, py, pz = struct.unpack_from("<3f", buf, base)
        for k in range(3):
            pos_min[k] = min(pos_min[k], (px, py, pz)[k])
            pos_max[k] = max(pos_max[k], (px, py, pz)[k])
        j4 = struct.unpack_from("<4I", buf, base + 32)
        w4 = struct.unpack_from("<4f", buf, base + 48)
        mb = struct.unpack_from("<I", buf, base + 88)[0]
        if mb != 0xFFFFFFFF:
            morph_v += 1
        for j, w in zip(j4, w4):
            if w > 1e-4:
                hist[j] = hist.get(j, 0) + w
                wsum[j] = wsum.get(j, 0) + 1
    center = [(pos_min[k] + pos_max[k]) * 0.5 for k in range(3)]
    return dict(hist=hist, wsum=wsum, lo=pos_min, hi=pos_max, center=center,
                morph_v=morph_v)

def world_rest(joints):
    """算每根骨的世界 rest 平移。"""
    out = [None] * len(joints)
    def walk(i):
        if out[i] is not None: return out[i]
        j = joints[i]
        if j["parent"] < 0:
            w = j["rest"]
        else:
            w = mat_mul(walk(j["parent"]), j["rest"])
        out[i] = w
        return w
    for i in range(len(joints)): walk(i)
    return out

# ---------------- vskel ----------------
def load_vskel(path):
    buf = open(path, "rb").read()
    assert buf[:8] == b"VNSKEL\x1a\x00", "不是 vskel"
    ver, flags, src_hash, chunk_count, _res = struct.unpack_from("<IIQII", buf, 8)
    chunks = {}
    for i in range(chunk_count):
        e = 32 + i * 32
        cid, cver, crc, _r, off, size = struct.unpack_from("<IIIIQQ", buf, e)
        chunks[cid] = (off, size)

    strs = []
    off, size = chunks[3]
    n = struct.unpack_from("<I", buf, off)[0]
    p = off + 4
    for _ in range(n):
        ln = struct.unpack_from("<I", buf, p)[0]; p += 4
        strs.append(buf[p:p + ln].decode("utf-8", "replace")); p += ln

    skel = {"flags": flags, "strs": strs}
    off, size = chunks[1]
    p = off
    jn = struct.unpack_from("<I", buf, p)[0]; p += 4
    p += 8  # digest u64
    p += 64 + 64  # invMeshNode + skeletonToEngine
    joints = []
    for _ in range(jn):
        ni, parent = struct.unpack_from("<Ii", buf, p); p += 8
        rest = read_mat4(buf, p); p += 64
        invb = read_mat4(buf, p); p += 64
        ext = read_mat4(buf, p); p += 64
        joints.append(dict(name=strs[ni], parent=parent, rest=rest, invBind=invb))
    skel["joints"] = joints
    if 2 in chunks:
        off, size = chunks[2]
        p = off
        sn = struct.unpack_from("<I", buf, p)[0]; p += 4
        socks = []
        for _ in range(sn):
            ni, bi = struct.unpack_from("<II", buf, p); p += 8
            loc = read_mat4(buf, p); p += 64
            socks.append(dict(name=strs[ni], bone=strs[bi]))
        skel["sockets"] = socks
    return skel

# ---------------- main ----------------
def main(path):
    vm = path
    print("=" * 100)
    print("MODEL:", vm)
    buf, model = load_vmesh(vm)
    print("flags=0x%x skelRef=%s hasMorphSection=%s%s" % (
        model["flags"], model.get("skelRef", "-"), model["hasMorph"],
        " (%d bytes)" % model["morphBytes"] if model["hasMorph"] else ""))

    # 骨表来源：内嵌 SKEL 或外部 vskel
    joints = model.get("joints")
    if model.get("skelRef"):
        import os
        root = os.path.dirname(os.path.dirname(os.path.abspath(vm)))
        # skelRef 是相对资产根的路径；资产根 = repo/assets
        cand = os.path.join(root, model["skelRef"].replace("/", os.sep))
        if not os.path.exists(cand):
            cand = os.path.join(os.path.dirname(os.path.abspath(vm)),
                                os.path.basename(model["skelRef"]))
        if os.path.exists(cand):
            skel = load_vskel(cand)
            joints = skel["joints"]
            print("骨架来源: %s (bones=%d sockets=%s)" % (
                model["skelRef"], len(joints),
                [s["name"] + "->" + s["bone"] for s in skel.get("sockets", [])] or "[]"))
        else:
            print("!! vskel 找不到: %s（用内嵌 %d 骨）" % (model["skelRef"], len(joints or [])))
    if joints is None:
        print("!! 没有任何骨表")
        return

    worlds = world_rest(joints)
    print("\n--- 骨链（%d 根，按层级缩进，括号=世界 rest 平移）---" % len(joints))
    children = {}
    for i, j in enumerate(joints):
        children.setdefault(j["parent"], []).append(i)
    def emit(i, depth):
        j = joints[i]
        w = worlds[i]
        print("%s[%2d] %-28s parent=%-3d world=(%7.3f,%7.3f,%7.3f)" % (
            "  " * depth, i, j["name"], j["parent"], w[0][3], w[1][3], w[2][3]))
        for c in children.get(i, []): emit(c, depth + 1)
    roots = [i for i, j in enumerate(joints) if j["parent"] < 0]
    for r in roots: emit(r, 0)

    subs = model.get("submeshes", [])
    print("\n--- 子网格权重分布 ---")
    for s in subs:
        st = dump_weights(buf, model, s, joints)
        hist = st["hist"]
        top = sorted(hist.items(), key=lambda kv: -kv[1])[:6]
        names = ["%s(w%.1f,n%d)" % (joints[j]["name"] if 0 <= j < len(joints) else "OOB#%d" % j,
                                    w, st["wsum"][j]) for j, w in top]
        oob = [j for j in hist if not (0 <= j < len(joints))]
        print("%-30s v=%-6d morph_v=%-6d center=(%7.3f,%7.3f,%7.3f)" % (
            s["name"], s["vc"], st["morph_v"], *st["center"]))
        print("%-30s 主骨: %s%s" % ("", " ".join(names),
              ("  !!越界骨: %s" % oob) if oob else ""))

if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "assets/models/characters/anime_girl_rerig.vmesh")
