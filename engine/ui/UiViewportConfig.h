#pragma once

// ============================================================
// engine/ui/UiViewportConfig.h —— 多显示器 viewports 配置（P2-③，header-only）
//
// ⚠ 默认 **enabled=false**，逐位等于改造前（ImGui 只开 NavEnableKeyboard）。
//   开启后才能拿到 ImGui 的多视口行为；这是一个明确的 opt-in，原因：
//   浮动面板变成独立 OS 窗口会改变全部编辑器截图像素，直接冲击 196 例基线。
//
// 用法：MYVK_EDITOR_VIEWPORTS=1（或 --editor-viewports，若 argv 侧接线）
// ============================================================

#include "core/Logger.h"

#include <cstdlib>
#include <cstring>

namespace ui {

struct ViewportConfig {
    bool enabled = false;
    bool noAutoMerge = true;    //  dock 节点不自动浮出去（只让显式浮动面板独立）
    bool noTaskBarIcon = false; //  独立窗口在任务栏可见，便于找回
};

inline ViewportConfig& viewportConfigStorage() {
    static ViewportConfig c;
    return c;
}
inline const ViewportConfig& viewportConfig() { return viewportConfigStorage(); }
inline void setViewportConfig(const ViewportConfig& c) { viewportConfigStorage() = c; }

// 从 env 解析；只有值为 "1" / "true" / "on" 才开启，拼错一律关闭。
inline ViewportConfig viewportConfigFromEnv() {
    ViewportConfig c;
    const char* v = std::getenv("MYVK_EDITOR_VIEWPORTS");
    c.enabled = v && (!std::strcmp(v, "1") || !std::strcmp(v, "true") ||
                      !std::strcmp(v, "on"));
    return c;
}

// 当前仓库的 ImGui 分支**没有** ImGuiConfigFlags_ViewportsEnable /
// UpdatePlatformWindows / RenderPlatformWindowsDefault（2026-11-17 编译实测）。
// P0 纪律明令「不换 ImGui docking 分支」，所以这里只做配置层与能力探测：
// 请求开启时如实报告不支持并回落关闭，绝不引用不存在的符号。
inline bool viewportsApiAvailable() { return false; }

// 只改 flags 位图。默认分支完全不碰 flags（零视觉变化）。
constexpr unsigned int kViewportFlagEnable = 1u << 10;
constexpr unsigned int kViewportFlagNoAutoMerge = 1u << 14;
constexpr unsigned int kViewportFlagNoTaskBarIcon = 1u << 15;

inline void applyViewportFlags(unsigned int& flags) {
    const ViewportConfig& c = viewportConfig();
    if (!c.enabled || !viewportsApiAvailable()) return;
    flags |= kViewportFlagEnable;
    if (c.noAutoMerge) flags |= kViewportFlagNoAutoMerge;
    if (c.noTaskBarIcon) flags |= kViewportFlagNoTaskBarIcon;
}

inline int runViewportConfigSelfTest() {
    int pass = 0, fail = 0;
    const auto ck = [&](const char* name, bool ok, int actual, int expected) {
        VK_LOG_INFO("VPORT-TEST %s actual=%d expected=%d result=%s",
                    name, actual, expected, ok ? "PASS" : "FAIL");
        if (ok) ++pass; else ++fail;
    };

    // A 默认必须是关闭的（这是"零视觉变化"的硬契约）
    ViewportConfig fresh;
    ck("default_disabled", !fresh.enabled, fresh.enabled ? 1 : 0, 0);
    ck("default_no_auto_merge", fresh.noAutoMerge, fresh.noAutoMerge ? 1 : 0, 1);
    ck("default_taskbar_visible", !fresh.noTaskBarIcon,
       fresh.noTaskBarIcon ? 1 : 0, 0);

    // B flag 位只在 enabled 时写入
    unsigned int flags = 0u;
    setViewportConfig(fresh);
    applyViewportFlags(flags);
    ck("disabled_touches_nothing", flags == 0u,
       static_cast<int>(flags), 0);

    ViewportConfig on = fresh;
    on.enabled = true;
    setViewportConfig(on);
    applyViewportFlags(flags);
    // 当前分支没有 API → 请求开启也必须保持 flags=0（能力探测生效）
    ck("unsupported_stays_off", flags == 0u,
       static_cast<int>(flags), 0);

    on.noTaskBarIcon = true;
    setViewportConfig(on);
    flags = 0u;
    applyViewportFlags(flags);
    ck("unsupported_stays_off_taskbar", flags == 0u,
       static_cast<int>(flags), 0);

    setViewportConfig(fresh);   // 恢复默认，别带偏后续自检
    VK_LOG_INFO("VPORT-API available=%d reason=%s",
                viewportsApiAvailable() ? 1 : 0,
                viewportsApiAvailable() ? "ok" : "imgui_branch_has_no_viewports_api");
    VK_LOG_INFO("VPORT-TOTAL pass=%d fail=%d enabled=%d",
                pass, fail, fresh.enabled ? 1 : 0);
    return fail;
}

} // namespace ui
