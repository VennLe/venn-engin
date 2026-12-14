# 材质编辑器案例 · 封闭小屋场景（2026-11-24）

> 目标：用当前 `venn` 引擎的材质编辑器，一步步搭一个可观察的小场景：
> **屋内**有一张大理石小圆桌、两张木质长椅、木质地板、白色粉刷内墙；
> **屋外**墙是水泥材质。
> 追加要求：房间最终要是**封闭式**的；屋顶有一盏**自然白灯**；正面有一扇**带把手的黄褐色木门**。
> 每一步都有真实编辑器截图，便于对照学习。

---

## 0 · 先看最终效果

![最终封闭房间室内](screenshots/material_editor_house_demo/15_final_closed_interior.png)

![最终特写：大理石桌面 / 木椅 / 木地板](screenshots/material_editor_house_demo/11_final_closeup.png)

![屋外正面：水泥外墙、屋顶与黄褐色木门](screenshots/material_editor_house_demo/16_final_closed_exterior_door.png)

![从屋内看门：黄褐色木纹与金属把手](screenshots/material_editor_house_demo/17_final_door_inside.png)

![屋顶自然灯特写](screenshots/material_editor_house_demo/14_stage6_roof_lamp.png)

这几张图分别回答：

1. 房间是否真的封闭（四面墙 + 屋顶），室内材质是否仍然成立；
2. 大理石、木纹、地板拼缝在封闭光照下是否清楚；
3. 屋外水泥墙、屋顶与木门是否可辨；
4. 门把手是否真的做出来了，而不是一句描述；
5. 屋顶灯是不是可见灯具 + 真实点光，而不是纯贴图。

> 2026-11-24 追加：这套场景现在也是**第一人称新建工程的初始场景**，
> 启动器建完工程按 Play 就会从门内侧出生。见文末 §6。

---

## 1 · 本案例用到的引擎能力

### 1.1 材质编辑器现状

当前材质编辑器是 P1 可编辑版本：

- 一个 `.vmat` 被拆成 **13 个常量节点 + 1 个 Output 节点**，连线固定；
- 节点图只负责「参数化」，并把 13 个槽折叠回 `.vmat`；
- `Compile path` 显示 `FoldToParams`，表示**没有生成 GLSL、没有产出 `.spv`**；
- 左侧节点库里的 Add / Multiply / Lerp / Fresnel / Noise 是 P2 运算节点，默认灰显；只有设置
  `MYVK_MATERIAL_GRAPH_P2=1` 才会开放。本案例不需要它们。

因此本案例的材质工作是：**贴图（albedo）+ 标量/颜色参数（baseColor / metallic / roughness / emissive）**，
这正是当前材质编辑器最直接、零渲染风险的用法。

### 1.2 几何能力

场景用引擎内置图元，不依赖外部模型：

| 形状 | scene JSON 里的 `mesh.shape` | 说明 |
| --- | --- | --- |
| 立方体 | `cube` | 地板、墙体、屋顶、门板、门框、把手底板、椅面、椅背、椅腿 |
| 平面 | `plane` | 本案例没用，避免与地板立方体 z-fighting |
| 圆柱 | `cylinder` | 圆桌桌面、桌腿、底座；灯具圆盘 |
| 球体 | `sphere` | 门把手圆头、灯泡 |

⚠ 内置圆柱的 `size` 语义是**半径**，生成高度是 `2 × size`。所以要做「半径 0.75 m、厚 0.1 m」的桌面，
写法是 `mesh.size=1` + `transform.scale=(0.75, 0.75, 0.05)`，而不是把 size 当直径。

### 1.3 灯光能力

封闭房间不能只靠场景级方向光，所以本案例补了**实体级点光**：

```json
{
  "name": "Lamp_Natural_PointLight",
  "mesh": null,
  "material": null,
  "pointLight": {
    "color": [1.0, 0.98, 0.95],
    "intensity": 4.5,
    "range": 9.0,
    "enabled": true,
    "castsShadow": false
  }
}
```

- 颜色接近白，只有极轻的暖色，符合「自然灯」；
- `intensity=4.5`、`range=9.0` 是反复截图后定下的值：再高会把白墙和灯罩烧成一片白；
- 灯具本体是 `cylinder + sphere`，材质 `ceiling_lamp.vmat` 带弱自发光；
- 点光负责照明，自发光只负责让灯具在画面里认得出来。

