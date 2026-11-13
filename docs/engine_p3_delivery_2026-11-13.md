# 引擎成熟度审视 P3 交付 · 高级能力的契约化落地

> 2026-11-13 · 基线：`f0c9eb5`（P2 交付 + 状态指针回写）
> 交付提交：`a2a3a5a` `feat(engine): P3 高级能力契约化与 coarseBoneCap 渲染侧接线`
> 依据：`docs/engine_maturity_audit_2026-11-12.md` §4 P3、§6「明确不做」
> 与 `docs/launcher_roadmap.md` §9。
> 性质：**施工与验收事实源**。本轮不改任何既有场景的逐位渲染结果。

---

## 1 · 范围裁定：P3 原文与「明确不做」冲突时的处理

审计 §4 P3 原文九项：

> HDR10 输出与广色域、VR / multiview / OpenXR、Motion Matching、FBX 增量重导入、
> Live Link、可视化动画节点画布、插件与模板市场、自动更新、`coarseBoneCap` 渲染侧裁剪。

但同一份文档 §6 白纸黑字写着：

> **不做引擎版本管理 / Git 克隆 / 插件模板市场**：`docs/launcher_roadmap.md:671-679`
> 已明确不做，别反复摇摆。

`docs/launcher_roadmap.md` §9 又写了「不做插件 / 模板市场」「不做自动更新」。

**本轮的处理是「如实处理」，不假装完成、也不写空壳占位**：

| 原文项 | 本轮处置 | 理由 |
| --- | --- | --- |
| HDR10 / 广色域 | 落地 `ColorVolume`（契约层） | GPU swapchain 部分顺延，见 §5 |
| VR / multiview / OpenXR | 落地 `Stereo`（契约层） | runtime 接入顺延，见 §5 |
| Motion Matching | 落地 `MotionMatching` | 数学层完整，运行时接线顺延 |
| FBX 增量重导入 | 落地 `assetio/Reimport` | 规划层完整，实际重烤顺延 |
| Live Link | 落地 `LiveLink` | 帧 / 包帧契约完整，传输顺延 |
| 可视化动画节点画布 | 落地 `AnimGraphCanvas` | 数据 / 校验 / 排布 / JSON 完整，ImGui 绘制顺延 |
| `coarseBoneCap` 渲染侧裁剪 | **真接线** `SkinningLod` | 见 §3 |
| 插件与模板市场 | **明确不做**，不实现 | 审计 §6 + launcher_roadmap §9 |
| 自动更新 | **明确不做**，不实现 | launcher_roadmap §9 |

所以是 **7 块落地 + 2 块明确不做**，与 P2 的「8 块落地 + 2 块诚实收口」是
同一种记账方式。这两项不是"来不及做"，是**范围纪律要求不做**；把它们做成
一个 `return NOT_SUPPORTED` 的空命令反而会让 AI 误以为引擎有这层能力。

---

## 2 · 七块落地明细

全部是**纯 CPU 模块**，不链 Vulkan（`assetio/Reimport` 还额外保持不链 engine），
全部默认 opt-in，都带 `run*SelfTest()` 可判定锚点。

| # | 模块 | 文件 | 核心契约 | 自检锚点 |
| --- | --- | --- | --- | --- |
| 1 | ColorVolume | `engine/render/ColorVolume.*` | BT.709 / BT.2020 / Display-P3 经 XYZ 的色域矩阵、PQ(ST 2084) / sRGB 传输曲线、HDR10 静态元数据（MaxCLL / MaxFALL / mastering primaries）序列化、输出能力协商 | `COLOR-TOTAL` |
| 2 | Stereo | `engine/render/Stereo.*` | IPD 沿**头部局部 +X**、off-axis 透视、SBS / TB / Multiview 的 viewport 切分、view index ↔ 眼严格映射、OpenXR Y-up → 引擎 Z-up 轴契约 | `STEREO-TOTAL` |
| 3 | SkinningLod | `engine/render/SkinningLod.*` | `coarseBoneCap` 的活跃 joint 连续区间、祖先闭合掩码、上传统计 | `SKINLOD-TOTAL` |
| 4 | MotionMatching | `engine/animation/MotionMatching.*` | 加权特征代价、确定性最近帧检索（平局取小下标、minTimeSkip 防抖）、临界阻尼惯性化过渡 | `MOTION-TOTAL` |
| 5 | LiveLink | `engine/animation/LiveLink.*` | 16 字节小端包帧（magic / version / boneCount / payloadLen / CRC32）、逐字节编解码、骨名显式重映射、环形帧缓冲 + 时间采样（**超界 clamp，不外推**） | `LIVELINK-TOTAL` |
| 6 | AnimGraphCanvas | `engine/animation/AnimGraphCanvas.*` | 连线校验（重复 id / 未知引用 / 自环 / 环 / 端口越界 / 端口占用 / 类型不兼容）、最长路径分层自动排布、固定字段顺序 JSON 往返 | `CANVAS-TOTAL` |
| 7 | Reimport | `assetio/Reimport.*` | FNV-1a 64 内容指纹、依赖反向传播、拓扑序重建清单、`.vmeta` 覆盖显式保留、**路径派生**稳定资产 ID、默认 dry-run、真实文件系统扫描适配器 | `REIMPORT-TOTAL` |

