// ============================================================
// engine/assets/FoliageMesh.cpp —— 植被 / 岩石的内置程序化网格
//
// 2026-10-28 从 Mesh.cpp 拆出来并**整体重写**（用户报"生成的 grass/tree/
// flower/bush/rock 都太粗糙"）。
//
// 旧版为什么粗糙：每种都只做到"能被认出来"就停了 —— 草 3 张平面卡（2 个
// 三角形）、花 5 张卡、树 2 个八边锥、灌木一颗 8×5 球、石头 9×6 位移球。
// 单株看还行，但植被是**成片**看的：几百个同样的粗糙轮廓叠在一起，粗糙本身
// 会被放大成"一撮绿毛 / 一排圣诞树 / 一地塑料蛋"。
//
// 这一版把每种的"可辨认特征"补上（三角形涨 5~40 倍，但绝对量仍然很小：
// 一棵树 ~830 tri，UE 的树是 5k~20k）：
//
//   草   9 片带弯曲/锥度/4 段细分的叶片，按黄金角螺旋摊开   ~72 tri
//   花   2 株：3 段弯曲细茎 + 6 瓣花冠 + 六边形花心          ~72 tri
//   灌木 4 个位移球 + 8 张朝外的叶卡                        ~512 tri
//   树   锥形弯曲树干 + 3 根树枝 + 6 团位移树冠              ~830 tri
//   石头 14×9 四倍频位移 + 平面着色（三角形汤）              ~252 tri
//
// 三条贯穿全文件的约定：
//   1. **Z-up**（与引擎一致），`size` = 世界高度（米），XY 由形状按比例算；
//   2. 薄片（草叶/花/叶卡）的**法线统一朝上**：逆光时面法线会全黑，
//      朝上法线拿的是天光，观感稳定。材质必须 doubleSided；
//   3. 全部**确定性**（不用 rand）：同一份 `size`/`seed` 每次生成的顶点
//      逐字节相同 —— 截图能回归、测试能断言三角形数。
//
// 第四条（2026-12-11 才加的）：**顶点色 alpha = 风场锚定度**，由
// writeWindAnchor 统一写入；岩石不写（= 钉死）。见该函数头部的说明。
//
// 第五条（2026-12-11，P1）：每个生成函数都接一个 `FoliageLod` 参数，按级
// **重新生成**低模（减叶片数 / 减分段 / 减球细分），供
// `AssetManager::buildBuiltinLods` 挂 LOD 链。默认 `FoliageLod{}` = 满细节，
// 输出与加这个参数之前**逐字节相同**。两条纪律：
//   · **形状参数一律不随 LOD 变**（叶片的位置/高度/朝向、树冠 6 团的中心与
//     半径、岩石的位移函数），只减密度 —— 否则远看会"换了个东西"；
//   · 锚定度的**高度范围钉死在 LOD0**（见 FoliageLod::anchorTopZ）。
// ============================================================

#include "Mesh.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace assets {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

// 薄片统一的"朝天法线"（见文件头第 2 条）
const glm::vec3 kUpCard(0.0f, 0.0f, 1.0f);

// ------------------------------------------------------------ 风场锚定度
// 顶点色 alpha = **锚定度**：1 = 钉死在地上，0 = 完全随风。
// 着色器里位移权重 = (1 - alpha)^1.6（见 venn_foliage_wind.glsl）。
//
// ⚠ 为什么是"锚定度"而不是"摆动量"：`Vertex::color` 默认全 1（rgb 是
//   "不染色"），alpha 也跟着是 1。定义成锚定度 → 默认 1 → 位移恒 0，
//   仓库里所有没处理过的网格**逐像素不变**。反过来定义的话每个网格都会摆。
//
// 语义按"离根多远"给：根部必须严格钉死（草根从地里拔出来是最低级的穿帮），
// 越往上越松。
//
// 【为什么只按高度给，不按部件给】
// 树是树干 / 树枝 / 树冠三种部件拼的，它们在**同一个高度上必须拿到同一个
// 位移**，否则交界面会被撕开（树枝从树干上"脱臼"、树冠从树干顶滑走）。
// 把锚定度做成**纯 z 的函数**，部件之间就不可能不一致 —— 它们根本不参与
// 计算。这比"给每种部件各写一条规则、靠人记住要对齐"可靠得多。
//
// 【shape = 最终位移随高度的曲线】
// 着色器自己会做 `bend = pow(1 - alpha, 1.6)`（见 venn_foliage_wind.glsl）。
// 这里先把那个 1.6 **抵消掉**，让"我想要什么曲线"能直接写成 shape
// （位移 ∝ t^shape，t = 归一化高度）：
//   shape = 1.0  线性  —— 草叶：一根细长悬臂，越高越远；
//   shape = 1.4  花茎  —— 细但有韧性，低处几乎不动，花冠整体跟着茎顶走；
//   shape = 1.2  灌木  —— 半木质化，整丛小幅摇；
//   shape = 2.0  树    —— 树干按悬臂梁弯（低处几乎不动），树冠整体倾。
// 不抵消的话，四种植被的曲线要各自反推一次 1.6 次方，四个人四种理解。
//
// `sway` 是这种植被"最多能松到什么程度"（0 = 完全不动，1 = 顶梢全松）。
// ⚠ 它不是"摆动量"，而是**相对全局风强度的比例**：同一个风强度下，
// 树梢摆 0.60 × strength、灌木顶摆 0.35 × strength —— 灌木比树矮得多，
// 给它和树一样的绝对位移会像插在地上的塑料球。岩石**不调用本函数**
// （石头不该随风摆动，那比不动更假）。
//
// `rootZ` / `topZ`（2026-12-11 加）：锚定度曲线的**高度范围**。
//   · 传 `topZ > rootZ` → 直接用（buildBuiltinLods 从 LOD0 量出来传进来）；
//   · 留成 `topZ <= rootZ` → 从自己的顶点现算（只有 LOD0 该走这条）。
//
// ⚠ 为什么 LOD 各级不能各自现算：抽稀后最高的那片叶子/那团树冠可能正好
//   被丢掉，`topZ` 于是变小 → 同一个高度在 LOD0 与 LOD2 拿到不同的 t →
//   **切换层级时风摆幅度跳一下，影子跟着跳**。范围必须钉死在 LOD0。
// 每种植被的风场曲线参数（sway / shape 的含义见上面 writeWindAnchor 的
// 说明）。抽成常量是为了让**生成函数与自检共用同一份** —— 自检要断言
// "LOD 各级在同一个高度拿到同一个 alpha"，如果参数在生成函数里各写一遍
// 字面量，自检就得抄一遍，抄错的那天正是这条断言失效的那天。
struct WindProfile {
    float sway;
    float shape;
};
constexpr WindProfile kWindGrass{0.30f, 1.0f};
constexpr WindProfile kWindFlower{0.35f, 1.4f};
constexpr WindProfile kWindBush{0.35f, 1.2f};
constexpr WindProfile kWindTree{0.60f, 2.0f};

