#pragma once
// ============================================================
// editor/MaterialGraphEditCommand —— P1 材质图撤销命令
//
// ------------------------------------------------------------
// 为什么不能照抄设计方案 §2.5 的骨架
// ------------------------------------------------------------
//  · `editor::Command` 基类只有 undo / redo / name **三个纯虚**，
//    `mergeAfter` 不是虚函数（ParamEditCommand 里是普通成员函数）。
//    写 `override` 会直接编译失败。
//  · 调用方用的是 `m_ctx->commands()`，不是 `commandStack()`。
//  · 连续编辑的合并判据（同 key / 500ms / 栈顶就是它）在**调用方**
//    `EditorApp::onFeatureParamUndo` 里，不在命令里。P1 照搬到面板。
//
// ------------------------------------------------------------
// 与设计方案的一处刻意偏离
// ------------------------------------------------------------
// 方案说 before/after 存「不含视觉字段的规范 IR JSON」。但验收要求
// 「Undo/Redo 逐位还原」——若把 pos/comment 剥掉，拖节点后撤销会把
// 节点弹回旧位置，等于没法还原。所以这里存 **完整 graphToJson()**，
// 另外单独存 canonicalJson 的 digest 用来判断要不要重算快回路：
//
//   beforeDigest == afterDigest  → 纯视觉改动 → recompute=0
//   beforeDigest != afterDigest  → 拓扑/常量改动 → recompute=1
//
// P1 没有编译，「重算」具体指「重新折叠 13 槽参数」；这个开关为 P2
// 接稀疏编译留好位置，同时也是验收脚本可断言的证据。
//
// ------------------------------------------------------------
// 生命周期
// ------------------------------------------------------------
// 命令不持有面板裸指针，只持一个 `std::function` 回调。与
// RawBytesEditCommand 的契约一致：目标在栈深 128 步内不被释放。
// 面板由 EditorApp 的 AssetEditorHost 常驻持有，多标签切换也只换
// active 下标、不销毁面板，因此 undo 会作用回它所属的那个资产。
// ============================================================

#include "Command.h"

#include <cstdint>
#include <functional>
#include <string>

namespace editor {

// apply(graphJson, recompute)：由面板负责 graphFromJson + 重建画布 +
// 条件重新折叠参数。返回 void；失败由面板自己记录日志。
using MGraphApplyFn = std::function<void(const std::string&, bool)>;

class MaterialGraphEditCommand : public Command {
public:
    MaterialGraphEditCommand(std::string label,
                             std::string assetPath,
                             std::string mergeKey,
                             MGraphApplyFn apply,
                             std::string beforeJson,
                             std::string afterJson,
                             std::uint64_t beforeDigest,
                             std::uint64_t afterDigest)
        : m_label(std::move(label)),
          m_assetPath(std::move(assetPath)),
          m_mergeKey(std::move(mergeKey)),
          m_apply(std::move(apply)),
          m_before(std::move(beforeJson)),
          m_after(std::move(afterJson)),
          m_beforeDigest(beforeDigest),
          m_afterDigest(afterDigest) {}

    void undo() override { apply(m_before, "undo"); }
    void redo() override { apply(m_after,  "redo"); }
    const char* name() const override { return m_label.c_str(); }

    // 非虚，照 ParamEditCommand::mergeAfter：只换 after，before 不动。
    void mergeAfter(const std::string& afterJson,
                    std::uint64_t afterDigest) {
        m_after = afterJson;
        m_afterDigest = afterDigest;
    }

    const std::string& mergeKey()   const { return m_mergeKey; }
    const std::string& assetPath()  const { return m_assetPath; }
    const std::string& beforeJson() const { return m_before; }
    const std::string& afterJson()  const { return m_after;  }
    bool recompute() const { return m_beforeDigest != m_afterDigest; }

private:
    void apply(const std::string& json, const char* kind);

    std::string  m_label, m_assetPath, m_mergeKey;
    MGraphApplyFn m_apply;
    std::string  m_before, m_after;
    std::uint64_t m_beforeDigest = 0, m_afterDigest = 0;
};

// 纯 CPU 自检：输出 MGEDIT-SUMMARY pass=N fail=0（不带 "-TOTAL"）。
// 覆盖逐位还原、合并、digest 不变时不重算、失败回调不炸栈。
int runMaterialGraphEditCommandSelfTest();

}  // namespace editor
