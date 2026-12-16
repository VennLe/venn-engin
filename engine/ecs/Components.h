#pragma once
// ============================================================
// ecs/Components —— 引擎内置组件（纯数据）
//
// 对 assets 类型只做前向声明：组件里存的是指针，指针不需要完整
// 类型定义。这样依赖方向保持 assets → ecs 单向，ecs 仍是叶子层。
// ============================================================

#include "ecs/Entity.h"
// 弹簧骨 / LookAt 的参数结构体（纯 POD）。
//
// 头注释那条"ecs 是叶子层"是针对 **assets** 的：组件里存 assets 的指针，
// 所以只要前向声明就够了，依赖方向是 assets → ecs 单向。
// 这里情况不同：`SpringBoneSettings` 是**值成员**（不是指针），必须有完整
// 类型；而 `animation/SpringBone.h` 只依赖 assets + glm，**不反向依赖 ecs**
// —— 所以这条路没有环。（`water/WaterBody.h` 是同一个先例。）
//
// 为什么不把参数摊平成 8 个字段塞进组件：那会让"哪些字段属于弹簧骨"变成
// 隐性知识，Inspector、序列化、自检三处各维护一份字段清单，必然漂移。
#include "animation/BoneMask.h"   // BoneMaskSpec / BoneMaskMode（B1 动画层）
#include "animation/RootMotion.h" // RootMotionDelta（B3 根运动）
// ⚠ 两个头都只依赖 assets/Skeleton.h，不反向依赖 ecs —— 不会成环。
#include "animation/AnimEvent.h"  // AnimEventTrack（B2 动画事件）
#include "animation/NlaTimeline.h" // NlaTrack / NlaStrip（R9 NLA）
// 滑翔艇飞行参数（值成员，只依赖 glm，不反向依赖 ecs —— 与 water 同一先例）
#include "flight/FlightModel.h"
// C1 过场时间轴。**这不构成循环**：`sequence/SequenceAsset.h` 只依赖
// glm / string / vector，它刻意不 include `scene/CameraSystem.h`（见那个
// 文件头的说明），所以 ecs → sequence 是单向的。
#include "sequence/SequenceAsset.h"
// 毛发/草坪参数（值成员）。与 SpringBone 同一先例：纯 POD + 确定性函数，
// 不反向依赖 ecs，无环。默认 enabled=false，老场景不受影响。
#include "foliage/HairFurSettings.h"
// C2 对话。`DialoguePlayer` 是**值成员**（不是指针）：它自带资产所有权
// （shared_ptr）与播放状态，所以必须有完整类型。
// ⚠ 同样不成环：`dialogue/DialoguePlayer.h` → `DialogueRunner.h` →
//   `DialogueAsset.h`，整条链只依赖 string / vector / memory。
#include "dialogue/DialoguePlayer.h"
#include "animation/LookAt.h"
#include "animation/SpringBone.h"
#include "animation/TwoBoneIK.h"
// B6 表情预设。与上面几个同一条理由：`ExpressionSet` 是**值成员**（资产小，
// 由组件拥有所有权 → 组件里不必塞 AssetManager 指针），所以必须有完整类型；
// 而 `animation/ExpressionPreset.h` 只依赖 string / vector，不反向依赖 ecs。
#include "animation/ExpressionPreset.h"
#include "water/WaterBody.h"
// P2 玩法状态层。`AttrState` / `StatusState` 是**值成员**（组件拥有全部
// 数据），所以必须有完整类型；而 `gameplay/GameplayTypes.h` 只依赖
// `gameplay/Stats.h`（再往下只依赖 `<string>` / `<vector>`），不反向依赖
// ecs —— 与 `water/WaterBody.h` / `animation/SpringBone.h` 同一条先例。
//
// ⚠ `AttributeSet` / `StatusSet` **不在这里**：它们是运行时视图（带
//   `source` 字符串与中间量），住进组件就会变成"两份真值"。
//   见 `gameplay/GameplayTypes.h` 文件头。
#include "gameplay/GameplayTypes.h"
// P3-3 牌堆。`CardZones` 只再依赖 `GameRandom`（PCG32），仍然不反向依赖
// ECS —— 与上面同一条分层纪律。
#include "gameplay/CardZones.h"
// P0-3 实时时间单位 + 判定框（`CooldownState` / `HitSpec` / `HitRuntime`）。
// 同样只依赖 `gameplay/Stats.h` + glm，不反向依赖 ECS。
#include "gameplay/Realtime.h"
#include "interaction/Interaction.h"   // P0-4 交互（InteractableComponent）

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <map>
#include <string>
#include <unordered_map>
#include <vector>
#include <cstdint>

namespace assets {
class Mesh;
struct Material;
struct Model;
struct Skeleton;
class Texture;
}

namespace ecs {

// ---------------- 标识 ----------------
struct NameComponent {
    std::string name = "Entity";
};

// ---------------- 变换（局部空间）----------------
struct TransformComponent {
    glm::vec3 position{0.0f};
    glm::vec3 rotation{0.0f};  // 欧拉角（弧度），顺序 X→Y→Z
    glm::vec3 scale{1.0f};

    glm::mat4 localMatrix() const {
        glm::mat4 m(1.0f);
        m = glm::translate(m, position);
        m = glm::rotate(m, rotation.x, glm::vec3(1, 0, 0));
        m = glm::rotate(m, rotation.y, glm::vec3(0, 1, 0));
        m = glm::rotate(m, rotation.z, glm::vec3(0, 0, 1));
        m = glm::scale(m, scale);
        return m;
    }
};

// ---------------- 层级 ----------------
// 世界矩阵 = 沿父链累乘 localMatrix（由 Scene::worldMatrix 递归计算）
struct HierarchyComponent {
    EntityId parent = kInvalidEntity;
    std::vector<EntityId> children;

    // 这个节点是不是"文件夹"（纯分组节点）。
    //
    // 引擎里没有"非实体的目录"这种概念（层级在序列化时写成数组下标），
    // 所以 Hierarchy 里的"文件夹"本质上就是一个空物体 —— 但**用户看得见
    // 的差别**必须存在：树里要显示成目录图标、名字用另一种颜色。
    // 光靠"没有网格组件"猜是不可靠的（一个暂时没内容的空节点会被误判成
    // 文件夹），所以老老实实存一个显式标记。见 editor/SceneHierarchy。
    bool group = false;
};

// ---------------- 渲染 ----------------

// 内置图元的**生成参数**。只描述"这颗 mesh 是怎么生出来的"，不参与渲染。
//
// 为什么要存这个：Blender 里加完一个图元，半径 / 分段数这些生成参数是
// 可以回头再改的（改完重建几何）。这里就是同一套 —— MeshComponent 记住
// 当初用的是什么参数，Inspector 把参数显示出来、允许拖拽调整，调完按新
// 参数重新生成一颗 mesh。OBJ / glTF 没有这些参数（几何由文件决定），
// 所以 primitive 是 None。
//
// ⚠ 别和 editor::PrimitiveKind 搞混：那个是"Add 菜单里能点什么"（还包含
// PointLight / SpotLight / Empty），这个只是网格几何的生成方式。
//
// 单独拆成 struct 是为了让撤销命令能整体按值拷贝（见
// editor::PrimitiveEditCommand）—— 参数和几何必须一起回滚。
enum class MeshPrimitive : int {
    None = 0,  // 非内置图元（OBJ / glTF / 未知）
    Cube,      // size
    Plane,     // size
    Sphere,    // radius, segments, rings
    Cylinder,  // radius, segments
    Island,    // 浮空岛：radius（顶面草甸半径）, segments, rings；seed 编辑器路径固定 0
};

struct MeshPrimitiveParams {
    MeshPrimitive primitive = MeshPrimitive::None;
    float size = 1.0f;     // Cube / Plane：边长
    float radius = 0.5f;   // Sphere / Cylinder
    int segments = 48;     // Sphere / Cylinder：经向分段
    int rings = 24;        // Sphere：纬向分段

    bool isBuiltin() const { return primitive != MeshPrimitive::None; }
};

struct MeshComponent {
    assets::Mesh* mesh = nullptr;
    MeshPrimitiveParams params;  // 只有内置图元才有意义
};

// 材质槽（2026-11-25）：Ctrl+J 把多个物体拼成一份几何后，每个来源的面
// 还要继续用自己原来的材质。槽表描述「索引缓冲的哪一段用哪个材质」，
// 渲染层据此把一个 mesh 展开成多次绘制（见 Renderer::buildDrawLists）。
//
// 刻意挂在 MaterialComponent 而不是 Mesh 上：Mesh 是共享资产（同一份几何
// 可被多个实体引用），槽表是**实体级**的材质绑定；而且合并出来的网格是
// 会话内 Runtime 资产，挂上去会在跨进程重开时跟着一起丢。
struct MaterialSlot {
    assets::Material* material = nullptr;  // 可空 → 走缺省材质
    std::uint32_t firstIndex = 0;          // 索引起点（uint32 索引缓冲）
    std::uint32_t indexCount = 0;          // 本段索引数
};

struct MaterialComponent {
    assets::Material* material = nullptr;  // 主材质 / 缺省（单材质实体只用它）
    // 非空时覆盖主材质：渲染按段展开，每段用槽里的材质。
    // 空 = 老行为（整块 mesh 用主材质），所有既有场景逐位不受影响。
    std::vector<MaterialSlot> slots;
};

// ---------------- 蒙皮网格（骨骼网格体）----------------
// 挂在**模型根实体**上（不是每个 SubMesh 实体）：一个骨骼网格体的所有
// primitive 共享一份骨架与动画状态。渲染层遍历带此组件的实体，按
// Skeleton::sample 采样出关节矩阵写进骨骼 SSBO，再给每个 SubMesh 的
// push.skin 填上 jointBase（见 Renderer）。
//
// 与 MeshComponent 并存：骨骼网格体的每个 primitive 仍是普通
// MeshComponent + MaterialComponent（静态路径），多一个本组件声明
// "这棵子树是蒙皮的"。jointBase 是派生数据，渲染层每帧填。
struct SkinnedMeshComponent {
    assets::Model* model = nullptr;      // 含 Skeleton 的模型
    // 当前播放的动画 clip 名（空 = 静止姿势 / rest pose）
    std::string clipName;
    float time = 0.0f;                    // 当前动画时刻（秒），由上层推进
    float speed = 1.0f;                   // 播放速度倍率
    bool playing = true;                  // 是否播放
    // 播到末尾怎么办：true → 绕回开头；false → 停在最后一帧。
    // 加它之前 time 无人推进（全仓库唯一写入点是预览窗口的滑条），
    // 所以这个语义是在 A0-3 接上时间推进时一起定下来的：
    // **默认 true**（一段 Walk 播完应该接着走，而不是定格）。
    bool loop = true;

    // 派生数据：本模型在骨骼 SSBO 里的关节矩阵起始下标（渲染层填）。
    // ⚠ 这个值是**逐实体**的。以前渲染层按 `Mesh*` 建映射
    //   （`Renderer::m_skinJointBase`），同一 FBX 实例化两次时第二个会
    //   覆盖第一个 → 多个角色串成同一个姿势。现在权威在这里。
    int jointBase = -1;

    // 派生数据：本实体的关节矩阵输出缓冲（每帧由 AnimatorSystem 重算，
    // 渲染层只负责 memcpy 进 SSBO）。长度 = 骨架关节数。
    // ⚠ 不要对它做按字节的撤销快照（它是 vector，memcpy 一个 std::vector
    //   是未定义行为）——Inspector 改动画字段走的是逐字段命令。
    std::vector<glm::mat4> jointMatrices;

    // ---------------- 交叉淡入淡出（P5，2026-10-22）----------------
    //
    // 状态切换时"从哪一段过渡过来"。没有这组字段时切 clip 是硬切：直接改
    // `clipName` 并把 `time` 归零 —— 腿的位置、手臂的摆幅在同一帧内跳变，
    // 肉眼就是"机械、僵硬"（用户原话）。
    //
    // 语义：`fadeDur > 0 && !fadeFromClip.empty()` 时，采样阶段同时取
    // **旧 clip（fadeFromTime 处）**与**新 clip（time 处）**，按
    // `w = smoothstep(fadeT/fadeDur)` 混合。`fadeT` 由 AnimatorSystem 推进，
    // 推到 1 就把 fadeFromClip 清空（之后回到"单 clip 直采"，零额外开销）。
    //
    // ⚠ 为什么不放进 AnimatorComponent：过渡是**采样层**的事，而采样层读的
    //   是 SkinnedMeshComponent（预览场景没有 AnimatorComponent，也一样要
    //   平滑）。放这里两边都能用。
    // ⚠ 不进存档：过渡是"这一帧正在发生的事"，读档时不该恢复半个过渡。
    std::string fadeFromClip;
    float fadeFromTime = 0.0f;
    float fadeT = 0.0f;
    float fadeDur = 0.0f;

    bool fading() const { return fadeDur > 0.0f && !fadeFromClip.empty(); }

    // ---------------- 混合空间（BlendSpace，2026-11-06）----------------
    //
    // 与上面的 `fadeFrom*` 是**两件不同的事**，别混用：
    //   · fade：一次性的"从旧 clip 过渡到新 clip"，权重随**时间** 0→1，
    //     到点就结束（`fading()` 变 false）；
    //   · blend：持续性的"两段按**参数**加权"，权重随时可变、永不结束。
    //     UE 的 `BS_Locomotion`（Idle↔Walk↔Run 由 Speed 驱动）就是这一种。
    //
    // 语义：`blending()` 时采样阶段同时取 `clipName`（权重 `blendWeight`）
    // 与 `blendClip`（权重 `1 - blendWeight`），在**局部 TRS** 空间混合。
    //
    // ⚠ `blendWeight` 是 **`clipName` 的权重**（不是 `blendClip` 的）。
    //   反过来定义的话，`blendPose` 的实参顺序就得跟着反，一不留神就
    //   混出一个"主段被压到 0.1"的姿势 —— 而那个症状是"走路时人几乎是
    //   站着平移"，很难联想到权重符号。
    // ⚠ 两者同时成立时 **blend 优先、fade 被跳过**：fade 的终点是"纯
    //   clipName"，而 blend 的终点是"两段加权"，同时做等于三段混合，
    //   收益远小于复杂度。状态机那边保证"混合空间内部不发起 fade"。
    // ⚠ 不进存档（与 fadeFrom* 同理：这是"这一帧正在发生的事"）。
    std::string blendClip;
    float blendWeight = 1.0f;   // `clipName` 的权重；1 = 纯主段
    // 从属段的播放头。由 Locomotion 每帧按**相位**写（两段都是步态时
    // 与主段同相，见 `LocomotionConfig::blendSyncPhase`），AnimatorSystem
    // 负责在没人写它时自己推进 —— 否则"从属段冻在第一帧"，混合出来
    // 的腿会像踩在冰上。
    float blendTime = 0.0f;

    // `blendTime` 是否被**上层**（`animation/Locomotion` 的相位同步）在
    // 这一帧写过。写过 → 采样层不再自己推进（否则相位被加了两次 dt，
    // 从属段会比主段快一帧，混出来的腿永远差半步）。
    // 采样层推进完自己清回 false。
    bool blendTimeLocked = false;

    bool blending() const {
        return !blendClip.empty() && blendClip != clipName &&
               blendWeight > 1.0e-4f && blendWeight < 1.0f - 1.0e-4f;
    }

    // ---------------- 额外混合槽（N 段混合，2026-11-07）----------------
    //
    // 上面那组只容得下**两段**。二维混合空间（UE 的 `BS_Idle_Walk_Run`：
    // 横轴 Speed、纵轴 Direction）在三角形内部要**三段**权重 —— 8 方向集
    // 加上 Idle 一共 9 个样本，任何查询点都落在某个三角形里，三个顶点各占
    // 一份。截断成 top-2 再归一化能用，但误差正好出在三角形中心（最多丢
    // 1/3 权重），而那里恰好是"纯侧移"与"斜前移"的正中间 —— 也就是玩家
    // 最常按的那个方向。所以这里补的是"够用就好"的第三段，不是通用权重表。
    //
    // 语义：`blendExtra[0..blendExtraCount)` 是**第 3 段起**的样本，权重是
    // **绝对值**，调用方保证
    //     blendWeight + (1 - blendWeight) + Σ extra.weight == 1
    // 也就是"两段的份额 = 1 - Σextra"。采样层按顺序增量混入：
    //     acc = 1 - Σextra;   每段 t = w / (acc + w),  acc += w
    // 于是结果**始终是凸组合**：权重写歪了只会让某一段的比例不对，不会让
    // 角色变瘦、变亮或缩成一团 —— 这是刻意选的容错方式，因为"姿势缩水"
    // 那种症状几乎不可能从截图上联想到"权重没归一化"。
    //
    // ⚠ 只在 `blending()` 成立时生效（额外槽要求至少有第二段）。fade 过渡
    //   期间**不生效** —— 一次性过渡混三段只会让切换变糊，没有收益。
    // ⚠ 不进存档（同 fadeFrom* / blendClip：这是"这一帧正在发生的事"）。
    // ⚠ 上限 `kMaxBlendExtra`（+ 主段/从属段 = 最多 5 段）。超出的槽一律
    //   忽略，并且只 WARN 一次 —— 静默截断的话，"为什么第 4 段没生效"会
    //   变成一个只能靠读代码回答的问题。
    static constexpr int kMaxBlendExtra = 3;
    struct BlendExtraSlot {
        std::string clip;
        float weight = 0.0f;
        // 该段自己的播放头。二维混合里三段不一定是同一个步态（Idle 没有
        // 步态相位），所以**不能**共用 `blendTime`。
        float time = 0.0f;
        // 上层这一帧写过 time → 采样层不再自己推进（与 blendTimeLocked
        // 同一条理由：加两次 dt，相位就永远差一帧）。
        bool timeLocked = false;
    };
    BlendExtraSlot blendExtra[kMaxBlendExtra];
    int blendExtraCount = 0;
    bool blendExtraWarned = false;

    // 清掉额外槽（回到纯两段）。任何"退出二维混合"的路径都该调它，否则
    // 第三段会一直挂在那儿参与混合（症状：停下之后人还有 10% 在侧移）。
    void clearBlendExtra() {
        for (int i = 0; i < blendExtraCount && i < kMaxBlendExtra; ++i)
            blendExtra[i].clip.clear();
        blendExtraCount = 0;
    }

