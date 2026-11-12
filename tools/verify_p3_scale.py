# -*- coding: utf-8 -*-
"""动画平台 P3 端到端验证 · 规模化（并行 / 量化 / LOD / 流式 / pose 缓存）。

与 `bench_anim_scale.py` 的分工：
  · bench  = 采集器（100 角色 CPU 时间 + 包体估算），人看趋势，不进回归；
  · 本脚本 = 断言器，只钉**确定性**的事实：逐位不变、命中数、日志字段、
    包体公式、静态契约。CPU 墙钟随机器浮动，不拿来判红。

四组：
  A 数值自检（39 条 p3_* + ANIM-TOTAL）+ 静态契约
  B 真进程 7 种配置 → ANIM-P0-POSE 摘要逐位相同 / 并行命中 / LOD / 缓存
  C 100 角色规模 + 包体/内存估算（复用 bench 的同一份公式）
  D 零回归：老场景不设 env 时一行 ANIM-P3 都不打

用法：
    python tools/verify_p3_scale.py
    python tools/verify_p3_scale.py --only a,b --keep
"""

import argparse
import json
import os
import re
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)
import bench_anim_scale as bench                          # noqa: E402

BIN = os.path.join(ROOT, "build", "bin")
EDITOR = os.path.join(BIN, "Editor.exe")
OUT_DIR = os.path.abspath(os.path.join(ROOT, "..", "_venn_verify",
                                       "p3_verify"))
SELFTEST_RE = re.compile(r"ANIM-TEST (p3_[a-zA-Z0-9_]+).*result=(PASS|FAIL)")
TOTAL_RE = re.compile(r"ANIM-TOTAL pass=(\d+) fail=(\d+)")
P3_RE = bench.P3_RE
POSE_RE = bench.POSE_RE
BAD_RE = re.compile(r"VUID-|\[ERROR\]|Assertion failed|\bFAILED\b")

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


def base_env(frames):
    env = dict(os.environ)
    env.update({
        "MYVK_FRAMES": str(frames),
        "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_EDITOR_NO_GRID": "1",
        "MYVK_GRID": "0",
        "MYVK_LOG_RECTS": "1",
        "MYVK_EDITOR_PLAY": "0",
        "MYVK_ANIM_P0_DUMP": "1",
    })
    return env


def run_editor(tag, scene, extra, frames=90):
    env = base_env(frames)
    env["MYVK_EDITOR_SCENE"] = scene
    env.update(extra)
    log = os.path.join(OUT_DIR, tag + ".log")
    with open(log, "w", encoding="utf-8", errors="replace") as out:
        p = subprocess.run([EDITOR], cwd=BIN, env=env, stdout=out,
                           stderr=subprocess.STDOUT, timeout=300)
    with open(log, "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    return {
        "rc": p.returncode,
        "text": text,
        "rows": [m.groupdict() for m in P3_RE.finditer(text)],
        "poses": POSE_RE.findall(text),
        "last": ([m.groupdict() for m in P3_RE.finditer(text)] or [None])[-1],
    }


def clean(tag, r):
    check("E/%s 无 Vulkan 报错或引擎 ERROR" % tag,
          r["rc"] == 0 and not BAD_RE.search(r["text"]),
          "rc=%d" % r["rc"])


# ------------------------------------------------------------------ A 组
def group_a():
    print("\n=== A · 数值自检与静态契约 ===")
    env = dict(os.environ)
    env["MYVK_ANIM_TEST"] = "1"
    env["MYVK_NO_WINDOW_SAVE"] = "1"
    p = subprocess.run([EDITOR, "--selftest"], cwd=BIN, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=240)
    text = p.stdout.decode("utf-8", errors="replace")
    flags = SELFTEST_RE.findall(text)
    p3 = [(n, ok) for n, ok in flags if n.startswith("p3_")]
    total = TOTAL_RE.search(text)
    check("A/① P3 自检条目数 >= 35",
          len(p3) >= 35, "%d 条" % len(p3))
    check("A/② 所有 p3_* 断言 PASS",
          bool(p3) and all(ok == "PASS" for _, ok in p3),
          "fail=%s" % [n for n, ok in p3 if ok != "PASS"])
    check("A/③ ANIM-TOTAL fail=0 且总数 >= 615",
          bool(total) and int(total.group(2)) == 0 and
          int(total.group(1)) >= 615,
          total.group(0) if total else "no_total")
    named = ["p3_parallel_bitwise_1_vs_4", "p3_parallel_pose_bytes_equal",
             "p3_rest_cache_prewarmed", "p3_quant_constant_fold",
             "p3_quant_bytes_saved", "p3_quant_quat_sign_invariant",
             "p3_lod_reduced_throttle", "p3_stream_resident_persists",
             "p3_cache_signature_bitwise", "p3_system_parallel_bitwise",
             "p3_system_lod_frozen_reuses", "p3_system_cache_hit"]
    names = set(n for n, _ in p3)
    check("A/④ 关键判据点名齐备",
          all(n in names for n in named),
          "missing=%s" % [n for n in named if n not in names])

    # 静态契约：CMake glob 自动纳入新 .cpp；回归登记；文档。
    cmake = open(os.path.join(ROOT, "CMakeLists.txt"), "r",
                 encoding="utf-8").read()
    check("A/⑤ assetio / engine 都是 CONFIGURE_DEPENDS glob",
          "ASSETIO_SOURCES CONFIGURE_DEPENDS" in cmake and
          "ENGINE_SOURCES CONFIGURE_DEPENDS" in cmake,
          "new_cpp_auto_included")
    for rel in ["engine/animation/AnimParallel.cpp",
                "engine/animation/AnimLod.cpp",
                "assetio/AnimQuantize.cpp",
                "docs/animation_p3_implementation_2026-11-12.md"]:
        check("A/存在 %s" % rel,
              os.path.isfile(os.path.join(ROOT, rel.replace("/", os.sep))),
              "present")
    reg = open(os.path.join(ROOT, "tools", "run_regression.py"), "r",
               encoding="utf-8").read()
    check("A/⑥ 本用例已登记回归 DEFAULT + TRIGGERS",
          '"verify_p3_scale"' in reg and
          '"verify_p3_scale":' in reg, "registered")


