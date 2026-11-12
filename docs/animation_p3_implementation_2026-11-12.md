# 动画平台 P3 施工记录 · 规模化（并行 / 压缩 / LOD / 流式 / 缓存）

> 2026-11-12 · 对应设计：`docs/animation_platform_blueprint.md` §3.7 / §5 的 P3 行
> 性质：**施工记录**。设计文档按自身约定不追更，实现与设计的取舍以本文为准。
> 前置：P0 `17418f1` / P1 `f9a3b07` / P2 `f3287d6`。

---

## 0 · 一句话结论

P3 把「上百角色」从口号变成可测的能力：并行批量采样（worker 池 + 帧栅栏）、
误差有界的量化压缩、动画 LOD / 流式热度 / pose 缓存五条全部落地，
100 角色场景下**所有配置的 `ANIM-P0-POSE` 摘要逐位相同**。

但必须先说清一个**不粉饰**的结论：并行的收益远小于预期。100 角色整帧
`tick` 从串行 11171.82 µs 只降到 8 线程 10769.29 µs（**1.04×**），
纯采样批本身是 2127.70 → 1077.00 µs（约 **2×**），但采样在整条 tick
里占比不高。真正把 100 角色拉下来的是 **LOD 5.21×** 与 **pose 缓存 35.80×**
—— 两者都是「少算」，不是「算得更快」。设计文档把并行排在 P3 第一位，
实测说明这个排序对**这台引擎当前的代码形状**并不成立，理由见 §4.1。

按用户 11-10 的约定，**本轮没有启动 `run_regression.py --all`**。

---

## 1 · 做了什么（按数据流向）

```
 P3 三个开关（默认全关）        tick 主循环
──────────────────────────────────────────────────────────────────────────
 MYVK_ANIM_P3_PARALLEL=1       ┌─ 预扫描（主线程，只读）
 MYVK_ANIM_P3_THREADS=4        │   queueParallelSample()：
 MYVK_ANIM_P3_LOD=1            │    排除图/层/NLA/约束/状态机/混合/过渡/
 MYVK_ANIM_P3_CACHE=1          │    相位曲线/leader/follower/defaultClip
 MYVK_ANIM_P3_MEASURE=1        │    → 不可变 (骨架, clip, 预测 time) 请求
 （只计时，不改求值）           │
                               ├─ AnimParallelBatch::sample()
                               │    ① 主线程 prepareSkeletonRestCache()
                               │       （消除 Joint::restTRSReady 并发写）
                               │    ② 帧栅栏放行 worker 池，交错分片
                               │    ③ 等齐 → 按输入顺序写回 Pose[]
                               │
                               ├─ 主遍历：LOD due()? 否 → 保持上帧矩阵
                               │           PoseCache 命中? 是 → 整帧跳过
                               │           ClipStreamer.touch(clipName)
                               │
                               └─ 底座采样段：p3BaseFromParallel?
                                     是 → m_pose = 并行结果（跳过 5.0g/5.0）
                                     否 → 原 P0/P1/P2 全链，逐位不变
                                  命中校验 = (骨架, clip, time) 逐位比对，
                                  差 1 ulp 就 miss 回落，猜错只会变慢。
```

### 1.1 新文件

| 文件 | 职责 |
|---|---|
| `engine/animation/AnimParallel.{h,cpp}` | `AnimSampleRequest`（不可变快照）、`AnimParallelStats`、`AnimParallelBatch`：常驻 worker 池、generation 帧栅栏、交错分片、按输入顺序写回、`digestOf()` 逐位对拍。 |
| `engine/animation/AnimLod.{h,cpp}` | `AnimLodController`（四档 30/15/8/0 Hz + URO）、`ClipStreamer`（热度表 + 常驻预算）、`PoseCache`（签名 + 命中率）。三者都是每实体状态，无全局可变单例。 |
| `assetio/AnimQuantize.{h,cpp}` | `quantizeClip/dequantizeClip`：R 48-bit / 32-bit smallest-three、T/S 16-bit + 每轨范围、常量轨折叠、误差实测函数。**不改 `.vmesh` 格式、不改运行时采样器**。 |
| `tools/bench_anim_scale.py` | 100 角色采集器（CPU 时间 + 包体/内存估算），只报告不判红。 |
| `tools/verify_p3_scale.py` | 端到端断言器，A/B/C/D 四组，登记进回归。 |
| `docs/animation_p3_implementation_2026-11-12.md` | 本文。 |

### 1.2 接线改动

