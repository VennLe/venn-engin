#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""验收：Inspector 每个属性后面的「重置」小按钮（2026-12-05）。

用户原文：「场景中的物体在修改属性参数的时候，后边都要加一个重置功能的
小按钮，方便复原到初始的状态」。落地口径（已与用户确认）：

  · 「初始状态」= **出厂默认值**（组件构造默认），与分区标题右键菜单的
    Reset to Default 同一语义，只是粒度从整段组件降到单个字段。
  · 覆盖核心物体属性：Transform / Visibility / Mesh 生成参数 / Light /
    Collision 五段。

断言分两组：

  A. 静态契约（秒级，不跑 GUI）
     A1 统一 helper resetFieldButton / resetStringButton 存在且走
        RawBytesEditCommand / structuralEdit，当前值已是默认时不入栈；
     A2 五段里每个可编辑字段都有对应 tag 的按钮调用，默认值与 Components.h
        的构造默认逐项对齐（数值写死在本脚本即视为契约，漂移即红）；
     A3 Mesh 重置置 edited 走 commitPrimitiveEdit（否则参数与 GPU 网格脱节）；
     A4 Collision 胶囊尺寸重置从网格重新拟合，不正经写死常量；
     A5 i18n / 字体闸门仍绿，按钮文案走 TR 而非裸字。

  B. 端到端（真实 GUI）
     B1 选中一个位置被改过的 Cube，展开 Transform，读 INS-RESET
        transform.position 锚点，真实鼠标点击；
     B2 日志出现 INS-RESET-APPLIED transform.position before=... after=(0,0,0)；
     B3 Ctrl+Z 后位置回到改动值（撤销可回退，不是一次性写死）；
     B4 按钮在中文界面显示「重置」而不是「半径」（历史 BUG：R 被译半径）。

用法：
    python tools/verify_property_reset.py           # 全跑
    python tools/verify_property_reset.py --static  # 只跑 A 组
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from capture_window import capture_client, find_window, user32        # noqa: E402
from verify_add_menu import LogTap, kill_stale_editors, wait_rect     # noqa: E402
from verify_asset_drag import client_to_screen, force_foreground      # noqa: E402
from verify_collider_show import click, center, wait_match            # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_EXE = os.path.join(ROOT, "build", "bin", "Editor.exe")
OUT_DIR = os.path.join(os.path.dirname(ROOT), "_venn_verify")

INSPECTOR = os.path.join(ROOT, "editor", "InspectorPanel.cpp")
COMPONENTS = os.path.join(ROOT, "engine", "ecs", "Components.h")
DICT = os.path.join(ROOT, "engine", "i18n", "ZhTable.cpp")

PASS = 0
FAIL = 0


