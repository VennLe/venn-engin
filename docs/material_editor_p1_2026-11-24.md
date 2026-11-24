# 材质编辑器 P1 交付 · 可编辑 + 快回路

> 范围：`venn` 引擎（`/e/code/cpp/venn-engin`），基线 HEAD `b0d84ba`（P0 交付）。
> 依据：`docs/material_editor_design_2026-11-23.md` §8 的 P1 定义，以及本文件 §4 记录的 4 处落地校正。
> 状态：**已实现并通过全部验收**，`classify()` 恒返回 `FoldToParams`，P0/P1 全程零 shader 变更、零 `.spv`。
> 构建产物均为全目标新编（含 `Game.exe` / `AssetC.exe` / `Launcher.exe`），规避 11-23 复筛抓到的陈旧产物假红。

---

## 1. P1 边界（先写清「不做什么」）

P1 从 P0 的「只读可视化」升级为「可编辑 + 快回路」，但**仍然是零渲染风险**：

| 做 | 不做 |
| --- | --- |
| 节点增删/连线/框选/拖动/复制/自动排布/注释框 | 不改任何 `.vert` / `.frag` / `.glsl`、`pbr.frag` 一个字未动 |
| `MaterialGraphEditCommand` 撤销栈 + 连续编辑合并 | 不动 `GpuMaterialPage`（112 B）、`VkPipelineLayout`、push 常量、8 位 `ShaderKeyword` |
| `classify()` 恒 `FoldToParams` → 折叠回 13 槽参数 | 不生成 GLSL、不编译、不产生 `.spv`、无 DDC |
| `.vmat` 写回（原文档为基准，只覆盖 13 槽） | 不引入 `.vmat` v2、不写 `graph` 引用、不落 `.mg.json` |
| 纯 CPU 双圆 A/B 预览（非离屏 RT） | 不碰 `Renderer::recordOffscreenTarget()` |
| 命令面板 + 4 条 Agent 命令 + i18n + 闸门同步 | 不登记 `FeatureRegistry.cpp`（`GLOBAL_GLOBS`，一改触发全量 196 例） |
| 默认只读，编辑是显式 opt-in | 专项不进 196 例 `DEFAULT`，不递增 `check_component_schema.py:184` 基线 |

一句话：**所有图最终都退化成参数**，图编辑器此时等价于一个带节点视图的可视化参数面板。P1 节点库只开放
`ConstScalar / ConstVec3 / ConstColor / ConstString / ConstBool` 五个可折叠常量节点；
`Add / Mul / Lerp / Fresnel / Noise / TextureSample / VertexOffset` 一律标 `(P2)` / `(P4)` 灰显且禁止添加。

---

## 2. 交付清单

### 2.1 新增（L2 编辑态，`engine/material/`）

| 文件 | 行数 | 职责 |
| --- | --- | --- |
| `MaterialGraphEdit.h/.cpp` | 115 + 563 | `MGCompilePath` 分类（恒 `FoldToParams`）、`isFoldableNodeType()`、`foldGraphToParams()`、节点增删连线、`removeNodes/duplicateNodes/setNodePos/setNodeParam/autoLayout`（Kahn 分层）、注释框存 `meta`、49 条纯 CPU 自检 |
| `MaterialGraphVmatIo.h/.cpp` | 43 + 143 | 快回路写回：`nlohmann::ordered_json` 保留插入序，以**原文档**为基准只覆盖 13 槽；`.tmp + .p1bak + rename` 原子替换，任一步失败恢复原件 |

### 2.2 新增（撤销命令，`editor/`）

| 文件 | 行数 | 职责 |
| --- | --- | --- |
| `MaterialGraphEditCommand.h/.cpp` | 99 + 120 | 存完整 `graphToJson()`（视觉字段也存，保证逐位还原），另存 canonical digest 判断是否重算；3 个 override + 非虚 `mergeAfter()`；18 条纯 CPU 自检 |

### 2.3 重写（L1 可编辑 UI，`editor/`）

