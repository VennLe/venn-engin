#include "ui/ImGuiManager.h"
#include "ui/ImGuiTheme.h"
#include "ui/UiMetrics.h"      // P2-①：版式密度 token
#include "ui/UiViewportConfig.h" // P2-③：多显示器 viewports（默认关闭）
#include "ui/UiFocusOrder.h"     // P2-④：显式焦点序数据层（默认禁用）
#include "rhi/Instance.h"
#include "rhi/Device.h"
#include "rhi/VulkanCommon.h"
#include "render/ShaderPath.h"

#include "assets/AssetPath.h"
#include "core/Dpi.h"
#include "core/Logger.h"

#include <imgui.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_vulkan.h>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ui {

namespace {
// 默认字号（加载 TTF 时用的基础像素尺寸）。比 ImGui 内置位图字体(13px)
// 大、且是矢量字体，缩放后更清晰。
constexpr float kBaseFontSize = 18.0f;

// ---- ImGui 片元着色器的替换品（assets/shaders/imgui.frag.spv）----
//
// 后端自带的那份写的是 `fColor = In.Color * texture(...)`，把 sRGB 顶点色
// **原样**写进 sRGB 交换链 —— 硬件于是再编码一次，整个 UI 亮一大截
// （设计色 #1D1E20 显示成 #5F6063）。替换掉这份片元着色器、在里头做一次
// srgbToLinear 之后，屏幕上才正好是设计色。完整推导见 imgui.frag 顶部注释。
//
// 为什么是**静态**：`VkShaderModuleCreateInfo::pCode` 指向这块内存，后端在
// init 里 vkCreateShaderModule 之后就不再读它了 —— 但"不再读"是后端的实现
// 细节，把生命周期绑到进程上最省心（只有几十 KB）。
// 为什么允许为空：读不到 .spv 时**必须能退回去**（老版本包里没这个文件），
// 退回去的效果是"颜色偏亮"，不是崩溃。空 = 用后端默认着色器。
std::vector<uint32_t> g_imguiFragSpv;

// 返回 true 表示成功装上自定义片元着色器。
bool loadImGuiFragShader() {
    if (!g_imguiFragSpv.empty()) return true;

    std::vector<char> bytes;
    try {
        bytes = vkutil::readFile(render::resolveShaderPath("imgui.frag.spv"));
    } catch (const std::exception& e) {
        VK_LOG_WARN("ImGui: %s", e.what());
        return false;
    }
    // SPIR-V 是 uint32_t 序列：长度必须是 4 的倍数，否则后端读越界。
    if (bytes.size() < 4 || (bytes.size() % 4) != 0) {
        VK_LOG_WARN("ImGui: imgui.frag.spv has bad size (%zu) - ignored",
                    bytes.size());
        return false;
    }
    g_imguiFragSpv.resize(bytes.size() / 4);
    std::memcpy(g_imguiFragSpv.data(), bytes.data(), bytes.size());
    return true;
}

} // namespace

