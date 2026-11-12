#include "scene/SceneDelta.h"

#include <cstdio>
#include <set>
#include <string>

namespace scene {
namespace {

using Json = nlohmann::json;

const Json& emptyArray() {
    static const Json arr = Json::array();
    return arr;
}

const Json& entitiesOf(const Json& root) {
    auto it = root.find("entities");
    if (it == root.end() || !it->is_array()) return emptyArray();
    return *it;
}

bool keyOf(const Json& ent, std::string& out) {
    auto it = ent.find("guid");
    if (it == ent.end() || !it->is_string()) return false;
    out = it->get<std::string>();
    return !out.empty();
}

struct Indexed {
    std::map<std::string, Json> byKey;
    std::vector<std::string> order;
    bool ok = false;
    std::string reason;
};

Indexed indexEntities(const Json& root) {
    Indexed ix;
    for (const Json& ent : entitiesOf(root)) {
        std::string key;
        if (!keyOf(ent, key)) { ix.reason = "missing_guid"; return ix; }
        if (ix.byKey.count(key)) { ix.reason = "duplicate_guid"; return ix; }
        ix.byKey.emplace(key, ent);
        ix.order.push_back(key);
    }
    ix.ok = true;
    return ix;
}

} // namespace

std::size_t SceneDelta::approxBytes() const {
    std::size_t n = beforeOrder.size() * 24 + afterOrder.size() * 24 +
                    removed.size() * 24 + added.size() * 24;
    for (const auto& kv : before) n += kv.first.size() + kv.second.dump().size();
    for (const auto& kv : after) n += kv.first.size() + kv.second.dump().size();
    return n;
}

SceneDelta computeSceneDelta(const std::string& beforeJson,
                             const std::string& afterJson,
                             std::string& err) {
    SceneDelta d;
    Json a, b;
    try {
        a = Json::parse(beforeJson);
        b = Json::parse(afterJson);
    } catch (const std::exception&) {
        err = "parse_error";
        return d;
    }
    if (!a.is_object() || !b.is_object()) { err = "parse_error"; return d; }
    if (!a.contains("entities") || !b.contains("entities")) {
        err = "missing_entities";
        return d;
    }

    // 顶层除 entities 外的任何变化都不在增量可表达范围内 → 回退快照。
    Json aRoot = a, bRoot = b;
    aRoot.erase("entities");
    bRoot.erase("entities");
    if (aRoot.dump() != bRoot.dump()) { err = "root_changed"; return d; }

    const Indexed ia = indexEntities(a);
    if (!ia.ok) { err = ia.reason; return d; }
    const Indexed ib = indexEntities(b);
    if (!ib.ok) { err = ib.reason; return d; }

    for (const auto& kv : ia.byKey) {
        const std::string& key = kv.first;
        auto jt = ib.byKey.find(key);
        if (jt == ib.byKey.end()) {
            d.removed.push_back(key);
            d.before[key] = kv.second;
        } else if (kv.second.dump() != jt->second.dump()) {
            d.before[key] = kv.second;
            d.after[key] = jt->second;
        }
    }
    for (const auto& kv : ib.byKey) {
        if (!ia.byKey.count(kv.first)) {
            d.added.push_back(kv.first);
            d.after[kv.first] = kv.second;
        }
    }
    d.beforeOrder = ia.order;
    d.afterOrder = ib.order;
    d.ok = true;
    err.clear();
    return d;
}

bool applySceneDelta(const std::string& baseJson, const SceneDelta& delta,
                     bool forward, std::string& outJson, std::string& err) {
    outJson.clear();
    if (!delta.ok) { err = "delta_not_ok"; return false; }
    Json root;
    try {
        root = Json::parse(baseJson);
    } catch (const std::exception&) {
        err = "parse_error";
        return false;
    }
    if (!root.is_object() || !root.contains("entities")) {
        err = "missing_entities";
        return false;
    }
    const Indexed ix = indexEntities(root);
    if (!ix.ok) { err = ix.reason; return false; }

    // 目标顺序直接取当时记下的顺序；内容优先用 delta 里存的变化实体，
    // 没变化的仍从 base 取。这样「删掉的实体」自然不在目标顺序里，
    // 「新增的实体」自然落在它当时的位置 —— 不需要额外插删规则。
    const std::vector<std::string>& order =
        forward ? delta.afterOrder : delta.beforeOrder;
    const std::map<std::string, Json>& patch =
        forward ? delta.after : delta.before;
    Json arr = Json::array();
    for (const std::string& key : order) {
        auto p = patch.find(key);
        if (p != patch.end()) { arr.push_back(p->second); continue; }
        auto b = ix.byKey.find(key);
        if (b == ix.byKey.end()) {
            err = "base_missing_key:" + key;
            return false;
        }
        arr.push_back(b->second);
    }
    root["entities"] = std::move(arr);
    outJson = root.dump(2);
    err.clear();
    return true;
}

std::string sceneTextDigest(const std::string& text) {
    std::uint64_t h = 14695981039346656037ull;
    for (unsigned char c : text) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ull;
    }
    char buf[17] = {};
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(h));
    return std::string(buf);
}

