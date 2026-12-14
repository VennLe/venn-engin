# __PROJECT_NAME__

由 **Venn 启动器** 从 `first_person`（First person）模板创建的工程 —— 相机在眼睛位置，鼠标直接转视角

## 怎么玩

在启动器里打开这个工程（或直接打开 `venn.project.json`），按 Play：

1. `WASD` 移动，`Shift` 疾跑，`Space` 跳跃（这是默认绑定）
2. 出生点在**封闭小屋门内侧**，面朝大理石圆桌与屋顶自然灯；引擎按
   `GameStart` 生成第一人称玩家，Console 打印 `GAME-READY` / `GAME-MODE`
3. 这一版**没有**摆玩法道具 —— 起始场景是一间封闭小屋。想加东西直接
   拖进视口；`scripts/pickup.vks` / `scripts/portal.vks` 是现成可抄的示例
   （收集物 / 终点），挂到新实体上就会跑
4. `V` 键切到第三人称再切回来（`ToggleView`，手柄是 Y），镜头是一段
   **过渡**不是硬切 —— 见下面「视角与眼位」

## 起始场景：封闭小屋

新建工程的 `venn.project.json` 与 `assets/game.json` 都指向
`scenes/tutorial_house/first_person_start.json` —— 一打开就是那间封闭小屋：
门在身后、桌子在正前方、屋顶灯在头顶。八种材质（大理石 / 木地板 / 木椅 /
白灰泥 / 水泥 / 黄褐木门 / 金属把手 / 灯罩）连同贴图一起拷进工程，
可以直接在材质编辑器里打开改参数，不依赖引擎安装目录。`GameStart` 的
`fovFirst` 在这份场景里显式写成了 **55**（与案例截图同一视角），下面说的
"默认 80"是其它场景不写这个字段时的引擎默认值。

想回到原来的小镇起点：在编辑器里打开 `assets/scenes/main.json` 即可，那份
场景仍然随第一人称模板一起发布。

## 视角与眼位（对标 UE5 的 FirstPerson 模板）

这一版的第一人称不是"相机贴脸"，四条口径都对着 UE 的源码走：

| UE 里的东西 | 这里对应 |
|---|---|
| `ACharacter::GetActorEyesViewPoint` 用 `GetMesh()->GetSocketLocation("head")` | 眼位 = 骨架 **head 骨**在世界里的位置，不是"脚 + 一个常数" |
| socket 的**相对变换**（美术在骨架资产里摆的那 4~5 cm） | Inspector ▸ `GameStart` ▸ **Eye offset**（米，玩家局部轴） |
| `bUsePawnControlRotation` | 相机朝向**永远来自输入**，只借骨骼的位置。头骨怎么转都不甩镜头 |
| `bOwnerNoSee` + `bCastHiddenShadow` | 第一人称看不见自己的身体，**但影子还在** —— 低头能看见自己的影子 |
| `SetViewTargetWithBlend(..., BlendTime)` | 换视角是一段平滑过渡（`View blend`，0 = 硬切） |

五个参数都在场景里 `GameStart` 的 Inspector 段：

- **Eye bone** —— 眼位骨名（默认 `head`；匹配不分大小写、允许 `mixamorig:` 前缀，会跳过 `Head_end`/`*_tip` 这类末端辅助骨）
- **Eye offset** —— 相对头骨的偏移。头骨在**颅底**，眼睛还在它上方几厘米，这段差要作者给（UE 里就是 socket）
- **First person FOV** —— 默认 80（UE 模板用 90；80 边缘拉伸小一点）
- **Hide own body in first person** —— 就是 `bOwnerNoSee`
- **View blend** —— 换视角过渡时长，默认 0.22 s

⚠ 这些都是**出生配置**：改完要重新 Play 才生效。第一人称的镜头**每帧**
跟着头骨走，但过了一道阻尼（`0.045 s`）—— 呼吸和迈步带来的那点抖动
不会 1:1 放大到全屏，否则看久了会晕。

## 身体为什么不跟着移动转（`bUseControllerRotationYaw`）

UE 的两个角色模板在这一点上**互斥**，别把第三人称的手感搬过来：

| | 第三人称（`third_person`） | 第一人称（本模板） |
|---|---|---|
| 角色 yaw | 跟**移动方向**转（`bOrientRotationToMovement`） | 跟**控制器**转（`bUseControllerRotationYaw`） |
| 按 `A` 侧步时 | 人会转过去朝左走 | 人不转，横着走 |
| 引擎里的开关 | `orientToMovement = true` | `orientToMovement = false` |

这个不只是手感偏好，是**几何后果**：第一人称的眼位挂在 `head` 骨上，头骨
不在身体中线上（侧偏约 9 cm）。要是身体跟着移动方向转，侧步时头骨会绕中线
横移那 9 cm，配 80° 视场就是整个画面平移一下 —— 那才是"第一人称发晃"的
真实来源，跟镜头阻尼没关系。

切到第三人称时引擎会自动把 `orientToMovement` 打开，切回来再关掉，
这个覆盖写在做视角切换的那一处（`ViewMode`）。想自己改就改
`assets/game.json` 的 `player.orientToMovement`。

## 动画怎么动

**这个模板默认没有角色模型** —— 第一人称看不见自己，出厂就是胶囊占位体
（`assets/game.json` 里没有 `player` 块，`assets/models/` 下也没有角色资产）。
身体虽然看不见，但**影子还在**，所以一旦你给它挂上模型就会露馅。

