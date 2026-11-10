// ============================================================
// assetc/main.cpp —— AssetC：离线资产编译器
//
// 用法：
//   AssetC model.fbx                    → 同目录 model.vmesh
//   AssetC a.fbx b.fbx -o out/          → 批量，输出到 out/
//   AssetC assets/models --recursive    → 目录批处理
//   AssetC --info model.vmesh           → 只读体检（不解几何）
//   AssetC --check model.vmesh          → 校验完整性（CRC + 越界）
//
// 退出码：0 = 全部成功；1 = 有失败（批量模式不中断，逐个报）。
//
// 为什么这是个**独立可执行文件**而不是编辑器的一个子命令：
//   1. 它不该要求 Vulkan 设备活着（构建机 / CI 上没有）；
//   2. 它的依赖方向是 `assetc → assetio`，**不经过** engine/，
//      所以永远不会因为渲染层改动而需要重编这个工具；
//   3. 批量转码（一个目录几百个 FBX）是离线行为，跟"打开编辑器"
//      这件事没有关系，混在一起会让人以为必须先开编辑器才能烤资产。
// ============================================================

#include "assetio/AutoRig.h"
#include "assetio/Binary.h"
#include "assetio/FbxImport.h"
#include "assetio/Ingest.h"
#include "assetio/MeshFormat.h"
#include "assetio/ProcAnim.h"
#include "assetio/SkelFormat.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// 贴图路径必须写成"**相对资产根**"，资产才能连同贴图一起拷到别的机器。
// `--asset-root` 没给时按输入文件往上找最近的 `assets` 目录（本项目约定
// `<root>/assets`）；找不到就退化成该文件所在目录 —— 结果仍然是相对路径，
// 只是根不同。
//
// ⚠ 不推断的后果不是"贴图路径丑一点"，而是**全部为空**：
//   `relativizeTo(p, "")` 里有 `if (assetRoot.empty()) return "";`，
//   于是每个材质的 `albedoPath` 都是空 → `--info` 打 `albedo=-` →
//   角色渲染成**纯白石膏像**。Alicia 就这么白了一整轮
//   （见 docs/alicia_import.md §6 遗留 2）。
std::string guessAssetRoot(const std::string& input) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(input), ec);
    if (ec) p = fs::path(input);
    for (fs::path q = p.parent_path(); !q.empty(); q = q.parent_path()) {
        if (q.filename() == "assets") return q.string();
        if (q == q.root_path()) break;
    }
    return p.parent_path().string();
}

struct Args {
    std::vector<std::string> inputs;
    std::string output;        // -o：文件或目录
    std::string assetRoot;
    float scale = 1.0f;
    float rotTolDeg = 0.1f;
    bool weld = true;
    bool optimize = true;
    bool reduceAnim = true;
    bool recursive = false;
    bool info = false;
    bool check = false;
    bool quiet = false;
    // ---- 自动绑骨（P2）----
    bool autRig = false;
    bool forceRig = false;
    bool stripSkin = false;
    // ---- 程序化动画（P3）----
    bool procAnim = false;
    float animFps = 30.0f;
    // ---- 独立骨架资产（UE 的 Skeleton 资产模型，2026-11-06）----
    std::string extractSkel;   // --extract-skel：把骨架另存成 .vskel
    std::string skelRef;       // --skel-ref：写进 .vmesh 的骨架引用
    // ---- 一键角色接入（2026-11-07）----
    bool ingestChar = false;   // --ingest-character
    std::string ueClips;       // --ue-clips：UE 动画包路径（默认资产根下
                               //   ue/mannequin/ue_clips.json）
};

void usage() {
    std::printf(
        "AssetC —— Venn 资产编译器（FBX → .vmesh）\n"
        "\n"
        "  AssetC <input.fbx|dir> [...] [options]\n"
        "\n"
        "选项：\n"
        "  -o <path>        输出文件或目录（默认：与源文件同目录同名 .vmesh）\n"
        "  --asset-root <d> 资产根（用于把贴图路径规范成相对路径）\n"
        "  --scale <s>      尺寸倍数（默认 1.0），对应 .vmeta 的 import.scale\n"
        "  --no-weld        不合并重复顶点\n"
        "  --no-optimize    不做顶点缓存重排\n"
        "  --no-anim-reduce 不做动画抽帧\n"
        "  --rot-tol <deg>  旋转抽帧容差（默认 0.1 度）\n"
        "  -r, --recursive  目录递归\n"
        "  --info           只打印体检信息（.vmesh 与 .vskel 都认）\n"
        "  --check          校验完整性（CRC/越界），不写任何东西\n"
        "  -q, --quiet      安静模式（只输出 ASSETC 结果行）\n"
        "  -h, --help       这条帮助\n"
        "\n"
        "自动绑骨（P2，产出 UE5 Mannequin 骨架 `SK_Mannequin` 那套骨名）：\n"
        "  --autorig        对**静态**人形网格自动生成骨架 + 蒙皮权重\n"
        "  --force-rig      已有骨架时也覆盖\n"
        "  --strip-skin     丢掉骨架/动画/权重，产出静态网格\n"
        "                   （用来做\"先去掉原厂绑定、再自动绑\"的对照）\n"
        "\n"
        "程序化动画（P3）：\n"
        "  --procanim       生成 idle / walk / run / jump 四段基础动画\n"
        "                   （需要骨架；可跟在 --autorig 后面一次做完）\n"
        "  --anim-fps <n>   关键帧采样率（默认 30）\n"
        "\n"
        "独立骨架资产（对标 UE 的 Skeleton 资产 SK_Mannequin）：\n"
        "  --extract-skel <out.vskel>  把 .vmesh（或 .fbx）里的骨架另存成\n"
        "                              独立骨架资产，并写入默认挂点\n"
        "                              （weapon_r / weapon_l / eye）\n"
        "  --skel-ref <relpath>        把骨架引用写进 .vmesh（相对资产根），\n"
        "                              加载器会优先用那个 .vskel 的骨表\n"
        "\n"
        "一键角色接入（2026-11-07，`docs/character_ingest.md`）：\n"
        "  --ingest-character          本地 FBX 人形模型 → UE5 Mannequin 骨架\n"
        "                              + UE 动画包，一条命令跑完。两种形态\n"
        "                              都认：自带骨骼权重（重定向）、纯静态\n"
        "                              网格（自动绑骨）。默认顺手抽 .vskel\n"
        "                              并写引用（对齐 alicia 的资产结构）。\n"
        "  --ue-clips <path>           UE 动画包（默认 <资产根>/ue/mannequin/\n"
        "                              ue_clips.json，由 tools/ue_export/\n"
        "                              clips_to_json.py 从 UE 导出的 glb 生成）\n");
}

