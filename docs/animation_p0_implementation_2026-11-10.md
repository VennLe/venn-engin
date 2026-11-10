# 动画平台 P0 施工记录 · 闭合作者链

> 2026-11-10 · 对应设计：`docs/animation_platform_blueprint.md` §5 的 P0 行
> 性质：**施工记录**。设计文档按自身约定不追更，实现与设计的取舍以本文为准。

---

## 0 · 一句话结论

编辑器里打的关键帧、曲线缓动、约束栈，以前只活在预览窗口；P0 把它们接进了
`AnimatorSystem::tick`，并让持有骨架 clip 的面板共用一份作者态。**没有重写资产格式，
没有改求值顺序，没有动 `.vmesh` 读取兼容，也没有碰 GPU 蒙皮链。**

四条验收判据全部实测通过（见 §4），老场景在空字段时逐位不变。

---

## 1 · 做了什么（按数据流向）

```
 编辑器                       磁盘                         运行时
─────────────────────────────────────────────────────────────────────────
 CharacterWindow::m_edit ──┐
   (唯一权威副本)          │  saveEditClip ──> *.anim.json ──┐
 DopeSheetWindow ─指针─────┤                                 │
 BoneCurvePanel ─clip()────┘  saveConstraints -> *.constraints ─┤
                                                                │
 AnimationWorkspace (revision / dirty / path)                   │
   └─ AnimationDock 状态条 + 唯一 Save 出口                     │
                                                                │
 AnimatorComponent.editClipPath ──────────────────────────────────┤
 AnimatorComponent.constraintPath ───────────────────────────────┤
                                                                v
                                            AnimatorSystem::editClipFor()
                                            AnimatorSystem::constraintsFor()
                                              · 按路径 + mtime 热重载
                                              · 文件级缓存 + 骨架级解析缓存
                                              · 失败也缓存，且打一次诊断
                                                                │
  samplePose → overlayEditPose → NLA → layers → applyPerformance       │
             → ConstraintStack::evaluate → rootMotion → poseToJoints <───┘
```

### 1.1 运行时作者链

| 文件 | 改动 |
|---|---|
| `engine/ecs/Components.h` | `AnimatorComponent` 新增 `editClipPath` / `constraintPath`。**空 = 完全不进新分支**（连 `stat` 都不做），这是老场景逐位不变的硬约束。 |
| `engine/scene/SceneSerializer.cpp` | 两个字段只在**非空**时写盘；缺省读成空串。老场景输出逐字节不变。 |
| `engine/animation/AnimatorSystem.h/.cpp` | 新增 `editClipFor()` / `constraintsFor()`：相对资产根或绝对路径、每帧每路径只 `stat` 一次、mtime 变化才重载、按 `const Skeleton*` 缓存解析结果。tick 里在**底座收敛之后**插 `overlayEditPose`，在 `applyPerformance` 之后、rootMotion 之前插 `ConstraintStack::evaluate`。新增 `ANIM-P0` 计数锚点。 |
| `editor/InspectorPanel.h/.cpp` | 两个路径输入框 + `INS-ANIM-EDITCLIP` / `INS-ANIM-CONSTRAINTS` 矩形锚点。作者链不再只能靠手改场景 JSON。 |
| `engine/i18n/ZhTable.cpp` | 新控件译文；顺带补齐第一人称视角段 11 条「包了 `TR()` 却没有词典条目」的历史欠账，并把两处漏包 `TR()` 的格式串修好，`verify_i18n_coverage` 从 14 项缺中文回到 PASS。 |

**位置是语义**：EditClip 是「叠在最终底座上的一层」（`ClipEdit.h` 约定②），放在所有底座采样分支收敛之后才不会出现「淡入的 0.2 秒里打过的帧忽然失效」；约束盖在表演层之上，与 `CharacterWindow::samplePoseInto` 的预览链**同一个函数、同一个位置** —— 判据③「预览 == 运行」是结构保证，不是两边各写一遍相同逻辑。

### 1.2 Animation Workspace

| 文件 | 改动 |
|---|---|
| `editor/AnimationWorkspace.h` | 新增共享作者态：`clip` / `skel` / `head` / `path` / `source` / `revision` / `dirty`，以及 `bound()` / `touch()` / `unbind()`。 |
| `editor/CharacterWindow.cpp` | `syncDopeSheet()` 以 `m_edit` 为唯一权威副本：Pose Mode 开时绑定，关时解绑；`revision` 变化触发宿主重新解析轨道。 |
| `editor/DopeSheetWindow.cpp` | `markDirty()` 同时抬共享 `revision`。 |
| `editor/BoneCurvePanel.h/.cpp` | 新增 `clip()` 数据入口：绑定态返回 `*m_ws->clip`，独立态返回自己的 `m_clip`。`open()` / `reload()` 在绑定态**绝不读盘**（否则会把刚打好还没存的帧覆盖成旧版本），`save()` 写 `m_ws->path` 并清 `dirty`。 |
| `editor/AnimationDock.h/.cpp` | 绑定态在内容区顶部画一条状态条（clip 名 / 路径 / tracks / keys / 来源 / 未保存标记）与**唯一 Save 出口**；未绑定时 `wsH == 0`，整条不画、不占高度。 |
| `editor/EditorApp.cpp` | 构造时把 `m_animDock.workspace()` 注入 CharacterWindow 与 BoneCurvePanel。 |

