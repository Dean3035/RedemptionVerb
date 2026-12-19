#pragma once

#include <cmath>

namespace redemption::dsp
{

// Fixed internal sub-block length to guarantee stack/member scratch safety
// regardless of host variable/oversized audio buffer lengths (e.g. 17..733+).
inline constexpr int kSubBlockSize = 64;

// Fixed 8-slot APVTS mode contract locked from Phase 0 through v1.0
// to preserve VST3 parameter automation normalized coordinates across versions.
inline constexpr int kTotalModeSlots = 8;

enum class ReverbMode : int
{
    Plate     = 0,
    Room      = 1,
    Chamber   = 2,
    Hall      = 3,
    Cathedral = 4,
    Space     = 5,
    Shimmer   = 6,
    Nonlin    = 7
};

// In v0.3 all 8 modes (Plate + 5 FDN + Shimmer + Nonlin) are enabled.
inline constexpr int kMaxEnabledModeIndex = 7;

[[nodiscard]] inline int resolveSafeModeIndex(int rawIndex, int maxEnabledIndex = kMaxEnabledModeIndex) noexcept
{
    if (rawIndex < 0 || rawIndex >= kTotalModeSlots || rawIndex > maxEnabledIndex)
        return static_cast<int>(ReverbMode::Plate);
    return rawIndex;
}

// Deterministic mapping between APVTS decay_sec (0.20..20.0 s, skew centre 2.50 s)
// and Nonlin gate duration (0.10..1.20 s) shared identically by DSP and UI.
[[nodiscard]] inline float computeNonlinGateSeconds(float decaySec) noexcept
{
    constexpr float kMinDecay = 0.20f;
    constexpr float kMaxDecay = 20.0f;
    constexpr float kSkew     = 0.3220015058f; // ln(0.5) / ln((2.50 - 0.20) / (20.0 - 0.20))

    const float clamped = decaySec < kMinDecay ? kMinDecay : (decaySec > kMaxDecay ? kMaxDecay : decaySec);
    const float prop    = (clamped - kMinDecay) / (kMaxDecay - kMinDecay);
    const float norm    = std::pow(prop, kSkew);
    return 0.10f + 1.10f * norm;
}

[[nodiscard]] inline float computeDecaySecForNonlinGate(float gateSec) noexcept
{
    constexpr float kMinDecay = 0.20f;
    constexpr float kMaxDecay = 20.0f;
    constexpr float kInvSkew  = 1.0f / 0.3220015058f;

    const float norm = (gateSec - 0.10f) / 1.10f;
    const float u    = norm < 0.0f ? 0.0f : (norm > 1.0f ? 1.0f : norm);
    return kMinDecay + (kMaxDecay - kMinDecay) * std::pow(u, kInvSkew);
}

// Piecewise +6 dBFS soft limiter:
// - Strictly y = x (zero distortion) for |x| <= 1.0 (<= 0 dBFS)
// - C1-smooth saturation 1.0 + tanh(|x| - 1.0) approaching +/-2.0 (+6.02 dBFS) for |x| > 1.0
// - Sanitizes NaN / Inf defensively to 0.0f
[[nodiscard]] inline float softClipPiecewise(float x) noexcept
{
    if (! std::isfinite(x))
        return 0.0f;

    const float absX = std::abs(x);
    if (absX <= 1.0f)
        return x;

    const float limited = 1.0f + std::tanh(absX - 1.0f);
    return x >= 0.0f ? limited : -limited;
}

} // namespace redemption::dsp
