// ============================================================
// ai/AiSelfTest.cpp —— 行为树 + 感知验收（`Game.exe --selftest ai`）
// ============================================================

#include "ai/AiSelfTest.h"

#include "ai/BehaviorTree.h"
#include "ai/Perception.h"
#include "core/Logger.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace ai {

namespace {

int g_pass = 0;
int g_fail = 0;

void report(const char* name, double actual, double expected, double tol = 0.0) {
    const bool ok = (actual - expected) <= tol && (expected - actual) <= tol;
    VK_LOG_INFO("AI-TEST %s actual=%.6f expected=%.6f tol=%.6f result=%s", name, actual,
                expected, tol, ok ? "PASS" : "FAIL");
    if (ok) ++g_pass;
    else ++g_fail;
}

void reportFlag(const char* name, bool ok, const std::string& detail = {}) {
    VK_LOG_INFO("AI-TEST %s actual=%d expected=1 tol=0 detail=%s result=%s", name, ok ? 1 : 0,
                detail.c_str(), ok ? "PASS" : "FAIL");
    if (ok) ++g_pass;
    else ++g_fail;
}

const char* statusCode(BtStatus s) {
    switch (s) {
    case BtStatus::Success: return "S";
    case BtStatus::Failure: return "F";
    case BtStatus::Running: return "R";
    }
    return "?";
}

// ------------------------------------------------------------ 测试用叶子
//
// 内核不认识"什么是 nav"，所以自检自带一套最小 op 表：
//   条件：`always` / `never` / `bbFlag`（读黑板 arg 键）/ `count`（第 N 次成功）
//   动作：`ok` / `fail` / `run`（恒 Running）/ `runN`（arg 次后 Success）
//        / `setFlag`（写黑板）/ `countRuns`（每帧 +1 并 Running）
// 这样每一组都能构造出"两种实现结果不同"的输入。

struct Fixture {
    Blackboard bb;
    int abortCalls = 0;
    int abortedNode = -1;
    int runs = 0;            // `runN` 用：这一帧已经跑过几次
    std::vector<std::string> trace;   // 走过的叶子 op（顺序判据）

    void reset() {
        bb.clear();
        abortCalls = 0;
        abortedNode = -1;
        runs = 0;
        trace.clear();
    }
};

bool condFn(void* user, int nodeIndex, const BtNode& n, const Blackboard& bb, BtStatus& out) {
    Fixture* f = static_cast<Fixture*>(user);
    (void)nodeIndex;
    if (n.op == "always") {
        out = BtStatus::Success;
        return true;
    }
    if (n.op == "never") {
        out = BtStatus::Failure;
        return true;
    }
    if (n.op == "bbFlag") {
        out = bb.boolean(n.arg, false) ? BtStatus::Success : BtStatus::Failure;
        return true;
    }
    if (n.op == "running") {
        // 故意让**条件**返回 Running：内核必须把它夹成 Failure。
        out = BtStatus::Running;
        return true;
    }
    (void)f;
    return false;   // 不认识
}

bool actFn(void* user, int nodeIndex, const BtNode& n, Blackboard& bb, float dt,
           BtStatus& out) {
    Fixture* f = static_cast<Fixture*>(user);
    (void)nodeIndex;
    (void)dt;
    f->trace.push_back(n.op);
    if (n.op == "ok") {
        out = BtStatus::Success;
        return true;
    }
    if (n.op == "fail") {
        out = BtStatus::Failure;
        return true;
    }
    if (n.op == "run") {
        out = BtStatus::Running;
        return true;
    }
    if (n.op == "runN") {
        // 前 `a` 帧 Running，之后 Success。`a <= 0` = 立刻成功。
        const int need = static_cast<int>(std::lround(n.a));
        ++f->runs;
        out = (f->runs > need) ? BtStatus::Success : BtStatus::Running;
        return true;
    }
    if (n.op == "setFlag") {
        bb.setBool(n.arg, true);
        out = BtStatus::Success;
        return true;
    }
    if (n.op == "countRuns") {
        // 每次进都把黑板键 +1 并保持 Running —— 用来判"这一帧到底被走了几次"。
        bb.setNumber(n.arg, bb.number(n.arg, 0.0f) + 1.0f);
        out = BtStatus::Running;
        return true;
    }
    return false;   // 不认识
}

void abortFn(void* user, int nodeIndex, const BtNode& n, Blackboard& bb) {
    Fixture* f = static_cast<Fixture*>(user);
    (void)n;
    (void)bb;
    ++f->abortCalls;
    f->abortedNode = nodeIndex;
}

BtOps opsOf(Fixture& f) {
    BtOps o;
    o.condition = condFn;
    o.action = actFn;
    o.abort = abortFn;
    o.user = &f;
    return o;
}

// 建节点的小工具。
BtNode leaf(BtKind k, const char* op, const char* arg = "", float a = 0.0f) {
    BtNode n;
    n.kind = k;
    n.op = op;
    n.arg = arg;
    n.a = a;
    return n;
}

BtNode comp(BtKind k, std::vector<int> kids) {
    BtNode n;
    n.kind = k;
    n.children = std::move(kids);
    return n;
}

// ------------------------------------------------------------ A 内核语义

void groupSemantics() {
    Fixture f;
    const BtOps ops = opsOf(f);

    // ---- Selector：任一成功即成功，且**后面的兄弟不该被走** ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Selector, {1, 2}));
        t.nodes.push_back(leaf(BtKind::Condition, "always"));
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Selector 任一成功 → Success", r == BtStatus::Success, statusCode(r));
        // 关键：第二个兄弟没被走到（"挑一个能做的"不该全做一遍）。
        reportFlag("[A] Selector 成功即短路（兄弟未走）", f.trace.empty(),
                   "traced=" + std::to_string(f.trace.size()));
    }

