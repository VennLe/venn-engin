#include "material/MaterialGraphVmatIo.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace materialgraph {
namespace {

using ordered_json = nlohmann::ordered_json;

double d6(float v) {
    // 与 paramsToCanonicalJson 的 %.6f 量化口径一致，避免写回后
    // 同一份参数在 JSON 里出现 0.30000001192092896 这类噪声。
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6f", static_cast<double>(v));
    return std::strtod(buf, nullptr);
}

void assignArray(ordered_json& doc, const char* key,
                 std::initializer_list<float> values) {
    ordered_json a = ordered_json::array();
    for (float v : values) a.push_back(d6(v));
    doc[key] = std::move(a);
}

// 贴图槽：保留对象里的 kind/name/srgb，只覆盖 path。
// path 为空 = 解绑，直接删掉整个槽对象（resolveTexture 对缺 key 有默认）。
void assignTexture(ordered_json& doc, const char* key,
                   const std::string& path, bool srgb) {
    if (path.empty()) {
        doc.erase(key);
        return;
    }
    if (!doc.contains(key) || !doc[key].is_object()) {
        ordered_json slot = ordered_json::object();
        slot["kind"] = "file";
        slot["name"] = key;
        slot["path"] = path;
        slot["srgb"] = srgb;
        doc[key] = std::move(slot);
        return;
    }
    doc[key]["path"] = path;
}

std::string readText(const std::string& abs, bool& ok) {
    ok = false;
    std::ifstream f(abs, std::ios::binary);
    if (!f) return std::string();
    std::ostringstream ss;
    ss << f.rdbuf();
    ok = true;
    return ss.str();
}

}  // namespace

bool vmatTextFromParamsView(const std::string& originalText,
                            const MaterialParamsView& v,
                            std::string& out) {
    ordered_json doc = ordered_json::parse(originalText, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) return false;
    // 硬门槛：宁可拒绝写回，也不要把一份不是材质文档的 JSON 改坏。
    if (!doc.contains("type") || doc["type"] != "material") return false;

    assignArray(doc, "baseColor",
                {v.baseColor.x, v.baseColor.y, v.baseColor.z, v.baseColor.w});
    // ⚠ 这两个 key 是 paramsFromVmatJson 的硬门槛，无条件写出。
    doc["metallic"]    = d6(v.metallic);
    doc["roughness"]   = d6(v.roughness);
    doc["normalScale"] = d6(v.normalScale);
    doc["ao"]          = d6(v.ao);
    assignArray(doc, "emissive", {v.emissive.x, v.emissive.y, v.emissive.z});
    doc["alphaCutoff"]  = d6(v.alphaCutoff);
    doc["alphaMode"]    = v.alphaMode;
    doc["shadingModel"] = v.shadingModel;
    doc["doubleSided"]  = v.doubleSided;
    assignTexture(doc, "albedo", v.albedo, true);
    assignTexture(doc, "normal", v.normal, false);
    assignTexture(doc, "orm",    v.orm,    false);

    // type / version / id / library / 以及 resolveMaterial 认识的全部
    // 其它 key 一个都不碰（ordered_json 保住了插入序）。
    out = doc.dump(2) + "\n";
    return true;
}

bool writeVmatFromParamsView(const std::string& absPath,
                             const MaterialParamsView& v,
                             std::string* err) {
    namespace fs = std::filesystem;
    auto fail = [&](const char* why) {
        if (err) *err = why;
        return false;
    };

    bool readOk = false;
    const std::string original = readText(absPath, readOk);
    if (!readOk) return fail("cannot-read-original");
    std::string text;
    if (!vmatTextFromParamsView(original, v, text))
        return fail("not-a-material-document");

    const std::string tmp = absPath + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return fail("cannot-open-tmp");
        f.write(text.data(), static_cast<std::streamsize>(text.size()));
        f.flush();
        if (!f) return fail("write-failed");
    }
    // Windows 的 rename 不允许覆盖已存在目标，所以先备份原件再替换；
    // 任一步失败都把原件恢复回去，绝不留下「资产被删掉」这种结果。
    const std::string bak = absPath + ".p1bak";
    std::error_code ec;
    fs::copy_file(absPath, bak, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(tmp, ignored);
        return fail("backup-failed");
    }
    fs::remove(absPath, ec);
    ec.clear();
    fs::rename(tmp, absPath, ec);
    if (ec) {
        std::error_code ignored;
        fs::copy_file(bak, absPath, fs::copy_options::overwrite_existing,
                      ignored);
        fs::remove(tmp, ignored);
        fs::remove(bak, ignored);
        return fail("rename-failed");
    }
    fs::remove(bak, ec);
    if (err) err->clear();
    return true;
}

}  // namespace materialgraph
