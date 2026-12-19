#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "IReverbEngine.h"

namespace redemption::dsp
{

// Jon Dattorro (1997 JAES) Figure-8 Plate Reverb Engine:
// - Reference 29761 Hz topology adaptively scaled to any host sample rate (44.1 / 48 / 88.2 / 96 kHz)
// - 4 input allpass diffusers + figure-8 dual-loop tank (modulated allpass + delay + 1-pole damping
//   + Phase 3 low-shelf bass_mult hook + feedback decay + fixed allpass + delay) + 7+7 stereo multi-taps
// - Pre-allocated for 1.50x max size (0%..100% -> 0.50x..1.50x) with dynamic RT60 compensation
// - 15 ms smooth zero-drift Freeze (cuts input, g -> 1.0, bypasses damping, zeroes LFO modulation,
//   and runs a -70 dBFS-gated slow RMS stabilizer so 5s drift <= +/-1.5 dB & silent freeze < -100 dBFS)
class DattorroPlateEngine final : public IReverbEngine
{
public:
    static constexpr double kRefSampleRate = 29761.0;
    static constexpr double kTwoPi         = 6.28318530717958647692;
    static constexpr float  kMaxSizeScale  = 1.50f;
    static constexpr float  kMinSizeScale  = 0.50f;

    void prepare(double sampleRate, int /*maxSubBlockSize*/) override
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        srScale = static_cast<float>(sr / kRefSampleRate);

        // Input diffusers (fixed to srScale, independent of size)
        inApLen[0] = std::max(8, static_cast<int>(std::lround(142.0 * srScale)));
        inApLen[1] = std::max(8, static_cast<int>(std::lround(107.0 * srScale)));
        inApLen[2] = std::max(8, static_cast<int>(std::lround(379.0 * srScale)));
        inApLen[3] = std::max(8, static_cast<int>(std::lround(277.0 * srScale)));
        for (int i = 0; i < 4; ++i)
            inAp[i].allocate(inApLen[i] + 16);

        // Max LFO excursion (~16 samples at 29761 Hz)
        maxLfoExcursion = 16.0f * srScale;

        // Pre-allocate figure-8 tank delay elements for 1.50x max size + excursion + Hermite headroom
        const auto allocForRef = [&](double refLen, int extra) {
            return static_cast<int>(std::ceil(refLen * srScale * (kMaxSizeScale + 0.05))) + extra;
        };

        const int modExtra = static_cast<int>(std::ceil(maxLfoExcursion)) + 32;
        apA1.allocate(allocForRef(672.0,  modExtra));
        delA1.allocate(allocForRef(4453.0, 32));
        apA2.allocate(allocForRef(1800.0, 32));
        delA2.allocate(allocForRef(3720.0, 32));

        apB1.allocate(allocForRef(908.0,  modExtra));
        delB1.allocate(allocForRef(4217.0, 32));
        apB2.allocate(allocForRef(2656.0, 32));
        delB2.allocate(allocForRef(3163.0, 32));

        // Smoothing coefficients
        decaySmoothCoeff  = 1.0f - std::exp(-1.0f / static_cast<float>(0.030 * sr));
        sizeSmoothCoeff   = 1.0f - std::exp(-1.0f / static_cast<float>(0.040 * sr));
        dampSmoothCoeff   = 1.0f - std::exp(-1.0f / static_cast<float>(0.020 * sr));
        modSmoothCoeff    = 1.0f - std::exp(-1.0f / static_cast<float>(0.020 * sr));
        freezeRampStep    = 1.0f / std::max(1.0f, static_cast<float>(0.015 * sr));
        freezeRmsCoeff    = 1.0f - std::exp(-1.0f / static_cast<float>(0.100 * sr));
        freezeCaptureWait = std::max(1, static_cast<int>(std::lround(0.060 * sr)));

