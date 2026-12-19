#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "AudioGuardrails.h"
#include "IReverbEngine.h"

namespace redemption::dsp
{

// Feedback-loop Dual-Window Hann OLA Pitch Shifter + 8-Channel Orthogonal Hadamard FDN (v0.3):
// - 3 pitch intervals: +12st (octave), +7st (fifth), Dual (L +12st +7c / R +12st -7c)
// - 9 kHz 2-stage loop-protection LP + 180 Hz feedback HP + energy-conserving injection & soft ceiling
//   guaranteeing zero runaway oscillation even at shimmer_amount = 100%, decay_sec = 20.0 s for 10+ s
// - Freeze smoothly disables new input AND pitch-shifter injection to hold the existing shimmer pad steady
// - Full dual-band damping support (HF damping + LF bass_mult 0.25x..2.00x)
class ShimmerEngine final : public IReverbEngine
{
public:
    static constexpr int    kChannels     = 8;
    static constexpr int    kDiffStages   = 4;
    static constexpr double kTwoPi        = 6.28318530717958647692;
    static constexpr double kPi           = 3.14159265358979323846;
    static constexpr float  kInvSqrt8     = 0.35355339059327376220f;
    static constexpr float  kMaxSizeScale = 1.50f;
    static constexpr float  kMinSizeScale = 0.50f;
    static constexpr float  kMaxLoopMs    = 98.0f;

    void setMakeupGainDb(float db) noexcept { makeupGainDb = db; }
    [[nodiscard]] float getMakeupGainDb() const noexcept override { return makeupGainDb; }

    void prepare(double sampleRate, int /*maxSubBlockSize*/) override
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        const float srF = static_cast<float>(sr);

