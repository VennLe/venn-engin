# 水体五项优化（#W-OPTICS）

日期：2026-11-20
前置：`assets/shaders/water_common.glsl` / `water.vert` / `water.frag`、
`engine/render/WaterPass.*`、`engine/water/WaterBody.h`（第七轮「单一浪况旋钮」）

---

## 1. 用户要求与落点

| # | 要求 | 实现落点 |
|---|---|---|
| 1 | 频谱水浪：主层风速默认 9 m/s，三层频谱变位移让网格一起起伏；三层贴图分辨率相同、覆盖范围越小采样越细，大浪细浪分层 | 一张 256² RGBA32F 纹理（R/G/B = 三层高度场）；`uv = local/span`，span = 128/32/8 m；`water.vert` 用同一函数做顶点位移，`water.frag` 用同一输入重算法线 |
| 2 | 挤压生沫：取一层海浪，局部面积比 < 0.85 累积白沫并随时间消散；近岸按估算水深在 3.2 m 内压低大浪位移 | 主层拉普拉斯 → 面积比 `J = 1 + 1.15·lap`；`t` 与 `t-0.55` 两个时刻的压缩取大者、历史项乘 `exp(-0.85×0.55)`；`vennShoreFade()` 在 0..3.2 m 平滑压低**大浪层** |
| 3 | 折射吸收：水底图案跟波纹偏移；水越深红光衰减越快 | 既有 `refUv = uv + N.xy*distort` 保留并接上频谱梯度；`vennAbsorbRGB()` 按 `σ=(0.62,0.28,0.16)/clarity` 逐通道 Beer–Lambert |
| 4 | 视角透光：正看更透、斜看更反光；逆光浪峰透出青绿色 | 既有菲涅尔 `f0 + (1-f0)(1-N·V)^5`（水 f0≈0.02）；新增 `dot(V, lightDir)` 逆光项 × 浪峰高度 × 青绿 `vec3(0.05,0.44,0.38)`，正看（fres 小）权重更高 |
| 5 | 焦散：简化波面估算聚光，明暗投到水底，亮纹动起来 | `vennCaustic(lap) = (1+2.6·lap)^3 - 1` 乘到折射采样（即水底画面）上；lap 来自随时间漂移的频谱采样，亮纹自然动；按水深收掉深水强度 |

## 2. 分层与文件

| 层 | 文件 | 职责 |
|---|---|---|
| 数据层（新） | `engine/water/WaterSpectrum.h` | 全部常量、确定性频谱纹理生成（256²）、`shoreDepthAt/shoreFade/foamAccum/absorbRGB/caustic` 纯函数、`WSPEC-SUMMARY 30/0` 自检 |
| GLSL 公共层 | `assets/shaders/water_common.glsl` | 与 CPU **逐项一致**的 GLSL 常量与函数；`vennSpectrumWaves`（vert/frag 共用）、`vennPastLap`、`vennFoam*`、`vennAbsorbRGB`、`vennCaustic` |
| 顶点 | `assets/shaders/water.vert` | 三层频谱 → `world.z += h`；估算水深 → 近岸压低大浪；把 `vLocal/vFade` 传给 frag |
| 片元 | `assets/shaders/water.frag` | 同一份波形重算法线；RGB 吸收、焦散、挤压白沫、逆光青绿；既有折射偏移 / 菲涅尔 / 高光 / 岸线沫保留 |
| GPU pass | `engine/render/WaterPass.{h,cpp}` | set 1 新增 binding 3（VERTEX\|FRAGMENT）；创建/上传频谱纹理；UBO 保留位传参；`MYVK_WATER_SPECTRUM=0` 回退开关 |
| 参数 | `WaterBody.h` / `SceneSerializer.cpp` / `WaterEditor.cpp` / `ZhTable.cpp` | 新增**唯一**可选字段 `windSpeed=9.0`（老场景缺省读 9）；面板 `Wind speed (m/s)` 滑块 + `WATER-WIND` 锚点 |
| 自检 | `engine/water/WaterWaves.cpp` | `runWaterSpectrumSelfTest()` **并入**既有 `runWaterWavesSelfTest()` —— P2 模块数仍 9，自检套件数仍 20 |
| 验收（新） | `tools/verify_water_optics.py` | A 自检 / B 常量与布局契约 / C 真场景日志 / D 视口像素证据 |

## 3. 关键设计决策

