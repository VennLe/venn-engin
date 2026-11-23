# #W-FLOOD 全域水位 + 深度差裁剪

日期：2026-11-23
前置：`docs/water_optics_2026-11-20.md`（三层频谱 / 吸收 / 焦散）

---

## 1. 要改的是什么

旧水体是**"圈出来的湖"**：先选圆形/矩形 footprint，再在这个范围里生成
网格。岸线是画出来的，不是地形决定的 —— 浅滩、岛屿、多个洼地都得手工描
形状，近岸水深也只能按 footprint 解析估算。

用户给的剖面图点明了本质：

> 水位是一个**绝对高度**；水面是一张水平面。地形低于它 → 有水；
> 地形高于或贴近它 → 没有水。所以不需要手工去描每个湖/池塘的形状，
> 让地形自己决定水在哪。

于是改成：放一张覆盖目标区域的大平面固定在 `level` 上，**逐像素**用真实
场景深度决定要不要显示水。默认关闭，老场景逐位不变。

---

## 2. UE 材质节点 → 本引擎落点（逐项对照）

| UE 步骤 | 材质节点 | 本引擎的落点 |
|---|---|---|
| 放大平面 | Static Mesh Plane @ Z = WaterLevel | `WaterPass::buildFlood()` 生成 96 m 半宽、**无侧壁**的方格平面；`model[3].z = level` |
| ① 水面深度 | `PixelDepth` | `vWorld`（插值后的水面世界坐标）→ `length(vWorld − camPos)` |
| ② 水底深度 | `SceneTexture : SceneDepth` | 既有 `set 1 / binding 2` 的 `sceneDepth` + `vennSceneDepth()`（MSAA 走 `sampler2DMS` 变体） |
| ③ 相减 | `Subtract(② − ①)` | `worldPosFromDepth(uv, sceneRawDepth)` **重建 `sceneW`**；既有手写深度测试 `if (sceneDist < waterDist − 0.03) discard;` |
| ④ 裁剪 | `WaterMask = Saturate(D / ShoreFade)` | `waterDepth = max(level − sceneW.z, 0)` → `vennFloodMask(waterDepth, shoreFade, minDepth)` |
| ⑤ 输出 | `WaterMask → Opacity` | `outColor = vec4(col, waterMask)`；管线早就是 `SRC_ALPHA / ONE_MINUS_SRC_ALPHA` |
| 细节① | `If D < 5cm → discard` | `if (waterDepth < wub.camera.w) discard;`，`minDepth` 默认 0.05 m，面板可调 |
| 细节② | `h = D × \|viewDir.z\|` | **不需要**：本通道从 `invViewProj` 重建了 `sceneW.z`，`level − sceneW.z` 天生就是垂直水深，斜视不会被拉长。`vennVerticalDepthFromView()` 只作为 UE 那条公式的对照自检保留 |
| 细节③ | 单面 / Translucent / Deferred 下 SceneDepth 可用 / 控制 overdraw | 前向 + `copySceneColor` 独立 RenderPass（见 `WaterPass.h` 文件头）；`floodCoverage` 8..256 m 可调，默认 96 m；网格每格约 2 m，不按 1 m 铺满 |
| 细节④ | 多水位 = 多张平面，各自 WaterLevel | 引擎本就支持 32 块 `WaterBody`，每块独立 `level`。验收 C 组造了 3.55 / 7.55 两级 |

> **本引擎比 UE 材质图省掉一步**：UE 只能拿到深度值，必须把视线水深乘
> `|viewDir.z|` 才是垂直水深；这里能重建世界坐标，直接取绝对高度差。

---

## 3. 分层与文件