bool isFbx(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".fbx";
}

bool isVmesh(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".vmesh";
}

bool isVskel(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".vskel";
}

std::vector<std::uint8_t> readFile(const fs::path& p, bool& ok) {
    std::ifstream f(p, std::ios::binary);
    if (!f) { ok = false; return {}; }
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 0) { ok = false; return {}; }
    f.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(n));
    if (n > 0) f.read(reinterpret_cast<char*>(buf.data()), n);
    ok = f.good() || f.eof();
    return buf;
}

bool writeFile(const fs::path& p, const std::vector<std::uint8_t>& data) {
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    if (!data.empty())
        f.write(reinterpret_cast<const char*>(data.data()),
                static_cast<std::streamsize>(data.size()));
    return f.good();
}

std::string humanBytes(std::uint64_t n) {
    char buf[64];
    if (n >= 1024ull * 1024ull)
        std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(n) / (1024.0 * 1024.0));
    else if (n >= 1024ull)
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(n) / 1024.0);
    else
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(n));
    return buf;
}

int doInfo(const Args& a) {
    for (const std::string& in : a.inputs) {
        bool ok = false;
        const std::vector<std::uint8_t> bytes = readFile(in, ok);
        if (!ok) {
            std::printf("ASSETC FAIL %s reason=read_error\n", in.c_str());
            return 1;
        }
        assetio::MeshFileInfo info;
        std::string err;
        if (!assetio::inspectMeshFile(bytes.data(), bytes.size(), info, &err)) {
            std::printf("ASSETC FAIL %s reason=%s\n", in.c_str(), err.c_str());
            return 1;
        }
        std::printf("ASSETC INFO %s\n", in.c_str());
        std::printf("ASSETC   version=%u flags=0x%x sections=%u bytes=%s\n",
                    info.version, info.flags, info.sectionCount,
                    humanBytes(info.bytes).c_str());
        std::printf("ASSETC   submeshes=%u vertices=%llu indices=%llu index16=%d\n",
                    info.subMeshCount,
                    static_cast<unsigned long long>(info.vertexCount),
                    static_cast<unsigned long long>(info.indexCount),
                    info.index16 ? 1 : 0);
        // 顶点格式世代（§13）。挂在**独立一行**上而不是接在上一行末尾：
        // verify_vmesh 的 B2 正则是 `submeshes=(\d+) vertices=(\d+)
        // indices=(\d+) index16=(\d)`，往它后面追加字段本身不会红，
        // 但下一个人再追加就会踩在同一个位置上各写一遍。
        std::printf("ASSETC   vfmt meshVersion=%u stride=%u\n",
                    info.meshVersion, info.vertexStride);
        std::printf("ASSETC   joints=%u clips=%u materials=%u sourceHash=%016llx\n",
                    info.jointCount, info.clipCount, info.materialCount,
                    static_cast<unsigned long long>(info.sourceHash));
        // 独立骨架引用（2026-11-06）。空也要打 —— "查过了，没有"和
        // "忘了查"在验收脚本里是两件事（同 morph 那一行的理由）。
        std::printf("ASSETC   skelRef=%s\n",
                    info.skeletonPath.empty() ? "-" : info.skeletonPath.c_str());
        // morph 单独一行（§14）：0 也要打 —— "查过了，没有"和"忘了查"
        // 在验收脚本里是两件事。
        std::printf("ASSETC   morph targets=%u deltas=%llu channels=%u\n",
                    info.morphTargetCount,
                    static_cast<unsigned long long>(info.morphDeltaCount),
                    info.morphChannelCount);

        // 世界包围盒 + "多高"。
        //
        // 为什么要专门打这一行：**尺度是导入链最容易错、也最难靠肉眼发现的东西**
        // （差 100 倍时渲染出来仍然"像个模型"，只是人物比树还高）。围栏数字给人看，
        // 也给脚本断言用 —— 单位是**米**，引擎约定 Z 轴朝上。
        //
        // 口径与运行时一致：子网格顶点 AABB × `transform` 的 8 角 → 世界 AABB
        // （见 `MeshFormat.cpp` 读端末尾那段）。不另写一套算法，否则 CLI 报的数和
        // 引擎里实际的数会对不上。
        assetio::SourceModel m;
        if (assetio::readMeshFile(bytes.data(), bytes.size(), m, &err)) {
            const glm::vec3 sz = m.boundsMax - m.boundsMin;
            std::printf("ASSETC   bounds min=(%.3f, %.3f, %.3f) max=(%.3f, %.3f, %.3f)\n",
                        m.boundsMin.x, m.boundsMin.y, m.boundsMin.z,
                        m.boundsMax.x, m.boundsMax.y, m.boundsMax.z);
            std::printf("ASSETC   size=%.3f x %.3f x %.3f m  height(Z)=%.3f m\n",
                        sz.x, sz.y, sz.z, sz.z);

            // 片段名 + 时长：导入之后第一个要问的就是"这模型有哪些动画"，
            // 而 `clipName` 必须一字不差地写进场景 JSON（写错 = 静默不动）。
            for (const assetio::SourceClip& c : m.clips) {
                std::printf("ASSETC   clip \"%s\" %.2f s  tracks=%zu\n",
                            c.name.c_str(), static_cast<double>(c.duration),
                            c.tracks.size());
            }
            // 材质名同理（材质覆盖按名字/ID 挂在 `.vmeta` 上）。
            std::size_t shown = 0;
            for (const assetio::SourceMaterial& mt : m.materials) {
                if (shown++ >= 8) { std::printf("ASSETC   material ...\n"); break; }
                std::printf("ASSETC   material \"%s\" albedo=%s\n",
                            mt.name.c_str(),
                            mt.albedoPath.empty() ? "-" : mt.albedoPath.c_str());
            }

            // 关节：位置与父下标都打出来。
            // 为什么需要：自动绑骨的正确性靠"与厂商骨架按名字对比位置"来
            // 判定（见 tools/verify_autorig.py），没有这一行就没法建立
            // ground truth。位置打到 0.1 mm，够看，也不至于刷屏。
            //
            // 附带的蒙皮统计（`skinVerts`）能区分两种"没有权重"：
            // ① 顶点权重全 0（漏写）② 权重有但全指向 0 号关节（写错）。
            // 只看 `joints>0` 是分辨不出来的。
            std::size_t skinVerts = 0;
            for (const assetio::SourceSubMesh& sm : m.subMeshes) {
                for (const assetio::Vertex& v : sm.vertices) {
                    const float w = v.weights[0] + v.weights[1] +
                                    v.weights[2] + v.weights[3];
                    if (w > 1.0e-4f) ++skinVerts;
                }
            }
            std::printf("ASSETC   skinVerts=%zu / %zu\n", skinVerts,
                        m.vertexCount());
            // 世界位置 = 沿父链累乘 restLocal（**用整矩阵**，不是只累加
            // 平移）。厂商导出器的骨骼局部轴常是 Y-up、单位 cm，靠 restLocal
            // 的旋转+缩放映射到引擎的 Z-up / 米 —— 只累加平移列会得到
            // 一堆"人体比例全错"的假数据（实测：脊柱只涨 9.9，像是
            // 差了 100 倍）。
            std::vector<glm::mat4> world(m.joints.size(), glm::mat4(1.0f));
            for (std::size_t i = 0; i < m.joints.size(); ++i) {
                const int par = m.joints[i].parent;
                world[i] = (par >= 0 && static_cast<std::size_t>(par) < i)
                               ? world[static_cast<std::size_t>(par)] *
                                     m.joints[i].restLocal
                               : m.joints[i].restLocal;
            }
            for (std::size_t i = 0; i < m.joints.size(); ++i) {
                const assetio::SourceJoint& j = m.joints[i];
                const glm::vec3 up = glm::vec3(j.restLocal[3]);
                const glm::vec3 wp = glm::vec3(world[i][3]);
                std::printf("ASSETC   joint %zu \"%s\" parent=%d local=(%.4f, "
                            "%.4f, %.4f) world=(%.4f, %.4f, %.4f)\n",
                            i, j.name.c_str(), j.parent,
                            static_cast<double>(up.x),
                            static_cast<double>(up.y),
                            static_cast<double>(up.z),
                            static_cast<double>(wp.x),
                            static_cast<double>(wp.y),
                            static_cast<double>(wp.z));
            }
        }
    }
    return 0;
}

