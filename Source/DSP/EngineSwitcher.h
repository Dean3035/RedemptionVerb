#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

#include "AudioGuardrails.h"
#include "IReverbEngine.h"

namespace redemption::dsp
{

// Multi-engine switcher container with:
// - 20 ms click-free raised-cosine crossfade between active & outgoing engine slots
// - pendingMode queue (never interrupts an ongoing crossfade; starts next 20 ms fade immediately after)
// - Bounded synchronous reset() (< 50 us) of outgoing engine before slot reuse
// - Lock-free auto-unfreeze with rising-edge latch on mode change (sets atomic pendingFreezeReset
//   for Processor-side Timer to clear APVTS freeze parameter without blocking processBlock)
class EngineSwitcher final
{
public:
    static constexpr double kCrossfadeSeconds = 0.020;

    void registerEngineForMode(int modeIndex, IReverbEngine* engine) noexcept
    {
        if (modeIndex >= 0 && modeIndex < kTotalModeSlots)
            modeToEngine[static_cast<size_t>(modeIndex)] = engine;
    }

    void prepare(double sampleRate, int maxSubBlockSize)
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        fadeLengthSamples = std::max(1, static_cast<int>(std::lround(sr * kCrossfadeSeconds)));

        // Prepare each unique registered engine instance once
        std::array<IReverbEngine*, kTotalModeSlots> prepared {};
        int preparedCount = 0;
        for (auto* eng : modeToEngine)
        {
            if (eng == nullptr)
                continue;
            bool seen = false;
            for (int i = 0; i < preparedCount; ++i)
                if (prepared[static_cast<size_t>(i)] == eng) { seen = true; break; }
            if (! seen)
            {
                eng->prepare(sr, maxSubBlockSize);
                prepared[static_cast<size_t>(preparedCount++)] = eng;
            }
        }

        reset();
    }

    void reset() noexcept
    {
        std::array<IReverbEngine*, kTotalModeSlots> cleared {};
        int clearedCount = 0;
        for (auto* eng : modeToEngine)
        {
            if (eng == nullptr)
                continue;
            bool seen = false;
            for (int i = 0; i < clearedCount; ++i)
                if (cleared[static_cast<size_t>(i)] == eng) { seen = true; break; }
            if (! seen)
            {
                eng->reset();
                cleared[static_cast<size_t>(clearedCount++)] = eng;
            }
        }

        activeMode   = 0;
        outgoingMode = -1;
        pendingMode  = -1;
        fading       = false;
        fadePos      = 0;
        freezeRisingEdgeLatch = false;
        pendingFreezeReset.store(false, std::memory_order_relaxed);
    }

    [[nodiscard]] bool consumePendingFreezeReset() noexcept
    {
        return pendingFreezeReset.exchange(false, std::memory_order_relaxed);
    }

    [[nodiscard]] int getActiveModeIndex() const noexcept { return activeMode; }