### 1.4 内外墙为什么要两层

内置立方体六个面共用一个材质。要同时得到「屋内白墙、屋外水泥墙」，案例采用：

- 外层水泥墙：厚 `0.30 m`；
- 内层白灰板：厚 `0.06 m`，向内偏移约 `0.17 m` 贴在水泥墙内表面。

前墙也用同样做法，但为了放门，拆成**左柱 + 右柱 + 门楣**三段；门洞里放黄褐色木门。

---

## 2 · 资产与复现命令

### 2.1 生成资产

```bash
cd /e/code/cpp/venn-engin
PY="C:/Users/v_lweiili/AppData/Local/Programs/Python/Python312/python.exe"
"$PY" tools/gen_material_editor_house_demo.py
```

脚本会生成：

- `assets/textures/materials/tutorial_house/*.png`：**8 张**确定性程序化贴图；
  大理石 / 木地板 / 木椅 / 白灰 / 水泥 / **黄褐木门 / 门把手 / 灯罩**；
- `assets/data/tutorial_house/materials/*.vmat`：**8 个材质**；
- `assets/scenes/tutorial_house/*.json`：**13 份场景**（stage0~6 + 6 个观察视角）；
- 新增场景：`stage5_closed_door.json`、`stage6_roof_lamp.json`、
  `house_demo_exterior_rear.json`、`house_demo_door_inside.json`、`house_demo_lamp_inside.json`。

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
  --scene assets/scenes/tutorial_house/stage5_closed_door.json \
  --out docs/screenshots/material_editor_house_demo/13_stage5_closed_door.png
```

材质编辑器截图（`--node-y 230` 选中 BaseColor / Color 节点）：

```bash
"$PY" tools/capture_matgraph_demo.py \
  --material data/tutorial_house/materials/door_wood.vmat \
  --out docs/screenshots/material_editor_house_demo/18_material_editor_door_wood.png \
  --node-y 230
