# 角色穿墙修复与碰撞自动化交付说明（2026-12-04）

对应任务：`#594` 让 `CollisionComponent` 静态体进入 `PhysicsWorld`、
`#595` Editor Play 水平移动接扫掠、`#596` 引擎内创建物体自动挂碰撞、
`#597` 外部模型右键「智能添加碰撞」、`#598` 构建 / 验证 / 文档收口。

本文只描述这四项碰撞功能，不涉及此前材质编辑器 P4、编辑器三交互、
Ctrl+J 多材质槽改造（分别见 `docs/material_editor_p4_2026-11-25.md`、
`docs/editor_feat_2026_11_25.md`）。

---

## 1. 问题：为什么角色会穿过场景物体

原始现象：Game.exe 里角色按 WASD 走，遇到编辑器里摆的墙 / 桌子 /
静态道具会直接穿过去；Editor 里点 Play 更是完全不挡。

调研后确认是**两条断链**，不是扫掠算法本身的 bug：

| 断链 | 现象 | 根因 |
| --- | --- | --- |
| 运行态（Game.exe） | `physics::stepCharacter()` 有被 `runtime/PlayerController.cpp` 调用，但角色对场景物体免疫 | `stepCharacter` / `sweepCapsule` 只查 `PhysicsWorld::bodies()`；编辑器「Add Collision Body」只挂 `CollisionComponent`（没有 `RigidBodyComponent`），这些静态碰撞体从未进过物理世界 |
| 编辑器态（Editor Play） | Play 时角色仍能穿墙 | `editor/EditorApp.cpp::runPlayers()` 直接改 `TransformComponent::position`，整条水平位移链压根没接扫掠 |

因此修复分两条独立通路：运行态把 `CollisionComponent` 纳入
`buildSceneWorld()`；编辑器态只把**水平位移**接上 `sweepCapsule()`，
竖直方向仍走原有手写重力 / 贴地 / 跳跃，避免手感回归。

---

## 2. 功能一：静态碰撞体进入物理世界（`#594`）

### 2.1 落点

`engine/physics/ScenePhysics.h`：`SceneBinding` 新增计数 `int staticColliders = 0;`。

`engine/physics/ScenePhysics.cpp::buildSceneWorld()` 在原有
`RigidBodyComponent` / `TriggerComponent` 收集之后追加：

```cpp
w.each<ecs::CollisionComponent>([&](ecs::Entity e, ecs::CollisionComponent& cc) {
    if (!cc.solid) return;
    if (std::find(seen.begin(), seen.end(), e.id) != seen.end()) return;
    if (cc.shape == ecs::ColliderShape::ConvexHull && cc.hullPoints.empty())
        refreshColliderGeometry(scene, e);
    ents.push_back(e);
    seen.push_back(e.id);
    ++out.staticColliders;
});
```

三个刻意的设计决定：

1. **`solid=false` 不建体**——语义是「只报事件不挡路」的 trigger，
   建了就改变游戏逻辑。
2. **按实体 id 去重**——一个实体可以同时挂 `RigidBodyComponent`、
   `TriggerComponent`、`CollisionComponent`，只应建一个物理体。
3. **现场重建凸包顶点**——`hullPoints` 是派生数据，读盘后可能为空；
   不重建的话形状推断会掉到 mesh AABB 兜底，盒状物没问题、异形物会偏。

后面的形状推断段（② 段）本来就认 `CollisionComponent` 的 hull / capsule，
所以没有另写一套建体逻辑，只是把这些实体补进 `ents`。`rbFallback`
强制 `bodyType = Static`、`useGravity = false`。

### 2.2 钉住回归

`engine/physics/PhysicsSelfTest.cpp` 新增一组「角色撞静态墙」断言：

```cpp
reportBool("character.wall_blocks", st.position.x <= -0.55f);
report("character.wall_stop_x", st.position.x, -0.60f, 0.30);
report("character.wall_slide_y", st.position.y, 0.0, 0.05);
```

第一次跑出来角色**没有被挡住**（`x=3.85`）——原因是自检世界没有地面，
角色 `onGround=false` 持续下落，扫掠的竖直分量把水平判定冲掉了。
补 `makeGround()` 并置 `st.onGround = true`，从 `z=0.9` 贴地出发后：

```text
character.wall_stop_x actual=-0.600001
PHYS-TOTAL pass=32 fail=0
```

