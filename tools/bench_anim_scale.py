# -*- coding: utf-8 -*-
"""P3 规模化性能基线采集器（100 角色 anim CPU 时间 + 包体/内存对比）。

⚠ 它是**采集器不是断言器**：CPU 墙钟随机器状态浮动，塞进回归会随机红。
   判据是"和 `docs/animation_p3_implementation_2026-11-12.md` 里的上一版
   比，掉了没掉"，那是人看的；端到端断言在 `tools/verify_p3_scale.py`。

为什么自己造 100 角色场景而不是拿 `anime_demo.json` 复制：
   出厂默认角色挂了 `layers` / `events` / `rootMotion=2`，按 P3 契约这些
   实体有独立播放头，**不进**并行预采样，量出来全是 0 命中，等于没测。
   压测场景用的是「纯 skinned clip 直放」实体，这才是要规模化的形态。

用法：
    python tools/bench_anim_scale.py --roles 100 --frames 120
    python tools/bench_anim_scale.py --roles 100 --frames 120 --json p3.json
"""

import argparse
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build", "bin")
EDITOR = os.path.join(BIN, "Editor.exe")
SRC_SCENE = os.path.join(ROOT, "assets", "scenes", "anime_demo.json")
UE_CLIPS = os.path.join(ROOT, "assets", "ue", "mannequin", "ue_clips.json")
OUT_DIR = os.path.abspath(os.path.join(ROOT, "..", "_venn_verify", "p3_scale"))

P3_RE = re.compile(
    r"ANIM-P3 f=(?P<frame>\d+) par=(?P<par>\d) thr=(?P<thr>\d+) "
    r"ran=(?P<ran>\d+) queued=(?P<queued>\d+) hits=(?P<hits>\d+) "
    r"misses=(?P<misses>\d+) digest=(?P<digest>[0-9a-f]{16}) "
    r"us=(?P<us>[\d.]+) tickus=(?P<tickus>[\d.]+) "
    r"frames=(?P<frames>\d+) "
    r"lod=(?P<lod>\d) full=(?P<full>\d+) reduced=(?P<reduced>\d+) "
    r"coarse=(?P<coarse>\d+) frozen=(?P<frozen>\d+) "
    r"lskip=(?P<lskip>\d+) cache=(?P<cache>\d) "
    r"chits=(?P<chits>\d+) cmiss=(?P<cmiss>\d+) "
    r"clips=(?P<clips>\d+) unique=(?P<unique>\d+) "
    r"resident=(?P<resident>\d+) skip=(?P<skip>\d+)")
POSE_RE = re.compile(
    r"ANIM-P0-POSE f=(\d+) joints=(\d+) digest=([0-9a-f]{16})")


def make_scene(path, roles):
    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        d = json.load(f)
    template = None
    ground = None
    for e in d["entities"]:
        if e.get("name") == "Ground" and ground is None:
            ground = e
        if "skinned" in e and template is None:
            template = e
    if template is None:
        raise RuntimeError("anime_demo.json 里找不到 skinned 实体")
    entities = [ground] if ground is not None else []
    for i in range(roles):
        e = json.loads(json.dumps(template))
        # 纯 clip 直放：去掉 animator（含 layers / events / rootMotion），
        # 否则预扫描按契约会把它排除掉。
        e.pop("animator", None)
        e.pop("parent", None)
        e["guid"] = "%016x" % (0x5100 + i)
        e["name"] = "p3_role_%03d" % i
        sk = e["skinned"]
        sk["clipName"] = "Walk"
        sk["playing"] = True
        sk["loop"] = True
        sk["speed"] = 1.0
        sk["time"] = 0.3
        # 沿 X 铺开：0~150 m，正好跨过 LOD 的 25 / 60 / 120 三档。
        e["transform"] = {
            "position": [1.5 * i, 0.0, 0.40046],
            "rotation": [0.0, 0.0, 0.0],
            "scale": [1.0, 1.0, 1.0],
        }
        entities.append(e)
    d["entities"] = entities
    with open(path, "w", encoding="utf-8") as f:
        json.dump(d, f, ensure_ascii=False, indent=1)
    return path