| 文件 | 变化 | 要点 |
| --- | --- | --- |
| `GraphCanvas.h/.cpp` | +102 / +239 | 只读分支逐行保留，新增 `setEditable/setCallbacks/setPalette/setComments/applyGraph`、多选/框选/拖动/端口连线预览/右键菜单/注释框 |
| `MaterialGraphPanel.h/.cpp` | +57 / +517 | 默认只读 + opt-in 编辑；`edit()` 统一走「校验 → 折叠 → 撤销命令」；`save()` 写回；纯 CPU 双圆 A/B 预览；节点属性编辑器；沙箱自动化注入口 |
| `AssetEditorHost.h/.cpp` | +36 / +143 | 单标签空壳 → 多标签外壳：标签条、脏标记 `*`、关当前标签 |
| `EditorApp.cpp` | +27 | `AssetEditorHost` 构造改 `EditorContext&`、Ctrl+S 在材质图 dirty 时改存 `.vmat`、命令面板 `material.openGraphEditor` |
| `AgentCommands.cpp` | +169 | 4 条 `material.graph.*` 命令 + `readVmatText()` helper |
| `EngineP2SelfTest.cpp` | +7 | 挂 `runMaterialGraphEditSelfTest()` / `runMaterialGraphEditCommandSelfTest()`，**不 `++modules`** |

### 2.4 闸门 / i18n / 验收 / 文档

- `tools/run_regression.py`：TRIGGERS 登记 `verify_material_graph_p1` → 4 个独有新文件（不进 DEFAULT）。
- `tools/check_feature_surface.py`：裸 env 白名单补 `MYVK_MATERIAL_GRAPH`、`MYVK_MATGRAPH_P1_AUTO`。
- `engine/i18n/ZhTable.cpp`：补 17 行中文词条（Enable editing / Read only / A/B / Node properties / …）。
- `tools/verify_material_graph_p1.py`（351 行）：A~E 五组共 57 条端到端验收。
- `docs/material_editor_design_2026-11-23.md`：§8 增加「P1 落地校正」注记、§9 修正两行闸门清单。
- 本文件：`docs/material_editor_p1_2026-11-24.md`。

---

## 3. 端到端链路

```
ContentBrowser 双击 / 命令面板 / MYVK_MATGRAPH_OPEN / material.graph.open
        └─> EditorContext::requestMaterialGraph(rel)
              └─> AssetEditorHost::openMaterial(rel)          [多标签]
                    └─> MaterialGraphPanel::open(rel)
                          ├─ paramsFromVmatJson() → graphFromParams() → 13 个常量节点 + Output
                          ├─ 默认 m_editable=false，日志 MATGRAPH-OPEN ... readonly=1
                          └─ 显式 opt-in（Enable editing / MYVK_MATERIAL_GRAPH=1）
                                └─ setEditable(true) → GraphCanvas::setEditable(true)

用户操作（画布回调 / 工具栏 / 属性编辑器）
        └─> MaterialGraphPanel::edit(label, mergeKey, fn)
              ├─ before = graphToJson(m_graph)，d0 = graphDigest()
              ├─ trial 副本上执行 fn → validateGraph()（不合格直接 reject）
              ├─ m_graph = trial → foldGraphToParams() 重折叠 13 槽（快回路）
              ├─ rebuildCanvas() → m_dirty = true
              └─ pushCommand() → 同 key + 500ms + 栈顶三重条件决定 merge / push
                    └─> MaterialGraphEditCommand → EditorContext::commands()
                          undo/redo → applyGraphJson() → 逐位还原 + 条件重算

Ctrl+S（材质图 dirty 且 matgraph 面板打开）/ 工具栏 Save / 自动化
        └─> MaterialGraphPanel::save()
              └─> writeVmatFromParamsView(m_absPath, folded)
                    ├─ 读原文档、硬门槛 type=="material"
                    ├─ 只覆盖 13 槽，保留 type/version/id/library 与所有未知 key
                    └─ .tmp → .p1bak → remove → rename 原子替换
                          └─ MATGRAPH-SAVE path=... metallic=... readonly=0
```

**A/B 预览**：`m_baseline`（打开时的参数）与 `m_params`（当前折叠结果）两个纯 CPU 色圆，
`MG-PREVIEW` 锚点覆盖，不复用离屏 RT（见 §4.1）。

