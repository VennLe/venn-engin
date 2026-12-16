# 《星蚀浮岛》起始浮岛纵切片（2026-12-16）

> 目的不是做一张好看的图，而是**用真游戏压引擎**：核心循环跑通的同时，
> 把暴露出来的引擎空白/缺陷当场补掉。风格基准见
> `docs/skyset_concept/STYLE_BIBLE.md`，差距审计见
> `docs/skyset_island_gap_2026-12-16.md`。

---

## 1 · 交付内容

| 文件 | 作用 |
| --- | --- |
| `assets/scenes/skyset_start_island.json` | 起始浮岛可玩场景（15 实体） |
| `assets/scripts/skyset_crystal.vks` | 具名钩子 `crystalTaken`：三颗齐了才置解锁旗标 |
| `engine/flight/FlightModel.h/.cpp` | 纯函数飞行物理 + `glideEntryPitch` 入口钳制 |
| `runtime/PlayerController.cpp` | 运行时飞行分支（绕过地面胶囊） |
| `runtime/RuntimeApp.cpp` | 每帧从 GameFlags 读解锁门 + 出生点复制飞行配置 |
| `editor/EditorScene.cpp` | 编辑器 Play 出生点复制飞行配置 |
| `editor/EditorApp.cpp/.h` | 编辑器 Play 的飞行分支、逐实体跨帧状态、遥测 |
| `tools/verify_skyset_vertical_slice.py` | 四组验收（已登记进 `run_regression.py` DEFAULT） |

浮岛原语 `builtin shape=island`、`MeshPrimitive::Island`、场景序列化与
Inspector 参数UI 是前两轮（#684）补的；本轮第一次把它用进真场景。

---

## 2 · 核心循环如何落地

| 阶段 | 场景里的东西 | 引擎机制 |
| --- | --- | --- |
| ① 发现浮岛 | `StartIsland` 半径 100 m（直径 200 m，`islandProfile` 五段：草甸/檐/壁/锥/尖）+ 两座远景浮岛 + 云鲸剪影 | `Mesh.cpp::buildFloatingIslandMesh`，顶点色分区、alpha=1 不受风场 |
| ② 解谜/收集 | `StarCrystal_1/2/3`：紫晶发光 + toon；走进去就拿（`auto`） | `InteractableComponent` 规则 `interact: idle→taken`，动作 `setFlag` + `emit` + `tween(scale)` |
| ③ 解锁滑翔 | 规则级 `call: crystalTaken` → `.vks` 钩子数三个旗标 → `setFlag("sky.glider.unlocked",1)` | 具名钩子**不随帧相位跑**，只由交互规则按名调；旗标进存档 |
| ④ 抵达更高岛 | GameStart 上 `flightEnabled=true` + `flightUnlockFlag=sky.glider.unlocked` | 解锁前走地面胶囊；解锁后下一帧切 `FlightModel` |

美术服务于节奏：星语树、风车、小木屋、栈桥都是**地标**（给飞行定向），
不是堆装饰。所有材质 `shadingModel=toon` + `rampSteps`，暖金定向光对撞
冷紫阴影，星晶用**蓝通道主导的低幅 emissive**作亮点（不是无脑超 1，
超 1 会把紫色冲成粉白）—— 三要素逐项对齐 Style Bible。

### 操作

- 开局**不能飞**（旗标 0）。走路收集三颗紫晶。
- 三颗齐了打 `EDITOR-FLAG set name=sky.glider.unlocked value=1.0000`，
  下一帧进入飞行。
- 飞行：`W` 油门 / `A/D` 转向 / `C` 压头俯冲换速 / 右键冲刺 /
  鼠标看四周。俯冲会加速，不俯冲则按滑翔缓缓掉高。

---

## 3 · 本轮发现并修掉的引擎缺陷

### 3.1 编辑器 Play 根本没有飞行路径（真空白）