def run(tag, scene, frames, extra):
    env = dict(os.environ)
    env.update({
        "MYVK_FRAMES": str(frames),
        "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_EDITOR_NO_GRID": "1",
        "MYVK_GRID": "0",
        "MYVK_LOG_RECTS": "1",
        "MYVK_EDITOR_PLAY": "0",
        "MYVK_ANIM_P0_DUMP": "1",
        "MYVK_ANIM_P3_MEASURE": "1",
        "MYVK_EDITOR_SCENE": scene,
    })
    env.update(extra)
    log = os.path.join(OUT_DIR, tag + ".log")
    with open(log, "w", encoding="utf-8", errors="replace") as out:
        p = subprocess.run([EDITOR], cwd=BIN, env=env, stdout=out,
                           stderr=subprocess.STDOUT, timeout=600)
    with open(log, "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    rows = [m.groupdict() for m in P3_RE.finditer(text)]
    poses = POSE_RE.findall(text)
    if not rows:
        return {"tag": tag, "rc": p.returncode, "error": "no_ANIM-P3"}
    last = rows[-1]
    tickus = float(last["tickus"])
    nframes = int(last["frames"])
    return {
        "tag": tag,
        "rc": p.returncode,
        "frames": nframes,
        "avgTickUs": round(tickus / max(1, nframes), 2),
        "batchUs": float(last["us"]),
        "queued": int(last["queued"]),
        "hits": int(last["hits"]),
        "misses": int(last["misses"]),
        "thr": int(last["thr"]),
        "ran": int(last["ran"]),
        "digest": last["digest"],
        "lodFrozen": int(last["frozen"]),
        "lodSkip": int(last["lskip"]),
        "cacheHits": int(last["chits"]),
        "skipped": int(last["skip"]),
        "resident": int(last["resident"]),
        "uniqueClips": int(last["unique"]),
        "poseDigest": poses[0][2] if poses else "",
        "p3rows": len(rows),
    }


def clip_bytes_report():
    """用与 C++ `AnimQuantize` 相同的位宽公式，独立估算 UE 源包的包体。

    ⚠ 这是**磁盘/内存布局估算**，不是 C++ 自检的实测值（那边在
      `AnimationSelfTest.cpp` 的 p3_quant_* 断言里）。两份口径独立，
      能对上方向才说明压缩比不是夹具挑出来的。
    """
    if not os.path.isfile(UE_CLIPS):
        return {"error": "ue_clips.json 不存在"}
    with open(UE_CLIPS, "r", encoding="utf-8") as f:
        d = json.load(f)
    raw = 0
    packed = 0
    keys = 0
    tracks = 0
    constant = 0
    for clip in d.get("clips", []):
        for t in clip.get("tracks", []):
            ts = len(t.get("times", []))
            if ts == 0:
                continue
            tracks += 1
            keys += ts
            raw += ts * 4 + len(t.get("values", [])) // 4 * 16
            vals = t.get("values", [])
            # 常量轨判定：所有 4-float 键完全一致（C++ 侧旋转用 0.01°）。
            first = vals[:4]
            is_const = all(vals[k:k + 4] == first
                           for k in range(0, min(len(vals), 40 * 4), 4))
            if is_const:
                constant += 1
                packed += 20 + 16
                continue
            is_rot = int(t.get("path", 0)) == 1
            # R48 / T16 都是每键 2 words = 8 字节 + 时间戳 4 字节。
            packed += 20 + (0 if is_rot else 24) + ts * 12
    return {
        "sourceFile": os.path.relpath(UE_CLIPS, ROOT).replace("\\", "/"),
        "fileBytes": os.path.getsize(UE_CLIPS),
        "clips": len(d.get("clips", [])),
        "tracks": tracks,
        "keys": keys,
        "constantTracks": constant,
        "rawKeyBytes": raw,
        "packedKeyBytes": packed,
        "ratio": round(packed / raw, 4) if raw else 0.0,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--roles", type=int, default=100)
    ap.add_argument("--frames", type=int, default=120)
    ap.add_argument("--json", default="")
    args = ap.parse_args()
    if not os.path.isfile(EDITOR):
        print("[FAIL] 找不到 %s，先 ninja -C build" % EDITOR)
        return 2
    os.makedirs(OUT_DIR, exist_ok=True)
    scene = make_scene(os.path.join(OUT_DIR, "scene_%d.json" % args.roles),
                       args.roles)

    cases = [
        ("serial", {}),
        ("parallel1", {"MYVK_ANIM_P3_PARALLEL": "1",
                       "MYVK_ANIM_P3_THREADS": "1"}),
        ("parallel2", {"MYVK_ANIM_P3_PARALLEL": "1",
                       "MYVK_ANIM_P3_THREADS": "2"}),
        ("parallel4", {"MYVK_ANIM_P3_PARALLEL": "1",
                       "MYVK_ANIM_P3_THREADS": "4"}),
        ("parallel8", {"MYVK_ANIM_P3_PARALLEL": "1",
                       "MYVK_ANIM_P3_THREADS": "8"}),
        ("lod", {"MYVK_ANIM_P3_LOD": "1"}),
        ("cache", {"MYVK_ANIM_P3_CACHE": "1"}),
    ]
    results = []
    print("场景: %d 角色 / %d 帧 / %s" %
          (args.roles, args.frames, os.path.basename(scene)))
    print("%-12s %10s %8s %7s %7s %7s %9s" %
          ("配置", "avgTickUs", "batchUs", "queued", "hits", "thr", "skip"))
    for tag, extra in cases:
        r = run(tag, scene, args.frames, extra)
        results.append(r)
        if "error" in r:
            print("%-12s ERROR %s" % (tag, r["error"]))
        else:
            print("%-12s %10.2f %8.2f %7d %7d %7d %9d" %
                  (tag, r["avgTickUs"], r["batchUs"], r["queued"],
                   r["hits"], r["thr"], r["skipped"]))
    base = next((r["avgTickUs"] for r in results
                 if r["tag"] == "serial" and "avgTickUs" in r), 0.0)
    if base > 0:
        print("\n相对串行基线（avgTickUs=%.2f）:" % base)
        for r in results:
            if "avgTickUs" in r and r["tag"] != "serial":
                print("  %-12s %.2fx" % (r["tag"], base / r["avgTickUs"]))
    digests = set(r["poseDigest"] for r in results if r.get("poseDigest"))
    print("\nANIM-P0-POSE 摘要种类: %d（应为 1 = 所有配置逐位一致）"
          % len(digests))
    packages = clip_bytes_report()
    print("\n包体/内存估算（UE 源包，按 P3 量化位宽）:")
    for k, v in packages.items():
        print("  %-18s %s" % (k, v))

    report = {"roles": args.roles, "frames": args.frames,
              "cases": results, "packages": packages,
              "poseDigestKinds": len(digests)}
    out = args.json or os.path.join(OUT_DIR, "p3_scale.json")
    with open(out, "w", encoding="utf-8") as f:
        json.dump(report, f, ensure_ascii=False, indent=2)
    print("\n报告: %s" % out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