---

## 4. 关键设计决策与口径修正

### 4.1 相对设计方案的 4 处刻意收窄（已在设计稿就地注记）

| # | 设计稿初稿 | P1 实装 | 原因 |
| --- | --- | --- | --- |
| 1 | 预览球 | 纯 CPU 双圆 A/B 色块 | `Renderer::m_previewTarget` 是全局单例且与 `CharacterWindow` 互抢；MDI 开启时 `recordOffscreenTarget()` 整体跳过。真材质球留 P2 |
| 2 | `MYVK_MATERIAL_GRAPH` 登记 `FeatureRegistry.*` | 面板 `Enable editing` 开关 + `check_feature_surface.py` 裸 env 白名单 | `FeatureRegistry.cpp` 在 `GLOBAL_GLOBS`，一改触发全量 196 例；P1 没有渲染语义变更，不值得 |
| 3 | 3 个 `verify_*.py` 进 `DEFAULT`、196 基线 +3 | 只在 TRIGGERS 登记影响面，196 基线不动 | 沿用 P0 与 `verify_cutscene_wizard`/`verify_grass_gpu`/`verify_water_flood` 纪律 |
| 4 | `.vmat` v2 + `graph` 引用 + `.mg.json` | `.vmat` 保持 v1，只覆盖 13 槽 | 先验证「写回不破坏老资产」这条最有风险的链，格式演进留 P2 |

### 4.2 撤销命令存「完整 IR」而非「规范 IR」

设计方案 §2.5 建议存不含视觉字段的规范 IR JSON。但验收要求 Undo/Redo **逐位还原**：
若剥掉 `pos/comment`，拖节点后撤销会把节点弹回旧位置。因此实装存完整 `graphToJson()`，
另外单独存 canonical digest 判断是否重算快回路：

```
beforeDigest == afterDigest  → 纯视觉改动 → recompute=0
beforeDigest != afterDigest  → 拓扑/常量改动 → recompute=1
```

### 4.3 与仓库真实 `Command` 契约对齐（勘察时纠正 3 个错误假设）

- `editor::Command` 基类只有 `undo / redo / name` **三个纯虚**，`mergeAfter` 不是虚函数 → 不能写 `override`。
- 调用方是 `m_ctx->commands()`，不是 `commandStack()`；`pushAlreadyApplied()` / `topCommand()` 是既有 API。
- 连续编辑的合并判据（同 key / 500ms / 栈顶就是它）在**调用方** `EditorApp::onFeatureParamUndo`，P1 照搬到面板。

### 4.4 `.vmat` 写回的三条硬门槛

1. `type` 必须是 `"material"`，否则宁可拒绝写回也不改坏非材质 JSON。
2. `metallic` / `roughness` 无条件写出——它们是 `paramsFromVmatJson` 的解析硬门槛。
3. 贴图槽保留对象里的 `kind/name/srgb`，只改 `path`；`path` 为空则删槽（解绑）。

`version` 保持 1，绝不把 `paramsToCanonicalJson()` 的输出当文档落盘。

### 4.5 默认只读是产品决策，不是权宜

`MATGRAPH-OPEN ... readonly=1` 的日志口径与 P0 完全一致（P0 的 D3 判据继续成立）。
材质是共享资产，「打开看看」必须无副作用；编辑只能点 `Enable editing` 或设 `MYVK_MATERIAL_GRAPH=1`。
`MYVK_MATGRAPH_P1_AUTO` 是 GUI 验收自动化注入，走**完全相同的** `edit()` / `save()` 链，不抄后门。

---

## 5. 闸门同步清单（全部已验证）

