#pragma once
// P0 契约层纯 CPU 自检：不建 Vulkan、不开窗、不读盘。
// `MYVK_ENGINE_CMD_TEST=1 Editor.exe` 会在 main() 的「Vulkan 之前返回」
// 路径里调它，退出码 0 = 全绿。
namespace editor {
int runEngineCommandSelfTest();
}
