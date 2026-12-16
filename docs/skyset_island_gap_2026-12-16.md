# 「星蚀浮岛」游戏需求 —— 引擎差距审计与纵切片实施计划

> 审计日期：2026-12-16
> 方法：拿用户给出的完整游戏设定，逐条对照引擎代码（不是概念对照），
>      只记「现成能用」「空白要补」「要接线」三类，全部带代码证据。
> 目的：用真实游戏开发压出引擎短板，发现空白**立即补引擎**，不做绕过式 hack。
>
> 2026-12-16 追加：用户拍板核心循环 = **发现浮岛 → 解谜/收集 → 解锁滑翔 → 抵达更高岛**，
> 并要求先定 Key Visual 锁定三要素。风格契约见 `docs/skyset_concept/STYLE_BIBLE.md`，
> 主视觉 `docs/skyset_concept/skyset_kv.png`。飞行因此实现为**解锁门控**（见 §2.2）。

---

## 0 · 需求锚点（一句话）

被"星蚀"撕裂的浮空群岛；玩家驾驶可升级的**风帆滑翔艇**穿梭群岛，
收集星晶、修复神殿。美术是**日系二次元赛璐璐 + 吉卜力柔光 + 新海诚天空**，
基调明亮治愈。首个场景是直径约 200 m 的**起始浮岛**（草甸、星语树、风车、木屋、栈桥）。

核心循环 = **在悬浮的岛之间飞行** + **收集** + **看风景**。
这三个动作分别压在引擎的三个真实空白处（见 §2）。

---

## 1 · 现成能力（审计通过，直接用，不重复造）

| 需求 | 引擎现状 | 证据 |
| --- | --- | --- |
| 赛璐璐卡通着色 | `ShadingModel::Toon`，ramp 色带、两档量化、阈值化高光 | `engine/assets/Material.h:160`、`assets/shaders/pbr.frag:840` |
| 轻微边缘描边 | 深度预通道边缘检测，非 inverted-hull | `engine/render/FeatureRegistry.cpp:409`、`docs/anime_gap_audit.md §11` |
| 柔光泛光 Bloom | 亮部提取 + 高斯 H/V + 合成 | `assets/shaders/bloom_bright.frag` / `bloom_blur.frag` |
| 体积光 / 丁达尔 / 云隙光 | 体积雾 froxel + god rays | `FeatureRegistry.cpp:190, 301`、`assets/shaders/fg_godrays.frag` |
| 黄昏到黎明天空渐变 | 天空模型 + 昼夜循环 | `FeatureRegistry.cpp:228`、`assets/shaders/sky_model.glsl` |
| 菲涅尔反射（水面 / 星晶） | 水体菲涅尔 + 高光 | `assets/shaders/water.frag`、`engine/water/` |
| 云鲸 / 星蝶 / 粒子 | GPU 粒子系统 | `FeatureRegistry.cpp:345`、`engine/fx/` |
| 交互 / 触发 / 收集 | `InteractableComponent` + 事件总线 + autoTrigger + 规则 | `engine/interaction/`、`docs/interaction_layer_2026-12-14.md` |
| UI（收集计数 HUD） | UI2 系统 | `engine/ui2/` |

**结论**：美术表现层基本是现成的，不需要新写着色器。真正的短板在**几何**与**玩法运动**。

---

## 2 · 空白 / 不足（本次要补的引擎能力）

### 2.1 浮空岛几何 —— 高度场表达不了"底部悬空"

- 引擎地形是**高度场**：`TerrainComponent::source` 指向 `.vterrain`，
  `terrain.vert` 里 `pos.z += texture(heightMap, uv).r * maxHeight`
  （`engine/ecs/Components.h:2132`）。它只能表达"平面上方起伏"，
  **无法表达"上表面草甸、底部垂挂倒锥岩体"的悬浮岛**。
- 内建网格原语只有 `cube / plane / sphere / cylinder / grass / tree / flower / bush / rock`
  （`engine/scene/SceneSerializer.cpp:989-999`）。**没有浮岛原语**。
