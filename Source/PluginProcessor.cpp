#include "PluginProcessor.h"
#include "UI/PluginEditor.h"

#include <cmath>

RedemptionVerbProcessor::RedemptionVerbProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, "RedemptionVerbParams", createParameterLayout())
{
    modeParamAtomic = apvts.getRawParameterValue(redemption::presets::kModeParamId);
    jassert(modeParamAtomic != nullptr);
}

juce::AudioProcessorValueTreeState::ParameterLayout RedemptionVerbProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    // Fixed 8-slot mode enum pre-registered from Phase 0 for cross-version VST3 automation stability.
    // v0.1/v0.2/v0.3 additional parameters will be strictly appended after this entry.
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        juce::ParameterID { redemption::presets::kModeParamId, 1 },
        juce::String::fromUTF8("空间模式"),
        redemption::presets::getModeSlotDisplayNames(),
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
    preparedSampleRate.store(sampleRate > 0.0 ? sampleRate : 48000.0, std::memory_order_relaxed);
    lastObservedBlockSize.store(samplesPerBlock, std::memory_order_relaxed);
    lastInputChannelCount.store(getTotalNumInputChannels(), std::memory_order_relaxed);

    scratchL.fill(0.0f);
    scratchR.fill(0.0f);

    inputPeakL.store(0.0f, std::memory_order_relaxed);
    inputPeakR.store(0.0f, std::memory_order_relaxed);
    outputPeakL.store(0.0f, std::memory_order_relaxed);
    outputPeakR.store(0.0f, std::memory_order_relaxed);
}

void RedemptionVerbProcessor::releaseResources()
{
    scratchL.fill(0.0f);
    scratchR.fill(0.0f);
}

int RedemptionVerbProcessor::getRequestedModeIndex() const noexcept
{
    if (modeParamAtomic == nullptr)
        return 0;

    const int idx = static_cast<int>(std::lround(modeParamAtomic->load(std::memory_order_relaxed)));
    return juce::jlimit(0, redemption::dsp::kTotalModeSlots - 1, idx);
}

