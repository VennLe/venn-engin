#pragma once
// ============================================================
// scene/SceneDelta —— 场景 JSON 的实体级增量（P1 Undo 用）
//
// 审计 §5 细节债：「Undo 是整场景 JSON 前后快照」，大场景内存 / 耗时
// 随实体数线性增长。`SceneSnapshotCommand` 存两份完整 JSON，一次
// 「加一个空物体」也要把 800 个实体抄两遍。
//
// ------------------------------------------------------------
// 做法与不变量
// ------------------------------------------------------------
// · 按 `guid` 对齐两份场景里的实体，只保存**变化的那些实体**的
//   before/after 文本，以及两份完整的 key 顺序（顺序是 JSON 数组语义的
//   一部分，丢了就无法逐位还原）。
// · `apply(base, delta, forward)` 的结果必须与「当时直接 snapshot()」
//   **逐字节相同** —— 这是唯一正确性判据，自检逐条验。
// · 顶层除 `entities` 外的任何字段变化、任何实体缺 guid、guid 重复，
//   一律 `ok=false` 并让上层回退到整场景快照。宁可多存一份 JSON，
//   也不做一次不确定的撤销。
//
// 纯 CPU / 纯 JSON：不碰 ECS、不碰 GPU，CTest 可直接跑。
// ============================================================

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace scene {

struct SceneDelta {
    bool ok = false;
    std::string reason;
    std::vector<std::string> removed;   // before 有 / after 没有
    std::vector<std::string> added;     // after 有 / before 没有
    std::map<std::string, nlohmann::json> before;  // 变化的实体（含 removed）
    std::map<std::string, nlohmann::json> after;   // 变化的实体（含 added）
    std::vector<std::string> beforeOrder;
    std::vector<std::string> afterOrder;

    // 估算这条增量占的内存（用于 DELTA-UNDO 日志里的 savedBytes）。
    std::size_t approxBytes() const;
};

// `err` 在 ok=false 时是短标签：parse_error / missing_entities /
// root_changed / missing_guid / duplicate_guid。
SceneDelta computeSceneDelta(const std::string& beforeJson,
                             const std::string& afterJson,
                             std::string& err);

// forward=true：base(=before) → after；false：base(=after) → before。
bool applySceneDelta(const std::string& baseJson, const SceneDelta& delta,
                     bool forward, std::string& outJson, std::string& err);

// FNV-1a 64 的 16 位小写 hex。用于验证重建出来的 JSON 与当时的快照
// 逐位一致（比字符串全量比较便宜，也不需要在命令对象里再存两份 JSON）。
std::string sceneTextDigest(const std::string& text);

// ---- 纯 CPU 自检 ----
// 输出 `DELTA-CHECK PASS/FAIL` 与 `DELTA-TOTAL pass=N fail=0`。
int runSceneDeltaSelfTest();

} // namespace scene
