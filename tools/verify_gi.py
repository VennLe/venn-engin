"""验证间接光探针体（GI-P0，见 engine/render/IrradianceVolume.h）。

它要回答的三个问题
------------------
1. **默认关着时，引擎是不是逐像素没变？**（不烘、不采样、不分配额外资源）
2. **开了之后，室内是不是真的变暗了？** —— 这是"发平"的直接反证：
   没有 GI 时屋子里的地板照样吃整片天光；有了探针体，被墙挡住的天
   不再照进来。
3. **室外开阔处是不是没被误伤？** —— 探针在空旷处采到的几乎全是天，
   辐照度应当与天空 IBL 基本一致。

怎么量
------
用编辑器开同一个场景、同一台相机，各截一张图（GI 关 / GI 开），
比较视口区域的平均亮度与差异像素数。**不做逐像素相等断言** ——
探针体是"烘一次"的东西，两次运行之间允许有细微差别；我们要的是
"量级对不对"，不是"逐位对不对"。

用法
----
    python tools/verify_gi.py                # 全跑
    python tools/verify_gi.py --shots        # 顺便把两张图存下来
"""

import argparse
import os
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

from capture_window import capture_stable, find_window, user32  # noqa: E402
from PIL import Image  # noqa: E402

EXE = os.path.join(ROOT, "build", "bin", "Editor.exe")
# 室内：封闭小屋 + 屋顶灯，相机在屋里。
SCENE_INDOOR = os.path.join(ROOT, "assets", "scenes", "tutorial_house",
                            "house_demo_lamp_inside.json")
# 室外：空旷场景，探针应当几乎只看到天。
SCENE_OUTDOOR = os.path.join(ROOT, "assets", "scenes", "sandbox.json")


class LogTap(threading.Thread):
    def __init__(self):
        super().__init__(daemon=True)
        self.lines = []
        self.lock = threading.Lock()

    def run(self):
        for line in self.proc.stdout:
            with self.lock:
                self.lines.append(line.rstrip("\n"))

    def start_with(self, proc):
        self.proc = proc
        self.start()

    def has(self, key, timeout):
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                if any(key in l for l in self.lines):
                    return True
            time.sleep(0.25)
        return False

    def snapshot(self):
        with self.lock:
            return list(self.lines)


def run_once(scene, extra_env, shot_path, wait=20.0):
    env = dict(os.environ)
    env["MYVK_LOG_RECTS"] = "1"
    env["MYVK_NO_WINDOW_SAVE"] = "1"
    env["MYVK_LIGHT_GIZMOS"] = "0"
    env["MYVK_EDITOR_NO_HUD"] = "1"
    env["MYVK_EDITOR_SCENE"] = scene
    env.update(extra_env)

    proc = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, encoding="utf-8", errors="replace",
                            bufsize=1)
    tap = LogTap()
    tap.start_with(proc)
    img = None
    try:
        hwnd = find_window("Venn Editor")
        if not hwnd:
            return [], None, ["未找到编辑器窗口"]
        user32.ShowWindow(hwnd, 9)
        time.sleep(1.5)
        user32.SetWindowPos(hwnd, 0, 0, 0, 1280, 800, 0x0002 | 0x0004)
        time.sleep(2.5)

        tap.has("VP-RECT", 10.0)
        # 等 GI-STATS（开了才会有）或等一段时间（关着时本来就没有）
        end = time.time() + wait
        while time.time() < end:
            with tap.lock:
                if any("GI-STATS" in l for l in tap.lines):
                    break
            time.sleep(0.25)
        time.sleep(2.0)

        if shot_path:
            # capture_stable 偶发拿到"整窗纯色"的未合成帧并返回 None。
            # 连续几轮启动编辑器时更容易撞上，所以这里多重试几次。
            for _ in range(5):
                img = capture_stable(hwnd)
                if img is not None:
                    break
                time.sleep(1.5)
            if img is not None:
                img.save(shot_path)
    finally:
        try:
            proc.terminate()
            proc.wait(timeout=10)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass

    lines = tap.snapshot()
    errs = [l for l in lines if "[ERROR" in l]
    return lines, img, errs