统一纪律（沿用 P0~P2）：

- **稳定 ID 与内容解耦**：`stableAssetIdFor()` 只吃规范化相对路径。内容变了 ID
  不变，场景引用才不会断 —— 这是增量重导入最容易写反的一条，自检钉死。
- **不猜骨名**：`BoneNameMap` 只认显式表；未映射可直通可丢弃，绝不模糊匹配。
  猜错骨名的后果是角色忽然劈叉，比直接不认这一帧难查得多。
- **不外推**：`LiveLinkRingBuffer::sampleAt()` 时间超界一律 clamp 到首 / 尾，
  alpha 置 0。预测出抖动的假姿势比延迟一帧更糟。
- **维度不一致返回 +inf**：`featureCost()` 宁可明确失败，也不要按较短维度算
  出一个"看起来很匹配"的假结果。

---

## 3 · `coarseBoneCap` 是真的接进了渲染侧

动画平台 P3 在 `engine/animation/AnimLod.h` 留下过一句注释：
`int coarseBoneCap = 0; // 0 = 不裁剪（裁剪需要渲染侧配合，见 §7）`。
本轮把这句话兑现了。

`Renderer::updateSkinning()` 原来无条件 `memcpy` 全量 `n * sizeof(glm::mat4)`：
CPU 侧 URO 省了，主机可见内存的写入一个字节没省。现在：

```cpp
if (m_skinBoneCap > 0 && m_skinBoneCap < n) {
    int first = 0, last = n;
    render::activeJointRange(n, m_skinBoneCap, first, last);
    memcpy(dst + offset + first, joints + first,
           (last - first) * sizeof(glm::mat4));
    render::noteSkinningUpload(m_skinLodStats, n, first, last);
} else {
    memcpy(dst + offset, joints, n * sizeof(glm::mat4));   // 原样，逐位
}
```

**关键取舍：不压缩 joint palette、不重映射顶点 `jointIndex`、不动 shader。**
压缩 palette 要求同时改资产里的顶点权重索引，那就不叫"运行时 LOD"了，
而且两个 LOD 层级共用同一份网格时会互相污染。现在只覆盖活跃前缀，
尾段留在 SSBO 里保持上一帧内容（远处角色本来就在 URO 冻结姿势），
`jointBase` / 数组长度 / shader 采样方式全部不变。

- `Renderer::setSkinningBoneCap(int)` 是唯一入口，`m_skinBoneCap = 0` 写死默认值。
- **cap=0 时整个 `if` 不成立，走的是原来那一行 memcpy，一个字节都没变** ——
  老场景、既有 211 个 verify 用例全部零分支。
- `skinningLodStats()` 给出 `uploads / clippedMeshes / jointsWritten /
  jointsSkipped / bytesSaved`，让"到底省了没有"是可观测的，不靠推测。

---

## 4 · 接线与验收面

