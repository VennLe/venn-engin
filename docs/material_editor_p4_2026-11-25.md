# 材质编辑器 P4 · 全量接入与 GPU 指令流 VM（2026-11-25）

> 事实源：本轮工作树代码 + `tools/verify_material_graph_p2.py` A~F 组判据 +
> `build/_p4_verify_p2_final.log` / `build/_p4_final_build*.log` / `ctest` 输出。
> 前置文档：`docs/material_editor_design_2026-11-23.md`（五层方案）、
> `docs/material_editor_p2_2026-11-24.md`（Unit-1）、
> `docs/material_editor_blender_nodes_2026-11-24.md`（节点对照）。

---

## 1. 这一轮到底改了什么

用户要求把 Blender 节点对照文档里「未实现」的部分**全部完成并加以完善**。Unit-1 的做法是
「常量图折叠回 13 个既有参数 + 生成 GLSL 预览」，程序纹理 / Shader 闭包 / varying 节点都不进像素。
P4 把最后一公里接通：

| 维度 | Unit-1（2026-11-24） | P4（2026-11-25） |
|---|---|---|
| 节点总数 | 81 | **111** |
| 图 → 渲染 | 折叠回 `.vmat` 参数 / 只产 GLSL 预览 | `MGProgram` 指令流 → SSBO → `pbr.frag` 解释器 → 覆盖 7 个输出槽 |
| `.spv` | 185 份零变化 | 仍是 **185 份**（解释器是通用代码）；因 `pbr.frag` 变化重编 60 份 `pbr.bindless.k*` |
| 页表 | 112 B | **128 B**（追加 `vec4 graph`，前 112 B 逐字节不变） |
| Shader / Volume / World | 暂缓 | 全部落地（表面近似语义，见 §4） |
| Group / OSL | 暂缓 | 子图递归内联 + 受限表达式编译器 |

**没有做的事**（避免误读为「UE/Blender 同等能力」）：每图一份 spv、真实 OSL 运行时、
真体积光传输、顶点位移、多层材质混合、任意自定义 attribute、任意用户手写 GLSL、`.vmat` v2 /
AssetC 烘焙 / DDC、196 例 `--all` 全量回归。

---

## 2. 为什么是「指令流 VM」而不是「每图一份 spv」

`pbr.frag` 的关键字白名单产出 60 掩码 × 2 族 = 120 份 pbr spv，加 65 份常规着色器共 **185 份**。
如果每张材质图再编一份，组合数是「图数 × 185」，构建期和缓存都爆炸；而且所有变体必须共用
同一份 `VkPipelineLayout`，新增 binding 会让全部管线重建。

因此借鉴 UE 的材质字节码思路：CPU 把图编成**定长指令数组**塞进一个常驻 SSBO，
`pbr.frag` 里只有一个通用解释器；不同材质只是 `graph.x/y` 指向不同区间。
**program 为空（`graph.y == 0`）时解释器首行短路** —— 这正是「关 = 逐像素基线」的落点，
也是 185 份 spv 数量恒定、无需 `PipelineKey{kw,graph}` 的原因。

---

## 3. 五层落点与严格契约

| 层 | 文件 | 本轮职责 |
|---|---|---|
| L1 UI | `editor/MaterialGraphPanel.cpp/.h` | 111 节点库、内联滑条/输入框、**Apply to GPU / Clear GPU** 按钮 |
| L1 命令 | `editor/AgentCommands.cpp`、`editor/EditorApp.*`、`EditorContext.h` | `material.graph.apply`（graph JSON / path / clear=true / dry-run） |
| L2 IR | `engine/material/MaterialNodeRegistry.h` | X-macro SSOT，111 个节点（含 `GroupInput/GroupOutput` 接口） |
| L2 编译 | `engine/material/MaterialGraphProgram.h/.cpp` | `compileGraphToProgram()`、`MGOp` 26 个 opcode、节点 → 指令全审计 |
| L2 子图/脚本 | `MaterialGraphGroup.h/.cpp`、`MaterialGraphScript.h/.cpp` | 递归内联展开、受限表达式 → VM 指令 |
| L3 GPU 承载 | `engine/render/GraphProgramStore.h/.cpp` | 8192 × 32 B `HOST_VISIBLE` SSBO，digest → (slot,count) 成员缓存 |
| L4 渲染接线 | `engine/render/Renderer.h/.cpp`、`Bindless.h/.cpp` | set0/binding28、`kGlobalSetBindings=29`、活动图绑定/清除 |
| L5 像素 | `assets/shaders/pbr.frag` | `execMaterialGraph()` + `mgOut[7]` / `mgOutValid[7]` + 闭包与程序纹理 |

