#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include <juce_core/juce_core.h>

namespace redemption::dsp
{

// Lock-free Single-Producer / Single-Consumer audio-to-UI ring buffer backed by juce::AbstractFifo.
// Strictly gated by processor's `editorVisible`: when editor is closed/hidden, audio thread
// skips push() completely -> ZERO FIFO overhead when window is not visible.
class LockFreeSpectrumFifo final
{
public:
    static constexpr int kCapacity = 8192;

    LockFreeSpectrumFifo() : fifo(kCapacity), dryRing(static_cast<size_t>(kCapacity), 0.0f), wetRing(static_cast<size_t>(kCapacity), 0.0f) {}

    void reset() noexcept
    {
        fifo.reset();
        std::fill(dryRing.begin(), dryRing.end(), 0.0f);
        std::fill(wetRing.begin(), wetRing.end(), 0.0f);
    }

    // Audio thread ONLY (wait-free, lock-free, zero allocation)
    void pushMonoSummed(const float* dryL, const float* dryR,
                        const float* wetL, const float* wetR,
                        int numSamples) noexcept
    {
        const auto scope = fifo.write(numSamples);
        for (int i = 0; i < scope.blockSize1; ++i)
        {
            const size_t dst = static_cast<size_t>(scope.startIndex1 + i);
            dryRing[dst] = 0.5f * (dryL[i] + dryR[i]);
            wetRing[dst] = 0.5f * (wetL[i] + wetR[i]);
        }
        for (int i = 0; i < scope.blockSize2; ++i)
        {
            const int src = scope.blockSize1 + i;
            const size_t dst = static_cast<size_t>(scope.startIndex2 + i);
            dryRing[dst] = 0.5f * (dryL[src] + dryR[src]);
            wetRing[dst] = 0.5f * (wetL[src] + wetR[src]);
        }
        totalPushedSamples.fetch_add(static_cast<std::uint64_t>(scope.blockSize1 + scope.blockSize2),
                                     std::memory_order_relaxed);
    }

    // UI thread ONLY: drain up to maxSamples into caller arrays; returns samples drained.
    [[nodiscard]] int popSamples(float* outDry, float* outWet, int maxSamples) noexcept
    {
        const int avail = fifo.getNumReady();
        const int toRead = std::min(avail, maxSamples);
        if (toRead <= 0)
            return 0;

        const auto scope = fifo.read(toRead);
        for (int i = 0; i < scope.blockSize1; ++i)
        {
            const size_t src = static_cast<size_t>(scope.startIndex1 + i);
            outDry[i] = dryRing[src];
            outWet[i] = wetRing[src];
        }
        for (int i = 0; i < scope.blockSize2; ++i)
        {
            const size_t src = static_cast<size_t>(scope.startIndex2 + i);
            outDry[scope.blockSize1 + i] = dryRing[src];
            outWet[scope.blockSize1 + i] = wetRing[src];
        }
        return scope.blockSize1 + scope.blockSize2;
    }

    [[nodiscard]] std::uint64_t getTotalPushedSamples() const noexcept
    {
        return totalPushedSamples.load(std::memory_order_relaxed);
    }

private:
    juce::AbstractFifo fifo;
    std::vector<float> dryRing;
    std::vector<float> wetRing;
    std::atomic<std::uint64_t> totalPushedSamples { 0 };
};

} // namespace redemption::dsp