        // Slew cap on sizeScale per sample so longest tank line (4453 * srScale) moves <= 0.30 samples/sample,
        // preventing Doppler pitch screech & zipper violations during rapid 0%->100% size sweeps.
        maxSizeDeltaPerSample = 0.30f / std::max(1.0f, 4453.0f * srScale);

        // Input bandwidth LP (~16 kHz gentle tame) & tank DC blocker (~5 Hz)
        inBwAlpha = std::exp(-static_cast<float>(kTwoPi * std::min(16500.0, sr * 0.42) / sr));
        dcAlpha   = std::exp(-static_cast<float>(kTwoPi * 5.0 / sr));

        // Low-shelf crossover (~200 Hz) for v0.3 dual-band bass_mult damping (clean 125 Hz vs 1 kHz separation)
        bassShelfAlpha  = std::exp(-static_cast<float>(kTwoPi * 200.0 / sr));
        bassSmoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(0.025 * sr));

        // Quadrature LFO rates (prime ratio avoids beating)
        lfoIncA = static_cast<float>(kTwoPi * 0.71 / sr);
        lfoIncB = static_cast<float>(kTwoPi * 0.97 / sr);

        reset();
    }

    void reset() noexcept override
    {
        for (auto& ap : inAp)
            ap.clear();
        apA1.clear(); delA1.clear(); apA2.clear(); delA2.clear();
        apB1.clear(); delB1.clear(); apB2.clear(); delB2.clear();

        inBwState = 0.0f;
        tankAOut  = 0.0f;
        tankBOut  = 0.0f;
        dampStateA = 0.0f;
        dampStateB = 0.0f;
        bassLpA = 0.0f;
        bassLpB = 0.0f;
        dcX1A = dcY1A = dcX1B = dcY1B = 0.0f;

        lfoPhaseA = 0.0f;
        lfoPhaseB = 1.57079632679f; // quadrature offset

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

        // Effective mid-band half-loop time at sizeScale = 1.0 (in seconds, including allpass dispersion)
        constexpr float kBaseHalfLoopSec = 0.394f;
        constexpr float kOutputGain      = 0.36f;
        constexpr float kFreezeGateRms   = 3.16227766e-4f; // -70 dBFS

        const float omega1k = static_cast<float>(kTwoPi * 1000.0 / sr);
        const float cos1k   = std::cos(omega1k);

        for (int i = 0; i < numSamples; ++i)
        {
            // Smooth continuous parameters
            curDecaySec += decaySmoothCoeff * (targetDecaySec - curDecaySec);
            curDampNorm += dampSmoothCoeff  * (targetDamp     - curDampNorm);
            curModNorm  += modSmoothCoeff   * (targetMod      - curModNorm);
            curBassMult += bassSmoothCoeff  * (targetBassMult - curBassMult);

            // Freeze 15 ms linear ramp
            const float prevFreezeMix = freezeMix;
            if (targetFreeze)
                freezeMix = std::min(1.0f, freezeMix + freezeRampStep);
            else
                freezeMix = std::max(0.0f, freezeMix - freezeRampStep);

            if (targetFreeze && prevFreezeMix < 0.001f)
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

            // Hold size steady while frozen; otherwise smooth with Doppler-safe slew cap
            if (freezeMix < 0.5f)
            {
                const float rawDelta = sizeSmoothCoeff * (targetSize - curSizeScale);
                curSizeScale += std::clamp(rawDelta, -maxSizeDeltaPerSample, maxSizeDeltaPerSample);
            }

            // Compute damping 1-pole LP coefficient (0% -> 20 kHz, 50% -> ~5.3 kHz, 100% -> 1.4 kHz)
            const float dampCutoffHz = std::min(static_cast<float>(sr * 0.44),
                                                20000.0f * std::pow(1400.0f / 20000.0f, curDampNorm));
            const float dampAlpha = std::exp(-static_cast<float>(kTwoPi * dampCutoffHz / sr));

            // Analytical 1 kHz magnitude of 1-pole damping LP for ISO 3382 mid-band RT60 compensation
            const float lpDenom = std::sqrt(std::max(1.0e-8f, 1.0f - 2.0f * dampAlpha * cos1k + dampAlpha * dampAlpha));
            const float lpMag1k = (1.0f - dampAlpha) / lpDenom;

            // Dynamic size-compensated feedback gain: g = 10^(-3 * L_half(S) / T60) / |H_LP(1kHz)|
            constexpr float kMaxPlateGain = 0.9970f;
            const float halfLoopSec = curSizeScale * kBaseHalfLoopSec;
            const float rawG        = std::pow(10.0f, -3.0f * halfLoopSec / curDecaySec);
            const float normalG     = std::clamp(rawG / std::max(0.65f, lpMag1k), 0.01f, kMaxPlateGain);
            const float bassTargetG = std::clamp(std::pow(10.0f, -3.0f * halfLoopSec / std::max(0.05f, curDecaySec * curBassMult)),
                                                 0.01f, kMaxPlateGain);
            const float maxSafeRatio = std::min(1.50f, kMaxPlateGain / std::max(0.01f, normalG));
            const float shelfRatio   = std::clamp(bassTargetG / std::max(0.01f, normalG), 0.10f, maxSafeRatio);

            // Freeze stabilizer (active only after 60 ms into freeze AND only if signal > -70 dBFS)
            const float tankEnergy = 0.5f * (tankAOut * tankAOut + tankBOut * tankBOut);
            freezeRmsSq += freezeRmsCoeff * (tankEnergy - freezeRmsSq);
            const float currentTankRms = std::sqrt(std::max(0.0f, freezeRmsSq));

            if (freezeMix > 0.99f)
            {
                if (! freezeTargetCaptured)
                {
                    ++freezeCaptureCounter;
                    if (freezeCaptureCounter >= freezeCaptureWait)
                    {
                        freezeTargetCaptured = true;
                        // Cap target RMS safely so output peaks stay well <= 0 dBFS
                        freezeTargetRms = (currentTankRms > kFreezeGateRms)
                            ? std::min(currentTankRms, 0.25f)
                            : 0.0f;
                    }
                    freezeStabGain = 1.0f;
                }
                else if (freezeTargetRms > kFreezeGateRms)
                {
                    const float err = (freezeTargetRms - currentTankRms) / (freezeTargetRms + 1.0e-6f);
                    freezeStabGain = std::clamp(1.0f + 0.008f * err, 0.996f, 1.004f);
                }
                else
                {
                    // Silent freeze: strictly unity gain (never amplify noise floor!)
                    freezeStabGain = 1.0f;
                }
            }
            else
            {
                freezeStabGain = 1.0f;
            }

            const float effDecayG  = normalG * (1.0f - freezeMix) + freezeStabGain * freezeMix;
            const float inputGain  = 1.0f - freezeMix;
            const float effModAmp  = curModNorm * (1.0f - freezeMix) * maxLfoExcursion;

            // Advance quadrature LFOs
            lfoPhaseA += lfoIncA;
            if (lfoPhaseA >= static_cast<float>(kTwoPi)) lfoPhaseA -= static_cast<float>(kTwoPi);
            lfoPhaseB += lfoIncB;
            if (lfoPhaseB >= static_cast<float>(kTwoPi)) lfoPhaseB -= static_cast<float>(kTwoPi);

            const float lfoA = std::sin(lfoPhaseA) * effModAmp;
            const float lfoB = std::sin(lfoPhaseB) * effModAmp;

            // --- Input Bandwidth Filter + 4 Input Allpass Diffusers ---
            const float monoIn = 0.5f * (inL[i] + inR[i]) * inputGain;
            const float sideIn = 0.12f * (inL[i] - inR[i]) * inputGain;

            inBwState = (1.0f - inBwAlpha) * monoIn + inBwAlpha * inBwState;
            float diffused = inBwState;
            diffused = inAp[0].processInt(diffused, inApLen[0], 0.75f);
            diffused = inAp[1].processInt(diffused, inApLen[1], 0.75f);
            diffused = inAp[2].processInt(diffused, inApLen[2], 0.625f);
            diffused = inAp[3].processInt(diffused, inApLen[3], 0.625f);

            const float scaledRef = srScale * curSizeScale;
            auto smoothToIntInFreeze = [&](float rawDelay) noexcept -> float {
                return rawDelay + (std::round(rawDelay) - rawDelay) * freezeMix;
            };

            // --- Tank A (fed by diffused input + cross-coupled Tank B output) ---
            float a = (diffused + sideIn) + effDecayG * tankBOut;
            const float dApA1 = smoothToIntInFreeze(672.0f * scaledRef) + lfoA;
            a = apA1.processFrac(a, dApA1, -0.70f);
            delA1.write(a);
            a = delA1.readFrac(smoothToIntInFreeze(4453.0f * scaledRef));

            // 1-pole high-frequency damping (smoothly bypassed during Freeze)
            dampStateA = (1.0f - dampAlpha) * a + dampAlpha * dampStateA;
            a = dampStateA * (1.0f - freezeMix) + a * freezeMix;

            // Always-active dual-band low-shelf bass_mult (accurate LF T60 at 1.00x, smooth across 1.00x)
            bassLpA = (1.0f - bassShelfAlpha) * a + bassShelfAlpha * bassLpA;
            if (freezeMix < 0.99f)
            {
                const float lowPart = bassLpA;
                const float hiPart  = a - lowPart;
                a = hiPart + lowPart * (shelfRatio * (1.0f - freezeMix) + freezeMix);
            }

            // Gentle DC blocker when not frozen
            if (freezeMix < 0.99f)
            {
                const float dcOut = a - dcX1A + dcAlpha * dcY1A;
                dcX1A = a;
                dcY1A = dcOut;
                a = dcOut * (1.0f - freezeMix) + a * freezeMix;
            }

            a = apA2.processFrac(a, smoothToIntInFreeze(1800.0f * scaledRef), 0.50f);
            delA2.write(a);
            const float nextTankAOut = delA2.readFrac(smoothToIntInFreeze(3720.0f * scaledRef));

            // --- Tank B (fed by diffused input + cross-coupled Tank A output) ---
            float b = (diffused - sideIn) + effDecayG * tankAOut;
            const float dApB1 = smoothToIntInFreeze(908.0f * scaledRef) + lfoB;
            b = apB1.processFrac(b, dApB1, -0.70f);
            delB1.write(b);
            b = delB1.readFrac(smoothToIntInFreeze(4217.0f * scaledRef));

            dampStateB = (1.0f - dampAlpha) * b + dampAlpha * dampStateB;
            b = dampStateB * (1.0f - freezeMix) + b * freezeMix;

            bassLpB = (1.0f - bassShelfAlpha) * b + bassShelfAlpha * bassLpB;
            if (freezeMix < 0.99f)
            {
                const float lowPart = bassLpB;
                const float hiPart  = b - lowPart;
                b = hiPart + lowPart * (shelfRatio * (1.0f - freezeMix) + freezeMix);
            }

            if (freezeMix < 0.99f)
            {
                const float dcOut = b - dcX1B + dcAlpha * dcY1B;
                dcX1B = b;
                dcY1B = dcOut;
                b = dcOut * (1.0f - freezeMix) + b * freezeMix;
            }

            b = apB2.processFrac(b, smoothToIntInFreeze(2656.0f * scaledRef), 0.50f);
            delB2.write(b);
            const float nextTankBOut = delB2.readFrac(smoothToIntInFreeze(3163.0f * scaledRef));

            tankAOut = nextTankAOut;
            tankBOut = nextTankBOut;

            // --- Dattorro 1997 7+7 Multi-Tap Stereo Output + subtle immediate plate bloom tap ---
            float yL = 0.22f * delB1.readFrac(28.0f * srScale);
            yL += 0.6f * delB1.readFrac(266.0f  * scaledRef);
            yL += 0.6f * delB1.readFrac(2974.0f * scaledRef);
            yL -= 0.6f * apB2.readDelayFrac(1913.0f * scaledRef);
            yL += 0.6f * delB2.readFrac(1996.0f * scaledRef);
            yL -= 0.6f * delA1.readFrac(1990.0f * scaledRef);
            yL -= 0.6f * apA2.readDelayFrac(187.0f  * scaledRef);
            yL -= 0.6f * delA2.readFrac(1066.0f * scaledRef);

            float yR = 0.22f * delA1.readFrac(37.0f * srScale);
            yR += 0.6f * delA1.readFrac(353.0f  * scaledRef);
            yR += 0.6f * delA1.readFrac(3627.0f * scaledRef);
            yR -= 0.6f * apA2.readDelayFrac(1228.0f * scaledRef);
            yR += 0.6f * delA2.readFrac(2673.0f * scaledRef);
            yR -= 0.6f * delB1.readFrac(2111.0f * scaledRef);
            yR -= 0.6f * apB2.readDelayFrac(335.0f  * scaledRef);
            yR -= 0.6f * delB2.readFrac(121.0f  * scaledRef);

            // Natural EMT-140 steel-plate stereo transducer cross-coupling (k=0.14, energy-normalized):
            // lifts raw Plate IACC from ~0.0 to ~+0.26 so 100%-wet Plate presets stay mono-safe (>= +0.10 IACC).
            constexpr float kPlateCross = 0.14f;
            constexpr float kPlateNorm  = 0.99034f; // 1 / sqrt(1 + 0.14^2)
            outL[i] = (yL + kPlateCross * yR) * (kOutputGain * kPlateNorm);
            outR[i] = (yR + kPlateCross * yL) * (kOutputGain * kPlateNorm);
        }
    }

