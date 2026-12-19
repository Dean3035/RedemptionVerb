#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

#include "../DSP/SpectrumFifo.h"

namespace redemption::ui
{

// UI-thread-only adaptive radix-2 FFT spectrum analyzer consuming from LockFreeSpectrumFifo.
// Automatically adapts FFT length by sample rate (2048 @ <=48k, 4096 @ 88.2/96k, 8192 @ 176.4/192k)
// to keep ~23.4 Hz bin resolution at all sample rates, with fractional-bin low-frequency interpolation.
// Produces smoothed log-frequency magnitude curves (-72 dB .. +4 dB) for Dry and Wet signals.
class LiveSpectrumAnalyzer final
{
public:
    static constexpr int kMaxFftOrder = 13;
    static constexpr int kMaxFftSize  = 1 << kMaxFftOrder; // 8192
    static constexpr int kDisplayPts  = 128;

    LiveSpectrumAnalyzer()
    {
        configureForOrder(11);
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

    [[nodiscard]] int getActiveFftSize() const noexcept { return activeFftSize; }

    // Pull new samples from LockFreeSpectrumFifo and update smoothed display dB curves.
    void updateFromFifo(redemption::dsp::LockFreeSpectrumFifo& fifo, double sampleRate) noexcept
    {
        const double sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        const int targetOrder = (sr >= 176400.0) ? 13 : ((sr >= 88200.0) ? 12 : 11);
        if (targetOrder != activeFftOrder)
            configureForOrder(targetOrder);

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
                writePos = (writePos + 1) & (kMaxFftSize - 1);
            }
            totalPopped += n;
        }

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
    void configureForOrder(int order) noexcept
    {
        activeFftOrder = std::clamp(order, 11, kMaxFftOrder);
        activeFftSize  = 1 << activeFftOrder;

        constexpr double kTwoPi = 6.28318530717958647692;
        for (int i = 0; i < activeFftSize; ++i)
            hannWindow[static_cast<size_t>(i)] = static_cast<float>(0.5 * (1.0 - std::cos(kTwoPi * i / (activeFftSize - 1))));

        for (int i = 0; i < activeFftSize; ++i)
        {
            int x = i;
            int rev = 0;
            for (int b = 0; b < activeFftOrder; ++b)
            {
                rev = (rev << 1) | (x & 1);
                x >>= 1;
            }
            bitRev[static_cast<size_t>(i)] = rev;
        }
    }

    void runRadix2Fft(std::array<std::complex<float>, kMaxFftSize>& data, int fftSize) const noexcept
    {
        for (int i = 0; i < fftSize; ++i)
        {
            const int j = bitRev[static_cast<size_t>(i)];
            if (i < j)
                std::swap(data[static_cast<size_t>(i)], data[static_cast<size_t>(j)]);
        }

        constexpr float kPi = 3.14159265358979323846f;
        for (int len = 2; len <= fftSize; len <<= 1)
        {
            const float ang = -2.0f * kPi / static_cast<float>(len);
            const std::complex<float> wlen(std::cos(ang), std::sin(ang));
            const int half = len >> 1;

            for (int i = 0; i < fftSize; i += len)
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

    void computeSpectrum(const std::array<float, kMaxFftSize>& ring,
                         std::array<float, kDisplayPts>& outDb,
                         double sr) noexcept
    {
        const int N = activeFftSize;
        const int halfBins = N / 2;
        const int startPos = (writePos - N) & (kMaxFftSize - 1);

        for (int i = 0; i < N; ++i)
        {
            const int srcIdx = (startPos + i) & (kMaxFftSize - 1);
            const float windowed = ring[static_cast<size_t>(srcIdx)] * hannWindow[static_cast<size_t>(i)];
            fftWork[static_cast<size_t>(i)] = std::complex<float>(windowed, 0.0f);
        }

        runRadix2Fft(fftWork, N);

        // Normalize for Hann coherent gain (sum(hann)/2 ~= N/4)
        const float invNorm = 4.0f / static_cast<float>(N);
        const float binHz   = static_cast<float>(sr) / static_cast<float>(N);

        auto binMag = [&](int b) noexcept -> float {
            const int safeB = std::clamp(b, 0, halfBins - 1);
            const auto& c = fftWork[static_cast<size_t>(safeB)];
            return std::sqrt(c.real() * c.real() + c.imag() * c.imag()) * invNorm;
        };

        // Map to log-spaced 20 Hz .. 20 kHz points with +1.5 dB/oct tilt + 8.0 dB display headroom alignment
        for (int i = 0; i < kDisplayPts; ++i)
        {
            const float norm0 = static_cast<float>(i) / static_cast<float>(kDisplayPts - 1);
            const float norm1 = std::min(1.0f, static_cast<float>(i + 1) / static_cast<float>(kDisplayPts - 1));
            const float f0    = 20.0f * std::pow(10.0f, 3.0f * norm0);
            const float f1    = 20.0f * std::pow(10.0f, 3.0f * norm1);

            float magVal = 0.0f;
            if ((f1 - f0) < binHz)
            {
                // Sub-bin low-frequency interpolation prevents flat staircasing below ~150 Hz
                const float fMid   = 0.5f * (f0 + f1);
                const float fBin   = std::clamp(fMid / binHz, 0.5f, static_cast<float>(halfBins - 2));
                const int   bi     = static_cast<int>(std::floor(fBin));
                const float frac   = fBin - static_cast<float>(bi);
                const float m0     = (bi <= 0) ? (binMag(1) * 0.7f) : binMag(bi);
                const float m1     = binMag(bi + 1);
                magVal = m0 + frac * (m1 - m0);
            }
            else
            {
                const int b0 = std::clamp(static_cast<int>(std::floor(f0 / binHz)), 1, halfBins - 1);
                const int b1 = std::clamp(static_cast<int>(std::ceil(f1  / binHz)), b0, halfBins - 1);
                for (int b = b0; b <= b1; ++b)
                    magVal = std::max(magVal, binMag(b));
            }

            // Gentle +1.5 dB/oct tilt centered at 1 kHz (+ 8.0 dB visual floor alignment)
            const float tiltDb = 1.5f * std::log2(std::max(f0, 20.0f) / 1000.0f);
            const float db = 20.0f * std::log10(std::max(magVal, 1.0e-5f)) + tiltDb + 8.0f;
            outDb[static_cast<size_t>(i)] = std::clamp(db, -72.0f, 4.0f);
        }
    }

    int activeFftOrder = 11;
    int activeFftSize  = 2048;

    std::array<float, kMaxFftSize> hannWindow {};
    std::array<int, kMaxFftSize> bitRev {};
    std::array<std::complex<float>, kMaxFftSize> fftWork {};

    std::array<float, kMaxFftSize> dryHistory {};
    std::array<float, kMaxFftSize> wetHistory {};
    int writePos = 0;
    bool hasRecentAudio = false;

    std::array<float, kDisplayPts> dryInstantDb {};
    std::array<float, kDisplayPts> wetInstantDb {};
    std::array<float, kDisplayPts> drySmoothedDb {};
    std::array<float, kDisplayPts> wetSmoothedDb {};
};

} // namespace redemption::ui
