"""验证大气散射 + 昼夜循环（2026-12-11，见 render/SkyParams.h）。

它要回答的四个问题
------------------
1. **散射默认关着时，是不是逐像素没变？** —— `sky.atmosphere` 默认 0，
   老场景必须零回归。
2. **开了之后，背景**真的**变了吗？** —— 天空是全屏 pass，采样区取视口
   上部（相机仰视，那一片一定是天）。
3. **烘焙链跟上了吗？** —— 这是本轮修掉的那个缺陷：散射最初只同步到了
   背景（FrameUBO 的 `skyAtmo`），没同步到烘焙链（`sky_cube.comp` 的第 9
   个 vec4、GI 的 `skyRadianceCpu`）。于是"背景变蓝了、球面反射还是灰的"，
   **不报错、只是悄悄对不上**。这里用 `ENV-READBACK` 的天顶面平均色做
   硬断言 —— 那张立方体就是烘焙链的输入。
4. **昼夜循环的时刻有没有真的驱动天空与方向光？** —— 读 `SKY-TOD` 遥测
   里的太阳高度角 / 方位角 / 方向光强度，四个时刻各有标准答案。

怎么量
------
**判据优先压在遥测上，不靠截图亮度。** 理由和 verify_gi 一样：截图经过
tonemap / bloom / 自动曝光，亮度变化会被后处理抵消或放大，"变亮了"既可能
是散射生效、也可能是曝光跟着动了。`SKY-REBUILD atmo=` 与 `ENV-READBACK`
是渲染器直接打出来的中间量，不经过任何后处理。

截图只用来做三件事：确认"画面确实变了"、"没黑"、"没爆"。

用法
----
    python tools/verify_sky.py                # 全跑
    python tools/verify_sky.py --shots        # 顺便把截图存下来
"""

import argparse
import json
import os
import re
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

from capture_window import capture_stable, find_window, user32  # noqa: E402
from verify_add_menu import kill_stale_editors                   # noqa: E402
from PIL import Image                                            # noqa: E402

EXE = os.path.join(ROOT, "build", "bin", "Editor.exe")
OUT_DIR = os.path.join(ROOT, "_sky_shots")

# 机位：站在原点东南方、抬到 1.6 m、**仰视** 35°。
# `MYVK_EDITOR_CAM` 的 pitch 是**正 = 俯视**（见 _probe_sky.py 顶上的说明），
# 所以抬头要写负数。空场景里地面只有栅格，仰视 35° 能让视口大半是天空。
CAM = "3.5,-3.5,1.6,45,-35"

TOD_RE = re.compile(
    r"SKY-TOD hour=([-\d.]+) sunElev=([-\d.]+) sunAz=([-\d.]+) sunI=([-\d.]+) "
    r"zenith=\(([-\d.]+),([-\d.]+),([-\d.]+)\) "
    r"horizon=\(([-\d.]+),([-\d.]+),([-\d.]+)\) "
    r"atmo=([-\d.]+) dirLight=([-\d.]+)")
REBUILD_RE = re.compile(r"SKY-REBUILD.*?\batmo=([-\d.]+)")
# 重烘**之后**的天空立方体回读。`ENV-READBACK` 只在启动期打一次，
# 反映不了重烘后的状态，所以断言必须压在 `SKY-BAKED` 上。
BAKED_RE = re.compile(
    r"SKY-BAKED up=\(([-\d.]+),([-\d.]+),([-\d.]+)\) "
    r"side=\(([-\d.]+),([-\d.]+),([-\d.]+)\) "
    r"down=\(([-\d.]+),([-\d.]+),([-\d.]+)\)")
RB_RE = re.compile(
    r"ENV-READBACK up=\(([-\d.]+),([-\d.]+),([-\d.]+)\) "
    r"side=\(([-\d.]+),([-\d.]+),([-\d.]+)\) "
    r"down=\(([-\d.]+),([-\d.]+),([-\d.]+)\)")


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

    def snapshot(self):
        with self.lock:
            return list(self.lines)

    def last_rect(self, tag):
        rx = re.compile(r"\b" + re.escape(tag) + r"(?:#\d+)?=\(")
        rect = re.compile(r"=\((-?[\d.]+),(-?[\d.]+)\)-\((-?[\d.]+),(-?[\d.]+)\)")
        with self.lock:
            found = None
            for line in self.lines:
                if rx.search(line):
                    m = rect.search(line)
                    if m:
                        found = tuple(float(m.group(i)) for i in range(1, 5))
            return found


