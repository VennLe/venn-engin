# -*- coding: utf-8 -*-
"""规模层 A/B 采集驱动（2026-12-11）。

**为什么单独一个脚本**：`bench_scale.py --matrix` 是"扫一遍规模点"，
它回答"随规模怎么涨"；这里回答的是另一个问题——**同一个规模点，
把某个为规模而做的架构关掉会怎样**。后者只能 A/B：单跑一次看到
"2 万实体 4.2 ms"说明不了 MDI / Hi-Z / Bindless 有没有用。

每组 A/B 只差**一个**环境变量，其余（夹具、分辨率、帧数、预热）全同。
`--frames` 也要一致 —— 样本数不同会让中位数在不同噪声水平上取。

**每组都抓 WARN**：容量超限、灯数截断、特性不支持全走 WARN。
上一版采集器只认 TELEMETRY_TAGS，于是"20000 实体 MDI 静默降级"
在数据里长得和"MDI 没开"一模一样。

用法：

    python tools/bench_scale_ab.py                 # 全跑
    python tools/bench_scale_ab.py --only mdi      # 只跑名字含 mdi 的组
    python tools/bench_scale_ab.py --json _scale_ab.json
"""

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from bench_scale import ROOT, fmt, run_one                           # noqa: E402

# (组名, 夹具, 开, 关, 说明)
#   开/关 是"只差这一个"的环境变量；None 表示这一侧不加任何变量。
#   单跑组（不是 A/B）用 `SINGLE` 前缀，关掉那侧写 None 且开侧也写 None。
PAIRS = [
    # ---- MDI：提交数是否真的降到 O(材质数)，以及 8192 容量边界 ----
    ("mdi@5000", "assets/scenes/scale/A_e5000.json",
     {"MYVK_MDI": "1"}, {},
     "阈值内：draw call 应从 ~2575 压到 O(材质数)"),
    ("mdi@12000", "assets/scenes/scale/_probe12000.json",
     {"MYVK_MDI": "1"}, {},
     "阈值内偏上：看提交数是否仍与实体数无关"),
    ("mdi@20000", "assets/scenes/scale/A_e20000.json",
     {"MYVK_MDI": "1"}, {},
     "**越过 kMaxObjects=8192**：应出现容量超限 WARN 并退回旧路径"),

    # ---- Hi-Z 遮挡剔除：规模下到底剔掉多少 ----
    ("hiz@20000", "assets/scenes/scale/A_e20000.json",
     {"MYVK_HIZ": "1"}, {},
     "遮挡剔除在密集网格上应显著压低 drawn"),

    # ---- Bindless：贴图数这一维只有开了才有意义 ----
    ("bindless@256tex", "assets/scenes/scale/D_t256.json",
     {"MYVK_BINDLESS": "1"}, {},
     "256 张贴图：页表路径 vs 逐 draw 绑定"),

    # ---- 分簇溢出：cap 从 128 压到 32，强制走溢出路径 ----
    ("clustercap@512lights", "assets/scenes/scale/B_l512.json",
     {"MYVK_MAX_LIGHTS_PER_CLUSTER": "32"}, {},
     "**强制溢出**：512 灯时 max=63，cap=32 必然溢出，看漏光代价"),

    # ---- 灯数越过 kMaxLights=512 硬容量 ----
    ("lights@1024", "assets/scenes/scale/B_l1024.json",
     None, None,
     "**越过 kMaxLights=512**：应出现截断 WARN"),

    # ---- 组合规模：三个维度同时上 ----
    ("combo@20000e+256l+32m", "assets/scenes/scale/E_combo.json",
     None, None,
     "实体/光源/材质同时压：看是不是简单叠加"),

    # ---- LOD：cube 不建链，必须换 sphere 才量得到 ----
    # `AssetManager::buildBuiltinLods` 对 cube/plane **直接 break**（立方体
    # 12 三角形没有可减的细分）。所以 A 组（全是 cube）里 lodEnts 恒为 0
    # —— 此前所有规模数据里 LOD 这一维**从未参与**。sphere 24x12 会建出
    # 12x6 / 6x3 / 3x2 三级链。
    ("lod@5000sphere", "assets/scenes/scale/A_e5000_sphere.json",
     {}, {"MYVK_LOD": "0"},
     "LOD 默认开；关掉看三角形数与 GPU 差多少"),
    ("lod@12000sphere", "assets/scenes/scale/A_e12000_sphere.json",
     {}, {"MYVK_LOD": "0"},
     "更大规模下的 LOD 收益"),

    # ---- 阴影通道（2026-12-11 改造）：三态对比 ----
    #
    # 改造前阴影通道是「每级联各自线性遍历全场景 + 逐实体 worldMatrix」，
    # 50000 实体时占 record 的 87%。改造后拆成两项收益，这里分别隔离：
    #   · `MYVK_SHADOW_LEGACY=1` → 完整老路径（改造前）
    #   · `MYVK_SHADOW_BVH=0`    → 只做"世界矩阵跨级联复用"，不剪枝
    #   · 默认（不设变量）        → 复用 + BVH 剪枝
    # 三条路径的 submitted 必须**完全相同**（BVH 只剪枝、不改提交集合）。
    ("shadow@20000", "assets/scenes/scale/A_e20000.json",
     {}, {"MYVK_SHADOW_LEGACY": "1"},
     "阴影通道改造：复用+BVH（开）vs 每级联线性遍历（关）"),
    ("shadowbvh@20000", "assets/scenes/scale/A_e20000.json",
     {}, {"MYVK_SHADOW_BVH": "0"},
     "单独隔离 BVH 剪枝：复用世界矩阵的前提下，剪枝再省多少"),
    ("shadow@50000", "assets/scenes/scale/A_e50000.json",
     {}, {"MYVK_SHADOW_LEGACY": "1"},
     "最大规模下的阴影通道收益（改造前占 record 的 87%）"),
    ("shadowbvh@50000", "assets/scenes/scale/A_e50000.json",
     {}, {"MYVK_SHADOW_BVH": "0"},
     "最大规模下单独隔离 BVH 剪枝"),
]