    // ---- Selector：全失败 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Selector, {1, 2}));
        t.nodes.push_back(leaf(BtKind::Condition, "never"));
        t.nodes.push_back(leaf(BtKind::Condition, "never"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Selector 全失败 → Failure", r == BtStatus::Failure, statusCode(r));
    }

    // ---- Sequence：全部成功才成功 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Sequence, {1, 2}));
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Sequence 全成功 → Success", r == BtStatus::Success, statusCode(r));
        reportFlag("[A] Sequence 两个动作都走到了", f.trace.size() == 2,
                   "traced=" + std::to_string(f.trace.size()));
    }

    // ---- Sequence：中间失败 → 短路，后面的不执行 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Sequence, {1, 2, 3}));
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.nodes.push_back(leaf(BtKind::Action, "fail"));
        t.nodes.push_back(leaf(BtKind::Action, "ok"));   // 不该走到
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Sequence 中间失败 → Failure", r == BtStatus::Failure, statusCode(r));
        reportFlag("[A] Sequence 失败即短路（第三个未走）", f.trace.size() == 2,
                   "traced=" + std::to_string(f.trace.size()));
    }

    // ---- Invert：Success ↔ Failure，Running 不变 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Invert, {1}));
        t.nodes.push_back(leaf(BtKind::Condition, "always"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Invert(Success) → Failure", r == BtStatus::Failure, statusCode(r));
    }
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Invert, {1}));
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Invert(Running) → Running（不变）", r == BtStatus::Running,
                   statusCode(r));
    }

    // ---- Cooldown：成功后 a 秒内直接 Failure，且**不 tick 子节点** ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Cooldown, {1}));
        t.nodes[0].a = 1.0f;
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        BtState st;
        const BtStatus r1 = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Cooldown 首次 → Success", r1 == BtStatus::Success, statusCode(r1));
        const std::size_t tracedAfterFirst = f.trace.size();
        // 冷却 1 秒：0.5 秒后仍在冷却。
        const BtStatus r2 = btTick(t, st, f.bb, ops, 0.5f);
        reportFlag("[A] Cooldown 冷却中 → Failure", r2 == BtStatus::Failure, statusCode(r2));
        reportFlag("[A] Cooldown 冷却中不 tick 子节点", f.trace.size() == tracedAfterFirst,
                   "traced=" + std::to_string(f.trace.size()));
        // 再过 0.6 秒 → 冷却走完，恢复可用。
        const BtStatus r3 = btTick(t, st, f.bb, ops, 0.6f);
        reportFlag("[A] Cooldown 走完后恢复 → Success", r3 == BtStatus::Success,
                   statusCode(r3));
    }

    // ---- Cooldown：dt <= 0 时冷却**不扣**（暂停不该偷偷走完）----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Cooldown, {1}));
        t.nodes[0].a = 1.0f;
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        BtState st;
        btTick(t, st, f.bb, ops, 0.016f);        // 进冷却
        const BtStatus r1 = btTick(t, st, f.bb, ops, 0.0f);
        const BtStatus r2 = btTick(t, st, f.bb, ops, 0.0f);
        reportFlag("[A] dt=0 时冷却不前进", r1 == BtStatus::Failure && r2 == BtStatus::Failure,
                   std::string(statusCode(r1)) + statusCode(r2));
    }

    // ---- Timeout：Running 超过 a 秒 → Failure，并**收尾子节点** ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Timeout, {1}));
        t.nodes[0].a = 1.0f;
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.root = 0;
        BtState st;
        const BtStatus r1 = btTick(t, st, f.bb, ops, 0.4f);
        reportFlag("[A] Timeout 未超时 → Running", r1 == BtStatus::Running, statusCode(r1));
        reportFlag("[A] Timeout 未超时不收尾", f.abortCalls == 0,
                   "aborts=" + std::to_string(f.abortCalls));
        const BtStatus r2 = btTick(t, st, f.bb, ops, 0.7f);
        reportFlag("[A] Timeout 超时 → Failure", r2 == BtStatus::Failure, statusCode(r2));
        reportFlag("[A] Timeout 超时收尾了子节点", f.abortCalls == 1,
                   "aborts=" + std::to_string(f.abortCalls));
    }

    // ---- Retry：每帧只试一次，失败且有额度 → Running；额度用完 → Failure ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Retry, {1}));
        t.nodes[0].a = 2.0f;   // 额外重试 2 次
        t.nodes.push_back(leaf(BtKind::Action, "fail"));
        t.root = 0;
        BtState st;
        // 第 1 帧：首次尝试失败，用掉 1 次额度 → Running（还在尝试）。
        const BtStatus r1 = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Retry 有额度时返回 Running", r1 == BtStatus::Running,
                   statusCode(r1));
        reportFlag("[A] Retry 每帧只试一次", f.trace.size() == 1,
                   "traced=" + std::to_string(f.trace.size()));
        // 第 2 帧：再试一次，用掉第 2 次额度 → 仍是 Running。
        const BtStatus r2 = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Retry 第 2 帧仍 Running", r2 == BtStatus::Running, statusCode(r2));
        // 第 3 帧：额度用完 → Failure。
        const BtStatus r3 = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Retry 额度用完 → Failure", r3 == BtStatus::Failure, statusCode(r3));
        reportFlag("[A] Retry 共尝试 3 次（1+2）", f.trace.size() == 3,
                   "traced=" + std::to_string(f.trace.size()));
        reportFlag("[A] Retry 失败时不收尾子节点", f.abortCalls == 0,
                   "aborts=" + std::to_string(f.abortCalls));
    }

    // ---- Retry：成功即清零额度 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Retry, {1}));
        t.nodes[0].a = 2.0f;
        t.nodes.push_back(leaf(BtKind::Action, "fail"));
        t.root = 0;
        BtState st;
        btTick(t, st, f.bb, ops, 0.016f);   // 用掉 1 次
        // 换成会成功的动作。
        t.nodes[1] = leaf(BtKind::Action, "ok");
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Retry 中途成功 → Success", r == BtStatus::Success, statusCode(r));
        // 成功后额度清零：再失败应该重新有 2 次额度。
        t.nodes[1] = leaf(BtKind::Action, "fail");
        const BtStatus r2 = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Retry 成功后额度清零", r2 == BtStatus::Running, statusCode(r2));
    }

    // ---- Retry：a = 0 不重试 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Retry, {1}));
        t.nodes[0].a = 0.0f;
        t.nodes.push_back(leaf(BtKind::Action, "fail"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Retry a=0 不重试", r == BtStatus::Failure && f.trace.size() == 1,
                   std::string(statusCode(r)) + " traced=" + std::to_string(f.trace.size()));
    }

    // ---- Retry：Running 不消耗重试次数 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Retry, {1}));
        t.nodes[0].a = 1.0f;
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.root = 0;
        BtState st;
        btTick(t, st, f.bb, ops, 0.016f);
        btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Retry(Running) 每帧只走一次", f.trace.size() == 2,
                   "traced=" + std::to_string(f.trace.size()));
        reportFlag("[A] Retry(Running) 不收尾", f.abortCalls == 0,
                   "aborts=" + std::to_string(f.abortCalls));
    }

    // ---- Parallel RequireOne：全跑，任一成功即成功 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Parallel, {1, 2}));
        t.nodes[0].policy = BtParallelPolicy::RequireOne;
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Parallel(one) 任一成功 → Success", r == BtStatus::Success,
                   statusCode(r));
        // 关键：并行的兄弟**都**要跑（这正是它与 Selector 的区别）。
        reportFlag("[A] Parallel 两个兄弟都走了", f.trace.size() == 2,
                   "traced=" + std::to_string(f.trace.size()));
    }

    // ---- Parallel RequireAll：还有 Running → Running ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Parallel, {1, 2}));
        t.nodes[0].policy = BtParallelPolicy::RequireAll;
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] Parallel(all) 有 Running → Running", r == BtStatus::Running,
                   statusCode(r));
    }

    // ---- 条件节点返回 Running 必须被夹成 Failure ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(leaf(BtKind::Condition, "running"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] 条件返回 Running 被夹成 Failure", r == BtStatus::Failure,
                   statusCode(r));
    }

    // ---- 未知 op → Failure（不静默成功）----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(leaf(BtKind::Action, "noSuchOp"));
        t.root = 0;
        BtState st;
        const BtStatus r = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[A] 未知 op → Failure", r == BtStatus::Failure, statusCode(r));
    }

    // ---- 空树 / 缺回调 → Failure，不崩 ----
    {
        BtTree t;
        BtState st;
        Blackboard bb;
        const BtStatus r = btTick(t, st, bb, ops, 0.016f);
        reportFlag("[A] 空树 → Failure", r == BtStatus::Failure, statusCode(r));

        BtTree t2;
        t2.nodes.push_back(leaf(BtKind::Action, "ok"));
        t2.root = 0;
        BtOps empty;
        BtState st2;
        const BtStatus r2 = btTick(t2, st2, bb, empty, 0.016f);
        reportFlag("[A] 缺回调 → Failure（不崩）", r2 == BtStatus::Failure, statusCode(r2));
    }
}

