#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace redemption::dsp
{

// Selectable 12 / 24 / 36 dB/oct (2nd / 4th / 6th-order flat-passband Butterworth)
// TPT State Variable Filter (Cytomic) for Reverb Input Low-Cut & High-Cut.
// - Unconditionally stable under fast cutoff sweeps (15 ms exponential cutoff smoothing).
// - Click-free 15 ms raised-cosine crossfade whenever slope changes between 12 / 24 / 36 dB/oct.
// - Cleanly transparent at extreme endpoints (lowCut <= 20.5 Hz, highCut >= 19950 Hz).
class InputFilterSVF final
{
public:
    static constexpr double kPi = 3.14159265358979323846;

    // Exact Butterworth damping factors k = 1 / Q = 2 * cos((2m + 1) * pi / (2 * N))
    static constexpr float kButter2[1] = {
        1.4142135623730951f // Q = 0.70710678
    };
    static constexpr float kButter4[2] = {
        1.8477590650225735f, // Q1 = 0.54119610
        0.7653668647301795f  // Q2 = 1.30656296
    };
    static constexpr float kButter6[3] = {
        1.9318516525781366f, // Q1 = 0.51763809
        1.4142135623730951f, // Q2 = 0.70710678
        0.5176380902050415f  // Q3 = 1.93185165
    };

    void prepare(double sampleRate) noexcept
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        smoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(0.015 * sr));
        slopeFadeLength = std::max(1, static_cast<int>(std::lround(0.015 * sr)));
        bypassFadeStep  = 1.0f / static_cast<float>(slopeFadeLength);
        reset();
        initialized = false;
    }

    void reset() noexcept
    {
        hpBank.reset();
        lpBank.reset();
        hpActiveMix = 0.0f;
        lpActiveMix = 0.0f;
        hpTargetActive = false;
        lpTargetActive = false;
    }

    void setTargets(float lowCutHz, float highCutHz, int lowSlopeIdx = 0, int highSlopeIdx = 0) noexcept
    {
        // Evaluate endpoint bypass BEFORE Nyquist clamping so 20 kHz passes through cleanly at 44.1 kHz too!
        hpTargetActive = (lowCutHz > 20.5f);
        lpTargetActive = (highCutHz < 19950.0f);

        const float maxNyquistSafe = static_cast<float>(sr * 0.45);
        targetLowHz  = std::clamp(lowCutHz,  20.0f, std::min(1000.0f, maxNyquistSafe));
        targetHighHz = std::clamp(highCutHz, 1500.0f, std::min(20000.0f, maxNyquistSafe));

        const int safeLoSlope = std::clamp(lowSlopeIdx,  0, 2);
        const int safeHiSlope = std::clamp(highSlopeIdx, 0, 2);

        if (! initialized)
        {
            currentLowHz  = targetLowHz;
            currentHighHz = targetHighHz;
            hpActiveMix   = hpTargetActive ? 1.0f : 0.0f;
            lpActiveMix   = lpTargetActive ? 1.0f : 0.0f;
            hpBank.snapSlope(safeLoSlope);
            lpBank.snapSlope(safeHiSlope);
            initialized   = true;
        }
        else
        {
            hpBank.setSlope(safeLoSlope, slopeFadeLength);
            lpBank.setSlope(safeHiSlope, slopeFadeLength);
        }
    }

    void processSubBlock(float* chL, float* chR, int numSamples) noexcept
    {
        const bool hpNeedsWork = hpTargetActive || (hpActiveMix > 0.0f);
        const bool lpNeedsWork = lpTargetActive || (lpActiveMix > 0.0f);

        if (! hpNeedsWork && ! lpNeedsWork)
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

            if (hpNeedsWork)
            {
                const float prevMix = hpActiveMix;
                hpActiveMix = hpTargetActive
                    ? std::min(1.0f, hpActiveMix + bypassFadeStep)
                    : std::max(0.0f, hpActiveMix - bypassFadeStep);

                if (hpActiveMix > 0.0f)
                {
                    if (prevMix <= 0.0f)
                        hpBank.resetStatesKeepingSlope();

                    const float g = std::tan(piF * std::min(currentLowHz, maxF) * invSr);
                    if (hpActiveMix >= 1.0f)
                    {
                        hpBank.processSample<true>(g, xL, xR);
                    }
                    else
                    {
                        float fL = xL, fR = xR;
                        hpBank.processSample<true>(g, fL, fR);
                        const float w = 0.5f - 0.5f * std::cos(piF * hpActiveMix);
                        xL = xL * (1.0f - w) + fL * w;
                        xR = xR * (1.0f - w) + fR * w;
                    }
                }
                else if (prevMix > 0.0f)
                {
                    // Fully faded out -> clear integrators so next re-entry has zero stale residual
                    hpBank.resetStatesKeepingSlope();
                }
            }

            if (lpNeedsWork)
            {
                const float prevMix = lpActiveMix;
                lpActiveMix = lpTargetActive
                    ? std::min(1.0f, lpActiveMix + bypassFadeStep)
                    : std::max(0.0f, lpActiveMix - bypassFadeStep);

                if (lpActiveMix > 0.0f)
                {
                    if (prevMix <= 0.0f)
                        lpBank.resetStatesKeepingSlope();

                    const float g = std::tan(piF * std::min(currentHighHz, maxF) * invSr);
                    if (lpActiveMix >= 1.0f)
                    {
                        lpBank.processSample<false>(g, xL, xR);
                    }
                    else
                    {
                        float fL = xL, fR = xR;
                        lpBank.processSample<false>(g, fL, fR);
                        const float w = 0.5f - 0.5f * std::cos(piF * lpActiveMix);
                        xL = xL * (1.0f - w) + fL * w;
                        xR = xR * (1.0f - w) + fR * w;
                    }
                }
                else if (prevMix > 0.0f)
                {
                    lpBank.resetStatesKeepingSlope();
                }
            }

            chL[i] = xL;
            chR[i] = xR;
        }
    }