# record 细分要看的规模曲线（不 A/B，只为拿到 recShadow/recDepthPre/...）
CURVE = [
    "assets/scenes/scale/A_e156.json",
    "assets/scenes/scale/A_e1024.json",
    "assets/scenes/scale/A_e5000.json",
    "assets/scenes/scale/A_e20000.json",
    "assets/scenes/scale/A_e50000.json",
]


def summarize(r):
    """把一行结果压成"读结论要用的那几个数"。"""
    if not r["ok"]:
        return {"scene": r["scene"], "ok": False, "error": r.get("error")}
    c, m, cl, cpu, seg = (r.get("cull", {}), r.get("mdi", {}),
                          r.get("cluster", {}), r.get("cpu", {}),
                          r.get("segments", {}))
    sh = r.get("shadow", {})
    return {
        "scene": r["scene"], "ok": True, "env": r.get("env"),
        "gpu_ms": r.get("gpu_med_ms"),
        "fwd": seg.get("forward"), "depth": seg.get("depth"),
        "cluster_ms": seg.get("cluster"),
        "renderables": c.get("renderables"), "drawn": c.get("drawnOpaque"),
        "drawCalls": c.get("drawCalls"), "tris": c.get("tris"),
        "batches": c.get("batches"), "inst": c.get("inst"),
        "lodEnts": c.get("lodEnts"), "noLod": c.get("noLod"),
        "occl": c.get("occl"), "occlOn": c.get("occlOn"),
        "mdiOn": c.get("mdi"), "mdiSub": c.get("mdiSub"),
        "mdiBatches": c.get("mdiBatches"), "mdiInst": c.get("mdiInst"),
        "blOn": c.get("bl"), "blTex": c.get("blTex"), "blPages": c.get("blPages"),
        "lights": cl.get("lights"), "uploaded": cl.get("uploaded"),
        "clMax": cl.get("max"),
        "clCap": cl.get("cap"), "clOvf": cl.get("overflow"),
        "clAvg": cl.get("avg"),
        "shCascades": sh.get("cascades"), "shSubmitted": sh.get("submitted"),
        "shConsidered": sh.get("considered"),
        "cpu_frame": cpu.get("frame"), "record": cpu.get("record"),
        "sync": cpu.get("sync"), "recShadow": cpu.get("recShadow"),
        "recDepthPre": cpu.get("recDepthPre"),
        "recForward": cpu.get("recForward"), "recPost": cpu.get("recPost"),
        "load_s": r.get("load_s"), "warns": r.get("warns", []),
        "_repeats": r.get("_repeats"),
        "_record_spread": r.get("_record_spread"),
    }