// 锚定度曲线本身：给定高度返回 alpha。抽出来是为了让自检能**精确**断言
// "LOD0 与 LOD2 在同一个高度拿到同一个 alpha" —— 直接比对顶点的话两级
// 的顶点集合不同（抽稀），根本对不上号；只有闭式才能比。
float windAnchorAt(float z, float sway, float shape, float rootZ,
                   float topZ) {    const float span = std::max(topZ - rootZ, 1e-5f);
    // 着色器 bend = (1 - alpha)^1.6，令它等于 sway * t^shape：
    //   1 - alpha = (sway * t^shape)^(1/1.6)
    const float inv = 1.0f / 1.6f;
    const float amp = std::pow(std::clamp(sway, 0.0f, 1.0f), inv);
    const float ex = std::max(shape, 0.0f) * inv;
    const float t = std::clamp((z - rootZ) / span, 0.0f, 1.0f);
    // 根部（t=0）→ alpha 1（钉死）；顶端（t=1）→ alpha = 1 - sway^(1/1.6)。
    return 1.0f - amp * std::pow(t, ex);
}

void writeWindAnchor(std::vector<Vertex>& verts, std::uint32_t first,
                     float sway, float shape, float rootZ, float topZ) {
    if (verts.size() <= first) return;
    if (!(topZ > rootZ)) {
        rootZ = verts[first].pos.z;
        topZ = rootZ;
        for (std::size_t i = first; i < verts.size(); ++i) {
            rootZ = std::min(rootZ, verts[i].pos.z);
            topZ = std::max(topZ, verts[i].pos.z);
        }
    }
    for (std::size_t i = first; i < verts.size(); ++i) {
        verts[i].color.a =
            windAnchorAt(verts[i].pos.z, sway, shape, rootZ, topZ);
    }
}

// 均匀抽稀：n 项里留下 keep 项，在下标上**等间隔**分布（Bresenham 式）。
// 用于 LOD 减叶片 / 减花瓣 / 减叶卡 —— 留下的是"原集合的均匀子集"，
// 所以丛的轮廓不变、只是变稀；用 `i % stride` 会留下明显的放射状缺口。
constexpr bool keepAt(int i, int n, int keep) {
    return ((i + 1) * keep) / n != (i * keep) / n;
}

// ------------------------------------------------------------ 叶卡 UV（P2）
//
// 叶卡（leaf card）要在片元里按叶形裁掉四角，于是需要一套"卡内坐标"。
// 约定：**uv2 = 卡内 UV + 1**（u 横跨叶宽 0..1，v 从叶柄到叶尖 0..1）。
//
// 为什么加 1 而不是直接写卡内 UV：`Vertex::uv2` 的默认值是 (0,0)，glTF 没带
// TEXCOORD_1 的网格、程序化生成的球/管子、以及**同一个网格里不是卡的部件**
// （灌木的叶簇球、花的茎）全都是 (0,0)。而 (0,0) 又恰恰是一张卡左下角的
// 合法坐标 —— 不加偏移就没法区分"这是一张卡的角"和"这不是卡"。
// 加 1 之后：卡内坐标落在 [1,2]，哨兵 0 永远在卡之外，插值也不会越界
// （一张卡的所有顶点都 ≥1，同一张卡内插值必然 ≥1）。
// 着色器侧见 pbr.frag 的 vennLeafMask()。
constexpr float kCardUvBias = 1.0f;

Vertex cardVertex(const glm::vec3& p, const glm::vec3& n, const glm::vec2& uv,
                  bool card) {
    Vertex v{p, n, uv};
    if (card) v.uv2 = uv + kCardUvBias;
    return v;
}

// ------------------------------------------------------------ 基础拼装

// 四边形（bl-br-tr-tl 逆时针），UV 走 (0,0)(1,0)(1,1)(0,1)。
// 退化四边形（两个角重合）= 三角形，用于花瓣这种"一头尖"的形状 ——
// 退化三角形光栅化时直接被丢掉，不会留下伪影，比多写一套三角形代码干净。
// `card` = 这是一张叶卡（写 uv2，见上面的 kCardUvBias）。
void pushQuad(std::vector<Vertex>& verts, std::vector<uint32_t>& idx,
              const glm::vec3& bl, const glm::vec3& br, const glm::vec3& tr,
              const glm::vec3& tl, const glm::vec3& n, bool card = false) {
    const uint32_t b = static_cast<uint32_t>(verts.size());
    verts.push_back(cardVertex(bl, n, glm::vec2(0.0f, 0.0f), card));
    verts.push_back(cardVertex(br, n, glm::vec2(1.0f, 0.0f), card));
    verts.push_back(cardVertex(tr, n, glm::vec2(1.0f, 1.0f), card));
    verts.push_back(cardVertex(tl, n, glm::vec2(0.0f, 1.0f), card));
    idx.insert(idx.end(), {b + 0, b + 1, b + 2, b + 0, b + 2, b + 3});
}

