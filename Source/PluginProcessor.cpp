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

    modeParam         = apvts.getRawParameterValue(kModeParamId);
    mixParam          = apvts.getRawParameterValue(kMixParamId);
    preDelayMsParam   = apvts.getRawParameterValue(kPreDelayMsParamId);
    preDelaySyncParam = apvts.getRawParameterValue(kPreDelaySyncParamId);
    decaySecParam     = apvts.getRawParameterValue(kDecaySecParamId);
    sizeParam         = apvts.getRawParameterValue(kSizeParamId);
    dampingParam      = apvts.getRawParameterValue(kDampingParamId);
    modDepthParam     = apvts.getRawParameterValue(kModDepthParamId);
    lowCutHzParam     = apvts.getRawParameterValue(kLowCutHzParamId);
    highCutHzParam    = apvts.getRawParameterValue(kHighCutHzParamId);
    duckingParam      = apvts.getRawParameterValue(kDuckingParamId);
    colorModeParam     = apvts.getRawParameterValue(kColorModeParamId);
    freezeParam        = apvts.getRawParameterValue(kFreezeParamId);
    widthParam         = apvts.getRawParameterValue(kWidthParamId);
    bassMultParam      = apvts.getRawParameterValue(kBassMultParamId);
    shimmerAmountParam = apvts.getRawParameterValue(kShimmerAmountParamId);
    shimmerPitchParam  = apvts.getRawParameterValue(kShimmerPitchParamId);

    jassert(modeParam && mixParam && preDelayMsParam && preDelaySyncParam
         && decaySecParam && sizeParam && dampingParam && modDepthParam
         && lowCutHzParam && highCutHzParam && duckingParam && colorModeParam
         && freezeParam && widthParam && bassMultParam && shimmerAmountParam && shimmerPitchParam);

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

    // Initialize both A/B slots to default parameter values
    const auto initialParams = captureCurrentParams();
    abSlots[0] = initialParams;
    abSlots[1] = initialParams;

    // Processor-side lightweight timer (works even when editor window is closed)
    // to asynchronously clear APVTS freeze parameter if mode change unfreezes audio thread.
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
        startTimerHz(30);
}

RedemptionVerbProcessor::~RedemptionVerbProcessor()
{
    stopTimer();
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

    // #1 mode (fixed 8 enum slots from Phase 0 -> v1.0 for VST3 automation stability)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { kModeParamId, 1 },
        juce::String::fromUTF8("空间模式"),
        getModeSlotDisplayNames(),
        0));

    // #2 mix (0% ~ 100%, default 25%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kMixParamId, 1 },
        juce::String::fromUTF8("干湿比"),
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f),
        25.0f,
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

    // #13 freeze (关 / 开, default 关)
    layout.add(std::make_unique<juce::AudioParameterBool>(
        juce::ParameterID { kFreezeParamId, 1 },
        juce::String::fromUTF8("一键冻结"),
        false));

    // #14 width (v0.2: M/S stereo width 0% ~ 150%, default 100%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kWidthParamId, 1 },
        juce::String::fromUTF8("立体声宽度"),
        juce::NormalisableRange<float>(0.0f, 150.0f, 0.1f),
        100.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // #15 bass_mult (v0.3: LF decay multiplier 0.25x ~ 2.00x, default 1.00x)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kBassMultParamId, 1 },
        juce::String::fromUTF8("低频倍率"),
        makeSkewedRange(0.25f, 2.00f, 1.00f, 0.01f),
        1.00f,
        juce::AudioParameterFloatAttributes().withLabel("x")));

    // #16 shimmer_amount (v0.3: Shimmer feedback pitch-shift blend 0% ~ 100%, default 35%)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        juce::ParameterID { kShimmerAmountParamId, 1 },
        juce::String::fromUTF8("仙气比例"),
        juce::NormalisableRange<float>(0.0f, 100.0f, 0.1f),
        35.0f,
        juce::AudioParameterFloatAttributes().withLabel("%")));

    // #17 shimmer_pitch (v0.3: +12st / +7st / 双声部, default +12st)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { kShimmerPitchParamId, 1 },
        juce::String::fromUTF8("仙气音程"),
        getShimmerPitchDisplayNames(),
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

    mixSmoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(0.015 * sr));
    mixInitialized = false;

    dryScratchL.fill(0.0f); dryScratchR.fill(0.0f);
    preScratchL.fill(0.0f); preScratchR.fill(0.0f);
    wetScratchL.fill(0.0f); wetScratchR.fill(0.0f);

    inputPeakL.store(0.0f, std::memory_order_relaxed);
    inputPeakR.store(0.0f, std::memory_order_relaxed);
    outputPeakL.store(0.0f, std::memory_order_relaxed);
    outputPeakR.store(0.0f, std::memory_order_relaxed);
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

