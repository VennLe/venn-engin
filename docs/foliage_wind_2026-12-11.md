# 植被风场 —— 树 / 灌木 / 花 / 草网格终于会动了

> 对应 `docs/engine_gaps_2026-12-10.md` 里"植被几乎是空的"那一条的
> **P0 第 2 项**（第 1 项"草接光照"见 `docs/gi_and_sky_2026-12-11.md`
> 同批次的 `tools/verify_grass_lighting.py`）。
>
> **本文档的每个数字都来自本机实测**，复现命令在 §6。

---

## 0 · 一句话结论

**风场接到了 `pbr.vert` / `shadow.vert` 上，权重走顶点色 alpha。树在摆、
影子跟着摆、石头一个像素都不动。验收 40/40 PASS。**

| 项 | 做法 | 硬数字 |
|---|---|---|
| 树 / 灌木 / 花 / 草网格**完全静止** | 风场共享头文件 `venn_foliage_wind.glsl`，权重 = 顶点色 alpha | 风开/关两轮：**植被 1299 像素变化**、地面树影 **1070 像素变化** |
| "没处理过的网格会不会跟着摆" | alpha 定义成**锚定度**（1 = 钉死），`Vertex::color` 默认全 1 | **石头 0 像素变化**（不是"很少"，是 0） |
| "影子会不会不跟着摆" | `shadow.vert` 读同一个 alpha、走同一个头文件 | 地面树影区域 **1070 像素**随树一起变 |
| 风是不是活的 | 时钟钉在 3.25 s 与 3.80 s 各截一次 | 植被 **234 像素**不同；石头仍然 **0** |
| 关掉是不是回到基线 | `enabled=0` 与 `strength=0` 两条路径 | **0 像素差异** |

**顺带修掉两个"存盘即丢"的真 bug**（§5）：灌木在 `SceneSerializer` 里
缺反序列化分支（存盘再打开，灌木**整个消失**，只打一条 warn）；石头的
`seed` 没进 `MeshSource`（存盘再打开，石头**换了一块形状**）。

---

## 1 · 问题：风只吹草，不吹树

`engine/foliage/GrassField.h` + `engine/render/GrassGpuPass.cpp` 那套 GPU
实例化草**一直有风**（`GrassWind` push 常量 + `grass.vert` 里的位移）。
但 `assets.tree()` / `bush()` / `flower()` / `grass()` 生成的是**普通网格**，
走的是 `pbr.vert` —— 那条路径上**一个风字都没有**。

于是画面是：脚边的草在摇，一米外的灌木和树纹丝不动。这比"全都不动"更假
—— 它让玩家一眼看出"会动的那部分和不会动的那部分不是一套东西"。

## 2 · 设计：权重放哪、怎么给

### 2.1 alpha = **锚定度**，不是摆动量

`Vertex::color` 默认全 1（rgb 是"不染色"），alpha 也跟着是 1。所以：

```
位移权重 = (1 - alpha)^1.6      alpha = 1 → 位移恒 0
```

把 alpha 定义成锚定度，**没处理过的网格位移恒为 0、逐像素不变**。反过来
定义（alpha = 摆动量）的话，仓库里每一个网格都会开始摆 —— 墙面、箱子、
角色，全部。

这也是为什么**岩石不调用 `writeWindAnchor`**：不写就是钉死，不需要一张
"哪些网格不该动"的黑名单。

### 2.2 锚定度是**纯 z 的函数**，部件不参与

树是树干 / 树枝 / 树冠三种部件拼的。它们在**同一个高度上必须拿到同一个
位移**，否则交界面会被撕开（树枝从树干上"脱臼"、树冠从树干顶滑走）。

所以 `writeWindAnchor` 只看 `pos.z`，不看顶点属于哪个部件 —— 部件之间
**不可能**不一致，因为它们根本不参与计算。这比"给每种部件各写一条规则、
靠人记住要对齐"可靠得多。

### 2.3 `shape` 先把着色器的 1.6 抵消掉

着色器自己会做 `bend = pow(1 - alpha, 1.6)`。`writeWindAnchor` 里先把它
抵消，让"我想要什么曲线"能直接写成 `shape`（位移 ∝ t^shape）：

| 植被 | sway | shape | 语义 |
|---|---|---|---|
| 草 | 0.30 | 1.0 | 细长悬臂，线性 |
| 花 | 0.35 | 1.4 | 茎细但有韧性，低处几乎不动 |
| 灌木 | 0.35 | 1.2 | 半木质化，整丛小幅摇 |
| 树 | 0.60 | 2.0 | 树干按悬臂梁弯，树冠整体倾 |
| 岩石 | — | — | **不调用**（钉死） |

不抵消的话，四种植被的曲线要各自反推一次 1.6 次方 —— 四个人四种理解。

**`sway` 不是摆动量，是相对全局风强度的比例。** 全局强度是按**树梢**定的
（米），灌木比树矮两个数量级，给它和树一样的绝对位移会像插在地上的塑料球。

## 3 · 为什么必须是共享头文件

深度预通道与前向**共用同一份顶点着色器**，浮点差异会让 early-Z 闪烁；
阴影通道更严格 —— 顶点变换只要和主 Pass 有一处不一致，症状就是
"树在摆、影子纹丝不动"，而且**不报错**。