void ImGuiManager::init(GLFWwindow* window, rhi::Instance& instance,
                        rhi::Device& device, VkRenderPass renderPass,
                         uint32_t minImageCount, uint32_t imageCount) {
    // ---- P0：DPI scale（默认 1.0 → 下面所有算式逐位等于改动前）----
    // --dpi-aware 时由 GLFW 报出真实的 per-monitor content scale；
    // --dpi-scale 显式给过就不覆盖。ImGui_ImplGlfw_NewFrame 会自动把
    // io.DisplaySize 设成逻辑尺寸、DisplayFramebufferScale 设成 scale，
    // 所以布局常量 / logRect 坐标全都是逻辑像素，无需逐个改。
    if (core::dpiAutoDetect()) {
        float sx = 1.0f, sy = 1.0f;
        glfwGetWindowContentScale(window, &sx, &sy);
        core::setDpiScale(std::max(sx, sy));
    }
    const float fontPx = kBaseFontSize * core::dpiScale();
    VK_LOG_INFO("DPI-SCALE scale=%.2f autoDetect=%d baseFont=%.0fpx "
                "fontPx=%.0fpx",
                core::dpiScale(), core::dpiAutoDetect() ? 1 : 0,
                kBaseFontSize, fontPx);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    // ---- P2-③ 多显示器 viewports：配置层 + 能力探测，默认关闭 ----
    // 当前 ImGui 分支没有 viewports API（编译实测）；P0 纪律不换 docking 分支。
    // 请求开启时如实报告并回落关闭，io.ConfigFlags 一个位都不动。
    setViewportConfig(viewportConfigFromEnv());
    if (viewportConfig().enabled && !viewportsApiAvailable()) {
        ViewportConfig off = viewportConfig();
        off.enabled = false;
        setViewportConfig(off);
        VK_LOG_INFO("VPORT-UNSUPPORTED requested=1 "
                    "reason=imgui_branch_has_no_viewports_api");
    }

    // ---- P2-① 版式密度 token：默认 default 逐字等于旧硬编码 ----
    if (const char* d = std::getenv("MYVK_EDITOR_UI_DENSITY")) {
        setDensity(densityFromName(d));
        VK_LOG_INFO("UI-METRICS density=%s via=env",
                    densityName(currentDensity()));
    }

    // ---- P2-④ 焦点序数据层：默认禁用，保持 ImGui 声明序 ----
    initFocusOrderFromEnv();
    if (focusOrderEnabled())
        VK_LOG_INFO("UI-FOCUS-ORDER enabled=1 source=env");

    // ---- 自动化跑：imgui.ini 一并不读也不写 ----
    // 编辑器把**浮动面板**（角色窗口 / Preferences / Stats…）的 Pos/Size 交给
    // ImGui 自己持久化，落在 cwd 的 imgui.ini 里。这东西在手动会话里是功能
    // （下次打开还在原处），但对脚本是**毒药**：
    //   手动会话常常是全屏（3840x2054），脚本却把窗口缩到 1600x900 ——
    //   存档里那个在 3840 宽度下完全正常的坐标（实测 [character] 存成
    //   Pos=1559,597 Size=1263,794）一读回来，角色窗口就被顶到客户区右/下
    //   之外：ImGui 照画不误、logRect 照打坐标，可脚本按那段矩形去点击全部
    //   落在窗口外 —— 实测症状正是 verify_character_window 的
    //   "拿到动画条目矩形（CHAR-CLIP）"失败（标签根本切不过去），
    //   而且是**持久化**的：一次踩脏，此后每次都挂。
    // 主面板（Hierarchy/Inspector/viewport/Content…）不受影响：它们的
    // Pos/Size 由 computeLayout() 每帧显式设定，本来就不靠 ini。
    // 这样 MYVK_NO_WINDOW_SAVE 才名副其实（它此前只管 editor_window.ini）——
    // InspectorPanel 里"ini 被 MYVK_NO_WINDOW_SAVE 关掉了"那段注释写的
    // 就是这个约定，只是实现一直缺着。
    if (std::getenv("MYVK_NO_WINDOW_SAVE") || std::getenv("MYVK_FRAMES")) {
        io.IniFilename = nullptr;
        VK_LOG_INFO("ImGui settings persistence disabled (automation run)");
    } else if (const char* redirected = std::getenv("MYVK_IMGUI_INI")) {
        // P1-②：单一 profile。路径来自 editor/SettingsRegistry 注入的 env，
        // engine 层不反向依赖 editor；未激活 profile 时这个 env 不存在，
        // ImGui 仍用默认的 cwd/imgui.ini，逐位不变。
        static std::string iniPath;
        iniPath = redirected;
        io.IniFilename = iniPath.c_str();
        VK_LOG_INFO("ImGui settings persistence redirected to '%s'",
                    iniPath.c_str());
    }

    // 主题（含尺寸度量）—— 具体调色板在 ui/ImGuiTheme.cpp，这里只负责
    // 在启动时应用"当前主题"（默认 VennDark = 改动前那套配色）。
    // 运行中换主题走 ui::applyTheme()，见 Edit ▸ Preferences ▸ Interface。
    applyTheme(currentThemeIndex());

    // ---- 加载矢量字体（DroidSans，随 imgui 一起拷贝到 assets/fonts）----
    // 用矢量 TTF 替代内置位图字体：基础字号更大，且运行时 FontGlobalScale
    // 缩放仍保持可读。找不到字体就退回内置字体（不致命）。
    const std::string fontPath =
        assets::resolveAssetPath("fonts/DroidSans.ttf");
    FILE* fp = std::fopen(fontPath.c_str(), "rb");
    if (fp) {
        std::fclose(fp);
        ImFont* font =
            io.Fonts->AddFontFromFileTTF(fontPath.c_str(), fontPx);
        if (font) {
            io.FontDefault = font;
            VK_LOG_INFO("ImGui font loaded: %s (%.0fpx)",
                        fontPath.c_str(), fontPx);
        } else {
            VK_LOG_WARN("ImGui font load failed: %s (fallback to builtin)",
                        fontPath.c_str());
        }
    } else {
        VK_LOG_WARN("ImGui font not found: %s (fallback to builtin)",
                    fontPath.c_str());
    }

    // ---- 合并一个中文字体（编辑器要支持中文界面）----
    //
    // 为什么是"合并"而不是"换成中文字体"：
    //   · 英文字形仍由 DroidSans 提供 —— 这保证了**英文界面逐像素不变**
    //     （回归里那批像素断言全部按英文界面标定）。
    //   · 中文字形从系统字体补进来（MergeMode）。ImGui 的字符查找是
    //     "先注册的字体优先"，所以两边各取所长，不会串味。
    //
    // ⚠ 中文字体不随仓库分发（微软雅黑 19MB），改用**系统字体**：Windows
    //   自带，路径固定。找不到就只打一条 WARN —— 中文界面的汉字会显示成
    //   '?'，但程序照常跑，英文界面完全不受影响。
    {
        static const char* kCjkCandidates[] = {
            "C:/Windows/Fonts/msyh.ttc",    // 微软雅黑（Win7+ 标配）
            "C:/Windows/Fonts/msyhl.ttc",   // 微软雅黑 Light
            "C:/Windows/Fonts/Deng.ttf",    // 等线
            "C:/Windows/Fonts/simhei.ttf",  // 黑体
            "C:/Windows/Fonts/simsun.ttc",  // 宋体
            "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
            "/System/Library/Fonts/PingFang.ttc",
        };
        const char* picked = nullptr;
        for (const char* p : kCjkCandidates) {
            if (FILE* f = std::fopen(p, "rb")) {
                std::fclose(f);
                picked = p;
                break;
            }
        }
        if (picked) {
            ImFontConfig cfg;
            cfg.MergeMode = true;
            // 只取常用简体字（约 2500 个）：全 CJK 区有 2 万个码位，图集会
            // 撑到 8192x8192，启动慢且吃显存 —— 编辑器界面用不到那些生僻字。
            cfg.GlyphRanges = io.Fonts->GetGlyphRangesChineseSimplifiedCommon();
            // .ttc 是多字体集合，取第 0 个面（微软雅黑常规体）
            cfg.FontNo = 0;
            ImFont* cjk = io.Fonts->AddFontFromFileTTF(
                picked, fontPx, &cfg);
            if (cjk)
                VK_LOG_INFO("ImGui CJK font merged: %s (%.0fpx)", picked,
                            fontPx);
            else
                VK_LOG_WARN("ImGui CJK font merge failed: %s", picked);
        } else {
            VK_LOG_WARN("No CJK font found - Chinese UI text will not render");
        }
    }

    ImGui_ImplGlfw_InitForVulkan(window, true);

    ImGui_ImplVulkan_InitInfo info = {};
    info.Instance = instance.get();
    info.PhysicalDevice = device.physical();
    info.Device = device.get();
    info.QueueFamily = device.graphicsFamily();
    info.Queue = device.graphicsQueue();
    info.DescriptorPoolSize = 64;          // 后端自建内部池
    info.MinImageCount = minImageCount;
    info.ImageCount = imageCount;
    info.ApiVersion = VK_API_VERSION_1_0;
    info.MinAllocationSize = 1024 * 1024;
    info.PipelineInfoMain.RenderPass = renderPass;
    info.PipelineInfoMain.Subpass = 0;
    info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;

    // 片元着色器替换（sRGB 反编码）。装不上就静默退回后端默认那份 ——
    // 现象是"UI 整体偏亮发灰"，不是崩溃。日志里留一条便于定位。
    if (loadImGuiFragShader()) {
        info.CustomShaderFragCreateInfo.sType =
            VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.CustomShaderFragCreateInfo.codeSize =
            g_imguiFragSpv.size() * sizeof(uint32_t);
        info.CustomShaderFragCreateInfo.pCode = g_imguiFragSpv.data();
        VK_LOG_INFO("ImGui fragment shader: imgui.frag.spv (%zu bytes, "
                    "sRGB reverse-encode ON)",
                    g_imguiFragSpv.size() * sizeof(uint32_t));
    } else {
        VK_LOG_WARN("ImGui: custom frag shader unavailable - UI colours will "
                    "be sRGB double-encoded (washed out)");
    }

    if (!ImGui_ImplVulkan_Init(&info)) {
        throw std::runtime_error("ImGui_ImplVulkan_Init failed");
    }
}

