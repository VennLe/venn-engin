#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/verify_first_person_house_start.py —— 第一人称模板"无场景 + 小屋样例资产"验收。

2026-12-16 契约变更：模板不再携带任何场景文件，`startScene` / `game.json.scene`
都是空串。小屋的完整场景移到 `assets/scenes/house_fixture.json` 当引擎夹具，
模板里只保留它的 8 个 .vmat + 8 张 PNG 作可选材质样例。本脚本不启动 GUI：

  A 清单   两处场景字段都为空；files[] 登记了 16 个小屋材质/贴图、**不含场景**；
           README 明确说新工程不带初始场景。
  B 夹具   引擎夹具里封闭小屋 36 个物件仍在；唯一 GameStart 是第一人称、
           站在门内侧；屋顶点光与八类材质引用齐全，路径都能落到工程内。
  C 同源   模板材质 / 贴图逐字节等于仓库生成器的产物 —— 防止只改一边，
           出现"案例能看、新建工程却是旧的"这种漂移。
  D 拷贝   整目录复制成工程（等价 createFromTemplate 的 copyTree），files[]
           每一条都要落地，且**没有任何场景 JSON** 被拷进去。

用法：
    python tools/verify_first_person_house_start.py
"""
from __future__ import annotations

import json
import math
import os
import shutil
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(HERE))
from gen_templates import (HOUSE_MATERIAL_DIR_REL, HOUSE_MATERIALS,  # noqa: E402
                           HOUSE_START_SCENE_REL, HOUSE_TEXTURE_DIR_REL,
                           HOUSE_TEXTURES)

TPL = REPO / "templates" / "first_person"
FIXTURE = REPO / "assets" / "scenes" / "house_fixture.json"
EXPECTED_SCENE = "scenes/tutorial_house/first_person_start.json"
REQUIRED_NAMES = {
    "Floor_Wood", "Wall_Inner_Left", "Wall_Inner_Back", "Wall_Outer_Back",
    "Roof_Outer_Cement", "Ceiling_Inner_Plaster",
    "Door_Wood_YellowBrown", "Door_Handle_Plate", "Door_Handle_Knob",
    "Lamp_Natural_PointLight", "Table_Top_Marble", "Bench_A_Seat",
    "Bench_B_Seat",
}

PASS = 0
FAIL = 0


def check(ok: bool, name: str, detail: str = "") -> bool:
    global PASS, FAIL
    if ok:
        PASS += 1
        print("CHECK PASS %s %s" % (name, detail))
    else:
        FAIL += 1
        print("CHECK FAIL %s (%s)" % (name, detail))
    return bool(ok)


def load_json(path: Path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def same_bytes(a: Path, b: Path) -> bool:
    """逐字节同源；纯文本只额外容忍 CRLF/LF。

    `gen_templates.py` 刻意写 LF，而 `core.autocrlf=true` 的 checkout 会把
    工作区里的文本变成 CRLF —— 拿原始字节比会把每次全新 checkout 都判成
    漂移（生成器自己的 `--check` 也做了同样的归一化）。二进制贴图仍严格
    逐字节比较。
    """
    if not (a.is_file() and b.is_file()):
        return False
    x, y = a.read_bytes(), b.read_bytes()
    if x == y:
        return True
    try:
        return (x.decode("utf-8").replace("\r\n", "\n") ==
                y.decode("utf-8").replace("\r\n", "\n"))
    except UnicodeDecodeError:
        return False


def main() -> int:
    print("第一人称模板：无初始场景 + 小屋材质样例")

    manifest_path = TPL / "template.json"
    game_path = TPL / "assets" / "game.json"
    if not check(manifest_path.is_file(), "A0 模板清单存在", str(manifest_path)):
        return finish()
    if not check(game_path.is_file(), "A1 game.json 存在", str(game_path)):
        return finish()

    manifest = load_json(manifest_path)
    game = load_json(game_path)
    check(manifest.get("startScene") == "",
          "A2 template.startScene 为空（无初始场景）",
          str(manifest.get("startScene")))
    check(game.get("scene") == "",
          "A3 game.scene 为空（与清单一致）", str(game.get("scene")))

    declared = manifest.get("files") or []
    needed = ([HOUSE_MATERIAL_DIR_REL + "/" + n for n in HOUSE_MATERIALS]
              + [HOUSE_TEXTURE_DIR_REL + "/" + n for n in HOUSE_TEXTURES])
    check(HOUSE_START_SCENE_REL not in declared,
          "A4a files[] 不含小屋场景", str(HOUSE_START_SCENE_REL))
    missing = [rel for rel in needed if rel not in declared]
    check(not missing, "A4b files[] 登记全套小屋材质/贴图",
          "missing=%s" % missing if missing else "16 entries")

    readme = (TPL / "README.md").read_text(encoding="utf-8")
    check("不带任何初始场景" in readme, "A5 README 说明无初始场景", "")

    # ---- B 场景内容（引擎夹具）----
    scene_rel = TPL / HOUSE_START_SCENE_REL
    check(not scene_rel.is_file(), "B0 模板不再携带小屋场景", str(scene_rel))
    if not check(FIXTURE.is_file(), "B0b 引擎夹具保留小屋场景", str(FIXTURE)):
        return finish()
    scene = load_json(FIXTURE)
    names = [e.get("name") for e in scene.get("entities", [])]
    check(not any(n == "Player" for n in names), "B1 没有预放 Player 实体", "")
    check("GameStart" in names, "B2 有 GameStart 出生点", "")
    check(names.count("GameStart") == 1, "B3 GameStart 唯一",
          str(names.count("GameStart")))
    missing_names = sorted(REQUIRED_NAMES - set(names))
    check(not missing_names, "B4 小屋关键物件齐全",
          "missing=%s" % missing_names if missing_names else "%d entities" % len(names))

    gs = next((e for e in scene["entities"] if e.get("name") == "GameStart"), {})
    gs_cfg = gs.get("gameStart") or {}
    check(gs_cfg.get("mode") == "first", "B5 GameStart.mode=first",
          str(gs_cfg.get("mode")))
    check(gs_cfg.get("enabled") is True and gs_cfg.get("spawnOnRun") is True,
          "B6 出生点启用且运行时生成", json.dumps(gs_cfg, ensure_ascii=False))
    script = gs.get("script") or {}
    check(script.get("path") == "scripts/main.vks" and script.get("enabled") is True,
          "B7 main.vks 仍挂在小屋出生点上", json.dumps(script, ensure_ascii=False))

    pos = (gs.get("transform") or {}).get("position") or []
    yaw = (gs_cfg.get("yaw", 0.0)
           + ((gs.get("transform") or {}).get("rotation") or [0, 0, 0])[2])
    inside = (len(pos) == 3 and abs(pos[0]) < 3.5 and -2.6 < pos[1] < 2.6
              and abs(pos[2]) < 1e-6)
    check(inside, "B8 出生点在门内侧地面", str(pos))
    check(abs(yaw - math.pi / 2.0) < 1e-6, "B9 出生朝向正对桌子(+Y)",
          "yaw=%.6f" % yaw)

    physics = scene.get("physics") or {}
    check(physics.get("enabled") is True and physics.get("groundPlane") is True,
          "B10 地面物理已开启", json.dumps(physics, ensure_ascii=False))
    cam = scene.get("camera") or {}
    check(abs(float(cam.get("pitch", 9.0))) < 1.5533,
          "B11 相机 pitch 是弧度且未超界", str(cam.get("pitch")))

    lamp = next((e for e in scene["entities"]
                 if e.get("name") == "Lamp_Natural_PointLight"), {})
    point = lamp.get("pointLight") or {}
    check(point.get("enabled") is True and float(point.get("intensity", 0)) > 0,
          "B12 屋顶自然灯是真实点光", json.dumps(point, ensure_ascii=False))

    # 所有 vmat 路径 + vmat 引用的贴图路径都必须落在新工程 assets/ 内。
    unresolved = []
    asset_root = TPL / "assets"
    for e in scene["entities"]:
        mat = e.get("material") or {}
        rel = mat.get("path")
        if not rel:
            continue
        p = asset_root / rel
        if not p.is_file():
            unresolved.append(rel)
            continue
        doc = load_json(p)
        for key in ("albedo", "normal", "roughness", "metallic", "ao",
                    "emissiveMap"):
            tex = doc.get(key)
            if isinstance(tex, dict) and tex.get("path"):
                tp = asset_root / tex["path"]
                if not tp.is_file():
                    unresolved.append(tex["path"])
    check(not unresolved, "B13 材质/贴图全部随模板自带",
          "missing=%s" % unresolved if unresolved else "resolved")

    # ---- C 与生成器同源（场景本身已是引擎夹具，不再参与模板同源对账）----
    drift = []
    for name in HOUSE_MATERIALS:
        rel = HOUSE_MATERIAL_DIR_REL + "/" + name
        if not same_bytes(REPO / rel, TPL / rel):
            drift.append(rel)
    for name in HOUSE_TEXTURES:
        rel = HOUSE_TEXTURE_DIR_REL + "/" + name
        if not same_bytes(REPO / rel, TPL / rel):
            drift.append(rel)
    check(not drift, "C0 模板资产与仓库生成物逐字节一致",
          "drift=%s" % drift if drift else "16 files")

    # ---- D 整目录拷贝（等价 createFromTemplate 的 copyTree）----
    with tempfile.TemporaryDirectory(prefix="venn_fp_house_") as tmp:
        dst = Path(tmp) / "HouseGame"
        shutil.copytree(TPL, dst)
        not_copied = [rel for rel in declared if not (dst / rel).is_file()]
        check(not not_copied, "D0 files[] 在新建工程里逐个存在",
              "missing=%s" % not_copied if not_copied else "%d entries" % len(declared))
        scenes_dir = dst / "assets" / "scenes"
        copied = list(scenes_dir.glob("*.json")) if scenes_dir.is_dir() else []
        check(not copied, "D1 新建工程里没有任何场景文件",
              "found=%s" % [p.name for p in copied])

    return finish()


def finish() -> int:
    print("HOUSE-START-SUMMARY pass=%d fail=%d" % (PASS, FAIL))
    if FAIL:
        print("结果: FAIL")
        return 1
    print("结果: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