def _aggregate(runs):
    """把同一侧的多次重复压成一条。

    **为什么取 min 而不是中位数**：2026-12-11 实测，同一条命令在长批次
    前后跑出来差 2×（`record` 12.60 ms → 28.71 ms，`load` 7.1 s → 15.3 s，
    GPU 也跟着翻倍）。这是**整机降速**（持续负载下的频率/散热，或后台进程
    抢占），不是场景内容 —— 阴影工作量两次完全一样（考虑 40002 / 提交
    8390）。污染只会把数字**推高**，不会推低，所以 min 才是"这台机器在
    干净状态下能跑到的数"。

    计数类字段（renderables / drawn / tris / 阴影考虑与提交）是确定性的，
    不参与取 min —— 取了反而会掩盖"两次跑的场景不一样"这种真问题。
    """
    ok = [r for r in runs if r.get("ok")]
    if not ok:
        return runs[0] if runs else {"scene": "?", "ok": False}
    base = dict(ok[0])
    # 计时类：逐字段取 min
    for k in ("gpu_med_ms",):
        vals = [r[k] for r in ok if r.get(k) is not None]
        if vals:
            base[k] = min(vals)
    for k in ("record", "sync", "recShadow", "recDepthPre", "recForward",
              "recPost", "cpu_frame"):
        vals = [r.get("cpu", {}).get(k) for r in ok if r.get("cpu")]
        vals = [v for v in vals if v is not None]
        if vals:
            base.setdefault("cpu", {})
            base["cpu"] = dict(base["cpu"])
            base["cpu"][k] = min(vals)
    for k in ("forward", "depth", "cluster", "shadows", "local_sh", "post"):
        vals = [r.get("segments", {}).get(k) for r in ok if r.get("segments")]
        vals = [v for v in vals if v is not None]
        if vals:
            base["segments"] = dict(base["segments"])
            base["segments"][k] = min(vals)
    load = [r.get("load_s") for r in ok if r.get("load_s") is not None]
    if load:
        base["load_s"] = min(load)
    # 告警取并集：容量超限只要出现过一次就得算
    warns = []
    for r in ok:
        for w in r.get("warns", []):
            if w not in warns:
                warns.append(w)
    base["warns"] = warns
    base["_repeats"] = len(ok)
    base["_record_spread"] = [
        round(r.get("cpu", {}).get("record", 0.0), 2) for r in ok]
    return base


