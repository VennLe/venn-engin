#include "MaterialGraphEditCommand.h"

#include "core/Logger.h"

#include <cstdio>
#include <string>
#include <vector>

namespace editor {
namespace {

int g_pass = 0;
int g_fail = 0;

void ck(bool ok, const char* what) {
    if (ok) ++g_pass;
    else { ++g_fail; std::printf("MGEDIT-FAIL %s\n", what); }
}

}  // namespace

void MaterialGraphEditCommand::apply(const std::string& json,
                                    const char* kind) {
    const bool recompute = this->recompute();
    VK_LOG_INFO("MG-UNDO kind=%s recompute=%d asset=%s",
                kind, recompute ? 1 : 0, m_assetPath.c_str());
    if (m_apply) m_apply(json, recompute);
}

// ------------------------------------------------------------
// 纯 CPU 自检
// ------------------------------------------------------------
int runMaterialGraphEditCommandSelfTest() {
    g_pass = 0;
    g_fail = 0;

    // 假目标：一个字符串代表「面板当前的完整 IR JSON」。
    std::string state = "BEFORE";
    int recomputeCalls[2] = {0, 0};   // [0]=false  [1]=true
    MGraphApplyFn apply = [&](const std::string& json, bool recompute) {
        state = json;
        recomputeCalls[recompute ? 1 : 0]++;
    };
    const std::string a = "{\"nodes\":[1],\"pos\":[0,0]}";
    const std::string b = "{\"nodes\":[1],\"pos\":[10,20]}";  // 纯视觉
    const std::string c = "{\"nodes\":[1,2],\"pos\":[10,20]}"; // 拓扑变了

    // ---- ① 逐位还原：undo 回 before、redo 回 after ----
    CommandStack stack;
    auto cmd = std::make_unique<MaterialGraphEditCommand>(
        "Move node", "materials/crate.vmat", "pos:1", apply,
        a, b, /*beforeDigest=*/0x1234ULL, /*afterDigest=*/0x1234ULL);
    stack.pushAlreadyApplied(std::move(cmd));
    state = b;
    ck(stack.depth() == 1 && stack.cursor() == 1, "one command on stack");
    ck(stack.undo(), "undo returns true");
    ck(state == a, "undo restores before bit-exactly");
    ck(stack.redo(), "redo returns true");
    ck(state == b, "redo restores after bit-exactly");
    ck(recomputeCalls[0] == 2 && recomputeCalls[1] == 0,
       "pure visual edit does not trigger recompute");
    std::printf("MGEDIT-EVIDENCE case=roundtrip ok=%d depth=%zu "
                "recompute0=%d recompute1=%d\n",
                state == b ? 1 : 0, stack.depth(),
                recomputeCalls[0], recomputeCalls[1]);

    // ---- ② 连续拖动合并：只换 after，before 不变，栈深不变 ----
    auto* top = dynamic_cast<MaterialGraphEditCommand*>(
        stack.topCommand());
    ck(top != nullptr, "topCommand is our command");
    const std::size_t depthBefore = stack.depth();
    if (top) {
        ck(top->mergeKey() == "pos:1", "merge key is exposed");
        ck(top->beforeJson() == a, "merge keeps before");
        top->mergeAfter(c, 0x9999ULL);
        ck(top->afterJson() == c && top->beforeJson() == a,
           "mergeAfter only replaces after");
        ck(top->recompute(), "structural edit now requires recompute");
    }
    ck(stack.depth() == depthBefore, "merge does not grow the stack");
    state = c;
    ck(stack.undo() && state == a, "merged undo still lands on original before");
    ck(stack.redo() && state == c, "merged redo lands on latest after");
    std::printf("MGEDIT-EVIDENCE case=merge ok=%d depthDelta=%d "
                "recompute1=%d\n",
                (state == c) ? 1 : 0,
                static_cast<int>(stack.depth() - depthBefore),
                recomputeCalls[1]);

    // ---- ③ digest 变化 → recompute=1 ----
    int structuralRecompute = 0;
    MGraphApplyFn apply2 = [&](const std::string& json, bool recompute) {
        state = json;
        if (recompute) ++structuralRecompute;
    };
    CommandStack stack2;
    stack2.pushAlreadyApplied(std::make_unique<MaterialGraphEditCommand>(
        "Change metallic", "materials/crate.vmat", "param:2", apply2,
        a, c, 0x1111ULL, 0x2222ULL));
    state = c;
    ck(stack2.undo() && state == a, "structural undo restores");
    ck(stack2.redo() && state == c, "structural redo restores");
    ck(structuralRecompute == 2, "structural edit recomputes twice");
    std::printf("MGEDIT-EVIDENCE case=recompute ok=%d "
                "visual=%d structural=%d\n",
                structuralRecompute == 2 ? 1 : 0,
                recomputeCalls[0], structuralRecompute);

    // ---- ④ 空回调不炸栈（面板已关闭时的兜底）----
    CommandStack stack3;
    stack3.pushAlreadyApplied(std::make_unique<MaterialGraphEditCommand>(
        "No target", "", "", MGraphApplyFn(), a, b, 0, 0));
    ck(stack3.undo() && stack3.redo(), "null callback is safe");

    // 刻意不用 "-TOTAL" 后缀，保住 p2 恰好 10 行的硬断言。
    std::printf("MGEDIT-SUMMARY pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail;
}

}  // namespace editor
