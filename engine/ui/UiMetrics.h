#pragma once

// ============================================================
// engine/ui/UiMetrics.h —— 设计系统度量 token（P2-①，header-only）
//
// 背景：`ImGuiTheme.cpp::applyBaseMetrics()` 里 padding / spacing / indent /
// scrollbar 全部写死，注释明说「改这里 = 改版式 = 一批像素断言要重算」。
// 本文件把这些数**收成一张表**，让"改密度"成为显式、可回滚的工程动作。
//
// ⚠ 最硬的纪律：Density::Default 的每个字段必须逐字等于改造前的硬编码值。
//   runSelfTest() 的 A 组把 13 个基线数字钉死，任何漂移立刻红。
//   其他档位只能 opt-in 开启（MYVK_EDITOR_UI_DENSITY），默认零视觉变化。
// ============================================================

#include "core/Logger.h"

#include <cmath>
#include <cstring>

namespace ui {

enum class Density {
    Default = 0,
    Compact = 1,
    Comfortable = 2,
    Count = 3,
};

struct MetricTokens {
    float windowPadX, windowPadY;
    float framePadX;          // framePadY 仍随主题走（ThemeMetrics::framePadY）
    float itemSpacingX, itemSpacingY;
    float itemInnerSpacingX, itemInnerSpacingY;
    float cellPaddingX, cellPaddingY;
    float indentSpacing;
    float scrollbarSize;
    float grabMinSize;
    float tabBorderSize;
    float separatorTextBorderSize;
    float separatorTextPadX, separatorTextPadY;
    float windowTitleAlignX, windowTitleAlignY;
};

inline Density& densityStorage() {
    static Density d = Density::Default;
    return d;
}
inline Density currentDensity() { return densityStorage(); }
inline void setDensity(Density d) { densityStorage() = d; }

inline const char* densityName(Density d) {
    switch (d) {
        case Density::Compact:     return "compact";
        case Density::Comfortable: return "comfortable";
        case Density::Default:     return "default";
        default:                   return "default";
    }
}

inline Density densityFromName(const char* name) {
    if (!name || !*name) return Density::Default;
    if (!std::strcmp(name, "compact")) return Density::Compact;
    if (!std::strcmp(name, "comfortable")) return Density::Comfortable;
    return Density::Default;   // 未知值回落，绝不因拼错而改版式
}

inline MetricTokens metricTokens(Density d) {
    // Default = 改造前 applyBaseMetrics() 的逐字原值，见 runSelfTest() A 组。
    MetricTokens t = {
        10.0f, 8.0f,    // WindowPadding
        9.0f,           // FramePadding.x
        9.0f, 7.0f,     // ItemSpacing
        7.0f, 5.0f,     // ItemInnerSpacing
        7.0f, 5.0f,     // CellPadding
        20.0f,          // IndentSpacing
        13.0f,          // ScrollbarSize
        11.0f,          // GrabMinSize
        0.0f,           // TabBorderSize
        1.0f,           // SeparatorTextBorderSize
        14.0f, 4.0f,    // SeparatorTextPadding
        0.02f, 0.5f,    // WindowTitleAlign
    };
    if (d == Density::Compact) {
        t.windowPadX = 8.0f;  t.windowPadY = 6.0f;
        t.framePadX = 7.0f;
        t.itemSpacingX = 7.0f;  t.itemSpacingY = 5.0f;
        t.itemInnerSpacingX = 5.0f; t.itemInnerSpacingY = 4.0f;
        t.cellPaddingX = 5.0f;  t.cellPaddingY = 4.0f;
        t.indentSpacing = 16.0f;
        t.scrollbarSize = 11.0f;
        t.separatorTextPadX = 11.0f;
    } else if (d == Density::Comfortable) {
        t.windowPadX = 12.0f; t.windowPadY = 10.0f;
        t.framePadX = 11.0f;
        t.itemSpacingX = 11.0f; t.itemSpacingY = 9.0f;
        t.itemInnerSpacingX = 9.0f; t.itemInnerSpacingY = 6.0f;
        t.cellPaddingX = 9.0f;  t.cellPaddingY = 6.0f;
        t.indentSpacing = 24.0f;
        t.scrollbarSize = 15.0f;
        t.separatorTextPadX = 17.0f;
    }
    return t;
}

inline int runMetricsSelfTest() {
    int pass = 0, fail = 0;
    const auto ck = [&](const char* name, bool ok, double actual,
                        double expected, double tol) {
        VK_LOG_INFO("METRICS-TEST %s actual=%.6f expected=%.6f tol=%.6f "
                    "result=%s", name, actual, expected, tol,
                    ok ? "PASS" : "FAIL");
        if (ok) ++pass; else ++fail;
    };
    const auto near = [](float a, float b) {
        return std::fabs(a - b) < 1e-6f;
    };

    // A 默认档位逐字段等于改造前硬编码（防止"顺手调间距"打红 196 例）
    const MetricTokens d = metricTokens(Density::Default);
    ck("windowPadX", near(d.windowPadX, 10.0f), d.windowPadX, 10.0f, 1e-6);
    ck("windowPadY", near(d.windowPadY, 8.0f), d.windowPadY, 8.0f, 1e-6);
    ck("framePadX", near(d.framePadX, 9.0f), d.framePadX, 9.0f, 1e-6);
    ck("itemSpacingX", near(d.itemSpacingX, 9.0f), d.itemSpacingX, 9.0f, 1e-6);
    ck("itemSpacingY", near(d.itemSpacingY, 7.0f), d.itemSpacingY, 7.0f, 1e-6);
    ck("itemInnerSpacingX", near(d.itemInnerSpacingX, 7.0f),
       d.itemInnerSpacingX, 7.0f, 1e-6);
    ck("itemInnerSpacingY", near(d.itemInnerSpacingY, 5.0f),
       d.itemInnerSpacingY, 5.0f, 1e-6);
    ck("cellPaddingX", near(d.cellPaddingX, 7.0f), d.cellPaddingX, 7.0f, 1e-6);
    ck("cellPaddingY", near(d.cellPaddingY, 5.0f), d.cellPaddingY, 5.0f, 1e-6);
    ck("indentSpacing", near(d.indentSpacing, 20.0f), d.indentSpacing, 20.0f, 1e-6);
    ck("scrollbarSize", near(d.scrollbarSize, 13.0f), d.scrollbarSize, 13.0f, 1e-6);
    ck("sepTextPadX", near(d.separatorTextPadX, 14.0f),
       d.separatorTextPadX, 14.0f, 1e-6);
    ck("titleAlignX", near(d.windowTitleAlignX, 0.02f),
       d.windowTitleAlignX, 0.02f, 1e-6);

    // B 档位语义：compact < default < comfortable（只查有代表性的字段）
    const MetricTokens c = metricTokens(Density::Compact);
    const MetricTokens f = metricTokens(Density::Comfortable);
    ck("compact_denser", c.itemSpacingY < d.itemSpacingY &&
       c.windowPadY < d.windowPadY && c.indentSpacing < d.indentSpacing,
       c.itemSpacingY, d.itemSpacingY, 0.0);
    ck("comfortable_looser", f.itemSpacingY > d.itemSpacingY &&
       f.windowPadY > d.windowPadY && f.indentSpacing > d.indentSpacing,
       f.itemSpacingY, d.itemSpacingY, 0.0);
    ck("borders_unchanged", near(c.tabBorderSize, d.tabBorderSize) &&
       near(f.separatorTextBorderSize, d.separatorTextBorderSize),
       c.tabBorderSize, d.tabBorderSize, 1e-6);

    // C 名字解析往返 + 未知回落（拼错不能悄悄改版式）
    ck("name_default", !std::strcmp(densityName(Density::Default), "default"), 1, 1, 0);
    ck("name_compact", !std::strcmp(densityName(Density::Compact), "compact"), 1, 1, 0);
    ck("parse_compact", densityFromName("compact") == Density::Compact, 1, 1, 0);
    ck("parse_comfortable",
       densityFromName("comfortable") == Density::Comfortable, 1, 1, 0);
    ck("unknown_falls_back", densityFromName("typo") == Density::Default, 1, 1, 0);
    ck("null_falls_back", densityFromName(nullptr) == Density::Default, 1, 1, 0);

    VK_LOG_INFO("METRICS-TOTAL pass=%d fail=%d density=%s",
                pass, fail, densityName(currentDensity()));
    return fail;
}

} // namespace ui