### 3.1 CPU ↔ GPU 逐字节契约

```cpp
struct MGInstr { uvec4 h; vec4 imm; };   // 32 B
// h = (opcode, dst, a, b)；imm = 立即数 / 辅助寄存器下标
```

- `MGOp` 26 个 opcode（0..25），`MGFunc1` 15 / `MGFunc2` 17 / `MGFunc3` 10 /
  `MGProc` 12 / `MGClosure` 12 / `MGOut` 7；自检把关键枚举值逐项钉死，防止 C++ 与 GLSL 漂移。
- 寄存器文件 **64 个 vec4**；解释器的 `dst/a/b` 按 `& 63` 钳位，越界不会读穿 SSBO。
- 单图最多 **128 条指令**；`registerCount <= 64` 由 `runMaterialGraphProgramSelfTest()` 断言。
- `GpuGraphInstr` 与 `MGInstr` 用 `static_assert(sizeof == 32)` + `offsetof(imm)` 钉死同构，
  `GraphProgramStore::upload()` 直接 memcpy。
- `GpuMaterialPage` 112 → 128 B，`glm::vec4 graph` 位于偏移 112：
  `x`=指令起点、`y`=条数、`z`=closure 掩码、`w` 保留；前 112 B 布局逐字节不变。
- **非 bindless 变体**在 `#else` 分支提供恒不生效的 `execMaterialGraph()` stub 与空 `mgOut`，
  保证非 bindless 的 pbr 变体不引用 `gMat` / binding28 也能编译通过。

### 3.2 解释器插入点

`execMaterialGraph()` 在 albedo / metallic / roughness / ao / N 全部定稿之后、贴花与 F0/光照之前调用；
`mgOutValid[i]` 为真的槽才覆盖，`WriteOut` 未写过的槽完全不碰。emissive / alpha 在后续段按同一
`mgOutValid` 判据延后覆盖，避免被中间计算覆盖掉。

---

## 4. 节点能力：111 个，逐类落地

Unit-1 的 81 个（13 基线 + 68 个数学/向量/颜色/程序纹理/输入节点）保持不变；P4 新增 30 个：

| 类别 | 节点键 | 语义 |
|---|---|---|
| Shader closure（9） | `PrincipledBsdf` `GlossyBsdf` `GlassBsdf` `TranslucentBsdf` `ToonBsdf` `EmissionBsdf` `HoldoutBsdf` `MixShader` `AddShader` | `MGClosure` 分派，折算成对 7 个输出槽的覆盖（Glass 半透明、Toon 复用 shadingModel、Mix/Add 参数混合） |
| Volume（3） | `VolumeAbsorption` `VolumeScatter` `PrincipledVolume` | Beer–Lambert 吸收 + 自发光 / 半透明表面近似 |
| World / Light（3） | `Background` `LightPath` `Aov` | 颜色 × 强度接 Emissive、4 路光线旗标、AOV 值传递 |
| Attribute（1） | `Attribute` | 名字白名单 → UV/UV2/顶点色/世界坐标/法线/切线/视线 |
| 曲线/色带资产（3） | `CurveAsset` `RgbCurveAsset` `ColorRampAsset` | `MGOp::Curve` 4 控制点分段线性插值 |
| Switch 变体（2） | `MenuSwitchVec3` `IndexSwitchColor` | `MGOp::Switch` 4 选 1 |
| 环境纹理（5） | `EnvironmentTexture` `IesTexture` `SkyTexture` `MagicTexture` `GaborTexture` | `MGProc` 12 个解析式程序纹理，UV/Scale 驱动 |
| 子图/脚本（4） | `GroupNode` `ScriptNode` `GroupInput` `GroupOutput` | 编译期内联 + 受限表达式编译 |

