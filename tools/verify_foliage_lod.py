#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P1 · 植被 LOD 链 + 草距离减面 端到端验收。

背景
====
上一轮（#613/#614）给草接了光照、给树/灌木加了风，但**植被仍然没有 LOD**：
`AssetManager::buildBuiltinLods` 只认 sphere / cylinder，五种植被形状落进
`else break` → 链停在 1 级 → **撒多少株都是满细节**。

而规模层实测（docs/scale_evidence_2026-12-11.md）的结论是：**LOD 是唯一
在规模下真省 GPU 的手段**（三角形 -95~98%、GPU -28~35%；MDI 提交数成立但
CPU record 只 -7.4%、Hi-Z 剔得掉省不下、Bindless 负收益）。植被是最大的
受益者 —— 同一份高模被画上千遍。

本轮做两件事：
  ① 五个生成函数接 `FoliageLod`，按级**重新生成**（不是顶点聚类减面）；
     `buildBuiltinLods` 加植被 / 岩石分支。
  ② 草的距离 LOD 从"只减实例数"扩成"同时减面数"（索引缓冲里放 4/2/1 段
     三档，按距离选 firstIndex/indexCount，**仍然每片草地一次 draw call**）。

验什么
======
A 静态契约：五个生成函数都接 `FoliageLod`；`buildBuiltinLods` 覆盖五种形状；
  草通道按 `m_lodFirst/m_lodCount` 选段；岩石不写风锚定度。
B CPU 自检（`--selftest=hairfur`）：`FOLIAGE-LOD-TOTAL fail=0`，
  五条三角形阶梯逐级递减、每级至少省 15%。
C 真场景 LOD 链：五种形状各摆一排 → `LOD-BUILD` 每种都 ≥2 级且三角形递减；
  `LOD-STATS` 里 l1/l2/l3 真的有人。
D 强制层级省面：`MYVK_LOD_FORCE=2` → 提交三角形数显著低于默认。
E 草距离减面：同一片草地、相机近/远两轮 → `GRASS-GPU ... tris=` 近 > 远，
  且两轮 **drawCalls 都 == 1**（减面靠索引段而不是拆成多次绘制）。

⚠ 纪律：不改任何既有 verify_*.py 判据、不新增自检套件（verify_grass_gpu
  断言套件数仍为 20）、GUI 验证串行跑（kill_stale_editors 会无差别杀实例）。

用法：
    python tools/verify_foliage_lod.py
    python tools/verify_foliage_lod.py --only ABC