| 层 | 文件 | 职责 |
|---|---|---|
| 数据层（新） | `engine/water/WaterFlood.h` | 常量、`floodMask()` / `verticalDepth()` / `verticalDepthFromView()` 纯函数、参数夹取、`FLOOD-SUMMARY 17/0` 自检 |
| 参数 | `engine/water/WaterBody.h` | `floodEnabled`（默认 false）/ `shoreFade` / `minDepth` / `floodCoverage` |
| GLSL 公共层 | `assets/shaders/water_common.glsl` | 与 CPU 逐项一致的 `vennFloodMask()`、常量、`vennVerticalDepthFromView()` |
| 顶点 | `assets/shaders/water.vert` | 全域模式跳过 footprint 解析估算，`vFade = 1`；波形仍由三层频谱位移 |
| 片元 | `assets/shaders/water.frag` | `waterDepth = level − sceneW.z`；`discard` 消水膜；`WaterMask` 接 alpha |
| GPU pass | `engine/render/WaterPass.{h,cpp}` | `buildFlood()` 无侧壁平面、`ensureGeometry` 缓存键、UBO 保留位编码、`WATER-MESH ... flood=` 日志 |
| 存档 | `engine/scene/SceneSerializer.cpp` | 四个可选字段双向兼容，老场景默认关 |
| 面板 | `editor/WaterEditor.cpp` / `engine/i18n/ZhTable.cpp` | 开关 + 三个滑块 + 四个 `logRect` 锚点；SDF 图集 1344 → 1345 字形 |
| 自检 | `engine/water/WaterWaves.cpp` | `runWaterFloodSelfTest()` **并入**既有 WATER 套件 |
| 验收（新） | `tools/verify_water_flood.py` | A 自检 / B 常量与布局契约 / C 真场景日志 / D 视口像素证据 |

---

## 4. 关键设计决策

- **默认关闭，零迁移成本**：`floodEnabled=false` 时 UBO / 网格 / 着色路径与
  改动前**逐位一致**。既有 `verify_water` / `verify_water_motion` /
  `verify_water_depth` / `verify_water_optics` 全部原样通过。
- **UBO 保持 144 B，一个既有判据都没动**：`WaterUboGpu::camera.z/w` 原本是
  "CPU 写了、shader 一次都没读"的保留位（常量的真身在 GLSL 里）。把模式
  开关编码进 `camera.z` 的**符号**：
  - 旧模式 `camera.z = +3.2`（近岸阈值）、`camera.w = 0.85`（面积比阈值）→ 照原值写；
  - 全域模式 `camera.z = −shoreFade`（负号即开关）、`camera.w = minDepth`。
  
  于是 `static_assert(sizeof(WaterUboGpu) == 144)` 和验收入口里那条
  "WaterUboGpu still 144B" 都不用碰。
- **顶点阶段不做真实深度裁剪**：顶点阶段没有可采样的场景深度（要给 vert
  也绑 MSAA 深度变体，见 optics 文档 §6），而且 vert 与 frag 必须把**同一个**
  `fade` 喂给 `vennSpectrumWaves`，否则几何起伏与法线反光分家。所以全域
  模式 `vFade = 1`，近岸压低大浪只在旧模式生效；岸线交给片元的
  WaterMask 淡出 —— 那才是"地形真正说了算"。
- **全域平面没有侧壁**：侧壁成立的前提是"边界就是岸线"。全域平面的边界
  只是覆盖范围的裁切线，画一圈垂直水墙会变成凭空立起的一圈水。
- **`ensureGeometry` 缓存键加了模式与覆盖范围**：否则面板勾选开关后
  仍在画原来那个圆，`WATER-MESH` 也不会重新打。
- **新控件放在 Shape 段最末尾**：上面每个 `logRect` 锚点（WAVES / WIND /
  RADIUS / LEVEL / FIT）的屏幕位置不能被顶下去，否则既有 GUI 回归脚本
  按坐标点击会集体失准。

---

## 5. 验证结果（2026-11-23 复验）