// 一段**带弯曲和锥度**的叶片/茎：沿 +Z 长 `height`，横向被 `lean` 压弯
// （偏移量按 t² 增长 —— 线性偏移看起来像"斜插的板子"，二次才是被自重压弯）。
//
// 返回顶端中心位置：花冠/花心要接在杆顶上，不能让调用方重算一遍弯曲量
// （两处公式一旦不一致，花冠就会飘在杆旁边）。
glm::vec3 addBlade(std::vector<Vertex>& verts, std::vector<uint32_t>& idx,
                   const glm::vec3& base, const glm::vec3& dir, float height,
                   float width, float lean, int segs, bool card = false) {
    if (segs < 1) segs = 1;
    const glm::vec3 across = glm::normalize(glm::cross(dir, kUpCard));

    const uint32_t start = static_cast<uint32_t>(verts.size());
    glm::vec3 top = base;
    for (int i = 0; i <= segs; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(segs);
        const glm::vec3 center =
            base + dir * (lean * t * t) + kUpCard * (height * t);
        // 宽度：t=1 时收到 8%，留下一个尖 —— 草尖/花茎都是尖的。
        const float w = width * (1.0f - 0.92f * std::pow(t, 1.15f)) * 0.5f;
        verts.push_back(cardVertex(center - across * w, kUpCard,
                                   glm::vec2(0.0f, t), card));
        verts.push_back(cardVertex(center + across * w, kUpCard,
                                   glm::vec2(1.0f, t), card));
        top = center;
    }
    for (int i = 0; i < segs; ++i) {
        const uint32_t a = start + static_cast<uint32_t>(i) * 2;
        idx.insert(idx.end(), {a, a + 1, a + 3, a, a + 3, a + 2});
    }
    return top;
}

// 一个**被噪声揉过**的球团（树冠/灌木的基本单元）。
// 用经纬球而不是二十面体：本文件的其它球都是一样的拓扑，法线是解析的
// （= 归一化位置），不用重算法线，代码短一半。
void addBlob(std::vector<Vertex>& verts, std::vector<uint32_t>& idx,
             const glm::vec3& center, float radius, int seg, int ring,
             float seed) {
    if (seg < 4) seg = 4;
    if (ring < 3) ring = 3;
    const uint32_t base = static_cast<uint32_t>(verts.size());
    const uint32_t stride = static_cast<uint32_t>(seg) + 1;

    for (int y = 0; y <= ring; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(ring);
        const float phi = v * kPi;
        const float sp = std::sin(phi);
        const float cp = std::cos(phi);
        for (int x = 0; x <= seg; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(seg);
            const float th = u * kTwoPi;
            const glm::vec3 n(sp * std::cos(th), sp * std::sin(th), cp);
            // 两段不同频率的起伏：低频给"团块的形状"，高频给"叶簇的碎边"。
            // 只用一段会得到一颗像被捏过的球，而不是一团叶子。
            float d = 1.0f;
            d += 0.16f * std::sin(th * 3.0f + seed) * std::cos(phi * 2.0f + seed * 0.7f);
            d += 0.07f * std::sin(th * 7.0f + seed * 1.7f) * std::sin(phi * 5.0f + seed);
            verts.push_back(Vertex{center + n * (radius * d), n,
                                   glm::vec2(u, v)});
        }
    }
    // 绕序与 makeSphereIndices 一致（ring 0 = 顶）
    for (int y = 0; y < ring; ++y) {
        for (int x = 0; x < seg; ++x) {
            const uint32_t a = base + static_cast<uint32_t>(y) * stride +
                               static_cast<uint32_t>(x);
            const uint32_t b = a + stride;
            idx.insert(idx.end(), {a, a + 1, b, a + 1, b + 1, b});
        }
    }
}

// 一段**任意朝向**的管子（无端盖）。树干、树枝共用。
// 与 Mesh.cpp 里那个 addPrism 的区别：那个只能竖直（轴向 +Z），
// 树枝要斜着长，所以这里用两个端点 + 一个参考轴算正交基。
void addTube(std::vector<Vertex>& verts, std::vector<uint32_t>& idx,
             const glm::vec3& from, const glm::vec3& to, float rFrom,
             float rTo, int sides) {
    if (sides < 3) sides = 3;
    const glm::vec3 axis = to - from;
    const float len = glm::length(axis);
    if (len < 1.0e-5f) return;
    const glm::vec3 dir = axis / len;
    // 参考轴：与 dir 夹角足够大才稳（与上方向平行时退化）
    glm::vec3 ref = std::abs(dir.z) > 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f)
                                           : glm::vec3(0.0f, 0.0f, 1.0f);
    const glm::vec3 t1 = glm::normalize(glm::cross(ref, dir));
    const glm::vec3 t2 = glm::cross(dir, t1);

    const uint32_t start = static_cast<uint32_t>(verts.size());
    for (int s = 0; s <= sides; ++s) {
        const float a = kTwoPi * static_cast<float>(s) /
                        static_cast<float>(sides);
        const glm::vec3 n = t1 * std::cos(a) + t2 * std::sin(a);
        const float u = static_cast<float>(s) / static_cast<float>(sides);
        verts.push_back(Vertex{from + n * rFrom, n, glm::vec2(u, 0.0f)});
        verts.push_back(Vertex{to + n * rTo, n, glm::vec2(u, 1.0f)});
    }
    for (int s = 0; s < sides; ++s) {
        const uint32_t b = start + static_cast<uint32_t>(s) * 2;
        idx.insert(idx.end(), {b + 0, b + 1, b + 3, b + 0, b + 3, b + 2});
    }
}

} // namespace