private:
    struct SvfStage
    {
        float ic1L = 0.0f, ic2L = 0.0f;
        float ic1R = 0.0f, ic2R = 0.0f;

        void reset() noexcept
        {
            ic1L = ic2L = ic1R = ic2R = 0.0f;
        }

        template <bool IsHighPass>
        inline void process(float g, float k, float& xL, float& xR) noexcept
        {
            const float a1 = 1.0f / (1.0f + g * (g + k));
            const float a2 = g * a1;
            const float a3 = g * a2;

            {
                const float v3 = xL - ic2L;
                const float v1 = a1 * ic1L + a2 * v3;
                const float v2 = ic2L + a2 * ic1L + a3 * v3;
                ic1L = 2.0f * v1 - ic1L;
                ic2L = 2.0f * v2 - ic2L;
                xL = IsHighPass ? (xL - k * v1 - v2) : v2;
            }
            {
                const float v3 = xR - ic2R;
                const float v1 = a1 * ic1R + a2 * v3;
                const float v2 = ic2R + a2 * ic1R + a3 * v3;
                ic1R = 2.0f * v1 - ic1R;
                ic2R = 2.0f * v2 - ic2R;
                xR = IsHighPass ? (xR - k * v1 - v2) : v2;
            }
        }
    };

    struct ButterworthSlopeBank
    {
        std::array<SvfStage, 1> chain12 {};
        std::array<SvfStage, 2> chain24 {};
        std::array<SvfStage, 3> chain36 {};

        int activeSlope   = 0;
        int outgoingSlope = -1;
        int pendingSlope  = -1;
        int fadePos       = 0;
        int fadeLen       = 720;
        bool fading       = false;

        void resetStatesKeepingSlope() noexcept
        {
            resetChain(0);
            resetChain(1);
            resetChain(2);
            outgoingSlope = -1;
            pendingSlope  = -1;
            fadePos       = 0;
            fading        = false;
        }

        void reset() noexcept
        {
            resetStatesKeepingSlope();
        }

        void resetChain(int slopeIdx) noexcept
        {
            if (slopeIdx == 0)
            {
                chain12[0].reset();
            }
            else if (slopeIdx == 1)
            {
                for (auto& s : chain24) s.reset();
            }
            else if (slopeIdx == 2)
            {
                for (auto& s : chain36) s.reset();
            }
        }

        void snapSlope(int slopeIdx) noexcept
        {
            activeSlope   = std::clamp(slopeIdx, 0, 2);
            outgoingSlope = -1;
            pendingSlope  = -1;
            fadePos       = 0;
            fading        = false;
            reset();
        }

        void setSlope(int targetSlope, int crossfadeSamples) noexcept
        {
            fadeLen = std::max(1, crossfadeSamples);
            if (! fading)
            {
                if (targetSlope != activeSlope)
                {
                    outgoingSlope = activeSlope;
                    activeSlope   = targetSlope;
                    resetChain(activeSlope);
                    fadePos       = 0;
                    fading        = true;
                }
            }
            else if (targetSlope != activeSlope)
            {
                pendingSlope = targetSlope;
            }
            else
            {
                pendingSlope = -1;
            }
        }

        template <bool IsHighPass>
        inline void runChain(int slopeIdx, float g, float& xL, float& xR) noexcept
        {
            if (slopeIdx == 0)
            {
                chain12[0].process<IsHighPass>(g, kButter2[0], xL, xR);
            }
            else if (slopeIdx == 1)
            {
                chain24[0].process<IsHighPass>(g, kButter4[0], xL, xR);
                chain24[1].process<IsHighPass>(g, kButter4[1], xL, xR);
            }
            else
            {
                chain36[0].process<IsHighPass>(g, kButter6[0], xL, xR);
                chain36[1].process<IsHighPass>(g, kButter6[1], xL, xR);
                chain36[2].process<IsHighPass>(g, kButter6[2], xL, xR);
            }
        }

        template <bool IsHighPass>
        inline void processSample(float g, float& xL, float& xR) noexcept
        {
            if (! fading || outgoingSlope < 0)
            {
                runChain<IsHighPass>(activeSlope, g, xL, xR);
                return;
            }

            float oldL = xL, oldR = xR;
            float newL = xL, newR = xR;
            runChain<IsHighPass>(outgoingSlope, g, oldL, oldR);
            runChain<IsHighPass>(activeSlope,   g, newL, newR);

            const float t = std::min(1.0f, static_cast<float>(fadePos) / static_cast<float>(fadeLen));
            const float wNew = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * t);
            const float wOld = 1.0f - wNew;

            xL = oldL * wOld + newL * wNew;
            xR = oldR * wOld + newR * wNew;

            if (++fadePos >= fadeLen)
            {
                resetChain(outgoingSlope);
                outgoingSlope = -1;
                fading        = false;
                fadePos       = 0;

                if (pendingSlope >= 0 && pendingSlope != activeSlope)
                {
                    const int nextSlope = pendingSlope;
                    pendingSlope = -1;
                    setSlope(nextSlope, fadeLen);
                }
                else
                {
                    pendingSlope = -1;
                }
            }
        }
    };

    double sr = 48000.0;
    float smoothCoeff    = 0.0014f;
    int   slopeFadeLength = 720;
    float bypassFadeStep = 1.0f / 720.0f;

    float targetLowHz    = 140.0f;
    float targetHighHz   = 9500.0f;
    float currentLowHz   = 140.0f;
    float currentHighHz  = 9500.0f;
    bool  hpTargetActive = true;
    bool  lpTargetActive = true;
    float hpActiveMix    = 1.0f;
    float lpActiveMix    = 1.0f;
    bool  initialized    = false;

    ButterworthSlopeBank hpBank;
    ButterworthSlopeBank lpBank;
};

} // namespace redemption::dsp