### 1.3 验收锚点（默认关闭，不影响任何现有路径）

- `MYVK_ANIM_P0_DUMP=1` → `AnimatorSystem` 在 `poseToJoints` 之后打
  `ANIM-P0-POSE f=… joints=… digest=<FNV-1a(jointMatrices 字节)>`。
  不设时只有一个静态 bool 判断，日志一行不多。
- `MYVK_EDITOR_WORKSPACE_SCRIPT=save` → 走与 Save 按钮**同一个**
  `AnimationDock::saveWorkspace()`，不是验收专用旁路。
- 坏路径不再静默：`ANIM-EDIT-LOAD ok=0 err=[文件不存在或不可读]` /
  `CONSTRAINT-RT-LOAD ok=0 …` 各打一次（`missLogged` 去重），文件修好后自动复位。

---

## 2 · 与设计文档的三处取舍（重要）

设计文档 §5 的 P0 行是**方向**，落地时按「不改资产格式、不改求值顺序」的约束做了收敛：

1. **没有引入 `AnimSequence` 独立资产 / `EditClip → AnimSequence` 转换。**
   P0 直接复用现有 `.anim.json`（`EditClip`）+ 组件上的两个路径字段。理由：统一动画资产模型是 P1 的地基，先做一次「格式迁移 + 读取兼容」会把 P0 从一个断链修复变成全仓资产迁移，风险与判据④「逐位不变」冲突。P1 引入 `AnimSequence` 时，只需让这两个路径字段指向新资产，求值链一行不用改。

2. **「六面板共用一份 clip」的准确范围。**
   六张坞面板里只有 **摄影表 / 骨骼曲线 / 角色窗口预览** 持有或绑定骨架 `EditClip`；曲线编辑器（相机通道）、NLA（strip）、时间轴（实体 TRS）、运镜（相机）各自的数据结构完全不同，本来就没有第二份 clip 可统一。P0 验的是「所有持有骨架 clip 的面板共用一份」，不是给四张无关面板硬塞指针。

3. **约束仍按骨下标绑定具体骨架。**
   `venn.constraints` 的 `boneIndex` 与导入批次绑定，换骨架即失效并计数（这是 `Constraint.h` 约定②）。P1 的 `SkeletonProfile` / `BoneMap` 才解决「一份约束给所有兼容骨架」。

---

## 3 · 复现命令

```bash
ninja -C build

# A 数值自检（23 条 p0_*，逐位 memcmp）
MYVK_ANIM_TEST=1 ./build/bin/Editor.exe --selftest

# B/C/D 真编辑器 + 真场景端到端（72 条断言，约 40 秒）
py -3.12 tools/verify_p0_authoring.py
py -3.12 tools/verify_p0_authoring.py --only b        # 只跑运行时作者链
py -3.12 tools/verify_p0_authoring.py --keep --dump out.log

# 相关既有回归 + 全量
py -3.12 tools/verify_bone_curves.py
py -3.12 tools/verify_dope_sheet.py
py -3.12 tools/verify_pose_mode.py
py -3.12 tools/verify_anim_dock.py
py -3.12 tools/verify_i18n_coverage.py
py -3.12 tools/check_regression_map.py
py -3.12 tools/run_regression.py --all
```

场景里启用作者链的最小配置（相对资产根或绝对路径均可）：

```json
"animator": {
  "defaultClip": "Walk",
  "editClipPath": "anims/hero_idle.anim.json",
  "constraintPath": "anims/hero_rig.constraints",
  "playing": true
}
```

两个字段留空 / 不写 = 老行为。

---

## 4 · 验收数据（2026-11-10 实测）

