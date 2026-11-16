#pragma once

// ============================================================
// engine/ui/UiFocusOrder.h —— 显式 Tab 序 / 焦点环数据层（P2-④，header-only）
//
// 背景：编辑器侧目前只开了 ImGuiConfigFlags_NavEnableKeyboard，
// Tab 序完全按控件声明顺序；UI2 侧已有 UiFocusStack（方向键几何最近邻 +
// UI2-FOCUS 锚点），但两套没有统一的"顺序表"。
//
// 本文件提供**数据层**：登记 → 排序 → 环形 next/prev → 自检。
//
// ⚠ 边界（刻意不做）：把顺序表接进逐面板的 SetKeyboardFocusHere / Tab 拦截
//   会改变 NAV-* 序列与一批 UI 脚本的点击次序，属独立工程；本轮只交付
//   可查询、可自检的顺序层，默认 **禁用**，保持 ImGui 声明序逐位不变。
// ============================================================

#include "core/Logger.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ui {

class FocusOrderRegistry {
public:
    void add(const std::string& id, int order) {
        for (Entry& e : m_entries) {
            if (e.id == id) { e.order = order; return; }
        }
        m_entries.push_back({id, order});
    }

    void clear() { m_entries.clear(); }
    size_t size() const { return m_entries.size(); }

    std::vector<std::string> ordered() const {
        std::vector<Entry> v = m_entries;
        std::stable_sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) {
            if (a.order != b.order) return a.order < b.order;
            return a.id < b.id;   // 同序号按 id 字典序，保证可复现
        });
        std::vector<std::string> out;
        out.reserve(v.size());
        for (const Entry& e : v) out.push_back(e.id);
        return out;
    }

    // 环形遍历。current 不在表里 → 从头（+1）或尾（-1）开始。
    std::string next(const std::string& current, int dir) const {
        const std::vector<std::string> v = ordered();
        if (v.empty()) return {};
        auto it = std::find(v.begin(), v.end(), current);
        if (it == v.end()) return dir >= 0 ? v.front() : v.back();
        const size_t i = static_cast<size_t>(it - v.begin());
        const size_t n = v.size();
        const size_t j = (i + (dir >= 0 ? 1 : n - 1)) % n;
        return v[j];
    }

private:
    struct Entry { std::string id; int order; };
    std::vector<Entry> m_entries;
};

inline FocusOrderRegistry& focusOrderStorage() {
    static FocusOrderRegistry r;
    return r;
}
inline FocusOrderRegistry& focusOrder() { return focusOrderStorage(); }

inline bool& focusOrderEnabledStorage() {
    static bool enabled = false;
    return enabled;
}
inline bool focusOrderEnabled() { return focusOrderEnabledStorage(); }

inline void setFocusOrderEnabled(bool v) { focusOrderEnabledStorage() = v; }

inline void initFocusOrderFromEnv() {
    const char* v = std::getenv("MYVK_EDITOR_FOCUS_ORDER");
    setFocusOrderEnabled(v && (!std::strcmp(v, "1") || !std::strcmp(v, "on")));
}

inline int runFocusOrderSelfTest() {
    int pass = 0, fail = 0;
    const auto ck = [&](const char* name, bool ok, const char* actual,
                        const char* expected) {
        VK_LOG_INFO("UIFOCUS-TEST %s actual=%s expected=%s result=%s",
                    name, actual, expected, ok ? "PASS" : "FAIL");
        if (ok) ++pass; else ++fail;
    };

    ck("default_disabled", !focusOrderEnabled(),
       focusOrderEnabled() ? "on" : "off", "off");

    // 用局部实例，绝不污染运行时全局表
    FocusOrderRegistry r;
    ck("empty_next", r.next("anything", 1).empty(), "empty", "empty");
    r.add("inspector", 20);
    r.add("hierarchy", 10);
    r.add("content", 30);
    r.add("viewport", 5);
    ck("size", r.size() == 4, "4", "4");

    const std::vector<std::string> v = r.ordered();
    const bool sorted = v.size() == 4 && v[0] == "viewport" &&
                        v[1] == "hierarchy" && v[2] == "inspector" &&
                        v[3] == "content";
    ck("ordered_by_registered_index", sorted,
       sorted ? "viewport,hierarchy,inspector,content" : "wrong",
       "viewport,hierarchy,inspector,content");

    ck("next_wraps", r.next("content", 1) == "viewport",
       r.next("content", 1).c_str(), "viewport");
    ck("prev_wraps", r.next("viewport", -1) == "content",
       r.next("viewport", -1).c_str(), "content");
    ck("unknown_starts_head", r.next("??", 1) == "viewport",
       r.next("??", 1).c_str(), "viewport");

    r.add("hierarchy", 99);   // 重复 id 更新顺序，不产生重复项
    ck("duplicate_updates", r.size() == 4 &&
       r.ordered().back() == "hierarchy",
       r.ordered().back().c_str(), "hierarchy");

    FocusOrderRegistry tied;
    tied.add("b", 1); tied.add("a", 1);
    ck("tie_breaks_by_id", tied.ordered()[0] == "a",
       tied.ordered()[0].c_str(), "a");

    VK_LOG_INFO("UIFOCUS-TOTAL pass=%d fail=%d enabled=%d",
                pass, fail, focusOrderEnabled() ? 1 : 0);
    return fail;
}

} // namespace ui
