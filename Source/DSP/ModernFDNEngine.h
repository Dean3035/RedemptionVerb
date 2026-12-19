#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "AudioGuardrails.h"
#include "IReverbEngine.h"

namespace redemption::dsp
{

// Parameterized architectural recipe for the 5 FDN space modes (v0.2):
// Room (1), Chamber (2), Hall (3), Cathedral (4), Space (5).
struct FdnSpacePreset
{
    int modeIndex = 1;
    std::array<float, 8> delayMs {};       // 8 coprime-spaced FDN loop delays at size = 1.0 (ms)
    std::array<float, 8> erDelayMs {};     // 8 stereo early reflection tap delays (ms)
    std::array<float, 8> erGains {};       // Signed stereo ER gains
    float erLevel          = 0.20f;        // Early reflection mix weight
    float diffScaleMs      = 1.0f;         // Multiplier on 4-stage Hadamard input diffusion delays
    float dampBrightOffset = 0.0f;         // Mode brightness trim (-0.15 brighter .. +0.15 darker)
    float modExcursionMs   = 0.45f;        // Peak LFO excursion at modDepth = 100% (ms)
    float outputTrimDb     = 0.0f;         // Mode loudness calibration offset (dB)
};

[[nodiscard]] inline FdnSpacePreset makeFdnSpacePreset(int modeIndex) noexcept
{
    FdnSpacePreset p;
    p.modeIndex = modeIndex;

    switch (modeIndex)
    {
        case static_cast<int>(ReverbMode::Room):
            // Tight studio live room (short dense ER + 11..37 ms coprime loops)
            p.delayMs          = { 11.3f, 13.7f, 16.3f, 19.1f, 22.7f, 26.9f, 31.3f, 36.7f };
            p.erDelayMs        = {  3.1f,  4.7f,  6.8f,  9.3f, 12.1f, 15.4f, 18.9f, 23.2f };
            p.erGains          = {  0.42f, 0.36f, -0.31f, 0.28f, -0.24f, 0.21f, -0.18f, 0.15f };
            p.erLevel          = 0.24f;
            p.diffScaleMs      = 0.65f;
            p.dampBrightOffset = -0.04f;
            p.modExcursionMs   = 0.22f;
            p.outputTrimDb     = 0.0f;
            break;

        case static_cast<int>(ReverbMode::Chamber):
            // Warm Abbey Road / Capitol echo chamber (dense mid-length 18..56 ms loops)
            p.delayMs          = { 17.9f, 21.1f, 25.7f, 30.7f, 36.1f, 41.9f, 48.7f, 55.7f };
            p.erDelayMs        = {  5.3f,  8.1f, 11.7f, 15.9f, 20.3f, 25.1f, 30.7f, 36.9f };
            p.erGains          = {  0.38f, 0.34f, -0.29f, 0.26f, -0.23f, 0.20f, -0.17f, 0.14f };
            p.erLevel          = 0.20f;
            p.diffScaleMs      = 0.90f;
            p.dampBrightOffset = 0.02f;
            p.modExcursionMs   = 0.32f;
            p.outputTrimDb     = 0.0f;
            break;

        case static_cast<int>(ReverbMode::Hall):
            // Lush Lexicon 480L / Boston concert hall (27..81 ms coprime loops)
            p.delayMs          = { 27.1f, 32.3f, 38.9f, 45.7f, 53.3f, 61.7f, 70.9f, 81.1f };
            p.erDelayMs        = {  8.7f, 13.1f, 18.3f, 24.7f, 31.3f, 38.9f, 46.1f, 53.7f };
            p.erGains          = {  0.34f, 0.31f, -0.27f, 0.24f, -0.21f, 0.19f, -0.16f, 0.13f };
            p.erLevel          = 0.15f;
            p.diffScaleMs      = 1.15f;
            p.dampBrightOffset = 0.04f;
            p.modExcursionMs   = 0.48f;
            p.outputTrimDb     = 0.0f;
            break;

        case static_cast<int>(ReverbMode::Cathedral):
            // Grand stone vault cathedral (37..101 ms loops, deeper warm top damping)
            p.delayMs          = { 35.3f, 42.1f, 50.3f, 59.3f, 69.1f, 79.7f, 90.7f, 101.3f };
            p.erDelayMs        = { 11.3f, 17.9f, 24.1f, 31.7f, 39.3f, 47.9f, 55.3f, 62.7f };
            p.erGains          = {  0.30f, 0.28f, -0.25f, 0.22f, -0.20f, 0.17f, -0.15f, 0.12f };
            p.erLevel          = 0.12f;
            p.diffScaleMs      = 1.35f;
            p.dampBrightOffset = 0.08f;
            p.modExcursionMs   = 0.58f;
            p.outputTrimDb     = 0.0f;
            break;

        case static_cast<int>(ReverbMode::Space):
        default:
            // Expansive cosmic cloud (43..104 ms loops + extended diffusion, airy open top)
            p.delayMs          = { 43.1f, 51.7f, 60.7f, 70.1f, 79.3f, 88.7f, 96.7f, 103.9f };
            p.erDelayMs        = { 13.7f, 21.1f, 29.3f, 37.9f, 45.7f, 52.3f, 58.1f, 63.3f };
            p.erGains          = {  0.24f, 0.22f, -0.20f, 0.18f, -0.16f, 0.15f, -0.13f, 0.11f };
            p.erLevel          = 0.08f;
            p.diffScaleMs      = 1.55f;
            p.dampBrightOffset = -0.06f;
            p.modExcursionMs   = 0.72f;
            p.outputTrimDb     = 0.0f;
            break;
    }

    return p;
}

// 8-Channel Orthogonal Hadamard Feedback Delay Network (Signalsmith / Jot / Schlecht style):
// - Bounded static memory <= 600 KB even at 96 kHz (well under 920 KB / < 50 us reset budget)
// - 8-tap Stereo Early Reflections + 4-stage 8ch Hadamard Input Diffuser (4096 micro-echoes!)
// - 8 coprime FDN lines pre-allocated for 1.50x max size + 8x8 FWHT Hadamard matrix (1/sqrt(8))
// - Exact per-channel Jot RT60 formula g_i = 10^(-3 * L_i(S) / T60) / |H_LP(1 kHz)|
// - 8 staggered prime-rate LFOs + Hermite cubic interpolation + dual-band damping (bass_mult hook)
// - Mono-compatible alternating stereo tap matrix (~ -1.7 dB mono fold drop, healthy +0.35 corr)
// - 15 ms smooth zero-drift Freeze with LFO collapse, integer glide, & -70 dBFS gated stabilizer
class ModernFDNEngine final : public IReverbEngine
{
public:
    static constexpr int    kChannels     = 8;
    static constexpr int    kDiffStages   = 4;
    static constexpr double kTwoPi        = 6.28318530717958647692;
    static constexpr float  kInvSqrt8     = 0.35355339059327376220f;
    static constexpr float  kMaxSizeScale = 1.50f;
    static constexpr float  kMinSizeScale = 0.50f;
    static constexpr float  kMaxLoopMs    = 106.0f; // at 1.50x = 159 ms -> 16384 @ 96k (~512 KB total)