- **一张纹理三层，而不是三张纹理**：R/G/B 三个通道就是三层频谱，**分辨率天然完全相同**；分层靠采样跨度 `128/32/8 m`。跨度越小 → 同样 256 个纹素覆盖的世界范围越小 → 每米纹素越多 → "采样越细"。同时三层在纹理生成时用不同整数频带（1–3 / 4–9 / 10–22 周期每 tile），大浪低频、细浪高频。
- **vert / frag 严格同源**：`vLocal` 与 `vFade` 从顶点传到片元，两边用**逐参数一致**的 `vennSpectrumWaves` 调用。这是既有 `water_common.glsl` 文件头反复强调的约束——几何起伏与法线反光各算一套会出现"高光乱飘"。
- **风用纹理平移实现**：`uv = (local + dir·wind·t·layerDrift) / span`，三层漂移系数 0.25/0.55/0.90，风速 9 m/s 是主层默认。CPU 每帧零实例工作。
- **近岸用解析估算水深，不采 MSAA 深度纹理**：否则 `water.vert` 也要编 MSAA 变体、且顶点阶段采深度在部分驱动上不稳。用户措辞本就是"按**估算**水深"。`vennShoreDepthAt()` 基于 footprint 从边缘 0 平滑增长到 `level-bedLevel`；frag 侧的真实 `waterDepth` 仍用于吸收/折射/焦散。
- **挤压生沫的无状态近似**：shader 没有历史缓冲，`vennPastLap()` 取 `t-0.55` 时刻的波面曲率，与当前压缩取 `max`，历史项按 `exp(-0.85·0.55)` 衰减 —— 这就是"积累 → 随时间消散"的解析写法，CPU 侧同一份公式有自检。
- **UBO 零扩张**：`WaterUboGpu` 仍是 144 B。风速 / 开关塞进 `p4.z/w`，近岸阈值 / 面积比阈值塞进 `camera.z/w`（原本都是保留 0）。`static_assert` 与 shader 的 WaterUbo 布局都不用动。
- **存档只加 1 个可选字段**：`windSpeed`，`waterFromJson` 用 `j.value("windSpeed", 9.0f)` 兜底，旧存档的水面不会突然换一整套浪。组件表 48 / 分区 21 / 可加 24 全部不变。
- **默认开启、可一键回退**：`MYVK_WATER_SPECTRUM=0` 让 vert/frag 走旧 `vennWaterWaves` 与旧吸收曲线，用于 A/B 像素对比与老场景兜底。

## 4. 验证结果（2026-11-22 收尾复验）

| 项 | 命令 | 结果 |
|---|---|---|
| 构建 | `msvc-build.cmd build VennEditor` | `BUILD_RC=0`（CMake reconfigure 后 418/418，链接成功） |
| 专项 A~D | `tools/verify_water_optics.py` | **`WATEROPTICS-TOTAL pass=56 fail=0`**；频谱开关像素差 12.37%，风速 9→0 差 6.74%；真场景 `WATER-SPECTRUM size=256 layers=3 spans=128/32/8 wind=9.0`、`WATER-INIT spectrum=1`，零 Vulkan validation error |
| P2 闸门 | `tools/verify_engine_p2.py` | **`46/0`**，B/⑤ `lines=10`，B/④ `pass=144` |
| 既有水体回归 | `verify_water` / `verify_water_motion` / `verify_water_depth` | 三例全 PASS（串行，避免 GUI 抢前台） |
| 字体与 i18n | `verify_ui2` / `check_font_coverage` / `verify_i18n_coverage` | 全 PASS，新增「谱」字已进入图集且上屏 |
| CTest | `ctest --test-dir build` | **`100% tests passed out of 8`** |
| P1 验收 | `verify_p1_ui_arch.py` | **`P1-UI-TOTAL pass=34 fail=0`** |
| 静态闸门 | schema / 字体 / i18n / 回归映射 / feature surface / runner self-test | 6 项全 PASS（`FONTCOV 15/0`、`P13-RUNNER 38/0`、裸 env 清零） |
| 影响面 | `run_regression.py --explain` | "未登记 → 全量"点名清零 |
| 全量 `--all` | **未跑**（需单独授权） | 196 例 DEFAULT 未改 |

`--selftest=p2` 实际输出：九模块 `-TOTAL` + `P2-TOTAL fail=0 modules=9` 共 10 行，
另有一行 `WSPEC-SUMMARY pass=30 fail=0`（并入 WATER 模块，不占模块数）。

## 5. 坑