**诚实标注的近似**：没有路径追踪闭包、没有体积步进与相位函数积分、AOV 不写额外 MRT、
Environment/IES/Sky 是解析式而非真实 HDR/光度文件、通用 Attribute 不新增顶点通道。

---

## 5. Node Group 与 Script（原 P4 边界的突破方式）

### 5.1 子图：编译期递归内联，不是运行时 call

`GroupNode.params[0].s` 以 `{` 开头表示内联子图 JSON，否则作为资产路径交给
`MGSubgraphResolver`。展开规则：`GroupInput` 输出端口 p ↔ 组的第 p 个输入，
`GroupOutput` 输入端口 p ↔ 组的第 p 个输出，这两个接口节点展开后一律消除。

安全边界：最大嵌套 **8 层**、子图 digest 栈**循环检测**、展开后节点数不超过 `kMaxNodes`；
子图 digest → 平坦片段有缓存，同一子图被多个 `GroupNode` 引用只展开一次。
自检 `MGRAPH-GROUP-SUMMARY pass=13 fail=0`。

### 5.2 Script：受限表达式 → VM 指令

不是 OSL 运行时编译器。支持字面量（`0.25` / `1e-3` / `pi` / `e`）、`a b c` 三个输入变量、
`+ - * / % ^` / 比较 / `&& || !` / `?:` 三元、以及函数白名单
（`sin cos tan abs sqrt floor ceil fract sign exp log min max pow mod step dot cross distance reflect
clamp mix lerp smoothstep length normalize vec3`）。

安全边界：源码 ≤ 512 字符、token ≤ 192、嵌套 ≤ 24、标识符必须白名单、只接受单个表达式、
无赋值 / 无循环 / 无副作用 / 不访问内存。编译结果直接是 `MGInstr`，自检
`MGRAPH-SCRIPT-SUMMARY pass=15 fail=0`。

---

## 6. 运行时接线与用法

```
编辑器当前图
  └─ compileGraphToProgram()        → MGProgram（≤128 条指令）
       └─ GraphProgramStore::upload()→ set0/binding28 SSBO，返回 slot
            └─ Renderer::bindGraphToMaterial() / setActiveGraphProgram()
                 └─ gMat.graph = (slot, count, mask, 0)
                      └─ pbr.frag::execMaterialGraph() → mgOut[7] → albedo/…/alpha
```

- **面板**：`Apply to GPU` 编图并设为活动程序；`Clear GPU` 清空活动图，回到基线。
  日志锚点 `MG-APPLY` / `MG-GPU-CLEAR` / `MATGRAPH-GPU-APPLY slot=… nodes=… digest=…`。
- **命令**：`material.graph.apply`，参数 `graph`（整图 JSON）/ `path`（`.mg.json` 相对路径）/
  `clear`（true 解绑）/ `dryRun`；返回 `slot` / `instructions` / `digest` / `nodes` / `active`，
  且 `spv=false`。
- **缓存**：`GraphProgramStore::m_slots` 是**实例成员**，同一 digest 原地覆盖，避免 Renderer 重建后
  把新 buffer 的偏移当成旧 slot（这个坑本轮已修）。
- **i18n**：四个 GPU 按钮/状态文案走 `TR()` 并进 `ZhTable.cpp`，译文只用图集已有字符，
  不重烤 SDF 图集。

---

## 7. 关 = 基线的三层证据

