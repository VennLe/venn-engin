#pragma once
// ============================================================
// material/MaterialGraphScript —— P4：Script / OSL-like 表达式编译器
//
// Blender 的 Script 节点跑 OSL（需要运行时 shader 编译器）。本引擎没有
// 这条通路，因此这里实现**受限表达式语言**：编译期把表达式直接编成
// VM 指令，不引入运行时编译、不执行任意代码、不访问内存。
//
// 支持：
//   字面量  0.25  1e-3  pi  e
//   变量    a b c（对应 ScriptNode 的三个输入端口）
//   运算    + - * / % ^   < > <= >= == !=   && || !    ?:
//   函数    sin cos tan abs sqrt floor ceil fract sign exp log
//           min max pow mod step dot cross distance reflect
//           clamp mix lerp smoothstep  length normalize  vec3
//   形式    expr ;     或     result = expr ;
//
// 安全边界：源码 ≤ 512 字符、token ≤ 192、嵌套深度 ≤ 24、
// 标识符必须在白名单内、只接受单个表达式、无赋值/无循环/无副作用。
// ============================================================

#include "material/MaterialGraphProgram.h"

#include <functional>
#include <string>

namespace materialgraph {

struct MGScriptTarget {
    // 申请一个常量寄存器，返回其下标。
    std::function<int(float v)> constant;
    // 发射一条指令，返回结果寄存器下标。
    std::function<int(MGOp op, int a, int b, const float imm[4])> emit;
    // 解析变量名；未知名字返回 -1。
    std::function<int(const std::string& name)> variable;
};

// 成功返回 true 并把最终寄存器写入 outReg。
bool compileScriptExpression(const std::string& code,
                             const MGScriptTarget& target, int& outReg,
                             std::string* err = nullptr);

// 纯 CPU 自检（输出 MGRAPH-SCRIPT-SUMMARY，不占 *-TOTAL 名额）。
int runMaterialGraphScriptSelfTest();

}  // namespace materialgraph
