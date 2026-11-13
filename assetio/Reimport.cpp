#include "assetio/Reimport.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace assetio {
namespace {

int g_pass = 0;

int check(bool ok, const char* name, int& failures) {
    if (ok) {
        ++g_pass;
    } else {
        ++failures;
        std::printf("  [FAIL] %s\n", name);
    }
    return ok ? 0 : 1;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string hex64(uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(v));
    return std::string(buf);
}

std::string join(const std::vector<std::string>& v) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i) out += ",";
        out += v[i];
    }
    return out;
}

}  // namespace

uint64_t fnv1a64(const void* data, std::size_t bytes) {
    constexpr uint64_t kOffset = 0xcbf29ce484222325ull;
    constexpr uint64_t kPrime = 0x100000001b3ull;
    uint64_t h = kOffset;
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < bytes; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= kPrime;
    }
    return h;
}

uint64_t fnv1a64String(const std::string& s) {
    return fnv1a64(s.data(), s.size());
}

std::string normalizeRelativePath(const std::string& p) {
    std::string out;
    out.reserve(p.size());
    for (char c : p) {
        if (c == '\\') c = '/';
        if (c == '/' && !out.empty() && out.back() == '/') continue;
        out.push_back(c);
    }
    while (out.size() >= 2 && out[0] == '.' && out[1] == '/')
        out.erase(0, 2);
    while (!out.empty() && out[0] == '/') out.erase(0, 1);
    return out;
}

std::string vmetaPathForRelative(const std::string& p) {
    const std::string n = normalizeRelativePath(p);
    const std::size_t slash = n.find_last_of('/');
    const std::size_t dot = n.find_last_of('.');
    if (dot != std::string::npos &&
        (slash == std::string::npos || dot > slash))
        return n.substr(0, dot) + ".vmeta";
    return n + ".vmeta";
}

std::string stableAssetIdFor(const std::string& relativePath) {
    // 只由路径派生：内容变了 ID 必须不变，否则场景引用会断。
    return "aid-" + hex64(fnv1a64String(normalizeRelativePath(relativePath)));
}

ContentStamp stampFromBytes(const std::string& path, const void* data,
                            std::size_t bytes, int64_t modifiedTime) {
    ContentStamp s;
    s.path = normalizeRelativePath(path);
    s.hash = fnv1a64(data, bytes);
    s.size = static_cast<uint64_t>(bytes);
    s.modifiedTime = modifiedTime;
    return s;
}

ContentStamp hashFile(const std::string& absPath,
                      const std::string& relativePath) {
    ContentStamp s;
    s.path = normalizeRelativePath(relativePath);
    std::ifstream in(absPath, std::ios::binary);
    if (!in) return s;
    const std::string buf((std::istreambuf_iterator<char>(in)),
                          std::istreambuf_iterator<char>());
    s.hash = fnv1a64(buf.data(), buf.size());
    s.size = static_cast<uint64_t>(buf.size());
    return s;
}

std::vector<ContentStamp> scanDirectory(
    const std::string& root,
    const std::vector<std::string>& extensions) {
    std::vector<ContentStamp> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) return out;
    std::set<std::string> allowed;
    for (const std::string& e : extensions) {
        std::string x = lower(e);
        if (!x.empty() && x[0] != '.') x = "." + x;
        allowed.insert(x);
    }
    const std::filesystem::path rootPath(root);
    for (std::filesystem::recursive_directory_iterator it(
             rootPath, std::filesystem::directory_options::skip_permission_denied,
             ec),
         end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string ext = lower(it->path().extension().string());
        if (!allowed.empty() && !allowed.count(ext)) continue;
        const std::string rel = std::filesystem::relative(
                                   it->path(), rootPath, ec)
                                   .generic_string();
        if (ec) continue;
        out.push_back(hashFile(it->path().string(), rel));
    }
    std::sort(out.begin(), out.end(),
              [](const ContentStamp& a, const ContentStamp& b) {
                  return a.path < b.path;
              });
    return out;
}

