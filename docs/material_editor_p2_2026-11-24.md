# 材质编辑器 P2 · Unit-1 交付（2026-11-24）

> 范围：`venn` 引擎 `/e/code/cpp/venn-engin`，基线 HEAD `19cc05b`（设计稿 §8 校正 + spv 基线归档）。
> 本文对应任务 #531 / #534 / #535 / #536（#534 为同日细节补充）。设计规格见 `docs/material_editor_design_2026-11-23.md` §8「P2 落地校正」。

## 1 · 本轮边界（四个决策已锁死）

| 决策 | 结果 | 本轮兑现 |
| --- | --- | --- |
| ⓪ 是否改 P1 判据 | **不改**。新能力走 `MYVK_MATERIAL_GRAPH_P2=1` opt-in | `addNode()`/`connect()` 门禁与两条 P1 自检断言、`verify_material_graph_p1.py` B3 判据逐字未动；新增独立 `addNodeP2()/connectP2()` |
| ① 是否授权 `--all` 196 例 | **不授权** | 用 `--explain` 干跑 + 专项 + CTest + 五项静态闸门 + runner 自检 + 185 条 spv 哈希替代 |
| ② `GpuMaterialPage` 扩容 256 B | **不扩容** | 本轮完全不碰 `Bindless.*` / 页表布局 |
| ③ 一次交还是拆分 | **拆两个提交单元** | 本轮只交 Unit-1（零渲染风险离线侧）；Unit-2 运行时绑定侧未动 |

**明确未碰**：`assets/shaders/pbr.frag`、`common.glsl`、`engine/render/Bindless.*`、
`VariantPipelines.*`、`ShaderKeywords.*`、`FeatureRegistry.*`、`CMakeLists.txt`。
新文件由 CMake 既有的 `GLOB_RECURSE ... CONFIGURE_DEPENDS` 自动纳入，无需改 CMake。

## 2 · 实现清单

**新增**
- `engine/material/MaterialGraphCompile.h/.cpp` —— L3 优化器 + GLSL 片段生成 + P2 分类分派。
- `tools/verify_material_graph_p2.py` —— P2 专项验收（42 条，不进 196 例 DEFAULT）。

**修改（仅 4 处接线）**
- `engine/material/MaterialGraphEdit.cpp`：include 新头；`classifyGraph()` 在 opt-in 打开时分派到 `classifyGraphP2()`，默认仍恒返回 `FoldToParams`。
- `editor/EngineP2SelfTest.cpp`：并入 `runMaterialGraphCompileSelfTest()`，`failures +=` 但不 `++modules`。
- `tools/check_feature_surface.py`：D 组裸 env 白名单登记 `MYVK_MATERIAL_GRAPH_P2`。
- `tools/run_regression.py`：`TRIGGERS` 新增 `verify_material_graph_p2`，仅登记两个独有新文件。

### 2.1 · 细节补充（#534，同日续做）

在 Unit-1 提交后补齐了最小接线面，仍不碰任何横切/Unit-2 文件：

- `editor/MaterialGraphPanel.cpp`
  * `setupCanvas()`：默认仍只有 P1 的 5 个常量节点；`MYVK_MATERIAL_GRAPH_P2=1` 时才把 **Fragment 运算节点**（Texture / Add / Multiply / Lerp / Fresnel / Noise）加入调色板；`Output` 与 `VertexOffset`（P4 哨兵）任何阶段都不可选。
  * 画布加边/加点：P2 关闭时继续调用 P1 原 `connect()` / `addNode()`；opt-in 才走 `connectP2()` / `addNodeP2()`。
  * `edit()`：按 `classifyGraph()` 分派，P1 仍折叠 13 槽；P2 的 varying 图走 `EmitGLSL` 预览，不再误打 `not-foldable` 警告。
  * 属性栏新增 `Compile path` 行；varying 图显示「GLSL 预览 / Unit-1 不生成 .spv」。