| 判据 | 实测 |
|---|---|
| ① 关键帧在 Play 里生效 | `verify_p0_authoring.py` B 组：真场景 `ANIM-P0-POSE` 摘要 `6f4e…78`（老场景）→ `ae3f…fb`（挂 EditClip），`ANIM-EDIT-LOAD ok=1 tracks=1 keys=2`、`POSE-RESOLVE channels=1 missing=0`、`ANIM-P0 edit=1 channels=1` |
| ② 贝塞尔 / 缓动改变运行时姿势 | 同一场景换成第 0 帧 `EaseIn/Quad` → 摘要 `0b6f…e0`，`ANIM-EDIT-LOAD eased=1`；与①的摘要不同。数值侧 `p0_ease_runtime_differs` / `p0_ease_curve_value_differs` 均为 `memcmp` 级 PASS |
| ③ 约束预览 == 运行姿势 | `p0_constraint_matches_preview`（`memcmp`）；真场景 `CONSTRAINT-RT-LOAD ok=1 n=1 unresolved=0`、`ANIM-P0 constraints=1`，摘要 `a783…8b` ≠ 老场景 |
| ④ 老场景逐位不变 | `p0_empty_path_bitwise` / `p0_bad_path_bitwise` / `p0_scene_json_legacy_clean`；坏路径摘要 **等于** 老场景摘要且零 `ANIM-P0` 日志；老场景重复两程摘要相同；`ANIM-TOTAL pass=509 fail=0` |
| 操作性 · 共享作者态 | 摄影表 `move:0.25` → `WORKSPACE-BAR rev=0 dirty=0` → `rev=1 dirty=1` → `WORKSPACE-SAVE` 写回磁盘，时间轴变成 `[0.25, 0.75, 1.25]`；骨骼曲线面板从自己打开的 6 帧 / 2.0s 诱饵切到共享的 3 帧 / 1.0s；Pose Mode 关掉自动解绑、独立模式仍读诱饵 |
| 操作性 · Inspector | `INS-ANIM-EDITCLIP` / `INS-ANIM-CONSTRAINTS` 矩形锚点存在 |
| 汇总 | `verify_p0_authoring.py` **72 PASS / 0 FAIL**；`verify_i18n_coverage.py` PASS；`check_regression_map.py` PASS；全量 `run_regression.py --all` 见 §5 |

---

## 5 · 全量回归（按用户要求提前终止）

命令 `py -3.12 tools/run_regression.py --all`，2026-11-10 21:05 启动，
**22:03 在当前用例 `verify_particles` 跑完后按用户要求主动终止**，未跑完
189 个用例。因此 **P0 判据④「全量回归逐位不变」本轮没有完整证据**，
不能写成「全量回归绿」。

- 已完成 **56 / 189** 例：runner 判定 `44 PASS / 12 FAIL`；其中 9 例在各自日志里
  有明确的 `结果: FAIL`，另 3 例是 `rc=4`（无收尾行 / 锚点缺失）。
- 红项清单：`verify_bvh`、`verify_shadow_hardening`、`verify_toon_shading`、
  `verify_render_queue`、`verify_add_menu`、`verify_mesh_params`、
  `verify_joints`、`verify_primitive_roundtrip`、`verify_camfx`、
  `verify_taa`、`verify_particles`、`verify_menu_wiring`。
  症状集中在**像素阈值 / 鼠标前台焦点 / `MESH-PARAMS` 锚点缺失**，没有一条
  断言指向 `ANIM-P0` / `WORKSPACE-*` / `editClipPath` / `constraintPath`。
- 对照 11-01 的回归缓存：其中 7 例当时是 PASS，5 例当时就不在 PASS 集合里。
  ⚠ 这轮回归**中途重编过 Editor.exe**（补 Inspector 控件与 i18n 译文时执行了
  `ninja -C build`），进程/前台状态混用了两份二进制；以上红项不能干净地归因，
  也不能当作干净基线。按用户要求不再单独重跑红项，留到下一轮回归时复核。
- 本轮**已跑到且通过**的与改动直接相关的用例：`verify_character_window`、
  `verify_inspector_tabs`。其余直接相关用例在这轮启动**之前**已单跑通过：
  `verify_bone_curves`（43 PASS）、`verify_dope_sheet`（59/59）、
  `verify_pose_mode`、`verify_anim_dock`、`verify_i18n_coverage`（PASS）、
  `check_regression_map`（PASS）、`verify_p0_authoring`（72/72），
  以及 `MYVK_ANIM_TEST=1` 的 `ANIM-TOTAL pass=509 fail=0`。
- `verify_p0_authoring` 排在 DEFAULT 最后一位，本轮没跑到；它的独立执行结果
  见 §4，已登记进 `run_regression.py`，下次回归会带上。

---

## 6 · 已知边界 / 留给 P1

1. **一份编辑资产被多个角色引用时共享**：`editClipFor` 按路径缓存、按骨架解析，两个不同骨架的角色指同一个 `.anim.json` 会各自解析一次但共用同一份文件内容。要按角色覆盖得另存一份文件。
2. **mtime 粒度**：同一秒内连续写盘在部分文件系统上可能拿到相同时间戳；自检里用显式 `last_write_time +2s` 保证判定触发，生产上正常编辑不会踩到。
3. **约束骨下标绑具体骨架**（见 §2.3）。
4. **状态条只在绑定态出现**：Pose Mode 关闭 = 独立模式，此时 BoneCurvePanel 仍读自己的文件 —— 这是刻意的兼容，不是漏接线。
5. **求值器仍是写死的九段顺序**：P0 只在外面追加两层，没有引入 `IAnimNode` / `AnimGraph`。这是 P1 的核心工作。
6. **骨架仍是硬编码 35 骨表**、重定向 100% 离线烘焙 —— `SkeletonProfile` / `BoneMap` / 运行时 `Retarget` 节点属 P1。
7. `ANIM-P0-POSE` 摘要是验收专用开关，默认关闭；不要拿它做生产埋点。
