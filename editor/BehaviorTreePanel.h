#pragma once
// ============================================================
// editor/BehaviorTreePanel —— 行为树操作台（Authoring ▸ Behavior Tree，P0-2）
//
// 为什么必须有一个面板（而不是只有 `ai.*` 命令）：
//   "界面点不到 = 没交付" 是这个项目写在纪律里的判据。行为树如果只能手写
//   JSON，作者做关卡时根本用不上 —— 而"改完行为只能跑起来看"是行为树
//   最大的痛点。
//
// ------------------------------------------------------------
// 画布为什么复用 `animation/AnimGraphCanvas`
// ------------------------------------------------------------
// 行为树是节点图，而 `AnimGraphCanvas` 已经有一套画布抽象：节点 / 连线 /
// 类型校验 / 自动分层排布 / JSON 往返。行为树的画布比动画图更简单
// （树形、无环、边有方向），复用是净赚 —— 只新写"节点参数表单"。
//
// ⚠ 但**画布与求值图刻意分开**（与动画图同一条纪律）：`ai::BtTree` 是
//   唯一求值真源，画布只是它的一层可编辑投影。避免"两份图各自能改、
//   越改越不同步"。
//
// ------------------------------------------------------------
// 调试可视化是行为树一半的价值
// ------------------------------------------------------------
// 当前激活路径高亮 + 每个节点最后一次返回状态 + 黑板快照。没有这个，
// 策划改完行为只能"跑起来看"，而"跑起来看"分不清"条件没满足"与
// "条件写错了"。
//
// ⚠ 面板**不持有场景、不持有 AssetManager**。树从哪读、存到哪、运行态
//   怎么来，全部通过注入的回调 —— 这条边界让"按钮"和"命令"走**同一个**
//   函数，判据才能验到（与 NavPanel 同一条理由）。
// ============================================================

#include "ai/BehaviorTree.h"
#include "animation/AnimGraphCanvas.h"
#include "ecs/Entity.h"

#include <functional>
#include <string>
#include <vector>

namespace scene {
class Scene;
}
namespace scene {
class AiRuntime;
}

namespace editor {

class BehaviorTreePanel {
public:
    // 读 / 写一份树资产。`rel` 相对 assets/。返回一行状态（成功/失败都带出去）。
    using IoFn = std::function<std::string(bool save, const std::string& rel, ai::BtTree& tree)>;

    // 给实体挂 / 摘行为树组件。
    using AttachFn = std::function<std::string(scene::Scene&, ecs::Entity, const std::string&)>;

    void draw(scene::Scene& scene, scene::AiRuntime& ai, ecs::Entity selected, const IoFn& io,
              const AttachFn& attach);

    // ---- 命令入口（与按钮**同一条路**）----
    std::string load(const IoFn& io);
    std::string save(const IoFn& io);
    // 校验当前树，返回一行 `AI-VALIDATE ok=N issues=...`。
    std::string validate() const;
    // 当前树的一行摘要（节点数 / 可达数 / 根）。
    std::string treeLine() const;
    // 把画布坐标同步回树（`autoLayout` 之后要落盘才不丢）。
    std::string applyLayout();
    // 某个实体的黑板快照（多行，每行 `key = value`）。
    std::string blackboardLine(scene::AiRuntime& ai, ecs::Entity e) const;

    const ai::BtTree& tree() const { return m_tree; }
    const std::string& status() const { return m_status; }
    const std::string& path() const { return m_path; }
    void setPath(const std::string& p) { m_path = p; }

private:
    // 把 `ai::BtTree` 投影成画布图（节点 → CanvasNode，边 = children）。
    void syncCanvasFromTree();
    // 把画布图写回树（只写坐标；结构以树为准 —— 画布不增删节点）。
    void syncTreeFromCanvas();

    ai::BtTree m_tree;
    animation::CanvasGraph m_canvas;
    std::string m_path = "ai/guard.vbt";
    int m_selectedNode = -1;
    std::string m_status;
    // 上一次校验结果（面板红字显示）。
    ai::BtValidation m_validation;
    bool m_validated = false;
};

} // namespace editor