| 文件 | 改动 |
|---|---|
| `engine/animation/Pose.{h,cpp}` | 新增 `prepareSkeletonRestCache()`：走 `Pose::setRest` 本身预热，保证与运行时同一条浮点路径（A0-5 的 memcmp 验收不动）。这是并行的线程安全前提。 |
| `engine/animation/AnimatorSystem.{h,cpp}` | include 三个新模块；加三个开关 + `setMeasure()` / `setLodCamera()` / 统计读数；`queueParallelSample()` 预扫描；tick 里 LOD / PoseCache 跳过点、流式 touch、并行命中校验、`ANIM-P3` 汇总锚点与整帧 tick 计时。显式删除拷贝构造（对象持有常驻线程）。 |
| `engine/animation/AnimationSelfTest.cpp` | 39 条 `p3_*` 断言；`ANIM-TOTAL` 从 P2 的 538+38=576 长到 **615 / 0**。 |
| `tools/run_regression.py` / `tools/check_regression_map.py` | DEFAULT + TRIGGERS 登记 `verify_p3_scale`；`AnimatorSystem.cpp` 与 `Pose.cpp` 两处硬编码期望集合同步。 |

### 1.3 自动化钩子

| 环境变量 | 作用 |
|---|---|
| `MYVK_ANIM_P3_MEASURE=1` | **只**打开 tick 计时与 `ANIM-P3` 汇总，完全不改求值行为 —— perf 对照组的基准。 |
| `MYVK_ANIM_P3_PARALLEL=1` / `_THREADS=N` | 打开并行预采样并配置 worker 数（0/缺省 = min(硬件并发, 8)）。 |
| `MYVK_ANIM_P3_LOD=1` | 按到 `m_lodCamera`（默认世界原点）的距离分档降频。 |
| `MYVK_ANIM_P3_CACHE=1` | 纯 clip 实体的输入签名未变时整帧跳过。 |

交互入口是四个 setter 与 `setLodCamera()`；环境变量只给自动化用。

---

## 2 · 验收判据逐条对账

| 设计文档判据 | 实测证据 |
|---|---|
| 每个能力配数值自检 | 39 条 `p3_*`，`ANIM-TOTAL pass=615 fail=0`。覆盖 1/4 线程逐位对拍、静止 TRS 预热、R48/R32 往返误差、q 符号不变、常量轨折叠、LOD 四档与降频、流式预算跨帧、pose 缓存 1 ulp 敏感、系统开关逐位不变。 |
| 端到端 `verify_*` | `tools/verify_p3_scale.py`：A 数值自检与静态契约、B 七种真进程配置、C 100 角色规模与包体对比、D 零回归。 |
| 调试/读数与求值一致 | `ANIM-P3` 的 `digest` 是并行批按输入顺序算出的姿势摘要；`ANIM-P0-POSE` 是 `poseToJoints` 之后的最终关节摘要，七种配置 + 100 角色全部**逐位相同**。 |
| 不回退 | 默认三开关全关时 `ANIM-P3` 一行不打；`MYVK_ANIM_P3_MEASURE=1` 的 `par/lod/cache` 全 0；老场景的求值链一个字节没改（只多几个 bool 判断）。 |
| perf 基线对比（100 角色 anim CPU 时间） | `tools/bench_anim_scale.py --roles 100 --frames 120`，7 组配置，见 §5。 |
| 内存与包体对比 | UE 源包 5340 轨 / 320400 键，键值内存 5,527,968 B → 2,860,532 B（**0.5175**），1325 条常量轨折叠，见 §5。 |

---

## 3 · 本轮真实修掉的问题

1. **`Skeleton::Joint::restTRSReady` 的并发写**。`Skeleton.h` 明写「引擎
   目前单线程渲染，没有并发采样同一具骨架的路径」；`Pose::setRest` 会在
   第一次采样时写 `mutable` 缓存。多 worker 同时首次采样同一具骨架 = 数据
   竞争，且症状是偶发姿势跳变。解法不是加锁（每根骨一次原子操作会把并行
   收益全交出去），而是主线程派发前对每具唯一骨架预热一次。
2. **统计口径：`thr` 被本批实际并行度覆盖**。只有 1 个请求时 `sample()`
   退化串行，第一版把 `stats.threads` 改成 1，日志看起来像「4 线程没生效」。
   拆成 `configuredThreads` 与 `ranThreads` 两列。
3. **统计口径：`residentClips` 跨帧归零**。`beginFrame()` 把整个 stats 清零，
   第二帧 `touch()` 因 `h.resident` 已为 true 不再累加 → 报 0。改成常驻集
   跨帧重算、本帧量单独用 `m_frameTouched` 统计。
