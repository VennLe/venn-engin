#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""2026-11-25 四项编辑器功能的静态契约闸门（秒级、不跑 GUI、不联网）。

覆盖：
  A 框选「是否包含被遮挡物体」开关
  B Ctrl+J 合并选中物体（Join）+ 各部分保留原材质（材质槽）
  C 统一添加角色入口 + 角色面板设置人称
  D 第三人称滚轮控制相机距离

这些功能里有三处是「改错了不会崩、只会静默失效」的类型：
  · 遮挡开关忘了接 BVH 过滤 → 勾不勾都一样；
  · Join 的网格没写 MeshSource → 按 Ctrl+Z 之后物体变空；
  · 材质槽写了却没接渲染 / 没接序列化 → 合并后所有面变成同一个材质，
    或者 Ctrl+Z 之后拿旧区间去画新几何。
  · Play 捕获态读了被 g_uiMouse 掐死的 scrollDelta() → 滚轮恒 0。
GUI 回归很难稳定复现这三类问题，所以把代码契约前移成静态断言。
**不替代** verify_selection_modes / verify_multiselect / verify_player 等
交互用例，只是它们的补集。
"""

from __future__ import annotations

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PASS = 0
FAIL = 0


def read(rel: str) -> str:
    with open(os.path.join(ROOT, rel), "r", encoding="utf-8", errors="replace") as f:
        return f.read()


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


def main() -> int:
    print("=== 2026-11-25 编辑器四项功能静态契约闸门 ===")

    ctx_h = read("editor/EditorContext.h")
    ctx_c = read("editor/EditorContext.cpp")
    vp_h = read("editor/ViewportPanel.h")
    vp_c = read("editor/ViewportPanel.cpp")
    app_c = read("editor/EditorApp.cpp")
    hier_h = read("editor/SceneHierarchy.h")
    hier_c = read("editor/SceneHierarchy.cpp")
    char_c = read("editor/CharacterWindow.cpp")
    insp_c = read("editor/InspectorPanel.cpp")
    mesh_h = read("engine/assets/Mesh.h")
    comp_h = read("engine/ecs/Components.h")
    rend_h = read("engine/render/Renderer.h")
    rend_c = read("engine/render/Renderer.cpp")
    ser_c = read("engine/scene/SceneSerializer.cpp")
    in_h = read("engine/core/Input.h")
    in_c = read("engine/core/Input.cpp")
    pc_c = read("runtime/PlayerController.cpp")
    zh = read("engine/i18n/ZhTable.cpp")

    # ---------------------------------------------------------------- A
    section("A 框选：是否包含被遮挡物体")
    ck("bool m_boxIncludeOccluded = true;" in ctx_h,
       "A1 开关默认 true（保持旧行为：不看深度）")
    ck("boxIncludeOccludedRef()" in ctx_h and "setBoxIncludeOccluded" in ctx_h,
       "A2 EditorContext 暴露访问器与 setter")
    ck("SELBOX-OCCLUDE" in ctx_c, "A3 setter 打自动化日志锚点")
    ck(re.search(r'"select\.includeOccluded".*?true,\s*1\.0f', app_c, re.S) is not None,
       "A4 prefsTable 落盘项的 def 与构造默认一致")
    ck('"Include occluded objects##boxoccluded"' in vp_c,
       "A5 视口工具菜单里有勾选框")
    ck("VP-BOX-OCCLUDED" in vp_c, "A6 勾选框有 logRect 锚点")
    ck("entityVisibleFromCamera" in vp_h and "entityVisibleFromCamera" in vp_c,
       "A7 遮挡判定函数声明 + 实现齐全")
    ck("raycastFiltered" in vp_c and "LockedComponent" in vp_c,
       "A8 遮挡判定走 BVH 同步射线并跳过上锁参照物")
    ck("const scene::Bvh* bvh = nullptr;" in vp_c,
       "A9 spatialIndex() 在候选循环外只取一次（防 O(N^2)）")
    ck("occluded=%d skipped=%zu" in vp_c,
       "A10 BOX-SELECT 日志追加开关状态与剔除计数")
    ck('"BOX-SELECT n=%zu additive=%d' in vp_c,
       "A11 旧日志前缀未被破坏（既有脚本仍可解析）")
    ck("scene/Bvh.h" in vp_c, "A12 ViewportPanel.cpp 引入完整 Bvh 定义")

    # ---------------------------------------------------------------- B
    section("B Ctrl+J 合并选中物体")
    ck("ImGuiKey_J" in app_c and "joinSelection()" in app_c,
       "B1 Ctrl+J 绑定到 SceneHierarchy::joinSelection")
    ck("void joinSelection();" in hier_h, "B2 头文件声明")
    ck("HIER-JOIN" in hier_c, "B3 有自动化日志锚点")
    ck("glm::inverse(sc.worldMatrix(active))" in hier_c,
       "B4 结果继承主选中项的世界变换")
    ck("glm::transpose(glm::inverse(glm::mat3(rel)))" in hier_c,
       "B5 法线走逆转置矩阵（非均匀缩放下不歪）")
    ck("m_ctx.structuralEdit(label" in hier_c,
       "B6 整批一次撤销")
    ck("MeshPrimitiveParams{}" in hier_c and "mc->mesh = joined" in hier_c,
       "B7 合并后清掉内置图元标记并换上新网格")
    ck("Kind::Runtime" in hier_c and "setSource(ms)" in hier_c,
       "B8 合并网格写出 Runtime 来源，撤销能接回")
    ck(re.search(r"enum class Kind \{[^}]*Runtime", mesh_h) is not None,
       "B9 MeshSource 枚举有 Runtime")
    ck('j["kind"] = "runtime"' in ser_c and 'j["key"] = s.name' in ser_c,
       "B10 序列化写出 runtime 键")
    ck('kind == "runtime"' in ser_c and "am.findMesh(key)" in ser_c,
       "B11 反序列化按缓存键找回会话内网格")
    ck('"editor/join/%u/%d"' in hier_c and "i18n-keep" in hier_c,
       "B12 缓存键带 rev 且被 i18n D 组正确豁免")
    ck('"Skinned meshes cannot be joined"' in hier_c and
       '"Joining objects with children is not supported"' in hier_c,
       "B13 蒙皮 / 带子节点两类不支持场景有明确拒绝")
    ck("matDiff" in hier_c, "B14 材质差异被统计并提示")
    ck('"HIER-JOIN n=%zu verts=%zu idx=%zu matdiff=%zu key=%s' in hier_c,
       "B15 旧日志前缀逐位保留（新字段只追加在末尾）")

    # ---------------------------------------------------------------- B2
    section("B2 合并只拼几何、各部分保留原材质（材质槽）")
    ck("struct MaterialSlot {" in comp_h and
       "std::vector<MaterialSlot> slots;" in comp_h,
       "B16 MaterialComponent 有实体级材质槽表")
    ck("assets::Material* material = nullptr" in comp_h and
       "std::uint32_t firstIndex" in comp_h and
       "std::uint32_t indexCount" in comp_h,
       "B17 槽 = 材质 + 索引区间")
    ck("ecs::MaterialSlot{segMat, firstIndex, indexCount}" in hier_c,
       "B18 Join 为每个来源记录连续索引段")
    ck("if (!slots.empty() && slots.back().material == segMat" in hier_c,
       "B19 相邻同材质段合并，避免退化成 N 次 draw")
    ck("if (!segMat) segMat = activeMat;" in hier_c,
       "B20 空材质来源回退主材质（否则该段在前向被跳过）")
    ck("matc->slots = slots;" in hier_c and "fresh.slots = slots;" in hier_c,
       "B21 槽表写进结果实体（含原本无 MaterialComponent 的情况）")
    ck("slots=%zu" in hier_c, "B22 Join 日志带槽数（自动化可观测）")

    ck("std::uint32_t firstIndex = 0;" in rend_h and
       "std::uint32_t indexCount = 0;" in rend_h,
       "B23 DrawItem 带索引区间（0 = 整块，兼容所有旧项）")
    ck("uint32_t firstIndex = 0, uint32_t indexCount = 0" in rend_h,
       "B24 drawMesh 新参数有默认值，既有调用点不受影响")
    ck("bool slotsValid" in rend_c and "sl.indexCount == 0 ||" in rend_c,
       "B25 槽表越界防御：不合法就退化成整块用主材质画")
    ck("if (slotsValid) {" in rend_c and
       "route(std::move(seg), overlay);" in rend_c and
       "seg.firstIndex = sl.firstIndex;" in rend_c,
       "B26 buildDrawLists 把带槽实体展开成多条 DrawItem")
    ck("auto applyMaterial = [this](DrawItem& d)" in rend_c,
       "B27 每段的变体 / 队列 / 预通道按自己的材质重算")
    ck("vkCmdDrawIndexed(cmd, indexCount, instanceCount, firstIndex, 0," in rend_c,
       "B28 drawMesh 真按区间发绘制命令（不是只存字段）")
    ck("it.firstIndex, it.indexCount" in rend_c and
       "b.firstIndex, b.indexCount" in rend_c,
       "B29 前向逐项路径与合批路径都把区间传下去")
    ck("if (it.indexCount > 0 && it.firstIndex > 0) continue;" in rend_c and
       "if (b.indexCount > 0 && b.firstIndex > 0) continue;" in rend_c,
       "B30 深度预通道两条路径都按整块去重")
    ck("if (a.firstIndex != b.firstIndex)" in rend_c and
       "m_opaqueDraws[j + 1].firstIndex ==" in rend_c and
       "batch.firstIndex = m_opaqueDraws[i].firstIndex;" in rend_c,
       "B31 合批排序键 / 聚合键 / 批字段都带上区间")
    ck("c.firstIndex = b.firstIndex;" in rend_c and
       "c.indexCount = b.indexCount > 0" in rend_c,
       "B32 MDI 间接命令填本段的 firstIndex / indexCount")

    ck('je["materialSlots"] = std::move(arr);' in ser_c and
       'js["material"] = materialToJson(sl.material);' in ser_c,
       "B33 序列化写端：槽表挂实体 JSON、材质走既有来源描述")
    ck("sl.material = resolveMaterial(" in ser_c and
       "sl.firstIndex = js.value(\"firstIndex\", 0u);" in ser_c,
       "B34 序列化读端：逐段重建材质与区间")
    ck("matc->slots.clear();" in ser_c,
       "B35 撤销回合并前状态时清掉旧槽表（否则越界 / 丢面）")
    ck('"primitive", "materialSlots",' in ser_c,
       "B36 kEntityKeys 登记新键，避免 SCENE-LOST WARN")

    # ---------------------------------------------------------------- C
    section("C 统一添加角色入口 + 角色面板设置人称")
    ck('ImGui::MenuItem(TR("Player"))' in vp_c,
       "C1 Add ▸ Player 只有一个统一入口")
    ck('ImGui::MenuItem(TR("First-Person Player"))' not in vp_c and
       'ImGui::MenuItem(TR("Third-Person Player"))' not in vp_c,
       "C2 菜单里不再有按人称区分的两项")
    ck('menuRect("VP-ADD-FirstPerson"' in vp_c and
       'menuRect("VP-ADD-ThirdPerson"' in vp_c,
       "C3 旧自动化锚点保留（指向同一行）")
    ck("MYVK_EDITOR_PLAYER_MODE" in vp_c,
       "C4 自动化注入钩子：回归用例仍能分别验证两种人称")
    ck('"MYVK_EDITOR_PLAYER_MODE": mode' in read("tools/verify_player.py"),
       "C5 verify_player.py 已按新交互传入注入钩子")
    ck('"Player view##character"' in char_c and "CHAR-VIEW-MODE" in char_c,
       "C6 角色面板里有 Player view 下拉与锚点")
    ck("m_ctx.structuralEdit(\"Character View Mode\"" in char_c,
       "C7 角色面板的切换走一条撤销记录")
    ck("GameStartComponent" in char_c,
       "C8 写的是主场景的 GameStartComponent（不是预览场景）")
    ck('"Player view##gamestart"' in insp_c,
       "C9 Inspector 的 Player Start 段保留为兼容入口")
    ck('"Sets one spawn point. Choose first or third person in the Character panel."' in zh,
       "C10 新菜单提示有中文译文")

    # ---------------------------------------------------------------- D
    section("D 第三人称滚轮控制相机距离")
    ck("scrollDeltaRaw()" in in_h and "scrollDeltaRaw()" in in_c,
       "D1 Input 增加不受 g_uiMouse 门控的原始滚轮读取")
    ck("return g_scrollDelta;   // 不查 g_uiMouse" in in_c,
       "D2 raw 版确实绕开门控")
    ck("pc->mode == ecs::PlayerMode::ThirdPerson" in app_c and
       "core::Input::scrollDeltaRaw()" in app_c,
       "D3 编辑器 Play 链只在第三人称读 raw 滚轮")
    ck("kMinArm = 0.60f" in app_c and "pc->camDistance = glm::clamp" in app_c,
       "D4 编辑器 Play 遵守 SpringArm 的 0.60 m 下限")
    ck("PLAYER-WHEEL" in app_c and "PLAYER-WHEEL" in pc_c,
       "D5 两条 tick 链都有自动化日志锚点")
    ck("core/Input.h" in pc_c and "core::Input::scrollDeltaRaw()" in pc_c,
       "D6 Game.exe 运行时链也接上了")
    ck("m_distance = std::clamp" in pc_c and
       "m_minDistance, kMaxArm" in pc_c,
       "D7 运行时遵守 CameraComponent::minDistance")
    ck(pc_c.find("if (!firstPerson) {") <
       pc_c.find("core::Input::scrollDeltaRaw()") <
       pc_c.find("scene::resolveSpringArm"),
       "D8 滚轮只在第三人称分支、且在弹簧臂求解之前生效")

    # ---------------------------------------------------------------- i18n
    section("E 本地化词条")
    for key in ("Include occluded objects",
                "When off, objects hidden behind others are not selected by the box.",
                "Select at least two mesh objects to join",
                "Skinned meshes cannot be joined",
                "Joined objects: each part keeps its own material"):
        ck(('"%s"' % key) in zh, "E 词条存在：%s" % key)

    print("\n==============================================================")
    print("EDITOR-FEAT-TOTAL pass=%d fail=%d" % (PASS, FAIL))
    print("结果: %s" % ("PASS" if FAIL == 0 else "FAIL"))
    print("==============================================================")
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
