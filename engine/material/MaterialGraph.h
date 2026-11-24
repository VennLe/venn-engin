#pragma once
// ============================================================
// material/MaterialGraph —— 材质节点图 IR（L2 数据层，纯 CPU）
//
// ------------------------------------------------------------
// 它是什么 / 不是什么
// ------------------------------------------------------------
// 这是**参数化材质的另一种前端**，不是要取代 `Material::Params`。
// 一张图的所有输出槽都来自 VENN_MATERIAL_SLOTS 白名单（13 个），
// 分别对应 `Material::Params` / `.vmat` 里已经存在的字段。因此：
//
//   · 图不引入新的渲染语义，也不新增 shader 资源绑定；
//   · P0 里 graphFromParams() 只是把现有参数「画成一张图」，纯展示；
//   · paramsFromGraph() 能把这张图逐位还原回参数，作为可断言的恒等式。
//
// P0 硬边界：**不改任何 shader、不动 GpuMaterialPage、不编译、
// 不产生 .spv、不允许编辑**。所有函数都是纯 CPU 的，不 include
// ImGui / Vulkan，也不需要 GPU 设备；可在无窗口自检里直接跑。
//
// ------------------------------------------------------------
// 确定性与指纹
// ------------------------------------------------------------
// canonicalize() 剥离 pos / comment / collapsed / meta 四个纯视觉字段，
// 节点按 id 排序、边按 (from,to) 排序、浮点按 6 位量化，再取 FNV-1a 64。
// 于是「拖节点位置 / 改注释 / 折叠节点」digest 不变，「改常量 / 增删
// 节点或边」digest 必变 —— 这是 P2 稀疏编译不误重编的基础。
//
// ------------------------------------------------------------
// 版本
// ------------------------------------------------------------
// version 从 1 开始，是本 IR 独立版本号（与 .vmat 的 "version":1 无关）。
// generator 记录生成器版本；两者都进 digest，升级生成器会让全部旧
// 产物失效。migrateGraphJson() 覆盖 v0（无字段）→ v1 与 v1 恒等。
// ============================================================

#include "material/MaterialNodeRegistry.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace materialgraph {

constexpr std::uint32_t kMaterialGraphVersion = 1;
constexpr std::uint32_t kGeneratorVersion    = 1;
constexpr std::size_t   kMaxNodes            = 256;
constexpr std::size_t   kMaxTextureNodes     = 11;  // GpuMaterialPage 贴图槽数
constexpr const char*   kGraphFileExtension  = ".mg.json";

// P0 在方案 §3.2 的七种类型之外补了 String：alphaMode / shadingModel /
// 贴图路径这些「状态字段」不是数值，也不是 Texture 资源本身，需要一个
// 只进不运算的不透明类型，才能做到 13 槽全量 params→graph→params 还原。
enum class MGType : std::uint8_t {
    Float = 0, Vec2, Vec3, Vec4, Texture, Bool, String, Material
};

using MGStage = MGNodeStage;

const char* mgTypeName(MGType t);
bool        mgTypeFromName(const char* name, MGType& out);

// 输出槽（枚举值即 Output 节点的输入端口索引）。
using MGSlot = MGSlotIndex;
const char*  slotName(MGSlot s);
bool         slotFromName(const char* name, MGSlot& out);
MGType       slotType(MGSlot s);
const char*  slotLabel(MGSlot s);

