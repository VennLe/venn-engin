# 《星蚀浮岛》主角设计规范（Character Bible）

> 基准：Key Visual `skyset_kv.png` 中前景少年（唯一风格基准，2026-12-16 定稿）。
> 定稿图：`character_sheet.png`（正/背设计表）+ `character_glide.png`（滑翔展开态）。
> 色板为 PIL 中位切分从 KV 角色区域实采（黄昏逆光场景，固有色 = 采样值去暖光回调）。

---

## 0 · 定位与叙事

- **身份**：16 岁"拾星者"，中性化少年（便于代入，男女玩家通吃）。
- **性格关键词**：好奇、轻快、坚韧；不卖苦大仇深。
- **核心叙事**：背上的**蜻蜓膜翼 = 滑翔能力的具象化**。翼不是装备，是他与星晶共鸣后苏醒的身体延伸——
  - **未解锁**（开局）：膜翼收拢贴背，膜色灰褐无透光 `#8A7B6A`，垂在身侧。
  - **已解锁**（收集达标后）：膜翼苏醒为琥珀透光，受光可透膜；滑翔时四翼展开。
  - 这把核心循环第 3 环"解锁滑翔"落成**可见的视觉状态变化**：旗标 `sky.glider.unlocked` 置位的那一帧，玩家应能一眼看出"翼醒了"。
- **KV 里他为什么眺望**：那正是第①环"发现浮岛"——设计表(收拢态)与滑翔图(展开态)是同一角色的两个叙事状态。

## 1 · 比例与体型

- 插画向 **5 头身**（少年感，非写实 7.5 头身）；肩窄、腰细、四肢偏长。
- 引擎低模 blockout 按此比例：头略大（强调少年感），站高约 1.6 m（世界单位），胶囊碰撞体不变（引擎判定与视觉分离）。

## 2 · 服装分解（逐件 + 固有色）

| 部位 | 描述 | 固有色（暗 → 受光） |
| --- | --- | --- |
| 头发 | 深棕蓬松乱发，多翘发束，刘海遮眉 | `#44332D` → `#77614C` |
| 上衣 | 奶油白宽松长袖束腰衫，袖口收紧，下摆过臀 | `#D9CFBF` → `#F1DAB0`(逆光边) |
| 挽具 | 棕色皮革十字胸带 → 背部翼接板（金属扣环） | `#77614C` → 暗 `#654840` |
| 腰带 | 宽皮带金属扣；**左小右大双挎包** + 垂穗 | `#77614C` → 暗 `#654840` |
| 手套 | 棕色露指手套（掌部加固） | `#654840` 系 |
| 裤 | 暖灰束脚裤，膝部绑带，裤脚扎进靴筒 | `#ADA99D` → `#7D7E79` |
| 靴 | 棕色高帮皮靴，翻边靴口，鞋头磨损泛白 | `#654840` → 暗 `#44332D` |
| 挂饰 | **腰间星晶瓶**（三要素落点，见 §4） | 星晶紫 `#9B7EDE` |

## 3 · 滑翔翼（本设计的灵魂件）

- **结构**：蜻蜓式**四翼**——一对大前翼（长，翼尖过头顶）+ 一对小后翼（约为前翼 55% 长）；翼脉 = 三主脉 + 羽状次脉；根部接入上背部金属接板（挽具的一部分）。
- **材质**：乳白半透膜 + 琥珀色翼脉。膜色 `#C3AB89` → 透光亮部 `#D2BC9F`，翼脉 `#AD8864`。
- **两态**：
  | 状态 | 形态 | 表现 |
  | --- | --- | --- |
  | 收拢 | 四翼向后下方折叠，贴背垂于身侧（设计表背面视图） | 膜色灰褐 `#8A7B6A`，无透光 |
  | 展开 | 四翼横向展开，翼面迎风微颤（滑翔图） | 琥珀透光，rim 光打透膜面 |
- **世界规则**：翼展开只在滑翔/飞行时发生；落地自动收拢。展开瞬间给一次"膜面绷直"的音效+微光脉冲（后续音频项）。
- **引擎侧现实（2026-12-16 阶段③落地）**：当前 `flightUnlockFlag` 开 =
  FlightModel 整帧接管（无"落地暂停"），所以在线两态 = **未解锁收拢灰褐 /
  解锁（飞行中）展开琥珀**。上表"落地自动收拢"的中间态（收拢琥珀）等飞行
  模型支持落地暂停后自然长出来 —— GLB 已含全部几何，无需再改资产。

## 4 · 三要素在角色上的落点（验收口径）