ReimportPlan buildReimportPlan(const ContentStamp& before,
                               const ContentStamp& after,
                               const std::vector<AssetDependency>& deps,
                               const ReimportOptions& opt) {
    ReimportPlan plan;
    plan.source = normalizeRelativePath(after.path.empty() ? before.path
                                                           : after.path);
    plan.dryRun = opt.dryRun;
    plan.stableAssetId = stableAssetIdFor(plan.source);
    plan.changed = (before.path != after.path) ||
                   (before.hash != after.hash) || (before.size != after.size);

    // 邻接表与全集都按路径排序，保证输出与输入 deps 的书写顺序无关。
    std::map<std::string, std::set<std::string>> adj;
    std::set<std::string> all;
    for (const AssetDependency& d : deps) {
        const std::string s = normalizeRelativePath(d.source);
        const std::string t = normalizeRelativePath(d.target);
        adj[s].insert(t);
        all.insert(s);
        all.insert(t);
    }

    std::set<std::string> affected;
    if (plan.changed) {
        std::set<std::string> visited;
        std::vector<std::string> queue{plan.source};
        visited.insert(plan.source);
        while (!queue.empty()) {
            const std::string u = queue.front();
            queue.erase(queue.begin());
            const auto it = adj.find(u);
            if (it == adj.end()) continue;
            for (const std::string& v : it->second) {
                affected.insert(v);
                if (opt.followTransitive && !visited.count(v)) {
                    visited.insert(v);
                    queue.push_back(v);
                }
            }
        }
    }

    // 拓扑序：只统计 affected 内部的入边（源 FBX 不算资产节点）。
    std::map<std::string, int> indeg;
    for (const std::string& v : affected) indeg[v] = 0;
    for (const auto& kv : adj) {
        if (!affected.count(kv.first)) continue;
        for (const std::string& v : kv.second)
            if (affected.count(v)) ++indeg[v];
    }
    std::set<std::string> ready;
    for (const auto& kv : indeg)
        if (kv.second == 0) ready.insert(kv.first);
    while (!ready.empty()) {
        const std::string u = *ready.begin();
        ready.erase(ready.begin());
        plan.rebuild.push_back(u);
        const auto it = adj.find(u);
        if (it == adj.end()) continue;
        for (const std::string& v : it->second) {
            if (!affected.count(v)) continue;
            if (--indeg[v] == 0) ready.insert(v);
        }
    }
    // 依赖表里出现环时不能死等：剩余节点按字典序补在最后，并把这件事
    // 交给 validate 层报警（规划层保证一定能产出完整计划）。
    if (plan.rebuild.size() < affected.size()) {
        for (const std::string& v : affected)
            if (std::find(plan.rebuild.begin(), plan.rebuild.end(), v) ==
                plan.rebuild.end())
                plan.rebuild.push_back(v);
    }

    for (const std::string& a : all)
        if (a != plan.source && !affected.count(a))
            plan.unchanged.push_back(a);

    if (opt.preserveVmeta) {
        std::set<std::string> metas;
        metas.insert(vmetaPathForRelative(plan.source));
        for (const std::string& a : plan.rebuild)
            metas.insert(vmetaPathForRelative(a));
        plan.preservedMeta.assign(metas.begin(), metas.end());
    }
    plan.digest = hex64(reimportPlanDigest(plan));
    return plan;
}

uint64_t reimportPlanDigest(const ReimportPlan& plan) {
    // 不含 plan.digest 自身，避免自引用。
    std::string s;
    s += plan.source + "|";
    s += (plan.changed ? "1" : "0") + std::string("|");
    // dryRun 是**执行模式**，不是计划内容：同一份计划 dry-run 与真跑
    // 必须拿到同一个 digest，否则比对两个计划时会被模式字段骗到。
    s += plan.stableAssetId + "|";
    s += join(plan.rebuild) + "|";
    s += join(plan.unchanged) + "|";
    s += join(plan.preservedMeta);
    return fnv1a64String(s);
}

std::string serializeReimportPlan(const ReimportPlan& plan) {
    std::ostringstream os;
    os << "source=" << plan.source << "\n"
       << "changed=" << (plan.changed ? 1 : 0) << "\n"
       << "dryRun=" << (plan.dryRun ? 1 : 0) << "\n"
       << "stableAssetId=" << plan.stableAssetId << "\n"
       << "rebuild=" << join(plan.rebuild) << "\n"
       << "unchanged=" << join(plan.unchanged) << "\n"
       << "preservedMeta=" << join(plan.preservedMeta) << "\n"
       << "digest=" << plan.digest << "\n";
    return os.str();
}