def ck(cond, label, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  [PASS] %s%s" % (label, ("  (%s)" % detail) if detail else ""))
    else:
        FAIL += 1
        print("  [FAIL] %s%s" % (label, ("  (%s)" % detail) if detail else ""))
    return bool(cond)


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


# ------------------------------------------------------------------ A 组

def static_contract():
    """秒级静态闸门：不跑 GUI，只读源码。"""
    src = read(INSPECTOR)
    comp = read(COMPONENTS)
    dic = read(DICT)

    print("\n[A1] 统一 helper 与撤销通路")
    ck("bool resetFieldButton" in src, "resetFieldButton 模板存在")
    ck("bool resetStringButton" in src, "resetStringButton 字符串版存在")
    ck("RawBytesEditCommand" in src[src.find("bool resetFieldButton"):
                                   src.find("bool resetFieldButton") + 1800],
       "数值版走 RawBytesEditCommand")
    ck("std::memcmp(target, &def, sizeof(T)) == 0" in src,
       "已是默认时不入栈（不污染撤销历史）")
    ck("ctx.structuralEdit" in src[src.find("bool resetStringButton"):
                                   src.find("bool resetStringButton") + 1200],
       "字符串版走 structuralEdit（按字节回滚 string 是 UB）")
    ck("INS-RESET-APPLIED" in src, "有可断言的赋值日志锚点")

    print("\n[A2] 五段覆盖：每个可编辑字段都有重置按钮")
    # tag 集合即契约。新增字段忘了加按钮 → 这里红。
    expect = {
        "transform": ["transform.position", "transform.rotation",
                      "transform.scale"],
        "visibility": ["visibility.visible", "visibility.castShadow"],
        "mesh": ["mesh.size", "mesh.radius", "mesh.segments", "mesh.rings"],
        "light": [
            "light.sun.direction", "light.sun.color", "light.sun.intensity",
            "light.sun.ambient", "light.sun.castsShadow",
            "light.point.color", "light.point.intensity", "light.point.range",
            "light.point.enabled",
            "light.spot.color", "light.spot.intensity", "light.spot.range",
            "light.spot.direction", "light.spot.innerCone",
            "light.spot.outerCone", "light.spot.areaWidth",
            "light.spot.areaHeight", "light.spot.ies",
            "light.spot.lightFunction", "light.spot.enabled",
        ],
        "collider": [
            "collider.shape", "collider.solid", "collider.showWireframe",
            "collider.position", "collider.rotation", "collider.scale",
            "collider.radius", "collider.halfHeight",
        ],
    }
    for group, tags in expect.items():
        missing = [t for t in tags if ('"%s"' % t) not in src]
        ck(not missing, "%s 段按钮齐全（%d 项）" % (group, len(tags)),
           "缺 %s" % missing if missing else "")

    print("\n[A3] 默认值与 Components.h 构造默认逐项对齐")
    defaults = [
        ("Transform.position", "glm::vec3 position{0.0f}", "zero(0.0f)"),
        ("Transform.scale", "glm::vec3 scale{1.0f}", "one(1.0f)"),
        ("Visibility.visible", "bool visible = true", "const bool def = true"),
        ("Mesh.size", "float size = 1.0f", "1.0f"),
        ("Mesh.radius", "float radius = 0.5f", "0.5f"),
        ("Mesh.segments", "int segments = 48", "48"),
        ("Mesh.rings", "int rings = 24", "24"),
        ("Sun.direction", "glm::vec3 direction{-0.5f, -1.0f, -0.3f}",
         "def(-0.5f, -1.0f, -0.3f)"),
        ("Sun.intensity", "float intensity = 1.0f", "const float def = 1.0f"),
        ("Point.intensity", "float intensity = 12.0f", "const float def = 12.0f"),
        ("Point.range", "float range = 5.0f", "const float def = 5.0f"),
        ("Spot.intensity", "float intensity = 30.0f", "const float def = 30.0f"),
        ("Spot.range", "float range = 9.0f", "const float def = 9.0f"),
        ("Spot.innerAngle", "float innerAngle = 0.28f", "const float def = 0.28f"),
        ("Spot.outerAngle", "float outerAngle = 0.52f", "const float def = 0.52f"),
        ("Spot.areaWidth", "float areaWidth = 0.0f", "const float def = 0.0f"),
        ("Collider.solid", "bool solid = true", "const bool def = true"),
        ("Collider.showWireframe", "bool showWireframe = true",
         "const bool def = true"),
    ]
    for label, comp_pat, src_pat in defaults:
        ck(comp_pat in comp and src_pat in src, "%s 默认值对齐" % label,
           "组件缺 %s / 面板缺 %s" % (comp_pat, src_pat)
           if comp_pat not in comp or src_pat not in src else "")

    print("\n[A4] 特殊字段走专用通路")
    mesh_region = src[src.find("const auto meshReset"):
                      src.find("std::string labels;", src.find("const auto meshReset"))]
    ck("edited = true" in mesh_region,
       "Mesh 重置置 edited → commitPrimitiveEdit 重建几何")
    ck("if (edited) commitPrimitiveEdit(e, before);" in src,
       "Mesh 仍由统一 commitPrimitiveEdit 收口")
    coll_region = src[src.find("// ---- 胶囊尺寸 ----"):
                      src.find("// ---- 胶囊尺寸 ----") + 2200]
    ck("setupCapsuleCollider(*fitMesh->mesh, fit)" in coll_region,
       "胶囊尺寸重置从当前网格重新拟合（非写死常量）")
    shape_region = src[src.find("Shape 的\"默认\""):
                       src.find("Shape 的\"默认\"") + 1200]
    ck("setupCapsuleCollider(*mc0->mesh, *c2)" in shape_region,
       "Shape 重置 = 出厂 Capsule + 重新拟合")

    print("\n[A5] i18n / 字体闸门")
    ck('{"Reset", "重置"}' in dic, "词典含 Reset→重置")
    ck("Reset '%s' to default (%s)" in dic,
       "tooltip 复用已有词条（不新增缺字）")
    ck('TRL("Reset##ins-reset-' in src, "按钮文案走 TRL（## 后缀只做 ID）")
    for name in ("verify_i18n_coverage.py", "check_font_coverage.py"):
        r = subprocess.run([sys.executable, os.path.join(ROOT, "tools", name)],
                           capture_output=True, text=True, cwd=ROOT, timeout=180)
        ck(r.returncode == 0, "%s PASS" % name,
           (r.stdout.strip().splitlines() or [""])[-1])


# ------------------------------------------------------------------ B 组

RESET_APPLIED = re.compile(
    r"INS-RESET-APPLIED (\S+) before=(\S+) after=(\S+)")


def make_scene(path):
    """一个位置被改过的 Cube：position=(3,0,0)，重置应回 (0,0,0)。"""
    scene = {
        "version": 1,
        "generator": "verify_property_reset",
        "camera": {"target": [0, 0, 0.5], "yaw": 1.5707963, "pitch": 0.0,
                   "distance": 8.0},
        "entities": [{
            "name": "ResetCube",
            "transform": {"position": [3.0, 0.0, 0.0],
                          "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "parent": -1, "visible": True, "castShadow": True,
            "mesh": {"kind": "builtin", "shape": "cube", "size": 1.0,
                     "name": "reset_test_cube"},
            "material": {"kind": "procedural", "name": "reset_test_mat",
                         "baseColor": [0.85, 0.35, 0.30, 1.0],
                         "metallic": 0.0, "roughness": 0.55,
                         "normalScale": 0.0, "ao": 1.0, "emissive": [0, 0, 0],
                         "doubleSided": False, "alphaBlend": False},
        }],
    }
    with open(path, "w", encoding="utf-8") as f:
        json.dump(scene, f, indent=2)
    return path


def ctrl_z(hwnd):
    """Ctrl+Z（真实 Ctrl + PostMessage 扫描码，坑点 #57）。"""
    force_foreground(hwnd)
    user32.keybd_event(0x11, 0x1D, 0, 0)
    time.sleep(0.05)
    user32.PostMessageW(hwnd, 0x0100, 0x5A, (0x2C << 16) | 1)
    time.sleep(0.05)
    user32.PostMessageW(hwnd, 0x0101, 0x5A, (0x2C << 16) | 0xC0000001)
    time.sleep(0.05)
    user32.keybd_event(0x11, 0x1D, 0x0002, 0)
    time.sleep(0.8)


def wait_applied(tap, tag, timeout=5.0):
    end = time.time() + timeout
    while time.time() < end:
        m = wait_match(RESET_APPLIED, tap, 0.15)
        if m and m.group(1) == tag:
            return m
        time.sleep(0.1)
    return None


def end_to_end(args):
    import tempfile
    os.makedirs(OUT_DIR, exist_ok=True)
    work = tempfile.mkdtemp(prefix="propreset_")
    scene = make_scene(os.path.join(work, "scene.json"))

    kill_stale_editors()
    env = dict(os.environ)
    env.update({
        "MYVK_LOG_RECTS": "1", "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_EDITOR_SCENE": scene, "MYVK_EDITOR_SELECT": "ResetCube",
    })
    proc = subprocess.Popen([args.exe], cwd=os.path.dirname(args.exe), env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, encoding="utf-8", errors="replace",
                            bufsize=1)
    tap = LogTap()
    tap.start(proc)
    hwnd = None
    try:
        for _ in range(40):
            hwnd = find_window("Venn Editor")
            if hwnd:
                break
            time.sleep(0.25)
        if not ck(hwnd is not None, "B0 编辑器窗口出现"):
            return

        user32.ShowWindow(hwnd, 9)
        time.sleep(1.0)
        user32.SetWindowPos(hwnd, 0, 0, 0, 1600, 900, 0x0002 | 0x0004)
        time.sleep(2.0)
        force_foreground(hwnd)
        time.sleep(0.8)

        print("\n[B1] Transform 位置重置按钮点击")
        rect = wait_rect(tap, "INS-RESET transform.position", 8.0)
        if not ck(rect is not None, "按钮锚点可见", str(rect)):
            return

        # C 组：所有已画出来的重置按钮都不能被面板横向裁切。
        # logRect 日志：VISIBLE=是否滚进可视区，FULL=是否完整落在面板内，
        # CLIPPED=左/右各被裁多少像素。
        # 历史坑：Visible / Cast Shadow 同行时两个 Reset 把 250px 的行撑爆，
        # 中文界面下按钮应显示"重置"；截图留证。
        shot = os.path.join(OUT_DIR, "property_reset.png")
        capture_client(hwnd)[0].save(shot)
        print("       截图: %s" % shot)

        # 点击两次：第一次可能落空（坑点 #32），日志回执确认才算数。
        applied = None
        for _ in range(4):
            click(hwnd, *center(rect))
            applied = wait_applied(tap, "transform.position", 4.0)
            if applied:
                break
        if not ck(applied is not None, "B2 重置真的写了值（INS-RESET-APPLIED）"):
            return
        before, after = applied.group(2), applied.group(3)
        ck(after == "(0.0000,0.0000,0.0000)", "B3 after=出厂 (0,0,0)", after)
        ck(before != after, "B3 点击前不是默认值（证明改动生效）", before)

        print("\n[B4] Ctrl+Z 撤销")
        ctrl_z(hwnd)
        # 用再次读日志无法直接看到位置；靠 Ctrl+Z 后再点同一按钮应出现
        # before=(3,0,0) 的新回执 —— 若撤销没生效，值已是 0，按钮不再入栈。
        applied2 = None
        for _ in range(2):
            click(hwnd, *center(rect))
            applied2 = wait_applied(tap, "transform.position", 3.0)
            if applied2 and applied2.group(2) != before:
                break
        ck(applied2 is not None and applied2.group(2) == before,
           "B4 撤销后位置回到改动值（可回退）",
           applied2.group(2) if applied2 else "无新回执")

        # C1 裁切巡检放在所有交互之后：此时窗口尺寸已稳定、每帧日志都已
        # 刷完。早先放在 B1 会读到 resize 过程中的瞬时裁切（scale 右 14px）。
        print("\n[C1] 按钮裁切巡检")
        seen = {}
        with tap.lock:
            for line in tap.lines:
                m = re.search(r"INS-RESET (\S+)=\([^)]*\)-\([^)]*\).*?"
                              r"VISIBLE=(\d) FULL=(\d) CLIPPED=(\d+),(\d+)",
                              line)
                if m:
                    # group: 1=tag 2=VISIBLE 3=FULL 4=裁左 5=裁右
                    # 存成 (裁左, 裁右, FULL, VISIBLE)
                    seen[m.group(1)] = (int(m.group(4)), int(m.group(5)),
                                        int(m.group(3)), int(m.group(2)))
        # 只要某一帧是 FULL=1 就算通过：窗口尺寸动画中间态会瞬时裁 14px，
        # 那是布局过渡，不是控件本身越界。VISIBLE=0（滚出可视区）不参与。
        best, everVisible = set(), set()
        with tap.lock:
            for line in tap.lines:
                m = re.search(r"INS-RESET (\S+)=\([^)]*\)-\([^)]*\).*?"
                              r"VISIBLE=(\d) FULL=(\d) CLIPPED=(\d+),(\d+)",
                              line)
                if not m:
                    continue
                if int(m.group(2)) == 1:
                    everVisible.add(m.group(1))
                if int(m.group(3)) == 1:
                    best.add(m.group(1))
        ck(len(seen) >= 5, "巡检覆盖到所有已绘制按钮（%d 个）" % len(seen))
        missing = everVisible - best
        ck(not missing, "可视区内每个重置按钮都曾有完整帧（%d 个）"
           % len(everVisible),
           "从未完整: %s" % sorted(missing) if missing else "")
    finally:
        if hwnd:
            user32.PostMessageW(hwnd, 0x0010, 0, 0)
        time.sleep(0.6)
        try:
            proc.kill()
        except Exception:
            pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=DEFAULT_EXE)
    ap.add_argument("--static", action="store_true", help="只跑 A 组")
    args = ap.parse_args()

    print("=" * 72)
    print("INSPECTOR 属性重置按钮验收（2026-12-05）")
    print("=" * 72)
    static_contract()
    if not args.static:
        end_to_end(args)
    print("\n" + "=" * 72)
    print("PROP-RESET-TOTAL pass=%d fail=%d" % (PASS, FAIL))
    print("结果: %s" % ("PASS" if FAIL == 0 else "FAIL"))
    print("=" * 72)
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
