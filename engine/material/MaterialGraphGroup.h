#pragma once
// ============================================================
// material/MaterialGraphGroup —— P4：Node Group 子图内联展开
//
// Blender 的 Node Group 是「带接口的另一张图」。这里不引入运行时
// 子图调用（VM 没有 call/return），而是在**编译期递归内联**：
//
//   GroupNode.params[0].s  = 子图引用：
//     · 以 '{' 开头 → 内联的子图 JSON（自检/编辑器默认用这个）
//     · 否则       → 资产路径，交给 MGSubgraphResolver 解析
//
//   子图接口用两个内部节点表达，展开后一律消除：
//     GroupInput  输出端口 p  =  组的第 p 个输入
//     GroupOutput 输入端口 p  =  组的第 p 个输出
//
//   GroupNode 的输入端口 1..4 对应 GroupInput 输出 0..3
//   （端口 0 是 path 字符串，不参与连线）。
//
// 安全边界：最大嵌套 8 层、子图 digest 栈检测循环、展开后的节点
// 数不超过 kMaxNodes。子图 digest → 平坦片段有缓存，同一子图被
// 多个 GroupNode 引用时只展开一次。
// ============================================================

#include "material/MaterialGraph.h"

#include <functional>
#include <string>

namespace materialgraph {

struct MGExpandStats {
    int groupsExpanded = 0;
    int nodesInlined   = 0;
    int maxDepth       = 0;
    int cacheHits      = 0;
};

// 返回 false 表示该引用无法解析（例如资产不存在）。
using MGSubgraphResolver =
    std::function<bool(const std::string& ref, std::string& json)>;

// 把 g 里所有 GroupNode 内联展开；没有 GroupNode 时 flat 是 g 的副本。
bool expandMaterialGraphGroups(const MaterialGraph& g, MaterialGraph& flat,
                               std::string* err          = nullptr,
                               MGExpandStats* stats      = nullptr,
                               MGSubgraphResolver resolver = {});

// 纯 CPU 自检（输出 MGRAPH-GROUP-SUMMARY，不占 *-TOTAL 名额）。
int runMaterialGraphGroupSelfTest();

}  // namespace materialgraph