// ------------------------------------------------------------ B Running 与中断

void groupRunning() {
    Fixture f;
    const BtOps ops = opsOf(f);

    // ---- Running 跨帧存活：runN 跑够次数才成功 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(leaf(BtKind::Action, "runN", "", 2.0f));  // 前 2 帧 Running
        t.root = 0;
        BtState st;
        const BtStatus r1 = btTick(t, st, f.bb, ops, 0.016f);
        const BtStatus r2 = btTick(t, st, f.bb, ops, 0.016f);
        const BtStatus r3 = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[B] runN 第 1 帧 Running", r1 == BtStatus::Running, statusCode(r1));
        reportFlag("[B] runN 第 2 帧 Running", r2 == BtStatus::Running, statusCode(r2));
        reportFlag("[B] runN 第 3 帧 Success", r3 == BtStatus::Success, statusCode(r3));
        reportFlag("[B] Running 期间不收尾", f.abortCalls == 0,
                   "aborts=" + std::to_string(f.abortCalls));
    }

    // ---- 中断收尾：Selector 第一帧走第二个（Running），第二帧第一个成功 ----
    // 第一帧：cond1 失败 → 走 act2（Running）。
    // 第二帧：cond1 成功 → act2 这一帧**没被走到**，而它上一帧 Running → 必须收尾。
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Selector, {1, 2}));
        t.nodes.push_back(leaf(BtKind::Condition, "bbFlag", "go"));
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.root = 0;
        BtState st;

        const BtStatus r1 = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[B] 第 1 帧走第二支 → Running", r1 == BtStatus::Running, statusCode(r1));
        reportFlag("[B] 第 1 帧未收尾", f.abortCalls == 0,
                   "aborts=" + std::to_string(f.abortCalls));

        f.bb.setBool("go", true);
        const BtStatus r2 = btTick(t, st, f.bb, ops, 0.016f);
        reportFlag("[B] 第 2 帧第一支成功", r2 == BtStatus::Success, statusCode(r2));
        // ★ 这条是整个 B 组的核心：漏了它的症状是"敌人一边追击一边还保持着
        //   上一个动作的移动目标"，而不报错。
        reportFlag("[B] 被跳过的 Running 节点被收尾", f.abortCalls == 1,
                   "aborts=" + std::to_string(f.abortCalls));
        reportFlag("[B] 收尾的是那个 Running 的叶子", f.abortedNode == 2,
                   "node=" + std::to_string(f.abortedNode));
    }

    // ---- 递归收尾：组合节点 Running 时，真正在跑的是叶子 ----
    {
        f.reset();
        BtTree t;
        // root(Selector) → [ cond(never), seq(1) ]
        //                 seq → [ act(run) ]
        t.nodes.push_back(comp(BtKind::Selector, {1, 2}));
        t.nodes.push_back(leaf(BtKind::Condition, "bbFlag", "go"));
        t.nodes.push_back(comp(BtKind::Sequence, {3}));
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.root = 0;
        BtState st;

        btTick(t, st, f.bb, ops, 0.016f);   // 走 seq → 叶子 Running
        f.bb.setBool("go", true);
        btTick(t, st, f.bb, ops, 0.016f);   // 切到 cond，整个 seq 子树被跳过
        // 收尾要落到**叶子**（下标 3），不是停在组合节点上。
        reportFlag("[B] 收尾递归到叶子", f.abortedNode == 3,
                   "node=" + std::to_string(f.abortedNode));
        reportFlag("[B] 叶子只收尾一次", f.abortCalls == 1,
                   "aborts=" + std::to_string(f.abortCalls));
    }

    // ---- Parallel 收口后，还在 Running 的兄弟要收尾 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Parallel, {1, 2}));
        t.nodes[0].policy = BtParallelPolicy::RequireOne;
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.root = 0;
        BtState st;
        btTick(t, st, f.bb, ops, 0.016f);
        // 这一帧整体 Success → 那个 Running 的兄弟不再会被走到 → 收尾。
        reportFlag("[B] Parallel 收口后 Running 兄弟被收尾", f.abortCalls == 1,
                   "aborts=" + std::to_string(f.abortCalls));
        reportFlag("[B] 收尾的是 Running 的那个", f.abortedNode == 2,
                   "node=" + std::to_string(f.abortedNode));
    }

    // ---- btAbortAll：整棵树的 Running 全收尾 ----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Parallel, {1, 2}));
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.nodes.push_back(leaf(BtKind::Action, "run"));
        t.root = 0;
        BtState st;
        btTick(t, st, f.bb, ops, 0.016f);
        btAbortAll(t, st, f.bb, ops);
        reportFlag("[B] btAbortAll 两个 Running 都收尾", f.abortCalls == 2,
                   "aborts=" + std::to_string(f.abortCalls));
        bool anyRunning = false;
        for (const BtNodeState& ns : st.nodes) {
            if (ns.running) anyRunning = true;
        }
        reportFlag("[B] btAbortAll 后无 Running 残留", !anyRunning);
    }

    // ---- 换树后运行态整份作废（节点下标换了，不能沿用）----
    {
        f.reset();
        BtTree t;
        t.nodes.push_back(comp(BtKind::Cooldown, {1}));
        t.nodes[0].a = 10.0f;
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        BtState st;
        btTick(t, st, f.bb, ops, 0.016f);   // 进 10 秒冷却
        // 换成另一棵节点数不同的树。
        BtTree t2;
        t2.nodes.push_back(leaf(BtKind::Action, "ok"));
        t2.root = 0;
        const BtStatus r = btTick(t2, st, f.bb, ops, 0.016f);
        // 若沿用了旧运行态，冷却会挂到新节点上 → 变成 Failure。
        reportFlag("[B] 换树后运行态重置（不沿用冷却）", r == BtStatus::Success,
                   statusCode(r));
    }
}

