#include "character/WingVariants.h"

#include "core/Logger.h"
#include "ecs/Components.h"
#include "scene/Scene.h"

#include <cstdio>
#include <string>
#include <vector>

namespace character {

namespace {
// 装配内容约定（tools/gen_skyset_character.py）：两个翼 mesh 各 4 膜 + 4 脉
// = 8 片。锚点日志的分母 —— 装配变了这里会对不上，正好逼人看一眼。
constexpr int kLockedPrims = 8;
constexpr int kGlidePrims = 8;
} // namespace

bool updateWingVariants(scene::Scene& sc, ecs::Entity player, bool flying) {
    ecs::World& w = sc.world();
    // 归属检查的基准：目标玩家的 PlayerComponent 指针。翼实体沿父链向上
    // 找到的 PlayerComponent 与它**同指针** = 同一个玩家（组件存储的地址
    // 即身份；一帧之内 ECS 不会重排，指针比较成立）。这样同一个 GLB 被
    // 拖进场景当道具时（没有 PlayerComponent 祖先 / 归别的玩家），
    // 它的翼不会被这里误切。
    const ecs::PlayerComponent* targetPc = w.get<ecs::PlayerComponent>(player);
    if (!targetPc) return false;
    // 第一人称藏身体（owner-no-see）时**让位**：视角装具刚把玩家网格
    // （含两组翼）整批藏掉，这里若照常切换会把当前态的翼重新点亮 ——
    // 玩家看到的就是浮在镜头前的收拢翼。藏身体期间翼跟着藏；切回第三
    // 人称后视角装具整批点亮，下一帧这里恢复正确的翼态。
    if (targetPc->mode == ecs::PlayerMode::FirstPerson &&
        targetPc->hideBodyFirstPerson)
        return false;

    bool changed = false;
    w.each<ecs::MeshComponent>([&](ecs::Entity e, ecs::MeshComponent&) {
        const auto* nm = w.get<ecs::NameComponent>(e);
        if (!nm) return;
        const bool isLocked =
            nm->name.find("/wing_locked") != std::string::npos;
        const bool isGlide =
            nm->name.find("/wing_glide") != std::string::npos;
        if (!isLocked && !isGlide) return;
        if (sc.findInAncestors<ecs::PlayerComponent>(e) != targetPc) return;

        // createObject 恒建 Visibility（Scene.h:33），这里只是防御分支；
        // 没有它就不动这个实体（宁可翼保持装配默认，也不凭空建组件）。
        auto* vis = w.get<ecs::VisibilityComponent>(e);
        if (!vis) return;
        const bool wantVisible =
            (isLocked && !flying) || (isGlide && flying);
        if (vis->visible != wantVisible || vis->castShadow != wantVisible) {
            vis->visible = wantVisible;
            vis->castShadow = wantVisible;   // 藏起来的翼不留影子
            changed = true;
        }
    });

    if (changed) {
        // 锚点带**可见性计数**（locked/glide 各几片可见）：探针要的是
        // "当前到底哪组亮着"，只有 flying 位看不出回退者是谁。
        int lockedVis = 0, glideVis = 0;
        w.each<ecs::MeshComponent>([&](ecs::Entity e, ecs::MeshComponent&) {
            const auto* nm = w.get<ecs::NameComponent>(e);
            if (!nm) return;
            const bool isLocked =
                nm->name.find("/wing_locked") != std::string::npos;
            const bool isGlide =
                nm->name.find("/wing_glide") != std::string::npos;
            if (!isLocked && !isGlide) return;
            if (sc.findInAncestors<ecs::PlayerComponent>(e) != targetPc)
                return;
            const auto* vis = w.get<ecs::VisibilityComponent>(e);
            if (!vis || !vis->visible) return;
            if (isLocked) ++lockedVis;
            else ++glideVis;
        });
        VK_LOG_INFO("CHAR-WINGS player=%u flying=%d locked=%d/%d glide=%d/%d"
                    "（wing_locked/wing_glide 可见性切换，见"
                    " character/WingVariants.cpp）",
                    static_cast<unsigned>(player.id), flying ? 1 : 0,
                    lockedVis, kLockedPrims, glideVis, kGlidePrims);
    }
    return changed;
}

// ------------------------------------------------------------ 自检
// 纯 ECS，无窗口、无资产：翼实体手工建（名字符合装配命名约定即可，
// MeshComponent.mesh 为空 —— 本模块只按名分组、翻 VisibilityComponent，
// 从不解引用网格指针）。覆盖：默认态 / 幂等 / 两态切换 / 归属隔离
// （第二个玩家、无主道具）/ 无翼玩家零影响 / castShadow 跟随。

namespace {

int g_pass = 0;
int g_fail = 0;

void icheck(const char* what, bool ok, const std::string& detail = "") {
    if (ok) {
        ++g_pass;
        std::printf("CHARW-TEST pass %s%s%s\n", what,
                    detail.empty() ? "" : " — ", detail.c_str());
    } else {
        ++g_fail;
        std::printf("CHARW-TEST FAIL %s%s%s\n", what,
                    detail.empty() ? "" : " — ", detail.c_str());
    }
}

// 造一个符合装配命名的翼子网格实体（挂 parent 下）。
ecs::Entity makeWing(scene::Scene& sc, ecs::World& w, ecs::Entity parent,
                     const char* meshName, int idx) {
    ecs::Entity e = sc.createObject(std::string("models/characters/") +
                                    meshName + "_" + std::to_string(idx) +
                                    "_inst");
    w.add<ecs::MeshComponent>(e, ecs::MeshComponent{});
    sc.setParent(e, parent);
    return e;
}

bool visibleOf(ecs::World& w, ecs::Entity e) {
    const auto* vis = w.get<ecs::VisibilityComponent>(e);
    return vis && vis->visible;
}

} // namespace

int runWingVariantsSelfTest() {
    g_pass = 0;
    g_fail = 0;
    std::printf("CHARW-TEST begin (no window)\n");

    scene::Scene sc;
    ecs::World& w = sc.world();

    // ---- 场景：玩家1（8 locked + 8 glide + 1 身体）、玩家2（1 locked）、
    //      道具（1 glide，无 PlayerComponent）、无翼玩家3 ----
    // ⚠ PlayerComponent 的 mode **默认 FirstPerson** 且
    //   hideBodyFirstPerson 默认 true —— 生产路径由 GameStart/生成器
    //   覆盖成第三人称；这里必须显式设第三人称，否则 owner-no-see 让位
    //   会把所有用例都短路成 false。
    auto makePlayer = [&](const char* name) {
        ecs::Entity p = sc.createObject(name);
        ecs::PlayerComponent pc;
        pc.mode = ecs::PlayerMode::ThirdPerson;
        w.add<ecs::PlayerComponent>(p, pc);
        return p;
    };
    ecs::Entity p1 = makePlayer("player1");
    std::vector<ecs::Entity> p1Locked, p1Glide;
    for (int i = 0; i < 8; ++i)
        p1Locked.push_back(makeWing(sc, w, p1, "wing_locked", i));
    for (int i = 0; i < 8; ++i)
        p1Glide.push_back(makeWing(sc, w, p1, "wing_glide", i));
    ecs::Entity body = sc.createObject("models/characters/skyset_boy_0_inst");
    w.add<ecs::MeshComponent>(body, ecs::MeshComponent{});
    sc.setParent(body, p1);

    ecs::Entity p2 = makePlayer("player2");
    ecs::Entity p2Wing = makeWing(sc, w, p2, "wing_locked", 0);

    ecs::Entity prop = sc.createObject("prop");
    ecs::Entity propWing = makeWing(sc, w, prop, "wing_glide", 0);

    ecs::Entity p3 = makePlayer("player3");

    // ---- A. 默认态（装配/出生语义）----
    icheck("A1 无 PlayerComponent 的实体调用直接 false",
           !updateWingVariants(sc, prop, false));
    const bool a2 = updateWingVariants(sc, p1, false);
    icheck("A2 首次按未解锁摆态：有变化", a2);
    // ⚠ 判定与 detail 先算完再格式化（同 IslandGround 自检的坑）。
    int lockedVis = 0, glideVis = 0;
    for (ecs::Entity e : p1Locked) lockedVis += visibleOf(w, e) ? 1 : 0;
    for (ecs::Entity e : p1Glide) glideVis += visibleOf(w, e) ? 1 : 0;
    const bool a3 = lockedVis == 8 && glideVis == 0;
    icheck("A3 locked 8 片可见 / glide 0 片", a3,
           "locked=" + std::to_string(lockedVis) +
               " glide=" + std::to_string(glideVis));
    icheck("A4 身体实体不被误伤（仍可见）", visibleOf(w, body));
    icheck("A5 藏起来的翼不留影子",
           [&] {
               const auto* vis = w.get<ecs::VisibilityComponent>(p1Glide[0]);
               return vis && !vis->castShadow;
           }());
    const bool a6 = !updateWingVariants(sc, p1, false);
    icheck("A6 同态再调幂等：无变化", a6);

    // ---- B. 切换到飞行态 ----
    const bool b1 = updateWingVariants(sc, p1, true);
    icheck("B1 切飞行：有变化", b1);
    lockedVis = 0;
    glideVis = 0;
    for (ecs::Entity e : p1Locked) lockedVis += visibleOf(w, e) ? 1 : 0;
    for (ecs::Entity e : p1Glide) glideVis += visibleOf(w, e) ? 1 : 0;
    const bool b2 = lockedVis == 0 && glideVis == 8;
    icheck("B2 glide 8 片可见 / locked 0 片", b2,
           "locked=" + std::to_string(lockedVis) +
               " glide=" + std::to_string(glideVis));
    icheck("B3 飞行态再调幂等",
           !updateWingVariants(sc, p1, true));

    // ---- C. 归属隔离 ----
    icheck("C1 调 p1 不动 p2 的翼", visibleOf(w, p2Wing));
    icheck("C2 调 p1 不动无主道具的翼", visibleOf(w, propWing));
    // p2 的翼是 locked 型、此刻已是未解锁默认态 —— 只有把它切到飞行态
    // 才有真变化（顺带验证反向归属：p2 的调用不得波及 p1）。
    const bool c3 = updateWingVariants(sc, p2, true);
    icheck("C3 调 p2 切飞行：有变化", c3);
    icheck("C4 p2 的 locked 翼被藏起（飞行态）", !visibleOf(w, p2Wing));
    const bool c5 = glideVis == 8 && visibleOf(w, p1Glide[0]);
    icheck("C5 p1 的展开翼不受 p2 调用影响", c5);

    // ---- D. 无翼玩家 / 退化 ----
    icheck("D1 无翼玩家调用返回 false（零影响）",
           !updateWingVariants(sc, p3, true));

    // ---- E. 第一人称藏身体：让位视角装具 ----
    auto* pc1 = w.get<ecs::PlayerComponent>(p1);
    pc1->mode = ecs::PlayerMode::FirstPerson;
    pc1->hideBodyFirstPerson = true;
    // 模拟视角装具刚把玩家子网格（含两组翼）整批藏掉
    for (ecs::Entity e2 : p1Locked)
        if (auto* v = w.get<ecs::VisibilityComponent>(e2)) v->visible = false;
    for (ecs::Entity e2 : p1Glide)
        if (auto* v = w.get<ecs::VisibilityComponent>(e2)) v->visible = false;
    icheck("E1 藏身体期间调用让位（返回 false）",
           !updateWingVariants(sc, p1, false));
    icheck("E2 翼保持被藏（不跟装具抢）", !visibleOf(w, p1Locked[0]));
    pc1->mode = ecs::PlayerMode::ThirdPerson;
    const bool e3 = updateWingVariants(sc, p1, false);
    icheck("E3 切回第三人称：恢复未解锁态", e3 && visibleOf(w, p1Locked[0]));

    std::printf("CHARW-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail;
}

} // namespace character
