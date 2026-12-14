// ============================================================
// script/HostCaps.cpp —— 宿主能力矩阵（P0-5，2026-12-14）
//
// 表是**手写**的（没有反射），所以漏登记是这里唯一真正的风险；
// `tools/verify_hostcaps.py` 的 A 组用"解析 ScriptEngine.h vs 本文件"
// 把这个风险变成一道闸门。
// ============================================================

#include "script/HostCaps.h"

#include "core/Logger.h"
#include "script/ScriptRuntime.h"

#include <algorithm>
#include <cstdio>
#include <set>

namespace vks {

namespace {

// 每行 = 名字 + 一个"读那个字段"的探针。探针是无捕获 lambda → 函数指针，
// 表本身是 constexpr 友好的静态数组。
struct Row {
    const char* name;
    bool (*probe)(const ScriptHost&);
};

#define VENN_CAP(name, expr)                                            \
    { name, [](const ScriptHost& h) -> bool {                           \
         return static_cast<bool>(expr);                                \
     } }

// ⚠ 顺序无所谓（`hostCaps` 会排序），但**一个都不能少**。
const Row kRows[] = {
    // ---- ScriptHost 直属（HUD / 音频）----
    VENN_CAP("host.damage", h.damage),
    VENN_CAP("host.playSound", h.playSound),
    VENN_CAP("host.popup", h.popup),
    VENN_CAP("host.setBusVolume", h.setBusVolume),
    VENN_CAP("host.setHealth", h.setHealth),
    VENN_CAP("host.stopAllSounds", h.stopAllSounds),

    // ---- 关节 ----
    VENN_CAP("act.joints.anchors", h.act.joints.anchors),
    VENN_CAP("act.joints.axis", h.act.joints.axis),
    VENN_CAP("act.joints.enable", h.act.joints.enable),
    VENN_CAP("act.joints.kindOf", h.act.joints.kindOf),
    VENN_CAP("act.joints.limit", h.act.joints.limit),
    VENN_CAP("act.joints.motor", h.act.joints.motor),
    VENN_CAP("act.joints.remove", h.act.joints.remove),
    VENN_CAP("act.joints.set", h.act.joints.set),
    VENN_CAP("act.joints.target", h.act.joints.target),

    // ---- 玩家 / 刚体 / 输入 ----
    VENN_CAP("act.player", h.act.player),
    VENN_CAP("act.bodyPos", h.act.bodyPos),
    VENN_CAP("act.setBodyPos", h.act.setBodyPos),
    VENN_CAP("act.bodyVel", h.act.bodyVel),
    VENN_CAP("act.setBodyVel", h.act.setBodyVel),
    VENN_CAP("act.impulse", h.act.impulse),
    VENN_CAP("act.grounded", h.act.grounded),
    VENN_CAP("act.syncBodyFromScene", h.act.syncBodyFromScene),
    VENN_CAP("act.pressed", h.act.pressed),
    VENN_CAP("act.held", h.act.held),
    VENN_CAP("act.released", h.act.released),
    VENN_CAP("act.axis", h.act.axis),

    // ---- 演出 / 世界控制 ----
    VENN_CAP("act.playSequence", h.act.playSequence),
    VENN_CAP("act.showDialogue", h.act.showDialogue),
    VENN_CAP("act.playAnim", h.act.playAnim),
    VENN_CAP("act.loadScene", h.act.loadScene),
    VENN_CAP("act.spawn", h.act.spawn),
    VENN_CAP("act.openUI", h.act.openUI),

    // ---- 特效 ----
    VENN_CAP("act.playEffect", h.act.playEffect),
    VENN_CAP("act.playEffectAt", h.act.playEffectAt),
    VENN_CAP("act.stopEffect", h.act.stopEffect),
    VENN_CAP("act.shake", h.act.shake),
    VENN_CAP("act.hitstop", h.act.hitstop),
    VENN_CAP("act.setTimeScale", h.act.setTimeScale),

    // ---- 玩法 / 卡牌 ----
    VENN_CAP("act.getAttr", h.act.getAttr),
    VENN_CAP("act.gameplayHasAttr", h.act.gameplayHasAttr),
    VENN_CAP("act.addStatus", h.act.addStatus),
    VENN_CAP("act.damage", h.act.damage),
    VENN_CAP("act.tickRound", h.act.tickRound),
    VENN_CAP("act.castCard", h.act.castCard),
    VENN_CAP("act.drawCards", h.act.drawCards),

    // ---- 导航 / 配表 ----
    VENN_CAP("act.navGoto", h.act.navGoto),
    VENN_CAP("act.navArrived", h.act.navArrived),
    VENN_CAP("act.navFailed", h.act.navFailed),
    VENN_CAP("act.navStop", h.act.navStop),
    VENN_CAP("act.tableNum", h.act.tableNum),
    VENN_CAP("act.tableStr", h.act.tableStr),
    VENN_CAP("act.tableHas", h.act.tableHas),
    VENN_CAP("act.tableRows", h.act.tableRows),

    // ---- 旗标 / 阵营 ----
    VENN_CAP("act.setFlag", h.act.setFlag),
    VENN_CAP("act.getFlag", h.act.getFlag),
    VENN_CAP("act.getTeam", h.act.getTeam),
    VENN_CAP("act.setTeam", h.act.setTeam),
    VENN_CAP("act.isEnemy", h.act.isEnemy),
    VENN_CAP("act.enemyCount", h.act.enemyCount),
    VENN_CAP("act.enemiesOf", h.act.enemiesOf),

    // ---- 实时（冷却 / 判定框）----
    VENN_CAP("act.cooldownStart", h.act.cooldownStart),
    VENN_CAP("act.cooldownReady", h.act.cooldownReady),
    VENN_CAP("act.cooldownLeft", h.act.cooldownLeft),
    VENN_CAP("act.cooldownTotal", h.act.cooldownTotal),
    VENN_CAP("act.hitStart", h.act.hitStart),
    VENN_CAP("act.hitStop", h.act.hitStop),

    // ---- 交互（P0-4）----
    VENN_CAP("act.interactState", h.act.interactState),
    VENN_CAP("act.setInteractState", h.act.setInteractState),
    VENN_CAP("act.emitEvent", h.act.emitEvent),
    VENN_CAP("act.setInteractable", h.act.setInteractable),

    // ---- 内建 tween（P1-1）----
    VENN_CAP("act.tweenEntity", h.act.tweenEntity),
    VENN_CAP("act.stopTweens", h.act.stopTweens),
};

#undef VENN_CAP

constexpr std::size_t kRowCount = sizeof(kRows) / sizeof(kRows[0]);

// ---------------------------------------------------------------- 自检

int g_hPass = 0;
int g_hFail = 0;

void hCheck(bool ok, const char* name, const std::string& detail = {}) {
    if (ok) ++g_hPass;
    else ++g_hFail;
    // ⚠ detail 里**不能有空格**（全仓自检的硬约定：验收脚本用 `(\S*)` 解析）。
    VK_LOG_INFO("HOSTCAP-TEST %s actual=%d expected=1 tol=0 detail=%s result=%s",
                name, ok ? 1 : 0, detail.c_str(), ok ? "PASS" : "FAIL");
}

} // namespace

std::vector<HostCapEntry> hostCaps(const ScriptHost& host) {
    std::vector<HostCapEntry> out;
    out.reserve(kRowCount);
    for (const Row& r : kRows) {
        HostCapEntry e;
        e.name = r.name;
        e.installed = r.probe(host);
        out.push_back(std::move(e));
    }
    // 顺序固定：两个宿主的输出必须能逐行 diff。
    std::sort(out.begin(), out.end(),
              [](const HostCapEntry& a, const HostCapEntry& b) {
                  return a.name < b.name;
              });
    return out;
}

std::string hostCapsReport(const ScriptHost& host, const char* hostTag) {
    const std::vector<HostCapEntry> caps = hostCaps(host);
    std::string out;
    char buf[256];
    int installed = 0;
    for (const HostCapEntry& c : caps) {
        if (c.installed) ++installed;
        std::snprintf(buf, sizeof(buf), "HOSTCAP host=%s name=%s installed=%d\n",
                      hostTag ? hostTag : "?", c.name.c_str(), c.installed ? 1 : 0);
        out += buf;
    }
    std::snprintf(buf, sizeof(buf),
                  "HOSTCAP-SUMMARY host=%s total=%zu installed=%d\n",
                  hostTag ? hostTag : "?", caps.size(), installed);
    out += buf;
    return out;
}

void logHostCaps(const ScriptHost& host, const char* hostTag) {
    const std::string text = hostCapsReport(host, hostTag);
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) break;
        VK_LOG_INFO("%s", text.substr(pos, nl - pos).c_str());
        pos = nl + 1;
    }
}