- 影响：起始浮岛、远处浮岛剪影、矿洞岛、神殿遗址——四大场景全部卡在这里。
- **补法**：新增程序化"浮岛"原语（旋转轮廓 lathe：顶面圆盘草甸 + 向下收窄的岩体 + 尖端），
  经 `builtin shape` 暴露到场景 JSON，带自检。见任务 #684。

### 2.2 滑翔飞行控制 —— 只有地面胶囊控制器

- 玩家移动只有 `CharacterControllerComponent`（胶囊 + 重力 + 跳跃 + 地面吸附），
  `PlayerController::update()` 全程假设"脚下有地面"
  （`runtime/PlayerController.cpp:268`，`m_desc.ground = world->heightfield()`）。
- 全仓检索 `fly / glide / flight / glider / wing / sail` 在移动相关代码**零命中**。
- 影响：核心玩法"驾驶滑翔艇在岛间飞行"完全做不了。地面控制器硬改成飞行
  会破坏既有四种游戏类型（FPS/TPS/卡牌），不能动。
- **补法**：新增独立飞行/滑翔组件 + 纯函数飞行物理层（升力、阻力、俯冲加速、
  风速、转向），运行时按组件挂接，地面控制器保持不动。见任务 #685。

### 2.3 星晶收集 + 计数 HUD —— 交互有骨架，缺"可拾取物"语义

- 交互骨架有 `autoTrigger` / flag / 事件总线（`engine/interaction/`），
  但"拾取即消失 + 全局计数 + HUD 显示"这条链没有现成模板。
- **补法**：用现成 `TriggerComponent` + 脚本钩子实现拾取，计数走 flag/HUD 接线，
  不新增引擎大件（这是"接线"而非"空白"，见 §3）。见任务 #686。

### 2.4 可穿越云海 —— 天空云 vs 可飞入的云层

- `sky.frag` 的云是天空盒背景，**不可穿越、无视差**。体积雾有 froxel 但没有
  "厚云层 + 飞入其中"的云海语义。
- 影响：云海航道"鲸鱼穿梭云中、飞入云层"表现力不足。
- 处理：本轮纵切片先用体积雾 + 半透明云片近似；记录为**后续 P1 引擎项**
  （真正的参与介质云海），不伪装成已解决。

---

## 3 · 需要接线（引擎件都在，只是没连到这个游戏）

- 星语树内部流动星光 → Toon + emissive + 半透明材质，现成。
- 黄昏逆光剪影 → 定向光低角度 + god rays，现成。
- 六边形星晶按稀有度变色 → 程序化材质 + 顶点色/材质色，现成。
- 收集计数 HUD → UI2 + flag sink，现成。

---

## 4 · 纵切片路线（本轮实际交付）

| 阶段 | 内容 | 验收 | 任务 |
| --- | --- | --- | --- |
| P0 | 引擎补：浮空岛几何原语 | 自检 + 场景可生成浮岛 | #684 |
| P1 | 引擎补：滑翔飞行控制器 | 纯函数自检 + 运行时挂接 | #685 |
| P2 | 起始浮岛场景（含 P2.3 收集接线） | 编辑器/运行时打开、最大化截图可见 | #686 |
| P3 | 端到端验收 + 文档 + 记忆 | verify 脚本绿、截图、差距清单更新 | #687 |

**刻意不做**（避免过度承诺）：四个场景全做 / 角色骨骼动画 / 云鲸 AI / 神殿解谜。
这些是纵切片跑通后的后续阶段，会在文末"已知未覆盖"列出。

---

## 5 · 已知未覆盖（纵切片之后的阶段）

- 云海航道 / 矿洞岛 / 神殿遗址 三个场景。
- 主角/NPC 模型与骨骼动画（引擎有管线，但缺美术资产）。
- 云鲸、星蝶、苔石龟的生物 AI 与行为。
- 真·参与介质云海（见 §2.4）。
- 风帆滑翔艇的"可升级"数值系统。