void RedemptionVerbProcessor::timerCallback()
{
    if (engineSwitcher.consumePendingFreezeReset())
    {
        if (auto* p = apvts.getParameter(redemption::presets::kFreezeParamId))
            p->setValueNotifyingHost(0.0f);
    }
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
                                              float& inPeakL, float& inPeakR, float& outPeakL, float& outPeakR) noexcept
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
    const float freePreMs     = preDelayMsParam->load(std::memory_order_relaxed);
    const int   syncIdx       = static_cast<int>(std::lround(preDelaySyncParam->load(std::memory_order_relaxed)));
    const float lowCutHz      = lowCutHzParam->load(std::memory_order_relaxed);
    const float highCutHz     = highCutHzParam->load(std::memory_order_relaxed);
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
    engParams.freeze            = (freezeParam->load(std::memory_order_relaxed) >= 0.5f);

    if (! mixInitialized)
    {
        currentMixNorm = targetMixNorm;
        mixInitialized = true;
    }

    // 3. Dual-tap click/pitch-free Pre-Delay
    const double targetPreDelayMs = redemption::dsp::DualTapPreDelay::computeTargetMs(freePreMs, syncIdx, effectiveBpm);
    preDelay.setTargetDelayMs(targetPreDelayMs);
    preDelay.processSubBlock(dryScratchL.data(), dryScratchR.data(),
                             preScratchL.data(), preScratchR.data(), numSamples);

    // 4. 12 dB/oct Input Low-Cut & High-Cut SVF
    inputFilter.setTargets(lowCutHz, highCutHz);
    inputFilter.processSubBlock(preScratchL.data(), preScratchR.data(), numSamples);

    // 5. Multi-Engine Switcher -> Plate / Dual-Slot 8ch Hadamard FDN (with 20 ms crossfade + loudness match)
    engineSwitcher.processSubBlock(safeModeIdx,
                                   preScratchL.data(), preScratchR.data(),
                                   wetScratchL.data(), wetScratchR.data(),
                                   numSamples, engParams);

    // 6. Three-mode Tonal Coloration (Clean / Warm / Vintage)
    colorProcessor.setTargetMode(colorIdx);
    colorProcessor.processSubBlock(wetScratchL.data(), wetScratchR.data(), numSamples);

    // 7. M/S Stereo Width (0%..150%) + Live Stereo Phase Correlation (computed only when GUI visible)
    stereoWidthAndPhase.processSubBlock(wetScratchL.data(), wetScratchR.data(), numSamples,
                                        widthPct, captureUiTelemetry);

    // 8. SmartDucker (single-stage dB-domain 8ms/80ms smooth, up to -18 dB)
    smartDucker.processSubBlock(dryScratchL.data(), dryScratchR.data(),
                                wetScratchL.data(), wetScratchR.data(),
                                numSamples, duckNorm);

    // 8. Push mono-summed Dry & Wet into Lock-Free FFT FIFO ONLY when GUI is visible
    if (captureUiTelemetry)
    {
        spectrumFifo.pushMonoSummed(dryScratchL.data(), dryScratchR.data(),
                                    wetScratchL.data(), wetScratchR.data(),
                                    numSamples);
    }

    // 9. Equal-Power Dry/Wet Mix (15 ms smoothed) + Piecewise +6 dBFS Soft Limiter
    constexpr float kHalfPi = 1.5707963267948966f;
    for (int i = 0; i < numSamples; ++i)
    {
        currentMixNorm += mixSmoothCoeff * (targetMixNorm - currentMixNorm);

        // Snap exact endpoints to guarantee 0.0 passthrough error when mix == 0% and zero dry bleed at 100%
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

        const float dL = dryScratchL[static_cast<size_t>(i)];
        const float dR = dryScratchR[static_cast<size_t>(i)];
        const float wL = wetScratchL[static_cast<size_t>(i)];
        const float wR = wetScratchR[static_cast<size_t>(i)];

        const float outL = redemption::dsp::softClipPiecewise(dL * dryGain + wL * wetGain);
        const float outR = redemption::dsp::softClipPiecewise(dR * dryGain + wR * wetGain);

        chL[i] = outL;
        chR[i] = outR;

        if (captureUiTelemetry)
        {
            inPeakL  = juce::jmax(inPeakL,  std::abs(dL));
            inPeakR  = juce::jmax(inPeakR,  std::abs(dR));
            outPeakL = juce::jmax(outPeakL, std::abs(outL));
            outPeakR = juce::jmax(outPeakR, std::abs(outR));
        }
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

    // Fixed 64-sample sub-block chunking loop
    int offset = 0;
    while (offset < numSamples)
    {
        const int subBlockSamples = juce::jmin(redemption::dsp::kSubBlockSize, numSamples - offset);
        float* chL = buffer.getWritePointer(0, offset);
        float* chR = buffer.getWritePointer(1, offset);

        processSubBlock(chL, chR, subBlockSamples, safeModeIdx, effectiveBpm, uiVisible,
                        blockInPeakL, blockInPeakR, blockOutPeakL, blockOutPeakR);

        offset += subBlockSamples;
    }

    if (uiVisible)
    {
        inputPeakL.store(blockInPeakL, std::memory_order_relaxed);
        inputPeakR.store(blockInPeakR, std::memory_order_relaxed);
        outputPeakL.store(blockOutPeakL, std::memory_order_relaxed);
        outputPeakR.store(blockOutPeakR, std::memory_order_relaxed);
        duckingGrDb.store(smartDucker.getCurrentGrDb(), std::memory_order_relaxed);
        stereoCorrelation.store(stereoWidthAndPhase.getCorrelation(), std::memory_order_relaxed);
        telemetryUpdates.fetch_add(1, std::memory_order_relaxed);
    }
}

