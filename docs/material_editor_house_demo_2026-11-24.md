# 材质编辑器案例 · 小屋场景（2026-11-24）

> 目标：用当前 `venn` 引擎的材质编辑器，一步步搭一个可观察的小场景：
> **屋内**有一张大理石小圆桌、两张木质长椅、木质地板、白色粉刷内墙；
> **屋外**墙是水泥材质。每一步都有截图，便于对照学习。

---

## 0 · 先看最终效果

![最终室内概览](screenshots/material_editor_house_demo/05_stage4_wooden_benches.png)

![最终特写：大理石桌面 / 木椅 / 木地板](screenshots/material_editor_house_demo/11_final_closeup.png)

![屋外视角：水泥外墙](screenshots/material_editor_house_demo/12_final_exterior_cement.png)

三张图分别回答三个问题：

1. 整体关系对不对（桌椅位置、房间比例）；
2. 材质细节对不对（大理石纹、木纹、地板拼缝）；
3. 内外墙材质是否真的分开（白灰内墙 vs 水泥外墙）。

---

## 1 · 本案例用到的引擎能力

### 1.1 材质编辑器现状

当前材质编辑器是 P1 可编辑版本：

- 一个 `.vmat` 被拆成 **13 个常量节点 + 1 个 Output 节点**，连线固定；
- 节点图只负责「参数化」，并把 13 个槽折叠回 `.vmat`；
- `Compile path` 显示 `FoldToParams`，表示**没有生成 GLSL、没有产出 `.spv`**；
- 左侧节点库里的 Add / Multiply / Lerp / Fresnel / Noise 是 P2 运算节点，默认灰显；只有设置
  `MYVK_MATERIAL_GRAPH_P2=1` 才会开放。本案例不需要它们。

因此本案例的材质工作是：**贴图（albedo）+ 标量参数（metallic / roughness / baseColor）**，
这正是当前材质编辑器最直接、零渲染风险的用法。

### 1.2 几何能力

场景用引擎内置图元，不依赖外部模型：

| 形状 | scene JSON 里的 `mesh.shape` | 说明 |
| --- | --- | --- |
| 立方体 | `cube` | 地板、墙体、椅面、椅背、椅腿；用 transform.scale 拉尺寸 |
| 平面 | `plane` | 本案例没用，避免与地板立方体 z-fighting |
| 圆柱 | `cylinder` | 圆桌桌面、桌腿、底座 |

⚠ 内置圆柱的 `size` 语义是**半径**，生成高度是 `2 × size`。所以要做「半径 0.75 m、厚 0.1 m」的桌面，
写法是 `mesh.size=1` + `transform.scale=(0.75, 0.75, 0.05)`，而不是把 size 当直径。

### 1.3 内外墙为什么要两层

内置立方体六个面共用一个材质。要同时得到「屋内白墙、屋外水泥墙」，案例采用：

- 外层水泥墙：厚 `0.30 m`；
- 内层白灰板：厚 `0.06 m`，向内偏移约 `0.17 m` 贴在水泥墙内表面。

从屋内看是白墙，从屋外看是水泥墙；不需要给立方体单面分配材质。

---

## 2 · 资产与复现命令

### 2.1 生成资产

```bash
cd /e/code/cpp/venn-engin
PY="C:/Users/v_lweiili/AppData/Local/Programs/Python/Python312/python.exe"
"$PY" tools/gen_material_editor_house_demo.py
```

脚本会生成：

- `assets/textures/materials/tutorial_house/*.png`：5 张确定性程序化贴图（大理石 / 木地板 / 木椅 / 白灰 / 水泥）；
- `assets/data/tutorial_house/materials/*.vmat`：5 个材质，每个都带 `albedo` 贴图与 roughness；
- `assets/scenes/tutorial_house/stage*.json`：分阶段场景；
- `assets/scenes/tutorial_house/house_demo*.json`：最终室内 / 特写 / 屋外视角。

> 材质刻意放在 `assets/data/tutorial_house/materials/`，而不是 `assets/materials/`：
> 后者被 P0/P1 专项钉死为「14 个 `.vmat` 且工作树无新增」，新增案例材质会把既有判据拉红。
> `assets/data/` 会被构建期整目录复制到 `build/bin/assets/`，运行时路径照常解析。

然后用一次全目标构建把新资产复制进 `build/bin/assets/`：

```bash
VENN_VS_DIR="C:\Program Files\Microsoft Visual Studio\2022\Professional" cmd //c "msvc-build.cmd build"
```

### 2.2 截图命令模板

场景截图：

```bash
"$PY" tools/capture_scene_demo.py \
  --scene assets/scenes/tutorial_house/stage1_floor.json \
  --out docs/screenshots/material_editor_house_demo/02_stage1_wood_floor.png
```