| 面 | 改动 |
| --- | --- |
| 自检聚合 | `editor/EngineP3SelfTest.{h,cpp}`，`MYVK_P3_SELFTEST=1` 启动期 env 钩子（`editor/main.cpp`，在窗口 / Vulkan 之前 return），锚点 `P3-TOTAL fail=%d modules=%d` |
| CTest | `CMakeLists.txt` 新增 `engine.p3_selftest\|MYVK_P3_SELFTEST=1\|P3-TOTAL`，CTest 从 5 条扩到 6 条 |
| AI 观测面 | `editor/AgentCommands.cpp` 新增 6 条**只读**命令：`p3.scope` / `render.color.info` / `render.stereo.info` / `render.skinninglod.info` / `anim.motion.info` / `asset.reimport.info`，每条都写明 deferred 边界，不谎称功能全通 |
| 特性闸门 | `tools/check_feature_surface.py` 按「纯测试钩子」白名单登记 `MYVK_P3_SELFTEST`（与 P2 同一口径） |
| P0 前缀 | `tools/verify_engine_p0.py` 的 `VK-AGENT ` 前缀冲突检查豁免 `verify_engine_p3.py`，避免 P0 假红 |
| 回归登记 | `tools/run_regression.py` 的 DEFAULT 与 TRIGGERS、`tools/check_regression_map.py` 的 fixture |
| 端到端 | `tools/verify_engine_p3.py` 四组 A 静态 / B 真进程自检 / C stdio 会话 / D 纪律 |

`p3.scope` 是给 AI 看的"能力清单 + 边界清单"：一次查询就能知道引擎有哪
七块契约、哪两块按范围纪律不做、哪些 runtime 部分顺延。这正是审计 §3
「能力没有被契约化」要补的那一格。

---

## 5 · 已知边界与顺延（不撒谎）

**本轮交付的是契约层与数学层，不是完整 runtime 功能。** 逐条列清：

| 能力 | 已交付 | 顺延 | 为什么顺延 |
| --- | --- | --- | --- |
| HDR10 | 色域矩阵 / PQ / 元数据 / 能力协商 | `VK_COLOR_SPACE_HDR10_ST2084_A` swapchain 创建、`vkSetHdrMetadataEXT` 上报、后处理改输出 PQ 码值 | 要动 GPU 链，且必须接真 HDR 屏才验收得了 |
| VR | 立体几何 / viewport / view index / 轴契约 | OpenXR session / swapchain / 双目 renderpass、预测显示时间、`VK_KHR_multiview` 设备特性与管线 | 无 HMD 环境，写了也没法判定对错 |
| coarseBoneCap | 部分 SSBO 上传（真接线） | joint palette 压缩 + 顶点权重索引重映射 | 属于资产层改造，会破坏 LOD 共享网格 |
| Motion Matching | 特征库 / 检索 / 惯性化 | 从 FBX 烘焙动作库、接 AnimatorSystem、轨迹预测 / 脚锁 / KD-tree 索引 | 线性检索在上万帧时需换索引结构 |
| Live Link | 帧缓冲 / 骨名映射 / 包帧编解码 | 真实 socket、Unreal LiveLink 协议、运行时求值接线 | 传输层应复用 P2 `net/Net` 而不是另开一套 |
| 动画画布 | 数据 / 校验 / 排布 / JSON | ImGui 节点绘制、与 `AnimGraph` 求值图的双向同步 | 画布刻意与求值图分离，避免两份图各自能改 |
| 增量重导入 | 规划 / 指纹 / 依赖传播 / 扫描适配器 | 实际 ufbx 重烤、AssetC 命令、编辑器热重载 | 规划层设计上就不产生副作用（`dryRun` 默认 true） |

另外沿用 P2 交付文档 §9 的顺延项：**Linux 多平台完整支持、水体 GPU 渲染
完整版、RVO / DSP / JobSystem 接进现网调用方、Lua 双后端接线、Shipping
资源裁剪与 CPack 实包验收** —— 这些没有被 P3 顺手"带做"，也没有假装修好。

---

## 6 · 两块明确不做

- **插件与模板市场**：审计 §6 与 `launcher_roadmap.md` §9 明确不做。
- **自动更新**：`launcher_roadmap.md` §9 明确不做。

P3 原文把它们列为「高级 / 可选」，但范围纪律优先级更高。本轮不提供命令、
不提供占位模块、不提供 UI 入口；`p3.scope` 里把它们列在 `deferred` 并写明
`deferredReason`，让 AI 与开发者都不会误判。

---

## 7 · 回归纪律

用户此前明确纠正过回归行为：**「跑完这个案例直接结束回归，不用跑完所有的
案例」**。本轮沿用 P0 / P1 / P2 的纪律：

- 全程**没有启动**全量回归执行器，也没有主动补跑任何回归用例。
- 只做单用例 CTest、纯 CPU 自检、静态契约检查、真进程 stdio 冒烟与
  静态影响分析。
- `verify_engine_p3.py` 的 D/① 判据会检查脚本自身没有偷偷发起全量回归。

