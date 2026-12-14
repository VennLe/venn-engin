#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""阵营 / 目标选择（P0-1，2026-12-14）端到端验收。

验什么
======
上一轮方案里的 P0-1：AI 感知与卡牌目标解析都卡在"没有阵营语义"上
（`GameplayRuntime::firstOtherGameplayEntity` 的注释写着"本引擎还没有阵营概念，
所以'敌方'就是'别人'"）。这一轮把 `GameplayComponent::team` 从"只用于显示分组"
变成真正的阵营语义。

A 纯函数：`--selftest gameplay` 的 Q 组 12 条（关系判定 / 对称性 / 区分判定）。
B 有阵营区分：场景里两个 team 0 + 一个 team 1，脚本读 `team()` / `enemyCount()` /
  `isEnemy()` —— 友军不是敌人、敌军是敌人。
C 无阵营区分（**兼容退化**）：三个单位全 team 0 —— 必须退化成旧语义
  "除自己以外的都是敌人"。这一组是本轮最要紧的回归护栏：全仓既有场景
  **一个 `team` 字段都没写**，不退化的话卡牌模板的 `target=enemy` 会一夜之间
  打不出伤害（`missed=1`，而牌正常进弃牌堆，看不出是阵营问题）。

⚠ 纪律：不改任何既有 verify_*.py 的判据。GUI 脚本必须串行跑
  （kill_stale_editors 会无差别杀掉其它实例）。
⚠ `--only X` 时**每个组自己 write_probe()** —— 上一组结尾会把探针删掉，
  跑的就是默认场景（表现为脚本一个数都不打）。

用法：
    python tools/verify_team.py
    python tools/verify_team.py --only AB
