#!/usr/bin/env python3
# ============================================================
# verify_water_splash —— 浪尖水花（#W-SPLASH）端到端验收
#
# 这一刀验的不是"CPU 自检算对了"（那是 WSPEC 的活），而是**整条链**：
#   WaterBody.splash → splashStrength/splashConfig → Renderer 派生虚拟发射器
#   → GPU 粒子系统 → FX-DUMP 观测到 alive/spawned > 0。
#
# 三场景 A/B/C，只差水体的 splash / waves 两个字段：
#   A 基线：splash=0（缺省）         → emitters=0  （老场景逐位不变）
#   B 平静：splash=1 但 waves=0      → emitters=0  （不冒水珠）
#   C 汹涌：splash=1 + waves=8       → emitters>=1、spawned>0、alive>0
#
# FX-DUMP 是 GPU 侧读回统计（fs.emitters = 本帧提交给 sim 的发射器数），
# 不依赖相机是否看见水面 —— 所以机位固定即可，不做像素断言（粒子像素
# 在 frames-in-flight 分槽下有非零下界，见 verify_particles.py 的长注释）。
#
# ⚠ 必须 MYVK_FX_DBG=1 才有 FX-DUMP；必须 MYVK_FX=1 才启用粒子系统。
# ⚠ 不设 MYVK_FX_FREEZE（让它自由跑），否则 spawned 停在 0 判不出发射。
#
# 用法：python tools/verify_water_splash.py
# 结尾一定是 `结果: PASS` / `结果: FAIL: ...`。
# ============================================================

import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from verify_hiz import run_once                      # noqa: E402
from verify_add_menu import kill_stale_editors       # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "build", "bin", "Editor.exe")
OUT_DIR = os.path.join(ROOT, "..", "_venn_verify", "water_splash")
SRC_SCENE = os.path.join(ROOT, "assets", "scenes", "water_bowl.json")

FXDUMP_RE = re.compile(
    r"FX-DUMP enabled=(\d+) slot=(\d+) emitters=(\d+) alive=(\d+) spawned=(\d+) "
    r"cap=(\d+) draws=(\d+) maxAlive=(\d+) dispatches=(\d+) readback=(\d+) "
    r"frozen=(\d+) simFrame=(\d+)")
ERR_RE = re.compile(r"VUID|VALIDATION|\[ERROR\]|Error:")

g_pass = 0
g_fail = 0


def check(ok, what):
    global g_pass, g_fail
    if ok:
        g_pass += 1
        print("  PASS " + what)
    else:
        g_fail += 1
        print("  FAIL " + what)


def build_scene(path, splash, waves, wave_height):
    """从 water_bowl 派生一个只改水体浪况的场景。"""
    with open(SRC_SCENE, encoding="utf-8") as f:
        d = json.load(f)
    found = False
    for e in d["entities"]:
        if "water" in e:
            e["water"]["splash"] = splash
            e["water"]["waves"] = waves
            e["water"]["waveHeight"] = wave_height
            found = True
            break
    if not found:
        raise RuntimeError("water_bowl.json 里没有水体实体")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(d, f, ensure_ascii=False, indent=2)


def fx_dump(lines):
    """取最后一条 FX-DUMP，返回 dict（取窗口里的最新一帧）。"""
    out = None
    for l in lines:
        m = FXDUMP_RE.search(l)
        if m:
            out = {
                "enabled": int(m.group(1)), "emitters": int(m.group(3)),
                "alive": int(m.group(4)), "spawned": int(m.group(5)),
                "cap": int(m.group(6)), "maxAlive": int(m.group(8)),
                "simFrame": int(m.group(12)),
            }
    return out


def run(scene):
    env = {
        "MYVK_FX": "1",
        "MYVK_FX_DBG": "1",
        "MYVK_FX_HZ": "12",
    }
    lines, vp, img, errs = run_once(EXE, scene, env, settle=6.0)
    return lines, errs


def main():
    global g_pass, g_fail
    print("浪尖水花端到端验收（#W-SPLASH）")
    os.makedirs(OUT_DIR, exist_ok=True)

    s_a = os.path.join(OUT_DIR, "splash_off.json")
    s_b = os.path.join(OUT_DIR, "splash_calm.json")
    s_c = os.path.join(OUT_DIR, "splash_rough.json")
    build_scene(s_a, 0.0, 2.6, 0.1)     # 缺省基线
    build_scene(s_b, 1.0, 0.0, 0.0)     # 开了但平静
    build_scene(s_c, 1.0, 8.0, 0.6)     # 开了且汹涌

    kill_stale_editors()
    dumps = {}
    all_errs = []
    for tag, scene in (("A", s_a), ("B", s_b), ("C", s_c)):
        print("  运行 %s ..." % tag)
        lines, errs = run(scene)
        dumps[tag] = fx_dump(lines)
        all_errs += ["%s: %s" % (tag, e) for e in errs]
        check(dumps[tag] is not None, "%s 观测到 FX-DUMP" % tag)
        if dumps[tag]:
            print("     emitters=%d alive=%d maxAlive=%d spawned=%d simFrame=%d" %
                  (dumps[tag]["emitters"], dumps[tag]["alive"],
                   dumps[tag]["maxAlive"], dumps[tag]["spawned"],
                   dumps[tag]["simFrame"]))

    # A/B：不该派生发射器（粒子系统开着，但水体没水花）
    check(dumps["A"] is not None and dumps["A"]["emitters"] == 0,
          "A splash=0 → 零发射器（老场景基线不变）")
    check(dumps["B"] is not None and dumps["B"]["emitters"] == 0,
          "B waves=0 → 零发射器（平静水面不冒水珠）")

    # C：该派生且真发射
    check(dumps["C"] is not None and dumps["C"]["emitters"] >= 1,
          "C splash=1+waves=8 → 至少 1 个水花发射器")
    # ⚠ 不断言 spawned>0：fs.spawned 是"上一轮回读的本帧发射数"（瞬时值），
    #   6~52 颗/秒下抓到某帧恰好 0 发射很正常。用 maxAlive（窗口峰值）+ alive
    #   （当前存活）—— 两者都是稳定状态量，才是"真的发射了"的证据。
    check(dumps["C"] is not None and dumps["C"]["maxAlive"] > 0,
          "C 水花窗口峰值 maxAlive > 0（真的发射过）")
    check(dumps["C"] is not None and dumps["C"]["alive"] > 0,
          "C GPU 侧 alive > 0（粒子真的活着）")

    # 零 Vulkan validation error
    check(len(all_errs) == 0, "三场景零 VUID / validation error")
    if all_errs:
        for e in all_errs[:8]:
            print("     " + e)

    print("结果: %s (pass=%d fail=%d)" %
          ("PASS" if g_fail == 0 else "FAIL", g_pass, g_fail))
    return 0 if g_fail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
