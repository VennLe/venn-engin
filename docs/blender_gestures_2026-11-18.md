# #471 Blender 式操作手感（Tab 轻点 / 右键细分 / O 衰减）

日期：2026-11-18
提交范围：`engine/editor/GestureFeel.h`（新）、`editor/ViewportPanel.*`、
`editor/ToolkitEditors.*`、`editor/main.cpp`、`engine/i18n/ZhTable.cpp`、
`tools/verify_blender_gestures.py`（新）、`tools/run_regression.py`（只登记
影响面）。

## 1. 需求与约束

用户在「平面 → 草地 → Tab 进编辑模式 → 右键细分（多分几次）→ O 开衰减
调整地形 → 粒子毛发」这条 Blender 工作流里，要求 P1 阶段补上**操作手感**。

引擎里已有三处**不能破坏**的既有行为：

| 既有键位 | 归属 | 强验证 |
|---|---|---|
| Tab **长按**（按下即开饼、甩扇区切选择方式、松手关） | `ViewportPanel::drawSelectionRadial`（2026-11-04 用户明确要求） | `verify_selection_modes.py` B 组（4 方向 + open/close 计数） |
| 右键**点击选中物体** → 碰撞体菜单；空白 → 显示菜单；拖拽 → 转视角 | `ViewportPanel::drawObjectMenu` | `verify_collider_menu.py` |
| Modeling 的 1/2/3 / A / E / I / B / G / S / R / X / M / Ctrl+R | `ModelingEditor::handleKeys` | `verify_toolkit_round2.py` B 组 |

所以这一刀不是"改键位"，而是**让轻点/长按、点击/拖拽、不同编辑模式各归其位**。

## 2. 判定层：`engine/editor/GestureFeel.h`

header-only、纯函数、无状态，与 `HairFurSettings` / `CutsceneRecipe` 同一套
纪律（不进 CMake 源文件表，避免 `VENN_BUILD_COMMIT` 触发全量重编）。

- `classifyTab(heldMs, travelPx, enteredSector)` → `Tap` / `Hold`
  - 轻点：`heldMs ≤ 200` 且 `travelPx ≤ 6` 且**期间没碰过任何扇区**
  - 位移或扇区任一成立就压倒时长判为 `Hold`——宁可让边界手势多闪一下饼，
    也不能把正在框选的人切进建模模式
  - 既有径向脚本每次按 700ms / 甩 70px，必然落在 `Hold`
- `isClick(travelPx)`：`< 6px` 才算点击（与既有菜单判定同一阈值）
- `clampRadius` / `stepRadius`：半径钳在 `[24, 480]`，步进 16
- `falloffWeight(t, softness)`：与 `LandscapeEditor::brushWeight` 同款指数
  曲线（3 → 0.6），`weightAtDistance` 把屏幕像素距离折算成权重
- `runGestureFeelSelfTest()` → `GESTURE-TOTAL pass=27 fail=0`

## 3. 接线

### 3.1 Tab 轻点 ⇄ 长按共存

`drawSelectionRadial` **按下即开饼的手感不动**（用户 2026-11-04 明确要求），
只在按下时多记三个量：`m_tabPressAt` / `m_tabPressPos` / `m_tabEnteredSector`。
松手时按 `classifyTab` 分流：

- `Tap` → `setEditMode(Select ⇄ Modeling)`，打 `GESTURE-TAB-TAP from=… to=…`
- `Hold` → 什么也不多做，径向菜单原样（扇区选择已在按住期间生效）

`SEL-RADIAL open/close` 两行日志照打，close 行追加 `gesture=`/`held=`/`travel=`
供自动化断言；既有脚本按子串计数，不受影响。

### 3.2 右键细分（仅 Modeling 模式）

`drawObjectMenu` 的"按下 → 松开位移 < 6px"判定复用；在 `clicked` 分支最前面
加一条 Modeling 分流：

```cpp
if (m_ctx.editMode() == EditMode::Modeling) {
    if (m_modelingEditor) m_modelingEditor->subdivideFromGesture();
} else if (m_ctxPressOnSelected) {  // 原碰撞体菜单
```

`ModelingEditor::subdivideFromGesture()`（新增 public）= `sync()` 绑定当前选中
实体 → `selectAll(true)` → `subdivideSelected("subdivide-gesture")`，与面板
"Subdivide all" 按钮同一条路径，**每次右键 = 一次 1→4 全网格细分**，可连点
叠加（实测 `tris=2→8→32`）。Select 模式右键行为逐位不变。

### 3.3 O 比例衰减（Modeling 模式）