4. **量化 `byteSize()` 固定头过大**。第一版每轨算 48 字节，短轨压完反而更胖
   （统计假象）。改成常量轨 20+16、R 轨 20、T/S 轨 20+24，自检改用 128 键
   长轨（真实资产形态）验压缩比。
5. **预采样的 time 必须能被精确预测**。第一版没有排除 `appliedDefaultClip`
   未补过的实体，首帧 `queued=0`。筛选条件现在覆盖所有会改 time / 叠加
   姿态 / 引入第二播放头的分支，并且主循环还有逐位命中校验兜底。

---

## 4 · 关键取舍（为什么这么做）

1. **不把 tick 整体改成多线程**。`tick` 里有时间推进写回、镜像 `sk.time`、
   事件落库、根运动写 Transform、Leader pose 二次遍历、挂点、mtime 缓存、
   日志 —— 「求值顺序是语义」是老契约。并行层只做**互不依赖的底座采样**，
   有副作用的后半条链仍串行。实测也支持这个取舍（见 §0）。
2. **降频不做插值**。URO 跳过的帧直接沿用上一帧 `jointMatrices`，
   不重新采样、不半帧插值，所以不存在「LOD 插值出来的第三种姿势」——
   这是能拿 memcmp 级摘要对拍的前提，也是它与「换个简化骨架」那类 LOD
   的根本区别。
3. **pose 缓存只对 `p3Simple` 实体开放**。弹簧骨 / LookAt / IK 自带状态，
   即使 clip 与 time 没变也在演化；整帧冻住会得到「头发停在半空」这种
   不报错的错。图 / 层 / NLA / 约束 / 状态机 / 混合 / 过渡同理。
4. **猜错 time 的代价必须是「变慢」而不是「算错」**。命中校验按
   (骨架, clip, time) 逐位比对，差 1 ulp 就回落原采样路径。
5. **量化放在存储/传输层，不动采样层**。`AnimOps.h` 当年「不做量化」的理由
   是「运行时 `AnimTrack` 是 float，量化会变成格式变了、运行时没变」。
   本轮产物是独立的 `QuantizedClip`，要用时解回 `SourceClip` → `AnimTrack`；
   老 `.vmesh` 一字节不用重烤（设计文档 §7「保持读取兼容」）。
6. **R 用 smallest-three 且统一符号**。q 与 -q 是同一个旋转，不统一符号
   会让相邻键在 ±q 间跳、反解出完全相反的旋转；`p3_quant_quat_sign_invariant`
   专门钉这一条。
7. **流式热度只统计「本帧真求值」的实体**。被 URO / 缓存跳过的实体不该把
   冷 clip 顶成热的；常驻名额按首次出现顺序给，不做 LRU（一帧内热度抖动
   会造成换进换出的加载尖刺）。

---

## 5 · 100 角色性能基线与内存/包体对比

复现：`python tools/bench_anim_scale.py --roles 100 --frames 120`
（机器：Intel Iris Xe 集显 / Debug 构建 `build/` / 120 帧 / 中位数口径取
累计 `tickus ÷ frames`；**Debug 数字的绝对量没有意义，只看同机同量法的相对比**）。

| 配置 | avgTickUs（100 角色/帧） | 批耗时 µs | queued / hits | 相对串行 |
|---|---:|---:|---:|---:|
| 串行基线（仅 MEASURE） | 11171.82 | – | 0 / 0 | 1.00× |
| 并行 1 线程 | 11908.78 | 2127.70 | 100 / 100 | 0.94× |
| 并行 2 线程 | 11197.73 | 1077.00 | 100 / 100 | 1.00× |
| 并行 4 线程 | 10999.02 | 1238.80 | 100 / 100 | 1.02× |
| 并行 8 线程 | 10769.29 | 1268.60 | 100 / 100 | 1.04× |
| LOD（单独开） | 2145.72 | – | 0 / 0 | **5.21×** |
| pose 缓存（单独开） | 312.04 | – | 0 / 0 | **35.80×** |

**所有配置的 `ANIM-P0-POSE` 摘要种类 = 1**（逐位一致）。

读法与边界，三条都别忽略：

- 并行**批本身**从 2127.70 µs（1 线程）降到 1077.00 µs（2 线程），约 2×；
  但采样只占整帧 tick 的一小部分，摊到 11 ms 上只剩 1.04×。4/8 线程不再
  变好是 worker 池栅栏与小批量的固定开销，不是算法退化。