// ============================================================
// 草：一丛 9 片叶
// ============================================================
// 旧版是 3 张交叉的**平面**卡：任何角度看都是"三块竖直的绿板"，边缘笔直、
// 顶端齐平，近看立刻穿帮。
//
// 这一版：9 片，每片 4 段（看得出弯曲）、带锥度（尖）、高度/弯曲量/朝向
// 全都不一样。摊开位置用**黄金角螺旋**（137.5°/片）而不是均匀扇形 ——
// 均匀扇形会出现明显的放射状空档，螺旋在任何角度上都不重叠、不空。
void buildGrassMesh(float size, std::vector<Vertex>& verts,
                    std::vector<uint32_t>& idx, const FoliageLod& lod) {
    if (!(size > 0.0f)) size = 1.0f;
    constexpr int kBlades = 9;
    // LOD（2026-12-11）：叶片 9→6→4→3 片，每片 4→2→1→1 段
    // → 三角形 72 → 24 → 8 → 6。
    const int level = std::clamp(lod.level, 0, 3);
    static constexpr int kKeep[4] = {9, 6, 4, 3};
    static constexpr int kSegs[4] = {4, 2, 1, 1};
    const int keep = kKeep[level];
    const int segs = kSegs[level];
    // 抽稀后剩下的叶片**加宽**一点补回覆盖面积 —— 否则远处的草丛会"变瘦"，
    // 一片草地在 LOD 边界上会看出密度断档。sqrt 是折中（按 1/keep 补会把
    // 叶片补成板子），再夹到 1.6 防止远看变成一排宽条。
    const float widen = std::min(std::sqrt(static_cast<float>(kBlades) /
                                           static_cast<float>(keep)), 1.6f);
    for (int b = 0; b < kBlades; ++b) {
        // 留下的是"满细节那 9 片"的均匀子集 —— 每片的参数仍然只由 b 决定，
        // 所以 LOD 各级之间形状一致，只是变稀。
        if (!keepAt(b, kBlades, keep)) continue;
        const float t = static_cast<float>(b) / static_cast<float>(kBlades);
        const float a = static_cast<float>(b) * 2.39996323f;   // 黄金角
        const float r = size * 0.17f * std::sqrt(t);
        const glm::vec3 base(std::cos(a) * r, std::sin(a) * r, 0.0f);
        const glm::vec3 dir(std::cos(a), std::sin(a), 0.0f);

        // 高度 0.62~1.00：丛的边缘矮、中间高 —— 顶端齐平像栅栏
        const float h = size * (0.62f + 0.38f * (0.5f + 0.5f * std::sin(a * 1.7f)));
        // 单片宽度 5.5%~7.5%
        const float w = size * (0.055f + 0.020f * std::cos(a * 2.3f));
        // 外圈更弯（外侧的草被中间挤出来，本来就往外倒）
        const float lean = size * (0.10f + 0.24f * t);
        addBlade(verts, idx, base, dir, h, w * widen, lean, segs);
    }
    // 风：草根钉死、草尖按线性放开。sway 取 0.30 而不是 1.0 —— 全局风强度
    // 是按**树梢**定的（米），草比树矮两个数量级，给它同样的绝对位移会被
    // 甩飞；0.30 × 0.14 m ≈ 4 cm，对一丛 40 cm 的草是"看得见但不假"。
    writeWindAnchor(verts, 0, kWindGrass.sway, kWindGrass.shape,
                    lod.anchorRootZ, lod.anchorTopZ);
}

// ============================================================
// 花：两株 茎 + 花冠 + 花心
// ============================================================
// 旧版只有一根杆挑一个三片的花冠，撒在草里几乎看不见"这是花"。
// 现在两株、茎有弯曲、花冠 6 瓣朝外张开、中间一个六边形花心（深色材质
// 下能看出"花心 vs 花瓣"的层次）。
void buildFlowerMesh(float size, std::vector<Vertex>& verts,
                     std::vector<uint32_t>& idx, const FoliageLod& lod) {
    if (!(size > 0.0f)) size = 1.0f;
    // LOD（2026-12-11）：茎 3→1 段、花瓣 6→6→3→2、瓣尖小片与花心逐级去掉
    // → 三角形 72 → 40 → 16 → 12。
    // 两株**始终保留**：一高一矮是"这是花不是复制粘贴"的关键，砍掉一株
    // 远看会变成另一种东西。
    const int level = std::clamp(lod.level, 0, 3);
    static constexpr int kStemSegs[4] = {3, 1, 1, 1};
    static constexpr int kPetals[4] = {6, 6, 3, 2};
    static constexpr bool kTip[4] = {true, false, false, false};
    static constexpr bool kHeart[4] = {true, true, false, false};
    const int stemSegs = kStemSegs[level];
    const int petals = kPetals[level];

    for (int f = 0; f < 2; ++f) {
        const float a0 = static_cast<float>(f) * 2.1f + 0.6f;
        const glm::vec3 base(std::cos(a0) * size * 0.10f,
                             std::sin(a0) * size * 0.10f, 0.0f);
        const glm::vec3 dir(std::cos(a0), std::sin(a0), 0.0f);
        // 两株一高一矮，不然像复制粘贴
        const float stemH = size * (f ? 0.98f : 0.74f) * 0.80f;
        const glm::vec3 head =
            addBlade(verts, idx, base, dir, stemH, size * 0.042f,
                     size * 0.055f, stemSegs);

        // ---- 花冠：6 瓣，从花心向外张开、外缘抬高一点（像真的花瓣）----
        constexpr int kPetalsFull = 6;
        const float petalLen = size * 0.145f;
        const float petalW = size * 0.075f;
        for (int p = 0; p < kPetalsFull; ++p) {
            if (!keepAt(p, kPetalsFull, petals)) continue;
            const float ang = kTwoPi * static_cast<float>(p) /
                                  static_cast<float>(kPetalsFull) +
                              a0 + static_cast<float>(f) * 0.5f;
            const glm::vec3 outDir(std::cos(ang), std::sin(ang), 0.0f);
            const glm::vec3 side = glm::cross(outDir, kUpCard) * (petalW * 0.5f);
            const glm::vec3 inner = head;
            const glm::vec3 outer = head + outDir * petalLen +
                                    kUpCard * (size * 0.035f);
            // 菱形花瓣：内尖 → 左右中段 → 外尖。内尖退化成一个点。
            // 花瓣是**叶卡**（card = true）：写 uv2，材质开了 leafMask 之后
            // 四角按瓣形裁掉；没开就是原来那块菱形（逐像素不变）。
            pushQuad(verts, idx, inner, inner + side, outer, outer - side,
                     kUpCard, /*card=*/true);
            // 上面那个四边形只有 3 个有效角（inner 重合），形状是三角形；
            // 想要更"花瓣"，再加一片朝外翘的小尖。
            // LOD ≥ 1 去掉：远看它只是让花瓣外缘多两个像素。
            if (kTip[level]) {
                pushQuad(verts, idx, outer - side * 0.6f, outer + side * 0.6f,
                         outer + outDir * (petalLen * 0.35f) + kUpCard * (size * 0.02f),
                         outer + outDir * (petalLen * 0.35f) + kUpCard * (size * 0.02f),
                         kUpCard, /*card=*/true);
            }
        }

        // ---- 花心：六边形（6 个三角形的扇），略高于花瓣根 ----
        // LOD ≥ 2 去掉：远看花心只是花瓣中间的一个暗点，省 12 个三角形。
        if (kHeart[level]) {
            const glm::vec3 c = head + kUpCard * (size * 0.012f);
            const float cr = size * 0.045f;
            const uint32_t centerIdx = static_cast<uint32_t>(verts.size());
            verts.push_back(Vertex{c, kUpCard, glm::vec2(0.5f, 0.5f)});
            for (int s = 0; s <= 6; ++s) {
                const float ang = kTwoPi * static_cast<float>(s) / 6.0f;
                verts.push_back(Vertex{c + glm::vec3(std::cos(ang), std::sin(ang), 0.0f) * cr,
                                       kUpCard,
                                       glm::vec2(0.5f + 0.5f * std::cos(ang),
                                                 0.5f + 0.5f * std::sin(ang))});
            }
            for (uint32_t s = 0; s < 6; ++s) {
                idx.insert(idx.end(), {centerIdx, centerIdx + 1 + s,
                                       centerIdx + 2 + s});
            }
        }
    }
    // 风：茎细但有韧性 —— 低处几乎不动，花冠整体跟着茎顶走。
    // 花冠/花心都长在 `head` 附近（±几厘米），与茎顶同高 → 位移几乎相同，
    // 不会出现"花冠飘在茎旁边"。这是"锚定度只按 z 给"这条约定的直接收益。
    writeWindAnchor(verts, 0, kWindFlower.sway, kWindFlower.shape,
                    lod.anchorRootZ, lod.anchorTopZ);
}