1. **`mat3 * vec2` 不是合法 GLSL**：model 的逆变换要写成 `(transpose(mat3(model)) * vec3(d, 0.0)).xy`。glslc 会明确报 "wrong operand types"。
2. **`rhi::CommandPool` 在 WaterPass.cpp 里只有前向声明**：调用 `beginOneTime()/endAndSubmit()` 必须 `#include "rhi/CommandPool.h"`（LightTextureLibrary / TerrainPass 都是这么写的）。
3. **改 `water_common.glsl` 会让 CMake 重编全部水体 shader 变体**（含 `water.msaa.frag.spv`），增量构建从 11 步涨到 300+ 步，属正常。
4. **P2 的 `modules=9` 被 `verify_engine_p2.py` 硬断言**：新自检不能新增模块，只能并入既有 `runWaterWavesSelfTest()`。
5. **新中文词条必须重生成 SDF 图集并同步 `build/bin/assets/ui/fonts/`**：本次新增「谱」字，`gen_sdf_atlas.py` 后 1343 → 1344 字形。这是本工程反复踩过的坑（P2 字体、毛发 P0 的「坪/朗」）。
6. **并入既有模块的自检行不能叫 `*-TOTAL`**：`verify_engine_p2.py` B/⑤ 硬断言 p2 输出恰好 10 行 `^[A-Z0-9]+-TOTAL`（九模块 + `P2-TOTAL`）。初版打成 `WSPEC-TOTAL`，行数变 11 → 2 项 FAIL。改成 `WSPEC-SUMMARY`（专项 A 组正则同步）后恢复 46/0。**教训：加自检先看既有聚合判据怎么数行。**
7. **新增 env 与自检别名都要过 feature surface D 组**：本次 `MYVK_WATER_SPECTRUM` 与三条历史遗留的自检枚举标签（cutrecipe / hairfur / gesture）被判"裸 env 未登记"。前者是 A/B 诊断开关（正式入口是面板风速滑块），后者只是 `kSelftestSuites` 里"仅供枚举展示"的说明性别名，main.cpp 并不 `getenv` 它们。四条一并登记进 `ALLOW_EXACT` 的 ① 类，D 组清零。

## 6. 已知边界 / 后续

- 近岸水深是 footprint 解析估算，若水体中心有浅滩/岛屿，估算会偏深；要精确需让 vert 也采场景深度并出 MSAA 变体。
- 焦散是**屏幕空间近似**：明暗乘在折射采样（水底画面）上，没有单独往地形材质投 decal/DBuffer。做真正的水底投影可接 `DecalBuffer` 在 forward 之前写 DBuffer。
- 三层频谱是预生成的**确定性静态纹理 + 时间平移**，不是每帧 FFT 海谱；优点是零 CPU 成本、完全可复现，缺点是没有风区/涌浪传播方向变化。
- 白沫历史只有一帧回溯（0.55 s），更长需 ping-pong 累积纹理。
- 单场景 `windSpeed` 上限 40 m/s（面板滑到 25）。

## 7. 收尾顺带修掉的陈旧判据（2026-11-22）

复验 CTest / P1 验收时发现三项红不是水体引入的，而是此前几个特性让"规模"涨了、
判据没跟着同步。按项目既有惯例（P1 交付时 `suites=15 → 17` 就是这么改的）只同步计数：

| 位置 | 旧值 | 新值 | 原因 |
|---|---|---|---|
| `CMakeLists.txt` `engine.selftest_list` | `suites=17` | `suites=20` | 过场 / 毛发 / 手势三个自检套件加入后，CTest 第 8 例长期红 |
| `tools/verify_p1_ui_arch.py` B / C 组 | `suites=17` | `suites=20` | 同上，脚本一度 `31/34` |
| `tools/verify_p1_ui_arch.py` D 组 | 组件 47 / 分区 20 | 48 / 21 | `HairFurComponent` 加入组件 schema 后规模增长 |
| `tools/run_regression.py` `verify_grass_gpu` | 缺两支 shader | 补 `grass.vert` / `grass.frag` | GLOBAL_GLOBS **没有** `assets/shaders/**` 通配，只列了 pbr.frag 等几个具体共享着色器；#472 的注释假设是错的，`--explain` 一直点名"未登记 → 全量" |

**只同步计数与登记表**：所有 `fail=0`、零 validation error、像素差阈值、逐位一致等实质判据一字未动；
196 例 DEFAULT 未变；没有启动全量 `--all`。修复后 CTest 8/8、P1-UI 34/34、
静态 6 闸门与 runner self-test 全绿。
