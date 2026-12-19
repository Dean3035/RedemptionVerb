#include "PluginProcessor.h"
#include "UI/PluginEditor.h"

#include <cmath>

RedemptionVerbProcessor::RedemptionVerbProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "RedemptionVerbParams", createParameterLayout())
{
    using namespace redemption::presets;

    modeParam          = apvts.getRawParameterValue(kModeParamId);
    mixParam           = apvts.getRawParameterValue(kMixParamId);
    preDelayMsParam    = apvts.getRawParameterValue(kPreDelayMsParamId);
    preDelaySyncParam  = apvts.getRawParameterValue(kPreDelaySyncParamId);
    decaySecParam      = apvts.getRawParameterValue(kDecaySecParamId);
    sizeParam          = apvts.getRawParameterValue(kSizeParamId);
    dampingParam       = apvts.getRawParameterValue(kDampingParamId);
    modDepthParam      = apvts.getRawParameterValue(kModDepthParamId);
    lowCutHzParam      = apvts.getRawParameterValue(kLowCutHzParamId);
    highCutHzParam     = apvts.getRawParameterValue(kHighCutHzParamId);
    duckingParam       = apvts.getRawParameterValue(kDuckingParamId);
    colorModeParam     = apvts.getRawParameterValue(kColorModeParamId);
    widthParam         = apvts.getRawParameterValue(kWidthParamId);
    bassMultParam      = apvts.getRawParameterValue(kBassMultParamId);
    shimmerAmountParam = apvts.getRawParameterValue(kShimmerAmountParamId);
    shimmerPitchParam  = apvts.getRawParameterValue(kShimmerPitchParamId);
    bypassParam        = apvts.getRawParameterValue(kBypassParamId);
    lowCutSlopeParam   = apvts.getRawParameterValue(kLowCutSlopeParamId);
    highCutSlopeParam  = apvts.getRawParameterValue(kHighCutSlopeParamId);

    jassert(modeParam && mixParam && preDelayMsParam && preDelaySyncParam
         && decaySecParam && sizeParam && dampingParam && modDepthParam
         && lowCutHzParam && highCutHzParam && duckingParam && colorModeParam
         && widthParam && bassMultParam && shimmerAmountParam && shimmerPitchParam
         && bypassParam && lowCutSlopeParam && highCutSlopeParam);

    // Wire all 5 engine instances: Plate + Dual FDN A/B + Shimmer + Nonlin
    engineSwitcher.setEngines(&plateEngine, &fdnSlotA, &fdnSlotB, &shimmerEngine, &nonlinEngine);

    // Unified loudness calibration offsets (anchored to Plate = 0.0 dB @ -18 dBFS pink noise)
    engineSwitcher.setModeMakeupGainDb(static_cast<int>(redemption::dsp::ReverbMode::Plate),      0.00f);
    engineSwitcher.setModeMakeupGainDb(static_cast<int>(redemption::dsp::ReverbMode::Room),      -0.89f);
    engineSwitcher.setModeMakeupGainDb(static_cast<int>(redemption::dsp::ReverbMode::Chamber),   +0.93f);
    engineSwitcher.setModeMakeupGainDb(static_cast<int>(redemption::dsp::ReverbMode::Hall),      +2.86f);
    engineSwitcher.setModeMakeupGainDb(static_cast<int>(redemption::dsp::ReverbMode::Cathedral), +4.28f);
    engineSwitcher.setModeMakeupGainDb(static_cast<int>(redemption::dsp::ReverbMode::Space),     +5.01f);
    engineSwitcher.setModeMakeupGainDb(static_cast<int>(redemption::dsp::ReverbMode::Shimmer),   +5.17f);
    engineSwitcher.setModeMakeupGainDb(static_cast<int>(redemption::dsp::ReverbMode::Nonlin),    +5.44f);

    // Register lock-free modification listener on all tonal/DSP parameters (excluding bypass)
    for (const char* id : redemption::presets::kV10ParamIds)
    {
        if (std::string(id) != redemption::presets::kBypassParamId)
            apvts.addParameterListener(id, this);
    }

    // Initialize both A/B slots to default parameter values & preset identity ("默认")
    {
        const juce::ScopedLock sl(stateLock);
        const auto initialSnap = captureCurrentSlotSnapshotLocked();
        abSlots[0] = initialSnap;
        abSlots[1] = initialSnap;
    }
}

RedemptionVerbProcessor::~RedemptionVerbProcessor()
{
    for (const char* id : redemption::presets::kV10ParamIds)
    {
        if (std::string(id) != redemption::presets::kBypassParamId)
            apvts.removeParameterListener(id, this);
    }
}

void RedemptionVerbProcessor::parameterChanged(const juce::String& /*parameterID*/, float /*newValue*/)
{
    // Strictly lock-free atomic write (safe even if invoked on audio thread during host automation)
    if (suppressModifyCounter.load(std::memory_order_relaxed) == 0)
        presetModifiedFlag.store(true, std::memory_order_relaxed);
}

juce::AudioProcessorParameter* RedemptionVerbProcessor::getBypassParameter() const
{
    return apvts.getParameter(redemption::presets::kBypassParamId);
}

bool RedemptionVerbProcessor::isBypassed() const noexcept
{
    return bypassParam != nullptr && bypassParam->load(std::memory_order_relaxed) >= 0.5f;
}

