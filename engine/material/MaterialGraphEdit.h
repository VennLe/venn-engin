#pragma once
// ============================================================
// material/MaterialGraphEdit —— P1 编辑态：可变操作 + 快回路分类
//
// ------------------------------------------------------------
// P1 的唯一硬约束（设计方案 §8）
// ------------------------------------------------------------
// `classifyGraph()` **恒返回 FoldToParams**：所有图最终退化成 13 个参数，
// 不生成 GLSL、不编译、不产生任何 .spv。为了让这句话是真话而不是口号，
// P1 的节点库只开放「可折叠的常量节点」；Add/Mul/Lerp/Fresnel/Noise/
// TextureSample/VertexOffset 一律标 (P2) 且禁止添加。运算图要等 P2
// 有了代码生成与稀疏编译通道才允许进入画布。
//
// 因此这里额外提供 `isFoldableGraph()` 作为安全网：即使有人从外部
// 塞进一张含运算节点的 JSON，classify 仍返回 FoldToParams（P1 语义），
// 但 foldGraphToParams() 会明确失败并在 UI 上报「不可折叠」，绝不
// 悄悄把一张算不出来的图写成默认值。
//
// ------------------------------------------------------------
// 图不变量（validateGraph 要求，编辑操作必须守住）
// ------------------------------------------------------------
//   · 恰好一个 Output 节点；
//   · Output 的 13 个输入槽每个恰好一条边（g.outputs 同步）；
//   · 常量节点没有必填输入，所以「新增一个还没连线的常量」是合法的；
//   · 但删除/断开正在给某个槽供源的节点会让图失效，所以这两个操作
//     对「已绑定槽的源」明确拒绝（等价于 UE 里删不掉 Material 输出）。
//
// 所有函数都是纯 CPU，不 include ImGui / Vulkan，也不需要 GPU 设备。
// 输出行刻意叫 MGRAPH-P1-SUMMARY，不带 "-TOTAL"（p2 恰好 10 行的硬断言）。
// ============================================================

#include "material/MaterialGraph.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace materialgraph {

// ------------------------------------------------------------
// 快回路分类
// ------------------------------------------------------------
enum class MGCompilePath : std::uint8_t {
    FoldToParams = 0,   // P1 唯一路径：写回 Material::Params / .vmat
    EmitGLSL     = 1,   // P2 才启用
};
const char* compilePathName(MGCompilePath p);

MGCompilePath classifyGraph(const MaterialGraph& g);
bool          isFoldableGraph(const MaterialGraph& g);
bool          isFoldableNodeType(const std::string& type);
bool          foldGraphToParams(const MaterialGraph& g,
                                MaterialParamsView& out);

// 给定槽，返回唯一允许接入的常量节点类型；nullptr = 槽非法。
const char*   slotNodeType(MGSlot s);
// 给定节点类型，返回它的默认参数值；未知类型返回 Float(0)。
MGValue       defaultNodeValue(const std::string& type);
// Blender 对齐节点允许“每个输入一个内联参数”：未连线时直接取该参数，
// 因此数值/向量不必先建一个常量节点。顺序与 MGNodeDesc::inputs 一致。
std::vector<MGValue> defaultNodeParams(const std::string& type);
const char*          nodeParamLabel(const MGNode& n, std::size_t index);

// ------------------------------------------------------------
// 编辑操作（都直接改 g；失败时 g 保持不变）
// ------------------------------------------------------------
std::uint32_t nextNodeId(const MaterialGraph& g);

// value == nullptr 时用 defaultNodeValue(type)；返回 0 表示添加失败。
std::uint32_t addNode(MaterialGraph& g, const std::string& type,
                      const glm::vec2& pos,
                      const MGValue* value = nullptr);
bool          removeNodes(MaterialGraph& g,
                          const std::vector<std::uint32_t>& ids);
bool          setNodeParam(MaterialGraph& g, std::uint32_t id,
                           const MGValue& v);
// 多参数节点（Math / Vector / Color / Texture）的第 index 个内联输入。
// setNodeParam() 等价于 setNodeParamAt(..., 0, v)，P1 语义不变。
bool          setNodeParamAt(MaterialGraph& g, std::uint32_t id,
                             std::size_t index, const MGValue& v);
bool          setNodePos(MaterialGraph& g, std::uint32_t id,
                         const glm::vec2& p);
bool          setNodeComment(MaterialGraph& g, std::uint32_t id,
                             const std::string& text);

// 连到 Output 的某个槽：类型不符 / 源类型不符一律拒绝；
// 目标槽已有边时替换，并同步 g.outputs[s].source。
bool          connect(MaterialGraph& g, const MGEdge& e);
bool          disconnect(MaterialGraph& g, std::uint32_t toNode,
                         std::uint32_t toPort);

std::vector<std::uint32_t> duplicateNodes(
    MaterialGraph& g, const std::vector<std::uint32_t>& ids,
    const glm::vec2& offset);

// Kahn 分层（移植自 engine/animation/AnimGraphCanvas.cpp:130-187）。
// 只改 pos，是视觉操作，digest 不变；有环时返回 false 且逐位不改原图。
bool autoLayout(MaterialGraph& g, float layerGap = 260.0f,
                float rowGap = 24.0f);

// ------------------------------------------------------------
// 注释框：存在 g.meta 里（canonicalize 剥离 meta，故不进 digest）。
// 这样不必给 P0 的 IR 结构新增字段，也不会破坏 P0 的 JSON 往返判据。
// ------------------------------------------------------------
struct MGCommentFrame {
    glm::vec2   pos{0.0f};
    glm::vec2   size{220.0f, 96.0f};
    std::string text;
};
std::vector<MGCommentFrame> commentFrames(const MaterialGraph& g);
bool setCommentFrames(MaterialGraph& g,
                      const std::vector<MGCommentFrame>& frames);

// ------------------------------------------------------------
// 纯 CPU 自检：输出 MGRAPH-P1-SUMMARY pass=N fail=0
// 覆盖 classify / fold / 增删连线 / 复制 / 自动排布 / digest 不变性 /
// 注释框 / .vmat 写回往返（临时目录，绝不碰 14 个既有资产）。
// ------------------------------------------------------------
int runMaterialGraphEditSelfTest();

}  // namespace materialgraph
