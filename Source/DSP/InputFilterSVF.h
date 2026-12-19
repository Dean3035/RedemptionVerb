#pragma once

#include <algorithm>
#include <cmath>

namespace redemption::dsp
{

// 12 dB/oct (2nd-order Butterworth, Q = 1/sqrt(2)) TPT State Variable Filter (Cytomic)
// Unconditionally stable under fast cutoff sweeps; 15 ms exponential coefficient smoothing.
// Cleanly transparent at extreme endpoints (lowCut <= 20.5 Hz, highCut >= 19950 Hz).
class InputFilterSVF final
{
public:
    static constexpr double kPi = 3.14159265358979323846;
    static constexpr float  kButterworthK = 1.4142135623730951f; // 1 / Q = sqrt(2)

    void prepare(double sampleRate) noexcept
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        smoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(0.015 * sr));
        reset();
        initialized = false;
    }

    void reset() noexcept
    {
        hpIc1L = hpIc2L = hpIc1R = hpIc2R = 0.0f;
        lpIc1L = lpIc2L = lpIc1R = lpIc2R = 0.0f;
    }

    void setTargets(float lowCutHz, float highCutHz) noexcept
    {
        const float maxNyquistSafe = static_cast<float>(sr * 0.45);
        targetLowHz  = std::clamp(lowCutHz,  20.0f, std::min(1000.0f, maxNyquistSafe));
        targetHighHz = std::clamp(highCutHz, 1500.0f, std::min(20000.0f, maxNyquistSafe));

        if (! initialized)
        {
            currentLowHz  = targetLowHz;
            currentHighHz = targetHighHz;
            initialized   = true;
        }
    }

    void processSubBlock(float* chL, float* chR, int numSamples) noexcept
    {
        const bool hpActive = (targetLowHz > 20.5f) || (currentLowHz > 20.5f);
        const bool lpActive = (targetHighHz < 19950.0f) || (currentHighHz < 19950.0f);

        if (! hpActive && ! lpActive)
            return;

        const float invSr = 1.0f / static_cast<float>(sr);
        const float piF   = static_cast<float>(kPi);
        const float maxF  = static_cast<float>(sr * 0.45);

        for (int i = 0; i < numSamples; ++i)
        {
            currentLowHz  += smoothCoeff * (targetLowHz  - currentLowHz);
            currentHighHz += smoothCoeff * (targetHighHz - currentHighHz);

            float xL = chL[i];
            float xR = chR[i];

            if (hpActive)
            {
                const float g = std::tan(piF * std::min(currentLowHz, maxF) * invSr);
                const float a1 = 1.0f / (1.0f + g * (g + kButterworthK));
                const float a2 = g * a1;
                const float a3 = g * a2;

                // Left HPF
                {
                    const float v3 = xL - hpIc2L;
                    const float v1 = a1 * hpIc1L + a2 * v3;
                    const float v2 = hpIc2L + a2 * hpIc1L + a3 * v3;
                    hpIc1L = 2.0f * v1 - hpIc1L;
                    hpIc2L = 2.0f * v2 - hpIc2L;
                    xL = xL - kButterworthK * v1 - v2;
                }
                // Right HPF
                {
                    const float v3 = xR - hpIc2R;
                    const float v1 = a1 * hpIc1R + a2 * v3;
                    const float v2 = hpIc2R + a2 * hpIc1R + a3 * v3;
                    hpIc1R = 2.0f * v1 - hpIc1R;
                    hpIc2R = 2.0f * v2 - hpIc2R;
                    xR = xR - kButterworthK * v1 - v2;
                }
            }

            if (lpActive)
            {
                const float g = std::tan(piF * std::min(currentHighHz, maxF) * invSr);
                const float a1 = 1.0f / (1.0f + g * (g + kButterworthK));
                const float a2 = g * a1;
                const float a3 = g * a2;

                // Left LPF
                {
                    const float v3 = xL - lpIc2L;
                    const float v1 = a1 * lpIc1L + a2 * v3;
                    const float v2 = lpIc2L + a2 * lpIc1L + a3 * v3;
                    lpIc1L = 2.0f * v1 - lpIc1L;
                    lpIc2L = 2.0f * v2 - lpIc2L;
                    xL = v2;
                }
                // Right LPF
                {
                    const float v3 = xR - lpIc2R;
                    const float v1 = a1 * lpIc1R + a2 * v3;
                    const float v2 = lpIc2R + a2 * lpIc1R + a3 * v3;
                    lpIc1R = 2.0f * v1 - lpIc1R;
                    lpIc2R = 2.0f * v2 - lpIc2R;
                    xR = v2;
                }
            }

            chL[i] = xL;
            chR[i] = xR;
        }
    }

private:
    double sr = 48000.0;
    float smoothCoeff   = 0.0014f;
    float targetLowHz   = 140.0f;
    float targetHighHz  = 9500.0f;
    float currentLowHz  = 140.0f;
    float currentHighHz = 9500.0f;
    bool  initialized   = false;

    float hpIc1L = 0.0f, hpIc2L = 0.0f, hpIc1R = 0.0f, hpIc2R = 0.0f;
    float lpIc1L = 0.0f, lpIc2L = 0.0f, lpIc1R = 0.0f, lpIc2R = 0.0f;
};

} // namespace redemption::dsp