private:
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

        // 4-point Catmull-Rom / Hermite cubic interpolation (exact y0 when frac == 0.0f)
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

    struct Allpass
    {
        DelayLine line;

        void allocate(int minSamples) { line.allocate(minSamples); }
        void clear() noexcept { line.clear(); }

        [[nodiscard]] inline float processInt(float x, int delaySamples, float g) noexcept
        {
            const float dOut = line.readInt(delaySamples);
            const float v = x - g * dOut;
            line.write(v);
            return dOut + g * v;
        }

        [[nodiscard]] inline float processFrac(float x, float delaySamples, float g) noexcept
        {
            const float dOut = line.readFrac(delaySamples);
            const float v = x - g * dOut;
            line.write(v);
            return dOut + g * v;
        }

        [[nodiscard]] inline float readDelayFrac(float delaySamples) const noexcept
        {
            return line.readFrac(delaySamples);
        }
    };

    double sr = 48000.0;
    float srScale = 1.61285f;
    float maxLfoExcursion = 25.8f;

    Allpass inAp[4];
    int inApLen[4] { 229, 173, 611, 447 };

    Allpass   apA1, apA2, apB1, apB2;
    DelayLine delA1, delA2, delB1, delB2;

    float inBwAlpha = 0.2f;
    float inBwState = 0.0f;
    float dcAlpha = 0.999f;
    float dcX1A = 0.0f, dcY1A = 0.0f, dcX1B = 0.0f, dcY1B = 0.0f;
    float bassShelfAlpha = 0.96f;
    float bassLpA = 0.0f, bassLpB = 0.0f;

    float tankAOut = 0.0f, tankBOut = 0.0f;
    float dampStateA = 0.0f, dampStateB = 0.0f;

    float lfoPhaseA = 0.0f, lfoPhaseB = 1.57079632679f;
    float lfoIncA = 0.0f, lfoIncB = 0.0f;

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