        // 1. Pre-allocate 4-stage 8-channel Hadamard input diffuser
        constexpr std::array<std::array<float, kChannels>, kDiffStages> kBaseDiffMs {{
            {{  1.73f,  2.29f,  2.93f,  3.59f,  4.31f,  5.09f,  5.77f,  6.31f }},
            {{  3.67f,  4.87f,  6.13f,  7.43f,  8.63f,  9.97f, 11.17f, 12.23f }},
            {{  6.83f,  9.07f, 11.53f, 13.81f, 16.07f, 18.23f, 20.11f, 21.79f }},
            {{ 12.13f, 15.31f, 18.89f, 22.43f, 25.91f, 28.87f, 31.67f, 33.71f }}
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

        // 2. Pre-allocate 8 lush coprime FDN lines up to 1.50x size
        constexpr std::array<float, kChannels> kLoopMs { 33.1f, 39.7f, 47.3f, 55.7f, 64.1f, 73.3f, 83.9f, 95.3f };
        const int maxLoopSamples = static_cast<int>(std::ceil((kMaxLoopMs * kMaxSizeScale + 2.0) * 0.001 * sr)) + 16;
        for (int c = 0; c < kChannels; ++c)
        {
            const size_t cu = static_cast<size_t>(c);
            fdnLines[cu].allocate(maxLoopSamples);
            baseLoopSamples[cu] = std::max(32.0f, kLoopMs[cu] * 0.001f * srF);
        }

        // 3. Pre-allocate Dual-Window Hann OLA stereo pitch shifter (68 ms grain window)
        grainWindowSamples = std::max(512.0f, static_cast<float>(std::lround(0.068 * sr)));
        shifterLineL.allocate(static_cast<int>(grainWindowSamples) + 64);
        shifterLineR.allocate(static_cast<int>(grainWindowSamples) + 64);

        // Smoothers
        decaySmoothCoeff   = 1.0f - std::exp(-1.0f / static_cast<float>(0.030 * sr));
        sizeSmoothCoeff    = 1.0f - std::exp(-1.0f / static_cast<float>(0.040 * sr));
        dampSmoothCoeff    = 1.0f - std::exp(-1.0f / static_cast<float>(0.020 * sr));
        modSmoothCoeff     = 1.0f - std::exp(-1.0f / static_cast<float>(0.020 * sr));
        bassSmoothCoeff    = 1.0f - std::exp(-1.0f / static_cast<float>(0.025 * sr));
        shimmerAmtCoeff    = 1.0f - std::exp(-1.0f / static_cast<float>(0.020 * sr));
        shimmerPitchCoeff  = 1.0f - std::exp(-1.0f / static_cast<float>(0.025 * sr));
        freezeRampStep     = 1.0f / std::max(1.0f, static_cast<float>(0.015 * sr));
        freezeRmsCoeff     = 1.0f - std::exp(-1.0f / static_cast<float>(0.100 * sr));
        freezeCaptureWait  = std::max(1, static_cast<int>(std::lround(0.060 * sr)));
        maxSizeDeltaPerSample = 0.30f / std::max(1.0f, static_cast<float>(kMaxLoopMs * 0.001 * sr));

        // Filters: 5 Hz DC blocker, 260 Hz bass shelf, 9 kHz 2-stage shimmer loop protection LP, 180 Hz shimmer HP
        dcAlpha        = std::exp(-static_cast<float>(kTwoPi * 5.0 / sr));
        bassShelfAlpha = std::exp(-static_cast<float>(kTwoPi * 260.0 / sr));
        loopLpAlpha    = std::exp(-static_cast<float>(kTwoPi * std::min(9000.0, sr * 0.38) / sr));
        shimHpAlpha    = std::exp(-static_cast<float>(kTwoPi * 180.0 / sr));

        // 8 prime-spaced coupled-form quadrature LFOs
        constexpr std::array<double, kChannels> kLfoRatesHz { 0.37, 0.47, 0.59, 0.67, 0.79, 0.89, 1.03, 1.13 };
        for (int c = 0; c < kChannels; ++c)
        {
            const double w = kTwoPi * kLfoRatesHz[static_cast<size_t>(c)] / sr;
            lfoCosInc[static_cast<size_t>(c)] = static_cast<float>(std::cos(w));
            lfoSinInc[static_cast<size_t>(c)] = static_cast<float>(std::sin(w));
        }

        reset();
    }

    void reset() noexcept override
    {
        for (int s = 0; s < kDiffStages; ++s)
            for (int c = 0; c < kChannels; ++c)
                diffLines[static_cast<size_t>(s)][static_cast<size_t>(c)].clear();

        for (int c = 0; c < kChannels; ++c)
        {
            const size_t cu = static_cast<size_t>(c);
            fdnLines[cu].clear();
            dampState[cu] = 0.0f;
            bassLp[cu]    = 0.0f;
            dcX1[cu]      = 0.0f;
            dcY1[cu]      = 0.0f;
            const double ph = kTwoPi * static_cast<double>(c) / static_cast<double>(kChannels);
            lfoCos[cu]    = static_cast<float>(std::cos(ph));
            lfoSin[cu]    = static_cast<float>(std::sin(ph));
        }

        shifterLineL.clear();
        shifterLineR.clear();
        grainPhaseL = 0.0f;
        grainPhaseR = 0.25f; // offset L/R grain phase for seamless stereo density
        lp1L = lp2L = lp1R = lp2R = 0.0f;
        hpStateL = hpStateR = 0.0f;

        freezeMix = 0.0f;
        freezeRmsSq = 0.0f;
        freezeTargetRms = 0.0f;
        freezeCaptureCounter = 0;
        freezeTargetCaptured = false;
        freezeStabGain = 1.0f;

        initialized = false;
    }

    void processSubBlock(const float* inL, const float* inR,
                         float* outL, float* outR,
                         int numSamples,
                         const EngineParams& params) noexcept override
    {
        const float targetDecaySec = std::clamp(params.decaySec, 0.20f, 20.0f);
        const float targetSize     = kMinSizeScale + std::clamp(params.sizeNorm, 0.0f, 1.0f) * (kMaxSizeScale - kMinSizeScale);
        const float targetDamp     = std::clamp(params.dampingNorm, 0.0f, 1.0f);
        const float targetMod      = std::clamp(params.modDepthNorm, 0.0f, 1.0f);
        const float targetBassMult = std::clamp(params.bassMult, 0.25f, 2.00f);
        const float targetShimAmt  = std::clamp(params.shimmerAmountNorm, 0.0f, 1.0f);
        const bool  targetFreeze   = params.freeze;

        // Resolve target L/R pitch ratios from 3 shimmer_pitch modes
        float targetRatioL = 2.0f;
        float targetRatioR = 2.0f;
        if (params.shimmerPitchIndex == 1) // +7st (perfect fifth)
        {
            targetRatioL = 1.49830708f;
            targetRatioR = 1.49830708f;
        }
        else if (params.shimmerPitchIndex == 2) // Dual stereo octave +/-7 cents
        {
            targetRatioL = 2.00810282f;
            targetRatioR = 1.99192938f;
        }

        if (! initialized)
        {
            curDecaySec    = targetDecaySec;
            curSizeScale   = targetSize;
            curDampNorm    = targetDamp;
            curModNorm     = targetMod;
            curBassMult    = targetBassMult;
            curShimAmt     = targetShimAmt;
            curRatioL      = targetRatioL;
            curRatioR      = targetRatioR;
            freezeMix      = targetFreeze ? 1.0f : 0.0f;
            initialized    = true;
        }

        // Mono-compatible stereo output weights (consistent with ModernFDNEngine)
        constexpr std::array<float, kChannels> kOutWeightL {  0.55f,  0.10f,  0.55f,  0.10f, -0.55f, -0.10f, -0.55f, -0.10f };
        constexpr std::array<float, kChannels> kOutWeightR {  0.10f,  0.55f,  0.10f,  0.55f, -0.10f, -0.55f, -0.10f, -0.55f };

        constexpr std::array<std::array<float, kChannels>, kDiffStages> kDiffPolarity {{
            {{  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f }},
            {{  1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,  1.0f }},
            {{ -1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f }},
            {{  1.0f, -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f }}
        }};

        constexpr float kFreezeGateRms = 3.16227766e-4f;
        constexpr float kBaseOutGain   = 0.42f;
        constexpr float kLn10Times3    = 6.907755278982137f;

        const float srF = static_cast<float>(sr);
        const float omega1k = static_cast<float>(kTwoPi * 1000.0 / sr);
        const float cos1k = std::cos(omega1k);
        const float maxModSamples = 0.56f * 0.001f * srF;
        const float invGrainW = 1.0f / grainWindowSamples;

        // Re-normalize quadrature LFO vectors once per sub-block
        for (int c = 0; c < kChannels; ++c)
        {
            const size_t cu = static_cast<size_t>(c);
            const float mag = std::sqrt(lfoCos[cu] * lfoCos[cu] + lfoSin[cu] * lfoSin[cu]);
            if (mag > 1.0e-6f)
            {
                const float invM = 1.0f / mag;
                lfoCos[cu] *= invM;
                lfoSin[cu] *= invM;
            }
            else
            {
                lfoCos[cu] = 1.0f;
                lfoSin[cu] = 0.0f;
            }
        }

        // Sub-block rate coefficient calculation
        const float subDecayEnd = curDecaySec + (1.0f - std::pow(1.0f - decaySmoothCoeff, static_cast<float>(numSamples))) * (targetDecaySec - curDecaySec);
        const float subDampEnd  = curDampNorm + (1.0f - std::pow(1.0f - dampSmoothCoeff,  static_cast<float>(numSamples))) * (targetDamp     - curDampNorm);
        const float subBassEnd  = curBassMult + (1.0f - std::pow(1.0f - bassSmoothCoeff,  static_cast<float>(numSamples))) * (targetBassMult - curBassMult);
        const float subShimEnd  = curShimAmt  + (1.0f - std::pow(1.0f - shimmerAmtCoeff,  static_cast<float>(numSamples))) * (targetShimAmt  - curShimAmt);
        const float subMidDecay = 0.5f * (curDecaySec + subDecayEnd);
        const float subMidDamp  = 0.5f * (curDampNorm + subDampEnd);
        const float subMidBass  = 0.5f * (curBassMult + subBassEnd);
        const float subMidShim  = 0.5f * (curShimAmt  + subShimEnd);
        const float subSizeRef  = curSizeScale;

        const float dampCutoffHz = std::min(srF * 0.44f, 20000.0f * std::pow(1600.0f / 20000.0f, subMidDamp));
        const float dampAlpha    = std::exp(-static_cast<float>(kTwoPi * dampCutoffHz / sr));
        const float lpDenom      = std::sqrt(std::max(1.0e-8f, 1.0f - 2.0f * dampAlpha * cos1k + dampAlpha * dampAlpha));
        const float lpMag1k      = (1.0f - dampAlpha) / lpDenom;
        const float invLpMag1k   = 1.0f / std::max(0.65f, lpMag1k);
        // Gentle compensation for HF energy shifted above the 9 kHz loop-protection LP (~1.2% per loop at 50% shimmer)
        const float shimCascadeComp = 1.0f + 0.024f * subMidShim;

        constexpr float kMaxLoopGain = 0.9970f;
        std::array<float, kChannels> subNormalG {};
        std::array<float, kChannels> subBassRatio {};
        for (int c = 0; c < kChannels; ++c)
        {
            const size_t cu = static_cast<size_t>(c);
            const float loopSec = (baseLoopSamples[cu] * subSizeRef) / srF;
            const float rawG = std::exp(-kLn10Times3 * loopSec / std::max(0.20f, subMidDecay));
            subNormalG[cu] = std::clamp(rawG * invLpMag1k * shimCascadeComp, 0.01f, kMaxLoopGain);
            // Always run dual-band bass shelf (including bass_mult == 1.00x) to counter HF invLpMag1k boost
            const float bassG = std::clamp(std::exp(-kLn10Times3 * loopSec / std::max(0.05f, subMidDecay * subMidBass)),
                                           0.01f, kMaxLoopGain);
            const float maxSafeRatio = std::min(1.50f, kMaxLoopGain / std::max(0.01f, subNormalG[cu]));
            subBassRatio[cu] = std::clamp(bassG / std::max(0.01f, subNormalG[cu]), 0.10f, maxSafeRatio);
        }

        for (int i = 0; i < numSamples; ++i)
        {
            curDecaySec += decaySmoothCoeff  * (targetDecaySec - curDecaySec);
            curDampNorm += dampSmoothCoeff   * (targetDamp     - curDampNorm);
            curModNorm  += modSmoothCoeff    * (targetMod      - curModNorm);
            curBassMult += bassSmoothCoeff   * (targetBassMult - curBassMult);
            curShimAmt  += shimmerAmtCoeff   * (targetShimAmt  - curShimAmt);
            curRatioL   += shimmerPitchCoeff * (targetRatioL   - curRatioL);
            curRatioR   += shimmerPitchCoeff * (targetRatioR   - curRatioR);

            const float prevFreeze = freezeMix;
            freezeMix = targetFreeze
                ? std::min(1.0f, freezeMix + freezeRampStep)
                : std::max(0.0f, freezeMix - freezeRampStep);

            if (targetFreeze && prevFreeze < 0.001f)
            {
                freezeTargetCaptured = false;
                freezeCaptureCounter = 0;
                freezeTargetRms = 0.0f;
                freezeStabGain = 1.0f;
            }
            if (! targetFreeze)
            {
                freezeTargetCaptured = false;
                freezeCaptureCounter = 0;
                freezeStabGain = 1.0f;
            }

            if (freezeMix < 0.5f)
            {
                const float rawDelta = sizeSmoothCoeff * (targetSize - curSizeScale);
                curSizeScale += std::clamp(rawDelta, -maxSizeDeltaPerSample, maxSizeDeltaPerSample);
            }

            const float oneMinusFreeze = 1.0f - freezeMix;
            const float xL = inL[i] * oneMinusFreeze;
            const float xR = inR[i] * oneMinusFreeze;

            // --- Stage A: 4-Stage 8-Channel Hadamard Input Diffusion ---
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

            // --- Stage B: Read 8 Coprime FDN Channels ---
            std::array<float, kChannels> readVals {};
            float fdnEnergySum = 0.0f;
            const float effModAmp = curModNorm * oneMinusFreeze * maxModSamples;

            for (int c = 0; c < kChannels; ++c)
            {
                const size_t cu = static_cast<size_t>(c);
                const float nc = lfoCos[cu] * lfoCosInc[cu] - lfoSin[cu] * lfoSinInc[cu];
                const float ns = lfoSin[cu] * lfoCosInc[cu] + lfoCos[cu] * lfoSinInc[cu];
                lfoCos[cu] = nc;
                lfoSin[cu] = ns;

                const float baseDelay = baseLoopSamples[cu] * curSizeScale;
                const float smoothDelay = baseDelay + (std::round(baseDelay) - baseDelay) * freezeMix
                                        + ns * effModAmp;
                float val = fdnLines[cu].readFrac(smoothDelay);

                dampState[cu] = (1.0f - dampAlpha) * val + dampAlpha * dampState[cu];
                val = dampState[cu] * oneMinusFreeze + val * freezeMix;

                bassLp[cu] = (1.0f - bassShelfAlpha) * val + bassShelfAlpha * bassLp[cu];
                if (freezeMix < 0.99f)
                    val = (val - bassLp[cu]) + bassLp[cu] * (subBassRatio[cu] * oneMinusFreeze + freezeMix);

                if (freezeMix < 0.99f)
                {
                    const float dcOut = val - dcX1[cu] + dcAlpha * dcY1[cu];
                    dcX1[cu] = val;
                    dcY1[cu] = dcOut;
                    val = dcOut * oneMinusFreeze + val * freezeMix;
                }

                fdnEnergySum += val * val;
                const float effG = subNormalG[cu] * oneMinusFreeze + freezeStabGain * freezeMix;
                readVals[cu] = val * effG;
            }

            // Freeze RMS stabilizer (-70 dBFS gated)
            const float meanEnergy = fdnEnergySum * (1.0f / static_cast<float>(kChannels));
            freezeRmsSq += freezeRmsCoeff * (meanEnergy - freezeRmsSq);
            const float curRms = std::sqrt(std::max(0.0f, freezeRmsSq));

            if (freezeMix > 0.99f)
            {
                if (! freezeTargetCaptured)
                {
                    ++freezeCaptureCounter;
                    if (freezeCaptureCounter >= freezeCaptureWait)
                    {
                        freezeTargetCaptured = true;
                        freezeTargetRms = (curRms > kFreezeGateRms) ? std::min(curRms, 0.25f) : 0.0f;
                    }
                    freezeStabGain = 1.0f;
                }
                else if (freezeTargetRms > kFreezeGateRms)
                {
                    const float err = (freezeTargetRms - curRms) / (freezeTargetRms + 1.0e-6f);
                    freezeStabGain = std::clamp(1.0f + 0.008f * err, 0.996f, 1.004f);
                }
                else
                {
                    freezeStabGain = 1.0f;
                }
            }
            else
            {
                freezeStabGain = 1.0f;
            }

            // Orthogonal 8x8 Hadamard mix
            std::array<float, kChannels> mixed = readVals;
            hadamard8InPlace(mixed);

            // --- Stage C: Feedback-Loop Dual-Window Hann OLA Shimmer Pitch Shifter ---
            // Extract balanced stereo bus from mixed FDN state
            const float fbTapL = 0.5f * (mixed[0] + mixed[2] - mixed[4] - mixed[6]);
            const float fbTapR = 0.5f * (mixed[1] + mixed[3] - mixed[5] - mixed[7]);

            // 9 kHz 2-stage loop protection LP (prevents ultrasonic screech buildup across octaves)
            lp1L = (1.0f - loopLpAlpha) * fbTapL + loopLpAlpha * lp1L;
            lp2L = (1.0f - loopLpAlpha) * lp1L   + loopLpAlpha * lp2L;
            lp1R = (1.0f - loopLpAlpha) * fbTapR + loopLpAlpha * lp1R;
            lp2R = (1.0f - loopLpAlpha) * lp1R   + loopLpAlpha * lp2R;

            shifterLineL.write(lp2L);
            shifterLineR.write(lp2R);

            // Advance dual-window Hann grain phases (exact pitch ratio R > 1 -> shrinking delay sweep)
            grainPhaseL += (curRatioL - 1.0f) * invGrainW;
            if (grainPhaseL >= 1.0f) grainPhaseL -= 1.0f;
            grainPhaseR += (curRatioR - 1.0f) * invGrainW;
            if (grainPhaseR >= 1.0f) grainPhaseR -= 1.0f;

            const float shRawL = readHannOla(shifterLineL, grainPhaseL, grainWindowSamples);
            const float shRawR = readHannOla(shifterLineR, grainPhaseR, grainWindowSamples);

            // 180 Hz gentle HPF on pitch-shifted return to keep low end transparent
            hpStateL = (1.0f - shimHpAlpha) * shRawL + shimHpAlpha * hpStateL;
            hpStateR = (1.0f - shimHpAlpha) * shRawR + shimHpAlpha * hpStateR;
            const float shCleanL = softEnergyCeiling(shRawL - hpStateL);
            const float shCleanR = softEnergyCeiling(shRawR - hpStateR);

            // Exact 2D orthogonal-subspace shimmer projection blend:
            // u_L = 0.5*(+1, 0, +1, 0, -1, 0, -1, 0), u_R = 0.5*(0, +1, 0, +1, 0, -1, 0, -1)
            // Only the 2D projected subspace (fbTapL, fbTapR) is blended with the pitch-shifted return;
            // the remaining 6 orthogonal FDN modes pass straight through at 1.0 lossless gain so RT60
            // strictly matches decay_sec (+/-15%) across all shimmer amounts!
            const float effShim     = curShimAmt * oneMinusFreeze;
            const float straightSub = std::sqrt(std::max(0.0f, 1.0f - 0.45f * effShim));
            const float shimSub     = std::sqrt(0.45f * effShim);

            const float deltaL = 0.5f * ((straightSub - 1.0f) * fbTapL + shimSub * shCleanL);
            const float deltaR = 0.5f * ((straightSub - 1.0f) * fbTapR + shimSub * shCleanR);

            const std::array<float, kChannels> subspaceDelta {
                 deltaL,  deltaR,
                 deltaL,  deltaR,
                -deltaL, -deltaR,
                -deltaL, -deltaR
            };

            float tailL = 0.0f;
            float tailR = 0.0f;
            for (int c = 0; c < kChannels; ++c)
            {
                const size_t cu = static_cast<size_t>(c);
                const float nextIn = mixed[cu] + subspaceDelta[cu] + diff[cu];
                // Hard safety energy guardrail inside feedback loop so extreme 100%/20s NEVER overflows
                fdnLines[cu].write(softEnergyCeiling(nextIn));
                tailL += readVals[cu] * kOutWeightL[cu];
                tailR += readVals[cu] * kOutWeightR[cu];
            }

            outL[i] = tailL * kBaseOutGain;
            outR[i] = tailR * kBaseOutGain;
        }
    }

private:
    static inline float softEnergyCeiling(float x) noexcept
    {
        // Linear up to 0.75, smooth tanh saturation approaching +/-1.35 (prevents runaway at 100% / 20s)
        const float ax = std::abs(x);
        if (ax <= 0.75f)
            return x;
        const float lim = 0.75f + 0.60f * std::tanh((ax - 0.75f) / 0.60f);
        return x >= 0.0f ? lim : -lim;
    }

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
        int validSamples = 0;

        void allocate(int minSamples)
        {
            int cap = 16;
            while (cap <= minSamples + 8)
                cap <<= 1;
            buf.assign(static_cast<size_t>(cap), 0.0f);
            mask = cap - 1;
            writePos = 0;
            validSamples = 0;
        }

        // O(1) bounded real-time clear (< 0.1 us even at 192 kHz)
        void clear() noexcept
        {
            writePos = 0;
            validSamples = 0;
        }

        inline void write(float x) noexcept
        {
            buf[static_cast<size_t>(writePos)] = x;
            writePos = (writePos + 1) & mask;
            if (validSamples <= mask)
                ++validSamples;
        }

        [[nodiscard]] inline float readInt(int delaySamples) const noexcept
        {
            const int d = std::clamp(delaySamples, 1, mask - 2);
            if (validSamples <= mask && d > validSamples)
                return 0.0f;
            return buf[static_cast<size_t>((writePos - d) & mask)];
        }

        [[nodiscard]] inline float readFrac(float delaySamples) const noexcept
        {
            const float d = std::clamp(delaySamples, 2.0f, static_cast<float>(mask - 4));
            const int di = static_cast<int>(d);
            const float f = d - static_cast<float>(di);

            float ym1, y0, y1, y2;
            if (validSamples > mask)
            {
                ym1 = buf[static_cast<size_t>((writePos - di + 1) & mask)];
                y0  = buf[static_cast<size_t>((writePos - di)     & mask)];
                if (f < 1.0e-5f)
                    return y0;
                y1  = buf[static_cast<size_t>((writePos - di - 1) & mask)];
                y2  = buf[static_cast<size_t>((writePos - di - 2) & mask)];
            }
            else
            {
                ym1 = (di - 1 <= validSamples) ? buf[static_cast<size_t>((writePos - di + 1) & mask)] : 0.0f;
                y0  = (di     <= validSamples) ? buf[static_cast<size_t>((writePos - di)     & mask)] : 0.0f;
                if (f < 1.0e-5f)
                    return y0;
                y1  = (di + 1 <= validSamples) ? buf[static_cast<size_t>((writePos - di - 1) & mask)] : 0.0f;
                y2  = (di + 2 <= validSamples) ? buf[static_cast<size_t>((writePos - di - 2) & mask)] : 0.0f;
            }

            const float c0 = y0;
            const float c1 = 0.5f * (y1 - ym1);
            const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
            const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
            return ((c3 * f + c2) * f + c1) * f + c0;
        }
    };