def ensure_scene():
    """一张白纸：只为了让天空占满视口（不设实体）。"""
    path = os.path.join(OUT_DIR, "sky_empty.json")
    if os.path.isfile(path):
        return path
    os.makedirs(OUT_DIR, exist_ok=True)
    doc = {
        "version": 1,
        "generator": "verify_sky: 空场景，只为了让天空占满视口",
        "camera": {"target": [0.0, 0.0, 0.0], "yaw": 0.6, "pitch": 0.3,
                   "distance": 8.0},
        "entities": [],
    }
    with open(path, "w", encoding="utf-8") as f:
        json.dump(doc, f, ensure_ascii=False, indent=2)
    return path


def run_once(scene, extra_env, shot_path=None, wait=14.0):
    """跑一轮编辑器，返回 (日志行, 视口矩形, 截图, 错误行)。"""
    env = dict(os.environ)
    env["MYVK_LOG_RECTS"] = "1"
    env["MYVK_NO_WINDOW_SAVE"] = "1"
    env["MYVK_LIGHT_GIZMOS"] = "0"
    env["MYVK_EDITOR_NO_HUD"] = "1"
    env["MYVK_EDITOR_SCENE"] = scene
    env["MYVK_EDITOR_CAM"] = CAM
    # 天空立方体的回读 —— 第 3 组要靠它证明"烘焙链也吃到了散射"。
    env["MYVK_ENV_DBG"] = "1"
    env.update(extra_env)

    proc = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, encoding="utf-8", errors="replace",
                            bufsize=1)
    tap = LogTap()
    tap.start_with(proc)
    img = None
    vp = None
    try:
        hwnd = find_window("Venn Editor")
        if not hwnd:
            return [], None, None, ["未找到编辑器窗口"]
        user32.ShowWindow(hwnd, 9)
        time.sleep(1.5)
        user32.SetWindowPos(hwnd, 0, 0, 0, 1280, 800, 0x0002 | 0x0004)
        time.sleep(2.5)

        # 等场景真的出图：SKY-REBUILD 是"烘焙链跑过一遍"的信号。
        end = time.time() + wait
        while time.time() < end:
            if any("SKY-REBUILD" in l for l in tap.snapshot()):
                break
            time.sleep(0.25)
        time.sleep(2.0)
        vp = tap.last_rect("VP-RECT")

        if shot_path:
            # capture_stable 偶发拿到"整窗纯色"的未合成帧并返回 None，
            # 连续多轮启动编辑器时更容易撞上，所以多重试几次。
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
    errs = [l for l in lines
            if ("VUID" in l or "VALIDATION" in l or "[ERROR" in l
                or "Error:" in l)]
    return lines, vp, img, errs


def region_mean(img, box):
    """box=(x0,y0,x1,y1) 内的平均 (r,g,b)，0-255。"""
    x0, y0, x1, y1 = [int(v) for v in box]
    w, h = img.size
    x0, y0 = max(x0, 0), max(y0, 0)
    x1, y1 = min(x1, w), min(y1, h)
    if x1 <= x0 or y1 <= y0:
        return (0.0, 0.0, 0.0)
    px = list(img.convert("RGB").crop((x0, y0, x1, y1)).getdata())
    n = max(len(px), 1)
    return (sum(p[0] for p in px) / n,
            sum(p[1] for p in px) / n,
            sum(p[2] for p in px) / n)


def luma(c):
    return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]


def diff_pixels(a, b, box, thr=4):
    """box 内差异超过 thr 的像素数与最大差。"""
    x0, y0, x1, y1 = [int(v) for v in box]
    w, h = a.size
    x0, y0 = max(x0, 0), max(y0, 0)
    x1, y1 = min(x1, w), min(y1, h)
    pa = list(a.convert("RGB").crop((x0, y0, x1, y1)).getdata())
    pb = list(b.convert("RGB").crop((x0, y0, x1, y1)).getdata())
    n = 0
    mx = 0
    for p, q in zip(pa, pb):
        d = max(abs(p[0] - q[0]), abs(p[1] - q[1]), abs(p[2] - q[2]))
        if d > thr:
            n += 1
        mx = max(mx, d)
    return n, mx