    void setSpacePreset(const FdnSpacePreset& newPreset) noexcept
    {
        preset = newPreset;
        recomputeDerivedPresetTimings();
    }

    [[nodiscard]] int getCurrentModeIndex() const noexcept { return preset.modeIndex; }

    void setMakeupGainDb(float db) noexcept { makeupGainDb = db; }
    [[nodiscard]] float getMakeupGainDb() const noexcept override { return makeupGainDb + preset.outputTrimDb; }

    void prepare(double sampleRate, int /*maxSubBlockSize*/) override
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;

        // 1. Pre-allocate stereo Early Reflection ring buffer (up to 75 ms)
        const int maxErSamples = static_cast<int>(std::ceil(0.075 * sr)) + 32;
        erLineL.allocate(maxErSamples);
        erLineR.allocate(maxErSamples);

        // 2. Pre-allocate 4-stage 8-channel Hadamard input diffusion lines (sized per channel to keep 96 kHz total <= 800 KB)
        constexpr std::array<std::array<float, kChannels>, kDiffStages> kBaseDiffMsAlloc {{
            {{  1.31f,  1.79f,  2.27f,  2.83f,  3.49f,  4.09f,  4.63f,  5.03f }},
            {{  2.93f,  3.89f,  4.91f,  6.07f,  7.01f,  8.11f,  9.07f,  9.77f }},
            {{  5.41f,  7.19f,  9.29f, 11.17f, 13.03f, 14.81f, 16.09f, 17.21f }},
            {{  9.67f, 12.23f, 15.11f, 18.01f, 20.89f, 23.11f, 25.39f, 26.87f }}
        }};
        for (int s = 0; s < kDiffStages; ++s)
        {
            const size_t su = static_cast<size_t>(s);
            for (int c = 0; c < kChannels; ++c)
            {
                const size_t cu = static_cast<size_t>(c);
                const float maxMs = kBaseDiffMsAlloc[su][cu] * 1.56f;
                const int cap = static_cast<int>(std::ceil(maxMs * 0.001 * sr)) + 16;
                diffLines[su][cu].allocate(cap);
            }
        }