//==============================================================================
// Message-Thread Parameter Snapshot, A/B Slots, Mix Lock, & Presets
//==============================================================================
RedemptionVerbProcessor::ParamMap RedemptionVerbProcessor::captureCurrentParams() const
{
    ParamMap result;
    for (const char* id : redemption::presets::kV03ParamIds)
    {
        if (const auto* raw = apvts.getRawParameterValue(id))
            result[id] = raw->load(std::memory_order_relaxed);
    }
    return result;
}

void RedemptionVerbProcessor::restoreParams(const ParamMap& map, bool respectMixLock)
{
    for (const char* id : redemption::presets::kV03ParamIds)
    {
        if (respectMixLock && mixLock && std::string(id) == redemption::presets::kMixParamId)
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
    if (targetSlot == activeAbSlot)
        return;

    // Save current active slot state before switching; A/B ALWAYS allows comparing different Mix values!
    abSlots[static_cast<size_t>(activeAbSlot)] = captureCurrentParams();
    activeAbSlot = targetSlot;
    restoreParams(abSlots[static_cast<size_t>(activeAbSlot)], /*respectMixLock=*/false);
}

void RedemptionVerbProcessor::copyActiveAbToOther()
{
    const auto snapshot = captureCurrentParams();
    abSlots[static_cast<size_t>(activeAbSlot)] = snapshot;
    abSlots[static_cast<size_t>(1 - activeAbSlot)] = snapshot;
}

bool RedemptionVerbProcessor::applyPresetData(const redemption::presets::PresetData& preset, bool respectMixLock)
{
    if (preset.params.empty())
        return false;

    restoreParams(preset.params, respectMixLock);
    currentPresetName        = preset.name;
    currentPresetDescription = preset.description;
    currentPresetFile        = preset.isFactory ? juce::File() : preset.sourceFile;
    abSlots[static_cast<size_t>(activeAbSlot)] = captureCurrentParams();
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

    if (! redemption::presets::PresetManager::saveUserPreset(data, outSavedFile, userDir))
        return false;

    currentPresetName = data.name;
    currentPresetFile = outSavedFile;
    return true;
}

bool RedemptionVerbProcessor::deleteCurrentUserPreset()
{
    if (! currentPresetFile.existsAsFile())
        return false;

    if (! redemption::presets::PresetManager::deleteUserPreset(currentPresetFile))
        return false;

    setCurrentPresetCustom();
    return true;
}

//==============================================================================
// Full UTF-8 JSON DAW State Persistence (with schemaVersion & Corrupt Tolerance)
//==============================================================================
void RedemptionVerbProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    // Sync current active A/B slot before serializing
    abSlots[static_cast<size_t>(activeAbSlot)] = captureCurrentParams();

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
    rootObj->setProperty("currentPresetName", currentPresetName);
    rootObj->setProperty("mixLock", mixLock);
    rootObj->setProperty("activeAbSlot", activeAbSlot);
    rootObj->setProperty("params", serializeMap(captureCurrentParams()));
    rootObj->setProperty("slotA", serializeMap(abSlots[0]));
    rootObj->setProperty("slotB", serializeMap(abSlots[1]));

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

    // Valid payload confirmed -> apply atomically!
    // Per design.md: DAW state restore directly restores saved mix & mixLock without mix_lock interception.
    restoreParams(incomingParams, /*respectMixLock=*/false);

    if (rootObj->hasProperty("mixLock") && rootObj->getProperty("mixLock").isBool())
        mixLock = static_cast<bool>(rootObj->getProperty("mixLock"));

    if (rootObj->hasProperty("activeAbSlot"))
        activeAbSlot = (static_cast<int>(rootObj->getProperty("activeAbSlot")) == 1) ? 1 : 0;

    if (rootObj->hasProperty("currentPresetName"))
    {
        const auto nameStr = rootObj->getProperty("currentPresetName").toString().trim();
        if (nameStr.isNotEmpty())
            currentPresetName = nameStr;
    }

    const auto parsedA = parseParamObject(rootObj->getProperty("slotA"));
    const auto parsedB = parseParamObject(rootObj->getProperty("slotB"));
    abSlots[0] = parsedA.empty() ? captureCurrentParams() : parsedA;
    abSlots[1] = parsedB.empty() ? captureCurrentParams() : parsedB;
}

juce::AudioProcessorEditor* RedemptionVerbProcessor::createEditor()
{
    return new RedemptionVerbEditor(*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new RedemptionVerbProcessor();
}