运行时飞行写在 `PlayerController::updateFlight`，但编辑器 Play 从来没有
`PlayerController`（那是 runtime 的概念），它自己手写一套地面移动。
结果会是**编辑器里永远飞不起来**——而且是静默的：没有报错、没有日志，
只是按 W 一直贴地走。

修法：在 `EditorApp::runPlayers` 加飞行分支，用逐实体状态
`m_playerFlight`（与 `m_playerLoco` 同理：运行态、不进存档），物理仍走
`flight::stepFlight` / `integratePosition` 同一份纯函数。地面路径逐位不变。
编辑器侧 GameStart → Player 的飞行配置复制也补齐了（此前只复制到运行时）。

### 3.2 解锁瞬间零油门俯冲飞走（数值自检抓不到）

端到端 D 组第一次跑出来：

```
EDIT-FLIGHT begin ... pitch=-0.35 thr=0.00
EDIT-FLIGHT tick  ... vel=(18.9,0,-7.0)   # 越飞越快，x 一路到 689
```

根因：第三人称相机出生默认低头 `-0.35 rad`（约 20°），编辑器/运行时都
把它直接当机头仰角；重力经 weathervane 全部转成沿机头速度，于是不给
油门也一路加速到速度上限，玩家还没按键人已经飞出浮岛。

这类 bug 在 `FLIGHT-TOTAL pass=12 fail=0` 里是绿的——单元测试喂的是
合法的小俯仰角，不会喂相机的默认俯视角。**只有端到端能露馅。**

修法：共享入口钳制 `flight::glideEntryPitch(viewPitch)` → `[-0.08,+0.25]`，
两个宿主都用它；自检加 `glide-entry-clamped` / `glide-entry-keeps-climb`。
修后同一场景：

```
EDIT-FLIGHT begin ... pitch=-0.08 thr=0.00
EDIT-FLIGHT tick  ... vel=(...,-0.38)     # 稳定浅滑翔
```

### 3.3 画面过曝 / 发白：四个互相独立的成因

第一版截图里岛体是米白、星晶是粉白点、toon 色带几乎看不见。逐项 A/B
（`docs/skyset_concept/ab_baseline.png` → `ab_v1` → `ab_v6` → `ab_v7_crystal`）
拆出四个原因，不是单一"曝光太高"：

1. **方向光 3.4 + 环境 1.0**：toon 直接光是 `albedo × radiance`，3.4 会把
   草甸和岩壁一起推过 ACES 白点。降到 `intensity=1.1`、`ambientScale=0.55`、
   `environment.exposure=0.75`、`sunIntensity=0.9`。
2. **星晶 emissive `(1.55,1.20,2.40)`**：三项都过 1，加暖光后变粉白。
   改成 `(0.03,0.01,0.22)` + 深紫 baseColor；近景采样从 `(238,233,238)`
   变成 `(122,68,208)`，紫晶卖点才回来。
3. **云 whale 放得太近**：`(180,-140,74)` + `scale=(3.6,1.1,1)` 的英雄机位
   几乎贴脸，半个视口被白色椭球糊住。挪到 `(380,-320,130)` 并缩到
   `(2.0,0.9,0.9)` 后才看得到天青蓝→暖金的天空渐变。
4. **编辑器自带地板盖住岛顶**：`resetToEmptyScene` 的 120×120 地板正好
   糊在 z=0 草甸上，网格还把草染成灰格。现在 `EditorContext::onSceneReplaced`
   扫到 authored island 就自动隐藏 `Ground` 并收起参考栅格
   （`EDITOR-ISLAND ground-hidden=1 grid=0`），作者看到的才是真场景。

顺手把浮岛顶点色调成苔绿 / 冷紫灰（`Mesh.cpp`）。toon 分支的 albedo 与
PBR 共用同一段（见 §5 更正），顶点色实际生效；场景侧
`M_IslandToon.baseColor=(0.55,0.95,0.68)` 是把草甸**风格**锁成苔绿的判据
（A20），不是在补引擎缺口。

最终截图：`docs/skyset_concept/skyset_slice_final.png`。

---

## 4 · 验收

`python tools/verify_skyset_vertical_slice.py` → **43 通过 / 0 失败**：