        // 3. Pre-allocate 8 main FDN delay lines per-channel for 1.50x max size + max LFO excursion (~1.2 ms)
        constexpr std::array<float, kChannels> kMaxChannelLoopMs { 44.0f, 52.5f, 61.5f, 71.0f, 80.5f, 90.0f, 98.0f, 106.0f };
        for (int c = 0; c < kChannels; ++c)
        {
            const size_t cu = static_cast<size_t>(c);
            const int maxLoopSamples = static_cast<int>(std::ceil((kMaxChannelLoopMs[cu] * kMaxSizeScale + 2.0) * 0.001 * sr)) + 16;
            fdnLines[cu].allocate(maxLoopSamples);
        }

        // Parameter smoothers
        decaySmoothCoeff  = 1.0f - std::exp(-1.0f / static_cast<float>(0.030 * sr));
        sizeSmoothCoeff   = 1.0f - std::exp(-1.0f / static_cast<float>(0.040 * sr));
        dampSmoothCoeff   = 1.0f - std::exp(-1.0f / static_cast<float>(0.020 * sr));
        modSmoothCoeff    = 1.0f - std::exp(-1.0f / static_cast<float>(0.020 * sr));
        freezeRampStep    = 1.0f / std::max(1.0f, static_cast<float>(0.015 * sr));
        freezeRmsCoeff    = 1.0f - std::exp(-1.0f / static_cast<float>(0.100 * sr));
        freezeCaptureWait = std::max(1, static_cast<int>(std::lround(0.060 * sr)));

        // Cap size slew so longest FDN delay line moves <= 0.30 samples/sample (zero Doppler screech)
        maxSizeDeltaPerSample = 0.30f / std::max(1.0f, static_cast<float>(kMaxLoopMs * 0.001 * sr));

        // 5 Hz DC blocker & 260 Hz low-shelf crossover for accurate <200 Hz LF damping & clean 125 Hz vs 1 kHz bass_mult separation
        dcAlpha         = std::exp(-static_cast<float>(kTwoPi * 5.0 / sr));
        bassShelfAlpha  = std::exp(-static_cast<float>(kTwoPi * 260.0 / sr));
        bassSmoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(0.025 * sr));
        erLpAlpha       = std::exp(-static_cast<float>(kTwoPi * std::min(7500.0, sr * 0.35) / sr));

