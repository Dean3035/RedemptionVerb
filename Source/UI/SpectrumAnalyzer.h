#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

#include "../DSP/SpectrumFifo.h"

namespace redemption::ui
{

// UI-thread-only 2048-point radix-2 FFT spectrum analyzer consuming from LockFreeSpectrumFifo.
// Produces smoothed log-frequency magnitude curves (-72 dB .. 0 dB) for Dry and Wet signals.
class LiveSpectrumAnalyzer final
{
public:
    static constexpr int kFftOrder   = 11;
    static constexpr int kFftSize    = 1 << kFftOrder; // 2048
    static constexpr int kHalfBins   = kFftSize / 2;
    static constexpr int kDisplayPts = 128;

    LiveSpectrumAnalyzer()
    {
        constexpr double kTwoPi = 6.28318530717958647692;
        for (int i = 0; i < kFftSize; ++i)
            hannWindow[static_cast<size_t>(i)] = static_cast<float>(0.5 * (1.0 - std::cos(kTwoPi * i / (kFftSize - 1))));

        // Precompute bit-reversal indices
        for (int i = 0; i < kFftSize; ++i)
        {
            int x = i;
            int rev = 0;
            for (int b = 0; b < kFftOrder; ++b)
            {
                rev = (rev << 1) | (x & 1);
                x >>= 1;
            }
            bitRev[static_cast<size_t>(i)] = rev;
        }

        reset();
    }

    void reset() noexcept
    {
        dryHistory.fill(0.0f);
        wetHistory.fill(0.0f);
        drySmoothedDb.fill(-72.0f);
        wetSmoothedDb.fill(-72.0f);
        writePos = 0;
        hasRecentAudio = false;
    }

    // Pull new samples from LockFreeSpectrumFifo and update smoothed display dB curves.
    void updateFromFifo(redemption::dsp::LockFreeSpectrumFifo& fifo, double sampleRate) noexcept
    {
        std::array<float, 2048> tmpDry {};
        std::array<float, 2048> tmpWet {};
        int totalPopped = 0;

        while (true)
        {
            const int n = fifo.popSamples(tmpDry.data(), tmpWet.data(), static_cast<int>(tmpDry.size()));
            if (n <= 0)
                break;

            for (int i = 0; i < n; ++i)
            {
                dryHistory[static_cast<size_t>(writePos)] = tmpDry[static_cast<size_t>(i)];
                wetHistory[static_cast<size_t>(writePos)] = tmpWet[static_cast<size_t>(i)];
                writePos = (writePos + 1) & (kFftSize - 1);
            }
            totalPopped += n;
        }

        const double sr = sampleRate > 0.0 ? sampleRate : 48000.0;

        if (totalPopped > 0)
        {
            hasRecentAudio = true;
            computeSpectrum(dryHistory, dryInstantDb, sr);
            computeSpectrum(wetHistory, wetInstantDb, sr);

            for (int i = 0; i < kDisplayPts; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                // Fast attack, smooth falloff for readable pro-EQ motion
                const float dCoeff = (dryInstantDb[idx] > drySmoothedDb[idx]) ? 0.55f : 0.18f;
                const float wCoeff = (wetInstantDb[idx] > wetSmoothedDb[idx]) ? 0.50f : 0.16f;
                drySmoothedDb[idx] += dCoeff * (dryInstantDb[idx] - drySmoothedDb[idx]);
                wetSmoothedDb[idx] += wCoeff * (wetInstantDb[idx] - wetSmoothedDb[idx]);
            }
        }
        else if (hasRecentAudio)
        {
            // Smoothly decay display curves toward floor when playback stops
            for (int i = 0; i < kDisplayPts; ++i)
            {
                const size_t idx = static_cast<size_t>(i);
                drySmoothedDb[idx] += 0.14f * (-72.0f - drySmoothedDb[idx]);
                wetSmoothedDb[idx] += 0.14f * (-72.0f - wetSmoothedDb[idx]);
            }
        }
    }