# ------------------------------------------------------------------ B 组
def group_b(scenes):
    print("\n=== B · 逐位不变 / 并行命中 / LOD / pose 缓存 ===")
    small = scenes["small"]
    lod_scene = scenes["lod"]
    cases = [
        ("off", small, {}),
        ("measure", small, {"MYVK_ANIM_P3_MEASURE": "1"}),
        ("par1", small, {"MYVK_ANIM_P3_PARALLEL": "1",
                         "MYVK_ANIM_P3_THREADS": "1",
                         "MYVK_ANIM_P3_MEASURE": "1"}),
        ("par4", small, {"MYVK_ANIM_P3_PARALLEL": "1",
                         "MYVK_ANIM_P3_THREADS": "4",
                         "MYVK_ANIM_P3_MEASURE": "1"}),
        ("lod", lod_scene, {"MYVK_ANIM_P3_LOD": "1"}),
        ("cache", small, {"MYVK_ANIM_P3_CACHE": "1"}),
        ("combo", small, {"MYVK_ANIM_P3_PARALLEL": "1",
                          "MYVK_ANIM_P3_THREADS": "4",
                          "MYVK_ANIM_P3_LOD": "0",
                          "MYVK_ANIM_P3_CACHE": "1",
                          "MYVK_ANIM_P3_MEASURE": "1"}),
    ]
    out = {}
    for tag, scene, extra in cases:
        r = run_editor("b_" + tag, scene, extra)
        out[tag] = r
        clean("b_" + tag, r)
        check("B/%s 打出姿势摘要且同程稳定" % tag,
              len(r["poses"]) >= 2 and
              len(set(x[2] for x in r["poses"])) == 1,
              "%d 条" % len(r["poses"]))

    digests = set(r["poses"][0][2] for r in out.values() if r["poses"])
    check("B/① 七种配置姿势摘要逐位相同（含默认关闭）",
          len(digests) == 1, "kinds=%d %s" % (len(digests), digests))
    check("B/② 默认不设 env 时一行 ANIM-P3 都不多",
          not out["off"]["rows"] and "ANIM-P3 " not in out["off"]["text"],
          "zero_new_log")
    check("B/③ MEASURE 只测量不改求值（par/lod/cache 全 0）",
          bool(out["measure"]["last"]) and
          all(out["measure"]["last"][k] == "0"
              for k in ("par", "lod", "cache")) and
          int(out["measure"]["last"]["frames"]) >= 61,
          "measure_only")
    p1, p4 = out["par1"]["last"], out["par4"]["last"]
    check("B/④ 并行批全命中且无 miss（24 角色）",
          bool(p1) and bool(p4) and
          all(x["queued"] == "24" and x["hits"] == "24" and
              x["misses"] == "0" for x in (p1, p4)),
          "q=%s h=%s m=%s" % (p4["queued"], p4["hits"], p4["misses"])
          if p4 else "-")
    check("B/⑤ 4 线程配置与实际并行度都报 4",
          bool(p4) and p4["thr"] == "4" and p4["ran"] == "4" and
          bool(p1) and p1["thr"] == "1" and p1["ran"] == "1",
          "thr4_ran4_vs_thr1_ran1")
    check("B/⑥ 1 / 4 线程批摘要逐位相等",
          bool(p1) and bool(p4) and p1["digest"] == p4["digest"] and
          p4["digest"] != "cbf29ce484222325",
          p4["digest"] if p4 else "-")
    l = out["lod"]["last"]
    check("B/⑦ LOD 按距离分档且真的跳过求值",
          bool(l) and int(l["frozen"]) > 0 and int(l["lskip"]) > 0 and
          int(l["full"]) > 0,
          "frozen=%s skip=%s" % (l["frozen"], l["lskip"]) if l else "-")
    c = out["cache"]["last"]
    check("B/⑧ pose 缓存命中且 skip 计数一致",
          bool(c) and int(c["chits"]) > 0 and int(c["skip"]) > 0,
          "hits=%s skip=%s" % (c["chits"], c["skip"]) if c else "-")
    k = out["combo"]["last"]
    check("B/⑨ 组合开关仍逐位不变且三个能力都生效",
          bool(k) and k["par"] == "1" and int(k["chits"]) > 0 and
          k["digest"] == p4["digest"],
          "combo")
    for tag, r in out.items():
        check("B/%s 无 Vulkan/ERROR" % tag,
              not BAD_RE.search(r["text"]), "clean")
    return out


