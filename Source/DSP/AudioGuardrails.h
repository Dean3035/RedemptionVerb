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

// In v0.2 slots 0..5 (Plate + 5 FDN spaces) are active; v0.3 slots 6..7 safely fall back to 0.
inline constexpr int kMaxEnabledModeIndex = 5;

[[nodiscard]] inline int resolveSafeModeIndex(int rawIndex, int maxEnabledIndex = kMaxEnabledModeIndex) noexcept
{
    if (rawIndex < 0 || rawIndex >= kTotalModeSlots || rawIndex > maxEnabledIndex)
        return static_cast<int>(ReverbMode::Plate);
    return rawIndex;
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
