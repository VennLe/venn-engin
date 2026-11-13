#include "audio/Dsp.h"
#include "core/Logger.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace audio {

// ---- Doppler -------------------------------------------------

float dopplerRatio(float sourceVelAlong, float listenerVelAlong,
                   float speedOfSound) {
    // 经典公式（沿连线投影版，两个速度都取「朝向对方」为正）：
    //   ratio = (c + v_listener) / (c - v_source)
    // 声源靠近 → 分母变小 → 声调变高；远离（v_source<0）→ 分母变大
    // → 声调变低。⚠ 2026-11-13 修过：早期写成 `c + sourceVelAlong`，
    // 与头注释「靠近分量使分母变小」正好相反，实测 34.3 m/s 靠近得到
    // 0.909（降调），自检三条同时红。
    const float c = std::max(1.0f, speedOfSound);
    const float denom = c - sourceVelAlong;
    const float numer = c + listenerVelAlong;
    const float raw = numer / std::max(1.0f, denom);
    return std::min(2.0f, std::max(0.5f, raw));
}

// ---- Occlusion -----------------------------------------------

void OcclusionFilter::setOcclusion(float occ) {
    m_occ = std::min(1.0f, std::max(0.0f, occ));
    // 截止频率：20kHz（无遮挡）→ 200Hz（全遮挡，隔墙人声那种闷）。
    // alpha = 一阶低通的通带系数：alpha = dt / (RC + dt)，
    // RC = 1 / (2π·fc)。采样率取 48kHz（引擎混音主率）。
    // ⚠ 早期全遮挡只到 400Hz，440Hz 测试音稳态仍有 0.72 幅度，
    //   「被墙挡住」听不出来；200Hz 时约 0.45，才符合口径。
    const float fc = 20000.0f - m_occ * 19800.0f;
    const float dt = 1.0f / 48000.0f;
    const float rc = 1.0f / (6.2831853f * std::max(20.0f, fc));
    m_alpha = dt / (rc + dt);
}

void OcclusionFilter::reset() { m_y = 0.0f; }

float OcclusionFilter::process(float x) {
    // 无遮挡必须**真直通**：fc=20kHz 时一阶低通的 alpha 只有 0.72，
    // 440Hz 仍有可测的衰减/相移，等于「没墙也闷」。这里直接旁路，
    // 同时把状态跟进，保证遮挡→无遮挡→遮挡切换不产生阶跃。
    if (m_occ <= 0.0f) {
        m_y = x;
        return x;
    }
    m_y += m_alpha * (x - m_y);
    return m_y;
}

// ---- Schroeder reverb ----------------------------------------

float SchroederReverb::Comb::process(float x, float damping) {
    const float y = buf[idx];
    store = y * (1.0f - damping) + store * damping;   // 低通阻尼
    const float feedback = store * this->feedback;
    buf[idx] = x + feedback;
    if (++idx >= buf.size()) idx = 0;
    return y;
}

float SchroederReverb::Allpass::process(float x) {
    const float delayed = buf[idx];
    const float y = -x + delayed;
    buf[idx] = x + delayed * 0.5f;
    if (++idx >= buf.size()) idx = 0;
    return y;
}

SchroederReverb::SchroederReverb(const ReverbParams& p)
    : m_params(p) {
    // Schroeder 1961 的经典延迟（44.1k 下毫秒数 × 采样率），按
    // roomScale 缩放。比例 29.7 / 37.1 / 41.1 / 43.7 ms 互质 ——
    // 这是「梳状染色最小」的原设计依据，不许改成一列整数比例。
    const float rate = static_cast<float>(p.sampleRate);
    const float combMs[4] = {29.7f, 37.1f, 41.1f, 43.7f};
    const float fb[4] = {0.84f, 0.83f, 0.82f, 0.81f};
    for (int i = 0; i < 4; ++i) {
        std::size_t len = static_cast<std::size_t>(
            combMs[i] * 0.001f * rate * p.roomScale);
        m_combs[i].buf.assign(std::max<std::size_t>(4, len), 0.0f);
        m_combs[i].feedback = fb[i];
        m_combs[i].damp1 = m_combs[i].damp2 = 0.0f;
        m_combs[i].store = 0.0f;
    }
    const float apMs[2] = {5.0f, 1.7f};
    for (int i = 0; i < 2; ++i) {
        std::size_t len = static_cast<std::size_t>(
            apMs[i] * 0.001f * rate * p.roomScale);
        m_allpasses[i].buf.assign(std::max<std::size_t>(4, len), 0.0f);
    }
}

void SchroederReverb::reset() {
    for (auto& c : m_combs) {
        std::fill(c.buf.begin(), c.buf.end(), 0.0f);
        c.idx = 0; c.store = 0.0f;
    }
    for (auto& a : m_allpasses) {
        std::fill(a.buf.begin(), a.buf.end(), 0.0f);
        a.idx = 0;
    }
}

std::size_t SchroederReverb::delaySamples() const {
    std::size_t total = 0;
    for (const auto& c : m_combs) total += c.buf.size();
    for (const auto& a : m_allpasses) total += a.buf.size();
    return total;
}

float SchroederReverb::process(float x) {
    // comb 并联求和
    float sum = 0.0f;
    for (auto& c : m_combs)
        sum += c.process(x, m_params.damping);
    sum *= 0.25f;                       // 归一（4 路）
    // allpass 串联（扩散感）
    float y = m_allpasses[0].process(sum);
    y = m_allpasses[1].process(y);
    // 湿干混合
    return x * (1.0f - m_params.wet) + y * m_params.wet;
}