| 项 | 命令 | 结果 |
|---|---|---|
| 构建 | `msvc-build.cmd build VennEditor` | `BUILD_RC=0`（307/307，水体 shader 三变体全重编） |
| 专项 A+B | `tools/verify_water_flood.py --only AB` | **`41/0`**，`FLOOD-SUMMARY 17/0`，p2 仍 10 行 `-TOTAL`、9 模块、20 套件 |
| 专项 C+D | `tools/verify_water_flood.py --only CD` | **`18/0`**，零 Vulkan validation error |
| 核心像素判据 | D 组 | **水位压到地形以下 ≈ 根本没放水体：`dry-vs-none=0` 像素差**；抬/降水位差 264841 px；切模式差 58597 px（11.75%）；`minDepth` 0.05→0.5 差 87602 px |
| 多水位 | C 组 | 两块水体 `levels=[3.55, 7.55]`，各自一张平面 |
| 既有回归（串行） | `verify_water` / `verify_water_depth` / `verify_water_optics` / `verify_engine_p2` / `verify_ui2` / `verify_p1_ui_arch` | 全 PASS（`WATEROPTICS 56/0`、`P2 46/0`、`P1-UI 34/0`、UI2 字体全覆盖） |
| CTest | `ctest --test-dir build` | `100% tests passed out of 8` |
| 静态闸门 | schema / 字体 15/0 / i18n / 回归映射 / feature surface / pacing / runner 38/0 | 全 PASS，裸 env 未登记点名清零 |
| 全量 `--all` | **未跑**（需单独授权） | 196 例 DEFAULT 未改 |

⚠ `verify_water_motion` 在 8 例串行链里出现过 3 项 FAIL（`scale: 抓到了
手柄` / `panel: 点滑块打出 WATER-WAVES` / `panel: 第二次拖动没打日志`），
**连续两次单跑复验均 PASS**。失败项跨"视口手柄"与"面板滑块"两部分，而
`WATER-WAVES` 的 rect 与改动前逐位一致（`(10,661,498,695)`），所以不是
布局回归，属项目报告 §10 里记录过的 GUI 焦点/时序抖动家族。新控件刻意
放在 Shape 段末尾就是为了让这些锚点不动。

`--selftest=p2` 输出：九模块 `-TOTAL` + `P2-TOTAL` 共 10 行，另有
`WSPEC-SUMMARY 30/0` 与 `FLOOD-SUMMARY 17/0` 两行（都并入既有模块）。

---

## 6. 坑

1. **`waterDepth` 原本定义在折射段**，裁剪要提前到 `main()` 开头。必须
   合并成**一处**，两处各算一遍会让岸线与水底图案对不上。
2. **blend 早就开着但 alpha 恒 1**：`WaterPass.cpp` 的注释写着"混合开着让
   岸边 alpha 渐变以后能直接用" —— 预留了半年，这次正好接上。
3. **新自检行不能叫 `*-TOTAL`**（沿用 11-22 的教训）：
   `verify_engine_p2.py` B/⑤ 硬断言 p2 恰好 10 行 `^[A-Z0-9]+-TOTAL`，
   所以叫 `FLOOD-SUMMARY`。
4. **新中文词条要重生成 SDF 并同步 `build/bin/assets/ui/fonts/`**：
   本次 1344 → 1345 字形（只新增 1 个汉字），生成器会自动把图集长高到
   2048×4096，耗时约 3 分钟，别用默认 120 s 的命令时限。
5. **GUI 验证必须串行**：`kill_stale_editors()` 会无差别杀掉同时跑的
   headless `Editor.exe`，CTest 不能和专项并行。

---

## 7. 已知边界 / 后续

- `waterDepth` 用的是**绝对水位** `level`，不含浪高位移；浪峰抬起时岸线
  仍按静水位裁。若想让浪真的"拍上岸"，可改用 `vWorld.z`，但那时水位就不
  再是用户定义的绝对高度了。要两者兼得需要一层单独的浪高裁切通道。
- 全域模式**不压低近岸大浪**（vert 拿不到真实深度）。要精确需给 vert 绑
  MSAA 深度变体并让 vert/frag 共用同一个真实 fade。
- `sceneDepth` 只含不透明场景，透明物体（草、粒子）不参与遮挡判断。
- 覆盖平面边界处若地形仍低于水位，水会在边界突然截断 —— 把
  `floodCoverage` 调到覆盖整个洼地即可（面板默认 96 m，上限 256 m）。
- 焦散 / 泡沫 / 频谱仍是 #W-OPTICS 的近似，本特性只替换"水在哪"的判定。