- `editor/AgentCommands.cpp`：`material.graph.compile` 去掉硬编码 `needsCompile=false`，改为读取真实 `classifyGraph()` 结果；`EmitGLSL` 时调用 `emitGlslFragment()` 返回 `fragmentDigest / fragmentLines / fragmentNodes / cost`，**仍不写 `.spv`**（`spv=false`）。P1 默认输出字段与旧实现逐字段等价。
- `engine/i18n/ZhTable.cpp`：补 2 条译文；所用字符均已在词典与 SDF 图集中，无需重烤图集。
- `tools/verify_material_graph_p2.py`：新增 B13~B16 静态判据，覆盖面板 opt-in、Output/P4 排除、命令层去硬编码、i18n 入典。专项数 **42 → 46**。
- `tools/check_feature_surface.py` 的白名单（Unit-1 已提交）与面板开关在此闭环；未动 `FeatureRegistry.cpp`。

## 3 · 六个 Pass（原设计稿里的虚构 API，本轮从零实现）

| Pass | 行为 | 证据 |
| --- | --- | --- |
| `passBindOutputs` | 13 个输出槽绑白名单、查边与类型 | `boundSlots.size()==13` |
| `passDce` | 从输出槽反向可达，区分 live / dead；Output 永不 DCE | `liveNodes` / `deadNodes` |
| `passConstantFold` | 常量子树求值（`Add`/`Mul`/`Lerp`），Float→Vec 广播；Fresnel/Noise/TextureSample 依赖 varying/资源，刻意不折叠 | `Add(1,2,3)+(4,5,6)=(5,7,9)` |
| `passCse` | 同 `(type, params, inputs)` 合并，记录 `重复id → 规范id`，不改原图 | `cseMerged` 非空 |
| `passTextureBind` | 按活节点 id 升序分配 0..10 贴图槽，超 11 报 `texture_overflow` | 2 节点得槽 0/1；12 节点被拒 |
| `passPackParams` | 常量打包成 ≤32 float 的 payload 布局描述（只描述，不写 GPU） | `paramPayload` 非空且有上界 |

**分类口径**：`classifyGraphP2()` 不只看节点类型，而是先跑优化管线：
图无效或超成本预算 → 保守 `FoldToParams`；`isFoldableGraph()` 或**所有输出源都在 `folded` 表里**
（例如常量 `Add` 子树）→ `FoldToParams`；存在 varying 依赖（如 Fresnel）→ `EmitGLSL`。

**成本预算**：`kMaterialGraphCostMax = 64`。P0 参数图是 13，Fresnel 8、Noise 12；
超预算在发射前拒绝，错误码 `cost_budget`。

## 4 · GLSL 生成规则

- `emitGlslFragment()` 只返回片段字符串，不落盘。头部注明「将来必须 include 自 `assets/shaders/`」——构建期 glslc 只有 `-I${SHADER_SRC_DIR}`，落 `build/bin/shaders/` 找不到。
- 拓扑排序按节点 id 排，与画布摆放顺序无关。
- 每个节点前插 `#line N "NodeType:NodeId"`，并回填 `lineMap`；String 状态字段（alphaMode / 三个贴图路径）只留注释，由参数通道写回 `.vmat`。
- 合法化：逐行扫描生成代码（跳过 `//` 注释），出现 `layout(` / `layout (` 直接拒绝——所有变体共用一份 `VkPipelineLayout`，push 常量 128 B 已满。
- 视觉字段（pos / comment / meta）不进片段：拖动、改注释、折叠节点不改 digest；改常量必改 digest。

## 5 · 验收结果（全绿）

| 项 | 结果 |
| --- | --- |
| 全目标构建 `msvc-build.cmd build` | `BUILD_RC=0`（VennEditor / Launcher / Game 等全部链接成功） |
| `ctest --output-on-failure` | **8/8 Passed** |
| `verify_material_graph_p2.py`（Python 3.12） | `MGRAPHP2-TOTAL pass=46 fail=0`（细节补充后；原 Unit-1 为 42/0） |
| `--selftest=p2` 默认 | `MGRAPH-P2-SUMMARY pass=59 fail=0`；P1 仍 `pass=49 fail=0`；`P2-TOTAL fail=0 modules=9`；`^[A-Z0-9]+-TOTAL` 恰好 10 行 |
| `--selftest=p2` + `MYVK_MATERIAL_GRAPH_P2=1` | `MGRAPH-P2-EVIDENCE p2env=1 classify=EmitGLSL`，自检仍 0 fail、10 行 -TOTAL |
| 五项静态闸门 + runner 自检 | `check_feature_surface` / `check_regression_map` / `check_component_schema` / `check_font_coverage` / `verify_i18n_coverage` 全 PASS；`P13-RUNNER-TOTAL pass=38 fail=0` |
| P0 / P1 零回归 | `MGRAPHP0-TOTAL pass=23 fail=0`；`MGRAPHP1-TOTAL pass=37 fail=0`（`--only ABCE`） |
| **185 个 `.spv`**（Unit-1 当时值） | 与当时的 `docs/evidence/p2_spv_baseline.json` 逐位一致，0 变化；canonical digest `30eb3d10eeb6126d`（**已作废，见下方 P4 基线更新**） |
| `run_regression.py --explain` | 新文件正确映射 `verify_material_graph_p2`（输出中其它横切项为历史提交差异，非本轮改动） |