// ------------------------------------------------------------ C 黑板

void groupBlackboard() {
    Blackboard bb;
    bb.setNumber("zeta", 1.0f);
    bb.setNumber("alpha", 2.0f);
    bb.setNumber("mid", 3.0f);

    // 插入顺序是 zeta / alpha / mid，但遍历必须按字典序。
    const auto& es = bb.entries();
    reportFlag("[C] 遍历按 key 字典序", es.size() == 3 && es[0].key == "alpha" &&
                                             es[1].key == "mid" && es[2].key == "zeta",
               es.empty() ? "empty" : es[0].key);

    // 覆盖保持原位（键顺序不因写入顺序而变）。
    bb.setNumber("alpha", 9.0f);
    reportFlag("[C] 覆盖保持原位", bb.entries()[0].key == "alpha" && bb.number("alpha") == 9.0f,
               bb.entries()[0].key);
    reportFlag("[C] 覆盖不增加条数", bb.size() == 3, "size=" + std::to_string(bb.size()));

    // 读不到 → fallback，不插入。
    reportFlag("[C] 读不到返回 fallback", bb.number("nope", 42.0f) == 42.0f);
    reportFlag("[C] 读不到不插入", bb.size() == 3, "size=" + std::to_string(bb.size()));

    // 类型不匹配 → fallback（不是静默当 0）。
    bb.set("pos", BtValue::vec3(1.0f, 2.0f, 3.0f));
    reportFlag("[C] 类型不匹配返回 fallback（不当 0）", bb.number("pos", 7.0f) == 7.0f,
               std::to_string(bb.number("pos", 7.0f)));
    reportFlag("[C] find 拿到原值", bb.find("pos") != nullptr &&
                                        bb.find("pos")->kind == BtValueKind::Vec3);

    // 删除。
    reportFlag("[C] erase 命中", bb.erase("mid") && bb.size() == 3);
    reportFlag("[C] erase 未命中返回 false", !bb.erase("mid"));

    // 逐位相等。
    Blackboard a, b;
    a.setNumber("x", 1.0f);
    b.setNumber("x", 1.0f);
    reportFlag("[C] 同内容 equals", a.equals(b));
    b.setNumber("x", 1.0000001f);
    // 逐位比：差一点点就不相等（确定性判据要的是"同输入同输出"）。
    reportFlag("[C] 微小差异不算相等（逐位）", !a.equals(b));

    // 实体值带代际。
    Blackboard e;
    e.set("t", BtValue::entity(5u, 2u));
    reportFlag("[C] 实体值带代际", e.find("t")->entityId == 5u && e.find("t")->entityGen == 2u);
    reportFlag("[C] 无效实体判得出", !BtValue::entity(0xFFFFFFFFu).isEntityValid());
}