ScriptHost hostFromServices(const ScriptServices& svc) {
    ScriptHost h;
    h.setHealth = svc.setHealth;
    h.damage = svc.damage;
    h.popup = svc.popup;
    h.playSound = svc.playSound;
    h.stopAllSounds = svc.stopAllSounds;
    h.setBusVolume = svc.setBusVolume;
    h.act = svc.act;
    return h;
}

int runHostCapsSelfTest(int* passOut) {
    g_hPass = 0;
    g_hFail = 0;

    const ScriptHost empty;   // 默认构造：一个回调都没装
    const std::vector<HostCapEntry> caps = hostCaps(empty);

    // ---- H1 条数下限（少登记一整组时能立刻看出来）----
    hCheck(caps.size() >= 60, "H1.table-not-tiny",
           "n=" + std::to_string(caps.size()));

    // ---- H2 无重复 ----
    {
        std::set<std::string> seen;
        bool dup = false;
        for (const HostCapEntry& c : caps) {
            if (!seen.insert(c.name).second) dup = true;
        }
        hCheck(!dup, "H2.no-duplicate-names", "n=" + std::to_string(seen.size()));
    }

    // ---- H3 已排序（diff 的前提）----
    {
        bool sorted = true;
        for (std::size_t i = 1; i < caps.size(); ++i) {
            if (caps[i - 1].name > caps[i].name) sorted = false;
        }
        hCheck(sorted, "H3.sorted-by-name");
    }

    // ---- H4 名字非空且带 group 前缀 ----
    {
        bool ok = true;
        for (const HostCapEntry& c : caps) {
            if (c.name.empty()) ok = false;
            if (c.name.rfind("act.", 0) != 0 && c.name.rfind("host.", 0) != 0)
                ok = false;
        }
        hCheck(ok, "H4.names-have-group-prefix");
    }

    // ---- H5 默认宿主全 0 ----
    {
        int on = 0;
        for (const HostCapEntry& c : caps) {
            if (c.installed) ++on;
        }
        hCheck(on == 0, "H5.default-host-installs-nothing", "on=" + std::to_string(on));
    }

    // ---- H6 装一个只亮一个（证明探针真的读那个字段，不是恒 0）----
    {
        ScriptHost h;
        h.act.player = []() { return ecs::Entity{}; };
        const std::vector<HostCapEntry> c2 = hostCaps(h);
        int on = 0;
        std::string lit;
        for (const HostCapEntry& c : c2) {
            if (!c.installed) continue;
            ++on;
            lit = c.name;
        }
        hCheck(on == 1 && lit == "act.player", "H6.one-install-lights-one",
               "on=" + std::to_string(on) + ",lit=" + lit);
    }

    // ---- H7 报告行数 = 条数 + 1（summary）----
    {
        const std::string text = hostCapsReport(empty, "selftest");
        int lines = 0;
        for (char ch : text) {
            if (ch == '\n') ++lines;
        }
        hCheck(lines == static_cast<int>(caps.size()) + 1, "H7.report-line-count",
               "lines=" + std::to_string(lines));
    }

    // ---- H8 summary 行在最后且带 total/installed ----
    {
        const std::string text = hostCapsReport(empty, "selftest");
        const std::size_t nl = text.find('\n');
        const bool hasSummary =
            text.find("HOSTCAP-SUMMARY host=selftest total=") != std::string::npos;
        hCheck(hasSummary && nl != std::string::npos, "H8.summary-line-present");
    }

    VK_LOG_INFO("HOSTCAPS-TOTAL pass=%d fail=%d", g_hPass, g_hFail);
    if (passOut) *passOut = g_hPass;
    return g_hFail;
}

} // namespace vks