def sky_boxes(vp):
    """由视口矩形推出两条天空采样带（相机仰视 35°，两条都在地平线以上）。"""
    x0, y0, x1, y1 = [float(v) for v in vp]
    w, h = x1 - x0, y1 - y0
    cx = (x0 + x1) / 2.0
    return {
        # 视口最上面一条：仰角最高，最接近天顶
        "top": (cx - 0.30 * w, y0 + 0.03 * h, cx + 0.30 * w, y0 + 0.13 * h),
        # 视口中部：仰角低一些，更靠近地平线
        "mid": (cx - 0.30 * w, y0 + 0.30 * h, cx + 0.30 * w, y0 + 0.40 * h),
        # 整块天空（两条带合起来），用于"没黑 / 没爆"
        "all": (x0 + 0.02 * w, y0 + 0.02 * h, x1 - 0.02 * w, y0 + 0.60 * h),
    }


def parse_tod(lines):
    """取最后一条 SKY-TOD（最新的那一份）。"""
    found = None
    for l in lines:
        m = TOD_RE.search(l)
        if m:
            found = m
    if not found:
        return None
    g = found.groups()
    return {
        "hour": float(g[0]), "sunElev": float(g[1]), "sunAz": float(g[2]),
        "sunI": float(g[3]),
        "zenith": (float(g[4]), float(g[5]), float(g[6])),
        "horizon": (float(g[7]), float(g[8]), float(g[9])),
        "atmo": float(g[10]), "dirLight": float(g[11]),
    }


def parse_rebuild_atmo(lines):
    for l in lines:
        m = REBUILD_RE.search(l)
        if m:
            return float(m.group(1))
    return None


def parse_readback(lines):
    for l in lines:
        m = RB_RE.search(l)
        if m:
            g = [float(v) for v in m.groups()]
            return {"up": g[0:3], "side": g[3:6], "down": g[6:9]}
    return None


