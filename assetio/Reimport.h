#pragma once
// ============================================================
// assetio/Reimport —— FBX 增量重导入的**规划层**（成熟度审视 P3）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// 审计 §4 P3「FBX 增量重导入」：今天改一个 FBX，`AssetC` 只能把整棵
// 资产树重烤一遍，或者靠人记住"这个模型被哪三个 .vmesh / .vskel /
// .vmat / 场景引用了"。更糟的是重烤会顺手覆盖掉美术在 `.vmeta` 里
// 调好的缩放、材质覆盖、动画片段映射 —— 一次重导入把半小时手工活
// 冲掉。本模块把「变了什么 → 该重建谁 → 必须保留什么」先算成一份
// **可审阅、可比对、默认不执行**的计划，再谈真正的重烤。
//
// ------------------------------------------------------------
// 边界（不撒谎）
// ------------------------------------------------------------
// 本轮交付**内容指纹 + 依赖反向传播 + ReimportPlan + 文件系统扫描
// 适配器**。不真的调用 ufbx 重烤、不写 .vmesh、不接 AssetC 命令行、
// 不接编辑器热重载。`ReimportOptions::dryRun` 默认 true：本模块在
// 设计上就**不产生任何副作用**，apply 是后续阶段的事。
//
// 三条硬约束
// ------------------------------------------------------------
// 1. **稳定资产 ID 只由规范化相对路径派生，与内容无关**。内容变了
//    ID 不变，场景里的引用才不会断 —— 这是增量导入最容易写反的一条。
// 2. **`.vmeta` 覆盖原样保留**，计划里显式列出 preservedMeta，
//    让"这次会保住哪些手改设置"成为可判定的事实而不是承诺。
// 3. **依赖按拓扑序输出且去重**，重复重建同一个 .vmesh 既浪费又可能
//    让下游读到半成品。
//
// 确定性：所有集合都按路径字典序规整，遍历无悬挂顺序。
// ============================================================

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace assetio {

uint64_t fnv1a64(const void* data, std::size_t bytes);
uint64_t fnv1a64String(const std::string& s);

struct ContentStamp {
    std::string path;      // 规范化后的相对路径（'/' 分隔）
    uint64_t hash = 0;     // FNV-1a 64 of file bytes
    uint64_t size = 0;
    int64_t modifiedTime = 0;
};

ContentStamp stampFromBytes(const std::string& path, const void* data,
                            std::size_t bytes, int64_t modifiedTime = 0);
ContentStamp hashFile(const std::string& absPath,
                      const std::string& relativePath);

// 真实文件系统扫描适配器：递归收集指定扩展名（小写比较），按相对路径
// 字典序返回。`extensions` 为空 = 全部文件。不跟随符号链接目录。
std::vector<ContentStamp> scanDirectory(
    const std::string& root,
    const std::vector<std::string>& extensions = {});

std::string normalizeRelativePath(const std::string& p);
std::string vmetaPathForRelative(const std::string& p);
std::string stableAssetIdFor(const std::string& relativePath);

// `target` 依赖 `source`：source 变了，target 必须重建。
struct AssetDependency {
    std::string source;
    std::string target;
    std::string reason;
};

struct ReimportOptions {
    bool dryRun = true;            // 默认只出计划，不执行
    bool preserveVmeta = true;
    bool followTransitive = true;  // 沿依赖链继续传播
};

struct ReimportPlan {
    std::string source;
    bool changed = false;
    bool dryRun = true;
    std::string stableAssetId;
    std::vector<std::string> rebuild;        // 拓扑序，去重
    std::vector<std::string> unchanged;      // 显式列出"没动"的资产
    std::vector<std::string> preservedMeta;  // 被保住的 .vmeta
    std::string digest;
};

ReimportPlan buildReimportPlan(const ContentStamp& before,
                               const ContentStamp& after,
                               const std::vector<AssetDependency>& deps,
                               const ReimportOptions& opt = {});

uint64_t reimportPlanDigest(const ReimportPlan& plan);
// 可打印、可 diff 的规范文本（固定字段顺序，逐位可复现）。
std::string serializeReimportPlan(const ReimportPlan& plan);

int runReimportSelfTest();

}  // namespace assetio
