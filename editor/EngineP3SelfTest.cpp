#include "EngineP3SelfTest.h"

#include "animation/AnimGraphCanvas.h"
#include "animation/LiveLink.h"
#include "animation/MotionMatching.h"
#include "assetio/Reimport.h"
#include "core/Logger.h"
#include "render/ColorVolume.h"
#include "render/SkinningLod.h"
#include "render/Stereo.h"

#include <cstdio>

namespace editor {

int runEngineP3SelfTest() {
    int failures = 0;
    int modules = 0;

    VK_LOG_INFO("P3-SELFTEST begin");
    // 顺序与交付文档 §4 的模块表一致；七个模块互不依赖，全部纯 CPU。
    failures += render::runColorVolumeSelfTest();        ++modules;
    failures += render::runStereoSelfTest();             ++modules;
    failures += render::runSkinningLodSelfTest();        ++modules;
    failures += animation::runMotionMatchingSelfTest();  ++modules;
    failures += animation::runLiveLinkSelfTest();        ++modules;
    failures += animation::runAnimGraphCanvasSelfTest(); ++modules;
    failures += assetio::runReimportSelfTest();          ++modules;

    std::printf("P3-TOTAL fail=%d modules=%d\n", failures, modules);
    VK_LOG_INFO("P3-SELFTEST end fail=%d modules=%d", failures, modules);
    return failures == 0 ? 0 : 1;
}

}  // namespace editor