// ---------------------------------------------------------------- 绑骨相关

// 丢掉骨架 / 动画 / 权重 → 静态网格。
// 用途：拿一个**原厂已绑好**的角色做自动绑骨的对照实验 —— 先剥掉原厂
// 绑定得到"静态网格"，再跑 --autorig，最后按关节名与厂商骨架逐点比较。
// 没有这条，验证就只剩"看起来像个人"，那是没有说服力的。
void stripSkin(assetio::SourceModel& m) {
    const std::size_t j = m.joints.size();
    const std::size_t c = m.clips.size();
    m.joints.clear();
    m.topoOrder.clear();
    m.clips.clear();
    m.invMeshNode = glm::mat4(1.0f);
    for (assetio::SourceSubMesh& sm : m.subMeshes)
        for (assetio::Vertex& v : sm.vertices) {
            v.joints[0] = v.joints[1] = v.joints[2] = v.joints[3] = 0;
            v.weights[0] = v.weights[1] = v.weights[2] = v.weights[3] = 0.0f;
        }
    std::printf("ASSETC STRIP-SKIN joints=%zu clips=%zu -> 0/0\n", j, c);
}

// 跑自动绑骨并打锚点。返回 false = 失败（调用方计一次 fail）。
//
// 锚点分两行：
//   `AUTORIG`        —— 量测 + 汇总（回归断总量）
//   `AUTORIG-JOINT`  —— 每个关节的位置（回归按**名字**与厂商骨架对比）
// 位置精度打到小数点后 4 位（0.1 mm）：差 1 cm 是"能接受的比例误差"，
// 差 0.1 m 就是"绑歪了"，两者必须在日志里就能分辨。
bool runAutoRig(assetio::SourceModel& m, const Args& a) {
    assetio::AutoRigOptions ro;
    ro.overwriteExisting = a.forceRig;
    // rest 旋转照抄 UE 包（ue_clips.json 的 restPose）——UE 包 R 轨道
    // 直抄语义正确的唯一前提。包路径由 --ue-clips 给出（与 ingest 共用）。
    ro.ueClipsPath = a.ueClips;
    assetio::AutoRigReport rep;
    std::string err;
    if (!assetio::autoRigHumanoid(m, ro, &rep, &err)) {
        std::printf("ASSETC AUTORIG ok=0 reason=%s\n", err.c_str());
        return false;
    }
    std::printf("ASSETC AUTORIG ok=1 height=%.3f fullH=%.3f armSpan=%.3f "
                "armAxis=%d fwdSign=%.0f halfSpan=%.3f joints=%d verts=%d "
                "measured=%d props=%d rigged=%d maxInf=%.0f maxErr=%.2e\n",
                static_cast<double>(rep.height),
                static_cast<double>(rep.fullHeight),
                static_cast<double>(rep.armSpan), rep.armAxis,
                static_cast<double>(rep.fwdSign),
                static_cast<double>(rep.halfSpan), rep.jointCount,
                rep.vertices, rep.measuredVerts, rep.propSubmeshes,
                rep.verticesRigged,
                static_cast<double>(rep.maxInfluences),
                static_cast<double>(rep.maxWeightError));

    // 每根骨的"主影响"顶点数（weight[0] 指向它）。用来抓**死骨**：
    // 一根骨一个顶点都不主导，说明它落在空气里 —— 姿势上看不出来，
    // 但程序化动画里那条腿会完全不动。
    std::vector<int> primary(static_cast<std::size_t>(rep.jointCount), 0);
    for (const assetio::SourceSubMesh& sm : m.subMeshes) {
        for (const assetio::Vertex& v : sm.vertices) {
            if (v.weights[0] <= 0.0f) continue;
            const std::uint32_t j = v.joints[0];
            if (j < primary.size()) ++primary[j];
        }
    }
    for (std::size_t i = 0; i < rep.jointNames.size(); ++i) {
        const glm::vec3& p = rep.jointPositions[i];
        std::printf("ASSETC AUTORIG-JOINT %s (%.4f, %.4f, %.4f) verts=%d\n",
                    rep.jointNames[i].c_str(), static_cast<double>(p.x),
                    static_cast<double>(p.y), static_cast<double>(p.z),
                    primary[i]);
    }
    return true;
}