def region_luma(img, rect):
    """rect = (x0, y0, x1, y1) 归一化。返回区域内平均亮度（0..255）。"""
    w, h = img.size
    box = (int(rect[0] * w), int(rect[1] * h), int(rect[2] * w),
           int(rect[3] * h))
    crop = img.convert("RGB").crop(box)
    px = list(crop.getdata())
    if not px:
        return 0.0
    return sum(0.2126 * r + 0.7152 * g + 0.0722 * b for r, g, b in px) / len(px)


def diff_stats(a, b, rect=(0.0, 0.0, 1.0, 1.0), thr=4):
    w, h = a.size
    box = (int(rect[0] * w), int(rect[1] * h), int(rect[2] * w),
           int(rect[3] * h))
    pa = list(a.convert("RGB").crop(box).getdata())
    pb = list(b.convert("RGB").crop(box).getdata())
    n = 0
    mx = 0
    total = 0
    for (r1, g1, b1), (r2, g2, b2) in zip(pa, pb):
        d = max(abs(r1 - r2), abs(g1 - g2), abs(b1 - b2))
        if d > thr:
            n += 1
            total += d
        mx = max(mx, d)
    return n, mx, (total / max(n, 1))


def parse_gi_stats(lines):
    for l in lines:
        if "GI-STATS" in l:
            kv = {}
            for tok in l.split():
                if "=" in tok:
                    k, v = tok.split("=", 1)
                    kv[k] = v
            return kv
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shots", action="store_true", help="保存两张截图")
    ap.add_argument("--wait", type=float, default=20.0)
    args = ap.parse_args()

    if not os.path.isfile(EXE):
        print("✗ 找不到 %s（先 ninja -C build）" % EXE)
        return 1

    fails = []

    def check(name, ok, detail=""):
        print("  %s %s %s" % ("✔" if ok else "✗", name, detail))
        if not ok:
            fails.append(name)

    out_dir = os.path.join(ROOT, "_gi_shots")
    if args.shots:
        os.makedirs(out_dir, exist_ok=True)

    # ================= 第 1 组：默认关着 =================
    print("\n== 第 1 组：默认关着（不烘、不采样）==")
    p_off = os.path.join(out_dir, "gi_off.png") if args.shots else None
    lines_off, img_off, errs = run_once(SCENE_INDOOR, {}, p_off, args.wait)
    check("关着时没有任何 GI-STATS 日志（不烘焙）",
          parse_gi_stats(lines_off) is None)
    check("关着时无 ERROR", not errs, "; ".join(errs[:2]))

    # ================= 第 2 组：室内（关 / 只遮挡 / 带反弹）=================
    # 判据**不靠截图亮度**：反弹光会把"变暗"抵消掉（实测带反弹时截图
    # 反而更亮，因为屋顶灯打在墙上的光被弹回来了）。真正能量的是
    # GI-STATS 里的 irrUp / skyUp —— 探针在 N=+Z 的 E/π 对比纯天空。
    print("\n== 第 2 组：室内封闭小屋 ==")
    p_on0 = os.path.join(out_dir, "gi_on_b0.png") if args.shots else None
    p_on2 = os.path.join(out_dir, "gi_on_b2.png") if args.shots else None

    lines_b0, img_b0, errs0 = run_once(
        SCENE_INDOOR, {"MYVK_GI": "1", "MYVK_GI_BAKE": "1",
                       "MYVK_GI_CELL": "1.0", "MYVK_GI_BOUNCES": "0"},
        p_on0, args.wait)
    lines_b2, img_b2, errs2 = run_once(
        SCENE_INDOOR, {"MYVK_GI": "1", "MYVK_GI_BAKE": "1",
                       "MYVK_GI_CELL": "1.0", "MYVK_GI_BOUNCES": "2"},
        p_on2, args.wait)

    st0 = parse_gi_stats(lines_b0)
    st2 = parse_gi_stats(lines_b2)
    check("bounces=0 出现 GI-STATS", st0 is not None)
    check("bounces=2 出现 GI-STATS", st2 is not None)
    check("两轮都无 ERROR", not errs0 and not errs2,
          "; ".join((errs0 + errs2)[:2]))

    if st0 and st2:
        probes = int(st0.get("probes", "0"))
        valid = int(st0.get("valid", "0"))
        r0 = float(st0.get("ratio", "1"))
        r2 = float(st2.get("ratio", "1"))
        print("  bounces=0: probes=%d valid=%d irrUp=%s skyUp=%s ratio=%.3f"
              % (probes, valid, st0.get("irrUp"), st0.get("skyUp"), r0))
        print("  bounces=2: irrUp=%s skyUp=%s ratio=%.3f"
              % (st2.get("irrUp"), st2.get("skyUp"), r2))
        check("探针数 > 0 且有效探针 > 0", probes > 0 and valid > 0,
              "%d / %d" % (probes, valid))
        check("场景确实有几何（occluders > 0）",
              int(st0.get("occluders", "0")) > 0)
        # 核心断言：封闭房间里，探针看到的天**明显少于**纯天空。
        check("室内：探针辐照度 < 纯天空的 60%（天被墙挡住了）", r0 < 0.60,
              "ratio=%.3f" % r0)
        check("室内：探针辐照度 > 0（没有全黑）", r0 > 0.02, "ratio=%.3f" % r0)
        # 反弹必须真的加光，且不能超过"纯天空"——超过了说明重复计入。
        check("反弹生效：bounces=2 比 bounces=0 亮", r2 > r0,
              "%.3f > %.3f" % (r2, r0))
        check("反弹没有把室内照得比纯天空还亮（不重复计入直射）", r2 < 1.0,
              "ratio=%.3f" % r2)

    if img_off is not None and img_b2 is not None:
        center = (0.25, 0.25, 0.75, 0.75)
        l_off = region_luma(img_off, center)
        l_on = region_luma(img_b2, center)
        n, mx, mean = diff_stats(img_off, img_b2, center)
        print("  截图：视口中部亮度 关 %.2f → 开 %.2f；差异像素=%d 最大差=%d"
              % (l_off, l_on, n, mx))
        check("画面确实变了（差异像素 > 0）", n > 0, str(n))
        check("没有黑掉（开 > 关的 15%）", l_on > 0.15 * l_off,
              "%.2f vs %.2f" % (l_on, 0.15 * l_off))
        check("没有爆掉（开 < 关的 300%）", l_on < 3.0 * l_off,
              "%.2f vs %.2f" % (l_on, 3.0 * l_off))
    else:
        print("  WARN: 抓图失败，像素断言跳过")

    # ================= 第 3 组：室外不被误伤 =================
    print("\n== 第 3 组：室外开阔场景（探针应当 ≈ 天空）==")
    p_out_off = os.path.join(out_dir, "gi_out_off.png") if args.shots else None
    p_out_on = os.path.join(out_dir, "gi_out_on.png") if args.shots else None
    lines_out, img_o_on, errs_o = run_once(
        SCENE_OUTDOOR, {"MYVK_GI": "1", "MYVK_GI_BAKE": "1",
                        "MYVK_GI_CELL": "2.0"}, p_out_on, args.wait)
    _, img_o_off, errs1 = run_once(SCENE_OUTDOOR, {}, p_out_off, args.wait)
    check("室外两轮都无 ERROR", not errs_o and not errs1,
          "; ".join((errs_o + errs1)[:2]))

    st_out = parse_gi_stats(lines_out)
    if st_out:
        r = float(st_out.get("ratio", "0"))
        print("  室外：irrUp=%s skyUp=%s ratio=%.3f"
              % (st_out.get("irrUp"), st_out.get("skyUp"), r))
        # 开阔处探针采到的几乎全是天：只剩地面/物体挡掉的那一点。
        check("室外：探针辐照度 ≥ 纯天空的 70%", r >= 0.70, "ratio=%.3f" % r)
        check("室外：也没有超过纯天空", r <= 1.0, "ratio=%.3f" % r)
    if img_o_off is not None and img_o_on is not None:
        center = (0.25, 0.25, 0.75, 0.75)
        a = region_luma(img_o_off, center)
        b = region_luma(img_o_on, center)
        print("  室外截图：关 %.2f → 开 %.2f（比值 %.3f）"
              % (a, b, b / max(a, 1e-6)))
        check("室外亮度变化在 ±25% 内（没有被误伤）",
              0.75 <= b / max(a, 1e-6) <= 1.25,
              "比值 %.3f" % (b / max(a, 1e-6)))
    else:
        print("  WARN: 室外抓图失败，像素断言跳过")

    print("\n结果: %s" % ("PASS" if not fails else "FAIL: " + ", ".join(fails)))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