想让影子有个人形，`Edit ▸ Project Settings...` → **Player** 段 →
`Pick...` 挑一个模型（`.vmesh` / `.glb` / `.gltf` / `.fbx` 都行）。
挂上之后就与第三人称共用同一套四态 + 空中三态，四条口径完全一致：

- **地面 `Idle ↔ Walk ↔ Run` 是混合的**（等价 `UBlendSpace1D` / `BS_Locomotion`），
  按速度在相邻两段间线性加权。硬切是两个完整姿势整身平均，两条腿各走各的
  相位，看起来像腿打结；混合是"3/4 步 + 1/4 步"，还是连续步态。
  分界点是 `blendWalkAt`（默认 1.2 m/s）与 `blendRunAt`（默认 5.0 m/s），
  按**移动速度**放，不是按动画自然步速放。
- **空中分 `Jump` / `Fall` / `Land` 三段，都不循环**。判据只看竖直速度的
  **方向**：离地且 `vz > 0` = `Jump`，离地且 `vz ≤ 0` = `Fall`，
  落地后 `landRecoverSec` 内 = `Land`。
- **身体不跟着移动方向转**（上一节的 `bUseControllerRotationYaw`）。
  这一条挂了模型之后才是"看得见"的：侧步时身体的朝向不变。
- 想退回老的三态硬切做对照：`player.blendSpace` 改成 `false`。

⚠ 挂模型之后如果走路变成滑行，先看片段名对不对得上：`player` 块的
`idleClip` / `walkClip` / `runClip` / `jumpClip`（+ 空中的 `fallClip` /
`landClip`）要写**新模型里真实的 clip 名**。对不上时运行期打
`GAME-ANIM-MISSING`，角色停在上一段动画上。


## 目录结构

| 路径 | 作用 |
|---|---|
| `venn.project.json` | 工程身份（名字 / 类型 / 起始场景 / 代码模式），启动器写，别手改 |
| `assets/scenes/tutorial_house/first_person_start.json` | **初始场景**：封闭小屋（木地板 / 白内墙 / 水泥外墙 / 大理石圆桌 / 两张木长椅 / 带把手木门 / 屋顶自然灯）+ 门内侧 `GameStart` |
| `assets/data/tutorial_house/materials/` | 小屋自带的 8 个 `.vmat`（编辑器材质编辑器可直接打开） |
| `assets/textures/materials/tutorial_house/` | 小屋自带的 8 张程序化贴图 |
| `assets/scenes/main.json` | **备用场景**：二次元小镇（街道 / 12 栋房子 / 树 / 灌木）+ `GameStart` 出生点 |
| `assets/scenes/terrain.json` | 地形样例：一块 257×257 的土黄地形 + 出生点，想看"地形怎么用"就打开它 |
| `assets/scripts/main.vks` | **游戏逻辑主脚本**（挂在 `GameStart` 上，管流程与世界状态） |
| `assets/scripts/pickup.vks` | 收集物逻辑（挂到任意实体上即生效，可多份实例各自持状态） |
| `assets/scripts/portal.vks` | 终点逻辑（收齐后点亮自己，演示两个脚本靠世界黑板通信） |
| `assets/game.json` | 运行时出厂配置（窗口尺寸、限帧、音频、**玩家外观**） |
| `config/render.json` | 画质开关（创建向导写入；删成 `{}` = 全部默认） |

## 游戏逻辑写在哪

**写在 `.vks` 脚本里，不写 C++。** 引擎的 C++ 提供能力（渲染 / 物理 /
角色控制器 / 输入采集），脚本提供玩法。好处是：改完保存就生效，不用编译。

改 `assets/scripts/main.vks` → 保存 → 编辑器 Play 态**自动热重载**
（Console 出现 `VKS-RELOAD`）。手感参数都集中在文件开头：

    let TOTAL = 5              # 光球总数（= 场景里 Pickup_* 的个数）
    let TIME_LIMIT = 120.0     # 限时（秒），写 0 = 不限时

脚本语言的完整说明见 `assets/scripts/main.vks` 开头的「VKS 速查」，
以及引擎的 `docs/script_roadmap.md`。

## 常见的下一步

- **加一个可拾取物**：随便放一个实体（Cube/球都行），把 Inspector ▸ Script
  指向 `scripts/pickup.vks`；再把 `main.vks` 的 `TOTAL` 改成你要的总数。
- **搬房子 / 加一栋**：`assets/scenes/main.json` 里的房子是**内联图元**
  （`kind: builtin` 的 cube / plane + 内联材质），在视口里复制一栋再摆位置
  就行，不依赖任何外部模型文件。
- **加自己的逻辑**：新建 `assets/scripts/my_game.vks`，在实体的
  Inspector ▸ Script 里指向它。一个实体一份实例，变量互不干扰。
- **读输入**：`pressed("Jump")` / `held("Sprint")` / `axis("MoveForward")`，
  参数是 Preferences ▸ Bindings 里的**动作名**，不是键码。
- **存分数**：`setWorldAttr("score", 10)` 写世界黑板（进存档）；
  `setAttr(self(), "hp", 5)` 写逐实体变量（不进存档）。

## 三个别做的事

1. **不要在脚本里 `setPos(player())`**：移动归角色控制器 / 物理管，
   脚本改位置会被下一步物理拉回去（表现为"走两步被拽回原地"，无报错）。
2. **不要用 `on collide` 做靠近判定**：编辑器的 Play 态没有接触事件，
   同一份脚本在编辑器里会一动不动。用 `dist()`。
3. **不要手改 `venn.project.json` 的 `code` 段**，除非你确认
   `assets/scripts` 是不是指向外部目录的联接。
