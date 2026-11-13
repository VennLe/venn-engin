#include "ui2/UiValue.h"
#include "ui2/UiAction.h"

#include <cmath>
#include <cstdio>

namespace ui2 {

// ---- Slider ---------------------------------------------------

float sliderFraction(float px, const UiRect& trackOutRect) {
    if (trackOutRect.w <= 0.5f) return 0.0f;
    const float f = (px - trackOutRect.x) / trackOutRect.w;
    if (f < 0.0f) return 0.0f;
    if (f > 1.0f) return 1.0f;
    return f;
}

int sliderPercent(float fraction) {
    if (!(fraction > 0.0f)) return 0;   // 含 NaN → 0（不传播脏值）
    if (fraction > 1.0f) fraction = 1.0f;
    return static_cast<int>(std::lround(fraction * 100.0f));
}

std::string sliderActionValue(const std::string& sliderAction, int percent) {
    // 输入约定：`flag:key`（不带值）。剥头后拼 `=nn`。
    // ⚠ 不是通用 action 重写器 —— 只认识 `flag:` 前缀；其它动词
    //   （sound: / quit / toggle:）配在 Slider 上是作者错误，
    //   原样返回（空串），由输入层按「没配动作」处理并打日志。
    const std::string prefix = "flag:";
    if (sliderAction.size() <= prefix.size() ||
        sliderAction.compare(0, prefix.size(), prefix) != 0)
        return {};
    std::string key = sliderAction.substr(prefix.size());
    // key 里不该有 '='（`flag:key=5` 是静态写法，Slider 每次拖都要
    // 覆盖值 —— 静态值会被拖动覆盖，留着只会误导作者）。
    const auto eq = key.find('=');
    if (eq != std::string::npos) key = key.substr(0, eq);
    if (key.empty()) return {};
    char val[16];
    std::snprintf(val, sizeof val, "%d",
                  percent < 0 ? 0 : (percent > 100 ? 100 : percent));
    return prefix + key + "=" + val;
}

float sliderValue(const UiWidget& w, const UiBindings& b) {
    if (!w.bind.empty()) return b.number(w.bind, 0.0f);
    return w.value;
}

// ---- Toggle ---------------------------------------------------

bool toggleState(const UiWidget& w, const UiBindings& b) {
    if (!w.bind.empty()) return b.number(w.bind, 0.0f) != 0.0f;
    return w.value != 0.0f;
}

// ---- List -----------------------------------------------------

int listSelectedIndex(const UiWidget& w, const UiBindings& b) {
    if (w.bind.empty()) return -1;
    // ⚠ 不能用 `b.number(w.bind, 0.0f)`：绑定缺失和「绑定值恰好是 0」
    // 会得到同一个 0，于是没配数据时列表静默高亮第 0 行 —— 正是审计
    // 报告 §2 反复点名的「静默失败」。缺失必须显式返回 -1（无选中）。
    const auto it = b.numbers.find(w.bind);
    if (it == b.numbers.end()) return -1;
    const int idx = static_cast<int>(std::lround(it->second));
    return idx >= 0 ? idx : -1;
}

bool listRowRect(const UiWidget& list, int index, const UiRect& listOutRect,
                 float scale, UiRect& outRow) {
    if (index < 0 || index >= static_cast<int>(list.children.size()))
        return false;
    const UiWidget& row = list.children[static_cast<std::size_t>(index)];
    outRow.x = listOutRect.x + row.x * scale;
    outRow.y = listOutRect.y + row.y * scale;
    outRow.w = row.w * scale;
    outRow.h = row.h * scale;
    return true;
}

// ------------------------------------------------------------ 自检

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* name, bool ok, const char* detail = "") {
    ++(ok ? g_pass : g_fail);
    std::printf("UIVAL-TEST %s result=%s %s\n", name,
                ok ? "ok" : "fail", detail);
}

} // namespace