`tools/verify_physics.py` 的 `REQUIRED` 同步登记三条新断言，最终
`结果: PASS (32 条断言 / 32 组用例)`；两次运行逐字符相同。

---

## 3. 功能二：Editor Play 水平位移接扫掠（`#595`）

`editor/EditorApp.cpp::runPlayers()` 在算完 `wishDelta` 之后、写回
`tc->position` 之前插入：

```cpp
float rad = 0.35f, hh = 0.55f;
if (const auto* cc = w.get<ecs::CharacterControllerComponent>(e)) {
    rad = cc->radius;
    hh = cc->halfHeight;
}
glm::vec3 dest = tc->position + wishDelta;
if (m_physics) {
    const physics::CapsuleSweep sw = physics::sweepCapsule(
        *m_physics, rad, hh, tc->position, wishDelta);
    dest.x = sw.position.x;
    dest.y = sw.position.y;
    if (sw.hit && !s_collBlockLogged) {
        s_collBlockLogged = true;   // 进程内只打一次，避免刷屏
        VK_LOG_INFO("EDIT-PLAY-COLLIDE blocked at (%.2f,%.2f) dist=%.2f", ...);
    }
}
tc->position = dest;
```

**只取 `xy`**：`z` 仍由下面那套手写重力 / 贴地负责，避免两套竖直逻辑
打架，也保住既有的跳跃抛物线手感。玩家代理体本身没进物理世界，
`ignore` 用 `kInvalidBody`。原来的「有意不接碰撞」注释已改写为实际行为。

---

## 4. 功能三：引擎内创建物体自动初始化碰撞（`#596`）

### 4.1 单一汇聚点

`editor/EditorScene.cpp::createPrimitive()` 是所有编辑器图元创建入口的
汇聚点（视口 Shift+A / 工具栏 GameObject / 层级树 Create 都走这里），
因此在 `switch` 之后统一挂载，不必改三个 UI 入口：

```cpp
if (const auto* mc = w.get<ecs::MeshComponent>(e)) {
    if (mc->mesh && !w.has<ecs::CollisionComponent>(e)) {
        ecs::CollisionComponent cc;
        if (physics::setupCapsuleCollider(*mc->mesh, cc)) {
            w.add<ecs::CollisionComponent>(e, cc);
            VK_LOG_INFO("EDIT-AUTO-COLLIDER name=%s shape=capsule "
                        "radius=%.3f halfHeight=%.3f", ...);
        } else {
            VK_LOG_WARN("EDIT-AUTO-COLLIDER name=%s failed (empty mesh)", ...);
        }
    }
}
```

用 **Capsule 而非 ConvexHull** 的理由：内置图元都是简单几何，胶囊
O(N) 扫一遍 AABB 即可，QuickHull 对 1225 顶点的球要几十万次距离计算，
创建时会明显卡顿；且胶囊是 `CollisionComponent` 的出厂形状，用户可随时
在 Inspector 改成 ConvexHull。只给有网格的图元挂——灯光 / Empty 没有
几何，挂了只会得到「看不见的胶囊」。

### 4.2 复制保留

`editor/SceneHierarchy.cpp::duplicateEntity()` 新增：

```cpp
// 2026-12-04：碰撞体是"内容"组件，复制必须带上
if (const auto* sc = w.get<ecs::CollisionComponent>(src))
    w.add<ecs::CollisionComponent>(dst, *sc);
```

否则 `Ctrl+D` 复制出来的物体「看起来一样、撞起来不一样」，属于典型
隐性坑。

---

## 5. 功能四：外部模型右键「智能添加碰撞」（`#597`）

### 5.1 选形判据

`engine/physics/CollisionWorld.h/.cpp` 新增单一事实源：

```cpp
bool chooseColliderShape(const assets::Mesh& mesh,
                         ecs::ColliderShape& shape,
                         std::string* reason = nullptr);
```

按几何特征自动挑形状，`reason` 直接进日志供用户核对：

| 顺序 | 判据 | 结果 | `reason` |
| --- | --- | --- | --- |
| ① | AABB 任一维厚度 < 2cm | Capsule | `thin-plate` |
| ② | 胶囊拟合 `halfHeight >= 2 × radius`（角色 / 柱子 / 长条） | Capsule | `slender` |
| ③ | 顶点数 > 1150（如 UV 球 1225 点） | Capsule | `high-poly` |
| ④ | 其余不规则静态道具 | ConvexHull | `tight-hull` |
| — | 空网格 | 失败 | `empty-mesh` |