// ------------------------------------------------------------ 自检

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* name, bool ok, const char* detail = "") {
    ++(ok ? g_pass : g_fail);
    std::printf("DSP-TEST %s result=%s %s\n", name,
                ok ? "ok" : "fail", detail);
}

// 一个确定性正弦发生器（同相位 → 同序列，给对拍用）
float sineAt(int i, float freq, float rate) {
    return std::sin(6.2831853f * freq * i / rate);
}

} // namespace

int runDspSelfTest() {
    g_pass = g_fail = 0;

    // ---- Doppler ----
    // ① 静止双方 → 恒 1.0
    check("doppler_static_is_one",
          std::fabs(dopplerRatio(0.0f, 0.0f) - 1.0f) < 1e-6f);
    // ② 声源以 34.3 m/s 靠近 → 比率 ≈ (343)/(343-34.3) = 1.111
    {
        const float r = dopplerRatio(34.3f, 0.0f);
        char d[64];
        std::snprintf(d, sizeof d, "ratio=%.4f", r);
        check("doppler_approach_pitch_up",
              r > 1.05f && r < 1.20f, d);
    }
    // ③ 声源远离 → 比率 < 1
    check("doppler_recede_pitch_down", dopplerRatio(-34.3f, 0.0f) < 0.95f);
    // ④ 超音速逼近 → clamp 上限 2.0（激波奇点保护）
    check("doppler_clamped_at_2x",
          dopplerRatio(1000.0f, 0.0f) == 2.0f);

    // ---- Occlusion ----
    // ⑤ occ=0：直通（输出 ≈ 输入，稳态幅度不衰减）
    {
        OcclusionFilter f;
        f.setOcclusion(0.0f);
        float y = 0.0f;
        for (int i = 0; i < 4800; ++i)   // 0.1 秒预热
            y = f.process(sineAt(i, 440.0f, 48000.0f));
        check("occlusion_zero_passthrough",
              std::fabs(y - sineAt(4799, 440.0f, 48000.0f)) < 1e-3f);
    }
    // ⑥ occ=1：440Hz 大部分被滤掉（稳态幅度显著小于 0.9 倍输入）
    {
        OcclusionFilter f;
        f.setOcclusion(1.0f);
        float peak = 0.0f;
        for (int i = 0; i < 48000; ++i) {   // 1 秒
            const float y = f.process(sineAt(i, 440.0f, 48000.0f));
            peak = std::max(peak, std::fabs(y));
        }
        char d[64];
        std::snprintf(d, sizeof d, "peak=%.4f", peak);
        check("occlusion_one_muffles", peak < 0.55f, d);
    }
    // ⑦ 确定性：同序列两遍输出逐位一致
    {
        OcclusionFilter a, b;
        a.setOcclusion(0.7f);
        b.setOcclusion(0.7f);
        bool same = true;
        for (int i = 0; i < 1000; ++i) {
            const float x = sineAt(i, 1000.0f, 48000.0f);
            if (a.process(x) != b.process(x)) { same = false; break; }
        }
        check("occlusion_deterministic", same);
    }

    // ---- Reverb ----
    // ⑧ 干=1（wet=0）时逐位直通
    {
        ReverbParams p;
        p.wet = 0.0f;
        SchroederReverb r(p);
        bool same = true;
        for (int i = 0; i < 200; ++i) {
            const float x = sineAt(i, 440.0f, 48000.0f);
            if (std::fabs(r.process(x) - x) > 1e-6f) { same = false; break; }
        }
        check("reverb_dry_passthrough", same);
    }
    // ⑨ 湿>0 时能量守恒的「合理带」：输出 RMS 在 [0.3, 2.0] 倍输入内
    //   （不是物理断言，是「没炸没哑」的护栏）
    {
        ReverbParams p;
        p.wet = 0.3f;
        SchroederReverb r(p);
        double in2 = 0.0, out2 = 0.0;
        for (int i = 0; i < 48000; ++i) {
            const float x = sineAt(i, 440.0f, 48000.0f);
            const float y = r.process(x);
            in2 += double(x) * x;
            out2 += double(y) * y;
        }
        const double ratio = std::sqrt(out2 / std::max(1e-12, in2));
        char d[64];
        std::snprintf(d, sizeof d, "rms_ratio=%.3f", ratio);
        check("reverb_energy_sane", ratio > 0.3 && ratio < 2.0, d);
    }
    // ⑩ 确定性：同序列两遍输出逐位一致（状态滤波器的红线）
    {
        ReverbParams p;
        p.wet = 0.25f;
        SchroederReverb a(p), b(p);
        bool same = true;
        for (int i = 0; i < 4000; ++i) {
            const float x = sineAt(i, 300.0f, 48000.0f);
            if (a.process(x) != b.process(x)) { same = false; break; }
        }
        check("reverb_deterministic", same);
    }
    // ⑪ 大房间延迟线更长（roomScale 语义正确）
    {
        ReverbParams small, big;
        small.roomScale = 0.6f;
        big.roomScale = 1.4f;
        SchroederReverb rs(small), rb(big);
        char d[64];
        std::snprintf(d, sizeof d, "small=%zu big=%zu",
                      rs.delaySamples(), rb.delaySamples());
        check("reverb_roomscale_grows_delay",
              rb.delaySamples() > rs.delaySamples() * 2, d);
    }

    std::printf("DSP-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

} // namespace audio