1. `graph.y == 0` → `execMaterialGraph()` 第一行 `if (count <= 0) return;`，64 个寄存器一个都不碰；
2. `mgOutValid[7]` 初值全 false，7 段覆盖条件全不成立；所有既有材质量按原路径参与 BRDF；
3. 非 bindless 变体走 `#else` stub；`common.glsl` 零改动；185 份 spv 数量恒定，只因
   `pbr.frag` 新增通用代码而重编了 60 份 `pbr.bindless.k*.frag.spv`。

---

## 8. 验证结果（2026-11-25）

| 项目 | 结果 |
|---|---|
| 全目标构建 | `BUILD_RC=0`（VennEditor / Game / Launcher / AssetC 全部链接成功） |
| CTest | **8/8 Passed** |
| `--selftest=p2` 默认 + `MYVK_MATERIAL_GRAPH_P2=1` | 两种 env 均 `P2-TOTAL fail=0 modules=9`，`*-TOTAL` 恰好 10 行 |
| 纯 CPU 自检 | P0 73/0、P1 49/0、P2 492/0、**P4 43/0**、**GROUP 13/0**、**SCRIPT 15/0**、MGEDIT 18/0 |
| `verify_material_graph_p2.py` A~F | `MGRAPHP2-TOTAL pass=63 fail=0` |
| 五项静态闸门 | feature_surface / regression_map / component_schema / font_coverage / i18n_coverage 全 PASS；runner 自检 38/0 |
| 185 个 `.spv` | 与新基线逐位一致；canonical `digest-of-digests=9167685ef81c1749` |
| `--all` 196 例 | **按既有决策未启动**；`--explain` 显示 `pbr.frag` / `Renderer.*` 等横切文件标为全量影响，改跑定点回归（见下） |

### 8.1 spv 基线重生成说明

基线文件 `docs/evidence/p2_spv_baseline.json` 按唯一权威口径重生成：
「按文件名升序，对每项拼 `key=hash\n` 后取 SHA-256，截前 16 位十六进制」。

| 阶段 | canonical | 说明 |
|---|---|---|
| Unit-1 基线 | `30eb3d10eeb6126d` | 185 份 spv 全未变 |
| P4 首轮 | `8de142d012b7035c` | VM 首次接入 `pbr.frag` |
| **P4 终版（本轮）** | **`9167685ef81c1749`** | GLSL 解释器定稿后，60 份 `pbr.bindless.k*.frag.spv` 再变 |

三个引用点已同步：`tools/verify_material_graph_p2.py` 的 `CANONICAL_DIGEST` 与 C4 判据、
`docs/material_editor_design_2026-11-23.md` §C1、`docs/material_editor_p2_2026-11-24.md` §5。

### 8.2 定点回归

`run_regression.py --no-cache --timeout 300` 显式点名与本次渲染核心改动直接相关的 **10 个用例**：

| 批次 | 用例 | 结果 |
|---|---|---|
| 前半段（`build/_p4_targeted_regression.log`） | `verify_bindless`、`verify_material_page`、`verify_shader_variants`、`verify_textures`、`verify_pom` | 5/5 PASS（42.4s / 57.1s / 59.1s / 71.9s / 139.7s） |
| 后半段（`build/_p4_targeted_regression_tail.log`） | `verify_material_roundtrip`、`verify_material_chips`、`verify_engine_p2`、`verify_i18n_coverage` | 4/4 PASS（35.8s / 22.8s / 5.5s / 1.3s） |
| 同上 | `verify_ui2` | 批量轮 1 项红：`ui.enabled=0 时也能正常启动`；**直接单跑 `tools/verify_ui2.py` = `结果: PASS`，再经 `run_regression.py --no-cache --timeout 300 verify_ui2` 单跑 = PASS（121.0s）**，判为 GUI 启动时序偶发，与本轮改动无关 |

