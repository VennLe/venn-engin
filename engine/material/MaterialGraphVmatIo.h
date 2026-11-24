#pragma once
// ============================================================
// material/MaterialGraphVmatIo —— P1 快回路写回（纯 CPU，零 GPU）
//
// ------------------------------------------------------------
// 它解决什么
// ------------------------------------------------------------
// P1 的 classify() 恒返回 FoldToParams：图编辑完成后退化成 13 个参数，
// 需要把它们写回原 `.vmat`。**绝不能**把 paramsToCanonicalJson() 当文档
// 落盘 —— 那份串是指纹用的规范化串，没有 type/version/id，贴图槽是裸
// 字符串；直接写会让 paramsFromVmatJson() 立刻 return false（P0 B 组
// ok=0），还会让 scene::resolveTexture() 静默丢掉贴图路径。
//
// 这里的做法是「解析原文档 → 只覆盖 13 个槽 → 其余 key 逐字保留」：
//   · nlohmann::ordered_json 保插入序，尽量不动未编辑字段的键序；
//   · metallic / roughness 是 paramsFromVmatJson 的硬门槛，永远写出；
//   · 贴图槽始终是对象，只改 path，保留 kind/name/srgb；
//   · version 保持 1（.vmat v2 是 P2 的事），type/id/library 不动；
//   · .tmp + rename 原子替换，参照 engine/scene/Prefab.cpp。
//
// ⚠ 由调用方保证「只在 dirty 时调用」，且不在 assets/materials/ 下新增
//   或删除 .vmat —— P0 的 B4 硬断言该目录恰好 14 个资产。
// ============================================================

#include "material/MaterialGraph.h"

#include <string>

namespace materialgraph {

// 纯字符串版本：给自检用，不碰磁盘。
// 返回 false 表示 originalText 不是合法 JSON 对象（绝不臆造文档）。
bool vmatTextFromParamsView(const std::string& originalText,
                            const MaterialParamsView& v,
                            std::string& out);

// 落盘版本：读原文件 → 生成 → .tmp + rename。
// err 非空时会填入失败原因，供日志与验收脚本取证。
bool writeVmatFromParamsView(const std::string& absPath,
                             const MaterialParamsView& v,
                             std::string* err = nullptr);

}  // namespace materialgraph