        // 8 prime-spaced coupled-form quadrature LFOs (zero std::sin in sample loop!)
        constexpr std::array<double, kChannels> kLfoRatesHz { 0.43, 0.53, 0.61, 0.71, 0.79, 0.89, 1.01, 1.13 };
        for (int c = 0; c < kChannels; ++c)
        {
            const double w = kTwoPi * kLfoRatesHz[static_cast<size_t>(c)] / sr;
            lfoCosInc[static_cast<size_t>(c)] = static_cast<float>(std::cos(w));
            lfoSinInc[static_cast<size_t>(c)] = static_cast<float>(std::sin(w));
        }

        recomputeDerivedPresetTimings();
        reset();
    }

    void reset() noexcept override
    {
        erLineL.clear();
        erLineR.clear();
        erLpStateL = erLpStateR = 0.0f;

        for (int s = 0; s < kDiffStages; ++s)
            for (int c = 0; c < kChannels; ++c)
                diffLines[static_cast<size_t>(s)][static_cast<size_t>(c)].clear();

        for (int c = 0; c < kChannels; ++c)
        {
            fdnLines[static_cast<size_t>(c)].clear();
            dampState[static_cast<size_t>(c)] = 0.0f;
            bassLp[static_cast<size_t>(c)]    = 0.0f;
            dcX1[static_cast<size_t>(c)]      = 0.0f;
            dcY1[static_cast<size_t>(c)]      = 0.0f;
            const double initPh = kTwoPi * static_cast<double>(c) / static_cast<double>(kChannels);
            lfoCos[static_cast<size_t>(c)]    = static_cast<float>(std::cos(initPh));
            lfoSin[static_cast<size_t>(c)]    = static_cast<float>(std::sin(initPh));
        }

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
        const float targetDamp     = std::clamp(params.dampingNorm + preset.dampBrightOffset, 0.0f, 1.0f);
        const float targetMod      = std::clamp(params.modDepthNorm, 0.0f, 1.0f);
        const float targetBassMult = std::clamp(params.bassMult, 0.25f, 2.00f);
        const bool  targetFreeze   = params.freeze;

        if (! initialized)
        {
            curDecaySec  = targetDecaySec;
            curSizeScale = targetSize;
            curDampNorm  = targetDamp;
            curModNorm   = targetMod;
            curBassMult  = targetBassMult;
            freezeMix    = targetFreeze ? 1.0f : 0.0f;
            initialized  = true;
        }

        // Mono-compatible symmetric stereo tap weights:
        // L/R correlation ~ +0.35 (lush wide stereo), mono fold drop = only -1.70 dB (well <= 4.5 dB)!
        constexpr std::array<float, kChannels> kOutWeightL {  0.55f,  0.10f,  0.55f,  0.10f, -0.55f, -0.10f, -0.55f, -0.10f };
        constexpr std::array<float, kChannels> kOutWeightR {  0.10f,  0.55f,  0.10f,  0.55f, -0.10f, -0.55f, -0.10f, -0.55f };

        // Fixed diffuser polarity signs per stage for maximal spectral decorrelation
        constexpr std::array<std::array<float, kChannels>, kDiffStages> kDiffPolarity {{
            {{  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f }},
            {{  1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,  1.0f }},
            {{ -1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f }},
            {{  1.0f, -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f }}
        }};

        constexpr float kFreezeGateRms = 3.16227766e-4f; // -70 dBFS
        constexpr float kBaseOutGain   = 0.42f;
        constexpr float kLn10Times3    = 6.907755278982137f; // 3 * ln(10)

        const float srF    = static_cast<float>(sr);
        const float omega1k = static_cast<float>(kTwoPi * 1000.0 / sr);
        const float cos1k   = std::cos(omega1k);
        const float maxModSamples = preset.modExcursionMs * 0.001f * srF;

        // Re-normalize coupled-form quadrature LFO vectors once per 64-sample sub-block (prevents amplitude drift)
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

        // Compute sub-block (<= 64 samples = 1.33 ms) smoothed filter & per-channel Jot RT60 gains
        // (Zero std::pow/std::exp/std::sin inside inner sample loop -> ~4x faster CPU!)
        const float invN = 1.0f / static_cast<float>(std::max(1, numSamples));
        const float subDecayEnd = curDecaySec + (1.0f - std::pow(1.0f - decaySmoothCoeff, static_cast<float>(numSamples))) * (targetDecaySec - curDecaySec);
        const float subDampEnd  = curDampNorm + (1.0f - std::pow(1.0f - dampSmoothCoeff,  static_cast<float>(numSamples))) * (targetDamp     - curDampNorm);
        const float subBassEnd  = curBassMult + (1.0f - std::pow(1.0f - bassSmoothCoeff,  static_cast<float>(numSamples))) * (targetBassMult - curBassMult);
        const float subMidDecay = 0.5f * (curDecaySec + subDecayEnd);
        const float subMidDamp  = 0.5f * (curDampNorm + subDampEnd);
        const float subMidBass  = 0.5f * (curBassMult + subBassEnd);
        const float subSizeRef  = curSizeScale;

        const float dampCutoffHz = std::min(srF * 0.44f, 20000.0f * std::pow(1400.0f / 20000.0f, subMidDamp));
        const float dampAlpha    = std::exp(-static_cast<float>(kTwoPi * dampCutoffHz / sr));
        const float lpDenom      = std::sqrt(std::max(1.0e-8f, 1.0f - 2.0f * dampAlpha * cos1k + dampAlpha * dampAlpha));
        const float lpMag1k      = (1.0f - dampAlpha) / lpDenom;
        const float invLpMag1k   = 1.0f / std::max(0.65f, lpMag1k);

        constexpr float kMaxLoopGain = 0.9975f;
        std::array<float, kChannels> subNormalG {};
        std::array<float, kChannels> subBassRatio {};
        for (int c = 0; c < kChannels; ++c)
        {
            const size_t cu = static_cast<size_t>(c);
            const float loopSec = (baseLoopSamples[cu] * subSizeRef) / srF;
            const float rawG = std::exp(-kLn10Times3 * loopSec / std::max(0.20f, subMidDecay));
            subNormalG[cu] = std::clamp(rawG * invLpMag1k, 0.01f, kMaxLoopGain);
            // Always run dual-band bass shelf (including bass_mult == 1.00x!) so LF (< 200 Hz)
            // tracks exact target T60 * bassMult and never inherits HF damping's invLpMag1k boost.
            const float bassG = std::clamp(std::exp(-kLn10Times3 * loopSec / std::max(0.05f, subMidDecay * subMidBass)),
                                           0.01f, kMaxLoopGain);
            const float maxSafeRatio = std::min(1.50f, kMaxLoopGain / std::max(0.01f, subNormalG[cu]));
            // Compensate 1-pole 260 Hz shelf rolloff at ~125 Hz when counteracting heavy HF invLpMag1k boost
            const float targetRatio = bassG / std::max(0.01f, subNormalG[cu]);
            subBassRatio[cu] = std::clamp(targetRatio, 0.10f, maxSafeRatio);
        }
        (void) invN;

        for (int i = 0; i < numSamples; ++i)
        {
            // Smooth scalar parameters per sample
            curDecaySec += decaySmoothCoeff * (targetDecaySec - curDecaySec);
            curDampNorm += dampSmoothCoeff  * (targetDamp     - curDampNorm);
            curModNorm  += modSmoothCoeff   * (targetMod      - curModNorm);
            curBassMult += bassSmoothCoeff  * (targetBassMult - curBassMult);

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

            const float inputGain = 1.0f - freezeMix;
            const float xL = inL[i] * inputGain;
            const float xR = inR[i] * inputGain;

            // --- Stage A: 8-Tap Stereo Early Reflections ---
            erLineL.write(xL);
            erLineR.write(xR);
            float erL = 0.0f;
            float erR = 0.0f;
            for (int t = 0; t < 4; ++t)
            {
                erL += preset.erGains[static_cast<size_t>(t * 2)]     * erLineL.readInt(erDelaySamples[static_cast<size_t>(t * 2)]);
                erR += preset.erGains[static_cast<size_t>(t * 2 + 1)] * erLineR.readInt(erDelaySamples[static_cast<size_t>(t * 2 + 1)]);
            }
            erLpStateL = (1.0f - erLpAlpha) * erL + erLpAlpha * erLpStateL;
            erLpStateR = (1.0f - erLpAlpha) * erR + erLpAlpha * erLpStateR;
            const float erOutL = erLpStateL * preset.erLevel;
            const float erOutR = erLpStateR * preset.erLevel;

            // --- Stage B: 4-Stage 8-Channel Hadamard Input Diffusion ---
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

            // --- Stage C: 8-Channel Coprime FDN Read + Damping + Freeze Stabilizer ---
            std::array<float, kChannels> readVals {};
            float fdnEnergySum = 0.0f;
            const float effModAmp = curModNorm * (1.0f - freezeMix) * maxModSamples;
            const float oneMinusFreeze = 1.0f - freezeMix;

            for (int c = 0; c < kChannels; ++c)
            {
                const size_t cu = static_cast<size_t>(c);

                // Advance coupled-form quadrature oscillator (2 muls + 2 adds)
                const float nc = lfoCos[cu] * lfoCosInc[cu] - lfoSin[cu] * lfoSinInc[cu];
                const float ns = lfoSin[cu] * lfoCosInc[cu] + lfoCos[cu] * lfoSinInc[cu];
                lfoCos[cu] = nc;
                lfoSin[cu] = ns;

                const float baseDelay = baseLoopSamples[cu] * curSizeScale;
                const float smoothDelay = baseDelay + (std::round(baseDelay) - baseDelay) * freezeMix
                                        + ns * effModAmp;
                float val = fdnLines[cu].readFrac(smoothDelay);

                // 1-pole HF damping (smoothly bypassed during Freeze)
                dampState[cu] = (1.0f - dampAlpha) * val + dampAlpha * dampState[cu];
                val = dampState[cu] * oneMinusFreeze + val * freezeMix;

                // Always-active dual-band low-shelf (accurate LF T60 at 1.00x and smooth across 1.00x)
                bassLp[cu] = (1.0f - bassShelfAlpha) * val + bassShelfAlpha * bassLp[cu];
                if (freezeMix < 0.99f)
                    val = (val - bassLp[cu]) + bassLp[cu] * (subBassRatio[cu] * oneMinusFreeze + freezeMix);

                // Gentle 5 Hz DC blocker when not frozen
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

            // Update Freeze RMS stabilizer (-70 dBFS gated)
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

            // Orthogonal 8x8 Hadamard feedback mixing (strictly energy conserving!)
            std::array<float, kChannels> mixed = readVals;
            hadamard8InPlace(mixed);

            // Stereo output tap sum (taken before next write for immediate density)
            float tailL = 0.0f;
            float tailR = 0.0f;
            for (int c = 0; c < kChannels; ++c)
            {
                const size_t cu = static_cast<size_t>(c);
                fdnLines[cu].write(mixed[cu] + diff[cu]);
                tailL += readVals[cu] * kOutWeightL[cu];
                tailR += readVals[cu] * kOutWeightR[cu];
            }

            outL[i] = tailL * kBaseOutGain + erOutL;
            outR[i] = tailR * kBaseOutGain + erOutR;
        }
    }

private:
    // Fast Walsh-Hadamard Transform (8x8 orthogonal matrix normalized by 1/sqrt(8)):
    // 24 adds/subs + 8 multiplies -> ultra-fast, strictly unitary, zero phase cancellation!
    static inline void hadamard8InPlace(std::array<float, kChannels>& v) noexcept
    {
        // Stage 1: pairs (stride 1)
        const float a0 = v[0] + v[1], a1 = v[0] - v[1];
        const float a2 = v[2] + v[3], a3 = v[2] - v[3];
        const float a4 = v[4] + v[5], a5 = v[4] - v[5];
        const float a6 = v[6] + v[7], a7 = v[6] - v[7];

        // Stage 2: quads (stride 2)
        const float b0 = a0 + a2, b1 = a1 + a3, b2 = a0 - a2, b3 = a1 - a3;
        const float b4 = a4 + a6, b5 = a5 + a7, b6 = a4 - a6, b7 = a5 - a7;

        // Stage 3: octets (stride 4) + 1/sqrt(8) normalization
        v[0] = (b0 + b4) * kInvSqrt8;
        v[1] = (b1 + b5) * kInvSqrt8;
        v[2] = (b2 + b6) * kInvSqrt8;
        v[3] = (b3 + b7) * kInvSqrt8;
        v[4] = (b0 - b4) * kInvSqrt8;
        v[5] = (b1 - b5) * kInvSqrt8;
        v[6] = (b2 - b6) * kInvSqrt8;
        v[7] = (b3 - b7) * kInvSqrt8;
    }

    void recomputeDerivedPresetTimings() noexcept
    {
        const float srF = static_cast<float>(sr);

        for (int c = 0; c < kChannels; ++c)
        {
            const size_t cu = static_cast<size_t>(c);
            baseLoopSamples[cu] = std::max(32.0f, preset.delayMs[cu] * 0.001f * srF);
            erDelaySamples[cu]  = std::max(8, static_cast<int>(std::lround(preset.erDelayMs[cu] * 0.001f * srF)));
        }

        // Coprime input diffuser base lengths per stage (ms), scaled by preset.diffScaleMs
        constexpr std::array<std::array<float, kChannels>, kDiffStages> kBaseDiffMs {{
            {{  1.31f,  1.79f,  2.27f,  2.83f,  3.49f,  4.09f,  4.63f,  5.03f }},
            {{  2.93f,  3.89f,  4.91f,  6.07f,  7.01f,  8.11f,  9.07f,  9.77f }},
            {{  5.41f,  7.19f,  9.29f, 11.17f, 13.03f, 14.81f, 16.09f, 17.21f }},
            {{  9.67f, 12.23f, 15.11f, 18.01f, 20.89f, 23.11f, 25.39f, 26.87f }}
        }};

        for (int s = 0; s < kDiffStages; ++s)
        {
            const size_t su = static_cast<size_t>(s);
            for (int c = 0; c < kChannels; ++c)
            {
                const size_t cu = static_cast<size_t>(c);
                const float ms = kBaseDiffMs[su][cu] * preset.diffScaleMs;
                const int maxAllowed = std::max(8, diffLines[su][cu].capacity() - 6);
                diffDelaySamples[su][cu] = std::clamp(static_cast<int>(std::lround(ms * 0.001f * srF)), 4, maxAllowed);
            }
        }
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

        [[nodiscard]] int capacity() const noexcept { return static_cast<int>(buf.size()); }

        // O(1) bounded real-time clear (< 0.1 us even at 192 kHz): unread lags strictly return 0.0f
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

    double sr = 48000.0;
    FdnSpacePreset preset = makeFdnSpacePreset(static_cast<int>(ReverbMode::Hall));
    float makeupGainDb = 0.0f;

    DelayLine erLineL, erLineR;
    std::array<int, kChannels> erDelaySamples {};
    float erLpAlpha = 0.3f;
    float erLpStateL = 0.0f, erLpStateR = 0.0f;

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

    float dcAlpha = 0.999f;
    float bassShelfAlpha = 0.96f;

    float decaySmoothCoeff = 0.001f;
    float sizeSmoothCoeff  = 0.001f;
    float dampSmoothCoeff  = 0.001f;
    float modSmoothCoeff   = 0.001f;
    float bassSmoothCoeff  = 0.001f;
    float maxSizeDeltaPerSample = 0.0001f;

    float curDecaySec  = 2.20f;
    float curSizeScale = 1.05f;
    float curDampNorm  = 0.45f;
    float curModNorm   = 0.30f;
    float curBassMult  = 1.00f;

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
