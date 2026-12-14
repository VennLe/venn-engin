# 材质编辑器：Blender 节点对齐与内联数值控件（2026-11-24）

## 1. 本次改动的一句话

材质节点库分两步补齐：**13 → 81**（Unit-1，新增 68 个）覆盖 Blender Shader Editor 常用的一元/二元数学、布尔、向量、颜色、程序纹理、输入节点，以及原先暂缓清单里**不需要新 shader 资源就能落地**的 UV Map、Vertex Color、Light Falloff、四色标 Ramp、四控制点曲线与 Float 型 Switch；**81 → 111**（2026-11-25 P4，新增 30 个）把 Shader/Closure、Volume、World、通用 Attribute、曲线资产、环境/IES/天空纹理、Node Group 与 Script 全部接入，并由 GPU 指令流 VM 真正进入像素。同时把节点上的浮点参数改成 **滑条 + 可直接键入的浮点数框**，未连线输入不再需要单独创建一个 Value/Constant 节点。

> 参考口径：Blender 5.3 Manual — Shader Nodes / Input / Output / Shader / Texture / Color / Utilities（`docs.blender.org`，2026-11-24 访问）。
>
> **状态更新（2026-11-25）**：本文档 §2/§5 记录的是 Unit-1 当时的边界与暂缓清单；用户随后授权「完成未实现部分并加以完善」，P4 已全量接入。落地细节、像素链路、验证与基线见 `docs/material_editor_p4_2026-11-25.md`。

---

## 2. 边界先说清楚

这次仍然严格落在 P2 / Unit-1 的既有边界内：

| 项目 | 状态 |
|---|---|
| `MYVK_MATERIAL_GRAPH_P2=1` | 新节点在节点库中才可选；默认 P1 仍只有 5 个常量节点 |
| P0 / P1 判据 | 未改；`classifyGraph()` 默认仍恒 `FoldToParams` |
| `assets/materials/` 14 项断言 | 未改；没有新增或改写任何 `.vmat` |
| `pbr.frag` / `common.glsl` / 页表 / `--all` 196 例 | **Unit-1 当时**未触碰；185 个 `.spv` 逐位一致 |
| 实际像素生效路径 | **Unit-1 当时**只有可常量折叠的节点通过 `foldP2GraphToParams()` 写回 13 个既有参数；程序纹理/几何/varying 节点只产出 GLSL 预览 |

所以在 Unit-1 这一轮是「节点能力与交互补齐」，不是偷偷把 Unit-2 做掉。

> **P4 授权后的变化（2026-11-25）**：`pbr.frag` 已加入通用材质图解释器（set0/binding28 SSBO），`GpuMaterialPage` 112 → 128 B 追加 `vec4 graph`，60 份 `pbr.bindless.k*.frag.spv` 重编并按同一 canonical 口径更新基线（新摘要 `9167685ef81c1749`）；`common.glsl` 仍零改动，`--all` 196 例仍未启动。非 bindless 路径保留恒不生效的 stub，且 `graph.y == 0` 时解释器整段短路，所以「关 = 基线」仍成立。

---

## 3. 新增的 68 个节点

### 3.1 输入 / 常量（3）

| 引擎键 | Blender 对应 | 输出 |
|---|---|---|
| `ConstVec2` | Value / Vector（二维形态） | `Vec2` |
| `TextureCoordinate` | Texture Coordinate | `UV`, `Position`, `Normal` |
| `Geometry` | Geometry | `Position`, `Normal`, `View` |

### 3.2 数学 / 布尔（30）

| 引擎键 | Blender 对应 | 输入默认值要点 |
|---|---|---|
| `MathAdd` | Math: Add | A=0, B=0 |
| `MathSubtract` | Math: Subtract | A=0, B=0 |
| `MathMultiply` | Math: Multiply | A=0, B=1 |
| `MathDivide` | Math: Divide | A=0, B=1 |
| `MathPower` | Math: Power | Base=0, Exponent=2 |
| `MathSqrt` | Math: Square Root | Value=0 |
| `MathAbs` | Math: Absolute | Value=0 |
| `MathMin` / `MathMax` | Math: Minimum / Maximum | A=0, B=1 |
| `MathClamp` | Math: Clamp | Value=0, Min=0, Max=1 |
| `MathFloor` / `MathCeil` / `MathRound` | Math: Floor / Ceil / Round | Value=0 |
| `MathModulo` | Math: Modulo | Value=0, Divisor=1 |
| `MathSine` / `MathCosine` / `MathTangent` | Math: Sine / Cosine / Tangent | Value=0 |
| `MathLog` / `MathExp` | Math: Logarithm / Exponential | Value=1 / 0 |
| `MathSign` | Math: Sign | Value=0 |
| `MathStep` | Math: Step | Edge=0, Value=0 |
| `MathSmoothstep` | Math: Smoothstep | Edge0=0, Edge1=1, Value=0.5 |
| `MathMix` | Math: Mix | A=0, B=1, Factor=0.5 |
| `MathMapRange` | Map Range | 0..1 → 0..1 |
| `MathLessThan` / `MathGreaterThan` | Math: Less Than / Greater Than | A/B 数值比较 |
| `MathCompare` | Math: Compare | Epsilon=0.001 |
| `BooleanAnd` / `BooleanOr` / `BooleanNot` | Boolean Math | Bool 输入 |

