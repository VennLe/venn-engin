#pragma once
// ============================================================
// engine/flight/FlightModel —— 风帆滑翔艇的**纯函数飞行物理**（星蚀浮岛，2026-12-16）
//
// ------------------------------------------------------------
// 为什么单独一层
// ------------------------------------------------------------
// 引擎的玩家移动只有地面胶囊（CharacterController + stepCharacter，
// 全程假设"脚下有地面"）。游戏核心却是"在浮岛之间飞行"，而地面控制器
// 服务四种既有游戏类型，不能改它的语义。本模块把飞行写成**不依赖
// ECS / 物理 / Vulkan / GLFW 的纯数据 + 纯函数**：
//   · 无窗口自检秒级跑完（`stepFlight` 直接喂值）；
//   · runtime 的 PlayerController 只在"玩家带 FlightComponent 且启用"时
//     走这一层，地面路径逐位不变；
//   · 确定性：同样输入序列得到同样轨迹（无随机、无全局状态）。
//
// ------------------------------------------------------------
// 模型（滑翔，不是"会飞的胶囊"）
// ------------------------------------------------------------
// 玩家驾的是**滑翔艇**：有前进速度才有升力，俯冲把势能换成速度，
// 拉升把速度换成高度。所以：
//   velocity 沿"机头朝向"前进；朝向由 yaw/pitch 决定；
//   throttle 提供沿机头的推力；重力竖直向下；
//   升力 ∝ speed²、方向竖直向上（简化：不取机翼法线，避免失速奇点）；
//   阻力 ∝ speed²、方向与速度相反；风场是叠加的常向量。
// 这套保留了滑翔的核心手感（不俯冲就会慢慢掉高度），又足够稳定好调。
//
// ------------------------------------------------------------
// 三个"错了也不报错"的地方
// ------------------------------------------------------------
// 1) **低速升力不足 → 掉高**：升力用 v²，低速时 < 重力，艇会下沉。
//    这是特性不是 bug；靠俯冲加速恢复。若写成"升力恒定=重力"就永远
//    平飞，滑翔感全无且无人报错。
// 2) **速度必须钳在上限**：推力 + 俯冲重力会无限加速，撞上限前手感
//    越来越飘。clamp 到 maxSpeed（超上限时只保留方向）。
// 3) **dt 必须有限且 > 0**：nan/inf/<=0 输入要被挡住，否则位置变 nan，
//    整艘艇从画面消失（不崩、不报错）。stepFlight 对坏 dt 直接返回原状态。
// ============================================================

#include <glm/glm.hpp>

#include <cmath>

