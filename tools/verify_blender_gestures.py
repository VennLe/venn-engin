#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""#471 Blender 式操作手感端到端验收（A~D）。

验什么
======
A 判定层自检：`Editor.exe --selftest=gesture` → GESTURE-TOTAL pass=N fail=0，
  覆盖 Tab 轻点⇄长按分流、右键点击⇄拖拽、衰减半径钳制与曲线单调性。
B 自检套件表：`--selftest=all` → 20 套件全绿（新增第 20 个 gesture）。
C 面板锚点：`MYVK_EDITMODE=modeling` 起编辑器 → logRect 打出
  MD-PROP / MD-PROP-RADIUS，证明 O 开关与半径滑条真的上屏。
D 真键鼠手感：Tab 轻点切模式（GESTURE-TAB-TAP）、长按甩扇区不切模式、
  右键点击细分（GESTURE-SUBDIV tris 递增）、O 开关（GESTURE-PROP on=1）。

⚠ 纪律：不改任何既有 verify_*.py 判据、不改 196 例 DEFAULT、不跑全量
  --all。本脚本只登记影响面，不进 DEFAULT。

用法：
    python tools/verify_blender_gestures.py
    python tools/verify_blender_gestures.py --only ABC
"""

import argparse
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import verify_flags as F  # noqa: E402
from capture_window import user32  # noqa: E402
from verify_add_menu import kill_stale_editors, LogTap  # noqa: E402
from verify_asset_drag import client_to_screen  # noqa: E402

BIN = F.BIN
EDITOR_EXE = os.path.join(BIN, "Editor.exe")
SCENE_REL = "scenes/levels/script_demo.json"

VK_TAB = 0x09
VK_O = 0x4F
KEYEVENTF_KEYUP = 0x0002
MOUSEEVENTF_RIGHTDOWN = 0x0008
MOUSEEVENTF_RIGHTUP = 0x0010

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


def selftest(suite, anchor):
    out = subprocess.run([EDITOR_EXE, "--selftest=" + suite],
                         cwd=BIN, capture_output=True, timeout=120)
    text = (out.stdout or b"").decode("utf-8", "replace")
    m = re.search(anchor, text)
    check(suite + " selftest ran", bool(m), m.group(0) if m else "no anchor")
    return text, m


# ---------------------------------------------------------------- A

def a_group():
    print("\n-- A · gesture decision layer selftest --")
    _, m = selftest("gesture",
                    r"GESTURE-TOTAL pass=(?P<pass>\d+) fail=(?P<fail>\d+)")
    if m:
        check("gesture selftest all pass", int(m.group("fail")) == 0,
              m.group(0))
        check("gesture assertions non-trivial", int(m.group("pass")) >= 25,
              m.group(0))


# ---------------------------------------------------------------- B

def b_group():
    print("\n-- B · selftest suite table --")
    _, m = selftest(
        "all", r"EDITOR-SELFTEST-TOTAL suites=(?P<suites>\d+) "
               r"pass=(?P<pass>\d+) fail=(?P<fail>\d+)")
    if m:
        check("suite count is 20", int(m.group("suites")) == 20, m.group(0))
        check("all suites pass", int(m.group("fail")) == 0 and
              int(m.group("pass")) == int(m.group("suites")), m.group(0))


# ---------------------------------------------------------------- C

def rect_in(lines, tag):
    """logRect 的行形如 `MD-PROP=(x0,y0)-(x1,y1) ...`，没有 "RECT" 字样。
    用 `tag=` 精确匹配，避免 `MD-PROP` 误命中 `MD-PROP-RADIUS`。"""
    for ln in lines:
        if tag + "=" in ln:
            return ln
    return None


def c_group():
    print("\n-- C · proportional editing panel anchors --")
    kill_stale_editors()
    proc, hwnd, tap = F.run_editor(
        scene=SCENE_REL, timeout=75.0,
        env_extra={"MYVK_EDITMODE": "modeling",
                   "MYVK_EDITOR_SELECT": "Ground"})
    try:
        lines = F.snap(tap)
        check("editor window opened", bool(hwnd), "" if hwnd else "no window")
        for tag in ("MD-PROP-RADIUS", "MD-PROP"):
            r = rect_in(lines, tag)
            check(tag + " rect logged", r is not None, (r or "")[:100])
        hit = [l for l in lines if "EDITMODE modeling" in l]
        check("started in modeling mode", bool(hit),
              hit[0] if hit else "no EDITMODE modeling")
    finally:
        F.close(proc)


# ---------------------------------------------------------------- D

def ensure_foreground(hwnd):
    if user32.GetForegroundWindow() == hwnd:
        return True
    user32.keybd_event(0x12, 0, 0, 0)
    user32.keybd_event(0x12, 0, 2, 0)
    user32.SetForegroundWindow(hwnd)
    time.sleep(0.25)
    if user32.GetForegroundWindow() != hwnd:
        user32.SwitchToThisWindow(hwnd, True)
        time.sleep(0.25)
    return user32.GetForegroundWindow() == hwnd


def mouse_to(hwnd, x, y):
    user32.SetCursorPos(*client_to_screen(hwnd, int(x), int(y)))


def vp_center(tap):
    """从 logRect 的 VP-RECT 行取视口中心（客户区坐标）。"""
    for ln in reversed(F.snap(tap)):
        if "VP-RECT" in ln:
            nums = re.findall(r"-?\d+(?:\.\d+)?", ln)
            if len(nums) >= 4:
                x0, y0, x1, y1 = (float(v) for v in nums[:4])
                return (x0 + x1) * 0.5, (y0 + y1) * 0.5
    return None


def wait_lines(tap, needle, secs=8.0):
    end = time.time() + secs
    while time.time() < end:
        if any(needle in l for l in F.snap(tap)):
            return True
        time.sleep(0.15)
    return False


def count_lines(tap, needle):
    return sum(1 for l in F.snap(tap) if needle in l)


def tab_tap(hwnd, cx, cy, hold=0.08):
    ensure_foreground(hwnd)
    mouse_to(hwnd, cx, cy)
    time.sleep(0.30)
    mouse_to(hwnd, cx, cy)
    time.sleep(0.18)
    user32.keybd_event(VK_TAB, 0, 0, 0)
    time.sleep(hold)
    user32.keybd_event(VK_TAB, 0, KEYEVENTF_KEYUP, 0)
    time.sleep(0.55)


def tab_hold_sector(hwnd, cx, cy):
    """长按 Tab 并甩向右扇区（70px）——必须维持径向菜单语义，不切模式。"""
    ensure_foreground(hwnd)
    mouse_to(hwnd, cx, cy)
    time.sleep(0.30)
    mouse_to(hwnd, cx, cy)
    time.sleep(0.18)
    user32.keybd_event(VK_TAB, 0, 0, 0)
    time.sleep(0.30)
    mouse_to(hwnd, cx + 70, cy)
    time.sleep(0.45)
    user32.keybd_event(VK_TAB, 0, KEYEVENTF_KEYUP, 0)
    time.sleep(0.55)


def right_click(hwnd, x, y):
    ensure_foreground(hwnd)
    mouse_to(hwnd, x, y)
    time.sleep(0.28)
    mouse_to(hwnd, x, y)
    time.sleep(0.15)
    user32.mouse_event(MOUSEEVENTF_RIGHTDOWN, 0, 0, 0, 0)
    time.sleep(0.10)
    user32.mouse_event(MOUSEEVENTF_RIGHTUP, 0, 0, 0, 0)
    time.sleep(0.55)


def pm_tap_key(hwnd, vk, sc):
    """发一个普通字母/数字键。

    ⚠ 必须走 `PostMessageW(WM_KEYDOWN/WM_KEYUP)` 且**带扫描码**：本工程
    的建模快捷键用例（verify_toolkit_round2.py::tap_key）就是这么发的。
    `keybd_event` 在这套 GLFW + ImGui 组合里能到 Tab，却到不了 O / 1 ——
    用错通道的表现是"功能没接线"，其实是探针发丢了。
    down 与 up 之间必须跨帧（0.18s），否则 ImGui::IsKeyPressed 采不到。
    """
    WM_KEYDOWN, WM_KEYUP = 0x0100, 0x0101
    user32.PostMessageW(hwnd, WM_KEYDOWN, vk, (sc << 16) | 1)
    time.sleep(0.18)
    user32.PostMessageW(hwnd, WM_KEYUP, vk, (sc << 16) | 0xC0000001)
    time.sleep(0.40)


def dump_diag(tap, suffix):
    diag = os.path.join(ROOT, "..", "_venn_verify", "_regression",
                        "gesture_diag%s.log" % suffix)
    with open(diag, "w", encoding="utf-8") as f:
        f.write("\n".join(F.snap(tap)))


def d1_d3_tap_and_subdivide():
    """用户主链路：Tab 轻点进建模 → 右键连续细分。"""
    print("\n-- D1/D3 · Tab tap → modeling → right-click subdivide --")
    kill_stale_editors()
    proc, hwnd, tap = F.run_editor(
        scene=SCENE_REL, timeout=75.0,
        env_extra={"MYVK_EDITOR_SELECT": "Ground"})
    try:
        check("editor window opened", bool(hwnd), "" if hwnd else "no window")
        if not hwnd:
            return
        c = vp_center(tap)
        check("viewport rect available", c is not None, str(c))
        if not c:
            return
        cx, cy = c

        # D1 Tab 轻点 → 切到建模模式
        n0 = count_lines(tap, "GESTURE-TAB-TAP")
        tab_tap(hwnd, cx, cy)
        got = wait_lines(tap, "GESTURE-TAB-TAP")
        check("D1 Tab tap fires gesture", got,
              "count %d->%d" % (n0, count_lines(tap, "GESTURE-TAB-TAP")))
        hit = [l for l in F.snap(tap) if "GESTURE-TAB-TAP" in l]
        check("D1 tap entered modeling mode",
              bool(hit) and "to=modeling" in hit[-1],
              hit[-1] if hit else "no tap line")
        check("D1 EDITMODE modeling logged",
              any("EDITMODE modeling" in l for l in F.snap(tap)),
              "setEditMode reached")

        # D3 建模模式右键点击 → 细分（tris 递增）
        n2 = count_lines(tap, "GESTURE-SUBDIV tris=")
        right_click(hwnd, cx, cy)
        ok = wait_lines(tap, "GESTURE-SUBDIV tris=")
        check("D3 right-click triggered subdivide", ok,
              "subdiv lines %d->%d" %
              (n2, count_lines(tap, "GESTURE-SUBDIV tris=")))
        sub = [l for l in F.snap(tap) if "GESTURE-SUBDIV tris=" in l]
        if sub:
            m = re.search(r"tris=(\d+)->(\d+)", sub[-1])
            check("D3 triangle count grew", bool(m) and
                  int(m.group(2)) > int(m.group(1)),
                  sub[-1])
        # 再点一次，验证"多分几次"可叠加
        n3 = count_lines(tap, "GESTURE-SUBDIV tris=")
        right_click(hwnd, cx, cy)
        check("D3 repeat right-click subdivides again",
              wait_lines(tap, "GESTURE-SUBDIV tris=") and
              count_lines(tap, "GESTURE-SUBDIV tris=") > n3,
              "count %d->%d" % (n3, count_lines(tap, "GESTURE-SUBDIV tris=")))
        dump_diag(tap, "_d1d3")
    finally:
        F.close(proc)


def d2_hold_keeps_radial():
    """长按 Tab 甩扇区必须维持原径向菜单语义，不切编辑模式。

    ⚠ 独立实例：Tab 是 ImGui 的键盘导航键，一次轻点会把焦点挪到下一个
    控件；同一实例里紧接着再发长按，径向菜单可能收不到键。既有
    verify_selection_modes.py 的 B 组也是每段独立跑的。
    """
    print("\n-- D2 · long-press Tab keeps radial menu --")
    kill_stale_editors()
    proc, hwnd, tap = F.run_editor(
        scene=SCENE_REL, timeout=75.0,
        env_extra={"MYVK_EDITOR_SELECT": "Ground"})
    try:
        check("D2 editor window opened", bool(hwnd), "" if hwnd else "no window")
        if not hwnd:
            return
        c = vp_center(tap)
        check("D2 viewport rect available", c is not None, str(c))
        if not c:
            return
        cx, cy = c
        before = count_lines(tap, "GESTURE-TAB-TAP")
        tab_hold_sector(hwnd, cx, cy)
        check("D2 hold does not toggle edit mode",
              count_lines(tap, "GESTURE-TAB-TAP") == before,
              "tap count stayed %d" % before)
        closes = [l for l in F.snap(tap) if "SEL-RADIAL close" in l]
        check("D2 radial closed with hold gesture",
              bool(closes) and "gesture=hold" in closes[-1],
              closes[-1] if closes else "no close line")
        check("D2 radial switched selection mode to box",
              any("SELMODE box" in l for l in F.snap(tap)),
              "SELMODE box present")
        dump_diag(tap, "_d2")
    finally:
        F.close(proc)


def d4_proportional_o():
    """O 键开关比例编辑；[ / ] 调半径。

    ⚠ 独立实例 + PostMessageW 带扫描码（见 pm_tap_key 的说明）。
    """
    print("\n-- D4 · O toggles proportional editing --")
    kill_stale_editors()
    proc, hwnd, tap = F.run_editor(
        scene=SCENE_REL, timeout=75.0,
        env_extra={"MYVK_EDITMODE": "modeling",
                   "MYVK_EDITOR_SELECT": "Ground"})
    try:
        check("D4 editor window opened", bool(hwnd), "" if hwnd else "no window")
        if not hwnd:
            return
        time.sleep(1.0)
        n4 = count_lines(tap, "GESTURE-PROP on=")
        pm_tap_key(hwnd, VK_O, 0x18)   # 'O' 扫描码 0x18
        prop = [l for l in F.snap(tap) if "GESTURE-PROP on=" in l]
        check("D4 O toggles proportional editing",
              len(prop) > n4, "prop lines %d->%d" % (n4, len(prop)))
        check("D4 proportional is ON", bool(prop) and "on=1" in prop[-1],
              prop[-1] if prop else "no prop line")

        # ] 增大半径
        n5 = count_lines(tap, "GESTURE-PROP-RADIUS")
        pm_tap_key(hwnd, 0xDD, 0x1B)   # ']' 扫描码 0x1B
        rad = [l for l in F.snap(tap) if "GESTURE-PROP-RADIUS" in l]
        check("D4 ] adjusts radius", len(rad) > n5,
              rad[-1] if rad else "no radius line")
        if rad:
            m = re.search(r"radius=(\d+)", rad[-1])
            check("D4 radius stepped up from 120", bool(m) and
                  int(m.group(1)) == 136,
                  rad[-1])
        # 再按一次 O 关闭
        pm_tap_key(hwnd, VK_O, 0x18)
        prop2 = [l for l in F.snap(tap) if "GESTURE-PROP on=" in l]
        check("D4 O toggles back OFF", bool(prop2) and "on=0" in prop2[-1],
              prop2[-1] if prop2 else "no prop line")
        dump_diag(tap, "_d4")
    finally:
        F.close(proc)


def d_group():
    print("\n-- D · real keyboard/mouse gesture feel --")
    d1_d3_tap_and_subdivide()
    d2_hold_keeps_radial()
    d4_proportional_o()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="e.g. ABC")
    args = ap.parse_args()
    want = set(args.only.upper()) if args.only else {"A", "B", "C", "D"}

    print("=" * 78)
    print("#471 Blender 式操作手感验收")
    print("=" * 78)
    try:
        if "A" in want: a_group()
        if "B" in want: b_group()
        if "C" in want: c_group()
        if "D" in want: d_group()
    finally:
        pass

    passed = sum(1 for _, ok, _ in results if ok)
    total = len(results)
    print("\nGESTUREFEEL-TOTAL pass=%d fail=%d" % (passed, total - passed))
    print("结果: %s" % ("PASS" if passed == total else "FAIL"))
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