这些节点全部可以直接在节点属性面板里改数值；未连线的输入端口就取这个数值。

### 3.3 向量（13）

`VectorAdd`、`VectorSubtract`、`VectorMultiply`、`VectorScale`、`VectorDot`、`VectorCross`、`VectorLength`、`VectorDistance`、`VectorNormalize`、`VectorReflect`、`CombineXYZ`、`SeparateXYZ`、`VectorMix`。

对应 Blender 的 Vector Math / Combine XYZ / Separate XYZ / Mix Vector。`SeparateXYZ` 的 X/Y/Z 是三个独立输出端口，GLSL 里分别是 `*_x`、`*_y`、`*_z`，不会互相覆盖。

### 3.4 颜色（7）

`ColorMix`、`ColorRamp`、`BrightContrast`、`Gamma`、`InvertColor`、`HueSaturation`、`RgbToBw`。

对应 Blender 的 Mix Color / Color Ramp / Brightness-Contrast / Gamma / Invert Color / Hue-Saturation-Value / RGB to BW。颜色端口用颜色拾取控件；Fac / Factor / Gamma 等数值端口用滑条 + 输入框。

### 3.5 程序纹理（7）

`NoiseTexture`、`CheckerTexture`、`GradientTexture`、`WaveTexture`、`VoronoiTexture`、`WhiteNoiseTexture`、`BrickTexture`。

每个节点输出 `Color` 与 `Fac` 两个端口。GLSL 生成时按需注入一组纯函数辅助片段（`mgNoise2`、`mgPalette`、`mgHash21`、`mgRgb2Hsv`、`mgHsv2Rgb`、`mgFmod`），**不声明任何新的 descriptor set / binding / `layout()`**。

### 3.6 从“暂缓清单”里安全落地的 8 个

| 引擎键 | Blender 对应 | 说明 |
|---|---|---|
| `UvMap` | UV Map | 直接读 `vUV`，不新增 attribute 通道 |
| `VertexColor` | Color Attribute / Vertex Color | 直接读 `vColor`（pbr.frag 已有 location 3） |
| `LightFalloff` | Light Falloff | Constant / Linear / Quadratic 三路输出，纯数学 |
| `ColorRampMulti` | Color Ramp（4 色标） | Fac + 4 个颜色 + 3 个位置，全部内联可调 |
| `FloatCurve` | Float Curve（4 控制点） | 值域 0..1，线性插值 |
| `RgbCurve` | RGB Curve（4 控制点） | 每个控制点一个 Vec3 |
| `MenuSwitchFloat` | Menu Switch（Float 变体） | 4 路 Float + Switch 选择端口 |
| `IndexSwitchFloat` | Index Switch（Float 变体） | 同上，端口标签按索引给出 |

这些节点在 **Unit-1** 是 **P2 opt-in**，只产出 GLSL 预览或折叠回既有 13 个参数；当时没有改 `pbr.frag`、页表或 `.spv`。P4 之后，同一批节点除快回路外还可以由 `compileGraphToProgram()` 编成 VM 指令流进入像素。

---

## 4. 数值交互：参照 Blender 的“数字框”而不是“数值节点”

Blender 的数字框有两种常见形态：带彩色背景的滑条（软限制内拖动），以及可键盘直接输入精确浮点数的输入框（允许更大范围，仍受硬限制约束）。本次按这个口径改造 `MaterialGraphPanel::drawPropertyEditor()`：

1. 选中任意节点后，属性面板逐个列出该节点的输入参数；
2. 浮点参数显示 `SliderFloat`（软范围）与 `InputFloat`（精确输入）两件事；
3. 软范围按语义给出，例如 `Factor/Fac/Min/Max` 为 0..1、`Scale/Detail/Gamma` 为 0..16，而键盘输入不受软范围钳制；
4. `Vec2` / 非颜色 `Vec3` 用 `DragFloatN` + `InputFloatN`；颜色仍用 `ColorEdit3/4`；
5. 写入统一走 `setNodeParamAt(g, id, index, value)`，每个参数有独立撤销记录。

