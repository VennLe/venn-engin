#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""抓材质编辑器面板截图，可选：真实点击第一个常量节点以展示「节点属性」。

用法：
  python tools/capture_matgraph_demo.py \
      --material materials/tutorial_house/marble.vmat \
      --out docs/screenshots/.../mat_marble.png

坐标说明：--node-x/--node-y 是**客户区像素**，与 capture_window 截出的图 1:1。
默认点 (360,230)，对应 1600x900 布局下第一个常量节点（Color）。
"""
from __future__ import annotations

import argparse
import ctypes
import ctypes.wintypes as wt
import os
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))

from capture_window import (capture_stable, find_window, user32)  # noqa: E402

EXE = ROOT / "build" / "bin" / "Editor.exe"
SCENE = ROOT / "assets" / "scenes" / "tutorial_house" / "house_demo.json"


def force_foreground(hwnd) -> None:
    """Windows 前台规则：先模拟一次 ALT，之后 SetForegroundWindow 才放行。"""
    user32.keybd_event(0x12, 0, 0, 0)      # ALT down
    user32.keybd_event(0x12, 0, 2, 0)      # ALT up
    user32.SetForegroundWindow(hwnd)
    time.sleep(0.6)


def client_to_screen(hwnd, x: int, y: int) -> tuple[int, int]:
    p = wt.POINT(x, y)
    user32.ClientToScreen(hwnd, ctypes.byref(p))
    return p.x, p.y


def click(hwnd, x: int, y: int) -> None:
    sx, sy = client_to_screen(hwnd, x, y)
    user32.SetCursorPos(sx, sy)
    time.sleep(0.2)
    user32.mouse_event(0x0002, 0, 0, 0, 0)   # LEFTDOWN
    time.sleep(0.12)
    user32.mouse_event(0x0004, 0, 0, 0, 0)   # LEFTUP
    time.sleep(0.4)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--material", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--node-x", type=int, default=360)
    ap.add_argument("--node-y", type=int, default=230)
    ap.add_argument("--wait", type=float, default=7.0)
    ap.add_argument("--no-click", action="store_true")
    args = ap.parse_args()

    env = dict(os.environ)
    env.update({
        "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_EDITOR_SCENE": str(SCENE),
        "MYVK_MATGRAPH_OPEN": args.material,
        "MYVK_MATERIAL_GRAPH": "1",
        "MYVK_LOG_RECTS": "1",
    })
    proc = subprocess.Popen([str(EXE)], cwd=str(EXE.parent), env=env)
    try:
        hwnd = find_window("Venn Editor", timeout=25.0)
        if not hwnd:
            print("未找到 Venn Editor 窗口")
            return 2
        force_foreground(hwnd)
        user32.ShowWindow(hwnd, 9)
        user32.SetWindowPos(hwnd, 0, 0, 0, 1600, 900, 0x0002 | 0x0004)
        time.sleep(args.wait)
        force_foreground(hwnd)
        if not args.no_click:
            click(hwnd, args.node_x, args.node_y)
        img = capture_stable(hwnd, tries=16, delay=0.35)
        if img is None:
            print("截图失败：只拿到空帧")
            return 3
        out = Path(args.out)
        out.parent.mkdir(parents=True, exist_ok=True)
        img.save(out)
        print("saved", out, img.size, "click=",
              ("none" if args.no_click else f"{args.node_x},{args.node_y}"))
        return 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()


if __name__ == "__main__":
    raise SystemExit(main())