    void processSubBlock(int requestedSafeMode,
                         const float* inL, const float* inR,
                         float* outL, float* outR,
                         int numSamples,
                         const EngineParams& incomingParams) noexcept
    {
        const int targetMode = std::clamp(requestedSafeMode, 0, kTotalModeSlots - 1);

        // Handle mode transition request + pendingMode queue
        if (! fading)
        {
            if (targetMode != activeMode)
                beginCrossfadeTo(targetMode, incomingParams.freeze);
        }
        else
        {
            if (targetMode != activeMode)
                pendingMode = targetMode;
        }

        // Rising-edge latch for freeze after a mode switch:
        // Ignore stale freeze==true until audio thread observes freeze==false from APVTS reset.
        EngineParams effectiveParams = incomingParams;
        if (freezeRisingEdgeLatch)
        {
            if (! incomingParams.freeze)
                freezeRisingEdgeLatch = false;
            else
                effectiveParams.freeze = false;
        }

        IReverbEngine* activeEng = modeToEngine[static_cast<size_t>(activeMode)];
        if (activeEng == nullptr)
        {
            for (int i = 0; i < numSamples; ++i)
            {
                outL[i] = 0.0f;
                outR[i] = 0.0f;
            }
            return;
        }

        if (! fading || outgoingMode < 0 || modeToEngine[static_cast<size_t>(outgoingMode)] == nullptr
            || modeToEngine[static_cast<size_t>(outgoingMode)] == activeEng)
        {
            activeEng->processSubBlock(inL, inR, outL, outR, numSamples, effectiveParams);
            const float gain = std::pow(10.0f, activeEng->getMakeupGainDb() / 20.0f);
            if (std::abs(gain - 1.0f) > 1.0e-5f)
            {
                for (int i = 0; i < numSamples; ++i)
                {
                    outL[i] *= gain;
                    outR[i] *= gain;
                }
            }
            return;
        }

        // Active 20 ms dual-engine crossfade
        IReverbEngine* outEng = modeToEngine[static_cast<size_t>(outgoingMode)];
        activeEng->processSubBlock(inL, inR, bufNewL.data(), bufNewR.data(), numSamples, effectiveParams);
        outEng->processSubBlock(inL, inR, bufOldL.data(), bufOldR.data(), numSamples, effectiveParams);

        const float gainNew = std::pow(10.0f, activeEng->getMakeupGainDb() / 20.0f);
        const float gainOld = std::pow(10.0f, outEng->getMakeupGainDb() / 20.0f);
        const float invFade = 1.0f / static_cast<float>(fadeLengthSamples);

        for (int i = 0; i < numSamples; ++i)
        {
            const float t = std::min(1.0f, static_cast<float>(fadePos) * invFade);
            const float wNew = 0.5f - 0.5f * std::cos(3.14159265358979323846f * t);
            const float wOld = 1.0f - wNew;

            outL[i] = bufOldL[static_cast<size_t>(i)] * gainOld * wOld
                    + bufNewL[static_cast<size_t>(i)] * gainNew * wNew;
            outR[i] = bufOldR[static_cast<size_t>(i)] * gainOld * wOld
                    + bufNewR[static_cast<size_t>(i)] * gainNew * wNew;

            if (fadePos < fadeLengthSamples)
                ++fadePos;
        }

        if (fadePos >= fadeLengthSamples)
        {
            // Synchronously zero outgoing engine within bounded < 50 us budget before reuse
            if (outEng != activeEng)
                outEng->reset();

            outgoingMode = -1;
            fading = false;
            fadePos = 0;

            if (pendingMode >= 0 && pendingMode != activeMode)
            {
                const int nextMode = pendingMode;
                pendingMode = -1;
                beginCrossfadeTo(nextMode, effectiveParams.freeze);
            }
            else
            {
                pendingMode = -1;
            }
        }
    }

private:
    void beginCrossfadeTo(int nextMode, bool currentlyFrozen) noexcept
    {
        if (currentlyFrozen)
        {
            freezeRisingEdgeLatch = true;
            pendingFreezeReset.store(true, std::memory_order_relaxed);
        }

        IReverbEngine* nextEng = modeToEngine[static_cast<size_t>(nextMode)];
        IReverbEngine* prevEng = modeToEngine[static_cast<size_t>(activeMode)];
        if (nextEng != nullptr && nextEng != prevEng)
            nextEng->reset();

        outgoingMode = activeMode;
        activeMode   = nextMode;
        fading       = (nextEng != prevEng);
        fadePos      = 0;
    }

    double sr = 48000.0;
    int fadeLengthSamples = 960;

    std::array<IReverbEngine*, kTotalModeSlots> modeToEngine {};
    std::array<float, kSubBlockSize> bufNewL {};
    std::array<float, kSubBlockSize> bufNewR {};
    std::array<float, kSubBlockSize> bufOldL {};
    std::array<float, kSubBlockSize> bufOldR {};

    int activeMode   = 0;
    int outgoingMode = -1;
    int pendingMode  = -1;
    bool fading      = false;
    int fadePos      = 0;

    bool freezeRisingEdgeLatch = false;
    std::atomic<bool> pendingFreezeReset { false };
};

} // namespace redemption::dsp