"""

import argparse
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import verify_flags as F  # noqa: E402

BIN = F.BIN
ASSETS = F.ASSETS
SRC_SCENE = F.SRC_SCENE

SCENE_REL = "scenes/_team_probe.json"
VKS_REL = "scripts/_team_probe.vks"

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


# ---------------------------------------------------------------- 夹具

# 脚本挂在 **self**（team 0 的那个）身上，打四个数：
#   ① team()                     自己的阵营
#   ② enemyCount()               敌方数量
#   ③ isEnemy(find("TeamEnemy")) 敌军是不是敌人
#   ④ isEnemy(find("TeamAlly"))  友军是不是敌人
#
# ⚠ 顺序就是断言顺序（行号即判据序号）。
PROBE_SRC = """\
# _team_probe.vks —— P0-1 阵营验收夹具（**不是资产**，跑完由本脚本删掉）
on start {
    print(team())
    print(enemyCount())
    print(isEnemy(find("TeamEnemy")))
    print(isEnemy(find("TeamAlly")))
}
"""


def unit(name, team):
    return {
        "name": name,
        "transform": {"position": [0.0, 0.0, 0.0],
                      "rotation": [0.0, 0.0, 0.0],
                      "scale": [1.0, 1.0, 1.0]},
        "gameplay": {
            "speed": 100.0,
            "gauge": 0.0,
            "team": team,
            "attrs": [{"n": "hp", "b": 100.0, "min": 0.0, "max": 100.0}],
        },
    }


def write_probe(distinguished):
    """写探针场景 + 脚本。

    `distinguished=True` → 2×team0 + 1×team1（有阵营区分）
    `distinguished=False` → 3×team0（无区分，必须退化成"别人都是敌人"）

    ⚠ 外壳字段（camera / light / physics）从 `script_demo.json` 派生：手写容易
      少一个字段，而少字段的后果是**静默丢掉这个实体**。
    """
    os.makedirs(os.path.dirname(os.path.join(ASSETS, VKS_REL)), exist_ok=True)
    with open(os.path.join(ASSETS, VKS_REL), "w", encoding="utf-8",
              newline="\n") as f:
        f.write(PROBE_SRC)

    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)

    enemy_team = 1 if distinguished else 0
    me = unit("TeamSelf", 0)
    me["script"] = {"path": VKS_REL}
    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_team.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": [me, unit("TeamAlly", 0), unit("TeamEnemy", enemy_team)],
    }
    out = os.path.join(ASSETS, SCENE_REL)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)


def remove_probe():
    for rel in (SCENE_REL, VKS_REL):
        p = os.path.join(ASSETS, rel)
        try:
            if os.path.isfile(p):
                os.remove(p)
        except Exception:                                      # noqa: BLE001
            pass


def run_probe(distinguished):
    """起编辑器跑一轮，返回脚本 print 出来的数（按顺序）。"""
    write_probe(distinguished)
    # @150：等脚本跑过 `on start` 再取状态（命令先于脚本就什么都读不到）。
    cmd = "@150 gameplay.state; @150 gameplay.order 2"
    # ⚠ `print` 默认只进编辑器面板；要落日志必须开 `MYVK_LOG_SCRIPT_PRINT=1`，
    #   而 `base_env()` 会**清掉所有 `MYVK_*`**，所以只能走 `env_extra` 传。
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=SCENE_REL, console_cmd=cmd,
        play=True, wait_tag="GP-RECT", wait_for="GP-ORDER",
        wait_secs=80.0,
        env_extra={"MYVK_LOG_SCRIPT_PRINT": "1"})
    ok = bool(hwnd)
    lines = F.snap(tap) if hwnd else []
    F.close(proc)
    remove_probe()
    if not ok:
        return None
    vals = []
    for l in lines:
        if "VKS-PRINT " not in l:
            continue
        t = l.rsplit(": ", 1)[-1].strip()
        # ⚠ `isEnemy` 返回 boolean，`Value::toStr` 打的是 **true / false**
        #   而不是 1 / 0 —— 只收数字的话这两条会被静默丢掉（表现为"只打了
        #   2 个数"，而阵营查询本身其实是对的）。
        if re.fullmatch(r"-?\d+(\.\d+)?", t) or t in ("true", "false"):
            vals.append(t)
    return vals


def truthy(v):
    """脚本打出来的"真"：数字 1 或字面量 true。"""
    return v.startswith("1") or v == "true"


def falsy(v):
    return v.startswith("0") or v == "false"


# ---------------------------------------------------------------- A

def group_a():
    print("\n-- A · 纯函数自检（Q 组）--")
    out = F.run_game_selftest("gameplay")
    m = [l for l in out.splitlines() if "GAMEPLAY-TOTAL " in l]
    check("GAMEPLAY-TOTAL 出现", len(m) == 1, m[:1])
    if not m:
        return
    check("自检全绿", "fail=0" in m[0], m[0])

    # Q 组逐条点名：整组红的时候能立刻知道是哪一类。
    for key, why in (
        ("Q1.same-team-is-ally", "同 team = 友方"),
        ("Q2.different-team-is-enemy", "不同 team = 敌方"),
        ("Q3.relation-is-symmetric", "关系对称（a→b 与 b→a 同结果）"),
        ("Q4.negative-team-is-just-different", "负 team 不特判"),
        ("Q5.empty-has-no-distinction", "空 → 无区分"),
        ("Q6.single-has-no-distinction", "单个 → 无区分"),
        ("Q7.all-same-has-no-distinction", "全相同 → 无区分（既有场景走这条）"),
        ("Q8.two-values-has-distinction", "两个值 → 有区分"),
        ("Q9.three-factions-has-distinction", "三方混战"),
        ("Q10.last-element-differs", "只有最后一个不同也算"),
        ("Q11.predicates-match-relation", "便捷谓词与关系一致"),
        ("Q12.names", "名字"),
    ):
        hit = [l for l in out.splitlines() if key + " " in l]
        check("Q · %s（%s）" % (key, why),
              len(hit) == 1 and "result=PASS" in hit[0], hit[:1])


# ---------------------------------------------------------------- B

def group_b():
    print("\n-- B · 有阵营区分（2×team0 + 1×team1）--")
    vals = run_probe(True)
    check("编辑器起来了", vals is not None)
    if vals is None:
        return
    check("脚本打了 4 个数", len(vals) >= 4, vals[:6])
    if len(vals) < 4:
        return
    check("team()=0（自己的阵营）", vals[0].startswith("0"), vals[0])
    check("enemyCount()=1（只有 team1 那个是敌人）",
          vals[1].startswith("1"), vals[1])
    check("isEnemy(TeamEnemy)=true", truthy(vals[2]), vals[2])
    check("isEnemy(TeamAlly)=false（友军不是敌人）",
          falsy(vals[3]), vals[3])


# ---------------------------------------------------------------- C

def group_c():
    print("\n-- C · 无阵营区分（3×team0，必须退化成旧行为）--")
    vals = run_probe(False)
    check("编辑器起来了", vals is not None)
    if vals is None:
        return
    check("脚本打了 4 个数", len(vals) >= 4, vals[:6])
    if len(vals) < 4:
        return
    check("team()=0", vals[0].startswith("0"), vals[0])
    # ⚠ 这一条是本轮最要紧的回归护栏：没有阵营区分时"除自己以外的都是敌人"。
    #   少了它，卡牌模板的 `target=enemy` 会在所有既有场景里打不出伤害。
    check("enemyCount()=2（退化：除自己以外全部）",
          vals[1].startswith("2"), vals[1])
    check("isEnemy(别人)=true", truthy(vals[2]), vals[2])
    check("isEnemy(另一个别人)=true", truthy(vals[3]), vals[3])


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="只跑指定组，如 AB / C")
    args = ap.parse_args()
    want = args.only.strip().upper()

    if not want or "A" in want:
        group_a()
    if not want or "B" in want:
        group_b()
    if not want or "C" in want:
        group_c()

    failed = [r for r in results if not r[1]]
    print("\nTEAM-VERIFY 结果 pass=%d fail=%d" %
          (len(results) - len(failed), len(failed)))
    for name, _ok, detail in failed:
        print("  FAIL %s  %s" % (name, detail))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
