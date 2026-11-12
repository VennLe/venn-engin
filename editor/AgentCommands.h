#pragma once
// P0 第一批内建命令的注册入口。
// 分两个 TU 只为可读：核心状态/实体命令在 AgentCommands.cpp，
// 起子进程、读窗口元数据的命令在 AgentImportCommands.cpp。

namespace editor {

void registerAgentCoreCommands();
void registerAgentImportCommands();

}  // namespace editor