// ============================================================
// 灌木：4 团 + 8 张叶卡
// ============================================================
// 旧的是一颗 8×5 的光滑球（还压扁了）：远看就是一个绿球。
// 现在 4 团大小不一的叶簇堆成一个不规则的冠，外加 8 张朝外的叶卡补
// 轮廓 —— 侧影不再是圆的，这是"灌木"和"球"的唯一区别。
void buildBushMesh(float size, std::vector<Vertex>& verts,
                   std::vector<uint32_t>& idx, const FoliageLod& lod) {
    if (!(size > 0.0f)) size = 1.0f;
    // LOD（2026-12-11）：叶簇球 10×6 → 6×4 → 4×3，叶卡 8 → 4 → 0 张
    // → 三角形 512 → 200 → 96（第 4 级与第 3 级相同，链在那里截断）。
    // 4 团叶簇**始终保留**：它们决定灌木的侧影，砍掉一团远看就换了个形状。
    const int level = std::clamp(lod.level, 0, 3);
    static constexpr int kBlobSeg[4] = {10, 6, 4, 4};
    static constexpr int kBlobRing[4] = {6, 4, 3, 3};
    static constexpr int kCards[4] = {8, 4, 0, 0};
    static constexpr int kCardSegs[4] = {2, 1, 1, 1};

    struct Blob { float a; float r; float z; float rad; };
    // 一低三高：底部那团把"灌木坐在地上"这件事交代清楚
    const Blob blobs[4] = {
        {0.0f, 0.00f, 0.34f, 0.34f},
        {2.40f, 0.22f, 0.46f, 0.26f},
        {4.80f, 0.20f, 0.40f, 0.24f},
        {1.20f, 0.16f, 0.56f, 0.22f},
    };
    for (int b = 0; b < 4; ++b) {
        const Blob& B = blobs[b];
        const glm::vec3 c(std::cos(B.a) * size * B.r,
                          std::sin(B.a) * size * B.r, size * B.z);
        addBlob(verts, idx, c, size * B.rad, kBlobSeg[level], kBlobRing[level],
                static_cast<float>(b) * 1.7f);
    }

    // 叶卡：朝 8 个方向探出来，给侧影加"碎边"
    constexpr int kCardsFull = 8;
    for (int i = 0; i < kCardsFull; ++i) {
        if (!keepAt(i, kCardsFull, kCards[level])) continue;
        const float a = kTwoPi * static_cast<float>(i) / 8.0f + 0.35f;
        const glm::vec3 dir(std::cos(a), std::sin(a), 0.0f);
        const glm::vec3 base = dir * (size * 0.24f) + kUpCard * (size * 0.30f);
        // card = true：这是叶卡，uv2 写卡内坐标（材质 leafMask 打开后按叶形
        // 裁切）。上面那 4 个叶簇球**不是**卡（uv2 恒 0）—— 它们必须保持
        // 实心，否则一颗灌木会被剪成筛子。
        addBlade(verts, idx, base, dir, size * 0.30f, size * 0.16f,
                 size * 0.16f, kCardSegs[level], /*card=*/true);
    }
    // 风：半木质化，整丛小幅摇（sway 0.35 —— 灌木矮，绝对位移必须比树小）。
    // 底部那团叶簇的下缘贴着 z=0，被钉死；叶卡从 z=0.30 起、到 0.60 止，
    // 落在同一条曲线里，不会与叶簇脱节。
    writeWindAnchor(verts, 0, kWindBush.sway, kWindBush.shape,
                    lod.anchorRootZ, lod.anchorTopZ);
}