1. **赛璐璐**：toon 材质 `ShadingModel::Toon` + 描边；明暗二值带，不发渐变喷枪。
2. **冷暖对撞**：暖金 rim 逆光（`#F1DAB0` 边缘）对撞冷紫阴影（对齐引擎 toon 阴影色 `albedo*vec3(0.52,0.56,0.68)`）。
3. **星晶发光**：腰间**星晶瓶**——瓶内一小簇星晶紫 `#9B7EDE` emissive + Bloom，是角色身上唯一高频亮点；收集进度可在瓶内"晶量"上可视化（远期）。

**验收**：遮住其余只看角色——卡通感、冷暖对比、星晶亮点缺一即风格漂移。

## 5 · 引擎落地路线

| 阶段 | 内容 | 状态 |
| --- | --- | --- |
| ① 设计定稿 | 本文档 + 两张定稿图 + STYLE_BIBLE 词条修正 | ✅ 2026-12-16 |
| ② 低模 blockout | `tools/gen_skyset_character.py` 程序化生成 GLB（38 primitives/970 顶点，**每部件独立材质**——引擎 glTF loader 不读 COLOR_0，固有色走 baseColorFactor），`assets/models/characters/skyset_boy.glb`（收拢态）+ `skyset_boy_glide.glb`（展开态备用）。出厂 `game.json` player.model 已切；装配链实测：`MODEL-INSTANCE meshes=38 skinned=0` → 包围盒自动反推胶囊/眼高/弹簧臂，`GAME-PLAYER visual=model`。游戏内截图 `character_ingame.png` | ✅ 2026-12-16 |
| ③ 翼两态 | ✅ 2026-12-16。GLB 重构为**三命名 mesh**（`skyset_boy` 30 prim 无翼 / `wing_locked` 收拢灰褐 8 / `wing_glide` 展开琥珀 8 —— primitive 无名字，命名 mesh 是引擎按名分组的唯一稳挂点）；`character::updateWingVariants`（两宿主同一份实现）按实体名分组翻 `VisibilityComponent`，幂等、归属隔离（`findInAncestors<PlayerComponent>`）、owner-no-see 让位视角装具。四个调用点：编辑器 bind（rig pass 之后）/ runPlayers 逐帧、运行时 PlayerController::attach（rig pass 之后）/ simulate 逐帧（`m_player->update` 之后，解锁当帧展开）。锚点 `CHAR-WINGS player=%u flying=%d locked=n/8 glide=n/8` 只在变化帧打。自检 `--selftest wings` **18/18**；验收 `verify_skyset_wings.py` **33/33**（C 组钉解锁转换链、D 组钉出生即展开 + Game.exe 未起飞语义）；四件既有验收零回归。实机图 `character_wings_locked.png` / `character_wings_glide_editor.png` | ✅ 2026-12-16 |
| ④ 骨骼动画 | 走路/跑步/滑翔姿态（`AnimSwitch` 骨架来源已有注释铺垫） | 既有欠账 |

**阶段②工程说明**：出厂玩家换成无骨架 blockout 后，动画装配验收（`verify_char_locomotion`）的被测对象消失 → 加了 `MYVK_GAME_JSON` 测试注入钩子（`EditorScene::bindDefaultCharacter`，不设=逐字同从前），verify 自备 `assets/game.animtest.json`（player 回 anime_girl_rerig），**判据一字未动**，四件验收全绿（23/0 + 16/0 + 43/0 + 41/0）。**材质赛璐璐化（toon+描边）未做**：glTF 导入材质走 `makeMaterialPBR`（标准 PBR），主角赛璐璐观感待引擎材质链支持后单独一轮。

**低模顶点色表**（阶段②直接用）：发 `#44332D`、衣 `#E8E0D0`、挽具/靴 `#6E5644`、裤 `#9C9789`、膜(锁) `#8A7B6A`、膜(醒) `#C3AB89`、翼脉 `#AD8864`、星晶瓶 `#9B7EDE`。

## 6 · 词条（供再次生成对齐，已同步 STYLE_BIBLE §2.2）

```
Anime cel-shaded character concept sheet, slim 16-year-old sky-adventurer boy,
big messy dark-brown hair (#44332D), cream-white loose long-sleeve tunic (#D9CFBF),
four amber-brown translucent dragonfly-membrane glider wings folded on his back
(veins #AD8864, milky membrane #C3AB89, wingtips past his head), brown leather
cross chest harness and hip satchels (#77614C), warm-gray baggy trousers (#ADA99D)
tucked into brown high boots, fingerless gloves, tiny star-crystal bottle at belt
(#9B7EDE), warm rim light cool purple shadow, flat two-tone cel shading, subtle
lineart, plain background
```
