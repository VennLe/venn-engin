#pragma once
// ============================================================
// scene/SpawnModel —— 脚本 `spawn(path, pos)` 的引擎侧实现
//
// P0-5（2026-12-14）：这段逻辑原来住在 `runtime/RuntimeApp.cpp`。
// 编辑器 Play 也要能刷东西（否则"在编辑器里做游戏"这条回路缺一块），
// 而抄一份必然漂移 —— 两边各改一次之后，"编辑器里刷出来是对的、出包后
// 材质变灰"这类问题没有任何日志可查。
//
// `logTag` 只影响日志前缀：运行时 "RUNTIME"（既有 `RUNTIME-SPAWN` 锚点
// 逐字不变），编辑器 "EDITOR"。
//
// ⚠ 刷出来的实体**不进物理世界**（场景物理在启动 / 换场景时构建一次）。
//   要它参与碰撞请在场景里预放 —— 这条限制写在实现旁边。
// ============================================================

#include "ecs/Entity.h"

#include <glm/glm.hpp>

#include <string>

namespace assets {
class AssetManager;
}

namespace scene {

class Scene;

// 刷一个模型实体，返回**根实体**（无效句柄 = 失败）。
ecs::Entity spawnModelEntity(Scene& scene, assets::AssetManager& assets,
                             const std::string& relPath, glm::vec3 pos,
                             const char* logTag);

} // namespace scene