// 生成四段基础动画并打锚点。
//
// `PROCANIM-PROBE` 那一行是**这条路唯一的验收依据**：
// 一段姿势数据是否"在走"不能靠看截图（静帧永远像在走），只能靠
// "脚相对髋关节的前向位移范围"和"抬升高度"这两个数。
// 前向范围小 = 腿没摆起来；抬升小 = 脚在地上拖；方向反了则相位错，
// 所以 verify 脚本还会检查"脚最前的那一刻是不是 p≈0.25"。
bool runProcAnim(assetio::SourceModel& m, const Args& a) {
    assetio::ProcAnimOptions po;
    po.fps = a.animFps;
    assetio::ProcAnimReport rep;
    std::string err;
    if (!assetio::generateLocomotionClips(m, po, &rep, &err)) {
        std::printf("ASSETC PROCANIM ok=0 reason=%s\n", err.c_str());
        return false;
    }
    std::printf("ASSETC PROCANIM ok=1 clips=%d tracks=%d keys=%d fps=%.0f\n",
                static_cast<int>(rep.clipNames.size()), rep.totalTracks,
                rep.totalKeys, static_cast<double>(po.fps));
    for (std::size_t i = 0; i < rep.clipNames.size(); ++i) {
        std::printf("ASSETC PROCANIM-CLIP %s dur=%.2f\n",
                    rep.clipNames[i].c_str(),
                    static_cast<double>(rep.durations[i]));
    }
    std::printf("ASSETC PROCANIM-PROBE walkFootFwd=%.4f walkFootLift=%.4f "
                "runFootFwd=%.4f runFootLift=%.4f walkHandFwd=%.4f "
                "idleDrift=%.4f walkFootFwdMaxPhase=%.3f "
                "walkSwingFwdVel=%.3f walkHandLat=%.4f runHandLat=%.4f "
                "runHandFwd=%.4f\n",
                static_cast<double>(rep.walkFootForwardRange),
                static_cast<double>(rep.walkFootLift),
                static_cast<double>(rep.runFootForwardRange),
                static_cast<double>(rep.runFootLift),
                static_cast<double>(rep.walkHandForwardRange),
                static_cast<double>(rep.idleRootDrift),
                static_cast<double>(rep.walkFootFwdMaxPhase),
                static_cast<double>(rep.walkSwingFwdVel),
                static_cast<double>(rep.walkHandLateral),
                static_cast<double>(rep.runHandLateral),
                static_cast<double>(rep.runHandForwardRange));
    // 跳跃的"双脚离地"单独一行：它是 P6 那条需求的唯一硬证据
    // （静帧截图里"腿收了"和"腿没动"几乎分不出来 —— 膝盖是沿视线摆的）。
    std::printf("ASSETC PROCANIM-JUMP jumpFootLift=%.4f jumpFootPeakZ=%.4f\n",
                static_cast<double>(rep.jumpFootLift),
                static_cast<double>(rep.jumpFootPeakZ));

    // ---- 8 方向移动集 ----
    //
    // `want=` / `travel=` 这一对是唯一能证明"这段真的是往那个方向迈"的
    // 证据：`travel` 是摆动相脚掌相对髋的速度方向（FK 出来的 Δ/Δt 再
    // atan2），与 clip 自己的朝向无关。两者差太远 = 方向集放错了轴，
    // 在二维混合空间里的表现是"侧移时人在原地蹭腿"，而单看某一段
    // 静帧完全正常。
    int dirOk = 0;
    for (const auto& d : rep.dirs) {
        if (d.ok) ++dirOk;
    }
    if (!rep.dirs.empty()) {
        std::printf("ASSETC PROCANIM-DIRS n=%d ok=%d\n",
                    static_cast<int>(rep.dirs.size()), dirOk);
        for (const auto& d : rep.dirs) {
            std::printf("ASSETC PROCANIM-DIR %s want=%.1f travel=%.1f "
                        "range=%.4f ok=%d\n",
                        d.clip.c_str(), static_cast<double>(d.wantDeg),
                        static_cast<double>(d.travelDeg),
                        static_cast<double>(d.footRange), d.ok ? 1 : 0);
        }
    }
    return true;
}