juce::AudioProcessorValueTreeState::ParameterLayout RedemptionVerbProcessor::createParameterLayout()
{
    using namespace redemption::presets;
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    auto makeSkewedRange = [](float lo, float hi, float mid, float step = 0.0f) {
        juce::NormalisableRange<float> r(lo, hi, step);
        r.setSkewForCentre(mid);
        return r;
    };

    // #1 mode (fixed 8 enum slots for VST3 automation stability)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { kModeParamId, 1 },
        juce::String::fromUTF8("空间模式"),
        getModeSlotDisplayNames(),
        0));

    // #2 mix (0% ~ 100%, default 0% pure dry on fresh load)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kMixParamId, 1 },
        juce::String::fromUTF8("干湿比"),
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f),
        0.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // #3 pre_delay_ms (0 ~ 250 ms, default 20 ms)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kPreDelayMsParamId, 1 },
        juce::String::fromUTF8("预延迟"),
        makeSkewedRange(0.0f, 250.0f, 60.0f, 0.1f),
        20.0f,
        juce::AudioParameterFloatAttributes().withLabel("ms")));

    // #4 pre_delay_sync (9 divisions, default 自由)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { kPreDelaySyncParamId, 1 },
        juce::String::fromUTF8("节拍同步"),
        getPreDelaySyncDisplayNames(),
        0));

    // #5 decay_sec (0.20 ~ 20.0 s log, default 2.20 s)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kDecaySecParamId, 1 },
        juce::String::fromUTF8("衰减时间"),
        makeSkewedRange(0.20f, 20.0f, 2.50f, 0.01f),
        2.20f,
        juce::AudioParameterFloatAttributes().withLabel("s")));

    // #6 size (0% ~ 100% -> 0.50x ~ 1.50x, default 55%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kSizeParamId, 1 },
        juce::String::fromUTF8("空间大小"),
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f),
        55.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // #7 damping (0% ~ 100%, default 45%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kDampingParamId, 1 },
        juce::String::fromUTF8("高频阻尼"),
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f),
        45.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // #8 mod_depth (0% ~ 100%, default 30%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kModDepthParamId, 1 },
        juce::String::fromUTF8("调制深度"),
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f),
        30.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // #9 low_cut_hz (20 ~ 1000 Hz log, default 140 Hz)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kLowCutHzParamId, 1 },
        juce::String::fromUTF8("低切"),
        makeSkewedRange(20.0f, 1000.0f, 180.0f, 0.5f),
        140.0f,
        juce::AudioParameterFloatAttributes().withLabel("Hz")));

    // #10 high_cut_hz (1500 ~ 20000 Hz log, default 9500 Hz)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kHighCutHzParamId, 1 },
        juce::String::fromUTF8("高切"),
        makeSkewedRange(1500.0f, 20000.0f, 6000.0f, 1.0f),
        9500.0f,
        juce::AudioParameterFloatAttributes().withLabel("Hz")));

    // #11 ducking (0% ~ 100%, default 0%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kDuckingParamId, 1 },
        juce::String::fromUTF8("智能闪避"),
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f),
        0.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // #12 color_mode (清澈现代 / 温暖模拟 / 复古颗粒, default 温暖模拟)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { kColorModeParamId, 1 },
        juce::String::fromUTF8("质感染色"),
        getColorModeDisplayNames(),
        1));

    // #13 width (M/S stereo width 0% ~ 150%, default 100%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kWidthParamId, 1 },
        juce::String::fromUTF8("立体声宽度"),
        juce::NormalisableRange<float>(0.0f, 150.0f, 0.1f),
        100.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // #14 bass_mult (LF decay multiplier 0.25x ~ 2.00x, default 1.00x)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kBassMultParamId, 1 },
        juce::String::fromUTF8("低频倍率"),
        makeSkewedRange(0.25f, 2.00f, 1.00f, 0.01f),
        1.00f,
        juce::AudioParameterFloatAttributes().withLabel("x")));

    // #15 shimmer_amount (Shimmer feedback pitch-shift blend 0% ~ 100%, default 35%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kShimmerAmountParamId, 1 },
        juce::String::fromUTF8("仙气比例"),
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f),
        35.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // #16 shimmer_pitch (+12st / +7st / 双声部, default +12st)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { kShimmerPitchParamId, 1 },
        juce::String::fromUTF8("仙气音程"),
        getShimmerPitchDisplayNames(),
        0));

    // #17 bypass (关=生效 / 开=旁通, default false)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID { kBypassParamId, 1 },
        juce::String::fromUTF8("旁通"),
        false));

    // #18 low_cut_slope (12 dB / 24 dB / 36 dB, default 12 dB)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { kLowCutSlopeParamId, 1 },
        juce::String::fromUTF8("低切斜率"),
        getFilterSlopeDisplayNames(),
        0));

    // #19 high_cut_slope (12 dB / 24 dB / 36 dB, default 12 dB)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { kHighCutSlopeParamId, 1 },
        juce::String::fromUTF8("高切斜率"),
        getFilterSlopeDisplayNames(),
        0));

    return layout;
}

bool RedemptionVerbProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto mainIn  = layouts.getMainInputChannelSet();
    const auto mainOut = layouts.getMainOutputChannelSet();

    if (mainOut != juce::AudioChannelSet::stereo())
        return false;

    return (mainIn == juce::AudioChannelSet::stereo()
         || mainIn == juce::AudioChannelSet::mono());
}

void RedemptionVerbProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    const double sr = sampleRate > 0.0 ? sampleRate : 48000.0;
    preparedSampleRate.store(sr, std::memory_order_relaxed);
    lastObservedBlockSize.store(samplesPerBlock, std::memory_order_relaxed);
    lastInputChannelCount.store(getTotalNumInputChannels(), std::memory_order_relaxed);

    preDelay.prepare(sr);
    inputFilter.prepare(sr);
    engineSwitcher.prepare(sr, redemption::dsp::kSubBlockSize);
    colorProcessor.prepare(sr);
    stereoWidthAndPhase.prepare(sr);
    smartDucker.prepare(sr);
    spectrumFifo.reset();

    mixSmoothCoeff    = 1.0f - std::exp(-1.0f / static_cast<float>(0.015 * sr));
    mixInitialized    = false;
    bypassInitialized = false;

    dryScratchL.fill(0.0f); dryScratchR.fill(0.0f);
    preScratchL.fill(0.0f); preScratchR.fill(0.0f);
    wetScratchL.fill(0.0f); wetScratchR.fill(0.0f);
    zeroScratch.fill(0.0f);

    inputPeakL.store(0.0f, std::memory_order_relaxed);
    inputPeakR.store(0.0f, std::memory_order_relaxed);
    outputPeakL.store(0.0f, std::memory_order_relaxed);
    outputPeakR.store(0.0f, std::memory_order_relaxed);
    dryRmsLevel.store(0.0f, std::memory_order_relaxed);
    wetRmsLevel.store(0.0f, std::memory_order_relaxed);
    duckingGrDb.store(0.0f, std::memory_order_relaxed);
    stereoCorrelation.store(1.0f, std::memory_order_relaxed);
}

void RedemptionVerbProcessor::releaseResources()
{
    preDelay.reset();
    inputFilter.reset();
    engineSwitcher.reset();
    colorProcessor.reset();
    stereoWidthAndPhase.reset();
    smartDucker.reset();
    spectrumFifo.reset();
}

int RedemptionVerbProcessor::getRequestedModeIndex() const noexcept
{
    if (modeParam == nullptr)
        return 0;
    const int idx = static_cast<int>(std::lround(modeParam->load(std::memory_order_relaxed)));
    return juce::jlimit(0, redemption::dsp::kTotalModeSlots - 1, idx);
}

