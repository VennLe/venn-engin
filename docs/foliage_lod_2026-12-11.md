# 植被 LOD 链 + 草距离减面（P1）

2026-12-11 · 承接 [foliage_wind_2026-12-11.md](foliage_wind_2026-12-11.md) 与 [scale_evidence_2026-12-11.md](scale_evidence_2026-12-11.md)

---

## 0. 为什么要做这一项

规模层实测（`docs/scale_evidence_2026-12-11.md`）的结论是硬的：**LOD 是唯一在规模下真省 GPU 的手段**。

| 手段 | 规模下实测 |
|---|---|
| **LOD** | 三角形 −95~98%、**GPU −28~35%** |
| MDI | 提交数成立，但 CPU record 只 −7.4% |
| Hi-Z | 剔得掉，省不下 |
| Bindless | **负收益**（GPU +13.7%） |
| 阴影 BVH | 唯一真省 CPU 的（`recShadow` 34.19 → 6.07 ms） |

而植被恰恰是最大的受益者 —— 同一份高模被画上千遍。可上一轮之前，**植被根本没有 LOD**：

```cpp
// buildBuiltinLods 的旧结构
if      (sphere)   ...
else if (cylinder) ...
else break;              // ← grass/flower/bush/tree/rock 全落这里
```

链停在 1 级 → 撒多少株都是满细节。**不报错、不崩**，只是白烧 GPU。

---

## 1. 植被 / 岩石的 LOD 链

### 1.1 重生成，不是顶点聚类

`AssetManager::buildBuiltinLods` 加了植被分支，按级**重新生成**低模，而不是走通用的 `decimateClustered`：

- 顶点聚类是对**导入网格**的兜底 —— 它把一格里的顶点合并。植被是「薄片 + 噪声球团」，聚类会把叶片压成碎片、把 UV 平均掉。这和「角色脸变白板、腿消失」是同一类事故（见 `ensureLod` 里那段蒙皮网格的说明）。
- 重生成没有这些副作用，拓扑干净、UV 连续、叶卡不会被聚成碎片，是**真低模**。代价只是多一份代码。

### 1.2 两条纪律

**① 形状参数一律不随 LOD 变**，只减密度。叶片的位置 / 高度 / 朝向、树冠 6 团的中心与半径、岩石的位移函数，全部由**同一个下标**决定 —— 留下的是「满细节那一组」的均匀子集（`keepAt()` 是 Bresenham 式等间隔抽稀，用 `i % stride` 会留下放射状缺口）。

**② 锚定度的高度范围钉死在 LOD0。** 这一条是上一轮风场的直接延续：

> 抽稀后最高的那片叶子 / 那团树冠可能正好被丢掉 → `topZ` 变小 → 同一个高度在 LOD0 与 LOD2 拿到不同的 `t` → **切换层级时风摆幅度跳一下，影子跟着跳**。

所以 `FoliageLod` 带 `anchorRootZ` / `anchorTopZ`，由 `buildBuiltinLods` 从 **LOD0 网格**量出来传进各级；留成 `topZ <= rootZ` 表示「从自己的顶点现算」，**只有 LOD0 该走这条**。

### 1.3 实测三角形阶梯

`--selftest=hairfur` → `FOLIAGE-LOD-TOTAL pass=48 fail=0`

| 形状 | LOD0 | LOD1 | LOD2 | LOD3 | 额外层级 | 末级 / 满细节 |
|---|---|---|---|---|---|---|
| 草 | 72 | 24 | 8 | 6 | 3 | 8.3% |
| 花 | 72 | 40 | 16 | 12 | 3 | 16.7% |
| 灌木 | 512 | 200 | 96 | — | 2 | 18.8% |
| 树 | 830 | 356 | 168 | — | 2 | 20.2% |
| 石头 | 252 | 96 | 40 | 24 | 3 | 9.5% |

灌木 / 树的第 4 级省不到 15%（96 → 96、168 → 156），被 `buildBuiltinLods` 的「每级至少省 15%」口径**截断** —— 这是设计内行为：球细分已经到地板，再减省不到 15% 的那一级等于白建。树最终 3 级，够用：阈值 0.10 之外的树在屏幕上不到视口高度的 1/10，6 团 4×3 的球和 6 团 6×4 的球分不出来。

**树冠 6 团始终保留** —— 整棵树的外形就是这 6 团堆出来的，砍团等于换一棵树（远看会突然「缺一块」）。减面只减每团的细分。

### 1.4 岩石不写风锚定度

`buildRockMesh` 在任何层级都**不调用** `writeWindAnchor` → alpha 恒 1 → 位移恒 0。石头随风摆比不动更假。

---

## 2. 草的距离 LOD：减面数