// ---- 一键角色接入（P7，2026-11-07，`docs/character_ingest.md`）----
//
// 两种形态自动分派（用户原话："支持既有原生骨骼，又没有任何骨骼的静态
// 网格体的两种方案"）：
//   · joints 为空（静态网格）→ 复用 `--autorig` 的实现自动绑骨；
//   · 有原生骨架 → `retargetSourceToMannequin` 重定向（骨表与 engine 侧
//     装配路径同一份，`assetio/MannequinMap.h`）。
// 然后统一合并 UE 动画包（`--ue-clips`，默认资产根下
// ue/mannequin/ue_clips.json）→ UE 的 20 段真 clip 直接可播。
//
// missing>0 / droppedTracks>0 都是 WARN 不是失败：骨架完整、能播，只是
// 命名不标准的源骨架（或 twist/手指骨）吃不到全部姿势 —— 数字在报告行里，
// 别把它们藏起来。
bool runIngest(assetio::SourceModel& m, const Args& a, const std::string& in) {
    assetio::IngestReport rep;

    // 包路径只算一次：autorig 的 rest 旋转与动画合并必须读**同一份**包。
    // 曾经 runAutoRig 直接取 a.ueClips（未指定时是空串 → 读不到 restPose
    // → 回落"沿骨方向"的 fallback），而这里另算默认路径成功读到 UE rest
    // 的 R 轨道 —— 于是 rest 与轨道来自两套坐标系，FK 第 0 帧就把腿甩
    // 出 1.6 m。R 轨道是**绝对局部旋转**，rest 必须逐骨照抄 UE restPose。
    Args aa = a;
    if (aa.ueClips.empty()) {
        const std::string root =
            a.assetRoot.empty() ? guessAssetRoot(in) : a.assetRoot;
        aa.ueClips = (fs::path(root) / "ue" / "mannequin" /
                      "ue_clips.json").string();
    }

    if (m.joints.empty()) {
        if (!runAutoRig(m, aa)) return false;
        rep.skelAction = assetio::IngestReport::SkelAction::AutoRigged;
        rep.resultJoints = static_cast<int>(m.joints.size());
        rep.ueBones = assetio::mannequinBoneCount();   // autorig 直出 UE 骨名
    } else if (!assetio::retargetSourceToMannequin(m, rep)) {
        std::printf("ASSETC INGEST ok=0 reason=retarget_failed\n");
        return false;
    }

    if (!assetio::adoptUeClips(m, aa.ueClips, rep)) return false;

    // 材质贴图：Unity 风格的 Materials/*.json（UE/Unity 导出的常态 ——
    // FBX 里只有材质名，贴图引用在旁边的 JSON 里）。找不到就跳过。
    {
        const std::string root =
            a.assetRoot.empty() ? guessAssetRoot(in) : a.assetRoot;
        assetio::adoptMaterialTextures(m, fs::path(in).parent_path().string(),
                                       root, rep);
    }

    const char* act = "?";
    switch (rep.skelAction) {
    case assetio::IngestReport::SkelAction::AutoRigged:      act = "autorig"; break;
    case assetio::IngestReport::SkelAction::Retargeted:      act = "retarget"; break;
    case assetio::IngestReport::SkelAction::AlreadyMannequin: act = "already"; break;
    case assetio::IngestReport::SkelAction::None:            act = "none"; break;
    }
    std::printf("ASSETC INGEST ok=1 action=%s srcJoints=%d joints=%d "
                "ueBones=%d copied=%d synth=%d aux=%d missing=%d "
                "pkgClips=%d adopted=%d skipped=%d tracks=%d dropped=%d "
                "mats=%d texCopied=%d "
                "height=%.3f ueHeight=%.3f scale=%.3f\n",
                act, rep.sourceJoints, rep.resultJoints, rep.ueBones,
                rep.copied, rep.synthesized, rep.keptAux, rep.missing,
                rep.pkgClips, rep.adoptedClips, rep.skippedClips,
                rep.adoptedTracks, rep.droppedTracks,
                rep.materialsUpdated, rep.texturesCopied,
                static_cast<double>(rep.modelHeight),
                static_cast<double>(rep.ueHeight),
                static_cast<double>(rep.heightScale));
    // 缺料明细：最多 8 条，再多只给数（刷屏的日志没人读）。
    for (std::size_t i = 0; i < rep.missingSources.size() && i < 8; ++i)
        std::printf("ASSETC INGEST-MISSING %s\n",
                    rep.missingSources[i].c_str());
    if (rep.missingSources.size() > 8)
        std::printf("ASSETC INGEST-MISSING ... +%d more\n",
                    static_cast<int>(rep.missingSources.size()) - 8);
    for (std::size_t i = 0; i < rep.missingTrackBones.size() && i < 8; ++i)
        std::printf("ASSETC INGEST-NOBONE %s\n",
                    rep.missingTrackBones[i].c_str());
    if (rep.missingTrackBones.size() > 8)
        std::printf("ASSETC INGEST-NOBONE ... +%d more\n",
                    static_cast<int>(rep.missingTrackBones.size()) - 8);
    return true;
}

int doCheck(const Args& a) {
    int fails = 0;    for (const std::string& in : a.inputs) {
        bool ok = false;
        const std::vector<std::uint8_t> bytes = readFile(in, ok);
        if (!ok) {
            std::printf("ASSETC FAIL %s reason=read_error\n", in.c_str());
            ++fails;
            continue;
        }
        assetio::SourceModel m;
        std::string err;
        if (isVskel(fs::path(in))) {
            // 骨架资产在 `--check` 下也走一遍完整读取：`readSkelFile` 自带
            // 骨表自洽校验（摘要 vs 内容、父下标越界、topo 下标越界），
            // 这些是 CRC 查不出来的。
            assetio::SourceSkeletonAsset sk;
            if (!assetio::readSkelFile(bytes.data(), bytes.size(), sk, &err)) {
                std::printf("ASSETC FAIL %s reason=%s\n", in.c_str(), err.c_str());
                ++fails;
                continue;
            }
            std::printf("ASSETC OK %s joints=%d sockets=%zu digest=%016llx\n",
                        in.c_str(), sk.jointCount(), sk.sockets.size(),
                        static_cast<unsigned long long>(sk.boneDigest));
            continue;
        }
        if (!assetio::readMeshFile(bytes.data(), bytes.size(), m, &err)) {
            std::printf("ASSETC FAIL %s reason=%s\n", in.c_str(), err.c_str());
            ++fails;
            continue;
        }
        // 语义自检：索引不能越界（这是"能读出来"和"能用"之间的差别）
        bool bad = false;
        for (const auto& sm : m.subMeshes) {
            for (std::uint32_t idx : sm.indices) {
                if (idx >= sm.vertices.size()) { bad = true; break; }
            }
            if (bad) break;
        }
        if (bad) {
            std::printf("ASSETC FAIL %s reason=index_out_of_range\n", in.c_str());
            ++fails;
            continue;
        }
        std::printf("ASSETC OK %s submeshes=%zu verts=%zu tris=%zu joints=%zu clips=%zu\n",
                    in.c_str(), m.subMeshes.size(), m.vertexCount(),
                    m.triangleCount(), m.joints.size(), m.clips.size());
    }
    return fails ? 1 : 0;
}

