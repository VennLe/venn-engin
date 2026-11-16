#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P2-② 本地化字形覆盖 CI 闸门（秒级、不跑 GUI、不需要 Vulkan）。

## 为什么要单独做这个闸门

`tools/verify_ui2.py` 的 G 组有一条「词典里的每个非 ASCII 字符都在图集里」，
但那是**事后**的一条 GUI 断言：跑一次要 2 分钟，且只有当 `verify_ui2` 被调度到时
才会发现。历史事故（`docs/full_regression_report_2026-11-13.md` §11.5 / §10.6）：
`engine/i18n/ZhTable.cpp` 加了新译文 → 引入 13 个新汉字 → 提交的 SDF 图集没重生成
→ `verify_ui2` 稳定 FAIL「缺 13 字」。同类事故在 2026-10 就发生过一次
（786 → 1059 字形），说明**提交前缺一道静态闸门**。

本脚本把那条断言前移成 CI 可跑的纯文件检查：

    python tools/check_font_coverage.py

只读 `engine/i18n/ZhTable.cpp` 与 `assets/ui/fonts/noto_sc_sdf.*`，
字符集逻辑与 `gen_sdf_atlas.py::collect_chars()` / `verify_ui2.py::case_font()` 一致。
**不改任何 verify 判据、不生成产物、不联网。**
"""

from __future__ import annotations

import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DICT_SRC = os.path.join(ROOT, "engine", "i18n", "ZhTable.cpp")
ATLAS_JSON = os.path.join(ROOT, "assets", "ui", "fonts", "noto_sc_sdf.json")
ATLAS_PNG = os.path.join(ROOT, "assets", "ui", "fonts", "noto_sc_sdf.png")
GENERATOR = os.path.join(ROOT, "tools", "gen_sdf_atlas.py")
VERIFY_UI2 = os.path.join(ROOT, "tools", "verify_ui2.py")

PASS = 0
FAIL = 0


def ck(cond: bool, label: str) -> bool:
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  [PASS] %s" % label)
    else:
        FAIL += 1
        print("  [FAIL] %s" % label)
    return bool(cond)


def section(title: str) -> None:
    print("\n[%s]" % title)


def read(path: str) -> str:
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def dict_chars() -> set[str]:
    """与 verify_ui2.py::case_font() 完全一致的字符集口径。"""
    return set(
        ch for ch in read(DICT_SRC)
        if ord(ch) > 127 and not (0xE000 <= ord(ch) <= 0xF8FF)
    )


def main() -> int:
    print("=== P2-② 本地化字形覆盖闸门（静态，不跑 GUI）===")

    section("A 产物存在")
    if not ck(os.path.isfile(ATLAS_JSON), "noto_sc_sdf.json 存在"):
        return finish()
    ck(os.path.isfile(ATLAS_PNG), "noto_sc_sdf.png 存在")
    ck(os.path.isfile(DICT_SRC), "ZhTable.cpp 词典源存在")

    meta = json.loads(read(ATLAS_JSON))
    glyphs = meta.get("glyphs", {})
    section("B JSON 结构自洽")
    ck(isinstance(glyphs, dict) and len(glyphs) > 0, "glyphs 非空 (%d)" % len(glyphs))
    ck(meta.get("glyphCount") == len(glyphs),
       "glyphCount 与 glyphs 数量一致 (%s)" % meta.get("glyphCount"))
    aw = meta.get("atlas", {}).get("w", 0)
    ah = meta.get("atlas", {}).get("h", 0)
    ck(aw > 0 and ah > 0, "atlas 尺寸有效 (%dx%d)" % (aw, ah))
    ck(float(meta.get("size", 0)) > 0, "字号有效 (%s)" % meta.get("size"))
    ck(float(meta.get("sdfRange", 0)) > 0,
       "sdfRange 有效 (%s)" % meta.get("sdfRange"))

    section("C 词典全覆盖（核心闸门）")
    need = dict_chars()
    missing = sorted(ch for ch in need if ("%04X" % ord(ch)) not in glyphs)
    print("    词典非 ASCII %d 个；图集 %d 字形；缺 %d 个"
          % (len(need), len(glyphs), len(missing)))
    if missing:
        print("    缺字: %s" % "".join(missing[:32]))
        print("    → 重跑: python tools/gen_sdf_atlas.py")
    ck(not missing, "词典非 ASCII 字符集 ⊆ 图集字形表")

    section("D 字形度量自洽")
    bad_adv = [k for k, g in glyphs.items() if float(g.get("adv", 0)) <= 0]
    ck(not bad_adv, "adv 全部 > 0 (%d 个异常)" % len(bad_adv))
    bad_uv = []
    for k, g in glyphs.items():
        x, y, w, h = g.get("uv", [0, 0, 0, 0])
        if x < 0 or y < 0 or x + w > aw or y + h > ah:
            bad_uv.append(k)
    ck(not bad_uv, "uv 全部落在图集内 (%d 个越界)" % len(bad_uv))

    section("E 单页容量预警（只提示，不算失败）")
    used_h = max((g.get("uv", [0, 0, 0, 0])[1] + g.get("uv", [0, 0, 0, 0])[3]
                  for g in glyphs.values()), default=0)
    ratio = 100.0 * used_h / ah if ah else 0.0
    print("    高度占用 %d / %d (%.1f%%)" % (used_h, ah, ratio))
    if ratio >= 90.0:
        print("    !! 超过 90%：单页快装不下了，需要规划多页 SDF 图集")
    ck(ah <= 8192, "图集高度未超生成器上限 8192")

    section("F 闭环契约（不随改动漂移）")
    gen = read(GENERATOR)
    vui = read(VERIFY_UI2)
    ck("DICT_SRC" in gen and "ZhTable.cpp" in gen,
       "生成器仍以 ZhTable.cpp 为词典源")
    ck("词典里的每个非 ASCII 字符都在图集里" in vui,
       "verify_ui2 的全覆盖判据仍存在（本闸门不替代它）")
    ck("0xE000" in gen and "0xE000" in vui,
       "生成器与 verify_ui2 的私用区排除口径一致")

    return finish()


def finish() -> int:
    print("\nFONTCOV-TOTAL pass=%d fail=%d" % (PASS, FAIL))
    print("结果: %s" % ("PASS" if FAIL == 0 else "FAIL"))
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