前三条都是「QuickHull 不划算或会退化」的情形；其余用凸包最紧。

### 5.2 右键菜单

`editor/ViewportPanel.h/.cpp`：新增 `addSmartCollisionBody(ecs::Entity)`，
在原有 Convex Hull / Capsule 子菜单之外加一项：

```cpp
const bool cs = ImGui::MenuItem(TR("Smart Collider"));
menuRect("VP-OBJ-AddSmart", ImGui::GetItemRectMin(),
         ImGui::GetItemRectMax());
if (cs) addSmartCollisionBody(e);
```

实现把选形和建模分开：`chooseColliderShape()` 只决定形状，
`setupHullCollider()` / `setupCapsuleCollider()` 负责建体，整体包在
`m_ctx.structuralEdit("Add Smart Collider", ...)` 里，一次撤销可回退：

```cpp
VK_LOG_INFO("collision: smart '%s' shape=%s reason=%s verts=%zu", ...);
```

没有网格的实体给 `TR("No mesh to build a collider from")` 提示；
建体失败给 `TR("Collider build failed (empty mesh?)")`。

### 5.3 i18n 纪律

`engine/i18n/ZhTable.cpp` 新增三条词条：

```cpp
{"Smart Collider", "自动碰撞体"},
{"Added smart collider", "已添加自动碰撞体"},
{"Auto-pick capsule or convex hull from the mesh.\nThin / slender / high-poly meshes use a capsule; others a hull.",
 "根据模型自动选择胶囊或凸包。\n细片 / 细长 / 高模用胶囊，其余用凸包。"},
```

两个坑（都已修）：

- **tooltip 的 `\n` 必须在同一个 C++ 字符串字面量里**：拆成两个相邻
  字面量后 `verify_i18n_coverage.py` 按行解析词典 key，会把译文判空。
- **`check_font_coverage.py` 会扫描词典里所有非 ASCII 字符，包括注释**：
  初版译文用了「智能 / 薄片」，缺字 `智` / `薄`，改成「自动 / 细片」。

---

## 6. 验证矩阵（2026-12-04）

### 6.1 构建

```text
cmake --build build -j 4
BUILD_EXIT=0
[9/15] Copying shaders to binary dir
[13/15] Linking CXX executable bin\Game.exe
[14/15] Linking CXX executable bin\Editor.exe
```

全目标构建含最后一次 tooltip 字符串调整，`Launcher.exe` / `Game.exe` /
`Editor.exe` 三个可执行全部重链成功。

### 6.2 CTest

```text
100% tests passed out of 8
Total Test time (real) = 1.10 sec
```

### 6.3 静态闸门（10/10）

| 闸门 | 结果 |
| --- | --- |
| `verify_collision_feat_2026_12_04.py` | `COLLISION-FEAT-TOTAL pass=37 fail=0` |
| `verify_physics.py` | `PASS (32 条断言 / 32 组用例)` |
| `verify_i18n_coverage.py` | `PASS` |
| `check_font_coverage.py` | `FONTCOV-TOTAL pass=15 fail=0` |
| `check_regression_map.py` | `PASS` |
| `check_component_schema.py` | `通过 29 项，失败 0 项` |
| `verify_editor_feat_2026_11_25.py` | `EDITOR-FEAT-TOTAL pass=71 fail=0` |
| `verify_material_graph_p0.py` | `MGRAPHP0-TOTAL pass=30 fail=0` |
| `verify_material_graph_p1.py` | `MGRAPHP1-TOTAL pass=57 fail=0` |
| `verify_material_graph_p2.py` | `MGRAPHP2-TOTAL pass=63 fail=0` |

新增静态契约 `tools/verify_collision_feat_2026_12_04.py` 共 37 条断言，
分 A–E 五组：A `buildSceneWorld` 收 `CollisionComponent`；B Editor Play
接 `sweepCapsule`；C 创建即碰撞 + 复制保留；D 智能菜单与选形函数；
E i18n 词条。已登记进 `tools/run_regression.py` 的 `TRIGGERS`，
并同步 `tools/check_regression_map.py` 的 fixture `want` 集合。
**没有加入 `DEFAULT`**——避免触发 `check_component_schema.py` 的 197 例
连锁。

