"""端到端验证：新建工程**不带任何初始场景**（2026-12-16 契约）。

历史：这条用例原先验的是"初始场景 = 二次元小镇 + GameStart"。用户后来要求
"移除引擎中所有游戏类型在创建时自动生成的初始化场景"，且确认三层都移除：
  ① 新工程不自动打开场景；
  ② 模板不再携带场景文件；
  ③ 编辑器无工程时也不默认打开小镇。

于是新契约（本脚本的断言对象）：

  [1] 四种模板的 template.json.startScene / game.json.scene 都是空串，
      files[] 不登记任何场景，目录里没有 assets/scenes/*.json。
  [2] 走 kit.make_project（整目录拷贝）后，工程里同样没有场景文件。
  [3] 编辑器只给 MYVK_EDITOR_PROJECT、不给 MYVK_EDITOR_SCENE：打
      "no startup scene — blank document"，不 auto-open 任何场景 /
      示例小镇，零 VUID / 零 ERROR。
  [4] Game.exe 只给资产目录、不给场景：打 "GAME-SCENE path='' ...
      (empty world)"，没有按 GameStart 生成玩家，零 VUID / 零 ERROR。
  [5] 旧场景已移到引擎夹具（template_main_fixture / terrain_fixture /
      house_fixture），内容仍完整 —— 测试与示例不该因为这次移除而丢失。

用法：
    python tools/verify_template_scene.py
"""

import argparse
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import launcher_kit as kit                                    # noqa: E402

REPO = kit.REPO
OUT_DIR = os.path.join(kit.WORK_ROOT, "template_scene")
KIND = "third_person"

# 引擎夹具：模板里的场景文件移到这里继续服务测试 / 示例。
FIXTURES = {
    "town": "assets/scenes/template_main_fixture.json",
    "terrain": "assets/scenes/terrain_fixture.json",
    "house": "assets/scenes/house_fixture.json",
}


