// ============================================================
// scene/SpawnModel.cpp —— 脚本 `spawn` 的引擎侧实现（P0-5）
//
// 逐字搬自 `runtime/RuntimeApp.cpp` 的 `spawnModelEntity`（C6 第二批），
// 只把日志前缀换成 `logTag`。运行时传 "RUNTIME"，所以既有的
// `RUNTIME-SPAWN` / `RUNTIME-SPAWN-FAIL` 锚点与 `tools/verify_world_api.py`
// 的判据**逐字不变**。
// ============================================================

#include "scene/SpawnModel.h"

#include "assets/AssetManager.h"
#include "assets/AssetPath.h"
#include "assets/Model.h"
#include "core/Logger.h"
#include "ecs/Components.h"
#include "scene/ModelInstance.h"
#include "scene/Scene.h"

#include <exception>

namespace scene {

ecs::Entity spawnModelEntity(Scene& scene, assets::AssetManager& assets,
                             const std::string& relPath, glm::vec3 pos,
                             const char* logTag) {
    const char* tag = (logTag && logTag[0]) ? logTag : "HOST";
    if (relPath.empty()) {
        VK_LOG_WARN("%s-SPAWN-FAIL reason=empty-path", tag);
        return ecs::Entity{};
    }
    const std::string resolved = assets::resolveAssetPath(relPath);
    try {
        // ---- .obj：单网格（与编辑器拖放同一条分派）----
        if (assets::isObjPath(relPath)) {
            assets::Mesh* mesh = assets.loadModel(resolved, relPath);
            if (!mesh || !mesh->valid()) {
                VK_LOG_WARN("%s-SPAWN-FAIL path=%s reason=mesh-load", tag,
                            relPath.c_str());
                return ecs::Entity{};
            }
            const ecs::Entity e = scene.createObject(relPath);
            ecs::World& w = scene.world();
            if (auto* t = w.get<ecs::TransformComponent>(e)) t->position = pos;
            ecs::MeshComponent mc;
            mc.mesh = mesh;   // params 留 None：几何由文件决定
            w.add<ecs::MeshComponent>(e, mc);
            // ⚠ OBJ 不带材质（格式里就没有）。不给的话渲染层拿到的是空
            //   MaterialComponent —— 那等于**看不见**。这里给一块中性灰，
            //   与编辑器 `paletteMaterial(..., "editor_obj_default")` 同一个
            //   意思（同一个资产名，两边颜色不会漂）。
            uint8_t c[4] = {190, 190, 195, 255};
            assets::Material* mat = assets.makeMaterial(
                "editor_obj_default", assets.solid("editor_obj_default_tex", c),
                glm::vec4(1.0f), 0.6f, 0.0f);
            w.add<ecs::MaterialComponent>(e, ecs::MaterialComponent{mat, {}});
            VK_LOG_INFO("%s-SPAWN entity=%u path=%s pos=(%.2f,%.2f,%.2f) skinned=0",
                        tag, e.id, relPath.c_str(), static_cast<double>(pos.x),
                        static_cast<double>(pos.y), static_cast<double>(pos.z));
            return e;
        }

        // ---- 其余按 FBX / glTF 分派（两者都产出 Model + SubMesh）----
        assets::Model* model = assets::isFbxPath(relPath)
                                   ? assets.loadFBX(resolved, relPath)
                                   : assets.loadGLTF(resolved, relPath);
        if (!model || !model->valid()) {
            VK_LOG_WARN("%s-SPAWN-FAIL path=%s reason=model-load", tag,
                        relPath.c_str());
            return ecs::Entity{};
        }
        ModelInstanceOptions opt;
        opt.subNameSuffix = "_spawn";
        opt.position = pos;
        // 实体名取文件名主干（`models/slime.vmesh` → `slime`），而不是整条
        // 路径：Hierarchy / 日志里出现 `models/slime.vmesh` 这种名字没法看。
        // ⚠ 不做**唯一化**（编辑器那边有 `uniqueRootName`）：刷十只史莱姆
        //   就该叫十次 `slime`，玩家在场景里本来就是这么理解的。
        {
            std::string stem = relPath;
            const size_t slash = stem.find_last_of("/\\");
            if (slash != std::string::npos) stem = stem.substr(slash + 1);
            const size_t dot = stem.find_last_of('.');
            if (dot != std::string::npos) stem = stem.substr(0, dot);
            opt.rootName = stem.empty() ? std::string("Spawned") : stem;
        }
        opt.autoPlay = true;
        opt.sourcePath = relPath;    // 打开 MODEL-INSTANCE 锚点
        // ⚠ `dropToGround` **关着**：spawn 的位置是**调用方给的世界坐标**，
        //   不是"请把脚放地上"。刷一个悬空的宝箱是正常需求，自动落地会
        //   让"我在天上刷了一只鸟"变成"地上多了一只鸟"。
        const ModelInstanceResult inst = instantiateModel(scene, model, opt);
        if (!inst.root.valid()) {
            VK_LOG_WARN("%s-SPAWN-FAIL path=%s reason=instantiate", tag,
                        relPath.c_str());
            return ecs::Entity{};
        }
        VK_LOG_INFO("%s-SPAWN entity=%u path=%s pos=(%.2f,%.2f,%.2f) "
                    "skinned=%d joints=%d meshes=%zu",
                    tag, inst.root.id, relPath.c_str(), static_cast<double>(pos.x),
                    static_cast<double>(pos.y), static_cast<double>(pos.z),
                    inst.skinned ? 1 : 0, inst.joints, inst.entities.size());
        return inst.root;
    } catch (const std::exception& ex) {
        // 加载器会抛（坏文件 / 不支持的版本）。这一层必须兜住：脚本的
        // 一条 `spawn()` 不该把整局游戏带走。
        VK_LOG_WARN("%s-SPAWN-FAIL path=%s reason=exception what=%s", tag,
                    relPath.c_str(), ex.what());
        return ecs::Entity{};
    }
}

} // namespace scene