说明：`verify_ui2` 的 B 组会再启动一次 `MYVK_UI=0` 的编辑器并等 `UI2-CAPS` 日志，批量串行跑时窗口创建偶发超时；
其余 H 组（按钮上屏 / 点击命中 / SDF 字体覆盖）在该轮全 PASS，且两种单跑方式全项通过。这是本轮**唯一**的非绿项，
属于环境性抖动，不改动判据、不放宽阈值。两次单跑日志分别见
`E:\code\cpp\_venn_verify\_regression\verify_ui2.log` 与 `runs/20261125-112536-37188/verify_ui2.log`。

### 8.3 收尾复核时修掉的三处（2026-11-25 最后一轮）

全目标构建暴露了三个本轮新增文件的编译告警，以及一处自检名不副实，已一并修掉并重编译复验：

| 位置 | 问题 | 处理 |
|---|---|---|
| `MaterialGraphScript.cpp` `CpuVm::run()` | `i.dst` 是 `uint32_t`，`i.dst >= 0` 恒真且触发 `-Wsign-compare` | 改为 `if (i.dst < reg.size())`，语义不变 |
| `MaterialGraphProgram.cpp` | `valueScalar()` 定义但从未使用（`-Wunused-function`） | 删除死代码 |
| `MaterialGraphProgram.cpp` 自检第 3 组 | 注释写「含 varying 的图」，实际却用 `ConstScalar` 驱动 `MathSine`，`UvMap` 建了没接（`-Wunused-variable`），根本没覆盖不可折叠路径 | 改成真链 `UvMap → NoiseTexture.uv → fac → MathSine → Roughness`，并新增断言校验 program 里确实出现 `InUv` 与 `Procedural` |

因此 P4 自检断言数 **41 → 43**，重新构建后三种告警全部消失，`MGRAPH-P4-SUMMARY pass=43 fail=0`；
`pbr.frag` 只改注释，120 份 pbr spv 重编后字节不变，canonical 仍是 `9167685ef81c1749`。

---

## 9. 仍未做与后续建议

1. **`.vmat` v2 / AssetC 烘焙 / DDC**：目前图只在编辑器会话内编译并上传，未把 `MGProgram`
   序列化成资产，也未做跨会话缓存。
2. **顶点位移**：`VertexOffset` 在片元 VM 里只能做值传递，需要 `water.vert` 式的独立顶点 hook。
3. **真实 OSL / 体积传输 / 环境资源**：现在都是表面近似与解析式程序纹理，接 HDR/IES 资源后可升级。
4. **196 例 `--all`**：`pbr.frag` 与 `Renderer.*` 是横切文件，影响分析标为全量；本轮按既有决策
   未启动，若后续要给出「零回归」的完整结论，需单独授权跑完 196 例。
5. **多层材质混合 / 自定义 attribute / 任意手写 GLSL**：仍被固定语义槽页表与安全边界挡住。

---

## 10. 本轮文件清单

**新增**：`engine/material/MaterialGraphProgram.{h,cpp}`、
`engine/material/MaterialGraphGroup.{h,cpp}`、`engine/material/MaterialGraphScript.{h,cpp}`、
`engine/render/GraphProgramStore.{h,cpp}`、`docs/material_editor_p4_2026-11-25.md`。

**修改**：`engine/material/MaterialNodeRegistry.h`（111 节点）、`MaterialGraphEdit.{h,cpp}`、
`MaterialGraphCompile.{h,cpp}`、`engine/render/Bindless.{h,cpp}`、`Renderer.{h,cpp}`、
`assets/shaders/pbr.frag`、`editor/AgentCommands.cpp`、`EditorApp.{h,cpp}`、
`EditorContext.h`、`MaterialGraphPanel.{h,cpp}`、`EngineP2SelfTest.cpp`、
`engine/i18n/ZhTable.cpp`、`tools/verify_material_graph_p2.py`、
`tools/run_regression.py`（TRIGGERS）、`docs/evidence/p2_spv_baseline.json`，
以及本节的四份配套文档。