// ------------------------------------------------------------
// 值：定长 POD + 一个字符串，便于固定字段顺序的 JSON 逐位往返。
// ------------------------------------------------------------
struct MGValue {
    MGType      type = MGType::Float;
    float       f[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    std::string s;
    bool        b = false;

    static MGValue scalar(float v);
    static MGValue vec3(const glm::vec3& v);
    static MGValue vec4(const glm::vec4& v);
    static MGValue text(const std::string& v);
    static MGValue boolean(bool v);
};

struct MGPort {
    std::string name;
    MGType      type = MGType::Float;
    std::string label;
    bool        optional = false;
};

struct MGNodeDesc {
    const char*        key    = nullptr;
    const char*        label  = nullptr;
    MGStage            stage  = MGStage::Fragment;
    int                cost   = 0;
    std::vector<MGPort> inputs;
    std::vector<MGPort> outputs;
};

const MGNodeDesc& nodeDesc(std::size_t index);
std::size_t       nodeDescCount();
const MGNodeDesc* findNodeDesc(const std::string& key);
const MGNodeDesc& outputNodeDesc();

struct MGNode {
    std::uint32_t        id = 0;          // 资产内稳定，删除不复用
    std::string          type;            // MaterialNodeRegistry 的键
    std::vector<MGValue> params;          // 常量参数（按节点声明顺序）
    glm::vec2            pos{0.0f};       // 视觉字段：不进 digest
    std::string          comment;         // 视觉字段：不进 digest
    bool                 collapsed = false;  // 视觉字段：不进 digest
};

struct MGEdge {
    std::uint32_t fromNode = 0, fromPort = 0;
    std::uint32_t toNode   = 0, toPort   = 0;
};

struct MGOutputBinding {
    MGSlot slot = MGSlot_BaseColor;
    MGEdge source;                        // 与 edges 中的对应项逐字段相等
};

struct MaterialGraph {
    std::uint32_t version   = kMaterialGraphVersion;
    std::uint32_t generator = kGeneratorVersion;
    std::string   id;
    std::string   parent;                 // P4 预留，P0~P3 不实现
    std::vector<MGNode>          nodes;
    std::vector<MGEdge>          edges;
    std::vector<MGOutputBinding> outputs;
    std::string   meta;                   // 视觉/作者字段：不进 digest
};

struct MGIssue {
    std::string code;
    std::string detail;
};
struct MGValidation {
    bool               ok = true;
    std::vector<MGIssue> issues;
    bool has(const char* code) const;
};

// ------------------------------------------------------------
// .vmat 参数视图：P0 只读映射的边界。
// 13 个公共字段 + 3 个可选贴图路径，与 14 个现有 .vmat 的实际内容对齐。
// 刻意**不复用** assets::Material::Params（27 个字段、含位掩码语义），
// 因为 .vmat 只落盘其中一部分，混用会让「逐位还原」失去明确口径。
// ------------------------------------------------------------
struct MaterialParamsView {
    glm::vec4   baseColor{1.0f, 1.0f, 1.0f, 1.0f};
    float       metallic    = 0.0f;
    float       roughness   = 0.5f;
    float       normalScale = 1.0f;
    float       ao          = 1.0f;
    glm::vec3   emissive{0.0f};
    float       alphaCutoff = 0.5f;
    std::string alphaMode    = "opaque";
    std::string shadingModel = "default";
    bool        doubleSided  = false;
    std::string albedo;      // 可选贴图槽路径，空串 = 未绑定
    std::string normal;
    std::string orm;
};

// ---- 校验 / 规范化 / 指纹 ----
MGValidation validateGraph(const MaterialGraph& g);
std::string  canonicalJson(const MaterialGraph& g);      // 剥离视觉字段
std::uint64_t graphDigest(const MaterialGraph& g);       // FNV-1a 64
std::string  graphDigestHex(const MaterialGraph& g);     // 16 位小写十六进制
int          graphCost(const MaterialGraph& g);          // ALU 成本累加

// ---- JSON 序列化 ----
std::string graphToJson(const MaterialGraph& g);         // 完整（含视觉字段）
bool        graphFromJson(const std::string& text, MaterialGraph& out);
bool        migrateGraphJson(std::string& text, std::uint32_t fromVersion);

// ---- .vmat → 参数视图 → 等价图（P0 唯一的图来源）----
bool            paramsFromVmatJson(const std::string& text, MaterialParamsView& out);
std::string     paramsToCanonicalJson(const MaterialParamsView& p);
MaterialGraph   graphFromParams(const MaterialParamsView& p, const std::string& id);
bool            paramsFromGraph(const MaterialGraph& g, MaterialParamsView& out);

// ---- 纯 CPU 自检（输出 MGRAPH-SUMMARY，刻意不叫 *-TOTAL）----
// verify_engine_p2.py B/⑤ 与 verify_water_flood.py A 组都硬断言
// `--selftest=p2` 恰好 10 行 ^[A-Z0-9]+-TOTAL，新增 SUMMARY 不占名额。
int runMaterialGraphSelfTest();

}  // namespace materialgraph