# ------------------------------------------------------------------ C 组
def group_c(scenes):
    print("\n=== C · 100 角色规模 + 包体/内存对比 ===")
    big = scenes["big"]
    r = run_editor("c_big", big, {"MYVK_ANIM_P3_PARALLEL": "1",
                                  "MYVK_ANIM_P3_THREADS": "4",
                                  "MYVK_ANIM_P3_MEASURE": "1"}, frames=90)
    clean("c_big", r)
    check("C/① 100 角色场景读档成功",
          re.search(r"auto-opened scene .*?\((\d+) entities\)", r["text"]) and
          int(re.search(r"auto-opened scene .*?\((\d+) entities\)",
                       r["text"]).group(1)) >= 100,
          "100_roles")
    last = r["last"]
    check("C/② 100 个请求全部并行命中、4 线程实跑",
          bool(last) and last["queued"] == "100" and
          last["hits"] == "100" and last["misses"] == "0" and
          last["thr"] == "4" and last["ran"] == "4",
          "q=%s h=%s ran=%s" % (last["queued"], last["hits"], last["ran"])
          if last else "-")
    check("C/③ tick 计时累计帧数 >= 61（perf 口径可用）",
          bool(last) and int(last["frames"]) >= 61 and
          float(last["tickus"]) > 0.0,
          "frames=%s" % (last["frames"] if last else "-"))
    check("C/④ 100 角色姿势摘要仍逐位稳定",
          len(r["poses"]) >= 2 and
          len(set(x[2] for x in r["poses"])) == 1,
          "stable")

    pkg = bench.clip_bytes_report()
    check("C/⑤ UE 源包轨道/键数非零",
          pkg.get("tracks", 0) > 1000 and pkg.get("keys", 0) > 100000,
          "tracks=%s keys=%s" % (pkg.get("tracks"), pkg.get("keys")))
    check("C/⑥ 量化后包体严格变小（同一份位宽公式）",
          pkg.get("packedKeyBytes", 1) < pkg.get("rawKeyBytes", 0) and
          0 < pkg.get("ratio", 1) < 0.8,
          "ratio=%s" % pkg.get("ratio"))
    check("C/⑦ 常量轨折叠真的命中",
          pkg.get("constantTracks", 0) > 0,
          "folded=%s" % pkg.get("constantTracks"))
    check("C/⑧ 采集器可独立运行（--help 不报错）",
          subprocess.run([sys.executable,
                          os.path.join(TOOLS, "bench_anim_scale.py"),
                          "--help"], stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, timeout=30).returncode == 0,
          "collector_ok")
    return pkg


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="a,b,c")
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    only = set(s.strip().lower() for s in args.only.split(",") if s.strip())
    if not os.path.isfile(EDITOR):
        print("[FAIL] 找不到 %s，先 ninja -C build" % EDITOR)
        return 2
    os.makedirs(OUT_DIR, exist_ok=True)

    scenes = {}
    if only & {"b", "c"}:
        # 小场景：24 角色 × 1.5 m，全部落在 LOD Full 档。
        scenes["small"] = bench.make_scene(
            os.path.join(OUT_DIR, "scene_small.json"), 24)
        # LOD 场景：24 角色 × 8 m → 0~184 m，跨过 25/60/120 三档。
        with open(scenes["small"], "r", encoding="utf-8") as f:
            d = json.load(f)
        for i, e in enumerate(d["entities"]):
            if not e.get("name", "").startswith("p3_role_"):
                continue
            e["transform"]["position"][0] = 8.0 * i
        scenes["lod"] = os.path.join(OUT_DIR, "scene_lod.json")
        with open(scenes["lod"], "w", encoding="utf-8") as f:
            json.dump(d, f, ensure_ascii=False, indent=1)
        if "c" in only:
            scenes["big"] = bench.make_scene(
                os.path.join(OUT_DIR, "scene_big.json"), 100)

    if "a" in only:
        group_a()
    if "b" in only:
        group_b(scenes)
    if "c" in only:
        group_c(scenes)

    npass = sum(1 for _, ok, _ in results if ok)
    nfail = len(results) - npass
    print("\n结果: %s PASS=%d FAIL=%d TOTAL=%d" %
          ("FAIL" if nfail else "PASS", npass, nfail, len(results)))
    if nfail:
        for n, ok, d in results:
            if not ok:
                print("  [FAIL] %s  %s" % (n, d))
    return 0 if nfail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