| 动作 | 落点 | 验证 |
| --- | --- | --- |
| 专项影响面 | `run_regression.py` TRIGGERS `verify_material_graph_p1` → 4 个独有新文件 | C4 / E1 `check_regression_map` PASS |
| 不进 196 例 DEFAULT | 无 `DEFAULT` 条目；`check_component_schema.py:184` 基线不动 | C5 / C7 / E1 PASS |
| 裸 env 白名单 | `check_feature_surface.py` 补 2 个 `MYVK_*` | C6 / E1（50 个特性全部有 UI 面）PASS |
| P2 自检不破 | `MGRAPH-P1-SUMMARY` / `MGEDIT-SUMMARY` 并入既有 P2、不 `++modules`、不带 `-TOTAL` | A7 恰好 10 行 / A8 `modules=9` / A13 `20/20` |
| i18n + 字体 | `ZhTable.cpp` 17 行；`TR("A: %.3f  B: %.3f")` 包住带占位符文案 | E1 `verify_i18n_coverage` / `check_font_coverage` PASS |
| 真资产零污染 | 写盘只在 `build/bin/p1_sandbox/` | C1（14 个）/ C3（工作树干净）/ D8~D12 |

---

## 6. 验收结果（2026-11-24，全目标新编产物）

```
msvc-build.cmd build  (全目标，非只编 VennEditor)  →  BUILD_RC=0
ctest -C Debug                                      →  8/8 passed
verify_material_graph_p1.py  (完整 A~E，含 GUI)     →  MGRAPHP1-TOTAL pass=57 fail=0   结果: PASS
verify_material_graph_p0.py  (完整，零回归)         →  MGRAPHP0-TOTAL pass=30 fail=0   结果: PASS
verify_engine_p2.py                                 →  PASS=46 FAIL=0
verify_p1_ui_arch.py                                →  P1-UI-TOTAL pass=34 fail=0
run_regression.py --self-test                       →  P13-RUNNER-TOTAL pass=38 fail=0
--selftest=p2                                       →  MGRAPH-SUMMARY 73/0、MGRAPH-P1-SUMMARY 49/0、
                                                       MGEDIT-SUMMARY 18/0、P2-TOTAL fail=0 modules=9
五项静态闸门                                        →  全 PASS
```

**P1 专项 A~E 分解**：A 13（纯 CPU 自检与 P0/p2 硬断言）、B 10（快回路与写回静态契约）、
C 7（真资产零污染与闸门登记）、D 20（GUI 编辑/撤销/保存沙箱）、E 7（静态闸门与 P0 零回归）。

D 组实跑证据（GUI 串行单跑，无并发）：

```
readonly=1 语义保持 / 自动编辑落在同一条 edit() 链 / 撤销命令真的入栈
快回路保存 metallic=0.42 / 沙箱 .vmat 写回 0.42
9 个锚点全部可见：MG-CANVAS / MG-NODE / MG-PORT / MG-EDIT / MG-SAVE /
                   MG-PREVIEW / MG-AB / MG-PROP / MG-TAB
type / version / id 未改动、未知 key p1Probe 原样保留、13 槽仍在
无 .tmp / .p1bak 残留、无 Vulkan validation error
MGEDIT-EVIDENCE：roundtrip / merge(depthDelta=0) / recompute(visual=2 structural=2) 全 ok=1
```

**未跑 `--all` 196 例**：按项目纪律需用户单独授权；本轮按 P0 惯例写明，未擅自启动。

---

## 7. 过程中修掉的问题

本轮从 P1 中断点续跑，全部为**验收脚本 / 构建接线**层面，无引擎逻辑 bug：