void RedemptionVerbProcessor::processSubBlock(float* chL, float* chR, int numSamples, bool captureUiTelemetry,
                                              float& inPeakL, float& inPeakR, float& outPeakL, float& outPeakR) noexcept
{
    for (int i = 0; i < numSamples; ++i)
    {
        scratchL[static_cast<size_t>(i)] = chL[i];
        scratchR[static_cast<size_t>(i)] = chR[i];
    }

    // Phase 0 guardrail skeleton:
    // Dry passthrough with piecewise +6 dBFS soft limiter (strict y = x when |x| <= 1.0).
    for (int i = 0; i < numSamples; ++i)
    {
        const float rawL = scratchL[static_cast<size_t>(i)];
        const float rawR = scratchR[static_cast<size_t>(i)];

        const float outL = redemption::dsp::softClipPiecewise(rawL);
        const float outR = redemption::dsp::softClipPiecewise(rawR);

        chL[i] = outL;
        chR[i] = outR;

        if (captureUiTelemetry)
        {
            const float absInL = std::isfinite(rawL) ? std::abs(rawL) : 0.0f;
            const float absInR = std::isfinite(rawR) ? std::abs(rawR) : 0.0f;
            inPeakL  = juce::jmax(inPeakL, absInL);
            inPeakR  = juce::jmax(inPeakR, absInR);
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

    // Clear any extra channels beyond stereo defensively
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

    // Atomic-only parameter read + safe fallback for unimplemented mode slots
    const int rawModeIdx = getRequestedModeIndex();
    const int safeModeIdx = redemption::dsp::resolveSafeModeIndex(rawModeIdx, redemption::dsp::kMaxEnabledModeIndex);
    activeResolvedModeIndex.store(safeModeIdx, std::memory_order_relaxed);

    // UI telemetry & future FFT FIFO gate: strictly skip when editor is closed or hidden
    const bool uiVisible = editorVisible.load(std::memory_order_relaxed);
    float blockInPeakL  = 0.0f;
    float blockInPeakR  = 0.0f;
    float blockOutPeakL = 0.0f;
    float blockOutPeakR = 0.0f;

    // Fixed 64-sample sub-block chunking loop (handles any arbitrary/oversized host buffer safely)
    int offset = 0;
    while (offset < numSamples)
    {
        const int subBlockSamples = juce::jmin(redemption::dsp::kSubBlockSize, numSamples - offset);
        float* chL = buffer.getWritePointer(0, offset);
        float* chR = buffer.getWritePointer(1, offset);

        processSubBlock(chL, chR, subBlockSamples, uiVisible,
                        blockInPeakL, blockInPeakR, blockOutPeakL, blockOutPeakR);

        offset += subBlockSamples;
    }

    if (uiVisible)
    {
        inputPeakL.store(blockInPeakL, std::memory_order_relaxed);
        inputPeakR.store(blockInPeakR, std::memory_order_relaxed);
        outputPeakL.store(blockOutPeakL, std::memory_order_relaxed);
        outputPeakR.store(blockOutPeakR, std::memory_order_relaxed);
        telemetryUpdates.fetch_add(1, std::memory_order_relaxed);
    }
}

void RedemptionVerbProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto rootObj = std::make_unique<juce::DynamicObject>();
    rootObj->setProperty("schemaVersion", redemption::presets::kCurrentSchemaVersion);
    rootObj->setProperty("plugin", "RedemptionVerb");
    rootObj->setProperty("version", REDEMPTION_VERB_VERSION_STRING);

    auto paramsObj = std::make_unique<juce::DynamicObject>();
    paramsObj->setProperty(redemption::presets::kModeParamId, getRequestedModeIndex());

    rootObj->setProperty("params", juce::var(paramsObj.release()));

    const juce::String jsonText = juce::JSON::toString(juce::var(rootObj.release()), true);
    const auto utf8 = jsonText.toRawUTF8();
    const auto numBytes = jsonText.getNumBytesAsUTF8();
    destData.replaceAll(utf8, numBytes);
}

void RedemptionVerbProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0 || sizeInBytes > 1024 * 1024)
        return;

    const auto* bytePtr = static_cast<const char*>(data);
    if (! juce::CharPointer_UTF8::isValidString(bytePtr, sizeInBytes))
        return;

    const juce::String jsonText = juce::String::fromUTF8(bytePtr, sizeInBytes);
    juce::var parsed;
    const auto parseResult = juce::JSON::parse(jsonText, parsed);
    if (parseResult.failed() || ! parsed.isObject())
        return;

    const auto* rootObj = parsed.getDynamicObject();
    if (rootObj == nullptr)
        return;

    const auto schemaVar = rootObj->getProperty("schemaVersion");
    if (! (schemaVar.isInt() || schemaVar.isInt64()))
        return;
    if (static_cast<int>(schemaVar) < 1)
        return;

    const auto paramsVar = rootObj->getProperty("params");
    if (! paramsVar.isObject())
        return;

    const auto* paramsObj = paramsVar.getDynamicObject();
    if (paramsObj == nullptr)
        return;

    if (paramsObj->hasProperty(redemption::presets::kModeParamId))
    {
        const auto modeVar = paramsObj->getProperty(redemption::presets::kModeParamId);
        if (modeVar.isInt() || modeVar.isInt64() || modeVar.isDouble())
        {
            const int clampedMode = juce::jlimit(0, redemption::dsp::kTotalModeSlots - 1,
                                                 static_cast<int>(std::lround(static_cast<double>(modeVar))));
            if (auto* param = apvts.getParameter(redemption::presets::kModeParamId))
            {
                const float norm = param->convertTo0to1(static_cast<float>(clampedMode));
                param->setValueNotifyingHost(norm);
            }
        }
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
