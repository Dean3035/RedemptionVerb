#pragma once

#include <algorithm>
#include <cmath>

namespace redemption::dsp
{

// M/S Stereo Width processor (0% .. 150%, 15 ms smoothing) + Real-time Stereo Phase Correlation (-1 .. +1).
// - width = 0%:   strict mono (wetL == wetR == mid, L-R diff < -90 dBFS)
// - width = 100%: transparent natural stereo
// - width = 150%: expanded wide stereo with gentle energy-safe compensation
class StereoWidthAndPhase final
{
public:
    void prepare(double sampleRate) noexcept
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        widthSmoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(0.015 * sr));
        corrSmoothCoeff  = 1.0f - std::exp(-1.0f / static_cast<float>(0.120 * sr));
        reset();
        initialized = false;
    }

    void reset() noexcept
    {
        covLR = 0.0f;
        powL  = 0.0f;
        powR  = 0.0f;
        lastCorrelation = 1.0f;
    }

    [[nodiscard]] float getCorrelation() const noexcept { return lastCorrelation; }

    void processSubBlock(float* wetL, float* wetR, int numSamples,
                         float widthPct, bool computeCorrelation) noexcept
    {
        const float targetW = std::clamp(widthPct * 0.01f, 0.0f, 1.5f);
        if (! initialized)
        {
            curWidth = targetW;
            initialized = true;
        }

        for (int i = 0; i < numSamples; ++i)
        {
            curWidth += widthSmoothCoeff * (targetW - curWidth);

            const float inL = wetL[i];
            const float inR = wetR[i];
            float outL = inL;
            float outR = inR;

            if (std::abs(curWidth - 1.0f) > 1.0e-5f)
            {
                const float mid  = 0.5f * (inL + inR);
                const float side = 0.5f * (inL - inR);

                if (curWidth <= 1.0e-5f && targetW <= 1.0e-5f)
                {
                    // Exact mono endpoint -> L - R == 0.0 (< -90 dBFS)
                    outL = mid;
                    outR = mid;
                }
                else
                {
                    const float normTrim = (curWidth > 1.0f)
                        ? (1.0f / std::sqrt(1.0f + 0.25f * (curWidth - 1.0f) * (curWidth - 1.0f)))
                        : 1.0f;
                    outL = (mid + side * curWidth) * normTrim;
                    outR = (mid - side * curWidth) * normTrim;
                }
            }

            wetL[i] = outL;
            wetR[i] = outR;

            if (computeCorrelation)
            {
                covLR += corrSmoothCoeff * (outL * outR - covLR);
                powL  += corrSmoothCoeff * (outL * outL - powL);
                powR  += corrSmoothCoeff * (outR * outR - powR);
            }
        }

        if (computeCorrelation)
        {
            const float denom = std::sqrt(std::max(0.0f, powL * powR));
            if (denom > 1.0e-10f)
                lastCorrelation = std::clamp(covLR / denom, -1.0f, 1.0f);
            else
                lastCorrelation = 1.0f;
        }
    }

private:
    double sr = 48000.0;
    float widthSmoothCoeff = 0.0014f;
    float corrSmoothCoeff  = 0.00017f;
    float curWidth = 1.0f;
    bool initialized = false;

    float covLR = 0.0f;
    float powL  = 0.0f;
    float powR  = 0.0f;
    float lastCorrelation = 1.0f;
};

} // namespace redemption::dsp
