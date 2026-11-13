#include "EngineP2SelfTest.h"

#include "audio/Dsp.h"
#include "core/InputMap.h"
#include "core/JobSystem.h"
#include "core/Logger.h"
#include "i18n/Plural.h"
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

    std::printf("P2-TOTAL fail=%d modules=%d\n", failures, modules);
    VK_LOG_INFO("P2-SELFTEST end fail=%d modules=%d", failures, modules);
    return failures == 0 ? 0 : 1;
}

}  // namespace editor
