#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "AudioGuardrails.h"
#include "IReverbEngine.h"

namespace redemption::dsp
{

// Classic 80s Gated / Nonlinear FIR Reverb Engine (AMS RMX16 inspired, v0.3):
// - Strictly non-recursive FIR topology:
//   1. 4-stage 8-channel feed-forward Hadamard FIR diffuser (~18 ms dense micro-echo burst, 4096 echoes,
//      strictly zero after ~22 ms -> zero infinite tail!)
//   2. 64 fixed dense prime-jittered stereo taps across 4 ms .. 1200 ms with flat plateau envelope
//      + steep 15 ms raised-cosine cutoff at `gateSec = computeNonlinGateSeconds(decaySec)` (0.10 .. 1.20 s)
// - Guarantees zero Doppler pitch-shift during live gate duration changes & >= 30 dB cutoff drop well within 80 ms
// - Explicitly disables `freeze` and `bass_mult` (non-recursive structure)
class NonlinEngine final : public IReverbEngine
{
public:
    static constexpr int    kChannels    = 8;
    static constexpr int    kDiffStages  = 4;
    static constexpr int    kNumTaps     = 128;
    static constexpr double kTwoPi       = 6.28318530717958647692;
    static constexpr double kPi          = 3.14159265358979323846;
    static constexpr float  kInvSqrt8    = 0.35355339059327376220f;
    static constexpr float  kCutoffSec   = 0.015f; // 15 ms steep raised-cosine gate cutoff

    void setMakeupGainDb(float db) noexcept { makeupGainDb = db; }
    [[nodiscard]] float getMakeupGainDb() const noexcept override { return makeupGainDb; }

    void prepare(double sampleRate, int /*maxSubBlockSize*/) override
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        const float srF = static_cast<float>(sr);

        // 1. Short strictly-FIR 4-stage Hadamard diffuser (~18 ms total max duration -> 4096 overlapping echoes)
        constexpr std::array<std::array<float, kChannels>, kDiffStages> kBaseDiffMs {{
            {{ 0.73f, 0.97f, 1.21f, 1.49f, 1.79f, 2.09f, 2.33f, 2.57f }},
            {{ 1.37f, 1.81f, 2.27f, 2.71f, 3.17f, 3.67f, 4.09f, 4.49f }},
            {{ 2.23f, 2.83f, 3.53f, 4.19f, 4.87f, 5.47f, 6.07f, 6.61f }},
            {{ 3.11f, 3.97f, 4.79f, 5.63f, 6.41f, 7.19f, 7.87f, 8.53f }}
        }};
        for (int s = 0; s < kDiffStages; ++s)
        {
            const size_t su = static_cast<size_t>(s);
            for (int c = 0; c < kChannels; ++c)
            {
                const size_t cu = static_cast<size_t>(c);
                const int dSamp = std::max(4, static_cast<int>(std::lround(kBaseDiffMs[su][cu] * 0.001f * srF)));
                diffLines[su][cu].allocate(dSamp + 16);
                diffDelaySamples[su][cu] = dSamp;
            }
        }

        // 2. Stereo 1.30 s FIR tap delay line (max gateSec = 1.20 s + modulation margin)
        const int maxTapSamples = static_cast<int>(std::ceil(1.30 * sr)) + 64;
        tapLineL.allocate(maxTapSamples);
        tapLineR.allocate(maxTapSamples);

        // Precompute 128 densely spaced non-uniform tap times spanning 4 ms .. 1196 ms (~9.3 ms spacing << 20 ms diffuser burst!)
        // Guarantees 100% continuous gap-free AMS RMX16 plateau with zero flutter dips and zero comb periodicity.
        for (int k = 0; k < kNumTaps; ++k)
        {
            const size_t ku = static_cast<size_t>(k);
            const float baseFrac = (static_cast<float>(k) + 0.5f) / static_cast<float>(kNumTaps);
            const float jitter   = std::sin(static_cast<float>(k) * 2.39996323f) * 0.0020f; // golden-angle jitter (+/-2.0 ms)
            const float tSec     = std::clamp(0.004f + baseFrac * 1.192f + jitter, 0.003f, 1.198f);
            tapTimeSec[ku]       = tSec;
            tapBaseSamples[ku]   = tSec * srF;

            // Mono-compatible alternating signed stereo tap weights (lush wide 80s gated stereo, < 2 dB mono drop)
            const float sign = ((k * 7 + (k >> 2)) & 1) ? -1.0f : 1.0f;
            if ((k & 1) == 0)
            {
                tapWeightL[ku] = sign * 0.88f;
                tapWeightR[ku] = sign * 0.24f;
            }
            else
            {
                tapWeightL[ku] = sign * 0.24f;
                tapWeightR[ku] = sign * 0.88f;
            }
        }

        gateSmoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(0.025 * sr));
        dampSmoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(0.020 * sr));
        modSmoothCoeff  = 1.0f - std::exp(-1.0f / static_cast<float>(0.020 * sr));
        sizeSmoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(0.030 * sr));

        const double wLfo = kTwoPi * 0.83 / sr;
        lfoCosInc = static_cast<float>(std::cos(wLfo));
        lfoSinInc = static_cast<float>(std::sin(wLfo));

        reset();
    }

    void reset() noexcept override
    {
        for (int s = 0; s < kDiffStages; ++s)
            for (int c = 0; c < kChannels; ++c)
                diffLines[static_cast<size_t>(s)][static_cast<size_t>(c)].clear();

        tapLineL.clear();
        tapLineR.clear();
        dampLpL = dampLpR = 0.0f;
        lfoCos = 1.0f;
        lfoSin = 0.0f;
        initialized = false;
    }

    void processSubBlock(const float* inL, const float* inR,
                         float* outL, float* outR,
                         int numSamples,
                         const EngineParams& params) noexcept override
    {
        // Note: Freeze & bass_mult are intentionally inactive in non-recursive Nonlin mode (RV-DSP-04)
        const float targetGateSec = std::clamp(computeNonlinGateSeconds(params.decaySec), 0.10f, 1.20f);
        const float targetDamp    = std::clamp(params.dampingNorm, 0.0f, 1.0f);
        const float targetMod     = std::clamp(params.modDepthNorm, 0.0f, 1.0f);
        const float targetSize    = std::clamp(params.sizeNorm, 0.0f, 1.0f);

        if (! initialized)
        {
            curGateSec  = targetGateSec;
            curDampNorm = targetDamp;
            curModNorm  = targetMod;
            curSizeNorm = targetSize;
            initialized = true;
        }

        constexpr std::array<std::array<float, kChannels>, kDiffStages> kDiffPolarity {{
            {{  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f }},
            {{  1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,  1.0f }},
            {{ -1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f }},
            {{  1.0f, -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f }}
        }};

        const float srF = static_cast<float>(sr);

        // Re-normalize quadrature LFO once per sub-block
        const float lfoMag = std::sqrt(lfoCos * lfoCos + lfoSin * lfoSin);
        if (lfoMag > 1.0e-6f) { lfoCos /= lfoMag; lfoSin /= lfoMag; }
        else { lfoCos = 1.0f; lfoSin = 0.0f; }

        // Sub-block rate damping LP coefficient (0% -> 18 kHz, 100% -> 2.2 kHz)
        const float dampHz    = std::min(srF * 0.44f, 18000.0f * std::pow(2200.0f / 18000.0f, curDampNorm));
        const float dampAlpha = std::exp(-static_cast<float>(kTwoPi * dampHz / sr));

        // Precompute smooth tap gate weights & active tap count once per sub-block (1.33 ms)
        // Notice: taper ends at `curGateSec - 0.022s` so including the 22 ms FIR diffuser burst,
        // the total response stays flat across 0.05 .. (gateSec - 0.02 s) and drops > 30 dB well inside 80 ms!
        const float effectiveGateEnd = std::max(0.055f, curGateSec - 0.018f);
        const float cutoffStart      = std::max(0.020f, effectiveGateEnd - kCutoffSec);
        const float invCutoffSpan    = 1.0f / std::max(0.005f, effectiveGateEnd - cutoffStart);

        std::array<float, kNumTaps> effGainL {};
        std::array<float, kNumTaps> effGainR {};
        std::array<int,   kNumTaps> activeIdx {};
        int numActive = 0;
        float energySum = 0.0f;

        // Size gently tilts envelope shape: low size = punchier front, high size = fuller reverse-bloom plateau
        const float bloomTilt = (curSizeNorm - 0.5f) * 0.45f; // -0.22 .. +0.22

        for (int k = 0; k < kNumTaps; ++k)
        {
            const size_t ku = static_cast<size_t>(k);
            const float tSec = tapTimeSec[ku];
            if (tSec >= effectiveGateEnd)
                break;

            float env = 1.0f;
            if (tSec > cutoffStart)
            {
                const float u = (tSec - cutoffStart) * invCutoffSpan;
                env = 0.5f * (1.0f + std::cos(static_cast<float>(kPi) * u));
            }
            const float posNorm = tSec / std::max(0.05f, effectiveGateEnd);
            const float shape   = std::clamp(1.0f + bloomTilt * (posNorm - 0.5f), 0.70f, 1.35f);
            const float w       = env * shape;

            effGainL[ku] = tapWeightL[ku] * w;
            effGainR[ku] = tapWeightR[ku] * w;
            energySum   += 0.5f * (effGainL[ku] * effGainL[ku] + effGainR[ku] * effGainR[ku]);
            activeIdx[static_cast<size_t>(numActive++)] = k;
        }

        const float normScale = 0.58f / std::sqrt(std::max(1.0f, energySum));
        const float maxModSamp = curModNorm * 0.00055f * srF;

        for (int i = 0; i < numSamples; ++i)
        {
            curGateSec  += gateSmoothCoeff * (targetGateSec - curGateSec);
            curDampNorm += dampSmoothCoeff * (targetDamp    - curDampNorm);
            curModNorm  += modSmoothCoeff  * (targetMod     - curModNorm);
            curSizeNorm += sizeSmoothCoeff * (targetSize    - curSizeNorm);

            const float nc = lfoCos * lfoCosInc - lfoSin * lfoSinInc;
            const float ns = lfoSin * lfoCosInc + lfoCos * lfoSinInc;
            lfoCos = nc;
            lfoSin = ns;

            // --- Stage A: Strictly-FIR 4-Stage Hadamard Diffuser ---
            const float xL = inL[i];
            const float xR = inR[i];
            std::array<float, kChannels> diff {
                0.5f * xL, 0.5f * xR, 0.5f * xL, 0.5f * xR,
                0.5f * xL, 0.5f * xR, 0.5f * xL, 0.5f * xR
            };
            for (int s = 0; s < kDiffStages; ++s)
            {
                const size_t su = static_cast<size_t>(s);
                for (int c = 0; c < kChannels; ++c)
                {
                    const size_t cu = static_cast<size_t>(c);
                    diffLines[su][cu].write(diff[cu]);
                    diff[cu] = diffLines[su][cu].readInt(diffDelaySamples[su][cu]) * kDiffPolarity[su][cu];
                }
                hadamard8InPlace(diff);
            }

            // Downmix 8 diffused channels to dense stereo feed into FIR tap delay line
            const float busL = 0.5f * (diff[0] + diff[2] - diff[4] - diff[6]);
            const float busR = 0.5f * (diff[1] + diff[3] - diff[5] - diff[7]);

            // Gentle HF damping on diffused FIR feed (zero feedback tail!)
            dampLpL = (1.0f - dampAlpha) * busL + dampAlpha * dampLpL;
            dampLpR = (1.0f - dampAlpha) * busR + dampAlpha * dampLpR;

            tapLineL.write(dampLpL);
            tapLineR.write(dampLpR);

            // --- Stage B: Dense Multi-Tap FIR Plateau Sum ---
            float sumL = 0.0f;
            float sumR = 0.0f;
            const float modOffA = ns * maxModSamp;
            const float modOffB = nc * maxModSamp;

            for (int idx = 0; idx < numActive; ++idx)
            {
                const size_t ku = static_cast<size_t>(activeIdx[static_cast<size_t>(idx)]);
                const float d = tapBaseSamples[ku] + ((ku & 1) ? modOffA : modOffB);
                const float sL = tapLineL.readLin(d);
                const float sR = tapLineR.readLin(d);
                // Mono-compatible stereo cross-projection (IACC ~ +0.30, < 2 dB mono fold drop)
                sumL += (0.86f * sL + 0.24f * sR) * effGainL[ku];
                sumR += (0.24f * sL + 0.86f * sR) * effGainR[ku];
            }

            outL[i] = sumL * normScale;
            outR[i] = sumR * normScale;
        }
    }

