#pragma once
// ============================================================
// scene/SceneSerializer —— 场景 <-> JSON
//
// 只序列化"场景内容"（ECS 实体 / 层级 / 相机 / 方向光），
// **不**序列化 GPU 资源本身：
//   * 网格 / 材质只写"来源描述"（MeshSource / MaterialSource /
//     TextureSource）
//   * 加载时由 AssetManager 按描述重建：
//       程序化形状 → 现场生成
//       文件模型   → 按路径重新加载
//       glTF       → 重新解析整个模型（网格+材质+贴图一起回来）
//
// 好处：JSON 是人可读、可手改、可进版本库的；
//       二进制资源（.glb/.png）仍留在 assets 目录里，不必内嵌 base64。
// ============================================================

#include "ecs/Entity.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace assets {
class AssetManager;
// ⚠ 必须是 `struct` —— 与 assets/Material.h 的定义一致。
//   写成 class 时 MSVC 会警告 C4099，而名字修饰会变成 `AEBV`（class）
//   而不是 `AEBU`（struct）：增量构建看着没事（每个 TU 只见到一种），
//   全量重编就 LNK2019。10-23 已经在这条上栽过一次，C4099 是唯一前兆。
struct Material;
}
namespace scene {
class Scene;
}

namespace scene {

// 序列化结果（同时充当错误上报通道，避免异常打断主循环）
struct SceneIoResult {
    bool ok = false;
    std::string error;
    int entities = 0;  // 成功处理（保存 / 恢复）的实体数
    int skipped = 0;   // 缺少来源信息等被跳过的数量
};

// 把场景写入 JSON 文件
SceneIoResult saveScene(const Scene& scene, const std::string& path);

// 从 JSON 文件恢复场景（会先清空当前世界；AssetManager 缓存保留）
SceneIoResult loadScene(Scene& scene, assets::AssetManager& assets,
                        const std::string& path);

// ============================================================
// G19 关卡流送：**叠加**加载（不清空世界）
//
// 把 `path` 里的实体并进当前世界，不动相机 / 光照 / 物理 / 天空 /
// scriptVars / 后处理体积（它们属于"这一份世界"，不属于"世界的这一部分"）。
//
// `createdOut` 收"这次加载真的建出来的实体"（**只含有效实体**，文件里解析
// 失败的槽位不会进来）。调用方拿这份列表就是卸载的依据 —— 逐个
// `scene.world().destroy(e)` 即可。
//
// ⚠ 与 `loadScene` 共用 ①②③ 三段实现，只差 `additive` 一个参数。
//   分成两份的话，以后加组件只改一处，而漏改的那处**不报错**。
// ⚠ 跨文件的 `parentGuid` 引用**不会**生效（层级只在本次 `created` 里查）。
//   要跨关卡挂父子得在加载完之后手动 `setParent`。
// ============================================================
SceneIoResult loadSceneAdditive(Scene& scene, assets::AssetManager& assets,
                                const std::string& path,
                                std::vector<ecs::Entity>* createdOut = nullptr);

// P1（异步流送）：与上面逐位等价，只是「文件已经在内存里了」。
// `pathForLog` 仍传真实路径 —— 日志 / 相对资源解析都要它，不能省。
// 由 `assets::AsyncTextLoader` 在 worker 线程预读，主线程调本函数解析，
// 于是跨关卡边界时的**磁盘 IO 不再卡主线程**（Vulkan 资源仍只在主线程建）。
SceneIoResult loadSceneAdditiveText(Scene& scene, assets::AssetManager& assets,
                                    const std::string& text,
                                    const std::string& pathForLog,
                                    std::vector<ecs::Entity>* createdOut = nullptr);

// ============================================================
// 内存态往返（编辑器用）
//
// 为什么不共用文件版：
//   EditorScene → RuntimeScene 的复制、以及"快照式撤销"，都在同一帧内
//   频繁发生，走磁盘既慢又会在工程目录里留下垃圾文件。
//
// 序列化格式与文件版**完全一致** —— 同一份 JSON，
// 既能 dump 到内存，也能落盘成场景文件，两条路可以互相验证。
// ============================================================

// 把场景序列化成 JSON 文本
//
// `includeEmpty`：**只给内存态快照 / 状态查询用**。
//   文件存盘（默认 false）刻意跳过没有 mesh 也没有其它内容的空物体 ——
//   这是场景文件既有格式，改了会让 211 个 verify 的格式基线全变。
//   但撤销快照与 `scene.dump` 必须看到它们：2026-11-12 P0 端到端冒烟
//   发现 `entity.create` 造出的空物体在 `structuralEdit` 的 before/after
//   快照里都不可见，于是「什么都没变，不进历史」直接把这条操作从撤销栈
//   里丢掉了（Agent 拿到 ok=true 却撤不掉）。
//   ⚠ 默认 false = 存盘与其它全部既有调用逐位不变；只有明确传 true 的
//     三处（EditorContext::snapshot / scene.dump / sceneStateDigest）会变。
SceneIoResult sceneToJson(const Scene& scene, std::string& outJson,
                          bool includeEmpty = false);

// 从 JSON 文本恢复场景（同样会先清空当前世界）
SceneIoResult sceneFromJson(Scene& scene, assets::AssetManager& assets,
                            const std::string& jsonText);

// ============================================================
// 单独加载一份 `.vmat`（编辑器"给选中网格体换材质"用）
//
// relPath 是**相对资产根**的路径（`assets::makeAssetRelative` 那种形式），
// 例如 "materials/library/grass_ground.vmat"。
//
// 走的是与场景加载**完全相同**的那条分支（`resolveMaterial` 的 vmat 分支）：
// id 去重、贴图解析、`captureImportDefaults` 全都在里面。所以同一个 .vmat
// 被"场景引用"和"手动赋给某个物体"拿到的是**同一个 Material 对象** ——
// 改一处两处都变，这是有意的（节省显存，且符合"材质资产是共享的"）。
//
// 失败返回 nullptr（文件不存在 / JSON 坏 / 贴图缺失都会走到这里，
// 具体原因在日志里，锚点 ASSET-MAT-MISS / ASSET-VMAT）。
// ============================================================
assets::Material* loadMaterialAsset(assets::AssetManager& assets,
                                    const std::string& relPath);

} // namespace scene