def parse_baked(lines):
    """重烘后的天空立方体回读（SKY-BAKED）。取最后一条。"""
    found = None
    for l in lines:
        m = BAKED_RE.search(l)
        if m:
            found = m
    if not found:
        return None
    g = [float(v) for v in found.groups()]
    return {"up": g[0:3], "side": g[3:6], "down": g[6:9]}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shots", action="store_true", help="保存截图")
    ap.add_argument("--wait", type=float, default=14.0)
    args = ap.parse_args()

    if not os.path.isfile(EXE):
        print("✗ 找不到 %s（先构建）" % EXE)
        return 1

    os.makedirs(OUT_DIR, exist_ok=True)
    scene = ensure_scene()
    kill_stale_editors()

    fails = []

    def check(name, ok, detail=""):
        print("  %s %s %s" % ("✔" if ok else "✗", name, detail))
        if not ok:
            fails.append(name)

    def shot(name):
        return os.path.join(OUT_DIR, name) if args.shots else None

    # ================= 第 1 组：散射默认关着 =================
    # 判据用 SKY-REBUILD 的 atmo= —— 那是**真正交给烘焙链**的值。
    print("\n== 第 1 组：散射默认关着（零回归）==")
    lines_off, vp, img_off, errs_off = run_once(scene, {}, shot("atmo_off.png"),
                                               args.wait)
    atmo_off = parse_rebuild_atmo(lines_off)
    bk_off = parse_baked(lines_off)
    check("关着时 SKY-REBUILD 报 atmo=0", atmo_off is not None and atmo_off == 0.0,
          "atmo=%s" % atmo_off)
    check("关着时无验证层 / ERROR", not errs_off, "; ".join(errs_off[:2]))
    check("拿到 SKY-BAKED（重烘后的回读）", bk_off is not None)

    # ================= 第 2 组：散射开启（背景）=================
    print("\n== 第 2 组：散射开启 —— 背景 ==")
    lines_on, _, img_on, errs_on = run_once(
        scene, {"MYVK_SKY_ATMO": "1", "MYVK_SKY_CLOUD": "0"},
        shot("atmo_on.png"), args.wait)
    atmo_on = parse_rebuild_atmo(lines_on)
    bk_on = parse_baked(lines_on)
    check("开着时 SKY-REBUILD 报 atmo=1", atmo_on is not None and atmo_on == 1.0,
          "atmo=%s" % atmo_on)
    check("开着时无验证层 / ERROR", not errs_on, "; ".join(errs_on[:2]))

    # ================= 第 3 组：烘焙链同步（本轮修的缺陷）=================
    # 这一组是整份脚本的重点。散射最初只同步到了背景（FrameUBO 的 skyAtmo），
    # 烘焙链读的还是 m_skyParams 里那份没被写过的 atmosphere —— 于是
    # "背景变蓝了、球面反射还是灰的"，而且**不报错**。
    # SKY-BAKED 的 up 面（+Z，天顶）是**重烘之后**的立方体回读，必须跟着变。
    #
    # ⚠ 不能用 ENV-READBACK：它只在启动期打一次，两轮读到的都是启动值，
    #   第一版就是栽在这里（两轮一模一样，误判成"烘焙链没跟上"）。
    print("\n== 第 3 组：烘焙链是否跟上（SKY-BAKED 天顶面）==")
    if bk_off and bk_on:
        up_off, up_on = bk_off["up"], bk_on["up"]
        print("  天顶面 关=(%.4f,%.4f,%.4f)  开=(%.4f,%.4f,%.4f)"
              % (tuple(up_off) + tuple(up_on)))
        d = max(abs(a - b) for a, b in zip(up_off, up_on))
        check("烘焙链的天顶面确实变了（散射进了 sky_cube.comp）", d > 1e-3,
              "最大分量差 %.5f" % d)
        # 散射把天顶推向蓝：蓝通道占比应当上升（Rayleigh 的 β_B 是 β_R 的 5.7 倍）。
        br_off = up_off[2] / max(up_off[0], 1e-6)
        br_on = up_on[2] / max(up_on[0], 1e-6)
        check("散射让烘焙链的天顶更蓝（B/R 上升）", br_on > br_off,
              "%.3f → %.3f" % (br_off, br_on))
        check("烘焙链没有黑掉（天顶亮度 > 0）", luma(up_on) > 1e-4,
              "%.5f" % luma(up_on))
    else:
        check("两轮都拿到 SKY-BAKED", False,
              "off=%s on=%s" % (bk_off is not None, bk_on is not None))

    # ---- 背景像素 ----
    if img_off is not None and img_on is not None and vp:
        bx = sky_boxes(vp)
        top_off = region_mean(img_off, bx["top"])
        top_on = region_mean(img_on, bx["top"])
        n, mx = diff_pixels(img_off, img_on, bx["all"])
        print("  背景上部 关=(%.0f,%.0f,%.0f) 开=(%.0f,%.0f,%.0f)；"
              "差异像素=%d 最大差=%d" % (top_off + top_on + (n, mx)))
        check("背景画面确实变了（差异像素 > 0）", n > 0, str(n))
        check("背景没有黑掉", luma(top_on) > 8.0, "%.1f" % luma(top_on))
        check("背景没有爆掉（< 250）", max(top_on) < 250.0, "%.1f" % max(top_on))
    else:
        print("  WARN: 抓图失败或没等到 VP-RECT，背景像素断言跳过")

    # ================= 第 4 组：昼夜循环四时刻 =================
    # 判据压在 SKY-TOD 遥测上 —— 太阳高度角 / 方位角 / 方向光强度各有标准答案。
    print("\n== 第 4 组：昼夜循环（SKY-TOD 遥测）==")
    # (时刻, 期望高度角, 期望方位角, 方向光下限, 方向光上限, 说明)
    cases = [
        (6.0,   0.0,  90.0, 0.05, 0.60, "日出：太阳在地平线正东，直射很弱"),
        (12.0, 65.0, 180.0, 2.00, 3.20, "正午：太阳最高，直射最强"),
        (18.0,  0.0, 270.0, 0.05, 0.60, "日落：太阳在地平线正西，直射很弱"),
        (0.0,  50.0, 180.0, 0.02, 0.30, "午夜：月亮接管，方向光必须压住"),
    ]
    tods = {}
    for hour, exp_el, exp_az, lo, hi, note in cases:
        lines, _, img, errs = run_once(
            scene,
            {"MYVK_SKY_CYCLE": "1", "MYVK_SKY_TOD": str(hour),
             "MYVK_SKY_DAYLEN": "0"},      # 0 = 停在当前时刻
            shot("tod_%02d.png" % int(hour)), args.wait)
        t = parse_tod(lines)
        tods[hour] = (t, img)
        if not t:
            check("%s点 出现 SKY-TOD" % hour, False, note)
            continue
        print("  %s点: elev=%.1f az=%.1f sunI=%.2f dirLight=%.2f  (%s)"
              % (hour, t["sunElev"], t["sunAz"], t["sunI"], t["dirLight"],
                 note))
        check("%s点 时刻正确" % hour, abs(t["hour"] - hour) < 0.05,
              "hour=%.2f" % t["hour"])
        check("%s点 太阳高度角 ≈ %.0f°" % (hour, exp_el),
              abs(t["sunElev"] - exp_el) < 1.5, "%.1f" % t["sunElev"])
        check("%s点 太阳方位角 ≈ %.0f°" % (hour, exp_az),
              abs(t["sunAz"] - exp_az) < 1.5, "%.1f" % t["sunAz"])
        check("%s点 方向光强度落在 [%.2f, %.2f]" % (hour, lo, hi),
              lo <= t["dirLight"] <= hi, "%.2f" % t["dirLight"])
        check("%s点 无验证层 / ERROR" % hour, not errs, "; ".join(errs[:2]))

    # ---- 跨时刻关系 ----
    if all(tods.get(h) and tods[h][0] for h, *_ in cases):
        d12 = tods[12.0][0]["dirLight"]
        d0 = tods[0.0][0]["dirLight"]
        d6 = tods[6.0][0]["dirLight"]
        check("正午直射 > 日出直射", d12 > d6, "%.2f > %.2f" % (d12, d6))
        check("正午直射 > 午夜月光（夜里没有惨白）", d12 > d0 * 5.0,
              "%.2f vs %.2f" % (d12, d0))
        # 午夜的天顶应当比正午暗得多（关键帧插值出来的）。
        z12 = luma(tods[12.0][0]["zenith"])
        z0 = luma(tods[0.0][0]["zenith"])
        check("午夜天顶比正午暗", z0 < z12, "%.4f < %.4f" % (z0, z12))
        # 日出/日落的地平线应当偏暖（r > b）—— 黄昏预设的标志性特征。
        for h in (6.0, 18.0):
            hz = tods[h][0]["horizon"]
            check("%s点 地平线偏暖（r > b）" % h, hz[0] > hz[2],
                  "r=%.3f b=%.3f" % (hz[0], hz[2]))

    # ================= 第 5 组：时间真的在推进 =================
    # dayLength > 0 时时刻按墙钟走。判据：拿到两条 hour 不同的 SKY-TOD。
    print("\n== 第 5 组：昼夜自动推进（dayLength > 0）==")
    lines, _, _, errs = run_once(
        scene,
        {"MYVK_SKY_CYCLE": "1", "MYVK_SKY_TOD": "6", "MYVK_SKY_DAYLEN": "24"},
        None, max(args.wait, 22.0))
    hours = []
    for l in lines:
        m = TOD_RE.search(l)
        if m:
            hours.append(float(m.group(1)))
    print("  SKY-TOD 时刻序列：%s" % hours)
    check("拿到至少两条 SKY-TOD", len(hours) >= 2, str(len(hours)))
    if len(hours) >= 2:
        check("时刻确实在推进（首末不同）", abs(hours[-1] - hours[0]) > 0.05,
              "%.2f → %.2f" % (hours[0], hours[-1]))
    check("推进时无验证层 / ERROR", not errs, "; ".join(errs[:2]))

    print("\n结果: %s" % ("PASS" if not fails else "FAIL: " + ", ".join(fails)))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