    // ---------------- 主姿势（Leader pose，2026-11-05）----------------
    //
    // 模块化角色：身体 / 头发 / 衣服是**几个独立的 Model**，各带一份同名
    // 骨架。只有身体真的跑动画，其余的都从这里指过去 —— 每帧按骨名把
    // 身体的局部姿态搬过来（见 `animation/LeaderPose.h` 的一段长注释：
    // 为什么搬局部而不是 UE 的 component-space，两者为什么等价）。
    //
    // 空 = 自己采样（老行为，逐位不变）。写的是**实体名**而不是实体 id：
    // id 会随删除/加载重排，名字在场景 JSON 里才是稳定的（与
    // `BoneAttachmentComponent::hostName` 同一条理由）。
    //
    // ⚠ 名字解析失败 / leader 没有骨架 → **回退成自己采样**，并计入
    //   `ANIM-LEADER` 的 missing 字段。不回退的话，改名一次整撮头发就定在
    //   上一帧的姿势上，而日志里一条错都没有。
    std::string leaderName;

    // 派生缓存：joint → leader 的 joint（-1 = leader 没有同名骨）。
    // 缓存键是**两侧骨架的地址** —— 换资产 / 重新导入（地址变了）就重建。
    // 不进存档：它是名字映射的产物，读档后由 AnimatorSystem 第一次用到时建。
    std::vector<int> leaderBoneMap;
    const assets::Skeleton* leaderMapFollower = nullptr;
    const assets::Skeleton* leaderMapLeader = nullptr;
};

// ---------------- 表情 / 形变滑条（§15）----------------
//
// 挂在**模型根实体**上（与 SkinnedMeshComponent 同一位置、同一理由：
// 一个角色的所有 primitive 共享一张滑条表）。
//
// 为什么权重表是"每通道一个 float"而不是"每 target 一个"：
//   · target 下标是**子网格内局部**的（同一张脸按材质切成 19 个桶就有 19
//     套编号），按 target 驱动等于要求调用方自己跨桶换算；
//   · in-between shape key 让"一个滑条挂多个 target"，按通道驱动才是
//     DCC 里的语义。
// 换算（通道 → 每子网格每 target）由 `assets::MorphRig::evaluate` 做，
// 每帧每角色一次。
//
// ⚠ `weights` 的长度语义：**允许短**。短了的部分一律当 0 —— 这样"只关心
//   一个滑条"的调用方写 `weights[3] = 1` 也不必先开满整张表。写入前请
//   用 `assets::setMorphWeight()`（它按下标 resize）。
struct MorphComponent {
    assets::Model* model = nullptr;      // 提供 MorphRig（可空 = 解析不了名字）
    std::vector<float> weights;          // 下标 = MorphRig 的通道下标
};

// ---------------- B6 表情预设 + 眨眼/口型（2026-11-01）----------------
//
// 与 `MorphComponent` 的分工（**两个组件、两件事，不要合并**）：
//   * `MorphComponent` = **当前帧的原始权重表**。它是"脸此刻长什么样"，
//     谁都可以写（Inspector 滑条、脚本 `morph.set`、本组件）。它不需要
//     知道"为什么是这些数"。
//   * `ExpressionComponent` = **怎么算出这些数**：挂哪份预设资产、当前是
//     哪个表情、晃眼怎么眨、口型怎么跟音量。它自己不存权重。
//
// 为什么合并成一个会坏：滑条是"手动覆盖"的入口，驱动是"每帧重算"的
// 入口。合成一个组件之后，"驱动每帧把整张表写满"和"用户推了一下滑条"
// 就变成同一块内存上的两种写入，谁后写谁赢 —— 症状是**推滑条没反应**
// （下一帧被驱动抹掉），而那是最常见的手测动作。
//
// ------------------------------------------------------------
// ⚠⚠ 驱动只写"自己拥有的通道"（`ownedChannels`）
// ------------------------------------------------------------
// 每帧驱动只碰三类通道：① 当前预设里列出的 ② 眨眼通道 ③ 口型通道。
// 其余通道**原样不动** —— 手动推的 `head_tilt` 不会被抹成 0。
// 反过来，**上一帧拥有、这一帧不再拥有的通道必须显式写 0**（换预设时
// 旧表情的通道要归零），所以运行时多存一份 `ownedChannels`（不存盘）。
// 少了这一步的症状：从"笑"切到"怒"，嘴角仍然扬着。
struct ExpressionComponent {
    // ---- 预设资产（懒加载，见 driver 里的说明）----
    std::string presetPath;              // 相对 assets/ 的路径（空 = 没挂资产）
    anim::ExpressionSet set;             // 按值持有（体积小，省掉一层间接）
    bool setLoaded = false;              // "试过了"，失败不再每帧重试
    bool loadFailedLogged = false;       // 失败日志只打一次

    // ---- 当前表情 ----
    std::string presetName;              // 预设的 `name` 键（不翻译）
    float intensity = 1.0f;              // 整体缩放 [0,1]（0 = 回到中性）

    // ---- 眨眼 ----
    bool blinkEnabled = true;
    std::string blinkChannel = "blink";  // 闭眼滑条名（rig 里叫什么由美术定）
    float blinkInterval = 4.0f;          // 平均间隔（秒），实际带 ±15% 抖动
    float blinkClose = 0.07f;            // 闭眼用时
    float blinkHold = 0.03f;             // 闭合保持
    float blinkOpen = 0.13f;             // 睁眼用时
    // 立刻眨一次（UI 按钮 / `expr.blink` 用）。驱动读到 true 就会把
    // `blinkPhase` 归零重新起一次，然后自己清掉这一位。
    bool blinkRequest = false;

    // ---- 口型 ----
    bool lipSyncEnabled = false;
    std::string mouthChannel = "mouth_open";
    float mouthGain = 1.0f;              // 包络 → 张嘴幅度的倍率

    // ---- 运行时状态（**不存盘**）----
    // `<0` = 还没初始化：首帧按实体 id 抽一个相位，否则同一个场景里所有
    // 角色会**同时眨眼**（一眼就看出是程序）。
    float blinkTimer = -1.0f;            // 距下一次眨眼的剩余秒数
    float blinkPhase = -1.0f;            // <0 = 不在眨；>=0 = 已经眨了多久
    std::uint32_t blinkSeed = 1u;        // 抖动用的确定性种子（见 driver）
    int blinkCount = 0;                  // 已眨次数（只给日志/自检看）
    float level = 0.0f;                  // 口型包络（攻击快 / 释放慢）
    std::vector<std::string> ownedChannels;  // 上一帧写过的通道（换预设要归零）
};

// ---------------- 动画层（B1，2026-10-26）----------------
//
// 需求（用户原话）："上半身挥手 + 下半身走路"。在此之前引擎只有**一份**
// 姿势：状态机切 clip 是整具身体一起换，所以"边移动边攻击 / 边说话边做
// 手势"这一类玩法动画全都做不了。
//
// 语义（一句话）：**第 0 层是底座（就是今天的行为），第 1..N 层各自播一段
// clip，按骨骼遮罩把结果盖到骨架上**。层的播放头、循环、速度都是独立的
// —— 上层挥手转一圈的同时，下层走路可以已经走了三步。
//
// ⚠⚠ 三条不能想当然的语义（都有自检盯着）：
//
// ① **层是按骨覆盖，不是按骨"相加"**。所以 Base 里那根被打中（被遮罩
//    允许）的骨，最终姿势**完全**由该层决定（权重 1 时与只播该层的
//    结果逐位相同）。想同时要两段动作的位移（呼吸 + 走路）属于 additive，
//    那是 B7，这里刻意不做 —— 混着做的话"权重 0.5"同时意味着"各取一半
//    姿态"和"幅度减半"，美术永远调不明白。
//
// ② **遮罩之外的骨与本层完全无关**，包括它的平移。所以"上半身"遮罩
//    通常要选在脊柱上而不是骨盆上：骨盆被允许的话，另一段 clip 的胯部
//    位移会把整个角色拽走（症状是"挥个手人却在飘"）。
//
// ③ **空 clip = 该层关闭**，不是"播 T-pose"。层配了一半（还没选 clip）
//    是最常见的中间状态，那时候必须什么都不发生。
//
// 与状态机的分工：状态机（`AnimController`）管第 0 层；层**不**跑状态机
// （每层一个控制器是 B7 之后的混合树，现在每层就是一段 clip + 播放控制）。
// 想"按下键让上半身挥一下"就用层的 clip 字段 + 脚本/按键直接改它。
struct AnimLayer {
    std::string name = "Layer";   // 面板上的显示名（不参与逻辑）

    // 本层播的 clip。空 = 本层关闭（见上面 ③）。
    std::string clip;

    // 整体权重 [0,1]：与遮罩逐骨相乘。0 = 完全不影响（**逐位**回到只有
    // 底座的结果，回归基线靠它）。
    float weight = 1.0f;

    float speed = 1.0f;
    bool loop = true;
    bool playing = true;

    // 骨骼遮罩（解算在 `animation/BoneMask.h`）。
    // `mode=All` 或 roots 空 = 全骨 —— 老数据/刚加的行天然落在这里。
    animation::BoneMaskSpec mask;

    // 换 clip 时淡入的时长（秒）。0 = 硬切。
    // ⚠ 它只作用于"换 clip / 刚配上 clip"那一下，**不**作用于 weight 滑块
    //   （拖权重是要立刻看到结果的，加个淡入会让滑块"追不上手")。
    float fadeDur = 0.15f;

    // ================================================================
    // 运行时（**不序列化**）
    // ================================================================
    // 上一层 clip 名。与 `clip` 不同 = 这一帧要重置播放头并开始淡入。
    std::string playingClip;
    float time = 0.0f;    // 本层播放头（秒）
    float fadeT = 1.0f;   // 淡入进度 [0,1]，1 = 已经完全生效

    // 上一帧的播放头（B2 事件用）。`time` 推进**之前**的那个值 ——
    // 事件区间是 `[eventPrev, time)`，没有它就只能用"落在附近就发"，
    // 那是每帧发一次。
    float eventPrev = 0.0f;
};

// ---------------- 动画器（角色链 A1）----------------
//
// 与 SkinnedMeshComponent 的分工：
//   · SkinnedMeshComponent = "这个实体是骨骼网格体" + 渲染侧派生数据
//     （jointBase / jointMatrices）+ **老场景**的播放状态
//   · AnimatorComponent   = "谁来驱动它、播什么"（本组件）
//
// 为什么不直接往 SkinnedMeshComponent 里加字段：
//   A2 状态机 / A3 层与遮罩 / A4 根运动都只对"配了控制器的角色"有意义，而
//   场景里大多数蒙皮实体（角色预览窗口的私有预览场景、只播一段待机动作的
//   道具）只需要"单 clip 直放"。塞进一个组件就得给每个新字段写"空值 =
//   老行为"的分支，Inspector 也只好显示一堆用不上的控件。
//   所以：**只有真要控制器的人**才挂本组件。
//
// ⚠⚠ 权威关系（两个组件各有一份 time/speed/playing/loop，必须写清楚）：
//   · **没有** AnimatorComponent → SkinnedMeshComponent 那四项是权威，
//     行为与 A0 逐位相同（老场景 / 预览场景走的就是这条）
//   · **有** AnimatorComponent → **本组件的四项是权威**。AnimatorSystem 每帧
//     把 `time` 镜像回 `SkinnedMeshComponent::time`（那是派生量：Renderer 的
//     ANIM-SKIN 日志、控制台 `anim.time`、截图断言都读它）。镜像的写入点
//     **只有 AnimatorSystem 一处**；Inspector 在有本组件时直接绑本组件的
//     字段，不再写 sk 的那一份 —— 否则两个写入点每帧打架，症状是
//     "拖了时间轴又弹回去"，而且日志看着还挺正常。
struct AnimatorComponent {
    // 根运动的位移契约（A4 用，这里先占位 —— 字段一次加全，别分批，
    // 每批都要重跑一遍全量）。
    enum class RootMotionMode : int {
        Off = 0,        // 动画不驱动位移（"原地跑 + 代码移动"）
        FromClip = 1,   // 位移完全由动画给（过场 / 精确对齐）
        DeltaOnly = 2,  // 位移进物理、pose 保原位（脚不打滑但不离地）
    };

    // 骨架来源。空 → 回退用 SkinnedMeshComponent::model（同一个实体的那
    // 一份）—— 这样"只有一个模型"的常见情况不用填两遍。
    assets::Model* model = nullptr;

    // 控制器资产（`assets/animators/*.anim.json`，schema 见
    // `animation/AnimController.h` 的文件头）。
    // **空 = 单 clip 直放模式**，此时只用 defaultClip。
    //
    // ✅ 2026-10-25 起**真的有读取者**：`AnimatorSystem::tick` 会按这个路径
    //    加载控制器并每帧推进状态机（`animation/AnimController.*`）。
    //    加载失败不崩 —— 打一条 `ANIM-CTL-BAD` 并回落到单 clip 直放。
    std::string controllerPath;

    // 单 clip 直放模式播哪一段。**只在 clipName 还空着时补一次**
    // （见下面的 appliedDefaultClip）。
    std::string defaultClip;

    // ---- P0（2026-11-10）：作者链资产引用 ----
    //
    // 这两个字段把「编辑器里做的动画」接进运行时求值链，闭合
    // `docs/animation_authoring_roadmap.md:80-82` 记的三处「半有」。
    //
    // 语义是**叠加层**，不是替换 clip：
    //   · editClipPath  → `.anim.json`（EditClip）。采样完底座之后，
    //     `resolveEditTracks + overlayEditPose` 只覆盖打过帧的
    //     (joint, path)，其余骨照旧由状态机 / clip / 层驱动；
    //   · constraintPath → `venn.constraints`。约束栈在表演层之后求值，
    //     与 CharacterWindow 的预览链顺序一致（约束盖在所有姿态源之上）。
    //
    // ⚠⚠ **空 = 完全不进新分支**。这是 P0 的硬约束：老场景没有这两个键，
    //    读档拿到空串，`AnimatorSystem::tick` 连加载函数都不会调，
    //    求值结果与 P0 之前逐位相同。别给它们默认路径。
    //
    // ⚠ 路径相对资产根（`assets::resolveAssetPath`），与 controllerPath 同口径。
    //    文件按 mtime 热重载：编辑器存盘后不用重启 Play 就能看到改动。
    std::string editClipPath;
    std::string constraintPath;

    // ---- P1（2026-11-10）：可组合求值图 + 骨架契约 ----
    //
    // graphPath   → `.animgraph.json`。**非空才走图求值器**：
    //   此时 `AnimatorSystem::tick` 用图算出底座姿势，替换原来写死的
    //   「采样 → fade → 混合空间」那一段；后面的 EditClip / NLA / layers /
    //   表演层 / 约束 / 根运动仍按原顺序叠加（逐段迁移，绝不一次性重写）。
    // boneMapPath → `.bonemap.json`。空 = 用内置 UE5 Mannequin 模板。
    //
    // ⚠⚠ **两个都为空 = 完全不进新分支**，连加载函数 / stat 都不调，
    //    老场景求值结果与 P1 之前逐位相同。别给默认路径。
    // ⚠ 与 controllerPath 可共存：状态机照常推进，图产出的是最终底座
    //    姿势（图里的 StateMachine 节点是**另一层**，两者不互相覆盖）。
    std::string graphPath;
    std::string boneMapPath;
    // 图的参数黑板（Speed / Direction / Grounded ...）。名字由
    // `.animgraph.json` 的 `parameters` 定义，引擎不硬编码。
    // 空 = 全用资产默认值。存盘时只在非空时写（同 P0 纪律）。
    std::map<std::string, float> graphParams;
    // P2：一次性 trigger（Montage / PoseSnapshot 的触发入口）。
    // 与 `graphParams` 的区别是**消费后清空**：trigger 是事件不是状态，
    // 留在组件里会让一次性动作每帧重播。脚本 / 游戏逻辑往这里 push，
    // `AnimatorSystem::tick` 灌进图参数后立刻清掉。
    std::vector<std::string> graphTriggers;

    // ---- 附加动画层（B1）----
    // 空 = 只有底座（**与加这个字段之前逐位相同**，老场景不会飘）。
    // 非空时 `AnimatorSystem` 在底座姿势上按层顺序逐层遮罩混合，
    // **在 LookAt / IK / 弹簧骨之前** —— 表演层必须吃最终姿势。
    std::vector<AnimLayer> layers;

    // ---- 动画事件（B2）----
    // 每段 clip 一张 `{time, kind, payload}` 表；空 = 不发任何事件
    // （**与加这个字段之前逐位相同**）。
    // ⚠ 挂在组件上而不是 `assets::AnimationClip` 上：clip 是只读资产、
    //   每次重载重新生成，写进去活不过一次重新导入（详见 `AnimEvent.h`
    //   文件头）。这里跟场景一起落盘，与 layers 同一套作者工作流。
    std::vector<animation::AnimEventTrack> eventTracks;

    // ---- NLA：时间轴上排好的片段（R9，2026-10-29）----
    //
    // ⚠⚠ 它**不是** `layers` 的另一个名字。这个问题在 R9 的实现里被问了
    //    很多遍，答案写在 `animation/NlaTimeline.h` 的开头，这里只留结论：
    //
    //      `layers`  = 按骨覆盖的**当前姿态**，没有时间轴位置，播放头自己跑
    //      `nlaTracks` = 时间轴上排好的**片段**，有起止时刻，整条轴一个播放头
    //
    //    硬合并的下场是"我把片段拖上去，角色的上半身被整段替换了" ——
    //    因为层的 `weight` 语义是"遮罩内换成这一层的姿态"，而 strip 的
    //    `weight` 是"在这一刻按多少参与混合"。同一个字段名，两个意思。
    //
    // 求值顺序（`AnimatorSystem::tick` 里是硬约束，别调）：
    //    底座 → **本字段的轨** → `layers` → 表演层（LookAt / IK / 弹簧骨）
    // 空 = 没有 NLA（**与加这个字段之前逐位相同**，老场景不会飘）。
    std::vector<animation::NlaTrack> nlaTracks;

    // NLA 的播放头与播放控制。
    //
    // 为什么 NLA 有自己的一套 time/speed/playing/loop，而**不**复用下面那
    // 四个：底座那四个决定"当前 clip 播到第几秒"，NLA 这四个决定"整条时间
    // 轴演到第几秒"。两者是一对多的关系（时间轴上可以摆 8 段 clip），
    // 合成一个字段就没法表达"底座跑到第 3 圈、NLA 还停在引言"。
    //
    // ⚠ `nlaTime` **落盘**（与 `time` 一样）。理由：作者摆好一条时间轴、
    //   把播放头停在 3.2 s 存盘，下次打开要看到同一帧。运行时状态里只放
    //   "这一局正在发生的事"（淡入进度之类），播放头是作者数据。
    float nlaTime = 0.0f;
    float nlaSpeed = 1.0f;
    bool nlaPlaying = true;
    // true = `nlaTime` 超过 `nlaTimelineDuration()` 就回绕到 0。
    // 空轨时 duration = 0，回绕条件写成 `dur > 0` 才不会每帧把时间清零。
    bool nlaLoop = true;

