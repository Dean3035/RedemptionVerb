#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

#include "AudioGuardrails.h"
#include "IReverbEngine.h"
#include "ModernFDNEngine.h"

namespace redemption::dsp
{

// Multi-engine switcher container with Dual FDN Instance Slots (Slot A / Slot B):
// - Guarantees true 20 ms click-free raised-cosine crossfade even between FDN modes (e.g. room <-> hall)
//   without ever mutating delay-line lengths in-place during playback
// - pendingMode queue (never interrupts an ongoing crossfade; starts next 20 ms fade immediately after)
// - Bounded synchronous reset() (< 50 us) of outgoing engine before slot reuse
// - Unified per-mode loudness calibration gain table (`modeMakeupGainDb`)
// - Lock-free auto-unfreeze with rising-edge latch on mode change (sets atomic pendingFreezeReset)
class EngineSwitcher final
{
public:
    static constexpr double kCrossfadeSeconds = 0.020;

    void setEngines(IReverbEngine* plate,
                    ModernFDNEngine* fdnA,
                    ModernFDNEngine* fdnB,
                    IReverbEngine* shimmer = nullptr,
                    IReverbEngine* nonlin  = nullptr) noexcept
    {
        plateEngine   = plate;
        fdnSlotA      = fdnA;
        fdnSlotB      = fdnB;
        shimmerEngine = shimmer;
        nonlinEngine  = nonlin;
    }

    void setModeMakeupGainDb(int modeIndex, float db) noexcept
    {
        if (modeIndex >= 0 && modeIndex < kTotalModeSlots)
            modeMakeupGainDb[static_cast<size_t>(modeIndex)] = db;
    }

    [[nodiscard]] float getModeMakeupGainDb(int modeIndex) const noexcept
    {
        if (modeIndex >= 0 && modeIndex < kTotalModeSlots)
            return modeMakeupGainDb[static_cast<size_t>(modeIndex)];
        return 0.0f;
    }

    void prepare(double sampleRate, int maxSubBlockSize)
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        fadeLengthSamples = std::max(1, static_cast<int>(std::lround(sr * kCrossfadeSeconds)));

        if (plateEngine   != nullptr) plateEngine->prepare(sr, maxSubBlockSize);
        if (fdnSlotA      != nullptr) fdnSlotA->prepare(sr, maxSubBlockSize);
        if (fdnSlotB      != nullptr) fdnSlotB->prepare(sr, maxSubBlockSize);
        if (shimmerEngine != nullptr) shimmerEngine->prepare(sr, maxSubBlockSize);
        if (nonlinEngine  != nullptr) nonlinEngine->prepare(sr, maxSubBlockSize);

        reset();
    }