因此：

- 想让粗糙度等于 `0.37`：直接选中常量节点并键入 `0.37`，不需要新建节点；
- 想让 `MathMultiply` 计算 `0.25 × 0.5`：直接在节点上把 A/B 两个数字框改成 `0.25` / `0.5`，输出会常量折叠回 `.vmat` 的 `metallic=0.125`；
- 旧图中的 `ConstScalar` / `ConstVec3` 完全兼容，P1 行为不变。

### 4.1 本轮复核修正的语义问题

逐项核对“文档声明”与“实际代码”后，修掉了这些真问题：

| 问题 | 修正 |
|---|---|
| `MathStep` 生成了三参数 `step(edge0, edge1, value)` | 按 Blender 的两端口 `step(Edge, Value)` 发射 |
| `MathSmoothstep` CPU 折叠把 Edge0/Edge1/Value 顺序写反 | 折叠结果与 GLSL `smoothstep()` 一致，默认值折叠为 0.5 |
| `BrightContrast` 的 Bright / Contrast 端口在折叠时对调 | 现在 Bright 是加量、Contrast 是缩放，CPU 与 GLSL 同源 |
| `MathPower` 负底数在 CPU 与 GLSL 上结果不同 | CPU 同样先 `max(base, 0)` |
| `MathModulo` CPU `fmod` 与 GLSL `mod` 语义不同 | GLSL 改走 `mgFmod()`，与 CPU 对齐 |
| `Geometry.View` 引用了不存在的 `cameraPosition` | 改为 pbr.frag 已有的 `ubo.camPos.xyz` |
| `NoiseTexture.Detail` 是死参数 | Detail 现在驱动第二层 octave |
| `ConstVec2` 默认参数为空 | 现在带一个 Vec2 内联参数 |
| `ColorMix` 的 A/B 用向量输入框而非颜色拾取 | 归入颜色控件 |

此外新增了一个机械审计：68 个新增节点全部检查端口/默认参数数量、GLSL 发射；其中 54 个单输出内联节点检查折叠回参数。

---

## 5. P4 全量接入后的实现状态（2026-11-25 更新）

原 §5 的暂缓清单已按用户「完成未实现部分并加以完善」的要求逐项落地。节点表 **81 → 111**，下表给出每一类的实际落点与**仍然存在的语义取舍**（不假装做到 Blender 同等物理精度）：

| Blender 类别 | 引擎节点 | 实现方式 | 仍存的取舍 |
|---|---|---|---|
| Shader / Closure | `PrincipledBsdf`、`GlossyBsdf`、`GlassBsdf`、`TranslucentBsdf`、`ToonBsdf`、`EmissionBsdf`、`HoldoutBsdf`、`MixShader`、`AddShader` | `MGClosure` 12 个分派号，把 BSDF 语义折算成对 7 个输出槽的覆盖 | 不是路径追踪闭包：Glass 走半透明近似、Toon 复用 shadingModel 分支、Mix/Add 按参数混合，不做多重重要性采样 |
| Volume | `VolumeAbsorption`、`VolumeScatter`、`PrincipledVolume` | Beer–Lambert 吸收 + 自发光/半透明近似写 `mgOut[0/3/6]` | 无体积步进 / 相位函数积分，是单像素表面近似，不是真体渲染 |
| Light / World | `Background`、`LightPath`、`Aov` | Background = 颜色 × 强度接 Emissive；LightPath 给 4 路布尔旗标；AOV 作为值传递 | 无真实光线类型查询；单 MRT 片元 VM 下 AOV 不写额外 render target |
| 通用 Attribute | `Attribute` | 名字白名单映射到已有顶点/UBO 量（UV、UV2、顶点色、世界坐标、法线、切线、视线） | 不新增顶点属性通道；任意自定义 attribute 仍不支持 |
| 高阶曲线 / 色带资产 | `CurveAsset`、`RgbCurveAsset`、`ColorRampAsset` | 曲线/Ramp 数据按内联控制点编成 `MGOp::Curve` 分段插值 | 仍是 4 控制点分段线性，未引入外部曲线资产格式 |
| Switch 变体 | `MenuSwitchVec3`、`IndexSwitchColor` | `MGOp::Switch` 4 选 1 | Shader / Material 型 Switch 仍不支持（VM 只有 vec4 寄存器） |
| Group / Script | `GroupNode`、`ScriptNode`、`GroupInput`、`GroupOutput` | 子图**编译期递归内联**（循环检测 + 深度 8 + digest 缓存）；Script 是**受限表达式语言**编成 VM 指令 | 不是 OSL 运行时编译器：源码 ≤512 字符、函数白名单、无循环/赋值/副作用 |
| 其他 Texture | `EnvironmentTexture`、`IesTexture`、`SkyTexture`、`MagicTexture`、`GaborTexture` | `MGProc` 12 个程序纹理分派，UV → 解析式颜色/Fac | 程序化生成，不加载真实 HDR / IES 光度文件；Scale/Detail 驱动第二参数 |

