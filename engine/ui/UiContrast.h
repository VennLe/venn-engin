#pragma once

// ============================================================
// engine/ui/UiContrast.h —— WCAG 2.1 对比度量化（P2-⑤，header-only）
//
// 目的不是"把颜色改成达标"，而是**先能量化**：
//   · 正确的 WCAG 相对亮度 / 对比度比公式（不是 Rec.601 luma）；
//   · 对现有 10 套主题的语义色对做测量并如实报告不达标项；
//   · 提供 checkPair() 给后续主题改动当闸门。
//
// ⚠ 纪律：本文件**不修改任何现有颜色值**，也不让现存低对比色对把自检判红
//   （那会让新套件一上线就红，且逼着人去改颜色 → 196 例像素基线全失效）。
//   低对比项以 CONTRAST-LOW 日志暴露，计数写进 CONTRAST-TOTAL 的 low=。
//   把 low 降到 0 是独立的后续工作，需要连带重算像素基线。
// ============================================================

#include "ui/ImGuiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ui {
namespace contrast {

// sRGB 分量 → 线性光（WCAG 2.1 定义，注意 0.04045 而非 0.03928 的
// IEC 61966-2-1 变体；两者在 8bit 色阶上差异 < 0.1%，这里用 WCAG 原文值）。
inline float srgbToLinear(float c) {
    c = std::max(0.0f, std::min(1.0f, c));
    return c <= 0.04045f ? c / 12.92f
                         : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// 相对亮度：0.2126 R + 0.7152 G + 0.0722 B（Rec.709 系数）
inline float relativeLuminance(const ImVec4& c) {
    return 0.2126f * srgbToLinear(c.x) +
           0.7152f * srgbToLinear(c.y) +
           0.0722f * srgbToLinear(c.z);
}

// 对比度比：较亮者 / 较暗者，范围 [1, 21]。alpha 不参与（WCAG 对不透明色定义）。
inline float contrastRatio(const ImVec4& a, const ImVec4& b) {
    const float la = relativeLuminance(a);
    const float lb = relativeLuminance(b);
    const float hi = std::max(la, lb);
    const float lo = std::min(la, lb);
    return (hi + 0.05f) / (lo + 0.05f);
}

enum class Level {
    BodyText = 0,   // 正文 4.5:1
    LargeText = 1,  // 大字 / 强调 3.0:1
    UiComponent = 2,// 控件边界 / 图形 3.0:1
};

inline float threshold(Level lv) {
    return lv == Level::BodyText ? 4.5f : 3.0f;
}

struct PairResult {
    const char* pair;
    float ratio;
    float need;
    bool pass;
};

inline PairResult checkPair(const char* name, const ImVec4& fg,
                            const ImVec4& bg, Level lv) {
    const float r = contrastRatio(fg, bg);
    const float need = threshold(lv);
    return {name, r, need, r >= need};
}

// ---------------------------------------------------------------- 自检
// 输出 CONTRAST-TEST / CONTRAST-LOW / CONTRAST-TOTAL，全部纯数值，不建窗口。
inline int runSelfTest() {
    int pass = 0, fail = 0;
    const auto ck = [&](const char* name, bool ok, double actual,
                        double expected, double tol) {
        VK_LOG_INFO("CONTRAST-TEST %s actual=%.6f expected=%.6f tol=%.6f "
                    "result=%s", name, actual, expected, tol,
                    ok ? "PASS" : "FAIL");
        if (ok) ++pass; else ++fail;
    };
    const ImVec4 black(0, 0, 0, 1), white(1, 1, 1, 1);

    // A 公式正确性：三个已知锚点
    ck("black_luma", std::fabs(relativeLuminance(black)) < 1e-6,
       relativeLuminance(black), 0.0, 1e-6);
    ck("white_luma", std::fabs(relativeLuminance(white) - 1.0f) < 1e-6,
       relativeLuminance(white), 1.0, 1e-6);
    ck("black_white_ratio", std::fabs(contrastRatio(black, white) - 21.0f) < 0.01,
       contrastRatio(black, white), 21.0, 0.01);
    ck("same_color_ratio", std::fabs(contrastRatio(white, white) - 1.0f) < 1e-6,
       contrastRatio(white, white), 1.0, 1e-6);

    const ImVec4 mid(0.5f, 0.5f, 0.5f, 1.0f);
    ck("ratio_symmetric",
       std::fabs(contrastRatio(white, mid) - contrastRatio(mid, white)) < 1e-5,
       contrastRatio(white, mid), contrastRatio(mid, white), 1e-5);
    ck("mid_vs_white_between_1_and_21",
       contrastRatio(mid, white) > 1.0f && contrastRatio(mid, white) < 21.0f,
       contrastRatio(mid, white), 4.0, 3.5);

    // B 阈值表
    ck("body_threshold", std::fabs(threshold(Level::BodyText) - 4.5f) < 1e-6,
       threshold(Level::BodyText), 4.5, 1e-6);
    ck("large_threshold", std::fabs(threshold(Level::LargeText) - 3.0f) < 1e-6,
       threshold(Level::LargeText), 3.0, 1e-6);
    ck("ui_threshold", std::fabs(threshold(Level::UiComponent) - 3.0f) < 1e-6,
       threshold(Level::UiComponent), 3.0, 1e-6);

    // C 对全部主题的语义色对做测量。低对比只报告不判红（见文件头纪律）。
    int themes = 0, pairs = 0, low = 0, measured = 0;
    for (int i = 0; i < themeCount(); ++i) {
        ThemeTokens tk;
        ThemeMetrics mt;
        themeTokensAt(i, tk, mt);
        ++themes;
        const PairResult probes[] = {
            checkPair("textDim_on_panel", tk.textDim, tk.panelBg, Level::BodyText),
            checkPair("textFaint_on_panel", tk.textFaint, tk.panelBg, Level::LargeText),
            checkPair("accent_on_panel", tk.accent, tk.panelBg, Level::LargeText),
            checkPair("ok_on_panel", tk.ok, tk.panelBg, Level::LargeText),
            checkPair("error_on_panel", tk.error, tk.panelBg, Level::LargeText),
        };
        for (const PairResult& r : probes) {
            ++pairs;
            if (std::isfinite(r.ratio) && r.ratio >= 1.0f && r.ratio <= 21.0f)
                ++measured;
            if (!r.pass) {
                ++low;
                VK_LOG_INFO("CONTRAST-LOW theme=%d pair=%s ratio=%.3f need=%.1f",
                            i, r.pair, r.ratio, r.need);
            }
        }
    }
    ck("themes_enumerated", themes == themeCount(), themes, themeCount(), 0.0);
    ck("pairs_measured", measured == pairs, measured, pairs, 0.0);
    ck("has_discriminating_power", pairs > 0 && low < pairs,
       low, pairs * 0.5, pairs * 0.5);  // 不能全红（公式错），也不能假装全绿

    VK_LOG_INFO("CONTRAST-TOTAL pass=%d fail=%d themes=%d pairs=%d low=%d",
                pass, fail, themes, pairs, low);
    return fail;
}

} // namespace contrast
} // namespace ui