材质编辑器截图（ `--node-y` 控制点中哪个常量节点，230=BaseColor，345=Roughness）：

```bash
"$PY" tools/capture_matgraph_demo.py \
  --material data/tutorial_house/materials/marble.vmat \
  --out docs/screenshots/material_editor_house_demo/06_material_editor_marble.png \
  --node-y 230
```

两个脚本都走**真实 Editor 进程 + PrintWindow**，不是离线渲染的示意图。

---

## 3 · 分步实现

### 第 0 步：从空场景开始

![步骤0：空场景](screenshots/material_editor_house_demo/01_stage0_empty.png)

场景文件：`assets/scenes/tutorial_house/stage0_empty.json`

只有一盏方向光和相机，Hierarchy 里 1 个实体。视口里只有默认栅格与天空。
这一步的作用是确认「后面出现的每个东西都是我们显式加的」。

---

### 第 1 步：木地板

![步骤1：木地板](screenshots/material_editor_house_demo/02_stage1_wood_floor.png)

场景文件：`stage1_floor.json`（1 个实体）

- 几何：`cube`，scale `(8.2, 6.2, 0.12)`，中心 z = `-0.06`，所以上表面正好落在 z = 0；
- 材质：`data/tutorial_house/materials/wood_floor.vmat`；
- 贴图：程序化生成横向木板、错缝、木纹；`roughness=0.62`，`metallic=0`。

观察点：地板有明显板缝，且没有栅格穿过地板（栅格仍在地板外侧）。

---

### 第 2 步：白灰内墙 + 水泥外墙

![步骤2：墙体](screenshots/material_editor_house_demo/03_stage2_walls.png)

场景文件：`stage2_walls.json`（8 个实体：1 地板 + 6 墙 + 1 灯）

新增三面墙（前面留空当「剖切面」，方便看屋里）：

| 位置 | 外层（水泥） | 内层（白灰） |
| --- | --- | --- |
| 后墙 y≈+3.05 | `Wall_Outer_Back` | `Wall_Inner_Back` |
| 左墙 x≈-4.05 | `Wall_Outer_Left` | `Wall_Inner_Left` |
| 右墙 x≈+4.05 | `Wall_Outer_Right` | `Wall_Inner_Right` |

从室内看是白色粉刷墙；从屋外看是水泥墙（见第 6 步截图）。

材质参数：

- 白灰：`white_plaster.vmat`，baseColor 近白，`roughness=0.92`；
- 水泥：`cement.vmat`，灰色斑点 noise，`roughness=0.95`。

---

### 第 3 步：大理石小圆桌

![步骤3：圆桌](screenshots/material_editor_house_demo/04_stage3_marble_table.png)

场景文件：`stage3_table.json`（11 个实体）

三块圆柱：

| 部件 | 中心 z | scale | 作用 |
| --- | --- | --- | --- |
| `Table_Top_Marble` | 0.76 | `(0.75, 0.75, 0.05)` | 桌面，半径 0.75 m、厚 0.1 m |
| `Table_Pedestal_Marble` | 0.36 | `(0.12, 0.12, 0.35)` | 桌腿 |
| `Table_Base_Marble` | 0.03 | `(0.32, 0.32, 0.03)` | 底座 |

材质：`marble.vmat`，白底灰脉，`roughness=0.18`（比木地板更光滑）。

观察点：桌面在灯光下有清晰高光，石纹可见；桌腿没有穿过桌面。

---

### 第 4 步：两张木质长椅

![步骤4：长椅（最终室内）](screenshots/material_editor_house_demo/05_stage4_wooden_benches.png)

场景文件：`stage4_benches.json` / 最终 `house_demo.json`（19 个实体）

每张椅子 5 块：椅面、椅背、两条腿，左右各一张（x = ±1.55）。
材质统一用 `wood_bench.vmat`，但贴图比地板偏暖、木纹方向不同，便于区分「地板木」与「家具木」。

到这里，用户要求的五类材质全部到位：

| 需求 | 材质文件 | 截图 |
| --- | --- | --- |
| 大理石圆桌 | `marble.vmat` | 第 3 步 / 第 6 步 |
| 木质长椅 ×2 | `wood_bench.vmat` | 第 4 步 |
| 木质地板 | `wood_floor.vmat` | 第 1 步 |
| 白色粉刷内墙 | `white_plaster.vmat` | 第 2 步 |
| 水泥外墙 | `cement.vmat` | 第 6 步 |

---

### 第 5 步：在材质编辑器里逐个确认材质

这一组截图打开的就是**真正的材质编辑器面板**，不是属性面板。

#### 5.1 大理石