// ============================================================
// 树：锥形弯曲树干 + 3 根树枝 + 6 团树冠
// ============================================================
// 旧版是"6 边柱 + 两个 8 边锥"—— 就是圣诞树，而且树干直得像管子。
// 现在：树干分 5 环、带锥度和一点点 S 弯；3 根树枝从不同高度斜伸出去；
// 树冠 6 团大小不一的叶簇堆成椭球，每团都带噪声位移。
void buildTreeMesh(float size, std::vector<Vertex>& verts,
                   std::vector<uint32_t>& idx, const FoliageLod& lod) {
    if (!(size > 0.0f)) size = 1.0f;
    // LOD（2026-12-11）：树干 5环×8边 → 5×5 → 3×4 → 2×3，树枝 3 → 3 → 0，
    // 树冠球 10×6 → 6×4 → 4×3 → 三角形 830 → 356 → 168。
    // 第 4 级只剩 156（省 7%），`buildBuiltinLods` 的"每级至少省 15%"会
    // 在那里截断 —— 树最终是 3 级，这已经够：阈值 0.10 之外的树在屏幕上
    // 不到视口高度的 1/10，6 团 4×3 的球和 6 团 6×4 的球分不出来。
    //
    // ⚠ 树冠 6 团**始终保留**：整棵树的外形就是这 6 团堆出来的，砍团等于
    //   换一棵树（远看会突然"缺一块"）。减面只减每团的细分。
    const int level = std::clamp(lod.level, 0, 3);
    static constexpr int kRings[4] = {5, 5, 3, 2};
    static constexpr int kSides[4] = {8, 5, 4, 3};
    static constexpr int kBranches[4] = {3, 3, 0, 0};
    static constexpr int kBranchSides[4] = {5, 3, 3, 3};
    static constexpr int kCanopySeg[4] = {10, 6, 4, 4};
    static constexpr int kCanopyRing[4] = {6, 4, 3, 3};

    // ---- 树干：5 环、8 边、半径 0.075 → 0.036，带 S 弯 ----
    const int rings = kRings[level];
    const int sides = kSides[level];
    const float hTrunk = size * 0.62f;
    glm::vec3 prev(0.0f, 0.0f, 0.0f);
    float prevR = size * 0.075f;
    for (int i = 1; i <= rings; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(rings);
        // S 弯：t=0 与 t=1 时偏移为 0，中间最大 —— 直管感就消失在这一行
        const float bend = size * 0.035f * std::sin(t * kPi);
        const glm::vec3 cur(bend, 0.0f, hTrunk * t);
        const float r = size * (0.075f - 0.039f * t);
        addTube(verts, idx, prev, cur, prevR, r, sides);
        prev = cur;
        prevR = r;
    }

    // ---- 树枝：3 根，从 0.42 / 0.52 / 0.60 高处斜伸 ----
    // LOD ≥ 2 整根去掉：树枝大半被树冠挡住，远看只是几根看不清的细线。
    // ⚠ 树枝起点用的是**解析**的 S 弯（不是插值出来的树干表面），所以
    //   只有 kRings 保持 5 的那两级才画树枝 —— 环数变少后插值出的树干
    //   表面与解析曲线偏离变大，树枝根会悬空。
    for (int b = 0; b < kBranches[level]; ++b) {
        const float t = 0.42f + 0.09f * static_cast<float>(b);
        const float ang = static_cast<float>(b) * 2.1f + 0.8f;
        const float bend = size * 0.035f * std::sin(t * kPi);
        const glm::vec3 from(bend, 0.0f, hTrunk * t);
        const glm::vec3 dir(std::cos(ang), std::sin(ang), 0.0f);
        const glm::vec3 to = from + dir * (size * 0.20f) +
                             kUpCard * (size * 0.16f);
        addTube(verts, idx, from, to, size * 0.028f, size * 0.014f,
                kBranchSides[level]);
    }

    // ---- 树冠：6 团，堆成一个略扁的椭球 ----
    // 半径不能超过树干高度太多，否则"树干 + 球"的缝合处会露馅。
    struct Blob { float a; float r; float z; float rad; };
    const Blob canopy[6] = {
        {0.00f, 0.00f, 0.72f, 0.36f},
        {1.05f, 0.26f, 0.80f, 0.30f},
        {2.10f, 0.28f, 0.68f, 0.27f},
        {3.14f, 0.24f, 0.78f, 0.29f},
        {4.19f, 0.27f, 0.66f, 0.26f},
        {5.24f, 0.22f, 0.84f, 0.25f},
    };
    for (int c = 0; c < 6; ++c) {
        const Blob& B = canopy[c];
        const glm::vec3 center(std::cos(B.a) * size * B.r,
                               std::sin(B.a) * size * B.r, size * B.z);
        addBlob(verts, idx, center, size * B.rad, kCanopySeg[level],
                kCanopyRing[level], static_cast<float>(c) * 1.3f + 0.4f);
    }
    // 风：shape = 2.0 —— 树干按悬臂梁弯（低处几乎不动），树冠整体倾。
    // 树干顶在 z=0.62·size、树冠从 z≈0.40·size 铺到 1.09·size，两者在重叠的
    // 高度上取的是**同一条曲线**，所以树冠不会从树干上滑走（见函数头的
    // "为什么只按高度给"）。
    // 树冠本身仍然会随高度剪切（底 0.08·strength → 顶 0.60·strength），这
    // 正是想要的：整团叶子被风压出一个倾角，而不是一颗刚性球在平移。
    writeWindAnchor(verts, 0, kWindTree.sway, kWindTree.shape,
                    lod.anchorRootZ, lod.anchorTopZ);
}