namespace flight {

struct FlightConfig {
    float thrustAccel = 26.0f;   // 推力加速度（m/s²），沿机头方向
    float maxSpeed = 42.0f;     // 速度上限（m/s）
    float liftCoeff = 0.0016f;  // 升力系数：lift = liftCoeff * speed²（m/s²）
    float gravity = 9.8f;       // 重力加速度（m/s²）
    float drag = 0.0012f;       // 阻力系数：drag = drag * speed²（m/s²）
    float steerRate = 1.9f;     // 转向速率（rad/s）
    float pitchRate = 1.5f;     // 俯仰速率（rad/s）
    float pitchLimit = 1.25f;   // 俯仰角上限（rad，±71°）
    float boostMultiplier = 1.8f;  // 冲刺（Sprint）推力/速度上限倍率
    glm::vec3 wind{0.0f};       // 常风场（m/s 的速度偏移目标方向）
};

struct FlightState {
    glm::vec3 velocity{0.0f};
    float yaw = 0.0f;    // 机头水平角（rad），绕 +Z
    float pitch = 0.0f;  // 机头仰角（rad），+ = 抬头
    bool boosting = false;
};

struct FlightInput {
    float throttle = 0.0f;  // 0..1 前进推力
    float yawAxis = 0.0f;   // -1..1 转向
    float pitchAxis = 0.0f; // -1..1 俯仰（+ = 抬头）
    bool boost = false;
};

// 机头朝向单位向量（Z-up；与引擎相机约定一致：yaw=0 朝 +X，逆时针）。
inline glm::vec3 forwardDir(float yaw, float pitch) {
    const float cp = std::cos(pitch);
    return {cp * std::cos(yaw), cp * std::sin(yaw), std::sin(pitch)};
}

// 进入飞行时的机头初始仰角：从相机视线取，但夹到浅滑翔区间。
// ⚠ 不夹会出"解锁瞬间自己俯冲飞走"的玩法 bug（实测 2026-12-16）：
//   第三人称相机默认低头 -0.35 rad（20°），直接当机头后，重力经
//   weathervane 全部转成沿机头速度，零油门也能加速到速度上限，
//   玩家还没按 W 人已经飞出浮岛。夹到 [-0.08,+0.25] 后是真实滑翔
//   （平衡速度 ~25 m/s、下沉 ~2 m/s），俯冲换速仍然靠玩家按 C。
inline float glideEntryPitch(float viewPitch) {
    return glm::clamp(viewPitch, -0.08f, 0.25f);
}

// 推进一帧飞行物理；dt 非法时原样返回 state。
inline FlightState stepFlight(const FlightConfig& cfg, FlightState s,
                              const FlightInput& in, float dt) {
    if (!std::isfinite(dt) || dt <= 0.0f) return s;

    // 转向 / 俯仰（带角度上限）
    s.yaw += in.yawAxis * cfg.steerRate * dt;
    s.pitch += in.pitchAxis * cfg.pitchRate * dt;
    s.pitch = glm::clamp(s.pitch, -cfg.pitchLimit, cfg.pitchLimit);

    const glm::vec3 fwd = forwardDir(s.yaw, s.pitch);
    const float speed = glm::length(s.velocity);
    const float boostMul = in.boost ? cfg.boostMultiplier : 1.0f;
    s.boosting = in.boost;

    // 推力（沿机头）
    glm::vec3 accel = fwd * (cfg.thrustAccel * in.throttle * boostMul);
    // 重力（竖直）
    accel.z -= cfg.gravity;
    // 升力（竖直向上，∝v²）：低头高速时能抵消甚至超过重力
    accel.z += cfg.liftCoeff * speed * speed;
    // 阻力（与速度反向，∝v²）
    if (speed > 1.0e-5f)
        accel -= glm::normalize(s.velocity) * (cfg.drag * speed * speed);

    s.velocity += accel * dt;

    // 机身对风（weathervane）：滑翔艇会把速度方向拉向机头朝向。
    // 这一项是把"势能换速度"做对的**关键**：低头俯冲时，重力的竖直分量
    // 通过"速度对齐机头"转成沿机头的加速；平飞时重力主要被升力抵消。
    // 没有它的话 velocity 是无约束的自由向量，俯冲和平飞都只是纯竖直加速，
    // 俯冲不会更快 —— 这正是 F6 自检抓到的错。
    // 对齐强度随速度增大（高速时机翼更有效），低速几乎不对齐（可悬停微调）。
    if (speed > 1.0e-4f) {
        const float align = glm::clamp(speed / 12.0f, 0.0f, 1.0f);
        s.velocity = glm::mix(s.velocity, fwd * speed, align * 0.9f);
    }

    // 风场：把速度往风向量拉（阵风感），系数小避免喧宾夺主
    s.velocity += cfg.wind * dt;

    // 速度上限（含冲刺余量）
    const float cap = cfg.maxSpeed * boostMul;
    const float sp2 = glm::length(s.velocity);
    if (sp2 > cap) s.velocity *= (cap / sp2);
    return s;
}

// 位置积分（与 stepFlight 分开：runtime 决定何时推进 Transform）。
inline glm::vec3 integratePosition(const glm::vec3& pos, const FlightState& s,
                                   float dt) {
    if (!std::isfinite(dt) || dt <= 0.0f) return pos;
    return pos + s.velocity * dt;
}

// 纯 CPU 自检：返回失败条数。由 runPlayerSelfTest 汇总（不新增套件）。
int runFlightSelfTest();

} // namespace flight