    [[nodiscard]] const std::array<float, kDisplayPts>& getDryDb() const noexcept { return drySmoothedDb; }
    [[nodiscard]] const std::array<float, kDisplayPts>& getWetDb() const noexcept { return wetSmoothedDb; }

private:
    void runRadix2Fft(std::array<std::complex<float>, kFftSize>& data) const noexcept
    {
        for (int i = 0; i < kFftSize; ++i)
        {
            const int j = bitRev[static_cast<size_t>(i)];
            if (i < j)
                std::swap(data[static_cast<size_t>(i)], data[static_cast<size_t>(j)]);
        }

        constexpr float kPi = 3.14159265358979323846f;
        for (int len = 2; len <= kFftSize; len <<= 1)
        {
            const float ang = -2.0f * kPi / static_cast<float>(len);
            const std::complex<float> wlen(std::cos(ang), std::sin(ang));
            const int half = len >> 1;

            for (int i = 0; i < kFftSize; i += len)
            {
                std::complex<float> w(1.0f, 0.0f);
                for (int j = 0; j < half; ++j)
                {
                    const auto u = data[static_cast<size_t>(i + j)];
                    const auto v = data[static_cast<size_t>(i + j + half)] * w;
                    data[static_cast<size_t>(i + j)]        = u + v;
                    data[static_cast<size_t>(i + j + half)] = u - v;
                    w *= wlen;
                }
            }
        }
    }

    void computeSpectrum(const std::array<float, kFftSize>& ring,
                         std::array<float, kDisplayPts>& outDb,
                         double sr) noexcept
    {
        for (int i = 0; i < kFftSize; ++i)
        {
            const int srcIdx = (writePos + i) & (kFftSize - 1);
            const float windowed = ring[static_cast<size_t>(srcIdx)] * hannWindow[static_cast<size_t>(i)];
            fftWork[static_cast<size_t>(i)] = std::complex<float>(windowed, 0.0f);
        }

        runRadix2Fft(fftWork);

        // Normalize for Hann coherent gain (sum(hann)/2 ~= N/4)
        const float invNorm = 4.0f / static_cast<float>(kFftSize);
        const float binHz   = static_cast<float>(sr) / static_cast<float>(kFftSize);

        // Map to log-spaced 20 Hz .. 20 kHz points with +3 dB/oct gentle tilt visual readability
        for (int i = 0; i < kDisplayPts; ++i)
        {
            const float norm0 = static_cast<float>(i) / static_cast<float>(kDisplayPts - 1);
            const float norm1 = std::min(1.0f, static_cast<float>(i + 1) / static_cast<float>(kDisplayPts - 1));
            const float f0    = 20.0f * std::pow(10.0f, 3.0f * norm0);
            const float f1    = 20.0f * std::pow(10.0f, 3.0f * norm1);

            const int b0 = std::clamp(static_cast<int>(std::floor(f0 / binHz)), 1, kHalfBins - 1);
            const int b1 = std::clamp(static_cast<int>(std::ceil(f1  / binHz)), b0, kHalfBins - 1);

            float maxMag = 0.0f;
            for (int b = b0; b <= b1; ++b)
            {
                const auto& c = fftWork[static_cast<size_t>(b)];
                const float mag = std::sqrt(c.real() * c.real() + c.imag() * c.imag()) * invNorm;
                if (mag > maxMag)
                    maxMag = mag;
            }

            // Gentle +1.5 dB/oct tilt centered at 1 kHz so pink-like music balances cleanly on display
            const float tiltDb = 1.5f * std::log2(std::max(f0, 20.0f) / 1000.0f);
            const float db = 20.0f * std::log10(std::max(maxMag, 1.0e-5f)) + tiltDb + 8.0f;
            outDb[static_cast<size_t>(i)] = std::clamp(db, -72.0f, 4.0f);
        }
    }

    std::array<float, kFftSize> hannWindow {};
    std::array<int, kFftSize> bitRev {};
    std::array<std::complex<float>, kFftSize> fftWork {};

    std::array<float, kFftSize> dryHistory {};
    std::array<float, kFftSize> wetHistory {};
    int writePos = 0;
    bool hasRecentAudio = false;

    std::array<float, kDisplayPts> dryInstantDb {};
    std::array<float, kDisplayPts> wetInstantDb {};
    std::array<float, kDisplayPts> drySmoothedDb {};
    std::array<float, kDisplayPts> wetSmoothedDb {};
};

} // namespace redemption::ui