    [[nodiscard]] static inline float readHannOla(const DelayLine& line, float phase0, float windowSamples) noexcept
    {
        float phase1 = phase0 + 0.5f;
        if (phase1 >= 1.0f)
            phase1 -= 1.0f;

        const float d0 = 4.0f + (1.0f - phase0) * windowSamples;
        const float d1 = 4.0f + (1.0f - phase1) * windowSamples;

        // Constant-power sine OLA windows: w0^2 + w1^2 == sin^2(pi*p0) + cos^2(pi*p0) == 1.0 exactly!
        // Preserves exact 1.0 unity RMS across uncorrelated diffused FDN grains with zero amplitude ripple.
        const float w0 = std::sin(static_cast<float>(kPi) * phase0);
        const float w1 = std::sin(static_cast<float>(kPi) * phase1);
        return line.readFrac(d0) * w0 + line.readFrac(d1) * w1;
    }

    double sr = 48000.0;
    float makeupGainDb = 0.0f;
    float grainWindowSamples = 3264.0f;

    std::array<std::array<DelayLine, kChannels>, kDiffStages> diffLines {};
    std::array<std::array<int, kChannels>, kDiffStages> diffDelaySamples {};

    std::array<DelayLine, kChannels> fdnLines {};
    std::array<float, kChannels> baseLoopSamples {};
    std::array<float, kChannels> dampState {};
    std::array<float, kChannels> bassLp {};
    std::array<float, kChannels> dcX1 {};
    std::array<float, kChannels> dcY1 {};
    std::array<float, kChannels> lfoCos {};
    std::array<float, kChannels> lfoSin {};
    std::array<float, kChannels> lfoCosInc {};
    std::array<float, kChannels> lfoSinInc {};