### 2.1 之前只有「减实例数」

`visibleCountAt(distance)` 把 `instanceCount` 往下调，草叶本身始终是 4 段 8 三角形。远处草叶在屏幕上只有几个像素，却照样跑满 8 个三角形 + 10 个顶点。

### 2.2 为什么不能把段数做成逐实例属性

索引缓冲是**一次绘制里所有实例共享**的，逐实例属性改不了索引数。它最多让顶点着色器把中间几层折叠到同一层 —— 那些三角形变成零面积的退化三角形：**光栅化省了，顶点着色一个没省**，而草恰恰是顶点密集的（65536 根 × 10 顶点）。

真减面只能靠缩短索引段。另有一条硬约束：一片草地必须仍然只发**一次** draw call（`verify_grass_gpu` 断言 `drawCalls == 1`），所以粒度就是「每片草地」。

### 2.3 做法

索引缓冲里按「满细节 → 中 → 远」放三段，**共用同一份顶点缓冲**：

```
kBladeLodSegments = {4, 2, 1}     // 段数
step = kBladeSegments / 段数       // 隔 step 层取一层
满细节 step=1 → 8 三角形
中     step=2 → 4 三角形
远     step=4 → 2 三角形
```

`record()` 按 `bladeLodAt(settings, distance)` 选段：

```cpp
vkCmdDrawIndexed(cmd, m_lodCount[lod], visible, m_lodFirst[lod], 0, r.first);
```

档位与 `instanceCount` 用的是**同一条** `displayNear`/`displayFar` 归一化，所以「减实例数」与「减面数」不会互相打架。

### 2.4 实测

`tools/verify_foliage_lod.py` E 组，同一片 15 m 草地、只改相机位置：

| | drawn | lods | tris | drawCalls |
|---|---|---|---|---|
| 近（1.6 m） | 16000 | 0 | **128000** | 1 |
| 远（45 m） | 3471 | 2 | **6942** | 1 |

**−94.6% 三角形，两轮都只发 1 次 draw call，零验证层错误。**

### 2.5 已知局限

粒度是**整片草地**（按草地中心到相机的距离），不是逐根。相机站在一片 60 m 草地的边缘时，脚下与最远处的草拿的是同一档。这与 `instanceCount` 的口径一致。要做到逐根，得先把实例按到相机的距离排序 —— 那会让实例缓冲每帧重写，与「CPU 每帧零工作」这条设计约束冲突，不在本轮范围。

---

## 3. 顺带修掉的一个遥测 bug

`GrassGpuPass` 的 `tris` 遥测把**索引数除以 6**（= 四边形数）当成三角形数：

```cpp
tris += visible * (m_lodCount[lod] / 6u);   // ✗ 报的是四边形数
tris += visible * (m_lodCount[lod] / 3u);   // ✓
```

每段草叶是「每层两个三角形」拼的，6 个索引 = 2 个三角形。写错的话近处 8 三角形会被报成 4 —— **判据全部失真，而且是往「省得更多」的方向失真**。是 E 组的 `tris == drawn * 8` 断言抓到的。

---

## 4. 验证

### 4.1 `tools/verify_foliage_lod.py` —— 93/93 PASS

| 组 | 验什么 | 结果 |
|---|---|---|
| A | 静态契约：五个生成函数都接 `FoliageLod`；`buildBuiltinLods` 覆盖五种形状；岩石不写锚定度；草通道按索引段选档 | 25/25 |
| B | CPU 自检：`FOLIAGE-LOD-TOTAL fail=0`；五条阶梯逐级递减、每级省 ≥15%、末级 ≤ 满细节 45% | 26/26 |
| C | 真场景 LOD 链：五种形状 × 7 个距离 → `LOD-BUILD` 每种 ≥2 级且递减；`LOD-STATS` 自洽 | 28/28 |
| D | 强制层级：`MYVK_LOD_FORCE=2` → 6010 → 2232（37.1%）；`MYVK_LOD=0` → 退回 `noLod` 的 11770 | 4/4 |
| E | 草距离减面：近 128000 → 远 6942，两轮都 1 次 draw call，零验证层错误 | 10/10 |

C 组的硬数字：**单帧 6010 三角形，`noLod`（假设全用 LOD0）11770 → 省 48.9%**。

### 4.2 自检断言里挖出来的两个「不是 bug 的 FAIL」

写自检时先写了两条过严的断言，都被实测数据推翻了 —— 记在这里是因为它们看起来像 bug：

**① 「每级最低顶点 alpha 严格等于 1」** —— 树失败。树干底环**垂直于首段轴线**，首段倾角随环数（LOD）变，所以各级底环的最低点 z 差 0.004·size。

