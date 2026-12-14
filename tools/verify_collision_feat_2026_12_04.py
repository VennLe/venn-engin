#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""2026-12-04 碰撞四项功能的静态契约闸门（秒级、不跑 GUI、不联网）。

覆盖：
  A 角色穿墙根因修复：CollisionComponent-only 静态体进 PhysicsWorld
  B 编辑器 Play 水平胶囊扫掠（不再直接改 Transform 穿过场景物体）
  C 引擎内创建物体自动初始化碰撞 + 复制保留碰撞
  D 外部模型右键「智能碰撞」菜单 + chooseColliderShape 选形

这些功能里三处是「改错了不崩、只会静默失效」的类型：
  · buildSceneWorld 忘了收 CollisionComponent → 角色对所有场景物体免疫；
  · 编辑器 Play 的水平位移没接 sweepCapsule → 编辑态照样穿墙；
  · chooseColliderShape 写了却没接进右键菜单 → 菜单项点不动 / 选形永远同一形状。
GUI 回归很难稳定复现这三类，所以把代码契约前移成静态断言。
**不替代** verify_physics / verify_collider_menu / verify_add_menu 等交互用例。
"""

from __future__ import annotations

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PASS = 0
FAIL = 0


def read(rel: str) -> str:
    with open(os.path.join(ROOT, rel), "r", encoding="utf-8",
              errors="replace") as f:
        return f.read()


def ck(cond: bool, label: str) -> None:
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  [PASS] %s" % label)
    else:
        FAIL += 1
        print("  [FAIL] %s" % label)


def section(title: str) -> None:
    print("\n[%s]" % title)


def main() -> int:
    sp_c = read("engine/physics/ScenePhysics.cpp")
    sp_h = read("engine/physics/ScenePhysics.h")
    app_c = read("editor/EditorApp.cpp")
    scene_c = read("editor/EditorScene.cpp")
    hier_c = read("editor/SceneHierarchy.cpp")
    vp_c = read("editor/ViewportPanel.cpp")
    vp_h = read("editor/ViewportPanel.h")
    cw_h = read("engine/physics/CollisionWorld.h")
    cw_c = read("engine/physics/CollisionWorld.cpp")
    ps_c = read("engine/physics/PhysicsSelfTest.cpp")
    zh = read("engine/i18n/ZhTable.cpp")

    # ---------------------------------------------------------------- A
    section("A 角色穿墙根因：静态碰撞体进 PhysicsWorld")
    ck("w.each<ecs::CollisionComponent>" in sp_c,
       "A1 buildSceneWorld 收集 CollisionComponent")
    ck("++out.staticColliders" in sp_c, "A2 统计静态碰撞体数")
    ck("int staticColliders = 0;" in sp_h, "A3 SceneBinding 暴露统计字段")
    ck("if (!cc.solid) return;" in sp_c, "A4 非实心碰撞体不建体")
    ck("std::find(seen.begin(), seen.end(), e.id)" in sp_c,
       "A5 与 RigidBody/Trigger 按 id 去重")
    ck("refreshColliderGeometry(scene, e)" in sp_c,
       "A6 读盘后空凸包现场重建")
    ck("rbFallback.useGravity = false;" in sp_c,
       "A7 静态体不带重力标志")
    # 自检钉住"求解器支持、接线别断"
    ck("character.wall_blocks" in ps_c and "character.wall_stop_x" in ps_c,
       "A8 物理自检含角色撞静态墙断言")

    # ---------------------------------------------------------------- B
    section("B 编辑器 Play 水平碰撞")
    ck("physics::sweepCapsule(" in app_c,
       "B1 编辑器 Play 接入 sweepCapsule")
    ck("dest.x = sw.position.x;" in app_c and "dest.y = sw.position.y;" in app_c,
       "B2 只取扫掠的水平 xy，z 仍走手写重力")
    ck("EDIT-PLAY-COLLIDE" in app_c, "B3 碰撞锚点日志存在")
    ck("static bool s_collBlockLogged" in app_c,
       "B4 日志进程内去重，避免刷屏")
    ck(re.search(r"if \(m_physics\) \{[^}]*sweepCapsule", app_c, re.S) is not None,
       "B5 扫掠以 m_physics 为查询世界")
    # 旧注释里的"有意不接碰撞"必须已改写
    ck("有意不接" not in app_c and "没有接碰撞" not in app_c,
       "B6 过时注释已改写")

    # ---------------------------------------------------------------- C
    section("C 创建即碰撞 + 复制保留")
    ck("physics::setupCapsuleCollider(*mc->mesh, cc)" in scene_c,
       "C1 createPrimitive 用胶囊拟合")
    ck("EDIT-AUTO-COLLIDER" in scene_c, "C2 自动挂载日志锚点")
    ck("!w.has<ecs::CollisionComponent>(e)" in scene_c,
       "C3 不覆盖已有 CollisionComponent")
    ck("w.get<ecs::MeshComponent>(e)" in scene_c,
       "C4 只给有网格的实体挂")
    ck("w.add<ecs::CollisionComponent>(dst, *sc)" in hier_c,
       "C5 Ctrl+D 复制保留碰撞体")

    # ---------------------------------------------------------------- D
    section("D 外部模型右键智能碰撞")
    ck("bool chooseColliderShape(" in cw_h and "bool chooseColliderShape(" in cw_c,
       "D1 chooseColliderShape 声明+定义")
    ck("ecs::ColliderShape& shape" in cw_h and "std::string* reason" in cw_h,
       "D2 选形函数带形状输出与理由")
    for token in ("thin-plate", "slender", "high-poly", "tight-hull"):
        ck(('"%s"' % token) in cw_c, "D3 选形理由：%s" % token)
    ck("> 1150" in cw_c, "D4 高模阈值 1150（ConvexHull.h 量级）")
    ck("void addSmartCollisionBody(ecs::Entity e);" in vp_h,
       "D5 ViewportPanel 声明智能入口")
    ck("addSmartCollisionBody(e)" in vp_c, "D6 右键菜单调用智能入口")
    ck('menuRect("VP-OBJ-AddSmart"' in vp_c,
       "D7 智能菜单项有 logRect 锚点")
    # 既有两项锚点必须保留（verify_collider_menu.py 依赖）
    for anchor in ("VP-OBJ-AddConvex", "VP-OBJ-AddCapsule", "VP-OBJ-Add"):
        ck(('menuRect("%s"' % anchor) in vp_c,
           "D8 保留既有锚点：%s" % anchor)
    ck("collision: smart '%s' shape=%s reason=%s" in vp_c,
       "D9 智能选形日志含形状与理由")
    ck("chooseColliderShape(*mc->mesh, shape, &why)" in vp_c,
       "D10 菜单入口真的调用选形函数")

    # ---------------------------------------------------------------- E
    section("E 本地化词条")
    for key in ("Smart Collider", "Added smart collider",
                "Auto-pick capsule or convex hull from the mesh.\\nThin / slender / high-poly meshes use a capsule; others a hull."):
        ck(('"%s"' % key) in zh, "E 词条存在：%s" % key[:40])

    print("\n==============================================================")
    print("COLLISION-FEAT-TOTAL pass=%d fail=%d" % (PASS, FAIL))
    print("结果: %s" % ("PASS" if FAIL == 0 else "FAIL"))
    print("==============================================================")
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