- LOD 5.21× 来自 100 角色铺在 0~150 m，跨过 25/60/120 m 三档，83 个实体
  当帧被跳过；距离分布一变这个数就变。
- pose 缓存 35.80× 是**编辑器非 Play 态**（`dt=0`、播放头不推进）的形态，
  100 个实体全部命中。Play 中只要动画在走就不会这么夸张。两个数字都不能
  当成「引擎快了 35 倍」来宣传。

内存 / 包体（UE 源包 `assets/ue/mannequin/ue_clips.json`，按 P3 位宽公式估算
**键值布局**，不是整个 `.vmesh` 文件大小）：

| 项 | 值 |
|---|---|
| 源文件大小 | 9,970,167 B |
| clips / tracks / keys | 20 / 5340 / 320400 |
| 常量轨折叠 | 1325 条 |
| 原始键值字节 | 5,527,968 B |
| 量化后键值字节 | 2,860,532 B |
| **比例** | **0.5175**（省 48.25%） |

C++ 侧独立实测：`p3_quant_bytes_saved`（ratio < 0.8）、`p3_quant_r48_error_bounded`
（旋转误差 < 0.05°）、`p3_quant_t16_error_bounded`（位移误差 < 1e-3 m）、
`p3_quant_r32_error_bounded`（32-bit 旋转误差 < 0.5° 且比 48-bit 更省）。

---

## 6 · 复现命令

```bash
cd /e/code/cpp/venn-engin
ninja -C build

# 数值自检
MYVK_ANIM_TEST=1 MYVK_NO_WINDOW_SAVE=1 ./build/bin/Editor.exe --selftest \
  | grep -E 'ANIM-TEST p3_|ANIM-TOTAL'

# 端到端断言（约 8 个真进程）
python tools/verify_p3_scale.py --keep

# 100 角色性能基线（采集器，人看趋势）
python tools/bench_anim_scale.py --roles 100 --frames 120

# 回归登记链路（单用例，不是全量）
python tools/run_regression.py p3_scale --no-cache
python tools/check_regression_map.py
```

日志锚点：`ANIM-P3 f=... par/thr/ran/queued/hits/misses/digest/us/tickus/frames/
lod/full/reduced/coarse/frozen/lskip/cache/chits/cmiss/clips/unique/resident/skip`；
`ANIM-P0-POSE` 仍是逐位对拍的最终姿势摘要。

---

## 7 · 已知边界 / 明确不做（不粉饰）

1. **并行对整体 tick 只有 1.04×**（§0）。要把 100 角色真正压下去，下一步
   该做的是把「后续有副作用链」也拆成可并行的阶段（事件 / 根运动 / 挂点
   先收集副作用、主线程按实体顺序提交），而不是继续加 worker 数。
2. **流式只是热度表 + 驻留决策，不是真的卸载**。`.vmesh` 把 clip 内嵌在
   模型里，当前全部常驻；`ClipStreamer` 提供「哪些 clip 本帧真被用到」的
   可观测数据与预算策略，真正按需加载需要外部 `.vanim` 资产格式。
   `coarseBoneCap`（按遮罩裁剪参与骨数）同理：策略算出来了，渲染侧没接。
3. **设计文档标注为「可选」的三项本轮没做**：Motion Matching（§7 第 4 条
   明确「不进关键路径」，需要 pose 特征库 + 轨迹预测 + 全新资产管理）、
   FBX 增量重导入、Live Link。它们不是 P3 验收判据的一部分。
4. **可视化节点画布仍没有**（P2 遗留）。调试面板是只读观测，改图仍是
   「改 `.animgraph.json` → mtime 热重载」。
5. **P1 三条历史边界仍未关闭**：8 向能力齐但默认玩家未切、`weapon_`
   只关了运行时离线仍是前缀、`BoneMap::attachments` 无消费方（伞悬浮）。
   P3 的 IK 只改姿势不搬顶点，不是同一个问题。
6. **`lodCamera` 还没有EditorApp 每帧喂相机**，默认世界原点；距离来自
   `TransformComponent::position`。接上真实相机是 UI 侧一小步，但会改变
   所有既有场景的 LOD 分档，需要单独一轮像素基线验收。
7. **全量回归证据缺口仍在**。按用户 11-10 的明确要求，P0/P1/P2/P3 四轮
   都没有补跑 `run_regression.py --all`；P0 轮次停在 `56/189` 且当时 12 项
   红未复核。下次启动全量前先处理，再带上四个 `verify_animation*` 用例。
8. **`ANIM-P3` 是验收/性能锚点**，默认关闭或只在接线时打，不要拿来做生产埋点。
