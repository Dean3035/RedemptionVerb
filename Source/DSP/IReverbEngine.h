#pragma once

namespace redemption::dsp
{

struct EngineParams
{
    float decaySec          = 2.20f; // 0.20 .. 20.0 s (Nonlin maps to 0.10 .. 1.20 s gate)
    float sizeNorm          = 0.55f; // 0.0 .. 1.0 -> 0.50x .. 1.50x
    float dampingNorm       = 0.45f; // 0.0 .. 1.0
    float modDepthNorm      = 0.30f; // 0.0 .. 1.0
    float bassMult          = 1.00f; // 0.25 .. 2.00 (active in Plate / FDN / Shimmer; disabled in Nonlin)
    float shimmerAmountNorm = 0.35f; // 0.0 .. 1.0 (active in Shimmer)
    int   shimmerPitchIndex = 0;     // 0 = +12st, 1 = +7st, 2 = Dual +/-7c (active in Shimmer)
    bool  freeze            = false;
};

class IReverbEngine
{
public:
    virtual ~IReverbEngine() = default;

    virtual void prepare(double sampleRate, int maxSubBlockSize) = 0;

    // Bounded synchronous buffer clearing (< 50 us budget on real-time thread).
    virtual void reset() noexcept = 0;

    virtual void processSubBlock(const float* inL, const float* inR,
                                 float* outL, float* outR,
                                 int numSamples,
                                 const EngineParams& params) noexcept = 0;

    [[nodiscard]] virtual float getMakeupGainDb() const noexcept { return 0.0f; }
};

} // namespace redemption::dsp