// ------------------------------------------------------------ D 确定性

void groupDeterminism() {
    // 同一棵树 + 同一黑板 + 同一 dt，跑两遍，逐位相同。
    auto buildTree = []() {
        BtTree t;
        t.nodes.push_back(comp(BtKind::Selector, {1, 2, 3}));
        t.nodes.push_back(leaf(BtKind::Condition, "bbFlag", "alert"));
        t.nodes.push_back(comp(BtKind::Sequence, {4, 5}));
        t.nodes.push_back(leaf(BtKind::Action, "runN", "", 2.0f));
        t.nodes.push_back(leaf(BtKind::Action, "setFlag", "attacking"));
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        return t;
    };

    auto runOnce = [&](std::string& traceOut, std::string& bbOut, double& lastStatus) {
        Fixture f;
        const BtOps ops = opsOf(f);
        const BtTree t = buildTree();
        BtState st;
        double last = -1.0;
        // 5 帧，固定 dt。
        for (int i = 0; i < 5; ++i) {
            if (i == 2) f.bb.setBool("alert", true);
            const BtStatus r = btTick(t, st, f.bb, ops, 0.05f);
            last = static_cast<double>(static_cast<int>(r));
        }
        traceOut.clear();
        for (const std::string& s : f.trace) {
            traceOut += s;
            traceOut += ",";
        }
        bbOut = blackboardToJson(f.bb);
        lastStatus = last;
    };

    std::string t1, b1, t2, b2;
    double s1 = 0.0, s2 = 0.0;
    runOnce(t1, b1, s1);
    runOnce(t2, b2, s2);
    reportFlag("[D] 两遍叶子遍历序列相同", t1 == t2, t1);
    reportFlag("[D] 两遍黑板逐位相同", b1 == b2, b1);
    reportFlag("[D] 两遍最终状态相同", s1 == s2, std::to_string(s1));

    // 黑板 JSON 往返逐位相等。
    Blackboard a;
    a.setNumber("hp", 12.5f);
    a.setBool("visible", true);
    a.set("pos", BtValue::vec3(1.0f, 2.0f, 3.0f));
    a.set("tgt", BtValue::entity(7u, 3u));
    Blackboard b;
    const bool ok = blackboardFromJson(blackboardToJson(a), b);
    reportFlag("[D] 黑板 JSON 往返成功", ok);
    reportFlag("[D] 黑板 JSON 往返逐位相等", a.equals(b));
}

// ------------------------------------------------------------ E 校验

void groupValidate() {
    // 正常树。
    {
        BtTree t;
        t.nodes.push_back(comp(BtKind::Selector, {1, 2}));
        t.nodes.push_back(leaf(BtKind::Condition, "always"));
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        const BtValidation v = btValidate(t);
        reportFlag("[E] 正常树通过校验", v.ok, v.issues.empty() ? "" : v.issues[0].code);
        report("[E] 可达节点数 = 3", btReachableCount(t), 3.0);
    }

    // 空树 / root 越界。
    {
        BtTree t;
        reportFlag("[E] 空树被拒", !btValidate(t).ok);
        BtTree t2;
        t2.nodes.push_back(leaf(BtKind::Action, "ok"));
        t2.root = 5;
        reportFlag("[E] root 越界被拒", !btValidate(t2).ok);
    }

    // children 越界 / 自引用。
    {
        BtTree t;
        t.nodes.push_back(comp(BtKind::Selector, {9}));
        t.root = 0;
        reportFlag("[E] children 越界被拒", !btValidate(t).ok);
        BtTree t2;
        t2.nodes.push_back(comp(BtKind::Selector, {0}));
        t2.root = 0;
        reportFlag("[E] 自引用被拒", !btValidate(t2).ok);
    }

    // 环：A→B→A（每个节点仍只有一个父亲，必须真走一遍才发现）。
    {
        BtTree t;
        t.nodes.push_back(comp(BtKind::Selector, {1}));
        t.nodes.push_back(comp(BtKind::Selector, {0}));
        t.root = 0;
        const BtValidation v = btValidate(t);
        bool hasCycle = false;
        for (const BtIssue& i : v.issues) {
            if (i.code == "cycle") hasCycle = true;
        }
        reportFlag("[E] 环被检出", !v.ok && hasCycle);
    }

    // 共享子节点（行为树是树不是图）。
    {
        BtTree t;
        t.nodes.push_back(comp(BtKind::Selector, {1, 2}));
        t.nodes.push_back(comp(BtKind::Sequence, {3}));
        t.nodes.push_back(comp(BtKind::Sequence, {3}));   // 3 被引用两次
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        const BtValidation v = btValidate(t);
        bool hasShared = false;
        for (const BtIssue& i : v.issues) {
            if (i.code == "shared-child") hasShared = true;
        }
        reportFlag("[E] 共享子节点被拒", !v.ok && hasShared);
    }

    // 叶子带 children / 叶子缺 op / 组合没 children。
    {
        BtTree t;
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.nodes[0].children = {1};
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        reportFlag("[E] 叶子带 children 被拒", !btValidate(t).ok);

        BtTree t2;
        t2.nodes.push_back(leaf(BtKind::Action, ""));
        t2.root = 0;
        reportFlag("[E] 叶子缺 op 被拒", !btValidate(t2).ok);

        BtTree t3;
        t3.nodes.push_back(comp(BtKind::Selector, {}));
        t3.root = 0;
        reportFlag("[E] 组合没 children 被拒", !btValidate(t3).ok);
    }

    // 负时长。
    {
        BtTree t;
        t.nodes.push_back(comp(BtKind::Cooldown, {1}));
        t.nodes[0].a = -1.0f;
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.root = 0;
        reportFlag("[E] 负冷却被拒", !btValidate(t).ok);
    }

    // 孤岛：可达数 < 节点数。
    {
        BtTree t;
        t.nodes.push_back(leaf(BtKind::Action, "ok"));
        t.nodes.push_back(leaf(BtKind::Action, "ok"));   // 没人引用
        t.root = 0;
        reportFlag("[E] 孤岛不算可达", btReachableCount(t) == 1,
                   std::to_string(btReachableCount(t)));
        // 孤岛本身不算错（校验不拒），但可达数把它暴露出来。
        reportFlag("[E] 孤岛不影响校验通过", btValidate(t).ok);
    }
}