// ---------------------------------------------------------------- 自检

int runSceneDeltaSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](const char* name, bool ok, const std::string& d = "") {
        std::printf("DELTA-CHECK %s %s %s\n", ok ? "PASS" : "FAIL", name,
                    d.c_str());
        ok ? ++pass : ++fail;
    };
    auto norm = [](const std::string& s) {
        return Json::parse(s).dump(2);
    };

    const std::string before = norm(R"JSON(
      {"version":1,"entities":[
        {"guid":"aaa","name":"A","transform":{"position":[0,0,0]}},
        {"guid":"bbb","name":"B","transform":{"position":[1,0,0]}}
      ]})JSON");
    const std::string after = norm(R"JSON(
      {"version":1,"entities":[
        {"guid":"aaa","name":"A","transform":{"position":[9,0,0]}},
        {"guid":"ccc","name":"C","transform":{"position":[2,0,0]}}
      ]})JSON");

    std::string err;
    const SceneDelta d = computeSceneDelta(before, after, err);
    check("compute_ok", d.ok, err);
    check("diff_shape", d.removed.size() == 1 && d.added.size() == 1 &&
          d.before.size() == 2 && d.after.size() == 2,
          "rm=" + std::to_string(d.removed.size()) +
          " add=" + std::to_string(d.added.size()));
    check("orders_kept", d.beforeOrder.size() == 2 &&
          d.afterOrder.size() == 2 && d.afterOrder[1] == "ccc");
    check("delta_smaller_than_snapshot",
          d.approxBytes() < before.size() + after.size(),
          std::to_string(d.approxBytes()));

    std::string out;
    check("forward_exact",
          applySceneDelta(before, d, true, out, err) && out == after,
          err);
    check("backward_exact",
          applySceneDelta(after, d, false, out, err) && out == before,
          err);
    check("digest_matches_text",
          sceneTextDigest(before) == sceneTextDigest(out));

    std::string err2;
    SceneDelta same = computeSceneDelta(before, before, err2);
    check("identical_is_empty_delta", same.ok && same.before.empty() &&
          same.after.empty() && same.removed.empty() && same.added.empty());
    check("identical_roundtrip",
          applySceneDelta(before, same, true, out, err) && out == before);

    // 顶层变化必须回退
    const std::string rootChanged = norm(
        R"JSON({"version":2,"entities":[{"guid":"aaa","name":"A"}]})JSON");
    SceneDelta bad = computeSceneDelta(before, rootChanged, err);
    check("reject_root_changed", !bad.ok && err == "root_changed", err);

    // 缺 guid 必须回退（不能拿数组下标凑合，实体增删会让下标漂移）
    const std::string noGuid = norm(
        R"JSON({"version":1,"entities":[{"name":"A"}]})JSON");
    bad = computeSceneDelta(before, noGuid, err);
    check("reject_missing_guid", !bad.ok && err == "missing_guid", err);

    const std::string dupGuid = norm(
        R"JSON({"version":1,"entities":[
          {"guid":"x","name":"A"},{"guid":"x","name":"B"}]})JSON");
    bad = computeSceneDelta(before, dupGuid, err);
    check("reject_duplicate_guid", !bad.ok && err == "duplicate_guid", err);

    check("reject_bad_json",
          !computeSceneDelta("{oops", before, err).ok &&
          err == "parse_error", err);
    check("apply_rejects_bad_delta",
          !applySceneDelta(before, SceneDelta{}, true, out, err) &&
          err == "delta_not_ok");

    check("digest_stable_and_distinct",
          sceneTextDigest(before) == sceneTextDigest(before) &&
          sceneTextDigest(before) != sceneTextDigest(after));

    std::printf("DELTA-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace scene
