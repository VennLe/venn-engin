# __PROJECT_NAME__（等距俯视模板）

相机从斜上方俯视一块 8×8 棋盘，**没有玩家角色** —— 这是回合制策略 / 战棋的起点。

这个工程**不带初始场景**：打开是一张空白文档。先建场景，摆好 `Ally` /
`Enemy` 与一块棋盘地面，存到 `assets/scenes/`，再到 Project Settings 设为
起始场景。

## 先看三个地方

1. `assets/scripts/main.vks`：按一次 **Interact** 推进一回合
   （`tickRound()` 结算持续伤害与状态到期）。挂到你自己建的实体上才会跑。
2. `assets/data/cards.csv`：卡牌与状态定义；改数值不用重编译引擎。
3. 实体 `Ally` / `Enemy`：带 `gameplay` 组件（hp / attack / armor），是
   "行动单位"的最小形态。场景 `camera.pitch` 越大越接近正上方俯视
   （1.05 rad ≈ 60°），`distance` 是相机到目标的距离。

## 加一个单位

复制 `Ally` 实体，改 `name` 与 `transform.position`。想给它一副牌，
就加 `cards` 组件（Debug ▸ Cards 面板可以挂牌组、造牌、走一遍流程）。

## 为什么没有玩家控制器

回合制不需要"用鼠标转视角"，所以模板也不生成玩家出生点；相机停在你自己
建的那一页场景的 `camera` 参数上。
