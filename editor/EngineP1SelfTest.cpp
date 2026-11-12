#include "EngineP1SelfTest.h"

#include "assets/AssetBudget.h"
#include "assets/AsyncLoader.h"
#include "core/CrashHandler.h"
#include "core/Logger.h"
#include "rhi/DeviceLoss.h"
#include "rhi/MemoryAllocator.h"
#include "rhi/PipelineCache.h"
#include "scene/SceneDelta.h"

#include <cstdio>

namespace editor {

int runEngineP1SelfTest() {
    int failures = 0;
    int modules = 0;

    // ⚠ 顺序有意义：CrashHandler / DeviceLoss 自检都会 install + uninstall
    //    全局崩溃处理器并改 reportDir，各自末尾自己恢复默认，互不污染。
    VK_LOG_INFO("P1-SELFTEST begin");
    failures += core::runCrashHandlerSelfTest();   ++modules;
    failures += rhi::runPipelineCacheSelfTest();   ++modules;
    failures += rhi::runDeviceLossSelfTest();      ++modules;
    failures += assets::runAssetBudgetSelfTest();  ++modules;
    failures += rhi::runMemoryAllocatorSelfTest(); ++modules;
    failures += assets::runAsyncLoaderSelfTest();  ++modules;
    failures += scene::runSceneDeltaSelfTest();    ++modules;

    std::printf("P1-TOTAL fail=%d modules=%d\n", failures, modules);
    VK_LOG_INFO("P1-SELFTEST end fail=%d modules=%d", failures, modules);
    return failures == 0 ? 0 : 1;
}

} // namespace editor