def run_pair(exe_dir, name, scene, on, off, note, size, frames, warmup,
             timeout, repeat=1, affinity=0):
    p = scene if os.path.isabs(scene) else os.path.join(ROOT, scene)
    print("=== %s ===" % name)
    print("    %s" % note)
    if not os.path.isfile(p):
        print("  ✗ 夹具不存在：%s" % scene)
        return {"name": name, "scene": scene, "ok": False,
                "error": "夹具不存在"}

    out = {"name": name, "scene": scene, "note": note, "repeat": repeat}
    if on is None and off is None:
        runs = [run_one(exe_dir, p, size, frames, warmup, timeout, {},
                        affinity) for _ in range(repeat)]
        agg = _aggregate(runs)
        out["single"] = summarize(agg)
        _print_side("单跑", agg)
    else:
        # **交错**（关/开/关/开…）而不是"先全关再全开"：整机降速是随时间
        # 漂移的，先全关再全开会把这个漂移整个算进 A/B 的差值里。
        offs, ons = [], []
        for _ in range(repeat):
            offs.append(run_one(exe_dir, p, size, frames, warmup, timeout,
                                off or {}, affinity))
            ons.append(run_one(exe_dir, p, size, frames, warmup, timeout,
                               on or {}, affinity))
        a = _aggregate(offs)
        b = _aggregate(ons)
        out["off"] = summarize(a)
        out["on"] = summarize(b)
        _print_side("关 %s" % (off or "{}"), a)
        _print_side("开 %s" % (on or "{}"), b)
        _print_delta(out["off"], out["on"])
    print("")
    return out


def _print_side(label, r):
    if not r["ok"]:
        print("  ✗ %-28s %s" % (label, r.get("error", "?")))
        return
    s = summarize(r)
    print("  %-28s gpu %6s | fwd %5s dep %5s clu %5s | rend %6s drawn %6s "
          "calls %6s | mdi sub %5s inst %7s | occl %5s on %s | "
          "lights %4s max %3s/%s ovf %4s | rec %6s"
          % (label, fmt(s["gpu_ms"], 2), fmt(s["fwd"]), fmt(s["depth"]),
             fmt(s["cluster_ms"]),
             fmt(s["renderables"], 0), fmt(s["drawn"], 0),
             fmt(s["drawCalls"], 0), fmt(s["mdiSub"], 0), fmt(s["mdiInst"], 0),
             fmt(s["occl"], 0), fmt(s["occlOn"], 0),
             fmt(s["lights"], 0), fmt(s["clMax"], 0), fmt(s["clCap"], 0),
             fmt(s["clOvf"], 0), fmt(s["record"])))
    if s.get("recForward") is not None:
        print("      record: shadow %s depthPre %s forward %s post %s "
              "sync %s" % (fmt(s["recShadow"]), fmt(s["recDepthPre"]),
                           fmt(s["recForward"]), fmt(s["recPost"]),
                           fmt(s["sync"])))
    if s.get("_record_spread"):
        print("      record 重复样本 %s（取 min）" % s["_record_spread"])
    if s.get("shConsidered") is not None:
        print("      阴影: 级联 %s  考虑 %s  提交 %s  | tris %s  batches %s "
              "inst %s  lodEnts %s"
              % (fmt(s["shCascades"], 0), fmt(s["shConsidered"], 0),
                 fmt(s["shSubmitted"], 0), fmt(s["tris"], 0),
                 fmt(s["batches"], 0), fmt(s["inst"], 0),
                 fmt(s["lodEnts"], 0)))
    if s.get("uploaded") is not None and s.get("lights"):
        print("      分簇: 场景灯 %s  实际上传 %s" % (fmt(s["lights"], 0),
                                                 fmt(s["uploaded"], 0)))
    for w in s.get("warns", [])[:5]:
        print("      ! %s" % w)


