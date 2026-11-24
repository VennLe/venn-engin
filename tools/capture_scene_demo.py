#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""抓「小屋案例」分阶段场景截图，并把鼠标停到视口中性位置避免工具提示。

用法：
  python tools/capture_scene_demo.py --scene assets/scenes/tutorial_house/stage1_floor.json \
      --out docs/screenshots/material_editor_house_demo/02_stage1_wood_floor.png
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

from capture_window import capture_stable, find_window, user32  # noqa: E402

EXE = ROOT / "build" / "bin" / "Editor.exe"


def force_foreground(hwnd) -> None:
    user32.keybd_event(0x12, 0, 0, 0)
    user32.keybd_event(0x12, 0, 2, 0)
    user32.SetForegroundWindow(hwnd)
    time.sleep(0.6)


def park_cursor(hwnd, x: int, y: int) -> None:
    p = wt.POINT(x, y)
    user32.ClientToScreen(hwnd, ctypes.byref(p))
    user32.SetCursorPos(p.x, p.y)
    time.sleep(0.5)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--scene", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--size", default="1600x900")
    ap.add_argument("--wait", type=float, default=6.0)
    ap.add_argument("--cursor-x", type=int, default=790)
    ap.add_argument("--cursor-y", type=int, default=500)
    args = ap.parse_args()

    env = dict(os.environ)
    env.update({
        "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_EDITOR_SCENE": str(Path(args.scene).resolve()),
        "MYVK_EDITOR_NO_HUD": "1",
    })
    proc = subprocess.Popen([str(EXE)], cwd=str(EXE.parent), env=env)
    try:
        hwnd = find_window("Venn Editor", timeout=25.0)
        if not hwnd:
            print("未找到 Venn Editor 窗口")
            return 2
        force_foreground(hwnd)
        user32.ShowWindow(hwnd, 9)
        w, h = (int(v) for v in args.size.lower().split("x"))
        user32.SetWindowPos(hwnd, 0, 0, 0, w, h, 0x0002 | 0x0004)
        time.sleep(args.wait)
        force_foreground(hwnd)
        park_cursor(hwnd, args.cursor_x, args.cursor_y)
        img = capture_stable(hwnd, tries=16, delay=0.35)
        if img is None:
            print("截图失败：空帧")
            return 3
        out = Path(args.out)
        out.parent.mkdir(parents=True, exist_ok=True)
        img.save(out)
        print("saved", out, img.size)
        return 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()


if __name__ == "__main__":
    raise SystemExit(main())