def load_json(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def scene_files(root):
    """目录下所有场景 JSON（资产相对路径）。"""
    base = os.path.join(root, "assets", "scenes")
    found = []
    if not os.path.isdir(base):
        return found
    for dpath, _, fnames in os.walk(base):
        for fn in fnames:
            if fn.endswith(".json"):
                found.append(os.path.relpath(os.path.join(dpath, fn), root)
                             .replace("\\", "/"))
    return sorted(found)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    if not (os.path.isfile(kit.EDITOR) and os.path.isfile(kit.GAME)):
        print("结果: FAIL: Editor.exe / Game.exe 不存在（先 make build）")
        return 1

    os.makedirs(OUT_DIR, exist_ok=True)
    fails = []

    def check(label, ok, extra=""):
        print("  %s  %s%s" % ("[PASS]" if ok else "[FAIL]", label,
                              ("  " + extra) if extra else ""))
        if not ok:
            fails.append(label)

    print("=" * 68)
    print("新工程无初始场景（启动器创建 / 编辑器 / 运行时）")
    print("=" * 68)

    # ================= 1) 四种模板都不带场景 =================
    print("\n[1] 模板契约")
    kinds = sorted(d for d in os.listdir(kit.TEMPLATES)
                   if os.path.isfile(os.path.join(kit.TEMPLATES, d,
                                                  "template.json")))
    check("发现四种游戏类型模板", len(kinds) == 4, str(kinds))
    for kind in kinds:
        base = os.path.join(kit.TEMPLATES, kind)
        tpl = load_json(os.path.join(base, "template.json"))
        game = load_json(os.path.join(base, "assets", "game.json"))
        check("%s.startScene 为空" % kind, tpl.get("startScene") == "",
              str(tpl.get("startScene")))
        check("%s.game.json.scene 为空" % kind, game.get("scene") == "",
              str(game.get("scene")))
        leftover = scene_files(base)
        check("%s 模板里没有场景文件" % kind, not leftover, str(leftover))
        declared = tpl.get("files") or []
        check("%s.files[] 不登记场景" % kind,
              not any(".json" in x and "scenes/" in x for x in declared), "")

    # ================= 2) 建出来的工程也不带场景 =================
    print("\n[2] 创建产物")
    root = os.path.join(OUT_DIR, KIND)
    kit.make_project(root, KIND, name="SceneCheck")
    with open(os.path.join(root, "venn.project.json"), encoding="utf-8") as f:
        proj = json.load(f)
    game_doc = load_json(os.path.join(root, "assets", "game.json"))
    check("venn.project.json.startScene 为空", proj.get("startScene") == "",
          str(proj.get("startScene")))
    check("game.json.scene 为空", game_doc.get("scene") == "",
          str(game_doc.get("scene")))
    leftover = scene_files(root)
    check("新建工程里没有场景文件", not leftover, str(leftover))

    # ================= 3) 编辑器：空白文档，不回退示例小镇 =================
    print("\n[3] 编辑器")
    env = kit.clean_env({
        "MYVK_ASSET_DIR": os.path.join(root, "assets"),
        "MYVK_EDITOR_PROJECT": root,
        "MYVK_FRAMES": "120",
        "MYVK_NO_WINDOW_SAVE": "1",
        # 显式清掉场景钩子：这条用例测的正是"没有任何显式场景"。
        "MYVK_EDITOR_SCENE": "",
    })
    p = subprocess.run([kit.EDITOR], cwd=root, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True, encoding="utf-8", errors="replace",
                       timeout=180)
    txt = p.stdout or ""
    check("编辑器打了 'no startup scene — blank document'",
          "no startup scene" in txt, "")
    check("编辑器没有 auto-open 任何场景", "auto-opened scene" not in txt)
    check("编辑器没有回退示例小镇", "opened default scene" not in txt)
    bad = [l for l in txt.splitlines() if "VUID-" in l or "[ERROR" in l]
    check("编辑器零 VUID / 零 ERROR", not bad,
          bad[0][:160] if bad else "")

    # ================= 4) 运行时：空世界，不生成玩家 =================
    print("\n[4] 运行时")
    genv = kit.clean_env({
        "MYVK_ASSET_DIR": os.path.join(root, "assets"),
        "MYVK_RUNTIME_SCENE": "",
        "MYVK_SCENE": "",
        "MYVK_FRAMES": "120",
    })
    gp = subprocess.run([kit.GAME, "--frames", "120"], cwd=root, env=genv,
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                        text=True, encoding="utf-8", errors="replace",
                        timeout=180)
    out = gp.stdout or ""
    m = re.search(r"GAME-SCENE path='' entities=(\d+) \(empty world\)", out)
    check("运行时以空世界启动（GAME-SCENE path=''）", m is not None,
          "" if m else "（没有 GAME-PLAYER / GAME-SCENE empty world 行）")
    check("没有按不存在的 GameStart 生成玩家",
          "GAME-PLAYER spawned" not in out)
    bad = [l for l in out.splitlines() if "VUID-" in l or "[ERROR" in l]
    check("运行时零 VUID / 零 ERROR", not bad,
          bad[0][:160] if bad else "")

    # ================= 5) 引擎夹具仍在 =================
    print("\n[5] 引擎夹具")
    for key, rel in FIXTURES.items():
        check("%s 夹具存在" % key, os.path.isfile(os.path.join(REPO, rel)), rel)
    town_path = os.path.join(REPO, FIXTURES["town"])
    town = load_json(town_path) if os.path.isfile(town_path) else {}
    ents = town.get("entities", [])
    names = [e.get("name", "") for e in ents]
    check("小镇夹具仍是完整示例（≥100 实体）", len(ents) >= 100,
          "实际 %d" % len(ents))
    check("小镇夹具有 GameStart + 主脚本",
          "GameStart" in names and any(
              (e.get("script") or {}).get("path") == "scripts/main.vks"
              for e in ents))
    terrain_path = os.path.join(REPO, FIXTURES["terrain"])
    terrain = load_json(terrain_path) if os.path.isfile(terrain_path) else {}
    ter = next((e for e in terrain.get("entities", []) if "terrain" in e), None)
    check("地形夹具仍有 vterrain 实体", ter is not None)
    if ter:
        src = (ter.get("terrain") or {}).get("source", "")
        # 夹具来自第三/第一人称模板，vterrain 随模板资产一起发布；
        # 引擎 assets/ 里没有这份地形（模板用程序生成，不重复存一份）。
        check("地形夹具引用的 vterrain 仍在模板资产里",
              os.path.isfile(os.path.join(kit.TEMPLATES, KIND, "assets",
                                          *src.split("/"))), src)

    print("\n" + "=" * 68)
    if fails:
        print("结果: FAIL（%d 项）" % len(fails))
        for f in fails:
            print("  · " + f)
        return 1
    print("结果: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