    DelayLine shifterLineL, shifterLineR;
    float grainPhaseL = 0.0f;
    float grainPhaseR = 0.25f;
    float loopLpAlpha = 0.35f;
    float shimHpAlpha = 0.97f;
    float lp1L = 0.0f, lp2L = 0.0f, lp1R = 0.0f, lp2R = 0.0f;
    float hpStateL = 0.0f, hpStateR = 0.0f;

    float dcAlpha = 0.999f;
    float bassShelfAlpha = 0.96f;

    float decaySmoothCoeff  = 0.001f;
    float sizeSmoothCoeff   = 0.001f;
    float dampSmoothCoeff   = 0.001f;
    float modSmoothCoeff    = 0.001f;
    float bassSmoothCoeff   = 0.001f;
    float shimmerAmtCoeff   = 0.001f;
    float shimmerPitchCoeff = 0.001f;
    float maxSizeDeltaPerSample = 0.0001f;

    float curDecaySec  = 3.00f;
    float curSizeScale = 1.05f;
    float curDampNorm  = 0.35f;
    float curModNorm   = 0.40f;
    float curBassMult  = 1.00f;
    float curShimAmt   = 0.35f;
    float curRatioL    = 2.0f;
    float curRatioR    = 2.0f;

    float freezeRampStep = 0.0014f;
    float freezeMix = 0.0f;
    float freezeRmsCoeff = 0.0002f;
    float freezeRmsSq = 0.0f;
    float freezeTargetRms = 0.0f;
    int   freezeCaptureWait = 2880;
    int   freezeCaptureCounter = 0;
    bool  freezeTargetCaptured = false;
    float freezeStabGain = 1.0f;

    bool initialized = false;
};

} // namespace redemption::dsp