// ------------------------------------------------------------ 独立骨架资产
//
// `--extract-skel`：把已经烤好的模型里的骨架**另存**成一个 `.vskel`。
//
// 为什么是"从 .vmesh 提取"而不是"从 FBX 直接生成"：走同一条读取路径，
// 得到的骨表与运行时看到的那份**逐位相同**（包括提取时若用过 `--autorig`
// 新长出来的骨）。从 FBX 再解析一遍就有两份骨表，迟早对不上。
bool writeSkeletonAsset(const assetio::SourceModel& m, const std::string& outPath,
                        std::string* err) {
    if (m.joints.empty()) {
        if (err) *err = "no_skeleton";
        return false;
    }
    assetio::SourceSkeletonAsset sk;
    sk.name = fs::path(outPath).stem().string();
    sk.joints = m.joints;
    sk.topoOrder = m.topoOrder;
    sk.invMeshNode = m.invMeshNode;
    sk.sourceHash = m.sourceHash;
    sk.boneDigest = assetio::skeletonBoneDigest(sk.joints);
    // 默认挂点（UE 的 weapon_r / weapon_l + 我们的 eye）。
    // 骨名按候选表解析，解析不到就不建那个挂点 —— 见 SkelFormat.h。
    assetio::applyDefaultSockets(sk.joints, sk.sockets);

    const std::vector<std::uint8_t> bytes = assetio::writeSkelFile(sk);
    if (bytes.empty() || !writeFile(outPath, bytes)) {
        if (err) *err = "write_error";
        return false;
    }
    std::printf("ASSETC SKEL OK %s joints=%zu sockets=%zu digest=%016llx "
                "bytes=%zu\n",
                outPath.c_str(), sk.joints.size(), sk.sockets.size(),
                static_cast<unsigned long long>(sk.boneDigest), bytes.size());
    for (const assetio::SourceSocket& s : sk.sockets) {
        std::printf("ASSETC   socket \"%s\" -> \"%s\"\n", s.name.c_str(),
                    s.boneName.c_str());
    }
    return true;
}

int doSkelInfo(const Args& a) {
    int fails = 0;
    for (const std::string& in : a.inputs) {
        bool ok = false;
        const std::vector<std::uint8_t> bytes = readFile(in, ok);
        if (!ok) {
            std::printf("ASSETC FAIL %s reason=read_error\n", in.c_str());
            ++fails;
            continue;
        }
        assetio::SkelFileInfo info;
        std::string err;
        if (!assetio::inspectSkelFile(bytes.data(), bytes.size(), info, &err)) {
            std::printf("ASSETC FAIL %s reason=%s\n", in.c_str(), err.c_str());
            ++fails;
            continue;
        }
        std::printf("ASSETC SKELINFO %s\n", in.c_str());
        std::printf("ASSETC   version=%u flags=0x%x sections=%u bytes=%s\n",
                    info.version, info.flags, info.chunkCount,
                    humanBytes(info.bytes).c_str());
        std::printf("ASSETC   joints=%u topo=%u sockets=%u engineXform=%d\n",
                    info.jointCount, info.topoCount, info.socketCount,
                    info.hasEngineXform ? 1 : 0);
        std::printf("ASSETC   boneDigest=%016llx sourceHash=%016llx\n",
                    static_cast<unsigned long long>(info.boneDigest),
                    static_cast<unsigned long long>(info.sourceHash));

        // 完整读一遍：`--info` 要能报出"挂点挂在哪根骨"，只读头是报不出来的。
        assetio::SourceSkeletonAsset sk;
        if (assetio::readSkelFile(bytes.data(), bytes.size(), sk, &err)) {
            for (const assetio::SourceSocket& s : sk.sockets) {
                const int bone = sk.findJoint(s.boneName);
                std::printf("ASSETC   socket \"%s\" bone=\"%s\" index=%d\n",
                            s.name.c_str(), s.boneName.c_str(), bone);
            }
            std::size_t shown = 0;
            for (const assetio::SourceJoint& j : sk.joints) {
                if (shown++ >= 8) { std::printf("ASSETC   joint ...\n"); break; }
                std::printf("ASSETC   joint \"%s\" parent=%d\n", j.name.c_str(),
                            j.parent);
            }
        } else {
            std::printf("ASSETC FAIL %s reason=%s\n", in.c_str(), err.c_str());
            ++fails;
        }
    }
    return fails ? 1 : 0;
}

// `--info` 按扩展名分工：`.vskel` 走骨架体检，其余走网格体检。
//
// 为什么不分两个开关：`AssetC --info assets` 这种目录批处理会同时碰到
// 两种文件，分成两个开关就得跑两遍、还得各写一个 `-r` 过滤条件。
// 让工具自己看扩展名，比让脚本记得"先筛 .vskel 再筛 .vmesh"可靠。
int doInfoDispatch(const Args& a) {
    Args mesh = a;
    Args skel = a;
    mesh.inputs.clear();
    skel.inputs.clear();
    for (const std::string& in : a.inputs)
        (isVskel(fs::path(in)) ? skel : mesh).inputs.push_back(in);

    int rc = 0;
    if (!mesh.inputs.empty() && doInfo(mesh) != 0) rc = 1;
    if (!skel.inputs.empty() && doSkelInfo(skel) != 0) rc = 1;
    return rc;
}

} // namespace