    // ---- 权威播放状态（有本组件时以这四个为准）----
    float time = 0.0f;      // 当前时刻（秒）
    float speed = 1.0f;     // 播放速度倍率
    bool playing = true;
    bool loop = true;

    RootMotionMode rootMotion = RootMotionMode::Off;

    // ---- 根运动从哪根骨提（B3）----
    // 空 = 自动（拓扑序里第一根 `parent == -1` 的骨，通常就是骨盆）。
    //
    // ⚠ 什么时候必须填：骨架多一层静止的 `Root`（Blender 常见导出形态）
    //   时，自动会选到那根**不动的**骨 → 增量恒为 0 → 表现成"开了根运动
    //   但角色一步都不走"。引擎在 `ANIM-ROOTMOTION bone=<实际用到的>`
    //   里报出真名，跟美术说的骨名对不上就能看出来。
    std::string rootMotionBone;

    // ==================================================================
    // 运行时（**不序列化**）
    // ==================================================================

    // 状态机游标：当前状态下标 + 在该状态里待了多久。
    // -1 = 还没初始化（单 clip 直放模式一直是 -1）。
    // ✅ 2026-10-25 起由 `animation/AnimController` 读写（hasExitTime 用它）。
    int stateIndex = -1;
    float stateTime = 0.0f;

    // defaultClip 只补一次：补过之后把 clipName 清空 = 真的看静止姿势。
    // 没有这个标记的话，系统会每帧把 clipName 重新填成 defaultClip ——
    // Inspector 上那句 "empty = rest pose" 就成了谎话（点不掉的控件比
    // 没有更糟）。
    bool appliedDefaultClip = false;

    // ---- 动画事件的播放头（B2，运行时，不序列化）----
    // `eventClip` 是上一帧播放头所属的 clip 名。与当前 `clipName` 不同 =
    // 这一帧换了片段 → `eventPrev` 归零（否则新片段的事件表会被"上一段的
    // 播放头"当起点，第一个事件随机漏发）。见 `AnimEvent.h` 语义 ③。
    std::string eventClip;
    float eventPrev = 0.0f;

    // ---- 根运动的上一帧（B3，运行时，不序列化）----
    //
    // `rootPrevWorld` 是**上一帧根骨的世界矩阵（骨架空间）**，逐帧做差就是
    // 增量。第一帧没有"上一帧" → `rootPrevValid = false`，只记录不提取。
    //
    // ⚠ 不能把第一帧的增量当成 `cur - 单位阵`：人形骨架的骨盆离地约 1 m，
    //   第一帧会提取出 (0,0,~1) 的"位移"，角色一进 Play 就**往天上窜 1 米**。
    //   这是根运动最经典的第一帧坑（UE 的 root motion 也必须先 align）。
    //
    // 不序列化的理由与 `eventPrev` 一样：这是"这一局正在发生的事"，
    // 写进存档会让下次进 Play 的第一帧凭空吃掉一大段位移。
    bool rootPrevValid = false;
    glm::mat4 rootPrevWorld{1.0f};
    // 基准点（引擎空间，米）：第一次提取时根骨的世界位置。**每帧都把根骨
    // 钳回这里**，于是模型相对实体恒为 0、实体吃掉全部位移。
    // ⚠ 不存进文件：它是"这一局开始时"的位置，跟场景无关。
    glm::vec3 rootBasePos{0.0f};

    // 本帧提取出来的根运动增量（也**不序列化**）。
    // 存在组件上而不是只走 `RootMotionSystem` 的返回值：物理/脚本下一帧
    // 才拿到它时（比如物理在动画之后跑），需要一个稳定的落脚点。
    animation::RootMotionDelta rootDelta;

    // ---- 参数黑板（A2 的状态机从这里读）----
    // 三张表分开存而不是一个 variant：脚本侧 setFloat / setBool / setTrigger
    // 本来也是三个内建函数，分开就不必在每次读的时候做类型判断。
    // trigger 的语义是**一次性待消费事件**（true = 还没被转移吃掉）。
    // A2 会按控制器资产里的参数声明初始化它们，所以这三张表不落盘。
    std::unordered_map<std::string, float> floatParams;
    std::unordered_map<std::string, bool> boolParams;
    std::unordered_map<std::string, bool> triggerParams;

    // 参数黑板是否已按控制器声明初始化过。**不序列化**：
    // 开新场景就该重新按 default 初始化。用 `appliedDefaultClip` 兼职不行
    // —— 那是"补过 defaultClip"的标记，跟控制器是两件事（先走单 clip、
    // 后挂控制器时会被误判为"已初始化"）。
    bool paramsInitialized = false;

    // 状态机"目标 clip 缺失"警告的按位去重（bit = state 下标）。
    // 不加这个就会每帧刷一条 —— 而日志被刷屏的后果是**整段日志没人看**。
    unsigned ctlWarnMask = 0;
};

// ---------------- 过场时间轴（C1）----------------
//
// 一段过场 = 一份 `.seq.json`（相机关键帧 + 事件）+ 一个播放头。
// 组件挂在**场景里的任意实体**上；同一场景可以挂多个（A 段入场、B 段
//  Boss 亮相），由 `priority` 决定这一帧谁在跑。
//
// ------------------------------------------------------------
// 为什么运镜要"托管给 `SequencerSystem`"而不是写在组件里
// ------------------------------------------------------------
// 组件是纯数据 —— 这样 `SceneSerializer` 只要存字段，`InspectorPanel`
// 只要画字段，两者都不必知道"插值怎么算"。所有决策（选哪段、推多快、
// 该发哪些事件）都在系统里，只有一处。
//
// ------------------------------------------------------------
// `loop` 与资产里的 `loop` 是 **或** 关系（不是覆盖）
// ------------------------------------------------------------
// `effectiveLoop = 组件.loop || 资产.loop`。选"或"而不是"组件覆盖"的理由：
// 覆盖会让"作者在资产里写了循环、却因为组件默认 false 而关掉"，也就是
// 一个默认值把另一处显式意图悄悄吃掉；"或"是单调的，只能加不能减，
// 想停循环就在资产里改。**这个坑在每个"组件 vs 资产都有一份同名开关"
// 的地方都会出现**，值得记住。
struct SequencerComponent {
    // 资产路径，相对 `assets/`（例：`sequences/opening.seq.json`）。
    std::string sequencePath;

    // ---- 纯数据（序列化）----
    bool enabled = true;
    bool playing = true;
    bool loop = false;          // 见上面：与资产里的 loop 取"或"
    float startTime = 0.0f;     // 起播时间（秒）；>0 = 从中间某处开始
    float speed = 1.0f;         // 0.5 = 慢放，2 = 快进
    int priority = 0;           // 高者胜。⚠ 与 CameraComponent::priority 无关

    // ---- 运行时（**不序列化**）----
    // 解析出来的资产缓存。放在组件里而不是系统里的 map：实体销毁时
    // 跟着回收，不必额外维护"哪些 entry 该清"。
    sequence::SequenceAsset asset;
    bool assetLoaded = false;
    // 资产加载失败时只喊一次 —— 每帧喊会把日志刷死（那等于没有日志）。
    bool loadFailedLogged = false;

    float playhead = 0.0f;      // 当前时刻（秒）
    bool started = false;       // 是否已经过了"首帧"
    bool finished = false;      // 非循环播放已经走到结尾
};

// ---------------- 对话 / 字幕（C2）----------------
//
// 一份 `.dlg.json` + 一个播放头。挂在**任意实体**上（导演轨、NPC、玩家都行），
// 同一场景多个时由 `priority` 选一个在播 —— 与时间轴同一条规则。
//
// ------------------------------------------------------------
// 为什么不把 `DialogueRunner` 直接放进组件
// ------------------------------------------------------------
// runner 只认"当前是哪一句 + 怎么走"；打字机进度、两段式推进、资产所有权
// 都是**表现**。分成 `DialoguePlayer`（表现）+ `DialogueRunner`（状态机）两层，
// 好处是 runner 的 49 条自检不必等真实时间，而"按一下先补完打字机"这种
// 手感可以随时改而不动语义。
//
// ------------------------------------------------------------
// `startNode` 只对组件生效，对时间轴的 cue **不生效**
// ------------------------------------------------------------
// 过场里的 `kind=Line` 点名的是"这段台词"，从哪句开始是资产自己的事；
// 组件是调试入口（"从第 20 句开始看"），所以它才有这个覆盖字段。
//
// ------------------------------------------------------------
// `cps` 与"打字机开关"是**同一个字段**
// ------------------------------------------------------------
// `cps <= 0` = 关掉打字机（立刻全出），不是"永远不显示" —— 见
// `DialogueAsset.h` ④。这里不额外加一个 `typewriter` 开关：两个字段表达
// 同一件事，必然会出现"关了开关却还设了速度"这种自相矛盾的存档。
struct DialogueComponent {
    // 资产路径，相对 `assets/`（例：`dialogues/ch01_open_01.dlg.json`）。
    std::string dialoguePath;

    // ---- 纯数据（序列化）----
    bool enabled = true;
    // 进 Play 自动起播。过场里的台词应该走**时间轴**（`kind=Line`），
    // 这个开关是给"靠近就说话的 NPC / 开场独白"用的。
    bool autoStart = false;
    float cps = 30.0f;          // <=0 = 立刻全出
    std::string startNode;      // 空 = 资产的 `start`
    int priority = 0;           // 高者胜（cue 永远优先于组件）

    // ---- 运行时（**不序列化**）----
    dialogue::DialoguePlayer player;
    bool started = false;           // autoStart 用过一次就别再自动起播
    bool loadFailedLogged = false;  // 加载失败只喊一次
};

// ---------------- 动画键盘映射（角色面板里给 clip 绑键）----------------
//
// 需求（2026-10-22 用户原话）：
//   "角色如果有其他的动画，可以在其对应的角色动画面板中通过添加键盘映射
//    去关联对应的按键去实现动画触发。"
//
// 所以它是**场景数据**（跟角色一起存盘），不是编辑器偏好：同一份工程发给
// 别人，"按 F 挥手"这件事应当还在。挂在**拥有 SkinnedMeshComponent 的那个
// 实体**上（玩家 / NPC 都是它）。
//
// 与 InputMap 的分工：InputMap 是**出厂 / 玩家自定义的输入方案**（config/
// input_map.json，全局一份），改它会影响所有角色；本组件是**资产级绑定**
// （这段动画归哪个键），跟着角色走。两者都只是"从键到 clip"的一层映射，
// 真正的判定在 `animation/Locomotion` 的 pollKeyTrigger。
//
// ⚠ 键位存 **GLFW 键码**（`GLFW_KEY_F` = 70），不存字符串：字符串要解析、
//   要处理大小写与别名，而 GLFW 键码在编辑器（ImGui 捕获后换算）与运行时
//   （core::Input）里是同一套数，存它两边零转换。
struct AnimKeyMapEntry {
    std::string clip;   // 目标 clip 名（必须在骨架的 clips 里）
    int key = 0;        // GLFW 键码；0 = 未绑定
};

struct AnimKeyMapComponent {
    std::vector<AnimKeyMapEntry> entries;

    // 强播多久（秒）。0 = 用 clip 自己的时长（播完自动回到 locomotion）。
    // 给了正数 = "按住这段时间"，适合把长循环（呼吸 / 待机变体）当临时
    // 表情用。
    float holdSeconds = 0.0f;

    bool enabled = true;
};

// ---------------- 实体 transform 关键帧（编辑器 Animation 模式）----------------
//
// 和上面的 `AnimatorComponent` **不是一回事**，两个都要有：
//
//   AnimatorComponent  播的是**骨骼动画片段**（导入的 clip / 状态机）。
//                      它动的是 joints，实体自己的 transform 很可能一点不变；
//                      数据来自 `.anim.json` 资产，实体上只存播放状态。
//
//   AnimationClipComponent  动的是**实体自身的 transform**（升降平台、
//                      平移门、旋转的机关）。没有骨架、没有 clip 资产、
//                      不需要蒙皮 —— 就是几组"时刻 → TRS"，直接存在场景里。
//
// 为什么不塞进 AnimatorComponent 里加个 `keys` 字段：这两者的时间轴语义
// 不同（骨骼动画的时间是 clip 内时间，这里的是一段独立的轨道），混在一起
// 之后播放器要判断"这次到底该驱动哪一层"，而 Inspector 上一个组件会同时
// 出现两套互斥的参数。
//
// ⚠ 关键帧是**场景数据**，必须进序列化（`je["animClip"]`）。第一版把
//   它们放在 `AnimationEditor::m_keys` 里，于是存盘再开全没了 —— 那一版的
//   注释还写着"not saved with the scene yet"，这才是真正的缺口。
struct TransformKey {
    float t = 0.0f;
    glm::vec3 position{0.0f};
    glm::vec3 rotation{0.0f};   // 欧拉角（弧度），与 TransformComponent 同序
    glm::vec3 scale{1.0f};
};

struct AnimationClipComponent {
    // 按 t 升序（写入时排序，读档时也排一次 —— 手改 JSON 的顺序不能信）
    std::vector<TransformKey> keys;

    // 时间轴总长（秒）。**不强制等于最后一帧的时刻**：留着尾部空白是常见
    // 做法（"播完停一会儿再循环"），所以它是独立的字段而不是 keys.back().t。
    float duration = 4.0f;
    bool loop = true;

    // 场景一打开就播。编辑器里默认关掉 —— 否则一进场景所有带轨道的物体
    // 都在动，根本没法摆平面。
    bool autoplay = false;

    // ---- 运行时（不参与"权威状态"，但存盘）----
    // 播放头存盘是为了"存盘那一刻播到哪，重开就接在哪"。这跟 AnimatorComponent
    // 的 time 一样。注意 `playing` **不存**：重开场景时是否在播由 autoplay
    // 决定，不该由"上次退出时刚好在播"决定。
    float time = 0.0f;
    bool playing = false;
};

// ---------------- 碰撞体 ----------------
//
// 碰撞体是**独立于渲染网格**的一块凸几何：默认按网格生成（凸包紧紧包住
// 模型 / 胶囊套住最长轴），之后用 W/E/R 手柄单独摆它 —— 这就是"碰撞框
// 可以调，但创建时刚好包裹住物体"的实现方式。
//
// 几何存在**自己的局部空间、且已经按自身中心居中**，位置/旋转/缩放分开
// 存。居中这一步很关键：否则缩放手柄会把碰撞体从实体原点往外拉，而不是
// 绕它自己放大。
//
// 凸包顶点是**派生数据**（由网格顶点经 QuickHull 算出），不进场景 JSON：
// 读盘时按 mesh 重新生成。和网格 / 材质"只存来源、读时重建"是同一条思路。
enum class ColliderShape : int {
    ConvexHull = 0,  // 按网格几何求凸包（QuickHull）
    Capsule = 1,     // 胶囊体（轴 = 碰撞体局部 +Z）
};

struct CollisionComponent {
    ColliderShape shape = ColliderShape::Capsule;

    // 碰撞体相对实体的 TRS（默认 = 刚好包裹物体）
    glm::vec3 position{0.0f};
    glm::vec3 rotation{0.0f};  // 欧拉角（弧度），顺序 X→Y→Z，与 Transform 一致
    glm::vec3 scale{1.0f};

    // 胶囊参数（shape == Capsule 时有效）
    float capsuleRadius = 0.5f;
    float capsuleHalfHeight = 0.5f;  // 圆柱段半高，不含两端半球

    // 凸包顶点（碰撞体局部空间，已居中）。派生数据，见上面的说明。
    std::vector<glm::vec3> hullPoints;
    // 凸包的边（索引进 hullPoints；无向、已去重）。
    // 只有**线框绘制**要用它：凸包的面是三角形，直接画面等于画一团糊，
    // 而画边才是"碰撞框"该有的样子。同样是派生数据。
    std::vector<glm::uvec2> hullEdges;

    // 参与"不能互相穿过"的求解。关掉就是纯触发器 —— 仍然可视化、
    // 仍然能被相机挡住，但不会推开别的物体。
    bool solid = true;

    // 画不画碰撞框线框（Inspector 里可切）。编辑中（W/E/R 调整）时
    // 无论开关都强制显示，否则调整时看不见自己在动什么。
    bool showWireframe = true;

    glm::mat4 localMatrix() const {
        glm::mat4 m(1.0f);
        m = glm::translate(m, position);
        m = glm::rotate(m, rotation.x, glm::vec3(1, 0, 0));
        m = glm::rotate(m, rotation.y, glm::vec3(0, 1, 0));
        m = glm::rotate(m, rotation.z, glm::vec3(0, 0, 1));
        m = glm::scale(m, scale);
        return m;
    }
};

// ---------------- 刚体（R7-1）----------------
//
// CollisionComponent 只描述"有个碰撞体"（给编辑器的碰撞预览 + 位置分离用，
// 没有动力学）。本组件才是"这东西**受物理支配**"：Play 时编辑器会按它给
// 每个实体在 physics::PhysicsWorld 里建一个刚体，每帧把解算出来的变换写回
// TransformComponent；Stop 时整个运行态被丢弃，于是天然回滚。
//
// ⚠ 只有 Play 态参与仿真（与相机/脚本/玩家的处理方式一致）。编辑态摆好的
//   位置永远是"初始条件"，不会被物理改掉 —— 这是 ECS 存档、撤销、序列化
//   全都依赖的前提。

// 刚体的运动类型。名字对应 physics::BodyType。
enum class PhysicsBodyType : int {
    Static = 0,     // 永不动（墙 / 地板），逆质量 = 0
    Kinematic = 1,  // 由速度驱动（平台 / 门），不受重力与冲量影响
    Dynamic = 2,    // 完整动力学
};

// 碰撞形状。Auto = 按实体的 CollisionComponent / 网格包围盒推断，
// 这样"先加网格再加刚体"不用手填尺寸。
enum class PhysicsShapeType : int {
    Auto = 0,
    Sphere = 1,
    Box = 2,
    Capsule = 3,
    ConvexHull = 4,
};

struct RigidBodyComponent {
    PhysicsBodyType bodyType = PhysicsBodyType::Dynamic;
    PhysicsShapeType shape = PhysicsShapeType::Auto;