```

两个脚本都走**真实 Editor 进程 + PrintWindow**，不是离线渲染的示意图。

---

## 3 · 分步实现

### 第 0 步：从空场景开始

![步骤0：空场景](screenshots/material_editor_house_demo/01_stage0_empty.png)

场景文件：`assets/scenes/tutorial_house/stage0_empty.json`

只有一盏方向光和相机。视口里只有默认栅格与天空。
这一步的作用是确认「后面出现的每个东西都是我们显式加的」。

---

### 第 1 步：木地板

![步骤1：木地板](screenshots/material_editor_house_demo/02_stage1_wood_floor.png)

场景文件：`stage1_floor.json`

- 几何：`cube`，scale `(8.2, 6.2, 0.12)`，中心 z = `-0.06`，所以上表面正好落在 z = 0；
- 材质：`data/tutorial_house/materials/wood_floor.vmat`；
- 贴图：程序化生成横向木板、错缝、木纹；`roughness=0.62`，`metallic=0`。

观察点：地板有明显板缝，且没有栅格穿过地板。

---

### 第 2 步：白灰内墙 + 水泥外墙（教学剖视）

![步骤2：墙体](screenshots/material_editor_house_demo/03_stage2_walls.png)

场景文件：`stage2_walls.json`

先做三面墙，**正面留空作为教学剖视**，方便看清屋里：

| 位置 | 外层（水泥） | 内层（白灰） |
| --- | --- | --- |
| 后墙 y≈+3.05 | `Wall_Outer_Back` | `Wall_Inner_Back` |
| 左墙 x≈-4.05 | `Wall_Outer_Left` | `Wall_Inner_Left` |
| 右墙 x≈+4.05 | `Wall_Outer_Right` | `Wall_Inner_Right` |

材质参数：

- 白灰：`white_plaster.vmat`，baseColor 近白，`roughness=0.92`；
- 水泥：`cement.vmat`，灰色斑点 noise，`roughness=0.95`。

---

### 第 3 步：大理石小圆桌

![步骤3：圆桌](screenshots/material_editor_house_demo/04_stage3_marble_table.png)

三块圆柱：

| 部件 | 中心 z | scale | 作用 |
| --- | --- | --- | --- |
| `Table_Top_Marble` | 0.76 | `(0.75, 0.75, 0.05)` | 桌面，半径 0.75 m、厚 0.1 m |
| `Table_Pedestal_Marble` | 0.36 | `(0.12, 0.12, 0.35)` | 桌腿 |
| `Table_Base_Marble` | 0.03 | `(0.32, 0.32, 0.03)` | 底座 |

材质：`marble.vmat`，白底灰脉，`roughness=0.18`。

---

### 第 4 步：两张木质长椅

![步骤4：长椅](screenshots/material_editor_house_demo/05_stage4_wooden_benches.png)

每张椅子 5 块：椅面、椅背、两条腿，左右各一张（x = ±1.55）。
材质统一用 `wood_bench.vmat`，但贴图比地板偏暖、木纹方向不同。

到这里，用户最初要求的五类材质全部到位：

| 需求 | 材质文件 | 截图 |
| --- | --- | --- |
| 大理石圆桌 | `marble.vmat` | 第 3 步 / 第 7 步 |
| 木质长椅 ×2 | `wood_bench.vmat` | 第 4 步 |
| 木质地板 | `wood_floor.vmat` | 第 1 步 |
| 白色粉刷内墙 | `white_plaster.vmat` | 第 2 步 |
| 水泥外墙 | `cement.vmat` | 第 2 步 / 第 8 步 |

---

### 第 5 步：补正面墙与黄褐色木门（房间开始封闭）

![步骤5：正面墙与木门](screenshots/material_editor_house_demo/13_stage5_closed_door.png)

场景文件：`stage5_closed_door.json`

正面墙不再留空，而是拆成三段：

- `Wall_Outer_Front_Left / Right`：左右水泥柱；
- `Wall_Outer_Front_Lintel`：门楣；
- 对应三块 `Wall_Inner_Front_*` 白灰内衬。

门洞里放：

- `Door_Wood_YellowBrown`：门板，scale `(1.30, 0.12, 2.20)`；
- 门框三根木条；
- `Door_Handle_Plate` + `Door_Handle_Knob`：把手底板与圆头。

新材质：

- `door_wood.vmat`：黄褐色竖向木纹，两条门板凹槽，`roughness=0.44`；
- `door_handle.vmat`：拉丝深色金属，`metallic=0.72`、`roughness=0.28`。

> 把手装在**屋内侧**（门板 y≈-2.88，把手 y≈-2.81/-2.73），所以从屋外正面图能认出木门，
> 但把手要看第 8.4 节的屋内视角才清楚。

---

### 第 6 步：补屋顶与自然白灯（完全封闭）

![步骤6：屋顶自然灯](screenshots/material_editor_house_demo/14_stage6_roof_lamp.png)

场景文件：`stage6_roof_lamp.json`

封闭屋顶由两层组成：

- `Roof_Outer_Cement`：外层水泥屋顶，中心 z=3.25，厚 0.30；
- `Ceiling_Inner_Plaster`：内层白灰天花板，中心 z=3.07，厚 0.06。

灯具三件套 + 一盏真实点光：

| 实体 | 形状 | 作用 |
| --- | --- | --- |
| `Lamp_Ceiling_Mount` | `cylinder` | 吸顶盘 |
| `Lamp_Ceiling_Shade` | `cylinder` | 灯罩 |
| `Lamp_Ceiling_Bulb` | `sphere` | 灯泡 |
| `Lamp_Natural_PointLight` | `pointLight` | 实际照明，颜色近白、强度 4.5 |

灯罩材质 `ceiling_lamp.vmat` 故意用中灰白基色（0.64）与很弱的自发光（0.14）：
既能看出灯具，又不会在仰视时烧成一片白。

---

### 第 7 步：在材质编辑器里逐个确认材质

这一组截图打开的就是**真正的材质编辑器面板**，不是属性面板。

#### 7.1 大理石

![材质编辑器：大理石](screenshots/material_editor_house_demo/06_material_editor_marble.png)

左侧节点库、中间 13 槽节点图、右侧 `Compile path: FoldToParams`、`Digest`、选中的 `Value` 色块都可见。

#### 7.2 木地板

![材质编辑器：木地板](screenshots/material_editor_house_demo/07_material_editor_wood_floor.png)

点中的是 Roughness 节点，Node properties 出现数值滑条，当前值 `0.6200`。

#### 7.3 白色内墙

![材质编辑器：白色内墙](screenshots/material_editor_house_demo/08_material_editor_white_plaster.png)

BaseColor 接近白色；Roughness 较高（0.92）。

#### 7.4 水泥外墙

![材质编辑器：水泥外墙](screenshots/material_editor_house_demo/09_material_editor_cement.png)

灰色斑点噪声贴图，`roughness=0.95`。

#### 7.5 木椅

![材质编辑器：木椅](screenshots/material_editor_house_demo/10_material_editor_wood_bench.png)

木椅贴图与地板分开，`roughness=0.50`。

#### 7.6 黄褐色木门

![材质编辑器：黄褐色木门](screenshots/material_editor_house_demo/18_material_editor_door_wood.png)

选中的是 Color 节点，Node properties 显示 `Value` 色块 `(1.000, 0.930, 0.780)`，
与门板贴图相乘后得到黄褐色木纹。

#### 7.7 屋顶灯罩

![材质编辑器：屋顶灯罩](screenshots/material_editor_house_demo/19_material_editor_ceiling_lamp.png)

选中 Color 节点，基色约 `(0.640, 0.630, 0.600)`；画布底部的 Vector 3 节点显示
Emissive `(0.140, 0.140, 0.130)`。这两个值一起决定「看得见灯具但不刺眼」。

> 共同观察：`Compile path` 都是 `FoldToParams`。这些材质的修改会折叠回 `.vmat` 参数，
> 不生成 GLSL、不改变任何 `.spv` —— 这是本案例零渲染风险的原因。

---

### 第 8 步：最终观察视角

#### 8.1 室内特写（封闭后）

![最终特写](screenshots/material_editor_house_demo/11_final_closeup.png)

相机在屋内，能看到大理石桌面纹路、两张椅子的木纹与靠背、地板拼缝、白色内墙。

#### 8.2 屋外后侧：水泥墙分层

![屋外后侧水泥墙](screenshots/material_editor_house_demo/12_final_exterior_cement.png)

仍是「外层水泥 / 内层白灰」的直接证据；现在屋顶已封上，不再是敞口盒子。

#### 8.3 封闭房间整体（室内）

![封闭房间整体](screenshots/material_editor_house_demo/15_final_closed_interior.png)

相机位于屋内靠门位置，向桌子和后墙看。天花板、左右白灰内墙、地板、家具同时入镜，
亮度由屋顶自然灯提供，整体不过曝。

#### 8.4 屋内看门：把手细节

![屋内看门](screenshots/material_editor_house_demo/17_final_door_inside.png)

这是验证「门有把手」最清楚的一张：黄褐色木纹、门板凹槽、金属底板与圆头把手都能辨认。

#### 8.5 屋外正面：门 + 水泥墙 + 屋顶

![屋外正面](screenshots/material_editor_house_demo/16_final_closed_exterior_door.png)

从屋外斜前方看：外层水泥墙、封闭屋顶、门洞里的黄褐色木门同时可见。

---

## 4 · 可复用的学习要点

1. **材质 = 贴图 + 参数**：没有写 shader，只靠 albedo 贴图和 baseColor / metallic / roughness / emissive 就区分了八种表面。
2. **贴图路径相对 `assets/`**：如 `textures/materials/tutorial_house/door_wood_diff.png`，不要写绝对路径。
3. **圆柱 size 是半径**：用 scale 做非等比压缩，才能得到扁圆桌面与灯罩。
4. **内外墙分层**：一个立方体一个材质；要双面不同材质，就用两层几何叠。
5. **封闭房间要主动补光**：屋顶一封，方向光不再可靠；实体 `pointLight` 才是室内照明来源。
6. **灯具亮度要分离**：点光负责照明，材质自发光只负责识别灯具；两者都开太大会过曝。
7. **门洞要拆墙**：内置立方体不能开洞，用「左柱 + 右柱 + 门楣」拼出门洞。
8. **把手位置决定观察视角**：把手在屋内侧，屋外图只能验证门板颜色。
9. **材质编辑器的 13 槽**：BaseColor / Metallic / Roughness / NormalScale / AO / Emissive / AlphaCutoff /
   AlphaMode / ShadingModel / DoubleSided / Albedo / Normal / ORM。
10. **截图可复现**：所有截图都由真实 Editor 进程抓取；场景截图会把鼠标停到视口中性位置，避免工具提示污染画面。

---

## 5 · 文件清单

```text
tools/gen_material_editor_house_demo.py        资产与分阶段场景生成器
tools/capture_scene_demo.py                    场景截图（自动停放鼠标）
tools/capture_matgraph_demo.py                 材质编辑器截图（可点节点）