// ============================================================
// 石头：四倍频位移 + 平面着色
// ============================================================
// 逐面法线意味着**不能共用顶点**，所以这里是三角形汤（索引 = 0..n-1）。
// 14×9 的经纬网格（252 环节点）在 Debug 下也不贵；撒几百块石头没压力。
//
// ⚠ 岩石**故意不调用 writeWindAnchor**：`Vertex::color` 默认全 1（alpha = 1
//   = 钉死），所以石头在风里纹丝不动。石头随风摆动比不动更假 ——
//   而"不写就是不动"正是把 alpha 定义成**锚定度**（而不是摆动量）的理由：
//   没有处理过的网格逐像素不变，不需要一张"哪些网格不该动"的黑名单。
void buildRockMesh(float size, int seed, std::vector<Vertex>& verts,
                   std::vector<uint32_t>& idx, const FoliageLod& lod) {
    if (!(size > 0.0f)) size = 1.0f;
    const float radius = size * 0.5f;
    const float s = static_cast<float>(seed) * 0.37f;

    // LOD（2026-12-11）：经纬网格 14×9 → 8×6 → 5×4 → 4×3
    // → 三角形 252 → 96 → 40 → 24。
    // 位移函数（下面 pointAt 的四倍频）**一个参数都不改**，只是采样变稀：
    // 同一个连续形状换一组采样点，所以石头的外形在各级之间是一致的，
    // 不会"换个形状"。
    const int level = std::clamp(lod.level, 0, 3);
    static constexpr int kSegLod[4] = {14, 8, 5, 4};
    static constexpr int kRingLod[4] = {9, 6, 4, 3};
    const int kSeg = kSegLod[level];
    const int kRing = kRingLod[level];

    // 四倍频：低频决定"这块石头是扁的还是方的"，高频是表面的碎石纹。
    // 只用两三个倍频会得到一颗"光滑的土豆"。
    auto pointAt = [&](int seg, int ring) -> glm::vec3 {
        const float theta = kTwoPi * static_cast<float>(seg) /
                            static_cast<float>(kSeg);
        const float phi = kPi * static_cast<float>(ring) /
                          static_cast<float>(kRing);
        const float sp = std::sin(phi);
        glm::vec3 n(sp * std::cos(theta), sp * std::sin(theta), std::cos(phi));
        float d = 1.0f;
        d += 0.22f * std::sin(theta * 2.0f + s) * std::cos(phi * 2.0f + s * 0.7f);
        d += 0.13f * std::sin(theta * 5.0f + 1.3f + s * 1.7f) * std::sin(phi * 4.0f + s);
        d += 0.07f * std::sin(theta * 11.0f + phi * 7.0f + s * 2.3f);
        d += 0.035f * std::sin(theta * 23.0f + phi * 17.0f + s * 3.1f);
        glm::vec3 p = n * radius * d;
        p.z *= 0.74f;   // 竖向压扁：真石头很少是个立方
        return p;
    };

    auto addTri = [&](const glm::vec3& a, const glm::vec3& b,
                      const glm::vec3& c) {
        glm::vec3 n = glm::cross(b - a, c - a);
        if (glm::length(n) < 1.0e-9f) return;
        n = glm::normalize(n);
        const uint32_t base = static_cast<uint32_t>(verts.size());
        verts.push_back(Vertex{a, n, glm::vec2(0.0f, 0.0f)});
        verts.push_back(Vertex{b, n, glm::vec2(1.0f, 0.0f)});
        verts.push_back(Vertex{c, n, glm::vec2(1.0f, 1.0f)});
        idx.insert(idx.end(), {base, base + 1, base + 2});
    };

    for (int ring = 0; ring < kRing; ++ring) {
        for (int seg = 0; seg < kSeg; ++seg) {
            const glm::vec3 p00 = pointAt(seg, ring);
            const glm::vec3 p10 = pointAt(seg + 1, ring);
            const glm::vec3 p01 = pointAt(seg, ring + 1);
            const glm::vec3 p11 = pointAt(seg + 1, ring + 1);
            addTri(p00, p10, p11);
            addTri(p00, p11, p01);
        }
    }
}