def _print_delta(a, b):
    """A/B 的意义全在这几行 —— 只打印真的变了且值得看的量。"""
    if not (a.get("ok") and b.get("ok")):
        return
    def d(k, nd=2, pct=False):
        x, y = a.get(k), b.get(k)
        if x is None or y is None:
            return None
        if pct and x:
            return "%s→%s (%+.1f%%)" % (fmt(x, nd), fmt(y, nd),
                                        (y - x) / x * 100.0)
        return "%s→%s (%+.2f)" % (fmt(x, nd), fmt(y, nd), y - x)

    print("      Δ gpu %s | drawCalls %s | drawn %s | record %s"
          % (d("gpu_ms", 2, True), d("drawCalls", 0, True),
             d("drawn", 0, True), d("record", 2, True)))
    if a.get("recShadow") is not None and b.get("recShadow") is not None:
        print("      Δ 阴影通道 recShadow %s | 提交 %s（**必须不变**：BVH 只剪枝）"
              % (d("recShadow", 2, True), d("shSubmitted", 0)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe-dir", default=os.path.join(ROOT, "build-rel", "bin"))
    ap.add_argument("--only", default="", help="只跑组名含这个子串的组")
    ap.add_argument("--curve", action="store_true",
                    help="额外跑 A 组规模曲线（拿 record 四段细分）")
    ap.add_argument("--size", default="1600x900")
    ap.add_argument("--frames", type=int, default=600)
    ap.add_argument("--warmup", type=int, default=60)
    ap.add_argument("--timeout", type=float, default=900.0)
    ap.add_argument("--affinity", default="0xFFFF",
                    help="进程亲和性掩码，默认钉在 P 核（见 bench_scale.py "
                         "的 _pin_affinity 说明）；传 0 表示不钉")
    ap.add_argument("--repeat", type=int, default=1,
                    help="每侧重复次数（交错执行）。**长批次里整机降速约 2×，"
                         "单次 A/B 会被漂移污染**，建议 ≥2，取 min")
    ap.add_argument("--json", default="")
    args = ap.parse_args()

    exe_dir = (args.exe_dir if os.path.isabs(args.exe_dir)
               else os.path.join(ROOT, args.exe_dir))
    if not os.path.isfile(os.path.join(exe_dir, "Game.exe")):
        print("✗ 找不到 %s/Game.exe（先跑 make perf-build）" % exe_dir)
        return 1

    print("exe  = %s" % os.path.join(exe_dir, "Game.exe"))
    print("size = %s  frames=%d warmup=%d  repeat=%d  affinity=%s"
          % (args.size, args.frames, args.warmup, args.repeat, args.affinity))
    print("")

    try:
        affinity = int(args.affinity, 0)
    except ValueError:
        print("✗ --affinity 不是合法整数：%s" % args.affinity)
        return 1

    results = []
    for name, scene, on, off, note in PAIRS:
        if args.only and args.only not in name:
            continue
        results.append(run_pair(exe_dir, name, scene, on, off, note,
                                args.size, args.frames, args.warmup,
                                args.timeout, args.repeat, affinity))

    curve = []
    if args.curve:
        print("=== A 组规模曲线（record 四段细分）===")
        for s in CURVE:
            p = s if os.path.isabs(s) else os.path.join(ROOT, s)
            if not os.path.isfile(p):
                print("  ✗ 夹具不存在：%s" % s)
                continue
            runs = [run_one(exe_dir, p, args.size, args.frames, args.warmup,
                            args.timeout, {}, affinity)
                    for _ in range(args.repeat)]
            r = _aggregate(runs)
            curve.append(summarize(r))
            _print_side(os.path.basename(s), r)
        print("")

    if args.json:
        out = args.json if os.path.isabs(args.json) else os.path.join(ROOT,
                                                                      args.json)
        with open(out, "w", encoding="utf-8") as f:
            json.dump({"size": args.size, "frames": args.frames,
                       "warmup": args.warmup, "pairs": results,
                       "curve": curve}, f, ensure_ascii=False, indent=2)
        print("JSON → %s" % out)

    bad = [r for r in results
           if not r.get("ok", True)
           or (r.get("single") and not r["single"].get("ok"))
           or (r.get("off") and not r["off"].get("ok"))
           or (r.get("on") and not r["on"].get("ok"))]
    if bad:
        print("结果: FAIL: %d 组没采到样本：%s"
              % (len(bad), ", ".join(r["name"] for r in bad)))
        return 1
    print("结果: PASS（%d 组）" % len(results))
    return 0


if __name__ == "__main__":
    sys.exit(main())