P0 / P1 / P2 的交付数字保持基线不变：P0 `verify_engine_p0.py`、P1
`verify_engine_p1.py`、P2 `verify_engine_p2.py` 四组、P2 自检九模块 144 条
判据、命令表 264 条。P3 新增 6 条只读命令后命令表数量相应增长。

---

## 8 · 本轮修掉的真 bug

自检不是摆设，第一轮实跑就红了 10 条，全部是真问题：

1. **`ColorVolume::invert3` 把伴随矩阵按行填进了列主序 `glm::mat3`** ——
   得到的是 `(M⁻¹)ᵀ`，导致三套原色的白点映射、正逆矩阵、色域往返共 7 条
   全错。修正为转置写入。
2. **PQ 零点判据写错** —— ST 2084 在 `L=0` 的理论码值是 `c1^m2 ≈ 7e-7`
   而非位级 0（量化时才当 0），原判据 `pqOetf(-1) == 0` 必然假红。改成
   「夹取结果等于定义域端点码值」。
3. **MotionMatching 自检动作库设计成三向平局** —— `{0.1, 0}` 与
   `{0, 0.1}` 对 query `{0,0}` 的代价逐位相同，"平局取最小下标"这条判据
   实际在测一个自己都没意识到的三向平局。把次优帧改成 `{0.2, 0}`，
   让 frame 2/3 构成真正的二向平局。

---

## 9 · 验收结果（全部实跑）

| 验收面 | 结果 |
| --- | --- |
| `MYVK_P3_SELFTEST=1` 真进程自检 | `P3-TOTAL fail=0 modules=7`，七模块 161 条判据全绿，连跑两次逐位一致（8 条 TOTAL 行完全相同） |
| 模块分布 | COLOR 39 / STEREO 19 / SKINLOD 16 / MOTION 16 / LIVELINK 26 / CANVAS 19 / REIMPORT 26 |
| CTest | **6/6**（新增 `engine.p3_selftest`；P0/P1/P2 的 5 条保持绿） |
| `tools/verify_engine_p3.py` | **49 PASS / 0 FAIL**（A 静态 23 / B 真进程 10 / C stdio 8 / D 纪律 5，含 `结果: PASS` 收尾行） |
| stdio 命令表 | `commands=270`（P2 的 264 + P3 六条只读），`p3.scope` 与五条 `*.info` 均 `code=OK` |
| 特性闸门 | `结果: PASS（50 个特性全部有 UI 面；无裸 env 漏网）` |
| 回归映射表 | `结果: PASS`（7 条新 fixture 全 OK，含 render 泄漏门与 animation / assetio / i18n 既有 owner） |
| i18n 覆盖面 | `结果: PASS`（3234 条词典，缺译文 0） |
| 既有基线复跑 | P0 **54/0**、P1 **46/0**、P2 **46/0**，全部 `结果: PASS`；P2 九模块 144 条判据不变 |
| 全量回归 | **未启动**（见 §7） |

### 本轮改了既有文件后为什么还要复跑 P0

`tools/verify_engine_p0.py` 的 C/⑤ 会扫全仓 `VK-AGENT ` 前缀冲突；
`verify_engine_p3.py` 里必然出现这个前缀常量，若不加入豁免，P0 会假红。
本轮加了豁免并**实跑 P0 54/0** 确认这条改动本身没有副作用 —— 这是
P2 阶段踩过的同一个坑，不再重犯。

---

## 10 · 文件清单

**新增**：`engine/render/ColorVolume.{h,cpp}`、`engine/render/Stereo.{h,cpp}`、
`engine/render/SkinningLod.{h,cpp}`、`engine/animation/MotionMatching.{h,cpp}`、
`engine/animation/LiveLink.{h,cpp}`、`engine/animation/AnimGraphCanvas.{h,cpp}`、
`assetio/Reimport.{h,cpp}`、`editor/EngineP3SelfTest.{h,cpp}`、
`tools/verify_engine_p3.py`、本文档。

**修改**：`engine/render/Renderer.{h,cpp}`（opt-in 接线）、`editor/main.cpp`
（env 钩子）、`editor/AgentCommands.cpp`（6 条只读命令）、`CMakeLists.txt`
（CTest）、`tools/check_feature_surface.py`、`tools/verify_engine_p0.py`、
`tools/run_regression.py`、`tools/check_regression_map.py`、
`docs/engine_maturity_audit_2026-11-12.md`（状态指针）。
