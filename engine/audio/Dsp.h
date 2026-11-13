#pragma once
// ============================================================
// audio/Dsp —— 空间音效三件套（成熟度审视 P2 · 2026-11-12）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// P2 审计：音频「有 3D 衰减 / 总线 / 流式，但 HRTF / reverb /
// Doppler / occlusion / DSP 链零命中」。衰减只回答「多远多响」；
// 玩家真正听得出来的空间感来自另外三件事：
//   · Doppler —— 谁在快速逼近 / 远离，音高立刻变（赛车 / 子弹 /
//     飞怪的最廉价沉浸感）；
//   · Occlusion —— 声源被墙挡住，高频先没（隔墙人声变闷）；
//   · Reverb —— 房间材质（大厅 / 走廊 / 洞穴）的尾巴。
//
// ------------------------------------------------------------
// 为什么是纯 CPU 数学层 + 逐样本处理（与 SdfFont 的同一条红线）
// ------------------------------------------------------------
// 本模块**不知道** voice / bus / WASAPI 的存在 —— 只给纯函数与
// 逐样本滤波器状态。理由：
//   ① 数值先可测：正弦波过链的输入输出断言（本文件 selftest），
//      不用开声卡；
//   ② 接线是 Mixer 的事（后续版本把三个处理级挂进 voice 求值），
//      接线错误不该让数学不可测。
//
// 口径
// ------------------------------------------------------------
// · Doppler：经典比率公式 pitch = (c + lr) / (c + ls)，c=343 m/s。
//   clamp 到 [0.5, 2.0]（超出人耳可用范围且避免离源静默的奇点）。
//   输出是「重采样比率」，Mixer 拿去做变速不变调的采样步进。
// · Occlusion：一阶低通（每样本 alpha 平滑）。occlusion∈[0,1]
//   → 截止从 20kHz 平滑滑到 400Hz。一阶对「变闷」这个目标够了，
//   不上 biquad（参数多一倍，可听差异小）。
// · Reverb：Schroeder（4 comb 并联 + 2 allpass 串联）。
//   60 帧/延迟线的经典结构，参数 = 简单房间预设。**逐样本、
//   有状态、确定性**（同输入序列 → 同输出序列，自检钉死）。
// ============================================================

#include <cstddef>
#include <vector>

namespace audio {

// ---- Doppler -------------------------------------------------

// 相对速度法：sourceVelAlong / listenerVelAlong 是「沿 source→listener
// 连线方向」的速度分量（m/s，靠近为正 —— 调用方用 dot() 投影）。
float dopplerRatio(float sourceVelAlong, float listenerVelAlong,
                   float speedOfSound = 343.0f);

// ---- Occlusion（一阶低通） -----------------------------------

class OcclusionFilter {
public:
    // occlusion ∈ [0,1]：0 = 无遮挡（直通），1 = 全遮挡。
    void setOcclusion(float occ);
    float occlusion() const { return m_occ; }
    // 逐样本。sampleRate 固定在构造时给（混合采样率会算错 alpha）。
    float process(float x);
    // 状态清零（复用实例前调）。
    void reset();

private:
    float m_occ = 0.0f;
    float m_y = 0.0f;
    float m_alpha = 1.0f;   // 通带系数（1 = 直通）
};

// ---- Reverb（Schroeder） -------------------------------------

struct ReverbParams {
    float roomScale = 1.0f;    // 延迟线长度倍率（小房间 0.6 / 大厅 1.4）
    float wet = 0.25f;         // 湿信号比例 [0,1]
    float damping = 0.3f;      // comb 高频阻尼 [0,1]
    int sampleRate = 48000;
};

class SchroederReverb {
public:
    explicit SchroederReverb(const ReverbParams& p);
    // 逐样本：干声进，湿干混合出。确定性：同输入序列 → 同输出序列。
    float process(float x);
    void reset();
    // 延迟线总长度（样本数）—— 给 Mixer 的缓冲预算用。
    std::size_t delaySamples() const;

private:
    struct Comb {
        std::vector<float> buf;
        std::size_t idx = 0;
        float feedback = 0.0f;
        float damp1 = 0.0f, damp2 = 0.0f;
        float store = 0.0f;
        float process(float x, float damping);
    };
    struct Allpass {
        std::vector<float> buf;
        std::size_t idx = 0;
        float process(float x);
    };
    ReverbParams m_params;
    Comb m_combs[4];
    Allpass m_allpasses[2];
};

// ---- 自检 ----------------------------------------------------

// 纯 CPU 自检。锚点 DSP-TEST <name> result=ok/fail，
// 结尾 DSP-TOTAL pass=%d fail=%d。
int runDspSelfTest();

} // namespace audio