- **A 静态契约**：浮岛原语、三颗星晶 auto + call 钩子、互不相同的进度旗标、
  GameStart 飞行配置、脚本三旗标计数、材质名无撞、14 个 toon 材质、
  紫晶发光改为"蓝通道主导"判据、光强不上 1.5、鲸鱼让出英雄机位、
  英雄相机角度、岛屿苔绿基色（A16~A20）。
- **B 引擎自检**：`ASSET-TOTAL pass=46 fail=0`（含 `ISLAND-TOTAL fail=0`）、
  `PLAYER-TOTAL pass=18 fail=0`、`FLIGHT-TOTAL pass=12 fail=0`。
- **C 编辑器读真场景**：3 个 `SCENE-INTERACT ok=1`、无 `reader-ignores`、
  无未知 builtin shape、无材质改名、3 份脚本编译通过，
  且 `EDITOR-ISLAND ground-hidden=1 grid=0`（C7）。
- **D 端到端**：探针场景把三颗星晶挪到出生点（避免手工导航），
  `winFired=4`、`EDITOR-FLAG … sky.glider.unlocked writer=script:…`、
  飞行门打开、机头 -0.08、速度不再失控。

静态闸门：`check_regression_map.py PASS`（`EditorContext.cpp` 已登记为本用例
owner）；`check_feature_surface.py` 仍为既有 17 条裸 env 欠账，**本轮无新增**。

---

## 5 · 已知限制与下一步

- **玩法**：只有起始浮岛；云海航道 / 矿洞岛 / 神殿遗址未做。
  滑翔艇升级数值、云鲸/星蝶/苔石龟 AI 未做。
- **美术**：用内建图元搭地标，没有 Key Visual 级别的精细资产；
  描边与 god rays / Bloom 走全局后处理开关，不是场景内逐物体配置。
- ~~toon 分支"不尊重"顶点色~~ **更正（同日复核）**：`pbr.frag` 的 albedo
  是公共段（`albedoSample * baseColorFactor * vColor.rgb`），toon 共用，
  **顶点色一直在生效**（1797 行眼睛段的注释也写明"已含顶点色"）。
  之前观感"被冲淡"是光强/曝光把对比压平，属数值问题，已在 3.3 收口；
  场景侧 `M_IslandToon.baseColor` 锁苔绿的 A20 判据保留（它守的是风格，
  不是补引擎）。Mesh 侧的苔绿/冷紫灰顶点色继续作为 PBR 分支的分区。
- **物理**：~~`groundPlane=true` 走到岛缘外仍站在隐形地面~~ **已修（见 §7）**：
  两份 skyset 场景 `groundPlane=false`，地面 = 岛面圆盘；岛缘外直接掉落。
- **存档**：旗标与交互状态可存；飞行中的速度/机头不存（Stop 即丢，刻意的）。
- 下一步（更新）：矿洞岛 / 神殿遗址场景；岛体侧壁碰撞（现在从岛底/侧向
  飞过会穿模，圆盘只挡顶面）；岛缘坠落的重生机制（可用 auto 交互体 +
  脚本 `setPos` 拼，纯内容活）；滑翔艇升级数值、云鲸/星蝶/苔石龟 AI。

---

## 6 · 续：云海航道（核心循环第 4 环，同日完成）

把纵切片的"解锁滑翔"继续推进到"抵达更高岛屿"：

- **场景** `assets/scenes/skyset_cloudlane.json`（13 实体）：出发浮岛 →
  4 块逐级升高的漂浮石板（z=6/13/21/30）→ 更高的天空神殿前哨岛
  （z=46、比出发岛高 46 m、X 方向 +470 m）。紫色引导星晶 4 颗 + 云鲸，
  对齐 Style Bible 三要素；玩家出生即飞行（`unlockFlag` 为空）。
- **到达链路** `assets/scripts/skyset_cloudlane.vks`：目标岛上方的着陆信标
  是 auto 交互体（sphere r=22），规则 `call cloudLaneArrived`，脚本写旗标
  `sky.cloudlane.reached`（交互规则另写进度旗标 `sky.cloudlane.landed`）。