![材质编辑器：大理石](screenshots/material_editor_house_demo/06_material_editor_marble.png)

- 左侧节点库：5 个可编辑常量节点；Add/Multiply 等显示 `(P2)` 并灰显；Vertex Offset 显示 `(P4)`；
- 中间画布：13 个常量节点连到 Output 的 13 个槽；
- 右侧 Properties：`Compile path: FoldToParams`、`Validation: Valid`、`Digest`；
- 已经点中第一个节点，Node properties 显示 `ConstColor #1` 的 `Value` 色块，可以直接改 BaseColor。

#### 5.2 木地板

![材质编辑器：木地板](screenshots/material_editor_house_demo/07_material_editor_wood_floor.png)

点中的是第 3 个常量节点（Roughness），Node properties 出现数值滑条，当前值 `0.6200`。
这就是「在材质编辑器里调 roughness」的实际入口。

#### 5.3 白色内墙

![材质编辑器：白色内墙](screenshots/material_editor_house_demo/08_material_editor_white_plaster.png)

BaseColor 节点接近白色；Roughness 较高（0.92），符合粉刷墙的漫反射观感。

#### 5.4 水泥外墙

![材质编辑器：水泥外墙](screenshots/material_editor_house_demo/09_material_editor_cement.png)

同样选中 Roughness 节点；水泥的 `roughness=0.95`，比白灰墙更粗糙，采样贴图是灰色斑点噪声。

#### 5.5 木椅

![材质编辑器：木椅](screenshots/material_editor_house_demo/10_material_editor_wood_bench.png)

木椅贴图与地板分开，roughness 介于大理石与水泥之间（0.50）。

> 共同观察：`Compile path` 都是 `FoldToParams`。说明这些材质的修改会折叠回 `.vmat` 参数，
> 不生成 GLSL、不改变任何 `.spv` —— 这也是当前案例零渲染风险的原因。

---

### 第 6 步：最终观察视角

#### 6.1 室内特写

![最终特写](screenshots/material_editor_house_demo/11_final_closeup.png)

相机 eye `(0, -4.60, 2.35)`，target `(0, 0, 0.85)`。
这个机位能同时看清：大理石桌面纹路、两张椅子的木纹与靠背、地板拼缝、白色内墙。

#### 6.2 屋外水泥墙

![屋外水泥墙](screenshots/material_editor_house_demo/12_final_exterior_cement.png)

相机 eye `(6.8, 7.2, 4.8)`，从屋外后侧看。
外部两面墙呈水泥灰；从敞开的顶部能看到里面的白灰内衬和木地板，正好验证「两层墙」的做法。

---

## 4 · 可复用的学习要点

1. **材质 = 贴图 + 参数**：本案例没有写 shader，只靠 albedo 贴图和 metallic/roughness/baseColor 就区分了五种表面。
2. **贴图路径是相对 `assets/` 的**：如 `textures/materials/tutorial_house/marble_diff.png`，不要写绝对路径。
3. **圆柱 size 是半径**：用 scale 做非等比压缩，才能得到扁圆桌面。
4. **内外墙分层**：一个立方体一个材质；要双面不同材质，就用两层几何叠。
5. **材质编辑器的 13 槽**：BaseColor / Metallic / Roughness / NormalScale / AO / Emissive / AlphaCutoff /
   AlphaMode / ShadingModel / DoubleSided / Albedo / Normal / ORM。P1 节点图就是把这些槽摊成常量节点。
6. **Digest 与快回路**：改节点值会改 digest；`FoldToParams` 意味着参数回写 `.vmat`，不进编译管线。
7. **截图可复现**：所有截图都由真实 Editor 进程抓取；`capture_scene_demo.py` 会把鼠标停到视口中性位置，
   避免 ImGui 工具提示污染画面。

---

## 5 · 文件清单

```text
tools/gen_material_editor_house_demo.py        资产与分阶段场景生成器
tools/capture_scene_demo.py                    场景截图（自动停放鼠标）
tools/capture_matgraph_demo.py                 材质编辑器截图（可点节点）

assets/textures/materials/tutorial_house/       5 张程序化贴图
assets/data/tutorial_house/materials/                5 个 .vmat
assets/scenes/tutorial_house/                   7 份场景（stage0~4 + 室内/特写/屋外）

docs/screenshots/material_editor_house_demo/    12 张分步截图
```

---

## 6 · 边界说明

- 本案例是**离线/参数化材质演示**：没有修改 `pbr.frag`、没有生成 `.spv`、没有启用 P2 运算节点。
- 如果下一步要做「节点图真正生成 GLSL 并在运行时生效」，需要 Unit-2 的 `pbr.frag` hook、
  页表扩容与 `.vmat v2`，这属于另一轮需要单独授权的工作。
