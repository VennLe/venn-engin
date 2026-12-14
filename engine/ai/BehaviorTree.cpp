// ============================================================
// ai/BehaviorTree.cpp —— 行为树内核实现（P0-2）
//
// 实现要点（每一条都对应一个"容易写错且不报错"的点）：
//   ① 子节点按下标遍历；黑板按 key 字典序。
//   ② `Running` 跨帧存活；上一帧 Running、这一帧没走到 → 一定 `abort`。
//   ③ `dt <= 0` 时时间不前进（冷却 / 超时不扣）。
//   ④ 条件节点的结果强制夹成 Success/Failure。
//   ⑤ 未知 op → Failure + 一行 `BT-UNKNOWN-OP` 日志，不静默成功。
// ============================================================

#include "ai/BehaviorTree.h"

#include "core/Logger.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ai {

using json = nlohmann::json;

namespace {

// 节点没被走到时 `visit` 用的标记（按 nodeIndex 记）。
struct TickScratch {
    std::vector<uint8_t> touched;   // 这一帧被走到了吗
    std::vector<uint8_t> aborted;   // 这一帧已经收尾过了吗
    const BtTree* tree = nullptr;
    const BtOps* ops = nullptr;
    Blackboard* bb = nullptr;
};

void unknownOp(const BtNode& n, int nodeIndex, const char* what) {
    VK_LOG_WARN("BT-UNKNOWN-OP what=%s node=%d kind=%s op=%s",
                what, nodeIndex, btKindName(n.kind), n.op.c_str());
}

// 强制收尾：把 `idx` 这棵子树里所有"上一帧 Running"的节点走一遍 abort。
//
// ⚠ 递归而不是只处理自己：组合节点 Running 时，底下真正在跑的是叶子，
//   只停组合节点等于"把移动目标留着"。所以要一直递归到叶子。
void abortSubtree(TickScratch& sc, int idx) {
    if (idx < 0 || idx >= static_cast<int>(sc.tree->nodes.size())) return;
    if (idx < static_cast<int>(sc.aborted.size()) && sc.aborted[static_cast<std::size_t>(idx)])
        return;
    if (idx < static_cast<int>(sc.aborted.size()))
        sc.aborted[static_cast<std::size_t>(idx)] = 1;

    const BtNode& n = sc.tree->nodes[static_cast<std::size_t>(idx)];
    for (int c : n.children) abortSubtree(sc, c);

    if (btKindIsLeaf(n.kind) && sc.ops->abort) {
        sc.ops->abort(sc.ops->user, idx, n, *sc.bb);
    }
}

BtStatus tickNode(TickScratch& sc, BtState& st, int idx, float dt);

// 走一个子节点；走之前先把它上一帧遗留的 Running 收尾掉（如果它这一帧
// 不会被走到 —— 由调用方在"跳过"时处理，这里只管"走到"）。
BtStatus tickChild(TickScratch& sc, BtState& st, int idx, float dt) {
    return tickNode(sc, st, idx, dt);
}

// 上一帧 Running 的节点这一帧确定不会走到 → 收尾。
void abandonIfRunning(TickScratch& sc, BtState& st, int idx) {
    if (idx < 0 || idx >= static_cast<int>(st.nodes.size())) return;
    BtNodeState& ns = st.nodes[static_cast<std::size_t>(idx)];
    if (!ns.running) return;
    abortSubtree(sc, idx);
    ns.running = false;
    ns.elapsed = 0.0f;
}

BtStatus tickNode(TickScratch& sc, BtState& st, int idx, float dt) {
    const BtTree& tree = *sc.tree;
    if (idx < 0 || idx >= static_cast<int>(tree.nodes.size())) return BtStatus::Failure;

    const std::size_t i = static_cast<std::size_t>(idx);
    const BtNode& n = tree.nodes[i];
    BtNodeState& ns = st.nodes[i];

    if (i < sc.touched.size()) sc.touched[i] = 1;
    ns.everRan = true;

    // 冷却一律先扣（`dt <= 0` 不扣 —— 暂停时不该偷偷走完冷却）。
    if (ns.cooldownLeft > 0.0f && dt > 0.0f) {
        ns.cooldownLeft = std::max(0.0f, ns.cooldownLeft - dt);
    }

    switch (n.kind) {
    // ---------------------------------------------------------- 组合
    case BtKind::Selector: {
        // 任一成功即成功。Running 要**立刻**返回（下面的兄弟这一帧不该跑）。
        for (std::size_t k = 0; k < n.children.size(); ++k) {
            const int c = n.children[k];
            const BtStatus r = tickChild(sc, st, c, dt);
            if (r == BtStatus::Success) {
                // 后面还没走到的兄弟：上一帧若是 Running，这一帧被跳过了 → 收尾。
                for (std::size_t j = k + 1; j < n.children.size(); ++j) {
                    abandonIfRunning(sc, st, n.children[j]);
                }
                ns.last = BtStatus::Success;
                ns.running = false;
                ns.elapsed = 0.0f;
                return BtStatus::Success;
            }
            if (r == BtStatus::Running) {
                for (std::size_t j = k + 1; j < n.children.size(); ++j) {
                    abandonIfRunning(sc, st, n.children[j]);
                }
                ns.last = BtStatus::Running;
                ns.running = true;
                return BtStatus::Running;
            }
        }
        ns.last = BtStatus::Failure;
        ns.running = false;
        ns.elapsed = 0.0f;
        return BtStatus::Failure;
    }

    case BtKind::Sequence: {
        for (std::size_t k = 0; k < n.children.size(); ++k) {
            const int c = n.children[k];
            const BtStatus r = tickChild(sc, st, c, dt);
            if (r == BtStatus::Failure) {
                for (std::size_t j = k + 1; j < n.children.size(); ++j) {
                    abandonIfRunning(sc, st, n.children[j]);
                }
                ns.last = BtStatus::Failure;
                ns.running = false;
                ns.elapsed = 0.0f;
                return BtStatus::Failure;
            }
            if (r == BtStatus::Running) {
                for (std::size_t j = k + 1; j < n.children.size(); ++j) {
                    abandonIfRunning(sc, st, n.children[j]);
                }
                ns.last = BtStatus::Running;
                ns.running = true;
                return BtStatus::Running;
            }
        }
        ns.last = BtStatus::Success;
        ns.running = false;
        ns.elapsed = 0.0f;
        return BtStatus::Success;
    }

    case BtKind::Parallel: {
        // 全部子节点都跑（这正是它与 Selector/Sequence 的区别）。
        // 收口：
        //   RequireOne —— 任一 Success → Success；任一 Failure → Failure；
        //                 否则（还有 Running）→ Running。
        //   RequireAll —— 任一 Failure → Failure；全部 Success → Success；
        //                 否则 → Running。
        //
        // ⚠ 一旦提前收口，剩下的兄弟**仍然要 tick**（它们已经开始了），
        //   但收口之后的结果不再影响本次返回值。不 tick 的话"并行"的
        //   语义就退化成"谁先跑谁赢"。
        bool anySuccess = false;
        bool anyFailure = false;
        bool anyRunning = false;
        for (std::size_t k = 0; k < n.children.size(); ++k) {
            const BtStatus r = tickChild(sc, st, n.children[k], dt);
            if (r == BtStatus::Success) anySuccess = true;
            else if (r == BtStatus::Failure) anyFailure = true;
            else anyRunning = true;
        }
        BtStatus out;
        if (n.policy == BtParallelPolicy::RequireOne) {
            out = anySuccess ? BtStatus::Success
                             : (anyFailure ? BtStatus::Failure : BtStatus::Running);
        } else {
            out = anyFailure ? BtStatus::Failure
                             : (anyRunning ? BtStatus::Running : BtStatus::Success);
        }
        // RequireOne 收口成 Success/Failure 时，还在 Running 的兄弟这一帧
        // 之后不再被这棵树走到 → 收尾（否则"并行追击 + 并行巡逻"会留一个
        // 幽灵移动目标）。
        if (out != BtStatus::Running) {
            for (int c : n.children) abandonIfRunning(sc, st, c);
        }
        ns.last = out;
        ns.running = (out == BtStatus::Running);
        if (!ns.running) ns.elapsed = 0.0f;
        return out;
    }

    // ---------------------------------------------------------- 装饰
    case BtKind::Invert: {
        if (n.children.empty()) {
            ns.last = BtStatus::Failure;
            ns.running = false;
            return BtStatus::Failure;
        }
        const BtStatus r = tickChild(sc, st, n.children[0], dt);
        // Running 不反转（"正在做"没有反面）。
        const BtStatus out = (r == BtStatus::Success)   ? BtStatus::Failure
                             : (r == BtStatus::Failure) ? BtStatus::Success
                                                        : BtStatus::Running;
        ns.last = out;
        ns.running = (out == BtStatus::Running);
        if (!ns.running) ns.elapsed = 0.0f;
        return out;
    }

    case BtKind::Cooldown: {
        // 冷却中直接 Failure，**不 tick 子节点** —— 这正是冷却的意义
        // （省掉一次昂贵的动作）。⚠ 这里不收尾子节点：冷却里的子节点
        // 本来就没在 Running（成功之后才进冷却）。
        if (ns.cooldownLeft > 0.0f) {
            ns.last = BtStatus::Failure;
            ns.running = false;
            return BtStatus::Failure;
        }
        if (n.children.empty()) {
            ns.last = BtStatus::Failure;
            ns.running = false;
            return BtStatus::Failure;
        }
        const BtStatus r = tickChild(sc, st, n.children[0], dt);
        if (r == BtStatus::Success && n.a > 0.0f) {
            ns.cooldownLeft = n.a;
        }
        ns.last = r;
        ns.running = (r == BtStatus::Running);
        if (!ns.running) ns.elapsed = 0.0f;
        return r;
    }

    case BtKind::Timeout: {
        if (n.children.empty()) {
            ns.last = BtStatus::Failure;
            ns.running = false;
            return BtStatus::Failure;
        }
        // 超时先判、还是先 tick？**先 tick 再判**：否则"刚好在这一帧做完"
        // 的动作会被误判成超时。计时只在 Running 期间累加。
        const BtStatus r = tickChild(sc, st, n.children[0], dt);
        if (r == BtStatus::Running) {
            if (dt > 0.0f) ns.elapsed += dt;
            if (n.a > 0.0f && ns.elapsed >= n.a) {
                // 超时 = 中断：子节点必须收尾（否则移动目标留着）。
                abandonIfRunning(sc, st, n.children[0]);
                ns.last = BtStatus::Failure;
                ns.running = false;
                ns.elapsed = 0.0f;
                return BtStatus::Failure;
            }
            ns.last = BtStatus::Running;
            ns.running = true;
            return BtStatus::Running;
        }
        ns.last = r;
        ns.running = false;
        ns.elapsed = 0.0f;
        return r;
    }

    case BtKind::Retry: {
        if (n.children.empty()) {
            ns.last = BtStatus::Failure;
            ns.running = false;
            return BtStatus::Failure;
        }
        const BtStatus r = tickChild(sc, st, n.children[0], dt);
        if (r == BtStatus::Success) {
            ns.retriesUsed = 0;
            ns.last = BtStatus::Success;
            ns.running = false;
            ns.elapsed = 0.0f;
            return BtStatus::Success;
        }
        if (r == BtStatus::Running) {
            // Running 不消耗重试次数（它没失败）。
            ns.last = BtStatus::Running;
            ns.running = true;
            return BtStatus::Running;
        }
        // Failure：还能重试吗？`a` = 额外重试次数（0 = 不重试）。
        //
        // ⚠ 重试**不是当帧循环**到用完次数。同一帧里世界状态没变，一个
        //   确定性的条件/动作再跑一遍必然同样失败 —— 当帧重试是纯浪费，
        //   而"跑 N 遍"还会把这一帧的指令预算吃掉 N 份。
        //   所以：每帧只试一次，失败且还有重试额度时返回 **Running**
        //   （"还在尝试"，下一帧再试），额度用完才返回 Failure。
        const int maxRetries = static_cast<int>(std::lround(n.a));
        if (ns.retriesUsed < maxRetries) {
            ++ns.retriesUsed;
            ns.last = BtStatus::Running;
            ns.running = true;
            return BtStatus::Running;
        }
        ns.retriesUsed = 0;
        ns.last = BtStatus::Failure;
        ns.running = false;
        ns.elapsed = 0.0f;
        return BtStatus::Failure;
    }

    // ---------------------------------------------------------- 叶子
    case BtKind::Condition: {
        BtStatus out = BtStatus::Failure;
        if (!sc.ops->condition) {
            unknownOp(n, idx, "no-condition-handler");
            ns.last = BtStatus::Failure;
            ns.running = false;
            return BtStatus::Failure;
        }
        if (!sc.ops->condition(sc.ops->user, idx, n, *sc.bb, out)) {
            unknownOp(n, idx, "condition");
            ns.last = BtStatus::Failure;
            ns.running = false;
            return BtStatus::Failure;
        }
        // ⚠ 条件**不许 Running**。桥层返回 Running 会被记成 Failure：
        //   条件是问话，"正在问"没有意义；让它把树挂住的话，症状是
        //   "敌人卡在原地而每个节点都显示 Running"。
        if (out == BtStatus::Running) out = BtStatus::Failure;
        ns.last = out;
        ns.running = false;   // 条件永远不跨帧
        ns.elapsed = 0.0f;
        return out;
    }

    case BtKind::Action:
    default: {
        BtStatus out = BtStatus::Failure;
        if (!sc.ops->action) {
            unknownOp(n, idx, "no-action-handler");
            ns.last = BtStatus::Failure;
            ns.running = false;
            return BtStatus::Failure;
        }
        if (!sc.ops->action(sc.ops->user, idx, n, *sc.bb, dt, out)) {
            unknownOp(n, idx, "action");
            ns.last = BtStatus::Failure;
            ns.running = false;
            return BtStatus::Failure;
        }
        ns.last = out;
        ns.running = (out == BtStatus::Running);
        if (!ns.running) ns.elapsed = 0.0f;
        else if (dt > 0.0f) ns.elapsed += dt;
        return out;
    }
    }
}

} // namespace