    // ---- 显式形状尺寸（shape != Auto 时生效）----
    float radius = 0.5f;             // Sphere / Capsule
    float halfHeight = 0.5f;         // Capsule 的圆柱段半高
    glm::vec3 halfExtents{0.5f};     // Box

    // ---- 质量 ----
    // mass <= 0 → 按 density × 体积算（默认路径：改尺寸时质量自动跟着变）。
    float mass = 0.0f;
    float density = 500.0f;

    // ---- 材质 ----
    float staticFriction = 0.6f;
    float dynamicFriction = 0.4f;
    float restitution = 0.0f;        // 弹性：0 = 完全非弹性
    float linearDamping = 0.05f;
    float angularDamping = 0.05f;

    // ---- 行为开关 ----
    bool useGravity = true;
    bool allowSleep = true;

    // ---- 初速度（Play 开始的那一刻施加，随后就交给求解器）----
    glm::vec3 initialVelocity{0.0f};
    glm::vec3 initialAngularVelocity{0.0f};
};

// ---------------- 关节 / 约束（J5，2026-10-27）----------------
//
// 引擎里 `physics::Joint` 早就有了（球窝 / 铰链 / 滑动 / 距离 / 焊死，见
// `physics/Joints.h`），但它**不能直接当组件用**，两个原因：
//   · 它按**刚体槽位下标**寻址（`bodyA/bodyB` 是 uint32）—— 每次 Play 重建
//     物理世界下标都会变，存进场景文件等于存了一堆随机数；
//   · 它有半数字段是求解器的草稿纸（rows[] / 累积冲量 / worldAnchor…），
//     每帧被改写，序列化它们毫无意义、还会把"热启动"状态冻进文件。
//
// 所以这里是**作者侧**的孪生结构：只存"用户配了什么"。
// 另一头用 **guid** 指（不是 EntityId —— 槽位会被复用，见 Entity.h 顶部），
// Play 建世界时由 `physics::ScenePhysics` 翻译成 `physics::Joint`。
//
// ⚠ 自己这一侧永远是 A、被指的那一侧永远是 B。这样"谁绕着谁转"是确定的，
//   不用再存一个"我是 A 还是 B"的方向位。
// ⚠ 双方都必须有 RigidBodyComponent（或 CollisionComponent + 运动学体），
//   否则 Play 时这条关节会被跳过并打一行 WARN —— 静默丢弃是"关节没生效"
//   最常见的现场。
enum class JointKind : int {
    Fixed = 0,     // 焊死：位置与朝向全锁
    Ball = 1,      // 球窝：位置锁、朝向自由（万向节）
    Hinge = 2,     // 铰链：位置锁、只留一个转轴（门 / 轮子 / 摆锤）
    Slider = 3,    // 滑动：位置只留一个轴向、朝向锁（活塞 / 抽屉）
    Distance = 4,  // 距离：两点间距保持（绳子 / 弹簧）
};

// 展示名。**唯一一份** —— Inspector 的类型下拉和 PhysicsPanel 的关节列表
// 都读它。两处各写一份的话，加一种关节时改一个忘一个，就会变成"下拉里叫
// Hinge、列表里叫 Hinge2"，或者更糟：下拉有了新类型、列表下标越界。
// 顺序必须与 enum 一致（同下标）。i18n 在**调用点**过 TR()。
inline constexpr const char* kJointKindNames[] = {"Fixed", "Ball", "Hinge",
                                                  "Slider", "Distance"};
inline constexpr int kJointKindCount =
    static_cast<int>(sizeof(kJointKindNames) / sizeof(kJointKindNames[0]));

inline const char* jointKindName(JointKind k) {
    const int i = static_cast<int>(k);
    return (i >= 0 && i < kJointKindCount) ? kJointKindNames[i] : "?";
}

// 名字 → 枚举（**大小写不敏感**）。
//
// 为什么需要它：脚本里写 `joint(e, o, "hinge")` 是小写肌肉记忆，而场景
// JSON / Inspector 显示的是 "Hinge"。两处各自 `if (name == "Hinge")` 之类
// 的实现迟早对不上（一个认小写一个不认），所以只留这一份。
//
// ⚠ 返回 false = 名字不认识。调用方**必须报错**，不能"认不出就当成
//   Hinge" —— 那会让 `joint(e, o, "hing")`（少个 e）变成一条铰链，
//   而用户在脚本里看到的是"配了个不存在的类型却成功了"。
inline bool parseJointKind(const char* name, JointKind& out) {
    if (!name || !*name) return false;
    char lower[16] = {0};
    int n = 0;
    for (const char* p = name; *p && n < 15; ++p, ++n) {
        const char c = *p;
        lower[n] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    for (int i = 0; i < kJointKindCount; ++i) {
        char want[16] = {0};
        int m = 0;
        for (const char* p = kJointKindNames[i]; *p && m < 15; ++p, ++m) {
            const char c = *p;
            want[m] =
                (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }
        if (n == m) {
            bool same = true;
            for (int k = 0; k < n; ++k) {
                if (lower[k] != want[k]) { same = false; break; }
            }
            if (same) {
                out = static_cast<JointKind>(i);
                return true;
            }
        }
    }
    return false;
}

struct JointComponent {
    JointKind kind = JointKind::Hinge;
    // 另一端的实体 guid。0 = 还没选（Inspector 里显示"未指定"，Play 时跳过）。
    EntityGuid target = kInvalidGuid;

    // 锚点：各自体的**局部空间**。用局部量而不是世界量，是因为物体动了之后
    // 锚点要跟着动 —— 世界量会让关节"粘在原地"（physics::Joint 同一个理由）。
    glm::vec3 anchorSelf{0.0f};
    glm::vec3 anchorTarget{0.0f};

    // 铰链 / 滑动的轴（**自己这一侧**的局部空间）。Z-up 引擎里默认绕 Z 转，
    // 也就是"门轴竖直"这件事最常被用到。
    glm::vec3 axis{0.0f, 0.0f, 1.0f};

    // 距离关节的目标间距（米）。kind != Distance 时忽略。
    float distance = 1.0f;

    // ---- 限位（铰链 = 弧度 / 滑动 = 米）----
    bool useLimit = false;
    float lowerLimit = 0.0f;
    float upperLimit = 0.0f;

    // ---- 马达（铰链 = 角速度 rad/s / 滑动 = 线速度 m/s）----
    bool useMotor = false;
    float motorSpeed = 0.0f;
    float maxMotorForce = 0.0f;

    // 关掉 = 保留配置但 Play 时不建这条关节。
    // 为什么需要：搭一条链条要 5 条关节，调试时想一条条开 —— 没有这个开关
    // 就只能删了再加回来，锚点全丢。
    bool enabled = true;
};


// ---------------- 角色控制器（G07）----------------
//
// 与 RigidBodyComponent 的 Dynamic 体是**两种东西**：
//   · 刚体：被力/冲量驱动，台阶会卡、斜坡会滑 —— 适合箱子、碎块
//   · 角色：位置由 physics::stepCharacter 直接决定（运动学），能迈台阶、
//     能贴地、不会反弹 —— 适合玩家 / NPC
//
// ⚠ 与 PlayerComponent 的关系：PlayerComponent 是编辑器 Play 态那套"便携
//   移动"（它有自己的 WASD 代码路径）。两者**互斥**；同时挂时角色控制器
//   优先（Inspector 里会提示）。
struct CharacterControllerComponent {
    // 尺寸：position 是胶囊**中心**，总高 = 2 × (halfHeight + radius)
    float radius = 0.35f;
    float halfHeight = 0.55f;

    // 行走
    float stepHeight = 0.35f;
    float slopeLimitDeg = 46.0f;
    bool groundSnap = true;
    float groundSnapDistance = 0.30f;

    // 运动
    float gravityScale = 1.0f;
    float maxSpeed = 4.5f;
    float sprintMultiplier = 2.0f;
    // 0.70 m 的跳跃高度 / 0.75 s 滞空（= Jump 那段 clip 的时长）。
    float jumpSpeed = 3.7f;
    float acceleration = 40.0f;
    float airControl = 0.45f;
    float turnSpeed = 12.0f;      // 转身插值速度（1/s）
    float pushStrength = 1.0f;

    bool enabled = true;

    // ---- 运行态（不序列化）----
    glm::vec3 velocity{0.0f};
    glm::vec3 position{0.0f};     // 胶囊中心（每帧由控制器写回）
    float bodyYaw = 0.0f;         // 当前朝向（平滑转身用）
    bool onGround = false;
    float groundNormalZ = 1.0f;
    bool started = false;         // 本轮 Play 的第一帧（初始化 bodyYaw）
};

// ---------------- 导航代理（C8）----------------
//
// 一个实体"会寻路走路"。语义刻意做得**极窄**：
//   · 它只负责"朝 target 走"，不负责决策（打谁、去哪由脚本/行为树决定）；
//   · 它不接管物理：有 `CharacterControllerComponent` 时仍然由那一套推胶囊
//     （见 docs/navigation.md §4 的两条路），没有就**直接写 Transform**
//     （kinematic，适合 NPC/巡逻兵/棋盘单位）。
//   · 它不存网格：网格住在 `nav::NavSystem`（全局一份，换场景才重烘）。
//
// ⚠ `goal` 是**序列化**的（关卡作者摆好巡逻点就能直接跑），
//   `path` / `next` / `repathTimer` 是**运行态**（不进存档、不进场景文件）。
//   把 path 存下来会让"读档后沿着上一次的路径走"，而那时世界已经变了。
struct NavAgentComponent {
    // ---- 运动 ----
    float speed = 2.0f;            // m/s
    float turnSpeed = 8.0f;        // 转身插值（1/s），0 = 立刻转向
    float arriveDist = 0.30f;      // 到点判定（米）；太小会绕着目标打转
    float repathInterval = 0.5f;   // 重新求路的最小间隔（秒）
    // ⚠ 这个间隔不是性能优化，是**防抖**：目标每帧微动（追玩家）时，
    //   不设下限会每帧跑一次 A*，几十个代理就是每帧几毫秒的纯浪费。

    // ---- 行为 ----
    bool enabled = true;
    bool faceMoveDir = true;       // 朝着移动方向转身（关掉 = 保持朝向，如侧步）
    bool smooth = true;            // 路径做视线平滑（关掉能看到 A* 的锯齿）
    // 进场景/读档就朝 `goal` 走，不用等脚本喊。巡逻兵用这个最省事。
    bool autoStart = false;

    // ---- 目标（序列化）----
    glm::vec3 goal{0.0f};
    bool hasGoal = false;

    // ---- 运行态（**不序列化**）----
    std::vector<glm::vec3> path;
    std::size_t next = 0;
    float repathTimer = 0.0f;
    bool reached = false;          // 上一帧是否已经到点（脚本 navArrived 用）
    bool failed = false;           // 上一轮求路失败（没有网格 / 目标不可达）
    int lastExpanded = 0;          // 上次 A* 展开节点数（调参/用例判据）
};

// ---------------- 触发体（G08）----------------
//
// 挂在**已经有 CollisionComponent** 的实体上：那个碰撞体的几何就是触发
// 体积。语义与 `CollisionComponent::solid=false` 的区别是**有没有事件**：
//   · solid=false       —— 只可视化、不推开、不报事件
//   · TriggerComponent  —— 不推开，但每帧产出 Enter / Stay / Exit
//
// 为什么要一个独立组件而不是复用 solid 标志：事件是有成本的（每帧对每个
// 触发体做一次重叠测试），必须能"只为真的需要事件的体积付这笔钱"。
struct TriggerComponent {
    bool enabled = true;
    // 只报告带这些层的实体（位掩码，0xFFFFFFFF = 全收）。
    unsigned mask = 0xFFFFFFFFu;
    // Stay 事件每帧都派发是有意义的（"站在火里持续掉血"），但它也是
    // 事件量的主要来源 —— 不需要时可以关掉，只留 Enter / Exit。
    bool reportStay = true;
};

// ---------------- 物理材质（G08）----------------
//
// 与 RigidBodyComponent 里那四个字段的关系：本组件是**覆盖层**。
// 没有它 → 行为与 G08 之前逐字段相同（这是硬约束：既有物理用例的轨迹
// 一位都不许变）；有它 → 用这里的值。
//
// 为什么拆出来而不是从 RigidBody 里删字段：摩擦/弹性属于"表面属性"，
// 一个箱子换材质不该动它的质量与初速度；而 RigidBody 的生命周期更长
//（Play 开始时就烘成 physics::RigidBody 了）。覆盖层的写法让两者解耦，
// 又不用改任何既有场景。
struct PhysicsMaterialComponent {
    float staticFriction = 0.6f;
    float dynamicFriction = 0.4f;
    float restitution = 0.0f;
    float density = 500.0f;
    // ⚠ 这里**没有** restitutionThreshold：弹性速度阈值是
    //   physics::Settings 上的**世界级**参数（Solver 用它统一判断"这一下
    //   算不算撞"），按物体分开需要改求解器契约。别在这儿放一个吃不到的
    //   字段 —— "界面上能调、实际没接线"比没有更糟。
};

// ---------------- 相机组件（G09）----------------
//
// 一台相机 = 一个实体 + 本组件。`scene::Camera` 仍是**渲染用的那一台**；
// 本组件决定"谁来当它、怎么摆"。
//
// 优先级：每帧挑 priority 最大的启用相机。同分时取**实体 id 较小**的
//（确定性：不能因为遍历顺序变了就换镜头）。
//
// ⚠ 两种用法，别混：
//   · **跟随相机（第三人称）** → 挂在**角色实体**上（与
//     CharacterControllerComponent 同一个实体）。姿态由 PlayerController
//     算好交给 CameraSystem；本组件的 fov / 跟随参数就是给它的。
//   · **固定机位（过场 / 备用镜头）** → 独立实体，位置与朝向取它的世界
//     矩阵，fov 取本组件（见 CameraSystem::poseFromEntity）。
//
// ⚠ 这里**故意没有** nearClip / farClip / orthographic / orthoHeight /
//   damping：渲染端目前用的是全局近远平面（改它要动投影矩阵与深度精度，
//   near 一变所有像素断言都得重定），正交相机则整条渲染路径都还没写。
//   "界面上能调、实际没接线"比没有更糟 —— 等真接线时再加回来。
struct CameraComponent {
    float fov = 45.0f;

    int priority = 0;
    bool enabled = true;

    // ---- 跟随（运行态 PlayerController 也用它）----
    // 注视点相对**胶囊中心**。0.76 ≈ 头顶往下 0.14（1.8 m 高的胶囊）。
    // ⚠ 是相对胶囊中心、不是相对实体原点（原点在脚底）：跟随相机每帧
    //   拿的是物理状态里的胶囊中心，少一次换算是少一处错。
    glm::vec3 targetOffset{0.0f, 0.0f, 0.76f};
    float distance = 4.0f;                      // 第三人称臂长
    float minDistance = 0.6f;
    bool collideWithWorld = true;                // 臂长遇墙缩短

    // ---- 震动（**默认 0 = 关**：关掉时相机状态逐位不变）----
    float shakeAmplitude = 0.0f;   // 米
    float shakeFrequency = 24.0f;  // Hz
    // 运行态：外部通过 CameraSystem::addShake() 累加，随时间衰减
    float trauma = 0.0f;

    // ================================================================
    // 运镜体系（2026-10-30）
    // ================================================================
    //
    // 分两组，**语义完全不同**，别混着调：
    //   · 镜头（lens）：这台相机"是什么"—— 焦距、画幅、离轴、裁剪、景深。
    //     不动位置也不动朝向，换一台相机才换镜头。
    //   · rig：这台相机"怎么被开着"—— 注视目标、阻尼、手持。
    //     它是**每帧求值**的，不是关键帧。
    //
    // ⚠⚠ 所有新字段的默认值都必须让 `CameraSystem::apply` 走回老分支，
    //   且 `cameraComponentToJson` 在默认值下**一个键都不多写** ——
    //   否则场景文件多几行、`sceneHash` 跟着变，G16 的存档兼容断言全红。

    // ---- 镜头（焦距优先于 fov）----
    // `focal > 0` 时视场角由 `focalToFovY(focal, sensorHeight)` 算出来，
    // **覆盖** fov（含关键帧给的 fov）。0 = 不用焦距，照旧读 fov。
    // 为什么要这个开关而不是"统一用焦距"：时间轴上的变焦镜头（Dolly Zoom）
    // 本来就是给 fov 打关键帧的，装一个定焦镜头还要反算焦距纯属折腾。
    float focal = 0.0f;           // mm
    float sensorHeight = 24.0f;   // mm（全画幅 36×24；S35 ≈ 24.9×18.7）
    // 离轴偏移（传感器比例，0.1 = 成像中心挪 10%）。建筑摄影用。
    float shiftX = 0.0f;
    float shiftY = 0.0f;
    // 相机自身倾角（**度**）。与 `CameraPose::roll`（弧度）是同一个量，
    // 这里存度是因为它要进面板与 JSON —— 与 fov 同一个惯例。
    float rollDeg = 0.0f;

    // 近 / 远裁剪面。**0 = 用全局默认**（引擎默认 0.1/200，编辑器视口另一套）。
    // ⚠ 这个字段只在 >0 时生效：直接写 0 会把相机废掉（near=0 的投影矩阵
    //   是奇异的），而"0 表示不设"比"0 表示无穷近"更安全。
    float clipNear = 0.0f;
    float clipFar = 0.0f;

    // ---- 快门角（运动模糊，度）----
    // 0 = 关（不动全局的 `CameraEffectSettings::motionBlur`）。
    // 180° = 半个帧的曝光 = 电影标准 "180 degree rule"，映射到强度 1.0。
    // ⚠ 单位是**度**，不是 Blender 那种"帧数"：两者差一个 fps 因子，而
    //   本项目里 fps 是可变的（编辑器能跑 144），用帧数存会让同一个镜头
    //   在玩家机器上时快时慢。
    float shutterAngle = 0.0f;

    // ---- 快门**开窗位置**（-1 .. +1）----
    // 快门角决定"曝光窗多长"，这一项决定"窗摆在帧的哪一段"：
    //   -1 = 帧末开窗（只糊来路，画面的拖尾在运动**前方**）
    //    0 = 居中（默认，与没有这一项时的画面逐像素一致）
    //   +1 = 帧首开窗（只糊去路）
    // ⚠ 只有 `shutterAngle > 0` 时才有意义 —— 没有曝光就没有窗。
    float shutterPosition = 0.0f;

    // ---- rig：跟随路径（Follow Path）----
    // 存路径**实体**的 guid（那台实体挂 `CameraPathComponent`）。0 = 不走路径。
    // ⚠ 路径与关键帧同时存在时，**路径赢**（位置被覆盖）—— 这是 Blender
    //   Follow Path 约束叠加在关键帧上的同一种语义，也让"先用关键帧摆好、
    //   再挂路径"这种常见流程有一个确定的答案。要两段混着用，就分两台相机。
    std::uint64_t pathGuid = 0;

    // ---- rig：注视目标（Track To）----
    // 存 **guid** 而不是 `ecs::Entity`：实体下标在 World 池子里是
    // swap-and-pop 的（G16 那条），存下标会在别人销毁之后指向另一台机器。
    // 0 = 不跟（相机朝向完全由关键帧 / PlayerController 决定）。
    std::uint64_t lookTargetGuid = 0;
    // 阻尼（秒）：0 = 硬跟（镜头瞬间对准），0.3 = 跟人视线时那种"稍微迟一点"。
    // ⚠ 实现是**指数逼近**（每帧向目标插 `1−exp(−dt/τ)`），不是线性插值 ——
    //   线性插值的结果会随帧率变（30fps 和 120fps 跟出来的轨迹不同）。
    float lookDamping = 0.35f;

    // ---- rig：手持（常驻微抖，与震动是两回事）----
    // `handheldDeg = 0` → 关，且**逐位不影响相机**。
    float handheldDeg = 0.0f;      // 振幅（度）
    float handheldHz = 1.6f;       // 主频（Hz）
    float handheldSeed = 0.0f;     // 相位种子：多机位不该同步抖
    float handheldPosM = 0.0f;     // 位置抖动（米），默认 0 = 只抖朝向

    // ---- 景深（喂 render::CameraEffectSettings，由宿主读出后应用）----
    // ⚠ 本组件**不**持有渲染设置：`CameraSystem` 不认识 render 层（那是
    //   一条单向依赖）。宿主（runtime / editor）每帧读这几个字段再写进
    //   `CameraEffectSettings`，这样"景深"既跟着相机走，又不让 ecs 反过来
    //   依赖渲染。
    bool dofEnabled = false;
    float fStop = 2.8f;
    float focusDistance = 6.0f;    // 米（没有 focus 目标时用）
    std::uint64_t focusGuid = 0;   // 自动对焦目标；0 = 用 focusDistance
};

// ---------------- 运镜路径（Follow Path，2026-10-30）----------------
//
// 一条**独立的实体**上挂这个组件，相机用 `CameraComponent::pathGuid` 指过来。
// 为什么不把点位直接塞进 CameraComponent：
//   · 一条路径常被多台相机共用（正打 / 反打 / 俯拍同一条轨迹）；
//   · 路径要能在场景树里点选、拖拽、单独打关键帧 —— 塞进相机组件之后
//     "选中路径"这件事就不存在了；
//   · 相机组件的体积直接决定 `scene.save` 的行数，而 99% 的相机不走路径。
//
// ⚠ 点位是**世界坐标**（不乘路径实体自己的 Transform）。理由：路径是
//   "空间里的一个形状"，挂在一个会动的父节点下会得到"路径跟着物体跑、
//   摄影机追着物体"这种看着对但完全不是要的东西。要那样做请给路径实体
//   自己打关键帧。
struct CameraPathComponent {
    std::vector<glm::vec3> points;

    // 闭合：最后一段回到第一个点（环绕镜头 / 巡游）。开放路径到端点就停住
    // （不是弹回起点 —— 弹回会让"落幅"那一下变成跳切）。
    bool closed = false;

    // 弧长比例 0..1。`speed == 0` 时由它**直接**决定位置（面板拖滑块 = 手
    // 动推镜头，作者靠这个找构图）。
    float progress = 0.0f;

    // 每秒前进的弧长比例（1 = 1 秒走完全程，0.25 = 4 秒）。
    // ⚠ 用它的时候 `progress` 变成**相位起点**，运行时间由 CameraSystem 的
    //   时钟累计 —— 于是"同一时刻求值必然同一结果"，时间轴拖回去也对得上。
    float speed = 0.0f;

    // 朝向跟切线（Blender 的 Follow Curve）。关掉 = 只借位置，朝向仍归
    // 关键帧 / Track To 管（"沿路径横移、始终看主体"就靠这一条）。
    bool lookAlong = true;

    // 朝向额外偏转（度）。沿切线看时镜头常常要"稍微往里拧一点"才对准主体；
    // 正 = 向右转（与 `CameraPose::yaw` 同一符号）。
    float yawOffsetDeg = 0.0f;
};

struct VisibilityComponent {
    bool visible = true;      // 参与主渲染
    bool castShadow = true;   // 参与阴影贴图渲染

    // ---- 藏起来之后还要不要影子（UE 的 `bCastHiddenShadow`）----
    //
    // 第一人称把身体藏掉（`bOwnerNoSee`）之后，如果影子也跟着没了，低头
    // 就是干干净净一片地 —— 玩家会觉得自己是台悬浮摄像机。UE 的第一人称
    // 模板给 Mesh1P 打开的就是这个位，本引擎照抄。
    //
    // ⚠ 默认 **false**，而且只有 `visible == false` 时才有意义：老场景
    //   （没有这个字段）的 `visible=true` 实体行为逐位不变；关掉"隐藏身体"
    //   时它也不起作用 —— 所以"没配过 = 基线不动"这条硬约束成立。
    bool castShadowHidden = false;
};

// ---------------- 延迟贴花（DBuffer，R4-4）----------------
//
// 贴花 = 一个**盒体体积** + 两张贴图。渲染时画的是盒体几何（单位立方体 ×
// 世界矩阵），但片元不采盒体自己的表面，而是：
//   ① 从深度图 texelFetch 重建该像素的**场景表面世界坐标**；
//   ② 乘 worldToLocal 投到贴花局部空间；
//   ③ 落在单位立方体内 → 采样贴花贴图，结果写进 DBuffer（三张：反照率 /
//      世界法线 / 粗糙度-金属度），再由前向 Pass 按 coverage 混合进去。
//
// 为什么绕这一圈而不干脆把贴图画在盒体表面上：贴花要"贴着"任意形状的
// 表面（地面标记 / 弹孔 / 墙上的涂鸦），贴着盒体面只能得到一个悬空的方盒。
// 这个 pass 也没有深度附件 —— 遮挡关系完全由"重建出的场景点是否在盒内"
// 决定（见 DecalBuffer 的说明）。
//
// 位置 / 朝向 / 尺寸都取自实体的 TransformComponent：
//   · position / rotation → 盒体中心与朝向
//   · scale × size         → 盒体的三个半轴长度
// 于是"移动贴花"与"移动物体"共用同一套机制（含父链累乘、撤销、序列化）。
struct DecalComponent {
    // 盒体尺寸（米，沿**实体局部轴**）。默认 1 m 立方体。
    glm::vec3 size{1.0f, 1.0f, 1.0f};
    // 不透明度：乘在贴花 albedo 的 alpha 上，也就是 DBuffer 里 coverage
    // 的上限。0 = 完全看不见（但 pass 照跑，用于对照实验）。
    float opacity = 1.0f;

    // 贴花颜色 = albedo.rgb × tint。让同一张贴图能当多种标记用。
    glm::vec3 tint{1.0f};

    // 贴花自己的 PBR 参数。**覆盖**被贴表面的对应量（按 coverage 加权）：
    // 弹孔该比周围墙面更粗糙、油渍该更有金属感，都靠它。
    float roughness = 0.7f;
    float metallic = 0.0f;
    // 法线强度：0 = 贴花不影响法线（只用场景几何法线），1 = 贴图原样。
    float normalScale = 1.0f;

    // 距离淡出（米，相机到**贴花中心**的距离）。
    // fadeEnd <= fadeStart 时这一路关闭（默认关闭 = 不做距离淡出）。
    float fadeStart = 0.0f;
    float fadeEnd = 0.0f;

    // 边缘软淡出（占半轴的比例：0 = 硬边，0.15 = 最后 15% 逐渐透明）。
    // 硬边会在盒体边界上留下一条可见的直线接缝。
    float edgeFade = 0.15f;

    bool enabled = true;

    // 贴图。为空时用缺省值（albedo → 白、normal → 平坦法线），
    // 也就是"只有一个纯色方块"，仍然是个能用的贴花。
    //   albedo —— 颜色贴图（srgb=true）
    //   normal —— 切线空间法线（srgb=false）
    assets::Texture* albedo = nullptr;
    assets::Texture* normal = nullptr;
};

// ---------------- 玩家（运行态由 WASD + 鼠标驱动）----------------
//
// Player 实体 = 玩家的"脚"。它的子级是模型的 SubMesh（`instantiateModel`
// 建的），蒙皮组件挂在玩家自己身上。
//
// 相机语义（对齐 UE5 的 FirstPerson / ThirdPerson 模板）：
//   第一人称 —— 鼠标 = 转动**视野**（yaw/pitch），WASD 沿视线走，
//               相机**挂在骨架头骨上**（`character::resolveEye`），
//               自己的身体 `bOwnerNoSee`、影子照旧（`bCastHiddenShadow`）；
//   第三人称 —— 鼠标 = **环绕角色**的轨道相机（camYaw/camPitch），
//               WASD 沿相机朝向走、角色平滑转身朝移动方向。
//
// ⚠ 两套口径的换算**只有一份**：`engine/character/ViewRig.h`。
//   以前编辑器 Play 与运行时各写一套，症状是"第一人称相机不在眼睛里"
//   与"按 W 往镜头的反方向走"——两者都只在一边错，日志里一条都看不出来。
enum class PlayerMode : int { FirstPerson = 0, ThirdPerson = 1 };

struct PlayerComponent {
    PlayerMode mode = PlayerMode::FirstPerson;

    float eyeHeight = 1.7f;     // 第一人称眼睛离"脚"的高度（**没有头骨时的兜底**）

    // ================================================================
    // 视角装配（2026-11-06，对齐 UE5 的 FirstPerson / ThirdPerson 模板）
    // ================================================================
    //
    // 在这组字段之前，"第一人称"其实只是一句 `mode = FirstPerson`：
    // 眼睛在"脚 + 1.7 m"（与角色实际身高无关）、身体**根本不建**、
    // 换视角是一帧硬切。UE 的做法是：眼位挂在骨架的**头骨**上
    // （`FirstPersonCamera` 绑 Mesh1P 的 socket）、身体照常存在但
    // `bOwnerNoSee`、换视角走 `SetViewTargetWithBlend`。
    //
    // ⚠ 全部默认值 = "引擎出厂手感"，且**旧场景文件里不会多出任何键**
    //   （序列化只写非默认值，见 SceneSerializer 的 `player` 块）。
    //   少写一个键 → `sceneHash` 不变 → G16 的存档兼容断言不会红。

    // 眼位骨名。空 = 不用骨骼（= 老行为，脚 + eyeHeight）。
    // 匹配规则是 `assets::kJointMatchDefault`（不分大小写 + 允许包含 +
    // 跳过 `*_end/_tip` 末端辅助骨），所以 `head` 能命中
    // `mixamorig:Head` / `Head` / `Bip01 Head`。
    std::string eyeBone = "head";

    // 眼位微调（**玩家局部**，米）。默认往后上方 2 cm 是给"身体可见的
    // 第一人称"留的余量：相机贴在头骨原点上会看到口腔内侧。
    // 藏掉身体时它几乎不起作用（0.02 m 在 1.66 m 高的眼位上无感）。
    glm::vec3 eyeOffset{0.0f, 0.0f, 0.02f};

    // 第一人称视场角（度）。UE5 FirstPerson 模板是 90；这里给 80 ——
    // 同样的转身速度下 90° 的横向拉伸更明显（边角上的人脸会变形），
    // 80 是"看得见手边的同时不畸变"的常见折中。
    float fovFirst = 80.0f;
    // 第三人称视场角。**0 = 不接管**，用 `CameraComponent::fov`
    // （老场景就是这么配的；写死一个数会让作者调过的镜头被覆盖）。
    float fovThird = 0.0f;

    // 第一人称是否藏掉自己的身体（UE 的 `bOwnerNoSee`）。
    // 关掉 = "看得见自己的身体"（VR 风格），此时 eyeOffset 必须往外推，
    // 否则相机在颅骨里。
    bool hideBodyFirstPerson = true;
    // 藏起来之后影子还要不要（UE 的 `bCastHiddenShadow`）。见
    // `VisibilityComponent::castShadowHidden`。
    bool bodyShadowWhenHidden = true;

    // 换视角的镜头过渡时长（秒）。0 = 硬切。
    // 0.22 s 是"能感觉到顺"与"不觉得反应慢"的交界（与 Locomotion 的
    // `blendSeconds = 0.20` 同一档，两处过渡的手感因此一致）。
    float viewBlendSeconds = 0.22f;

    // 眼位阻尼时间常数（秒），0 = 硬跟。第一人称镜头跟着头骨走时，
    // 呼吸 / 迈步 / 眨眼都会让画面微抖；0.045 s 刚好把抖压下去，
    // 又不至于"转头慢半拍"。
    float eyeLagSeconds = 0.045f;

    // ================================================================
    // 朝向口径（2026-11-06）：UE 的 `bOrientRotationToMovement` 与
    // `bUseControllerRotationYaw` 是**互斥**的两条路，按视角切换。
    // ================================================================
    //
    // UE5 的两个模板各用一条：
    //   · ThirdPerson —— `bOrientRotationToMovement = true`，
    //     `RotationRate = (0, 500, 0)`：身体朝着**移动方向**转，镜头
    //     独立绕圈。按 S 后退时人转身往回走。
    //   · FirstPerson —— `bOrientRotationToMovement = false` +
    //     `bUseControllerRotationYaw = true`：身体锁在**控制器的 yaw** 上。
    //     侧步时人横着挪，身体不转 —— 因为眼睛（= 相机）就在头上，
    //     身体一转，头骨 socket 就横移，画面会跟着甩一下。
    //
    // 这条位**不是手感偏好，是正确性**：第一人称如果按移动方向转身，
    // 侧步 / 后退时眼位会绕身体中线转圈。实测 1.8 m 的人、头骨半径
    // 0.09 m，侧步时眼位横移 0.09 m 再配 80° 视场，画面里近景会明显
    // 平移一次 —— 那是"第一人称晃"的一个真实来源，与阻尼无关。
    //
    // 旧场景没有这个键 → 默认 true（第三人称的语义）。老工程多数是
    // 第三人称，且第一人称那批本来就该重新点一次视角。
    bool orientToMovement = true;
    // 朝移动方向转身时的角速度上限（度/秒）。UE ThirdPerson 模板是 500。
    // 0 = 用 `CharacterControllerComponent::turnSpeed`（指数插值）。
    float rotationRateDeg = 500.0f;

    float moveSpeed = 3.0f;     // m/s（按住鼠标右键 ×sprintMultiplier）
    float lookSpeed = 0.0025f;  // 鼠标灵敏度：弧度/像素

    // 冲刺倍率。出厂 2.0（与 CharacterControllerComponent 同名字段一致的
    // 手感）。编辑器 Play 态没有物理世界，走的是下面 hand-rolled 的那条
    // 抛物线；它读这个值，所以两边"按住右键跑多快"由同一份数据决定。
    float sprintMultiplier = 2.0f;

    // 跳跃初速（m/s，**正 Z**）。0.70 m 的跳跃高度对应 3.7 m/s
    // （h = v²/2g），这也是 Jump 那段 clip 的时长所对齐的滞空时间（0.75 s）。
    // 编辑器 Play 用；运行时用 CharacterControllerComponent::jumpSpeed。
    float jumpSpeed = 3.7f;

    // **视线仰角**：弧度，**正 = 抬头**（鼠标往上 → 抬头，两种模式一致）。
    // yaw 与 Camera 同约定：yaw=0 朝 +X，yaw 增大向右转。
    float yaw = 0.0f;
    float pitch = 0.0f;

    // 第三人称轨道相机（轨道方位角复用上面的 yaw）。Camera 的 pitch 是
    // "相机在目标上方的俯视角"，与视线仰角**反号**，所以驱动相机时传
    // -pitch（见 EditorApp::runPlayers）。创建第三人称玩家时 pitch 初始
    // 给 -0.35 → 视线略微向下 → 相机落在角色上方俯视。
    float camDistance = 3.5f;   // 相机离角色（注视点）的距离
    float turnSpeed = 12.0f;    // 角色朝移动方向转身的插值速度（1/s）

    // ---- 运行态派生状态（不序列化）----
    float walkPhase = 0.0f;     // 四肢摆动相位
    float bodyYaw = 0.0f;       // 第三人称角色当前朝向（平滑转身用）
    bool  started = false;      // 本轮 Play 的第一帧（初始化 bodyYaw 等）

    // ---- 跳跃的竖直运动（编辑器 Play 用，不序列化）----
    //
    // 运行时那条链的竖直速度在 `physics::CharacterState` 里，由
    // `physics::stepCharacter` 积分；编辑器 Play **没有** PlayerController
    // （那是 runtime 的概念），所以这里自带一份。常量全部取自
    // `physics::kGravity` 与上面的 jumpSpeed，不会出现"编辑器跳得不一样"。
    float velocityZ = 0.0f;
    bool  onGround = true;

    // ================================================================
    // 风帆滑翔艇（星蚀浮岛，2026-12-16）
    // ================================================================
    // 开启后 PlayerController 走 flight::stepFlight 的飞行物理，而不是地面
    // 胶囊控制器。缺省 false → 四种既有游戏类型逐位不变。序列化只写非默认
    // 值（见 SceneSerializer 的 player 块），老场景文件逐字节不变。
    bool flightEnabled = false;
    flight::FlightConfig flight;
    // 解锁门旗标名。空 = 开局即能飞；非空 = 该旗标非 0 才允许起飞
    // （progression：发现浮岛 → 收集星晶 → 解锁滑翔 → 抵达更高岛）。
    std::string flightUnlockFlag;
};

// 第三人称小人的肢体标记：运行态 walk 动画按 kind 摆动对应的肢体。
// 部件本体就是普通实体（网格 + 材质 + 父子变换），序列化天然支持。
struct PlayerLimbComponent {
    enum Kind : int { Body = 0, Head = 1, ArmL = 2, ArmR = 3,
                      LegL = 4, LegR = 5 };
    int kind = Body;
};

// ---------------- 编辑器锁定（纯标记）----------------
// 上锁的实体：**视口点选会跳过它**，选中了也不给变换手柄 —— 也就是
// "看得见、但动不了"。
//
// 引擎自带的**地面**就是靠它固定住的：地面 + 栅格是编辑器的参照物，
// 不该被平移 / 缩放 / 旋转（用户明确要求），否则"参考系"本身就会跑掉。
//
// 只影响编辑器交互：渲染、脚本、将来的物理都不看它。
struct LockedComponent {};

// ---------------- 特效宿主（P1-2）----------------
//
// `fx::EffectService` 为了**不反复增删实体**（踩资源生命周期铁律），
// 会在场景里预先建一批"特效宿主"，每个挂一个 `ParticleEmitterComponent`，
// 靠改参数来"播/静音"。这些实体：
//   · 是**运行时派生对象**，不是作者放的 → 不进场景文件、也不进存档
//     （存进去之后读档会多出 N 个空发射器，而玩家根本没放它们）
//   · 由 EffectService 管生死，别的地方不该删
//
// 所以需要一个标记。序列化那一侧看到它就直接跳过（两处：
// `entityToJsonImpl` 的 includeEmpty=false / true 都跳过）。
//
// ⚠ 标记必须放在 `ecs/` 而不是 `fx/`：`fx/EffectAsset.h` 已经 include
//   了本文件，把标记放 fx 会造成头文件循环。
struct FxHostComponent {
    int slot = -1;   // 对应 EffectService 池里的第几个槽（-1 = 未分配）
};

// ---------------- 光照 ----------------
struct DirectionalLightComponent {
    glm::vec3 direction{-0.5f, -1.0f, -0.3f};  // 传播方向（指向被照物）
    glm::vec3 color{1.0f, 0.98f, 0.95f};
    float intensity = 1.0f;
    bool castsShadow = true;
    // 程序化环境光（环境 IBL 近似）的强度倍率。
    // 室内场景把它压到 0.1~0.3，局部光源才有存在感；
    // 室外开阔场景保持 1.0。
    float ambientScale = 1.0f;
};

// ---------------- 局部光源（分簇前向渲染用）----------------
// 刻意**不**存位置：位置取自实体 TransformComponent 的世界矩阵平移。
// 这样"移动灯"和"移动物体"共用同一套机制（含父链累乘），
// 动画、序列化都不用为灯单独开一条路。
//
// intensity 是 HDR 光强（可以远大于 1）：
// 距离衰减 d² 会把它压下来，室内点光常用 5~50 这个量级。
// range 必须尽量贴合真实影响范围 —— 分簇剔除的效果完全取决于它。

struct PointLightComponent {
    glm::vec3 color{1.0f, 0.95f, 0.88f};
    float intensity = 12.0f;
    float range = 5.0f;  // 影响半径（超过这个距离贡献为 0）
    bool enabled = true;
    // 是否投射阴影。**默认关**：点光要走立方体贴图的 6 个面，
    // 一层 1024² 的深度图 × 6，是聚光灯的 6 倍代价。想要影子
    // 的室内点光手动打开即可（层预算见 render::kMaxLocalShadowLayers）。
    bool castsShadow = false;
};

struct SpotLightComponent {
    glm::vec3 color{1.0f, 0.96f, 0.90f};
    float intensity = 30.0f;
    float range = 9.0f;
    glm::vec3 direction{0.0f, -1.0f, 0.0f};  // 传播方向（从灯指向被照物）
    float innerAngle = 0.28f;  // 内锥半角（弧度）：此角度内全亮
    float outerAngle = 0.52f;  // 外锥半角（弧度）：此角度外为 0
    bool enabled = true;
    // 射灯只占 **1 层**（沿锥轴的透视投影），代价很低，所以默认开
    bool castsShadow = true;

    // ---------------- R3-3 光源修饰 ----------------
    // 三者共享灯的局部正交基（由 direction 定义），所以只有射灯支持。
    //
    // 矩形面光源尺寸（米）。任一为 0 = 点状（默认，= 原行为）。
    // 非 0 时按"矩形发射体"求值：漫反射用最近点、高光用 UE4 式球光
    // 代表点 → 高光变柔、接触处不再过曝。
    float areaWidth = 0.0f;
    float areaHeight = 0.0f;
    // IES 光域网：内建 "ies:narrow" / "ies:wide" / "ies:batwing"，
    // 或运行时加载的 .ies 文件名。空 = 不用。
    std::string iesProfile;
    // light function（投影贴图 / cookie）：内建 "cookie:grid" /
    // "cookie:rings" / "cookie:bars"。空 = 不用。
    std::string lightFunction;
};

// ---------------- 脚本 ----------------
// 一个实体最多挂一个脚本文件（.vks）。
//
// 关键约定：脚本**只在运行态求值** —— 编辑器模式下不执行任何游戏逻辑，
// 这是"编辑态 / 运行态场景分离"的一部分（见 editor/EditorContext）。
// 脚本可以改本实体的 Transform / 灯光 / 材质，改动只发生在运行态副本上，
// 因此 Stop 之后编辑态场景永远是你离开时的样子。
struct ScriptComponent {
    std::string path;          // 脚本路径（相对资产根，或绝对路径）
    bool enabled = true;
    float timeScale = 1.0f;    // 脚本内部 time / dt 的缩放
};

// ---------------- 音频（G14）----------------
//
// ⚠ 组件是**配置**，不是"一个正在播放的声音"（docs/audio_roadmap.md §3.10）。
//   真正的声部活在 `audio::Mixer` 的 64 个槽里，由 `playOnAwake` 申请、
//   播完释放。200 个实体各挂一个 AudioSource 也不会变成 200 路混音。
//
// ⚠ `bus` 用 int 而不是 `audio::BusId`：`ecs` 是叶子层，不应该认识
//   `engine/audio`（反过来更不行）。数值对应 1=Music / 2=SFX / 3=Voice。
struct AudioSourceComponent {
    // 相对资产根的路径（"audio/click.wav"）。空 = 不播。
    std::string clip;

    bool playOnAwake = true;
    bool loop = false;
    // 3D 空间化。关掉 = 增益恒为 volume，与距离无关（2D 音效 / UI 音）。
    bool spatial = true;
    float volume = 1.0f;
    float pitch = 1.0f;
    // 距离衰减参数（公式见 audio/Mixer.h 的 spatialGain）
    float minDist = 1.0f;
    float maxDist = 50.0f;
    float rolloff = 1.0f;
    int bus = 2;           // 1=Music 2=SFX 3=Voice
    // 长音乐用流式（3 s 环形缓冲）；音效一律 false
    bool streaming = false;
};

// 听者标记。挂在相机实体上；**没有就用 `activeScene().camera()`**
// （运行时与编辑器 Play 都成立 —— 那里一定有相机）。
struct AudioListenerComponent {
    bool enabled = true;
};

// ---------------- 反射探针（R5-1）----------------
//
// 一个探针 = 场景里的一个**盒体**（沿实体局部轴）。渲染器从盒体中心把
// 周围环境烘成一张立方体贴图，之后任何落在这个盒体内的表面，其镜面
// 反射都从这张图里取 —— 于是背对窗口的墙/地板/金属球也能反射出屋子
// 里的东西（那是 SSR 按定义做不到的：屏幕里没有的东西它反射不了）。
//
// 盒体尺寸直接复用实体的 Transform（位置 / 旋转 / 缩放）：
//   extents 是**半轴长度**，实体的 scale 会再乘上去（所以把一个探针
//   整体放大就是把它的作用范围放大，与直觉一致）。
struct ReflectionProbeComponent {
    // 盒体半轴（米，沿实体局部轴）。默认 10×10×5 —— 一个房间的尺度。
    // 探针的**作用范围**就是这个盒子：只有盒体内部的表面才会采样它。
    glm::vec3 extents{10.0f, 10.0f, 5.0f};

    // 反射强度倍率。1 = 与 IBL 同强度；0 = 关了（但捕获照做，用于对照）。
    float intensity = 1.0f;

    // 盒投影修正。开（默认）= 把反射方向先打到盒体壁上再采样 ——
    // 贴近单面墙时会得到正确的透视（关掉的话整个房间的反射会被压成
    // 一个方向的天空，贴到平面上像一张贴纸）。
    bool boxProjection = true;

    // 边界混合距离（米）：从盒体边界往里 blend 这么宽的区域里，
    // 探针的权重线性淡出到 0。硬边会在两个相邻探针之间留下可见接缝。
    float blendDistance = 1.0f;

    bool enabled = true;
};

// ---------------- GPU 粒子发射器（R6-1）----------------
//
// 一个发射器 = 场景里的一个**点 / 盒体 / 球 / 锥**，它按 rate 持续
// 往外喷粒子；粒子在 GPU 上模拟（年龄 / 速度 / 重力 / 阻尼 / 曲线），
// 由一个 instanced billboard pass 画出来。
//
// ---- 为什么粒子数据不在组件里 ----
// 组件是"发射器的配置"，不是"粒子"。粒子（位置/速度/年龄）活在
// render::ParticleSystem 的 GPU 池子里，每帧被 compute 推进一步 ——
// 上万颗粒子不可能每帧从 CPU 塞回去（那正是本任务要消掉的瓶颈）。
// 所以这里只有**参数**，没有运行时状态；序列化也只需要存参数。
//
// ---- 位置 / 朝向 ----
// 与贴花 / 探针同一条约定：发射器的位置与朝向直接吃实体的 Transform
// （含父链累乘），所以移动发射器 = 用同一套 gizmo / 撤销 / 层级。
//
// ---- 为什么曲线是 4 个滑条而不是曲线编辑器 ----
// 路线图明确"曲线编辑先用滑条组"。4 个控制点在 t = 0、1/3、2/3、1 处
// 线性插值 —— 足够表达"先大后小""先亮后灭"这两类最常见的形状，
// 而它的存储就是一个 vec4，序列化 / 撤销 / GPU 上传全都是现成的。
// 真正的曲线编辑器（贝塞尔 + 关键帧）留给后续的粒子编辑器任务。
//
// ---- 模块划分照抄 Unity Shuriken ----
// 本组件与 Inspector 面板都按 Unity 的模块切分（Main / Emission / Shape /
// Velocity over Lifetime / Limit Velocity / Force over Lifetime / Color over
// Lifetime / Size over Lifetime / Rotation over Lifetime / Noise / Renderer），
// 这样"在 Unity 里会调粒子的人"打开面板就能直接上手 —— 参数名、单位、
// 分组顺序都刻意对齐。Blender 那边（Emitter / Physics / Render 三大块）
// 的差别主要是曲线编辑体验，本引擎用 4 点滑条曲线 + 渐变色带表达。
//
// ---- 每个模块都有 enabled 开关，默认 = 老行为 ----
// 新增模块全部默认**关**（或默认值等价于"不产生影响"），所以：
//   · 老场景加载进来逐位一致（验收"无粒子组件 = 基线不变"的延伸）；
//   · 冻结帧验证的旧断言全部继续成立。
enum class ParticleShape : int {
    Point = 0,       // 从一个点发射
    Box,             // 在盒体体积内均匀分布
    Sphere,          // 在球体内均匀分布（半径 = shapeRadius）
    Hemisphere,      // 上半球
    Cone,            // 沿实体局部 +Z 的锥体（半径 = shapeRadius，角 = spread）
    Circle,          // 底面圆盘（等价于厚度 = 0 的 Cone 底面）
    Edge,            // 沿一条线段（长度 = 2 × shapeRadius，沿局部 X）
};

// Unity 的 "Emit From"：形状的体积 / 边缘 / 壳。
enum class ParticleEmitFrom : int {
    Volume = 0,  // 实心体积内均匀（半径按 radiusThickness 加权）
    Edge,        // 只在边缘（Box 的棱 / Cone 的底圈）
    Shell,       // 只在表面上（球壳 / 盒面）
};

enum class ParticleBlend : int {
    Additive = 0,  // 加色（火 / 火花 / 魔法）—— 默认
    Alpha,         // 普通 alpha 混合（烟 / 水花）
};

// Unity 的 Renderer > Render Mode。
enum class ParticleRenderMode : int {
    Billboard = 0,           // 永远正对相机（默认）
    StretchedBillboard,      // 长轴沿速度方向拉伸
    HorizontalBillboard,     // 躺平（正对世界 Z 轴）—— 地面环形冲击波
    VerticalBillboard,       // 竖立但绕世界 Z 轴锁定 —— 火柱、瀑布
};

// Unity 的 Renderer > Sort Mode。加色混合与顺序无关，只有 Alpha 需要它。
enum class ParticleSortMode : int {
    None = 0,          // 槽位顺序（最快，加色用这个）
    ByDistance,        // 远的先画（Alpha 的正确顺序）
    OldestFirst,       // 老的先画
    YoungestFirst,     // 新的先画
};

// Unity 的 Main > Simulation Space。
enum class ParticleSimulationSpace : int {
    Local = 0,  // 发射器移动时粒子跟着走（火把、车尾灯）
    World,      // 发射出去的粒子留在世界里（烟雾、篝火）
};

// 颜色渐变的停靠点上限。8 个足够表达火焰（暗红→橙→黄→白→烟）与
// 爆炸（白→黄→橙→红→黑）这类典型色带，而 GPU 侧就是 8 个 vec4。
static constexpr int kMaxColorStops = 8;

// 一次性爆发的上限（Unity 的 Bursts 是个可增删的数组，这里固定 4 条）。
static constexpr int kMaxBursts = 4;

// 粒子的**贴图形状**（2026-10-18）。
//
// 为什么是"程序化形状"而不是贴图资产：本引擎的粒子 pass 是**一次间接绘制
// 画完所有发射器**（紧凑表 + 顶点拉取），描述符集里也没有贴图槽 —— 想要
// "每个发射器一张 PNG"就得加一个 sampler2DArray（8 层）+ 图像数组上传，
// 那是另一摊工程。这里先用片元里的距离场做出 8 种轮廓：默认的 0 号与
// 改动前**逐像素相同**（同样是 (1-r²)² 的圆盘羽化），其余几种给
// 烟 / 火花 / 光环 / 雨丝 / 雪花 / 光晕各自的边缘，视觉差异一眼可见。
//
// ⚠ 枚举值是**序列化契约**：只能在末尾追加，不能插入/重排。
enum class ParticleSprite : int {
    Disc = 0,      // 默认：软边圆盘（改动前的外观）
    Glow = 1,      // 更软的外晕 + 亮芯（魔法、闪电辉光）
    Spark = 2,     // 四角星芒（火花 / 闪光）
    Smoke = 3,     // 带噪声的团（烟、尘土）
    Ring = 4,      // 空心环（冲击波、涟漪）
    Streak = 5,    // 竖长条（雨丝、拖尾）
    Flake = 6,     // 六角雪花
    Count = 7,
};

// 颜色渐变的第 i 个停靠点：xyz = 线性 HDR 颜色，w = 位置 t ∈ [0,1]。
// 存成 vec4 而不是 (float t, vec3 rgb) 是为了让 std430 的数组步长
// 恰好是 16 字节 —— 与 GPU 那边的 `vec4 ramp[8]` 逐字对齐。
struct ParticleColorRamp {
    int count = 3;
    glm::vec4 stops[kMaxColorStops] = {
        glm::vec4(1.00f, 0.75f, 0.25f, 0.0f),   // t = 0：橙
        glm::vec4(1.00f, 0.35f, 0.05f, 0.5f),   // t = 0.5：红
        glm::vec4(0.25f, 0.04f, 0.02f, 1.0f),   // t = 1：暗红
        glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f), glm::vec4(0.0f),
        glm::vec4(0.0f),
    };
    // 停靠点必须按 t 递增（求值时只做一次线性扫描，不做排序）。
    // 面板在拖动停靠点时调用；插入排序，最多 8 个元素。
    void sort() {
        if (count < 2) return;
        if (count > kMaxColorStops) count = kMaxColorStops;
        for (int i = 1; i < count; ++i) {
            const glm::vec4 key = stops[i];
            int j = i - 1;
            while (j >= 0 && stops[j].w > key.w) {
                stops[j + 1] = stops[j];
                --j;
            }
            stops[j + 1] = key;
        }
    }
    // 求值：t 落在哪一段，段内线性插值。
    // t 在第一个停靠点之前 → 取第一个；在最后一个之后 → 取最后一个。
    glm::vec3 eval(float t) const {
        if (count <= 0) return glm::vec3(1.0f);
        if (count == 1) return glm::vec3(stops[0]);
        const float u = glm::clamp(t, 0.0f, 1.0f);
        if (u <= stops[0].w) return glm::vec3(stops[0]);
        for (int i = 1; i < count; ++i) {
            if (u <= stops[i].w) {
                const float span = stops[i].w - stops[i - 1].w;
                const float f =
                    span > 1e-6f ? (u - stops[i - 1].w) / span : 0.0f;
                return glm::mix(glm::vec3(stops[i - 1]), glm::vec3(stops[i]), f);
            }
        }
        return glm::vec3(stops[count - 1]);
    }
};

// Unity 的 Bursts 数组的一项。
struct ParticleBurst {
    // 相对发射器开始的时刻（秒）。0 = 立刻。
    float time = 0.0f;
    // 这一波发多少颗。
    int count = 0;
    // 重复几次（1 = 只发一次）。0 或 1 都表示一次。
    int cycles = 1;
    // 两次之间的间隔（秒）。cycles > 1 时才有意义。
    float interval = 0.0f;
};

struct ParticleEmitterComponent {
    // ======================================================================
    //  Main / Playback（Unity 的 "Particle System" 主模块）
    // ======================================================================
    // 每秒发射数。真实发射数是**累积**的：rate=120 在 60fps 下
    // 每帧发 2 颗，rate=90 则是"发 1 颗、停 1 颗、发 1 颗……"。
    // 累积器在 GPU 侧按"每个槽位自己的相位"实现（见 particle_sim.comp），
    // 所以任何帧率下发射都是均匀的、且完全确定（给定帧号就能算出状态）。
    float rate = 120.0f;
    // 每移动 1 米额外发射多少颗（Unity: Rate over Distance）。
    // 与 rate 叠加：静止时只有 rate 起作用，快速移动时轨迹会"拉丝"。
    // 0 = 关（默认，等价于老行为）。
    float rateOverDistance = 0.0f;

    // ---- 播放控制 ----
    // 发射时长（秒）。**0 = 无限**（默认）。
    // > 0 且 looping 时，每 duration 秒重新开始一轮（含 burst）；
    // > 0 且非 looping 时，duration 之后停止发射（已有粒子继续活完）。
    float duration = 0.0f;
    bool looping = true;
    // 预热：模拟在"第 0 秒"之前先跑一整轮，所以第一帧看到的就是
    // 稳态（Unity 的 Prewarm）。**冻结帧验证不要开** —— 它会让
    // "第一次模拟"不再是第 1 步。默认关。
    bool prewarm = false;
    // 启动延迟（秒）：这时刻之前不发射。默认 0。
    float startDelay = 0.0f;

    // ---- 生命周期 ----
    float lifetime = 1.8f;           // 基础寿命（秒）
    float lifetimeVariance = 0.2f;   // 寿命随机比例（0..1，± 这个比例）
    float startSpeed = 2.5f;         // 初速（米/秒）
    float speedVariance = 0.3f;      // 速度随机比例（0..1）
    float spread = 25.0f;            // 方向扩散半角（度），Cone 也用它

    // ======================================================================
    //  Emission（一次性爆发）
    // ======================================================================
    ParticleBurst bursts[kMaxBursts];
    // 兼容字段：等价于 bursts[0]（time = 0，cycles = 1）。
    // 序列化时若只有 "burst" 就填进 bursts[0]。
    // ⚠ 不直接用它驱动 GPU（统一走 bursts 数组），只是老的读写入口。
    // 面板显示的是 bursts 数组。

    // ======================================================================
    //  Shape
    // ======================================================================
    ParticleShape shape = ParticleShape::Point;
    glm::vec3 shapeExtents{0.5f, 0.5f, 0.5f};  // Box 的**半轴**（米）
    float shapeRadius = 0.5f;                  // Sphere / Cone / Circle / Edge
    // 体积厚度：1 = 实心（老行为），0 = 只有壳/边缘。
    // Unity 面板上叫 "Radius Thickness"。
    float radiusThickness = 1.0f;
    // 绕局部 +Z 的角度范围（度）。360 = 整圈（默认），180 = 只在半边。
    float arc = 360.0f;
    // 形状自身绕局部 +Z 的旋转（度）。把"半边锥"转到想要的方向。
    float shapeRotation = 0.0f;
    ParticleEmitFrom emitFrom = ParticleEmitFrom::Volume;

    // ======================================================================
    //  Velocity over Lifetime（Unity 的模块之一，默认关）
    // ======================================================================
    bool velOverLifeEnabled = false;
    // 三个轴向的 4 点曲线（加在速度上，米/秒）
    glm::vec4 velOverLifeX{0.0f};
    glm::vec4 velOverLifeY{0.0f};
    glm::vec4 velOverLifeZ{0.0f};
    // 曲线的坐标系：false = 发射器局部（默认），true = 世界。
    bool velOverLifeWorldSpace = false;
    // 绕三轴的轨道角速度（度/秒）—— 火旋、龙卷风的基础。
    glm::vec3 orbital{0.0f};
    float orbitalOffset = 0.0f;   // 轨道半径偏移（米）
    // 径向速度（米/秒）：正 = 从中心向外，负 = 向内聚拢。
    float radial = 0.0f;
    // 速度倍率曲线（Unity 的 Speed Modifier）：乘在 |v| 上。
    // 0,0,0,0 = 关（默认）。
    glm::vec4 speedModifier{0.0f};

    // ======================================================================
    //  Limit Velocity over Lifetime
    // ======================================================================
    bool limitVelEnabled = false;
    float limitSpeed = 1.0f;      // 速度上限（米/秒）
    float limitDampen = 0.0f;     // 超过上限时每秒损失多少比例（0..1）

    // ======================================================================
    //  Force over Lifetime
    // ======================================================================
    bool forceEnabled = false;
    glm::vec3 force{0.0f};        // 恒定加速度（米/秒²），与重力叠加
    float forceRandomize = 0.0f;  // 逐粒子随机化比例（0..1）

    // ======================================================================
    //  Rotation over Lifetime
    // ======================================================================
    float startRotation = 0.0f;            // 初始旋转（度）
    float startRotationVariance = 180.0f;  // 初始旋转随机半幅（度）
    float angularVelocity = 0.0f;          // 角速度（度/秒）
    float angularVelocityVariance = 0.0f;  // 角速度随机比例（0..1）

    // ======================================================================
    //  Noise
    // ======================================================================
    bool noiseEnabled = false;
    float noiseStrength = 1.0f;    // 扰动强度（米/秒²）
    float noiseFrequency = 0.5f;   // 空间频率（越小越"大团"）
    float noiseScrollSpeed = 0.0f; // 噪声场自身的滚动（0 = 冻结）
    float noiseDamping = 0.0f;     // 阻尼（Unity: Damping）
    int noiseOctaves = 1;          // 倍频层数（1..4）

    // ======================================================================
    //  Physics（老字段，保留）
    // ======================================================================
    // 重力（米/秒²）。Z-up 坐标系 → 默认 (0,0,-9.8)。
    glm::vec3 gravity{0.0f, 0.0f, -9.8f};
    // 每秒阻尼系数（>0 = 速度按 exp(-drag*t) 衰减）。
    // 0 = 真空（粒子只会被重力/初速支配）。
    float drag = 0.15f;
    // 模拟空间：Local = 粒子跟着发射器走；World = 留在世界里。
    ParticleSimulationSpace simulationSpace = ParticleSimulationSpace::World;

    // ======================================================================
    //  Size over Lifetime / Color over Lifetime
    // ======================================================================
    // 尺寸倍率：乘在 startSize 上。默认"先大后小"是火焰的典型形状。
    glm::vec4 sizeOverLife{0.35f, 1.0f, 0.75f, 0.0f};
    // 不透明度：默认"快速涨到 1、末段归零"。
    glm::vec4 alphaOverLife{0.25f, 1.0f, 0.7f, 0.0f};
    // 颜色渐变（默认就是老的"橙→红→暗红"三段）。
    ParticleColorRamp colorRamp;

    // ======================================================================
    //  Renderer
    // ======================================================================
    float startSize = 0.18f;                  // 基础尺寸（米，billboard 边长）
    // 贴图形状（见 ParticleSprite）。默认 Disc = 与改动前逐像素相同。
    ParticleSprite sprite = ParticleSprite::Disc;
    ParticleBlend blend = ParticleBlend::Additive;
    ParticleRenderMode renderMode = ParticleRenderMode::Billboard;
    ParticleSortMode sortMode = ParticleSortMode::None;
    // 拉伸系数：0 = 纯 billboard（永远正对相机）；>0 = 沿速度方向拉伸
    // （拉伸长度 = 速度 × 这个系数，雨 / 火星 / 快速移动的碎屑）。
    // ⚠ renderMode = StretchedBillboard 时才生效。
    float stretchScale = 0.0f;
    // 自发光强度：粒子不参与场景光照（它是自发光贴片），亮度靠它。
    float emissive = 2.5f;

    // ======================================================================
    //  Soft particles（本引擎特有，Unity 里是粒子着色器的软混合选项）
    // ======================================================================
    // 开 = 粒子靠近不透明表面时按深度差淡出（消除"硬切在墙里"的接缝）。
    // 关 = 只做硬深度遮挡。两者都不需要深度写入（见 particle.frag）。
    bool softParticles = true;
    float softDistance = 0.5f;  // 淡化距离（米）

    bool enabled = true;
};

// ============================================================
// ScriptVarsComponent —— 脚本的**逐实体黑板**（S2）
//
// `setAttr(e, "hp", 80)` 写的地方。为什么是组件而不是"脚本实例里的一个
// map"：
//   · 黑板按**实体**索引，而脚本实例按"实体 + 脚本路径"索引。一个实体上
//     可以挂两个脚本，它们必须看到同一份 hp；反过来实体没挂脚本时
//     Inspector 也该能读出 hp（S5）。
//   · 实体被删掉时组件随之消失 —— 不会像实例表那样留下悬垂条目。
//
// ⚠ 这个组件**不进存档**（运行期状态）。要"跨存档保住的东西"用
//   `worldAttr` → `Scene::scriptVars`，两者刻意分开：逐实体黑板是
//   "这一局的血量"，世界黑板是"这关的进度"。
// ⚠ 只存 double。vec3 请拆成 x/y/z 三键 —— 黑板是玩法用的，不是通用
//   数据容器，类型越少越不容易在脚本里搞错。
// ============================================================
struct ScriptVarsComponent {
    std::unordered_map<std::string, double> values;
};

// ============================================================
// TerrainComponent —— 地形（W4）
//
// 一个地形实体 = 一份 `.vterrain` 资产 + 一个变换。**没有网格组件**：
// 几何完全由资产里的高度图与分块 LOD 生成，渲染器自己管顶点缓冲
// （见 render/TerrainPass.h），物理层拿同一份高度当高度场
// （见 physics/Heightfield.h）。
//
// 为什么 heightScale 放在组件上而不是只放资产里：
//   同一个 `hills.vterrain` 可以摆两座"同一形状、不同起伏"的山。
//   ⚠ 渲染与物理**必须都读这一个值**：物理侧用 heightAt 得到的高度与
//     渲染侧顶点位移的高度一旦不同，角色就会悬空或陷进地里 —— 而画面
//     完全正常（只是"贴地不准"），极难定位。
// ============================================================
struct TerrainComponent {
    // 相对 assets/ 的 `.vterrain` 路径，例如 "terrain/hills/terrain.vterrain"
    std::string source;
    bool visible = true;
    // 高度倍率：乘在 `.vterrain` 的 maxHeight 上。1.0 = 原样。
    float heightScale = 1.0f;
    // 4 层材质 id 覆盖（空串 = 用 `.vterrain` 里写的）。
    // 改它需要重建地形实例（贴图与层参数 UBO 都在实例里），
    // 所以把 dirty 置位即可 —— 渲染层下一帧会重建。
    std::string layerOverrides[4];
    bool dirty = false;

    // ---- 地形笔刷专用的轻量脏标记 ----
    //
    // 为什么不能复用上面的 dirty：dirty 走的是"销毁实例 → 重读资产 → 重建
    // 顶点/纹理/sampler/描述符"，一次 ~10 ms 且必须等 GPU 空闲。凭空刷地形
    // 每 80 ms 触发一次，几秒钟就会把设备拖死（实测 VK_ERROR_DEVICE_LOST）。
    //
    // 而 terrain.vert 里高度是**在顶点着色器里采样高度图**加出来的
    // （pos.z += texture(heightMap, uv).r * maxHeight），顶点本身是平坦格子 ——
    // 所以改高度只需要把那张 R32 图原地重传一遍：VBO、sampler、描述符、
    // 分块全部不动。264 KB 的数据量，不重建任何对象。
    bool heightsDirty = false;   // 高度图变了（刷高/降低/平滑/压平）
    bool splatDirty = false;     // 权重图变了（层绘制）
    // 挖洞遮罩变了（Hole 笔刷）。单独一位而不是"跟着 heightsDirty 一起刷"：
    // 遮罩只有 66 KB，但它走的是**另一张图**，混进高度那条路径会让
    // "只改了高度"的笔画多传一次遮罩（12 Hz 下是纯浪费）。
    bool holesDirty = false;

    // ---- 内存直传通道（2026-10-21）----
    //
    // 上面三个 dirty 位只说明"要重传"，但没说明"用哪份数据"。原来的实现是
    // 让渲染层**回磁盘再读一遍**（TerrainPass::refreshSurface → loadTerrain）：
    // 编辑器先写盘、渲染层再读盘，一次刷新 2 MB 磁盘 I/O，跟着笔刷每 80 ms
    // 来一遍 —— 这就是"刷地形延迟很大"的主因。
    //
    // 现在编辑器把当前这份资产（内存里的 vector）挂在这三个指针上，渲染层
    // 直接拿它上传，不碰磁盘。指针的**生命周期由编辑器保证**（LandscapeEditor
    // 的 m_asset 在它自己的存活期内一直有效）；场景卸载 / 换地形时编辑器会把
    // 它们清成 nullptr，渲染层见 nullptr 就退回读盘 —— 所以"忘了清"只会变慢，
    // 不会读到野指针以外的行为（而不是崩在别处）。
    const std::vector<float>* liveHeights = nullptr;
    const std::vector<std::uint8_t>* liveSplat = nullptr;
    const std::vector<std::uint8_t>* liveHoles = nullptr;
};

// ============================================================
// WaterComponent —— 一块水体（2026-10-21 第五轮）
//
// 一个实体 = 一块水体。和地形不同，水体**没有网格组件也没有资产**：
//   · 几何是渲染层现生成的（圆形径向网格 / 矩形方格），尺寸变了就重生成；
//   · 参数全在 `water::WaterBody` 里（浅/深水色、折射率、流速、波高…
//     见 water/WaterBody.h 的注释），存盘时写进场景 JSON。
//
// 为什么水面高度（level）在 body 里而不是用实体的 position.z：
//   水位是**水面**的位置，而实体位置是这块水体的"锚点"。两者在
//   "拖出一个水塘"时并不一致 —— 锚点跟着鼠标落在 xz 上，水位来自
//   当时命中的地表高度。把它分开存，后续调水位不会把整块水体挪走。
// ============================================================
struct WaterComponent {
    water::WaterBody body = water::makeDefault();
    bool visible = true;
};

// ============================================================
// GameStartComponent —— 玩家出生点（2026-10-21 第八轮）
//
// 对应 UE5 的 PlayerStart：一个**不带网格**的标记实体，运行时把玩家放在这里。
// 与"摆一个 Player 实体"的区别：
//   · Player 实体是**玩家本身**（有 CharacterController / Player 组件，
//     编辑态就能走进场景试玩）；
//   · GameStart 只是**一个位置 + 朝向**，玩家是运行时按它生成的。
// 模板场景因此可以是"空的"：只有地形 + 一个出生点。
//
// 视口里的呈现走**编辑器叠加层**（见 ViewportPanel::drawGameStartMarkers），
// 不占场景实体、也不会出现在游戏画面里 —— 与 UE 里 PlayerStart 只在编辑器
// 可见是同一个约定。
//
// ------------------------------------------------------------
// 2026-10-24：出生点同时承载"玩家怎么生成"的配置
// ------------------------------------------------------------
// 用户原话："GameStart 不仅仅是角色的一个标记，也是游戏运行后角色初始化的
// 坐标，在添加人称角色时不需要直接把角色加入到 3d 视口中，只是在游戏运行
// 后，把角色初始化到 GameStart 位置即可。"
//
// 所以**添加人称角色 = 给这个出生点配一套视角模式**，而不是往场景里塞一个
// 带网格的 Player 实体。运行（编辑器 Play / Game.exe）时才按这里的配置
// 生成玩家：位置 = 本实体的 transform，朝向 = transform.rotation.z + yaw，
// 视角 = `mode`。
//
// 好处是场景文件里不再有"摆着的角色"——它就是一份出生参数，与 UE 的
// PlayerStart + GameMode 同构；编辑器里换个 GameStart 位置，Play 立刻跟着
// 换，不会出现"角色和标记各在一个地方"。
// ============================================================
struct GameStartComponent {
    // 出生朝向（弧度，绕 z）。相机与角色都从这里起。
    float yaw = 0.0f;
    bool enabled = true;

    // 视角模式：第一人称（相机就是玩家）/ 第三人称（角色 + 轨道相机）。
    // ⚠ 这是**场景级**的选择，一个场景只认第一个启用的出生点。
    PlayerMode mode = PlayerMode::ThirdPerson;

    // 运行时是否按本点生成玩家。关掉 = 这个场景没有玩家（纯观览/过场场景）。
    bool spawnOnRun = true;

    // ---- 视角装配（2026-11-06，与 `PlayerComponent` 同名字段一一对应）----
    //
    // 为什么这些参数长在**出生点**而不是玩家身上：玩家是运行时才生成的，
    // 作者在编辑态根本没有它可点。这与 `mode` / `yaw` 是同一条理由 ——
    // 出生点是"这个场景怎么开局"的唯一可编辑落点。
    // 生成玩家时整组抄进 `PlayerComponent`（两个宿主各一处，见
    // `spawnPlayerFromGameStart` / `spawnPlayerAtGameStart`）。
    //
    // ⚠ 序列化**只写非默认值**（见 SceneSerializer 的 `gameStartToJson`）：
    //   老场景文件必须逐字节不变 —— 上面那四个键是 2026-10 就全写的，
    //   再加"全写"会让所有历史场景 diff 一片红。
    float fovFirst = 80.0f;          // 第一人称视场角（度）
    std::string eyeBone = "head";    // 眼位骨名（空 = 脚 + eyeHeight）
    bool hideBodyInFirstPerson = true;  // 第一人称藏身体（bOwnerNoSee）
    float viewBlendSeconds = 0.22f;  // 换视角的镜头过渡（秒，0 = 硬切）
    // 眼位相对头骨的偏移（米，玩家局部轴）。
    //
    // 这就是 UE 里那个 **socket 的相对变换**：`ACharacter::GetActorEyesViewPoint`
    // 的 `GetSocketLocation("head")` 拿到的是**头骨原点**，而头骨在颅底 ——
    // 眼睛还在它上方 4~5 cm，这 4~5 cm 在 UE 里是美术在骨架资产里摆的
    // socket（或相机组件的 relative location），**不是引擎猜的**。
    //
    // 我们没有 socket 资产，所以这个偏移先落在出生点上给作者填。
    // 默认 +2 cm 是"防止第一人称在身体可见时看到口腔内侧"的余量。
    glm::vec3 eyeOffset{0.0f, 0.0f, 0.02f};

    // 风帆滑翔艇（星蚀浮岛）：出生点配置 → 生成玩家时整组抄进 PlayerComponent。
    // 与上面那些字段一样只写非默认值，老场景逐字节不变。
    bool flightEnabled = false;
    flight::FlightConfig flight;
    std::string flightUnlockFlag;
};

// ---------------- 弹簧骨（L4 表演层，2026-10-25）----------------
//
// 头发 / 裙摆 / 尾巴的质点弹簧。靠**骨骼名前缀**识别链，所以：
//   · 资产格式不动（`.vmesh` 不升版本、模型不用重烤）
//   · 没挂本组件的角色逐像素不变
//
// 链的判据见 `animation/SpringBone.h` 头文件 ②：
//   自己匹配前缀 **且** 父骨也匹配 → 参与模拟
//   自己匹配、父骨不匹配         → attach（受动画驱动，物理不碰）
// 所以 `hair_01`（缝在 head 上）是固定端，`hair_02..04` 才会飘。
//
// ⚠ prefixes 空 = 用内置默认（**裸 `hair` / `skirt`**，不带分隔符）。
//   真实资产的头发骨常叫 `hair1_L`（alicia 就是这样），所以默认不能写
//   `hair_` —— 下划线在数字后面，一个都匹配不上。美术命名完全不合规时
//   在这里手填，不区分大小写。
//
// ⚠ 运行时状态（质点位置）**不在这里** —— 它在 `AnimatorSystem` 里按实体
//   索引。放组件里的话会跟着撤销快照与序列化走，读档时恢复半个物理状态
//   比不恢复更怪（和 fadeT 不进存档是同一条理由）。
struct SpringBoneComponent {
    animation::SpringBoneSettings settings;
    std::vector<std::string> prefixes;
};

// ---------------- LookAt（L2 表演层，2026-10-25）----------------
//
// 单骨（默认 head）看向一个**世界坐标点**。
//
// 注意是"世界点"而不是"目标实体"：指向实体要在上层每帧把实体位置写进
// target。组件里存 Entity 会让序列化（实体 id 是运行时序号，见
// character_pipeline_roadmap 的坑 8）与撤销复杂化，收益只是省一行代码。
struct LookAtComponent {
    animation::LookAtSettings settings;
};

// ---------------- 两骨 IK（L1 修正层，2026-10-25 第八刀）----------------
//
// 让 root→mid→end 这条两节链的末端落在 `settings.target` 上。
// 求解器**无状态**（见 `animation/TwoBoneIK.h`），所以这个组件全是配置，
// 没有任何"上一帧"字段 —— 也就没有"运行时状态要不要进存档"这个问题。
//
// 为什么 target 是**世界坐标点**而不是 Entity：与 LookAt 同一条约定。
// 想把脚钉在一个移动的平台上，由控制层每帧写 target 即可。
//
// ⚠ `target` 是 **glTF 场景空间**（Y-up），不是引擎的 Z-up 世界空间。
//   `Pose` 全程在 glTF 空间里，Y-up→Z-up 那一转在 push.model 里。
//   在编辑器里"按视口点击位置填 target"必须先转回 glTF 空间，
//   否则脚会去够一个转了 90° 的点（看起来像"IK 方向全错"）。
struct TwoBoneIKComponent {
    animation::TwoBoneIKSettings settings;
};

// ---------------- 骨骼挂点（2026-10-25 第八刀）----------------
//
// 把**本实体**钉在 `hostName` 那个角色实体的 `boneName` 骨骼上。
//
// 为什么宿主按**名字**引用：实体 id 是运行时序号，进存档/撤销都不稳定
// （见 character_pipeline_roadmap 坑 8），而名字在场景 JSON 里是稳定的。
// 代价是每帧一次线性查找 —— 挂点通常个位数，可以忽略。
//
// ⚠ 本实体**不要**做成宿主的子节点：组件每帧直接写它的（局部）变换，
//   挂在宿主下面会叠加两次宿主变换，症状是挂点绕着宿主飞。
//
// offset / eulerDeg 在**骨骼空间**：换姿势、换骨架都会跟着动。
struct BoneAttachmentComponent {
    std::string hostName;
    std::string boneName;
    glm::vec3 offset{0.0f};
    glm::vec3 eulerDeg{0.0f};
    bool enabled = true;
};

// ------------------------------------------------------------
// 预制体实例的成员标记（G18）
//
// 挂在**实例的每一个成员**上（不只是根）。三件事都靠它：
//   ① 身份：`localId` 是"这个成员在 prefab 文件里是谁"，同一份 prefab 摆
//      3 份时 3 份的 localId 相同、实体 id 不同 —— 这就是"改母版 → 3 份一起变"
//      能工作的前提。
//   ② 归属：`instance` 把成员分组到具体实例（同一 prefab 的 3 份各有一个编号），
//      `root` 标出哪一个是根（Apply/Revert/选中的落点）。
//   ③ 覆盖：`overrides` 是**显式路径列表**（`transform.position`、
//      `visible`、`script.path` …），只有根上的那份有意义。
//      ⚠ 为什么不用"值与 prefab 默认值比对"来隐式推导：源一改，比对结果
//      就整体反转 —— 昨天没覆盖的字段今天会"自动变成覆盖"，而作者从没
//      动过它。见 docs/persistence_roadmap.md D3。
//
// ⚠ 不存 guid：`localId` 是 prefab **文件内**的稳定 id，与场景实体 id
//   没有关系（场景里没有任何实体持有 prefab 的 localId 作为 id）。
//   混用会让"按 localId 找实体"永远落空。
// ------------------------------------------------------------
struct PrefabLinkComponent {
    std::string prefabPath;      // 相对资产根：prefabs/crate.vprefab.json
    std::string localId;         // 在 prefab 文件内的稳定 id（跨实例相同）
    std::uint32_t instance = 0;  // 实例编号（同一 prefab 的 N 份各不相同）
    bool root = false;           // 是不是实例根
    std::vector<std::string> overrides;  // 覆盖路径（只在 root 上有意义）
};

// ---------------- 玩法状态（P2，2026-11-03）----------------
//
// 「这个角色/这张卡现在是什么样」：一组命名属性的白值 + 一串状态。
// 回合制（含卡牌）需要的全部数值都在这里；伤害公式、回合调度在
// `gameplay/Stats.h` / `gameplay/TurnQueue.h` 里，属于**纯函数**。
//
// ⚠⚠ **组件是权威数据，`AttributeSet` 是派生视图**。
//   任何读取都要先 `gameplay::buildAttributes()`；任何修改都是
//   "build → 改 → storeBases 写回"。**不要**在组件里再缓存一份算好的值
//   —— 两份真值的症状是"面板显示 94、实际扣血按 100 算"，而所有人都会
//   去查面板的刷新逻辑，不会怀疑到序列化身上。
//
// ⚠ `hp` 的白值就是**当前血量**（不是最大血量）。`consume()` 改的正是
//   base，所以"存档里存的 hp"天然就是当前值，不需要额外字段。
//   最大血量 = 上限 `maxValue`（`defaultAttributes(hp)` 把它设成 hp 本身；
//   想做"升级涨上限"就同时改 base 与 maxValue）。
//
// ⚠ `gauge` 是行动条（0..队伍 gaugeMax）。它随组件落盘，于是"存档 → 读档"
//   之后出手顺序不变；不存的话读档会把所有人的行动条清零，
//   表现是"读档之后敌人总是先手"。
struct GameplayComponent {
    std::vector<gameplay::AttrState> attributes;
    std::vector<gameplay::StatusState> statuses;

    // 行动条速度（越大出手越频繁，见 `gameplay/TurnQueue.h`）。
    float speed = 100.0f;
    // 行动条当前值。运行时由 `GameplayRuntime::rebuildQueue/advance` 维护。
    float gauge = 0.0f;
    // 阵营（P0-1，2026-12-14）：team **不同即敌对**、相同即友方。
    // ⚠ 全场景 team 都相同时**没有阵营区分** → "除自己以外的都是敌人"
    //   （旧行为，保证既有场景逐字节不变）。语义与查询见 `gameplay/Team.h`
    //   与 `GameplayRuntime::enemiesOf` / `alliesOf` / `firstEnemyOf`。
    //   2026-12-14 之前这条注释写的是"只用于显示分组，不影响数值"。
    int team = 0;
    // 是否参与回合调度（陷阱/道具这种不行动的单位挂组件但设 false）。
    bool inTurnQueue = true;
};

// ---------------------------------------------------------------- 牌堆（P3-3）
//
// 挂在一个实体身上 = "这个单位有一副牌"。通常是玩家，也可以是敌人
// （"Boss 有自己的一套技能牌"在卡牌 roguelike 里很常见）。
//
// ⚠ **牌堆是组件、不是单例**：做成 `GameplayRuntime` 里的成员就只有一副牌，
//   而"敌方也用牌"和"战斗中换角色"两条需求一来，单例就得推倒重做。
//   牌堆本身的所有权在实体上，`GameplayRuntime` 只提供访问（它管随机流）。
//
// ⚠ **`zones` 里不含定义表**：`CardZones::m_defs` 是内容（配表），
//   不属于这一局的进度，**不进场景文件**。读档的顺序是
//   `clear() → setDefs(从配表读) → deserialize(存档里的区)`。
//   只存 defId 的好处是：作者调完平衡，老存档自动用新数值（与状态/loot
//   的取舍相反 —— 状态是"这一局正在发生的效果"要冻结，卡牌是"内容"要跟随）。
struct CardDeckComponent {
    gameplay::CardZones zones;

    // 面板显示用的人话名字（"玩家牌组" / "Boss 牌组"）。空 = 用实体名。
    std::string label;
};

// ---------------------------------------------------------------- 毛发 / 草坪（P0）
//
// 一份参数 = 一个毛发系统。对应 Blender「粒子属性 → 毛发」那一整页。
// ⚠ 只有配置，没有运行时状态：每根草由 `fur::strandAt(seed, i)` 确定性
//   推导，摆动由 `fur::swayOffset()` 按时间求值，两者都不存进场景。
//   把逐根状态放组件里会跟着撤销快照/存档走，读档恢复半截物理状态比
//   不恢复更怪（与 SpringBone 的质点、fadeT 同一条理由）。
struct HairFurComponent {
    fur::HairFurSettings settings;
};

// ---------------------------------------------------------------- 行为树（P0-2，2026-12-14）
//
// 挂在一个实体上 = "这个单位的决策由这份行为树驱动"。
//
// 落点为什么是**组件**而不是塞进 `NavSystem`：`NavSystem.h` 的头注释写着
// 「它**不**做决策：打谁、什么时候去、去哪，全部由脚本 / 行为树 / 关卡作者
// 设的 `goal` 决定。把决策塞进来的那一刻，这套东西就变成引擎里的一个 AI，
// 而引擎应该有 AI 的**组件**，不是 AI」。
//
// ⚠ 序列化字段与运行态**分开**（与 `NavAgentComponent` 同一条纪律）：
//   · 资产路径 / 参数 / 黑板（"记忆"）→ 存盘；
//   · `ai::BtState` / 感知时钟 / 探针缓存 → 不存盘（"跑到哪了"不是内容）。
//
// ⚠ **黑板要存盘**。AI 的"记忆"（上次在哪看见玩家）丢了的话，读档后敌人
//   立刻失忆 —— 而行为树的搜索节点会走回一个早已无关的位置。
struct BehaviorTreeComponent {
    // ---- 资产（序列化）----
    // 行为树资产路径（相对 assets/，`ai/guard.vbt`）。空 = 没挂。
    std::string treePath;

    // ---- 感知参数（序列化）----
    // 与 `ai::PerceptionParams` 逐字段对应。摊平在组件里而不是放一份
    // `PerceptionParams` 值成员：组件头不 include `ai/`，保持 ecs 是叶子层。
    float viewDistance = 12.0f;
    float viewHalfAngle = 60.0f;
    float memorySeconds = 3.0f;
    float proximity = 1.5f;
    float verticalTolerance = 3.0f;
    // 感知每隔多少秒跑一次（0 = 每帧）。视锥判定要遍历候选 + 打射线，
    // 是本轮最贵的一件事 —— 不需要每帧都重算。
    float senseInterval = 0.1f;

    // ---- 开关（序列化）----
    bool enabled = true;

    // ---- 黑板（序列化 —— AI 的记忆必须能存档）----
    // 用 `std::map` 而不是 `std::unordered_map`：遍历/存档顺序要稳定，
    // 否则场景文件每次存盘 diff 全是噪音（与 `ai::Blackboard` 同一条理由）。
    // 桥层每帧把它拷进 `ai::Blackboard` 再拷回来 —— 组件层不引入 ai 依赖。
    std::map<std::string, float> bbNumbers;
    std::map<std::string, bool> bbBools;
    std::map<std::string, glm::vec3> bbVec3s;
    // 实体引用（槽位 + 代际）。代际必须一起存，否则实体被销毁复用后
    // 黑板会静默指向别人。
    struct BbEntity {
        uint32_t id = 0xFFFFFFFFu;
        uint32_t generation = 0;
    };
    std::map<std::string, BbEntity> bbEntities;

    // ---- 运行态（**不序列化**）----
    // 由 `scene::AiRuntime` 持有，这里只放桥层要跨帧用的最小量。
    float senseTimer = 0.0f;    // 距离上次感知过了多久
    float senseClock = 0.0f;    // 感知时钟（记忆衰减用）
    bool treeLoaded = false;    // 资产加载成功了吗（失败要报错不静默）
    std::string lastError;      // 加载 / tick 的最近一次错误（面板显示）
    // 遥测：这一帧根节点返回了什么（面板 / 自动化判据）。
    int lastStatus = 1;         // 0=success 1=failure 2=running（ai::BtStatus）
    uint64_t ticks = 0;
};

// ---------------------------------------------------------------- 实时玩法（P0-3，2026-12-14）
//
// 挂在一个实体上 = "这个单位参与实时玩法"：它有技能冷却，也可能带攻击判定框。
//
// 为什么与 `GameplayComponent` 分开而不是塞进去：数值（属性 / 状态）与
// **时间与空间**（冷却 / 判定框）是两套正交的东西。塞进 `GameplayComponent`
// 会让回合制单位也背上冷却数组（永远为空但要存盘），而场景文件是按组件
// 块写的 —— 混在一起意味着既有 18 个场景的 `gameplay` 块要加字段。
// 分开的代价是"一个单位要挂两个组件"，而这正是编辑器里两个勾选框的事。
//
// ⚠ 序列化字段与运行态**分开**（与 `BehaviorTreeComponent` 同一条纪律）：
//   · 冷却剩余 / 判定框规格 → 存盘（"这一刀还没转好"是这一局的进度）；
//   · `HitRuntime`（激活时刻 / 已命中列表）→ **不存盘**：读档后这一刀本来
//     就重来，存了反而会出现"读档后判定框半开着"这种没有意义的状态。
struct RealtimeComponent {
    // ---- 冷却（序列化）----
    // ⚠ 顺序 = 插入顺序，不是字典序（`CooldownSet` 是 vector）。存盘按这个
    //   顺序写，于是同一份进度两次存盘逐字节相同。
    std::vector<gameplay::CooldownState> cooldowns;

    // ---- 攻击判定框（序列化 —— 规格是内容）----
    std::vector<gameplay::HitSpec> hitboxes;

    // ---- 开关（序列化）----
    bool enabled = true;

    // ---- 运行态（**不序列化**）----
    // 与 `hitboxes` **下标对齐**。⚠ 不能用 `id` 查（两个判定框可能同名，
    // 而同名时"激活哪一个"是歧义的）——桥层保证两边下标一致。
    std::vector<gameplay::HitRuntime> hitRuntime;
};

// 受击体。挂在**被打的那个**实体上。
//
// ⚠ 它与 `RealtimeComponent` 是两个组件，因为攻击者与受击者通常是不同
//   实体；而"自己打自己"（自爆 / 反伤）要求同一个实体两个组件都能挂。
//
// ⚠ 受击体实体**必须有 `GameplayComponent`** 才能真的掉血：伤害结算走
//   `GameplayRuntime::damage()`。没有玩法组件的受击体照样会被判定框命中，
//   但伤害无处可去 —— 桥层会**计数并打日志**（`RT-HIT-NOGAMEPLAY`），
//   不静默。症状"打了没反应"必须能一眼看出是"缺玩法组件"而不是"判定框没碰到"。
struct HurtboxComponent {
    gameplay::HitShape shape = gameplay::HitShape::Sphere;
    float radius = 0.5f;
    // 胶囊沿本地 Z 的半高（球忽略）。
    float halfHeight = 0.0f;
    // 相对实体的本地偏移（世界 = 实体世界矩阵 × offset）。
    glm::vec3 offset{0.0f, 0.0f, 0.0f};

    // 只接受带这个标签的攻击（与 `HitSpec::tag` 相等）。空 = 任何攻击都吃。
    // ⚠ 拼错不会报错，只会"打头不掉血" —— 面板要同时显示两侧的标签。
    std::string acceptTag;

    bool enabled = true;
};

// ---------------------------------------------------------------- 交互（P0-4，2026-12-14）
//
// 挂在一个实体上 = "这个东西可以被靠近 / 被交互"：门、拉杆、宝箱、拾取物、
// 传送点、对话点都是它。
//
// ⚠ 为什么**不**复用 `TriggerComponent`：那个组件的事件只在物理世界里产出，
//   而编辑器 Play 根本没有 `ContactTracker`（全仓只在 runtime/），于是
//   `on trigger` 在编辑器里永远不触发 —— "在编辑器里做游戏"这条回路就没了。
//   本组件的检测是**纯几何**（`interaction::VolumeSpec`），编辑器与运行时
//   逐位一致，且不要求物理世界存在。
//
// ⚠ 序列化字段与运行态**分开**（与 `BehaviorTreeComponent` /
//   `RealtimeComponent` 同一条纪律）：
//   · 体积 / 提示 / 规则 / **当前状态** → 存盘（"这扇门开着"是这一局的进度）；
//   · 占用表 / tween 运行态 / 冷却剩余 → 不存盘（"门开到一半"不是内容）。
struct InteractableComponent {
    // ---- 体积（序列化）----
    interaction::VolumeSpec volume;

    // ---- 提示与输入（序列化）----
    // i18n 键（`ui.prompt.door`）。空 = 不显示提示。
    std::string promptKey;
    // 走 InputMap 的**动作名**，不是键码（与脚本 `pressed("Interact")` 同一口径）。
    std::string inputAction = "Interact";
    // true = 走进去就触发（拾取物 / 传送点）；false = 要按键（门 / 拉杆）。
    bool autoTrigger = false;
    // 两次触发之间的最小间隔（秒）。0 = 无冷却。
    float cooldown = 0.0f;

    // ---- 状态与规则（序列化）----
    // 当前状态名（"closed" / "open" / "locked"）。空 = 未设状态（`from` 非空的
    // 规则因此不会命中 —— 这是有意的：没写状态的交互体不该被状态机接管）。
    std::string state;
    std::vector<interaction::Rule> rules;

    // ---- 运行态（**不序列化**）----
    // 上一帧在体积里的角色 id。⚠ 必须**升序 + 去重**（`normalizeIds`），
    //   否则"站在门里"会被误判成一进一出，门反复开关。
    std::vector<std::uint32_t> inside;
    // 正在跑的补间（与规则里的 tween 动作对应）。
    std::vector<interaction::TweenRuntime> tweens;
    float stateTime = 0.0f;     // 进当前状态多久了
    float cooldownLeft = 0.0f;  // 冷却剩余
    std::uint64_t triggers = 0; // 累计命中规则次数（面板 / 判据）
};

} // namespace ecs
