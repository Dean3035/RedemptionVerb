#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace redemption::dsp
{

// Three-mode wet-signal tonal coloration with 20 ms click-free crossfade:
// - 0 (Clean):   bit-transparent passthrough
// - 1 (Warm):    gentle asymmetric soft-saturation (even+odd harmonics) + mild 10 kHz analog shelf rolloff
// - 2 (Vintage): 7.5 kHz anti-aliasing LPF + gentle 80s ~28 kHz clock hold + post-smoothing LPF + TPDF dither
//                (strictly avoids naive truncating bit-crush -> zero gritty tail crackle)
class ColorProcessor final
{
public:
    static constexpr double kPi = 3.14159265358979323846;

    void prepare(double sampleRate) noexcept
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        fadeStep = 1.0f / std::max(1.0f, static_cast<float>(0.020 * sr));

        // Warm 10 kHz gentle high-shelf (1-pole LP blend)
        warmShelfAlpha = std::exp(-static_cast<float>(2.0 * kPi * std::min(9500.0, sr * 0.40) / sr));
        // DC removal after asymmetric warm saturation (~12 Hz)
        warmDcAlpha = std::exp(-static_cast<float>(2.0 * kPi * 12.0 / sr));

        // Vintage 2nd-order Butterworth LPF at 7.2 kHz (ensures >= 6 dB rolloff above 10 kHz vs Clean)
        vintageLpG = std::tan(static_cast<float>(kPi * std::min(7200.0, sr * 0.35) / sr));
        // Gentle 80s clock step ratio (~28 kHz virtual sample clock)
        vintageClockInc = std::min(1.0f, static_cast<float>(28000.0 / sr));

        reset();
        initialized = false;
    }

    void reset() noexcept
    {
        resetWarmState();
        resetVintageState();
        warmWasActive = false;
        vintWasActive = false;

        wClean = 0.0f;
        wWarm  = 1.0f;
        wVint  = 0.0f;
    }

    void setTargetMode(int colorModeIndex) noexcept
    {
        targetMode = std::clamp(colorModeIndex, 0, 2);
        if (! initialized)
        {
            wClean = (targetMode == 0) ? 1.0f : 0.0f;
            wWarm  = (targetMode == 1) ? 1.0f : 0.0f;
            wVint  = (targetMode == 2) ? 1.0f : 0.0f;
            initialized = true;
        }
    }

    void processSubBlock(float* chL, float* chR, int numSamples) noexcept
    {
        const float tClean = (targetMode == 0) ? 1.0f : 0.0f;
        const float tWarm  = (targetMode == 1) ? 1.0f : 0.0f;
        const float tVint  = (targetMode == 2) ? 1.0f : 0.0f;

        // Fast bypass when settled on Clean
        if (targetMode == 0 && wClean >= 0.9999f && wWarm <= 1e-5f && wVint <= 1e-5f)
        {
            if (warmWasActive) { resetWarmState(); warmWasActive = false; }
            if (vintWasActive) { resetVintageState(); vintWasActive = false; }
            return;
        }

        const bool runWarm = (tWarm > 0.0f || wWarm > 1e-5f);
        const bool runVint = (tVint > 0.0f || wVint > 1e-5f);

        // Clear dormant branch filter/hold states before re-activation (eliminates stale clicks/bleed)
        if (runWarm && ! warmWasActive)
            resetWarmState();
        if (runVint && ! vintWasActive)
            resetVintageState();
        warmWasActive = runWarm;
        vintWasActive = runVint;

        constexpr float kButterK = 1.4142135623730951f;
        const float g  = vintageLpG;
        const float a1 = 1.0f / (1.0f + g * (g + kButterK));
        const float a2 = g * a1;
        const float a3 = g * a2;

        for (int i = 0; i < numSamples; ++i)
        {
            wClean = moveToward(wClean, tClean, fadeStep);
            wWarm  = moveToward(wWarm,  tWarm,  fadeStep);
            wVint  = moveToward(wVint,  tVint,  fadeStep);

            const float inL = chL[i];
            const float inR = chR[i];

            float warmOutL = inL;
            float warmOutR = inR;
            if (runWarm)
            {
                // Gentle asymmetric tape-like saturation (measurable 2nd + 3rd harmonics, musical warmth)
                const float drive = 1.65f;
                const float sL = std::tanh(drive * inL + 0.14f * inL * inL) / drive;
                const float sR = std::tanh(drive * inR + 0.14f * inR * inR) / drive;

                // Remove DC bias introduced by even-order asymmetry
                const float dcL = sL - warmDcX1L + warmDcAlpha * warmDcY1L;
                warmDcX1L = sL; warmDcY1L = dcL;
                const float dcR = sR - warmDcX1R + warmDcAlpha * warmDcY1R;
                warmDcX1R = sR; warmDcY1R = dcR;

                // Mild 10 kHz analog high-shelf smoothing (~ -3.5 dB top shimmer tame)
                warmLpL = (1.0f - warmShelfAlpha) * dcL + warmShelfAlpha * warmLpL;
                warmLpR = (1.0f - warmShelfAlpha) * dcR + warmShelfAlpha * warmLpR;
                warmOutL = 0.65f * dcL + 0.35f * warmLpL;
                warmOutR = 0.65f * dcR + 0.35f * warmLpR;
            }

            float vintOutL = inL;
            float vintOutR = inR;
            if (runVint)
            {
                // 1) Pre-anti-aliasing 2nd-order Butterworth 7.2 kHz LPF
                float preL, preR;
                {
                    const float v3 = inL - vPreIc2L;
                    const float v1 = a1 * vPreIc1L + a2 * v3;
                    const float v2 = vPreIc2L + a2 * vPreIc1L + a3 * v3;
                    vPreIc1L = 2.0f * v1 - vPreIc1L;
                    vPreIc2L = 2.0f * v2 - vPreIc2L;
                    preL = v2;
                }
                {
                    const float v3 = inR - vPreIc2R;
                    const float v1 = a1 * vPreIc1R + a2 * v3;
                    const float v2 = vPreIc2R + a2 * vPreIc1R + a3 * v3;
                    vPreIc1R = 2.0f * v1 - vPreIc1R;
                    vPreIc2R = 2.0f * v2 - vPreIc2R;
                    preR = v2;
                }

                // 2) Mild 80s virtual clock hold (~28 kHz) blended subtly + TPDF dither (zero low-level grit)
                vClockPhase += vintageClockInc;
                if (vClockPhase >= 1.0f)
                {
                    vClockPhase -= 1.0f;
                    vHoldL = preL;
                    vHoldR = preR;
                }
                const float dither = nextTpdfDither() * 1.5e-5f; // ~ -96 dBFS subtle TPDF
                const float clockedL = std::tanh(1.15f * (0.65f * preL + 0.35f * vHoldL) + dither) / 1.15f;
                const float clockedR = std::tanh(1.15f * (0.65f * preR + 0.35f * vHoldR) - dither) / 1.15f;

                // 3) Post-reconstruction 7.2 kHz LPF (guarantees clean > 10 dB rolloff above 10 kHz)
                {
                    const float v3 = clockedL - vPostIc2L;
                    const float v1 = a1 * vPostIc1L + a2 * v3;
                    const float v2 = vPostIc2L + a2 * vPostIc1L + a3 * v3;
                    vPostIc1L = 2.0f * v1 - vPostIc1L;
                    vPostIc2L = 2.0f * v2 - vPostIc2L;
                    vintOutL = v2;
                }
                {
                    const float v3 = clockedR - vPostIc2R;
                    const float v1 = a1 * vPostIc1R + a2 * v3;
                    const float v2 = vPostIc2R + a2 * vPostIc1R + a3 * v3;
                    vPostIc1R = 2.0f * v1 - vPostIc1R;
                    vPostIc2R = 2.0f * v2 - vPostIc2R;
                    vintOutR = v2;
                }
            }

            // Normalize blend weights so rapid 3-way switches never dip below unity (fixes -6 dB sag)
            const float wSum = wClean + wWarm + wVint;
            const float invW = (wSum > 1.0e-5f) ? (1.0f / wSum) : 1.0f;
            chL[i] = (wClean * inL + wWarm * warmOutL + wVint * vintOutL) * invW;
            chR[i] = (wClean * inR + wWarm * warmOutR + wVint * vintOutR) * invW;
        }

        if (wWarm <= 1.0e-5f && tWarm == 0.0f) { resetWarmState(); warmWasActive = false; }
        if (wVint <= 1.0e-5f && tVint == 0.0f) { resetVintageState(); vintWasActive = false; }
    }

private:
    void resetWarmState() noexcept
    {
        warmLpL = warmLpR = 0.0f;
        warmDcX1L = warmDcY1L = warmDcX1R = warmDcY1R = 0.0f;
    }

    void resetVintageState() noexcept
    {
        vPreIc1L = vPreIc2L = vPreIc1R = vPreIc2R = 0.0f;
        vPostIc1L = vPostIc2L = vPostIc1R = vPostIc2R = 0.0f;
        vHoldL = vHoldR = 0.0f;
        vClockPhase = 0.0f;
        rngState = 0x12345678u;
    }
    static inline float moveToward(float current, float target, float step) noexcept
    {
        if (current < target) return std::min(target, current + step);
        if (current > target) return std::max(target, current - step);
        return current;
    }

    inline float nextTpdfDither() noexcept
    {
        auto nextU = [this]() -> float {
            rngState = rngState * 1664525u + 1013904223u;
            return static_cast<float>((rngState >> 8) & 0x00FFFFFFu) * (1.0f / 16777216.0f);
        };
        return nextU() - nextU(); // [-1, +1] triangular PDF
    }

    double sr = 48000.0;
    float fadeStep = 0.001f;
    int targetMode = 1;
    bool initialized = false;

    float wClean = 0.0f, wWarm = 1.0f, wVint = 0.0f;
    bool warmWasActive = false;
    bool vintWasActive = false;

    float warmShelfAlpha = 0.3f;
    float warmDcAlpha    = 0.998f;
    float warmLpL = 0.0f, warmLpR = 0.0f;
    float warmDcX1L = 0.0f, warmDcY1L = 0.0f, warmDcX1R = 0.0f, warmDcY1R = 0.0f;

    float vintageLpG = 0.5f;
    float vintageClockInc = 0.58f;
    float vPreIc1L = 0.0f, vPreIc2L = 0.0f, vPreIc1R = 0.0f, vPreIc2R = 0.0f;
    float vPostIc1L = 0.0f, vPostIc2L = 0.0f, vPostIc1R = 0.0f, vPostIc2R = 0.0f;
    float vHoldL = 0.0f, vHoldR = 0.0f;
    float vClockPhase = 0.0f;
    std::uint32_t rngState = 0x12345678u;
};

} // namespace redemption::dsp