// ============================================================
// 植被 LOD 自检（2026-12-11，P1）
// ============================================================
// 纯 CPU，不碰 GPU —— 挂进 `--selftest=hairfur`（与草实例数据层同一条
// 工作流的上下游，见 editor/main.cpp 里不新增套件的那条说明）。
//
// 验的是**三条一旦坏掉就静默失效**的性质：
//   ① 逐级真的省面，且每级至少省 15%（与 buildBuiltinLods 的截断口径同
//      一条 —— 省不到 15% 的那一级会被丢掉，等于没接 LOD）；
//   ② **锚定度跨级一致**：同一个高度在 LOD0 与 LODn 必须拿到同一个 alpha。
//      坏了的症状是"镜头一拉远，树的风摆幅度跳一下、影子跟着跳"，不报错；
//   ③ 岩石在**任何**层级都钉死（alpha 恒 1）—— 石头随风摆比不动更假。
//
// ⚠ ② 只能在闭式上比：LODn 的顶点是 LOD0 的子集，两级的顶点根本对不上号。
int runFoliageLodSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](bool ok, const char* what) {
        if (ok) { ++pass; }
        else { ++fail; std::printf("FOLIAGE-LOD-FAIL %s\n", what); }
    };

    struct Kind {
        const char* name;
        WindProfile wind;      // 岩石不用（hasWind=false）
        bool hasWind;
        void (*build)(float, std::vector<Vertex>&, std::vector<uint32_t>&,
                      const FoliageLod&);
    };
    // 岩石的生成函数多一个 seed 参数，包一层统一签名。
    const Kind kinds[] = {
        {"grass",  kWindGrass,  true,  buildGrassMesh},
        {"flower", kWindFlower, true,  buildFlowerMesh},
        {"bush",   kWindBush,   true,  buildBushMesh},
        {"tree",   kWindTree,   true,  buildTreeMesh},
        {"rock",   {0.0f, 1.0f}, false, [](float size, std::vector<Vertex>& v,
                                           std::vector<uint32_t>& i,
                                           const FoliageLod& lod) {
             buildRockMesh(size, 7, v, i, lod);
         }},
    };

    for (const Kind& k : kinds) {
        // ---- LOD0：同时量出锚定度的高度范围（buildBuiltinLods 就是这么做的）
        std::vector<Vertex> v0;
        std::vector<uint32_t> i0;
        k.build(2.0f, v0, i0, FoliageLod{});
        check(!v0.empty() && !i0.empty(), "LOD0 non-empty");

        FoliageLod pinned;
        pinned.anchorRootZ = v0[0].pos.z;
        pinned.anchorTopZ = v0[0].pos.z;
        for (const Vertex& v : v0) {
            pinned.anchorRootZ = std::min(pinned.anchorRootZ, v.pos.z);
            pinned.anchorTopZ = std::max(pinned.anchorTopZ, v.pos.z);
        }
        check(pinned.anchorTopZ > pinned.anchorRootZ, "anchor range valid");

        // ---- ① 逐级省面（与 buildBuiltinLods 同一条"至少省 15%"截断口径）
        std::uint32_t lastGood = static_cast<std::uint32_t>(i0.size() / 3);
        int levels = 0;
        std::string ladder = std::to_string(lastGood);
        for (int lv = 1; lv <= 3; ++lv) {
            FoliageLod lod = pinned;
            lod.level = lv;
            std::vector<Vertex> v;
            std::vector<uint32_t> i;
            k.build(2.0f, v, i, lod);
            const std::uint32_t tris = static_cast<std::uint32_t>(i.size() / 3);
            // 省不到 15% 的那一级会被 buildBuiltinLods 丢掉 —— 等于没接
            // LOD。这里**不记 FAIL**：树 / 灌木的第 4 级省不到是设计内的
            // 截断（球细分已经到地板），链就停在前一级。
            if (tris == 0 || tris * 100 > lastGood * 85) {
                std::printf("FOLIAGE-LOD-NOTE %s LOD%d truncates (%u -> %u)\n",
                            k.name, lv, lastGood, tris);
                break;
            }
            ++levels;
            lastGood = tris;
            ladder += "/" + std::to_string(tris);
        }
        std::printf("FOLIAGE-LOD-LADDER %s tris=%s levels=%d\n",
                    k.name, ladder.c_str(), levels);
        char whatLv[64];
        std::snprintf(whatLv, sizeof(whatLv), "%s has >=1 extra LOD level",
                      k.name);
        check(levels >= 1, whatLv);

        // ---- ② 锚定度跨级一致 / ③ 岩石钉死
        for (int lv = 0; lv <= 3; ++lv) {
            FoliageLod lod = pinned;
            lod.level = lv;
            std::vector<Vertex> v;
            std::vector<uint32_t> i;
            k.build(2.0f, v, i, lod);
            bool ok = true;
            for (const Vertex& vert : v) {
                const float want = k.hasWind
                    ? windAnchorAt(vert.pos.z, k.wind.sway, k.wind.shape,
                                   pinned.anchorRootZ, pinned.anchorTopZ)
                    : 1.0f;
                if (std::abs(vert.color.a - want) > 1e-5f) { ok = false; break; }
            }
            char whatA[96];
            std::snprintf(whatA, sizeof(whatA),
                          "%s LOD%d anchor matches LOD0 curve", k.name, lv);
            check(ok, whatA);
        }

        // ---- 根部钉死（草根从地里拔出来是最低级的穿帮）
        // ⚠ 断言的是"底部位移可忽略"，**不是**"每级的最低顶点 alpha 严格
        // 等于 1"：两级的底部形状本来就对不上 ——
        //   · 树：树干底环**垂直于首段轴线**，首段倾角随环数变；
        //   · 灌木：`addBlob` 的底极处噪声位移 `d` 随 `th` 变，seg 从 10 减
        //     到 4 后采样点不同，最低点 z 差 0.08·size 量级。
        // 2 m 的灌木上那是 13 cm 的**圆底**高低差（底极本来就埋在地下），
        // 对应位移权重 (1-alpha)^1.6 ≈ 1.2%，即风强度的 1.2%（约 1.7 mm）。
        // 判据改为：LOD0 严格钉死 + 各级底部 alpha ≥ 0.90（位移权重 < 2%）。
        // 0.90 仍能抓住真回归 —— 某级把底部叶簇整个丢掉的话底部落在
        // t≈0.4，alpha 会掉到 0.74 左右。
        if (k.hasWind) {
            float baseAlpha0 = 1.0f;
            {
                float lowest = v0[0].pos.z;
                baseAlpha0 = v0[0].color.a;
                for (const Vertex& vert : v0) {
                    if (vert.pos.z < lowest) {
                        lowest = vert.pos.z; baseAlpha0 = vert.color.a;
                    }
                }
            }
            char whatR[64];
            std::snprintf(whatR, sizeof(whatR), "%s LOD0 root pinned (alpha=1)",
                          k.name);
            check(std::abs(baseAlpha0 - 1.0f) < 1e-5f, whatR);

            bool baseOk = true;
            float worst = 1.0f;
            for (int lv = 1; lv <= 3; ++lv) {
                FoliageLod lod = pinned;
                lod.level = lv;
                std::vector<Vertex> v;
                std::vector<uint32_t> i;
                k.build(2.0f, v, i, lod);
                float lowest = v[0].pos.z;
                float lowAlpha = v[0].color.a;
                for (const Vertex& vert : v) {
                    if (vert.pos.z < lowest) {
                        lowest = vert.pos.z; lowAlpha = vert.color.a;
                    }
                }
                worst = std::min(worst, lowAlpha);
                if (lowAlpha < 0.90f) baseOk = false;
            }
            char whatB[96];
            std::snprintf(whatB, sizeof(whatB),
                          "%s every LOD base pinned (worst alpha=%.4f >=0.90)",
                          k.name, worst);
            check(baseOk, whatB);
        }

        // ---- 确定性：同一组参数两次生成逐字节相同（截图能回归的前提）
        {
            FoliageLod lod = pinned;
            lod.level = 1;
            std::vector<Vertex> a, b;
            std::vector<uint32_t> ia, ib;
            k.build(2.0f, a, ia, lod);
            k.build(2.0f, b, ib, lod);
            bool same = a.size() == b.size() && ia == ib;
            for (std::size_t n = 0; same && n < a.size(); ++n) {
                if (a[n].pos.x != b[n].pos.x || a[n].pos.y != b[n].pos.y ||
                    a[n].pos.z != b[n].pos.z || a[n].color.a != b[n].color.a) {
                    same = false;
                }
            }
            char whatD[64];
            std::snprintf(whatD, sizeof(whatD), "%s LOD1 deterministic", k.name);
            check(same, whatD);
        }
    }

    std::printf("FOLIAGE-LOD-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace assets