int runReimportSelfTest() {
    int failures = 0;
    g_pass = 0;
    std::printf("REIMPORT selftest\n");

    // ① FNV-1a 64 已知向量 + 空输入。
    check(fnv1a64(nullptr, 0) == 0xcbf29ce484222325ull,
          "FNV-1a empty offset basis", failures);
    check(fnv1a64String("a") == 0xaf63dc4c8601ec8cull &&
              fnv1a64String("foobar") == 0x85944171f73967e8ull,
          "FNV-1a standard test vectors", failures);

    // ② 路径规范化 / vmeta / 稳定 ID。
    check(normalizeRelativePath("models\\girl.fbx") == "models/girl.fbx" &&
              normalizeRelativePath("./a//b.fbx") == "a/b.fbx" &&
              normalizeRelativePath("/abs/x.fbx") == "abs/x.fbx",
          "relative path normalization", failures);
    check(vmetaPathForRelative("models/girl.glb") == "models/girl.vmeta" &&
              vmetaPathForRelative("models/sk") == "models/sk.vmeta",
          "vmeta path derivation", failures);
    const std::string id1 = stableAssetIdFor("models/girl.fbx");
    const std::string id2 = stableAssetIdFor("models\\girl.fbx");
    check(id1 == id2 && id1 != stableAssetIdFor("models/boy.fbx") &&
              id1.rfind("aid-", 0) == 0,
          "stable ID is path-only, normalized and distinct", failures);

    // ③ 内容指纹：同字节同 hash，改一字节就变；ID 不随内容变。
    const char bytesA[] = "mesh-v1-payload";
    const char bytesB[] = "mesh-v2-payload";
    const ContentStamp before = stampFromBytes("models/girl.fbx", bytesA,
                                                sizeof(bytesA) - 1, 100);
    const ContentStamp same = stampFromBytes("models/girl.fbx", bytesA,
                                              sizeof(bytesA) - 1, 999);
    const ContentStamp after = stampFromBytes("models/girl.fbx", bytesB,
                                               sizeof(bytesB) - 1, 200);
    check(before.hash == same.hash && before.hash != after.hash,
          "content hash ignores mtime, detects byte changes", failures);

    // 依赖图：
    //   girl.fbx -> girl.vmesh -> girl.vskel
    //   girl.fbx -> girl.vmat  -> level_a.scene
    //   girl.vmesh -> level_b.scene
    //   unrelated.fbx -> other.vmesh
    const std::vector<AssetDependency> deps = {
        {"models/girl.fbx", "models/girl.vmesh", "geometry"},
        {"models/girl.vmesh", "models/girl.vskel", "skeleton"},
        {"models/girl.fbx", "models/girl.vmat", "material"},
        {"models/girl.vmat", "scenes/level_a.scene", "material ref"},
        {"models/girl.vmesh", "scenes/level_b.scene", "mesh ref"},
        {"models/unrelated.fbx", "models/other.vmesh", "geometry"},
    };

    // ④ 内容未变：零重建，全部 unchanged。
    const ReimportPlan noChange = buildReimportPlan(before, same, deps);
    check(!noChange.changed && noChange.rebuild.empty() &&
              noChange.dryRun && !noChange.unchanged.empty(),
          "unchanged source produces an empty (dry-run) plan", failures);
    check(noChange.stableAssetId == stableAssetIdFor("models/girl.fbx"),
          "plan carries the path-derived stable asset id", failures);

    // ⑤ 内容变化：传递依赖全部进入 rebuild、无重复、拓扑序正确。
    const ReimportPlan changed = buildReimportPlan(before, after, deps);
    check(changed.changed, "byte change is detected", failures);
    check(changed.rebuild.size() == 5,
          "all five transitive dependents are scheduled", failures);
    const auto pos = [&changed](const char* p) {
        return static_cast<int>(std::find(changed.rebuild.begin(),
                                          changed.rebuild.end(), p) -
                                changed.rebuild.begin());
    };
    check(pos("models/girl.vmesh") < pos("models/girl.vskel") &&
              pos("models/girl.vmesh") < pos("scenes/level_b.scene") &&
              pos("models/girl.vmat") < pos("scenes/level_a.scene"),
          "rebuild list respects dependency topological order", failures);
    std::set<std::string> uniq(changed.rebuild.begin(), changed.rebuild.end());
    check(uniq.size() == changed.rebuild.size(),
          "rebuild list has no duplicates", failures);
    check(std::find(changed.unchanged.begin(), changed.unchanged.end(),
                    "models/other.vmesh") != changed.unchanged.end() &&
              std::find(changed.rebuild.begin(), changed.rebuild.end(),
                        "models/other.vmesh") == changed.rebuild.end(),
          "unrelated branch stays in unchanged", failures);
    check(changed.stableAssetId == noChange.stableAssetId,
          "stable asset id does NOT change with content", failures);

    // ⑥ 选项：非传递 / 关闭 vmeta 保留 / 非 dry-run 只是计划标记。
    ReimportOptions shallow;
    shallow.followTransitive = false;
    const ReimportPlan direct = buildReimportPlan(before, after, deps, shallow);
    check(direct.rebuild.size() == 2 &&
              std::find(direct.rebuild.begin(), direct.rebuild.end(),
                        "models/girl.vmesh") != direct.rebuild.end() &&
              std::find(direct.rebuild.begin(), direct.rebuild.end(),
                        "models/girl.vmat") != direct.rebuild.end(),
          "followTransitive=false limits to direct dependents", failures);
    ReimportOptions noMeta;
    noMeta.preserveVmeta = false;
    check(buildReimportPlan(before, after, deps, noMeta).preservedMeta.empty(),
          "preserveVmeta=false clears the preservation list", failures);
    ReimportOptions apply;
    apply.dryRun = false;
    const ReimportPlan exec = buildReimportPlan(before, after, deps, apply);
    check(!exec.dryRun && exec.rebuild == changed.rebuild,
          "dryRun=false changes only the plan flag, not its contents",
          failures);
    check(!changed.preservedMeta.empty() &&
              std::find(changed.preservedMeta.begin(),
                        changed.preservedMeta.end(),
                        "models/girl.vmeta") != changed.preservedMeta.end(),
          "vmeta overrides are explicitly preserved", failures);

    // ⑦ digest 与序列化：确定性、内容敏感、固定字段顺序。
    const ReimportPlan again = buildReimportPlan(before, after, deps);
    check(serializeReimportPlan(changed) == serializeReimportPlan(again),
          "plan serialization is bit-deterministic", failures);
    check(changed.digest != noChange.digest &&
              changed.digest == exec.digest,
          "digest reflects content, not the dryRun flag", failures);
    const std::string text = serializeReimportPlan(changed);
    check(text.find("source=") == 0 &&
              text.find("\nchanged=") != std::string::npos &&
              text.find("\ndigest=") != std::string::npos &&
              text.back() == '\n',
          "serialized plan has fixed field order", failures);
    check(reimportPlanDigest(changed) == reimportPlanDigest(again),
          "digest ignores its own field", failures);

    // ⑧ 真实文件系统扫描适配器：临时目录自建自清，只测排序 / 过滤 /
    //    hash 一致性，不碰工程资产。
    const std::filesystem::path tmp =
        std::filesystem::temp_directory_path() /
        ("venn_reimport_selftest_" + std::to_string(
            reinterpret_cast<uintptr_t>(&failures)));
    std::error_code ec;
    std::filesystem::create_directories(tmp / "sub", ec);
    {
        std::ofstream(tmp / "b.fbx", std::ios::binary) << "BBB";
        std::ofstream(tmp / "a.fbx", std::ios::binary) << "AAA";
        std::ofstream(tmp / "skip.txt", std::ios::binary) << "TXT";
        std::ofstream(tmp / "sub" / "c.fbx", std::ios::binary) << "CCC";
    }
    const std::vector<ContentStamp> scanned =
        scanDirectory(tmp.string(), {"fbx"});
    check(scanned.size() == 3 && scanned[0].path == "a.fbx" &&
              scanned[1].path == "b.fbx" &&
              scanned[2].path == "sub/c.fbx",
          "scanDirectory filters by extension and sorts by relative path",
          failures);
    check(scanned.size() == 3 &&
              scanned[0].hash == fnv1a64String("AAA") &&
              scanned[0].size == 3 && scanned[2].hash == fnv1a64String("CCC"),
          "scanDirectory hashes real file bytes", failures);
    const std::vector<ContentStamp> allFiles = scanDirectory(tmp.string());
    check(allFiles.size() == 4,
          "empty extension filter accepts every file", failures);
    check(scanDirectory((tmp / "missing").string(), {"fbx"}).empty(),
          "missing directory yields empty result", failures);
    // 只删本自检刚创建的那个临时目录。
    std::filesystem::remove_all(tmp, ec);

    std::printf("REIMPORT-TOTAL pass=%d fail=%d\n", g_pass, failures);
    return failures;
}

}  // namespace assetio