int runUiValueSelfTest() {
    g_pass = g_fail = 0;

    // ---- Slider ----
    {
        UiRect r{100.0f, 50.0f, 200.0f, 12.0f};
        // ① 槽内线性映射
        check("slider_frac_center",
              std::fabs(sliderFraction(200.0f, r) - 0.5f) < 1e-6f);
        // ② 两侧 clamp
        check("slider_frac_clamps",
              sliderFraction(0.0f, r) == 0.0f && sliderFraction(999.0f, r) == 1.0f);
        // ③ 0..1 → 0..100（lround = 四舍五入且 .5 远离零）
        //    0.125*100=12.5 → 13（早期断言写成 12，是判据错不是实现错）
        check("slider_percent_round",
              sliderPercent(0.0f) == 0 && sliderPercent(1.0f) == 100 &&
                  sliderPercent(0.125f) == 13 && sliderPercent(0.135f) == 14);
        // ④ 退化矩形（宽 0）→ 0，不除零
        UiRect deg{10.0f, 10.0f, 0.0f, 0.0f};
        check("slider_frac_degenerate", sliderFraction(50.0f, deg) == 0.0f);
        // ⑤ 动作串拼装：`flag:volume` → `flag:volume=37`
        check("slider_action_builds",
              sliderActionValue("flag:volume", 37) == "flag:volume=37");
        // ⑥ 静态 `flag:key=5` 写法 → 剥掉静态值
        check("slider_action_strips_static",
              sliderActionValue("flag:vol=5", 80) == "flag:vol=80");
        // ⑦ 非 flag 动词 → 空（作者错误可判定，不是静默乱拼）
        check("slider_action_rejects_nonflag",
              sliderActionValue("toggle:menu", 50).empty() &&
                  sliderActionValue("quit", 50).empty() &&
                  sliderActionValue("", 50).empty());
        // ⑧ 值读法：bind 优先、缺失按 0、静态 value 兜底
        UiWidget w;
        w.bind = "vol"; w.value = 0.9f;
        UiBindings b;
        check("slider_value_bind_missing_zero",
              std::fabs(sliderValue(w, b)) < 1e-6f);
        b.setNumber("vol", 0.25f);
        check("slider_value_bind_wins",
              std::fabs(sliderValue(w, b) - 0.25f) < 1e-6f);
        w.bind.clear();
        check("slider_value_static_fallback",
              std::fabs(sliderValue(w, b) - 0.9f) < 1e-6f);
    }

    // ---- Toggle ----
    {
        UiWidget w;
        w.bind = "on"; w.value = 1.0f;
        UiBindings b;
        check("toggle_default_off", !toggleState(w, b));
        b.setNumber("on", 0.0f);
        check("toggle_zero_is_off", !toggleState(w, b));
        b.setNumber("on", 1.0f);
        check("toggle_one_is_on", toggleState(w, b));
        b.setNumber("on", 2.0f);   // 非 0 即 on（旗标语义）
        check("toggle_nonzero_is_on", toggleState(w, b));
        w.bind.clear(); w.value = 0.0f;
        check("toggle_static_off", !toggleState(w, b));
    }

    // ---- List ----
    {
        UiWidget list;
        list.bind = "sel";
        UiWidget row;
        row.id = "row0"; row.y = 0.0f; row.h = 30.0f; row.w = 200.0f;
        list.children.push_back(row);
        row.id = "row1"; row.y = 34.0f;
        list.children.push_back(row);
        row.id = "row2"; row.y = 68.0f;
        list.children.push_back(row);

        UiBindings b;
        check("list_no_selection_when_missing", listSelectedIndex(list, b) == -1);
        b.setNumber("sel", 1.0f);
        check("list_selects_index", listSelectedIndex(list, b) == 1);
        b.setNumber("sel", 3.0f);
        UiRect dummy{};
        check("list_out_of_range_no_row",
              listSelectedIndex(list, b) == 3 &&   // 值原样返回
              !listRowRect(list, 3, UiRect{0, 0, 100, 100}, 1.0f,
                           dummy));                // 但行矩形判 false
        // 行矩形：平移 + 缩放
        UiRect out;
        const UiRect lr{1000.0f, 500.0f, 400.0f, 300.0f};
        check("list_row_rect_maps",
              listRowRect(list, 1, lr, 2.0f, out) &&
                  std::fabs(out.x - (1000.0f + 0.0f * 2.0f)) < 1e-4f &&
                  std::fabs(out.y - (500.0f + 34.0f * 2.0f)) < 1e-4f &&
                  std::fabs(out.h - 60.0f) < 1e-4f);
        check("list_row_rect_negative_index",
              !listRowRect(list, -1, lr, 1.0f, out));
    }

    // ---- 文档层类型收编（新类型名合法 + JSON 往返）----
    {
        UiWidgetType t = UiWidgetType::Panel;
        check("typename_slider", typeFromName("slider", t) &&
                                     t == UiWidgetType::Slider);
        check("typename_toggle", typeFromName("toggle", t) &&
                                     t == UiWidgetType::Toggle);
        check("typename_list", typeFromName("list", t) &&
                                   t == UiWidgetType::List);
        check("typename_roundtrip_strings",
              std::string(typeName(UiWidgetType::Slider)) == "slider" &&
                  std::string(typeName(UiWidgetType::Toggle)) == "toggle" &&
                  std::string(typeName(UiWidgetType::List)) == "list");
    }

    std::printf("UIVAL-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

} // namespace ui2
