#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "AudioGuardrails.h"

namespace redemption::dsp
{

// Dual-tap click-free / pitch-free stereo pre-delay:
// - Pre-allocated 0..1000 ms circular buffer (no heap allocation in processBlock)
// - 9 BPM sync divisions up to 1/4 note (1000 ms @ 60 BPM, clamped to 1000 ms)
// - Offline / missing PlayHead defaults to 120 BPM
// - Changing delay length triggers a smooth 20 ms dual-tap crossfade (zero Doppler pitch shift)
class DualTapPreDelay final
{
public:
    static constexpr double kMaxDelaySeconds = 1.0;
    static constexpr double kFadeSeconds     = 0.020;

    static constexpr std::array<double, 9> kSyncBeatsAtQuarter {{
        0.0,     // 0: Free (ms)
        0.0625,  // 1: 1/64
        0.125,   // 2: 1/32
        0.25,    // 3: 1/16
        0.375,   // 4: 1/16D
        1.0 / 3.0, // 5: 1/8T
        0.5,     // 6: 1/8
        0.75,    // 7: 1/8D
        1.0      // 8: 1/4
    }};

    [[nodiscard]] static double computeTargetMs(float freeMs, int syncIndex, double bpm) noexcept
    {
        const double safeBpm = (std::isfinite(bpm) && bpm >= 20.0 && bpm <= 300.0) ? bpm : 120.0;
        if (syncIndex <= 0 || syncIndex >= static_cast<int>(kSyncBeatsAtQuarter.size()))
            return std::clamp(static_cast<double>(freeMs), 0.0, 1000.0);

        const double quarterMs = 60000.0 / safeBpm;
        const double syncedMs  = quarterMs * kSyncBeatsAtQuarter[static_cast<size_t>(syncIndex)];
        return std::clamp(syncedMs, 0.0, 1000.0);
    }

    void prepare(double sampleRate)
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        maxDelaySamples = static_cast<int>(std::ceil(sr * kMaxDelaySeconds));

        // Power-of-two ring buffer size strictly larger than maxDelaySamples + headroom
        int cap = 1;
        while (cap <= maxDelaySamples + 128)
            cap <<= 1;

        bufferSize = cap;
        mask = cap - 1;
        bufL.assign(static_cast<size_t>(bufferSize), 0.0f);
        bufR.assign(static_cast<size_t>(bufferSize), 0.0f);

        fadeLengthSamples = std::max(1, static_cast<int>(std::lround(sr * kFadeSeconds)));
        reset();
    }

    void reset() noexcept
    {
        std::fill(bufL.begin(), bufL.end(), 0.0f);
        std::fill(bufR.begin(), bufR.end(), 0.0f);
        writeIndex = 0;
        activeDelaySamples  = 0;
        targetDelaySamples  = 0;
        pendingDelaySamples = 0;
        fading = false;
        hasPending = false;
        fadePos = 0;
        initialized = false;
    }

    void setTargetDelayMs(double delayMs) noexcept
    {
        const int clampedSamples = std::clamp(
            static_cast<int>(std::lround((delayMs * 0.001) * sr)),
            0, maxDelaySamples);

        if (! initialized)
        {
            activeDelaySamples  = clampedSamples;
            targetDelaySamples  = clampedSamples;
            pendingDelaySamples = clampedSamples;
            fading = false;
            hasPending = false;
            fadePos = 0;
            initialized = true;
            return;
        }

        if (! fading)
        {
            if (clampedSamples != activeDelaySamples)
            {
                targetDelaySamples = clampedSamples;
                fading = true;
                fadePos = 0;
                hasPending = false;
            }
        }
        else
        {
            if (clampedSamples != targetDelaySamples)
            {
                pendingDelaySamples = clampedSamples;
                hasPending = true;
            }
            else
            {
                hasPending = false;
            }
        }
    }

    void processSubBlock(const float* inL, const float* inR,
                         float* outL, float* outR,
                         int numSamples) noexcept
    {
        if (bufferSize <= 0)
        {
            for (int i = 0; i < numSamples; ++i)
            {
                outL[i] = inL[i];
                outR[i] = inR[i];
            }
            return;
        }

        const float invFadeLen = 1.0f / static_cast<float>(fadeLengthSamples);

        for (int i = 0; i < numSamples; ++i)
        {
            bufL[static_cast<size_t>(writeIndex)] = inL[i];
            bufR[static_cast<size_t>(writeIndex)] = inR[i];

            const int readA = (writeIndex - activeDelaySamples) & mask;
            const float aL  = bufL[static_cast<size_t>(readA)];
            const float aR  = bufR[static_cast<size_t>(readA)];

            if (! fading)
            {
                outL[i] = aL;
                outR[i] = aR;
            }
            else
            {
                const int readB = (writeIndex - targetDelaySamples) & mask;
                const float bL  = bufL[static_cast<size_t>(readB)];
                const float bR  = bufR[static_cast<size_t>(readB)];

                // Smooth raised-cosine fade eliminates first-derivative corner clicks
                const float t = static_cast<float>(fadePos) * invFadeLen;
                const float wB = 0.5f - 0.5f * std::cos(3.14159265358979323846f * t);
                const float wA = 1.0f - wB;

                outL[i] = aL * wA + bL * wB;
                outR[i] = aR * wA + bR * wB;

                ++fadePos;
                if (fadePos >= fadeLengthSamples)
                {
                    activeDelaySamples = targetDelaySamples;
                    fadePos = 0;
                    if (hasPending && pendingDelaySamples != activeDelaySamples)
                    {
                        targetDelaySamples = pendingDelaySamples;
                        hasPending = false;
                        fading = true;
                    }
                    else
                    {
                        fading = false;
                        hasPending = false;
                    }
                }
            }

            writeIndex = (writeIndex + 1) & mask;
        }
    }

private:
    double sr = 48000.0;
    int maxDelaySamples = 48000;
    int bufferSize = 0;
    int mask = 0;
    std::vector<float> bufL;
    std::vector<float> bufR;

    int writeIndex = 0;
    int activeDelaySamples  = 0;
    int targetDelaySamples  = 0;
    int pendingDelaySamples = 0;
    int fadeLengthSamples   = 960;
    int fadePos             = 0;
    bool fading             = false;
    bool hasPending         = false;
    bool initialized        = false;
};

} // namespace redemption::dsp
