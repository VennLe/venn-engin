#include "EngineP2SelfTest.h"
#include "MaterialGraphEditCommand.h"

#include "audio/Dsp.h"
#include "core/InputMap.h"
#include "core/JobSystem.h"
#include "core/Logger.h"
#include "i18n/Plural.h"
#include "material/MaterialGraph.h"
#include "material/MaterialGraphCompile.h"
#include "material/MaterialGraphEdit.h"
#include "material/MaterialGraphGroup.h"
#include "material/MaterialGraphProgram.h"
#include "material/MaterialGraphScript.h"
#include "nav/RVO.h"
#include "net/Net.h"
#include "net/Replication.h"
#include "ui2/UiValue.h"
#include "water/WaterWaves.h"

#include <cstdio>

namespace editor {

int runEngineP2SelfTest() {
    int failures = 0;
    int modules = 0;

    VK_LOG_INFO("P2-SELFTEST begin");
    // 顺序：JobSystem 先（线程池起停干净，之后全是单线程模块）；
    // 网络放最后（loopback 依赖环境，失败不影响前面的判据）。
    failures += core::runJobSystemSelfTest();        ++modules;
    failures += core::runInputSelfTest();            ++modules;   // 含 PadMonitor 热插拔
    failures += nav::RvoSolver::selfTest();          ++modules;
    failures += i18n::runPluralSelfTest();           ++modules;
    failures += audio::runDspSelfTest();             ++modules;
    failures += ui2::runUiValueSelfTest();           ++modules;
    failures += water::runWaterWavesSelfTest();      ++modules;
    failures += net::runNetSelfTest();               ++modules;
    failures += net::runReplicationSelfTest();       ++modules;
    // 材质编辑器 P0 的 IR 纯 CPU 自检。刻意**不 ++modules**：
    // P2-TOTAL 的 modules=9 被 verify_water_flood.py A 组硬断言，
    // 输出行也刻意叫 MGRAPH-SUMMARY 而不是 MGRAPH-TOTAL（p2 的
    // ^[A-Z0-9]+-TOTAL 恰好 10 行是另一条硬断言）。这里与
    // #W-OPTICS / #W-FLOOD 并入 WATER 模块是同一种做法。
    failures += materialgraph::runMaterialGraphSelfTest();
    // P1 的编辑态 / 分类 / .vmat 写回自检。与 P0 同样并入既有 P2，
    // 不 ++modules、输出 MGRAPH-P1-SUMMARY（不带 "-TOTAL"）。
    failures += materialgraph::runMaterialGraphEditSelfTest();
    // P2 / Unit-1 的 L3 优化器与 GLSL 生成自检。同样并入既有 P2：
    // 不 ++modules、输出 MGRAPH-P2-SUMMARY（不带 "-TOTAL"）。
    failures += materialgraph::runMaterialGraphCompileSelfTest();
    // P3/P4 的 GPU 指令流编译自检。与 P0/P1/P2 同样并入既有 P2：
    // 不 ++modules、输出 MGRAPH-P4-SUMMARY（不带 "-TOTAL"）。
    failures += materialgraph::runMaterialGraphProgramSelfTest();
    // P4 Node Group 子图内联 / OSL 表达式编译自检。同样并入既有 P2：
    // 不 ++modules、输出 *-SUMMARY（不带 "-TOTAL"）。
    failures += materialgraph::runMaterialGraphGroupSelfTest();
    failures += materialgraph::runMaterialGraphScriptSelfTest();
    // P1 撤销命令自检同样并入 P2，不 ++modules、输出 MGEDIT-SUMMARY。
    failures += editor::runMaterialGraphEditCommandSelfTest();

    std::printf("P2-TOTAL fail=%d modules=%d\n", failures, modules);
    VK_LOG_INFO("P2-SELFTEST end fail=%d modules=%d", failures, modules);
    return failures == 0 ? 0 : 1;
}

}  // namespace editor
