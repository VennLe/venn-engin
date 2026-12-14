# -*- coding: utf-8 -*-
"""规模层压测采集器（2026-12-10）。

**它回答的问题**（`docs/engine_gaps_2026-12-10.md` P0 第 2 条）：
MDI / Bindless / 分簇光照这些为规模而做的架构，**在规模下到底成不成立**。
仓库里最大的场景只有 156 个实体，性能基线只测了单角色和空场景 ——
所以这句话从来没被验证过。

**与 `bench_baseline.py` 的分工**（别把两者混用）：

    bench_baseline.py  固定两份场景 × 三个分辨率，给"引擎有没有变慢"当基准
    bench_scale.py     规模当自变量，量"架构在规模下成不成立"

它不是断言器 —— 帧时间随机器状态浮动，塞进回归只会随机红。它只负责
**把证据采出来**，判读在 `docs/scale_evidence_2026-12-10.md` 里。

**采什么**（每条都对应一个"规模下该成立"的命题）：

    GPU-TIMING      分段耗时 → forward/depth/cluster 随规模怎么涨
    CULL-STATS      renderables/culled/drawCalls/tris/mdi*/bl* → 剔除与合批是否有效
    MDI-STATS       submissions/instances → **提交数是否真的降到 O(材质数)**
    BINDLESS-STATS  textures/pages → 页表够不够
    CLUSTER-STATS   max/overflow/avg → **分簇有没有溢出漏光**
    CPU-STATS       record/wait → CPU 录制是否成为瓶颈
    加载时间        场景从打开到首帧 → 5 万实体要多久

**量法四条**（都是 `bench_baseline.py` 踩过的坑，这里照抄不改）：

  1. **丢预热帧**：起手几帧被 `maxFrameTime` 钳到 100 ms。
  2. **中位数不用均值**：本机 DWM 每 ~15 帧偷一次 55~73 ms。
  3. **GPU 时间取 `GPU-TIMING`**（引擎自己的时戳和），不是 `1/fps`。
  4. **`MYVK_RUNTIME_MAXFPS=0`**：开着 60 帧上限量出来全是 16.6 ms。

**A/B 开关**：`--toggle MYVK_MDI=1` 之类的参数会对**同一份夹具**跑两遍，
只差这一个环境变量。规模层的结论必须是 A/B 出来的 —— 单跑一次看到
"20k 实体 30 ms" 说明不了 MDI 有没有用。

用法：

    # 单跑
    python tools/bench_scale.py --scene assets/scenes/scale/A_e20000.json

    # 整个规模矩阵
    python tools/bench_scale.py --matrix

    # A/B：MDI 开/关
    python tools/bench_scale.py --scene assets/scenes/scale/A_e20000.json \\
        --toggle MYVK_MDI=1 --tag mdi

    # 导出 JSON
    python tools/bench_scale.py --matrix --json scale.json
"""

import argparse
import json
import os
import re
import statistics
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from verify_player import LogTap                                   # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_EXE_DIR = os.path.join(ROOT, "build-rel", "bin")

# 每条日志都是 key=value，`(\w+)=([\d.]+)` 一把梭；段名表在引擎里，
# 这里不认名单 —— 引擎加段不用改脚本。
SEG_RE = re.compile(r"(\w+)=([\d.]+)")

# 这些行是"遥测"，需要时整行解析成 dict；`frame=` 之类的浮点段也照样收。
TELEMETRY_TAGS = ("GPU-TIMING", "CULL-STATS", "MDI-STATS", "BINDLESS-STATS",
                  "CLUSTER-STATS", "CPU-STATS", "SHADOW-STATS")

# ⚠ **不能**用 `tag in line` 做子串匹配：`LOCAL-SHADOW-STATS` 里含有
# `SHADOW-STATS`，于是局部阴影那行也被塞进了 CSM 的桶。两类行交替出现
# （都是 30 帧一条），`med_of` 取中位数时会把 `considered=200004` 与
# `considered=0` 对半平均成 **100002** —— 2026-12-11 的规模文档里
# "阴影 考虑 100002 / 提交 20924" 就是这么来的，真实值是 200004 / 41847。
# 前面加 `(?<![-\w])` 负向断言：左边是 `-` 或单词字符的都不算命中。
TAG_RES = {t: re.compile(r"(?<![-\w])" + re.escape(t) + r"(?![\w])")
           for t in TELEMETRY_TAGS}


def parse_kv(line):
    """把 `TAG a=1 b=2.5` 解析成 {a:1.0, b:2.5}；解析不出数值就跳过。"""
    out = {}
    for k, v in SEG_RE.findall(line):
        try:
            out[k] = float(v)
        except ValueError:
            pass
    return out


def med_of(dicts, key):
    xs = [d[key] for d in dicts if key in d]
    return statistics.median(xs) if xs else None