void ImGuiManager::beginFrame() {
    // 应用全局字体缩放（运行时即时生效，无需重建字体图集）。
    // 放在 NewFrame 之前，本帧所有 UI 文字都按新缩放渲染。
    // P0：图集已按 base*dpiScale 光栅化，这里除以 scale 把**逻辑字号**
    //     拉回 base，物理字形才是 base*scale 的真实密度。scale=1 时
    //     这一行与改动前逐位相同（m_fontScale / 1.0）。
    ImGui::GetIO().FontGlobalScale = m_fontScale / core::dpiScale();
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
}

void ImGuiManager::setFontScale(float scale) {
    m_fontScale = scale;
}

void ImGuiManager::render(VkCommandBuffer cmd) {
    ImGui::Render();
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}

void ImGuiManager::shutdown() {
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
}

void ImGuiManager::setMinImageCount(uint32_t minImageCount) {
    ImGui_ImplVulkan_SetMinImageCount(minImageCount);
}

bool ImGuiManager::wantCaptureMouse() const {
    return ImGui::GetCurrentContext() != nullptr &&
           ImGui::GetIO().WantCaptureMouse;
}

bool ImGuiManager::wantCaptureKeyboard() const {
    return ImGui::GetCurrentContext() != nullptr &&
           ImGui::GetIO().WantCaptureKeyboard;
}

} // namespace ui