// ------------------------------------------------------------ F JSON

void groupJson() {
    BtTree t;
    t.name = "guard";
    t.nodes.push_back(comp(BtKind::Selector, {1, 2}));
    t.nodes[0].name = "root";
    t.nodes.push_back(leaf(BtKind::Condition, "bbFlag", "alert"));
    t.nodes.push_back(comp(BtKind::Cooldown, {3}));
    t.nodes[2].a = 1.5f;
    t.nodes.push_back(leaf(BtKind::Action, "callScript", "onAttack"));
    t.nodes[3].b = 2.0f;
    t.nodes[3].x = 40.0f;
    t.nodes[3].y = 80.0f;
    t.root = 0;

    const std::string text = btToJson(t);
    BtTree back;
    const bool ok = btFromJson(text, back);
    reportFlag("[F] 往返成功", ok);
    reportFlag("[F] 节点数一致", back.nodes.size() == t.nodes.size(),
               std::to_string(back.nodes.size()));
    reportFlag("[F] root 一致", back.root == t.root);
    reportFlag("[F] 名字往返", back.name == t.name);
    reportFlag("[F] kind 往返", back.nodes[2].kind == BtKind::Cooldown);
    reportFlag("[F] op / arg 往返",
               back.nodes[3].op == "callScript" && back.nodes[3].arg == "onAttack");
    report("[F] 数值 a 往返", back.nodes[2].a, 1.5);
    report("[F] 数值 b 往返", back.nodes[3].b, 2.0);
    reportFlag("[F] children 往返",
               back.nodes[0].children.size() == 2 && back.nodes[0].children[0] == 1 &&
                   back.nodes[0].children[1] == 2);
    report("[F] 画布坐标往返", back.nodes[3].x, 40.0);
    report("[F] 画布坐标 y 往返", back.nodes[3].y, 80.0);
    // 再存一次，文本必须逐字节相同（字段顺序固定）。
    reportFlag("[F] 再存一次文本相同", btToJson(back) == text);

    // 坏输入。
    BtTree junk;
    reportFlag("[F] 非法 JSON 被拒", !btFromJson("{not json", junk));
    reportFlag("[F] 缺 nodes 被拒", !btFromJson("{\"name\":\"x\"}", junk));
    reportFlag("[F] 未知 kind 被拒",
               !btFromJson("{\"root\":0,\"nodes\":[{\"kind\":\"nope\"}]}", junk));
    // ★ 一个节点解析失败 → 整份拒绝（下标是位置引用，不能跳）。
    reportFlag("[F] 坏节点整份拒绝（不跳过）",
               !btFromJson("{\"root\":0,\"nodes\":[{\"kind\":\"action\"},{\"kind\":\"zzz\"}]}",
                           junk));
    reportFlag("[F] 坏节点不留下半棵树", junk.nodes.empty(),
               std::to_string(junk.nodes.size()));

    // 未知 policy 名 → 保持默认，**不**让整份资产失败。
    BtTree p;
    const bool pok = btFromJson(
        "{\"root\":0,\"nodes\":[{\"kind\":\"parallel\",\"policy\":\"weird\",\"children\":[1]},"
        "{\"kind\":\"action\",\"op\":\"ok\"}]}",
        p);
    reportFlag("[F] 未知 policy 不拒整份资产", pok);
    reportFlag("[F] 未知 policy 回落默认",
               p.nodes.empty() ? false : p.nodes[0].policy == BtParallelPolicy::RequireOne);

    // 黑板坏值 → 整份拒绝（不猜成 0）。
    Blackboard bb;
    reportFlag("[F] 黑板坏类型被拒", !blackboardFromJson("{\"a\":{\"t\":\"zzz\"}}", bb));
    reportFlag("[F] 黑板未知类型不猜成 0", bb.empty(), std::to_string(bb.size()));
}