- **不造新引擎层的依据（实测）**：决定性探针把玩家出生即抬到空中、
  着陆区球心与之重合 → `EDIT-FLIGHT begin` 与 `EDITOR-IA actors=1
  winFired=1` 同帧出现。飞行玩家在两宿主都保留
  `CharacterControllerComponent`、每帧写回 Transform，交互在其后 tick，
  故现有交互体已能判定"飞抵"。**没有新增飞行到达判定模块**——避免冗余抽象。
- **验收** `tools/verify_skyset_cloudlane.py`：A 静态契约（20 项）/ B 引擎自检 /
  C 编辑器读端 / D 端到端（飞行中触发 → 旗标 writer=script）→ **41 通过 / 0 失败**。
  已登记 `run_regression.py` 的 DEFAULT 与 TRIGGERS；
  `check_regression_map.py PASS`；`check_feature_surface.py` 仍是既有 17 条裸 env
  欠账，本轮无新增。
- 全景截图：`docs/skyset_concept/cloudlane_hero.png`（最大化编辑器、关自动曝光）。

---

## 7 · 续：岛面圆盘地面（核心循环的地基修正，同日完成）

实际驾驶滑翔艇后确认的最大引擎缺陷：**无限地面平面打穿浮岛世界观**——
`groundPlane=true` 时走出岛缘仍站在 z=0 的隐形地面上；多高度岛（云海航道
的目标岛 z=46）根本没法"降落"。

### 7.1 方案：解析圆盘，不是刚体

`engine/physics/IslandGround.{h,cpp}`：`MeshPrimitive::Island` 实体 →
`IslandDisc{center, topZ, radius}`（世界矩阵平移 + 图元 radius × XY 缩放，
`VisibilityComponent.visible=false` 的岛不支撑）。查询 `islandTopZAt`
足迹外扩、多岛取最高、平方比较不开 sqrt。刻意**不**做成刚体：岛缘薄圆柱
的顶/侧法线竞争会抖，岛底要能飞过，十几座岛不值得进 broadphase。

接线（两宿主共用，无漂移面）：

- `buildSceneWorld` 收集圆盘 → `PhysicsWorld::setIslandDiscs`（拷贝持有，
  防地形那次 SceneBinding 析构悬垂指针的老坑）→ 日志 `PHYS-ISLAND discs=N`。
- `stepCharacter` ⑥ 贴地：圆盘作为**第三个地面候选**进同一 `tryGround`
  竞争（nz=1 恒可站；dist<0 不支撑也不传送）。无圆盘时逐位不变
  （A~F 组自检未动、全绿）。
- `EditorApp::editorGroundHeight`：地形与圆盘取高者；**场景有岛但该点
  不在任何岛上 → 返回 -3e38 = 没有地面**——落地钳制/贴地/相机下限全部
  自然失效。"无地形回 0"的旧契约只对没有岛的场景保留。

### 7.2 场景与判据

- 两份 skyset 场景 `physics.groundPlane` → `false`；起始岛/目标岛/远景岛
  全部由圆盘支撑。顺带清账：`ComponentSchema` 自检硬编码 48/24 → 实测
  51/27（组件被交互骨架正当新增后的 tripwire 更新），`SCHEMA-TOTAL 21/21`，
  连带的 `verify_p1_ui_arch` 红解除。
- 新验收 `tools/verify_skyset_island_ground.py` → **16 通过 / 0 失败**：
  - **A**：两场景 groundPlane=false、岛图元齐全、出生点在岛上、bin 拷贝一致。
  - **B**：`--selftest island`（10 项纯查询）、`--selftest character`
    （G 组新增 5 项：站得住/走出岛缘掉/多岛站高/无岛无地面对照组）、
    `--selftest componentschema`。
  - **C 站立探针**：出生在岛上静止 6 秒 → `winEnters=1 winFired=1
    winExits=0`（顶部体积"一直在里面"，人没掉）。
  - **D 掉落探针**：出生在岛外 (110,0,2) → 直线掉进岛下 z=-60 的
    FellZone（r=30）→ `winFired=1`。旧无限地面若回潮，两条一起红。
