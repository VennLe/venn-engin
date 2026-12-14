#pragma once
// ============================================================
// editor/InteractionPanel —— 交互清单（Authoring ▸ Interaction，P1-2）
//
// ------------------------------------------------------------
// 为什么需要它
// ------------------------------------------------------------
// 拉杆 → 门 → 任务系统这条链是**按名广播**的（`emit` / `on event`），刻意
// 不指向具体实体 —— 好处是解耦，代价是**没人能看见它**。关卡里配了十几个
// 交互体之后，"这个事件到底谁在发、谁在收"只能靠全文搜 JSON，而搜出来的
// 还要人脑去对拼写（`door.opened` vs `door.opend`）。
//
// 这个面板就是那份"连线图"的**只读视图**：全场景交互体清单 + 事件收发两端。
//
// ------------------------------------------------------------
// 为什么只读（方案 §6 明确要求）
// ------------------------------------------------------------
// 事件连线是**跨实体**的：改一端会影响另一端，而两端可能分属不同实体、
// 不同规则。放进这个面板里直接编辑，等于把"声明顺序 = 优先级"这条最微妙
// 的不变量交给一个看不见规则表的界面 —— 那是 P1-1 的 Inspector 规则表的活。
// 这里只回答"现在是什么样"，改动回 Inspector。
//
// ------------------------------------------------------------
// 为什么不持有 InteractionRuntime
// ------------------------------------------------------------
// 与 `BehaviorTreePanel` 同一条边界：面板**不持有场景、不持有运行时**，全部
// 通过注入的回调读 —— 这让"按钮"和"控制台命令"能走**同一个**函数，判据才
// 验得到。清单数据来自 `InteractionRuntime::linkTables()`（加载期快照），
// 交互体列表直接扫场景。
// ============================================================

#include "ecs/Entity.h"
#include "interaction/Interaction.h"

#include <functional>
#include <string>
#include <vector>

namespace scene {
class Scene;
}

namespace editor {

class InteractionPanel {
public:
    // 一行交互体（清单视图要显示的东西）。
    struct Row {
        ecs::Entity entity{};
        std::string name;
        std::string state;
        std::string shape;       // "sphere" / "capsule"
        bool enabled = true;
        bool autoTrigger = false;
        int rules = 0;
        int deadRules = 0;       // `validateRules` 查出的条数
        int brokenLinks = 0;     // `validateLinks` 查出的条数
    };

    // 一条事件连线：事件名 + 谁发 + 谁收。
    struct Wire {
        std::string event;
        std::vector<std::string> emitters;
        std::vector<std::string> listeners;
        bool orphan = false;     // 有人收、没人发（或反过来）
    };

    // 断链查询（与 Inspector 同一个回调；空 = 查不了 → 不画红）。
    using LinkQueryFn = std::function<std::vector<interaction::LinkIssue>(ecs::Entity)>;

    // 名字表（`InteractionRuntime::linkTables()` 的扁平化）。空 = 没有运行时。
    using WiresFn = std::function<std::vector<Wire>()>;

    void setLinkQuery(LinkQueryFn f) { m_linkQuery = std::move(f); }
    void setWires(WiresFn f) { m_wires = std::move(f); }

    void draw(scene::Scene& scene, ecs::Entity selected);

    // ---- 命令入口（与按钮**同一条路**）----
    // 一行摘要：`IA-LIST units=N rules=N dead=N links=N`。
    std::string listLine(scene::Scene& scene) const;
    // 事件连线表（每行 `IA-WIRE event=… emitters=… listeners=… orphan=N`）。
    std::string wiresLine() const;

private:
    std::vector<Row> collect(scene::Scene& scene) const;

    LinkQueryFn m_linkQuery;
    WiresFn m_wires;
};

} // namespace editor