    void reset() noexcept
    {
        if (plateEngine   != nullptr) plateEngine->reset();
        if (fdnSlotA      != nullptr) fdnSlotA->reset();
        if (fdnSlotB      != nullptr) fdnSlotB->reset();
        if (shimmerEngine != nullptr) shimmerEngine->reset();
        if (nonlinEngine  != nullptr) nonlinEngine->reset();
        plateClean = fdnAClean = fdnBClean = shimmerClean = nonlinClean = true;

        activeMode     = 0;
        outgoingMode   = -1;
        pendingMode    = -1;
        activeEngine   = plateEngine;
        outgoingEngine = nullptr;
        fading         = false;
        fadePos        = 0;
        initialized    = false;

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

        // Snap cleanly to requested initial mode on first sub-block after prepare()/reset()
        if (! initialized)
        {
            initialized = true;
            activeMode = targetMode;
            activeEngine = acquireFreshEngineForMode(targetMode, nullptr);
            outgoingMode = -1;
            outgoingEngine = nullptr;
            fading = false;
            fadePos = 0;
        }
        else if (! fading)
        {
            if (targetMode != activeMode)
                beginCrossfadeTo(targetMode, incomingParams.freeze);
        }
        else
        {
            if (targetMode != activeMode)
                pendingMode = targetMode;
            else
                pendingMode = -1;
        }

        // Rising-edge latch for freeze after a mode switch, AND auto-clear freeze in Nonlin mode
        EngineParams effectiveParams = incomingParams;
        if (activeMode == static_cast<int>(ReverbMode::Nonlin))
        {
            if (incomingParams.freeze)
                pendingFreezeReset.store(true, std::memory_order_relaxed);
            effectiveParams.freeze = false;
        }
        else if (freezeRisingEdgeLatch)
        {
            if (! incomingParams.freeze)
                freezeRisingEdgeLatch = false;
            else
                effectiveParams.freeze = false;
        }

        if (activeEngine == nullptr)
        {
            for (int i = 0; i < numSamples; ++i)
                outL[i] = outR[i] = 0.0f;
            return;
        }

        const float gainActive = dbToLinear(modeMakeupGainDb[static_cast<size_t>(activeMode)]
                                            + activeEngine->getMakeupGainDb());

        if (! fading || outgoingEngine == nullptr || outgoingEngine == activeEngine)
        {
            markEngineDirty(activeEngine);
            activeEngine->processSubBlock(inL, inR, outL, outR, numSamples, effectiveParams);
            if (std::abs(gainActive - 1.0f) > 1.0e-5f)
            {
                for (int i = 0; i < numSamples; ++i)
                {
                    outL[i] *= gainActive;
                    outR[i] *= gainActive;
                }
            }
            return;
        }

        // Active 20 ms dual-slot crossfade
        const float gainOld = dbToLinear(modeMakeupGainDb[static_cast<size_t>(outgoingMode)]
                                         + outgoingEngine->getMakeupGainDb());

        markEngineDirty(activeEngine);
        markEngineDirty(outgoingEngine);
        activeEngine->processSubBlock(inL, inR, bufNewL.data(), bufNewR.data(), numSamples, effectiveParams);
        outgoingEngine->processSubBlock(inL, inR, bufOldL.data(), bufOldR.data(), numSamples, effectiveParams);

        const float invFade = 1.0f / static_cast<float>(fadeLengthSamples);
        for (int i = 0; i < numSamples; ++i)
        {
            const float t = std::min(1.0f, static_cast<float>(fadePos) * invFade);
            const float wNew = 0.5f - 0.5f * std::cos(3.14159265358979323846f * t);
            const float wOld = 1.0f - wNew;

            outL[i] = bufOldL[static_cast<size_t>(i)] * gainOld * wOld
                    + bufNewL[static_cast<size_t>(i)] * gainActive * wNew;
            outR[i] = bufOldR[static_cast<size_t>(i)] * gainOld * wOld
                    + bufNewR[static_cast<size_t>(i)] * gainActive * wNew;

            if (fadePos < fadeLengthSamples)
                ++fadePos;
        }

        if (fadePos >= fadeLengthSamples)
        {
            // O(1) bounded clear (< 1 us even at 192 kHz) of outgoing engine before slot reuse
            if (outgoingEngine != activeEngine)
                resetEngineIfDirty(outgoingEngine);

            outgoingEngine = nullptr;
            outgoingMode   = -1;
            fading         = false;
            fadePos        = 0;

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
    static inline float dbToLinear(float db) noexcept
    {
        return std::pow(10.0f, db * 0.05f);
    }

    void markEngineDirty(IReverbEngine* eng) noexcept
    {
        if (eng == plateEngine)        plateClean   = false;
        else if (eng == fdnSlotA)      fdnAClean    = false;
        else if (eng == fdnSlotB)      fdnBClean    = false;
        else if (eng == shimmerEngine) shimmerClean = false;
        else if (eng == nonlinEngine)  nonlinClean  = false;
    }

    void resetEngineIfDirty(IReverbEngine* eng) noexcept
    {
        if (eng == nullptr)
            return;
        if (eng == plateEngine)
        {
            if (! plateClean) { plateEngine->reset(); plateClean = true; }
        }
        else if (eng == fdnSlotA)
        {
            if (! fdnAClean) { fdnSlotA->reset(); fdnAClean = true; }
        }
        else if (eng == fdnSlotB)
        {
            if (! fdnBClean) { fdnSlotB->reset(); fdnBClean = true; }
        }
        else if (eng == shimmerEngine)
        {
            if (! shimmerClean) { shimmerEngine->reset(); shimmerClean = true; }
        }
        else if (eng == nonlinEngine)
        {
            if (! nonlinClean) { nonlinEngine->reset(); nonlinClean = true; }
        }
    }

    [[nodiscard]] IReverbEngine* acquireFreshEngineForMode(int targetMode, IReverbEngine* busyEngine) noexcept
    {
        if (targetMode == static_cast<int>(ReverbMode::Plate))
        {
            if (plateEngine != nullptr && plateEngine != busyEngine)
                resetEngineIfDirty(plateEngine);
            return plateEngine;
        }

        if (targetMode >= static_cast<int>(ReverbMode::Room)
            && targetMode <= static_cast<int>(ReverbMode::Space))
        {
            // Choose the idle FDN slot (Slot A or Slot B) so FDN-to-FDN crossfades never share buffers!
            ModernFDNEngine* chosen = (busyEngine == fdnSlotA) ? fdnSlotB : fdnSlotA;
            if (chosen != nullptr)
            {
                chosen->setSpacePreset(makeFdnSpacePreset(targetMode));
                resetEngineIfDirty(chosen);
            }
            return chosen;
        }

        if (targetMode == static_cast<int>(ReverbMode::Shimmer) && shimmerEngine != nullptr)
        {
            if (shimmerEngine != busyEngine)
                resetEngineIfDirty(shimmerEngine);
            return shimmerEngine;
        }

        if (targetMode == static_cast<int>(ReverbMode::Nonlin) && nonlinEngine != nullptr)
        {
            if (nonlinEngine != busyEngine)
                resetEngineIfDirty(nonlinEngine);
            return nonlinEngine;
        }

        return plateEngine;
    }

    void beginCrossfadeTo(int nextMode, bool currentlyFrozen) noexcept
    {
        if (currentlyFrozen)
        {
            freezeRisingEdgeLatch = true;
            pendingFreezeReset.store(true, std::memory_order_relaxed);
        }

        IReverbEngine* nextEng = acquireFreshEngineForMode(nextMode, activeEngine);
        outgoingEngine = activeEngine;
        outgoingMode   = activeMode;
        activeEngine   = nextEng;
        activeMode     = nextMode;
        fading         = (outgoingEngine != nullptr && activeEngine != nullptr && outgoingEngine != activeEngine);
        fadePos        = 0;
    }

    double sr = 48000.0;
    int fadeLengthSamples = 960;

    IReverbEngine*   plateEngine   = nullptr;
    ModernFDNEngine* fdnSlotA      = nullptr;
    ModernFDNEngine* fdnSlotB      = nullptr;
    IReverbEngine*   shimmerEngine = nullptr;
    IReverbEngine*   nonlinEngine  = nullptr;

    std::array<float, kTotalModeSlots> modeMakeupGainDb { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };

    std::array<float, kSubBlockSize> bufNewL {};
    std::array<float, kSubBlockSize> bufNewR {};
    std::array<float, kSubBlockSize> bufOldL {};
    std::array<float, kSubBlockSize> bufOldR {};

    int activeMode     = 0;
    int outgoingMode   = -1;
    int pendingMode    = -1;
    IReverbEngine* activeEngine   = nullptr;
    IReverbEngine* outgoingEngine = nullptr;
    bool fading      = false;
    bool initialized = false;
    int  fadePos     = 0;

    bool plateClean   = true;
    bool fdnAClean    = true;
    bool fdnBClean    = true;
    bool shimmerClean = true;
    bool nonlinClean  = true;

    bool freezeRisingEdgeLatch = false;
    std::atomic<bool> pendingFreezeReset { false };
};

} // namespace redemption::dsp