> **P4 基线更新（2026-11-25）**：材质图 VM 落地后 `pbr.frag` 变化，60 份 `pbr.bindless.k*.frag.spv` 重编，
> `docs/evidence/p2_spv_baseline.json` 已按同一 canonical 口径重生成，摘要从 `30eb3d10eeb6126d`
> 经 P4 首轮 `8de142d012b7035c` 更新为 **`9167685ef81c1749`**；仍是 185 条逐项比对，仅这 60 条变化。
>
> 脚本须用**系统 Python 3.12**（`C:\Users\v_lweiili\AppData\Local\Programs\Python\Python312\python.exe`）；
> WorkBuddy 内置 Python 3.13 缺 `PIL`，`import verify_flags` 会失败。

## 6 · 本轮踩过的坑（写进自检，防回归）

1. `MGCompilePath` 前置声明必须放在 `namespace materialgraph` **内**；放全局会变成 `::MGCompilePath`，与 `Edit.h` 定义冲突，报「ambiguating new declaration」。
2. `check(emit(...), ("..." + err).c_str())` 的实参求值顺序未指定：字符串可能在 `emit()` 之前构造，拿到空 err 和未填充的片段。必须先调用、再断言。
3. 合法化扫描若直接 `glsl.find("layout(")`，会把头部注释里的 `layout(` 字样也算违规；改为逐行跳过 `//` 注释。
4. `py(script, "--only ABCE")` 传的是**一个含空格的参数**，argparse 无法解析；必须拆成 `"--only", "ABCE"`。
5. 分类不能只看节点类型：常量 `Add` 子树折叠后仍属快回路，应看优化结果里的 `folded` 表。
6. `check_font_coverage.py` 把 `ZhTable.cpp` 的**注释字符**也算进字符集：细节补充时注释里写了「汉字」，图集缺「汉」，闸门连带把 P1 专项 E1 拉红。改用已有字符「字符」后 0 缺字，无需重烤 SDF 图集。

## 7 · 下一单元（未做，需单独授权）

Unit-2 运行时绑定侧：`pbr.frag` hook（默认 0）、`GpuMaterialPage` 112→256 B 四处同步、
`PipelineKey{kw,graph}` + `createdList()` + `watchShaderFiles()`、`.vmat` v2 + `resolveMaterial()` 读 version、
AssetC 烘焙与资产目录、`DDC`、`MaterialCompiler`/`CompileDiagnostic`。因 `pbr.frag` 是横切文件，
按 D1 必然触发 196 例全量，启动前需重新拍板授权。

> **后续状态（2026-11-25）**：用户已授权「完成未实现部分并加以完善」，P4 采用**指令流 VM**
> 而不是「每图一份 spv」：`pbr.frag` 加通用解释器，页表只追加 `vec4 graph`（112→128 B），
> 因此没有引入 `PipelineKey{kw,graph}`，也没有新增变体爆炸。Node Group / Script / Shader
> / Volume / World 节点全部落地，详见 `docs/material_editor_p4_2026-11-25.md`。
> `pbr.frag` 改动的 60 份 `pbr.bindless.k*.frag.spv` 已重编并按同一 canonical 口径重生成基线
> （`9167685ef81c1749`）。`.vmat` v2 / AssetC 烘焙 / DDC 仍未做；`--all` 196 例依然未启动。