1. **P1 早期链接失败** `collect2.exe: ld returned 1 exit status`：`MaterialGraphEditCommand.cpp` 在构建进行中才创建，本轮 CMake GLOB 没纳入。重跑 `build VennEditor` 后 GLOB 纳入新 `.cpp`，链接成功。
2. **`isFoldableNodeType` 初稿放在匿名 namespace**，节点库无法调用 → 移出并在 `MaterialGraphEdit.h` 公共声明。
3. **`MGNodeDesc` 用错 `d->label` / `d->key`**：`nodeDesc(i)` 返回引用 → 改 `d.label` / `d.key` / `d.stage`。
4. **`std::abs(float)` 缺 `<cmath>`**：`MaterialGraphEdit.cpp` 补 include。
5. **`ImGui::TabItemButton(label, isActive)` 误用**：第二参数其实是 `ImGuiTabItemFlags` 且必须在 `BeginTabBar` 内 → `AssetEditorHost.cpp` 改普通 `Button` + `PushStyleColor`。
6. **`verify_i18n_coverage.py` B 组 1 项红**：`A: %.3f  B: %.3f` 未包 `TR()` → 包住并在 `ZhTable.cpp` 补同占位符词条。
7. **P1 专项 B3 判据误报**：死抠源码字面 `"(P2)"`，但实装是 `TextDisabled("%s (%s)", label, "P4"/"P2")` 渲染出 `Label (P2)`。判据改为查 `isFoldableNodeType` + `"P2"`/`"P4"` 阶段标注 + 非折叠节点 `continue`（**更严格**，不是放宽）。
8. **P1 专项 B7 判据误报**：`"paramsToCanonicalJson" not in io` 连 `d6()` 注释里一句「与 paramsToCanonicalJson 的量化口径一致」都算违规。改用正则只禁真正的函数调用 `paramsToCanonicalJson\s*\(`。

> 7/8 与 P0 阶段修掉的 B 组 CRLF、D 组 `RECT_RE` 同类：**验收脚本判据过严或字面不匹配，不是引擎 bug**。
> 判据修改仅限本轮新增的 `verify_material_graph_p1.py`，未触碰任何既有 `verify_*.py` 判据与阈值。

---

## 8. 已知限制 / P2 移交

- **P1 无自定义运算**：节点库只开放常量节点，`classify()` 恒 `FoldToParams`。`Add/Mul/Lerp/Fresnel/Noise/TextureSample` 要等 P2 的 L3 代码生成。
- **预览是纯 CPU 色圆**，不是真材质球；P2 需解决离屏 RT 单例互斥与 MDI 跳过问题。
- **`.vmat` 仍是 v1**，图本身不落盘；关掉面板后编辑态只存在于 Undo 栈，重载会回到参数。
- **P2 前必须先解决管线契约**：`ShaderKeywords.h` 8 位已用满、所有变体共用一份 `VkPipelineLayout`、push 常量 128 B 已满。方案要求把 `GraphKey` 做成与 `KeywordMask` 正交的 `PipelineKey{kw, graph}`，`GpuMaterialPage` 只向后追加到 256 B 且前 112 B 逐字节不变。
- **闸门缺口（待授权）**：`run_regression.py::_owner_artifact()` 只把 `engine/**` 映射到 `Editor.exe`，检测不到陈旧 `Game.exe`。11-23 已实证会产生 `spectrumTex` / Set 1 Binding 3 VUID 假红；P1 靠全目标构建规避，未补检测逻辑。

---

## 9. 复现命令

```bash
cd /e/code/cpp/venn-engin

# 全目标构建（勿只编 VennEditor；改过共享 VennEngine，Game.exe 必须同轮新编）
VENN_VS_DIR="C:\Program Files\Microsoft Visual Studio\2022\Professional" \
  cmd //c "msvc-build.cmd build"

# CTest
cd build && ctest --output-on-failure -C Debug && cd ..

# P1 专项：非 GUI 组可与静态脚本并行；D 组会抢前台，必须串行单跑
PY=/c/Users/v_lweiili/.workbuddy/binaries/python/envs/default/Scripts/python.exe
$PY tools/verify_material_graph_p1.py --only ABCE     # 37/0
$PY tools/verify_material_graph_p1.py --only D        # 20/0，串行
$PY tools/verify_material_graph_p1.py                 # 完整 57/0

# 零回归
$PY tools/verify_material_graph_p0.py                 # 30/0
$PY tools/verify_engine_p2.py                        # 46/0
$PY tools/verify_p1_ui_arch.py                       # 34/0
$PY tools/run_regression.py --self-test               # 38/0
```

> `MYVK_MATGRAPH_P1_AUTO=1` + `MYVK_MATGRAPH_OPEN=p1_sandbox/crate.vmat` 是 GUI 验收注入口，
> 写盘只发生在 `build/bin/p1_sandbox/`，绝不触碰 `assets/materials/` 下 14 个既有资产。
> 未授权不跑 `--all` 196 例。