void RedemptionVerbProcessor::processSubBlock(float* chL, float* chR, int numSamples,
                                              int safeModeIdx, double effectiveBpm, bool captureUiTelemetry,
                                              float& inPeakL, float& inPeakR, float& outPeakL, float& outPeakR,
                                              float& drySqSum, float& wetSqSum) noexcept
{
    // 1. Copy dry input (defensively sanitizing NaN/Inf at boundary)
    for (int i = 0; i < numSamples; ++i)
    {
        const float xL = std::isfinite(chL[i]) ? chL[i] : 0.0f;
        const float xR = std::isfinite(chR[i]) ? chR[i] : 0.0f;
        dryScratchL[static_cast<size_t>(i)] = xL;
        dryScratchR[static_cast<size_t>(i)] = xR;
    }

    // 2. Read atomic parameter targets (strictly zero locks, zero ValueTree)
    const float targetMixNorm = std::clamp(mixParam->load(std::memory_order_relaxed) * 0.01f, 0.0f, 1.0f);
    const float targetBypass  = (bypassParam->load(std::memory_order_relaxed) >= 0.5f) ? 1.0f : 0.0f;
    const float freePreMs     = preDelayMsParam->load(std::memory_order_relaxed);
    const int   syncIdx       = static_cast<int>(std::lround(preDelaySyncParam->load(std::memory_order_relaxed)));
    const float lowCutHz      = lowCutHzParam->load(std::memory_order_relaxed);
    const float highCutHz     = highCutHzParam->load(std::memory_order_relaxed);
    const int   lowSlopeIdx   = juce::jlimit(0, 2, static_cast<int>(std::lround(lowCutSlopeParam->load(std::memory_order_relaxed))));
    const int   highSlopeIdx  = juce::jlimit(0, 2, static_cast<int>(std::lround(highCutSlopeParam->load(std::memory_order_relaxed))));
    const float duckNorm      = std::clamp(duckingParam->load(std::memory_order_relaxed) * 0.01f, 0.0f, 1.0f);
    const int   colorIdx      = static_cast<int>(std::lround(colorModeParam->load(std::memory_order_relaxed)));
    const float widthPct      = widthParam->load(std::memory_order_relaxed);

    redemption::dsp::EngineParams engParams;
    engParams.decaySec          = decaySecParam->load(std::memory_order_relaxed);
    engParams.sizeNorm          = std::clamp(sizeParam->load(std::memory_order_relaxed) * 0.01f, 0.0f, 1.0f);
    engParams.dampingNorm       = std::clamp(dampingParam->load(std::memory_order_relaxed) * 0.01f, 0.0f, 1.0f);
    engParams.modDepthNorm      = std::clamp(modDepthParam->load(std::memory_order_relaxed) * 0.01f, 0.0f, 1.0f);
    engParams.bassMult          = std::clamp(bassMultParam->load(std::memory_order_relaxed), 0.25f, 2.00f);
    engParams.shimmerAmountNorm = std::clamp(shimmerAmountParam->load(std::memory_order_relaxed) * 0.01f, 0.0f, 1.0f);
    engParams.shimmerPitchIndex = juce::jlimit(0, 2, static_cast<int>(std::lround(shimmerPitchParam->load(std::memory_order_relaxed))));
    engParams.freeze            = false;

    if (! mixInitialized)
    {
        currentMixNorm = targetMixNorm;
        mixInitialized = true;
    }
    if (! bypassInitialized)
    {
        currentBypassNorm = targetBypass;
        bypassInitialized = true;
    }

    // 3. Dual-tap click/pitch-free Pre-Delay
    const double targetPreDelayMs = redemption::dsp::DualTapPreDelay::computeTargetMs(freePreMs, syncIdx, effectiveBpm);
    preDelay.setTargetDelayMs(targetPreDelayMs);
    preDelay.processSubBlock(dryScratchL.data(), dryScratchR.data(),
                             preScratchL.data(), preScratchR.data(), numSamples);

    // 4. 12 / 24 / 36 dB/oct Independent Input Low-Cut & High-Cut Butterworth SVF
    inputFilter.setTargets(lowCutHz, highCutHz, lowSlopeIdx, highSlopeIdx);
    inputFilter.processSubBlock(preScratchL.data(), preScratchR.data(), numSamples);

    // 5. Multi-Engine Switcher -> Plate / Dual-Slot 8ch Hadamard FDN / Shimmer / Nonlin
    engineSwitcher.processSubBlock(safeModeIdx,
                                   preScratchL.data(), preScratchR.data(),
                                   wetScratchL.data(), wetScratchR.data(),
                                   numSamples, engParams);

    // 6. Three-mode Tonal Coloration (Clean / Warm / Vintage)
    colorProcessor.setTargetMode(colorIdx);
    colorProcessor.processSubBlock(wetScratchL.data(), wetScratchR.data(), numSamples);

    // 7. M/S Stereo Width (0%..150%) on wet path (phase correlation measured on actual output bus in step 10)
    stereoWidthAndPhase.processWidthSubBlock(wetScratchL.data(), wetScratchR.data(), numSamples, widthPct);

    // 8. SmartDucker (single-stage dB-domain 8ms/80ms smooth, up to -18 dB)
    smartDucker.processSubBlock(dryScratchL.data(), dryScratchR.data(),
                                wetScratchL.data(), wetScratchR.data(),
                                numSamples, duckNorm);

    // 9. Equal-Power Dry/Wet Mix + 15 ms Click-Free Soft Bypass + Piecewise +6 dBFS Soft Limiter
    constexpr float kHalfPi = 1.5707963267948966f;
    for (int i = 0; i < numSamples; ++i)
    {
        currentMixNorm    += mixSmoothCoeff * (targetMixNorm - currentMixNorm);
        currentBypassNorm += mixSmoothCoeff * (targetBypass  - currentBypassNorm);

        const float dL = dryScratchL[static_cast<size_t>(i)];
        const float dR = dryScratchR[static_cast<size_t>(i)];

        float outL = dL;
        float outR = dR;
        float effWetL = 0.0f;
        float effWetR = 0.0f;

        if (currentBypassNorm >= 0.99999f && targetBypass >= 0.5f)
        {
            outL = redemption::dsp::softClipPiecewise(dL);
            outR = redemption::dsp::softClipPiecewise(dR);
        }
        else
        {
            // Snap exact mix endpoints to guarantee 0.0 passthrough error at 0% and zero dry bleed at 100%
            float dryGain, wetGain;
            if (currentMixNorm <= 1.0e-5f && targetMixNorm <= 1.0e-5f)
            {
                dryGain = 1.0f;
                wetGain = 0.0f;
            }
            else if (currentMixNorm >= 0.99999f && targetMixNorm >= 0.99999f)
            {
                dryGain = 0.0f;
                wetGain = 1.0f;
            }
            else
            {
                dryGain = std::cos(currentMixNorm * kHalfPi);
                wetGain = std::sin(currentMixNorm * kHalfPi);
            }

            const float wL = wetScratchL[static_cast<size_t>(i)];
            const float wR = wetScratchR[static_cast<size_t>(i)];
            const float procL = dL * dryGain + wL * wetGain;
            const float procR = dR * dryGain + wR * wetGain;

            const float b = (currentBypassNorm <= 1.0e-5f && targetBypass <= 0.5f) ? 0.0f : currentBypassNorm;
            const float activeScale = 1.0f - b;
            effWetL = wL * wetGain * activeScale;
            effWetR = wR * wetGain * activeScale;
            outL = redemption::dsp::softClipPiecewise(procL * activeScale + dL * b);
            outR = redemption::dsp::softClipPiecewise(procR * activeScale + dR * b);
        }

        chL[i] = outL;
        chR[i] = outR;

        if (captureUiTelemetry)
        {
            // Reuse preScratch (unused after step 5) for actual audible wet contribution -> zero false spectrum at mix = 0%
            preScratchL[static_cast<size_t>(i)] = effWetL;
            preScratchR[static_cast<size_t>(i)] = effWetR;

            inPeakL  = juce::jmax(inPeakL,  std::abs(dL));
            inPeakR  = juce::jmax(inPeakR,  std::abs(dR));
            outPeakL = juce::jmax(outPeakL, std::abs(outL));
            outPeakR = juce::jmax(outPeakR, std::abs(outR));
            drySqSum += 0.5f * (dL * dL + dR * dR);

            const bool wetActive = (targetBypass < 0.5f) && (currentMixNorm > 1.0e-4f);
            if (wetActive)
            {
                const float wL = wetScratchL[static_cast<size_t>(i)];
                const float wR = wetScratchR[static_cast<size_t>(i)];
                // Slight visual boost for low insert mix settings so the wet LED trail stays clear without misleading at mix=0%
                const float visWetScale = juce::jmax(std::sin(currentMixNorm * kHalfPi), 0.35f) * (1.0f - currentBypassNorm);
                wetSqSum += 0.5f * (wL * wL + wR * wR) * visWetScale * visWetScale;
            }
        }
    }

    // 10. Push actual Dry & Audible Wet into Lock-Free FFT FIFO + analyze actual output bus phase correlation (ONLY when GUI visible)
    if (captureUiTelemetry)
    {
        spectrumFifo.pushMonoSummed(dryScratchL.data(), dryScratchR.data(),
                                    preScratchL.data(), preScratchR.data(),
                                    numSamples);
        stereoWidthAndPhase.analyzeCorrelationSubBlock(chL, chR, numSamples);
    }
}

void RedemptionVerbProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;
    midiMessages.clear();

    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    const int totalIn  = getTotalNumInputChannels();
    const int totalOut = getTotalNumOutputChannels();
    const int bufCh    = buffer.getNumChannels();

    lastInputChannelCount.store(totalIn, std::memory_order_relaxed);
    lastObservedBlockSize.store(numSamples, std::memory_order_relaxed);

    for (int ch = 2; ch < bufCh; ++ch)
        buffer.clear(ch, 0, numSamples);

    if (bufCh < 2 || totalOut < 2)
    {
        buffer.clear();
        return;
    }

    // Mono -> Stereo: duplicate ch0 to ch1 as equal-amplitude dry stereo input
    if (totalIn == 1)
    {
        buffer.copyFrom(1, 0, buffer, 0, 0, numSamples);
    }
    else if (totalIn == 0)
    {
        buffer.clear(0, 0, numSamples);
        buffer.clear(1, 0, numSamples);
    }

    // Read host BPM (fallback strictly to 120 BPM when offline / unavailable)
    double effectiveBpm = 120.0;
    const double overrideBpm = offlineBpmOverride.load(std::memory_order_relaxed);
    if (overrideBpm >= 20.0 && overrideBpm <= 300.0)
    {
        effectiveBpm = overrideBpm;
    }
    else if (auto* ph = getPlayHead())
    {
        if (const auto pos = ph->getPosition())
        {
            if (const auto bpmOpt = pos->getBpm())
            {
                if (*bpmOpt >= 20.0 && *bpmOpt <= 300.0)
                    effectiveBpm = *bpmOpt;
            }
        }
    }
    lastHostBpm.store(effectiveBpm, std::memory_order_relaxed);

    const int rawModeIdx  = getRequestedModeIndex();
    const int safeModeIdx = redemption::dsp::resolveSafeModeIndex(rawModeIdx, redemption::dsp::kMaxEnabledModeIndex);
    activeResolvedModeIndex.store(safeModeIdx, std::memory_order_relaxed);

    const bool uiVisible = editorVisible.load(std::memory_order_relaxed);
    float blockInPeakL  = 0.0f;
    float blockInPeakR  = 0.0f;
    float blockOutPeakL = 0.0f;
    float blockOutPeakR = 0.0f;
    float blockDrySqSum = 0.0f;
    float blockWetSqSum = 0.0f;

    // Fixed 64-sample sub-block chunking loop
    int offset = 0;
    while (offset < numSamples)
    {
        const int subBlockSamples = juce::jmin(redemption::dsp::kSubBlockSize, numSamples - offset);
        float* chL = buffer.getWritePointer(0, offset);
        float* chR = buffer.getWritePointer(1, offset);

        processSubBlock(chL, chR, subBlockSamples, safeModeIdx, effectiveBpm, uiVisible,
                        blockInPeakL, blockInPeakR, blockOutPeakL, blockOutPeakR,
                        blockDrySqSum, blockWetSqSum);

        offset += subBlockSamples;
    }

    if (uiVisible)
    {
        const bool bypassedNow = isBypassed();
        const float invN = 1.0f / static_cast<float>(juce::jmax(1, numSamples));
        inputPeakL.store(blockInPeakL, std::memory_order_relaxed);
        inputPeakR.store(blockInPeakR, std::memory_order_relaxed);
        outputPeakL.store(blockOutPeakL, std::memory_order_relaxed);
        outputPeakR.store(blockOutPeakR, std::memory_order_relaxed);
        dryRmsLevel.store(std::sqrt(blockDrySqSum * invN), std::memory_order_relaxed);
        wetRmsLevel.store(bypassedNow ? 0.0f : std::sqrt(blockWetSqSum * invN), std::memory_order_relaxed);
        duckingGrDb.store(bypassedNow ? 0.0f : smartDucker.getCurrentGrDb(), std::memory_order_relaxed);
        stereoCorrelation.store(bypassedNow ? 1.0f : stereoWidthAndPhase.getCorrelation(), std::memory_order_relaxed);
        telemetryUpdates.fetch_add(1, std::memory_order_relaxed);
    }
}

//==============================================================================
// Message-Thread Parameter Snapshot, A/B Slots (with Preset Sync!), Mix Lock, & Presets
//==============================================================================
RedemptionVerbProcessor::ParamMap RedemptionVerbProcessor::captureCurrentParams() const
{
    ParamMap result;
    for (const char* id : redemption::presets::kV10ParamIds)
    {
        if (const auto* raw = apvts.getRawParameterValue(id))
            result[id] = raw->load(std::memory_order_relaxed);
    }
    return result;
}

RedemptionVerbProcessor::AbSlotSnapshot RedemptionVerbProcessor::captureCurrentSlotSnapshotLocked() const
{
    AbSlotSnapshot snap;
    snap.params            = captureCurrentParams();
    snap.presetName        = currentPresetName;
    snap.presetDescription = currentPresetDescription;
    snap.presetFile        = currentPresetFile;
    snap.isUserPreset      = currentPresetIsUser;
    snap.isModified        = currentPresetModified || presetModifiedFlag.load(std::memory_order_relaxed);
    return snap;
}

void RedemptionVerbProcessor::resolvePresetMetadata(const juce::String& name,
                                                    bool hasExplicitIsUser,
                                                    bool explicitIsUser,
                                                    const juce::String& explicitFilePath,
                                                    juce::String& outDesc,
                                                    juce::File& outFile,
                                                    bool& outIsUser) const
{
    outDesc.clear();
    outFile = {};
    outIsUser = hasExplicitIsUser ? explicitIsUser : false;
    if (name.isEmpty())
        return;

    if (hasExplicitIsUser && explicitIsUser)
    {
        if (explicitFilePath.isNotEmpty())
        {
            juce::File f(explicitFilePath);
            if (f.existsAsFile())
            {
                outFile = f;
                return;
            }
        }
        const auto candidate = redemption::presets::PresetManager::resolveUserPresetFile(name);
        if (candidate.existsAsFile())
            outFile = candidate;
        return;
    }

    for (const auto& fp : presetManager.getFactoryPresets())
    {
        if (fp.name == name)
        {
            outDesc = fp.description;
            outIsUser = false;
            return;
        }
    }

    if (! hasExplicitIsUser)
    {
        const auto candidate = redemption::presets::PresetManager::resolveUserPresetFile(name);
        if (candidate.existsAsFile())
        {
            outFile = candidate;
            outIsUser = true;
        }
    }
}

