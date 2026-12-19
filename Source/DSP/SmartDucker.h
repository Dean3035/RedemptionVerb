#pragma once

#include <algorithm>
#include <cmath>

namespace redemption::dsp
{

// SmartDucker (exact transfer function from design.md Section 3 & RV-DSP-06):
// - Mono dry sum instantaneous abs -> dB: dryDb = 20 * log10(max(|dryMono|, 1e-6))
// - Threshold = -36 dBFS, full attenuation point = -12 dBFS, max GR = duckingNorm * 18.0 dB
// - STRICTLY single-stage 1st-order smoothing directly in dB domain:
//   Attack = 8 ms, Release = 80 ms -> 250 ms after silence onset, residual GR = GR0 * exp(-250/80) ~ 0.63 dB!
class SmartDucker final
{
public:
    static constexpr float kThresholdDb   = -36.0f;
    static constexpr float kRangeDb       = 24.0f; // -36 dBFS .. -12 dBFS
    static constexpr float kMaxReduction  = 18.0f;
    static constexpr float kAttackSec     = 0.008f;
    static constexpr float kReleaseSec    = 0.080f;

    void prepare(double sampleRate) noexcept
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        attackCoeff  = 1.0f - std::exp(-1.0f / static_cast<float>(kAttackSec  * sr));
        releaseCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(kReleaseSec * sr));
        reset();
    }

    void reset() noexcept
    {
        grDb = 0.0f;
    }

    [[nodiscard]] float getCurrentGrDb() const noexcept { return grDb; }

    void processSubBlock(const float* dryL, const float* dryR,
                         float* wetL, float* wetR,
                         int numSamples,
                         float duckingNorm) noexcept
    {
        const float amount = std::clamp(duckingNorm, 0.0f, 1.0f);
        if (amount <= 1.0e-5f && grDb <= 1.0e-4f)
        {
            grDb = 0.0f;
            return;
        }

        const float maxGr = amount * kMaxReduction;

        for (int i = 0; i < numSamples; ++i)
        {
            const float dryMono = 0.5f * (dryL[i] + dryR[i]);
            const float absDry  = std::max(std::abs(dryMono), 1.0e-6f);
            const float dryDb   = 20.0f * std::log10(absDry);

            const float normOver = std::clamp((dryDb - kThresholdDb) / kRangeDb, 0.0f, 1.0f);
            const float targetGr = normOver * maxGr;

            const float coeff = (targetGr > grDb) ? attackCoeff : releaseCoeff;
            grDb += coeff * (targetGr - grDb);

            const float linearGain = std::pow(10.0f, -grDb / 20.0f);
            wetL[i] *= linearGain;
            wetR[i] *= linearGain;
        }
    }

private:
    double sr = 48000.0;
    float attackCoeff  = 0.0026f;
    float releaseCoeff = 0.00026f;
    float grDb         = 0.0f;
};

} // namespace redemption::dsp