// ------------------------------------------------------------ G 感知几何

void groupPerceptionGeometry() {
    PerceptionParams p;
    p.viewDistance = 10.0f;
    p.viewHalfAngle = 60.0f;
    p.proximity = 0.0f;          // 这一组单独验角度，先关掉贴身
    p.verticalTolerance = 0.0f;  // 与关掉垂直
    p.memorySeconds = 3.0f;

    // 正前方 5 米：看得见。
    reportFlag("[G] 正前方看得见",
               aiInViewCone(0, 0, 0, 1, 0, 0, 5, 0, 0, p));
    // 正后方：看不见。
    reportFlag("[G] 正后方看不见",
               !aiInViewCone(0, 0, 0, 1, 0, 0, -5, 0, 0, p));
    // 90° 侧方：半角 60° → 看不见。
    reportFlag("[G] 90 度侧方看不见",
               !aiInViewCone(0, 0, 0, 1, 0, 0, 0, 5, 0, p));
    // 边界**两侧**各取一点（不钉恰好 60°）。
    // ⚠ 恰好半角上的点不能当判据：目标位置是 `cos(60°)*d` 算出来的，
    //   再除回 `d` 时有浮点往返误差，`dot >= cosLimit` 在边界上不稳定
    //   —— 换个编译器或换个优化级别就可能翻面。判据要钉的是"闭区间内侧
    //   算可见、外侧算不可见"，那两条不随浮点抖动。
    {
        const float kPi = 3.14159265358979323846f;
        const float d = 5.0f;
        const float inside = 59.0f * kPi / 180.0f;
        reportFlag("[G] 半角内侧算看得见",
                   aiInViewCone(0, 0, 0, 1, 0, 0, std::cos(inside) * d, std::sin(inside) * d,
                                0, p));
        const float outside = 61.0f * kPi / 180.0f;
        reportFlag("[G] 半角外侧算看不见",
                   !aiInViewCone(0, 0, 0, 1, 0, 0, std::cos(outside) * d,
                                 std::sin(outside) * d, 0, p));
    }
    // 超出视距。
    reportFlag("[G] 超出视距看不见",
               !aiInViewCone(0, 0, 0, 1, 0, 0, 11, 0, 0, p));

    // 贴身：不看角度。
    {
        PerceptionParams p2 = p;
        p2.proximity = 2.0f;
        reportFlag("[G] 贴身不看角度（背后也看得见）",
                   aiInViewCone(0, 0, 0, 1, 0, 0, -1.5f, 0, 0, p2));
    }

    // 垂直容差：楼上楼下。
    {
        PerceptionParams p3 = p;
        p3.verticalTolerance = 3.0f;
        reportFlag("[G] 垂直差超容差看不见（楼下）",
                   !aiInViewCone(0, 0, 0, 1, 0, 0, 5, 0, 4.0f, p3));
        reportFlag("[G] 垂直差在容差内看得见",
                   aiInViewCone(0, 0, 0, 1, 0, 0, 5, 0, 2.0f, p3));
    }

    // 全向（半角 180）。
    {
        PerceptionParams p4 = p;
        p4.viewHalfAngle = 180.0f;
        reportFlag("[G] 半角 180 = 全向", aiInViewCone(0, 0, 0, 1, 0, 0, -5, 0, 0, p4));
    }

    // 重合（距离 0）不该崩，也不该因为 0/0 判假。
    reportFlag("[G] 重合不崩且算看得见", aiInViewCone(0, 0, 0, 1, 0, 0, 0, 0, 0, p));

    // ---- aiPerceive：最近者胜 + 下标决胜 ----
    PerceptionState st;
    std::vector<PerceiveTarget> targets;
    {
        PerceiveTarget a;
        a.entityId = 1;
        a.x = 8.0f;
        targets.push_back(a);
        PerceiveTarget b;
        b.entityId = 2;
        b.x = 5.0f;
        targets.push_back(b);
    }
    PerceptionResult r = aiPerceive(p, st, 0, 0, 0, 1, 0, 0, targets, {}, 0.016f);
    reportFlag("[G] 最近者胜", r.visible && r.targetId == 2,
               "id=" + std::to_string(r.targetId));
    report("[G] 距离正确", r.targetDist, 5.0, 1e-4);

    // 一样近 → 下标小的胜（确定性）。
    {
        std::vector<PerceiveTarget> same;
        PerceiveTarget a;
        a.entityId = 11;
        a.x = 5.0f;
        same.push_back(a);
        PerceiveTarget b;
        b.entityId = 12;
        b.x = 5.0f;
        same.push_back(b);
        const PerceptionResult rs = aiPerceive(p, st, 0, 0, 0, 1, 0, 0, same, {}, 0.016f);
        reportFlag("[G] 一样近取下标小的", rs.targetId == 11,
                   "id=" + std::to_string(rs.targetId));
    }

    // 友军不参与发现。
    {
        std::vector<PerceiveTarget> one;
        PerceiveTarget a;
        a.entityId = 3;
        a.x = 3.0f;
        a.hostile = false;
        one.push_back(a);
        const PerceptionResult rs = aiPerceive(p, st, 0, 0, 0, 1, 0, 0, one, {}, 0.016f);
        reportFlag("[G] 友军不被发现", !rs.visible);
    }

    // 遮挡回调。
    {
        std::vector<PerceiveTarget> one;
        PerceiveTarget a;
        a.entityId = 4;
        a.x = 5.0f;
        one.push_back(a);
        const OcclusionFn blocked = [](float, float, float, float, float, float) {
            return true;
        };
        const PerceptionResult rs = aiPerceive(p, st, 0, 0, 0, 1, 0, 0, one, blocked, 0.016f);
        reportFlag("[G] 遮挡回调挡住则不可见", !rs.visible);
        const OcclusionFn clear = [](float, float, float, float, float, float) {
            return false;
        };
        const PerceptionResult rs2 = aiPerceive(p, st, 0, 0, 0, 1, 0, 0, one, clear, 0.016f);
        reportFlag("[G] 遮挡回调放行则可见", rs2.visible);
    }
}

