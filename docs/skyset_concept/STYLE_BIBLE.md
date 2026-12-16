# 《星蚀浮岛》风格契约（Style Bible）

> 主视觉（Key Visual）：`skyset_kv.png`（2016×1152，16:9）——**所有资产的唯一风格基准**。
> 生成日期：2026-12-16。任何新资产先对齐本文件的"三要素"，再看模块词条。

---

## 0 · 三要素（风格锚点，缺一不可）

1. **赛璐璐渲染（Cel-shading / 三渲二）**：硬边明暗二值带 + 轻微描边 + 手绘质感。
   - 引擎落点：`ShadingModel::Toon`（`Material.h:160`）+ ramp 色带 + `outline.enabled`。
2. **冷暖对撞光**：暖金逆光（黄昏/黎明的"神光"）对撞冷紫阴影。
   - 引擎落点：低角度定向光 + `godrays.enabled` + toon 阴影色 `albedo*vec3(0.52,0.56,0.68)`（`pbr.frag:1042`）。
3. **星晶发光点**：紫色发光晶体作为画面里的高频亮点，贯穿所有场景。
   - 引擎落点：emissive 材质 + Bloom 亮部提取 + 顶点色 alpha 风场无关（晶体不摆）。

**验收口径**：任何一张资产图，遮住主体只看这三点——若"卡通感/冷暖对比/紫晶亮点"任一消失，即风格漂移，重做。

---

## 1 · 色彩体系（锁定）

| 角色 | 色值 | 用途 |
| --- | --- | --- |
| 主色·天青蓝 | `#7EC8E3` | 天空、云海、远景 |
| 主色·暖橙金 | `#F5B461` | 逆光、god ray、草甸受光面 |
| 主色·云母白 | `#F7F3E9` | 神殿大理石、云、UI 底 |
| 辅色·星晶紫 | `#9B7EDE` | 星晶、阴影冷调、UI 点缀 |
| 辅色·苔绿 | `#8FB996` | 草甸、藤蔓 |
| 辅色·珊瑚粉 | `#F2A0A0` | 花、暖色点缀 |

阴影偏冷紫，高光偏暖黄，整体**低对比、高通透**。天空恒定黄昏→黎明渐变。

---

## 2 · 拆模块生成（分开喂词条，避免风格漂移）

三条词条流**各自独立**生成，只在交付前用三要素对齐。

### 2.1 场景（Environment）
```
Anime cel-shaded floating sky island environment concept art, grassy round island
with inverted rocky underside and hanging glow vines, white windmill, tiny wooden
cabin, giant translucent star-tree with flowing light inside, wooden dock,
distant floating island silhouettes, broken rainbow bridge, sea of clouds below,
warm golden hour god rays against cool purple shadows, floating purple star
crystals, Ghibli soft light meets Makoto Shinkai sky, hand-painted, subtle outline,
no characters --ar 16:9
```
- 起始浮岛 / 云海航道 / 星晶矿洞岛 / 天空神殿遗址 四张，**共用同一条光照后缀**。

### 2.2 角色（Character）
> 2026-12-16 收敛：主角设计已按 KV 前景少年定稿，详见 `CHARACTER.md`（含实采色板）。
> 旧词条（紫缕发/护目镜/披风版）与 KV 不符，已废弃，勿再使用。
```
Anime cel-shaded character concept sheet, slim 16-year-old sky-adventurer boy,
big messy dark-brown hair, cream-white loose long-sleeve tunic, four amber-brown
translucent dragonfly-membrane glider wings folded on his back, brown leather
cross chest harness and hip satchels, warm-gray baggy trousers tucked into brown
high boots, fingerless gloves, tiny star-crystal bottle at belt, warm rim light
cool purple shadow, flat two-tone cel shading, subtle lineart, plain background
--ar 3:4
```
- 主角 / 风语商人 / 云鲸 / 星蝶 / 苔石龟 分开生成；主角保持**中性化**便于代入。
- 主角膜翼**两态**是叙事件：收拢灰褐（未解锁）↔ 展开琥珀透光（滑翔中），详见 `CHARACTER.md` §3。