"""

import argparse
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import verify_flags as F                                       # noqa: E402
from verify_add_menu import kill_stale_editors                 # noqa: E402

BIN = F.BIN
ASSETS = F.ASSETS
EDITOR = F.EDITOR
SRC_SCENE = F.SRC_SCENE
PROBE_REL = "scenes/_foliagelod_probe.json"
PROBE = os.path.join(ASSETS, PROBE_REL)

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


# ---------------------------------------------------------------- 夹具
# 五种形状各摆一排。距离跨度取得很宽（2 m ~ 160 m）：LOD 是按**包围球屏幕
# 占高比**选层的（阈值 1.0 / 0.25 / 0.10 / 0.04），不同形状的包围球半径差
# 一个量级，算准每级的距离没有意义 —— 宽跨度保证每种形状都有人落到低级。
SHAPES = [
    ("grass",  0.60, 0),
    ("flower", 0.60, 0),
    ("bush",   2.00, 0),
    ("tree",   2.00, 0),
    ("rock",   1.20, 7),
]
DISTANCES = [2.0, 6.0, 14.0, 30.0, 60.0, 110.0, 160.0]
CAM = "0,0,1.6,180,0"          # 站在原点朝 +X 平视（yaw=180° → forward=+X）


def make_material():
    # 薄片（草叶 / 花瓣 / 叶卡）必须 doubleSided，否则背面被剔掉。
    return {
        "kind": "procedural", "name": "mat_foliagelod",
        "baseColor": [0.35, 0.62, 0.25, 1.0],
        "metallic": 0.0, "roughness": 0.75,
        "normalScale": 1.0, "ao": 1.0,
        "emissive": [0.0, 0.0, 0.0], "doubleSided": True,
        "alphaBlend": False,
    }


def write_probe():
    """五种形状 × 7 个距离。同一形状**共用同一颗网格**（真实引擎里的常见
    形态：一条 LOD 链服务几十个实例）。"""
    ents = []
    for shape, size, seed in SHAPES:
        mesh = {"kind": "builtin", "shape": shape, "size": size,
                "name": "fol_%s" % shape}
        if seed:
            mesh["seed"] = seed
        for i, d in enumerate(DISTANCES):
            ents.append({
                "name": "%s_%d" % (shape, i),
                "transform": {"position": [d, 0.0, 0.0],
                              "rotation": [0, 0, 0], "scale": [1, 1, 1]},
                "visible": True,
                "castShadow": False,
                "parent": -1,
                "mesh": json.loads(json.dumps(mesh)),
                "material": make_material(),
            })
    doc = {
        "version": 1,
        "generator": "verify_foliage_lod.py",
        "light": {"direction": [-0.45, -0.65, -0.62],
                  "color": [1.0, 0.98, 0.95], "intensity": 1.0,
                  "castsShadow": False, "ambientScale": 0.55},
        "entities": ents,
    }
    for base in (ASSETS, BIN):
        p = os.path.join(base, PROBE_REL)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            json.dump(doc, f, ensure_ascii=False, indent=1)
    return len(ents)


GRASS = {
    "enabled": True, "advanced": True,
    "count": 20000, "displayCount": 16000,
    "length": 0.35, "roughness": 0.90,
    "rootDiameter": 0.006, "tipDiameter": 0.0004,
    "brownian": 0.0,          # 冻结风：两轮只有距离不同
    "damping": 0.62,
    "childType": 1, "childBridge": 0.55,
    "jitterLength": 0.38, "jitterYaw": 0.55, "jitterLean": 0.28,
    "displayNear": 10.0, "displayFar": 60.0,
    "seed": 1180199274,
}


def write_grass_probe():
    """一片 15 m 草地（Ground 缩小），相机位置由 run 的 env 决定。"""
    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)
    ground = None
    for e in demo.get("entities", []):
        if e.get("name") == "Ground":
            ground = json.loads(json.dumps(e))
            break
    if ground is None:
        raise RuntimeError("script_demo.json 里没有 Ground 实体")
    ground["transform"]["scale"] = [0.25, 0.25, 0.25]
    ground["hairFur"] = json.loads(json.dumps(GRASS))
    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_foliage_lod.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": [ground],
    }
    for base in (ASSETS, BIN):
        p = os.path.join(base, PROBE_REL)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            json.dump(scene, f, ensure_ascii=False, indent=1)


def cleanup():
    for base in (ASSETS, BIN):
        p = os.path.join(base, PROBE_REL)
        if os.path.isfile(p):
            os.remove(p)


# ---------------------------------------------------------------- 日志
BUILD_RE = re.compile(
    r"LOD-BUILD '([^']*)' kind=(\d+) levels=(\d+) tris=([0-9/]+)")
STATS_RE = re.compile(
    r"LOD-STATS ents=(\d+) l0=(\d+) l1=(\d+) l2=(\d+) l3=(\d+) "
    r"tris=(\d+) noLod=(\d+) switches=(\d+) forced=(-?\d+) bias=([\d.]+)")
GRASS_RE = re.compile(
    r"GRASS-GPU fields=(\d+) drawn=(\d+) drawCalls=(\d+) time=([\d.]+) "
    r"tris=(\d+) lods=(\S+)")


def last(lines, rx):
    hit = None
    for ln in lines:
        m = rx.search(ln)
        if m:
            hit = m
    return hit


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · 静态契约 --")
    mesh_h = open(os.path.join(ROOT, "engine", "assets", "Mesh.h"),
                  "r", encoding="utf-8").read()
    fol = open(os.path.join(ROOT, "engine", "assets", "FoliageMesh.cpp"),
               "r", encoding="utf-8").read()
    am = open(os.path.join(ROOT, "engine", "assets", "AssetManager.h"),
              "r", encoding="utf-8").read()
    gpu = open(os.path.join(ROOT, "engine", "render", "GrassGpuPass.cpp"),
               "r", encoding="utf-8").read()
    field = open(os.path.join(ROOT, "engine", "foliage", "GrassField.h"),
                 "r", encoding="utf-8").read()

    check("FoliageLod 声明在 Mesh.h", "struct FoliageLod" in mesh_h, "")
    for fn in ("buildGrassMesh", "buildFlowerMesh", "buildBushMesh",
               "buildTreeMesh", "buildRockMesh"):
        check("%s 接 FoliageLod" % fn,
              re.search(r"void %s\([^)]*const FoliageLod& lod" % fn,
                        mesh_h, re.S) is not None, "")
        check("%s 定义接 FoliageLod" % fn,
              re.search(r"void %s\([^)]*const FoliageLod& lod\)" % fn,
                        fol, re.S) is not None, "")

    # buildBuiltinLods 的植被分支必须覆盖五种形状，漏一个就是"那种形状
    # 仍然满细节"，而且**不报错**。
    check("buildBuiltinLods 有植被分支",
          "const bool isFoliage" in am, "")
    for shape in ("grass", "flower", "bush", "tree", "rock"):
        check("buildBuiltinLods 覆盖 %s" % shape,
              ('src.shape == "%s"' % shape) in am, "")
    check("植被分支把锚定度范围钉在 LOD0",
          "lod.anchorTopZ" in am and "base.vertices()" in am, "")
    check("每级至少省 15% 的截断口径",
          "tris * 100 > prev * 85" in am, "")

    # 岩石不写风锚定度 —— 石头随风摆比不动更假。
    rock_body = fol.split("void buildRockMesh", 1)[-1]
    check("岩石不写风锚定度", "writeWindAnchor" not in rock_body, "")

    # 草通道：减面靠索引段，仍是一发 draw call。
    check("草通道有 3 档索引段",
          "kBladeLodCount" in gpu and "m_lodFirst[lv]" in gpu, "")
    check("草 draw 用 firstIndex/indexCount",
          "vkCmdDrawIndexed(cmd, m_lodCount[lod], visible, m_lodFirst[lod]" in gpu,
          "")
    check("草档位表是 4/2/1 段",
          "kBladeLodSegments[kBladeLodCount] = {4, 2, 1}" in field, "")
    check("草遥测带 tris", 'tris=%u' in gpu, "")


# ---------------------------------------------------------------- B
def b_group():
    print("\n-- B · CPU 自检 --")
    out = subprocess.run([EDITOR, "--selftest=hairfur"], cwd=BIN,
                         capture_output=True, timeout=180)
    text = (out.stdout or b"").decode("utf-8", "replace")

    for label, pat in (
        ("FUR-TOTAL", r"FUR-TOTAL pass=(\d+) fail=(\d+)"),
        ("GRASS-TOTAL", r"GRASS-TOTAL pass=(\d+) fail=(\d+)"),
        ("FOLIAGE-LOD-TOTAL", r"FOLIAGE-LOD-TOTAL pass=(\d+) fail=(\d+)"),
    ):
        m = re.search(pat, text)
        check(label, bool(m), m.group(0) if m else "missing")
        if m:
            check(label + " / fail=0", int(m.group(2)) == 0, m.group(0))

    # 三角形阶梯：逐级递减，且每级至少省 15%（与 buildBuiltinLods 同口径）
    ladders = re.findall(
        r"FOLIAGE-LOD-LADDER (\w+) tris=([0-9/]+) levels=(\d+)", text)
    check("五种形状都报了阶梯", len(ladders) == 5,
          ",".join(n for n, _, _ in ladders))
    for name, ladder, levels in ladders:
        tris = [int(x) for x in ladder.split("/")]
        check("%s 阶梯逐级递减" % name,
              all(tris[i + 1] < tris[i] for i in range(len(tris) - 1)),
              ladder)
        check("%s 每级至少省 15%%" % name,
              all(tris[i + 1] * 100 <= tris[i] * 85
                  for i in range(len(tris) - 1)), ladder)
        check("%s 至少 1 个额外层级" % name, int(levels) >= 1, levels)

    # 末级相对满细节的压缩比 —— 这是"LOD 真的有用"的量化口径
    for name, ladder, _ in ladders:
        tris = [int(x) for x in ladder.split("/")]
        ratio = tris[-1] / float(tris[0])
        check("%s 末级 <= 满细节的 45%%" % name, ratio <= 0.45,
              "%d/%d = %.1f%%" % (tris[-1], tris[0], ratio * 100))


# ---------------------------------------------------------------- C/D
def launch(env_extra, wait_tag="LOD-STATS"):
    kill_stale_editors()
    return F.run_editor(scene=PROBE_REL, timeout=75.0, wait_tag=wait_tag,
                        env_extra=env_extra)


def run_lod_scene(env_extra):
    write_probe()
    proc, hwnd, tap = launch(env_extra)
    lines = []
    try:
        for _ in range(30):
            lines = F.snap(tap)
            if last(lines, STATS_RE) is not None:
                break
            time.sleep(0.3)
        time.sleep(1.5)                       # 让切换计数稳定下来
        lines = F.snap(tap)
    finally:
        F.close(proc)
    return lines


def c_group():
    print("\n-- C · 真场景 LOD 链 --")
    lines = run_lod_scene({"MYVK_LOD_DBG": "1", "MYVK_FRUSTUM_DBG": "1",
                           "MYVK_EDITOR_CAM": CAM})
    check("编辑器起来了", "LOD-BUILD" in "\n".join(lines), "")

    builds = {}
    for ln in lines:
        m = BUILD_RE.search(ln)
        if m:
            builds[m.group(1)] = (int(m.group(2)), int(m.group(3)),
                                  [int(x) for x in m.group(4).split("/")])
    for shape, _, _ in SHAPES:
        key = "fol_%s" % shape
        check("%s 生成了 LOD 链" % shape, key in builds,
              ",".join(sorted(builds)) if builds else "no LOD-BUILD")
        if key not in builds:
            continue
        kind, levels, tris = builds[key]
        check("%s 是 builtin 来源 (kind=1)" % shape, kind == 1, "kind=%d" % kind)
        check("%s 链 >= 2 级" % shape, levels >= 2,
              "levels=%d tris=%s" % (levels, "/".join(str(t) for t in tris)))
        check("%s 链上三角形递减" % shape,
              all(tris[i + 1] < tris[i] for i in range(len(tris) - 1)),
              "/".join(str(t) for t in tris))

    st = last(lines, STATS_RE)
    check("有 LOD-STATS", st is not None, st.group(0) if st else "missing")
    if st:
        ents = int(st.group(1))
        l0, l1, l2, l3 = (int(st.group(i)) for i in range(2, 6))
        tris, no_lod = int(st.group(6)), int(st.group(7))
        # ⚠ `ents` 是**通过视锥剔除后**参与 LOD 的实体数，不等于场景里的
        # 35 个 —— 贴着相机的几株会被近平面剔掉。所以断言的是自洽性
        # （各层级之和 == ents）而不是绝对值。
        check("各层级计数之和 == ents", l0 + l1 + l2 + l3 == ents,
              "l0..l3=%d/%d/%d/%d ents=%d" % (l0, l1, l2, l3, ents))
        check("参与 LOD 的实体 >= 30", ents >= 30, "ents=%d" % ents)
        check("l0 有人", l0 > 0, "l0=%d" % l0)
        check("低级层级真的被选中", (l1 + l2 + l3) > 0,
              "l1=%d l2=%d l3=%d" % (l1, l2, l3))
        # `noLod` = 「假设全用 LOD0」的三角形数（不是实体数）—— 与实际
        # 提交数之比就是这一帧 LOD 省下的量。
        check("LOD 真的省了三角形", no_lod > tris,
              "noLod=%d tris=%d (省 %.1f%%)"
              % (no_lod, tris, (1 - tris / float(max(no_lod, 1))) * 100))
        check("这一帧至少省 25%", tris * 100 <= no_lod * 75,
              "tris=%d noLod=%d" % (tris, no_lod))


def d_group():
    print("\n-- D · 强制层级省面 --")
    base = run_lod_scene({"MYVK_LOD_DBG": "1", "MYVK_FRUSTUM_DBG": "1",
                          "MYVK_EDITOR_CAM": CAM})
    forced = run_lod_scene({"MYVK_LOD_DBG": "1", "MYVK_FRUSTUM_DBG": "1",
                            "MYVK_EDITOR_CAM": CAM, "MYVK_LOD_FORCE": "2"})
    off = run_lod_scene({"MYVK_LOD_DBG": "1", "MYVK_FRUSTUM_DBG": "1",
                         "MYVK_EDITOR_CAM": CAM, "MYVK_LOD": "0"})

    sb, sf, so = last(base, STATS_RE), last(forced, STATS_RE), last(off, STATS_RE)
    check("三轮都有 LOD-STATS",
          sb is not None and sf is not None and so is not None, "")
    if not (sb and sf and so):
        return
    tb, tf, to = int(sb.group(6)), int(sf.group(6)), int(so.group(6))
    nb = int(sb.group(7))
    check("强制 L2 后三角形显著减少", tf < tb,
          "default=%d forced2=%d (%.1f%%)" % (tb, tf, tf * 100.0 / max(tb, 1)))
    check("强制 L2 的 l2 计数 = 实体数",
          int(sf.group(4)) == int(sf.group(1)),
          "l2=%s ents=%s" % (sf.group(4), sf.group(1)))
    # MYVK_LOD=0 时 LOD 完全不介入（ents=0），所以"l0 == ents"是 0==0 的
    # 空断言。实质判据是：提交三角形数**回到**默认轮里那个"假设全用 LOD0"
    # 的 noLod 值 —— 证明关掉 LOD 之后省的量正好还回去。
    check("MYVK_LOD=0 退回全 LOD0（tris == 默认轮的 noLod）",
          to == nb and to > tb,
          "off=%d defaultNoLod=%d defaultTris=%d" % (to, nb, tb))


# ---------------------------------------------------------------- E
def run_grass(cam):
    write_grass_probe()
    kill_stale_editors()
    proc, hwnd, tap = F.run_editor(scene=PROBE_REL, timeout=75.0,
                                   wait_tag="GRASS-GPU",
                                   env_extra={"MYVK_EDITOR_CAM": cam})
    lines = []
    try:
        for _ in range(30):
            lines = F.snap(tap)
            if last(lines, GRASS_RE) is not None:
                break
            time.sleep(0.3)
        time.sleep(1.0)
        lines = F.snap(tap)
        errs = [l for l in lines if "[ERROR] [validation]" in l]
    finally:
        F.close(proc)
    return lines, errs


def e_group():
    print("\n-- E · 草距离减面 --")
    # 相机离草地中心 5 m（近）与 45 m（远）。displayNear/Far = 10/60，
    # 所以 5 m → t<0 → 满细节；45 m → t=0.7 → 最粗档。
    near, near_err = run_grass("0,0,1.6,180,0")
    far, far_err = run_grass("-45,0,1.6,180,0")

    mn, mf = last(near, GRASS_RE), last(far, GRASS_RE)
    check("近/远两轮都有 GRASS-GPU", mn is not None and mf is not None,
          "%s / %s" % (mn.group(0) if mn else "-", mf.group(0) if mf else "-"))
    if not (mn and mf):
        return
    tn, tf = int(mn.group(5)), int(mf.group(5))
    dn, df = int(mn.group(2)), int(mf.group(2))
    check("近处选中满细节档 (lods=0)", mn.group(6) == "0", mn.group(6))
    check("远处选中最低档 (lods=2)", mf.group(6) == "2", mf.group(6))
    check("近处每根草叶 8 三角形（4 段）", tn == dn * 8,
          "tris=%d drawn=%d" % (tn, dn))
    check("远处每根草叶 2 三角形（1 段）", tf == df * 2,
          "tris=%d drawn=%d" % (tf, df))
    check("远处三角形显著减少", tf < tn, "near=%d far=%d" % (tn, tf))
    check("近处一发 draw call", int(mn.group(3)) == 1, mn.group(0))
    check("远处仍然一发 draw call（不拆成多次绘制）",
          int(mf.group(3)) == 1, mf.group(0))
    check("近处实例数 >= 远处（两条 LOD 曲线不打架）", dn >= df,
          "near=%d far=%d" % (dn, df))
    check("两轮都无 Vulkan 验证层错误", not near_err and not far_err,
          (near_err + far_err)[0][:160] if (near_err + far_err) else "0 errors")


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="ABCDE")
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    try:
        if "A" in args.only:
            a_group()
        if "B" in args.only:
            b_group()
        if "C" in args.only:
            c_group()
        if "D" in args.only:
            d_group()
        if "E" in args.only:
            e_group()
    finally:
        if not args.keep:
            cleanup()

    bad = [n for n, ok, _ in results if not ok]
    print("\nFOLIAGE-LOD-VERIFY pass=%d fail=%d" %
          (len(results) - len(bad), len(bad)))
    for n in bad:
        print("  FAIL %s" % n)
    # 回归闸门（run_regression.py 的 OK_RE / BAD_RE）只认 `结果:` / `RESULT`
    # 前缀的收尾行 —— 只有 `N/M PASS` 的话哪怕全绿也会被判红。
    print("结果: %d 通过 / %d 失败" % (len(results) - len(bad), len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
