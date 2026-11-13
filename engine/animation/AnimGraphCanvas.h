#pragma once
// ============================================================
// animation/AnimGraphCanvas —— 可视化动画节点画布的数据与校验层（P3）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// 动画平台 P1 已经有 `AnimGraph`（资产不可变、状态按实体、拓扑序即
// 数组序、`.animgraph.json` 往返），但那是一份**给求值器看**的图：
// 没有节点坐标、没有端口占用、没有"这条线能不能连"的即时反馈。
// 审计 §4 P3「可视化动画节点画布」要的正是这一层：编辑器里能摆、
// 能连、能自动排布，且连错了立刻报错，而不是等运行时出一个坏姿势。
//
// ------------------------------------------------------------
// 边界（不撒谎）
// ------------------------------------------------------------
// 本轮交付**画布数据模型 + 连线校验 + 自动分层排布 + JSON 往返**的
// 纯 CPU 层。不画 ImGui 节点、不接 AnimGraph 求值、不做曲线编辑器。
// 画布与求值图刻意分开：`AnimGraph` 继续是唯一求值真源，画布只是
// 它的一层可编辑投影，避免"两份图各自能改、越改越不同步"。
//
// 确定性：遍历按数组序，拓扑分层用固定的 Kahn 序，JSON 用固定
// 字段顺序输出；同输入 → 同输出，逐位。
// ============================================================

#include <string>
#include <vector>

namespace animation {

struct CanvasNode {
    std::string id;
    std::string type;       // clip / blend / state / output / param
    float x = 0.0f;
    float y = 0.0f;
    float w = 180.0f;
    float h = 80.0f;
    int inputCount = 1;
    std::string outputType = "pose";
};

struct CanvasEdge {
    std::string from;
    std::string to;
    int toPort = 0;
};

struct CanvasGraph {
    std::vector<CanvasNode> nodes;
    std::vector<CanvasEdge> edges;
};

struct CanvasIssue {
    std::string code;
    std::string detail;
};

struct CanvasValidation {
    bool ok = true;
    std::vector<CanvasIssue> issues;
};

// 端口期望的输入类型。clip 没有输入；param 只出 float，不能喂给
// 需要 pose 的端口 —— 这是画布上最常连错的一根线。
const char* canvasInputType(const CanvasNode& n, int port);
bool canvasTypeCompatible(const CanvasNode& from, const CanvasNode& to,
                          int toPort);

CanvasValidation validateCanvas(const CanvasGraph& g);

// 自动分层排布：层级 = 最长入链长度，同层按原数组序自上而下。
// 有环或空图时返回 false 且**不修改** g。
bool autoLayoutCanvas(CanvasGraph& g, float layerGap = 80.0f,
                      float nodeGap = 24.0f);

std::string canvasToJson(const CanvasGraph& g);
bool canvasFromJson(const std::string& text, CanvasGraph& out);

int runAnimGraphCanvasSelfTest();

}  // namespace animation
