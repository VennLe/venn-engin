#include "render/Renderer.h"

#include "animation/Pose.h"
#include "core/Window.h"
#include "core/Logger.h"
#include "core/CpuProfiler.h"
#include "scene/Scene.h"
#include "ecs/Components.h"
#include "water/WaterSplash.h"   // #W-SPLASH：按水体浪况派生水花发射器
#include "assets/Mesh.h"
#include "assets/Material.h"
#include "assets/Texture.h"
#include "assets/AssetPath.h"
#include "assets/Model.h"
#include "assets/Skeleton.h"
#include "render/ShaderPath.h"
#include "render/SSAOPass.h"
#include "render/VolumetricFog.h"
#include "render/LightTextureLibrary.h"
#include "render/FrameGraph.h"
#include "render/FeatureRegistry.h"
#include "render/RenderSettingsIO.h"
#include "render/TerrainPass.h"
#include "render/WaterPass.h"
#include "rhi/DeviceLoss.h"   // P1：DEVICE_LOST 检测 / 隔离
#include "ui2/Ui2Settings.h"

// 编辑器视口要把它自己的离屏输出图注册成 ImGui 纹理
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <type_traits>
#include <utility>
#include <unordered_set>

namespace render {

namespace {

// 从环境变量读 MSAA 采样数（默认 4x）
VkSampleCountFlagBits sampleCountFromEnv() {
    const char* s = std::getenv("MYVK_MSAA");
    if (!s) return VK_SAMPLE_COUNT_4_BIT;
    const int n = std::atoi(s);
    switch (n) {
        case 1: return VK_SAMPLE_COUNT_1_BIT;
        case 2: return VK_SAMPLE_COUNT_2_BIT;
        case 8: return VK_SAMPLE_COUNT_8_BIT;
        case 4: return VK_SAMPLE_COUNT_4_BIT;
        default: return VK_SAMPLE_COUNT_4_BIT;
    }
}

// 从环境变量读布尔开关。只有明确写了 0 / false / off 才算关 ——
// 这样"设了但写成别的值"和"没设"都退化成默认值，不会悄悄改行为。
bool envBool(const char* name, bool defaultValue) {
    const char* s = std::getenv(name);
    if (!s) return defaultValue;
    if (s[0] == '0' || s[0] == 'f' || s[0] == 'F') return false;
    if (s[0] == 'o' && (s[1] == 'f' || s[1] == 'F')) return false;
    return true;
}

// 从环境变量读一个整数 —— 用于有**级别**的诊断开关（MYVK_FX_DBG=1 打
// 逐帧计数，=2 再打一份发射器参数）。没设置 / 空串 / 解析不出 → 默认值。
// 与 envBool 同样的态度：宁可退回默认值，也不要让错别字悄悄改行为。
int envInt(const char* name, int defaultValue) {
    const char* s = std::getenv(name);
    if (!s || s[0] == '\0') return defaultValue;
    return std::atoi(s);
}

// set 0 的 binding 数：0=FrameUBO 1=阴影图 2..5=灯/簇/索引/遥测
// 6=骨骼矩阵 7=辐照度 8=预过滤 9=BRDF表 10=天空立方体
// 从环境变量读 "r,g,b"（三个 float）。解析失败就当没设置 ——
// 与 envBool 同样的态度：宁可退回默认值，也不要让错别字悄悄改行为。
bool envVec3(const char* name, glm::vec3& out) {
    const char* s = std::getenv(name);
    if (!s) return false;
    float r = 0.0f, g = 0.0f, b = 0.0f;
    if (std::sscanf(s, "%f,%f,%f", &r, &g, &b) != 3) return false;
    out = glm::vec3(r, g, b);
    return true;
}

// 从环境变量读一个不小于 minValue 的整数
bool envUint(const char* name, uint32_t minValue, uint32_t& out) {
    const char* s = std::getenv(name);
    if (!s) return false;
    const int v = std::atoi(s);
    if (v < static_cast<int>(minValue)) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

// 从环境变量读一个非负浮点（屏幕空间效果的数值参数覆盖用）。
// 与 envBool 同样的态度：写错就退回默认值，不让错别字悄悄改行为。
bool envFloat(const char* name, float& out) {
    const char* s = std::getenv(name);
    if (!s) return false;
    const float v = static_cast<float>(std::atof(s));
    if (!(v >= 0.0f)) return false;  // NaN / 负数都拒绝
    out = v;
    return true;
}

// 25 = 25 个 binding（0..24）；§15 追加 25/26/27 三块 morph SSBO → 28。
constexpr uint32_t kGlobalSetBindings = 32;

// "当前没有绑定任何前向变体管线"的哨兵。
// ⚠ 不能用 0：0 是**合法掩码**（三个关键字全关，也是最常见的材质）。
//    第一个物体恰好是全关时会被误判成"已经绑过了"而跳过绑定 ——
//    结果是拿天空盒/栅格管线残留的状态去画几何。
constexpr KeywordMask kBindsNothing = 0xFFFFFFFFu;

// 把局部 AABB 经世界矩阵变换后重新求包围盒（8 个角点变换 + 取 min/max）。
// 物体带旋转时，变换后的角点不再轴对齐，所以必须重新收紧一次外包盒 ——
// 直接把 lo/hi 乘矩阵会得到错误的（可能更小甚至反转的）盒子。
void transformAabb(const glm::mat4& m, const glm::vec3& lo, const glm::vec3& hi,
                   glm::vec3& outLo, glm::vec3& outHi) {
    const glm::vec3 corners[8] = {
        {lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {lo.x, hi.y, lo.z},
        {hi.x, hi.y, lo.z}, {lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z},
        {lo.x, hi.y, hi.z}, {hi.x, hi.y, hi.z},
    };
    outLo = glm::vec3(1e30f);
    outHi = glm::vec3(-1e30f);
    for (const glm::vec3& c : corners) {
        const glm::vec3 w = glm::vec3(m * glm::vec4(c, 1.0f));
        outLo = glm::min(outLo, w);
        outHi = glm::max(outHi, w);
    }
}

} // namespace

// ============================================================
// E01 · 特性注册表接线
//
// 把 FeatureRegistry 里的参数 id 接到真实成员地址上。写法刻意保持
// "一行一个参数"，因为这张表就是"引擎里到底有哪些可调项"的**清单** ——
// 和 FeatureRegistry.cpp 里的元数据表一一对应，缺一边都会被
// logRegistrySelfCheck() 点名。
//
// ⚠ 绑定必须发生在**成员默认初始化之后**（NSDMI 都在这里之前跑完），
//   因为 bindParam 会把"此刻的值"记成默认值；随后 loadEnvOverrides()
//   才把 env 覆盖写进去。顺序反了会让默认值变成 env 值 → reset 失效。
// ============================================================
void Renderer::bindFeatureParams() {
    using render::ParamKind;

    // ---- 剔除 / LOD ----
    render::bindParam("cull.frustum", &m_frustumCullingEnabled, ParamKind::Bool);
    render::bindParam("hiz.enabled", &m_occlusionCullingEnabled, ParamKind::Bool);
    render::bindParam("hiz.bias", &m_hizBiasNdc, ParamKind::Float);
    render::bindParam("lod.enabled", &m_lodEnabled, ParamKind::Bool);
    render::bindParam("lod.bias", &m_lodBias, ParamKind::Float);
    render::bindParam("lod.force", &m_forcedLodLevel, ParamKind::Int);

    // ---- 天空 / 表面 ----
    render::bindParam("sky.enabled", &m_skyEnabled, ParamKind::Bool);
    render::bindParam("sky.ibl", &m_iblEnabled, ParamKind::Bool);
    render::bindParam("sss.curvature", &m_sssCurvatureScale, ParamKind::Float);
    render::bindParam("pom.coverage", &m_pomCoverageScale, ParamKind::Float);
    // 一个 env（MYVK_POM_FADE="起点,终点"）写两个字段 → 用 aux
    render::bindParamAux("pom.fade", &m_pomFadeStart, &m_pomFadeEnd,
                         ParamKind::Float);
    render::bindParam("pom.maxLayers", &m_pomMaxLayers, ParamKind::Float);

    // ---- 角色光通道（A5，2026-10-26）----
    // ⚠ 绑定必须发生在成员默认初始化之后、loadEnvOverrides() 之前（见
    //   FeatureRegistry 头部的约束 ②），否则"默认值"会取成 0。
    render::bindParam("charlight.enabled", &m_charLightEnabled, ParamKind::Bool);
    render::bindParam("charlight.follow", &m_charLightFollowCamera,
                      ParamKind::Bool);
    render::bindParam("charlight.intensity", &m_charLightIntensity,
                      ParamKind::Float);
    render::bindParam("charlight.ambient", &m_charLightAmbient,
                      ParamKind::Float);
    render::bindParam("charlight.color", &m_charLightColor[0],
                      ParamKind::Color3);

    // ---- 级联阴影 ----
    render::bindParam("shadow.enabled", &m_shadowsEnabled, ParamKind::Bool);
    render::bindParam("shadow.cascades", &m_shadowCascades, ParamKind::Int);
    render::bindParam("shadow.distance", &m_shadowDistance, ParamKind::Float);
    render::bindParam("shadow.lambda", &m_shadowLambda, ParamKind::Float);
    render::bindParam("shadow.resolution", &m_shadowResolution, ParamKind::Int);
    render::bindParam("shadow.fadeStart", &m_shadowFadeStart, ParamKind::Float);
    render::bindParam("shadow.texelSnap", &m_shadowTexelSnap, ParamKind::Bool);
    render::bindParam("shadow.blend", &m_shadowBlend, ParamKind::Float);
    render::bindParam("shadow.harden", &m_shadowHarden, ParamKind::Float);

    // ---- 局部光源阴影 ----
    render::bindParam("lshadow.enabled", &m_localShadowsEnabled,
                      ParamKind::Bool);
    render::bindParam("lshadow.maxLights", &m_localShadowMaxLights,
                      ParamKind::Int);
    render::bindParam("lshadow.resolution", &m_localShadowResolution,
                      ParamKind::Int);
    // 只前三个分量有 env（w 是每帧写的开关位）
    render::bindParam("lshadow.bias", &m_localShadowBias.x, ParamKind::Vec3);

    // ---- 光源修饰 ----
    render::bindParam("lm.ies", &m_iesEnabled, ParamKind::Bool);
    render::bindParam("lm.cookie", &m_cookieEnabled, ParamKind::Bool);
    render::bindParam("lm.areaLight", &m_areaLightEnabled, ParamKind::Bool);

    // ---- 屏幕空间 ----
    render::bindParam("ssao.enabled", &m_screenSpace.ssao, ParamKind::Bool);
    render::bindParam("ssao.radius", &m_screenSpace.ssaoRadius,
                      ParamKind::Float);
    render::bindParam("ssao.strength", &m_screenSpace.ssaoStrength,
                      ParamKind::Float);
    render::bindParam("ssao.bias", &m_screenSpace.ssaoBias, ParamKind::Float);

    render::bindParam("hfog.enabled", &m_screenSpace.fog, ParamKind::Bool);
    render::bindParam("hfog.density", &m_screenSpace.fogDensity,
                      ParamKind::Float);
    render::bindParam("hfog.falloff", &m_screenSpace.fogHeightFalloff,
                      ParamKind::Float);

    render::bindParam("vfog.enabled", &m_screenSpace.vfog, ParamKind::Bool);
    render::bindParam("vfog.density", &m_screenSpace.vfogDensity,
                      ParamKind::Float);
    render::bindParam("vfog.albedo", &m_screenSpace.vfogAlbedo,
                      ParamKind::Float);
    render::bindParam("vfog.falloff", &m_screenSpace.vfogHeightFalloff,
                      ParamKind::Float);
    render::bindParam("vfog.blob", &m_screenSpace.vfogBlobStrength,
                      ParamKind::Float);
    render::bindParam("vfog.phaseG", &m_screenSpace.vfogPhaseG,
                      ParamKind::Float);

    // ---- GI-P0 间接光探针体 ----
    // ---- 天空：大气散射 + 昼夜循环（2026-12-11）----
    render::bindParam("sky.atmosphere", &m_skyAtmosphere, ParamKind::Float);
    render::bindParam("sky.mie", &m_skyMie, ParamKind::Float);
    render::bindParam("sky.rayleigh", &m_skyRayleigh, ParamKind::Float);
    render::bindParam("sky.atmoIntensity", &m_skyAtmoIntensity,
                      ParamKind::Float);
    render::bindParam("sky.timeOfDay", &m_timeOfDay, ParamKind::Float);
    render::bindParam("sky.dayLength", &m_dayLength, ParamKind::Float);
    render::bindParam("sky.autoCycle", &m_skyAutoCycle, ParamKind::Bool);

    // MYVK_GI_BAKE：启动后第一帧自动烘一次（测试钩子；面板上的按钮走
    // requestGiBake()）。刻意不进注册表 —— 它不是"设置"，是一次动作。
    m_giBakePending = std::getenv("MYVK_GI_BAKE") != nullptr;
    render::bindParam("gi.enabled", &m_giEnabled, ParamKind::Bool);
    render::bindParam("gi.intensity", &m_giSettings.intensity,
                      ParamKind::Float);
    render::bindParam("gi.cellSize", &m_giSettings.cellSize, ParamKind::Float);
    render::bindParam("gi.rays", &m_giRays, ParamKind::Float);
    render::bindParam("gi.bounces", &m_giBounces, ParamKind::Float);
    render::bindParam("gi.normalBias", &m_giNormalBias, ParamKind::Float);
    render::bindParam("gi.specOcclusion", &m_giSpecOcc, ParamKind::Float);

    // ---- 植被风场（2026-12-11）----
    // 风向用 Vec3（xyz 三个分量都接 env；w 是每帧写的时间位）。
    render::bindParam("foliage.wind.enabled", &m_foliageWindEnabled,
                      ParamKind::Bool);
    render::bindParam("foliage.wind.strength", &m_foliageWindStrength,
                      ParamKind::Float);
    render::bindParam("foliage.wind.brownian", &m_foliageWindBrownian,
                      ParamKind::Float);
    render::bindParam("foliage.wind.damping", &m_foliageWindDamping,
                      ParamKind::Float);
    render::bindParam("foliage.wind.dir", &m_foliageWindDir.x, ParamKind::Vec3);
    // 草投影（P2，2026-12-13）：默认关，见 Renderer.h 的说明。
    render::bindParam("foliage.grass.castShadow", &m_grassCastShadow,
                      ParamKind::Bool);

    // MYVK_FOLIAGE_WIND_TIME：把风场时钟钉死（验证钩子，理由见
    // Renderer.h 的 m_foliageWindTimeFrozen）。与 MYVK_GI_BAKE 同理不进
    // 注册表 —— 它不是"设置"，是一次性的对照手段。
    if (const char* s = std::getenv("MYVK_FOLIAGE_WIND_TIME")) {
        m_foliageWindTime = static_cast<float>(std::atof(s));
        m_foliageWindTimeFrozen = true;
    }
    // MYVK_GRASS_TIME：草通道那套风场的同一个钩子（两个时钟是分开的，
    // 见 Renderer.h 的 m_foliageWindTime 注释）。草做 A/B 时必须两个都冻。
    m_grassTimeOverride = -1.0f;
    if (const char* s = std::getenv("MYVK_GRASS_TIME")) {
        m_grassTimeOverride = static_cast<float>(std::atof(s));
    }

    render::bindParam("ssgi.enabled", &m_screenSpace.ssgi, ParamKind::Bool);
    render::bindParam("ssgi.strength", &m_screenSpace.ssgiStrength,
                      ParamKind::Float);
    render::bindParam("ssgi.radius", &m_screenSpace.ssgiRadius,
                      ParamKind::Float);

    render::bindParam("ssr.enabled", &m_screenSpace.ssr, ParamKind::Bool);
    render::bindParam("ssr.strength", &m_screenSpace.ssrStrength,
                      ParamKind::Float);
    render::bindParam("ssr.roughness", &m_screenSpace.ssrSurfaceRoughness,
                      ParamKind::Float);

    render::bindParam("godrays.enabled", &m_screenSpace.godrays, ParamKind::Bool);
    render::bindParam("godrays.strength", &m_screenSpace.godraysStrength,
                      ParamKind::Float);

    render::bindParam("decals.enabled", &m_screenSpace.decals, ParamKind::Bool);

    // ---- 反射探针（R5-1）----
    // 探针本体是 ECS 组件（编辑器创建）；这里绑的是全局设置。
    // captureSize / autoFrames 用 ParamKind::Int（字段本身就是 int）。
    render::bindParam("probe.enabled", &m_probeSettings.enabled,
                      ParamKind::Bool);
    render::bindParam("probe.intensity", &m_probeSettings.intensity,
                      ParamKind::Float);
    render::bindParam("probe.captureSize", &m_probeSettings.captureSize,
                      ParamKind::Int);
    render::bindParam("probe.autoFrames", &m_probeSettings.autoCaptureFrames,
                      ParamKind::Int);

    // ---- GPU 粒子（R6-1）----
    // 粒子本体是 ECS 组件（发射器，编辑器里创建）；这里绑的是**全局**
    // 设置 —— 全局倍率 × 组件参数，两者正交。容量 / 发射器上限 /
    // 模拟频率**故意不接 UI**（装机参数，改一次要重建整套显存），
    // 只走 MYVK_FX_CAPACITY / _EMITTERS / _HZ。
    render::bindParam("fx.enabled", &m_particleSettings.enabled,
                      ParamKind::Bool);
    render::bindParam("fx.sizeScale", &m_particleSettings.sizeScale,
                      ParamKind::Float);
    render::bindParam("fx.softness", &m_particleSettings.softness,
                      ParamKind::Float);
    render::bindParam("fx.intensity", &m_particleSettings.intensity,
                      ParamKind::Float);
    render::bindParam("fx.freezeFrame", &m_particleSettings.freezeFrame,
                      ParamKind::Int);

    render::bindParam("taa.enabled", &m_screenSpace.taa, ParamKind::Bool);
    render::bindParam("taa.blend", &m_screenSpace.taaBlend, ParamKind::Float);
    render::bindParam("taa.clamp", &m_screenSpace.taaClamp, ParamKind::Float);

    // ---- 相机效果 ----
    render::bindParam("dof.enabled", &m_cameraFx.dof, ParamKind::Bool);
    render::bindParam("dof.focus", &m_cameraFx.dofFocus, ParamKind::Float);
    render::bindParam("dof.aperture", &m_cameraFx.dofAperture,
                      ParamKind::Float);
    render::bindParam("dof.maxRadius", &m_cameraFx.dofMaxRadius,
                      ParamKind::Float);

    render::bindParam("mb.enabled", &m_cameraFx.motionBlur, ParamKind::Bool);
    render::bindParam("mb.strength", &m_cameraFx.motionBlurStrength,
                      ParamKind::Float);
    render::bindParam("mb.samples", &m_cameraFx.motionBlurSamples,
                      ParamKind::Int);
    render::bindParam("mb.position", &m_cameraFx.motionBlurShutterPosition,
                      ParamKind::Float);
    render::bindParam("mb.simYaw", &m_mbSimYaw, ParamKind::Float);

    render::bindParam("chroma.enabled", &m_cameraFx.chromatic, ParamKind::Bool);
    render::bindParam("chroma.strength", &m_cameraFx.chromaStrength,
                      ParamKind::Float);

    render::bindParam("vig.enabled", &m_cameraFx.vignette, ParamKind::Bool);
    render::bindParam("vig.strength", &m_cameraFx.vignetteStrength,
                      ParamKind::Float);
    render::bindParam("vig.power", &m_cameraFx.vignettePower, ParamKind::Float);

    // ---- 渲染路径 / 纹理 / 变体 ----
    render::bindParam("rp.depthPrepass", &m_depthPrePassEnabled,
                      ParamKind::Bool);
    render::bindParam("rp.clusterCull", &m_clusterCullingEnabled,
                      ParamKind::Bool);
    render::bindParam("rp.instancing", &m_instancingEnabled, ParamKind::Bool);
    render::bindParam("rp.mdi", &m_mdiEnabled, ParamKind::Bool);
    render::bindParam("rp.bindless", &m_bindlessEnabled, ParamKind::Bool);
    render::bindParam("rp.gizmos", &m_showLightGizmos, ParamKind::Bool);
    render::bindParam("rp.jointGizmos", &m_showJointGizmos, ParamKind::Bool);
    render::bindParam("rp.extraView", &m_extraViewWanted, ParamKind::Bool);

    render::bindParam("tex.mipmaps", &m_texMipmaps, ParamKind::Bool);
    render::bindParam("tex.stream", &m_texStream, ParamKind::Bool);
    render::bindParam("tex.aniso", &m_anisoOverride, ParamKind::Float);

    render::bindParam("var.forceMask", &m_forcedKeywordMask, ParamKind::Int);
    render::bindParam("var.taaPhase", &m_taaForcePhase, ParamKind::Int);

    // ---- 视口栅格参数（E02/E09：纯 UI，无 env；开关不在这组里）----
    render::bindParam("grid.minorStep", &m_grid.minorStep, ParamKind::Float);
    render::bindParam("grid.majorStep", &m_grid.majorStep, ParamKind::Float);
    render::bindParam("grid.extent", &m_grid.extent, ParamKind::Float);
    render::bindParam("grid.alpha", &m_grid.alpha, ParamKind::Float);
    render::bindParam("grid.lineWidthPx", &m_grid.lineWidthPx,
                      ParamKind::Float);
    render::bindParam("grid.fadeStart", &m_grid.fadeStart, ParamKind::Float);
    render::bindParam("grid.fadeEnd", &m_grid.fadeEnd, ParamKind::Float);

    // ---- 角色预览的栅格尺度（2026-10-22）----
    // 预览是一个 1.8 m 高的人形特写，世界栅格那套（1 m / 10 m、500 m 见方、
    // 1500 m 处淡出）在距离 3 m 的镜头里等于"只有一条线"。这里换成
    // 10 cm / 50 cm、4 m 见方、2.4 m 起淡出 —— 脚下那一小块地面刚好铺满
    // 视口底部，格距与人物脚掌（约 25 cm）可比，看得出大小关系。
    // 不做 env / UI 绑定：它只服务一个面板，暴露成全局参数只会让"我改的
    // 到底是主视口还是预览"变成一次排查。
    m_previewGrid.extent = 4.0f;
    m_previewGrid.minorStep = 0.10f;
    m_previewGrid.majorStep = 0.50f;
    m_previewGrid.lineWidthPx = 1.2f;
    m_previewGrid.fadeStart = 2.4f;
    m_previewGrid.fadeEnd = 4.0f;
    m_previewGrid.alpha = 0.50f;
    m_previewGrid.minorStrength = 0.5f;
    m_previewGrid.color = glm::vec3(0.62f, 0.66f, 0.72f);

    // ---- 游戏 UI / HUD（U0）----
    // 存储是 ui2::settings() 的普通成员（不是 Renderer 的成员）：游戏 UI
    // 的消费者是 RuntimeApp 与 UiRenderer，Renderer 只是"顺路把它绑上"
    // —— 这样 env / 面板 / config 三条写入口写的是同一份内存。
    ui2::bindFeatureParams();
}

// PostSettings 住在 PostProcess 里，要等 createMainTarget() 建好 m_post
// 才能拿到地址 —— 所以单独一次绑定 + 一次 loadEnvOverrides()。
// loadEnvOverrides() 只处理"尚未应用过"的绑定，所以第二次调用不会把
// 上面那批已经应用过的参数再打一遍（这一点很关键：init() 里有些开关
// 会被设备能力修正，重打会把它覆盖回去）。
void Renderer::bindPostFeatureParams() {
    using render::ParamKind;
    render::PostSettings& ps = m_post->settings();

    render::bindParam("post.exposure", &ps.exposure, ParamKind::Float);
    render::bindParam("post.tonemap", &ps.tonemapMode, ParamKind::Int);
    render::bindParam("post.bloomThreshold", &ps.bloomThreshold,
                      ParamKind::Float);
    render::bindParam("post.bloomKnee", &ps.bloomKnee, ParamKind::Float);
    render::bindParam("post.bloomStrength", &ps.bloomStrength,
                      ParamKind::Float);
    render::bindParam("post.fxaa", &ps.fxaa, ParamKind::Bool);

    render::bindParam("ae.enabled", &ps.autoExposure, ParamKind::Bool);
    render::bindParam("ae.key", &ps.exposureKey, ParamKind::Float);
    render::bindParam("ae.speed", &ps.exposureSpeed, ParamKind::Float);
    render::bindParam("ae.bias", &ps.exposureBias, ParamKind::Float);
    render::bindParam("ae.min", &ps.exposureMin, ParamKind::Float);
    render::bindParam("ae.max", &ps.exposureMax, ParamKind::Float);

    render::bindParam("cg.enabled", &ps.colorGrading, ParamKind::Bool);
    render::bindParam("cg.blend", &ps.cgLutBlend, ParamKind::Float);
    render::bindParam("cg.lift", &ps.cgLift[0], ParamKind::Color3);
    render::bindParam("cg.gamma", &ps.cgGamma[0], ParamKind::Color3);
    render::bindParam("cg.gain", &ps.cgGain[0], ParamKind::Color3);
    render::bindParam("cg.contrast", &ps.cgContrast, ParamKind::Float);
    render::bindParam("cg.saturation", &ps.cgSaturation, ParamKind::Float);

    render::bindParam("drs.enabled", &ps.dynamicRes, ParamKind::Bool);
    render::bindParam("drs.auto", &ps.drsAuto, ParamKind::Bool);
    render::bindParam("drs.scale", &ps.renderScale, ParamKind::Float);
    render::bindParam("drs.targetMs", &ps.drsTargetMs, ParamKind::Float);
    render::bindParam("drs.minScale", &ps.drsMinScale, ParamKind::Float);
    render::bindParam("drs.maxScale", &ps.drsMaxScale, ParamKind::Float);
    render::bindParam("drs.sharpness", &ps.drsSharpness, ParamKind::Float);

    // ---- 描边（NPR，2026-10-25）----
    // 这些参数没有对应成员变量在 HdrTarget 侧 —— 几何缓冲是**无条件**
    // 创建的（描边关了它也照写）。理由：让 renderpass 的附件数量随开关
    // 变化意味着开关一次就要 waitIdle + 重建 renderpass / pipeline /
    // 描述符，而它只是一条 G16R16F 的写（与 HDR 同量级）。
    // 描边关闭时是"没人读"，不是"没人写" —— 这是有意的取舍。
    render::bindParam("outline.enabled", &ps.outline, ParamKind::Bool);
    render::bindParam("outline.width", &ps.outlineWidth, ParamKind::Float);
    render::bindParam("outline.depthThreshold", &ps.outlineDepthThreshold,
                      ParamKind::Float);
    render::bindParam("outline.normalThreshold", &ps.outlineNormalThreshold,
                      ParamKind::Float);
    render::bindParam("outline.strength", &ps.outlineStrength, ParamKind::Float);
    render::bindParam("outline.color", &ps.outlineColor[0], ParamKind::Color3);
}

Renderer::Renderer(core::Window& window) : m_window(window) {
    // 物体级视锥剔除开关。默认开；MYVK_FRUSTUM_CULL=0 可关闭 ——
    // 自动化验证靠它做"开关两次画面必须一致"的对照。
    // ============================================================
    // 环境变量初值 —— 已全部迁进 FeatureRegistry（E01 阶段 A）
    //
    // 原来这里散着 100 多行「成员 = envBool(环境变量名, 默认值)」；现在
    // 每个可调项只在 render/FeatureRegistry.cpp 的 kFeatures[] 里登记
    // 一次，env 名/默认值/取值域/tooltip/UI 档位都在那一处。
    //
    // ⚠ 搬迁是**纯等价变换**：解析语义（envBool 的 "0/f/F/off"、
    //   envFloat 拒绝负数与 NaN、atoi 直取、sscanf 部分解析…）逐条对应
    //   到 EnvMode 上的一个分支；默认值在 bindParam 那一刻从成员捕获，
    //   所以不设任何 env 时行为与搬迁前**逐位一致**（39 例回归基线）。
    //
    // 注册表还额外派生出：Engine/Features 面板的控件、工具提示、
    // 分级折叠、单项复位 —— 这些原来都得手写。
    // ============================================================
    bindFeatureParams();
    // E03 · 设置层级：先把 prefs / project 两层覆盖落下来，**再**读 env。
    // 顺序不能反 —— env 是测试钩子，必须能压过任何存档（两者各记各的
    // applied 标记，见 FeatureRegistry.h 的 BindingView 说明）。
    // 无 config/render.json 时这里零动作、零日志 → 与 E03 之前逐像素一致。
    render::loadStartupLayers();
    render::applyToRegistry();
    render::loadEnvOverrides();

    // 诊断开关不进注册表（它们不是"特性参数"，只是打日志的闸门）。
    m_hizDbg = envBool("MYVK_HIZ_DBG", false);

    // ---- 预积分皮肤散射（R4-2） ----
    //   MYVK_SSS=f → 曲率缩放（默认 kSssDefaultCurvatureScale = 8）。
    //                f = 0 时曲率恒 0 → LUT 退化成 Lambert，正好当"关掉
    //                SSS"的对照组；f > 1 更夸张、f < 1 更含蓄。
    //   只影响 ShadingModel=Skin 的材质 —— Default 材质不引用这段数据，
    //   所以本变量的任何取值都不可能改变 Default 的像素。
    //
    // ---- 视差遮挡贴图（R4-3，POM）----
    //   MYVK_POM=f          → 全局倍率兼开关，乘在材质的 heightScale 上。
    //   MYVK_POM_FADE=a,b   → 距离淡出区间（米）。超出 b 完全退回法线贴图。
    //   MYVK_POM_LAYERS=n   → 层数上限（步进的最大层数，典型 16~64）。
    // 只影响挂了高度图（VENN_PARALLAX）的材质 —— 没挂的整段编掉。
    //
    // ---- 级联阴影（CSM）+ 阴影硬化三件套（R3-1）----
    //   MYVK_SHADOW / _CASCADES / _DIST / _LAMBDA / _RES
    //   MYVK_SHADOW_SNAP=0 关纹素量化；_BLEND 级联混合带宽；_HARDEN 接触硬化
    //
    // ---- 局部光源阴影（点光 / 聚光灯）----
    //   MYVK_LOCAL_SHADOW / _LIGHTS / _RES / _BIAS(三个分量)
    //
    // ---- Shader 变体 / 关键字（见 render/ShaderKeywords.h）----
    //   MYVK_SHADER_FORCE_MASK=n → 无视材质，所有绘制项都用掩码 n。
    //   MYVK_SHADER_VARIANTS=1 在 recordFrame 里读（日志开关，不在这里）。
    //
    // ---- 屏幕空间效果（SSAO / 雾 / SSGI / SSR / God rays / TAA / 贴花）----
    // 全部默认关：像素级回归依赖"什么都不开 = 基线逐位不变"。
    // 环境变量只做初值，运行时由 Engine/Features 面板实时切（零重建）。
    //
    // ---- 光源修饰（R3-3）----
    //   三个都默认**关**：关时逐灯修饰记录全零，着色器走原始光照路径。
    //
    // 以上全部（含各自的 env 名、默认值、取值域、校验规则）已登记在
    // render/FeatureRegistry.cpp 的 kFeatures[]；本函数体顶部那次
    // bindFeatureParams() + loadEnvOverrides() 就是它们的唯一读取点。
    // 详见 FeatureRegistry.h 顶部对迁徙语义的说明。

    // MYVK_IES_FILE="name1:path1;name2:path2" —— 运行时把 .ies 文件
    // 加载进纹理库。解析推迟到库建好之后（见构造函数后段）。
    // 它是**字符串清单**而不是标量参数，所以不进注册表。
    if (const char* s = std::getenv("MYVK_IES_FILE")) m_iesFileSpec = s;

    // ---- 纹理能力钩子（默认全维持旧行为：无 mip、设备默认各向异性）----
    // MYVK_MIPMAP / MYVK_TEXSTREAM / MYVK_ANISO 已登记进注册表（tex.*）。
    // ⚠ m_anisoOverride 的默认值 -1 由成员初始化给出，注册表在绑定时
    //   捕获它；env 只在"能解析成 > 0"时才写入（EnvMode::FloatPositive），
    //   与原代码 `if (envFloat(...) && aniso > 0.0f)` 完全一致。

    // ---- 相机级后处理效果（见 render/CameraEffects.h）----
    // 默认全关（暗角例外：它在引入本模块前就在合成 push 里，默认 0.25）。
    // 关着时对应 pass 不录 / push 参数为 0 → 画面逐像素回基线。
    //
    // MYVK_DOF* / MYVK_MOTIONBLUR / MYVK_MB_* / MYVK_CHROMA* /
    // MYVK_VIGNETTE_* 已登记进注册表（dof.* / mb.* / chroma.* / vig.*）。
    //
    // ⚠ MYVK_VIGNETTE_OFF 是**反向**开关（设了就关暗角），与注册表的
    //   "env 写初值"模型相反，所以留在原地不进注册表。
    if (envBool("MYVK_VIGNETTE_OFF", false)) m_cameraFx.vignette = false;

    // ---- 多相机 / 通用 RenderTarget ----
    //   MYVK_VIEW_CAM=n   → 主视口用 scene.camera(n) 渲染（多相机对照）
    //   MYVK_EXTRA_VIEW=1 → 额外建一个离屏目标（2 号）做通用 RT 演示
    // （extraView 已登记为 rp.extraView；VIEW_CAM 不是"特性参数"而是
    //  "用哪台相机"，留在这里。）
    if (const char* s = std::getenv("MYVK_VIEW_CAM")) {
        const int v = std::atoi(s);
        if (v >= 0) m_viewCameraIndex = static_cast<size_t>(v);
    }
}

Renderer::~Renderer() {
    if (m_device) {
        m_device->waitIdle();

        // 地形：VkImage / VkBuffer / 采样器 / 描述符集全是它自己的，
        // 必须在 Device 与描述符池之前拆掉（否则验证层在退出时报
        // "object leaked"）。
        if (m_terrain) {
            m_terrain->shutdown();
            m_terrain.reset();
        }

        // 水面：同样自持 RenderPass / 图像 / 描述符集
        if (m_water) {
            m_water->shutdown();
            m_water.reset();
        }

        // 析构顺序要点：
        //   ImGui 的管线绑定在 Post 的 render pass 上 → ImGui 先走
        //   视口纹理是 ImGui 后端分配的 descriptor set → 必须早于 ImGui 关闭
        //   Post 的描述符集引用 HDR 的 resolve image view → Post 先于 HdrTarget
        //   ClusteredLighting 持有 SSBO，被 set 0 描述符引用 → 先于描述符池
        //   ShadowPass / 缺省贴图持有 VkPipeline / VkImage → 都要早于 Device
        // ImGui 纹理必须先注销（后端还活着），再关 ImGui 后端；最后才
        // 销毁离屏目标（目标内部 Post 的 RenderPass 被 ImGui 管线引用，
        // 所以必须关完 ImGui 才安全）。
        if (m_imgui) {
            for (auto& t : m_targets) t->releaseImGuiTextures();
            m_imgui->shutdown();
            m_imgui.reset();
        }
        // SSAO 的 R8 图 / FrameGraph 的工作图被 Post 的 framebuffer 与
        // 描述符（按视图句柄）引用 → 先于 HdrTarget（其深度图被这两个
        // 模块的描述符引用）销毁。
        m_frameGraph.reset();
        m_ssao.reset();
        // #472：草持有 VkBuffer / VkPipeline，必须在 device 之前释放。
        m_grass.reset();
        // 目标内部按"先 Post 后 HdrTarget"的顺序析构（RenderTarget 保证）
        m_targets.clear();
        m_mainTarget = nullptr;
        m_previewTarget = nullptr;
        m_extraTarget = nullptr;
        m_hdrTarget = nullptr;
        m_post = nullptr;

        m_depthPrePipelines.clear();
        m_pipelineSky.reset();
        m_gridPipeline.reset();
        m_forwardPipelines.clear();

        m_lighting.reset();

        m_shadowPass.reset();
        // 局部阴影图也被 set 0 的描述符（binding 12）引用 → 同样早于
        // m_descriptors 释放
        m_localShadowPass.reset();
        // 环境图被 set 0 的描述符引用 → 必须早于 m_descriptors 释放
        m_environment.reset();
        m_gi.reset();
        m_lightGizmoMesh.reset();
        m_gizmoCubeMesh.reset();
        m_defaultFlatNormal.reset();
        m_defaultWhite.reset();
        m_defaultBlack.reset();

        // Bindless（R2-3）：它持有自己的描述符池与 layout（纹理数组），
        // 引用的都是上面这些缺省贴图与场景纹理 —— 贴图已放掉，这里接着放。
        m_bindless.reset();

        // 每帧资源（栅栏/信号量/UBO/描述符集）
        for (auto& f : m_frames) {
            if (f.inFlightFence != VK_NULL_HANDLE)
                vkDestroyFence(m_device->get(), f.inFlightFence, nullptr);
            if (f.imageAvailable != VK_NULL_HANDLE)
                vkDestroySemaphore(m_device->get(), f.imageAvailable, nullptr);
            f.globalUBO.reset();
        }
        m_frames.clear();

        destroyRenderFinishedSemaphores();
        m_descriptors.reset();

        // 关键顺序：Swapchain 必须先于 Surface 销毁
        m_swapchain.reset();

        if (m_textureSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(m_device->get(), m_textureSetLayout,
                                         nullptr);
            m_textureSetLayout = VK_NULL_HANDLE;
        }
        if (m_globalSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(m_device->get(), m_globalSetLayout,
                                         nullptr);
            m_globalSetLayout = VK_NULL_HANDLE;
        }
        if (m_surface != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(m_instance->get(), m_surface, nullptr);
            m_surface = VK_NULL_HANDLE;
        }
    }
    // 其余 RAII 成员（CommandPool/Device/Instance）按声明逆序自动析构
}

assets::TextureContext Renderer::textureContext() {
    assets::TextureContext ctx;
    ctx.device = m_device.get();
    ctx.cmdPool = m_commandPool.get();
    ctx.descriptors = m_descriptors.get();
    ctx.textureSetLayout = m_textureSetLayout;
    ctx.maxAnisotropy = m_device->maxSamplerAnisotropy();
    ctx.anisotropyOverride = m_anisoOverride;
    ctx.generateMipmaps = m_texMipmaps;
    ctx.streamMips = m_texStream;
    return ctx;
}

void Renderer::init() {
    // 1) Instance + Surface + Device
    m_instance = std::make_unique<rhi::Instance>(true);
    m_surface = m_window.createSurface(m_instance->get());
    m_device = std::make_unique<rhi::Device>(m_instance->get(), m_surface);

    // 2) Swapchain + CommandPool
    int w = 0, h = 0;
    m_window.framebufferSize(&w, &h);
    m_swapchain = std::make_unique<rhi::Swapchain>(
        *m_device, m_surface, static_cast<uint32_t>(w),
        static_cast<uint32_t>(h));
    m_commandPool = std::make_unique<rhi::CommandPool>(*m_device);

    // 3) Descriptor 布局 + 池
    createDescriptorLayouts();
    // 每个纹理独占一个 descriptor set（albedo/normal/orm 各一个），
    // 所以 sampler 描述符要按"纹理总数"预留；灯数据用了 4 个 storage buffer
    // × 每帧一份，所以 SSBO 也要按帧数留。
    m_descriptors = std::make_unique<rhi::DescriptorAllocator>(
        *m_device, 256, 32, 256, 64);

    // 4) 缺省贴图（材质槽为空时绑定，保证描述符始终有效）
    createDefaultTextures();

    // 4.1) 间接光探针体（GI-P0）。**无条件建** —— 它的构造只分配三张
    //      1×1×1 的缺省 3D 图，让 binding 29/30/31 永远有有效视图可绑
    //      （否则未烘焙时 writeGlobalSet 只能留一个未写的 binding，
    //      验证层会报"描述符未初始化"）。真正的烘焙由 requestGiBake()
    //      或 MYVK_GI_BAKE 触发，烘完才换成真图。
    m_gi = std::make_unique<render::IrradianceVolume>(*m_device,
                                                      *m_commandPool);

    // 4.5) Bindless（R2-3）：材质不再各占 set 1..6。
    //      必须在 createPipelines **之前**建好 —— 前向变体的 setLayouts
    //      里 set 1 就是这里的布局。缺省贴图也要一并注册（材质槽为空时
    //      材质页要指向它们）。
    // MYVK_BINDLESS 已登记为 rp.bindless（构造函数里读好），此处只保留
    // 诊断闸门 + 设备能力降级 —— 降级是"能力修正"而不是"env 读取"，
    // 所以不受注册表约束。
    m_bindlessDbg = envBool("MYVK_BINDLESS_DBG", false);
    if (m_bindlessEnabled && !m_device->supportsBindless()) {
        // 设备不支持就整体降级，绝不半开：半开的症状是"管线建不出来"
        // 或者"数组尾部未初始化的槽被采样"（后者验证层不一定报）。
        VK_LOG_WARN("Bindless: requested but device lacks descriptor "
                    "indexing -> staying OFF");
        m_bindlessEnabled = false;
    }
    if (m_bindlessEnabled) {
        m_bindless = std::make_unique<render::BindlessTextures>();
        if (!m_bindless->init(*m_device, MAX_FRAMES_IN_FLIGHT)) {
            m_bindless.reset();
            m_bindlessEnabled = false;
            VK_LOG_WARN("Bindless: init failed -> staying OFF");
        } else {
            // 缺省白 / 平坦法线 / 黑 —— 下面材质页的兜底槽位。
            // 先注册它们，于是它们恰好占下标 0/1/2，日志一眼能对上。
            const uint32_t iWhite =
                m_bindless->textureIndex(*m_defaultWhite);
            const uint32_t iFlat =
                m_bindless->textureIndex(*m_defaultFlatNormal);
            const uint32_t iBlack = m_bindless->textureIndex(*m_defaultBlack);
            m_bindless->setDefaults(iWhite, iFlat, iBlack);
            VK_LOG_INFO(
                "Bindless: enabled (set1 = textures[%u] + material pages[%u], "
                "defaults white=%u flatNormal=%u black=%u)",
                m_bindless->stats().maxTextures, m_bindless->stats().pageCapacity,
                iWhite, iFlat, iBlack);
        }
    }

    // 5) 灯光可视化用的单位球（Renderer 自建，不进 AssetManager）
    createLightGizmoMesh();
    // 5.5) 关节可视化用的单位立方体（J5-3）：细长立方体当线段用
    createJointGizmoMesh();

    // 6) 阴影 Pass（要在 createFrameResources 之前，因为后者的
    //    set 0 需要绑定阴影贴图视图）
    createShadowPass();

    // 7) 主视口离屏目标（0 号 RenderTarget）：HDR + MSAA + 后处理，
    //    并持有交换链的 render pass。取代过去分开的 createHdrTarget /
    //    createPostProcess 两步 —— 两者本就是同一个离屏目标的两半。
    m_sampleCount = sampleCountFromEnv();
    createMainTarget();

    // 渲染路径开关（深度预通道 / 簇剔除 / 灯 gizmo / 合批）由
    // FeatureRegistry 的 rp.* 在构造函数里统一读 env 并写入成员
    // —— 验证脚本仍走同一批环境变量（MYVK_DEPTH_PREPASS /
    // _CLUSTER_CULL / _LIGHT_GIZMOS / _INSTANCING），语义不变。
    // 这里不再重复读，避免出现"第二个写入口"。

    // Multi-draw indirect + GPU 紧凑化（R2-2，见 render/MdiDraw.h）。默认**关**。
    // 它有三个硬前提，打开时一并带上（并打日志说清楚，免得日后排查
    // "只开了 MDI 却看不到效果"）：
    //   · 遮挡剔除   —— 紧凑化的输入就是 Hi-Z 的测试结果；
    //   · 合批       —— 间接命令按**批**组织（批 = 同掩码+同材质+同网格）；
    //   · 深度预通道 —— 紧凑化要在前向之前拿到**本帧**深度。
    // ⚠ 前提开关（遮挡剔除 / 合批 / 深度预通道）已由注册表的 rp.* 在
    //   构造函数里读好，所以这里的 "改成 true" 不会被后续 env 覆盖。
    //   m_mdiEnabled 本身也是 rp.mdi（MYVK_MDI），此处不再重复读。
    m_mdiDbg = envBool("MYVK_MDI_DBG", false);   // 诊断闸门，不进注册表
    if (m_mdiEnabled) {
        const bool forced = !m_occlusionCullingEnabled || !m_instancingEnabled;
        m_occlusionCullingEnabled = true;
        m_hizDbg = m_hizDbg || m_mdiDbg;
        m_instancingEnabled = true;
        VK_LOG_INFO("MDI: enabled (occlusion=1 instancing=1%s)",
                    forced ? " depth-prepass=1 (forced)" : "");
    }

    // 视差遮挡贴图（R4-3）：全局参数确认（逐材质的深度在 push.skin.y）。
    // 默认倍率 1.0；= 0 时整段短路 → 与没开 POM 逐像素相同。
    VK_LOG_INFO("POM: scale=%.3f fade=%.1f..%.1f m layers=%.0f", 
                static_cast<double>(m_pomCoverageScale),
                static_cast<double>(m_pomFadeStart),
                static_cast<double>(m_pomFadeEnd),
                static_cast<double>(m_pomMaxLayers));

    // 延迟贴花（R4-4）：默认**关**（MYVK_DECALS 已登记为 decals.enabled，
    // 构造函数里读好）。关着时一个 pass 都不录、set0/binding 20..22 绑
    // 全透明图 → pbr.frag 的贴花分支整段跳过（"关 = 基线逐像素不变"）。
    VK_LOG_INFO("DECALS: %s (dbuffer x3 RGBA8, max %u decals/slot)",
                m_screenSpace.decals ? "on" : "off",
                render::DecalBuffer::kMaxDecals);

    // 调试视图模式（R0-2）：MYVK_VIEW_MODE=<0..7> 固定初始模式（自动化
    // 验证用；wireframe 在不支持 fillModeNonSolid 的设备上会被
    // createPipelines 回退成 Lit）。默认 Lit = 原路径。
    if (const char* v = std::getenv("MYVK_VIEW_MODE")) {
        const int mode = std::atoi(v);
        if (mode >= 0 && mode <= static_cast<int>(ViewMode::LightComplexity)) {
            m_viewMode = static_cast<ViewMode>(mode);
        }
    }

    // 8) 屏幕空间效果（SSAO 在预通道与前向之间跑，FrameGraph 在
    //      前向与后处理之间跑 —— 都要在第一次 drawFrame 前建好）。
    //      放在 createMainTarget 之后：renderExtent() 依赖 m_post。
    createScreenSpace();

    // 9) 分簇光照的 GPU 数据 + compute 管线
    createClusteredLighting();

    // 9.5) 天空盒 + IBL 环境贴图（烘焙一次）。
    //      必须在 createPipelines 之前？不 —— 天空管线只依赖 HdrTarget
    //      的 render pass。但它必须在 writeGlobalDescriptors 之前，
    //      因为 set 0 的 binding 7..10 要绑到这些图上。
    createEnvironment();

    // 9.6) 反射探针（R5-1）。只建 CPU 侧对象 + 走一遍 env 读装机参数；
    //      GPU 资源**懒建**（默认关 → 一个字节都不分配）。必须早于
    //      writeGlobalDescriptors —— 它要往 set 0 的 binding 23/24 写
    //      （未就绪时写的是系统自带的缺省 cube array）。
    createReflectionProbes();

    // 9.6.5) P3/P4 材质图程序 SSBO（set 0 binding 28）。常驻一份，
    //    必须在 writeGlobalDescriptors 之前建好 —— 那里要把 buffer 写进
    //    binding 28；即便一个材质图都没有也要绑有效缓冲（否则验证层
    //    layout-07988）。128 KB host-visible，启动开销可忽略。
    m_graphPrograms = std::make_unique<render::GraphProgramStore>();
    if (!m_graphPrograms->init(*m_device)) m_graphPrograms.reset();

    // 9.7) GPU 粒子（R6-1）。与探针同一条约定：只建 CPU 侧对象 + 读装机
    //      参数（容量 / 发射器上限 / 模拟频率），GPU 资源懒建（默认关 →
    //      一个字节都不分配）。它不改 set 0（粒子自己的描述符集内部持有），
    //      所以放在 writeGlobalDescriptors **之后**也安全。
    createParticles();

    // 10) 渲染管线（必须晚于 HdrTarget —— 它要 HDR 的 render pass）
    createPipelines();

    // 10.2) 游戏 UI 通道（U2）。位置有讲究：
    //   · 必须在 createMainTarget **之后** —— 管线要绑在 Post 的输出 pass 上；
    //   · 必须在第一次 drawFrame **之前** —— 否则第一帧没有 UI（无所谓，
    //     但"UI2-STATS 要等 60 帧"会让自动化多等一秒）。
    // ui.enabled=false 时**不建**：少一条管线、少几 MB 顶点缓冲，也保证
    // "关掉这条通道"是真的关掉，而不是"建了但没画"。
    // ⚠ 运行中 `set ui.enabled 1` 也要能生效 → drawFrame 里有同一段懒建。
    if (ui2::settings().enabled) ensureUiRenderer();

    // 10.5) shader 热重载：注册监听名单（要在管线创建之后 —— 记录初始
    //       mtime，保证启动后第一轮 poll 不把"本来就在的文件"当变化）
    watchShaderFiles();

    // 11) 每帧资源（命令缓冲/同步原语/UBO）
    createFrameResources();

    // 11.5) GPU 时戳剖析（R0-1）：默认开，MYVK_GPU_TIMER=0 关。
    // 池大小按 MAX_FRAMES_IN_FLIGHT 分 slot，读回在 fence 之后。
    if (const char* v = std::getenv("MYVK_GPU_TIMER")) {
        m_gpuTiming = std::strcmp(v, "0") != 0;
    }
    if (m_gpuTiming) {
        m_gpuTimer =
            std::make_unique<render::GpuTimer>(*m_device, MAX_FRAMES_IN_FLIGHT);
        if (!m_gpuTimer->valid()) m_gpuTimer.reset();
    }

    // 12) 把 set 0 的 6 个 binding 全部写上
    writeGlobalDescriptors();

    // 13) 每交换链图像一个"渲染完成"信号量
    createRenderFinishedSemaphores();

    // 14) ImGui —— 挂在 Post 的 render pass 上（最外层、直接写交换链）
    m_imgui = std::make_unique<ui::ImGuiManager>();
    m_imgui->init(m_window.handle(), *m_instance, *m_device,
                  m_post->renderPass(), m_swapchain->imageCount(),
                  m_swapchain->imageCount());

    // 14.5) 把 ImGui 回填给所有离屏目标 + 注册输出纹理
    //       （目标建得比 ImGui 早，纹理注册必须晚于 ImGui 初始化）。
    for (auto& t : m_targets) {
        t->setImGui(m_imgui.get());
        t->refreshTextures();
    }

    // 14.6) MYVK_EXTRA_VIEW=1：额外视角目标（2 号），用主场景 camera(1)。
    //       这是"通用 RenderTarget + 多相机"开箱可用的活证据 —— 新增一个
    //       离屏视角只付一次 createRenderTarget()，主链代码一行没改。
    if (m_extraViewWanted) {
        createRenderTarget();
        m_extraTarget = m_targets.back().get();
        m_extraTarget->setSize(320, 180);
        m_extraTarget->apply(m_swapchain->views(), m_swapchain->extent(), {});
        m_extraTarget->refreshTextures();
    }

    const ClusterStats& cs = m_lighting->stats();
    // 通用离屏目标清单（自动验证靠它断言"新增视角只加了一个目标"）。
    // 名字按**指针身份**判断而不是下标 —— 预览目标（1 号）是懒创建的，
    // 额外视角（2 号）可能先于它存在。
    {
        std::string names;
        for (size_t i = 0; i < m_targets.size(); ++i) {
            if (i) names += ", ";
            const render::RenderTarget* t = m_targets[i].get();
            names += (t == m_mainTarget)      ? "main"
                     : (t == m_previewTarget) ? "preview"
                     : (t == m_extraTarget)   ? "extra"
                                              : "aux";
        }
        VK_LOG_INFO("RT-TARGETS count=%u [%s] viewCam=%u extra=%d",
                    static_cast<unsigned>(m_targets.size()), names.c_str(),
                    static_cast<unsigned>(m_viewCameraIndex),
                    m_extraTarget ? 1 : 0);
    }

    // 调试视图模式的启动确认（放在 createPipelines 之后 —— wireframe
    // 可能已因 fillModeNonSolid 缺席被回退，这里打的是最终生效值）。
    VK_LOG_INFO("VIEW-MODE init mode=%s", viewModeName(m_viewMode));

    // E01 自检：把"注册表登记了多少参数 / 实际绑定了多少"打一行，
    // 有登记但没接线的一并点名。放在这里是因为绑定分两处完成
    // （构造函数 + createMainTarget 之后的后处理），此处两者都已就绪。
    render::logRegistrySelfCheck();

    // ---- U0：游戏 UI 通道的能力量测（docs/ui_hud_roadmap.md §3.1）----
    //
    // 为什么先量再动手：`maxBoundDescriptorSets` 是**单次绘制同时绑定**的
    // set 数上限，不是全局总数。3D 主通道恰好用满 8 个，但 UI 是独立
    // 管线、只绑 1 个 set —— 所以"8 个用满 → UI 不能要 set"是错的。
    // 这条日志就是把这个判断钉在**实测值**上，而不是钉在记忆里。
    //
    // 顺带把输出分辨率与交换链格式打出来：UI 的 sRGB 反编码、以及
    // "除的是输出分辨率不是 DRS 分辨率"两条契约都依赖它们。
    {
        const VkPhysicalDeviceLimits& lim = m_device->properties().limits;
        const VkExtent2D outExt = m_post ? m_post->outputExtent() : VkExtent2D{0, 0};
        VK_LOG_INFO("UI2-CAPS maxBoundDescriptorSets=%u maxPerStageDescSamplers=%u "
                    "swapFormat=%d outExtent=%ux%u enabled=%d",
                    static_cast<unsigned>(lim.maxBoundDescriptorSets),
                    static_cast<unsigned>(lim.maxPerStageDescriptorSamplers),
                    static_cast<int>(m_swapchain->format()),
                    static_cast<unsigned>(outExt.width),
                    static_cast<unsigned>(outExt.height),
                    ui2::settings().enabled ? 1 : 0);
    }

    VK_LOG_INFO(
        "Renderer initialized (GPU: %s, MSAA %ux, shadow %u, HDR %ux%u, "
        "clusters %ux%ux%u = %u)",
        m_device->properties().deviceName,
        static_cast<unsigned>(m_sampleCount), m_shadowPass->resolution(),
        m_hdrTarget->extent().width, m_hdrTarget->extent().height, cs.clusterX,
        cs.clusterY, cs.clusterZ, cs.clusterCount);
}

// 游戏 UI 通道（U2）的懒建。
//
// 为什么单独一个函数而不是在 init() 里内联：运行中也能 `set ui.enabled 1`
// （面板上勾一下），那条路径必须在 drawFrame 里补建。两处共用同一个入口，
// 不然"面板打开了却没反应"这种 bug 一定会出现。
//
// ⚠ 建不出来（shader 缺失 / 设备拒绝）只降级，不抛：UI 坏了不该让游戏起不来。
void Renderer::ensureUiRenderer() {
    if (m_uiRenderer || !m_post || !m_device || !m_commandPool) return;
    auto r = std::make_unique<ui2::UiRenderer>();
    if (!r->init(*m_device, *m_commandPool, m_post->renderPass(),
                 MAX_FRAMES_IN_FLIGHT)) {
        VK_LOG_WARN("UI2: init failed -> game UI stays disabled");
        return;
    }
    m_uiRenderer = std::move(r);
    // 图集还没就绪（U1 才加载 SDF 字体）→ 内建 1×1 白兜底，字形会是一块
    // 实心方块。这不是"画错了"，是"图集没加载"的可见信号。
    VK_LOG_INFO("UI2: renderer ready (independent 1-set pipeline)");
}

void Renderer::createDescriptorLayouts() {    // set 0：binding 0 = FrameUBO，binding 1 = 级联阴影图，
    //        binding 2/3/4 = 灯/簇/灯索引 SSBO，binding 5 = 遥测，
    //        binding 6 = 骨骼矩阵 SSBO（蒙皮网格，VERTEX 阶段），
    //        7..10 = IBL 三件套 + 天空立方体，
    //        11 = 局部光源阴影矩阵 SSBO，12 = 局部光源阴影图
    VkDescriptorSetLayoutBinding bindings[kGlobalSetBindings]{};

    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[0].descriptorCount = 1;
    // COMPUTE 也要用：分簇的 compute 着色器要从同一份 UBO 读相机矩阵
    bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT |
                             VK_SHADER_STAGE_FRAGMENT_BIT |
                             VK_SHADER_STAGE_COMPUTE_BIT;

    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    for (uint32_t b = 2; b <= 4; ++b) {
        bindings[b].binding = b;
        bindings[b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[b].descriptorCount = 1;
        bindings[b].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT |
                                 VK_SHADER_STAGE_COMPUTE_BIT;
    }

    bindings[5].binding = 5;
    bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[5].descriptorCount = 1;
    bindings[5].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    // 骨骼矩阵 SSBO：可变长度数组（所有蒙皮模型的关节矩阵总和）。
    // VERTEX 阶段访问（pbr.vert / shadow.vert 的 set0/binding6）。
    bindings[6].binding = 6;
    bindings[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[6].descriptorCount = 1;
    bindings[6].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

    // 7..10：IBL 三件套 + 天空立方体（全在片元阶段用）。
    // 挤在 set 0 的理由与灯数据一样：Vulkan 只保证至少 4 个 set 可同时
    // 绑定，而 set 1..6 已经被六张贴图占满。它们本来就是"每帧全局"资源。
    for (uint32_t b = 7; b <= 10; ++b) {
        bindings[b].binding = b;
        bindings[b].descriptorType =
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[b].descriptorCount = 1;
        bindings[b].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }

    // 11：局部光源的**逐层**阴影矩阵（见 render::LightShadowRecord）。
    // VERTEX 阶段要给 shadow.vert 用来变换顶点（depth-only Pass），
    // FRAGMENT 阶段要给 pbr.frag 用来把片元反投回光源空间求参考深度。
    // 同一块 buffer 被两个阶段读，是因为矩阵只存这一份 —— 渲染与采样
    // 不可能用到不同矩阵。
    bindings[11].binding = 11;
    bindings[11].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[11].descriptorCount = 1;
    bindings[11].stageFlags = VK_SHADER_STAGE_VERTEX_BIT |
                              VK_SHADER_STAGE_FRAGMENT_BIT;

    // 12：局部光源阴影图（2D array 深度图，逐层 = 一盏灯的一个面 / 一整盏聚光）
    bindings[12].binding = 12;
    bindings[12].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[12].descriptorCount = 1;
    bindings[12].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // 13：GPU instancing 的每实例 model 矩阵（见 buildOpaqueBatches）。
    // 只在顶点阶段读；缓冲可能因扩容换对象 —— 扩容处必须重写本 binding。
    bindings[13].binding = 13;
    bindings[13].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[13].descriptorCount = 1;
    bindings[13].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

    // 14：SSAO 结果图（R8 遮蔽图，见 render/SSAOPass.h）。关闭时绑
    // 缺省白图 —— 采样恒 1.0，pbr.frag 的 ambient 乘法逐位不变。
    // 布局上永远存在这个 binding（与 7..10 的 IBL 图同一待遇），
    // 着色器有没有用到它由各自编译单元决定。
    bindings[14].binding = 14;
    bindings[14].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[14].descriptorCount = 1;
    bindings[14].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // 15：Multi-draw indirect 的**紧凑化实例记录**（R2-2，见 MdiDraw）。
    // 只有 pbr.mdi.vert 读它（world matrix + 蒙皮 jointBase）。
    // MDI 关闭时没有任何着色器访问它，但 layout 里必须存在 —— 否则创建
    // MDI 变体管线时验证层会报 VUID-VkGraphicsPipelineCreateInfo-layout-07988
    // （"着色器里声明了资源，layout 里却没有对应的 set/binding"）。
    bindings[15].binding = 15;
    bindings[15].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[15].descriptorCount = 1;
    bindings[15].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

    // 16：Froxel 体积雾的 3D 结果图（R3-2，见 render/VolumetricFog.h）。
    // 前向 pbr.frag 采样它合成 (out = lit·T + inscatter)。关闭时绑
    // 1×1×1 的"透明"图（T=1, inscatter=0）→ 合成退化成 out = lit，
    // 与基线逐位一致（与 SSAO 的缺省白图同一套路）。
    bindings[16].binding = 16;
    bindings[16].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[16].descriptorCount = 1;
    bindings[16].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // 17：逐灯修饰记录（R3-3，LightExtInstance[]）。与 binding 2 的灯表
    // 下标严格对齐；关闭时内容全零 → 着色器走原始光照路径。
    bindings[17].binding = 17;
    bindings[17].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[17].descriptorCount = 1;
    bindings[17].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // 18：光源修饰纹理库（cookie + IES 的 sampler2DArray）。第 0 层恒为
    // 全白 → 任何"没配贴图"的灯都退化成乘 1。库总是存在（程序化生成），
    // 所以这个 binding 永远绑得到有效数组视图。
    bindings[18].binding = 18;
    bindings[18].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[18].descriptorCount = 1;
    bindings[18].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // 19：预积分皮肤散射 LUT（R4-2，256²，UNORM）。只有
    // VENN_SHADING_SKIN 编译单元读它；Default 材质不读。布局上永远存在
    // 这个 binding（与 7..10 / 14 / 16 同一待遇），缺省也绑一张有效表 ——
    // 否则建 Default 变体管线时验证层会报"layout 里缺 shader 声明的资源"
    // （VUID-VkGraphicsPipelineCreateInfo-layout-07988）。
    bindings[19].binding = 19;
    bindings[19].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[19].descriptorCount = 1;
    bindings[19].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // 20/21/22：延迟贴花的三张 DBuffer（R4-4，见 render/DecalBuffer.h）——
    // 反照率 / 世界法线 / 粗糙度-金属度，每张的 alpha 都是 **coverage**。
    // 关着（或场景里没有贴花）时绑一张 1×1 的 (0,0,0,0)：
    // pbr.frag 只看 alpha，恒 0 → 贴花那段整块跳过 → 逐像素回到基线。
    //
    // 与 7..10 / 14 / 16 / 19 同一待遇：布局上永远存在这些 binding，
    // 否则建管线时验证层会报"layout 里缺着色器声明的资源"。
    for (uint32_t b = 20; b <= 22; ++b) {
        bindings[b].binding = b;
        bindings[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[b].descriptorCount = 1;
        bindings[b].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }

    // 23：反射探针的预过滤 cube **array**（R5-1，见 render/ReflectionProbe.h）。
    // 为什么是 array 而不是"每探针一个 binding"：探针数量是运行时变量，
    // binding 数一变就要重建 set layout → 全管线跟着重建。用一个 array，
    // 描述符写一次就再也不用动（与 bindless textures[] 同思路）。
    // 关着 / 还没烘时绑 1×1 的**全黑** cube array —— pbr.frag 里
    // probeParams.x == 0 会直接跳过整段，但 layout 上必须存在这个 binding
    // （否则建任何用 pbr.frag 的管线时验证层报 layout-07988）。
    bindings[23].binding = 23;
    bindings[23].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[23].descriptorCount = 1;
    bindings[23].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // 24：反射探针的逐探针数据（ProbeGpu[]，std430）。
    // 与灯表一样是可变长度 SSBO；空表时绑一块 1 元素的零缓冲，
    // 让 shader 里的 probes[i] 永远不越界（count 由 probeParams.y 给）。
    bindings[24].binding = 24;
    bindings[24].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[24].descriptorCount = 1;
    bindings[24].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // 25/26/27：GPU 形变的三块 SSBO（§15）。
    //
    // 全是 VERTEX 阶段（pbr.vert / shadow.vert 的形变段）。layout 里**永远
    // 存在**这三项，即使引擎里一个带 morph 的资产都没有 —— 否则带 morph
    // 变体的管线会在创建时报 layout-07988。缓冲也永远绑一块有效内存
    // （初始 1 条），着色器按顶点 morphCount / 实例 targetCount 判空，
    // 从不依赖"绑没绑"。
    {
        struct { uint32_t b; } morphBindings[] = {{25}, {26}, {27}};
        for (const auto& mb : morphBindings) {
            bindings[mb.b].binding = mb.b;
            bindings[mb.b].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[mb.b].descriptorCount = 1;
            bindings[mb.b].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        }
    }

    // 28：材质图指令流 SSBO（P3/P4，见 GraphProgramStore.h）。
    // 常驻一份，所有变体共用；没有图的材质 graph.y=0 → 解释器跳过。
    // 布局里永远存在，否则带材质图 hook 的 pbr.frag 变体创建时验证层
    // 会报 layout-07988（与 24/25 同一待遇）。
    bindings[28].binding = 28;
    bindings[28].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[28].descriptorCount = 1;
    bindings[28].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    // 29/30/31：间接光探针体的三张 SH L1 3D 图（GI-P0，见
    // render/IrradianceVolume.h）。R/G/B 各一张，每张 texel 存
    // vec4(L1.xyz, L0)。
    //
    // 布局上**永远存在**（与 7..10 / 14 / 16 / 19 / 20..22 同一待遇）：
    // 否则建任何读它们的 pbr.frag 变体时验证层会报 layout-07988。
    // 未烘焙时绑的是构造期建的 1×1×1 缺省图，giParams.x == 0 让着色器
    // 整段跳过 —— "关 = 基线逐像素不变"。
    for (uint32_t b = 29; b <= 31; ++b) {
        bindings[b].binding = b;
        bindings[b].descriptorType =
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[b].descriptorCount = 1;
        bindings[b].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }

    m_globalSetLayout = rhi::makeSetLayout(
        *m_device, std::vector<VkDescriptorSetLayoutBinding>(bindings,
                                                             bindings + kGlobalSetBindings));

    // set 1/2/3 共用：单纹理采样器（binding 0，frag）
    VkDescriptorSetLayoutBinding texBinding{};
    texBinding.binding = 0;
    texBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    texBinding.descriptorCount = 1;
    texBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    m_textureSetLayout = rhi::makeSetLayout(*m_device, {texBinding});
}

void Renderer::createDefaultTextures() {
    assets::TextureContext ctx = textureContext();

    // ⚠ 这两张都是 **数据贴图**，必须走 UNORM（srgb=false）。
    // 若按颜色贴图建成 SRGB，硬件采样时会做 sRGB→线性解码：
    //   平坦法线 (128,128,255) → 解码后 (0.216,0.216,1.0)
    //   → nSample = (x,y,z)*2-1 = (-0.568, -0.568, 1.0)
    //   即"平坦法线"其实被整体扳了约 39°，于是地平面这类大面片的着色
    //   会随切线基（TBN）的退化与否整块变色，屏幕上就是一道笔直的硬边。
    // 颜色贴图（albedo / emissive）才需要 srgb=true。

    // 白色：albedo 与 ORM 的中性值（乘上因子即等于因子本身）
    uint8_t white[4] = {255, 255, 255, 255};
    m_defaultWhite = std::make_unique<assets::Texture>();
    m_defaultWhite->makeSolid(ctx, white, 4, /*srgb=*/false);

    // 平坦法线：切线空间法线的"无扰动"值 (0, 0, 1) → 编码后 (0.5, 0.5, 1.0)
    uint8_t flatN[4] = {128, 128, 255, 255};
    m_defaultFlatNormal = std::make_unique<assets::Texture>();
    m_defaultFlatNormal->makeSolid(ctx, flatN, 4, /*srgb=*/false);

    // 黑色：emissive 的中性值。自发光在着色器里是**加法**
    // （emissive = factor + map），没绑图时加 0 才是"不发光"。
    // 用白色当默认的话，所有没绑自发光图的材质会整片发白光。
    uint8_t black[4] = {0, 0, 0, 255};
    m_defaultBlack = std::make_unique<assets::Texture>();
    m_defaultBlack->makeSolid(ctx, black, 4, /*srgb=*/false);

    // 全透明：延迟贴花 DBuffer 的"没有贴花"（R4-4）。
    // 前向 Pass 只看 coverage（= alpha），所以中性值必须是 alpha=0。
    // ⚠ 不能用 m_defaultBlack（alpha=255）：那会让整屏都被当成
    //   coverage=1 的黑色贴花，画面直接变黑。
    uint8_t clear[4] = {0, 0, 0, 0};
    m_defaultTransparent = std::make_unique<assets::Texture>();
    m_defaultTransparent->makeSolid(ctx, clear, 4, /*srgb=*/false);

    // ---- R4-2：预积分皮肤散射 LUT ----
    // 优先加载离线烘焙的 assets/textures/sss_lut.dds（tools/make_sss_lut.py
    // 生成，BC1）。**UNORM**（srgb=false）：表里存的是"漫反射响应"这个
    // 物理量，不是颜色 —— 做 sRGB 解码会把整张响应曲线抬亮。
    // 加载失败就程序化生成一张"Lambert 表"兜底：Skin 会退化成与 Default
    // 一样（功能不生效），但绝不崩、不黑 —— 与 IBL 烘不出来时的态度一致。
    auto makeFallbackLut = [&]() {
        m_sssLut = std::make_unique<assets::Texture>();
        constexpr uint32_t kSize = 256;
        std::vector<uint8_t> px(static_cast<size_t>(kSize) * kSize * 4);
        for (uint32_t y = 0; y < kSize; ++y) {
            for (uint32_t x = 0; x < kSize; ++x) {
                const float ndotl =
                    static_cast<float>(x) / static_cast<float>(kSize - 1) * 2.0f -
                    1.0f;
                const uint8_t v = static_cast<uint8_t>(
                    glm::clamp(ndotl, 0.0f, 1.0f) * 255.0f + 0.5f);
                uint8_t* p = &px[(static_cast<size_t>(y) * kSize + x) * 4];
                p[0] = p[1] = p[2] = v;
                p[3] = 255;
            }
        }
        m_sssLut->fromPixels(ctx, px.data(), kSize, kSize, /*srgb=*/false);
    };
    m_sssLut = std::make_unique<assets::Texture>();
    try {
        const std::string p =
            assets::resolveAssetPath("textures/sss_lut.dds");
        m_sssLut->fromDDS(ctx, p, /*srgb=*/false);
        VK_LOG_INFO("SSS: LUT loaded (%s)", p.c_str());
    } catch (const std::exception& e) {
        VK_LOG_WARN("SSS: LUT load failed (%s) -> Lambert fallback", e.what());
        m_sssLut.reset();          // 半成品先销毁（析构会回收已建的图）
        makeFallbackLut();
    }
}

void Renderer::createLightGizmoMesh() {
    // 低模球即可：只是把小光源的位置画成一颗自发光小球
    m_lightGizmoMesh = std::make_unique<assets::Mesh>();
    m_lightGizmoMesh->upload(*m_device, *m_commandPool,
                             assets::makeSphereVertices(1.0f, 12, 8),
                             assets::makeSphereIndices(12, 8));
}

void Renderer::createJointGizmoMesh() {
    // 单位立方体（-0.5..0.5，中心在原点）。关节的连杆与轴都靠**非均匀
    // 缩放**它得到：一条从 p0 到 p1 的线段 = 一个 z 轴拉伸到 |p1-p0|、
    // xy 压到线宽的立方体。比真画线省掉一整条管线（顶点格式、拓扑、
    // shader、descriptor 全都不用动），视觉上无可分辨的差别。
    m_gizmoCubeMesh = std::make_unique<assets::Mesh>();
    m_gizmoCubeMesh->upload(*m_device, *m_commandPool,
                            assets::makeCubeVertices(1.0f),
                            assets::makeCubeIndices());
}

// 把本帧要画的关节几何算成一组 (model 矩阵, 颜色, 是球吗)。**纯 CPU**。
//
// 为什么不直接画：
//   · 逐条关节的模型矩阵要算两遍（一次在提交时算会与剔除/统计错开）
//   · 可视化的失败形态是"什么都没画"。把"算了几条"独立打一行日志，才能
//     区分"场景里没关节"与"有数据但没提交"——这两种情况在画面上一样。
void Renderer::collectJointGizmos(scene::Scene& scene, bool isPreview) {
    // 预览（材质预览 / 探针捕获）不参与：既没有关节可配，也会被绿线糊住。
    // ⚠ 提前 return 而不是先 clear：预览是在主场景之后录制的，clear 掉会
    //   把主场景已经算好的那一批一起抹了（画面上表现为"开了可视化但没东西"）。
    if (isPreview) return;
    m_jointGizmoScratch.clear();
    if (!m_showJointGizmos) return;
    if (!m_lightGizmoMesh || !m_gizmoCubeMesh) return;

    const float r = m_jointGizmoScale;
    if (r <= 1.0e-4f) return;
    // 连杆 / 轴的粗细跟着球半径走。定死 1 cm 的话，把球调到 0.5 m 时
    // 连杆细得像头发丝；反过来球调到 2 cm 时连杆比球还粗。
    const float thick = r * 0.16f;

    ecs::World& w = scene.world();
    int total = 0, dangling = 0, missingBody = 0;

    // 线段 → 拉长的立方体（z 轴对齐线段，xy 取一组正交基）
    const auto line = [&](const glm::vec3& p0, const glm::vec3& p1,
                          float halfWidth, const glm::vec4& c) {
        const glm::vec3 d = p1 - p0;
        const float len = glm::length(d);
        if (len < 1.0e-5f) return;   // 两端重合：没有方向可对齐
        const glm::vec3 z = d / len;
        // ⚠ 参考轴不能与 z 平行，否则 cross 得到零向量 —— 竖直方向的连杆
        //   （比如摆锤的竖直绳）会整个消失，而且不报错。
        const glm::vec3 ref = (std::fabs(z.z) > 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f)
                                                      : glm::vec3(0.0f, 0.0f, 1.0f);
        const glm::vec3 xc = glm::cross(ref, z);
        const float xl = glm::length(xc);
        // 退化基**不提交**：三根轴里有两根是零向量时，立方体在屏幕上的
        // 尺寸是 0 —— 既可能是"看不见"，也可能是 NaN（某些驱动下整帧
        // 变黑），两种都表现为"少画了一根线、日志全绿"。
        // 直接 return 会让 `verts` 少一个，用例 H3 判的是它的**精确值**
        // （竖直连杆 = 4，漏了就 3），于是这条分支漏写会当场变红，而不是
        // 安静地少一根绳子。
        if (xl < 1.0e-6f) return;
        const glm::vec3 x = xc / xl;
        const glm::vec3 y = glm::cross(z, x);
        glm::mat4 m(1.0f);
        m[0] = glm::vec4(x * halfWidth, 0.0f);
        m[1] = glm::vec4(y * halfWidth, 0.0f);
        m[2] = glm::vec4(z * len, 0.0f);
        m[3] = glm::vec4((p0 + p1) * 0.5f, 1.0f);
        m_jointGizmoScratch.push_back({m, c, false});
    };
    const auto ball = [&](const glm::vec3& p, const glm::vec4& c) {
        glm::mat4 m = glm::translate(glm::mat4(1.0f), p);
        m = glm::scale(m, glm::vec3(r));
        m_jointGizmoScratch.push_back({m, c, true});
    };

    w.each<ecs::JointComponent>([&](ecs::Entity e, ecs::JointComponent& jc) {
        ++total;
        // `enabled=false` 的**照画、只是压暗**。用户关掉一条关节往往正是
        // 在调它；这时候把它藏起来会让人以为组件丢了。
        const float dim = jc.enabled ? 1.0f : 0.22f;
        const glm::mat4 mA = scene.worldMatrix(e);
        const glm::vec3 pa = glm::vec3(mA * glm::vec4(jc.anchorSelf, 1.0f));

        const ecs::Entity other = w.find(jc.target);
        glm::vec3 pb = pa;
        const bool ok = other.valid();
        if (ok) {
            pb = glm::vec3(scene.worldMatrix(other) *
                           glm::vec4(jc.anchorTarget, 1.0f));
        } else {
            ++dangling;
        }

        // 红 = 另一端根本没指定；黄 = 指定了但任一端没刚体（Play 时会被
        // `PHYS-JOINT skip` 拦掉）。分开配色能省掉一次翻日志 ——
        // "还没配"和"配错了"是两种不同的下一步动作。
        const bool hasBodyA = w.has<ecs::RigidBodyComponent>(e);
        const bool hasBodyB = ok && w.has<ecs::RigidBodyComponent>(other);
        if (ok && !(hasBodyA && hasBodyB)) ++missingBody;

        glm::vec4 cA(0.25f, 0.68f, 1.00f, 1.0f);
        glm::vec4 cB = ok ? glm::vec4(1.00f, 0.55f, 0.15f, 1.0f)
                          : glm::vec4(1.00f, 0.12f, 0.10f, 1.0f);
        glm::vec4 cL = ok ? glm::vec4(0.82f, 0.85f, 0.88f, 1.0f) : cB;
        if (ok && !(hasBodyA && hasBodyB)) {
            cB = glm::vec4(1.00f, 0.85f, 0.10f, 1.0f);
            cL = cB;
        }

        ball(pa, cA * dim);
        ball(pb, cB * dim);
        line(pa, pb, thick, cL * dim);

        // 铰链 / 滑动有轴（绿色）；焊死 / 球窝 / 距离没有方向性，不画。
        if (jc.kind == ecs::JointKind::Hinge ||
            jc.kind == ecs::JointKind::Slider) {
            const glm::vec3 ax = glm::mat3(mA) * jc.axis;
            const float len = glm::length(ax);
            if (len > 1.0e-5f) {
                const glm::vec3 u = ax / len;
                const float half = r * 3.0f;
                line(pa - u * half, pa + u * half, thick * 0.8f,
                     glm::vec4(0.30f, 1.00f, 0.45f, 1.0f) * dim);
            }
        }
    });

    // 只在**条数变化**的那一刻打一行（同栅格抑制的纪律：逐帧打会把
    // Console 淹掉）。用例靠它断言"可视化真的算出来了"。
    if (total != m_jointGizmoLogged) {
        m_jointGizmoLogged = total;
        VK_LOG_INFO("RENDER joint-gizmos n=%d dangling=%d missing-body=%d "
                    "verts=%zu",
                    total, dangling, missingBody, m_jointGizmoScratch.size());
    }
}

void Renderer::createShadowPass() {
    m_shadowPass = std::make_unique<render::ShadowPass>(
        *m_device, m_globalSetLayout, MAX_FRAMES_IN_FLIGHT, m_shadowResolution);
    m_shadowPass->setCascadeCount(m_shadowCascades);

    // 局部光源阴影的分辨率也走环境变量（与级联同款，便于验证脚本在
    // 不改代码的前提下单独调整这一路）。
    uint32_t localRes = render::LocalShadowPass::kDefaultResolution;
    envUint("MYVK_LOCAL_SHADOW_RES", 128, localRes);
    m_localShadowResolution = localRes;
    m_localShadowPass = std::make_unique<render::LocalShadowPass>(
        *m_device, m_globalSetLayout, MAX_FRAMES_IN_FLIGHT,
        m_localShadowResolution);

    m_localShadowMatrices.assign(render::kMaxLocalShadowLayers, glm::mat4(0.0f));
    m_localShadowLayerLight.assign(render::kMaxLocalShadowLayers, -1);
    m_localShadowNear.assign(render::kMaxLocalShadowLayers, 0.0f);
    m_localShadowFar.assign(render::kMaxLocalShadowLayers, 0.0f);
}

void Renderer::createEnvironment() {
    render::EnvSettings es;

    // ---- 先落预设，再让单项变量覆盖 ----
    // 顺序是刻意的：`MYVK_SKY_PRESET=night` + `MYVK_SKY_CLOUD=0.9` 表示
    // "夜空的配色，但云加满"。反过来的话预设会把单项盖掉，
    // 那种"两个变量一起设、只有一个生效"的行为最难查。
    if (const char* preset = std::getenv("MYVK_SKY_PRESET")) {
        // 用 strcmp 而不是 std::string：本文件没有直接 include <string>
        // （它靠 Renderer.h 间接带进来），依赖间接包含是很脆的写法。
        if (std::strcmp(preset, "day") == 0)
            es.sky = render::SkyParams::clearDay();
        else if (std::strcmp(preset, "overcast") == 0 ||
                 std::strcmp(preset, "rain") == 0)
            es.sky = render::SkyParams::overcast();
        else if (std::strcmp(preset, "night") == 0)
            es.sky = render::SkyParams::night();
        else if (std::strcmp(preset, "dusk") == 0)
            es.sky = render::SkyParams::dusk();
        else
            VK_LOG_WARN("MYVK_SKY_PRESET='%s' 不认识（day/overcast/night/dusk）",
                        preset);
    }

    // 天空模型：默认值与 pbr.frag 的 kFallbackZenith/Ground 一致，
    // 这样"IBL 开/关"两次渲染的天空是同一个，画面差异只来自着色数学。
    // 验证脚本用这两个变量来构造**可判定的因果实验**：
    // 把天顶设成纯红、地面设成纯蓝，一个金属镜面球的上半必然偏红、
    // 下半必然偏蓝 —— 这同时证明了天空生成、面号映射、预过滤、
    // BRDF 表整条链路都在真的生效（任一处错都会让颜色对不上）。
    //
    // 2026-11-01：天空从"两粒颜色"扩成完整的 SkyParams（云 / 星 / 太阳），
    // 这两个变量仍然只覆盖底色两粒 —— 老脚本的因果实验原样成立。
    // 完整参数的入口在 Sky & Atmosphere 面板（→ setSkyParams）。
    envVec3("MYVK_SKY_ZENITH", es.sky.zenith);
    envVec3("MYVK_SKY_GROUND", es.sky.ground);
    envVec3("MYVK_SKY_HORIZON", es.sky.horizon);
    envVec3("MYVK_SKY_CLOUD_COLOR", es.sky.cloudColor);
    envFloat("MYVK_SKY_CLOUD", es.sky.cloudCoverage);
    envFloat("MYVK_SKY_CLOUD_SCALE", es.sky.cloudScale);
    envFloat("MYVK_SKY_STAR", es.sky.starAmount);
    envFloat("MYVK_SKY_SUN", es.sky.sunIntensity);

    // 尺寸/质量覆盖（缩小可以让验证跑得快，放大用于目视）
    envUint("MYVK_SKY_RES", 16, es.skySize);
    envUint("MYVK_IRRADIANCE_RES", 8, es.irradianceSize);
    envUint("MYVK_PREFILTER_RES", 16, es.prefilterSize);
    envUint("MYVK_PREFILTER_MIPS", 1, es.prefilterMips);
    envUint("MYVK_LUT_RES", 16, es.lutSize);
    envUint("MYVK_IBL_SAMPLES", 16, es.prefilterSamples);
    envUint("MYVK_BRDF_SAMPLES", 16, es.brdfSamples);

    m_environment = std::make_unique<render::Environment>(
        *m_device, *m_commandPool, es);
    m_environment->build();

    if (!m_environment->valid()) {
        VK_LOG_ERROR("Environment: build failed, falling back to the "
                     "procedural sky approximation");
        m_environment.reset();
        return;
    }

    const render::Environment::Stats& st = m_environment->stats();
    VK_LOG_INFO("Environment: sky=%u irr=%u pref=%ux%u mips lut=%u",
                st.skySize, st.irradianceSize, st.prefilterSize,
                st.prefilterMips, st.lutSize);

    if (std::getenv("MYVK_ENV_DBG")) {
        const render::Environment::Probe& p = m_environment->probe();
        // 面序：0=+X 1=-X 2=+Y 3=-Y 4=+Z 5=-Z。
        // up = +Z（天顶方向）、side = +Y（水平）、down = -Z（地面方向）。
        // up/side/down 的亮度必须**严格递减** —— 这条断言在 C++ 侧就能
        // 抓到"天空梯度落错轴"（Z-up 引擎里写成 dir.y 的经典 bug）。
        VK_LOG_INFO(
            "ENV-DBG sky=%u irr=%u pref=%u mips=%u lut=%u",
            st.skySize, st.irradianceSize, st.prefilterSize,
            st.prefilterMips, st.lutSize);
        VK_LOG_INFO(
            "ENV-READBACK up=(%.4f,%.4f,%.4f) side=(%.4f,%.4f,%.4f) "
            "down=(%.4f,%.4f,%.4f) lutA10=%.4f lutB10=%.4f "
            "lutA55=%.4f lutB55=%.4f",
            static_cast<double>(p.face[4].x), static_cast<double>(p.face[4].y),
            static_cast<double>(p.face[4].z), static_cast<double>(p.face[2].x),
            static_cast<double>(p.face[2].y), static_cast<double>(p.face[2].z),
            static_cast<double>(p.face[5].x), static_cast<double>(p.face[5].y),
            static_cast<double>(p.face[5].z),
            static_cast<double>(p.lutA_at_ndotv1_rough0),
            static_cast<double>(p.lutB_at_ndotv1_rough0),
            static_cast<double>(p.lutA_at_half),
            static_cast<double>(p.lutB_at_half));
    }

    // 面板读写的"当前天空"以 Environment 里那份为准 —— 它是真正被
    // 烘进 IBL 的那一份，副本多了就会出现"面板显示晴天、反射还是黄昏"。
    m_skyParams = m_environment->sky();
    m_skyDirty = false;
    m_skyRebuildWait = 0;
}

// ---------------------------------------------------------------- 通用离屏目标

size_t Renderer::createRenderTarget() {
    m_targets.push_back(std::make_unique<render::RenderTarget>(
        *m_device, m_swapchain->format(), MAX_FRAMES_IN_FLIGHT, m_sampleCount,
        m_imgui ? m_imgui.get() : nullptr));
    m_targets.back()->setSlotIndex(static_cast<uint32_t>(m_targets.size() - 1));
    return m_targets.size() - 1;
}

uint64_t Renderer::renderTargetTextureId(size_t index) const {
    if (index >= m_targets.size()) return 0;
    return m_targets[index]->textureId(m_currentFrame);
}

// ---------------------------------------------------------------- 反射探针（R5-1）
//
// 三段：① 从探针位置用 6 个面相机把**场景本身**渲进一张立方体贴图；
//       ② 逐 mip 跑 GGX 预过滤（与 Environment 同一个 ibl_prefilter.comp）；
//       ③ pbr.frag 按所在盒体采样。
//
// 这里只负责①的录制与调度，②在 ReflectionProbeSystem::finishCapture 里。

void Renderer::createReflectionProbes() {
    // ⚠ 这里**只填"装机参数"**（容量 / 预过滤质量 / 诊断闸门）。
    //    enabled / intensity / captureSize / autoCaptureFrames 属于
    //    FeatureRegistry 的参数（probe.*），已经在 bindFeatureParams 里
    //    读过 env 并绑好 —— 在这里重读会造出"第二个写入口"，
    //    那正是这个项目一直在避免的东西。这里只做防御性夹紧。
    m_probeSettings.captureSize =
        std::clamp(m_probeSettings.captureSize, 8, 1024);

    envUint("MYVK_PROBE_MAX", 1, m_probeSettings.maxProbes);
    m_probeSettings.maxProbes = std::min(m_probeSettings.maxProbes, 16u);

    envUint("MYVK_PROBE_PREFILTER_RES", 8, m_probeSettings.prefilterSize);
    envUint("MYVK_PROBE_PREFILTER_MIPS", 1, m_probeSettings.prefilterMips);
    envUint("MYVK_PROBE_SAMPLES", 16, m_probeSettings.prefilterSamples);
    m_probeSettings.prefilterSize =
        std::min(m_probeSettings.prefilterSize, 512u);
    m_probeSettings.prefilterMips =
        std::min(m_probeSettings.prefilterMips, 8u);
    // ⚠ mip 链长必须与分辨率自洽：N×N 的图最多只有 1+log2(N) 级。
    //   例如 PREFILTER_RES=8 只支持 4 级，再要 5 级就是**规范违规**
    //   （VUID 直接报 "mipLevels must be less than or equal to the number
    //   of levels in the complete mipmap chain"），图像创建失败、整条
    //   捕获链作废。环境变量是给人手敲的，不能让一个不合理的组合把
    //   渲染器打成一个非法状态 —— 这里夹紧到合法上界。
    {
        uint32_t maxChain = 1;
        for (uint32_t s = m_probeSettings.prefilterSize; s > 1; s >>= 1) ++maxChain;
        m_probeSettings.prefilterMips =
            std::clamp(m_probeSettings.prefilterMips, 1u, maxChain);
    }

    // 诊断闸门：只要日志（PROBE-DUMP），不改渲染行为。读回缓冲由
    // ReflectionProbeSystem 自己按同一个变量开（见其构造函数）。
    m_probeDbg = envBool("MYVK_PROBE_DBG", false);

    m_probes = std::make_unique<render::ReflectionProbeSystem>(
        *m_device, *m_commandPool, m_probeSettings, MAX_FRAMES_IN_FLIGHT);
    // 捕获用的离屏目标必须与主视口同样的采样数 —— 前向管线是照主
    // HdrTarget 的 render pass 建的，采样数不同就打不开那个 framebuffer。
    m_probes->setCaptureSamples(m_sampleCount);

    // ⚠ 这里**不**调 ensureResources()：探针默认关，关着时一个字节的
    //    显存都不该分配（"从没用过探针的运行，显存占用与引入本模块
    //    之前相同"）。真正的分配推迟到第一次真的启用 / 请求捕获时。

    VK_LOG_INFO("PROBE: created (enabled=%d capture=%d prefilter=%u mips=%u "
                "max=%u ssp=%u)",
                m_probeSettings.enabled ? 1 : 0, m_probeSettings.captureSize,
                m_probeSettings.prefilterSize, m_probeSettings.prefilterMips,
                m_probeSettings.maxProbes, m_probeSettings.prefilterSamples);
}

// ============================================================
// R6-1 GPU 粒子（见 fx/ParticleSystem.h）
// ============================================================

void Renderer::createParticles() {
    if (m_particles) return;

    // ---- 装机参数走 env ----
    // 容量 / 发射器上限 / 模拟频率决定**显存布局**，改一次要 waitIdle 并
    // 重建整套资源 —— 属于"装机参数"而不是"面板参数"（与探针的
    // MYVK_PROBE_MAX / PREFILTER_* 同一个取舍，见 check_feature_surface.py
    // 里那一段注释）。上限夹一下：容量是"每发射器的槽位数"，两个数相乘
    // 才是总显存，放开了能被环境变量写成几 GB。
    uint32_t cap = 512;
    envUint("MYVK_FX_CAPACITY", 32, cap);
    cap = std::min(cap, 8192u);
    uint32_t maxEmitters = 8;
    envUint("MYVK_FX_EMITTERS", 1, maxEmitters);
    maxEmitters = std::min(maxEmitters, 64u);
    uint32_t hz = 60;
    envUint("MYVK_FX_HZ", 1, hz);
    hz = std::min(hz, 480u);

    m_particleSettings.perEmitterCapacity = cap;
    m_particleSettings.maxEmitters = maxEmitters;
    m_particleSettings.simHz = hz;

    // 诊断闸门：只要日志（FX-DUMP / FX-EMITTER），不改渲染行为。
    //   1 = 每 30 帧一条 FX-DUMP（GPU 侧计数）；
    //   2 = 再打一份 FX-EMITTER（把交给 GPU 的发射器数据逐值打出来）。
    //       ⚠ 这一级不是"更啰嗦的日志"，它是**唯一**能精确验证
    //       "旧格式与新格式等价"的手段 —— 像素比较做不到（见冻结分支里
    //       关于两条固有不确实性的说明）。
    m_particleDbg = envInt("MYVK_FX_DBG", 0) >= 1;
    m_particleDbgParams = envInt("MYVK_FX_DBG", 0) >= 2;

    m_particles = std::make_unique<fx::ParticleSystem>(
        *m_device, *m_commandPool, m_particleSettings, MAX_FRAMES_IN_FLIGHT);

    // ⚠ 这里**不**调 ensureResources()：粒子默认关，关着时一个字节的显存
    //    都不该分配（"从没用过粒子的运行，显存占用与引入本模块之前相同"）。
    //    真正的分配推迟到第一次真的启用时。
    VK_LOG_INFO("FX: created (enabled=%d cap=%u emitters=%u simHz=%u "
                "poolMB=%.2f)",
                m_particleSettings.enabled ? 1 : 0, cap, maxEmitters, hz,
                static_cast<double>(cap) * static_cast<double>(maxEmitters) *
                    static_cast<double>(sizeof(fx::ParticleGpu)) / 1048576.0);
}

// #W-SPLASH：把一块水体的浪况派生进一个"虚拟"水花发射器（不挂实体组件，
// 直接填 GPU 记录）。位置贴水面边界的迎流侧，Circle/矩形都取其外接半径处；
// shape=Circle + emitFrom=Edge → 沿圆盘边缘发射，radial>0 向外、lifeSpeed.z>0
// 向上 → 水花从岸沿向外上方溅开。alpha/size 曲线必须填非零，否则 shader 里
// fxCurve4 全 0 会让粒子完全透明（粒子系统的默认发射器由组件给了曲线）。
void Renderer::appendSplashEmitters(scene::Scene& scene, float& softMax,
                                    uint32_t& idx) {
    scene.forEachWater([&](ecs::Entity, ecs::WaterComponent& wc) {
        const watersplash::SplashConfig c = watersplash::splashConfig(wc.body);
        if (c.rate <= 0.0f) return;                    // 平静水面零水花
        if (m_particleScratch.size() >= m_particleSettings.maxEmitters) {
            return;                                    // 池上限，静默跳过
        }
        const water::WaterBody& b = wc.body;
        // 发射点 = 水面中心 + 外圈半径处（贴迎流侧）；z = 水位。
        const glm::vec2 dir = glm::normalize(
            glm::length(b.flowDir) > 1e-4 ? b.flowDir : glm::vec2(1.0f, 0.0f));
        const float radius = b.footprintRadius();
        const glm::vec3 wpos(b.center.x + dir.x * radius,
                             b.center.y + dir.y * radius,
                             b.level);

        fx::ParticleEmitterGpu g{};
        g.world = glm::translate(glm::mat4(1.0f), wpos);
        g.origin = glm::vec4(wpos, radius * 0.35f);    // 水花圈半径
        g.gravityDrag = glm::vec4(0.0f, 0.0f, c.gravity, 0.20f);
        g.lifeSpeed = glm::vec4(c.lifetime, 0.25f, c.startSpeed, 0.35f);
        g.shapeExtents = glm::vec4(0.5f, 0.5f, 0.5f,
            std::cos(glm::radians(c.spread)));
        g.sizeCurve = glm::vec4(0.30f, 1.0f, 0.55f, 0.0f);    // 先涨后消
        g.alphaCurve = glm::vec4(0.20f, 1.0f, 0.70f, 0.0f);
        g.play = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);            // 无限循环
        g.emit = glm::vec4(c.rate, 0.0f,
            static_cast<float>(static_cast<int>(ecs::ParticleShape::Circle)),
            static_cast<float>(static_cast<int>(ecs::ParticleEmitFrom::Edge)));
        g.emit2 = glm::vec4(0.0f, 1.0f, 360.0f,
            static_cast<float>(
                static_cast<int>(ecs::ParticleSimulationSpace::World)));
        g.shapeAux = glm::vec4(0.0f, 0.0f, c.gravity, 0.0f);   // local 重力
        g.limitVel = glm::vec4(0.0f, 0.0f, 0.0f, 1.2f);        // w = 径向速度
        g.miscParams = glm::vec4(c.startSize,
            static_cast<float>(static_cast<int>(ecs::ParticleBlend::Alpha)),
            0.0f, c.emissive);
        g.renderMisc = glm::vec4(
            static_cast<float>(
                static_cast<int>(ecs::ParticleRenderMode::Billboard)),
            0.0f, 1.0f, 0.0f);                         // rampCount=1
        g.ramp[0] = c.color;                            // 单停靠点 = 纯水花色
        g.dist = glm::vec4(0.0f, 0.0f, 0.0f,
            static_cast<float>(static_cast<int>(ecs::ParticleSprite::Disc)));

        // 每发射器的距离对账表：水花 rateOverDistance=0，只要 prevPos 初始化
        while (m_particleEmitterPrevPos.size() <= idx) {
            m_particleEmitterPrevPos.push_back(wpos);
            m_particleDistPending.push_back(0.0f);
            m_particleDistCommitted.push_back(0.0f);
            m_particlePrewarmApplied.push_back(false);
        }
        m_particleScratch.push_back(g);
        ++idx;
    });
}

uint32_t Renderer::collectParticleEmitters(scene::Scene& scene) {
    m_particleScratch.clear();
    m_particleEmitterCount = 0;
    if (!m_particleSettings.enabled || !m_particles) return 0;

    // 本帧各发射器的软化距离取**最大值**传给系统（逐粒子携带要多花
    // 4 B × 上万粒子，而粒子之间的软化差异远小于"有 / 无软化"）。
    float softMax = 0.0f;
    uint32_t idx = 0;

    scene.forEachParticleEmitter([&](ecs::Entity e,
                                     ecs::ParticleEmitterComponent& pc) {
        if (m_particleScratch.size() >= m_particleSettings.maxEmitters) return;
        const glm::mat4 world = scene.worldMatrix(e);
        const glm::vec3 wpos(world[3]);

        fx::ParticleEmitterGpu g{};
        // 形状采样与方向都在**发射器局部空间**做，所以整份 world 要传过去
        //（sim 里用 mat3(world) 转方向，用 world * vec4(lp,1) 转位置）。
        g.world = world;
        g.origin = glm::vec4(wpos, pc.shapeRadius);
        g.gravityDrag = glm::vec4(pc.gravity, pc.drag);
        g.lifeSpeed = glm::vec4(pc.lifetime, pc.lifetimeVariance,
                                pc.startSpeed, pc.speedVariance);
        // 扩散半角存 cos 阈值：shader 里对 cos 均匀取样才是**球面上**面积
        // 均匀（对角度均匀取样会让粒子聚在锥轴附近）。夹到 [0,90°] ——
        // 超过 90° 就不是"沿 +Z 的锥"而是全向，那是 Sphere 形状的活。
        g.shapeExtents = glm::vec4(
            pc.shapeExtents,
            std::cos(glm::radians(glm::clamp(pc.spread, 0.0f, 90.0f))));
        g.sizeCurve = pc.sizeOverLife;
        g.alphaCurve = pc.alphaOverLife;

        // ---- Main / Playback ----
        g.play = glm::vec4(std::max(pc.duration, 0.0f),
                           pc.looping ? 1.0f : 0.0f,
                           pc.prewarm ? 1.0f : 0.0f,
                           std::max(pc.startDelay, 0.0f));

        // ---- Emission ----
        g.emit = glm::vec4(
            std::max(pc.rate, 0.0f), std::max(pc.rateOverDistance, 0.0f),
            static_cast<float>(static_cast<int>(pc.shape)),
            static_cast<float>(static_cast<int>(pc.emitFrom)));
        g.emit2 = glm::vec4(pc.shapeRotation, pc.radiusThickness, pc.arc,
                            static_cast<float>(
                                static_cast<int>(pc.simulationSpace)));

        // ---- Shape 附加：Local 空间要用的局部重力 ----
        // 粒子在局部空间积分，重力必须换到同一空间。
        // inverse(mat3) 只对 3x3 旋转/缩放的线性部分求逆：
        //   localG = inverse(mat3(world)) * worldG
        glm::vec3 gravityLocal = pc.gravity;
        {
            const glm::mat3 lin(world);
            const float det = glm::determinant(lin);
            if (std::abs(det) > 1e-8f) {
                gravityLocal = glm::inverse(lin) * pc.gravity;
            }
        }
        const bool speedModOn =
            glm::dot(pc.speedModifier, pc.speedModifier) > 0.0f;
        g.shapeAux = glm::vec4(gravityLocal, speedModOn ? 1.0f : 0.0f);

        // ---- Velocity over Lifetime ----
        g.velX = pc.velOverLifeX;
        g.velY = pc.velOverLifeY;
        g.velZ = pc.velOverLifeZ;
        g.speedMod = pc.speedModifier;
        g.orbital = glm::vec4(pc.orbital, pc.orbitalOffset);

        // ---- Force / Limit Velocity ----
        g.force = glm::vec4(pc.force, pc.forceRandomize);
        g.limitVel = glm::vec4(pc.limitSpeed, pc.limitDampen,
                               pc.limitVelEnabled ? 1.0f : 0.0f, pc.radial);

        // ---- Rotation over Lifetime ----
        g.rot = glm::vec4(pc.startRotation, pc.startRotationVariance,
                          pc.angularVelocity, pc.angularVelocityVariance);

        // ---- Noise ----
        g.noiseA = glm::vec4(pc.noiseStrength, pc.noiseFrequency,
                             pc.noiseScrollSpeed, pc.noiseDamping);
        g.noiseB = glm::vec4(pc.noiseEnabled ? 1.0f : 0.0f,
                             static_cast<float>(glm::clamp(pc.noiseOctaves, 1, 4)),
                             pc.velOverLifeWorldSpace ? 1.0f : 0.0f, 0.0f);

        // ---- Renderer ----
        g.miscParams = glm::vec4(pc.startSize,
                                 static_cast<float>(static_cast<int>(pc.blend)),
                                 pc.stretchScale, pc.emissive);
        int rampCount = glm::clamp(pc.colorRamp.count, 0, ecs::kMaxColorStops);
        int burstCount = 0;
        for (int b = 0; b < ecs::kMaxBursts; ++b) {
            if (pc.bursts[b].count > 0) ++burstCount;
        }
        g.renderMisc = glm::vec4(
            static_cast<float>(static_cast<int>(pc.renderMode)),
            static_cast<float>(static_cast<int>(pc.sortMode)),
            static_cast<float>(rampCount), static_cast<float>(burstCount));

        // ---- Color over Lifetime（渐变带）----
        for (int s = 0; s < ecs::kMaxColorStops; ++s) {
            g.ramp[s] = pc.colorRamp.stops[s];
        }
        // ---- Bursts ----
        for (int b = 0; b < ecs::kMaxBursts; ++b) {
            const ecs::ParticleBurst& src = pc.bursts[b];
            g.bursts[b] = glm::vec4(src.time, static_cast<float>(src.count),
                                    static_cast<float>(src.cycles),
                                    src.interval);
        }

        // ---- Rate over Distance：累积距离 ----
        // 只有**真的推进了模拟**的那些帧才算距离（见 m_particleDistPending
        // 的说明），否则"渲染帧多走几步"会让发射量与帧率挂上钩。
        while (m_particleEmitterPrevPos.size() <= idx) {
            m_particleEmitterPrevPos.push_back(wpos);
            m_particleDistPending.push_back(0.0f);
            m_particleDistCommitted.push_back(0.0f);
            m_particlePrewarmApplied.push_back(false);
        }
        const float moved = glm::distance(wpos, m_particleEmitterPrevPos[idx]);
        m_particleEmitterPrevPos[idx] = wpos;
        if (pc.rateOverDistance > 0.0f && moved > 0.0f) {
            m_particleDistPending[idx] += moved;
        }
        // w = 贴图形状（ParticleSprite）。这个位置原来写死 0（保留位），
        // 顶点着色器读它、片元用距离场画出对应轮廓 —— 见 particle.frag。
        g.dist = glm::vec4(m_particleDistCommitted[idx] +
                               m_particleDistPending[idx],
                           m_particleDistCommitted[idx], 0.0f,
                           static_cast<float>(static_cast<int>(pc.sprite)));

        // ---- 诊断（MYVK_FX_DBG=2）：把**交给 GPU 的这份数据**逐值打出来 ----
        //
        // 为什么需要这一条：验证"旧格式（burst / colorStart|Mid|End）与新格式
        // （bursts[] / colorRamp[]）读进来等价"**不能**靠像素比较。冻结帧下
        // 两次运行的像素差本来就有非零下界（池分槽 + atomicAdd 顺序，见冻结
        // 分支里的长注释），1.4 的差既可能是兼容层坏了、也可能只是噪声 ——
        // 这样的断言要么假 PASS 要么随机 FAIL。
        //
        // 这里把**解析之后**的结果直接打出来，"等价"就退化成一次字符串
        // 比较：精确、零噪声。顺带让粒子配置可以脱离编辑器审计（"我设的
        // 那 4 条 burst 到底进没进去"不用再靠截图猜）。
        //
        // ⚠ 必须用 %.9g：float32 的十进制往返精度。用 %g（默认 6 位）会把
        //   "不同"的两个值打成一样，"相等"的结论就没有意义了。
        // 单独一个计数器：本人跑在 recordFrame 里，而 FX-DUMP 在 drawFrame 里，
        // 两者谁先谁后不该被这条诊断依赖。`%30==1` → 第 2/32/62… 次收集各一条，
        // 45 帧的短跑就能拿到。
        if (m_particleDbgParams && (m_particleEmitterDumpFrame++ % 30) == 1) {
            auto v3 = [](const glm::vec3& v) {
                char b[96];
                std::snprintf(b, sizeof(b), "(%.9g,%.9g,%.9g)",
                              static_cast<double>(v.x),
                              static_cast<double>(v.y),
                              static_cast<double>(v.z));
                return std::string(b);
            };
            auto v4 = [](const glm::vec4& v) {
                char b[128];
                std::snprintf(b, sizeof(b), "(%.9g,%.9g,%.9g,%.9g)",
                              static_cast<double>(v.x),
                              static_cast<double>(v.y),
                              static_cast<double>(v.z),
                              static_cast<double>(v.w));
                return std::string(b);
            };
            char head[1024];
            std::snprintf(
                head, sizeof(head),
                "FX-EMITTER idx=%u rate=%.9g rateDist=%.9g duration=%.9g "
                "loop=%d prewarm=%d startDelay=%.9g lifetime=%.9g "
                "lifeVar=%.9g speed=%.9g speedVar=%.9g gravity=%s drag=%.9g "
                "shape=%d emitFrom=%d radius=%.9g radiusThickness=%.9g "
                "arc=%.9g spread=%.9g gravityLocal=%s gravityLocalOn=%d "
                "size=%s alpha=%s startSize=%.9g emissive=%.9g blend=%d "
                "mode=%d sort=%d stretch=%.9g soft=%d softDist=%.9g "
                "rampCount=%d renderMisc=%s bursts=%d",
                idx, static_cast<double>(pc.rate),
                static_cast<double>(pc.rateOverDistance),
                static_cast<double>(pc.duration), pc.looping ? 1 : 0,
                pc.prewarm ? 1 : 0, static_cast<double>(pc.startDelay),
                static_cast<double>(pc.lifetime),
                static_cast<double>(pc.lifetimeVariance),
                static_cast<double>(pc.startSpeed),
                static_cast<double>(pc.speedVariance),
                v3(pc.gravity).c_str(), static_cast<double>(pc.drag),
                static_cast<int>(pc.shape), static_cast<int>(pc.emitFrom),
                static_cast<double>(pc.shapeRadius),
                static_cast<double>(pc.radiusThickness),
                static_cast<double>(pc.arc), static_cast<double>(pc.spread),
                v3(g.shapeAux).c_str(),
                g.shapeAux.w > 0.5f ? 1 : 0,
                v4(pc.sizeOverLife).c_str(), v4(pc.alphaOverLife).c_str(),
                static_cast<double>(pc.startSize),
                static_cast<double>(pc.emissive),
                static_cast<int>(pc.blend), static_cast<int>(pc.renderMode),
                static_cast<int>(pc.sortMode),
                static_cast<double>(pc.stretchScale),
                pc.softParticles ? 1 : 0,
                static_cast<double>(pc.softDistance),
                glm::clamp(pc.colorRamp.count, 0, ecs::kMaxColorStops),
                v4(g.renderMisc).c_str(), burstCount);
            std::string line(head);
            // 色带停靠点（只打前 rampCount 个 —— 后面的槽位是脏数据，
            // 打出来只会让"等价"比较被无意义的字节干扰）。
            line += " rampStops=[";
            for (int s = 0; s < rampCount; ++s) {
                line += v4(g.ramp[s]);
            }
            line += "] burstList=[";
            for (int b = 0; b < ecs::kMaxBursts; ++b) {
                line += v4(g.bursts[b]);
            }
            line += "]";
            VK_LOG_INFO("%s", line.c_str());
        }

        m_particleScratch.push_back(g);
        ++idx;

        if (pc.softParticles) softMax = std::max(softMax, pc.softDistance);

        // 池耗尽：rate × lifetime > 每发射器容量 → 槽位会在粒子还没死时
        // 被重新发射（画面表现：粒子中途"跳"到新的出生点）。这是**静态**
        // 条件（一旦成立就一直成立），所以只打一次。
        if (!m_particlePoolWarned && pc.rate > 0.0f &&
            pc.rate * pc.lifetime >
                static_cast<float>(m_particleSettings.perEmitterCapacity)) {
            m_particlePoolWarned = true;
            VK_LOG_WARN("FX-POOL: emitter pool exhausted (rate=%.1f x "
                        "lifetime=%.2f = %.0f > capacity %u) -- slots are "
                        "reused before the particles die; raise "
                        "MYVK_FX_CAPACITY",
                        static_cast<double>(pc.rate),
                        static_cast<double>(pc.lifetime),
                        static_cast<double>(pc.rate * pc.lifetime),
                        m_particleSettings.perEmitterCapacity);
        }
    });

    // #W-SPLASH：按水体浪况追加虚拟水花发射器（splash=0 的水体直接跳过，
    // 老场景/默认水体一个粒子都不派生 → 基线逐位不变）。
    appendSplashEmitters(scene, softMax, idx);

    m_particleEmitterCount = static_cast<uint32_t>(m_particleScratch.size());

    // ---- 排序模式与相机位置（整张紧凑表共用一个）----
    m_particleSortMode = 0;
    {
        uint32_t i = 0;
        for (const fx::ParticleEmitterGpu& g : m_particleScratch) {
            const int m = static_cast<int>(g.renderMisc.y + 0.5f);
            if (m != 0) {
                m_particleSortMode = m;
                break;
            }
            ++i;
        }
        (void)i;
    }
    {
        const scene::Camera& cam =
            m_viewCameraIndex < scene.cameraCount() ? scene.camera(m_viewCameraIndex)
                                                    : scene.camera();
        m_particleSortCamPos = cam.position();
    }

    // ---- Prewarm：把模拟时钟先拨到"一整轮之后" --------------------
    // Unity 的 Prewarm 是"发射器一登场就是稳态"，实现上等价于在 t = 0
    // 之前先跑完一整轮。这里不重跑 GPU（那要几百个 dispatch），而是把
    // 模拟时钟**直接拨过去** —— 固定步长下这两者完全等价。
    //
    // 只在"这个发射器集合还没预热过"时做一次（PreWarm 是开场事件，
    // 不是持续状态）。
    m_particlePrewarmSteps = 0;
    if (!m_particleSettings.enabled) {
        /* 关着的时候不改任何东西 */
    } else {
        uint32_t i = 0;
        for (const fx::ParticleEmitterGpu& g : m_particleScratch) {
            if (i < m_particlePrewarmApplied.size() && !m_particlePrewarmApplied[i] &&
                g.play.z > 0.5f) {
                // duration = 0 时用 lifetime 当一整轮的长度（"让粒子填满
                // 池子"是预热最直观的含义）。
                const float span = (g.play.x > 0.0f) ? g.play.x : g.lifeSpeed.x;
                const uint32_t steps = static_cast<uint32_t>(
                    std::ceil(std::max(span, 0.0f) *
                              static_cast<float>(m_particleSettings.simHz)));
                m_particlePrewarmSteps = std::max(m_particlePrewarmSteps, steps);
                m_particlePrewarmApplied[i] = true;
            }
            ++i;
        }
    }

    m_particles->setSoftDistance(softMax > 0.0f ? softMax : 0.5f);
    return m_particleEmitterCount;
}

// 与 HdrTarget 的重建同步。抽成一个函数是因为有**两个**调用点：
// recreateScreenSpace()（分辨率 / MSAA 变了），以及"首次启用时的懒建"
//（那时资源刚分配，framebuffer 与深度视图都还没接上）。
void Renderer::recreateParticles() {
    if (!m_particles) return;
    const uint32_t n = m_hdrTarget->framesInFlight();
    std::vector<VkImageView> colorViews, depthViews;
    colorViews.reserve(n);
    depthViews.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        // 目标是 HDR 的 **resolve 图**（单采样）—— 前向 pass 的
        // finalLayout 把它留在 SHADER_READ_ONLY，粒子的 pass 接在
        // 那里 continue。不能挂 MSAA 颜色附件：那个 pass 的
        // depthTest/depthWrite 都是关的，挂上去只会白付采样数。
        colorViews.push_back(m_hdrTarget->colorView(i));
        depthViews.push_back(m_hdrTarget->depthSampledView(i));
    }
    m_particles->recreate(renderExtent(), m_hdrTarget->samples(), colorViews,
                          depthViews);
}

// 水面通道的视图重喂（2026-10-21）。
//
// 为什么必须跟 recreateScreenSpace 走：WaterPass 借用两张外来视图 ——
// HdrTarget 的 resolve 图（它往上画）和可采样深度图（它读来做遮挡）。
// HdrTarget 一旦重建，这两张就被销毁了，而 **createPipelines 并不会因此
// 重跑**（管线没变，只有附件变了）。于是 WaterPass 里留着一对悬垂句柄：
//   · framebuffer 挂着已销毁的 resolve 视图 → vkCmdBeginRenderPass 报
//     VUID-VkRenderPassBeginInfo-framebuffer-parameter；
//   · 描述符写的是已销毁的深度视图 → VUID-...-02996；
//   · m_extent 还是旧尺寸 → vkCmdCopyImage 的拷贝区域越界。
// 这三条曾经一起出现（1600x900 缩到 789 宽时一次爆 18 条），根因都是
// "setTargets 只在 createPipelines 里被调过"。
void Renderer::recreateWater() {
    if (!m_water || !m_water->ready()) return;
    const uint32_t n = m_hdrTarget->framesInFlight();
    std::vector<VkImageView> colorViews, depthViews;
    colorViews.reserve(n);
    depthViews.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        colorViews.push_back(m_hdrTarget->colorView(i));
        depthViews.push_back(m_hdrTarget->depthSampledView(i));
    }
    m_water->setTargets(m_hdrTarget->extent(), m_hdrTarget->samples(),
                        colorViews, depthViews);
}

// 收集场景里的探针 → GPU 表。同时**判定是否需要重捕**：
//   · 被显式请求（Inspector 的 Capture 按钮 / console 命令）；
//   · 数据哈希变了（探针增删 / 位置 / 盒体 / 开关任一变化）；
//   · 从来没烘过（m_probeDataHash == 0）；
//   · 自动频率到了（autoCaptureFrames > 0 且距上次捕获够久）。
// 返回 true = 本帧要跑 recordProbeCapture。
bool Renderer::collectProbes(scene::Scene& scene) {
    m_probeScratch.clear();
    m_probePositions.clear();
    if (!m_probeSettings.enabled || !m_probes) return false;

    // ---- 收集 ----
    // 哈希用"逐探针的 4 个标量 + 世界矩阵平移列"，不用浮点逐位相等 ——
    // 目标只是"用户动了探针 → 重捕"，不是密码学哈希。
    uint64_t hash = 1469598103934665603ull;   // FNV-1a 64 偏移基
    auto mix = [&hash](uint64_t v) {
        hash ^= v;
        hash *= 1099511628211ull;
    };
    auto mixF = [&mix](float f) {
        // 量化到 1e-4：编辑器的拖拽会有无意义的尾数抖动，量化后
        // "停手 = 不再重捕"，自动频率那一档才不会被无谓地触发。
        mix(static_cast<uint64_t>(
            static_cast<int64_t>(std::llround(static_cast<double>(f) * 1e4))));
    };

    scene.forEachReflectionProbe([&](ecs::Entity e,
                                     ecs::ReflectionProbeComponent& pc) {
        if (m_probeScratch.size() >= m_probeSettings.maxProbes) return;
        const glm::mat4 world = scene.worldMatrix(e);
        const glm::vec3 pos(world[3]);

        // 实体 scale 折进盒体半轴：放大探针实体 = 放大作用范围。
        // 取**绝对值**：负缩放（镜像）不该把盒子翻成空的（半轴必须是
        // 正数，否则盒内测试恒不成立，探针看起来"完全没生效"）。
        const glm::vec3 sx(std::abs(world[0][0]), std::abs(world[1][1]),
                           std::abs(world[2][2]));
        glm::vec3 ext = pc.extents * sx;
        ext = glm::max(ext, glm::vec3(1e-3f));

        // worldToLocal 只保留**旋转 + 平移**（丢掉缩放）：extents 已经
        // 把 scale 吸收进半轴长度了，再除一次就重复了。
        glm::mat4 rotOnly = world;
        rotOnly[0] = glm::vec4(glm::normalize(glm::vec3(world[0])), 0.0f);
        rotOnly[1] = glm::vec4(glm::normalize(glm::vec3(world[1])), 0.0f);
        rotOnly[2] = glm::vec4(glm::normalize(glm::vec3(world[2])), 0.0f);
        rotOnly[3] = glm::vec4(pos, 1.0f);

        render::ProbeGpu g{};
        g.worldToLocal = glm::inverse(rotOnly);
        g.extents = glm::vec4(ext, glm::max(pc.blendDistance, 1e-3f));
        g.params = glm::vec4(
            pc.intensity, 1.0f, pc.boxProjection ? 1.0f : 0.0f, 0.0f);
        g.worldPos = glm::vec4(pos, 0.0f);
        m_probeScratch.push_back(g);
        m_probePositions.push_back(pos);

        mixF(pos.x); mixF(pos.y); mixF(pos.z);
        mixF(ext.x); mixF(ext.y); mixF(ext.z);
        mixF(pc.intensity);
        mixF(pc.blendDistance);
        mix(static_cast<uint64_t>(pc.boxProjection ? 1 : 0));
    });

    if (m_probeScratch.empty()) {
        // 一个探针都没有 → 不需要捕获，且把 shader 侧也清空。
        m_probes->upload(m_probeScratch, m_currentFrame);
        m_probeDataHash = 0;
        return false;
    }

    const bool dataChanged = (hash != m_probeDataHash);
    m_probeDataHash = hash;

    // ---- 判定 ----
    // 三条**或**的关系（任意一条成立就重捕）：
    //   ① 被显式请求（Inspector 的 Capture 按钮 / 新增探针）；
    //   ② 数据变了，或从来没烘过（hash == 0 且还没捕获过）；
    //   ③ 定期刷新（autoCaptureFrames > 0 时每 N 帧一次；0 = 关）。
    //
    // ⚠ ③ 默认就是 0。理由：捕获一次要渲 6 个面 + 跑满预过滤链，
    //   而**静态场景里重捕的产物与上一份逐位相同** —— 定期重捕在白烧
    //   显存带宽。动态场景（移动的光源 / 物体）才需要它，那时候由用户
    //   在 Engine 面板里给它一个非零值。
    bool need = false;
    if (m_probeCaptureRequested) {
        need = true;
        m_probeCaptureRequested = false;
    } else if (dataChanged || m_probes->stats().captures == 0) {
        need = true;
    } else if (m_probeSettings.autoCaptureFrames > 0 &&
               m_probeFramesSinceCapture >=
                   static_cast<uint32_t>(m_probeSettings.autoCaptureFrames)) {
        need = true;
    }
    if (std::getenv("MYVK_PROBE_DBG")) {
        VK_LOG_INFO("PROBE-DECIDE changed=%d frames=%u auto=%d captures=%u "
                    "need=%d hash=%llu",
                    dataChanged ? 1 : 0, m_probeFramesSinceCapture,
                    m_probeSettings.autoCaptureFrames,
                    m_probes->stats().captures, need ? 1 : 0,
                    static_cast<unsigned long long>(hash));
    }
    return need;
}

// 6 个面的相机基。Vulkan 立方体贴图的面序：0=+X 1=-X 2=+Y 3=-Y 4=+Z 5=-Z。
//
// ⚠ up 的符号：本引擎的 Camera::projMatrix 自带 Vulkan 的 Y 翻转
//   （proj[1][1] *= -1），所以立方体面的 lookAt 表在这里必须**把 up 取反**
//   —— 即用经典表里的 -up。这不是笔误：Y 翻转后再用经典 up，图像会上下
//   颠倒，盒投影算出来的方向全错（而且错得"看着像模像样"，很难发现）。
void Renderer::probeFaceBasis(uint32_t face, glm::vec3& forward,
                              glm::vec3& right, glm::vec3& up) {
    switch (face) {
        case 0: forward = { 1.0f, 0.0f, 0.0f}; right = {0.0f, 0.0f, -1.0f}; up = {0.0f, -1.0f, 0.0f}; break;
        case 1: forward = {-1.0f, 0.0f, 0.0f}; right = {0.0f, 0.0f,  1.0f}; up = {0.0f, -1.0f, 0.0f}; break;
        case 2: forward = { 0.0f, 1.0f, 0.0f}; right = {1.0f, 0.0f,  0.0f}; up = {0.0f,  0.0f, 1.0f}; break;
        case 3: forward = { 0.0f,-1.0f, 0.0f}; right = {1.0f, 0.0f,  0.0f}; up = {0.0f,  0.0f,-1.0f}; break;
        case 4: forward = { 0.0f, 0.0f, 1.0f}; right = {1.0f, 0.0f,  0.0f}; up = {0.0f, -1.0f, 0.0f}; break;
        default: forward = {0.0f, 0.0f,-1.0f}; right = {-1.0f, 0.0f, 0.0f}; up = {0.0f, -1.0f, 0.0f}; break;
    }
}

void Renderer::recordProbeCapture(scene::Scene& scene) {
    if (!m_probes || !m_probes->ready()) return;
    render::HdrTarget* target = m_probes->captureTarget();
    if (!target || target->extent().width == 0) return;
    if (m_probeScratch.empty()) return;

    const VkExtent2D ext = target->extent();
    const scene::Camera& main = scene.camera();
    const float nearZ = main.nearPlane();
    const float farZ = main.farPlane();

    // ---- 独立的一次性命令缓冲 ----
    // 为什么不在主命令缓冲里录：捕获要改**全局唯一**的 CPU 状态
    // （绘制列表 / 相机 UBO / 灯表缓存），而主帧的录制紧随其后。
    // 单独提交 + vkQueueWaitIdle 让"捕获"成为主帧之前**已完成**的独立
    // 工作单元 —— 于是主帧的现场完全不受影响，捕获本身也不与主帧共享
    // 任何在途资源（确定性优先，见文件头的取舍说明）。
    const uint32_t count = static_cast<uint32_t>(m_probeScratch.size());
    for (uint32_t p = 0; p < count; ++p) {
        // **一个探针一次独立提交**。不是"图省事"：6 个面的相机 UBO 必须
        // 在同一个提交里同时有效（UBO 记录期写、执行期读，共用一份就会
        // 让 6 个面全读到最后写的那个 —— 详见 kProbeFaceUboSlotBase 的
        // 注释）。一次提交一个探针 + 6 个固定槽，槽数就与 maxProbes 无关，
        // 也不必为每个探针各留 6 个槽。捕获本来就只在"请求 / 数据变了"时
        // 发生，多出的几次提交完全可以忽略。
        VkCommandBuffer cmd = m_commandPool->beginOneTime();
        m_probes->beginCapture(cmd, p);
        for (uint32_t face = 0; face < 6; ++face) {
            glm::vec3 fwd, right, up;
            probeFaceBasis(face, fwd, right, up);
            const glm::vec3 pos = m_probePositions[p];

            render::ProbeFaceView fv{};
            fv.view = glm::lookAt(pos, pos + fwd, up);
            fv.position = pos;
            fv.nearZ = nearZ;
            fv.farZ = farZ;

            // 每个面**独占**一个 UBO 槽：主链 UBO 留给主相机。
            uploadSceneState(scene, ext, /*resetSkinning=*/false, nullptr,
                             kProbeFaceUboSlotBase + static_cast<int>(face),
                             &fv);
            recordSceneInto(cmd, scene, *target, /*isPreview=*/true,
                            m_sceneGlobalSet);
            if (m_probeDbg) {
                VK_LOG_INFO("PROBE-FACE f=%u fwd=(%.2f,%.2f,%.2f) right=(%.2f,"
                            "%.2f,%.2f) up=(%.2f,%.2f,%.2f) opaque=%zu",
                            face, static_cast<double>(fwd.x),
                            static_cast<double>(fwd.y),
                            static_cast<double>(fwd.z),
                            static_cast<double>(right.x),
                            static_cast<double>(right.y),
                            static_cast<double>(right.z),
                            static_cast<double>(up.x),
                            static_cast<double>(up.y),
                            static_cast<double>(up.z),
                            m_opaqueDraws.size());
            }
            m_probes->copyFace(cmd, face);
        }
        m_probes->finishCapture(cmd, p);
        m_probes->noteCaptureCounted();
        m_commandPool->endAndSubmit(cmd);
    }

    m_device->waitIdle();

    m_probeFramesSinceCapture = 0;
    VK_LOG_INFO("PROBE-CAPTURE probes=%u size=%ux%u prefilter=%u mips=%u "
                "total=%u",
                count, ext.width, ext.height,
                m_probeSettings.prefilterSize, m_probeSettings.prefilterMips,
                m_probes->stats().captures);
}

//
// 每个子视口 = 一个挂在 m_targets 尾部的 RenderTarget。
// 之所以一定要放进 m_targets 而不是自己单独持有：离屏目标的**相机 UBO
// 槽**是按 m_targets 下标分配的（见 FrameResources::OffscreenUbo）——
// 同一命令缓冲里录多台相机，每台必须有自己的槽，否则后录的会把先录的
// 相机矩阵盖掉。下标唯一 = 槽唯一，这条约束由"统一持有"来保证。

// 任何增删 m_targets 之后都必须重排槽位（预览目标是懒建的，可能在子视口
// 之后才出现，那时"子视口恒在尾部"的假设就不成立了）。
static void reindexTargets(std::vector<std::unique_ptr<render::RenderTarget>>& v) {
    for (size_t i = 0; i < v.size(); ++i) {
        v[i]->setSlotIndex(static_cast<uint32_t>(i));
    }
}

void Renderer::setSubviewCount(size_t n) {
    if (n > 4) n = 4;
    if (n == m_subviews.size()) return;

    if (n < m_subviews.size()) {
        // 缩容：先释放 ImGui 纹理（ImGui 后端还活着时必须先摘），
        // 再从 m_targets 里把自己摘掉，最后重排槽位。
        //
        // ⚠ 必须先 device.waitIdle()。这一句是 2026-10-17 第四轮补的：
        //   setSubviewCount 是**在渲染中途**被调用的（视口工具条的下拉，
        //   或者切工作区），而上一次提交的命令缓冲可能还在跑、里面的
        //   descriptor set 正指着这些目标 —— 直接析构就会撞上
        //   `vkFreeDescriptorSets(): can't be called on a VkDescriptorSet
        //   that is currently in use`（真机验证层实测报出来的）。
        //   代价是这一次切换卡一下，切布局本来就是低频操作，可以接受。
        //   （扩容方向不需要：新建的资源没有历史引用。）
        m_device->waitIdle();
        for (size_t i = n; i < m_subviews.size(); ++i) {
            render::RenderTarget* t = m_subviews[i].target;
            if (!t) continue;
            t->releaseImGuiTextures();
            for (size_t k = 0; k < m_targets.size(); ++k) {
                if (m_targets[k].get() == t) {
                    m_targets.erase(m_targets.begin() +
                                    static_cast<std::ptrdiff_t>(k));
                    break;
                }
            }
        }
        m_subviews.resize(n);
        reindexTargets(m_targets);
        VK_LOG_INFO("SUBVIEW: count -> %zu (targets=%zu)", m_subviews.size(),
                    m_targets.size());
        return;
    }

    m_subviews.resize(n);
    for (size_t i = 0; i < n; ++i) {
        SubviewSlot& s = m_subviews[i];
        if (s.target) continue;
        createRenderTarget();
        s.target = m_targets.back().get();
        s.target->setImGui(m_imgui ? m_imgui.get() : nullptr);
        s.camera = std::make_unique<scene::Camera>();
        s.dirty = true;
    }
    reindexTargets(m_targets);
    VK_LOG_INFO("SUBVIEW: count -> %zu (targets=%zu)", m_subviews.size(),
                m_targets.size());
}

void Renderer::setSubviewSize(size_t i, uint32_t w, uint32_t h) {
    if (i >= m_subviews.size()) return;
    if (w > 0 && w < 16) w = 16;
    if (h > 0 && h < 16) h = 16;
    SubviewSlot& s = m_subviews[i];
    if (s.reqW == w && s.reqH == h) return;
    s.reqW = w;
    s.reqH = h;
    s.dirty = true;
}

bool Renderer::subviewReady(size_t i) const {
    if (i >= m_subviews.size()) return false;
    const SubviewSlot& s = m_subviews[i];
    return s.target != nullptr && s.target->ready() && s.target->offscreen();
}

uint64_t Renderer::subviewTextureId(size_t i) const {
    if (!subviewReady(i)) return 0;
    return m_subviews[i].target->textureId(m_currentFrame);
}

void Renderer::setSubviewCamera(size_t i, const scene::Camera& cam) {
    if (i >= m_subviews.size()) return;
    SubviewSlot& s = m_subviews[i];
    if (!s.camera) s.camera = std::make_unique<scene::Camera>();
    *s.camera = cam;
}

void Renderer::applySubviewTargets() {
    for (SubviewSlot& s : m_subviews) {
        if (!s.target) continue;
        if (s.reqW == 0 || s.reqH == 0) continue;
        if (!s.dirty && s.curW == s.reqW && s.curH == s.reqH) continue;

        // RenderTarget::apply 内部会 waitIdle —— 所以本函数必须在
        // 录制命令缓冲**之前**调用（drawFrame 开头，与 applyViewportSize 同处）。
        s.target->setImGui(m_imgui ? m_imgui.get() : nullptr);
        s.target->setSize(s.reqW, s.reqH);
        s.target->apply(m_swapchain->views(), m_swapchain->extent(), {});
        s.target->refreshTextures();
        s.curW = s.reqW;
        s.curH = s.reqH;
        s.dirty = false;
    }
}

// 0 号目标 = 主视口。取代过去分开的 createHdrTarget / createPostProcess。
void Renderer::createMainTarget() {
    // 初始尺寸：编辑态用视口尺寸（非零 → 离屏模式），否则 0
    // （直写交换链，游戏模式）—— 与引入 RenderTarget 之前完全一致。
    m_targets.push_back(std::make_unique<render::RenderTarget>(
        *m_device, m_swapchain->format(), MAX_FRAMES_IN_FLIGHT, m_sampleCount,
        nullptr));
    m_mainTarget = m_targets.back().get();
    m_mainTarget->setSize(m_viewportWidth, m_viewportHeight);
    m_mainTarget->apply(m_swapchain->views(), m_swapchain->extent(), {});

    // 主链的两个资源句柄（非拥有）指向 0 号目标内部
    m_hdrTarget = m_mainTarget->hdr();
    m_post = m_mainTarget->post();
    m_sampleCount = m_hdrTarget->samples();  // 设备可能不支持请求 → 降档

    // ============================================================
    // E01 · 后处理参数的绑定点
    //
    // PostSettings 住在 PostProcess 里（m_post），而它要等本函数把主目标
    // 建出来才有地址 —— 所以构造函数里那次 bindFeatureParams() 够不到它，
    // 必须在这里补一次绑定 + 一次 loadEnvOverrides()。
    //
    // loadEnvOverrides() **只处理尚未应用过的绑定**，所以构造期那批已经
    // 应用过的参数不会被重打一遍。这一点很关键：init() 里有些开关会被
    // 设备能力修正（m_bindlessEnabled 就会在不支持 bindless 的设备上被
    // 强制关掉），重打会把它覆盖回去。
    // ============================================================
    bindPostFeatureParams();
    // E03：后处理参数在上一阶段还不存在（m_post 刚建出来），所以这里
    // 补一次文件层应用。loadStartupLayers() 是幂等的，不重复读盘。
    render::applyToRegistry();
    render::loadEnvOverrides();

    // FXAA 默认关（保持既有画面基线；像素级回归依赖它关着）。
    // Render 面板的 checkbox 运行时可切（资源常驻，切换零重建）。
    // MYVK_FXAA 已登记为 post.fxaa（上一步已应用）。

    // 自动曝光（R1-2）：
    // MYVK_AUTOEXP / _AE_KEY / _AE_SPEED / _AE_MIN / _AE_MAX / _AE_BIAS
    // 已登记为 ae.*（上一步已应用）。这里剩的两个**不是特性参数**：
    {
        // MYVK_AE_SIM_LUM=<f>：把测量亮度钉死，让验证脚本跳过 GPU 回读
        // → 曝光曲线完全确定。它调的是 setter 而不是写字段，所以不进
        // 注册表（注册表只存"字段地址"）。
        float simLum = 0.0f;
        if (envFloat("MYVK_AE_SIM_LUM", simLum) && simLum > 0.0f) {
            m_post->setAutoExposureSimLum(simLum);
        }
        // MYVK_AUTOEXP_DBG=1：每帧一行 AUTOEXP 日志（回归脚本读曲线）。
        // 诊断闸门，不是用户旋钮。
        m_autoExposureDbg = envBool("MYVK_AUTOEXP_DBG", false);
    }

    // ---- 色彩分级 LUT（R1-3）----
    //   MYVK_CG=1              开（默认关 —— 关着时合成走基线路径）
    //   MYVK_CG_BLEND=<f>      LUT 混合权重（默认 1）
    //   MYVK_CG_LIFT=<r,g,b>   阴影抬升（默认 0,0,0；可负）
    //   MYVK_CG_GAMMA=<r,g,b>  中间调 gamma（默认 1,1,1）
    //   MYVK_CG_GAIN=<r,g,b>   高光增益（默认 1,1,1）
    //   MYVK_CG_CONTRAST=<f>   对比度（默认 1）
    //   MYVK_CG_SATURATION=<f> 饱和度（默认 1）
    //   MYVK_CG_DBG=1          每帧一行 LUT-INFO
    // MYVK_CG / _CG_BLEND / _CG_CONTRAST / _CG_SATURATION / _CG_LIFT /
    // _CG_GAMMA / _CG_GAIN 已登记为 cg.*（上一步已应用）。
    // 这里只剩诊断闸门 + 一次脏标记：
    m_colorGradingDbg = envBool("MYVK_CG_DBG", false);
    // 参数可能被 env 改了 → 强制重烘（构造时已 snapshot，这里再打一次脏）
    m_post->markLutDirty();

    // ---- 动态分辨率（DRS，R1-4）----
    //   MYVK_DRS=1             开（默认关 —— 关着时 renderScale 恒为 1.0，
    //                          逐像素回到基线）
    //   MYVK_DRS_AUTO=1/0      自动（按 GPU 帧耗时调）/ 手动
    //   MYVK_RENDER_SCALE=<f>  手动缩放比（默认 1.0，夹到 [min,max]）
    //   MYVK_DRS_TARGET_MS=<f> 自动模式的目标 GPU 帧时间（默认 16.6ms）
    //   MYVK_DRS_MIN/MAX=<f>   缩放夹紧（默认 0.5 / 1.0）
    //   MYVK_DRS_SHARP=<f>     升采样锐度（默认 0.6；0 = 纯双线性）
    //   MYVK_DRS_DBG=1         每帧一行 DRS 日志（回归脚本读曲线）
    // 全部已登记为 drs.*（上一步已应用）。renderScale 的 [0.25, 1.0] 夹紧
    // 写在 drs.scale 的 clampLo/clampHi 里（EnvMode::FloatNonNeg 先拒绝
    // 负数/NaN，再夹紧 —— 与原代码 envFloat + 两次 if 完全一致）。
    // 这里只剩诊断闸门：
    m_drsDbg = envBool("MYVK_DRS_DBG", false);
}

// 每帧：把后处理体积在相机位置处的覆盖值叠加到基础相机效果上。
void Renderer::updateCameraEffects(scene::Scene& scene) {
    m_effectiveCameraFx = m_cameraFx;

    // 后处理体积在相机位置处的覆盖值（没有体积时保持"全 kNoOverride"）
    scene::PostVolumeSet::Blended ov;
    if (!scene.postVolumes().empty()) {
        const glm::vec3 camPos = scene.camera(m_viewCameraIndex).position();
        ov = scene.postVolumes().evaluate(camPos);
        if (ov.dofFocus != scene::kNoOverride) m_effectiveCameraFx.dofFocus = ov.dofFocus;
        if (ov.dofAperture != scene::kNoOverride) m_effectiveCameraFx.dofAperture = ov.dofAperture;
        if (ov.dofMaxRadius != scene::kNoOverride) m_effectiveCameraFx.dofMaxRadius = ov.dofMaxRadius;
        if (ov.motionBlurStrength != scene::kNoOverride) m_effectiveCameraFx.motionBlurStrength = ov.motionBlurStrength;
        if (ov.chromaStrength != scene::kNoOverride) m_effectiveCameraFx.chromaStrength = ov.chromaStrength;
        if (ov.vignetteStrength != scene::kNoOverride) m_effectiveCameraFx.vignetteStrength = ov.vignetteStrength;
        if (ov.dof >= 0) m_effectiveCameraFx.dof = (ov.dof != 0);
        if (ov.motionBlur >= 0) m_effectiveCameraFx.motionBlur = (ov.motionBlur != 0);
        if (ov.chromatic >= 0) m_effectiveCameraFx.chromatic = (ov.chromatic != 0);
        if (ov.vignette >= 0) m_effectiveCameraFx.vignette = (ov.vignette != 0);
    }

    // 色差 / 暗角走合成（显示域）；关着时传 0 → post.frag 走原路径
    render::PostCameraFx rfx;
    rfx.chroma = m_effectiveCameraFx.chromatic ? m_effectiveCameraFx.chromaStrength : 0.0f;
    rfx.vignette = m_effectiveCameraFx.vignette ? m_effectiveCameraFx.vignetteStrength : 0.0f;
    rfx.vignettePower = m_effectiveCameraFx.vignettePower;
    if (m_post) m_post->setCameraFx(rfx);

    // ---- 自动曝光的 EV 偏置（R1-2）----
    // 面板改的是"基础值"（存在 PostSettings 里）；后处理体积可按相机
    // 位置覆盖它。这里的"回声检测"解决一个经典冲突：面板与渲染循环
    // 写的是同一个字段 —— 如果值 != 上一次写下去的值，就说明是面板
    // 改的，把它收成新的基础值；否则用基础值（或体积的覆盖值）回写。
    if (m_post) {
        render::PostSettings& ps = m_post->settings();
        if (ps.exposureBias != m_aeBiasApplied) m_aeBiasBase = ps.exposureBias;
        const float bias = (ov.autoExposureBias != scene::kNoOverride)
                               ? ov.autoExposureBias
                               : m_aeBiasBase;
        ps.exposureBias = bias;
        m_aeBiasApplied = bias;
    }

    // ---- 色彩分级 LUT 的混合权重覆盖（R1-3）----
    // 与上面的 EV 偏置同一套"回声检测"：面板改的是基础值，体积可覆盖。
    if (m_post) {
        render::PostSettings& ps = m_post->settings();
        if (ps.cgLutBlend != m_cgBlendApplied) m_cgBlendBase = ps.cgLutBlend;
        const float blend = (ov.cgLutBlend != scene::kNoOverride)
                                ? ov.cgLutBlend
                                : m_cgBlendBase;
        ps.cgLutBlend = blend;
        m_cgBlendApplied = blend;
    }
}

VkExtent2D Renderer::renderExtent() const {
    if (m_post) return m_post->sceneExtent();
    if (m_viewportWidth > 0 && m_viewportHeight > 0)
        return {m_viewportWidth, m_viewportHeight};
    return m_swapchain ? m_swapchain->extent() : VkExtent2D{1, 1};
}

VkExtent2D Renderer::uiOutputExtent() const {
    // ⚠ 用 outputExtent（不是 sceneExtent）：UI 不跟 DRS / 视口尺寸缩放。
    if (m_post) return m_post->outputExtent();
    if (m_swapchain) return m_swapchain->extent();
    return VkExtent2D{1, 1};
}

// ---------------------------------------------------------------- 屏幕空间效果（SSAO + FrameGraph 链）

void Renderer::createScreenSpace() {
    if (!m_ssao)
        m_ssao = std::make_unique<render::SSAOPass>(*m_device,
                                                    MAX_FRAMES_IN_FLIGHT);
    if (!m_frameGraph)
        m_frameGraph = std::make_unique<render::FrameGraph>(
            *m_device, m_hdrTarget->colorFormat(), MAX_FRAMES_IN_FLIGHT);
    // Hi-Z 遮挡剔除模块（R2-1）。构造只建管线/布局，金字塔与缓冲在
    // recreateScreenSpace 里按分辨率建。
    if (!m_hiz)
        m_hiz = std::make_unique<render::HiZOcclusion>(
            *m_device, *m_commandPool, MAX_FRAMES_IN_FLIGHT);
    // Multi-draw indirect 模块（R2-2）。构造只建管线/布局/描述符集；
    // 缓冲按物体数增长，Hi-Z 视图与 AABB 缓冲在 recreateScreenSpace 里喂。
    if (!m_mdi)
        m_mdi = std::make_unique<render::MdiDraw>(
            *m_device, *m_commandPool, MAX_FRAMES_IN_FLIGHT);
    // Froxel 体积雾（R3-2）。构造只建管线/采样器/缺省透明图；
    // 3D froxel 图在 recreateScreenSpace 里按屏幕分辨率建。
    if (!m_vfog)
        m_vfog = std::make_unique<render::VolumetricFog>(
            *m_device, *m_commandPool, m_globalSetLayout, MAX_FRAMES_IN_FLIGHT);
    // 延迟贴花（R4-4）。构造建 RPass / 管线 / 盒体网格 / 记录 SSBO；
    // 三张 DBuffer 在 recreateScreenSpace 里按渲染分辨率建。
    if (!m_decals)
        m_decals = std::make_unique<render::DecalBuffer>(
            *m_device, *m_commandPool, MAX_FRAMES_IN_FLIGHT);
    // 光源修饰纹理库（R3-3）：cookie + IES 的 sampler2DArray。与分辨率
    // 无关，一次性建好；内建图案程序化生成，永远有效。
    if (!m_lightTextures) {
        m_lightTextures = std::make_unique<render::LightTextureLibrary>(
            *m_device, *m_commandPool);
        m_lightTextures->create();        // MYVK_IES_FILE="name1:path1;name2:path2" → 逐个加载
        if (!m_iesFileSpec.empty()) {
            size_t p = 0;
            while (p < m_iesFileSpec.size()) {
                size_t semi = m_iesFileSpec.find(';', p);
                std::string item = m_iesFileSpec.substr(
                    p, semi == std::string::npos ? std::string::npos
                                                 : semi - p);
                const size_t colon = item.find(':');
                if (colon != std::string::npos) {
                    const std::string name = item.substr(0, colon);
                    const std::string path = item.substr(colon + 1);
                    if (!name.empty() && !path.empty())
                        m_lightTextures->loadIesFile(path, name);
                }
                if (semi == std::string::npos) break;
                p = semi + 1;
            }
        }
    }
    recreateScreenSpace();
}

void Renderer::recreateScreenSpace() {
    const VkExtent2D ext = renderExtent();
    const VkSampleCountFlagBits samples = m_hdrTarget->samples();
    const VkFormat depthFormat = m_hdrTarget->depthFormat();

    m_ssao->recreate(ext, samples, depthFormat);
    m_frameGraph->recreate(ext, samples, depthFormat);
    // Hi-Z 金字塔跟**场景渲染分辨率**走（DRS 会缩放它），采样数与深度一致。
    if (m_hiz) m_hiz->recreate(ext, samples);

    // 深度可采样视图每次 HdrTarget 重建后都会换 → 全部重喂
    std::vector<VkImageView> depthViews;
    depthViews.reserve(m_hdrTarget->framesInFlight());
    for (uint32_t i = 0; i < m_hdrTarget->framesInFlight(); ++i)
        depthViews.push_back(m_hdrTarget->depthSampledView(i));
    m_ssao->setDepthViews(depthViews);
    m_frameGraph->setDepthViews(depthViews);
    if (m_hiz) m_hiz->setDepthViews(depthViews);
    // Froxel 体积雾：3D 图按屏幕分辨率建，深度视图同样跟着喂。
    if (m_vfog) {
        m_vfog->recreate(ext, samples);
        m_vfog->setDepthViews(depthViews);
    }

    // R4-4：DBuffer 三张图跟渲染分辨率走，深度视图与缺省贴图一并喂。
    // 缺省贴图（白 / 平坦法线）是 DecalBuffer 内部"贴花没配图"时的兜底，
    // 传的是 Renderer 自己那两张 —— 全引擎只有一份缺省，口径一致。
    if (m_decals && m_defaultWhite && m_defaultFlatNormal) {
        m_decals->recreate(ext, samples, depthFormat);
        m_decals->setDepthViews(depthViews);
        m_decals->setDefaultTextures(m_defaultWhite->view(),
                                     m_defaultWhite->sampler(),
                                     m_defaultFlatNormal->view(),
                                     m_defaultFlatNormal->sampler());
    }

    // R6-1：粒子的 framebuffer 挂在 HDR 的 resolve 图上（每帧一张），
    // 深度视图喂给片元做遮挡 + 软化 —— 两者都随 HdrTarget 重建而换。
    // 片元 .spv 按 MSAA 选哪一份也在 recreate 里处理。
    recreateParticles();

    // 水面：同一种"借 HdrTarget 视图"的通道，必须在这里重喂（见函数注释）。
    recreateWater();

    // R2-2：MDI 的紧凑化着色器直接读 Hi-Z 金字塔与候选 AABB 缓冲 ——
    // 两者都属于 HiZOcclusion，重建后必须重新喂（顺序不能反）。
    if (m_mdi && m_hiz) {
        std::vector<VkImageView> hizViews;
        std::vector<VkBuffer> aabbBufs;
        const uint32_t n = m_hdrTarget->framesInFlight();
        hizViews.reserve(n);
        aabbBufs.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            hizViews.push_back(m_hiz->sampleView(i));
            aabbBufs.push_back(m_hiz->aabbBuffer(i));
        }
        m_mdi->setInputs(hizViews, aabbBufs);
    }
}

std::vector<VkImageView> Renderer::postInputViews() const {
    std::vector<VkImageView> views;
    views.reserve(m_hdrTarget->framesInFlight());

    // 链上有 pass 激活 → PostProcess 采样链的输出工作图；
    // 全关 → 直接采前向 resolve 的 HDR 图（与引入链之前一致）。
    // DoF / 运动模糊也在同一条链上，所以"激活"的判据要带上相机效果。
    if (m_frameGraph &&
        render::FrameGraph::chainActive(m_screenSpace, m_effectiveCameraFx)) {
        for (uint32_t i = 0; i < m_hdrTarget->framesInFlight(); ++i)
            views.push_back(m_frameGraph->outputView(
                i, m_screenSpace, m_effectiveCameraFx));
        return views;
    }
    for (uint32_t i = 0; i < m_hdrTarget->framesInFlight(); ++i)
        views.push_back(m_hdrTarget->colorView(i));
    return views;
}

// 链的激活状态翻转后重接 PostProcess 输入。尺寸没变 → 只重建 Post
// （RenderTarget::recreatePost 内部含 waitIdle + 纹理重注册）。
void Renderer::rewirePostInput() {
    if (!m_mainTarget) return;
    m_mainTarget->recreatePost(m_swapchain->views(), m_swapchain->extent(),
                               postInputViews());
    m_post = m_mainTarget->post();
}

// 0 号目标重建（尺寸 / MSAA / 交换链变了）之后的统一收尾：
// 接好 PostProcess 的输入并同步接线缓存。见头文件里的顺序说明。
void Renderer::rewireMainTargetChainInput() {
    if (!m_mainTarget) return;
    const bool on =
        m_frameGraph &&
        render::FrameGraph::chainActive(m_screenSpace, m_effectiveCameraFx);
    m_chainWired = on;
    if (!on) return;  // apply() 已经把 HDR resolve 视图接上了
    m_mainTarget->recreatePost(m_swapchain->views(), m_swapchain->extent(),
                               postInputViews());
    m_post = m_mainTarget->post();
}

void Renderer::createClusteredLighting() {
    m_lighting = std::make_unique<render::ClusteredLighting>(
        *m_device, *m_commandPool, m_globalSetLayout, MAX_FRAMES_IN_FLIGHT);

    // 自动化测试钩子：允许从环境变量覆盖分簇参数。
    // maxLightsPerCluster 尤其重要 —— "关剔除"的自检要求 cap ≥ 灯数，
    // 否则灯表会被截断，对照实验就失去意义。
    render::ClusterConfig& cfg = m_lighting->editableConfig();
    if (const char* s = std::getenv("MYVK_TILE_SIZE")) {
        const int v = std::atoi(s);
        if (v >= 4) cfg.tileSize = static_cast<uint32_t>(v);
    }
    if (const char* s = std::getenv("MYVK_CLUSTER_SLICES")) {
        const int v = std::atoi(s);
        if (v >= 1) cfg.depthSlices = static_cast<uint32_t>(v);
    }
    if (const char* s = std::getenv("MYVK_MAX_LIGHTS_PER_CLUSTER")) {
        const int v = std::atoi(s);
        if (v >= 1) cfg.maxLightsPerCluster = static_cast<uint32_t>(v);
    }

    const VkExtent2D ext = renderExtent();
    m_lighting->recreate(ext.width, ext.height);
}

// ---------------------------------------------------------------- 角色详情窗口预览离屏链

void Renderer::setPreviewSize(uint32_t width, uint32_t height) {
    if (width > 0 && width < 16) width = 16;
    if (height > 0 && height < 16) height = 16;
    if (width == m_previewWidth && height == m_previewHeight) return;
    m_previewWidth = width;
    m_previewHeight = height;
    m_previewDirty = true;
}

uint64_t Renderer::previewTextureId() const {
    if (!m_previewTarget) return 0;
    return m_previewTarget->textureId(m_currentFrame);
}

// 懒创建 1 号目标（第一次打开角色窗口时才建，省去常驻开销）。
render::RenderTarget* Renderer::ensurePreviewTarget() {
    if (!m_previewTarget) {
        createRenderTarget();
        m_previewTarget = m_targets.back().get();
        m_previewTarget->setImGui(m_imgui ? m_imgui.get() : nullptr);
    }
    return m_previewTarget;
}

void Renderer::applyPreviewSize() {
    m_previewDirty = false;
    if (!m_device) return;

    // 预览关闭（0×0）：什么都不做 —— 保留目标与它的资源，下次打开零重建。
    // ⚠ 不能走 "setSize(0,0) + apply"：RenderTarget 里"非离屏"的语义是
    //   "HDR 跟交换链尺寸"（游戏模式直写交换链用的），对预览来说那就是
    //   白白多出一张 1600×900 的 HDR。关闭时冻住原尺寸才是想要的。
    if (m_previewWidth == 0 || m_previewHeight == 0) return;

    render::RenderTarget* t = ensurePreviewTarget();
    t->setSize(m_previewWidth, m_previewHeight);
    t->apply(m_swapchain->views(), m_swapchain->extent(), {});
    t->refreshTextures();

    VK_LOG_INFO("Preview render size -> %ux%u (%s)", t->width(), t->height(),
                t->active() ? "offscreen" : "swapchain");
}

// ---------------------------------------------------------------- 预览渲染

// 把指定场景的相机 / 灯 / 蒙皮数据上传到本帧全局缓冲。
// drawFrame 与 recordOffscreenTarget 共用 —— 只是各自针对不同场景各调一次。
namespace {

// Halton 低差异序列（基 2 / 3）—— TAA 的 8 相位抖动图样。
// 低差异序列比随机数更快铺满像素内的子区域，收敛所需的帧数更少
// （这也是 UE / 各家 TAA 都用 Halton(2,3) 的原因）。
float haltonSeq(uint32_t i, uint32_t base) {
    float f = 1.0f;
    float r = 0.0f;
    while (i > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(i % base);
        i /= base;
    }
    return r;
}

// 相位 → NDC 抖动偏移。像素偏移 ∈ [-0.5, 0.5)，NDC 偏移 = 像素 × 2/尺寸。
glm::vec2 taaJitterNdc(uint32_t phase, VkExtent2D extent) {
    const uint32_t idx = (phase % 8u) + 1u;   // Halton 从 1 起算
    const float px = haltonSeq(idx, 2u) - 0.5f;
    const float py = haltonSeq(idx, 3u) - 0.5f;
    const float w =
        extent.width ? static_cast<float>(extent.width) : 1.0f;
    const float h =
        extent.height ? static_cast<float>(extent.height) : 1.0f;
    return glm::vec2(px * 2.0f / w, py * 2.0f / h);
}

} // namespace

// ---------------------------------------------------------------- 草（#472）
// 从场景里收集**启用**的 HairFurComponent，交给 GrassGpuPass 生成实例。
// 懒初始化放在这里而不是 createPipelines()：只有真有草时才需要那些 GPU
// 资源，而且此时 HdrTarget / 前向管线布局都已经就绪。
void Renderer::collectGrassFields(scene::Scene& scene,
                                  const glm::vec3& camPos) {
    if (!m_hdrTarget || !m_grass) {
        if (!m_grass) m_grass = std::make_unique<GrassGpuPass>();
        if (!m_hdrTarget) return;
    }
    if (!m_grass->ready()) {
        GrassGpuPass::InitInfo gi;
        gi.device = m_device.get();
        gi.sharedLayout = m_forwardPipelines.layout();
        gi.renderPass = m_hdrTarget->renderPass();
        gi.samples = m_hdrTarget->samples();
        gi.framesInFlight = m_hdrTarget->framesInFlight();
        // 阴影那条管线要自己的 set 布局 + ShadowPass 的 depth-only render
        // pass（见 GrassGpuPass.h 的 InitInfo 注释）。ShadowPass 还没建
        // （或被关掉）时留空 —— 阴影管线不建，recordShadow 直接返回。
        gi.frameSetLayout = m_globalSetLayout;
        gi.shadowRenderPass =
            m_shadowPass ? m_shadowPass->renderPass() : VK_NULL_HANDLE;
        if (!m_grass->init(gi)) return;
    }
    // 开关与冻结时钟每帧都同步一次（参数可以在运行时被改）。
    m_grass->setCastShadow(m_grassCastShadow);
    m_grass->setFrozenTime(m_grassTimeOverride);

    std::vector<GrassFieldSpec> specs;
    scene.world().each<ecs::HairFurComponent>(
        [&](ecs::Entity e, ecs::HairFurComponent& hf) {
            if (!hf.settings.enabled) return;
            // 实体级眼睛图标也要认：Hierarchy 里关掉，草不能还在。
            const auto* vis = scene.world().get<ecs::VisibilityComponent>(e);
            if (vis && !vis->visible) return;
            GrassFieldSpec f;
            f.settings = hf.settings;
            f.model = scene.worldMatrix(e);
            f.entityId = e.id;
            if (const auto* mc = scene.world().get<ecs::MeshComponent>(e))
                f.surface = mc->mesh;
            specs.push_back(f);
        });
    m_grass->sync(specs, camPos);
}

void Renderer::uploadSceneState(scene::Scene& scene, VkExtent2D extent,
                                bool resetSkinning,
                                const scene::Camera* camOverride,
                                int offscreenSlot,
                                const ProbeFaceView* faceView) {
    auto& frame = m_frames[m_currentFrame];

    // 本场景（相机 + 投影）—— 主视口可以是 scene.camera(i)（多相机），
    // 离屏目标可以带自己的相机，反射探针（R5-1）带的是自己的面相机。
    const scene::Camera& cam = camOverride ? *camOverride : scene.camera();

    // ---- 选择本场景的 set 0 与 UBO 目标内存 ----
    // 主视口写主链 UBO；离屏目标写它自己的槽 —— 见
    // FrameResources::OffscreenUbo 的注释（一份 UBO 放不下两台相机）。
    void* uboDst = frame.uboMapped;
    if (offscreenSlot >= 0) {
        FrameResources::OffscreenUbo& slot =
            ensureOffscreenUbo(static_cast<uint32_t>(offscreenSlot));
        uboDst = slot.mapped;
        m_sceneGlobalSet = slot.set;
    } else {
        m_sceneGlobalSet = frame.globalUBOSet;
    }

    // ---- FrameUBO 的前半段（相机 / 光）----
    FrameUBO ubo{};
    // 面相机（R5-1 探针捕获）：view 与 position 由调用方直接给，
    // 投影是固定的 90°（立方体每个面都是正方锥角）。
    // 其余字段（光照 / 阴影 / 雾 / 调试）仍走下面共同的一段 —— 捕获
    // 用的是"真正的场景渲染"，不是另起一套简化光照。
    const bool isFaceView = (faceView != nullptr);
    glm::vec3 camPosW;
    if (isFaceView) {
        ubo.view = faceView->view;
        camPosW = faceView->position;
        // 90° 竖直 FOV、1:1 宽高比 → 每个面都是 90°×90° 的正方锥。
        // Y 翻转与 Camera::projMatrix 一致（见 ProbeFaceView 的注释）。
        glm::mat4 proj = glm::perspective(glm::radians(90.0f), 1.0f,
                                          faceView->nearZ, faceView->farZ);
        proj[1][1] *= -1.0f;
        ubo.proj = proj;
    } else {
        ubo.view = cam.viewMatrix();
        camPosW = cam.position();
        ubo.proj = cam.projMatrix(static_cast<float>(extent.width) /
                                  static_cast<float>(extent.height));
    }
    glm::vec3 ld = glm::normalize(scene.light().direction);
    // 太阳的 👁（VisibilityComponent::visible=false）由**渲染器**兜：
    // 它不是可渲染物（没有 MeshComponent），forEachRenderable 拦不到。
    // 把强度归零就够了 —— 直射项是 `sunColor * NdotL * shadow`，强度 0
    // 时连阴影也看不见（没有光可遮）。ambientScale 不动：那是环境项，
    // 不属于"这盏灯发不发亮"。
    // ⚠ 默认（可见）时与改动前逐字节相同 —— 这是"关闭 = 基线不变"的落点。
    const float sunIntensity =
        scene.sunVisible() ? scene.light().intensity : 0.0f;
    ubo.lightDir = glm::vec4(ld, sunIntensity);
    ubo.lightColor = glm::vec4(scene.light().color, 1.0f);
    ubo.camPos = glm::vec4(camPosW, 1.0f);

    // ---- 角色光通道（A5，2026-10-26）----
    // 方向：
    //   · 跟随相机（默认）= 相机空间里"右上偏前"绕出来的世界方向。
    //     为什么不是固定世界方向：二次元角色永远在特写里看，主光位置
    //     必须相对**观众**成立 —— 角色转身 30° 脸就一半黑是写实逻辑，
    //     不是二次元逻辑。相机空间里取 (0.42, 0.38, -0.82)（Vulkan 视图
    //     空间朝 -Z）就是把灯摆在"观众右上前方 45°"。
    //   · 不跟随 = 用场景太阳方向的反向（`-ld`，ld 是传播方向）。
    // ⚠ 强度为 0 或特性关闭时 w 写 0 → pbr.frag 整段短路。这是"关 =
    //   基线"的实现依据：不看材质有没有勾，先看这里是不是 0。
    {
        glm::vec3 dirToLight;
        if (m_charLightFollowCamera) {
            // view 只含旋转 + 平移，3×3 逆 = 转置（比 glm::inverse 便宜且
            // 不会有"带缩放时求逆"的数值噪声；相机矩阵没有缩放）。
            const glm::mat3 camToWorld = glm::transpose(glm::mat3(ubo.view));
            dirToLight =
                glm::normalize(camToWorld * glm::vec3(0.42f, 0.38f, -0.82f));
        } else {
            dirToLight = -ld;
        }
        const bool on = m_charLightEnabled && m_charLightIntensity > 0.0f;
        ubo.charLightDir = glm::vec4(dirToLight, on ? 1.0f : 0.0f);
        ubo.charLightColor = glm::vec4(
            glm::vec3(m_charLightColor[0], m_charLightColor[1],
                      m_charLightColor[2]) *
                m_charLightIntensity,
            m_charLightAmbient);
    }

    // ---- GI-P0 间接光探针体 ----
    // 关着 / 还没烘 → giParams.x = 0，pbr.frag 整段跳过（基线逐像素不变）。
    {
        const bool giOn = m_giEnabled && m_gi && m_gi->valid();
        ubo.giParams = glm::vec4(giOn ? 1.0f : 0.0f,
                                 m_giSettings.intensity, m_giNormalBias,
                                 m_giSpecOcc);
        if (giOn) {
            const render::GiStats& gs = m_gi->stats();
            const glm::vec3 cell =
                gs.gridSize / glm::vec3(glm::max(gs.dims - 1u, glm::uvec3(1u)));
            // 折好半纹素偏移（见 RenderTypes.h 的说明）：着色器直接
            // uvw = (p - min) * inv 就能让探针 i 落在第 i 个纹素中心。
            ubo.giGridMin = glm::vec4(gs.gridMin - 0.5f * cell, 0.0f);
            ubo.giGridInv = glm::vec4(
                1.0f / (cell * glm::vec3(gs.dims)), 0.0f);
        } else {
            ubo.giGridMin = glm::vec4(0.0f);
            ubo.giGridInv = glm::vec4(0.0f);
        }
    }

    // ---- 天空大气散射（背景 pass 从这里读，见 RenderTypes.h 的 skyAtmo）----
    // 面板 / env 的三个倍率在这里合成；散射混合度为 0 时 sky.frag 整段
    // 跳过，老场景逐像素不变。
    ubo.skyAtmo = glm::vec4(m_skyAtmosphere, m_skyMie, m_skyRayleigh,
                            m_skyAtmoIntensity);

    // 近远平面**必须从相机读**，不能写死常量：级联分割点、切片角点的
    // NDC 换算、以及分簇的对数切片都假设"这里的 near/far"与
    // `camera().projMatrix()` 用的是同一组值。默认都是 0.1 / 200，
    // 但场景可以改，写死就会悄悄错位。
    const float kNear = isFaceView ? faceView->nearZ : cam.nearPlane();
    const float kFar = isFaceView ? faceView->farZ : cam.farPlane();

    // ---- 级联阴影：由**相机视锥切片**算 N 级光源空间矩阵 ----
    // 注意这里不再需要"场景投影体包围球"了 —— 那是单张图时代的做法
    // （一张图盖住整个场景）。CSM 每级只覆盖一个视锥切片，包围球由切片
    // 自己定，与场景里有什么无关。顺带解决了老做法的两个老毛病：
    // 场景里一加个远处的大物体，近处那级的精度就跟着掉；以及"没有投影体"
    // 时要靠 camera.target() 兜底。
    m_shadowPass->setCascadeCount(m_shadowCascades);
    m_shadowPass->setTexelSnapping(m_shadowTexelSnap);
    // 面相机（R5-1 探针捕获）**不重算级联**：捕获不录阴影 pass（见
    // recordSceneInto(isPreview=true)），它采样的是**上一次主场景**渲染
    // 出来的那张阴影图。若这里按面相机重算矩阵，矩阵与图的内容就对不上
    // → 捕获里会出现"阴影贴错位置"。保持上一帧主相机的矩阵才是自洽的。
    if (!isFaceView) {
        m_shadowPass->updateCascades(ubo.view, ubo.proj, kNear, kFar, ld,
                                     m_shadowDistance, m_shadowLambda);
    }

    const uint32_t cascades = m_shadowPass->cascadeCount();
    for (uint32_t c = 0; c < render::kShadowCascadeMax; ++c) {
        ubo.lightSpace[c] = m_shadowPass->lightSpace(c);
    }
    // 关闭时 w=0：着色器直接短路返回"完全受光"，连级联都不用选。
    ubo.shadowParams = glm::vec4(
        static_cast<float>(cascades),
        m_shadowPass->maxDistance(),   // 已经夹到相机远平面以内
        m_shadowFadeStart,
        m_shadowsEnabled ? 1.0f : 0.0f);
    ubo.cascadeSplits = glm::vec4(
        m_shadowPass->split(0), m_shadowPass->split(1),
        m_shadowPass->split(2), m_shadowPass->split(3));
    ubo.shadowBias = m_shadowBias;
    // 阴影硬化三件套：x=级联混合带宽 y=接触硬化强度（0 = 各自关闭）
    ubo.shadowFilter = glm::vec4(m_shadowBlend, m_shadowHarden, 0.0f, 0.0f);

    // 诊断：把每级的分割点与级联数打出来。级联分割是这个功能里最容易
    // "看着没问题其实糊了"的部分（半径算大了 → 精度全浪费）。
    // 和 LOD-STATS 一样 30 帧一条，否则每帧一条会把日志刷爆。
    static const bool shadowDbg = std::getenv("MYVK_SHADOW_DBG") != nullptr;
    static uint32_t shadowDbgTick = 0;
    if (resetSkinning && shadowDbg && (shadowDbgTick++ % 30) == 1) {
        VK_LOG_INFO("SHADOW-DBG cascades=%u dist=%.1f lambda=%.2f "
                    "splits=%.2f/%.2f/%.2f/%.2f bias=(%.4f,%.4f,%.1f,%.2f) "
                    "enabled=%d blend=%.3f harden=%.3f snap=%d",
                    cascades, static_cast<double>(m_shadowPass->maxDistance()),
                    static_cast<double>(m_shadowLambda),
                    static_cast<double>(m_shadowPass->split(0)),
                    static_cast<double>(m_shadowPass->split(1)),
                    static_cast<double>(m_shadowPass->split(2)),
                    static_cast<double>(m_shadowPass->split(3)),
                    static_cast<double>(m_shadowBias.x),
                    static_cast<double>(m_shadowBias.y),
                    static_cast<double>(m_shadowBias.z),
                    static_cast<double>(m_shadowBias.w),
                    m_shadowsEnabled ? 1 : 0,
                    static_cast<double>(m_shadowBlend),
                    static_cast<double>(m_shadowHarden),
                    m_shadowTexelSnap ? 1 : 0);
    }

    // R3-1 诊断：把第 0 级的**光空间视图矩阵平移列**（×1e6，取整）打出来。
    // 目的：texel snapping 的保证是"相机在纹素内移动 → 该级光空间矩阵
    // 逐位不变"。这是**画面之外**的可观测量，能在 2048² 分辨率下（纹素
    // 远小于一个像素，截图差分测不出）仍然直接判定量化是否生效。
    // 配合 verify_shadow_hardening.py 第 2 组：snap 开 → 矩阵平移列分段
    // 常数（连续几步同值 + 一次整格跳）；snap 关 → 每步都均匀漂移。
    static const bool shadowMatrixDbg =
        std::getenv("MYVK_SHADOW_MATRIX_DBG") != nullptr;
    if (resetSkinning && shadowMatrixDbg) {        // 只打第 0 级（近处、纹素最小、最能体现量化）。
        // 精度取 1e6：纹素 ≈ 7.5e-3 m，×1e6 后步长 7500，既能看出"整格
        // 跳"，又能看出"格内不动"。×1000 会把格内漂移整体量化掉。
        const glm::mat4& ls = m_shadowPass->lightSpace(0);
        const long long tx = llround(static_cast<double>(ls[3][0]) * 1e6);
        const long long ty = llround(static_cast<double>(ls[3][1]) * 1e6);
        const long long tz = llround(static_cast<double>(ls[3][2]) * 1e6);
        VK_LOG_INFO("SHADOW-MATRIX c0 t=(%lld,%lld,%lld)", tx, ty, tz);
    }

    // R3-2 诊断：Froxel 体积雾的参数与网格。30 帧一条（与 SHADOW-DBG 同频）。
    // 关掉时也打一行（enabled=0），便于验证脚本确认"关 = 不录 pass"。
    static const bool vfogDbg = std::getenv("MYVK_VFOG_DBG") != nullptr;
    static uint32_t vfogDbgTick = 0;
    if (resetSkinning && vfogDbg && (vfogDbgTick++ % 30) == 1) {
        glm::uvec3 g = m_vfog ? m_vfog->gridSize() : glm::uvec3(0u);
        VK_LOG_INFO("VFOG-DBG enabled=%d grid=%ux%ux%u density=%.4f albedo=%.2f "
                    "falloff=%.4f blob=%.2f g=%.2f ready=%d",
                    m_screenSpace.vfog ? 1 : 0, g.x, g.y, g.z,
                    static_cast<double>(m_screenSpace.vfogDensity),
                    static_cast<double>(m_screenSpace.vfogAlbedo),
                    static_cast<double>(m_screenSpace.vfogHeightFalloff),
                    static_cast<double>(m_screenSpace.vfogBlobStrength),
                    static_cast<double>(m_screenSpace.vfogPhaseG),
                    (m_vfog && m_vfog->ready()) ? 1 : 0);
    }

    // ---- 局部光源 ----
    // 同时收集逐灯修饰描述（R3-3）：下标与 m_lightScratch 严格对齐。
    scene.collectLights(m_lightScratch, &m_lightModScratch);
    // 层分配必须夹在"收集"与"上传"之间：分配结果（层号）写回
    // m_lightScratch 的 cosOuterType.z，随灯表一起送到片元侧。
    //
    // **只有主场景才做分配**。预览场景（resetSkinning=false）不渲染局部
    // 阴影图，若它也去改写 binding11 的矩阵与灯表层号，就会把主场景刚
    // 录好的那套覆盖掉——GPU 在提交后才读这块 buffer，覆盖即错。
    // 不分配时灯表里全是 z=-1，片元查不到层号自然不采样，正是想要的。
    if (resetSkinning) {
        prepareLocalShadows(scene, glm::vec3(ubo.camPos));
    }
    m_lighting->uploadLights(m_currentFrame, m_lightScratch);

    // R3-3：把修饰描述里的"名字"解析成纹理层号，展平成 GPU 记录后上传。
    // （名字 → 层号必须走 LightTextureLibrary，所以解析放在这里而不是 scene 层。）
    resolveLightExt();
    m_lighting->uploadLightExt(m_currentFrame, m_lightExtScratch);

    // LIGHTX-DBG：光源修饰自检
    static const bool lightxDbg = std::getenv("MYVK_LIGHTX_DBG") != nullptr;
    static uint32_t lightxTick = 0;
    if (resetSkinning && lightxDbg && (lightxTick++ % 30) == 1) {
        uint32_t nIes = 0, nCookie = 0, nArea = 0;
        for (const auto& e : m_lightExtScratch) {
            if (e.tex.y > 0.5f) ++nIes;
            if (e.tex.w > 0.5f) ++nCookie;
            if (e.area.z > 0.5f) ++nArea;
        }
        VK_LOG_INFO("LIGHTX-DBG lights=%u ies=%u cookie=%u area=%u "
                    "nodes=%u iesOn=%d cookieOn=%d areaOn=%d",
                    static_cast<unsigned>(m_lightExtScratch.size()), nIes, nCookie,
                    nArea, m_lightTextures ? m_lightTextures->layerCount() : 0u,
                    m_iesEnabled ? 1 : 0, m_cookieEnabled ? 1 : 0,
                    m_areaLightEnabled ? 1 : 0);
    }

    const float clusterNear = 2.0f * kNear * kFar / (kNear + kFar);
    ubo.cameraParams =
        glm::vec4(kNear, kFar, clusterNear,
                  static_cast<float>(m_lighting->depthSlices()));
    ubo.clusterDims = glm::vec4(
        static_cast<float>(m_lighting->gridX()),
        static_cast<float>(m_lighting->gridY()),
        static_cast<float>(m_lighting->depthSlices()),
        static_cast<float>(m_lighting->config().tileSize));
    ubo.screenSize =
        glm::vec4(static_cast<float>(extent.width),
                  static_cast<float>(extent.height),
                  1.0f / static_cast<float>(extent.width),
                  1.0f / static_cast<float>(extent.height));
    ubo.lightParams =
        glm::vec4(static_cast<float>(m_lightScratch.size()),
                  scene.light().ambientScale,
                  m_clusterCullingEnabled ? 1.0f : 0.0f,
                  static_cast<float>(m_lighting->config().maxLightsPerCluster));
    // 面相机（R5-1 探针捕获）**关掉局部光源**：簇表是按主相机视锥建的，
    // 探针的 6 个面朝向各不相同，拿主相机的簇去查会取到不相干的灯
    // （画面里表现为"漏灯 / 错灯"，且随主相机朝向而变 —— 不可复现）。
    // 把每簇灯数上限设为 0，片元侧的循环直接空转 = 捕获里只有
    // 方向光 + IBL + 自发光 + 天空。这与 ReflectionProbe.h 文件头写的
    // 取舍一致；升级路径是给捕获单独一套簇缓冲。
    if (isFaceView) ubo.lightParams.w = 0.0f;
    ubo.invViewProj = glm::inverse(ubo.proj * ubo.view);
    // IBL 开关与预过滤 mip 上限。环境烘不出来时强制走旧路径 ——
    // 否则着色器会去采一张还没写过的图（全黑），金属会突然变死色。
    const bool envOk = m_environment && m_environment->valid();
    ubo.envParams = glm::vec4(
        (m_iblEnabled && envOk) ? 1.0f : 0.0f,
        envOk ? m_environment->prefilterMaxLod() : 0.0f, 0.0f, 0.0f);
    // 局部光源阴影参数。w = 总开关 —— 关掉后片元完全不采样那张图，
    // 于是"关阴影"与"开着但没灯"两条路径的像素必须一致。
    ubo.localShadowParams =
        glm::vec4(m_localShadowBias.x, m_localShadowBias.y, m_localShadowBias.z,
                  m_localShadowsEnabled ? 1.0f : 0.0f);

    // ---- 屏幕空间效果的公共输入（主场景专用）----
    // SSAO / FrameGraph 推常量的源头 + 雾参数。预览场景不做屏幕空间
    // 效果：m_* 缓存量不被预览相机覆盖，fogParams.z=0 让着色器短路。
    if (resetSkinning) {
        m_viewProj = ubo.proj * ubo.view;   // ⚠ 此刻 proj 还没加 TAA 抖动
        m_invProj = glm::inverse(ubo.proj);
        // 透视系数直接抄 proj：P00 / P11（含 Y 翻转）/ P22 / P23。
        // RH 透视 clip.w = -viewZ → 视图点 v 的屏幕 uv =
        // (P00·vx, P11·vy)/(-vz) · 0.5 + 0.5，与深度重建严格互逆。
        // 抖动只改 proj[2][0]/[2][1]，不影响这四个分量。
        m_projCoefs = glm::vec4(ubo.proj[0][0], ubo.proj[1][1],
                                ubo.proj[2][2], ubo.proj[3][2]);
        m_camNear = kNear;
        m_camFar = kFar;

        // ---- 重投影矩阵（运动模糊 + TAA）----
        // clipFromView = prevViewProj × inverse(view)：一个矩阵把"视图空间
        // 点 → 上一帧屏幕坐标"整条链压完，片元只做一次乘法。
        // 首帧没有"上一帧"，先把上一帧取成当前帧（速度恒 0 → 不模糊）。
        m_curViewProj = m_viewProj;
        if (!m_hasPrevFrame) m_prevViewProj = m_curViewProj;
        m_clipFromView = m_prevViewProj * glm::inverse(ubo.view);

        // 自动化验证钩子（MYVK_MB_SIM_YAW=<度>）：
        // 相机静止时重投影速度**物理上就是 0**（正确行为，但没法端到端
        // 验证运动模糊）。这个钩子把"上一帧相机"钉成"当前相机绕**自身
        // 位置**偏航转过该角度"的机位 —— 走的仍是真实的"深度重建 →
        // 重投影 → 方向采样"链路，只是速度来源确定、可复现。
        //
        // prevView = view · T(camPos) · Rz · T(-camPos)
        //   （世界点先移到相机局部、绕 Z 转、再移回去，然后进当前 view）
        // 于是 clipFromView = viewProj · T(camPos) · Rz · T(-camPos) · inv(view)。
        // 与 MYVK_FG_SUN_UV 同一惯例：正常使用不设即无影响。
        if (m_mbSimYaw != 0.0f) {
            const glm::vec3 cp(cam.position());
            const glm::mat4 rot =
                glm::rotate(glm::mat4(1.0f),
                            glm::radians(m_mbSimYaw),
                            glm::vec3(0.0f, 0.0f, 1.0f));
            const glm::mat4 recentre =
                glm::translate(glm::mat4(1.0f), cp) * rot *
                glm::translate(glm::mat4(1.0f), -cp);
            m_clipFromView =
                m_viewProj * recentre * glm::inverse(ubo.view);
        }
    }
    // 雾参数进 FrameUBO（pbr.frag 尾部的高度雾块）。x=密度 y=高度衰减
    // z=开关 —— 关着时 z=0，着色器整块短路，基线逐位不变。
    if (resetSkinning && m_screenSpace.fog) {
        ubo.fogParams = glm::vec4(m_screenSpace.fogDensity,
                                  m_screenSpace.fogHeightFalloff, 1.0f, 0.0f);
    } else {
        ubo.fogParams = glm::vec4(0.0f);
    }
    // Froxel 体积雾（R3-2）：网格尺寸 + 开关。关着时 w=0，pbr.frag 整块
    // 短路，且 binding 16 绑的是 1×1×1 透明图 —— 两重保险回到基线。
    if (resetSkinning && m_screenSpace.vfog && m_vfog && m_vfog->ready()) {
        const glm::uvec3 g = m_vfog->gridSize();
        ubo.vfogParams = glm::vec4(static_cast<float>(g.x),
                                   static_cast<float>(g.y),
                                   static_cast<float>(g.z), 1.0f);
    } else {
        ubo.vfogParams = glm::vec4(0.0f);
    }
    // 调试视图模式（R0-2）：前向片元的输出覆盖开关。所有场景（主视口
    // 与离屏目标）共用同一个全局值。
    ubo.viewModeParams = glm::vec4(static_cast<float>(
                                      static_cast<uint32_t>(m_viewMode)),
                                  0.0f, 0.0f, 0.0f);
    // 预积分皮肤散射（R4-2）：曲率缩放。只有 VENN_SHADING_SKIN 编译单元
    // 读它 —— Default 材质根本不引用这段数据，所以这个值的任何变化都
    // 不可能影响 Default 的像素（"Default 逐像素不变"由构造保证）。
    ubo.sssParams = glm::vec4(m_sssCurvatureScale, 0.0f, 0.0f, 0.0f);

    // 视差遮挡贴图（R4-3）：
    //   x/y = 距离淡出区间（米），z = 层数上限，w = 全局倍率兼开关。
    // 只被 VENN_PARALLAX 编译单元读；w = 0 时整段 ray-march 短路 →
    // 与没开 POM 逐像素相同（"关闭 = 基线"的可断言形式）。
    // 层数按**本帧相机远平面**兜底收窄：太远的层数纯属浪费采样。
    ubo.pomParams = glm::vec4(m_pomFadeStart, m_pomFadeEnd, m_pomMaxLayers,
                              m_pomCoverageScale);

    // R4-4 延迟贴花：x = 总开关（1 开 / 0 关）。
    // 0 时 pbr.frag 整段跳过贴花采样 —— 此时 set0/binding 20..22 绑的是
    // 全透明图（coverage 恒 0），采了也是 0，但跳过省掉三次纹理采样。
    ubo.decalParams = glm::vec4(m_screenSpace.decals ? 1.0f : 0.0f, 0.0f, 0.0f,
                                0.0f);

    // R5-1 反射探针：
    //   x = 总开关（1 开 / 0 关）。0 时 pbr.frag 的整段探针采样短路 ——
    //       此时 binding 23 绑的是缺省全黑 cube array，采了也没用。
    //   y = 本帧有效探针数。0 时着色器即使开了也不进循环。
    //   z = 预过滤 cube array 的最大 mip（粗糙度 → mip 的换算上限）。
    //   w = 全局强度倍率。
    //
    // 离屏目标（预览 / 额外视角）**不开探针**：它们的探针表与主视口
    // 用的是同一块 SSBO（每帧只上传一份），绑同一张 cube array —— 但
    // 一台不同相机的离屏视图仍然可以正确从同一张世界空间反射图里取
    // 反射（探针是**世界空间**的，与观察相机无关）。所以这里不按
    // mainViewport 区分，x 只由开关与就绪状态决定。
    {
        const bool probeOk = m_probes && m_probes->ready();
        const uint32_t nProbes = probeOk ? m_probes->probeCount() : 0u;
        const bool on = m_probeSettings.enabled && probeOk && nProbes > 0;
        ubo.probeParams = glm::vec4(
            on ? 1.0f : 0.0f, static_cast<float>(nProbes),
            probeOk ? m_probes->maxLod() : 0.0f, m_probeSettings.intensity);
        // 捕获本身**不许采探针图**：那既是对上一次烘焙结果的自我引用
        // （反馈回路，会让多次捕获逐次变亮），也会让"探针关/开"的对照
        // 实验互相污染。捕获里一律按 envParams.x 走 IBL，与首次烘焙一致。
        if (isFaceView) ubo.probeParams = glm::vec4(0.0f);
    }

    // ---- 相机视锥：必须用**未抖动**的投影 ----
    // 抖动会让视锥在亚像素尺度上逐帧摆动 → 恰好压在视锥边界上的物体
    // 会闪烁（剔除结果帧间不稳定）。所以这一步排在抖动之前。
    m_sceneFrustum = extractFrustum(ubo.proj * ubo.view);
    m_sceneFrustumValid = true;

    // ---- TAA：帧首子像素抖动（R1-1）----
    // 只加在**主场景**上（离屏目标：角色预览 / 额外视角不参与 TAA）。
    // 加在 proj 的 [2][0]/[2][1]：clip.x += jx·vz 而 clip.w = -vz，
    // 等价于整个 NDC 平移 -jx（幅度 = 像素偏移 × 2 / 尺寸，恒亚像素）。
    //
    // 抖动**不进任何内部推导**：视锥（上一段）、级联（shadowPass 用的是
    // 抖动前的 ubo.proj）、投影系数（P00/P11 不受影响）、重投影矩阵
    // （用 m_curViewProj，未抖动）。于是"剔除/阴影不闪"与"相机静止 →
    // TAA 速度严格为 0"两条同时成立。
    if (resetSkinning && (m_screenSpace.taa || m_taaForcePhase >= 0)) {
        const uint32_t slot = m_currentFrame < 2u ? m_currentFrame : 0u;
        const uint32_t phase =
            m_taaForcePhase >= 0 ? static_cast<uint32_t>(m_taaForcePhase)
                                 : m_taaPhase[slot];
        const glm::vec2 j = taaJitterNdc(phase, extent);
        ubo.proj[2][0] += j.x;
        ubo.proj[2][1] += j.y;
        // 只推进**本槽**的相位（理由见 Renderer.h 里 m_taaPhase 的注释）
        m_taaPhase[slot] = (m_taaPhase[slot] + 1u) % 8u;
    }

    // ---- 植被风场（2026-12-11，见 assets/shaders/venn_foliage_wind.glsl）----
    // 关着时 w = 0，着色器第一行就 return vec3(0) —— 与"没有这个特性"
    // 逐像素相同。方向在这里不归一化（着色器现算，并挡住全 0 的 NaN）。
    //
    // ⚠ 离屏目标（角色预览 / 额外视角）也**照写**：风是时间的函数，
    //   预览窗里的那棵树必须和主视口里同一棵摆同一个相位，否则同一帧里
    //   会出现两个不同的树形。
    ubo.foliageWindDir = glm::vec4(m_foliageWindDir, m_foliageWindTime);
    ubo.foliageWindParams =
        glm::vec4(m_foliageWindStrength, m_foliageWindBrownian,
                  m_foliageWindDamping, m_foliageWindEnabled ? 1.0f : 0.0f);

    std::memcpy(uboDst, &ubo, sizeof(FrameUBO));

    // ⚠ 顺序必须**先蒙皮再建表**：DrawItem::jointBase 直接从
    //   `SkinnedMeshComponent::jointBase` 拷过来，而那个值由 updateSkinning
    //   分配。以前是 buildDrawLists 在前 —— 老实现靠"按 Mesh* 查表"，
    //   表在上一帧就已经填好，所以看不出问题；改成逐项之后，第一帧会拿到
    //   -1（角色第一帧不蒙皮，第二帧才对）。
    updateSkinning(scene, resetSkinning);

    // 重置蒙皮的调用方就是"主场景"（离屏目标传 false 追加骨骼矩阵），
    // 借用它来区分统计口径：离屏目标的物体数不该算进主场景的剔除统计。
    buildDrawLists(scene, camPosW, resetSkinning);

    // #472 草：只对**主场景**对齐。离屏目标带的是另一个 Scene，若让它们
    // 也去 sync，会用空组件集把主场景的实例缓冲清掉（与地形/水体在
    // 录制途中重建 buffer 导致 DEVICE_LOST 是同一类竞态）。
    if (offscreenSlot < 0 && faceView == nullptr)
        collectGrassFields(scene, camPosW);

    // ---- 地形 / 水体实例：**只对主场景**对齐 ----
    //
    // 这两个都是"全局唯一实例集"（TerrainPass::m_instances / WaterPass 同理），
    // 它们的键是**主场景里的实体**。离屏目标（角色预览 / 额外视角 / 反射探针
    // 的面）各自带的是**另一个场景** —— 那个场景通常一个地形实体都没有，
    // 于是 items 是空的、和 requested 对不上，`same` 判为 false → 走进
    // "全量重建"分支。
    //
    // ⚠ 而离屏目标是在 recordFrame **录制途中**被调用的（见
    //   recordOffscreenTarget）。在录制中间 clearInstances() 会销毁主场景
    //   地形的 VBO / IBO 与 8 张层贴图的 sampler —— 它们**已经绑在这条正在
    //   录制的命令缓冲上**，整条 CB 当场失效：
    //     vkCmdBeginRenderPass(): ... invalid state ...
    //     - VkBuffer 0x5b5 was destroyed
    //     - VkSampler 0x5d0 was destroyed (used by VkDescriptorSet)
    //   之后每个命令都报同一条，最终 vkQueueSubmit 返回 -4（DEVICE_LOST），
    //   `Fatal: Vulkan call failed` 直接退出。现场还伴着"地形重建→贴图创建
    //   失败→TERRAIN-LAYER-TEX-FAIL×8"——那是设备已经丢了之后的余波，不是原因。
    //
    // 复现：新建 third_person 工程（场景里带 Terrain 实体）→ Shift+A ▸ Player
    //   ▸ Third-Person Player → 角色窗口打开的那一帧必崩。
    //
    // 判据用 `offscreenSlot < 0`：主场景调用不带离屏槽（见 recordFrame 里的
    // `uploadSceneState(scene, renderExtent(), true, viewCam)`），预览与探针
    // 面都带。顺带把 syncTerrains 的"必须在录制之前"从注释变成结构：
    // 唯一能走到这里的路径就是录制前的主场景上传。
    if (offscreenSlot < 0) {
        syncTerrains(scene);
        // 水体同理：新建/删除要走 waitIdle + 顶点上传，不能和录制撞在同一队列
        syncWaters(scene);
    }
}

// ============================================================
// 地形（W4-2）
//
// 每帧对齐"场景里的地形实体"与"渲染层的 GPU 实例"：
//   · 集合变了（新增/删除/换资产/层材质被改）→ 整批重建
//   · 只是移动 / 改 heightScale → 只更新实例的 model 与倍率（零上传）
//
// 为什么不在 recordFrame 里做：重建要走一次性 command buffer 上传
// 3 MB 顶点数据（`vkQueueWaitIdle`），而 recordFrame 正在录制命令 ——
// 在同一队列上提交会撞车。这里在**录制之前**的 CPU 阶段做。
// ============================================================
namespace {
struct TerrainItem {
    std::uint32_t entity = 0;
    std::string source;
    glm::mat4 model{1.0f};
    float heightScale = 1.0f;
    std::array<std::string, 4> overrides;
};

// 地形创建失败后的重试间隔（帧）。
//
// 120 帧 ≈ 2 秒：足够让用户/工具把资产换掉，又不会让"重建"长期占着帧时间。
// 为什么必须节流：一次重建 = `waitIdle` + 销毁/新建 sampler 与描述符集 +
// 读 500 KB + 重传 3 MB 顶点，实测单帧上百毫秒；逐帧跑就是几百毫秒一帧，
// Windows 的 TDR 2 秒上限一到，驱动直接重置 → DEVICE_LOST。
constexpr int kTerrainRetryFrames = 120;
} // namespace

uint32_t Renderer::terrainCount() const {
    return m_terrain ? m_terrain->instanceCount() : 0u;
}

void Renderer::syncTerrains(scene::Scene& scene) {
    if (!m_terrain || !m_terrain->ready()) return;

    std::vector<TerrainItem> items;
    // 笔刷的轻量刷新请求（实体 id + 要刷哪几张图）。攒起来等
    // "集合没变"的判定出来再执行 —— 一旦走了重建，刷新就是多余的。
    struct TerrainRefresh {
        std::uint32_t entity = 0;
        bool splatToo = false;
        bool holesToo = false;
        // 编辑器内存直传（2026-10-21）：非空就用它上传，不读盘。
        // 见 ecs::TerrainComponent::liveHeights 的说明。
        terrain::TerrainAsset live;
        bool hasLive = false;
    };
    std::vector<TerrainRefresh> refresh;
    scene.forEachTerrain([&](ecs::Entity e, ecs::TerrainComponent& tc) {
        TerrainItem it;
        it.entity = e.id;
        it.source = tc.source;
        it.model = scene.worldMatrix(e);
        it.heightScale = tc.heightScale;
        for (int i = 0; i < 4; ++i) it.overrides[i] = tc.layerOverrides[i];
        if (tc.dirty) {
            tc.dirty = false;
            // 层材质改了 → 位掩码/贴图/UBO 都在实例里，只能重建。
            //
            // ⚠ 两份都要清。`same` 判据现在看的是 requested，只清 entities
            //   会变成"实例没了、却认为集合没变" → 地形永久消失。
            m_terrainEntities.clear();
            m_terrainRequested.clear();
        }
        if (tc.heightsDirty || tc.splatDirty || tc.holesDirty) {
            TerrainRefresh r;
            r.entity = e.id;
            r.splatToo = tc.splatDirty;
            r.holesToo = tc.holesDirty;
            // 只有"编辑器挂了 live 高度"才走内存直传；缺任何一份就整份退回
            // 读盘（部分直传会让三张图来自不同版本，比慢更糟）。
            // 尺寸校验交给 refreshSurface —— 那里有 inst.asset 的权威尺寸。
            if (tc.liveHeights && !tc.liveHeights->empty()) {
                r.live.heights = *tc.liveHeights;
                if (tc.liveSplat) r.live.splat = *tc.liveSplat;
                if (tc.liveHoles) r.live.holes = *tc.liveHoles;
                r.hasLive = true;
            }
            refresh.push_back(std::move(r));
            tc.heightsDirty = false;
            tc.splatDirty = false;
            tc.holesDirty = false;
        }
        items.push_back(std::move(it));
    });

    // 集合（实体 id + 资产路径）没变 → 只刷 model / heightScale
    //
    // ⚠ 判据用 `m_terrainRequested`（**请求过**的全集，含创建失败的），
    //   不能用 `m_terrainEntities`（只装成功的）。用一个"成功数"去比
    //   "请求数"，只要有一个实体建失败就永远不相等 —— 于是每一帧都
    //   clearInstances()（waitIdle + 全量重建）→ 帧时间冲破 TDR 的 2 秒
    //   → 驱动重置 → vkQueueSubmit 返回 DEVICE_LOST。那正是
    //   "抬山保存 → 资产值域越界 → 编辑器整个被 GPU 丢掉" 的成因。
    bool same = (items.size() == m_terrainRequested.size());
    if (same) {
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (m_terrainRequested[i].first != items[i].entity ||
                m_terrainRequested[i].second != items[i].source) {
                same = false;
                break;
            }
        }
    }
    // 上次有失败 → 隔一段时间放行一次重试（资产可能已经被修好）。
    // 逐帧重试的代价见上：那不是"重试"，那是把 GPU 拖进 TDR。
    if (same && m_terrainDegraded) {
        if (++m_terrainRetryTick >= kTerrainRetryFrames) {
            m_terrainRetryTick = 0;
            same = false;
        }
    }

    if (!same) {
        m_terrain->clearInstances();
        m_terrainEntities.clear();
        m_terrainRequested.clear();
        m_terrainDegraded = false;
        m_terrainRetryTick = 0;
        // 贴图上下文里有 textureSetLayout，它在 Renderer::init 的
        // "建完管线之后"才存在 —— 所以每次建实例前刷一次。
        m_terrain->setTextureContext(textureContext());
        for (const auto& it : items) {
            m_terrainRequested.emplace_back(it.entity, it.source);
            if (m_terrain->createTerrain(it.source, it.model, it.heightScale,
                                         &it.overrides)) {
                m_terrainEntities.push_back(it.entity);
            } else {
                m_terrainDegraded = true;
                VK_LOG_ERROR("TERRAIN-CREATE-FAIL entity=%u path=%s", it.entity,
                             it.source.c_str());
            }
        }
        if (m_terrainDegraded) {
            VK_LOG_ERROR("TERRAIN-DEGRADED failed=%zu/%zu retryEvery=%d frames",
                         items.size() - m_terrainEntities.size(), items.size(),
                         kTerrainRetryFrames);
        }
    } else {
        // m_terrainEntities[i] ↔ instanceAt(i) 一一对应（都只含建成功的），
        // 但 items 里含有失败的条目，所以**不能**用同一个下标去取 items[i]。
        for (std::size_t i = 0; i < m_terrainEntities.size(); ++i) {
            auto* inst = m_terrain->instanceAt(static_cast<std::uint32_t>(i));
            if (!inst) continue;
            const TerrainItem* src = nullptr;
            for (const auto& it : items) {
                if (it.entity == m_terrainEntities[i]) {
                    src = &it;
                    break;
                }
            }
            if (!src) continue;
            inst->model = src->model;
            inst->heightScale = (src->heightScale > 1.0e-4f)
                                    ? src->heightScale
                                    : 1.0f;
        }

        // ---- 笔刷刷新：只重传高度图 / 权重图 ----
        // m_terrainEntities[i] 与 instanceAt(i) 同序（都是建成功的才 push），
        // 所以按实体 id 反查下标即可。
        for (const auto& r : refresh) {
            std::size_t idx = m_terrainEntities.size();
            for (std::size_t i = 0; i < m_terrainEntities.size(); ++i) {
                if (m_terrainEntities[i] == r.entity) { idx = i; break; }
            }
            if (idx >= m_terrainEntities.size()) continue;   // 没建成的实体
            if (!m_terrain->refreshSurface(static_cast<uint32_t>(idx), r.splatToo,
                                           r.holesToo,
                                           r.hasLive ? &r.live : nullptr)) {
                // 读不回/尺寸变了 → 退回重建（下一帧走 !same 分支）。
                //
                // ⚠ 必须**连 requested 一起清**：只清 m_terrainEntities 的话，
                //   `items.size() == m_terrainRequested.size()` 仍然成立 →
                //   same 判据认为"什么都没变" → 地形永远回不来（实例被清空了，
                //   却再也不重建）。这是"刷新一次失败 = 地形永久消失"。
                m_terrainEntities.clear();
                m_terrainRequested.clear();
                m_terrainDegraded = true;
                break;
            }
        }
    }
}

// ============================================================
// 水面（2026-10-21）
//
// 与 syncTerrains 同一条约定：**必须在录制命令之前**（sync 里可能要
// waitIdle + 上传顶点，不能和正在录制的命令缓冲撞在同一队列上）。
//
// 与地形的区别：水体的参数全部是"写 UBO 就生效"的，只有形状/尺寸变了
// 才重建网格。所以这条路每帧的常态是零 VkObject 创建 —— 面板上拖滑块
// 全速 60 fps 也没有任何 GPU 资源抖动。
// ============================================================
uint32_t Renderer::waterCount() const {
    return m_water ? m_water->bodyCount() : 0u;
}

void Renderer::syncWaters(scene::Scene& scene) {
    if (!m_water || !m_water->ready()) return;

    m_waterScratch.clear();
    m_waterEntities.clear();
    scene.forEachWater([&](ecs::Entity e, ecs::WaterComponent& wc) {
        if (m_waterScratch.size() >= render::WaterPass::kMaxBodies) return;
        m_waterScratch.push_back(wc.body);
        m_waterEntities.push_back(e.id);
    });

    m_water->sync(m_waterScratch);

    // 只在数量变化时打一条：这个函数每帧都跑，逐帧打日志会淹掉验收
    if (m_waterLoggedCount != m_waterScratch.size()) {
        m_waterLoggedCount = m_waterScratch.size();
        VK_LOG_INFO("WATER-SYNC bodies=%u entities=%zu",
                    static_cast<unsigned>(m_waterScratch.size()),
                    m_waterEntities.size());
    }
}


void Renderer::collectDecals(scene::Scene& scene) {
    m_decalScratch.clear();
    // 关着时一张都不收：这样 decalDraws 统计恒 0，与"没录 pass"口径一致。
    if (!m_screenSpace.decals) return;

    scene.forEachDecal([&](ecs::Entity e, ecs::DecalComponent& dc) {
        render::DecalDrawItem it;
        // 尺寸给一个下限：0 尺寸的盒体没有体积，反投影到局部空间后
        // 除法会炸（NaN 一路传到 coverage）。
        const glm::vec3 size = glm::max(dc.size, glm::vec3(1e-4f));
        // base = 实体的 TRS（平移 + 旋转），**不含**贴花尺寸缩放。
        // worldToLocal 从 base 求逆 —— 于是片元里的 local 就是**米**，
        // 盒内测试（|local| vs size/2）与 uv 投影（local.xy/size.xy）
        // 才自洽。若改成 inverse(base * scale(size))，local 会变成
        // 单位立方体坐标，盒体判定会大出整整一个 size 倍。
        const glm::mat4 base = scene.worldMatrix(e);
        it.world = base * glm::scale(glm::mat4(1.0f), size);
        it.worldToLocal = glm::inverse(base);
        it.size = size;
        it.opacity = dc.opacity;
        it.tint = dc.tint;
        it.roughness = dc.roughness;
        it.metallic = dc.metallic;
        it.normalScale = dc.normalScale;
        it.edgeFade = dc.edgeFade;
        it.fadeStart = dc.fadeStart;
        it.fadeEnd = dc.fadeEnd;
        if (dc.albedo) {
            it.albedoView = dc.albedo->view();
            it.albedoSampler = dc.albedo->sampler();
        }
        if (dc.normal) {
            it.normalView = dc.normal->view();
            it.normalSampler = dc.normal->sampler();
        }
        m_decalScratch.push_back(it);
    });

    // 超出预算的贴花会被 DecalBuffer 丢弃 —— 打一行日志说明，免得
    // "加了贴花却没出现"被当成渲染 bug 查半天。
    static const bool decalDbg = std::getenv("MYVK_DECAL_DBG") != nullptr;
    if (decalDbg && m_decalScratch.size() > render::DecalBuffer::kMaxDecals) {
        // ⚠ 用 %u + 显式转 unsigned：MinGW 的 printf 不认 %zu。
        VK_LOG_WARN("DECALS: %u requested, only %u slots -> extras dropped",
                    static_cast<unsigned>(m_decalScratch.size()),
                    render::DecalBuffer::kMaxDecals);
    }
}

// 构建本帧绘制列表：视锥剔除 + 世界矩阵缓存 + 透明排序，一次做完。
//
// 剔除只对"有包围盒"的网格生效：顶点为空 / 包围盒未知的网格保守保留，
// 宁可多画也不能漏画（漏画是肉眼可见的 bug）。
// ============================================================
// GPU 形变（§15）
// ============================================================
//
// 数据流：
//   每条带 morph 的绘制项 →  追加 delta 流（按网格去重）
//                         →  追加 target 权重（逐实例，不去重）
//                         →  写一条 MorphInstance{deltaBase, weightBase, n}
//   顶点着色器按 `morphBase/morphCount`（逐顶点）遍历自己的 delta，
//   用 `morphWeights[weightBase + delta.target]` 加权累加。
//
// 为什么 delta 流要去重、权重不去重：
//   delta 只取决于网格（同一只角色的三个实例完全相同，566 KB × 3 是纯浪费），
//   权重取决于实例（三个实例可以有三个表情）。
void Renderer::resetMorphFrame() {
    m_morphDeltaOffset = 0;
    m_morphWeightOffset = 0;
    m_morphDeltaBase.clear();
    m_morphBudgetHit = false;
    m_morphEvalOwner = nullptr;
    m_morphStatDraws = 0;
}

bool Renderer::appendMorphDraw(const assets::Mesh& mesh,
                               const std::vector<float>& targetWeights,
                               MorphBases* out) {
    if (!out) return false;
    *out = MorphBases{};
    auto& f = m_frames[m_currentFrame];
    const std::uint32_t targets = mesh.morphTargetCount();
    const std::vector<assets::MorphDelta>& deltas = mesh.morphDeltas();
    if (targets == 0 || deltas.empty()) return false;

    // ---- delta 流（按 Mesh* 去重）----
    std::uint32_t deltaBase = 0;
    auto found = m_morphDeltaBase.find(&mesh);
    if (found != m_morphDeltaBase.end()) {
        deltaBase = found->second;
    } else {
        const std::uint32_t n = static_cast<std::uint32_t>(deltas.size());
        if (m_morphDeltaOffset + n > f.morphDeltaCapacity ||
            !f.morphDeltasMapped) {
            if (!m_morphBudgetWarned) {
                m_morphBudgetWarned = true;
                VK_LOG_WARN("MORPH: delta budget exhausted (%u + %u > %u) "
                            "→ 本帧形变退化为静止姿势（提高 "
                            "FrameResources::morphDeltaCapacity）",
                            m_morphDeltaOffset, n, f.morphDeltaCapacity);
            }
            m_morphBudgetHit = true;
            return false;
        }
        deltaBase = m_morphDeltaOffset;
        std::memcpy(static_cast<assets::MorphDelta*>(f.morphDeltasMapped) +
                        deltaBase,
                    deltas.data(),
                    static_cast<std::size_t>(n) * sizeof(assets::MorphDelta));
        m_morphDeltaOffset += n;
        m_morphDeltaBase.emplace(&mesh, deltaBase);
    }

    // ---- target 权重（逐实例，不去重）----
    if (m_morphWeightOffset + targets > f.morphWeightCapacity ||
        !f.morphWeightsMapped) {
        if (!m_morphBudgetWarned) {
            m_morphBudgetWarned = true;
            VK_LOG_WARN("MORPH: weight budget exhausted (%u + %u > %u) "
                        "→ 本帧形变退化为静止姿势",
                        m_morphWeightOffset, targets, f.morphWeightCapacity);
        }
        m_morphBudgetHit = true;
        return false;
    }
    const std::uint32_t weightBase = m_morphWeightOffset;
    float* wdst = static_cast<float*>(f.morphWeightsMapped) + weightBase;
    for (std::uint32_t i = 0; i < targets; ++i)
        wdst[i] = (i < targetWeights.size()) ? targetWeights[i] : 0.0f;
    m_morphWeightOffset += targets;

    out->deltaBase = deltaBase;
    out->weightBase = weightBase;
    out->targets = targets;
    return true;
}

void Renderer::writeMorphSlot(std::uint32_t slot, const MorphBases& bases) {
    auto& f = m_frames[m_currentFrame];
    if (!f.morphSlotsMapped || slot >= f.morphSlotCapacity) {
        if (!m_morphBudgetWarned) {
            m_morphBudgetWarned = true;
            VK_LOG_WARN("MORPH: slot budget exhausted (slot=%u cap=%u)",
                        slot, f.morphSlotCapacity);
        }
        m_morphBudgetHit = true;
        return;
    }
    auto* rec = static_cast<render::MorphInstance*>(f.morphSlotsMapped) + slot;
    if (bases.targets == 0) {
        // **必须显式清零**，不能"什么都不做"：槽位是跨帧复用的，上一帧这里
        // 可能躺着一个真有形变的记录，而着色器只按顶点的 morphCount 判断
        // 要不要遍历 —— 一个"顶点说有 delta、记录说是别人"的组合会让它
        // 用**别的实例**的权重去形变。targetCount = 0 是着色器的硬开关
        // （见 pbr.vert 的 `mi.z > 0`）。
        rec->aux = glm::uvec4(0, 0, 0, 0);
        return;
    }
    rec->aux = glm::uvec4(bases.deltaBase, bases.weightBase, bases.targets, 0u);
}

// 阴影 Pass 用（级联 / 局部光源）：按实体现场算一份 morph 数据。
//
// 为什么阴影不"借用"前向那一次的槽位：阴影 Pass 遍历的是**投影体**
// （forShadowCaster），与前向的可见列表不是同一集合 —— 屏幕外但仍投影的
// 角色在前向里根本没有槽位。现场再算一次是最省心的做法：delta 流按
// Mesh* 去重（不重复传 566 KB），只有几十个 float 的权重会多算一遍。
std::uint32_t Renderer::morphSlotForShadow(scene::Scene& scene, ecs::Entity e,
                                           const assets::Mesh& mesh) {
    if (mesh.morphTargetCount() == 0) return 0;
    const auto* mpc = scene.findInAncestors<ecs::MorphComponent>(e);
    if (!mpc || !mpc->model || mpc->model->morphRig.empty()) return 0;
    const int sub = mpc->model->subMeshIndexOf(&mesh);
    if (sub < 0) return 0;
    if (m_morphEvalOwner != mpc) {
        mpc->model->morphRig.evaluate(mpc->weights, &m_morphWeightsScratch);
        m_morphEvalOwner = mpc;
    }
    if (static_cast<std::size_t>(sub) >= m_morphWeightsScratch.size()) return 0;
    MorphBases b;
    if (!appendMorphDraw(mesh, m_morphWeightsScratch[static_cast<std::size_t>(sub)],
                         &b))
        return 0;
    const std::uint32_t slot = m_instanceOffset++;
    writeMorphSlot(slot, b);
    return slot;
}

void Renderer::buildDrawLists(scene::Scene& scene, const glm::vec3& camPos,
                              bool isMain) {
    m_opaqueDraws.clear();
    m_transparentDraws.clear();
    // Hi-Z 遮挡剔除（R2-1）：本帧候选 AABB 表 + 与之平行的实体表
    // （只主场景做；实体表供两帧后回读时把 vis 下标映射回实体）。
    if (isMain) {
        m_hizAabbScratch.clear();
        m_hizSlotEntities[m_currentFrame].clear();
        // 延迟贴花（R4-4）：只有主视口收集 —— DBuffer 只有一份，
        // 离屏目标不渲染贴花（见 writeGlobalSet 的说明）。
        collectDecals(scene);
    }
    // 实例 SSBO 槽游标：主场景从头排（照骨骼 SSBO 的 resetOffset 模式），
    // 预览场景紧跟在主场景的槽后面继续累加 —— 同一块 buffer 互不覆盖。
    if (isMain) m_instanceOffset = 0;
    if (isMain) resetMorphFrame();

    // ---- 1) 空间索引 ----
    // 本帧只取一次：每次调用都要把全场景的世界矩阵 + 8 个角点算一遍，
    // 在每个 pass 里各调一次就是重复付这份钱。剔除与编辑器的射线拾取
    // 共用同一棵（见 Scene::spatialIndex）。
    scene::Bvh& bvh = scene.spatialIndex();
    if (isMain) m_stats.renderables = static_cast<uint32_t>(bvh.leafCount());

    // ---- 2) 候选集：开剔除就向 BVH 要"视锥内"的实体 ----
    // 这是 BVH 相对老版线性扫描的价值所在：节点包围盒一旦落在视锥外，
    // 整棵子树的实体连"6 个平面测试"都不用做。
    // 关剔除走 collectAll（全量），用于对比验证剔除有没有漏画。
    m_visibleScratch.clear();
    if (m_frustumCullingEnabled && m_sceneFrustumValid) {
        bvh.query(m_sceneFrustum, m_visibleScratch);
        if (isMain) {
            m_stats.bvhNodeVisits = bvh.lastQueryNodeVisits();
            m_stats.culledFrustum =
                m_stats.renderables > m_visibleScratch.size()
                    ? m_stats.renderables -
                          static_cast<uint32_t>(m_visibleScratch.size())
                    : 0;
        }
    } else {
        bvh.collectAll(m_visibleScratch);
    }

    // ---- 自检（MYVK_BVH_DBG=1）：BVH 的结果必须与"逐个实体直接测视锥"
    //      一致。任何一个实体被判可见而 BVH 漏掉，就是树建错了
    //      （节点包围盒没包住自己的成员）—— 那是会漏画的硬错误。
    if (isMain && std::getenv("MYVK_BVH_DBG") && m_sceneFrustumValid) {
        std::unordered_map<uint32_t, char> inBvh;
        for (ecs::Entity e : m_visibleScratch) inBvh[e.id] = 1;

        uint32_t brute = 0, missing = 0, extra = 0;
        scene.forEachRenderable([&](ecs::Entity e, ecs::MeshComponent& mc,
                                    ecs::MaterialComponent&) {
            if (!mc.mesh || !mc.mesh->valid() || !mc.mesh->hasBounds()) return;
            glm::vec3 wlo, whi;
            transformAabb(scene.worldMatrix(e), mc.mesh->boundsMin(),
                          mc.mesh->boundsMax(), wlo, whi);
            const bool vis = m_sceneFrustum.intersects(wlo, whi);
            const bool inList = inBvh.find(e.id) != inBvh.end();
            if (vis) ++brute;
            if (vis && !inList) ++missing;
            if (!vis && inList) ++extra;
        });
        VK_LOG_INFO("BVH-DBG brute=%u bvh=%llu missing=%u extra=%u", brute,
                    static_cast<unsigned long long>(m_visibleScratch.size()),
                    missing, extra);
    }

    // ---- 3) 建绘制列表（只遍历候选集）----
    //
    // LOD 的屏幕占高比要用相机竖直半 FOV；每帧算一次就够。
    // 注意：**相对视口高度**的比值，所以与视口宽高比无关，只要 fovY。
    const float tanHalfFovY =
        std::tan(glm::radians(scene.camera().fov()) * 0.5f);
    const float invTanHalf = tanHalfFovY > 1e-4f ? 1.0f / tanHalfFovY : 0.0f;

    // MYVK_LOD_OFF=1 → 强制所有物体走第 0 级（A/B 对照用）。
    //
    // 存在的理由不是"省事"，而是"排查渲染异常时必须能一键排除 LOD"：
    // 2026-10-24 的"角色脸变白板、腿消失"就是靠开关这一项在 30 秒内
    // 定位到"低模把 UV 平均坏了"，而在那之前花了大半天怀疑材质/贴图/
    // 蒙皮权重。UI 上也有 LOD 开关（`lodEnabled()`），但自动化脚本点
    // 不到，命令行/环境变量这条路必须留一条。
    static const bool s_dbgNoLod = [] {
        const char* v = std::getenv("MYVK_LOD_OFF");
        return v && v[0] && v[0] != '0';
    }();
    if (s_dbgNoLod) m_lodEnabled = false;

    ecs::World& w = scene.world();
    for (ecs::Entity e : m_visibleScratch) {
        auto* mc = w.get<ecs::MeshComponent>(e);
        if (!mc || !mc->mesh || !mc->mesh->valid()) continue;

        // 世界矩阵只算一次（三条提交路径共用）。Scene::worldMatrix 要沿
        // 父链递归累乘，原本每条路径各算一遍是纯粹的重复开销。
        const glm::mat4 model = scene.worldMatrix(e);

        // ---- LOD 选层 ----
        const assets::Mesh* mesh = mc->mesh;
        int lodLevel = 0;
        const assets::LodChain* chain = mesh->lodChain();
        const bool lodActive =
            chain && chain->valid() && (m_lodEnabled || m_forcedLodLevel >= 0);
        if (lodActive) {
            size_t lv;
            if (m_forcedLodLevel >= 0) {
                // 强制层级：跳过距离计算，但仍然把它记进选择表 —— 这样
                // 从"强制"切回"自动"时不会因为表里的旧值乱跳一次。
                lv = std::min<size_t>(static_cast<size_t>(m_forcedLodLevel),
                                      chain->levelCount() - 1);
            } else {
                // 屏幕占高比 = 物体投影高度 / 视口高度。
                // 用世界 AABB 的**半对角线**当包围球半径：对包围盒来说是
                // 保守上界（真正的最优球要另外算），宁可把它估大一点 ——
                // 估小了会让远处的物体提前掉到低模。
                glm::vec3 wlo, whi;
                transformAabb(model, mesh->boundsMin(), mesh->boundsMax(),
                              wlo, whi);
                const glm::vec3 center = (wlo + whi) * 0.5f;
                const float radius = glm::length(whi - wlo) * 0.5f;
                const float dist =
                    std::max(glm::length(center - camPos), 1e-4f);
                const float ratio = radius * invTanHalf / dist;

                const auto sit = m_lodSelected.find(e.id);
                const int cur =
                    sit == m_lodSelected.end() ? -1 : static_cast<int>(sit->second);
                lv = chain->selectLevel(ratio, m_lodBias, cur);
                // ⚠ `std::getenv` **每实体每帧**调用过 —— 2026-12-11 规模
                //   压测时量到：5000 个带 LOD 链的实体让 `sync` 段从 1 ms
                //   涨到 40+ ms，而强制层级（跳过这一整段）立刻回到 1 ms。
                //   getenv 要线性扫整个 environ，单次微秒级，乘上实体数就是
                //   几十毫秒。**LOD 开着比关掉还慢**，全耗在这里。
                //   同函数上面的 `s_dbgNoLod` 已经是对的写法（static 缓存），
                //   这处漏了。必须缓存。
                static const bool s_lodDbg =
                    std::getenv("MYVK_LOD_DBG") != nullptr;
                if (isMain && s_lodDbg && cur != static_cast<int>(lv)) {
                    const std::string* nm = w.name(e);
                    VK_LOG_INFO("LOD-SWITCH '%s' %d->%d ratio=%.4f dist=%.2f",
                                nm ? nm->c_str() : "?",
                                cur, static_cast<int>(lv), ratio, dist);
                }
            }
            if (m_lodSelected[e.id] != static_cast<uint8_t>(lv)) {
                ++m_lodSwitchTotal;
                m_lodSelected[e.id] = static_cast<uint8_t>(lv);
            }
            lodLevel = static_cast<int>(lv);
            mesh = chain->level(lv).mesh ? chain->level(lv).mesh : mesh;
            if (isMain) {
                ++m_stats.lodEntities;
                m_stats.lodLevelCounts[lv] =
                    m_stats.lodLevelCounts[lv] + 1;
            }
        }

        // ---- Hi-Z 遮挡剔除（R2-1）----
        // 两件事：① 把本帧候选（世界 AABB）收进表里给 GPU 测；② 按两帧前
        // 的判定把"完全被挡住"的物体从绘制列表里去掉。
        // ⚠ ①必须收**所有**候选（含已被剔的）—— 否则被剔的物体再也不会被
        //   重新测试，相机一动就永远出不来。
        int32_t hizSlot = -1;
        if (isMain && m_occlusionCullingEnabled && mesh->hasBounds()) {
            glm::vec3 wlo, whi;
            transformAabb(model, mesh->boundsMin(), mesh->boundsMax(), wlo,
                          whi);
            if (m_hizAabbScratch.size() < render::HiZOcclusion::kMaxObjects) {
                render::HiZAabb box;
                box.lo = glm::vec4(wlo, 0.0f);
                box.hi = glm::vec4(whi, 0.0f);
                hizSlot = static_cast<int32_t>(m_hizAabbScratch.size());
                m_hizAabbScratch.push_back(box);
                m_hizSlotEntities[m_currentFrame].push_back(e);
            }
            if (!m_occludedSet.empty() &&
                m_occludedSet.find(e.id) != m_occludedSet.end()) {
                ++m_stats.culledOcclusion;
                continue;
            }
        }

        DrawItem it;
        it.hizSlot = hizSlot;
        it.mesh = mesh;
        it.lodLevel = lodLevel;        const auto* matc = w.get<ecs::MaterialComponent>(e);
        it.material = matc ? matc->material : nullptr;
        it.model = model;
        // 选中描边按实体 id 匹配（见 DrawItem::entityId）。
        it.entityId = e.id;
        it.selected = isOutlined(e.id);

        // 无 LOD 的物体也要参与"如果全用 0 级会提交多少"的对照
        it.baseTriangles = static_cast<uint32_t>(
            mc->mesh->indices().size() / 3);
        // ---- 蒙皮归属（逐绘制项，A0-4）----
        // SkinnedMeshComponent 挂在**模型根**上，网格实体是它的子级 →
        // 沿父链往上找。不能按 `const Mesh*` 查表：同一 FBX 的多个实例
        // 拿到的 `Mesh*` 完全相同，第二个会覆盖第一个（多个角色串姿势）。
        if (const auto* skc =
                scene.findInAncestors<ecs::SkinnedMeshComponent>(e))
            it.jointBase = skc->jointBase;

        // ---- 表情滑条（§15）----
        //
        // 挂在**模型根**上（与 SkinnedMeshComponent 同位置），网格实体是
        // 它的子级 → 沿父链找。求值一次得到"每子网格每 target"的权重，
        // 这里只取本子网格那一行。
        //
        // ⚠ `mesh` 是**LOD 选层后**的网格。有 morph 的网格不许建 LOD 链
        //   （见 AssetManager::ensureLod 的说明），所以这里的 mesh 与
        //   MorphComponent 的 model 里的子网格一定是同一个对象。
        if (mesh->morphTargetCount() > 0) {
            if (const auto* mpc =
                    scene.findInAncestors<ecs::MorphComponent>(e)) {
                if (mpc->model && !mpc->model->morphRig.empty()) {
                    const int sub = mpc->model->subMeshIndexOf(mesh);
                    if (sub >= 0) {
                        if (m_morphEvalOwner != mpc) {
                            mpc->model->morphRig.evaluate(
                                mpc->weights, &m_morphWeightsScratch);
                            m_morphEvalOwner = mpc;
                        }
                        if (static_cast<std::size_t>(sub) <
                            m_morphWeightsScratch.size()) {
                            appendMorphDraw(
                                *mesh,
                                m_morphWeightsScratch[
                                    static_cast<std::size_t>(sub)],
                                &it.morph);
                            if (it.morph.targets > 0) ++m_morphStatDraws;
                        }
                    }
                }
            }
        }
        // 槽位分配：
        //   · 合批路径（isMain + instancing）→ **延后**到 buildOpaqueBatches，
        //     因为那里才知道排序后的实例槽（批内必须连续）；
        //   · 其余（基线 / 离屏预览）→ 现在就分配，绘制时作为 firstInstance
        //     传给 gl_InstanceIndex（见 drawMesh 的调用点）。
        // 两条路用**同一个游标** m_instanceOffset，所以主场景与预览场景的
        // 槽区间天然不重叠 —— 那正是"预览的追加不会踩掉主视口数据"的保证。
        if (it.morph.targets > 0 && !(isMain && m_instancingEnabled)) {
            it.morphSlot = m_instanceOffset++;
            writeMorphSlot(it.morphSlot, it.morph);
        }

        // ---- 材质派生字段（关键字 / 队列 / 预通道）----
        // 抽成 lambda 是为了让材质槽的每一段都能独立重算一遍：不同段的
        // 材质特性（法线图 / 视差 / Mask / 混合）可能不同，掩码与渲染顺序
        // 必须逐段算，不能沿用主材质把大家统一掉。
        auto applyMaterial = [this](DrawItem& d) -> bool {
            const assets::Material* m = d.material;
            // 掩码在这里算一次，深度预通道与前向两条路径共用（见
            // DrawItem::keywords）。空材质（只有深度预通道会画）保持"全关"。
            d.keywords = m ? effectiveKeywords(*m) : kKeywordNone;
            // 渲染顺序：与 keywords 一起在这里定一次（见 DrawItem 的注释）。
            // 不判空 —— 用材质结构体自己的默认值，空材质正好走 2000/0。
            if (m) {
                d.renderQueue = m->renderQueue;
                d.sortOrder = m->sortOrder;
            }
            // 覆盖带判定**刻意读材质本身**，不读 d.keywords。
            // 理由：d.keywords 走的是 effectiveKeywords()，而它会被
            // MYVK_SHADER_FORCE_MASK 整个替换掉。那个开关的语义是"强制某个
            // 着色器分支"，不该顺手把绘制顺序也改了 —— 否则
            // verify_shader_variants.py 的 FORCE_MASK=0 vs 4 逐像素对照，
            // 一旦场景里有 overlay 材质，比的就不是同一个绘制顺序了。
            const bool overlay = m && m->isOverlay();
            // ---- R4-1：Mask 不参与深度预通道 ----
            // 预通道的 depth_only.frag 不采样材质，无法知道哪里该镂空；让
            // Mask 进去会把"该透光"的深度写死。掩码是唯一判据（与队列分类
            // 同一规则）。OVERLAY 同理：覆盖带的意义就是"不被深度裁决"，
            // 让预通道把它的深度写进去，前向那条 depthTest=false 的管线倒
            // 是无所谓，但**后面的透明物体**会拿这个深度去做 early-Z →
            // 睫毛 / 眉毛在预通道里被当成实体几何，把身后的东西剔掉。
            d.skipDepthPrepass =
                hasKeyword(d.keywords, kKeywordAlphaMask) ||
                hasKeyword(d.keywords, kKeywordLeafMask) || overlay;
            return overlay;
        };
        // ---- 队列分类也由掩码推导 ----
        // 原来是再判一次 mat->alphaMode —— 那样"什么算半透明"就有两处
        // 定义（掩码里一处、这里一处），改关键字时必然漏掉一处。
        // 现在 ALPHA_BLEND 位是唯一判据。OVERLAY 也进这个队列（P0-2/B）：
        // 它需要"按语义顺序绘制"，而 opaque 队列排的是按掩码/材质分组
        // （为了 instancing 合批），那个顺序由掩码数值决定、不可控。
        // ⚠ 队列名还叫 transparent，语义已经是"需要排序的绘制项"。
        auto route = [&](DrawItem d, bool overlay) {
            if (hasKeyword(d.keywords, kKeywordAlphaBlend) || overlay) {
                const glm::vec3 dd = glm::vec3(model[3]) - camPos;
                d.viewDepthSq = glm::dot(dd, dd);
                m_transparentDraws.push_back(std::move(d));
            } else {
                // 注意：材质为空也算不透明（深度预通道一直允许空材质）。
                // 前向不透明路径会再跳过空材质的项。
                m_opaqueDraws.push_back(std::move(d));
            }
        };

        // 槽表是实体级元数据，可能来自旧存档 / 换过 LOD 的网格。越界的
        // firstIndex 在 Vulkan 下是未定义行为（验证层不一定拦得住），所以
        // 先整表校验一次；不合法就退化成"整块用主材质画"。
        bool slotsValid = matc && !matc->slots.empty();
        if (slotsValid) {
            const std::size_t total = mesh->indices().size();
            for (const auto& sl : matc->slots) {
                if (sl.indexCount == 0 ||
                    static_cast<std::size_t>(sl.firstIndex) + sl.indexCount >
                        total) {
                    slotsValid = false;
                    break;
                }
            }
        }
        if (slotsValid) {
            // ---- 材质槽（2026-11-25）：一个实体展开成多条 DrawItem ----
            // 几何仍是同一份，每条只画索引缓冲的一段、用该段的材质。
            // 相邻同材质段已在 joinSelection 里合并，段数通常很少。
            const auto& mslots = matc->slots;
            // 自动化锚点：每个带槽实体只在首次建表时打一行，用来证明
            // 「序列化读端把槽表还原了」+「渲染层真的按段展开」这两件
            // 静态契约盯不到的事。每帧都打会刷爆日志，所以进程内去重。
            static std::unordered_set<std::uint32_t> s_matslotLogged;
            if (s_matslotLogged.insert(it.entityId).second) {
                VK_LOG_INFO("MATSLOT entity=%u segments=%u indices=%u "
                            "s0=(%u,%u) s1=(%u,%u)",
                            it.entityId,
                            static_cast<unsigned>(mslots.size()),
                            static_cast<unsigned>(mesh->indices().size()),
                            mslots[0].firstIndex, mslots[0].indexCount,
                            mslots.size() > 1 ? mslots[1].firstIndex : 0u,
                            mslots.size() > 1 ? mslots[1].indexCount : 0u);
            }
            // 深度预通道按整块几何写深度：任一段是 Mask / OVERLAY 时整块
            // 都不能进预通道，否则镂空处被先写死，其它段也跟着错。
            bool anySkip = false;
            for (const auto& sl : mslots) {
                if (!sl.material) continue;
                const KeywordMask kw = effectiveKeywords(*sl.material);
                anySkip = anySkip || hasKeyword(kw, kKeywordAlphaMask) ||
                          sl.material->isOverlay();
            }
            for (const auto& sl : mslots) {
                DrawItem seg = it;
                seg.material = sl.material;
                seg.firstIndex = sl.firstIndex;
                seg.indexCount = sl.indexCount;
                const bool overlay = applyMaterial(seg);
                seg.skipDepthPrepass = anySkip;
                route(std::move(seg), overlay);
            }
        } else {
            const bool overlay = applyMaterial(it);
            route(it, overlay);
        }
    }

    if (isMain) {
        // GPU instancing 合批要在统计之前 —— opaqueBatches 也进统计。
        buildOpaqueBatches();

        // ---- GPU 形变自检（`MYVK_MORPH_DBG=1`，§15）----
        //
        // 一条日志把"表情不动"的三种可能分开：
        //   draws=0                → CPU 侧根本没接上（数据链/组件/父链）
        //   draws>0 但 deltas=0    → appendMorphDraw 提前返回（预算/空流）
        //   draws>0 且 deltas>0    → CPU 全对，问题在 GPU 侧（描述符/槽位/
        //                            顶点属性/着色器分支）
        // 与 CULL-STATS 同频：每 30 帧一条，否则日志被刷爆。
        static const bool morphDbg =
            std::getenv("MYVK_MORPH_DBG") != nullptr;
        static uint32_t morphTick = 0;
        if (morphDbg && (morphTick++ % 30) == 1) {
            // 顺带把前几个槽位的记录与权重读回来。这一条用来分辨
            // "写进 SSBO 的就是对的" 与 "写进去了但 GPU 读不到"：
            // 前者不对 → CPU 侧（appendMorphDraw/writeMorphSlot）；
            // 前者对但画面不动 → GPU 侧（描述符 / 顶点属性 / 着色器分支）。
            char slotsDump[192] = {0};
            int off = 0;
            auto& fr = m_frames[m_currentFrame];
            const auto* rec =
                static_cast<const render::MorphInstance*>(fr.morphSlotsMapped);
            const auto* wts = static_cast<const float*>(fr.morphWeightsMapped);
            const std::uint32_t show =
                m_instanceOffset < 4u ? m_instanceOffset : 4u;
            for (std::uint32_t s = 0; s < show && rec; ++s) {
                off += std::snprintf(
                    slotsDump + off, sizeof(slotsDump) - static_cast<size_t>(off),
                    " [%u d=%u w=%u n=%u]%s%.2f", s, rec[s].aux.x, rec[s].aux.y,
                    rec[s].aux.z,
                    (rec[s].aux.z > 0u && wts) ? "w0=" : "", 
                    (rec[s].aux.z > 0u && wts)
                        ? static_cast<double>(wts[rec[s].aux.y])
                        : 0.0);
            }
            VK_LOG_INFO("MORPH-FRAME f=%u draws=%u deltas=%u weights=%u "
                        "slots=%u budget=%d%s",
                        m_currentFrame, m_morphStatDraws, m_morphDeltaOffset,
                        m_morphWeightOffset, m_instanceOffset,
                        m_morphBudgetHit ? 1 : 0, slotsDump);
        }

        // ---- Multi-draw indirect（R2-2）----
        // 必须在 buildOpaqueBatches **之后**：批表（谁跟谁一批）是它的输入。
        // 它同时把候选 AABB 重排成"批序"（与源目录同下标），因此下面的
        // uploadAabbs 用的是哪一份就取决于 MDI 开没开 —— 两者必须一致，
        // 否则 mdi_compact.comp 里 aabbs[i] 与 catalog[i] 就不是同一个物体。
        const bool mdiReady = m_mdiEnabled && m_mdi && m_mdi->ready() &&
                              buildMdiFrameData();
        m_mdiStaged = mdiReady;
        if (mdiReady) {
            m_stats.mdiSubmissions =
                static_cast<uint32_t>(m_mdi->groups().size());
            m_stats.mdiBatches = m_mdi->stats().batches;
            m_stats.mdiInstances = m_mdi->stats().instancesDrawn;
        }

        // ---- Hi-Z 候选 AABB 上传（R2-1）----
        // 本帧收集的候选表（含被剔的）写进当前 frame-in-flight 槽；GPU 在
        // 本帧末尾的遮挡测试里用它。回读发生在**两帧后**的同一槽
        // （见 drawFrame 开头）：f.count 同时钉住了"vis 下标 → 实体"的
        // 对应关系 —— 必须与 m_hizSlotEntities 同长。
        if (m_occlusionCullingEnabled && m_hiz) {
            m_hiz->uploadAabbs(m_currentFrame, mdiReady ? m_mdiAabbScratch
                                                        : m_hizAabbScratch);
        }

        m_stats.drawnOpaque = static_cast<uint32_t>(m_opaqueDraws.size());
        m_stats.drawnTransparent =
            static_cast<uint32_t>(m_transparentDraws.size());
        m_stats.opaqueBatches = m_instancingEnabled
            ? static_cast<uint32_t>(m_opaqueBatches.size())
            : m_stats.drawnOpaque;

        // 提交量统计：只算真正会提交前向绘制命令的项。
        // 空材质的项只有深度预通道会画，不计入前向的 draw call。
        // MDI 打开时不透明几何的"提交"是**每组一次**间接绘制，所以 opaque
        // 部分的口径换成 mdiSubmissions —— 否则这里仍会报出候选数，
        // 把 R2-2 的收益（O(物体数) → O(材质数)）整个掩盖掉。
        //
        // ⚠ 合批（instancing）同理，2026-12-11 规模压测时补：合批路径下
        //   真实提交是**每批一次** `vkCmdDrawIndexedInstance`，而这里原先
        //   只看 `mdiReady` —— 于是"开 MDI 但容量超限退回旧路径"的配置
        //   （合批仍被 MDI 强制打开）报出 10263 个 draw call，而真实提交
        //   只有批次数。规模层的结论会被这个口径直接带偏：20000 实体那行
        //   "drawCalls 10263→10263 (+0.0%)" 看着像 MDI 毫无作用，实际是
        //   统计根本没跟着路径走。三条路径各按各的真实提交数算。
        uint64_t tris = 0;
        uint64_t trisNoLod = 0;
        uint32_t calls = 0;
        for (const DrawItem& it : m_opaqueDraws) {
            if (!it.material) continue;
            if (!mdiReady && !m_instancingEnabled) ++calls;
            // 材质槽分段：只统计本段索引，否则一个多段实体会把整块网格
            // 的三角形数重复累加 N 次（画面没错，但统计与自检会虚高）。
            const uint64_t segTris =
                (it.indexCount > 0 ? uint64_t(it.indexCount)
                                   : it.mesh->indices().size()) / 3;
            tris += segTris;
            trisNoLod += it.indexCount > 0 ? segTris : it.baseTriangles;
        }
        if (mdiReady) {
            calls += m_stats.mdiSubmissions;
        } else if (m_instancingEnabled) {
            for (const DrawBatch& b : m_opaqueBatches) {
                if (b.material) ++calls;   // 空材质批次前向会 continue
            }
        }
        for (const DrawItem& it : m_transparentDraws) {
            ++calls;
            const uint64_t segTris =
                (it.indexCount > 0 ? uint64_t(it.indexCount)
                                   : it.mesh->indices().size()) / 3;
            tris += segTris;
            trisNoLod += it.indexCount > 0 ? segTris : it.baseTriangles;
        }
        m_stats.drawCalls = calls;
        m_stats.triangles =
            tris > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(tris);
        m_stats.trianglesNoLod = trisNoLod > 0xFFFFFFFFull
            ? 0xFFFFFFFFu : static_cast<uint32_t>(trisNoLod);
        m_stats.lodSwitches = m_lodSwitchTotal;

        // ---- Shader 变体统计 ----
        // 口径与前向真的提交了哪些绘制对齐：不透明里跳掉空材质项
        // （它们只有深度预通道会画），透明项全部计入。
        // 稀疏累加（见 RenderStats::variantCounts 的注释）。
        m_stats.variantSlotCount = 0;
        for (const DrawItem& it : m_opaqueDraws) {
            if (!it.material) continue;
            render::addVariantCount(m_stats.variantCounts,
                                    m_stats.variantSlotCount, it.keywords);
        }
        for (const DrawItem& it : m_transparentDraws) {
            render::addVariantCount(m_stats.variantCounts,
                                    m_stats.variantSlotCount, it.keywords);
        }
        // POM（R4-3）：本帧有多少个不透明物体走了视差变体。用它做"POM
        // 真的进了管线"的正向证据（不依赖画面差异 —— 视差很小时画面差异
        // 可能落在噪声地板附近，但变体计数是硬的）。
        m_stats.parallaxDraws = 0;
        for (const DrawItem& it : m_opaqueDraws) {
            if (it.material && hasKeyword(it.keywords, kKeywordParallax)) {
                ++m_stats.parallaxDraws;
            }
        }
        // ⚠ SHADER-VARIANTS 自检日志**不在这里**打。buildDrawLists 跑在前向
        //   Pass **之前**，而 variantSwitches 是前向 Pass 里累加的 ——
        //   在这儿读它永远是"这一帧还没开始画"的 0。日志挪到
        //   recordFrame 的前向 Pass 之后。

        // 自检（MYVK_LOD_DBG=1）：每 30 帧把"各层级各几个 + 实际/假设三角形
        // 数"打出来（和 CULL-STATS 同频，否则每帧一条会把日志刷爆）。
        // 验证脚本靠它断言低模真的被选上了、而且省下的量符合预期。
        static const bool lodDbg = std::getenv("MYVK_LOD_DBG") != nullptr;
        static uint32_t lodTick = 0;
        if (lodDbg && (lodTick++ % 30) == 1) {
            VK_LOG_INFO("LOD-STATS ents=%u l0=%u l1=%u l2=%u l3=%u "
                        "tris=%u noLod=%u switches=%u forced=%d bias=%.2f",
                        m_stats.lodEntities, m_stats.lodLevelCounts[0],
                        m_stats.lodLevelCounts[1], m_stats.lodLevelCounts[2],
                        m_stats.lodLevelCounts[3], m_stats.triangles,
                        m_stats.trianglesNoLod, m_stats.lodSwitches,
                        m_forcedLodLevel,
                        static_cast<double>(m_lodBias));
        }

        // 自检（MYVK_DRAW_BATCH=1）：合批效果体温计。items - batches =
        // 省掉的 draw call；batches 一直等于 items 就说明场景里没有
        // 同网格+同材质的相邻物（或合批没生效）。
        static const bool batchDbg = std::getenv("MYVK_DRAW_BATCH") != nullptr;
        static uint32_t batchTick = 0;
        if (batchDbg && (batchTick++ % 30) == 1) {
            VK_LOG_INFO("DRAW-BATCH items=%u batches=%u saved=%u "
                        "transparent=%u instancing=%d",
                        m_stats.drawnOpaque, m_stats.opaqueBatches,
                        m_stats.drawnOpaque - m_stats.opaqueBatches,
                        m_stats.drawnTransparent,
                        m_instancingEnabled ? 1 : 0);
        }

        // 自检（MYVK_MDI_DBG=1）：R2-2 的体温计。
        //   submissions = 本帧真的发了几次 vkCmdDrawIndexedIndirect
        //   batches     = 间接命令条数（= 批数）
        //   instances   = 回读的"GPU 紧凑化后真正画出的实例数"（两帧前那次）
        // submissions < items 就是"CPU 提交量降到 O(材质数)"的直接证据。
        // ⚠ 用**独立**的计数：上面那个 batchTick 只在 MYVK_DRAW_BATCH 打开时
        //   才自增，借用它会让本日志在只开 MYVK_MDI_DBG 时永远不打印。
        // 只在 MDI **真的开着**时打（默认关 = 零日志，与其它新效果同一条
        // 约定：关着时日志里连一行痕迹都不该有）。
        static const bool mdiDbgEnv = std::getenv("MYVK_MDI_DBG") != nullptr;
        static uint32_t mdiTick = 0;
        if (mdiDbgEnv && m_mdiEnabled && m_mdi && (mdiTick++ % 30) == 1) {
            const render::MdiStats& ms = mdiStats();
            VK_LOG_INFO("MDI-STATS candidates=%u batches=%u submissions=%u "
                        "instances=%u culled=%u items=%u inst=%d",
                        ms.candidates, ms.batches, ms.submissions,
                        ms.instancesDrawn, ms.culled, m_stats.drawnOpaque,
                        mdiReady ? 1 : 0);
        }
    }

    // 需要排序的绘制项：按**语义顺序**排，距离只做同带内的次级键。
    //
    // P0-2/B（2026-10-25）把单键排序改成三键，原因是二次元角色：
    //   脸皮 / 眼白 / 虹膜 / 睫毛 / 眉毛 / 刘海 几乎在同一个球面上，
    //   到相机的距离差不到 1 mm。单键排序里它们的大小关系由浮点噪声
    //   决定 → 逐帧闪烁；更根本的是"眉毛要穿透刘海"这条硬规矩，
    //   物理距离给出的答案永远相反。
    //
    // 三键的顺序不是随意的：
    //   renderQueue  主键 —— 美术指定的"层带"，语义
    //   sortOrder    次键 —— 同带内的微调，语义
    //   -viewDepthSq 末键 —— 同带同序时的物理退让
    // 玻璃/烟雾这类东西全在同一个带（默认 2000）、sortOrder 全是 0，
    // 于是三键退化回单键 —— **既有行为一分不变**。
    //
    // ⚠ 必须 stable_sort：三键完全相同的两项（同一个带、同一个距离）
    //   在 std::sort 下的相对顺序是**未定义**的，而每帧的录入顺序可能
    //   因视锥查询的遍历顺序而变 → 又是闪烁。stable_sort 保住录入顺序，
    //   至少同一场景逐帧一致。
    std::stable_sort(m_transparentDraws.begin(), m_transparentDraws.end(),
                     [](const DrawItem& a, const DrawItem& b) {
                         if (a.renderQueue != b.renderQueue)
                             return a.renderQueue < b.renderQueue;
                         if (a.sortOrder != b.sortOrder)
                             return a.sortOrder < b.sortOrder;
                         // 远 → 近：混合必须按这个顺序，否则 alpha 累加会错。
                         return a.viewDepthSq > b.viewDepthSq;
                     });
}

// ============================================================
// GPU instancing / 合批
// ============================================================
void Renderer::buildOpaqueBatches() {
    m_opaqueBatches.clear();
    if (!m_instancingEnabled) return;  // 基线路径：逐项提交，不动 SSBO

    // ---- 排序：同 (掩码, 材质, 网格, 区间, jointBase) 挨在一起 ----
    // firstIndex 必须进排序键：一条间接命令只有一个 firstIndex，同一网格
    // 的不同材质槽段不能混进同一批。无槽表的项 firstIndex 全为 0，
    // 排序结果与改动前**完全相同**。
    // stable_sort 保住视锥查询的原顺序：同一场景逐帧的批划分一致，
    // 调试时"第 N 批是谁"不会跳。不透明的绘制顺序本来就不影响最终
    // 像素（深度测试裁决），排序只改变提交分组，不改画面。
    //
    // ⚠ jointBase 必须进排序键：批内只推一次 push.skin.x，同一网格的
    //   两个蒙皮实例（同一 FBX 的两个敌人）jointBase 不同，混在一批里
    //   → 全批共用第一个实例的关节矩阵（"三个敌人一个姿势"的直接原因）。
    //   静态网格的 jointBase 全是 -1，排序结果与改动前**完全相同**。
    std::stable_sort(m_opaqueDraws.begin(), m_opaqueDraws.end(),
                     [](const DrawItem& a, const DrawItem& b) {
                         if (a.keywords != b.keywords)
                             return a.keywords < b.keywords;
                         if (a.material != b.material)
                             return a.material < b.material;
                         if (a.mesh != b.mesh) return a.mesh < b.mesh;
                         if (a.firstIndex != b.firstIndex)
                             return a.firstIndex < b.firstIndex;
                         return a.jointBase < b.jointBase;
                     });

    auto& frame = m_frames[m_currentFrame];

    // ---- 容量：本场景的实例槽不够就扩（稀有路径，照 jointMatrices）----
    const uint32_t need =
        m_instanceOffset + static_cast<uint32_t>(m_opaqueDraws.size());
    if (need > frame.instanceCapacity) {
        const uint32_t newCap =
            std::max(frame.instanceCapacity * 2, need + 64);
        frame.instanceModels = std::make_unique<rhi::Buffer>(
            *m_device, newCap * sizeof(render::InstanceData),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        frame.instanceMapped = frame.instanceModels->map();
        frame.instanceCapacity = newCap;
        // buffer 换了对象 → binding 13 必须重写（照 jointMatrices）
        writeGlobalDescriptors();
    }
    auto* dst = static_cast<render::InstanceData*>(frame.instanceMapped) +
                m_instanceOffset;

    // ---- 相邻同键聚合：一批 = 一次管线/材质状态 + N 个实例 ----
    // 蒙皮：jointBase 已进排序键与聚合键（见上面的说明）—— 同 mesh 的两个
    // 蒙皮实例不会混进同一批，因为批内只能推一次 push.skin.x。
    size_t i = 0;
    while (i < m_opaqueDraws.size()) {
        size_t j = i;
        while (j + 1 < m_opaqueDraws.size() &&
               m_opaqueDraws[j + 1].keywords == m_opaqueDraws[i].keywords &&
               m_opaqueDraws[j + 1].material == m_opaqueDraws[i].material &&
               m_opaqueDraws[j + 1].mesh == m_opaqueDraws[i].mesh &&
               m_opaqueDraws[j + 1].firstIndex ==
                   m_opaqueDraws[i].firstIndex &&
               m_opaqueDraws[j + 1].jointBase ==
                   m_opaqueDraws[i].jointBase &&
               // 选中态也进聚合键（2026-11-05）：深度预通道每批只能推一次
               // push.pbr.x，把选中项和未选中项混在一批里就没法只标记其中
               // 几个。未选中场景下这一条恒 false，批的切分不变。
               m_opaqueDraws[j + 1].selected == m_opaqueDraws[i].selected) {
            ++j;
        }
        DrawBatch batch;
        batch.mesh = m_opaqueDraws[i].mesh;
        batch.material = m_opaqueDraws[i].material;
        batch.keywords = m_opaqueDraws[i].keywords;
        batch.jointBase = m_opaqueDraws[i].jointBase;
        batch.selected = m_opaqueDraws[i].selected;
        batch.firstInstance = m_instanceOffset;
        batch.count = static_cast<uint32_t>(j - i + 1);
        batch.firstIndex = m_opaqueDraws[i].firstIndex;
        batch.indexCount = m_opaqueDraws[i].indexCount;
        for (size_t k = i; k <= j; ++k) {
            dst[k - i].model = m_opaqueDraws[k].model;
            // morph 的槽位在这里才定得下来（= 实例槽，批内连续）。
            // 与"基线路径现在就分配"是同一套记录格式，见 §15.4。
            writeMorphSlot(batch.firstInstance +
                               static_cast<std::uint32_t>(k - i),
                           m_opaqueDraws[k].morph);
        }
        dst += batch.count;
        m_instanceOffset += batch.count;
        m_opaqueBatches.push_back(batch);
        i = j + 1;
    }
}

// 把本帧的绘制列表 + 批表翻译成 MDI 的四份数据（R2-2）：
//   · 源目录   —— 每个候选一行 { world matrix, jointBase }，**批序**，
//                 下标 = 物体号（与 AABB 表一一对应）
//   · 物体→批号 —— mdi_compact.comp 靠它知道该往哪条命令里 atomicAdd
//   · 间接命令 —— 每条 = 一个批（indexCount/firstInstance 由 CPU 填死，
//                 instanceCount 交给 GPU 累加）
//   · 提交组   —— 连续的"同管线 + 同材质"命令段，每组一次
//                 vkCmdDrawIndexedIndirect
// 同时把候选 AABB **重排成批序**（m_mdiAabbScratch），因为 Hi-Z 测试与
// 紧凑化必须用同一种编号。
bool Renderer::buildMdiFrameData() {
    const size_t n = m_opaqueDraws.size();
    if (n == 0 || m_opaqueBatches.empty()) return false;
    if (n > render::MdiDraw::kMaxObjects ||
        m_opaqueBatches.size() > render::MdiDraw::kMaxBatches) {
        // ⚠⚠ 2026-12-10：这条 return **原来是纯静默的**，而规模层压测正是
        // 被它咬到的 —— 1.6 万实体的场景 `items=8198` 刚好越过
        // kMaxObjects(8192)，于是 MDI 全程退回旧路径：`drawCalls` 停在
        // 10263 不降，`MDI-STATS` 全 0，**日志里一个字都不说**。
        // 开了 MYVK_MDI=1 的人会以为它生效了。
        //
        // 这就是"为规模而做的架构从没在规模上验证过"的具体代价：失效发生在
        // 阈值另一侧，而阈值那侧没有任何可观测性。所以这里必须**响**。
        //
        // 不能每帧响（超限场景会刷爆日志）：首次必报，之后每 600 帧复述一次。
        static uint32_t overflowTick = 0;
        if ((overflowTick++ % 600u) == 0u) {
            VK_LOG_WARN(
                "MDI: 容量超限，本帧退回旧路径（objects=%llu/%u batches=%llu/%u）"
                " —— MDI 未生效，draw call 不会下降。"
                " kMaxObjects 与 HiZOcclusion::kMaxObjects 必须同时调大。",
                static_cast<unsigned long long>(n), render::MdiDraw::kMaxObjects,
                static_cast<unsigned long long>(m_opaqueBatches.size()),
                render::MdiDraw::kMaxBatches);
        }
        return false;
    }

    m_mdiCatalogScratch.resize(n);
    m_mdiObjBatchScratch.resize(n);
    m_mdiAabbScratch.resize(n);

    // 批表是按**排序后**的 m_opaqueDraws 连续切出来的（见 buildOpaqueBatches），
    // 所以批 b 覆盖物体区间 [cursor, cursor + count)。这里用一次线性扫描
    // 把这层"区间 → 物体"的关系展开，顺便填目录与重排 AABB。
    // 没有包围盒的物体（hizSlot < 0）给一个巨大盒子 → 投影后必然出屏 →
    // 判据返回"可见"，绝不误剔。
    const render::HiZAabb kGiant{glm::vec4(-1.0e30f, -1.0e30f, -1.0e30f, 0.0f),
                                 glm::vec4(1.0e30f, 1.0e30f, 1.0e30f, 0.0f)};
    size_t bi = 0;
    size_t cursor = 0;
    for (size_t i = 0; i < n; ++i) {
        while (bi < m_opaqueBatches.size() &&
               i >= cursor + m_opaqueBatches[bi].count) {
            cursor += m_opaqueBatches[bi].count;
            ++bi;
        }
        if (bi >= m_opaqueBatches.size()) return false;  // 表不一致（不该发生）
        m_mdiObjBatchScratch[i] = static_cast<uint32_t>(bi);

        const DrawItem& it = m_opaqueDraws[i];
        render::MdiInstance rec;
        rec.model = it.model;
        // jointBase 逐绘制项（A0-4）。合批路径把它放进 push.skin.x；
        // MDI 的 push 是"每组一次"，承载不了每网格的值 → 必须走实例记录。
        //
        // aux.y = **morph 槽位**（§15）。MDI 的 gl_InstanceIndex 是**紧凑化
        // 之后**的下标，不能拿去索引 MorphInstances（那是全局槽空间，
        // mdi_compact.comp 还会把它打乱），所以必须由目录带过来。
        // 槽位 = 批的实例槽基址 + 项在批内的偏移（与 buildOpaqueBatches
        // 里 writeMorphSlot 用的是同一个算法）。
        const std::uint32_t morphSlot =
            m_opaqueBatches[bi].firstInstance +
            static_cast<std::uint32_t>(i - cursor);
        rec.aux = glm::ivec4(it.jointBase, static_cast<int>(morphSlot), 0, 0);
        m_mdiCatalogScratch[i] = rec;

        m_mdiAabbScratch[i] =
            (it.hizSlot >= 0 && static_cast<size_t>(it.hizSlot) <
                                    m_hizAabbScratch.size())
                ? m_hizAabbScratch[static_cast<size_t>(it.hizSlot)]
                : kGiant;
    }

    // 间接命令：一条 = 一个批。firstInstance 用批的**全局槽基址**，
    // 批与批的预留区间 [firstInstance, firstInstance + count) 首尾相接
    // → 无论 GPU 拿到第几个槽位都不会越界（上界 = 候选总数）。
    m_mdiCmdScratch.resize(m_opaqueBatches.size());
    for (size_t i = 0; i < m_opaqueBatches.size(); ++i) {
        const DrawBatch& b = m_opaqueBatches[i];
        render::MdiDrawCommand c;
        c.indexCount = b.indexCount > 0
                           ? b.indexCount
                           : static_cast<uint32_t>(b.mesh->indices().size());
        c.instanceCount = 0;   // GPU 累加
        // 材质槽分段：只画本批那一段；无槽表的批 firstIndex 恒 0，
        // 与改造前"网格总是整条索引缓冲"逐位一致。
        c.firstIndex = b.firstIndex;
        c.vertexOffset = 0;
        c.firstInstance = b.firstInstance;
        m_mdiCmdScratch[i] = c;
    }

    // 提交组：批表先按 (掩码, 材质, 网格) 排过序，所以"同掩码 + 同材质 +
    // 同网格"的批天然连续 → 一个连续段 = 一组 = 一次间接绘制。贴图
    // set 1..6 与 push 里的材质参数在段内恒定，这正是"材质不必进缓冲"的原因。
    // 网格也必须在组内恒定：间接命令只能在该组绑定的那套 VB/IB 里寻址
    // （见 MdiSubmitGroup 的注释）。
    m_mdiGroupScratch.clear();
    size_t i = 0;
    while (i < m_opaqueBatches.size()) {
        size_t j = i;
        while (j + 1 < m_opaqueBatches.size() &&
               m_opaqueBatches[j + 1].keywords == m_opaqueBatches[i].keywords &&
               m_opaqueBatches[j + 1].material == m_opaqueBatches[i].material &&
               m_opaqueBatches[j + 1].mesh == m_opaqueBatches[i].mesh) {
            ++j;
        }
        render::MdiSubmitGroup g;
        g.keywords = m_opaqueBatches[i].keywords;
        g.material = m_opaqueBatches[i].material;
        g.mesh = m_opaqueBatches[i].mesh;
        g.firstCommand = static_cast<uint32_t>(i);
        g.commandCount = static_cast<uint32_t>(j - i + 1);
        m_mdiGroupScratch.push_back(g);
        i = j + 1;
    }

    return m_mdi->beginFrame(m_currentFrame, m_mdiCatalogScratch,
                             m_mdiObjBatchScratch, m_mdiCmdScratch,
                             m_mdiGroupScratch);
}

// 把 scene 的几何录制进指定的 HdrTarget（阴影 pass + 深度预通道 +
// 分簇 compute + 前向）。注意：阴影贴图 / 分簇 / UBO 这些全局缓冲已经在
// uploadSceneState 里针对**这个场景**上传过了，这里只负责录制几何。
// ============================================================
// maybeBakeGi —— 间接光探针体的按需烘焙（GI-P0）
//
// 触发源：requestGiBake()（面板按钮）/ MYVK_GI_BAKE（启动后第一帧）。
// 烘焙是**同步**的：CPU 射线 + 一次 3D 图上传，典型几百毫秒到几秒。
// 静态场景烘一次就够；改了布局要再点一次 —— 这是刻意的取舍：
// 自动"场景一变就重烘"需要一个可靠的场景版本号，而引擎今天没有。
// ============================================================
void Renderer::maybeBakeGi(scene::Scene& scene) {
    if (!m_gi) return;
    if (!m_giBakeRequested && !m_giBakePending) return;

    m_giSettings.raysPerProbe = static_cast<uint32_t>(std::max(m_giRays, 8.0f));
    m_giSettings.bounces = static_cast<uint32_t>(std::max(m_giBounces, 0.0f));
    // ⚠ 必须用 effectiveSkyParams()：探针里的天光来自 skyRadianceCpu，
    //   它读的是 SkyParams 里的散射字段。只开散射不开昼夜时，
    //   m_skyParams 那几项根本没被同步过（见 effectiveSkyParams 的说明）。
    if (m_gi->bake(scene, m_giSettings, effectiveSkyParams())) {
        m_giBaked = true;
    }
    m_giBakeRequested = false;
    m_giBakePending = false;
}

// ============================================================
// effectiveSkyParams —— 天空参数的"生效副本"
//
// 散射四项是注册表参数（m_skyAtmosphere 等），不经过 setSkyParams()，
// 而烘焙链读的是 SkyParams 里的同名字段。两条路径必须由**同一处**合成，
// 否则就是"背景变了、反射没变"这类不报错的不一致。
//
// 背景 pass 不走这里：它读 FrameUBO 的 skyAtmo（每帧从成员直接写），
// 推常量里也只有前 128 字节（不含第 9 个 vec4）。
// ============================================================
render::SkyParams Renderer::effectiveSkyParams() const {
    render::SkyParams p = m_skyParams;
    p.atmosphere = m_skyAtmosphere;
    p.mieScale = m_skyMie;
    p.rayleighScale = m_skyRayleigh;
    p.atmosphereIntensity = m_skyAtmoIntensity;
    return p;
}

void Renderer::recordSceneInto(VkCommandBuffer cmd, scene::Scene& scene,
                               class HdrTarget& hdr, bool isPreview,
                               VkDescriptorSet globalSet) {
    auto& frame = m_frames[m_currentFrame];
    (void)frame;  // set 0 由调用方传入（主链 / 某离屏目标的相机 UBO）

    // ---- GI-P0：按需烘焙间接光探针体 ----
    // 只在主场景烘（预览场景是另一份世界，烘它等于把主场景的数据覆盖掉）。
    maybeBakeGi(scene);

    // Pass 1：级联阴影贴图（每个级联一次 depth-only pass）。
    // 预览场景**跳过**：阴影图是全局一张，主场景的采样命令已经录制在先，
    // 预览再写入就是无同步的写/写竞争。预览光照极简（一盏方向光），
    // 没有阴影完全可接受。
    if (!isPreview) {
        // 每帧只收集一次投影体（世界矩阵 + jointBase）并建/拟合 BVH；
        // 4 级级联与后面的局部阴影层全部复用这一份。
        m_shadowCasters.beginFrame(scene, ++m_shadowCasterStamp);
        recordShadowPasses(cmd, scene, globalSet);
        // 局部光源阴影（点光 / 聚光灯）与级联并列，同样只在主场景渲染。
        // 它排在级联之后：两者互不依赖，但"全部阴影图先写、前向再采样"
        // 这个大顺序必须保持（跨 render pass 的写→读依赖在各自的
        // render pass 里已经声明了）。
        recordLocalShadowPasses(cmd, scene, globalSet);
    }

    // Pass 2：深度预通道（复用现有实现，但用传入的 hdr 目标）
    if (m_depthPrePipelines.initialized()) {
        // 附件顺序见 HdrTarget::createRenderPasses： [0]=深度 [1]=几何。
        // 几何缓冲清成 (0,0,0,0) —— a 通道 = 0 是描边侧的"没有几何"哨兵
        // （天空像素）。不清成 0 的话，天空会被当成"距离 0 的物体"，
        // 于是地平线以上整片区域被描成黑边。
        VkClearValue clears[2]{};
        clears[0].depthStencil = {1.0f, 0};
        clears[1].color = {{0.0f, 0.0f, 0.0f, 0.0f}};
        const VkExtent2D ext = hdr.extent();
        VkRenderPassBeginInfo rp{};
        rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rp.renderPass = hdr.depthPrePass();
        rp.framebuffer = hdr.depthFramebuffer(m_currentFrame);
        rp.renderArea.offset = {0, 0};
        rp.renderArea.extent = ext;
        rp.clearValueCount = 2;
        rp.pClearValues = clears;
        vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport vp{};
        vp.width = static_cast<float>(ext.width);
        vp.height = static_cast<float>(ext.height);
        vp.minDepth = 0.0f;
        vp.maxDepth = 1.0f;
        vkCmdSetViewport(cmd, 0, 1, &vp);
        VkRect2D sc{};
        sc.extent = ext;
        vkCmdSetScissor(cmd, 0, 1, &sc);

        if (m_depthPrePassEnabled) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                    m_depthPrePipelines.layout(), 0, 1,
                                    &globalSet, 0, nullptr);
            recordOpaqueDepthGeometry(cmd);
        }
        vkCmdEndRenderPass(cmd);
    }

    // 注：R2-2 的 Pass 2.5（Hi-Z 金字塔 + MDI 紧凑化）**只在主视口路径**
    // （recordFrame）里录 —— 本函数只服务离屏目标（isPreview 恒为 true），
    // 而 MDI 打开时离屏目标整体被跳过（见 recordOffscreenTarget 开头），
    // 所以这里不需要、也不应该再录一遍。

    // Pass 3：分簇剔除（compute）
    // 预览场景**跳过**：分簇缓冲是按主视口尺寸建的，预览分辨率不同会错位；
    // 且预览的 compute 会与"主前向 Pass 已录制的读取"构成未同步竞争。
    // 预览场景只有方向光（无点光 → 片元不遍历灯表），跳过完全等价。
    if (!isPreview) {
        m_lighting->record(cmd, m_currentFrame, m_clusterCullingEnabled,
                           globalSet);
    }

    // Pass 4：前向渲染 → HDR → resolve
    VkClearValue clears[2]{};
    clears[0].color = {{0.020f, 0.024f, 0.040f, 1.0f}};
    clears[1].depthStencil = {1.0f, 0};
    const VkExtent2D hdrExtent = hdr.extent();
    VkRenderPassBeginInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass = hdr.renderPass();
    rp.framebuffer = hdr.framebuffer(m_currentFrame);
    rp.renderArea.offset = {0, 0};
    rp.renderArea.extent = hdrExtent;
    rp.clearValueCount = 2;
    rp.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp{};
    vp.width = static_cast<float>(hdrExtent.width);
    vp.height = static_cast<float>(hdrExtent.height);
    vp.minDepth = 0.0f;
    vp.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &vp);
    VkRect2D sc{};
    sc.extent = hdrExtent;
    vkCmdSetScissor(cmd, 0, 1, &sc);

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            m_forwardPipelines.layout(), 0, 1,
                            &globalSet, 0, nullptr);

    // bindless（R2-3）：离屏目标的前向 pass 同样要绑 set 1。
    // 页表是**每帧槽一份、主/离屏共用**的 —— 同一材质在两条链上拿到
    // 同一个页号，所以这里不需要另建一份表。
    if (m_bindless) {
        m_bindless->bind(cmd, m_forwardPipelines.layout(), m_currentFrame);
    }

    // 天空盒背景（预览视口也画 —— 角色窗口里有个天空好看得多，
    // 而且它不依赖任何 compute/阴影资源，预览场景可以直接用）
    recordSkyBackground(cmd);

    // 不透明：按关键字掩码取变体管线。掩码没变就不重绑 —— 同材质的
    // 相邻物体（场景里最常见的情况）只付一次 vkCmdBindPipeline。
    // 注：MDI（R2-2）的间接绘制路径**只在主视口**（recordFrame）里录。
    // 本函数只服务离屏目标，而离屏目标在 MDI 打开时整体被跳过
    // （见 recordOffscreenTarget 开头）→ 这里保持原来的逐项路径即可。
    KeywordMask boundMask = kBindsNothing;
    if (rhi::Pipeline* dbgPipe = viewModeDebugPipeline()) {
        // 调试视图模式（R0-2）：Wireframe/Overdraw 下全部几何走调试管线
        //（与主链同款分支；离屏预览/额外视角也应用当前视图模式）。
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          dbgPipe->get());
        for (const DrawItem& it : m_opaqueDraws) {
            if (!it.material) continue;  // 空材质只有深度预通道会画
            drawMesh(cmd, m_forwardPipelines.layout(), it.model, *it.material,
                     *it.mesh, 1, it.morphSlot, it.jointBase,
                     it.firstIndex, it.indexCount);
        }
    } else {
        for (const DrawItem& it : m_opaqueDraws) {
            if (!it.material) continue;  // 空材质只有深度预通道会画
            bindForwardVariant(cmd, it.keywords, boundMask,
                               m_stats.variantSwitches);
            drawMesh(cmd, m_forwardPipelines.layout(), it.model, *it.material,
                     *it.mesh, 1, it.morphSlot, it.jointBase,
                     it.firstIndex, it.indexCount);
        }
    }

    // 灯光可视化（预览里也给点光小球，帮助判断光照）
    if (m_showLightGizmos && m_lightGizmoMesh && !m_lightScratch.empty()) {
        assets::Material gizmoMat;
        gizmoMat.baseColorFactor = glm::vec4(0.0f);
        gizmoMat.metallic = 0.0f;
        gizmoMat.roughness = 1.0f;
        gizmoMat.normalScale = 0.0f;
        gizmoMat.ao = 1.0f;
        // 小球材质是临时构造的：自发光、不透明、不双面、没法线图 →
        // 常态就是掩码 0。走 effectiveKeywords 而不是直接写 0，是为了
        // 让"强制掩码"的对照实验也能一致地管到它。
        const KeywordMask gizmoKw = effectiveKeywords(gizmoMat);
        for (const auto& L : m_lightScratch) {
            const glm::vec3 p(L.positionRange);
            const float r =
                m_lightGizmoScale * (0.6f + 0.4f * L.positionRange.w / 8.0f);
            glm::mat4 model = glm::translate(glm::mat4(1.0f), p);
            model = glm::scale(model, glm::vec3(r));
            const glm::vec3 c =
                glm::vec3(L.colorIntensity) * (L.colorIntensity.a * 0.35f);
            gizmoMat.emissive = glm::clamp(c, glm::vec3(0.0f), glm::vec3(6.0f));
            bindForwardVariant(cmd, gizmoKw, boundMask,
                               m_stats.variantSwitches);
            drawMesh(cmd, m_forwardPipelines.layout(), model, gizmoMat,
                     *m_lightGizmoMesh);
        }
    }

    // ---------------- 地平面栅格（预览目标）----------------
    //
    // 主视口的栅格在 recordFrame 里画（用全局那份 m_grid）；这里服务
    // 离屏目标（角色窗口的预览），用 m_previewGrid 自己的参数。
    // 位置和主视口一致：不透明之后、透明之前 ——
    //   · 吃深度测试 → 角色/胶囊会正确遮住身后的格线；
    //   · 不写深度且排在透明之前 → 半透明胶囊能正常叠在它上面。
    if (isPreview && m_previewGridEnabled && m_gridPipeline) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          m_gridPipeline->get());
        const float far = scene.camera().farPlane();
        const float fadeEnd =
            std::min(std::min(m_previewGrid.fadeEnd, m_previewGrid.extent),
                     far * 0.95f);
        GridPushConstants gpc;
        gpc.params = glm::vec4(
            m_previewGrid.extent, std::max(m_previewGrid.minorStep, 1e-3f),
            std::max(m_previewGrid.majorStep, 1e-3f), m_previewGrid.planeOffset);
        gpc.color = glm::vec4(m_previewGrid.color, m_previewGrid.alpha);
        gpc.fade = glm::vec4(std::min(m_previewGrid.fadeStart, fadeEnd * 0.9f),
                             fadeEnd, std::max(m_previewGrid.lineWidthPx, 0.5f),
                             m_previewGrid.minorStrength);
        vkCmdPushConstants(cmd, m_gridPipeline->layout(),
                           VK_SHADER_STAGE_VERTEX_BIT |
                               VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(gpc), &gpc);
        vkCmdDraw(cmd, 4, 1, 0, 0);
        // 管线刚换过 → 变体绑定的缓存作废（照主视口那条的写法）
        boundMask = kBindsNothing;
    }

    // 透明（绘制列表已按到相机距离降序排好，远 → 近）
    if (rhi::Pipeline* dbgPipe = viewModeDebugPipeline()) {
        // 调试视图模式（R0-2）：与主链同款处理 —— 调试管线覆盖透明队列。
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          dbgPipe->get());
        for (const DrawItem& it : m_transparentDraws) {
            drawMesh(cmd, m_forwardPipelines.layout(), it.model, *it.material,
                     *it.mesh, 1, it.morphSlot, it.jointBase,
                     it.firstIndex, it.indexCount);
        }
    } else {
        for (const DrawItem& it : m_transparentDraws) {
            bindForwardVariant(cmd, it.keywords, boundMask,
                               m_stats.variantSwitches);
            drawMesh(cmd, m_forwardPipelines.layout(), it.model, *it.material,
                     *it.mesh, 1, it.morphSlot, it.jointBase,
                     it.firstIndex, it.indexCount);
        }
    }
    vkCmdEndRenderPass(cmd);
}

// 录制一个"非主"离屏目标（角色预览 / 额外视角）：上传它绑定的场景状态 →
// 录几何 → 跑后处理。与主视口的差别只有两点：
//   · 跳过阴影 pass 与分簇 compute（那两张图/缓冲是全局一份，属于主场景）；
//   · 相机 UBO 用**目标自己的槽**（offscreenSlot），不动主链那份 ——
//     否则主视口会被渲染成这里的相机（见 FrameResources::OffscreenUbo）。
void Renderer::recordOffscreenTarget(VkCommandBuffer cmd,
                                     render::RenderTarget& target) {
    if (!target.ready()) return;

    // MDI 打开时整体跳过离屏目标（角色预览 / 额外视角）。
    // 原因：前向变体管线这时用的是 pbr.mdi.vert —— 它从**主视口那份**
    // 紧凑化实例表（set 0 binding 15）取 world matrix，而离屏目标是另一个
    // 场景、另一台相机，共用同一块缓冲只会画出主场景的几何。给离屏目标
    // 单独跑一遍紧凑化（另一套目录/命令/实例表 + 另一次 Hi-Z）代价不小，
    // 而它是编辑器的可选便利窗口 —— 这里选择明确地跳过并打一行日志，
    // 而不是留一条会画出错误画面的路径。
    if (m_mdiEnabled) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            VK_LOG_INFO("MDI: offscreen/preview targets are skipped while "
                        "multi-draw indirect is enabled");
        }
        return;
    }
    scene::Scene* s = target.scene();
    if (!s) return;

    const uint32_t slot = target.slotIndex();  // 1 号 → 0，2 号 → 1 …
    uploadSceneState(*s, target.extent(), /*resetSkinning=*/false,
                     target.camera(), static_cast<int>(slot));
    recordSceneInto(cmd, *s, *target.hdr(), /*isPreview=*/true,
                    m_sceneGlobalSet);

    // 后处理：合成写该目标的离屏图（不做 ImGui overlay）
    const auto overlay = [](VkCommandBuffer) {};
    target.post()->renderScene(cmd, m_currentFrame, m_currentFrame, overlay);
}

void Renderer::applyPendingResizes() {
    // ⚠ 只允许在"上一帧已经提交完、本帧 UI 还没构建"的时刻调用
    //   （EditorApp::onImGui 的第一行）。apply() 内部会 device.waitIdle()，
    //   而 refreshTextures() 会 RemoveTexture(旧 descriptor set) ——
    //   这两件事都必须发生在**没有任何 ImGui 绘制数据引用旧句柄**的时候。
    if (m_viewportDirty) applyViewportSize();
    if (m_previewDirty) applyPreviewSize();
}

void Renderer::recordPreview(VkCommandBuffer cmd) {
    if (!m_previewScene) return;
    if (!previewActive()) return;
    // 尺寸变更在这里**不再处理**（见 applyPendingResizes 的注释）。
    // 目标还没建好 = 这一帧没有可画的东西，等下一次 flush 建出来即可。
    if (!m_previewTarget || !m_previewTarget->ready()) return;

    // 绑场景与相机：预览有自己的场景与相机（与主视口互不影响）。
    m_previewTarget->setScene(m_previewScene);
    m_previewTarget->setCamera(&m_previewScene->camera());
    recordOffscreenTarget(cmd, *m_previewTarget);
}

// ---------------------------------------------------------------- 编辑器视口

void Renderer::setViewportSize(uint32_t width, uint32_t height) {
    // 面板被折叠/拖到极小时给个下限，避免 0 尺寸图像
    if (width > 0 && width < 16) width = 16;
    if (height > 0 && height < 16) height = 16;
    if (width == m_viewportWidth && height == m_viewportHeight) return;
    m_viewportWidth = width;
    m_viewportHeight = height;
    m_viewportDirty = true;
}

uint64_t Renderer::viewportTextureId() const {
    // 用"本帧将渲染进去的那张图"—— ImGui 的 UI 在 drawFrame 之前构建，
    // 此时 m_currentFrame 正是 drawFrame 要用的下标；命令缓冲里
    // 先写这张图、再被 ImGui 采样，前后有栅栏保证不冲突。
    if (!m_mainTarget) return 0;
    return m_mainTarget->textureId(m_currentFrame);
}

void Renderer::applyViewportSize() {
    m_viewportDirty = false;
    if (!m_device || !m_mainTarget) return;

    // 尺寸交给 0 号目标自己管（含 waitIdle + 懒建/重建 HdrTarget 与 Post）。
    // ⚠ 第三个参数传空：先让 PostProcess 接上**新的** HDR resolve 视图。
    //   链激活时要接的是 FrameGraph 的输出工作图，而它的句柄要等
    //   recreateScreenSpace() 之后才更新 —— 在这里就取会拿到即将销毁的
    //   旧视图（验证层报 invalid VkImageView）。收尾统一走
    //   rewireMainTargetChainInput()。
    m_mainTarget->setSize(m_viewportWidth, m_viewportHeight);
    m_mainTarget->apply(m_swapchain->views(), m_swapchain->extent(), {});

    m_hdrTarget = m_mainTarget->hdr();
    m_post = m_mainTarget->post();
    m_sampleCount = m_hdrTarget->samples();

    const VkExtent2D scene = m_hdrTarget->extent();

    // 分簇网格绑在渲染分辨率上；HdrTarget 的深度视图换了 → SSAO/FrameGraph
    // 的描述符要重喂。
    m_lighting->recreate(scene.width, scene.height);
    recreateScreenSpace();
    rewireMainTargetChainInput();

    // 灯数据缓冲被重建 → set 0 的 binding 2/3/4/5 要重写
    writeGlobalDescriptors();

    // 离屏输出图的 image view 换了 → ImGui 纹理必须重新注册
    // （视图未变时由 RenderTarget 内部提前返回，ImTextureID 保持稳定）。
    m_mainTarget->refreshTextures();

    VK_LOG_INFO("Viewport render size -> %ux%u%s", scene.width, scene.height,
                m_mainTarget->active() ? " (offscreen)" : " (swapchain)");
}

// DRS 的缩放比变了 → 重建一整套"随分辨率走"的资源。
// 与 applyViewportSize 是同一套序列（尺寸没变，变的是 renderScale）：
//   RenderTarget::apply（HdrTarget + PostProcess，内部按 scale 分配）
//   → 分簇 → 屏幕空间链（SSAO/FrameGraph）→ 重接 Post 输入 → 重写 set 0。
void Renderer::applyRenderScale() {
    if (!m_device || !m_mainTarget) return;

    // 第三个参数传空：先接新 HDR resolve 视图，链输出视图的收尾交给
    // rewireMainTargetChainInput()（与 applyViewportSize 同一理由）。
    m_mainTarget->apply(m_swapchain->views(), m_swapchain->extent(), {});

    m_hdrTarget = m_mainTarget->hdr();
    m_post = m_mainTarget->post();
    m_sampleCount = m_hdrTarget->samples();

    const VkExtent2D scene = m_hdrTarget->extent();
    m_lighting->recreate(scene.width, scene.height);
    recreateScreenSpace();
    rewireMainTargetChainInput();
    writeGlobalDescriptors();
    m_mainTarget->refreshTextures();

    VK_LOG_INFO("DRS render size -> %ux%u (scale %.3f)", scene.width,
                scene.height,
                static_cast<double>(m_post ? m_post->renderScale() : 1.0f));
}

// 全屏三角形 / 3D 管线共用的描述符与推常量设置
static void fillForwardPipelineDesc(rhi::PipelineDesc& desc,
                                    render::HdrTarget& hdr,
                                    VkDescriptorSetLayout globalSet,
                                    VkDescriptorSetLayout texSet,
                                    bool instancing,
                                    bool mdi = false) {
    // 顶点着色器三选一（三条路径的**顶点变换数学必须逐位一致**）：
    //   mdi        —— 结构化实例记录（binding 15），R2-2
    //   instancing —— 裸 model 表（binding 13）
    //   基线       —— push.model
    // 深度预通道与前向必须来自同一条路径，否则深度与着色的顶点变换不同，
    // 浮点误差会让 early-Z 的深度对不上。
    desc.vertSpv = vkutil::readFile(resolveShaderPath(
        mdi ? "pbr.mdi.vert.spv"
            : (instancing ? "pbr.inst.vert.spv" : "pbr.vert.spv")));
    // ⚠ 这里**故意不读**片元着色器。
    // 片元阶段由关键字决定：每个变体读自己那份 pbr.k<掩码>.frag.spv
    // （见 VariantPipelines::get）。单体 pbr.frag.spv 已经不存在了 ——
    // 曾经在这里读它，结果是启动即 "Failed to open file: pbr.frag.spv"。
    desc.vertexBindings.push_back(assets::Vertex::bindingDescription());
    desc.vertexAttributes = assets::Vertex::attributeDescriptions();
    // set 0 = FrameUBO + 阴影图 + 灯数据，
    // set 1..7 = albedo / normal / orm / roughness / metallic / emissive / height
    desc.setLayouts = {globalSet, texSet, texSet, texSet, texSet,
                       texSet,    texSet, texSet};
    desc.pushConstant.stageFlags =
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    desc.pushConstant.offset = 0;
    desc.pushConstant.size = sizeof(render::PushConstants);
    desc.renderPass = hdr.renderPass();
    desc.samples = hdr.samples();
    desc.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
}

void Renderer::createPipelines() {
    // #472：草管线借的是本次重建出来的 forward layout，旧句柄会随
    // VariantPipelines::clear 一起失效 —— 丢掉它，下一帧有草时懒重建。
    m_grass.reset();
    // ---- 深度预通道：写深度 + 几何缓冲（法线 / 线性距离）----
    // 顶点着色器**复用 pbr.vert**，保证与主 Pass 的顶点变换逐位一致
    // （否则主 Pass 的 LESS_OR_EQUAL 会因浮点误差出现深度闪烁）。
    //
    // 走 SingleSpv：所有掩码共用 depth_only.frag.spv，只有固定状态随
    // 掩码变。它不做光照，ALPHA_BLEND / NORMAL_MAP 对它没有意义，
    // 所以 stateMask 只留 DOUBLE_SIDED（双面材质要两面都写深度，否则
    // 从背面看向双面板时预通道留不下深度、主 Pass 的 early-Z 白铺）。
    {
        rhi::PipelineDesc desc;
        // 深度预通道的顶点阶段与前向**必须同一份**（instancing 同开同关），
        // 否则两条路径的顶点变换不一致，early-Z 会因浮点误差闪烁。
        desc.vertSpv = vkutil::readFile(resolveShaderPath(
            m_instancingEnabled ? "pbr.inst.vert.spv" : "pbr.vert.spv"));
        desc.fragSpv =
            vkutil::readFile(resolveShaderPath("depth_only.frag.spv"));
        desc.vertexBindings.push_back(assets::Vertex::bindingDescription());
        desc.vertexAttributes = assets::Vertex::attributeDescriptions();
        desc.setLayouts = {m_globalSetLayout};
        // ⚠ 阶段位从 VERTEX 扩到 VERTEX | FRAGMENT（2026-11-05）：选中描边
        //   要读 push.pbr.x 决定几何缓冲 alpha 的正负（见 depth_only.frag）。
        //   范围一改，下面所有 vkCmdPushConstants 的 stageFlags 也必须跟着
        //   覆盖这两个阶段，否则刷 VUID-vkCmdPushConstants-offset-01795。
        desc.pushConstant.stageFlags =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        desc.pushConstant.offset = 0;
        desc.pushConstant.size = sizeof(PushConstants);
        desc.renderPass = m_hdrTarget->depthPrePass();
        desc.samples = m_hdrTarget->samples();
        // 2026-10-25：从 depth-only 变成"深度 + 几何缓冲"（描边用）。
        // 颜色附件只有一个、**不开混合** —— 几何数据（法线 / 线性距离）
        // 必须原样落盘，混一下就意味着"法线 = 前后两个表面法线的平均"，
        // 边缘检测会检不出来。
        desc.colorAttachmentCount = 1;
        desc.depthTest = true;
        desc.depthWrite = true;
        desc.cullMode = VK_CULL_MODE_BACK_BIT;  // 基线；掩码 1 会改成 NONE
        desc.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        m_depthPrePipelines.init(*m_device, desc, "depth_only.frag.spv",
                                 render::ShaderPermutation::SingleSpv,
                                 render::kKeywordDoubleSided);
    }

    // ---- 前向不透明 / 透明：一族变体，按关键字掩码惰性创建 ----
    // 过去这里是 4 条手写管线 + 后面三处 if 阶梯；现在只有一份"基线描述"，
    // 掩码负责两件事：
    //   · 换 .spv（NORMAL_MAP 少一次采样 + cotangent frame，
    //     DOUBLE_SIDED 多一次 gl_FrontFacing 法线翻转）
    //   · 改固定状态（DOUBLE_SIDED → cullMode=NONE，
    //     ALPHA_BLEND → blendEnable=true + depthWrite=false）
    // 见 VariantPipelines::applyKeywordState。
    //
    // 基线仍是"不透明 + 背面剔除 + 写深度"：掩码 0 编出来的结果与引入
    // 关键字之前逐像素一致（pbr.frag 里三个宏默认都是 0）。
    //
    // depthWrite 基线保持 true：深度预通道已经写过同样的值，重写一次代价
    // 极小，但换来"关掉深度预通道也完全正确" —— 不必为开关维护两套管线。
    {
        rhi::PipelineDesc desc;
        fillForwardPipelineDesc(desc, *m_hdrTarget, m_globalSetLayout,
                                pipelineTexSetLayout(), m_instancingEnabled,
                                m_mdiEnabled);
        desc.cullMode = VK_CULL_MODE_BACK_BIT;
        // bindless（R2-3）：片元换成 pbr.bindless.frag 一族
        // —— set 1 的布局变了（纹理数组 + 页表），着色器必须跟着变；
        // 顶点着色器不动（它从不采样材质贴图，所以 pbr.vert /
        // pbr.inst.vert / pbr.mdi.vert 三份都原样复用）。
        m_forwardPipelines.init(
            *m_device, desc,
            m_bindlessEnabled ? "pbr.bindless.frag" : "pbr.frag",
            render::ShaderPermutation::PerMask,
            render::kKeywordDoubleSided | render::kKeywordAlphaBlend |
                render::kKeywordOverlay);
    }

    // ---- 地形（W4-2）：独立管线 + 自己的 set 1 ----
    // 与主前向**共用 set 0 与 push 范围**（见 TerrainPass.h 的文件头）：
    // 这样它能在前向 Pass 内直接录制，不需要重绑 set 0，也不会把
    // 描述符状态打断（VUID-...-08600）。
    // 采样数/RenderPass 变了只重建管线，地形实例的缓冲与纹理不动。
    if (!m_terrain) {
        m_terrain = std::make_unique<render::TerrainPass>();
        render::TerrainPass::InitInfo ti;
        ti.device = m_device.get();
        ti.cmdPool = m_commandPool.get();
        ti.globalSetLayout = m_globalSetLayout;
        ti.renderPass = m_hdrTarget->renderPass();
        ti.samples = m_hdrTarget->samples();
        m_terrain->init(ti);
    } else {
        m_terrain->recreatePipeline(m_hdrTarget->renderPass(),
                                    m_hdrTarget->samples());
    }

    // ---- 水面（2026-10-21）：独立 RenderPass ----
    // 不复用 HdrTarget 的 render pass：它要采样"本帧画完的场景颜色"，
    // 见 render/WaterPass.h 的文件头。这里只负责把**目标视图**给它：
    //   · 写进去的是 resolve 图（单采样 HDR）
    //   · 读的是可采样深度图（多采样时是 sampler2DMS）
    if (!m_water) {
        m_water = std::make_unique<render::WaterPass>();
        render::WaterPass::InitInfo wi;
        wi.device = m_device.get();
        wi.cmdPool = m_commandPool.get();
        wi.globalSetLayout = m_globalSetLayout;
        wi.colorFormat = render::HdrTarget::kColorFormat;
        wi.framesInFlight = m_hdrTarget->framesInFlight();
        m_water->init(wi);
    }
    if (m_water && m_water->ready()) {
        std::vector<VkImageView> colors;
        std::vector<VkImageView> depths;
        const uint32_t n = m_hdrTarget->framesInFlight();
        colors.reserve(n);
        depths.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            colors.push_back(m_hdrTarget->colorView(i));
            depths.push_back(m_hdrTarget->depthSampledView(i));
        }
        m_water->setTargets(m_hdrTarget->extent(), m_hdrTarget->samples(),
                            colors, depths);
    }

    // ---- 调试视图模式管线（R0-2）：Wireframe / Overdraw ----
    // 两者都复用前向变体的"基线"片元（pbr.k0）：调试模式下的输出是
    // viewModeParams 分支里的固定色，材质差异只剩顶点变换与贴图绑定
    // （drawMesh 照常写描述符，shader 不采样也不报错）。
    // ⚠ sharedLayout 必须给：管线中途换绑会打断 set 0（VUID-...-08600，
    // 见栅格/天空管线的注释）。放在 forward 变体 init 之后取，保证
    // setSampleCount 重建后拿到的永远是新 layout。
    {
        VkPhysicalDeviceFeatures feats{};
        vkGetPhysicalDeviceFeatures(m_device->physical(), &feats);
        m_fillModeNonSolid = feats.fillModeNonSolid == VK_TRUE;
        m_wireframePipeline.reset();
        m_overdrawPipeline.reset();
        if (m_fillModeNonSolid) {
            rhi::PipelineDesc wf;
            fillForwardPipelineDesc(wf, *m_hdrTarget, m_globalSetLayout,
                                    pipelineTexSetLayout(), m_instancingEnabled,
                                    m_mdiEnabled);
            // 基线片元同样要跟 bindless 走：它的 layout 里 set 1 是
            // 纹理数组，非 bindless 的那份 pbr.k0 会声明 6 个独立采样器
            // 而与布局对不上（管线创建报 VUID-...-07987/07988）。
            wf.fragSpv = vkutil::readFile(resolveShaderPath(
                m_bindlessEnabled ? "pbr.bindless.k0.frag.spv"
                                  : "pbr.k0.frag.spv"));
            wf.sharedLayout = m_forwardPipelines.layout();
            wf.polygonMode = VK_POLYGON_MODE_LINE;
            // 深度预通道写的是 FILL 的深度，线框边线的深度与之几乎相同，
            // LESS 判定会闪烁 —— 干脆不测深度，透视看全部边线。
            wf.depthTest = false;
            wf.depthWrite = false;
            m_wireframePipeline =
                std::make_unique<rhi::Pipeline>(*m_device, wf);

            // Overdraw：additive 混合（ONE/ONE），同样不测不写深度 ——
            // 要看的就是"提交了多少层三角形"，深度剔除会把答案藏起来。
            rhi::PipelineDesc od = wf;
            od.polygonMode = VK_POLYGON_MODE_FILL;
            od.blendEnable = true;
            od.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            od.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            od.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            od.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            m_overdrawPipeline = std::make_unique<rhi::Pipeline>(*m_device,
                                                                 od);
        }
        VK_LOG_INFO("VIEW-MODE wireframe=%s",
                    m_fillModeNonSolid ? "available" :
                                         "unsupported (fillModeNonSolid off)");
        // env 预设了 wireframe 但设备不支持 → 回退 Lit（init 尾部的
        // VIEW-MODE init 行打的是回退后的最终值）
        if (m_viewMode == ViewMode::Wireframe && !m_fillModeNonSolid) {
            m_viewMode = ViewMode::Lit;
        }
    }

    // ---- 地平面参考栅格（编辑器视口）----
    // 与其它管线不同的三点：
    //   ① 没有顶点缓冲（顶点在 VS 里由 gl_VertexIndex 现算）—— 顶点布局留空
    //   ② 用 TRIANGLE_STRIP 画 4 个顶点
    //   ③ 推常量实际只写 48 字节（GridPushConstants），但**布局必须声明
    //      与主前向管线一模一样的 112 字节 range**，理由见下。
    // 描述符布局仍然给满 set 0..6：管线自己不声明 set 1..6，但命令缓冲里
    // 那些 set 还绑着（上一个 draw 留下的），布局里留着最省事也最保险。
    // bindless 打开时这一串 set 1..6 都是**同一份**"纹理数组 + 页表"布局
    // （ts 变量）—— 名字里有 6 个槽位，实际只有一份 layout 对象。
    // depthWrite=false —— 它只是层参考，不能挡住后面的透明物体。
    // cullMode=none —— 从地板下方往上看时也要可见。
    //
    // ⚠ push constant range 为什么不能缩成 48：Vulkan 的"管线布局兼容"
    // 判定把 **push constant range 的范围与阶段** 也算在内。set 0 是整个
    // Pass 一次性绑定的（见 recordFrame 开头），中间若出现一次与它不兼容
    // 的 vkCmdBindDescriptorSets，Vulkan 就认为 set 0 被"打断"了，
    // 后面所有 draw 都会报 VUID-...-08600。所以栅格的推常量 range 必须
    // 与主前向管线**逐字段相同**（offset 0 / size 112 / VERTEX|FRAGMENT），
    // 这样两者的 layout 对 set 0 天然兼容，不用重绑、也不会有副作用。
    // 声明 112 而只推 48 是合法的：着色器静态用到的 [0,48) 落在 range 内。
    {
        const VkDescriptorSetLayout ts = pipelineTexSetLayout();
        rhi::PipelineDesc desc;
        desc.vertSpv = vkutil::readFile(resolveShaderPath("grid.vert.spv"));
        desc.fragSpv = vkutil::readFile(resolveShaderPath("grid.frag.spv"));
        desc.setLayouts = {m_globalSetLayout, ts, ts, ts, ts, ts, ts, ts};
        desc.pushConstant.stageFlags =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        desc.pushConstant.offset = 0;
        desc.pushConstant.size = sizeof(PushConstants);  // 112，故意与主管线一致
        desc.renderPass = m_hdrTarget->renderPass();
        desc.samples = m_hdrTarget->samples();
        desc.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        desc.depthTest = true;
        desc.depthWrite = false;
        desc.blendEnable = true;
        desc.cullMode = VK_CULL_MODE_NONE;
        m_gridPipeline = std::make_unique<rhi::Pipeline>(*m_device, desc);
    }

    // ---- 天空盒背景（全屏三角形 3 顶点，无顶点缓冲）----
    // 与栅格管线受同一条约束：set 布局与推常量范围必须与主前向管线
    // **逐字段一致**。set 0 是整个 Pass 一次性绑定的，中途出现一个不
    // 兼容的 layout 会让后面所有 draw 报 VUID-...-08600（详见上面栅格
    // 那段）。所以这里照样声明 7 个 set（bindless 时 set 1..6 是同一份
    // 布局）+ 128 字节推常量，尽管 sky.vert 既不读贴图也不读推常量。
    //
    // depthTest / depthWrite 都关：
    //   · 不测深度 → 背景一定画得出来，不受深度预通道结果影响
    //   · 不写深度 → 后面几何的 early-Z 仍然吃深度预通道的成果
    {
        const VkDescriptorSetLayout ts = pipelineTexSetLayout();
        rhi::PipelineDesc desc;
        desc.vertSpv = vkutil::readFile(resolveShaderPath("sky.vert.spv"));
        desc.fragSpv = vkutil::readFile(resolveShaderPath("sky.frag.spv"));
        desc.setLayouts = {m_globalSetLayout, ts, ts, ts, ts, ts, ts, ts};
        desc.pushConstant.stageFlags =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        desc.pushConstant.offset = 0;
        // ⚠ 2026-12-11 踩过的坑：天空参数加到 144 字节后，验证层把
        // 前向 pass 绑好的 set 0 判成"被 disturb"（VUID-vkCmdDraw-None-08600
        // / "set 0 ... disturbed by a previous call"）—— 天空管线与主前向
        // 的 push 范围不一致时，绑定状态直接失效。范围必须**逐字节相同**。
        // 所以大气散射那四个数改走 FrameUBO（见 RenderTypes.h 的 skyAtmo）。
        desc.pushConstant.size = sizeof(PushConstants);  // 128，与主管线一致
        desc.renderPass = m_hdrTarget->renderPass();
        desc.samples = m_hdrTarget->samples();
        desc.depthTest = false;
        desc.depthWrite = false;
        desc.cullMode = VK_CULL_MODE_NONE;
        m_pipelineSky = std::make_unique<rhi::Pipeline>(*m_device, desc);
    }
}

void Renderer::createFrameResources() {
    m_frames.resize(MAX_FRAMES_IN_FLIGHT);

    auto cmds = m_commandPool->allocate(MAX_FRAMES_IN_FLIGHT);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        auto& f = m_frames[i];
        f.commandBuffer = cmds[i];

        VkFenceCreateInfo fenceCI{};
        fenceCI.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fenceCI.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VK_CHECK(vkCreateFence(m_device->get(), &fenceCI, nullptr,
                               &f.inFlightFence));

        VkSemaphoreCreateInfo semCI{};
        semCI.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_CHECK(vkCreateSemaphore(m_device->get(), &semCI, nullptr,
                                   &f.imageAvailable));

        f.globalUBO = std::make_unique<rhi::Buffer>(
            *m_device, sizeof(FrameUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        f.uboMapped = f.globalUBO->map();

        // 骨骼矩阵 SSBO：初始 4096 个 mat4（256 KB），不够时 updateSkinning
        // 里按需重建。HOST_VISIBLE + 持久映射。
        //
        // ⚠ 这个常数必须覆盖 **2 × Σ(角色骨数)**，不是 1 倍（2026-11-06 实测）：
        //   `updateSkinning` 每帧被调用两次 —— 主场景一次（`resetSkinning=true`，
        //   偏移归零）、离屏目标一次（`false`，偏移**累加**）。第二次的
        //   `capNeed` 是 `Σjoints + Σjoints`。
        //   原来写 256，而引擎自带角色的 alicia 是 **128 根骨** → 128+128 = 256，
        //   恰好不触发 `>`；一旦骨数变成 141（UE5 Mannequin 重定向后的值）
        //   就是 282 → 当场扩容 → 扩容里 `writeGlobalDescriptors()` 在
        //   **录制中途**重写描述符，validation 报 "descriptorSet is in use by
        //   VkCommandBuffer"，之后整帧的命令缓冲进入 invalid state、画面全黑。
        //   所以这不是"调大一点的性能选择"，是**正确性下限**：4096 够 14 个
        //   141 骨的角色同时在场景里。
        // ⚠ 扩容路径本身仍然只适用于"帧边界之外"：它会把所有 frame slot 的
        //   描述符一起重写，包括 GPU 上还在跑的那些。真要根治得把扩容挪到
        //   录制之前。这里先把它压到不会触发的量级。
        const uint32_t kInitialJoints = 4096;
        f.jointMatrices = std::make_unique<rhi::Buffer>(
            *m_device, kInitialJoints * sizeof(glm::mat4),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        f.jointMapped = f.jointMatrices->map();
        f.jointCapacity = kInitialJoints;

        // 局部光源阴影矩阵 SSBO（set 0 binding 11）：固定 kMaxLocalShadowLayers
        // 条 LightShadowRecord，容量恒定，常驻映射。
        f.lightShadows = std::make_unique<rhi::Buffer>(
            *m_device,
            render::kMaxLocalShadowLayers * sizeof(render::LightShadowRecord),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        f.lightShadowsMapped = f.lightShadows->map();

        // 每实例 model SSBO（set 0 binding 13）：初始 256 个实例，不够时
        // buildOpaqueBatches 里按需重建（照 jointMatrices 的模式）。
        const uint32_t kInitialInstances = 256;
        f.instanceModels = std::make_unique<rhi::Buffer>(
            *m_device, kInitialInstances * sizeof(render::InstanceData),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        f.instanceMapped = f.instanceModels->map();
        f.instanceCapacity = kInitialInstances;

        // ---- GPU 形变的三块 SSBO（§15）----
        //
        // **固定容量、永不重建**（见 FrameResources.h 里的说明：扩容换
        // buffer 会打穿"主视口已录制、预览还在追加"的那一帧）。
        // 容量依据写在常量上：24 MB delta / 4 MB 权重 / 8192 槽。
        const std::uint32_t kMorphDeltaCap = 24u * 1024u * 1024u / 32u;
        const std::uint32_t kMorphWeightCap = 4u * 1024u * 1024u / 4u;
        const std::uint32_t kMorphSlotCap = 8192u;
        f.morphDeltas = std::make_unique<rhi::Buffer>(
            *m_device, static_cast<VkDeviceSize>(kMorphDeltaCap) * 32u,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        f.morphDeltasMapped = f.morphDeltas->map();
        f.morphDeltaCapacity = kMorphDeltaCap;
        f.morphWeights = std::make_unique<rhi::Buffer>(
            *m_device, static_cast<VkDeviceSize>(kMorphWeightCap) * 4u,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        f.morphWeightsMapped = f.morphWeights->map();
        f.morphWeightCapacity = kMorphWeightCap;
        f.morphSlots = std::make_unique<rhi::Buffer>(
            *m_device, static_cast<VkDeviceSize>(kMorphSlotCap) *
                           sizeof(render::MorphInstance),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        f.morphSlotsMapped = f.morphSlots->map();
        f.morphSlotCapacity = kMorphSlotCap;
        // 全零：`deltaBase = weightBase = targetCount = 0` 表示"没有形变"，
        // 着色器对 targetCount == 0 的实例一个 delta 都不读。
        std::memset(f.morphSlotsMapped, 0,
                    static_cast<std::size_t>(kMorphSlotCap) *
                        sizeof(render::MorphInstance));
        std::memset(f.morphDeltasMapped, 0,
                    static_cast<std::size_t>(kMorphDeltaCap) * 32u);
        std::memset(f.morphWeightsMapped, 0,
                    static_cast<std::size_t>(kMorphWeightCap) * 4u);

        f.globalUBOSet = m_descriptors->allocate(m_globalSetLayout);
    }
}

uint32_t Renderer::uploadGraphProgram(
    const std::vector<render::GpuGraphInstr>& instr, const char* sign) {
    if (!m_graphPrograms) return 0;
    return m_graphPrograms->upload(instr, sign);
}

uint32_t Renderer::bindGraphToMaterial(
    const assets::Material* mat,
    const materialgraph::MaterialGraph& graph, uint32_t mask) {
    if (!mat || !m_graphPrograms || !m_bindless) return 0;
    materialgraph::MGProgram prog;
    if (!materialgraph::compileGraphToProgram(graph, prog, nullptr)) return 0;
    if (prog.instr.empty()) return 0;

    // MGInstr 与 GpuGraphInstr 逐字节同构（GraphProgramStore.h 的 static_assert）。
    std::vector<render::GpuGraphInstr> gpu(prog.instr.size());
    std::memcpy(gpu.data(), prog.instr.data(),
                prog.instr.size() * sizeof(render::GpuGraphInstr));
    const std::string sign = materialgraph::graphDigestHex(graph);
    const uint32_t slot = m_graphPrograms->upload(gpu, sign.c_str());
    if (slot == 0) return 0;
    // upload 返回起始下标+1；页表 graph.x 要的是下标（0-based）。
    m_bindless->setMaterialGraph(mat, slot - 1,
                                 static_cast<uint32_t>(prog.instr.size()), mask);
    return slot;
}

uint32_t Renderer::setActiveGraphProgram(
    const materialgraph::MaterialGraph& graph, uint32_t mask) {
    if (!m_graphPrograms || !m_bindless) return 0;
    if (graph.nodes.empty()) { clearActiveGraphProgram(); return 0; }
    materialgraph::MGProgram prog;
    if (!materialgraph::compileGraphToProgram(graph, prog, nullptr) ||
        prog.instr.empty()) return 0;

    std::vector<render::GpuGraphInstr> gpu(prog.instr.size());
    std::memcpy(gpu.data(), prog.instr.data(),
                prog.instr.size() * sizeof(render::GpuGraphInstr));
    const std::string sign = materialgraph::graphDigestHex(graph);
    const uint32_t slot = m_graphPrograms->upload(gpu, sign.c_str());
    if (slot == 0) return 0;
    m_bindless->setDefaultMaterialGraph(
        slot - 1, static_cast<uint32_t>(prog.instr.size()), mask);
    return slot;
}

void Renderer::clearActiveGraphProgram() {
    if (m_bindless) m_bindless->setDefaultMaterialGraph(0, 0, 0);
}

void Renderer::writeGlobalDescriptors() {
    for (uint32_t i = 0; i < m_frames.size(); ++i) {
        auto& f = m_frames[i];
        writeGlobalSet(f.globalUBOSet, i, f.globalUBO->get());
        // 各离屏目标的 set 0：与主链只差 binding 0（各自一台相机的 UBO）。
        for (auto& slot : f.offscreenUbos) {
            if (slot.set == VK_NULL_HANDLE || !slot.ubo) continue;
            writeGlobalSet(slot.set, i, slot.ubo->get());
        }
    }
}

// 给一个 set 0 写全部 15 个 binding。frameIndex 决定"每帧在途"的那批资源
// 用哪一份（阴影图 / 灯与簇 SSBO / 骨骼 / 局部阴影 / 实例 / SSAO 图）。
// ubo 只影响 binding 0 —— 这正是主链与离屏目标唯一的差别。
void Renderer::writeGlobalSet(VkDescriptorSet set, uint32_t frameIndex,
                              VkBuffer ubo, bool mainViewport) {
    if (set == VK_NULL_HANDLE) return;
    auto& f = m_frames[frameIndex];
    const uint32_t i = frameIndex;

    // binding 0：该 set 自己的相机 UBO
    m_descriptors->writeBuffer(set, 0, ubo, sizeof(FrameUBO));
    // binding 1：该帧对应的阴影贴图（深度图必须用 DEPTH_STENCIL_READ_ONLY）
    m_descriptors->writeTexture(
        set, 1, m_shadowPass->sampler(), m_shadowPass->view(i),
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);

    // binding 2/3/4：灯 / 簇 / 灯索引
    m_descriptors->writeBuffer(set, 2, m_lighting->lightsBuffer(i),
                               m_lighting->lightsBufferSize(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    m_descriptors->writeBuffer(set, 3, m_lighting->clustersBuffer(i),
                               m_lighting->clustersBufferSize(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    m_descriptors->writeBuffer(set, 4, m_lighting->lightIndicesBuffer(i),
                               m_lighting->lightIndicesBufferSize(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    // binding 5：遥测（只有 compute 用）
    m_descriptors->writeBuffer(set, 5, m_lighting->statsBuffer(i),
                               m_lighting->statsBufferSize(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    // binding 6：骨骼矩阵 SSBO（蒙皮网格，VERTEX 阶段）
    m_descriptors->writeBuffer(set, 6, f.jointMatrices->get(),
                               f.jointMatrices->size(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

    // binding 7..10：IBL 三件套 + 天空立方体。
    // 这几张图**所有帧共用**（init 时烘一次就不动了），所以每个
    // 帧的 set 写的是同一批视图 —— 描述符集本身必须按帧分开，
    // 因为 set 0 里还有每帧不同的 UBO / 阴影图 / SSBO。
    if (m_environment && m_environment->valid()) {
        m_descriptors->writeTexture(set, 7, m_environment->cubeSampler(),
                                    m_environment->irradianceView());
        m_descriptors->writeTexture(set, 8, m_environment->cubeSampler(),
                                    m_environment->prefilterView());
        m_descriptors->writeTexture(set, 9, m_environment->lutSampler(),
                                    m_environment->brdfLutView());
        m_descriptors->writeTexture(set, 10, m_environment->cubeSampler(),
                                    m_environment->skyView());
    } else {
        // 环境烘不出来也不该让整个管线失效：退回到缺省白/黑贴图，
        // 描述符始终有效，着色器那边由 envParams.x = 0 走旧路径。
        m_descriptors->writeTexture(set, 7, m_defaultWhite->sampler(),
                                    m_defaultWhite->view());
        m_descriptors->writeTexture(set, 8, m_defaultWhite->sampler(),
                                    m_defaultWhite->view());
        m_descriptors->writeTexture(set, 9, m_defaultWhite->sampler(),
                                    m_defaultWhite->view());
        m_descriptors->writeTexture(set, 10, m_defaultBlack->sampler(),
                                    m_defaultBlack->view());
    }

    // binding 11：局部光源阴影矩阵（逐层一条 LightShadowRecord）。
    // 每帧 in-flight 一块，因为它的内容每帧都会被 prepareLocalShadows 重写。
    m_descriptors->writeBuffer(set, 11, f.lightShadows->get(),
                               f.lightShadows->size(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

    // binding 12：局部光源阴影图。同样必须用 DEPTH_STENCIL_READ_ONLY
    // （depth-only attachment 写完后停在 READ_ONLY，采样侧不能按
    //  DEPTH_ATTACHMENT 声明，否则验证层报 layout 不匹配）。
    m_descriptors->writeTexture(
        set, 12, m_localShadowPass->sampler(), m_localShadowPass->view(i),
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);

    // binding 13：每实例 model 矩阵（instancing 合批）。扩容换了
    // buffer 对象时 writeGlobalDescriptors 会被重调，这里跟着刷新。
    m_descriptors->writeBuffer(set, 13, f.instanceModels->get(),
                               f.instanceModels->size(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

    // binding 25/26/27：GPU 形变（§15）。固定容量、永不重建 → 这三行
    // 只在 init 之后写一次，扩容路径不存在（这正是选"固定容量"的目的）。
    m_descriptors->writeBuffer(set, 25, f.morphDeltas->get(),
                               f.morphDeltas->size(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    m_descriptors->writeBuffer(set, 26, f.morphWeights->get(),
                               f.morphWeights->size(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    m_descriptors->writeBuffer(set, 27, f.morphSlots->get(),
                               f.morphSlots->size(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

    // binding 29/30/31：间接光探针体的三张 SH L1 3D 图（GI-P0）。
    // 未建 / 未烘时 view() 返回的是构造期建的 1×1×1 缺省图（永远有效），
    // 着色器那边由 giParams.x == 0 整段跳过。
    if (m_gi) {
        for (int c = 0; c < 3; ++c) {
            m_descriptors->writeTexture(set, 29 + c, m_gi->sampler(),
                                        m_gi->view(c));
        }
    }

    // binding 14：SSAO 遮蔽图。开关关着 / SSAO 未就绪时绑缺省
    // 白图 → 采样恒 1.0，pbr.frag 的环境光乘法逐位回到基线。
    if (m_ssao && m_ssao->ready() && m_screenSpace.ssao) {
        m_descriptors->writeTexture(set, 14, m_ssao->sampler(),
                                    m_ssao->resultView(i));
    } else {
        m_descriptors->writeTexture(set, 14, m_defaultWhite->sampler(),
                                    m_defaultWhite->view());
    }

    // binding 15：MDI 的紧凑化实例表（R2-2）。pbr.mdi.vert 从它取
    // world matrix 与 jointBase。缓冲是构造时一次分到底的，永不换对象。
    // MDI 关闭时它不被任何着色器读，但 layout 要求存在 → 退而绑
    // 实例表（binding 13 的同款缓冲），内容无所谓。
    {
        VkBuffer mdiInst =
            m_mdi ? m_mdi->instancesBuffer(i) : VK_NULL_HANDLE;
        if (mdiInst != VK_NULL_HANDLE) {
            m_descriptors->writeBuffer(set, 15, mdiInst, m_mdi->instancesSize(),
                                       VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        } else {
            m_descriptors->writeBuffer(set, 15, f.instanceModels->get(),
                                       f.instanceModels->size(),
                                       VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        }
    }

    // binding 16：Froxel 体积雾 3D 结果图（R3-2）。开启且就绪时绑本帧
    // 的雾图；否则绑 1×1×1 透明图 → 采样恒 (0,0,0,1)，合成逐位回基线。
    if (m_vfog && m_vfog->ready() && m_screenSpace.vfog) {
        m_descriptors->writeTexture(set, 16, m_vfog->sampler(),
                                    m_vfog->view(i),
                                    m_vfog->imageLayout());
    } else {
        m_descriptors->writeTexture(set, 16, m_vfog->neutralSampler(),
                                    m_vfog->neutralView());
    }

    // binding 17：逐灯修饰记录（R3-3）。每帧 in-flight 一块。
    m_descriptors->writeBuffer(set, 17, m_lighting->lightExtBuffer(i),
                               m_lighting->lightExtBufferSize(),
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);

    // binding 18：光源修饰纹理库（cookie + IES）。库是程序化生成的、
    // 生命周期与 Renderer 相同，永远有效；关闭时着色器按 enable 位跳过。
    if (m_lightTextures && m_lightTextures->valid()) {
        m_descriptors->writeTexture(set, 18, m_lightTextures->sampler(),
                                    m_lightTextures->view());
    }

    // binding 19：预积分皮肤散射 LUT（R4-2）。图在 init 时建好（加载
    // sss_lut.dds 或程序化兜底），生命周期与 Renderer 相同 → 永远有效。
    // **所有帧共用同一张图**（与 7..10 的 IBL 图同理），所以写的是同一个
    // 视图；描述符集按帧分开只是因为 set 0 里还有每帧不同的 UBO/阴影图。
    if (m_sssLut && m_sssLut->view() != VK_NULL_HANDLE) {
        m_descriptors->writeTexture(set, 19, m_sssLut->sampler(),
                                    m_sssLut->view());
    } else if (m_defaultWhite) {
        // 理论上到不了这里（createDefaultTextures 必建）；真到了也绝不
        // 留一个未写的 binding —— 未定义内容的内存会让验证层报错。
        m_descriptors->writeTexture(set, 19, m_defaultWhite->sampler(),
                                    m_defaultWhite->view());
    }

    // binding 20/21/22：延迟贴花的三张 DBuffer（R4-4）。
    // 只有**主视口**才接真图：DBuffer 是屏幕空间的、只有主视口那一份，
    // 离屏目标（预览 / 额外视角）的相机与分辨率都不同，采样它会把主视口
    // 的贴花按错误的 uv 糊上去 —— 干脆绑全透明图，即"离屏目标不渲染贴花"。
    const bool decalsOn = mainViewport && m_screenSpace.decals && m_decals &&
                          m_decals->ready();
    for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t binding = 20 + k;
        if (decalsOn) {
            m_descriptors->writeTexture(set, binding, m_decals->sampler(),
                                        m_decals->view(i, static_cast<int>(k)));
        } else {
            m_descriptors->writeTexture(
                set, binding, m_defaultTransparent->sampler(),
                m_defaultTransparent->view());
        }
    }

    // binding 23/24：反射探针（R5-1）。
    //   23 = 预过滤 cube array。未启用 / 未就绪时绑 1×1 的缺省全黑
    //        cube array —— probeParams.x == 0 时 pbr.frag 整段短路，内容
    //        根本读不到；但 binding 必须写，未写过的描述符是未定义行为。
    //   24 = 逐探针数据 SSBO。系统不存在时退而绑**实例表缓冲**
    //        （binding 13 的同款），与 binding 15 的兜底同一套路：
    //        layout 要求存在，实际访问由 shader 的 count 短路保证不发生。
    if (m_probes && m_probes->ready()) {
        m_descriptors->writeTexture(set, 23, m_probes->sampler(),
                                    m_probes->cubeArrayView());
        m_descriptors->writeBuffer(set, 24, m_probes->dataBuffer(i),
                                   m_probes->dataBufferSize(),
                                   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    } else {
        if (m_probes) {
            m_descriptors->writeTexture(set, 23, m_probes->fallbackSampler(),
                                        m_probes->fallbackView());
        } else if (m_defaultBlack) {
            m_descriptors->writeTexture(set, 23, m_defaultBlack->sampler(),
                                        m_defaultBlack->view());
        }
        m_descriptors->writeBuffer(set, 24, f.instanceModels->get(),
                                   f.instanceModels->size(),
                                   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    }

    // binding 28：材质图指令流 SSBO（P3/P4）。常驻、所有 set 0 共用同一份。
    // 系统没建起来时兜底绑实例表缓冲（graph.y=0 时 shader 不读它，
    // 与 binding 24 的兜底同一套路 —— 只求描述符有效）。
    if (m_graphPrograms && m_graphPrograms->buffer() != VK_NULL_HANDLE) {
        m_descriptors->writeBuffer(set, 28, m_graphPrograms->buffer(),
                                   m_graphPrograms->bufferBytes(),
                                   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    } else {
        m_descriptors->writeBuffer(set, 28, f.instanceModels->get(),
                                   f.instanceModels->size(),
                                   VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    }
}

// 懒建"某离屏目标本帧的相机 UBO 槽"。buffer 与 set 都只建一次，之后
// 复用；set 里除 binding 0 外的 14 个 binding 与主链完全相同，所以直接
// 用 writeGlobalSet 写一遍（含主链 set 一起刷，代价可以忽略 —— 这条路径
// 只在打开预览窗口 / 创建额外视角时走一次）。
FrameResources::OffscreenUbo& Renderer::ensureOffscreenUbo(uint32_t slot) {
    auto& frame = m_frames[m_currentFrame];
    if (frame.offscreenUbos.size() <= slot)
        frame.offscreenUbos.resize(slot + 1);

    FrameResources::OffscreenUbo& s = frame.offscreenUbos[slot];
    if (!s.ubo) {
        s.ubo = std::make_unique<rhi::Buffer>(
            *m_device, sizeof(FrameUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        s.mapped = s.ubo->map();
    }
    if (s.set == VK_NULL_HANDLE) {
        s.set = m_descriptors->allocate(m_globalSetLayout);
        // mainViewport=false：离屏目标不接 DBuffer（绑全透明图），
        // 理由见 writeGlobalSet 的说明。
        writeGlobalSet(s.set, m_currentFrame, s.ubo->get(), /*mainViewport=*/false);
    }
    return s;
}

void Renderer::createRenderFinishedSemaphores() {
    destroyRenderFinishedSemaphores();

    VkSemaphoreCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    m_renderFinished.resize(m_swapchain->imageCount(), VK_NULL_HANDLE);
    for (auto& sem : m_renderFinished) {
        VK_CHECK(vkCreateSemaphore(m_device->get(), &ci, nullptr, &sem));
    }
}

void Renderer::destroyRenderFinishedSemaphores() {
    if (!m_device) return;
    for (auto sem : m_renderFinished) {
        if (sem != VK_NULL_HANDLE)
            vkDestroySemaphore(m_device->get(), sem, nullptr);
    }
    m_renderFinished.clear();
}

const char* Renderer::viewModeName(ViewMode m) {
    switch (m) {
        case ViewMode::Unlit: return "unlit";
        case ViewMode::Normal: return "normal";
        case ViewMode::Roughness: return "roughness";
        case ViewMode::Metallic: return "metallic";
        case ViewMode::Wireframe: return "wireframe";
        case ViewMode::Overdraw: return "overdraw";
        case ViewMode::LightComplexity: return "light_complexity";
        case ViewMode::Lit: break;
    }
    return "lit";
}

void Renderer::setViewMode(ViewMode m) {
    if (m == ViewMode::Wireframe && !m_fillModeNonSolid) {
        // 设备不支持 LINE 光栅 → 回退 Lit（UI 下拉仍显示，画面回到基线
        // —— 比"什么都不发生"更容易发现异常）。
        m = ViewMode::Lit;
    }
    if (m == m_viewMode) return;
    m_viewMode = m;
    VK_LOG_INFO("VIEW-MODE mode=%s", viewModeName(m));
}

// Wireframe/Overdraw 模式下前向几何改走的管线；其余模式返回 null
// （着色器分支，管线与变体族共用）。
rhi::Pipeline* Renderer::viewModeDebugPipeline() {
    if (m_viewMode == ViewMode::Wireframe) return m_wireframePipeline.get();
    if (m_viewMode == ViewMode::Overdraw) return m_overdrawPipeline.get();
    return nullptr;
}

void Renderer::setSampleCount(VkSampleCountFlagBits samples) {
    if (samples == m_sampleCount) return;
    if (!m_mainTarget) return;

    m_device->waitIdle();
    m_sampleCount = samples;

    // HdrTarget 的 RenderPass 与附件采样数、以及所有前向管线的
    // rasterizationSamples 都绑在一起 —— 只能整组重建。采样数交给
    // 0 号目标，尺寸不变（apply 会因为 dirty 重建 HdrTarget + Post）。
    // 第三个参数同理传空（见 applyViewportSize 的说明）。
    m_mainTarget->setSampleCount(samples);
    m_mainTarget->apply(m_swapchain->views(), m_swapchain->extent(), {});
    m_hdrTarget = m_mainTarget->hdr();
    m_post = m_mainTarget->post();
    m_sampleCount = m_hdrTarget->samples();  // 可能被设备降档

    createPipelines();

    // HdrTarget 整个换新 → 深度视图全换，SSAO/FrameGraph 重建 + 重喂
    recreateScreenSpace();
    rewireMainTargetChainInput();

    // SSAO 的 R8 图重建 → binding 14 里的 resultView 句柄已换，必须刷新
    writeGlobalDescriptors();
    m_mainTarget->refreshTextures();

    VK_LOG_INFO("MSAA sample count -> %ux", static_cast<unsigned>(m_sampleCount));
}

// bindless 的运行时开关（编辑器勾选框；验证脚本走 MYVK_BINDLESS env）。
//
// 为什么不能像 MDI 那样只翻一个 bool：bindless 改的是**描述符布局**与
// 片元 .spv，两者都被烘进 VkPipeline 里 —— 翻 bool 而不重建管线会立刻
// 触发 VUID-...-07987（layout 与着色器声明对不上）。所以这里走
// setSampleCount 那套：waitIdle → 换资源 → createPipelines。
void Renderer::setBindlessEnabled(bool on) {
    if (on == m_bindlessEnabled) return;
    if (on && !m_device->supportsBindless()) {
        VK_LOG_WARN("Bindless: device lacks descriptor indexing, cannot enable");
        return;
    }

    m_device->waitIdle();

    if (on) {
        m_bindless = std::make_unique<render::BindlessTextures>();
        if (!m_bindless->init(*m_device, MAX_FRAMES_IN_FLIGHT)) {
            m_bindless.reset();
            VK_LOG_WARN("Bindless: init failed, staying OFF");
            return;
        }
        const uint32_t iWhite = m_bindless->textureIndex(*m_defaultWhite);
        const uint32_t iFlat = m_bindless->textureIndex(*m_defaultFlatNormal);
        const uint32_t iBlack = m_bindless->textureIndex(*m_defaultBlack);
        m_bindless->setDefaults(iWhite, iFlat, iBlack);
    } else {
        // 池与 layout 一起放掉（waitIdle 已保证没有在途引用）
        m_bindless.reset();
    }

    m_bindlessEnabled = on;
    createPipelines();
    VK_LOG_INFO("BINDLESS-COMBO bindless=%d", on ? 1 : 0);
}

// ---------------------------------------------------------------- shader 热重载

void Renderer::watchShaderFiles() {
    // 监听名单 = createPipelines() 与 PostProcess 能重建的全部：
    //   · pbr 主族（顶点 + 8 个关键字变体）、深度预通道、栅格、天空
    //     → createPipelines() 重跑（waitIdle 后整组重建 + 变体缓存清空）
    //   · fullscreen/bloom/post/fxaa → PostProcess::recreate
    //     （rebuildPostChains，主链 + 预览链一起）
    // 不在名单里的：shadow/cluster/IBL compute（各自的 Pass 类持有管线，
    // 没有现成的重建入口 —— 需要时给对应类加一个 recreate 再注册进来）。
    m_shaderReload.watch("pbr.vert.spv");
    if (m_instancingEnabled) m_shaderReload.watch("pbr.inst.vert.spv");
    // 遍历全部掩码而不是"白名单"：C++ 侧不持有白名单（它是 CMake 的维度
    // 声明生成的，见 CMakeLists.txt 的 collect_variants），这里多注册的
    // 那些路径不存在 —— ShaderHotReload 对不存在的文件只是 stat 失败后
    // 跳过，0.25s 一轮，代价可忽略。反过来说：如果只注册"当前编译出来的"
    // 那批，一旦 CMake 里加了新模型、而这里还没重跑 configure，热重载就会
    // 漏听新文件 —— 多听几个空路径比漏听安全。
    for (uint32_t m = 0; m <= render::kKeywordAll; ++m)
        m_shaderReload.watch(render::variantShaderFile("pbr.frag", m));
    // bindless 那一族（R2-3）同样要听：热重载重建的入口是同一个
    // createPipelines()，而它按 m_bindlessEnabled 选 fragBaseName ——
    // 改了 pbr.frag 后两族 .spv 都会被 CMake 重编，监听哪个都指向同一次重建。
    for (uint32_t m = 0; m <= render::kKeywordAll; ++m)
        m_shaderReload.watch(render::variantShaderFile("pbr.bindless.frag", m));
    m_shaderReload.watch("depth_only.frag.spv");
    m_shaderReload.watch("grid.vert.spv");
    m_shaderReload.watch("grid.frag.spv");
    m_shaderReload.watch("sky.vert.spv");
    m_shaderReload.watch("sky.frag.spv");
    // #472 草：改动触发 createPipelines() → m_grass.reset() → 下一帧重建。
    m_shaderReload.watch("grass.vert.spv");
    m_shaderReload.watch("grass.frag.spv");
    // 草的阴影管线（P2）：同一个重建入口。漏听的话改了 grass.shadow.vert
    // 之后草影仍是旧公式 —— 与"树摆而影子不摆"同一类静默故障。
    m_shaderReload.watch("grass.shadow.vert.spv");
    m_shaderReload.watch("fullscreen.vert.spv");
    m_shaderReload.watch("bloom_bright.frag.spv");
    m_shaderReload.watch("bloom_blur.frag.spv");
    m_shaderReload.watch("post.frag.spv");
    m_shaderReload.watch("fxaa.frag.spv");
    // 屏幕空间效果（SSAO / FrameGraph 链）：单采样 + MSAA 双形态都要听。
    // dirty 命中它们时 pollShaderReload 会重跑两个模块的 createPipelines
    //（只重建管线，图与描述符不动 —— 最轻的路径）。
    m_shaderReload.watch("ssao.frag.spv");
    m_shaderReload.watch("ssao.msaa.frag.spv");
    m_shaderReload.watch("ssao_blur.frag.spv");
    m_shaderReload.watch("ssao_blur.msaa.frag.spv");
    m_shaderReload.watch("fg_ssgi.frag.spv");
    m_shaderReload.watch("fg_ssgi.msaa.frag.spv");
    m_shaderReload.watch("fg_ssr.frag.spv");
    m_shaderReload.watch("fg_ssr.msaa.frag.spv");
    m_shaderReload.watch("fg_godrays.frag.spv");
    m_shaderReload.watch("fg_godrays.msaa.frag.spv");
    // 相机效果（景深 / 运动模糊）：同一条 FrameGraph 链上的最后两个 pass。
    // 单独列出（而不是靠 "fg_" 前缀兜底）是为了让"监听名单 = 能重建的全部"
    // 这条约定在源码里一眼可见。
    m_shaderReload.watch("fg_dof.frag.spv");
    m_shaderReload.watch("fg_dof.msaa.frag.spv");
    m_shaderReload.watch("fg_motionblur.frag.spv");
    m_shaderReload.watch("fg_motionblur.msaa.frag.spv");
}

void Renderer::forceShaderReloadScan() {
    // pollShaderReload 的节流是 `if (++tick < 15) return;` —— 把 tick 顶到
    // 阈值上，下一帧那次 ++ 就会越过它、立刻扫一轮。见头文件里的说明。
    m_shaderReloadTick = 15;
    VK_LOG_INFO("SHADER-RELOAD forced by editor (Build menu)");
}

void Renderer::pollShaderReload() {
    // 默认开：热重载是开发工作流的一部分（对齐脚本热重载"常开无开关"）。
    // 像素级回归需要画面绝对稳定时设 MYVK_SHADER_HOTRELOAD=0 —— 本项目
    // 的回归用例都不改 .spv，开着也不影响它们，但显式可关更保险。
    static const bool enabled = envBool("MYVK_SHADER_HOTRELOAD", true);
    if (!enabled) return;

    if (++m_shaderReloadTick < 15) return;  // 60fps ≈ 0.25s 一轮
    m_shaderReloadTick = 0;

    if (m_shaderReload.poll() == 0) return;
    const std::vector<std::string>& dirty = m_shaderReload.dirty();
    std::string names;
    for (size_t i = 0; i < dirty.size(); ++i) {
        if (!names.empty()) names += ", ";
        names += dirty[i];
    }

    // 重建时机：GPU 上的命令必须全部跑完 —— 旧管线/布局即将销毁。
    // 照 setSampleCount 的先例 waitIdle。变体族 init() 会清惰性缓存，
    // 下一帧 get() 按需从磁盘重读 —— 新 .spv 自然生效（SingleSpv 与
    // PerMask 两条路径都是 get 未命中时 loadSpv，都会拿到新字节码）。
    m_device->waitIdle();
    try {
        createPipelines();
        rebuildPostChains();
        // 屏幕空间效果的 .spv 变了 → 只重建管线（图/描述符/深度视图
        // 全都不动）。挂在同一个 try 里：残缺 .spv 一并走"重载失败"日志。
        bool screenspaceDirty = false;
        for (const std::string& d : dirty) {
            if (d.rfind("ssao", 0) == 0 || d.rfind("fg_", 0) == 0)
                screenspaceDirty = true;
        }
        if (screenspaceDirty) {
            if (m_ssao && m_ssao->ready()) m_ssao->createPipelines();
            if (m_frameGraph) m_frameGraph->createPipelines();
        }
    } catch (const std::exception& e) {
        // 典型来源：外部工具写 .spv 写了一半就被轮询扫到（残缺文件）。
        // 旧管线已被部分替换，继续跑可能 VK_ERROR —— 日志里明说，
        // 别让人对着花屏猜。
        VK_LOG_ERROR("SHADER-RELOAD FAILED [%s]: %s —— 旧管线已被部分替换，"
                     "若画面异常请重启编辑器或等下一次正确重载",
                     names.c_str(), e.what());
        return;
    }
    VK_LOG_INFO("SHADER-RELOAD ok files=%u [%s] 管线已重建",
                static_cast<unsigned>(dirty.size()), names.c_str());
}

// 后处理链的整组重建（热重载专用 —— shader 字节码换了，所有链的管线都得
// 重读磁盘）。主链走 0 号目标，其余离屏目标各自重建自己的 Post。
void Renderer::rebuildPostChains() {
    if (!m_mainTarget) return;

    // 输入视图按当前接线取：链激活 → 链输出；全关 → HDR resolve。
    m_mainTarget->recreatePost(m_swapchain->views(), m_swapchain->extent(),
                               postInputViews());
    m_post = m_mainTarget->post();

    // 其余离屏目标（预览 / 额外视角）—— 懒创建的，可能压根不存在。
    for (size_t i = 1; i < m_targets.size(); ++i) {
        render::RenderTarget* t = m_targets[i].get();
        if (!t || !t->ready()) continue;
        std::vector<VkImageView> pv;
        pv.reserve(t->hdr()->framesInFlight());
        for (uint32_t f = 0; f < t->hdr()->framesInFlight(); ++f)
            pv.push_back(t->hdr()->colorView(f));
        t->recreatePost(m_swapchain->views(), m_swapchain->extent(), pv);
    }
}

void Renderer::recreateSwapchain() {
    int w = 0, h = 0;
    m_window.framebufferSize(&w, &h);
    while (w == 0 || h == 0) {
        m_window.waitEvents();  // 窗口最小化，等恢复
        m_window.framebufferSize(&w, &h);
    }
    m_device->waitIdle();
    m_swapchain->recreate(static_cast<uint32_t>(w),
                          static_cast<uint32_t>(h));

    const VkExtent2D ext = m_swapchain->extent();

    // 交换链视图变了 → 0 号目标重建（HdrTarget 的 image view 随之刷新）。
    // 视口模式下场景分辨率与交换链无关，setSize 给的就是原来那对值，
    // RenderTarget 内部按 dirty 判断该不该真的重建 HdrTarget。
    // 第三个参数同理传空（见 applyViewportSize 的说明）。
    m_mainTarget->setSize(m_viewportWidth, m_viewportHeight);
    m_mainTarget->apply(m_swapchain->views(), ext, {});
    m_hdrTarget = m_mainTarget->hdr();
    m_post = m_mainTarget->post();

    const VkExtent2D sceneExt = m_hdrTarget->extent();

    // 簇网格与 SSBO 尺寸随分辨率变（gridX/gridY 由宽高算出）
    m_lighting->recreate(sceneExt.width, sceneExt.height);
    // HdrTarget 的深度视图换了 → SSAO/FrameGraph 重建 + 重喂
    recreateScreenSpace();
    rewireMainTargetChainInput();

    // 灯数据缓冲被重建了 → set 0 的 binding 2/3/4/5 必须重写
    writeGlobalDescriptors();

    createRenderFinishedSemaphores();

    // 离屏输出图的 image view 也变了 → 重注册 ImGui 纹理
    // （视图未变时 RenderTarget 内部提前返回，ImTextureID 保持稳定 ——
    //  交换链 resize 走的正是"HDR 视图没变"那条路）。
    for (auto& t : m_targets) t->refreshTextures();

    if (m_imgui) {
        // 图像数变化时同步 ImGui 后端
        m_imgui->setMinImageCount(m_swapchain->imageCount());
    }
}

// ---------------------------------------------------------------- 绘制辅助

void Renderer::recordSkyBackground(VkCommandBuffer cmd) {
    if (!m_skyEnabled || !m_pipelineSky) return;
    if (!m_environment || !m_environment->valid()) return;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      m_pipelineSky->get());

    // 天空参数（128 字节）走推常量。
    //
    // ⚠ 这里推的是 **m_skyParams**（面板想让它是什么），不是
    //   m_environment 里那份（已经烘进 IBL 的是什么）。差别正是设计
    //   意图：背景是实时解析计算的，拖滑条下一帧就该变；IBL 的
    //   三张图由 tickSkyRebuild() 节流重烘，晚几十毫秒。
    //   如果这里改成读 Environment 的那份，拖动时画面会"一顿一顿"地
    //   跟着 6 帧一次的重建跳，手感很差。
    //
    // ⚠ 阶段位必须写成 VERTEX | FRAGMENT，**不能只写 FRAGMENT**。
    //   规范（VUID-vkCmdPushConstants-offset-01795）要求"管线布局里与该
    //   字节范围重叠的每条 push constant range 的 stageFlags，都必须被
    //   本次调用的 stageFlags 覆盖"。而天空管线的 range 是 VERT|FRAG
    //   （与大管线共用同一条布局约束）。只写 FRAGMENT 会刷屏报
    //   "stageFlags must include VK_SHADER_STAGE_VERTEX_BIT"。
    //   sky.vert 自己不读这个块，多推一份给顶点阶段没有任何副作用。
    {
        // 只推前 128 字节（8 个 vec4）：天空管线的 push 范围与主前向
        // 逐字节相同，第 9 个 vec4（大气散射）在 FrameUBO 里。
        const render::SkyParams::Gpu push = m_skyParams.toGpu();
        vkCmdPushConstants(cmd, m_pipelineSky->layout(),
                           VK_SHADER_STAGE_VERTEX_BIT |
                               VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, static_cast<uint32_t>(sizeof(PushConstants)),
                           &push);
    }

    // 顶点由 gl_VertexIndex 现算（一个覆盖全屏的大三角形），无顶点缓冲
    vkCmdDraw(cmd, 3, 1, 0, 0);
    ++m_stats.drawCalls;
}

// ---------------------------------------------------------------- 选中描边
//
// 实现分两段（见 Renderer.h 的 setSelectionOutline 说明）：
//   · 深度预通道把选中物体的几何缓冲 alpha 写成负距离（本文件的
//     recordOpaqueDepthGeometry）；
//   · 后处理合成做边缘检测（post.frag 的 selectionOutline）。
// 这里只负责"哪些绘制项算选中"，以及把它换算成 push.pbr.x。
bool Renderer::isOutlined(std::uint32_t entityId) const {
    if (m_outlineIds.empty() || entityId == 0) return false;
    for (const std::uint32_t id : m_outlineIds) {
        if (id == entityId) return true;
    }
    return false;
}

void Renderer::setSkyParams(const render::SkyParams& p) {
    // 逐字段比较太脆（加一个字段就会漏），直接比 memcmp —— SkyParams
    // 是纯 POD（glm::vec3/float，无指针无 padding 之外的填充），
    // 字节相同就代表内容相同。
    static_assert(std::is_trivially_copyable<render::SkyParams>::value,
                  "SkyParams 必须是可逐字节比较的 POD");
    if (std::memcmp(&p, &m_skyParams, sizeof(m_skyParams)) == 0) return;

    m_skyParams = p;
    m_skyDirty = true;
    // 第一次改动之后要等几帧才真正重建 —— 否则拖动滑条时每帧都
    // 重烘（含一次 vkQueueWaitIdle），编辑器会卡成幻灯片。
    if (m_skyRebuildWait <= 0) m_skyRebuildWait = kSkyRebuildCooldownFrames;
}

// ============================================================
// tickTimeOfDay —— 昼夜循环（2026-12-11）
//
// 做什么：按"几点钟"生成一整套 SkyParams，写进 m_skyParams，并把场景
// 的方向光（太阳/月亮）对到同一个方向上。
//
// 时间推进用**墙钟**而不是帧 dt：Renderer 不持有 dt（它只负责录命令），
// 而昼夜是分钟量级的变化，用 steady_clock 足够准，也不需要谁把 dt 传进来。
//
// ⚠ 三条必须一起动的链：
//   1. m_skyParams（背景 + IBL 的输入）
//   2. scene.light()（CSM 与直接光的方向/颜色/强度）
//   3. m_skyDirty = true → tickSkyRebuild() 节流重烘 IBL
//   漏掉任何一条，画面就会"太阳动了但影子没动"或"背景变了反射没变"。
//
// 夜间太阳在地平线下：方向光改由**月亮**接管（方向取 sunDirection，
// 强度按夜间预设压低），否则屋里一片死黑。
// ============================================================
void Renderer::tickTimeOfDay(scene::Scene& scene) {
    if (!m_skyAutoCycle) return;

    const auto now = std::chrono::steady_clock::now();
    double dt = m_lastTodStamp.time_since_epoch().count() == 0
                    ? 0.0
                    : std::chrono::duration<double>(now - m_lastTodStamp).count();
    m_lastTodStamp = now;
    // 切窗口 / 断点回来会攒出一个巨大的 dt，夹住免得"一帧跳了 12 小时"。
    dt = std::min(dt, 0.5);

    if (m_dayLength > 0.0f) {
        m_timeOfDay += static_cast<float>(dt) * 24.0f / m_dayLength;
        if (m_timeOfDay >= 24.0f) m_timeOfDay -= 24.0f;
        if (m_timeOfDay < 0.0f) m_timeOfDay += 24.0f;
    }

    const render::SkyParams p = render::SkyParams::fromTimeOfDay(m_timeOfDay);
    // 散射四项**不在这里**写进 m_skyParams —— 它们由 effectiveSkyParams()
    // 统一合成（背景读 FrameUBO、烘焙链读这份副本，两条路径共用一处）。
    // 在这里写一份只会造出"两个真值"，将来必然漂移。
    //
    // ⚠ 只在参数真的变了时置脏：`m_dayLength == 0`（停在某个时刻）时
    // 每帧算出来的 p 都一样，无条件置脏会让 IBL 每 6 帧白重烘一次。
    if (std::memcmp(&p, &m_skyParams, sizeof(render::SkyParams)) != 0) {
        m_skyParams = p;
        m_skyDirty = true;
    }

    // ---- 方向光：白天是太阳，夜里是月亮 ----
    scene::Light& sun = scene.light();
    const glm::vec3 sd = m_skyParams.sunDirection;
    // ⚠ 判"白天"必须看**时刻**，不能看方向高不高：夜里 sunDirection
    // 指的是月亮，月亮也在地平线以上（午夜 50°），按方向判会把月光
    // 当成太阳光给 2.6 的强度 —— 夜里一片惨白。
    const bool day = m_timeOfDay >= 6.0f && m_timeOfDay <= 18.0f;
    // 传播方向 = -(指向光源的方向)。白天指向太阳，夜里指向月亮。
    sun.direction = -sd;
    if (day) {
        // 太阳高度角越低，直射越弱越红 —— 与天空散射的日落色调一致。
        const float k = std::clamp(sd.z / 0.35f, 0.0f, 1.0f);
        sun.color = glm::mix(glm::vec3(1.0f, 0.55f, 0.30f),
                             glm::vec3(1.0f, 0.96f, 0.88f), k);
        sun.intensity = 0.15f + 2.6f * k * m_skyParams.sunIntensity;
    } else {
        sun.color = glm::vec3(0.55f, 0.65f, 0.95f);
        sun.intensity = 0.25f * m_skyParams.sunIntensity;
    }

    // ---- 遥测：验证脚本靠这行判断"时刻有没有真的驱动天空" ----
    // 每 120 帧一条（昼夜是慢变量，不需要每帧刷屏）。
    // atmo 打的是**生效值** m_skyAtmosphere，不是 m_skyParams.atmosphere ——
    // 后者在开了昼夜之后就不再被写入了（见上面 effectiveSkyParams 的说明）。
    if ((m_todLogTick++ % 120) == 0) {
        float az = 0.0f, el = 0.0f;
        render::SkyParams::anglesFromDirection(m_skyParams.sunDirection, az, el);
        VK_LOG_INFO("SKY-TOD hour=%.2f sunElev=%.1f sunAz=%.1f sunI=%.2f "
                    "zenith=(%.3f,%.3f,%.3f) horizon=(%.3f,%.3f,%.3f) "
                    "atmo=%.2f dirLight=%.2f",
                    static_cast<double>(m_timeOfDay),
                    static_cast<double>(el), static_cast<double>(az),
                    static_cast<double>(m_skyParams.sunIntensity),
                    static_cast<double>(m_skyParams.zenith.r),
                    static_cast<double>(m_skyParams.zenith.g),
                    static_cast<double>(m_skyParams.zenith.b),
                    static_cast<double>(m_skyParams.horizon.r),
                    static_cast<double>(m_skyParams.horizon.g),
                    static_cast<double>(m_skyParams.horizon.b),
                    static_cast<double>(m_skyAtmosphere),
                    static_cast<double>(sun.intensity));
    }

    // 天空一直在变 → GI 探针体要跟着重烘，否则屋里的间接光会停在
    // 烘焙那一刻的太阳下。节流到 1 秒一次（烘焙本身是几十毫秒到秒级）。
    m_giAutoRebakeTimer -= static_cast<float>(dt);
    if (m_giAutoRebakeTimer <= 0.0f && m_giEnabled) {
        m_giBakeRequested = true;
        m_giAutoRebakeTimer = 1.0f;
    }
}

void Renderer::tickSkyRebuild() {
    if (!m_environment || !m_environment->valid()) return;

    // ---- 散射参数改动检测 ----
    // 散射四项不走 setSkyParams()，改动时 m_skyDirty 不会自动置位。
    // 不在这里比一下的话，拖散射滑条时背景立刻变、IBL 永不重烘 ——
    // 正是"背景变了反射没变"那类不报错的不一致。
    const glm::vec4 atmo(m_skyAtmosphere, m_skyMie, m_skyRayleigh,
                         m_skyAtmoIntensity);
    if (atmo != m_bakedAtmo) {
        m_bakedAtmo = atmo;
        m_skyDirty = true;
    }

    if (!m_skyDirty) return;

    if (m_skyRebuildWait > 0) {
        --m_skyRebuildWait;
        return;
    }

    const render::SkyParams eff = effectiveSkyParams();
    m_environment->setSky(eff);
    m_environment->rebuild();
    m_skyDirty = false;

    // 打完这条日志就能在截图里判断"这次画面用的是哪套参数" ——
    // 验证脚本靠它区分"参数没生效"和"参数生效了但看不出差别"。
    // atmo 也打出来：它同时决定背景与烘焙链，是"两边一致"的可核对证据。
    VK_LOG_INFO("SKY-REBUILD zenith=(%.3f,%.3f,%.3f) horizon=(%.3f,%.3f,%.3f) "
                "cloud=%.3f scale=%.2f thick=%.2f star=%.3f sun=%.2f "
                "atmo=%.2f mie=%.2f rayleigh=%.2f atmoI=%.1f",
                static_cast<double>(eff.zenith.x),
                static_cast<double>(eff.zenith.y),
                static_cast<double>(eff.zenith.z),
                static_cast<double>(eff.horizon.x),
                static_cast<double>(eff.horizon.y),
                static_cast<double>(eff.horizon.z),
                static_cast<double>(eff.cloudCoverage),
                static_cast<double>(eff.cloudScale),
                static_cast<double>(eff.cloudThickness),
                static_cast<double>(eff.starAmount),
                static_cast<double>(eff.sunIntensity),
                static_cast<double>(eff.atmosphere),
                static_cast<double>(eff.mieScale),
                static_cast<double>(eff.rayleighScale),
                static_cast<double>(eff.atmosphereIntensity));

    // ---- 重烘后的天空立方体回读 ----
    //
    // ⚠ 为什么另开一个 tag（`SKY-BAKED`）而不复用 `ENV-READBACK`：
    //   `ENV-READBACK` 只在**启动期**打一次（createEnvironment），而
    //   verify_ibl 取的是"最后一条"。在这里再打一条同 tag 的会让那条
    //   老用例读到重烘后的值 —— 它那组断言（天顶 > 水平 > 地面、
    //   BRDF 角点 ≈ (1,0)）本身仍然成立，但语义已经悄悄变了。
    //   独立 tag 让两条遥测各自可查、互不干扰。
    //
    // 这条是"背景与烘焙链一致"的**唯一硬证据**：`Environment::rebuild()`
    // 会更新 probe，但不发日志；散射最初只同步到背景时，这条回读会与
    // 背景对不上，而画面只是"看着有点灰"，量不出来。
    if (std::getenv("MYVK_ENV_DBG")) {
        const render::Environment::Probe& pr = m_environment->probe();
        VK_LOG_INFO("SKY-BAKED up=(%.4f,%.4f,%.4f) side=(%.4f,%.4f,%.4f) "
                    "down=(%.4f,%.4f,%.4f)",
                    static_cast<double>(pr.face[4].x),
                    static_cast<double>(pr.face[4].y),
                    static_cast<double>(pr.face[4].z),
                    static_cast<double>(pr.face[2].x),
                    static_cast<double>(pr.face[2].y),
                    static_cast<double>(pr.face[2].z),
                    static_cast<double>(pr.face[5].x),
                    static_cast<double>(pr.face[5].y),
                    static_cast<double>(pr.face[5].z));
    }
}

void Renderer::rebuildSkyNow() {
    if (!m_environment || !m_environment->valid()) return;
    m_environment->setSky(effectiveSkyParams());
    m_environment->rebuild();
    m_bakedAtmo = glm::vec4(m_skyAtmosphere, m_skyMie, m_skyRayleigh,
                            m_skyAtmoIntensity);
    m_skyDirty = false;
    m_skyRebuildWait = 0;
}

void Renderer::recordShadowPasses(VkCommandBuffer cmd, scene::Scene& scene,
                                  VkDescriptorSet frameSet) {
    if (!m_shadowPass) return;
    // 关掉阴影时**仍然渲染**深度图：一来省掉"开关一变就要重分配资源"，
    // 二来保证界面上随时切回来都是热的。真正的开关在片元着色器里
    // （shadowParams.w），所以关掉时那些采样根本不发生。
    // 若想连渲染开销也省掉，把 m_shadowCascades 设成 1 也远不够 ——
    // 这里刻意不提供"完全不渲染"的分支：那会让 shadowMap 停留在
    // UNDEFINED 布局而被采样（验证层会报）。
    const uint32_t n = m_shadowPass->cascadeCount();
    uint32_t bvhVisits = 0, bvhTests = 0;
    // 草的阴影（P2）：在每级的 depth-only pass 内、网格投影体之后追加录制。
    // 草不在 ShadowCasterSet 里（GPU 实例化缓冲，不是一实体一网格），所以
    // 走 extra 回调而不是 BVH。回调里用同一个 frameSet 重新绑 set 0 ——
    // 草那条阴影管线用的是自己的 layout（见 GrassGpuPass.h）。
    const render::ShadowPass::ExtraRecordFn grassShadow =
        [this, frameSet](VkCommandBuffer c, uint32_t cascade) {
            if (!m_grass || !m_grass->ready()) return;
            m_grass->recordShadow(c, m_currentFrame, cascade,
                                  m_shadowPass->split(cascade), frameSet);
        };
    for (uint32_t c = 0; c < n; ++c) {
        // jointBase 取自快照（每帧沿父链查一次，多实例正确）。
        // morph 槽位由本类现场分配（§15）：阴影与前向用同一个 MorphRig
        // 求值结果，所以"脸在笑、影子还是平的"这类不一致不可能发生。
        m_shadowPass->render(
            cmd, scene, m_shadowCasters, frameSet, m_currentFrame, c,
            [this](scene::Scene& sc, ecs::Entity e, const assets::Mesh& m) {
                return morphSlotForShadow(sc, e, m);
            },
            grassShadow);
        // 剪枝遥测逐级累加（Bvh 的计数器每次 query 都会清零）。
        bvhVisits += m_shadowCasters.lastNodeVisits();
        bvhTests += m_shadowCasters.lastLeafTests();
    }

    // 自检（MYVK_SHADOW_DBG=1）：每级"考虑了多少 / 实际提交了多少"。
    // 这两个数一比就是每级裁剪空间剔除的效果 —— 没有它的话，投影体的
    // 提交量会直接变成全场景 × 级联数。30 帧一条，与 SHADOW-DBG 同频。
    static const bool dbg = std::getenv("MYVK_SHADOW_DBG") != nullptr;
    static uint32_t tick = 0;
    if (dbg && (tick++ % 30) == 1) {
        uint32_t sub = 0, con = 0;
        for (uint32_t c = 0; c < n; ++c) {
            sub += m_shadowPass->submitted(c);
            con += m_shadowPass->considered(c);
        }
        VK_LOG_INFO("SHADOW-STATS cascades=%u submitted=%u considered=%u "
                    "c%d=%u/%u c%d=%u/%u c%d=%u/%u c%d=%u/%u "
                    "bvh=%d bvhNodes=%llu bvhVisits=%u bvhLeafTests=%u",
                    n, sub, con, 0u, m_shadowPass->submitted(0),
                    m_shadowPass->considered(0), 1u,
                    m_shadowPass->submitted(1), m_shadowPass->considered(1),
                    2u, m_shadowPass->submitted(2),
                    m_shadowPass->considered(2), 3u,
                    m_shadowPass->submitted(3), m_shadowPass->considered(3),
                    m_shadowCasters.bvhEnabled() ? 1 : 0,
                    static_cast<unsigned long long>(m_shadowCasters.nodeCount()),
                    bvhVisits, bvhTests);
    }
}

// ---------------------------------------------------------- 局部光源阴影

void Renderer::prepareLocalShadows(scene::Scene& scene,
                                   const glm::vec3& camPos) {
    (void)scene;

    const uint32_t total = render::kMaxLocalShadowLayers;
    for (uint32_t i = 0; i < total; ++i) {
        m_localShadowLayerLight[i] = -1;
        m_localShadowMatrices[i] = glm::mat4(0.0f);
        m_localShadowNear[i] = 0.0f;
        m_localShadowFar[i] = 0.0f;
    }
    m_localShadowLayersUsed = 0;

    // ---- 1) 候选：要投影的局部光源 ----
    m_localShadowCandidates.clear();
    for (uint32_t i = 0; i < m_lightScratch.size(); ++i) {
        const scene::LightInstance& li = m_lightScratch[i];
        // castsShadow 来自组件（见 ecs::PointLightComponent::castsShadow）。
        // 关掉总开关时直接不分配 —— 省掉推导矩阵与渲染的开销，
        // 片元那边因为层号是 -1 本来就什么都不做。
        if (!m_localShadowsEnabled || !li.castsShadow()) continue;
        const int type = static_cast<int>(li.cosOuterType.y + 0.5f);
        uint32_t layers = 0;
        if (type == static_cast<int>(scene::LightInstance::Type::Point)) {
            layers = render::kPointLightFaces;
        } else if (type ==
                   static_cast<int>(scene::LightInstance::Type::Spot)) {
            layers = render::kSpotLightFaces;
        } else {
            continue;  // Directional：场景级太阳走 CSM，实体级方向光不投影
        }
        const glm::vec3 p(li.positionRange);
        const glm::vec3 d = p - camPos;
        m_localShadowCandidates.push_back(
            {i, glm::dot(d, d), layers});
    }

    // ---- 2) 近的优先：层预算用完时宁可不投远处的 ----
    std::sort(m_localShadowCandidates.begin(), m_localShadowCandidates.end(),
              [](const LocalShadowCandidate& a, const LocalShadowCandidate& b) {
                  return a.distSq < b.distSq;
              });

    // ---- 3) 贪心分配连续层段 ----
    uint32_t next = 0;
    uint32_t assigned = 0;
    for (const LocalShadowCandidate& c : m_localShadowCandidates) {
        if (assigned >= m_localShadowMaxLights) break;
        if (next + c.layers > total) break;  // 预算耗尽（点光要 6 层，常常卡在这）
        glm::mat4 mats[render::kPointLightFaces];
        float nearP = 0.0f, farP = 0.0f;
        const uint32_t got = render::buildLocalLightMatrices(
            m_lightScratch[c.lightIndex], mats, render::kPointLightFaces, &nearP,
            &farP);
        if (got != c.layers) continue;  // 类型与层数不符（不该发生）
        for (uint32_t k = 0; k < got; ++k) {
            m_localShadowMatrices[next + k] = mats[k];
            m_localShadowLayerLight[next + k] = static_cast<int>(c.lightIndex);
            m_localShadowNear[next + k] = nearP;
            m_localShadowFar[next + k] = farP;
        }
        // 基准层号写回灯表 → 随 uploadLights 一起进 set0/binding2，
        // 片元侧据此算出"点光的哪个面"。
        m_lightScratch[c.lightIndex].setShadowLayer(static_cast<int>(next));
        next += got;
        ++assigned;
    }
    m_localShadowLayersUsed = next;

    // ---- 4) 写进本帧的 SSBO（逐层一条记录）----
    auto& frame = m_frames[m_currentFrame];
    auto* rec = static_cast<render::LightShadowRecord*>(frame.lightShadowsMapped);
    for (uint32_t i = 0; i < total; ++i) {
        rec[i].matrix = m_localShadowMatrices[i];
        const int light = m_localShadowLayerLight[i];
        // x/y = 该层的 near / far（片元侧用它把世界偏移换算成 NDC）
        // z = 所属光源下标（调试/dump 用），w = 该层是否有效
        rec[i].params =
            glm::vec4(m_localShadowNear[i], m_localShadowFar[i],
                      static_cast<float>(light), light >= 0 ? 1.0f : 0.0f);
    }

    // ---- 自检（MYVK_SHADOW_DBG=1）----
    // 层分配是"看着没问题其实全给了同一盏灯"的高发区，所以把候选数、
    // 实际分配数、用掉的层数打成一行。
    static const bool dbg = std::getenv("MYVK_SHADOW_DBG") != nullptr;
    static uint32_t tick = 0;
    if (dbg && (tick++ % 30) == 1) {
        VK_LOG_INFO("LOCAL-SHADOW-DBG candidates=%u assigned=%u layers=%u/%u "
                    "maxLights=%u enabled=%d",
                    static_cast<unsigned>(m_localShadowCandidates.size()),
                    assigned, m_localShadowLayersUsed, total,
                    m_localShadowMaxLights, m_localShadowsEnabled ? 1 : 0);
    }
}

// R3-3：把 collectLights 填好的"名字描述"解析成 GPU 的 LightExtInstance。
// 三个总开关任何一个关掉时，对应字段保持 0 → 着色器走原始路径。
// 名字找不到（拼错 / 没加载）时也退化成"无修饰"，不会让整盏灯失效。
void Renderer::resolveLightExt() {
    m_lightExtScratch.clear();
    m_lightExtScratch.reserve(m_lightModScratch.size());
    for (const auto& m : m_lightModScratch) {
        scene::LightExtInstance e;  // 默认全零 = 无修饰

        // 区域光：两半轴都 > 0 才算面光源
        if (m_areaLightEnabled && m.areaHalfWidth > 0.0f &&
            m.areaHalfHeight > 0.0f) {
            e.area = glm::vec4(m.areaHalfWidth, m.areaHalfHeight, 1.0f, 0.0f);
        }

        // IES 光域网
        if (m_iesEnabled && !m.iesProfile.empty() && m_lightTextures) {
            const int layer = m_lightTextures->layerOf(m.iesProfile);
            if (layer >= 0) {
                e.tex.x = static_cast<float>(layer);
                e.tex.y = 1.0f;
            }
        }

        // light function（投影贴图）
        if (m_cookieEnabled && !m.lightFunction.empty() && m_lightTextures) {
            const int layer = m_lightTextures->layerOf(m.lightFunction);
            if (layer >= 0) {
                e.tex.z = static_cast<float>(layer);
                e.tex.w = 1.0f;
            }
        }

        m_lightExtScratch.push_back(e);
    }
}

void Renderer::recordLocalShadowPasses(VkCommandBuffer cmd,
                                       scene::Scene& scene,
                                       VkDescriptorSet frameSet) {
    if (!m_localShadowPass) return;
    // 与级联阴影共用本帧的投影体快照（stamp 相同 → beginFrame 直接返回）。
    m_shadowCasters.beginFrame(scene, m_shadowCasterStamp);

    const uint32_t total = render::kMaxLocalShadowLayers;
    for (uint32_t layer = 0; layer < total; ++layer) {
        const bool used = m_localShadowLayerLight[layer] >= 0;
        // used == false 时传 nullptr：pass 内部只清深度（保证整张 array
        // 始终处于可采样的 READ_ONLY 布局）。**不能跳过这一步**。
        m_localShadowPass->render(
            cmd, scene, m_shadowCasters, frameSet, m_currentFrame, layer,
            used ? &m_localShadowMatrices[layer] : nullptr,
            [this](scene::Scene& sc, ecs::Entity e, const assets::Mesh& m) {
                return morphSlotForShadow(sc, e, m);
            });
    }

    static const bool dbg = std::getenv("MYVK_SHADOW_DBG") != nullptr;
    static uint32_t tick = 0;
    if (dbg && (tick++ % 30) == 1) {
        uint32_t sub = 0, con = 0;
        for (uint32_t l = 0; l < total; ++l) {
            sub += m_localShadowPass->submitted(l);
            con += m_localShadowPass->considered(l);
        }
        VK_LOG_INFO("LOCAL-SHADOW-STATS layers=%u used=%u submitted=%u "
                    "considered=%u",
                    total, m_localShadowLayersUsed, sub, con);
    }
}

// "当前没有绑定任何前向变体管线"的哨兵见文件开头（kBindsNothing）。

render::KeywordMask
Renderer::effectiveKeywords(const assets::Material& mat) const {
    if (m_forcedKeywordMask >= 0) {
        return static_cast<render::KeywordMask>(m_forcedKeywordMask) &
               render::kKeywordAll;
    }
    return render::keywordsOf(mat);
}

void Renderer::bindForwardVariant(VkCommandBuffer cmd, render::KeywordMask kw,
                                  render::KeywordMask& bound,
                                  uint32_t& switches) {
    if (kw == bound) return;
    bound = kw;
    ++switches;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      m_forwardPipelines.get(kw).get());
}

// Mask 材质的 alpha 裁切阈值 → push.skin.w（R4-1）。
//
// 约定：**符号位是抖动开关**（负 = 抖动，绝对值仍是阈值）。之所以要借
// 符号位而不是再加一个字段：push 常量被硬件卡死在 128 字节，skin.w 是
// 最后一个空位（见 pbr.frag 的 Push 块说明）。
//
// 非 Mask 材质推 **+0.5**（旧的"什么都没写"的默认值），它们的着色器编译
// 单元里那段代码整段被编掉，读不到这个值 —— 保证 Opaque/Blend 路径逐像素
// 不变。
//
// `MYVK_CUTOFF_DBG=1` 时打印每材质一行的真值（节流 —— 只每 60 次打一行）。
float Renderer::alphaCutoffLane(const assets::Material& mat) {
    // 叶卡裁切（P2）隐含 alpha 裁切：alphaMode 不是 Mask 也要推真阈值，
    // 否则它拿到的是"什么都没写"的 +0.5 默认值。
    if (mat.alphaMode != assets::Material::AlphaMode::Mask && !mat.leafMask)
        return 0.5f;
    const float c = glm::clamp(mat.alphaCutoff, 0.0f, 1.0f);
    const float lane = mat.ditherAlpha ? -glm::max(c, 1.0f / 256.0f) : c;
    if (std::getenv("MYVK_CUTOFF_DBG")) {
        static int dbgTick = 0;
        if ((dbgTick++ % 60) == 1) {
            VK_LOG_INFO("CUTOFF-DBG mat=%s cutoff=%.4f dither=%d lane=%.4f",
                        mat.name.c_str(), mat.alphaCutoff,
                        mat.ditherAlpha ? 1 : 0, lane);
        }
    }
    return lane;
}

// 逐材质的视差深度 → push.skin.y（R4-3）。
//
// skin.y 是 push 常量里**最后一个没人读**的分量（x=jointBase、z=蒙皮标志
// 由顶点着色器用，w=R4-1 借去放 alpha 阈值，y 一直是 0）。push 被硬件卡在
// 128 字节，没挂高度图时返回 0（着色器也压根不读）。
float Renderer::pomHeightLane(const assets::Material& mat) {
    if (!mat.heightMap) return 0.0f;
    return glm::max(mat.heightScale, 0.0f);
}

void Renderer::drawMesh(VkCommandBuffer cmd, VkPipelineLayout layout,
                        const glm::mat4& model, const assets::Material& mat,
                        const assets::Mesh& mesh, uint32_t instanceCount,
                        uint32_t firstInstance, int jointBase,
                        uint32_t firstIndex, uint32_t indexCount) {
    PushConstants push{};
    // instancing 合批时 VS 从实例 SSBO 按 gl_InstanceIndex 取 model，
    // 这里的 push.model 闲置（仍照推 —— push 布局必须恒定，见
    // createPipelines 里栅格管线那段"布局兼容"的说明）。
    push.model = model;
    push.baseColorFactor = mat.baseColorFactor;
    push.pbr = glm::vec4(mat.metallic, mat.roughness, mat.normalScale, mat.ao);
    push.emissive = glm::vec4(mat.emissive, materialPageCode(mat));
    // 蒙皮定位：jointBase < 0 = 静态网格，着色器按 weights 和 == 0 走原路径
    // （skin.z 只是防御性冗余）。**由调用方从 DrawItem 传进来** —— 不再按
    // `const Mesh*` 查表，那样同一 FBX 的多个实例会共用一份关节矩阵。
    //   skin.w = alpha 裁切阈值（R4-1）
    //   skin.y = POM 视差深度（R4-3，只被 VENN_PARALLAX 编译单元读）
    const float pomLane = pomHeightLane(mat);
    if (jointBase >= 0) {
        push.skin = glm::vec4(static_cast<float>(jointBase), pomLane, 1.0f,
                              alphaCutoffLane(mat));
    } else {
        push.skin = glm::vec4(0.0f, pomLane, 0.0f, alphaCutoffLane(mat));
    }
    vkCmdPushConstants(cmd, layout,
                       VK_SHADER_STAGE_VERTEX_BIT |
                           VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(PushConstants), &push);

    bindMaterialTextures(cmd, layout, mat);

    // 材质槽分段（2026-11-25）：只画索引缓冲的一段。bindGeometry 绑好
    // VB/IB 后，vkCmdDrawIndexed 的 firstIndex 以 uint32 索引为单位。
    // indexCount == 0 = 整块绘制，走原路径 —— 所有既有逐项/合批绘制
    // 与引入材质槽之前逐位一致。
    if (indexCount > 0) {
        mesh.bindGeometry(cmd);
        vkCmdDrawIndexed(cmd, indexCount, instanceCount, firstIndex, 0,
                         firstInstance);
    } else {
        mesh.drawInstanced(cmd, instanceCount, firstInstance);
    }
}

void Renderer::bindMaterialTextures(VkCommandBuffer cmd,
                                    VkPipelineLayout layout,
                                    const assets::Material& mat) {
    // bindless（R2-3）：set 1 是整个 Pass 绑一次的"纹理数组 + 页表"，
    // 逐 draw 只把材质页号推进 push 常量（在 drawMesh / MDI 里做），
    // 这里**什么都不用绑** —— 这正是本任务要拿到的那个收益：
    // 每 draw 的描述符绑定次数从 6 次降到 0 次。
    // （仍留着这个函数而不是在调用点写 if：调用点有 2 处，且"材质贴图从
    //   哪来"这件事只应该有一个出口。）
    if (m_bindless) return;

    // set 1..7：albedo / normal / orm / roughness / metallic / emissive /
    // height（缺省时绑定中性贴图：白 / 平坦法线 / 白 / 白 / 白 / 黑 / 黑）。
    // set 7（高度图）也在这里绑，即便当前材质没挂高度图 —— 命令缓冲里
    // **不能留着一个没绑的 set**：PARALLAX 变体的着色器声明了它。没挂时
    // 绑纯黑（0）→ 视差循环立即停下 → offset 0，行为与"没开 POM"一致。
    VkDescriptorSet texSets[kTextureSetCount] = {
        (mat.albedoMap ? mat.albedoMap : m_defaultWhite.get())->descriptorSet(),
        (mat.normalMap ? mat.normalMap : m_defaultFlatNormal.get())
            ->descriptorSet(),
        (mat.ormMap ? mat.ormMap : m_defaultWhite.get())->descriptorSet(),
        (mat.roughnessMap ? mat.roughnessMap : m_defaultWhite.get())
            ->descriptorSet(),
        (mat.metallicMap ? mat.metallicMap : m_defaultWhite.get())
            ->descriptorSet(),
        (mat.emissiveMap ? mat.emissiveMap : m_defaultBlack.get())
            ->descriptorSet(),
        (mat.heightMap ? mat.heightMap : m_defaultBlack.get())->descriptorSet(),
    };
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1,
                            kTextureSetCount, texSets, 0, nullptr);
}

// 逐 draw 的"材质页号"，压进 push.emissive.w（R2-3）。
//
// 关闭 bindless 时返回 1.0 —— 也就是这个字段过去一直写的值。它之所以能
// 当成"空闲位"用，是因为 pbr.frag 的 push 块只声明到偏移 112，最后 16
// 字节（emissive 的 w）在任何编译单元里都没被读过（见 pbr.frag 的说明）。
// 这样"同一份 PushConstants 结构 + 同一个 push range"在两条路径下完全
// 一致 —— 不需要为 bindless 另立一套推常量布局（那会连带影响所有管线
// 的 layout 兼容性判定）。
float Renderer::materialPageCode(const assets::Material& mat) {
    if (!m_bindless) return 1.0f;
    return static_cast<float>(m_bindless->materialPage(mat));
}

void Renderer::updateSkinning(scene::Scene& scene, bool resetOffset) {
    auto& frame = m_frames[m_currentFrame];
    if (resetOffset) {
        m_skinJointOffset = 0;
    }

    // 本函数只做三件事：分配 jointBase、把**已经算好的** jointMatrices 拷进
    // SSBO、必要时扩容 buffer。
    //
    // 采样已经搬到 `animation::AnimatorSystem`（A0-5）—— 以前这里直接调
    // `skel.sample()`，于是任何动画逻辑都必须开 GUI 才能验证，这也正是
    // 这条链过去没有任何自动化用例的原因。
    //
    // jointBase 也不再按 `Mesh*` 建映射（`m_skinJointBase`）：同一个 FBX
    // 实例化两次时 `AssetManager` 返回同一个 `Model*`、同一批 `Mesh*`，
    // 第二个实体就会覆盖第一个 → 多个角色共享一份关节矩阵、全部显示同
    // 一个姿势。现在权威是 `SkinnedMeshComponent::jointBase`（逐实体）。
    //
    // ---- P3（2026-10-31）：先量总需求，再决定要不要扩 ----
    //
    // 以前是"边填边扩"：填到第 N 个角色时才发现容量不够，于是**当场**
    // 重建 SSBO + 重写描述符 —— 那一帧就是一次卡顿尖刺（Vulkan 分配 +
    // descriptor 写入 + 驱动重新绑定）。症状是"进出第 2 个角色时卡一下"，
    // 而单角色测试**永远量不到**这个尖刺。
    //
    // 现在先把**本帧总共要用多少**加出来，一次扩到位并留 25% 余量。
    // ⚠ 两遍 `each` 是安全的：中间没有任何东西改世界，而 `each` 扫的是
    //   dense 数组（一次线性遍历），开销可以忽略。
    // ⚠ 余量取 25% 而不是固定 +64：第三、第四个角色陆续进来时不该每来
    //   一个就重建一次。
    // ⚠ 扩容锚点 `ANIM-SKIN-CAP` 只在**真的长大**时打，判据是"多角色场景里
    //   只出现 1 次" —— 出现 N 次就说明又退回"边填边扩"了。
    const uint32_t capBase = m_skinJointOffset;
    uint32_t capNeed = capBase;
    scene.world().each<ecs::SkinnedMeshComponent>(
        [&](ecs::Entity, ecs::SkinnedMeshComponent& sk) {
            if (!sk.model || !sk.model->skeleton) return;
            const int n = sk.model->skeleton->jointCount();
            if (n > 0) capNeed += static_cast<uint32_t>(n);
        });
    if (capNeed > frame.jointCapacity) {
        const uint32_t newCap = capNeed + capNeed / 4 + 64;
        frame.jointMatrices = std::make_unique<rhi::Buffer>(
            *m_device, newCap * sizeof(glm::mat4),
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        frame.jointMapped = frame.jointMatrices->map();
        const uint32_t prevCap = frame.jointCapacity;
        frame.jointCapacity = newCap;
        // 描述符要重写（buffer 换了）
        writeGlobalDescriptors();
        VK_LOG_INFO("ANIM-SKIN-CAP grow from=%u to=%u need=%u",
                    prevCap, newCap, capNeed);
    }

    uint32_t offset = m_skinJointOffset;

    scene.world().each<ecs::SkinnedMeshComponent>(
        [&](ecs::Entity e, ecs::SkinnedMeshComponent& sk) {
            if (!sk.model || !sk.model->skeleton) return;
            const assets::Skeleton& skel = *sk.model->skeleton;
            const int n = skel.jointCount();
            if (n <= 0) return;

            // 兜底：不走 AnimatorSystem 的场景（角色预览窗口的私有预览
            // 场景就是这种）没有别人填 jointMatrices，这里现场采一次。
            // 与拆分前的"每帧采样"等价，所以预览画面逐像素不变。
            if (sk.jointMatrices.size() != static_cast<size_t>(n)) {
                const assets::AnimationClip* clip =
                    sk.clipName.empty() ? nullptr : skel.findClip(sk.clipName);
                animation::Pose pose;
                animation::samplePose(skel, clip, sk.time, pose);
                animation::poseToJoints(skel, pose, sk.jointMatrices);
            }

            // 容量兜底：正常**走不到**（上面的 `capNeed` 已经把总量算进去了）。
            // 真走到这里 = 两遍之间世界变了，或者 `capNeed` 漏算了一类实体。
            // ⚠ 这里**必须**跳过这个实体而不是就地扩容：就地扩容会让我们
            //   退回"边填边扩"，而且 `memcpy` 越界写会花屏 + 崩在别人的关节
            //   矩阵上 —— 比少画一个角色难查一个数量级。
            if (offset + static_cast<uint32_t>(n) > frame.jointCapacity) {
                VK_LOG_WARN("ANIM-SKIN-OVERFLOW entity=%u offset=%u joints=%d "
                            "cap=%u (skipped; capNeed was computed before "
                            "the loop -- something changed the world in "
                            "between)",
                            static_cast<unsigned>(e.id), offset, n,
                            frame.jointCapacity);
                return;
            }

            // ---- P3 · coarseBoneCap 渲染侧上传裁剪（默认关闭）--------
            // `m_skinBoneCap == 0` 时这个 if 整个不成立，走的是**原来
            // 那一行 memcpy**，一个字节都没变 —— 老场景逐位不变。
            // 开启后只覆盖 [0, cap) 这段连续前缀；尾段留在 SSBO 里保持
            // 上一帧内容（远处角色本来就在 URO 冻结姿势）。jointBase、
            // 数组长度、shader 采样方式全部不变，所以不需要改资产里的
            // 顶点 jointIndex —— 这正是"不压缩 palette"这条边界的价值。
            if (m_skinBoneCap > 0 && m_skinBoneCap < n) {
                int first = 0, last = n;
                render::activeJointRange(n, m_skinBoneCap, first, last);
                std::memcpy(static_cast<glm::mat4*>(frame.jointMapped) +
                                offset + first,
                            sk.jointMatrices.data() + first,
                            (last - first) * sizeof(glm::mat4));
                render::noteSkinningUpload(m_skinLodStats, n, first, last);
            } else {
                std::memcpy(static_cast<glm::mat4*>(frame.jointMapped) + offset,
                            sk.jointMatrices.data(), n * sizeof(glm::mat4));
            }

            // 逐实体记录 jointBase。只在**变化时**打日志：time 每帧都变，
            // 每帧刷会把别的锚点淹掉；而"多实例两两不等"这件事只需要看到
            // 每个实体各报一次自己的值。
            const int prevBase = sk.jointBase;
            sk.jointBase = static_cast<int>(offset);
            if (prevBase != sk.jointBase) {
                VK_LOG_INFO("ANIM-SKIN entity=%u jointBase=%d time=%.3f "
                            "clip=[%s] play=%d joints=%d",
                            static_cast<unsigned>(e.id), sk.jointBase,
                            static_cast<double>(sk.time), sk.clipName.c_str(),
                            sk.playing ? 1 : 0, n);
            }

            offset += static_cast<uint32_t>(n);
        });

    m_skinJointOffset = offset;
}

// 深度预通道的几何提交：只画**不透明**几何（透明物体若参与预通道会把
// 后面本该被混合出来的东西挡掉；灯小球也不参与，它不该遮挡任何东西）。
// 遍历的是 buildDrawLists 已经过视锥剔除的列表 —— 主场景与预览场景共用。
void Renderer::recordOpaqueDepthGeometry(VkCommandBuffer cmd) {
    // 深度预通道只有 DOUBLE_SIDED 一个关键字有意义（占位：ALPHA_BLEND /
    // NORMAL_MAP 对只写深度的管线没有影响，见 createPipelines 里的说明）。
    // 掩码不变就不重绑；kBindsNothing 是无效哨兵。
    KeywordMask boundMask = kBindsNothing;

    // R4-1：Mask 项**整体跳过预通道**（见 DrawItem::skipDepthPrepass 的说明）。
    // 判据直接用掩码里的 ALPHA_MASK 位 —— 批是按掩码切的，所以"批级"
    // 与"项级"判据必然一致，不需要在 DrawBatch 上再存一个冗余标志。
    const auto skipped = [](KeywordMask kw) {
        // 叶卡裁切（P2）同理：预通道不采样材质，镂空处会把深度写死。
        return hasKeyword(kw, kKeywordAlphaMask) ||
               hasKeyword(kw, kKeywordLeafMask);
    };

    if (m_instancingEnabled) {
        // 合批路径：与前向 Pass 遍历**同一个** m_opaqueBatches ——
        // 槽序一致，实例 SSBO 只需写一份。空材质的批也要画（预通道
        // 允许空材质，前向才跳过它们）。
        for (const DrawBatch& b : m_opaqueBatches) {
            if (skipped(b.keywords)) continue;
            // 材质槽：与逐项路径同一口径 —— 整块几何只需由
            // firstIndex == 0 的批写一次深度，其余段跳过。
            if (b.indexCount > 0 && b.firstIndex > 0) continue;
            const KeywordMask kw = b.keywords;
            if (kw != boundMask) {
                boundMask = kw;
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                  m_depthPrePipelines.get(kw).get());
            }
            PushConstants push{};
            // model 由实例 SSBO 提供（pbr.inst.vert 不读 push.model）；
            // skin 照旧 —— jointBase 已经进了聚合键，批内必然一致。
            if (b.jointBase >= 0) {
                push.skin = glm::vec4(static_cast<float>(b.jointBase), 0.0f,
                                      1.0f, 0.0f);
            }
            // 选中标记（batch.selected 也进了聚合键 → 批内必然一致）。
            push.pbr.x = b.selected ? 1.0f : 0.0f;
            if (b.selected) m_outlineDrawn += b.count;
            vkCmdPushConstants(cmd, m_depthPrePipelines.layout(),
                               VK_SHADER_STAGE_VERTEX_BIT |
                                   VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(PushConstants), &push);
            b.mesh->drawInstanced(cmd, b.count, b.firstInstance);
        }
        return;
    }

    for (const DrawItem& it : m_opaqueDraws) {
        if (it.skipDepthPrepass) continue;
        // 材质槽展开出的多条 DrawItem 共享同一份几何，整块深度只需写一次：
        // 由 firstIndex == 0 的那条代表（下面 drawInstanced 画整块），其余
        // 段跳过。判据只看区间本身，与合批排序后的先后无关。
        if (it.indexCount > 0 && it.firstIndex > 0) continue;
        const KeywordMask kw = it.keywords;
        if (kw != boundMask) {
            boundMask = kw;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              m_depthPrePipelines.get(kw).get());
        }
        PushConstants push{};
        push.model = it.model;
        // push.skin 必须和前向路径一致：蒙皮顶点在着色器里是按顶点属性
        // 的 weights 之和判分支的，push.skin.x 只负责把该网格的关节矩阵
        // 起点（jointBase）告诉着色器。这里不填的话，多个骨骼网格体同场
        // 时预通道会用错关节 → 深度与前向对不上。
        if (it.jointBase >= 0) {
            push.skin = glm::vec4(static_cast<float>(it.jointBase), 0.0f, 1.0f,
                                  0.0f);
        }
        // 选中标记：depth_only.frag 把它翻译成"几何缓冲 a 通道取负"，
        // 后处理的描边检测靠这个符号找出选中物体的像素。
        push.pbr.x = it.selected ? 1.0f : 0.0f;
        if (it.selected) ++m_outlineDrawn;
        vkCmdPushConstants(cmd, m_depthPrePipelines.layout(),
                           VK_SHADER_STAGE_VERTEX_BIT |
                               VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(PushConstants), &push);
        // firstInstance = morph 槽位（§15）：预通道与前向共用同一份顶点
        // 着色器，形变位置必须**逐位一致**，否则 early-Z 会按静止姿势的
        // 深度剔掉真正该画的片元（症状是表形变处的边缘闪烁）。
        it.mesh->drawInstanced(cmd, 1, it.morphSlot);
    }
}

void Renderer::recordDepthPrePass(VkCommandBuffer cmd, scene::Scene& scene) {
    // 注意：这个 RenderPass **无条件**执行，即使预通道被关掉。
    // 前向通道的深度附件是 LOAD 语义（复用这里的产物），深度内容完全
    // 由这里产生。关掉预通道只意味着"这里不画几何"——前向通道退回自己
    // 做深度测试、失去 early-Z —— 但**清深度这一步不能省**，否则前向
    // 通道会拿上一帧残留的深度做遮挡测试，画面直接废掉。
    // 变体族是惰性创建的，"有没有建过管线"不再能当就绪判据
    // （原来判 m_pipelineDepthPrePass 是否为空）。改成问族对象自己。
    if (!m_depthPrePipelines.initialized()) return;

    // 附件顺序见 HdrTarget::createRenderPasses： [0]=深度 [1]=几何。
    // 几何缓冲清成 (0,0,0,0) —— a=0 是描边侧的"没有几何"哨兵（天空）。
    VkClearValue clears[2]{};
    clears[0].depthStencil = {1.0f, 0};  // 远平面
    clears[1].color = {{0.0f, 0.0f, 0.0f, 0.0f}};

    const VkExtent2D ext = m_hdrTarget->extent();

    VkRenderPassBeginInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass = m_hdrTarget->depthPrePass();
    rp.framebuffer = m_hdrTarget->depthFramebuffer(m_currentFrame);
    rp.renderArea.offset = {0, 0};
    rp.renderArea.extent = ext;
    rp.clearValueCount = 2;
    rp.pClearValues = clears;

    vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport viewport{};
    viewport.width = static_cast<float>(ext.width);
    viewport.height = static_cast<float>(ext.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    VkRect2D scissor{};
    scissor.extent = ext;
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    if (m_depthPrePassEnabled) {
        // 几何统一走本帧绘制列表（已经过视锥剔除 + 世界矩阵已缓存）
        const VkDescriptorSet globalSet = m_frames[m_currentFrame].globalUBOSet;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                m_depthPrePipelines.layout(), 0, 1,
                                &globalSet, 0, nullptr);
        // 选中标记的计数在这里归零：只有真的画了预通道，几何缓冲才会带上
        // "谁是选中物"的符号，后处理描边也才有东西可检测。
        m_outlineDrawn = 0;
        recordOpaqueDepthGeometry(cmd);
    }  // if (m_depthPrePassEnabled)

    vkCmdEndRenderPass(cmd);
}

void Renderer::recordFrame(VkCommandBuffer cmd, uint32_t imageIndex,
                           scene::Scene& scene) {
    auto& frame = m_frames[m_currentFrame];

    VK_CHECK(vkResetCommandBuffer(cmd, 0));

    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VK_CHECK(vkBeginCommandBuffer(cmd, &bi));

    // ---- GPU 时戳剖析（R0-1）----
    // 每帧先复位本 slot 的 20 个 query，再由下面各段打 begin/end。
    // resetFrame 录在命令缓冲里：GPU 按序执行，此刻同 slot 的上一轮
    // 命令早已被 drawFrame 开头的 fence 等待过，安全。
    if (m_gpuTiming && m_gpuTimer) {
        m_gpuTimer->resetFrame(cmd, m_currentFrame);
    }
    const auto tsBegin = [this, cmd](render::GpuTimer::Section s) {
        if (m_gpuTiming && m_gpuTimer)
            m_gpuTimer->begin(cmd, m_currentFrame, s);
    };
    const auto tsEnd = [this, cmd](render::GpuTimer::Section s) {
        if (m_gpuTiming && m_gpuTimer)
            m_gpuTimer->end(cmd, m_currentFrame, s);
    };

    // GI-P0：主链的烘焙触发点（预览那条路在 recordSceneInto 里也有一份，
    // 但预览场景不是同一份世界，所以两处都要按 isPreview 区分）。
    maybeBakeGi(scene);

    // ================= Pass 1：级联阴影贴图（depth-only × N 级）=========
    // 必须排在主 Pass 之前：主 Pass 要采样它产出的深度图。
    // 每级一次独立的 render pass，framebuffer 挂的是该级的单独一层。
    {
        // ⚠ 草的风相位在这里推进（每帧一次），**早于**阴影通道与前向通道：
        // 两者读的是同一个时钟，晚推一帧就会让草影比草叶慢一帧。
        if (m_grass) m_grass->advanceTime(m_frameDt);
        VK_CPU_SCOPE(core::CpuProfiler::kRecShadow);
        tsBegin(render::GpuTimer::kShadows);
        recordShadowPasses(cmd, scene, frame.globalUBOSet);
        tsEnd(render::GpuTimer::kShadows);

        // ========= Pass 1.5：局部光源阴影贴图（depth-only × 12 层）=========
        // 未使用的层只清深度（见 renderLocalShadowPasses）。同样必须先于
        // 主 Pass —— 前向的片元要采样它。
        tsBegin(render::GpuTimer::kLocalShadows);
        recordLocalShadowPasses(cmd, scene, frame.globalUBOSet);
        tsEnd(render::GpuTimer::kLocalShadows);
    }

    // ================= Pass 2：深度预通道（depth-only，MSAA）=========
    // 不透明几何先铺一遍深度，主 Pass 靠它做 early-Z。
    // 分簇的 compute 不能出现在 RenderPass 内部，所以这里必须收尾。
    {
        VK_CPU_SCOPE(core::CpuProfiler::kRecDepthPre);
        tsBegin(render::GpuTimer::kDepthPre);
        recordDepthPrePass(cmd, scene);
        tsEnd(render::GpuTimer::kDepthPre);
    }

    // ========= Pass 2.6：延迟贴花 DBuffer（R4-4）===================
    // 位置：深度预通道之后、前向之前。三个理由，缺一不可：
    //   · 必须在深度预通道之后 —— 片元要靠深度图重建场景表面世界坐标；
    //   · 必须在分簇 compute 之前 —— 它是本命令缓冲里最后一段几何；
    //     （其实先于/后于 compute 都行，放在这里是为了让"几何 → compute
    //       → 前向"的顺序保持单一）
    //   · 必须在前向之前 —— 前向的片元采样 DBuffer 的 coverage 混合材质。
    // 关闭时一个 pass 都不录，且 set0/binding 20..22 绑全透明图 →
    // 前向的贴花分支整段跳过，逐像素回到基线。
    // 开着但场景里没有贴花时**照样录**（只清屏）—— 画面上与关着完全一致，
    // 这是"效果真的只在有内容时才生效"的对照断言。
    tsBegin(render::GpuTimer::kDecals);
    if (m_decals && m_decals->ready() && m_screenSpace.decals) {
        m_decals->upload(frame.globalUBO->get(), m_currentFrame,
                         m_decalScratch);
        m_decals->render(cmd, m_currentFrame);
        m_stats.decalDraws = m_decals->count();
    }
    tsEnd(render::GpuTimer::kDecals);

    // ================= Pass 2.5：Hi-Z 金字塔 + MDI 紧凑化（R2-2）=====
    // 夹在深度预通道与前向之间是本模块的**全部要点**：
    //   · Hi-Z 用的是**本帧**的深度与相机（不是 R2-1 那种两帧延迟）；
    //   · 紧凑化（含遮挡测试）写出的间接命令，前向 pass 立刻就能用；
    //   · CPU 全程不参与，只负责把候选目录与批命令上传一次。
    // 必须在深度预通道**之后**：那时深度附件已是"只读 + 写完"，正是
    // Hi-Z 唯一的输入（预通道 finalLayout 就是 DEPTH_READ_ONLY）。
    if (m_mdiEnabled && m_mdi && m_mdi->ready() && m_mdiStaged && m_hiz &&
        m_hiz->ready()) {
        m_hiz->recordPyramid(cmd, m_currentFrame,
                             m_hdrTarget->depthImage(m_currentFrame));
        m_mdi->compact(cmd, m_currentFrame, m_viewProj, m_hizBiasNdc,
                       static_cast<float>(m_hiz->mipCount() - 1),
                       m_hdrTarget->extent(), m_mdi->objectCount());
    }

    // ========= Pass 2.5：SSAO（读 MSAA 深度 → R8 遮蔽图 → 去噪）=====
    // 关闭时一个 pass 都不录：binding 14 指向缺省白图，pbr.frag 的
    // 环境光乘法恒 1.0，基线逐位不变。
    // ⚠ 时戳 begin/end 必须无条件打：query 被复位却不写入会永远
    // unavailable，拖累整批 vkGetQueryPoolResults 返回 NOT_READY
    //（踩过）。关闭段 = 相邻两个时戳，读数 ≈0，正好标记"未激活"。
    tsBegin(render::GpuTimer::kSsao);
    if (m_screenSpace.ssao && m_ssao && m_ssao->ready()) {
        m_ssao->render(cmd, m_currentFrame, m_screenSpace, m_invProj,
                       m_projCoefs, m_camNear, m_camFar);
    }
    tsEnd(render::GpuTimer::kSsao);

    // ================= Pass 3：分簇剔除（compute）===================
    // 读完 UBO 里的相机参数，按 tile × 深度层把灯分到簇里，并插一个
    // buffer barrier 让 clusters/lightIndices 的写对片元阶段可见。
    tsBegin(render::GpuTimer::kCluster);
    m_lighting->record(cmd, m_currentFrame, m_clusterCullingEnabled,
                       frame.globalUBOSet);
    tsEnd(render::GpuTimer::kCluster);

    // ========= Pass 3.5：Froxel 体积雾（compute ×2，R3-2）===========
    // 位置：深度预通道 + 分簇之后、前向之前。
    //   · 必须在深度预通道之后 —— 注入趟要采深度做积分截断；
    //   · 必须在分簇之后 —— 注入趟读 lights[] SSBO（与簇同源）；
    //   · 必须在前向之前 —— 前向的片元采样 3D 雾图合成。
    // 关闭时一个 compute 都不录：binding 16 绑 1×1×1 透明图 →
    // pbr.frag 的雾合成退化成 out = lit，基线逐位不变。
    if (m_screenSpace.vfog && m_vfog && m_vfog->ready()) {
        const float clusterNearVf =
            2.0f * m_camNear * m_camFar / (m_camNear + m_camFar);
        m_vfog->setCameraSlices(clusterNearVf, m_camNear, m_camFar);
        m_vfog->render(cmd, m_currentFrame, m_screenSpace, frame.globalUBOSet);
    }

    // ================= Pass 4：前向渲染 → MSAA HDR → resolve ========
    VkClearValue clears[2]{};
    clears[0].color = {{0.020f, 0.024f, 0.040f, 1.0f}};  // 线性 HDR 底色
    // 深度的 loadOp 是 LOAD（复用深度预通道的结果，包括它被关闭时的
    // "仅清深度"），所以这个清值实际不会被用到，留着只为占满数组。
    clears[1].depthStencil = {1.0f, 0};

    const VkExtent2D hdrExtent = m_hdrTarget->extent();

    VkRenderPassBeginInfo rp{};
    rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp.renderPass = m_hdrTarget->renderPass();
    rp.framebuffer = m_hdrTarget->framebuffer(m_currentFrame);
    rp.renderArea.offset = {0, 0};
    rp.renderArea.extent = hdrExtent;
    // 只有颜色（index 0）与深度（index 1）需要清值；
    // resolve 附件的 loadOp 是 DONT_CARE，不占用清值数组。
    rp.clearValueCount = 2;
    rp.pClearValues = clears;

    {
        VK_CPU_SCOPE(core::CpuProfiler::kRecForward);
        tsBegin(render::GpuTimer::kForward);
        vkCmdBeginRenderPass(cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);

    // 动态视口 / 剪刀
    VkViewport viewport{};
    viewport.width = static_cast<float>(hdrExtent.width);
    viewport.height = static_cast<float>(hdrExtent.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    VkRect2D scissor{};
    scissor.extent = hdrExtent;
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            m_forwardPipelines.layout(), 0, 1,
                            &frame.globalUBOSet, 0, nullptr);

    // bindless（R2-3）：set 1 = 纹理数组 + 材质页表，**整个 Pass 绑一次**。
    // 页表内容随 push 里的页号变化，不需要逐 draw 重绑 —— 这就是本任务
    // 的收益来源：每 draw 的描述符绑定从 6 次降到 0 次。
    if (m_bindless) {
        m_bindless->bind(cmd, m_forwardPipelines.layout(), m_currentFrame);
    }

    // ---------------- 天空盒背景 ----------------
    // 排在最前：它铺满整屏，任何几何都该盖住它。它自己不测深度、
    // 不写深度，所以深度预通道铺好的结果原封不动留给后面。
    recordSkyBackground(cmd);

    // ---------------- 不透明 ----------------
    // 遍历本帧绘制列表（已剔除视锥外的物体，世界矩阵也已缓存）。
    // 按关键字掩码取变体管线；掩码没变就不重绑 —— 同一个材质的相邻
    // 物体（场景里最常见的情况）只付一次 vkCmdBindPipeline。
    KeywordMask boundMask = kBindsNothing;
    rhi::Pipeline* dbgPipe = viewModeDebugPipeline();

    // MDI（R2-2）：**主视口**的不透明几何改走间接路径。
    // 一次 vkCmdDrawIndexedIndirect 覆盖一组"同管线 + 同材质"的批 ——
    // 组内材质恒定，所以材质参数走 push、贴图走 set 1..6。
    // 每条命令的 instanceCount 是 GPU 在 Pass 2.5 里紧凑化出来的。
    const bool useMdi = m_mdiEnabled && m_mdi && m_mdi->ready() &&
                        !m_mdi->groups().empty() && m_mdiStaged;
    const auto recordMdiOpaque = [&]() {
        for (const render::MdiSubmitGroup& g : m_mdi->groups()) {
            if (!g.material || !g.mesh) continue;  // 空材质只有深度预通道会画
            if (!dbgPipe) {
                bindForwardVariant(cmd, g.keywords, boundMask,
                                   m_stats.variantSwitches);
            }
            PushConstants push{};
            // model / skin 闲置：MDI 的顶点着色器从实例记录里取
            // （两者每实例都可能不同，push 承载不了）。仍然照推 128 字节
            // —— push range 必须与其它管线逐字段一致（见栅格那段说明）。
            push.baseColorFactor = g.material->baseColorFactor;
            push.pbr = glm::vec4(g.material->metallic, g.material->roughness,
                                 g.material->normalScale, g.material->ao);
            push.emissive =
                glm::vec4(g.material->emissive, materialPageCode(*g.material));
            // R4-1：Mask 的裁切阈值随材质走 push.skin.w（MDI 的 model/skin
            // 都不从 push 取，但 skin.w 是**片元**读的，必须每材质推对）。
            push.skin.w = alphaCutoffLane(*g.material);
            // R4-3：POM 的视差深度同理 —— skin.y 也是片元读的。
            push.skin.y = pomHeightLane(*g.material);
            vkCmdPushConstants(cmd, m_forwardPipelines.layout(),
                               VK_SHADER_STAGE_VERTEX_BIT |
                                   VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(PushConstants), &push);
            bindMaterialTextures(cmd, m_forwardPipelines.layout(),
                                 *g.material);
            // ⚠ 间接绘制**不带** VB/IB —— 必须先把本组的网格绑上，
            //    否则 vkCmdDrawIndexedIndirect 会拿上一次绑定的残留缓冲
            //    去解释 firstIndex/vertexOffset（画面"形状对、顶点数据错"，
            //    而且验证层不会报错）。
            g.mesh->bindGeometry(cmd);
            vkCmdDrawIndexedIndirect(
                cmd, m_mdi->indirectBuffer(m_currentFrame),
                static_cast<VkDeviceSize>(g.firstCommand) *
                    sizeof(render::MdiDrawCommand),
                g.commandCount,
                static_cast<uint32_t>(sizeof(render::MdiDrawCommand)));
        }
    };

    if (dbgPipe) {
        // Wireframe / Overdraw（R0-2）：全部不透明几何走同一条调试管线。
        // 输出是固定色（pbr.k0 的 viewMode 分支），材质/变体差异只剩
        // 顶点变换 —— 绑一次管线画完，零变体切换。boundMask 保持
        // kBindsNothing：后面的灯球/栅格照走变体与专用管线。
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          dbgPipe->get());
        if (useMdi) {
            recordMdiOpaque();
        } else if (m_instancingEnabled) {
            for (const DrawBatch& b : m_opaqueBatches) {
                if (!b.material) continue;
                drawMesh(cmd, m_forwardPipelines.layout(), glm::mat4{1.0f},
                         *b.material, *b.mesh, b.count, b.firstInstance,
                         b.jointBase, b.firstIndex, b.indexCount);
            }
        } else {
            for (const DrawItem& it : m_opaqueDraws) {
                if (!it.material) continue;
                drawMesh(cmd, m_forwardPipelines.layout(), it.model,
                         *it.material, *it.mesh, 1, it.morphSlot, it.jointBase,
                         it.firstIndex, it.indexCount);
            }
        }
    } else if (useMdi) {
        recordMdiOpaque();
    } else if (m_instancingEnabled) {
        // 合批路径：同 (掩码, 材质, 网格) 的一批只付一次状态切换，
        // vkCmdDrawIndexedInstance 展开 —— 每实例 model 从 SSBO 读。
        for (const DrawBatch& b : m_opaqueBatches) {
            if (!b.material) continue;  // 空材质只有深度预通道会画
            bindForwardVariant(cmd, b.keywords, boundMask,
                               m_stats.variantSwitches);
            drawMesh(cmd, m_forwardPipelines.layout(), glm::mat4{1.0f},
                     *b.material, *b.mesh, b.count, b.firstInstance,
                     b.jointBase, b.firstIndex, b.indexCount);
        }
    } else {
        for (const DrawItem& it : m_opaqueDraws) {
            if (!it.material) continue;  // 空材质只有深度预通道会画
            bindForwardVariant(cmd, it.keywords, boundMask,
                               m_stats.variantSwitches);
            drawMesh(cmd, m_forwardPipelines.layout(), it.model, *it.material,
                     *it.mesh, 1, it.morphSlot, it.jointBase,
                     it.firstIndex, it.indexCount);
        }
    }

    // ---------------- 灯光可视化 ----------------
    // 每盏灯画一颗自发光小球：颜色 = 灯色 × 强度。既是调试手段，
    // 也顺便证明 HDR + Bloom 在新管线里依然工作（小球会晕开）。
    if (m_showLightGizmos && m_lightGizmoMesh && !m_lightScratch.empty()) {
        assets::Material gizmoMat;
        gizmoMat.baseColorFactor = glm::vec4(0.0f);
        gizmoMat.metallic = 0.0f;
        gizmoMat.roughness = 1.0f;
        gizmoMat.normalScale = 0.0f;
        gizmoMat.ao = 1.0f;
        // 小球材质是临时构造的：自发光、不透明、不双面、没法线图 →
        // 常态就是掩码 0。走 effectiveKeywords 而不是直接写 0，是为了
        // 让"强制掩码"的对照实验也能一致地管到它。
        const KeywordMask gizmoKw = effectiveKeywords(gizmoMat);

        for (const auto& L : m_lightScratch) {
            const glm::vec3 p(L.positionRange);
            // 半径随影响范围稍作变化，便于一眼看出灯的强弱
            const float r =
                m_lightGizmoScale * (0.6f + 0.4f * L.positionRange.w / 8.0f);

            // 视锥剔除：灯可能远在相机背后（室内场景外还有灯很常见），
            // 小球没必要提交。灯天然就是"中心 + 半径"，用球体测试即可。
            if (m_frustumCullingEnabled && m_sceneFrustumValid &&
                !m_sceneFrustum.intersectsSphere(p, r)) {
                ++m_stats.gizmosCulled;
                continue;
            }

            glm::mat4 model = glm::translate(glm::mat4(1.0f), p);
            model = glm::scale(model, glm::vec3(r));

            // 让小球自己发光；强度过高会过曝成一团白，这里压到 0.35
            const glm::vec3 c = glm::vec3(L.colorIntensity) *
                                (L.colorIntensity.a * 0.35f);
            gizmoMat.emissive = glm::clamp(c, glm::vec3(0.0f),
                                           glm::vec3(6.0f));

            bindForwardVariant(cmd, gizmoKw, boundMask,
                               m_stats.variantSwitches);
            drawMesh(cmd, m_forwardPipelines.layout(), model, gizmoMat,
                     *m_lightGizmoMesh);
            ++m_stats.drawCalls;
            m_stats.triangles += static_cast<uint32_t>(
                m_lightGizmoMesh->indices().size() / 3);
        }
    }

    // ---------------- 关节可视化（J5-3）----------------
    // 与灯球同一段：**不透明之后、栅格与透明之前**。理由是同一个 ——
    // 它必须吃深度测试（被墙挡住的关节就该看不见），而不是做成 ImGui
    // 叠加层浮在所有东西上面。
    //
    // 几何在 `collectJointGizmos` 里算好（纯 CPU），这里只负责提交。
    // 拆开是因为两个失败形态完全不同：算不出来（没数据 / 目标悬空）与
    // 提交不出去（管线 / 描述符），日志里一眼能分开。
    if (m_showJointGizmos) {
        // 这一段在 `recordFrame`（主链）里，预览走的是 `recordSceneInto` ——
        // 所以 isPreview 恒为 false。预览窗口不画关节是有意的：它只有几十
        // 像素宽，画上去也只是一团色块，而关节本身在那里也配不了。
        collectJointGizmos(scene, /*isPreview=*/false);
        if (!m_jointGizmoScratch.empty()) {
            assets::Material jm;
            jm.baseColorFactor = glm::vec4(0.0f);
            jm.metallic = 0.0f;
            jm.roughness = 1.0f;
            jm.normalScale = 0.0f;
            jm.ao = 1.0f;
            // 与灯球同款：临时构造的材质天生是掩码 0，但走 effectiveKeywords
            // 才能让"强制掩码"的对照实验也管得到它。
            const KeywordMask jkw = effectiveKeywords(jm);
            for (const JointGizmoDraw& g : m_jointGizmoScratch) {
                const assets::Mesh* mesh =
                    g.sphere ? m_lightGizmoMesh.get() : m_gizmoCubeMesh.get();
                if (!mesh) continue;
                // 自发光压到 0.9：再高会被 Bloom 糊成一团白，
                // 而关节可视化最要紧的恰恰是"颜色能分辨"。
                jm.emissive = glm::clamp(glm::vec3(g.color) * 0.9f,
                                         glm::vec3(0.0f), glm::vec3(3.0f));
                bindForwardVariant(cmd, jkw, boundMask,
                                   m_stats.variantSwitches);
                drawMesh(cmd, m_forwardPipelines.layout(), g.model, jm, *mesh);
                ++m_stats.drawCalls;
                m_stats.triangles +=
                    static_cast<uint32_t>(mesh->indices().size() / 3);
            }
        }
    }

    // ---------------- 地平面参考栅格（编辑器视口）----------------
    // 位置是关键：夹在"不透明"与"透明"之间。
    //   · 吃深度测试 → 墙、柱子、箱子都会正确挡住它（这也是它不做成
    //     ImGui 叠加层的原因）
    //   · 不写深度 + 排在透明之前 → 玻璃之类的透明物能正常叠在它上面
    // 顶点一个都不要：4 个 gl_VertexIndex 拼出铺满 extent 的四边形，
    // 格线图案全在片元里按像素算（见 assets/shaders/grid.frag）。
    const bool terrainPresent =
        m_terrain && m_terrain->ready() && m_terrain->instanceCount() > 0;
    // 有地形时栅格退场（见 GridSettings::hideWhenTerrain）。
    // 只在那里打一次日志：这条路径每帧都会走到，逐帧打日志会淹掉 Console。
    const bool gridSuppressed = m_grid.hideWhenTerrain && terrainPresent;
    if (gridSuppressed != m_gridSuppressedLogged) {
        m_gridSuppressedLogged = gridSuppressed;
        VK_LOG_INFO("GRID-SUPPRESS on=%d reason=terrain instances=%d",
                    gridSuppressed ? 1 : 0,
                    m_terrain ? static_cast<int>(m_terrain->instanceCount()) : 0);
    }
    if (m_gridEnabled && m_gridPipeline && !gridSuppressed) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                          m_gridPipeline->get());

        // 淡出距离收在栅格自己的边界（extent）与远平面以内：
        //   · 超过 extent → 淡出在方块外面才走完，方块的边会留一条硬边；
        //   · 超过远平面 → "淡出"永远发生不了，地平线处会突然截断。
        // 这两个都是**距栅格中心**的距离（见 GridSettings 的注释）。
        const float far = scene.camera().farPlane();
        const float fadeEnd =
            std::min(std::min(m_grid.fadeEnd, m_grid.extent), far * 0.95f);

        GridPushConstants gpc;
        gpc.params = glm::vec4(m_grid.extent, glm::max(m_grid.minorStep, 1e-3f),
                               glm::max(m_grid.majorStep, 1e-3f),
                               m_grid.planeOffset);
        gpc.color = glm::vec4(m_grid.color, m_grid.alpha);
        gpc.fade = glm::vec4(std::min(m_grid.fadeStart, fadeEnd * 0.9f),
                             fadeEnd, glm::max(m_grid.lineWidthPx, 0.5f),
                             m_grid.minorStrength);

        vkCmdPushConstants(cmd, m_gridPipeline->layout(),
                           VK_SHADER_STAGE_VERTEX_BIT |
                               VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(gpc), &gpc);
        vkCmdDraw(cmd, 4, 1, 0, 0);
    }

    // ---------------- 地形（W4-2）：独立管线，前向 Pass 内 ----------------
    // 位置：不透明几何之后、透明之前。
    //   · 放在不透明之后：深度预通道已经写过木箱/角色的深度，地形被它们
    //     正确遮挡（地形的片元吃 early-Z，山后面的箱子不会被地面盖住）；
    //   · 放在透明之前：玻璃之类的混合物体仍然叠在地形之上，顺序不变。
    // ⚠ 它换过管线 → 变体绑定缓存作废（下面那行 boundMask 一起处理）。
    if (m_terrain && m_terrain->ready() && m_terrain->instanceCount() > 0) {
        const glm::vec3 terrainCam = scene.camera(m_viewCameraIndex).position();
        m_terrainTriangles = m_terrain->record(cmd, terrainCam);
        boundMask = kBindsNothing;
    } else {
        m_terrainTriangles = 0;
    }

    // ⚠ 栅格管线刚把管线绑定改掉了 → 变体绑定的缓存作废。
    // 不重置的话，第一个透明物体若掩码恰好与"栅格之前绑的那个"相同，
    // 就会跳过重绑，直接拿栅格管线去画几何（栅格没有顶点缓冲，
    // 结果是一堆乱画的三角形）。这是"缓存绑定状态"最容易踩的坑。
    boundMask = kBindsNothing;

    // ---------------- 草（#472）----------------
    // 栅格之后、透明之前：草写深度，玻璃之类的混合物体仍叠在它上面。
    // 它换过自己的管线 → 下面的透明物体必须强制重绑变体。
    // 没有启用的 HairFurComponent 时 instanceCount()==0，一条命令都不录，
    // 老场景逐像素不变。
    if (m_grass && m_grass->ready() && m_grass->instanceCount() > 0) {
        m_grass->record(cmd, m_currentFrame);
        boundMask = kBindsNothing;
    }

    // ---------------- 透明（按到相机距离降序）----------------
    // 同一 subpass 内图元按提交顺序光栅化，所以绘制列表的排序顺序就是混合
    // 顺序（列表在 buildDrawLists 里已按距离降序排好，也顺带做过视锥剔除）。
    // 不排序的话，近处的透明物先画就会被远处的"盖"上一层。
    if (!m_transparentDraws.empty()) {
        if (rhi::Pipeline* dbgPipe = viewModeDebugPipeline()) {
            // 调试模式同样覆盖透明队列（Wireframe 透视全部边线 /
            // Overdraw 统计所有提交的三角形）
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              dbgPipe->get());
            for (const DrawItem& it : m_transparentDraws) {
                drawMesh(cmd, m_forwardPipelines.layout(), it.model,
                         *it.material, *it.mesh, 1, it.morphSlot, it.jointBase,
                         it.firstIndex, it.indexCount);
            }
        } else {
            for (const DrawItem& it : m_transparentDraws) {
                bindForwardVariant(cmd, it.keywords, boundMask,
                                   m_stats.variantSwitches);
                drawMesh(cmd, m_forwardPipelines.layout(), it.model,
                         *it.material, *it.mesh, 1, it.morphSlot, it.jointBase,
                         it.firstIndex, it.indexCount);
            }
        }
    }

    vkCmdEndRenderPass(cmd);
    tsEnd(render::GpuTimer::kForward);
    }   // kRecForward 结束（后处理从下一行起算 kRecPost）

    // 从这里到 vkEndCommandBuffer 全部算"后处理与收尾"：水面 / 粒子 /
    // FrameGraph / offscreen / 后处理链。规模层压测关心的是"CPU 录制时间
    // 花在哪"，这一段与几何数量基本无关（它跟的是屏幕像素与效果开关），
    // 所以把它单独切出来，才能证明"规模上去之后多出来的时间不在这里"。
    VK_CPU_SCOPE(core::CpuProfiler::kRecPost);

    // ================= Pass 4.1：水面（2026-10-21）====================
    // 位置：前向之后、粒子与 FrameGraph 之前。三条理由：
    //   · 折射要采样"前向画完的场景颜色" → 只能在前向之后（前向内颜色
    //     附件正在被写，同时采样它是 feedback loop，验证层直接报错）；
    //   · 在粒子之前：粒子是叠在场景上的特效，水面属于"场景本体"，
    //     让火花落在水面**之上**才自然；
    //   · 在 FrameGraph 之前：SSR / DoF / Bloom / 色调映射都该作用在
    //     "含水面"的画面上，否则水面是唯一没有泛光的东西。
    //
    // 顺序细节：先把 resolve 图拷一份可采样副本（折射源），再在**本类
    // 自己的 RenderPass** 里把水面画回 resolve 图。两次布局迁移都在
    // copySceneColor 内部完成，出来时 resolve 图仍是 SHADER_READ_ONLY。
    if (m_water && m_water->ready() && m_water->bodyCount() > 0) {
        m_waterTime += m_frameDt;
        m_water->copySceneColor(cmd, m_currentFrame,
                                m_hdrTarget->resolveImage(m_currentFrame));

        const VkExtent2D wext = m_hdrTarget->extent();
        VkClearValue waterClear{};
        VkRenderPassBeginInfo wbi{};
        wbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        wbi.renderPass = m_water->renderPass();
        wbi.framebuffer = m_water->framebuffer(m_currentFrame);
        wbi.renderArea.offset = {0, 0};
        wbi.renderArea.extent = wext;
        wbi.clearValueCount = 1;
        wbi.pClearValues = &waterClear;
        vkCmdBeginRenderPass(cmd, &wbi, VK_SUBPASS_CONTENTS_INLINE);

        VkViewport wvp{};
        wvp.width = static_cast<float>(wext.width);
        wvp.height = static_cast<float>(wext.height);
        wvp.minDepth = 0.0f;
        wvp.maxDepth = 1.0f;
        vkCmdSetViewport(cmd, 0, 1, &wvp);
        VkRect2D wsc{};
        wsc.extent = wext;
        vkCmdSetScissor(cmd, 0, 1, &wsc);

        // set 0（FrameUBO）与主前向共用同一份布局 —— 交给 record 一起绑，
        // 因为它必须排在 vkCmdBindPipeline 之后（布局来自水面管线）。
        const auto& wcam = scene.camera(m_viewCameraIndex);
        m_waterTriangles = m_water->record(
            cmd, m_currentFrame, m_waterTime, wcam.nearPlane(),
            wcam.farPlane(), frame.globalUBOSet);
        vkCmdEndRenderPass(cmd);
    } else {
        m_waterTriangles = 0;
    }

    // ---- Hi-Z 遮挡剔除：建金字塔 + 测本帧候选（R2-1）----
    // 放在前向 pass 之后：此刻深度附件已是"只读 + 被写完"，正是 Hi-Z 的
    // 唯一输入。结果写进 vis SSBO，两帧后由 CPU 回读（见 drawFrame）。
    // 关闭时零 compute，逐像素回到基线。
    //
    // ⚠ MDI 打开时不走这里：金字塔与测试已经在 Pass 2.5（深度预通道之后、
    //   前向之前）做过了，这里再录一遍纯属重复计算。
    if (m_occlusionCullingEnabled && !m_mdiEnabled && m_hiz && m_hiz->ready()) {
        m_hiz->record(cmd, m_currentFrame,
                      m_hdrTarget->depthImage(m_currentFrame), m_viewProj,
                      m_hizBiasNdc);
    }

    // ================= Pass 4.2：GPU 粒子（R6-1）=====================
    // 位置：前向之后、FrameGraph 之前。三条理由：
    //   · 前向**之后** —— 粒子是叠在场景上的（loadOp = LOAD），而且它
    //     要采场景深度做遮挡 + 软化，深度必须已经写完全；
    //   · FrameGraph **之前** —— 屏幕空间链（SSGI/SSR/DoF/运动模糊）与
    //     后处理（泛光/色调映射）都该作用在"含粒子"的画面上。放到链
    //     之后，火花的泛光就没了，而且色调映射会把粒子当背景处理；
    //   · 与前向共享**同一条命令缓冲** —— 模拟 compute 与绘制之间只隔
    //     显式屏障，不需要第二次 submit 与额外的帧延迟。
    //
    // 关闭 / 没有发射器 / 已冻结到停止模拟时**零 compute**；时戳
    // begin/end 无条件打（紧挨 → 读数 ≈0，正好标记"未激活"，与 SSAO /
    // FrameGraph 段同一条约定：被复位却不写的 query 会永远 unavailable，
    // 拖累整批 vkGetQueryPoolResults 返回 NOT_READY）。
    tsBegin(render::GpuTimer::kParticles);
    {
        const bool fxLive = m_particles && m_particles->ready() &&
                            m_particleSettings.enabled &&
                            m_particleEmitterCount > 0;
        if (fxLive) {
            const bool frozen = particleFrozen();
            if (!frozen) {
                const uint32_t hz = m_particleSettings.simHz > 0
                                        ? m_particleSettings.simHz
                                        : 60u;
                // 单帧步长只由 simHz 决定（见下），所以"给定步号"就能完全
                // 复现粒子状态。
                const float dt = 1.0f / static_cast<float>(hz);

                // ---- 用**真实经过的时间**去凑固定步长 ------------------
                //
                // 以前是"每渲染帧 = 一步 dt"，于是模拟速度直接乘上了渲染
                // 帧率：编辑器空场景能跑到 500+ fps，粒子就快 8 倍
                //（`FX-DUMP` 里 dispatches 和渲染帧号一样大，一眼能看出来 ——
                //  一个 lifetime=30s 的粒子在 9 秒内就被推进了 80 秒）。
                //
                // Unity / Blender 的粒子都是按**墙钟时间**走的，所以这里
                // 补上标准的固定步长累加器：
                //
                //     累积真实 dt → 攒够一个 dt 就走一步，余数留给下一帧
                //
                // 两边的好处都保住：
                //   · 速度与帧率无关（高帧率不再"快放"、低帧率不再"慢放"）；
                //   · 仍是**固定步长**，所以 MYVK_FX_FREEZE=N 依然表示
                //     "第 N 步之后"，跨机器可复现 —— 只是它现在等价于
                //     N/hz 秒的模拟时间，而不是 N 个渲染帧。
                m_particleSimAccum += m_frameDt;
                uint32_t steps = 0;
                while (m_particleSimAccum >= dt &&
                       steps < kMaxSimStepsPerFrame) {
                    m_particleSimAccum -= dt;
                    ++m_particleSimFrame;
                    ++steps;
                }
                // 攒了太多（拖窗口 / 断点后回来）就**放弃**追平，不要想着
                // 一次补几百步把帧率拖死 —— 粒子跳一下就过去了。
                if (steps >= kMaxSimStepsPerFrame) {
                    m_particleSimAccum = 0.0f;
                }

                // ---- Prewarm：把模拟时钟向前拨（只在开场做一次）----
                // 见 collectParticleEmitters 末尾：固定步长下"先跑一整轮"
                // 与"把时钟拨过去"完全等价，而后者只要一条赋值。
                if (m_particlePrewarmSteps > 0) {
                    m_particleSimFrame += m_particlePrewarmSteps;
                    for (uint32_t s = 0; s < 8; ++s) {
                        m_particleSlotFrame[s] = m_particleSimFrame;
                    }
                    VK_LOG_INFO("FX-PREWARM: simulation clock advanced by %u "
                                "steps (%.2fs) -- the emitter starts in "
                                "steady state",
                                m_particlePrewarmSteps,
                                static_cast<double>(
                                    static_cast<float>(
                                        m_particlePrewarmSteps) /
                                    static_cast<float>(hz)));
                    m_particlePrewarmSteps = 0;
                }

                // ⚠ **即使一步都没凑出来也要派发**。upload() 每帧会把
                //   计数器清零（resetCounters），而计数器是由这一趟 compute
                //   重新累加出来的 —— 跳过派发就会留下"计数器全是 0、间接
                //   命令还是上一帧的值"的不一致状态（FX-DUMP 里表现为
                //   alive=0 而 inst=(1,0)，看着像渲染坏了，其实是诊断在说谎）。
                //   步数为 0 时 dtSlot = 0，着色器里 age/速度/位置都不动，
                //   只把紧凑表重建一遍 —— 代价可以忽略（整段 0.02 ms）。
                {
                    const float t = static_cast<float>(m_particleSimFrame) * dt;

                    // ⚠ 本槽自上次模拟以来经过的**步数**。池按 frame-in-flight
                    //   槽分开，所以每个槽每 framesInFlight 帧才被派发一次；
                    //   这里一次补上漏掉的那些步，否则每个池的模拟时间只以
                    //   1/framesInFlight 的速度前进（画面看着"正常"，只是所有
                    //   粒子都慢了一倍 —— 只有计数器能看出来）。上面那个
                    //   累加器让"漏步"成为常态，这条补偿不能省。
                    const uint32_t slot = m_currentFrame;
                    const uint32_t elapsedFrames =
                        m_particleSimFrame - m_particleSlotFrame[slot];
                    const float dtSlot =
                        static_cast<float>(elapsedFrames) * dt;

                    fx::ParticleSystem::SimPush push{};
                    push.timing = glm::vec4(
                        dtSlot, t, static_cast<float>(m_particleSimFrame),
                        static_cast<float>(m_particleEmitterCount));
                    push.pool = glm::vec4(
                        static_cast<float>(
                            m_particleSettings.perEmitterCapacity),
                        static_cast<float>(m_particles->capacity()), 0.0f, 0.0f);
                    // 本趟真正推进的步数 = elapsedFrames（0 = 只重建紧凑表）
                    m_particles->recordSimulation(
                        cmd, m_currentFrame, push, m_particleSortCamPos,
                        m_particleSortMode);
                    m_particleSlotFrame[slot] = m_particleSimFrame;
                }

                // ---- Rate over Distance：提交本帧的位移 ------------------
                // 只有**真的走了一步**的帧才提交 —— 否则"渲染帧多跑几帧"
                // 会让距离发射量与帧率挂上钩（就是刚修掉的那个问题的
                // 另一个化身）。提交之后 pending 归零，下一次推进时
                // dist.y（= 已提交值）正好等于上一次推进的时刻。
                for (size_t i = 0; i < m_particleDistPending.size(); ++i) {
                    m_particleDistCommitted[i] += m_particleDistPending[i];
                    m_particleDistPending[i] = 0.0f;
                }
            } else if (m_particleFreezeLogged != m_particleSimFrame) {
                // 冻结是一次性事件，只打一行 —— 验证脚本等的是它。
                m_particleFreezeLogged = m_particleSimFrame;
                // ⚠ 措辞别再写 "bit-for-bit"（2026-10-17 改）：池按
                //   frames-in-flight 分槽、每槽停在自己的最后一步，而且
                //   一帧可能补多步 —— 跨运行能保证的是"**同一个 simFrame
                //   上的状态是确定的**"，但"停在第 N 步"这件事本身只到
                //   ±几步。说成逐位一致会让验证脚本写出随机红的断言
                //   （tools/verify_particles.py 的 B1 就被这句话坑过）。
                VK_LOG_INFO("FX-FREEZE frame=%u alive=%u (simulation stopped; "
                            "state at this step is reproducible, the exact "
                            "step reached may differ by a few across runs)",
                            m_particleSimFrame, m_particles->stats().alive);
            }
            // 冻结时**仍然画**：模拟停了，池子里的状态就停在那里，
            // 每帧画出来的都是同一张图（这正是冻结帧的用途）。
            //
            // ⚠ 但"同一张图"要打一点折扣 —— 冻结帧能保证的是**状态**
            //   可复现，不是**像素**可复现。实测（364 颗，FREEZE=120）
            //   两次运行的像素平均差是 1.6~2.1 / 255，来源有两条，都不是
            //   bug、也都关不掉：
            //     ① 池按 frames-in-flight 分槽（本函数上面的 m_frames），
            //        每槽只在自己被派发的那一刻推进（`dtSlot = elapsed*dt`）。
            //        冻结之后各槽就停**各自的最后一步**上，彼此差 1~2 步，
            //        于是粒子位置差 ≈ v·dt。截到哪一槽由墙钟帧号
            //        （m_currentFrame）决定 —— 所以"同一场景跑两次"拍到的
            //        可能不是同一槽。实测这条是主因：**一颗粒子**（速率
            //        2/s、寿命 0.4s）都有 0.0082 的差，而软粒子开关对它的
            //        读数毫无影响（0.008244 vs 0.008244）。
            //     ② 紧凑表（alive list）的顺序来自 compute 里 `atomicAdd`
            //        的完成顺序，本来就**不确定**。加色混合数学上与顺序无关，
            //        但帧缓冲是 8 位 UNORM：每个片元的 `+=` 都要量化一次，
            //        顺序不同 → 舍入路径不同 → 差值随**重叠粒子数**增长。
            //        364 颗 + 软粒子 → 1.59；同一批粒子把软粒子关掉
            //        （fade 变成 0/1，不再有部分覆盖率）→ 0.058。
            //   所以 verify_particles.py 对稠密羽流只断言"差有界 + 状态
            //   逐位一致"，不主张逐像素一致。
            //   （FX-DUMP 的状态字段两次运行**完全一致**：alive/draws/
            //    maxAlive/simFrame/inst 全同 —— 那才是这一条真正的验收面。）
            m_particles->draw(
                cmd, m_currentFrame, frame.globalUBO->get(),
                glm::vec2(static_cast<float>(hdrExtent.width),
                          static_cast<float>(hdrExtent.height)),
                m_camNear, m_camFar);
        }
    }
    tsEnd(render::GpuTimer::kParticles);

    // ========= Pass 4.5：FrameGraph 链（SSGI → SSR → God rays → DoF → 运动模糊）==
    // 全关时零 pass —— PostProcess 直接采样 HDR，逐位回到基线。
    // 相机效果（景深 / 运动模糊）排在这条链的**末尾**：它们作用于"最终
    // 画面"，前面的效果都该先做完（雾、反射、光柱都还要清楚）。
    // 太阳投影（god rays 的光柱源）：把方向光沿 -lightDir 推远成世界
    // 空间一个点再投到屏幕。投影 w>0（相机前方）且 uv 在放宽的屏内
    // （[-0.15, 1.15]，光柱中心允许在屏外一点）才算可见。
    // （时戳 begin/end 无条件打 —— 理由同 SSAO 段：被复位却不写的
    // query 会永远 unavailable，拖累整批读回。）
    tsBegin(render::GpuTimer::kFrameGraph);
    if (render::FrameGraph::chainActive(m_screenSpace, m_effectiveCameraFx) &&
        m_frameGraph) {
        // 本帧生效的相机 = 主视口选中的那台（多相机；0 = 默认）
        const scene::Camera& viewCam = m_viewCameraIndex < scene.cameraCount()
                                           ? scene.camera(m_viewCameraIndex)
                                           : scene.camera();
        const glm::vec3 camPos = viewCam.position();
        const glm::vec3 ld = glm::normalize(scene.light().direction);
        const glm::vec4 clip =
            m_viewProj * glm::vec4(camPos - ld * 500.0f, 1.0f);

        render::FrameGraphInput in{};
        in.invProj = m_invProj;
        in.projCoefs = m_projCoefs;
        in.camera = glm::vec4(m_camNear, m_camFar, 0.0f, 0.0f);
        // 重投影（运动模糊 + TAA）：视图空间点 → 上一帧屏幕 uv。
        // 首帧没有上一帧 → 上一帧 viewProj 取成当前帧 → 速度恒 0
        // （不模糊 / TAA 拿到的历史位置就是自己）。
        in.clipFromView = m_clipFromView;
        in.sunColor = glm::vec4(glm::vec3(scene.light().color) *
                                    (scene.sunVisible()
                                         ? scene.light().intensity
                                         : 0.0f),
                                1.0f);
        if (clip.w > 0.0f) {
            const glm::vec2 uv = glm::vec2(clip.x, clip.y) / clip.w * 0.5f +
                                 0.5f;
            if (uv.x > -0.15f && uv.x < 1.15f && uv.y > -0.15f &&
                uv.y < 1.15f) {
                in.sunUv = uv;
                in.sunVisible = 1.0f;
            }
        }
        // 自动化验证钩子：编辑器的轨道相机重摆让"把太阳摆进画面"在
        // 脚本侧很难稳定复现 —— 允许从环境变量直接指定太阳屏幕坐标
        // （与 MYVK_TILE_SIZE 等钩子同一惯例，正常使用不设即无影响）。
        if (const char* s = std::getenv("MYVK_FG_SUN_UV")) {
            float u = 0.0f, v = 0.0f;
            if (std::sscanf(s, "%f,%f", &u, &v) == 2) {
                in.sunUv = glm::vec2(u, v);
                in.sunVisible = 1.0f;
            }
        }
        m_frameGraph->execute(cmd, m_currentFrame,
                              m_hdrTarget->colorView(m_currentFrame),
                              m_screenSpace, m_effectiveCameraFx, in);

        // 诊断（MYVK_FG_DBG）：太阳投影结果。godrays 没画出来时先看这行
        static const bool sunDbg = std::getenv("MYVK_FG_DBG") != nullptr;
        static uint32_t sunTick = 0;
        if (sunDbg && (sunTick++ % 30) == 1) {
            const glm::vec3 cp = scene.camera().position();
            VK_LOG_INFO("FG-SUN visible=%.0f uv=(%.3f,%.3f) cam=(%.1f,%.1f,"
                        "%.1f) clip=(%.1f,%.1f,%.1f,%.1f)",
                        in.sunVisible, static_cast<double>(in.sunUv.x),
                        static_cast<double>(in.sunUv.y),
                        static_cast<double>(cp.x), static_cast<double>(cp.y),
                        static_cast<double>(cp.z),
                        static_cast<double>(clip.x), static_cast<double>(clip.y),
                        static_cast<double>(clip.z), static_cast<double>(clip.w));
        }
    }
    tsEnd(render::GpuTimer::kFrameGraph);

    // ---------------- Shader 变体自检（MYVK_SHADER_VARIANTS=1）----------------
    // 位置必须在**前向 Pass 之后**：buildDrawLists 只算出"各变体该画几个"，
    // 真正的管线切换次数是刚才那个循环里累加的。放在 buildDrawLists 里读
    // 会读到 m_stats 刚清零的 0（踩过）。
    //
    // 格式刻意做成"key=value + 逗号分隔"，验证脚本直接正则截取：
    //   第 1 条 = 数字（建了几个变体 / 各画几个 / 切换几次 / 强制掩码）
    //   第 2 条 = 掩码到关键字名字的映射（读日志的人不用翻头文件）
    // 每 30 帧一条，和 CULL-STATS / LOD-STATS 同频。
    static const bool varDbg =
        std::getenv("MYVK_SHADER_VARIANTS") != nullptr;
    static uint32_t varTick = 0;
    if (varDbg && (varTick++ % 30) == 1) {
        const std::string draws =
            variantTable(m_stats.variantCounts, m_stats.variantSlotCount);
        VK_LOG_INFO("SHADER-VARIANTS fwd_created=%u depth_created=%u "
                    "switches=%u forced=%d draws=%s",
                    m_forwardPipelines.created(),
                    m_depthPrePipelines.created(), m_stats.variantSwitches,
                    m_forcedKeywordMask, draws.c_str());
        VK_LOG_INFO("SHADER-VARIANTS-BUILT fwd %s",
                    m_forwardPipelines.createdList().c_str());
        VK_LOG_INFO("SHADER-VARIANTS-BUILT depth %s",
                    m_depthPrePipelines.createdList().c_str());
    }

    // ============ 额外的离屏目标（同一条命令缓冲内）============
    // **必须排在 ImGui 之前**：ImGui 的 UI 数据里已经引用了这些离屏图
    // （ImGui::Image 贴图），若在其后渲染，ImGui 采样时那张图还在
    // UNDEFINED 布局（验证层报 VUID-09600）。先渲染 → 图转到
    // SHADER_READ_ONLY → ImGui 再采样。
    tsBegin(render::GpuTimer::kOffscreen);
    recordPreview(cmd);
    // 额外视角（2 号目标，MYVK_EXTRA_VIEW=1）：同主场景、换一台相机。
    if (m_extraTarget && m_extraTarget->ready()) {
        m_extraTarget->setScene(&scene);
        if (scene.cameraCount() > 1)
            m_extraTarget->setCamera(&scene.camera(1));
        recordOffscreenTarget(cmd, *m_extraTarget);
    }
    // 多视口（E07）：同一场景、各自相机。与额外视角走**同一条通道**
    // （recordOffscreenTarget），所以阴影/分簇那些全局缓冲天然共享。
    for (SubviewSlot& s : m_subviews) {
        if (!s.target || !s.target->ready() || !s.camera) continue;
        s.target->setScene(&scene);
        s.target->setCamera(s.camera.get());
        recordOffscreenTarget(cmd, *s.target);
    }
    tsEnd(render::GpuTimer::kOffscreen);

    // ============ Pass 5..N：Bloom + Tonemap → 输出 ==============
    // 模式 A（游戏）：合成直接写交换链，ImGui 在同一个 Pass 内绘制。
    // 模式 B（编辑器视口）：合成写离屏图；再单独一个 Pass 清交换链并画
    //   ImGui —— Viewport 面板用 ImGui::Image 把那张离屏图贴进子窗口。
    const auto overlay = [this](VkCommandBuffer c) { m_imgui->render(c); };

    // ---- 游戏 UI / HUD（U2）：Post 输出 pass 内、ImGui overlay **之前** ----
    //
    // 三条闸门，缺一不可：
    //   ① 通道建好了（ui.enabled 且 init 成功）；
    //   ② 这一帧**真的有东西要画**（`hasUiContent()`）—— 没有的话我们连
    //      回调都不建，于是行为与"没有这条通道"逐位相同（默认关的守卫）；
    //   ③ 编辑器视口（模式 B）要额外过 `ui.hudInEditor`：默认 false，
    //      否则几十条编辑器像素基线会整体漂。
    // pass 由 PostProcess 在包装里给定（模式 A = 交换链 pass、模式 B = 离屏
    // pass）—— 这里**不许**自己按 m_post->offscreen() 猜，猜错了就是管线不兼容。
    PostProcess::GameUiDrawFn gameUi;
    if (m_uiRenderer && m_uiRenderer->ready() && ui2::hasUiContent() &&
        (!m_post->offscreen() || ui2::settings().hudInEditor)) {
        gameUi = [this](VkCommandBuffer c, VkRenderPass pass) {
            m_uiRenderer->recordFrameUi(c, m_currentFrame,
                                        m_post->outputExtent(), pass);
        };
    }

    tsBegin(render::GpuTimer::kPost);
    m_post->renderScene(cmd, imageIndex, m_currentFrame, overlay, gameUi);
    if (m_post->offscreen()) {
        m_post->renderUiToSwapchain(cmd, imageIndex, overlay);
    }
    tsEnd(render::GpuTimer::kPost);

    VK_CHECK(vkEndCommandBuffer(cmd));
}

void Renderer::drawFrame(scene::Scene& scene) {
    // ---- P1：设备已丢失 → 整帧跳过 ----
    // 以前这里会继续 submit/present，于是一次真故障刷出几十条验证层错误，
    // 最后才有一句看不出根因的 "vkQueueSubmit failed"。现在第一帧就隔离，
    // 主循环在帧末走 tryRecover() / 有序停机（见 core/Application.cpp）。
    if (rhi::deviceLoss().shouldSkipFrame()) return;

    // ---- 本帧 dt（自动曝光的适应速度用）----
    // 首帧没有上一帧时间 → 用 60fps 的估计值（不影响后续帧）。
    {
        const auto now = std::chrono::steady_clock::now();
        if (m_hasPrevFrame) {
            const float d = std::chrono::duration<float>(now - m_lastFrameTime).count();
            // 夹到 [1/1000s, 0.25s]：拖窗口 / 断点后回来不会一次拉到底
            m_frameDt = std::min(std::max(d, 0.001f), 0.25f);
        }
        m_lastFrameTime = now;
        // 风场时钟与 m_waterTime 同一口径（累加而不是读系统时间）：暂停 /
        // 逐帧调试时树跟着停，重放同一段录像也是同一个相位。
        // ⚠ 放在**这里**而不是 uploadSceneState 里：后者每帧可能被离屏目标
        //   调多次（角色预览 / 额外视角），在那里累加会把时间跑得比真实
        //   时间快 N 倍 —— 症状是"预览窗里的树摆得比主视口快"。
        if (!m_foliageWindTimeFrozen) m_foliageWindTime += m_frameDt;
    }

    // ---- 相机效果：叠加后处理体积的覆盖，得到本帧生效值 ----
    // 色差 / 暗角在这里下发到 PostProcess 的合成 push；景深 / 运动模糊
    // 由 recordFrame 里的 FrameGraph 链直接读 effectiveCameraEffects()。
    // ⚠ 必须排在下面的尺寸重建之前：那些路径要根据"链是否激活"决定
    //   PostProcess 的输入接到哪（链输出 / HDR 本尊），而 dof / motionBlur
    //   可能被后处理体积打开 —— 用上一帧的生效值会漏接一次。
    updateCameraEffects(scene);

    // ---- 天空参数改动 → 节流重烘 IBL ----
    // 必须排在下面所有录制之前：rebuild() 内部要提交一次性命令缓冲并
    // vkQueueWaitIdle，正在录制的东西会被打断。
    // 节流逻辑见 setSkyParams / tickSkyRebuild 的说明：背景实时、IBL 6 帧。
    // 昼夜循环必须排在 tickSkyRebuild 之前：它会改 m_skyParams 并置
    // m_skyDirty，rebuild 要读到最新的那一份。
    tickTimeOfDay(scene);
    tickSkyRebuild();

    // ---- 选中轮廓高光：告诉后处理这一帧跑不跑检测 ----
    // 判据只看"编辑器有没有交选中集合"，不看 m_outlineDrawn ——
    // 那个数是**本帧**深度预通道跑完之后才有的（见 recordDepthPrePass），
    // 拿它当门闸会永远慢一帧。没有选中物时这里直接关掉，合成里整段跳过。
    if (m_post) m_post->setSelectionOutlineMask(!m_outlineIds.empty());

    if (m_window.takeResizeFlag()) {
        recreateSwapchain();
    }
    // 编辑器拖动了视口面板 → 重建整套离屏链
    if (m_viewportDirty) {
        applyViewportSize();
    }
    // 多视口（E07）：子视口尺寸变了就重建它们那几个离屏链。
    // 必须在这里（waitIdle 只能在录制之前）—— 与 applyViewportSize 同理。
    applySubviewTargets();
    // ImGui 面板可能改了分簇参数 → 重建簇缓冲
    if (m_lighting->needsRebuild()) {
        const VkExtent2D e = renderExtent();
        m_lighting->recreate(e.width, e.height);
        writeGlobalDescriptors();
    }

    // ---- 屏幕空间效果接线检测 ----
    // 每帧只比对开关位，变化才付代价：
    //   · FrameGraph 链激活翻转 → PostProcess 的输入视图换源（链输出
    //     或 HDR 本尊），必须 waitIdle 后重建它的 framebuffer/描述符；
    //   · SSAO 开关翻转 → binding 14 从白图换到遮蔽图（或反之），
    //     重写 set 0 即可，无资源重建。
    const bool chainWanted =
        render::FrameGraph::chainActive(m_screenSpace, m_effectiveCameraFx);
    if (chainWanted != m_chainWired) {
        m_chainWired = chainWanted;
        rewirePostInput();
    }
    if (m_screenSpace.ssao != m_ssaoWired) {
        m_ssaoWired = m_screenSpace.ssao;
        writeGlobalDescriptors();
    }
    // 延迟贴花（R4-4）开关翻转 → binding 20..22 从全透明图换到 DBuffer
    // （或反之）。与 SSAO 同一套路：只重写 set 0，没有任何资源重建。
    // 判据带上 ready()：分辨率重建那一帧 m_decals 还没准备好接深度图，
    // 此时不能把 DBuffer 接上去（会采到未初始化的图）。
    {
        const bool on = m_screenSpace.decals && m_decals && m_decals->ready();
        if (on != m_decalsWired) {
            m_decalsWired = on;
            writeGlobalDescriptors();
        }
    }

    // ---- shader 热重载：外部构建器更新了 .spv → 帧边界重建管线 ----
    // 放在 fence 等待之前：waitIdle 保证重建时 GPU 上没有任何命令在跑。
    pollShaderReload();

    auto& frame = m_frames[m_currentFrame];
    VkDevice dev = m_device->get();

    // ---- 等本 slot 的上一帧跑完 ----
    // ⚠ 这是 CPU 侧最容易看错的一段：数值大**不代表我们在干活**，恰恰相反
    //   ——它说明 CPU 已经把该提交的都提交完了，正在等 GPU（vsync 打开时
    //   还会被呈现节流）。所以它必须与 `record` 分开记，否则"渲染很慢"
    //   永远分不清是"录制太重"还是"GPU 跑不动"。
    {
        VK_CPU_SCOPE(core::CpuProfiler::kRenderWait);
        vkWaitForFences(dev, 1, &frame.inFlightFence, VK_TRUE, UINT64_MAX);
    }

    // ---- GPU 时戳读回（R0-1）----
    // fence 已过 → 本 slot 上一轮的 20 个 query 一定已写入。结果留在
    // GpuTimer 自身（m_stats 稍后会被整块清零，放不住）。首帧 query
    // 还没提交过，readFrame 返回 false 直接跳过。
    // 诊断（MYVK_GPU_TIMING=1）：每 30 帧一行，与 CULL-STATS /
    // SHADER-VARIANTS 同频。格式 key=value，验证脚本直接正则截取。
    if (m_gpuTimer && m_gpuTimer->readFrame(m_currentFrame)) {
        static const bool timingDbg =
            std::getenv("MYVK_GPU_TIMING") != nullptr;
        static uint32_t timingTick = 0;
        if (timingDbg && (timingTick++ % 30) == 1) {
            VK_LOG_INFO(
                "GPU-TIMING frame=%.2f shadows=%.2f local_sh=%.2f "
                "depth=%.2f decals=%.2f ssao=%.2f cluster=%.2f forward=%.2f "
                "particles=%.2f framegraph=%.2f offscreen=%.2f post=%.2f",
                static_cast<double>(m_gpuTimer->lastTotalMs()),
                static_cast<double>(m_gpuTimer->lastMs(0)),
                static_cast<double>(m_gpuTimer->lastMs(1)),
                static_cast<double>(m_gpuTimer->lastMs(2)),
                static_cast<double>(m_gpuTimer->lastMs(3)),
                static_cast<double>(m_gpuTimer->lastMs(4)),
                static_cast<double>(m_gpuTimer->lastMs(5)),
                static_cast<double>(m_gpuTimer->lastMs(6)),
                static_cast<double>(m_gpuTimer->lastMs(7)),
                static_cast<double>(m_gpuTimer->lastMs(8)),
                static_cast<double>(m_gpuTimer->lastMs(9)),
                static_cast<double>(m_gpuTimer->lastMs(10)));
        }
    }

    // ---- 动态分辨率：按 GPU 帧耗时调 renderScale（R1-4）----
    // 位置：in-flight 栅栏之后（时戳已可读）、本帧任何命令录制之前。
    // 缩放比一变就要重建整套随分辨率走的资源 —— 由 updateDynamicResolution
    // 内部做量化 + 冷却（≥12 帧），不会每帧重建。
    if (m_post && m_post->settings().dynamicRes) {
        const float gpuMs = m_gpuTimer ? m_gpuTimer->lastTotalMs() : -1.0f;
        const float prevScale = m_post->settings().renderScale;
        const bool changed = m_post->updateDynamicResolution(gpuMs);
        if (m_drsDbg) {
            VK_LOG_INFO("DRS scale=%.3f prev=%.3f ms=%.2f smooth=%.2f "
                        "render=%ux%u frame=%u",
                        static_cast<double>(m_post->settings().renderScale),
                        static_cast<double>(prevScale),
                        static_cast<double>(m_post->drsLastFrameMs()),
                        static_cast<double>(m_post->drsSmoothedMs()),
                        renderExtent().width, renderExtent().height,
                        static_cast<unsigned>(m_currentFrame));
        }
        if (changed) applyRenderScale();
    } else if (m_post && m_post->settings().renderScale != 1.0f) {
        // 总开关关掉后兜底复原（面板取消勾选时走这一支）
        m_post->updateDynamicResolution(-1.0f);
        applyRenderScale();
    }

    // 栅栏已过 → GPU 不再访问本帧的统计缓冲，可以安全回读
    m_lighting->beginFrame(m_currentFrame);

    // ---- 分簇遥测（MYVK_CLUSTER_DBG=1）----
    //
    // 为什么需要这一行：`ClusteredLighting::stats()` 一直在回读
    // maxLightsInCluster / overflowClusters / totalAssignments / emptyClusters，
    // 但**从来没有任何出口**把它们打出来 —— 于是"分簇在规模下还成立吗"
    // 这个问题在磁盘上无法回答（2026-12-10 规模层压测时发现的缺口）。
    //
    // 与 CULL-STATS / MDI-STATS / BINDLESS-STATS 同一条约定：
    //   · 只在真的打开诊断时打，关闭时日志里连一行痕迹都不该有；
    //   · 每 30 帧一条，否则日志被刷爆。
    //
    // 读法（`docs/scale_evidence_2026-12-10.md` 用它下结论）：
    //   · `overflow>0` = 有簇被 maxLightsPerCluster 截断 → **正在漏光**，
    //     不是"性能问题"而是**画面错误**；
    //   · `max` 贴近 `cap` 就是在溢出边缘，调 cap 或减灯；
    //   · `avg` 是片元着色器循环次数的期望值 —— 它随灯数线性涨，
    //     是"分簇本身几乎免费"这句话在规模下成立与否的判据；
    //   · `lights` vs `uploaded`（2026-12-11 加）：前者是**场景里的灯数**，
    //     后者是**真正写进 SSBO 的灯数**。`ClusteredLighting::kMaxLights`
    //     是 512，超过就截断 —— 只打 `lights` 会让"1024 盏灯全参与了"
    //     和"1024 盏灯被砍掉一半"在数据里长得一模一样。两者不等就是
    //     **有一半灯根本没进画面**，必须能一眼看出来。
    {
        static const bool clusterDbg = std::getenv("MYVK_CLUSTER_DBG") != nullptr;
        static uint32_t clusterTick = 0;
        if (clusterDbg && m_lighting && (clusterTick++ % 30) == 1) {
            const render::ClusterStats& cs = m_lighting->stats();
            VK_LOG_INFO(
                // ⚠ 不用 `%zu`：这套 MinGW 工具链的格式检查器不认 `z`
                //   （运行期 UCRT 是支持的，历史数据也对得上），但它会把
                //   整条格式串判成"未知转换符"并级联报出一串假告警，
                //   把真正的告警淹掉。按本仓库既有约定显式转 unsigned long long。
                "CLUSTER-STATS lights=%llu uploaded=%u grid=%ux%ux%u clusters=%u "
                "max=%u cap=%u overflow=%u assignments=%u empty=%u avg=%.2f "
                "cull=%d slices=%u",
                static_cast<unsigned long long>(m_lightScratch.size()),
                m_lighting->uploadedLightCount(),
                cs.clusterX, cs.clusterY, cs.clusterZ,
                cs.clusterCount, cs.maxLightsInCluster,
                m_lighting->config().maxLightsPerCluster, cs.overflowClusters,
                cs.totalAssignments, cs.emptyClusters,
                static_cast<double>(cs.avgLightsPerCluster()),
                m_clusterCullingEnabled ? 1 : 0, m_lighting->config().depthSlices);
        }
    }

    // ---- 材质页表复位（R2-3）----
    // 同样必须在 in-flight 栅栏之后：页表按帧槽分离，本槽上一轮的使用者
    // 已经跑完，所以"整表重写"不会撕裂任何在途读取。页号只在**帧内**
    // 稳定，跨帧可能变 —— 所以它必须逐 draw push，不能缓存在材质上。
    if (m_bindless) m_bindless->beginFrame(m_currentFrame);

    // ---- 自动曝光回读 + 适应（R1-2）----
    // 与上面同一位置、同一条理由：本 slot 的 in-flight 栅栏刚过，
    // 两帧前那份"平均亮度"结果一定是完整的（HOST_COHERENT 直接读）。
    // 必须在 recordFrame 之前 —— 本帧合成用的就是这里算出的曝光。
    if (m_post) m_post->beginFrame(m_currentFrame, m_frameDt);
    if (m_autoExposureDbg && m_post) {
        const render::PostSettings& ps = m_post->settings();
        VK_LOG_INFO(
            "AUTOEXP enabled=%d exposure=%.5f manual=%.5f avgLog2=%.4f "
            "avgLum=%.5f target=%.5f raw=%.5f samples=%.0f frame=%u",
            ps.autoExposure ? 1 : 0,
            static_cast<double>(m_post->effectiveExposure()),
            static_cast<double>(ps.exposure),
            static_cast<double>(m_post->autoExposureAvgLog2()),
            static_cast<double>(m_post->autoExposureAvgLum()),
            static_cast<double>(m_post->autoExposureTarget()),
            static_cast<double>(m_post->autoExposureTargetRaw()),
            static_cast<double>(m_post->autoExposureSamples()),
            static_cast<unsigned>(m_currentFrame));
    }

    // ---- 色彩分级 LUT 的诊断日志（R1-3）----
    // 每帧一行 LUT-INFO：开关 / 混合权重 / 是否恒等 / 一个对比度读数。
    // 回归脚本靠它 + 截图对照断言"恒等 = 画面不变"与"改参 = 显著变化"。
    if (m_colorGradingDbg && m_post) {
        const render::PostSettings& ps = m_post->settings();
        VK_LOG_INFO(
            "LUT-INFO enabled=%d blend=%.4f identity=%d size=%u "
            "contrast=%.4f saturation=%.4f lift=%.4f gamma=%.4f gain=%.4f",
            ps.colorGrading ? 1 : 0, static_cast<double>(ps.cgLutBlend),
            m_post->lutIdentity() ? 1 : 0,
            static_cast<unsigned>(render::PostProcess::kLutSize),
            static_cast<double>(ps.cgContrast),
            static_cast<double>(ps.cgSaturation),
            static_cast<double>(ps.cgLift[1]),
            static_cast<double>(ps.cgGamma[1]),
            static_cast<double>(ps.cgGain[1]));
    }

    // ---- Hi-Z 遮挡剔除回读（R2-1）----
    // 与上面同一位置、同一条理由：本 slot 的 in-flight 栅栏刚过，两帧前
    // 那份"AABB 可见性"结果一定已经写完。vis 的下标对应**两帧前**那次
    // uploadAabbs 的顺序，所以要用同一个槽记下的实体表还原成实体集合。
    // 必须在 uploadSceneState → buildDrawLists **之前**（那里会用它过滤）。
    //
    // R2-2 打开时走另一条路：不透明可见性**不回读**（GPU 在 mdi_compact.comp
    // 里自己紧凑化），只回读"每条间接命令真正画了几个实例"这一个数 ——
    // 回读量从 O(物体数) 降到 O(批数)，这也是 R2-1 那条两帧延迟的根源
    // 在 R2-2 里被彻底拿掉的原因。
    if (m_mdiEnabled && m_mdi) {
        m_occludedSet.clear();
        m_hizSlotEntities[m_currentFrame].clear();
        m_mdi->readBack(m_currentFrame);
    } else if (m_occlusionCullingEnabled && m_hiz && m_hiz->ready()) {
        m_hiz->beginFrame(m_currentFrame);
        m_occludedSet.clear();
        const std::vector<uint8_t>& flags = m_hiz->visFlags();
        const std::vector<ecs::Entity>& ents = m_hizSlotEntities[m_currentFrame];
        const size_t n = std::min(flags.size(), ents.size());
        for (size_t i = 0; i < n; ++i) {
            if (!flags[i]) m_occludedSet[ents[i].id] = 1;
        }
        if (m_hizDbg) {
            const render::HiZStats& hs = m_hiz->stats();
            VK_LOG_INFO("HIZ-STATE enabled=1 tested=%u occluded=%u "
                        "mips=%u size=%ux%u frame=%u",
                        hs.objects, hs.occluded, hs.mipCount, hs.extentW,
                        hs.extentH, static_cast<unsigned>(m_currentFrame));
        }
    } else {
        m_occludedSet.clear();
        // 关闭期间也清掉本槽的实体表：下次重新打开时，本槽的 vis 里可能
        // 还留着"上一次打开时"的数据，但实体表已被清空 → n=min=0 →
        // 不会拿旧 vis 去剔对不上的实体（宁可先不剔，两帧后自然恢复）。
        m_hizSlotEntities[m_currentFrame].clear();
    }

    uint32_t imageIndex = 0;
    VkResult acq = vkAcquireNextImageKHR(
        dev, m_swapchain->get(), UINT64_MAX, frame.imageAvailable,
        VK_NULL_HANDLE, &imageIndex);
    if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
        recreateSwapchain();
        return;
    }
    // P1：DEVICE_LOST 不是" acquire 失败"，是设备已经死了 —— 不能重建
    // swapchain（那会在死设备上继续调 API），必须走隔离 + 诊断 + 重启。
    if (acq == VK_ERROR_DEVICE_LOST) {
        rhi::deviceLoss().report(acq, "acquire",
                                 static_cast<uint64_t>(m_currentFrame));
        return;
    }
    if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
        throw std::runtime_error("vkAcquireNextImageKHR failed");
    }

    vkResetFences(dev, 1, &frame.inFlightFence);

    // 该交换链图像专属的"渲染完成"信号量（防止与呈现复用冲突）
    VkSemaphore renderFinished = m_renderFinished[imageIndex];

    // ---- 本帧渲染统计清零（buildDrawLists 会重新累积）----
    m_stats = RenderStats{};

    // ---- 反射探针（R5-1，见 render/ReflectionProbe.h）----
    // 位置：in-flight 栅栏之后、主场景 uploadSceneState 之前。
    //   · 栅栏之后 —— 回读缓冲（MYVK_PROBE_DBG）本轮已被 GPU 写完；
    //   · 主上传之前 —— 捕获会改 CPU 侧的绘制列表 / 灯缓存 / 相机 UBO，
    //     而紧随其后的主 uploadSceneState 会把它们全部按主相机重建。
    // 捕获本身在**独立的一次性命令缓冲**里提交并等待完成（见
    // recordProbeCapture），所以它与主帧不共享任何在途资源。
    if (m_probes) {
        m_probes->pollReadback();
        if (m_probeSettings.enabled) {
            // 面板 / env 改了参数 → 同步进系统（会改布局的字段自动标记重建）。
            m_probes->setSettings(m_probeSettings);
            // MSAA 变了也要重建捕获目标：前向管线是照主 HdrTarget 的
            // render pass 建的，采样数不同就打不开捕获目标的 framebuffer。
            m_probes->setCaptureSamples(m_sampleCount);
            // 懒建：第一次真的启用时才分配显存。
            if (!m_probes->ready()) {
                if (m_probes->ensureResources()) {
                    // 资源从"缺省 cube array"换成真的那张 → set 0 的
                    // binding 23/24 必须重写（与 SSAO / 贴花开关翻转同一套路）。
                    writeGlobalDescriptors();
                    m_probeDataHash = 0;   // 首次必须烘一次
                } else {
                    VK_LOG_ERROR("PROBE: ensureResources failed; "
                                 "reflection probes stay disabled");
                }
            }
            if (m_probes->ready()) {
                const bool need = collectProbes(scene);
                // 探针数据**每帧都传**：盒体位置 / 强度随时可能在编辑器里
                // 被拖动，而采样端读的就是这份表。重捕与否只决定 cube map
                // 的内容是否刷新。
                m_probes->upload(m_probeScratch, m_currentFrame);
                if (need) {
                    recordProbeCapture(scene);
                } else {
                    ++m_probeFramesSinceCapture;
                }
            }
        } else if (m_probes->ready()) {
            // 关着但资源还在：把探针数清零，让 shader 的循环立刻空转。
            // （probeParams.x 也会是 0 —— 两重保险。）
            m_probeScratch.clear();
            m_probes->upload(m_probeScratch, m_currentFrame);
        }
    }

    // ---- GPU 粒子（R6-1，见 fx/ParticleSystem.h）----
    // 位置与探针同一处：in-flight 栅栏之后（回读缓冲本轮已被 GPU 写完）、
    // 主场景 uploadSceneState 之前。
    //
    // 这里做的是**CPU 侧的上传**（发射器表 + 计数器清零 + 上一轮回读）；
    // 真正的 compute / 绘制在 recordFrame 里与主帧共享同一条命令缓冲 ——
    // 所以粒子不占第二次 submit，也不引入额外的帧延迟。
    //
    // 回读的时序约定（与探针的 pollReadback 同）：本帧读的是**上一轮同
    // 槽**的数据。fence 刚等过，GPU 对那块内存的写已经可见。
    if (m_particles) {
        m_particles->pollStats(m_currentFrame);
        if (m_particleSettings.enabled) {
            // 面板 / env 改了参数 → 同步进系统（会改显存布局的字段自动
            // 标记重建）。
            m_particles->setSettings(m_particleSettings);
            // 懒建：第一次真的启用时才分配显存。
            if (!m_particles->ready()) {
                if (m_particles->ensureResources()) {
                    // 刚分配出来的 framebuffer / 深度视图还没接上 ——
                    // 补一次 recreate。ensureResources 内部已经 waitIdle，
                    // 所以此刻重建是安全的。
                    recreateParticles();
                    // 模拟帧号从 0 起：冻结帧（fx.freezeFrame）要能复现
                    // "第 N 次模拟之后"的画面，起点必须确定。
                    m_particleSimFrame = 0;
                    // 累加器一起清零：这里是"全套资源刚建好"的时刻，
                    // 从 0 开始攒时间，第一步不会因为之前攒下的余数提前到来。
                    m_particleSimAccum = 0.0f;
                    // 每个槽的"上次模拟帧号"一起清零 —— 否则重建之后
                    // 第一次模拟会拿到一个巨大的 elapsed（把整段时间一次
                    // 补进去 = 一帧之内喷出几百颗粒子）。
                    for (uint32_t i = 0; i < 8; ++i) m_particleSlotFrame[i] = 0;
                    m_particleFreezeLogged = 0;
                    m_particlePoolWarned = false;
                    // 池是新建的 → 预热标记与距离累积一起作废（否则
                    // "开场预热"这一辈子只会发生在那块已经被丢掉的池子上）。
                    for (size_t i = 0; i < m_particlePrewarmApplied.size(); ++i) {
                        m_particlePrewarmApplied[i] = false;
                    }
                } else {
                    VK_LOG_ERROR("FX: ensureResources failed; particles stay "
                                 "disabled");
                }
            }
            if (m_particles->ready()) {
                // 冻结帧：模拟停了 ⇒ 不重传发射器、也不清计数器。
                // 前者会让"冻住的那一帧"被后来的编辑改掉（冻结的意义就是
                // 画面完全确定），后者会让回读永远是 0（看不出还剩多少粒子）。
                const bool frozen = particleFrozen();
                if (!frozen) {
                    collectParticleEmitters(scene);
                    m_particles->upload(m_particleScratch, m_currentFrame);
                    if (m_particles->stats().dropped > 0) {
                        // 超出 maxEmitters 的发射器被丢掉了 —— 这是"用户加了
                        // 第 9 个发射器但看不到效果"的根因，必须说出来。
                        static bool droppedLogged = false;
                        if (!droppedLogged) {
                            droppedLogged = true;
                            VK_LOG_WARN("FX: %u emitters dropped (max=%u) -- "
                                        "raise MYVK_FX_EMITTERS",
                                        m_particles->stats().dropped,
                                        m_particleSettings.maxEmitters);
                        }
                    }
                }
            }
        } else if (m_particles->ready()) {
            // 关着但资源还在：把发射器表清空 —— 模拟会把全部槽位标死，
            // 紧凑表随之清空，间接命令的 instanceCount 变成 0。
            // （这样"运行中开关粒子"不会留下上一帧的一批粒子停在画面上。）
            m_particleScratch.clear();
            m_particleEmitterCount = 0;
            m_particles->upload(m_particleScratch, m_currentFrame, false);        }
    }

    // ---- 场景状态上传 ----
    // 阴影正交范围 / 局部灯 / FrameUBO（相机与光照）/ **相机视锥 + 本帧
    // 绘制列表**（物体级视锥剔除就在这里发生）/ 蒙皮。
    // 主视口可以用 scene.camera(i)（多相机，MYVK_VIEW_CAM / setViewCameraIndex），
    // 离屏目标走 recordOffscreenTarget 自己那条路。
    const scene::Camera* viewCam =
        (m_viewCameraIndex > 0 && m_viewCameraIndex < scene.cameraCount())
            ? &scene.camera(m_viewCameraIndex)
            : nullptr;
    {
        // 物体级视锥剔除 / Hi-Z 过滤 / 蒙皮 / FrameUBO 全在这一段里发生 ——
        // 它是"CPU 每帧随物体数增长的那部分"，与下面"随 draw call 数增长"
        // 的 record 段分开看，才知道加物体和加绘制各自贵在哪。
        VK_CPU_SCOPE(core::CpuProfiler::kSceneSync);
        uploadSceneState(scene, renderExtent(), true, viewCam);
    }

    // ---- UI 通道的懒建（`set ui.enabled 1` 之后第一次生效的点）----
    // 位置必须在**录制命令之前**：创建要 waitIdle + 传图元，不能夹在
    // 一条正在录制的命令缓冲中间。（此时本帧的 in-flight 栅栏已等过。）
    if (ui2::settings().enabled && !m_uiRenderer) ensureUiRenderer();

    // 录制命令
    {
        VK_CPU_SCOPE(core::CpuProfiler::kRecord);
        recordFrame(frame.commandBuffer, imageIndex, scene);
    }

    // ---- Bindless 统计（R2-3）----
    // 与 CULL-STATS / MDI-STATS 同一条约定：**只在真的开着**的时候打，
    // 关闭时日志里连一行痕迹都不该有（验证脚本据此断言"关 = 零开销"）。
    // 纹理数是"累计注册量"（只增不减，跨帧稳定）；页数是**本帧**用掉的。
    if (m_bindless) {
        const render::BindlessStats& bs = m_bindless->stats();
        m_stats.bindlessTextures = bs.textures;
        m_stats.bindlessPages = bs.framePages;
        static const bool blDbg = std::getenv("MYVK_BINDLESS_DBG") != nullptr;
        static uint32_t blTick = 0;
        if (blDbg && (blTick++ % 30) == 1) {
            VK_LOG_INFO(
                "BINDLESS-STATS textures=%u/%u pages=%u/%u peak=%u "
                "setsBound=%u meshes=%u",
                bs.textures, bs.maxTextures, bs.framePages, bs.pageCapacity,
                bs.maxFramePages, bs.boundSets, m_stats.drawnOpaque);
        }
    }

    // ---- 剔除统计（自动化验证用；MYVK_FRUSTUM_DBG=1 打开）----
    // 放在这里而不是 buildDrawLists 里：灯小球的剔除发生在 recordFrame
    // 内部，只有到这里本帧的统计才完整。
    {
        static const bool dbg = std::getenv("MYVK_FRUSTUM_DBG") != nullptr;
        static uint32_t tick = 0;
        if (dbg && (tick++ % 30) == 1) {
            const scene::Bvh& bvh = scene.spatialIndex();
            const scene::BvhAabb rb = bvh.rootBounds();
            VK_LOG_INFO(
                "CULL-STATS renderables=%u culled=%u drawnOpaque=%u "
                "drawnTransparent=%u gizmosCulled=%u drawCalls=%u tris=%u "
                "enabled=%d nodes=%llu depth=%llu visits=%u "
                "root=(%.1f,%.1f,%.1f)-(%.1f,%.1f,%.1f) "
                "lod=%u/%u/%u/%u lodEnts=%u noLod=%u lodSw=%u "
                "occl=%u occlOn=%d hizMips=%u "
                "mdi=%d mdiSub=%u mdiBatches=%u mdiInst=%u "
                "bl=%d blTex=%u blPages=%u pom=%u decal=%u "
                // ⚠ 新字段**只往行尾追加**，绝不插在中间：`verify_mdi.py` /
                //   `verify_bindless.py` / `verify_hiz.py` 都用**位置敏感的
                //   分组下标**解析这一行（`hizMips=(\d+) mdi=(\d+)` 这种
                //   连续匹配），中间插一个字段会让这三条正则**整条失配**。
                //   行尾追加对它们无影响（都没锚定 `$`）。
                "batches=%u inst=%d",
                m_stats.renderables, m_stats.culledFrustum,
                m_stats.drawnOpaque, m_stats.drawnTransparent,
                m_stats.gizmosCulled, m_stats.drawCalls, m_stats.triangles,
                m_frustumCullingEnabled ? 1 : 0,
                static_cast<unsigned long long>(bvh.nodeCount()),
                static_cast<unsigned long long>(bvh.depth()),
                bvh.lastQueryNodeVisits(), static_cast<double>(rb.min.x),
                static_cast<double>(rb.min.y), static_cast<double>(rb.min.z),
                static_cast<double>(rb.max.x), static_cast<double>(rb.max.y),
                static_cast<double>(rb.max.z),
                m_stats.lodLevelCounts[0], m_stats.lodLevelCounts[1],
                m_stats.lodLevelCounts[2], m_stats.lodLevelCounts[3],
                m_stats.lodEntities, m_stats.trianglesNoLod,
                m_stats.lodSwitches,
                m_stats.culledOcclusion, m_occlusionCullingEnabled ? 1 : 0,
                m_hiz ? m_hiz->mipCount() : 0u,
                (m_mdiEnabled && m_mdi && m_mdi->ready()) ? 1 : 0,
                m_stats.mdiSubmissions, m_stats.mdiBatches,
                m_stats.mdiInstances,
                (m_bindless && m_bindlessEnabled) ? 1 : 0,
                m_stats.bindlessTextures, m_stats.bindlessPages,
                m_stats.parallaxDraws, m_stats.decalDraws,
                // 行尾追加的两个字段（顺序必须与格式串一致）
                m_stats.opaqueBatches, m_instancingEnabled ? 1 : 0);
        }
    }

    // ---- 反射探针自检（R5-1；MYVK_PROBE_DBG=1 打开）----
    // 每 30 帧一条，与 CULL-STATS / LOD-STATS 同频。打的是"捕获真的发生了、
    // 6 个面真的各有内容"——6 面平均亮度来自回读（HOST_COHERENT），
    // 它是**画面之外**的可观测量：即使截图上分辨不出反射，6 个亮度值
    // 也能直接证明捕获管线（6 面相机 → 拷贝 → 回读）整链在跑。
    if (m_probeDbg && m_probes && m_probes->ready() &&
        (m_probeDbgFrame++ % 30) == 1) {
        const render::ReflectionProbeSystem::Stats& ps = m_probes->stats();
        VK_LOG_INFO(
            "PROBE-DUMP enabled=%d count=%u captures=%u size=%u pref=%u "
            "mips=%u readback=%d lum=(%.4f,%.4f,%.4f,%.4f,%.4f,%.4f)",
            m_probeSettings.enabled ? 1 : 0, ps.probeCount, ps.captures,
            ps.captureSize, ps.prefilterSize, ps.mips,
            ps.readbackValid ? 1 : 0, static_cast<double>(ps.faceLum[0]),
            static_cast<double>(ps.faceLum[1]), static_cast<double>(ps.faceLum[2]),
            static_cast<double>(ps.faceLum[3]), static_cast<double>(ps.faceLum[4]),
            static_cast<double>(ps.faceLum[5]));
        // 非黑纹素计数：`lum` 会被"大面积暗 + 一小块亮"压扁到看不出，
        // 这一项直接回答"这一面有没有内容"。
        VK_LOG_INFO("PROBE-NZ +X=%u -X=%u +Y=%u -Y=%u +Z=%u -Z=%u (of %u)",
                    ps.faceNonZero[0], ps.faceNonZero[1], ps.faceNonZero[2],
                    ps.faceNonZero[3], ps.faceNonZero[4], ps.faceNonZero[5],
                    ps.captureSize * ps.captureSize);
        // 每面中心纹素。面序 = +X -X +Y -Y +Z -Z；中心看的是视轴方向。
        VK_LOG_INFO(
            "PROBE-MID +X=(%.3f,%.3f,%.3f) -X=(%.3f,%.3f,%.3f) "
            "+Y=(%.3f,%.3f,%.3f) -Y=(%.3f,%.3f,%.3f) +Z=(%.3f,%.3f,%.3f) "
            "-Z=(%.3f,%.3f,%.3f)",
            static_cast<double>(ps.faceMid[0].x),
            static_cast<double>(ps.faceMid[0].y),
            static_cast<double>(ps.faceMid[0].z),
            static_cast<double>(ps.faceMid[1].x),
            static_cast<double>(ps.faceMid[1].y),
            static_cast<double>(ps.faceMid[1].z),
            static_cast<double>(ps.faceMid[2].x),
            static_cast<double>(ps.faceMid[2].y),
            static_cast<double>(ps.faceMid[2].z),
            static_cast<double>(ps.faceMid[3].x),
            static_cast<double>(ps.faceMid[3].y),
            static_cast<double>(ps.faceMid[3].z),
            static_cast<double>(ps.faceMid[4].x),
            static_cast<double>(ps.faceMid[4].y),
            static_cast<double>(ps.faceMid[4].z),
            static_cast<double>(ps.faceMid[5].x),
            static_cast<double>(ps.faceMid[5].y),
            static_cast<double>(ps.faceMid[5].z));
    }

    // ---- 诊断（MYVK_FX_DBG=1）：GPU 粒子的逐帧观测 ----
    // 与 PROBE-DUMP 同一条约定：每 30 帧一条，只打日志不改渲染行为。
    //
    // alive / spawned 是**GPU 侧**的观测量（compute 用 atomicAdd 数的，
    // 上一轮回读），CPU 完全不知道有几颗粒子在画 —— 所以它是"粒子真的
    // 在跑"的唯一硬证据：即使截图上分辨不出，计数也能证明整链
    //（发射 → 紧凑化 → 计数 → 间接绘制）在动。
    // 冻结帧后 alive 会稳定在同一个值（模拟停住），验证脚本据此断言
    // "同一配置两次运行**状态**逐位一致"。
    // ⚠ 不是"逐像素一致" —— 两条固有不确实性（池分槽 / atomicAdd 顺序）
    //   让像素差有个非零下界，详见本函数上面冻结分支里的长注释。
    //
    // ⚠ `dispatches` 与 `simFrame` 是**两个不同的量**，别混：
    //   dispatches = 模拟 compute 派发了几次（≈ 渲染帧率，每帧一次）；
    //   simFrame   = 模拟推进了几个固定步（= 模拟时刻 × simHz）。
    //   粒子按墙钟时间走之后，两者在高帧率下会差一个数量级
    //   ——"dispatches 远大于 simFrame"就是"速度与帧率解耦"的直接证据。
    //   （以前两者相等，代价是 500 fps 的编辑器里火焰快 8 倍。）
    if (m_particleDbg && m_particles && m_particles->ready() &&
        (m_particleDbgFrame++ % 30) == 1) {
        const fx::ParticleSystem::Stats& fs = m_particles->stats();
        VK_LOG_INFO("FX-DUMP enabled=%d slot=%u emitters=%u alive=%u spawned=%u "
                    "cap=%u draws=%u maxAlive=%u dispatches=%llu readback=%d "
                    "frozen=%d simFrame=%u inst=(%u,%u)",
                    m_particleSettings.enabled ? 1 : 0, m_currentFrame,
                    fs.emitters, fs.alive,
                    fs.spawned, fs.capacity, fs.draws, fs.maxAlive,
                    static_cast<unsigned long long>(fs.simDispatches),
                    fs.readbackValid ? 1 : 0, particleFrozen() ? 1 : 0,
                    m_particleSimFrame, fs.instAdditive, fs.instAlpha);
    }

    // 提交
    VkPipelineStageFlags waitStage =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &frame.imageAvailable;
    si.pWaitDstStageMask = &waitStage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &frame.commandBuffer;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &renderFinished;
    {
        VK_CPU_SCOPE(core::CpuProfiler::kSubmit);
        // P1：显式取 VkResult，让 DEVICE_LOST 走独立路径而不是被 VK_CHECK
        // 折成一条泛化的 "Vulkan call failed" 异常。
        const VkResult sub = vkQueueSubmit(m_device->graphicsQueue(), 1, &si,
                                           frame.inFlightFence);
        if (sub == VK_ERROR_DEVICE_LOST) {
            rhi::deviceLoss().report(sub, "submit",
                                     static_cast<uint64_t>(m_currentFrame));
            return;
        }
        if (sub != VK_SUCCESS) {
            VK_LOG_ERROR("[VK_CHECK] Vulkan error %d at %s:%d",
                         static_cast<int>(sub), __FILE__, __LINE__);
            throw std::runtime_error("vkQueueSubmit failed");
        }
    }

    // 该 slot 的时戳 query 从这一刻起才保证"已提交"——下一次轮到本
    // slot 时（fence 等待之后）允许 readFrame 读它。
    if (m_gpuTimer) m_gpuTimer->markSubmitted(m_currentFrame);

    // 呈现
    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &renderFinished;
    pi.swapchainCount = 1;
    VkSwapchainKHR swap = m_swapchain->get();
    pi.pSwapchains = &swap;
    pi.pImageIndices = &imageIndex;

    // ⚠ present 单独一段：vsync 打开时它会把整帧节流到刷新率，读数直接
    //   等于"我被 vsync 关在外面等了多久"。与 renderWait 一起看才完整 ——
    //   两者都大而 record 很小 = CPU 有空闲，瓶颈在 GPU 或刷新率。
    VkResult pres = VK_SUCCESS;
    {
        VK_CPU_SCOPE(core::CpuProfiler::kPresent);
        pres = vkQueuePresentKHR(m_device->graphicsQueue(), &pi);
    }
    if (pres == VK_ERROR_OUT_OF_DATE_KHR || pres == VK_SUBOPTIMAL_KHR) {
        recreateSwapchain();
    } else if (pres == VK_ERROR_DEVICE_LOST) {
        // P1：present 也要单独报一次（驱动重置常在这里第一次暴露）。
        rhi::deviceLoss().report(pres, "present",
                                 static_cast<uint64_t>(m_currentFrame));
        return;
    } else if (pres != VK_SUCCESS) {
        throw std::runtime_error("vkQueuePresentKHR failed");
    }

    // ---- 重投影（运动模糊 + TAA）的帧间滚动 ----
    // 本帧的未抖动 viewProj 成为下一帧的"上一帧"值。放在这里而不是
    // uploadSceneState 里：那是每帧一份的量（本帧的 m_clipFromView 已经
    // 用它算好了），帧末滚一次即可 —— 首帧 m_prev 已取成当前值，所以
    // 第一帧速度恒 0（不模糊 / TAA 的历史位置就是当前像素）。
    m_prevViewProj = m_curViewProj;
    m_hasPrevFrame = true;

    m_currentFrame = (m_currentFrame + 1) % MAX_FRAMES_IN_FLIGHT;
}

} // namespace render
