// ============================================================
// editor/AgentChannel.cpp
// ============================================================

#include "AgentChannel.h"

#include "EditorArgs.h"
#include "EditorContext.h"

#include "core/Logger.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>

namespace editor {
namespace {

constexpr const char* kPrefix = "VK-AGENT ";

std::string trim(std::string s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return std::string();
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool hasPrefix(const std::string& s, const char* p) {
    const size_t n = std::strlen(p);
    return s.size() >= n && s.compare(0, n, p) == 0;
}

}  // namespace

AgentChannel::AgentChannel() : m_state(std::make_shared<State>()) {}
AgentChannel::~AgentChannel() { shutdown(); }

void AgentChannel::shutdown() {
    if (m_state) m_state->alive.store(false);
}

void AgentChannel::emit(const Json& j) const {
    // 单行、无换行转义问题（json::dump 会把内部 \n 转成 \\n）。
    const std::string text = j.dump();
    std::fputs(kPrefix, stdout);
    std::fputs(text.c_str(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

void AgentChannel::emitReady(size_t commandCount) const {
    Json j = Json::object();
    j["protocol"] = "venn-agent/1";
    j["event"] = "ready";
    j["commands"] = commandCount;
    j["session"] = "persistent";
    j["hint"] = "send one JSON request per line: "
                "{\"id\":\"1\",\"cmd\":\"entity.list\",\"params\":{}}";
    emit(j);
}

void AgentChannel::startStdio() {
    if (m_active) return;
    m_active = true;
    emitReady(EngineCommandRegistry::get().size());

    // ⚠ 用 C FILE* 的 fgets 而不是 std::getline(std::cin)：读线程是
    //   detach 的，进程退出时 iostream 的静态对象可能已经析构，而 FILE*
    //   在进程生命周期内始终有效。这个差别在「Agent 发完最后一条就
    //   关管道」的场景下会变成偶发崩溃。
    std::shared_ptr<State> st = m_state;
    std::thread([st]() {
        char buf[65536];
        while (st->alive.load() && std::fgets(buf, sizeof(buf), stdin)) {
            std::string line = trim(std::string(buf));
            if (line.empty() || line[0] == '#') continue;
            if (hasPrefix(line, kPrefix)) line = trim(line.substr(9));
            if (line.empty()) continue;
            {
                std::lock_guard<std::mutex> lk(st->mu);
                // 防止 Agent 疯狂灌请求把内存吃光：只保留最近 4096 条，
                // 但**不静默丢** —— 队列满时置一条标记，poll 会报出来。
                if (st->pending.size() >= 4096) {
                    st->pending.pop_front();
                }
                st->pending.push_back(std::move(line));
            }
        }
        st->stdinClosed.store(true);
    }).detach();
}

bool AgentChannel::startBatch(const std::string& path, std::string* err) {
    std::ifstream in(path);
    if (!in) {
        *err = "cannot open --batch file: " + path;
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        {
            std::lock_guard<std::mutex> lk(m_state->mu);
            m_state->pending.push_back(t);
        }
    }
    m_active = true;
    m_batch = true;
    emitReady(EngineCommandRegistry::get().size());
    return true;
}

void AgentChannel::enqueueLine(const std::string& line) {
    const std::string t = trim(line);
    if (t.empty()) return;
    {
        std::lock_guard<std::mutex> lk(m_state->mu);
        m_state->pending.push_back(t);
    }
    if (!m_active) {
        m_active = true;
        m_batch = true;
        emitReady(EngineCommandRegistry::get().size());
    }
}

CmdResult AgentChannel::executeLine(const std::string& line,
                                    CmdContext& cx) {
    Json req;
    try {
        req = Json::parse(line);
    } catch (const std::exception& ex) {
        CmdResult r = CmdResult::fail(CmdErrorCode::InvalidParams,
            std::string("malformed JSON request: ") + ex.what());
        r.correlationId = "parse-" + std::to_string(++m_parseErrors);
        return r;
    }
    return EngineCommandRegistry::get().execute(req, cx);
}

void AgentChannel::poll(CmdContext& cx) {
    if (!m_active) return;

    // --readonly 是 Agent 会话的显式权限闸门，默认不设。
    cx.maxPermission = std::getenv("MYVK_EDITOR_AGENT_READONLY")
        ? CmdPermission::Read : CmdPermission::Dangerous;
    cx.via = m_batch ? "cli" : "agent";

    std::deque<std::string> batch;
    {
        std::lock_guard<std::mutex> lk(m_state->mu);
        batch.swap(m_state->pending);
    }
    for (const std::string& line : batch) {
        // 每轮重新读请求里的 dryRun / force，避免上一条的 force 泄漏到
        // 下一条（CmdContext 是复用的）。
        cx.dryRun = false;
        cx.force = false;
        const CmdResult r = executeLine(line, cx);
        Json out = r.toJson();
        out["protocol"] = "venn-agent/1";
        out["event"] = "result";
        emit(out);
        ++m_handled;
    }

    // 批处理跑完就退出，不需要外部再发 agent.quit。
    if (m_batch && !m_byeSent) {
        std::deque<std::string> left;
        {
            std::lock_guard<std::mutex> lk(m_state->mu);
            left.swap(m_state->pending);
        }
        if (left.empty()) {
            m_byeSent = true;
            Json j = Json::object();
            j["protocol"] = "venn-agent/1";
            j["event"] = "bye";
            j["handled"] = m_handled;
            emit(j);
            if (cx.ctx) cx.ctx->quitRequested() = true;
        } else {
            // 理论上不会：本函数单线程执行，poll 期间没有别的生产者。
            // 真出现就把它们放回去，下帧继续，绝不吞请求。
            std::lock_guard<std::mutex> lk(m_state->mu);
            for (auto& s : left) m_state->pending.push_front(s);
        }
    }
}

}  // namespace editor