assets/textures/materials/tutorial_house/       8 张程序化贴图
assets/data/tutorial_house/materials/           8 个 .vmat
assets/scenes/tutorial_house/                  13 份场景

docs/screenshots/material_editor_house_demo/   19 张分步截图

assets/scenes/tutorial_house/first_person_start.json  第一人称模板起始场景
templates/first_person/assets/scenes/tutorial_house/  同一场景的模板副本
templates/first_person/assets/data/tutorial_house/    8 个 .vmat 模板副本
templates/first_person/assets/textures/materials/tutorial_house/  8 张贴图副本
tools/verify_first_person_house_start.py             起始场景专项验收
```

---

## 6 · 作为第一人称新建工程的初始场景资产

2026-11-24 追加：小屋不再只是"打开某个示例 JSON 看一眼"，而是
**启动器 → 新建工程 → First person** 出来后看到的第一个场景。

### 6.1 改了哪些入口

| 文件 | 改动 |
| --- | --- |
| `tools/gen_material_editor_house_demo.py` | 在 36 个小屋实体后面追加 `GameStart` 与地面物理，产出 `assets/scenes/tutorial_house/first_person_start.json` |
| `tools/gen_templates.py` | 第一人称模板的 `template.json.startScene` 与 `assets/game.json.scene` 同时改为该场景；场景 + 8 材质 + 8 贴图拷进模板 `files[]`；README 说明出生点与替换方式 |
| `templates/first_person/` | 生成器重新产出；原来的 `assets/scenes/main.json`（二次元小镇）**保留为备用场景**，没有被删除 |
| `tools/verify_template_play.py` | 起始场景改为从 `template.json.startScene` 读取，不再写死 `scenes/main.json` |

### 6.2 出生点怎么摆的

```json
{
  "name": "GameStart",
  "transform": {
    "position": [0.0, -1.85, 0.0],
    "rotation": [0.0, 0.0, 1.5707963267948966]
  },
  "gameStart": {
    "mode": "first",
    "enabled": true,
    "spawnOnRun": true,
    "fovFirst": 55.0,
    "hideBodyInFirstPerson": true
  },
  "script": { "path": "scripts/main.vks", "enabled": true }
}
```

- `(0, -1.85, 0)` 是**门洞里往屋内两步**：门在 `y=-2.94`，桌子在原点，
  不会插进桌腿，也不会被门框挡住；
- `yaw = π/2` 才是 `+Y`（正对桌子与屋顶灯），`0` 是 `+X`；
- `mode: "first"` 必须写，漏掉会被解析成第三人称，一按 Play 就变成背后跟相机；
- `fovFirst: 55` 与本案例截图同一视角；不写这个字段时引擎默认 80；
- `main.vks` 仍然挂在出生点上，所以模板脚本照常编译、热重载。

### 6.3 怎么验证

```bash
# 资产同源 + 场景结构 + 模板清单 + 整目录拷贝，23 项，纯 Python 不建窗
python tools/verify_first_person_house_start.py
# HOUSE-START-SUMMARY pass=23 fail=0

# 模板生成器自校验（确认 templates/ 没有手改漂移）
python tools/gen_templates.py --check

# 启动器工程创建自检（含 K33 四种 gameType 的 startScene 存在性）
MYVK_PROJECT_TEST=1 build/bin/Launcher.exe
# CREATE-TEST SUMMARY pass=54 fail=0

# 模板同步到构建产物后再建工程
cmake --build build --target VennTemplatesCopy
```

⚠ 这条专项按既有纪律**不进 196 例 DEFAULT**，只在 `run_regression.py`
登记影响面；改了 `gen_material_editor_house_demo.py` / `gen_templates.py`
才会被 `--narrow` 叫醒。

---

## 7 · 边界说明

- 本案例是**离线/参数化材质演示**：没有修改 `pbr.frag`、没有生成 `.spv`、没有启用 P2 运算节点。
- 屋顶灯是场景 JSON 里的实体点光，不是引擎新增光源类型；门把手是内置 cube + sphere 的组合，不是外部模型。
- 如果下一步要做「节点图真正生成 GLSL 并在运行时生效」，需要 Unit-2 的 `pbr.frag` hook、
  页表扩容与 `.vmat v2`，这属于另一轮需要单独授权的工作。