**② 阈值提到 0.999 后** —— 灌木失败（实测 0.9370）。`addBlob` 的底极处噪声位移 `d` 随 `th` 变，seg 从 10 减到 4 后采样点不同，最低点 z 差 0.08·size。

两条都不是穿帮：2 m 的灌木上那是 13 cm 的**圆底**高低差（底极本来就埋在地下），对应位移权重 `(1−alpha)^1.6 ≈ 1.2%`，即风强度的 1.2%（约 1.7 mm）。

判据最终定为：**LOD0 严格钉死 + 各级底部 alpha ≥ 0.90**（位移权重 < 2%）。0.90 仍能抓住真回归 —— 某级把底部叶簇整个丢掉的话底部落在 t≈0.4，alpha 会掉到 0.74。

### 4.3 改了一条既有判据的写法

`verify_foliage_wind.py` 原来有一条**源码字面量**断言：

```python
check("锚定度定义成 1=钉死（老网格逐像素不变）",
      "verts[i].color.a = 1.0f - amp" in foliage)
```

为了给 LOD 自检提供跨级比对的闭式，那行赋值被抽进了 `windAnchorAt()`，字面量自然消失 → 该例第一次跑是红的。

**改的是判据的写法，不是它的含义**：现在盯两处 —— 闭式确实返回 `1.0f - amp * pow(t, ex)`，且 `writeWindAnchor` 把它写回 `color.a`。两条合起来与原判据等价，少任何一条都会红。

> 纪律提醒：这条之所以能改，是因为它盯的是**实现细节的字面量**而不是行为。行为类判据（像素差、三角形数、日志数值）一条都没动。

### 4.4 回归

| 用例 | 结果 |
|---|---|
| `verify_lod` | PASS |
| `verify_foliage_mesh` | PASS（13 条） |
| `verify_foliage_wind` | **40/40** |
| `verify_grass_gpu` | **38/38** |
| `verify_grass_lighting` | **26/26** |
| `verify_csm` / `verify_local_shadow` | PASS |
| `verify_shader_variants` / `verify_instancing` / `verify_mdi` | PASS |
| `verify_gi` / `verify_ibl` | PASS |
| `check_regression_map` | PASS |
| `check_feature_surface` | 17 条失败 —— **全是既有欠账**（GI / 大气散射 / 阴影 BVH 的 env 未登记），本轮零新增 |

`verify_grass_gpu` 仍然断言「套件数仍为 20」—— 植被 LOD 自检是**并进** `hairfur` 套件的，没有新开套件（`verify_p1_ui_arch.py` 与 `verify_blender_gestures.py` 都把套件总数写进了判据）。

---

## 5. 改动清单

| 文件 | 改了什么 |
|---|---|
| `engine/assets/Mesh.h` | 新增 `struct FoliageLod`；五个生成函数加 `const FoliageLod&` 参数（默认满细节）；声明 `runFoliageLodSelfTest()` |
| `engine/assets/FoliageMesh.cpp` | 五个生成函数按级减面；`writeWindAnchor` 抽出 `windAnchorAt()` 闭式 + `WindProfile` 常量；新增自检 |
| `engine/assets/AssetManager.h` | `buildBuiltinLods` 加植被 / 岩石分支（锚定度范围取自 LOD0、每级至少省 15%） |
| `engine/foliage/GrassField.h` | `kBladeLodCount` / `kBladeLodSegments` / `bladeLodAt()` + 6 条自检断言 |
| `engine/render/GrassGpuPass.{h,cpp}` | 索引缓冲放三段；`m_lodFirst[]` / `m_lodCount[]`；`record()` 按距离选段；修 `tris` 遥测的 /6 → /3；`GRASS-GPU` 加 `lods=` |
| `editor/main.cpp` | 植被 LOD 自检并入 `hairfur` 套件（不新增套件） |
| `tools/verify_foliage_lod.py` | **新增**，93 条断言 |
| `tools/verify_foliage_wind.py` | 一条字面量判据改为对闭式表达同一不变量 |
| `tools/run_regression.py` | `DEFAULT` + `TRIGGERS` 登记 `verify_foliage_lod` |

---

## 6. 还没做的

- **逐根草的 LOD**：粒度仍是整片草地，要做到逐根得先按距离排序实例（与「CPU 每帧零工作」冲突）。
- **树冠叶片级抖动**：团块几何下会像果冻；`vennFoliageWind` 的 `worldPos` 参数已预留。
- **全局单一风强度的妥协**：按实例高度缩放需要 `uv2`。
- **植被进阴影通道**：草目前不进阴影（薄片 + `cullMode = NONE` 的双向阴影成本高）。
- **叶卡 alpha mask**：现在灌木的叶卡是不透明薄片。