### 2.3 UI（Interface）
```
Game UI concept, parchment texture base with hand-drawn line borders and star
crystal ornaments, rounded handwriting title font with clean sans-serif body,
hexagonal star crystal collectible icons color-coded by rarity white blue purple
gold, soft glow ring prompts with floating arrows no hard buttons, sky blue warm
orange crystal purple palette, flat cel-shaded aesthetic --ar 16:9
```

---

## 3 · 玩法优先于美术 —— 核心循环（锁定节奏）

> 用户 2026-12-16 拍板：**发现浮岛 → 解谜/收集 → 解锁滑翔能力 → 抵达更高岛屿**。
> 美术服务于这个节奏，不为展示而堆元素。

| 阶段 | 玩家动作 | 引擎支撑 | 本轮落地 |
| --- | --- | --- | --- |
| ① 发现浮岛 | 在起始浮岛上环顾、看到远处浮岛与神殿 | 浮岛几何原语 + 天空 | 已补 `builtin island` |
| ② 解谜/收集 | 拾取星晶（计数 + 发光反馈） | 交互骨架 + 旗标 | 纵切片场景 |
| ③ 解锁滑翔 | 收集达标 → 旗标 `sky.glider.unlocked` 置位 | 旗标 + 飞行解锁门 | 已补 `flightUnlockFlag` |
| ④ 抵达更高岛 | 驾驶滑翔艇飞向更高浮岛 | 飞行物理 `FlightModel` + 交互体积分 | 已补：云海航道场景 + 着陆信标，41/41 |

**关键设计**：飞行**不是开局能力**，而是收集解锁的奖励——这正是"玩法优先"的落点。

**④ 的实现要点（2026-12-16 实测）**：飞行玩家在两宿主都保留
`CharacterControllerComponent`、每帧写回 Transform，且交互在其后 tick，
所以"飞抵着陆区"走**现有交互体**即可——不需要新造"飞行到达判定"引擎层。
`verify_skyset_cloudlane.py` 的 D 组把玩家出生即抬到空中、着陆区包住它，
断言 `actors>=1 / winFired>=1 / sky.cloudlane.reached writer=script`，
作为这条不变量的守护：任何让飞行玩家脱离交互采集的改动都会立刻变红。

---

## 4 · 已落地 / 未覆盖

- 已落地：浮岛几何原语、飞行物理 + 解锁门、Key Visual、风格契约。
- 起始浮岛纵切片已完成并做视觉收口：`skyset_start_island.json` +
  `skyset_crystal.vks`，终稿截图 `skyset_slice_final.png`。光照、紫晶
  发光、英雄机位与编辑器地板隐藏都已登记进 A/B/C 判据。
- 云海航道场景已完成：`skyset_cloudlane.json` + `skyset_cloudlane.vks`，
  出发岛 → 4 块逐级升高的漂浮石板 → 更高的天空神殿前哨，紫色引导星晶与
  云鲸对齐三要素；着陆信标把"飞抵"落成旗标 `sky.cloudlane.reached`。
  全景截图 `cloudlane_hero.png`。验收 41/41。
- 岛面圆盘地面已完成（同日）：两份场景 `groundPlane=false`，地面 =
  岛面圆盘（`physics/IslandGround`）——站得住岛顶、走出岛缘会掉，
  无限隐形地面已从浮岛世界清除。验收 16/16（含站立/掉落双探针）。
- 主角设计已定稿（同日）：`CHARACTER.md` + `character_sheet.png` +
  `character_glide.png`，色板从 KV 角色区域实采；膜翼两态绑定
  `sky.glider.unlocked` 叙事。
- 主角低模已进游戏（同日）：`tools/gen_skyset_character.py` →
  `skyset_boy.glb`（无骨架 blockout，每部件独立材质），出厂 `game.json`
  已切；装配链四件验收全绿（23+16+43+41）。游戏内截图
  `character_ingame.png`。材质赛璐璐化与骨骼动画属后续轮。
- 未覆盖（后续阶段）：矿洞岛 / 神殿遗址两场景、角色骨骼动画、
  云鲸/星蝶/苔石龟 AI、真·参与介质云海、滑翔艇升级数值、
  岛体**侧壁/底部**碰撞（圆盘只挡顶面，侧向/下方穿模）、坠落重生。