// ------------------------------------------------------------ H 感知记忆

void groupPerceptionMemory() {
    PerceptionParams p;
    p.viewDistance = 10.0f;
    p.viewHalfAngle = 60.0f;
    p.proximity = 0.0f;
    p.verticalTolerance = 0.0f;
    p.memorySeconds = 2.0f;

    PerceptionState st;
    std::vector<PerceiveTarget> one;
    PerceiveTarget a;
    a.entityId = 9;
    a.x = 5.0f;
    one.push_back(a);

    // 第一帧：看得见。
    PerceptionResult prev = aiPerceive(p, st, 0, 0, 0, 1, 0, 0, one, {}, 0.1f);
    st.clock += 0.1f;
    reportFlag("[H] 第一帧可见", prev.visible && prev.hasLastSeen);
    report("[H] lastSeenTime 记下时刻", prev.lastSeenTime, 0.1, 1e-4);

    // 目标消失 → 看不见，但记忆保留。
    std::vector<PerceiveTarget> none;
    PerceptionResult fresh = aiPerceive(p, st, 0, 0, 0, 1, 0, 0, none, {}, 0.1f);
    st.clock += 0.1f;
    PerceptionResult merged = aiCarryMemory(p, st, prev, fresh);
    reportFlag("[H] 目标消失后 visible=false", !merged.visible);
    reportFlag("[H] 记忆保留 lastSeen", merged.hasLastSeen);
    report("[H] 记忆位置不变", merged.lastSeenX, 5.0, 1e-4);
    // ★ visible 绝不能被记忆污染成 true（症状：敌人隔着墙还在朝你开枪）。
    reportFlag("[H] 记忆不污染 visible", merged.visible == false);

    // 记忆过期。
    st.clock += 5.0f;
    PerceptionResult expired = aiCarryMemory(p, st, merged, fresh);
    reportFlag("[H] 记忆过期后丢弃", !expired.hasLastSeen);

    // 不记忆（memorySeconds <= 0）。
    {
        PerceptionParams p2 = p;
        p2.memorySeconds = 0.0f;
        PerceptionState st2;
        PerceptionResult seen = aiPerceive(p2, st2, 0, 0, 0, 1, 0, 0, one, {}, 0.1f);
        st2.clock += 0.1f;
        PerceptionResult gone = aiPerceive(p2, st2, 0, 0, 0, 1, 0, 0, none, {}, 0.1f);
        const PerceptionResult m = aiCarryMemory(p2, st2, seen, gone);
        reportFlag("[H] memorySeconds=0 不记忆", !m.hasLastSeen);
    }

    // 看得见时 aiCarryMemory 直接返回新结果（prev 不起作用）。
    {
        PerceptionState st3;
        PerceptionResult seen = aiPerceive(p, st3, 0, 0, 0, 1, 0, 0, one, {}, 0.1f);
        PerceptionResult again = aiCarryMemory(p, st3, prev, seen);
        reportFlag("[H] 可见时用新结果", again.visible && again.targetId == 9);
    }

    // ---- 写黑板 ----
    Blackboard bb;
    aiWriteBlackboard(prev, bb);
    reportFlag("[H] 黑板 visible", bb.boolean("visible", false));
    reportFlag("[H] 黑板 target", bb.find("target") != nullptr &&
                                       bb.find("target")->entityId == 9);
    reportFlag("[H] 黑板 targetDist", std::fabs(bb.number("targetDist") - 5.0f) < 1e-4f);
    reportFlag("[H] 黑板 lastSeenPos", bb.find("lastSeenPos") != nullptr);
    reportFlag("[H] 黑板 hasLastSeen", bb.boolean("hasLastSeen", false));

    // 看不见且无记忆 → target 必须是**无效实体**（留着旧目标的话，
    // "攻击"节点会在目标消失后继续对着一个死实体打，而伤害数字照样飘）。
    {
        Blackboard bb2;
        aiWriteBlackboard(prev, bb2);
        PerceptionResult none2;
        aiWriteBlackboard(none2, bb2);
        reportFlag("[H] 看不见时 target 置无效", bb2.find("target") != nullptr &&
                                                 !bb2.find("target")->isEntityValid());
        reportFlag("[H] 看不见时 targetDist 归零", bb2.number("targetDist") == 0.0f);
        reportFlag("[H] 无记忆时删掉 lastSeenPos", bb2.find("lastSeenPos") == nullptr);
    }

    // dt <= 0：感知时钟不前进（暂停时不该把记忆耗掉）。
    {
        PerceptionState st4;
        PerceptionResult r0 = aiPerceive(p, st4, 0, 0, 0, 1, 0, 0, one, {}, 0.0f);
        report("[H] dt=0 时 lastSeenTime 不前进", r0.lastSeenTime, 0.0, 1e-6);
    }
}

} // namespace

int runAiSelfTest() {
    g_pass = 0;
    g_fail = 0;
    groupSemantics();
    groupRunning();
    groupBlackboard();
    groupDeterminism();
    groupValidate();
    groupJson();
    groupPerceptionGeometry();
    groupPerceptionMemory();
    std::printf("AI-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

} // namespace ai
