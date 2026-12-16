#pragma once
// ============================================================
// character/WingVariants —— 主角膜翼两态（星蚀浮岛，CHARACTER.md §3/§5 阶段③）
//
// 约定（内容侧）：默认角色 GLB 里翼**不是**身体 mesh 的一部分，而是两个
// 独立命名的 mesh（tools/gen_skyset_character.py）：
//   wing_locked —— 收拢·灰褐膜（未解锁滑翔；开局可见）
//   wing_glide  —— 展开·琥珀膜（滑翔/飞行中）
// 装配后每个 primitive 一个子网格实体，实体名继承 mesh 名
// （MeshLoader.cpp:949-960：subName = 模型键/<mesh 名>_<prim 序号>），
// 所以按实体名里的 "/wing_locked" / "/wing_glide" 就能分组 —— glTF 的
// primitive 本身没有名字，"命名 mesh"是唯一稳的挂点。
//
// 语义（引擎侧现实）：GameStart 配了 flightUnlockFlag 时，解锁 =
// FlightModel **整帧接管**（EditorApp::runPlayers / PlayerController::update
// 的飞行分支），所以当前只有两态 —— 未解锁收拢灰褐 / 解锁（飞行中）展开
// 琥珀。CHARACTER.md §3 写的"落地自动收拢"是中间态（收拢琥珀），等飞行
// 模型支持"落地暂停"后在这里自然长出来，内容侧的 GLB 无需再改。
//
// 为什么是逐帧幂等开关而不是组件存状态：翼实体是装配的临时产物，没有
// 跨帧身份；当前态就存在 VisibilityComponent.visible 里（读出来即知）。
// 不加新组件、不动 SCHEMA，编辑器 Play 与 Game.exe 共用这一份实现 ——
// 与 flight::stepFlight（共享步进）/ IslandGround（共享收集）同一条纪律：
// 两宿主唯一会漂移的方式就是各抄一份。
// ============================================================

#include "ecs/Entity.h"

namespace scene {
class Scene;
}

namespace character {

// 把玩家的翼子网格切到 flying 对应的形态。幂等（可见性没变就不写组件）：
//   flying=false → wing_locked 可见、wing_glide 隐藏
//   flying=true  → 反之
// 玩家名下找不到任何翼实体 → 什么也不做（anime_girl 等既有角色、四类
// 既有游戏逐位零影响）。
//
// 可见性有**实际变化**时返回 true —— 调用方（两个宿主的逐帧路径）借此
// 决定要不要做额外动作；锚点日志 CHAR-WINGS 由这里打（只在变化帧打，
// 逐帧调用不刷屏）。
bool updateWingVariants(scene::Scene& scene, ecs::Entity player, bool flying);

// ------------------------------------------------------------ 自检
// 无窗口：纯 ECS 手工建玩家/翼实体，断言分组 / 幂等 / 两态切换 /
// 归属隔离（第二个玩家、无主道具）/ 无翼玩家零影响。
// 由 `Game.exe --selftest wings` 调用。
int runWingVariantsSelfTest();

} // namespace character