int main(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        const std::string s = argv[i];
        auto next = [&](const char* what) -> std::string {
            if (i + 1 >= argc) {
                std::printf("ASSETC FAIL reason=missing_arg option=%s\n", what);
                std::exit(2);
            }
            return argv[++i];
        };
        if (s == "-h" || s == "--help") { usage(); return 0; }
        else if (s == "-o") a.output = next("-o");
        else if (s == "--asset-root") a.assetRoot = next("--asset-root");
        else if (s == "--scale") a.scale = std::stof(next("--scale"));
        else if (s == "--rot-tol") a.rotTolDeg = std::stof(next("--rot-tol"));
        else if (s == "--no-weld") a.weld = false;
        else if (s == "--no-optimize") a.optimize = false;
        else if (s == "--no-anim-reduce") a.reduceAnim = false;
        else if (s == "-r" || s == "--recursive") a.recursive = true;
        else if (s == "--info") a.info = true;
        else if (s == "--check") a.check = true;
        else if (s == "-q" || s == "--quiet") a.quiet = true;
        else if (s == "--autorig") a.autRig = true;
        else if (s == "--force-rig") a.forceRig = true;
        else if (s == "--strip-skin") a.stripSkin = true;
        else if (s == "--procanim") a.procAnim = true;
        else if (s == "--anim-fps") a.animFps = std::stof(next("--anim-fps"));
        else if (s == "--extract-skel") a.extractSkel = next("--extract-skel");
        else if (s == "--skel-ref") a.skelRef = next("--skel-ref");
        else if (s == "--ingest-character") a.ingestChar = true;
        else if (s == "--ue-clips") a.ueClips = next("--ue-clips");
        else if (!s.empty() && s[0] == '-') {
            std::printf("ASSETC FAIL reason=unknown_option option=%s\n", s.c_str());
            return 2;
        } else a.inputs.push_back(s);
    }

    if (a.inputs.empty()) { usage(); return 2; }

    // 目录展开
    std::vector<std::string> files;
    for (const std::string& in : a.inputs) {
        std::error_code ec;
        if (!fs::is_directory(in, ec)) {
            files.push_back(in);
            continue;
        }
        const bool wantVmesh = a.info || a.check;
        auto take = [&](const fs::directory_entry& e) {
            if (!e.is_regular_file(ec) || ec) return;
            if (wantVmesh ? (isVmesh(e.path()) || isVskel(e.path()))
                          : isFbx(e.path()))
                files.push_back(e.path().string());
        };
        if (a.recursive) {
            for (auto it = fs::recursive_directory_iterator(in, ec);
                 !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
                take(*it);
        } else {
            for (auto it = fs::directory_iterator(in, ec);
                 !ec && it != fs::directory_iterator(); it.increment(ec))
                take(*it);
        }
        if (ec) {
            std::printf("ASSETC FAIL %s reason=scan_error\n", in.c_str());
            return 1;
        }
    }

    // 排序，让批量输出稳定（回归脚本按顺序比对，文件系统顺序不可靠）
    std::sort(files.begin(), files.end());
    a.inputs = files;

    if (a.inputs.empty()) {
        std::printf("ASSETC FAIL reason=no_input\n");
        return 2;
    }

    if (a.info) return doInfoDispatch(a);
    if (a.check) return doCheck(a);

    const bool outIsDir = !a.output.empty() &&
                          (a.inputs.size() > 1 || fs::is_directory(a.output));

    int fails = 0;
    std::size_t totalIn = 0, totalOut = 0;

    for (const std::string& in : a.inputs) {
        // ---- .vmesh 输入：只有"再加工"这一种用法（绑骨 / 剥骨架）----
        // 从 FBX 直接烤 + 绑骨也行（下面那条路），但"先烤再绑"更可控：
        // 烤制会做顶点合并与缓存重排，绑骨前顶点已经是最终拓扑，权重
        // 不会因为合并而丢失（合并是**按全属性**比较的，权重也参与比较，
        // 所以合并后再算是最安全的顺序）。
        // `.vmesh` 输入：只有"再加工"这一种用法（绑骨 / 剥骨架 / 提取骨架）
        // 从 FBX 直接烤 + 绑骨也行（下面那条路），但"先烤再绑"更可控：
        // 烤制会做顶点合并与缓存重排，绑骨前顶点已经是最终拓扑，权重
        // 不会因为合并而丢失（合并是**按全属性**比较的，权重也参与比较，
        // 所以合并后再算是最安全的顺序）。
        const bool skelWork = !a.extractSkel.empty() || !a.skelRef.empty();
        if (isVmesh(in) && (a.autRig || a.stripSkin || a.procAnim ||
                            a.ingestChar || skelWork)) {
            bool ok = false;
            const std::vector<std::uint8_t> bytes = readFile(in, ok);
            if (!ok) {
                std::printf("ASSETC FAIL %s reason=read_error\n", in.c_str());
                ++fails;
                continue;
            }
            assetio::SourceModel m;
            std::string err;
            if (!assetio::readMeshFile(bytes.data(), bytes.size(), m, &err)) {
                std::printf("ASSETC FAIL %s reason=%s\n", in.c_str(),
                            err.c_str());
                ++fails;
                continue;
            }
            std::printf("ASSETC OK %s\n", in.c_str());
            if (a.stripSkin) stripSkin(m);
            if (a.ingestChar && !runIngest(m, a, in)) {
                ++fails;
                continue;
            }
            if (a.autRig && !runAutoRig(m, a)) {
                ++fails;
                continue;
            }
            if (a.procAnim && !runProcAnim(m, a)) {
                ++fails;
                continue;
            }
            // ---- 独立骨架资产 ----
            // 提取用**剥离过/绑过骨之后**的 m：`--autorig --extract-skel`
            // 一次跑完时，`.vskel` 里必须是新长出来的那套骨，不是原来的。
            if (!a.extractSkel.empty()) {
                std::string skErr;
                if (!writeSkeletonAsset(m, a.extractSkel, &skErr)) {
                    std::printf("ASSETC FAIL %s reason=%s\n", in.c_str(),
                                skErr.c_str());
                    ++fails;
                    continue;
                }
            }
            // 引用写进 .vmesh：从这一步起，运行时优先用 .vskel 的骨表。
            if (!a.skelRef.empty()) m.skeletonPath = a.skelRef;

            // 没有任何"会改模型"的活儿（纯粹只想导一份 .vskel）→ **不重写
            // `.vmesh`**。理由是实测出来的：`writeMeshFile` 对同一份数据
            // 再跑一遍**不是逐字节幂等**的 —— 动画抽帧（`reduceClip`）在
            // 已经抽过的关键帧上再按容差过一遍，还会再掉几帧
            // （alicia 实测 3285226 → 3284930 字节，少 296 B）。
            // "只想导骨架，结果角色的动画被重新压了一次"是不能接受的副作用。
            const bool mutatesModel =
                a.stripSkin || a.autRig || a.procAnim || !a.skelRef.empty();
            if (!mutatesModel) {
                std::printf("ASSETC   vmesh untouched（只导骨架，不改模型）\n");
                continue;
            }

            assetio::WriteOptions wo;
            wo.weld = a.weld;
            wo.optimizeCache = a.optimize;
            wo.reduceAnimation = a.reduceAnim;
            wo.rotationTolDeg = a.rotTolDeg;
            // 纯 relink（只加骨架引用）只关**抽帧**这一项。
            //
            // 为什么不把焊接/重排也关掉：那两个是**幂等**的（已经焊过的顶点
            // 再焊一次不会少、已经重排过的索引再排一次不变），而 `reduceClip`
            // 不幂等 —— 它按容差丢帧，再跑一遍会在已经丢过的曲线上又丢几帧
            // （alicia 实测少 296 B）。关掉它，几何仍然走正常路径（文件标志位
            // 里的 `optimized` 也才是真话），动画则原样带过。
            if (!(a.stripSkin || a.autRig || a.procAnim)) wo.reduceAnimation = false;
            assetio::WriteStats st;
            const std::vector<std::uint8_t> out = assetio::writeMeshFile(m, wo, &st);
            fs::path outPath;
            if (a.output.empty())
                outPath = fs::path(in);
            else if (outIsDir)
                outPath = fs::path(a.output) / fs::path(in).filename();
            else
                outPath = a.output;
            if (!writeFile(outPath, out)) {
                std::printf("ASSETC FAIL %s reason=write_error out=%s\n",
                            in.c_str(), outPath.string().c_str());
                ++fails;
                continue;
            }
            std::printf("ASSETC   submeshes=%u joints=%u clips=%u materials=%u\n",
                        st.subMeshes, st.joints, st.clips, st.materials);
            if (!m.skeletonPath.empty())
                std::printf("ASSETC   skelRef=%s\n", m.skeletonPath.c_str());
            std::printf("ASSETC   wrote %s\n", outPath.string().c_str());
            continue;
        }

        if (!isFbx(in)) {
            std::printf("ASSETC SKIP %s reason=not_fbx\n", in.c_str());
            continue;
        }
        const auto t0 = std::chrono::steady_clock::now();

        assetio::ImportOptions io;
        io.scale = a.scale;
        io.assetRoot = a.assetRoot.empty() ? guessAssetRoot(in) : a.assetRoot;
        io.verbose = !a.quiet;
        // 导入期的事件行（目前只有 clip 重名去重 `FBX-CLIPDUP`）。
        // 这一层只收文本、自己打印：`VennAssetIO` 不链 engine 的 Logger，
        // 见 `assetio/FbxImport.h` 里那段说明。
        std::vector<std::string> importNotes;
        assetio::SourceModel model = assetio::importFbx(in, io, &importNotes);
        for (const std::string& line : importNotes) std::printf("%s\n", line.c_str());

        if (!model.ok) {
            std::printf("ASSETC FAIL %s reason=%s\n", in.c_str(),
                        model.error.empty() ? "import_failed" : model.error.c_str());
            ++fails;
            continue;
        }

        if (a.stripSkin) stripSkin(model);

        // 输出路径提前算：ingest 的"默认抽 .vskel"要跟 .vmesh 同名同目录。
        fs::path outPath;
        if (a.output.empty()) {
            outPath = fs::path(in).parent_path() /
                      (fs::path(in).stem().string() + ".vmesh");
        } else if (outIsDir) {
            outPath = fs::path(a.output) /
                      (fs::path(in).stem().string() + ".vmesh");
        } else {
            outPath = a.output;
        }

        // 一键接入：骨架归一（自动分派 autorig / retarget）+ UE 动画包。
        // 在 --autorig 显式指定**之前**做 —— 它内部自己会走 autorig。
        if (a.ingestChar && !runIngest(model, a, in)) {
            ++fails;
            continue;
        }

        if (a.autRig && !runAutoRig(model, a)) {
            ++fails;
            continue;
        }
        if (a.procAnim && !runProcAnim(model, a)) {
            ++fails;
            continue;
        }

        // ingest 默认顺手抽独立骨架 + 写引用（"一键"的最后一环：出来就是
        // alicia 那种 .vmesh + .vskel 结构，放进工程就能被角色装配用）。
        // ⚠ 引用必须**在序列化之前**写进 model —— 否则 .vmesh 里没有它。
        if (a.ingestChar) {
            if (a.extractSkel.empty())
                a.extractSkel = fs::path(outPath).replace_extension(".vskel").string();
            if (a.skelRef.empty()) {
                const std::string root =
                    a.assetRoot.empty() ? guessAssetRoot(in) : a.assetRoot;
                std::error_code ec;
                fs::path rel = fs::relative(
                    fs::path(a.extractSkel), fs::path(root), ec);
                if (ec || rel.empty())
                    rel = fs::path(a.extractSkel);
                a.skelRef = rel.generic_string();
            }
            std::string skErr;
            if (!writeSkeletonAsset(model, a.extractSkel, &skErr)) {
                std::printf("ASSETC FAIL %s reason=%s\n", in.c_str(),
                            skErr.c_str());
                ++fails;
                continue;
            }
            model.skeletonPath = a.skelRef;
        }

        assetio::WriteOptions wo;
        wo.weld = a.weld;
        wo.optimizeCache = a.optimize;
        wo.reduceAnimation = a.reduceAnim;
        wo.rotationTolDeg = a.rotTolDeg;

        assetio::WriteStats st;
        const std::vector<std::uint8_t> bytes =
            assetio::writeMeshFile(model, wo, &st);

        if (!writeFile(outPath, bytes)) {
            std::printf("ASSETC FAIL %s reason=write_error out=%s\n", in.c_str(),
                        outPath.string().c_str());
            ++fails;
            continue;
        }

        const double ms =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();

        totalIn += st.rawGeometryBytes;
        totalOut += bytes.size();

        std::printf("ASSETC OK %s\n", in.c_str());
        std::printf("ASSETC   submeshes=%u joints=%u clips=%u materials=%u\n",
                    st.subMeshes, st.joints, st.clips, st.materials);
        std::printf("ASSETC   vertices %u -> %u  indices %u -> %u  acmr %.3f -> %.3f\n",
                    st.verticesIn, st.verticesOut, st.indicesIn, st.indicesOut,
                    static_cast<double>(st.acmrIn), static_cast<double>(st.acmrOut));
        std::printf("ASSETC   keys %zu -> %zu\n", st.keysIn, st.keysOut);
        if (st.morphTargets > 0) {
            std::printf("ASSETC   morph %u targets / %u channels, %zu deltas (%s)\n",
                        st.morphTargets, st.morphChannels, st.morphDeltas,
                        humanBytes(static_cast<std::uint32_t>(
                            st.morphDeltas * sizeof(assetio::SourceMorphDelta))).c_str());
        }
        std::printf("ASSETC   geometry %s -> file %s (%.2fx) in %.1f ms\n",
                    humanBytes(st.rawGeometryBytes).c_str(),
                    humanBytes(st.bytes).c_str(),
                    st.bytes > 0 ? static_cast<double>(st.rawGeometryBytes) /
                                       static_cast<double>(st.bytes)
                                 : 0.0,
                    ms);
        std::printf("ASSETC   wrote %s\n", outPath.string().c_str());
    }

    if (!a.quiet) {
        std::printf("ASSETC TOTAL files=%zu fail=%d geometry=%s output=%s\n",
                    a.inputs.size(), fails, humanBytes(totalIn).c_str(),
                    humanBytes(totalOut).c_str());
    }
    return fails ? 1 : 0;
}