- `O` 切换开关、`[` / `]` 调半径，日志 `GESTURE-PROP on=… radius=…` /
  `GESTURE-PROP-RADIUS`
- 面板新增 `Proportional editing (O)` 段：勾选框 + 半径滑条
  （`MD-PROP` / `MD-PROP-RADIUS` 锚点）
- 视口叠加：开启时跟随鼠标画两圈衰减半径 + 文字提示
- `updateModal` 的 Grab 分支：关闭时只动 `m_sel`；开启时遍历**全部** weld 顶点，
  选中项权重 1，邻域按 `dist_world / wpp` 折算屏幕距离后取
  `weightAtDistance`，打 `GESTURE-PROP-DRAG affected=N`
  - 半径是像素 → 无论模型远近，屏幕上的影响范围一致（Blender 手感）
  - 每帧仍从 `m_modalBase` 重算，ESC 可完整回退

## 4. 验证

```
BUILD_RC=0                         （15 步增量，含 ZhTable / main / ViewportPanel / ToolkitEditors）
GESTURE-TOTAL pass=27 fail=0
EDITOR-SELFTEST-TOTAL suites=20 pass=20 fail=0   （新增第 20 个 gesture）
GESTUREFEEL-TOTAL pass=29 fail=0   （A~D 全套）
FONTCOV-TOTAL pass=15 fail=0       （新增中文全在图集，缺 0 个）
verify_i18n_coverage.py PASS
check_regression_map.py PASS
```

`tools/verify_blender_gestures.py` 分四组：

- **A** `--selftest=gesture` 判定层自检
- **B** `--selftest=all` 套件表（20 个）
- **C** `MYVK_EDITMODE=modeling` 起编辑器，断言 `MD-PROP` / `MD-PROP-RADIUS`
  锚点与 `EDITMODE modeling`
- **D** 真键鼠，拆成**三个独立实例**：
  - D1/D3：Tab 轻点进建模 → 右键连续细分（`tris` 递增两次）
  - D2：长按 Tab 甩右扇区 → 不切模式、径向菜单仍生效
  - D4：O 开 / `]` 调半径 / O 关

**既有高风险回归面（串行重跑，都是改动前就在的判据）**：

- `verify_selection_modes.py B` → `结果: PASS`（4 方向 open/close/SELMODE
  全绿，close=4），证明长按径向菜单逐位不变
- `verify_collider_menu.py` → `RESULT: PASS`（含"右键拖拽 >6px 不弹菜单"
  守卫），证明 Select 模式右键菜单逐位不变
- `ctest -N` 仍 8 例

### 踩坑记录（探针坑，不是引擎坑）

1. **`keybd_event` 到不了 O / 1 键**：本项目 GLFW + ImGui 组合里，建模快捷键
   的验收脚本一律用 `PostMessageW(WM_KEYDOWN/WM_KEYUP)` **带扫描码**，且
   down/up 之间跨帧 ≥0.18s（`verify_toolkit_round2.py::tap_key`）。用
   `keybd_event` 发 O 的表现是"功能没接线"，实际是探针发丢了。Tab 轻点
   走 keybd_event 是有效的（视口 hovered + ImGui 导航路径），两者分开用。
2. **Tab 是 ImGui 键盘导航键**：一次轻点会把焦点挪到下一个控件，同一实例里
   紧接着再发长按 / O 键会丢。D 组必须按语义拆成独立编辑器实例。
3. **logRect 输出不含 "RECT" 字样**：行形如 `MD-PROP=(x0,y0)-(x1,y1) …`，
   判据要按 `tag=` 前缀匹配，且要用完整 tag 避免 `MD-PROP` 误命中
   `MD-PROP-RADIUS`。
4. **MSVC 构建**：本机 VS 在 `C:\Program Files\...`，`vcvars.cmd` 默认指向 D 盘，
   需 `VENN_VS_DIR` 覆盖；ninja 目标名是 `VennEditor` 不是 `Editor`。

## 5. 纪律

- 没跑全量 `--all`；改动前唯一权威基线 `149 PASS / 47 FAIL / 0 SKIP /
  0 TIMEOUT` 未变
- 未改任何既有 `verify_*.py` 判据 / 阈值 / 196 例 `DEFAULT`
- 新脚本只在 `TRIGGERS` 登记两个独有文件（`GestureFeel.h` + 新脚本），
  重复登记 `ViewportPanel.cpp` 等会破坏 `check_regression_map` 的精确相等断言
- 新中文词条经 `check_font_coverage.py` 确认全在图集（1343 字形，缺 0 个），
  无需重生成 SDF