// ---------------------------------------------------------------- 名字

const char* btStatusName(BtStatus s) {
    switch (s) {
    case BtStatus::Success: return "success";
    case BtStatus::Failure: return "failure";
    case BtStatus::Running: return "running";
    }
    return "?";
}

const char* btKindName(BtKind k) {
    switch (k) {
    case BtKind::Selector: return "selector";
    case BtKind::Sequence: return "sequence";
    case BtKind::Parallel: return "parallel";
    case BtKind::Invert: return "invert";
    case BtKind::Cooldown: return "cooldown";
    case BtKind::Timeout: return "timeout";
    case BtKind::Retry: return "retry";
    case BtKind::Condition: return "condition";
    case BtKind::Action: return "action";
    }
    return "?";
}

bool btKindFromName(const std::string& s, BtKind& out) {
    static const BtKind kAll[] = {
        BtKind::Selector, BtKind::Sequence, BtKind::Parallel, BtKind::Invert,
        BtKind::Cooldown, BtKind::Timeout,   BtKind::Retry,    BtKind::Condition,
        BtKind::Action,
    };
    for (BtKind k : kAll) {
        if (s == btKindName(k)) {
            out = k;
            return true;
        }
    }
    return false;
}

bool btKindIsLeaf(BtKind k) { return k == BtKind::Condition || k == BtKind::Action; }
bool btKindIsDecorator(BtKind k) {
    return k == BtKind::Invert || k == BtKind::Cooldown || k == BtKind::Timeout ||
           k == BtKind::Retry;
}
bool btKindIsComposite(BtKind k) {
    return k == BtKind::Selector || k == BtKind::Sequence || k == BtKind::Parallel;
}

