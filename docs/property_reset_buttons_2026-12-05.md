# Inspector 属性重置按钮交付说明（2026-12-05）

对应任务：`#599` 勘察落点、`#600` 实现、`#601` 验证脚本、`#602` 构建与交付。

用户原文：「场景中的物体在修改属性参数的时候，后边都要加一个重置功能的小
按钮，方便复原到初始的状态」。

落地口径（实施前已与用户确认）：

| 决策 | 选定 | 理由 |
| --- | --- | --- |
| 「初始状态」 | **出厂默认值**（组件构造默认） | 与分区标题右键菜单的 Reset to Default 同一语义；跨场景通用。另一选项「选中时快照」会随每次选中换基准，已否决 |
| 覆盖范围 | **核心物体属性**：Transform / Visibility / Mesh 生成参数 / Light / Collision | 默认值明确、日常最常改；全量数百控件分批推进 |

---

## 1. 统一 helper

落点：`editor/InspectorPanel.cpp` 匿名命名空间，紧挨既有 `removeButton()`。

```cpp
template <typename T>
bool resetFieldButton(EditorContext& ctx, const char* tag, const char* label,
                      T* target, const T& def, bool enable = true,
                      bool newLine = false);
```

关键约定：

- **真赋值 + 真撤销**：`RawBytesEditCommand` 与 `fieldEdit/discreteEdit`
  同一条撤销链。当前值已是默认时不入栈、不标脏，不污染历史。
- **`newLine` 布局开关**：Transform 的 `DragFloat3` 三列 + 标签 + "Reset"
  塞不进约 250px 的面板可用宽。同行时数值被压成 `3.0(`；改为另起一行
  右对齐后，数值恢复 `3.000 0.000 0.000`，按钮完整显示。
- **`std::string` 单独通路**：`resetStringButton()` 走 `structuralEdit`
  的场景快照。按字节回滚带 SSO 的 `std::string` 是 UB，灯光的 IES /
  Light Function 两项必须走这条。
- **锚点日志**：`INS-RESET <tag>` 供自动化点击；`INS-RESET-APPLIED <tag>
  before=X after=Y` 供断言「真的写了值」。截图看不出按钮是否生效——早先
  Transform 的 R 按钮就是只压命令不赋值。

显示文案统一 `TRL("Reset##ins-reset-<tag>")`：可见文字走词典
`"Reset" → "重置"`，`##` 后缀只做 ImGui 唯一 ID，避免同名 Intensity
在 Point / Spot 下撞 ID。

---

## 2. 五段覆盖明细（共 37 个字段）

| 段 | 字段 | 出厂默认来源 |
| --- | --- | --- |
| Transform (3) | position / rotation / scale | 0 / 0 / 1 |
| Visibility (2) | visible / castShadow | true / true |
| Mesh (4) | size / radius / segments / rings | 1 / 0.5 / 48 / 24 |
| Light (20) | Directional 5 + Point 4 + Spot 11 | 各 `LightComponent` 构造默认 |
| Collision (8) | shape / solid / showWireframe / TRS×3 / radius / halfHeight | 常量默认 + 按网格重拟合 |

两个特殊通路：

1. **Mesh 生成参数**：重置按钮置 `edited = true`，由既有的
   `commitPrimitiveEdit(e, before)` 统一收口——重建 GPU 几何并把整份
   `MeshComponent` 入撤销栈。若只改参数值，参数与 GPU 网格会脱节。
2. **Collision 形状 / 胶囊尺寸**：默认不是常量，而是**按当前网格重新拟合**
   （`setupCapsuleCollider`），与右键「智能添加碰撞」同一口径。Shape 按钮
   恢复出厂 Capsule + 重拟合；radius / halfHeight 按钮只从网格取拟合值。

### 顺手修的既有 bug

Transform 原有的 `R##pos/rot/scl` 三个按钮只压 `RawBytesEditCommand`、
**没有真的赋值**——点下去界面不动，按撤销反而把值设成 0。且 `"R"` 在词典里
是「半径」，中文界面显示成「半径」。本次统一替换为新 helper，真赋值 +
真撤销 + 「重置」文案。

---

## 3. 验证

### 3.1 新增专项 `tools/verify_property_reset.py`（46 条断言 / 46 通过）

- **A 组 静态契约**：helper 与撤销通路、五段 37 个 tag 全覆盖、默认值与
  `Components.h` 逐项对齐、Mesh/Collision 专用通路、i18n 与字体闸门。
- **B 组 端到端**：真实鼠标点击 Transform 位置重置 → 日志出现
  `INS-RESET-APPLIED transform.position before=(3.0000,0.0000,0.0000)
  after=(0.0000,0.0000,0.0000)` → Ctrl+Z 后回到 3。
- **C 组 裁切巡检**：读 `logRect` 的 `VISIBLE/FULL/CLIPPED` 字段，确认可视
  区内按钮都有完整帧。这一条抓到过真实缺陷：Visible / Cast Shadow 同行
  时两个 Reset 把行撑爆，castShadow 按钮被裁 176px；改为各起一行后修复。

### 3.2 闸门矩阵

| 项 | 结果 |
| --- | --- |
| 全目标构建 | `BUILD_RC=0`，零警告 |
| CTest | 8/8 |
| `verify_property_reset` | `PROP-RESET-TOTAL pass=46 fail=0` |
| `verify_i18n_coverage` | PASS |
| `check_font_coverage` | `FONTCOV-TOTAL pass=15 fail=0` |
| `check_regression_map` | PASS |
| `check_component_schema` | 29/0 |
| `verify_editor_feat_2026_11_25` | 71/0 |
| `verify_collision_feat_2026_12_04` | 37/0 |
| `verify_physics` | 32/32 |

### 3.3 定点 GUI 回归

`verify_property_reset` / `verify_inspector` / `verify_inspector_tabs` /
`verify_light_modifiers` / `verify_collider_menu` 全部 PASS。

`verify_collider_show` 与 `verify_multiselect` 仍红，均为 P-13 已定性的
既存红（Inspector 锚点在面板可视区外 / 前台焦点时序抖动），失败集合在轮次
间漂移，与本次改动无关。本轮未放宽任何判据、未改旧锚点语义。

---

## 4. 回归登记

`tools/run_regression.py` 的 `TRIGGERS` 新增 `verify_property_reset`
（登记 `InspectorPanel.*` / `Components.h` / `ComponentSchema.h` /
`ZhTable.cpp` 与验证脚本自身），**不进 DEFAULT**——避免触发
`check_component_schema` 的 197 例连锁。

`tools/check_regression_map.py` 的 `editor/InspectorPanel.cpp → 面板块全家族`
fixture `want` 同步补入该用例，映射闸门 PASS。

---

## 5. 边界

- 本轮只覆盖核心物体属性；物理、粒子、地形、材质、动画、玩法等分区的
  属性尚未加逐字段重置按钮（粒子模块已有整模块级 `Reset to default`）。
- 分区标题右键菜单的整段 `Reset to Default` 仍在，只覆盖 POD 组件
  （Transform / Visibility / Light / Particle），与逐字段按钮并存：
  前者一次重置整段，后者精确到单字段。
- Collision 的胶囊尺寸重置依赖当前网格；空网格时退回构造默认 0.5/0.5。
- 运行态（Play）下按钮画成禁用灰，不会改运行态副本。