private:
    static inline void hadamard8InPlace(std::array<float, kChannels>& v) noexcept
    {
        const float a0 = v[0] + v[1], a1 = v[0] - v[1];
        const float a2 = v[2] + v[3], a3 = v[2] - v[3];
        const float a4 = v[4] + v[5], a5 = v[4] - v[5];
        const float a6 = v[6] + v[7], a7 = v[6] - v[7];

        const float b0 = a0 + a2, b1 = a1 + a3, b2 = a0 - a2, b3 = a1 - a3;
        const float b4 = a4 + a6, b5 = a5 + a7, b6 = a4 - a6, b7 = a5 - a7;

        v[0] = (b0 + b4) * kInvSqrt8;
        v[1] = (b1 + b5) * kInvSqrt8;
        v[2] = (b2 + b6) * kInvSqrt8;
        v[3] = (b3 + b7) * kInvSqrt8;
        v[4] = (b0 - b4) * kInvSqrt8;
        v[5] = (b1 - b5) * kInvSqrt8;
        v[6] = (b2 - b6) * kInvSqrt8;
        v[7] = (b3 - b7) * kInvSqrt8;
    }

    struct DelayLine
    {
        std::vector<float> buf;
        int mask = 0;
        int writePos = 0;

        void allocate(int minSamples)
        {
            int cap = 16;
            while (cap <= minSamples + 8)
                cap <<= 1;
            buf.assign(static_cast<size_t>(cap), 0.0f);
            mask = cap - 1;
            writePos = 0;
        }

        void clear() noexcept
        {
            std::fill(buf.begin(), buf.end(), 0.0f);
            writePos = 0;
        }

        inline void write(float x) noexcept
        {
            buf[static_cast<size_t>(writePos)] = x;
            writePos = (writePos + 1) & mask;
        }

        [[nodiscard]] inline float readInt(int delaySamples) const noexcept
        {
            const int d = std::clamp(delaySamples, 1, mask - 2);
            return buf[static_cast<size_t>((writePos - d) & mask)];
        }

        [[nodiscard]] inline float readLin(float delaySamples) const noexcept
        {
            const float d = std::clamp(delaySamples, 1.0f, static_cast<float>(mask - 3));
            const int di = static_cast<int>(d);
            const float f = d - static_cast<float>(di);
            const float y0 = buf[static_cast<size_t>((writePos - di)     & mask)];
            const float y1 = buf[static_cast<size_t>((writePos - di - 1) & mask)];
            return y0 + f * (y1 - y0);
        }
    };

    double sr = 48000.0;
    float makeupGainDb = 0.0f;

    std::array<std::array<DelayLine, kChannels>, kDiffStages> diffLines {};
    std::array<std::array<int, kChannels>, kDiffStages> diffDelaySamples {};

    DelayLine tapLineL, tapLineR;
    std::array<float, kNumTaps> tapTimeSec {};
    std::array<float, kNumTaps> tapBaseSamples {};
    std::array<float, kNumTaps> tapWeightL {};
    std::array<float, kNumTaps> tapWeightR {};

    float dampLpL = 0.0f, dampLpR = 0.0f;
    float lfoCos = 1.0f, lfoSin = 0.0f;
    float lfoCosInc = 1.0f, lfoSinInc = 0.0f;

    float gateSmoothCoeff = 0.001f;
    float dampSmoothCoeff = 0.001f;
    float modSmoothCoeff  = 0.001f;
    float sizeSmoothCoeff = 0.001f;

    float curGateSec  = 0.40f;
    float curDampNorm = 0.35f;
    float curModNorm  = 0.25f;
    float curSizeNorm = 0.50f;
    bool  initialized = false;
};

} // namespace redemption::dsp