const char* btPolicyName(BtParallelPolicy p) {
    return p == BtParallelPolicy::RequireOne ? "one" : "all";
}

bool btPolicyFromName(const std::string& s, BtParallelPolicy& out) {
    if (s == "one") {
        out = BtParallelPolicy::RequireOne;
        return true;
    }
    if (s == "all") {
        out = BtParallelPolicy::RequireAll;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- 黑板

const BtValue* Blackboard::find(const std::string& key) const {
    // 有序 → 二分。
    auto it = std::lower_bound(
        m_entries.begin(), m_entries.end(), key,
        [](const Entry& e, const std::string& k) { return e.key < k; });
    if (it == m_entries.end() || it->key != key) return nullptr;
    return &it->value;
}

float Blackboard::number(const std::string& key, float fallback) const {
    const BtValue* v = find(key);
    if (!v) return fallback;
    if (v->kind == BtValueKind::Number || v->kind == BtValueKind::Bool) return v->num;
    return fallback;
}

bool Blackboard::boolean(const std::string& key, bool fallback) const {
    const BtValue* v = find(key);
    if (!v) return fallback;
    if (v->kind == BtValueKind::Bool || v->kind == BtValueKind::Number) {
        return v->num != 0.0f;
    }
    return fallback;
}

void Blackboard::set(const std::string& key, BtValue v) {
    auto it = std::lower_bound(
        m_entries.begin(), m_entries.end(), key,
        [](const Entry& e, const std::string& k) { return e.key < k; });
    if (it != m_entries.end() && it->key == key) {
        it->value = v;   // 覆盖**保持原位** —— 键顺序不因写入顺序而变
        return;
    }
    m_entries.insert(it, Entry{key, v});
}

bool Blackboard::erase(const std::string& key) {
    auto it = std::lower_bound(
        m_entries.begin(), m_entries.end(), key,
        [](const Entry& e, const std::string& k) { return e.key < k; });
    if (it == m_entries.end() || it->key != key) return false;
    m_entries.erase(it);
    return true;
}

bool Blackboard::equals(const Blackboard& o) const {
    if (m_entries.size() != o.m_entries.size()) return false;
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
        const Entry& a = m_entries[i];
        const Entry& b = o.m_entries[i];
        if (a.key != b.key) return false;
        if (a.value.kind != b.value.kind) return false;
        // 逐位比（不用容差）：确定性判据要的是"同输入同输出"，不是"差不多"。
        if (a.value.kind == BtValueKind::Vec3) {
            if (a.value.x != b.value.x || a.value.y != b.value.y ||
                a.value.z != b.value.z)
                return false;
        } else if (a.value.kind == BtValueKind::Entity) {
            if (a.value.entityId != b.value.entityId ||
                a.value.entityGen != b.value.entityGen)
                return false;
        } else {
            if (a.value.num != b.value.num) return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------- tick

BtStatus btTick(const BtTree& tree, BtState& st, Blackboard& bb, const BtOps& ops, float dt) {
    if (tree.empty()) return BtStatus::Failure;

    const std::size_t count = tree.nodes.size();
    if (st.nodes.size() != count) {
        // 资产变了（热重载 / 换树）：运行态整份作废。
        // ⚠ 不做"按下标沿用" —— 节点下标换了之后，沿用的 elapsed / 冷却
        //   会挂到另一个节点上，症状是"某个节点莫名进入冷却"。
        st.nodes.assign(count, BtNodeState{});
    }

    TickScratch sc;
    sc.tree = &tree;
    sc.ops = &ops;
    sc.bb = &bb;
    sc.touched.assign(count, 0);
    sc.aborted.assign(count, 0);

    ++st.ticks;
    const BtStatus out = tickNode(sc, st, tree.root, dt);

    // 这一帧没被走到、但上一帧还在 Running 的节点 → 一定收尾。
    // （父节点切走、Selector 提前返回、Timeout 超时……全部由这一条兜底。）
    for (std::size_t i = 0; i < count; ++i) {
        if (!sc.touched[i] && st.nodes[i].running) {
            abandonIfRunning(sc, st, static_cast<int>(i));
        }
    }
    return out;
}

void btAbortAll(const BtTree& tree, BtState& st, Blackboard& bb, const BtOps& ops) {
    if (tree.empty()) {
        st.reset();
        return;
    }
    if (st.nodes.size() != tree.nodes.size()) {
        st.nodes.assign(tree.nodes.size(), BtNodeState{});
    }
    TickScratch sc;
    sc.tree = &tree;
    sc.ops = &ops;
    sc.bb = &bb;
    sc.touched.assign(tree.nodes.size(), 0);
    sc.aborted.assign(tree.nodes.size(), 0);

    // 从根往下把还在 Running 的都收尾（走子树而不是每个下标单独收尾，
    // 免得同一个叶子的 abort 被调两遍）。
    if (tree.root >= 0 && tree.root < static_cast<int>(tree.nodes.size())) {
        abortSubtree(sc, tree.root);
    }
    for (BtNodeState& ns : st.nodes) {
        ns.running = false;
        ns.elapsed = 0.0f;
    }
}

// ---------------------------------------------------------------- 校验

BtValidation btValidate(const BtTree& tree) {
    BtValidation v;
    auto issue = [&v](const char* code, const std::string& detail) {
        v.ok = false;
        v.issues.push_back(BtIssue{code, detail});
    };

    const int n = static_cast<int>(tree.nodes.size());
    if (n == 0) {
        issue("empty", "nodes=0");
        return v;
    }
    if (tree.root < 0 || tree.root >= n) {
        issue("bad-root", std::to_string(tree.root));
        return v;
    }

    // 每个节点的父亲（-1 = 没有）。用来查共享子节点。
    std::vector<int> parent(static_cast<std::size_t>(n), -1);
    for (int i = 0; i < n; ++i) {
        const BtNode& node = tree.nodes[static_cast<std::size_t>(i)];
        const std::string where = "node=" + std::to_string(i);

        for (int c : node.children) {
            if (c < 0 || c >= n) {
                issue("child-out-of-range", where + " child=" + std::to_string(c));
                continue;
            }
            if (c == i) {
                issue("self-child", where);
                continue;
            }
            if (parent[static_cast<std::size_t>(c)] >= 0) {
                // 行为树是树不是图：共享子节点会让"中断收尾"停掉别人的动作。
                issue("shared-child", where + " child=" + std::to_string(c) +
                                          " already-parent=" +
                                          std::to_string(parent[static_cast<std::size_t>(c)]));
                continue;
            }
            parent[static_cast<std::size_t>(c)] = i;
        }

        if (btKindIsLeaf(node.kind)) {
            if (!node.children.empty()) issue("leaf-has-children", where);
            if (node.op.empty()) issue("leaf-missing-op", where);
        } else if (node.children.empty()) {
            issue("no-children", where + " kind=" + btKindName(node.kind));
        }

        if ((node.kind == BtKind::Cooldown || node.kind == BtKind::Timeout ||
             node.kind == BtKind::Retry) &&
            node.a < 0.0f) {
            issue("negative-duration", where + " kind=" + btKindName(node.kind));
        }
    }

    // 环 / 可达性：从 root 做三色 DFS。
    // （树形 + 单一父亲已经排除了大部分环，但 children 里可能直接写出一个
    //   环而每个节点的父亲只有一个 —— 例如 A→B→A 会让 B 的父亲是 A、
    //   A 的父亲是 B，仍然各自只有一个父亲。所以必须真的走一遍。）
    //
    // ⚠ 显式栈版本**不能**"pop 就置黑"：A→B→A 里回到 A 时，A 若已是黑色
    //   就看不出环了。节点必须**保持灰色直到它所有子节点都走完**，
    //   所以帧里要记"下一个待走的子节点下标"。
    std::vector<uint8_t> color(static_cast<std::size_t>(n), 0);  // 0 白 1 灰 2 黑
    struct Frame {
        int node;
        std::size_t next;
    };
    std::vector<Frame> stack;
    color[static_cast<std::size_t>(tree.root)] = 1;
    stack.push_back(Frame{tree.root, 0});
    while (!stack.empty()) {
        const int cur = stack.back().node;
        const std::size_t next = stack.back().next;
        const BtNode& node = tree.nodes[static_cast<std::size_t>(cur)];
        if (next >= node.children.size()) {
            color[static_cast<std::size_t>(cur)] = 2;   // 子节点走完 → 置黑
            stack.pop_back();
            continue;
        }
        // ⚠ 先自增再走：`stack.back()` 会被下面的 push_back 失效。
        ++stack.back().next;
        const int c = node.children[next];
        if (c < 0 || c >= n) continue;
        const uint8_t cc = color[static_cast<std::size_t>(c)];
        if (cc == 1) {
            issue("cycle", "at=" + std::to_string(c));
        } else if (cc == 0) {
            color[static_cast<std::size_t>(c)] = 1;
            stack.push_back(Frame{c, 0});
        }
        // cc == 2：已完成。行为树里那是"共享子节点"，上面已经报过了。
    }
    return v;
}

int btReachableCount(const BtTree& tree) {
    if (tree.empty()) return 0;
    const int n = static_cast<int>(tree.nodes.size());
    std::vector<uint8_t> seen(static_cast<std::size_t>(n), 0);
    std::vector<int> stack;
    stack.push_back(tree.root);
    seen[static_cast<std::size_t>(tree.root)] = 1;
    int count = 0;
    while (!stack.empty()) {
        const int cur = stack.back();
        stack.pop_back();
        ++count;
        for (int c : tree.nodes[static_cast<std::size_t>(cur)].children) {
            if (c < 0 || c >= n) continue;
            if (seen[static_cast<std::size_t>(c)]) continue;
            seen[static_cast<std::size_t>(c)] = 1;
            stack.push_back(c);
        }
    }
    return count;
}

// ---------------------------------------------------------------- JSON

namespace {

json nodeToJson(const BtNode& n) {
    json j = json::object();
    j["kind"] = btKindName(n.kind);
    if (!n.name.empty()) j["name"] = n.name;
    if (!n.op.empty()) j["op"] = n.op;
    if (!n.arg.empty()) j["arg"] = n.arg;
    if (n.a != 0.0f) j["a"] = n.a;
    if (n.b != 0.0f) j["b"] = n.b;
    if (n.kind == BtKind::Parallel) j["policy"] = btPolicyName(n.policy);
    if (!n.children.empty()) {
        json c = json::array();
        for (int ch : n.children) c.push_back(ch);
        j["children"] = std::move(c);
    }
    if (n.x != 0.0f || n.y != 0.0f) {
        j["x"] = n.x;
        j["y"] = n.y;
    }
    return j;
}

bool nodeFromJson(const json& j, BtNode& out) {
    if (!j.is_object()) return false;
    if (!j.contains("kind") || !j["kind"].is_string()) return false;
    BtKind k;
    if (!btKindFromName(j["kind"].get<std::string>(), k)) return false;
    out = BtNode{};
    out.kind = k;
    if (j.contains("name") && j["name"].is_string()) out.name = j["name"].get<std::string>();
    if (j.contains("op") && j["op"].is_string()) out.op = j["op"].get<std::string>();
    if (j.contains("arg") && j["arg"].is_string()) out.arg = j["arg"].get<std::string>();
    if (j.contains("a") && j["a"].is_number()) out.a = j["a"].get<float>();
    if (j.contains("b") && j["b"].is_number()) out.b = j["b"].get<float>();
    if (j.contains("policy") && j["policy"].is_string()) {
        BtParallelPolicy p;
        // 未知 policy 名 → 保持默认，**不**让整份资产加载失败。
        if (btPolicyFromName(j["policy"].get<std::string>(), p)) out.policy = p;
    }
    if (j.contains("children") && j["children"].is_array()) {
        for (const auto& c : j["children"]) {
            if (c.is_number_integer()) out.children.push_back(c.get<int>());
        }
    }
    if (j.contains("x") && j["x"].is_number()) out.x = j["x"].get<float>();
    if (j.contains("y") && j["y"].is_number()) out.y = j["y"].get<float>();
    return true;
}

json valueToJson(const BtValue& v) {
    json j = json::object();
    switch (v.kind) {
    case BtValueKind::Number:
        j["t"] = "num";
        j["v"] = v.num;
        break;
    case BtValueKind::Bool:
        j["t"] = "bool";
        j["v"] = v.num != 0.0f;
        break;
    case BtValueKind::Vec3: {
        j["t"] = "vec3";
        json a = json::array();
        a.push_back(v.x);
        a.push_back(v.y);
        a.push_back(v.z);
        j["v"] = std::move(a);
        break;
    }
    case BtValueKind::Entity:
        // 槽位 + 代际都存：只存槽位的话，实体被销毁复用后黑板会指向别人。
        j["t"] = "ent";
        j["v"] = v.entityId;
        j["g"] = v.entityGen;
        break;
    }
    return j;
}

bool valueFromJson(const json& j, BtValue& out) {
    if (!j.is_object()) return false;
    if (!j.contains("t") || !j["t"].is_string()) return false;
    const std::string t = j["t"].get<std::string>();
    out = BtValue{};
    if (t == "num") {
        if (!j.contains("v") || !j["v"].is_number()) return false;
        out = BtValue::number(j["v"].get<float>());
        return true;
    }
    if (t == "bool") {
        if (!j.contains("v") || !j["v"].is_boolean()) return false;
        out = BtValue::boolean(j["v"].get<bool>());
        return true;
    }
    if (t == "vec3") {
        if (!j.contains("v") || !j["v"].is_array() || j["v"].size() != 3) return false;
        out = BtValue::vec3(j["v"][0].get<float>(), j["v"][1].get<float>(),
                            j["v"][2].get<float>());
        return true;
    }
    if (t == "ent") {
        if (!j.contains("v") || !j["v"].is_number_unsigned()) return false;
        const uint32_t id = j["v"].get<uint32_t>();
        const uint32_t gen = (j.contains("g") && j["g"].is_number_unsigned())
                                 ? j["g"].get<uint32_t>()
                                 : 0u;
        out = BtValue::entity(id, gen);
        return true;
    }
    return false;   // 未知类型 → 拒绝（不猜成 0）
}

} // namespace

std::string btToJson(const BtTree& tree) {
    json j = json::object();
    j["name"] = tree.name;
    j["root"] = tree.root;
    json arr = json::array();
    for (const BtNode& n : tree.nodes) arr.push_back(nodeToJson(n));
    j["nodes"] = std::move(arr);
    return j.dump(2);
}

bool btFromJson(const std::string& text, BtTree& out) {
    json j;
    try {
        j = json::parse(text);
    } catch (...) {
        return false;
    }
    if (!j.is_object()) return false;
    if (!j.contains("nodes") || !j["nodes"].is_array()) return false;

    BtTree t;
    if (j.contains("name") && j["name"].is_string()) t.name = j["name"].get<std::string>();
    t.root = (j.contains("root") && j["root"].is_number_integer()) ? j["root"].get<int>() : -1;

    for (const auto& nj : j["nodes"]) {
        BtNode n;
        // 一个节点解析失败 → 整份资产拒绝。理由：下标是**位置引用**，
        // 跳过一个节点会让后面所有 children 错位到别的节点上 —— 那样的
        // 树能跑，但跑的是另一棵树，比直接报错难查一百倍。
        if (!nodeFromJson(nj, n)) return false;
        t.nodes.push_back(std::move(n));
    }
    out = std::move(t);
    return true;
}

std::string blackboardToJson(const Blackboard& bb) {
    json j = json::object();
    for (const auto& e : bb.entries()) {
        j[e.key] = valueToJson(e.value);
    }
    return j.dump(2);
}

bool blackboardFromJson(const std::string& text, Blackboard& out) {
    json j;
    try {
        j = json::parse(text);
    } catch (...) {
        return false;
    }
    if (!j.is_object()) return false;
    Blackboard bb;
    for (auto it = j.begin(); it != j.end(); ++it) {
        BtValue v;
        if (!valueFromJson(it.value(), v)) return false;   // 一个坏值 → 整份拒绝
        bb.set(it.key(), v);
    }
    out = std::move(bb);
    return true;
}

} // namespace ai
