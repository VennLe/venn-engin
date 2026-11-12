#pragma once
// ============================================================
// editor/AgentChannel —— P0-1：常驻在线双向指令通道
//
// 审计报告 §2 断层 C：C++ 里 jsonrpc / WebSocket / stdin / socket 全零命中，
// 唯一的 MYVK_EDITOR_CONSOLE_CMD 是启动时构造的 static const 队列，
// 进程一旦起来就再也无法下发新指令。
//
// 本通道用 **JSON Lines over stdin/stdout**，不引入 socket / 第三方 RPC：
//   · 读线程只做「收行 → 入队」，不碰引擎状态（避免跨线程动 ImGui/场景）
//   · 主线程 onUpdate 每帧 drain，走统一执行器，因此所有命令天然与 UI
//     在同一线程、同一帧边界上执行 —— 不需要给 28 万行代码加锁
//   · 响应固定前缀 `VK-AGENT ` + 单行 JSON，既有 `TAG k=v` 日志锚点
//     完全不受影响（外部按前缀过滤），211 个 verify_*.py 一行不改
//   · 会话常驻：连上以后可以连续执行任意多条命令，不重启进程
//
// 默认完全关闭（`--agent` / `--batch` / `--cmd` / MYVK_EDITOR_AGENT 才起），
// 不打开时零线程、零 IO、零每帧开销。
// ============================================================

#include "EngineCommand.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

namespace editor {

class AgentChannel {
public:
    AgentChannel();
    ~AgentChannel();

    // 通道是否已启用（false 时 EditorApp 连 poll 都不调）。
    bool active() const { return m_active; }
    bool batchMode() const { return m_batch; }
    size_t handled() const { return m_handled; }

    // 常驻 stdio 会话：起一个只读 stdin 的后台线程，输出 ready 事件。
    void startStdio();

    // 批处理：把文件里的每行 JSON 排进队列，跑完自动请求退出（无人值守）。
    bool startBatch(const std::string& path, std::string* err);

    // 单条请求（--cmd），同样跑完自动退出。
    void enqueueLine(const std::string& line);

    // 主线程每帧调用：drain 队列 → 统一执行器 → 输出结构化结果。
    void poll(CmdContext& cx);

    void shutdown();

private:
    struct State {
        std::mutex mu;
        std::deque<std::string> pending;
        std::atomic<bool> alive{true};
        std::atomic<bool> stdinClosed{false};
    };

    std::shared_ptr<State> m_state;
    bool m_active = false;
    bool m_batch = false;
    bool m_byeSent = false;
    size_t m_handled = 0;
    uint64_t m_parseErrors = 0;

    void emit(const Json& j) const;
    void emitReady(size_t commandCount) const;
    CmdResult executeLine(const std::string& line, CmdContext& cx);
};

}  // namespace editor