void RedemptionVerbProcessor::restoreParams(const ParamMap& map, bool respectMixLock, bool restoreBypass)
{
    struct SuppressGuard
    {
        std::atomic<int>& c;
        explicit SuppressGuard(std::atomic<int>& counter) : c(counter) { c.fetch_add(1, std::memory_order_relaxed); }
        ~SuppressGuard() { c.fetch_sub(1, std::memory_order_relaxed); }
    } guard(suppressModifyCounter);

    const bool lockedMix = respectMixLock && isMixLock();
    for (const char* id : redemption::presets::kV10ParamIds)
    {
        const std::string key(id);
        if (lockedMix && key == redemption::presets::kMixParamId)
            continue;
        if (! restoreBypass && key == redemption::presets::kBypassParamId)
            continue;

        if (auto* param = apvts.getParameter(id))
        {
            const auto it = map.find(id);
            if (it != map.end())
            {
                const float norm = param->convertTo0to1(it->second);
                param->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, norm));
            }
            else
            {
                // Backward compatibility (RV-PARAM-02): missing newer params restore cleanly to default
                param->setValueNotifyingHost(param->getDefaultValue());
            }
        }
    }
}

void RedemptionVerbProcessor::selectAbSlot(int slotIndex)
{
    const int targetSlot = (slotIndex == 1) ? 1 : 0;
    AbSlotSnapshot nextSnap;
    {
        const juce::ScopedLock sl(stateLock);
        if (targetSlot == activeAbSlot)
            return;

        // Save current active slot (params + preset identity) before switching!
        abSlots[static_cast<size_t>(activeAbSlot)] = captureCurrentSlotSnapshotLocked();
        activeAbSlot = targetSlot;
        nextSnap = abSlots[static_cast<size_t>(activeAbSlot)];
    }

    // Restore parameters outside stateLock to avoid holding lock across host callbacks
    restoreParams(nextSnap.params, /*respectMixLock=*/false, /*restoreBypass=*/false);

    {
        const juce::ScopedLock sl(stateLock);
        currentPresetName        = nextSnap.presetName.isNotEmpty() ? nextSnap.presetName : juce::String::fromUTF8("默认");
        currentPresetDescription = nextSnap.presetDescription;
        currentPresetFile        = nextSnap.presetFile;
        currentPresetIsUser      = nextSnap.isUserPreset;
        currentPresetModified    = nextSnap.isModified;
        presetModifiedFlag.store(nextSnap.isModified, std::memory_order_relaxed);
    }
}

void RedemptionVerbProcessor::copyActiveAbToOther()
{
    const juce::ScopedLock sl(stateLock);
    const auto snapshot = captureCurrentSlotSnapshotLocked();
    abSlots[static_cast<size_t>(activeAbSlot)]     = snapshot;
    abSlots[static_cast<size_t>(1 - activeAbSlot)] = snapshot;
}

bool RedemptionVerbProcessor::applyPresetData(const redemption::presets::PresetData& preset, bool respectMixLock)
{
    if (preset.params.empty())
        return false;

    restoreParams(preset.params, respectMixLock, /*restoreBypass=*/false);

    {
        const juce::ScopedLock sl(stateLock);
        currentPresetName        = preset.name;
        currentPresetDescription = preset.description;
        currentPresetFile        = preset.isFactory ? juce::File() : preset.sourceFile;
        currentPresetIsUser      = ! preset.isFactory;
        currentPresetModified    = false;
        presetModifiedFlag.store(false, std::memory_order_relaxed);
        abSlots[static_cast<size_t>(activeAbSlot)] = captureCurrentSlotSnapshotLocked();
    }
    return true;
}

bool RedemptionVerbProcessor::loadFactoryPreset(int factoryIndex)
{
    const auto& list = presetManager.getFactoryPresets();
    if (factoryIndex < 0 || factoryIndex >= static_cast<int>(list.size()))
        return false;
    return applyPresetData(list[static_cast<size_t>(factoryIndex)], /*respectMixLock=*/true);
}

bool RedemptionVerbProcessor::loadUserPresetFile(const juce::File& file)
{
    redemption::presets::PresetData parsed;
    if (! redemption::presets::PresetManager::loadPresetFile(file, parsed))
        return false;
    return applyPresetData(parsed, /*respectMixLock=*/true);
}

bool RedemptionVerbProcessor::saveCurrentAsUserPreset(const juce::String& name,
                                                      juce::File& outSavedFile,
                                                      const juce::File& userDir)
{
    redemption::presets::PresetData data;
    data.schemaVersion = redemption::presets::kCurrentSchemaVersion;
    data.name          = name.trim().isNotEmpty() ? name.trim() : juce::String::fromUTF8("未命名预设");
    data.category      = juce::String::fromUTF8("用户预设");
    data.isFactory     = false;
    data.params        = captureCurrentParams(); // Note: mix_lock is NEVER included
    data.params.erase(redemption::presets::kBypassParamId);

    if (! redemption::presets::PresetManager::saveUserPreset(data, outSavedFile, userDir))
        return false;

    {
        const juce::ScopedLock sl(stateLock);
        currentPresetName        = data.name;
        currentPresetDescription.clear();
        currentPresetFile        = outSavedFile;
        currentPresetIsUser      = true;
        currentPresetModified    = false;
        presetModifiedFlag.store(false, std::memory_order_relaxed);
        abSlots[static_cast<size_t>(activeAbSlot)] = captureCurrentSlotSnapshotLocked();
    }
    return true;
}

