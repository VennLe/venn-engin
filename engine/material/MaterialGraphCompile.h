#pragma once
// ============================================================
// material/MaterialGraphCompile —— P2 / Unit-1：L3 优化器与 GLSL 代码生成
//
// ------------------------------------------------------------
// 本文件的边界（docs/material_editor_design_2026-11-23.md §8 校正后）
// ------------------------------------------------------------
// · 纯 CPU：不 include ImGui / Vulkan，不需要 GPU 设备；可在 --selftest 里跑。
// · Unit-1 零渲染风险：不碰 pbr.frag / common.glsl / GpuMaterialPage /
//   Bindless.* / VariantPipelines.* / ShaderKeywords.* / CMakeLists.txt，
//   不产生 .spv，不改任何既有 .spv 的字节。
// · 生成物是 **GLSL 片段文本**，供 L4（Unit-2）在 pbr.frag 的 hook 里
//   include。按校正 B3，构建期 glslc 只有 -I assets/shaders，所以将来
//   真正落盘的片段必须在 assets/shaders/；本模块只把字符串交还调用方，
//   自检写临时目录，绝不污染 assets/shaders 或 build/bin/shaders。
// · P1 契约不变：默认路径仍只有 5 个可折叠常量节点，classifyGraph()
//   在 P2 opt-in 关闭时恒返回 FoldToParams。运算节点只能通过
//   addNodeP2()/connectP2() 且 MYVK_MATERIAL_GRAPH_P2=1 开启。
//
// ------------------------------------------------------------
// 六个 Pass（原设计 §4.1 虚构 API，这里从零实现）
// ------------------------------------------------------------
//   passBindOutputs  把 13 个输出槽绑到白名单并检查类型
//   passDce          从输出槽反向可达，标出 live / dead 节点
//   passConstantFold 全常量子树直接求值成 MGValue（varying 节点不折叠）
//   passCse          同 (type, params, inputs) 子树合并，记录重复项
//   passTextureBind  按活节点 id 顺序分配 0..10 贴图槽，超 11 报错
//   passPackParams   剩余常量打包进 payload 布局描述（不碰 112 B 页表）
//
// 成本预算：kMaterialGraphCostMax = 64（P0 参数图是 13，Fresnel 8、
// Noise 12），超预算直接拒绝生成，避免「编辑器里能存、运行时掉帧」。
// ============================================================

#include "material/MaterialGraph.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace materialgraph {

// 只前置声明，避免与 MaterialGraphEdit.h 互相 include；必须放在本命名空间
// 内（放全局会变成 ::MGCompilePath，与 Edit.h 的定义冲突），且底层类型
// 必须与 Edit.h:45 逐字一致。
enum class MGCompilePath : std::uint8_t;

constexpr int kMaterialGraphCostMax = 64;
constexpr int kMaterialGraphTextureSlots = 11;

// P2 opt-in：默认关闭。只读一次进程环境，专项脚本用新进程设 env=1。
bool materialGraphP2Enabled();

// ------------------------------------------------------------
// P2 编辑入口。P1 的 addNode()/connect() 门禁一字不改，这两个是
// 独立函数；默认路径调用它们不会让任何 P1 判据转红。
// ------------------------------------------------------------
std::uint32_t addNodeP2(MaterialGraph& g, const std::string& type,
                        const glm::vec2& pos,
                        const MGValue* value = nullptr);
bool connectP2(MaterialGraph& g, const MGEdge& e);

// ------------------------------------------------------------
// 分类（纯函数，不读 env，便于自检确定性）
//   · 图无效            → FoldToParams（保守路径，先让校验报错）
//   · 全常量可折叠      → FoldToParams（快回路，写回 13 槽）
//   · 含 varying 依赖节点 → EmitGLSL
// classifyGraph() 在 P2 opt-in 打开时调用本函数；关闭时保持 P1 恒返回。
// ------------------------------------------------------------
MGCompilePath classifyGraphP2(const MaterialGraph& g);

// ------------------------------------------------------------
// 优化管线。report 逐 Pass 记录证据，便于专项脚本断言「真的跑了」。
// optimizeGraph() 不改原图（纯分析），所有结果留在 report 里。
// ------------------------------------------------------------
struct MGCompileReport {
    bool ok = true;
    std::vector<MGIssue> issues;

    std::vector<std::uint32_t> liveNodes;
    std::vector<std::uint32_t> deadNodes;
    std::vector<MGSlot> boundSlots;

    // folded: 节点 id → 常量求值结果；varying 节点不进表。
    std::map<std::uint32_t, MGValue> folded;
    // cseMerged: 重复节点 id → 保留的规范节点 id。
    std::vector<std::pair<std::uint32_t, std::uint32_t>> cseMerged;
    // textureSlots: 与 liveNodes 中的 TextureSample 按 id 升序一一对应。
    std::vector<std::pair<std::uint32_t, int>> textureSlots;
    // paramPayload: 需要写进页表尾段的 float（Unit-1 只描述，不写 GPU）。
    std::vector<float> paramPayload;

    int cost = 0;
    int passMask = 0;   // bit i = 第 i 个 Pass 执行过（自检用）
};

MGCompileReport optimizeGraph(const MaterialGraph& g);

// P2 opt-in：把「所有输出槽都能常量折叠」的图写回 13 个 .vmat 参数。
// 这是 Blender 风格内联数值真正影响渲染的唯一入口；P1 默认仍只接受常量图。
bool foldP2GraphToParams(const MaterialGraph& g, MaterialParamsView& out);

void passBindOutputs(const MaterialGraph& g, MGCompileReport& r);
void passDce(const MaterialGraph& g, MGCompileReport& r);
void passConstantFold(const MaterialGraph& g, MGCompileReport& r);
void passCse(const MaterialGraph& g, MGCompileReport& r);
void passTextureBind(const MaterialGraph& g, MGCompileReport& r);
void passPackParams(const MaterialGraph& g, MGCompileReport& r);

// ------------------------------------------------------------
// GLSL 片段发射（不落盘）。合法化规则：
//   · 不得出现 "layout("（变体族共用一份 VkPipelineLayout）；
//   · 不得声明新的 set / binding，不碰 push 常量；
//   · 每个节点前插 #line <n> "<nodeType>:<nodeId>" 供编译错误反查；
//   · 视觉字段（pos/comment/meta）不进片段，故拖节点不触发重编。
// ------------------------------------------------------------
struct MGEmittedFragment {
    std::string glsl;
    std::string digestHex;      // 生成内容的 16 位短摘要（FNV-1a 64）
    std::vector<std::pair<int, std::string>> lineMap;
    int nodeCount = 0;
    int cost = 0;
};

bool emitGlslFragment(const MaterialGraph& g, MGEmittedFragment& out,
                      std::string* err = nullptr);

// ------------------------------------------------------------
// 纯 CPU 自检：输出 MGRAPH-P2-SUMMARY pass=N fail=0
// 不叫 *-TOTAL，不占 --selftest=p2 恰好 10 行的名额。
// ------------------------------------------------------------
int runMaterialGraphCompileSelfTest();

}  // namespace materialgraph