def _pin_affinity(proc, mask):
    """把子进程钉在指定逻辑处理器上。

    **为什么必须钉**：本机是 i7-13700（8 P 核 + 8 E 核 = 24 逻辑处理器）。
    2026-12-11 实测，**同一条命令**在不同进程间随机落在 ~12 ms 或 ~27 ms
    两个区间（`record`，20000 实体），而两次的阴影工作量完全一致
    （考虑 40002 / 提交 8390）—— 那是 Windows 把进程调度到 P 核还是 E 核
    的差别，不是引擎问题。不钉的话，任何 A/B 都是在拿"这次抽到 P 核还是
    E 核"当自变量。

    返回是否成功（失败不致命，只是数据带噪声）。
    """
    if not mask:
        return False
    try:
        import ctypes
        from ctypes import wintypes
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.OpenProcess.restype = wintypes.HANDLE
        h = k32.OpenProcess(0x0200, False, proc.pid)   # PROCESS_SET_INFORMATION
        if not h:
            return False
        try:
            return bool(k32.SetProcessAffinityMask(h, wintypes.DWORD(mask)))
        finally:
            k32.CloseHandle(h)
    except Exception:
        return False


def run_one(exe_dir, scene, size, frames, warmup, timeout, extra_env,
            affinity=0):
    """跑一份配置，返回指标 dict。"""
    game = os.path.join(exe_dir, "Game.exe")
    w, h = (int(v) for v in size.lower().split("x"))
    env = dict(os.environ)
    env.update({
        "MYVK_RUNTIME_MAXFPS": "0",
        "MYVK_GPU_TIMING": "1",
        "MYVK_CPU_STATS": "1",
        "MYVK_FRUSTUM_DBG": "1",
        "MYVK_MDI_DBG": "1",
        "MYVK_BINDLESS_DBG": "1",
        "MYVK_CLUSTER_DBG": "1",
        # 阴影通道的"考虑了多少 / 实际提交了多少"——它是规模下 CPU 录制
        # 的绝对大头（50000 实体时 record 的 86%），不看这两个数就没法
        # 判断"是遍历贵还是提交贵"。
        "MYVK_SHADOW_DBG": "1",
        "MYVK_VALIDATION": "0",
        "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_FRAMES": str(frames + warmup),
        # 灯 gizmo 默认是**开**的（Renderer.h:1872 `m_showLightGizmos = true`）。
        # 512 盏灯会多画 49814 个三角形、254 个 draw call —— 那是调试设施，
        # 不是场景内容，混进规模数据里会让"光源数"这一维量到的其实是
        # "光源数 + gizmo 球数"。压测必须显式关掉。
        "MYVK_LIGHT_GIZMOS": "0",
    })
    env.update(extra_env)

    rec = {"scene": os.path.basename(scene), "size": size, "ok": False,
           "env": dict(extra_env)}
    if not os.path.isfile(game):
        rec["error"] = "没有 Game.exe（先跑 make perf-build）"
        return rec

    t0 = time.time()
    try:
        proc = subprocess.Popen([game, "--scene", scene,
                                 "--width", str(w), "--height", str(h)],
                                cwd=exe_dir, env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, encoding="utf-8", errors="replace",
                                bufsize=1)
    except OSError as e:
        rec["error"] = "启动失败: %s" % e
        return rec

    # 必须**在进程刚开始跑**就钉 —— 晚了它已经被调度器挪过几轮。
    rec["pinned"] = _pin_affinity(proc, affinity)

    tap = LogTap()
    tap.start(proc)
    try:
        proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        rec["error"] = "超时未退出（%ds）" % timeout
        return rec
    wall = time.time() - t0

    with tap.lock:
        lines = list(tap.lines)

    # 按 tag 分桶。丢弃预热：这些日志每 30 帧一条，所以丢 warmup//30 条。
    buckets = {t: [] for t in TELEMETRY_TAGS}
    # 告警行必须抓：MDI 容量超限、灯数超过 kMaxLights 截断、绑定不支持……
    # **全是 WARN，不抓就等于没测** —— 上一版采集器只认 TELEMETRY_TAGS，
    # 于是"20000 实体 MDI candidates=0"这种静默降级在数据里长得和
    # "MDI 没开"一模一样。抓下来并在 print_row 里显式打出来。
    warns = []
    first_frame_s = None
    for line in lines:
        if first_frame_s is None and "GAME-LOOP-SUMMARY" in line:
            pass
        if "WARN" in line or "ERROR" in line:
            # 同一条告警每帧/每 600 帧重复，去重后只留一条
            key = line.strip()[-160:]
            if key not in warns:
                warns.append(key)
        for tag in TELEMETRY_TAGS:
            if TAG_RES[tag].search(line):
                kv = parse_kv(line)
                if kv:
                    buckets[tag].append(kv)

    gpu = buckets["GPU-TIMING"]
    drop = max(0, warmup // 30)
    gpu_used = gpu[drop:] if len(gpu) > drop else gpu
    if len(gpu_used) < 3:
        rec["error"] = "只有 %d 条 GPU-TIMING（进程可能崩了）" % len(gpu_used)
        rec["tail"] = lines[-15:]
        return rec

    rec.update({
        "ok": True,
        "wall_s": round(wall, 2),
        "warns": warns,
        "gpu_n": len(gpu_used),
        "gpu_med_ms": med_of(gpu_used, "frame"),
        "gpu_max_ms": max(d.get("frame", 0.0) for d in gpu_used),
        # 分段：只留中位，避免 JSON 里塞几百个样本
        "segments": {k: med_of(gpu_used, k) for k in gpu_used[0]
                     if k != "frame"},
    })
    for tag, key in (("CULL-STATS", "cull"), ("MDI-STATS", "mdi"),
                     ("BINDLESS-STATS", "bindless"),
                     ("CLUSTER-STATS", "cluster"), ("CPU-STATS", "cpu"),
                     ("SHADOW-STATS", "shadow")):
        rows = buckets[tag]
        rows = rows[drop:] if len(rows) > drop else rows
        if rows:
            rec[key] = {k: med_of(rows, k) for k in rows[0]}
            rec[key + "_n"] = len(rows)

    # 加载时间：进程启动到第一条 GPU-TIMING（= 场景已加载、已在渲染）。
    # 这不是精确的加载时间（它含窗口创建/着色器编译），但**跨夹具可比** ——
    # 同一条流水线，差值就是场景规模带来的。
    rec["load_s"] = round(wall - (len(gpu) * 30.0) / max(1e-6, _fps_est(gpu_used)),
                          2) if gpu_used else None
    return rec


def _fps_est(gpu_rows):
    """从 GPU 中位帧时间反推 fps（只用于估算"渲染了多久"）。"""
    m = med_of(gpu_rows, "frame")
    return 1000.0 / m if m and m > 0 else 60.0


# ---------------------------------------------------------------------------
# 规模矩阵
# ---------------------------------------------------------------------------
#
# 每组只动一个维度，另外两维压到最小 —— 否则分不清是谁把时间吃掉了。
# `A` 组是主轴（实体数），`B`/`C`/`D` 分别压光源 / 材质 / 贴图。
MATRIX = [
    ("A 实体规模", [
        "assets/scenes/scale/A_e156.json",
        "assets/scenes/scale/A_e1024.json",
        "assets/scenes/scale/A_e5000.json",
        "assets/scenes/scale/A_e20000.json",
        "assets/scenes/scale/A_e50000.json",
    ]),
    ("B 光源规模", [
        "assets/scenes/scale/A_e156.json",      # 0 灯 = 对照
        "assets/scenes/scale/B_l64.json",
        "assets/scenes/scale/B_l256.json",
        "assets/scenes/scale/B_l512.json",
    ]),
    ("C 材质规模", [
        "assets/scenes/scale/C_m1.json",
        "assets/scenes/scale/C_m32.json",
        "assets/scenes/scale/C_m256.json",
    ]),
    ("D 贴图规模", [
        "assets/scenes/scale/C_m256.json",      # 0 贴图 = 对照
        "assets/scenes/scale/D_t32.json",
        "assets/scenes/scale/D_t256.json",
    ]),
]


def fmt(v, nd=2):
    return "-" if v is None else ("%.*f" % (nd, v))


def print_row(r):
    if not r["ok"]:
        print("  ✗ %-24s %s" % (r["scene"], r.get("error", "?")))
        for w in r.get("warns", [])[:4]:
            print("      ! %s" % w)
        return
    c = r.get("cull", {})
    cl = r.get("cluster", {})
    m = r.get("mdi", {})
    cpu = r.get("cpu", {})
    seg = r.get("segments", {})
    print("  %-24s gpu %6s ms | fwd %5s dep %5s clu %5s | "
          "rend %6s drawn %6s calls %6s tris %9s | "
          "mdi sub %4s inst %7s | lights %4s max %3s/%s ovf %4s avg %5s | "
          "rec %5s wait %6s | load %ss"
          % (r["scene"], fmt(r["gpu_med_ms"], 1),
             fmt(seg.get("forward")), fmt(seg.get("depth")),
             fmt(seg.get("cluster")),
             fmt(c.get("renderables"), 0), fmt(c.get("drawnOpaque"), 0),
             fmt(c.get("drawCalls"), 0), fmt(c.get("tris"), 0),
             fmt(m.get("submissions"), 0), fmt(m.get("instances"), 0),
             fmt(cl.get("lights"), 0), fmt(cl.get("max"), 0),
             fmt(cl.get("cap"), 0), fmt(cl.get("overflow"), 0),
             fmt(cl.get("avg")),
             fmt(cpu.get("record")), fmt(cpu.get("wait")),
             fmt(r.get("load_s"), 1)))
    # record 四段细分单独一行：5 万实体时 record 是绝对大头，
    # 不拆开就不知道该优化哪一段。
    if any(k in cpu for k in ("recShadow", "recDepthPre", "recForward",
                              "recPost")):
        print("      record 细分: shadow %s | depthPre %s | forward %s | "
              "post %s | sync %s"
              % (fmt(cpu.get("recShadow")), fmt(cpu.get("recDepthPre")),
                 fmt(cpu.get("recForward")), fmt(cpu.get("recPost")),
                 fmt(cpu.get("sync"))))
    for w in r.get("warns", [])[:4]:
        print("      ! %s" % w)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe-dir", default=DEFAULT_EXE_DIR)
    ap.add_argument("--scene", default="")
    ap.add_argument("--matrix", action="store_true")
    ap.add_argument("--size", default="1600x900")
    ap.add_argument("--frames", type=int, default=600,
                    help="每份配置采这么多帧（GPU-TIMING 每 30 帧一条，"
                         "600 帧 = 20 个样本）")
    ap.add_argument("--warmup", type=int, default=60)
    ap.add_argument("--timeout", type=float, default=600.0)
    ap.add_argument("--toggle", default="",
                    help="额外环境变量，逗号分隔，如 MYVK_MDI=1,MYVK_DEPTH_PREPASS=0")
    ap.add_argument("--tag", default="", help="输出文件名后缀")
    ap.add_argument("--affinity", default="0xFFFF",
                    help="进程亲和性掩码。默认 0xFFFF = 逻辑处理器 0..15，"
                         "即 i7-13700 的 **P 核**（16 个逻辑 = 8 核超线程）。"
                         "不钉的话进程会随机落在 P/E 核上，同一条命令差 2×。"
                         "传 0 表示不钉")
    ap.add_argument("--json", default="")
    args = ap.parse_args()

    exe_dir = (args.exe_dir if os.path.isabs(args.exe_dir)
               else os.path.join(ROOT, args.exe_dir))
    if not os.path.isfile(os.path.join(exe_dir, "Game.exe")):
        print("✗ 找不到 %s/Game.exe" % exe_dir)
        print("  先跑 `make perf-build`（RelWithDebInfo，与回归用的 build/ 分开）")
        return 1

    try:
        affinity = int(args.affinity, 0)
    except ValueError:
        print("✗ --affinity 不是合法整数：%s" % args.affinity)
        return 1

    extra = {}
    for kv in args.toggle.split(","):
        if "=" in kv:
            k, v = kv.split("=", 1)
            extra[k.strip()] = v.strip()

    print("exe  = %s" % os.path.join(exe_dir, "Game.exe"))
    print("size = %s   frames=%d warmup=%d   env=%s"
          % (args.size, args.frames, args.warmup, extra or "{}"))
    print("")

    rows = []
    if args.matrix:
        for title, scenes in MATRIX:
            print("=== %s ===" % title)
            for s in scenes:
                p = s if os.path.isabs(s) else os.path.join(ROOT, s)
                if not os.path.isfile(p):
                    print("  ✗ %-24s 夹具不存在（先跑 gen_scale_fixture.py）" % s)
                    continue
                r = run_one(exe_dir, p, args.size, args.frames, args.warmup,
                            args.timeout, extra, affinity)
                rows.append(r)
                print_row(r)
            print("")
    elif args.scene:
        p = args.scene if os.path.isabs(args.scene) else os.path.join(ROOT,
                                                                      args.scene)
        r = run_one(exe_dir, p, args.size, args.frames, args.warmup,
                    args.timeout, extra, affinity)
        rows.append(r)
        print_row(r)
    else:
        print("✗ 要么 --scene 要么 --matrix")
        return 1

    if args.json:
        out = args.json
        if not os.path.isabs(out):
            out = os.path.join(ROOT, out)
        with open(out, "w", encoding="utf-8") as f:
            json.dump({"size": args.size, "frames": args.frames,
                       "warmup": args.warmup, "env": extra, "rows": rows},
                      f, ensure_ascii=False, indent=2)
        print("\nJSON → %s" % out)

    bad = [r for r in rows if not r["ok"]]
    if bad:
        print("\n结果: FAIL: %d/%d 份配置没采到样本" % (len(bad), len(rows)))
        return 1
    print("\n结果: PASS（%d 份配置）" % len(rows))
    return 0


if __name__ == "__main__":
    sys.exit(main())