bool RedemptionVerbProcessor::deleteCurrentUserPreset()
{
    juce::File fileToDelete;
    {
        const juce::ScopedLock sl(stateLock);
        if (! currentPresetIsUser || ! currentPresetFile.existsAsFile())
            return false;
        fileToDelete = currentPresetFile;
    }

    if (! redemption::presets::PresetManager::deleteUserPreset(fileToDelete))
        return false;

    setCurrentPresetCustom();
    return true;
}

//==============================================================================
// Full UTF-8 JSON DAW State Persistence (Thread-Safe, Strictly Read-Only Get)
//==============================================================================
void RedemptionVerbProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    // Strictly READ-ONLY: build local snapshot copies under stateLock without mutating member abSlots!
    const ParamMap liveParams = captureCurrentParams();
    AbSlotSnapshot snapA, snapB;
    juce::String curName;
    juce::File curFile;
    bool curIsUser = false;
    bool curModified = false;
    bool savedMixLock = false;
    int savedActiveSlot = 0;

    {
        const juce::ScopedLock sl(stateLock);
        savedMixLock    = mixLock;
        savedActiveSlot = activeAbSlot;
        curName         = currentPresetName;
        curFile         = currentPresetFile;
        curIsUser       = currentPresetIsUser;
        curModified     = currentPresetModified || presetModifiedFlag.load(std::memory_order_relaxed);

        snapA = abSlots[0];
        snapB = abSlots[1];

        AbSlotSnapshot& activeLocal = (savedActiveSlot == 1) ? snapB : snapA;
        activeLocal.params            = liveParams;
        activeLocal.presetName        = curName;
        activeLocal.presetDescription = currentPresetDescription;
        activeLocal.presetFile        = curFile;
        activeLocal.isUserPreset      = curIsUser;
        activeLocal.isModified        = curModified;
    }

    auto serializeMap = [](const ParamMap& m) -> juce::var {
        auto obj = std::make_unique<juce::DynamicObject>();
        for (const auto& [k, v] : m)
            obj->setProperty(juce::Identifier(k), static_cast<double>(v));
        return juce::var(obj.release());
    };

    auto rootObj = std::make_unique<juce::DynamicObject>();
    rootObj->setProperty("schemaVersion", redemption::presets::kCurrentSchemaVersion);
    rootObj->setProperty("plugin", "RedemptionVerb");
    rootObj->setProperty("version", REDEMPTION_VERB_VERSION_STRING);
    rootObj->setProperty("currentPresetName", curName);
    rootObj->setProperty("currentPresetIsUser", curIsUser);
    rootObj->setProperty("currentPresetFilePath", curIsUser ? curFile.getFullPathName() : juce::String());
    rootObj->setProperty("currentPresetModified", curModified);
    rootObj->setProperty("mixLock", savedMixLock);
    rootObj->setProperty("activeAbSlot", savedActiveSlot);
    rootObj->setProperty("params", serializeMap(liveParams));
    rootObj->setProperty("slotA", serializeMap(snapA.params));
    rootObj->setProperty("slotB", serializeMap(snapB.params));
    rootObj->setProperty("slotAPresetName", snapA.presetName);
    rootObj->setProperty("slotAIsUser", snapA.isUserPreset);
    rootObj->setProperty("slotAFilePath", snapA.isUserPreset ? snapA.presetFile.getFullPathName() : juce::String());
    rootObj->setProperty("slotAModified", snapA.isModified);
    rootObj->setProperty("slotBPresetName", snapB.presetName);
    rootObj->setProperty("slotBIsUser", snapB.isUserPreset);
    rootObj->setProperty("slotBFilePath", snapB.isUserPreset ? snapB.presetFile.getFullPathName() : juce::String());
    rootObj->setProperty("slotBModified", snapB.isModified);

    const juce::String jsonText = juce::JSON::toString(juce::var(rootObj.release()), true);
    destData.replaceAll(jsonText.toRawUTF8(), jsonText.getNumBytesAsUTF8());
}

void RedemptionVerbProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0 || sizeInBytes > 2 * 1024 * 1024)
        return;

    const auto* bytePtr = static_cast<const char*>(data);
    if (! juce::CharPointer_UTF8::isValidString(bytePtr, sizeInBytes))
        return;

    const juce::String jsonText = juce::String::fromUTF8(bytePtr, sizeInBytes);
    juce::var parsed;
    if (juce::JSON::parse(jsonText, parsed).failed() || ! parsed.isObject())
        return;

    const auto* rootObj = parsed.getDynamicObject();
    if (rootObj == nullptr)
        return;

    const auto schemaVar = rootObj->getProperty("schemaVersion");
    if (! (schemaVar.isInt() || schemaVar.isInt64()) || static_cast<int>(schemaVar) < 1)
        return;

    const auto paramsVar = rootObj->getProperty("params");
    if (! paramsVar.isObject())
        return;

    auto parseParamObject = [](const juce::var& v) -> ParamMap {
        ParamMap out;
        if (const auto* obj = v.getDynamicObject())
        {
            const auto& props = obj->getProperties();
            for (int i = 0; i < props.size(); ++i)
            {
                const auto& val = props.getValueAt(i);
                if (val.isDouble() || val.isInt() || val.isInt64() || val.isBool())
                    out[props.getName(i).toString().toStdString()] = static_cast<float>(static_cast<double>(val));
            }
        }
        return out;
    };

    const ParamMap incomingParams = parseParamObject(paramsVar);
    if (incomingParams.empty())
        return;

    // Valid payload confirmed -> apply parameters outside stateLock, then update metadata atomically under stateLock!
    restoreParams(incomingParams, /*respectMixLock=*/false, /*restoreBypass=*/true);

    const ParamMap restoredLiveParams = captureCurrentParams();
    const auto parsedA = parseParamObject(rootObj->getProperty("slotA"));
    const auto parsedB = parseParamObject(rootObj->getProperty("slotB"));

    const bool hasMixLock = rootObj->hasProperty("mixLock") && rootObj->getProperty("mixLock").isBool();
    const bool newMixLock = hasMixLock ? static_cast<bool>(rootObj->getProperty("mixLock")) : false;
    const bool hasActiveSlot = rootObj->hasProperty("activeAbSlot");
    const int  newActiveSlot = hasActiveSlot ? ((static_cast<int>(rootObj->getProperty("activeAbSlot")) == 1) ? 1 : 0) : 0;

    const bool hasCurName = rootObj->hasProperty("currentPresetName");
    const juce::String rawCurName = hasCurName ? rootObj->getProperty("currentPresetName").toString().trim() : juce::String();
    const bool hasCurIsUser = rootObj->hasProperty("currentPresetIsUser") && rootObj->getProperty("currentPresetIsUser").isBool();
    const bool curIsUserVal = hasCurIsUser ? static_cast<bool>(rootObj->getProperty("currentPresetIsUser")) : false;
    const juce::String curFilePath = rootObj->hasProperty("currentPresetFilePath")
        ? rootObj->getProperty("currentPresetFilePath").toString().trim() : juce::String();
    const bool curModVal = rootObj->hasProperty("currentPresetModified") && rootObj->getProperty("currentPresetModified").isBool()
        ? static_cast<bool>(rootObj->getProperty("currentPresetModified")) : false;

    const bool hasAIsUser = rootObj->hasProperty("slotAIsUser") && rootObj->getProperty("slotAIsUser").isBool();
    const bool aIsUserVal = hasAIsUser ? static_cast<bool>(rootObj->getProperty("slotAIsUser")) : false;
    const juce::String aFilePath = rootObj->hasProperty("slotAFilePath")
        ? rootObj->getProperty("slotAFilePath").toString().trim() : juce::String();
    const bool aModVal = rootObj->hasProperty("slotAModified") && rootObj->getProperty("slotAModified").isBool()
        ? static_cast<bool>(rootObj->getProperty("slotAModified")) : false;

    const bool hasBIsUser = rootObj->hasProperty("slotBIsUser") && rootObj->getProperty("slotBIsUser").isBool();
    const bool bIsUserVal = hasBIsUser ? static_cast<bool>(rootObj->getProperty("slotBIsUser")) : false;
    const juce::String bFilePath = rootObj->hasProperty("slotBFilePath")
        ? rootObj->getProperty("slotBFilePath").toString().trim() : juce::String();
    const bool bModVal = rootObj->hasProperty("slotBModified") && rootObj->getProperty("slotBModified").isBool()
        ? static_cast<bool>(rootObj->getProperty("slotBModified")) : false;

    {
        const juce::ScopedLock sl(stateLock);
        if (hasMixLock)
            mixLock = newMixLock;
        if (hasActiveSlot)
            activeAbSlot = newActiveSlot;

        if (rawCurName.isNotEmpty())
        {
            currentPresetName = rawCurName;
            resolvePresetMetadata(currentPresetName, hasCurIsUser, curIsUserVal, curFilePath,
                                  currentPresetDescription, currentPresetFile, currentPresetIsUser);
        }
        currentPresetModified = curModVal;
        presetModifiedFlag.store(curModVal, std::memory_order_relaxed);

        abSlots[0].params = parsedA.empty() ? restoredLiveParams : parsedA;
        abSlots[1].params = parsedB.empty() ? restoredLiveParams : parsedB;

        const juce::String nameA = rootObj->hasProperty("slotAPresetName")
            ? rootObj->getProperty("slotAPresetName").toString().trim()
            : (activeAbSlot == 0 ? currentPresetName : juce::String::fromUTF8("默认"));
        const juce::String nameB = rootObj->hasProperty("slotBPresetName")
            ? rootObj->getProperty("slotBPresetName").toString().trim()
            : (activeAbSlot == 1 ? currentPresetName : juce::String::fromUTF8("默认"));

        abSlots[0].presetName = nameA.isNotEmpty() ? nameA : juce::String::fromUTF8("默认");
        abSlots[1].presetName = nameB.isNotEmpty() ? nameB : juce::String::fromUTF8("默认");
        resolvePresetMetadata(abSlots[0].presetName, hasAIsUser, aIsUserVal, aFilePath,
                              abSlots[0].presetDescription, abSlots[0].presetFile, abSlots[0].isUserPreset);
        resolvePresetMetadata(abSlots[1].presetName, hasBIsUser, bIsUserVal, bFilePath,
                              abSlots[1].presetDescription, abSlots[1].presetFile, abSlots[1].isUserPreset);
        abSlots[0].isModified = aModVal;
        abSlots[1].isModified = bModVal;

        // Ensure active slot mirrors live state exactly
        abSlots[static_cast<size_t>(activeAbSlot)].presetName        = currentPresetName;
        abSlots[static_cast<size_t>(activeAbSlot)].presetDescription = currentPresetDescription;
        abSlots[static_cast<size_t>(activeAbSlot)].presetFile        = currentPresetFile;
        abSlots[static_cast<size_t>(activeAbSlot)].isUserPreset      = currentPresetIsUser;
        abSlots[static_cast<size_t>(activeAbSlot)].isModified        = currentPresetModified;
    }
}

juce::AudioProcessorEditor* RedemptionVerbProcessor::createEditor()
{
    return new RedemptionVerbEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new RedemptionVerbProcessor();
}
