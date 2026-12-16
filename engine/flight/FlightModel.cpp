// ============================================================
// flight/FlightModel.cpp —— 飞行纯函数自检（星蚀浮岛，2026-12-16）
// 挂进 Game.exe --selftest=player 的 runPlayerSelfTest，不新增套件。
// ============================================================

#include "flight/FlightModel.h"

#include "core/Logger.h"

#include <cmath>

namespace flight {

namespace {

int g_flightPass = 0;
int g_flightFail = 0;

void fcheck(const char* name, bool ok, const char* detail) {
    VK_LOG_INFO("FLIGHT-T %s detail=%s result=%s", name, detail,
                ok ? "PASS" : "FAIL");
    if (ok) ++g_flightPass; else ++g_flightFail;
}

} // namespace

int runFlightSelfTest() {
    g_flightPass = 0;
    g_flightFail = 0;

    // F1 机头朝向：yaw=0,pitch=0 → +X
    {
        const glm::vec3 d = forwardDir(0.0f, 0.0f);
        fcheck("forward-base", std::fabs(d.x - 1.0f) < 1e-5f &&
               std::fabs(d.y) < 1e-5f && std::fabs(d.z) < 1e-5f, "fwd");
    }
    // F2 抬头 → +Z 分量
    {
        const glm::vec3 d = forwardDir(0.0f, 0.5f);
        fcheck("forward-climb", d.z > 0.4f, "climb");
    }
    // F2b 进入飞行时机头夹到浅滑翔：相机默认 -0.35 不能变成 20° 俯冲
    {
        const float p = glideEntryPitch(-0.35f);
        fcheck("glide-entry-clamped", p >= -0.081f && p <= -0.079f,
               "shallow");
        fcheck("glide-entry-keeps-climb",
               std::fabs(glideEntryPitch(0.12f) - 0.12f) < 1e-5f, "climb");
    }
    // F3 非法 dt 原样返回（nan 不污染状态）
    {
        FlightState s;
        s.velocity = {1.0f, 2.0f, 3.0f};
        const FlightConfig cfg;
        const FlightState a = stepFlight(cfg, s, FlightInput{}, 0.0f);
        const FlightState b = stepFlight(cfg, s, FlightInput{},
                                         std::nanf(""));
        fcheck("bad-dt-noop", a.velocity == s.velocity &&
               b.velocity == s.velocity, "noop");
    }
    // F4 推力产生前进速度
    {
        FlightState s;
        const FlightConfig cfg;
        FlightInput in;
        in.throttle = 1.0f;
        for (int i = 0; i < 30; ++i) s = stepFlight(cfg, s, in, 1.0f / 60.0f);
        fcheck("thrust-accelerates", s.velocity.x > 5.0f, "vx");
    }
    // F5 速度上限（含冲刺）
    {
        FlightState s;
        FlightConfig cfg;
        cfg.maxSpeed = 20.0f;
        FlightInput in;
        in.throttle = 1.0f;
        for (int i = 0; i < 300; ++i) s = stepFlight(cfg, s, in, 1.0f / 60.0f);
        fcheck("speed-capped", glm::length(s.velocity) <= cfg.maxSpeed + 1e-3f,
               "cap");
    }
    // F6 俯冲加速 > 平飞（把势能换成动能）
    {
        FlightConfig cfg;
        cfg.liftCoeff = 0.0f;  // 隔离升力，只看重力沿机头的分量
        cfg.drag = 0.0f;
        FlightInput level; level.throttle = 0.0f;
        FlightInput dive; dive.throttle = 0.0f; dive.pitchAxis = -1.0f;
        FlightState sl, sd;
        for (int i = 0; i < 20; ++i) {
            sl = stepFlight(cfg, sl, level, 1.0f / 60.0f);
            sd = stepFlight(cfg, sd, dive, 1.0f / 60.0f);
        }
        fcheck("dive-faster", glm::length(sd.velocity) >
               glm::length(sl.velocity), "dive");
    }
    // F7 低速升力不足会掉高（滑翔特性，不是 bug）
    {
        FlightConfig cfg;
        cfg.thrustAccel = 0.0f;
        cfg.wind = glm::vec3(0.0f);
        FlightState s;  // 速度 0 → 升力 0 < 重力
        s = stepFlight(cfg, s, FlightInput{}, 1.0f / 60.0f);
        fcheck("low-speed-sinks", s.velocity.z < 0.0f, "sink");
    }
    // F8 俯仰角上限
    {
        FlightConfig cfg;
        FlightInput in; in.pitchAxis = 1.0f;
        FlightState s;
        for (int i = 0; i < 500; ++i) s = stepFlight(cfg, s, in, 1.0f / 60.0f);
        fcheck("pitch-clamped", s.pitch <= cfg.pitchLimit + 1e-5f, "lim");
    }
    // F9 转向确定性：同样 yawAxis 序列 → 同一 yaw
    {
        FlightConfig cfg;
        FlightInput in; in.yawAxis = 0.5f;
        FlightState a, b;
        for (int i = 0; i < 40; ++i) {
            a = stepFlight(cfg, a, in, 1.0f / 60.0f);
            b = stepFlight(cfg, b, in, 1.0f / 60.0f);
        }
        fcheck("deterministic", std::fabs(a.yaw - b.yaw) < 1e-9f, "yaw");
    }
    // F10 位置积分 = pos + v*dt
    {
        FlightState s; s.velocity = {2.0f, 0.0f, 0.0f};
        const glm::vec3 p = integratePosition(glm::vec3(1.0f), s, 0.5f);
        fcheck("integrate", std::fabs(p.x - 2.0f) < 1e-5f, "pos");
    }

    VK_LOG_INFO("FLIGHT-TOTAL pass=%d fail=%d", g_flightPass, g_flightFail);
    return g_flightFail;
}

} // namespace flight