这个仓库已经被同一类问题咬过两次（morph 影子不跟着走 / 天空 push 范围
disturb set 0），所以 `venn_foliage_wind.glsl` 刻意做成"编译期只有一处"，
`pbr.vert`（默认 / `VENN_INSTANCING` / `VENN_MDI` 三份 .spv）与 `shadow.vert`
都 `#include` 它。

`shadow.vert` 因此多读一条 `location = 5`（顶点色），`Mesh.h` 的
`attributeDescriptionsShadow()` 同步喂上 —— 少喂一条读到的是全 0，
对风场来说正好是"静默不摆"，最难发现的一种。

## 4 · 为什么走 FrameUBO 尾部，而不是 push constant

`PushConstants` 已经是 128 字节且**逐字段被前向 / 草 / 栅格三条管线共用**
（改一处全部要跟着改，否则验证层把已绑的 set 0 判成 "disturbed"，
刷 `VUID-vkCmdDraw-None-08600`）。与 `skyAtmo` 同一个理由。

所以 `foliageWindDir` / `foliageWindParams` 追加在 `FrameUBO` **末尾**
（offset 864 / 880，`static_assert(sizeof == 896)`）。追加只能放末尾：
`sky.vert` / `grid.vert` / `shadow.vert` / `cluster_build.comp` 只声明前缀。

## 5 · 顺带修掉的两个持久化 bug

| bug | 症状 | 修复 |
|---|---|---|
| `SceneSerializer` 的 builtin 分支有 `grass`/`tree`/`flower`/`rock`，**唯独没有 `bush`** | 灌木存盘再打开**整个消失**，只打一条 `unknown builtin shape` warn | 补 `if (shape == "bush") return am.bush(size, name);` |
| `MeshSource` 不存 `seed`，`am.rock(size, name)` 走默认 0 | 用非 0 seed 生成的石头，存盘再打开**换了一块形状**，日志无异常 | `MeshSource::seed` + 序列化 / 反序列化 + `tagBuiltinMesh(..., seed)` |

两条都是"不报错、只是悄悄对不上"的类型，与本轮风场的验收纪律同源。

## 6 · 验证

```bash
python tools/verify_foliage_wind.py            # 40 条
python tools/verify_foliage_wind.py --only C   # 只跑核心 A/B
```

| 组 | 验什么 | 结果 |
|---|---|---|
| A | 契约：共享头文件（不是复制）/ 属性表喂了 location 5 / FrameUBO 896 / 四个植被写 alpha、岩石不写 / 零长度风向不产生 NaN | 23/23 |
| B | 真场景跑起来、验证层 0 错误、灌木能读回来、树/灌木/石头都画出来了 | 7/7 |
| C | **核心**：风开/关 A/B | 植被 **1299** / 石头 **0** / 地面树影 **1070** |
| D | 时钟钉在 3.25 s 与 3.80 s：风是活的 | 植被 **234** / 石头 **0** |
| E | `enabled=0` vs `strength=0` 回到同一张图 | **0** 像素差 |

### 6.1 为什么必须冻结时钟

风是时间的函数：两轮截图之间树本来就在动，"风开/风关"的差异里会混进
时间噪声，**"石头逐像素不变"这种断言根本立不住**。所以加了
`MYVK_FOLIAGE_WIND_TIME`（把 `m_foliageWindTime` 钉死，验证钩子，不进
注册表 —— 用户想停风用的是有 UI 的 `foliage.wind.enabled`）。

冻结之后两轮之间没有任何噪声源（同时关掉自动曝光与 TAA），"石头 0 像素
变化"才是干净的证据而不是运气。

### 6.2 回归

`verify_foliage_mesh` / `verify_csm` / `verify_local_shadow` /
`verify_shader_variants` / `verify_instancing` / `verify_mdi` /
`verify_grass_gpu`（38/38）/ `verify_grass_lighting`（26/26）/
`verify_gi` / `verify_ibl` 全部 PASS；`check_regression_map` PASS。

`check_feature_surface` 从 23 条失败降到 17 条（本轮新增的 6 条已全部
登记：特性进 FEATURES、回归进 DEFAULT、测试钩子进白名单）。**剩下的 17 条
是既有欠账**（GI / 大气散射 / 阴影 BVH 三组 env 未登记），不是本轮引入的。

## 7 · 没做的 / 已知限制

- **全局只有一个风强度（米）**。每种植被靠 `sway` 系数分摊，但"5 m 的树和
  0.4 m 的草用同一个绝对强度基准"这件事本身是妥协 —— 真正的做法是按实例
  高度缩放，而那需要第二个通道（`uv2` 现成但没用）。
- **树冠是整体平移 + 随高度剪切**，没有叶片级抖动。树冠是 10×6 的团块
  而不是叶卡，逐顶点相位会让整团叶子像果冻一样颤，比整体平移更假。
  `vennFoliageWind` 的 `worldPos` 参数就是留给这一刀的（当前不参与计算）。
- **植被 LOD 链仍然没有**（`buildBuiltinLods` 无 `tree`/`bush`/`rock` 分支）。
  规模层的实测结论是"LOD 是唯一在规模下真省 GPU 的"，这一条仍然欠着。
- **风不进阴影 BVH 的包围盒**。位移最大约 8 cm（默认强度），远小于包围盒
  的保守余量，但严格说屏幕边缘可能切掉几像素树梢。