- 复验：`verify_skyset_vertical_slice` **43/0**（D 组收集链现在完全站在
  圆盘上）、`verify_skyset_cloudlane` **41/0**。
  `check_regression_map.py PASS`；特性面仍为既有 17 条，零新增。

### 7.3 遗留

- 岛体**侧壁/底部**仍无碰撞（圆盘只挡顶面）：从侧面/下面飞会穿模。
  正解是给岛加凸体碰撞，属下一轮。
- 岛缘坠落没有重生：正确物理就是一直掉；"云海接住你"的重生可纯内容拼
  （岛下 auto 体积 + 脚本 `setPos` 回出生点），留给矿洞岛一并做。

## 8 · 续：翼两态——滑翔解锁的可视化（同日完成）

主角背上的蜻蜓膜翼不是装饰，是**滑翔能力的具象化**（CHARACTER.md §3）：
未解锁收拢灰褐垂在身侧；解锁（飞行中）展开琥珀。旗标置位那一帧，玩家一眼
看出"翼醒了"——核心循环第 3 环从此有可见的状态变化。

### 8.1 实现要点

- **GLB 三命名 mesh**（`tools/gen_skyset_character.py` 重构）：glTF 的
  primitive 没有名字，装配后每个 primitive 一个实体、实体名继承 **mesh 名**
  （`MeshLoader: subName = 模型键/<mesh>_<prim>`），所以把翼拆成
  `wing_locked`（8 prim）/ `wing_glide`（8 prim）两个命名 mesh、身体不再含翼
  （30 prim），是引擎按名分组的唯一稳挂点。展开翼尖 glTF y ≤ 1.40 <
  身高 1.60，装配包围盒/胶囊逐位不变。独立的 `skyset_boy_glide.glb` 废弃删除。
- **`character::updateWingVariants`（两宿主一份实现）**：按实体名分组翻
  `VisibilityComponent`，幂等（不写不变值）、归属隔离
  （`findInAncestors<PlayerComponent>`，同款 GLB 拖当道具不被误切）、
  **owner-no-see 让位**（第一人称藏身体时翼跟着藏，不跟视角装具抢）。
  状态就存在 visible 位里——不加组件、不动 SCHEMA。
- **四个调用点的顺序纪律**：视角装具 `applyBodyVisibility` 会把玩家子网格
  **整批重置**可见性（不分翼变体），翼摆态必须排在它**之后**——编辑器
  bind / 运行时 attach 都在 rig pass 之后；逐帧切换排在 `m_player->update`
  之后（解锁当帧展开）。第一轮实现排在前面，被 rig pass 覆盖回双锚点，
  实测纠正。
- **语义诚实**：当前解锁 = FlightModel 整帧接管（无落地暂停），在线两态
  就是 未解锁收拢 / 解锁展开。"落地自动收拢"的中间态等飞行模型支持后
  在同一 helper 里长出来，资产无需再改。

### 8.2 验收

- 自检：`Game.exe --selftest wings` **18/18**（默认态/幂等/两态切换/归属
  隔离/无翼玩家零影响/castShadow 跟随/owner-no-see 让位）。
- 端到端：`verify_skyset_wings.py` **33/33**——A 静态契约（GLB 结构/出厂
  配置/调用点计数/陈旧资产清查）、B 自检、C 编辑器起始岛**出生收拢 8/0 →
  三颗星晶解锁 → 展开 0/8**（锚点带可见性计数，恰一锚一态）、D 云海航道
  编辑器出生即展开 + Game.exe 未点视口 = 未起飞（P5 语义，锚点恰一条）。
- 回归：island_ground 16/0、vertical_slice 43/0、cloudlane 41/0、
  char_locomotion 23/0；`check_regression_map.py` 已登记 TRIGGERS。