**仍然不做（如实列出）**：顶点位移节点（`VertexOffset` 在片元 VM 里只能做值传递）、多层材质混合（会破坏固定语义槽页表）、任意用户手写 GLSL 节点、真正的 OSL 运行时、任意自定义 attribute、真实的体积光传输与 HDR/IES 资源。

> 原 §5 的「暂缓原因」作为 Unit-1 历史记录保留在 `docs/material_editor_p2_2026-11-24.md` 与 git 历史中；本节以 P4 实际代码为准。

---

## 6. 验证命令与当前结果（2026-11-25 复验）

```bash
cd /e/code/cpp/venn-engin
cmake --build build                       # 全目标
ctest --output-on-failure                 # 在 build/ 下

# P2/P4 专项（A~F）：节点登记、逐节点审计、内联控件、折叠、spv 基线、VM 像素接入
py -3.12 tools/verify_material_graph_p2.py

# 三个既有专项零回归
py -3.12 tools/verify_material_graph_p0.py --skip-gui
py -3.12 tools/verify_material_graph_p1.py --only ABCE

# 纯 CPU 自检（默认与 P2 opt-in 两种 env）
cd build/bin && Editor.exe --selftest=p2
```

当前结果：

- `BUILD_RC=0`；`CTest 8/8 Passed`
- `MGRAPHP2-TOTAL pass=63 fail=0`（A 12 / B 16 / C 5 / D 7 / E 9 / F 8）
- `MGRAPH-SUMMARY pass=73 fail=0`、`MGRAPH-P1-SUMMARY pass=49 fail=0`、
  `MGRAPH-P2-SUMMARY pass=492 fail=0`、`MGRAPH-P4-SUMMARY pass=43 fail=0`、
  `MGRAPH-GROUP-SUMMARY pass=13 fail=0`、`MGRAPH-SCRIPT-SUMMARY pass=15 fail=0`、
  `MGEDIT-SUMMARY pass=18 fail=0`、`P2-TOTAL fail=0 modules=9`
- 五项静态闸门（`feature_surface` / `regression_map` / `component_schema` /
  `font_coverage` / `i18n_coverage`）全 PASS；`P13-RUNNER-TOTAL pass=38 fail=0`
- 185 个 `.spv` 与新基线逐位一致，canonical `9167685ef81c1749`；
  `common.glsl` 零改动；`assets/materials/` 仍是 14 项

---

## 7. P4 在编辑器里怎么用

1. 打开材质节点图面板（`Material Graph`）；默认仍是 P1 的 5 个常量节点。
2. 用 `MYVK_MATERIAL_GRAPH_P2=1` 启动即可在节点库里看到 111 个节点；数值在属性栏用滑条或输入框直接改。
3. 搭好图后点 **Apply to GPU**（`TR("Apply to GPU")`）：`materialgraph::compileGraphToProgram()`
   把图编成 `MGInstr` 指令流，`GraphProgramStore::upload()` 写入 set0/binding28 的 SSBO，
   并把「无专属 program 的材质」默认指到这段程序。命令层等价入口：
   `material.graph.apply`（`graph` 传整张图 JSON 或 `path` 传 `.mg.json`，支持 dry-run）。
4. 想回到逐像素基线点 **Clear GPU**（等价于 `material.graph.apply` 带 `clear=true`）：
   活动图清空，`gMat.graph.y = 0`，`execMaterialGraph()` 首行短路，所有寄存器都不碰。
5. 输出日志锚点：`MG-APPLY` / `MG-GPU-CLEAR` / `MATGRAPH-GPU-APPLY slot=… nodes=… digest=…`；
   命令返回 `slot` / `instructions` / `digest` / `nodes`，且 `spv=false`（永远不按图新编 spv）。

完整契约与验证证据见 `docs/material_editor_p4_2026-11-25.md`。