### 6.4 碰撞相关定点回归

| 用例 | 结果 |
| --- | --- |
| `verify_collider_menu` | `PASS` |
| `verify_collider_gizmo` | `PASS` |
| `verify_collision_play` | `PASS` |
| `verify_player` | `PASS` |
| `verify_selection_modes` | `PASS` |
| `verify_first_person_house_start` | `PASS` |

这三个直接覆盖本次功能的用例——右键碰撞菜单、碰撞手柄、运行态碰撞——
全绿，说明功能本身没被破坏。

### 6.5 四个既存红（非本轮引入）

批量回归里另有以下四条没过，逐条复核后确认与本次改动无关：

| 用例 | 失败形态 | 判定依据 |
| --- | --- | --- |
| `verify_collider_show` | `INS-COLLIDER-EDIT` / `INS-COLLIDER-SHOW` 锚点 `None` | 截图显示 Inspector 的 Collision 段在面板可视区下方（Material 段在 y≈736，面板底 y≈785，Collision 标题在 y≈822），脚本 `wait_rect()` 后直接点锚点中心，点击落在面板外。与 P-13 §9.4 的 P-19 同源。`editor/InspectorPanel.cpp` 本轮工作树**完全未改** |
| `verify_add_menu` | `断言 3 diff=0.20`（重跑时变成 `Shift+A 未触发`） | P-13 §5 已列为既有红：断言 3 的画面差异下限过敏，且 Shift+A 命中受前台焦点影响；重跑失败项会漂移（`cube log=False` / `sunlight log missing`），符合输入时序抖动特征 |
| `verify_mesh_params` | `MESH-PARAMS 没有日志`、`Size 控件矩形 现有: []` | P-13 明确判定「既有红，非本轮引入」，根因 `INS-MESH-HEADER=(1326,822)-(1554,856)` 在面板可视区外 |
| `verify_multiselect` | 首轮 C4 `BOX-SELECT n=4`，单跑变成 D1/D3/D8 等 9 项 | 失败集合在两次运行间整体迁移；D/E 组抢前台焦点是已知坑点，历史归档 `20261125-134434` 也红在 D8。本轮框选遮挡开关只**追加**日志字段 `occluded` / `skipped`，没改 `n=` / `additive=` / `rect=` 前缀语义 |

统一处理口径：**不放宽判据、不改锚点布局、不在本轮顺手修**。
这四条属 P-13「UI 自动化命中 / 锚点（R1 家族）」独立后续项，
与碰撞功能分账，避免把验证脚本的修正混进功能交付。

---

## 7. 使用方式速查

1. **引擎内新建图元**（Shift+A / GameObject / 层级树 Create）：
   自动带一个贴合几何的胶囊碰撞体，日志 `EDIT-AUTO-COLLIDER`。
   Inspector ▸ Collision 可改形状、摆位、`Solid`、线框显隐。
2. **外部导入模型**：层级树选中 → 右键 ▸ **Smart Collider**（自动碰撞体），
   日志 `collision: smart ... shape=... reason=...`。也可走原有的
   Convex Hull / Capsule 手动入口。
3. **复制**：`Ctrl+D` 会把碰撞体一起复制。
4. **运行**：Game.exe 与 Editor Play 都会被静态碰撞体挡住；
   Editor Play 撞墙时日志 `EDIT-PLAY-COLLIDE blocked at ...`（进程内只打一次）。
5. **不挡路但报事件**：把 `Solid` 关掉，`buildSceneWorld()` 不会为它建体。

---

## 8. 边界与已知限制

- `chooseColliderShape()` 只看网格 AABB / 顶点数，不做凸性分析；
  「凸包最紧」是启发式，不是最优拟合。异形物建议手动改形状后微调摆位。
- 自动碰撞体在**创建时**按当时几何算一次；后续在 Inspector 里改
  `size` / `segments` / `rings` 重建几何时，碰撞体不会自动重拟合，
  需要右键重新添加或在 Inspector 切一次形状。
- Editor Play 只做了水平扫掠；竖直方向（重力 / 跳跃 / 贴地）仍是手写逻辑，
  因此「跳到物体顶上站住」依赖既有的贴地逻辑，不是物理引擎的落地解算。
- `solid=false` 的碰撞体不进物理世界，不能靠它挡角色；需要挡路请保持勾选。
