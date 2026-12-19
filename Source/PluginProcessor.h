#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include <juce_audio_processors/juce_audio_processors.h>

#include "DSP/AudioGuardrails.h"
#include "Presets/PresetSchema.h"

class RedemptionVerbProcessor final : public juce::AudioProcessor
{
public:
    RedemptionVerbProcessor();
    ~RedemptionVerbProcessor() override = default;

    //==========================================================================
    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

    using juce::AudioProcessor::processBlock;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;

    //==========================================================================
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    //==========================================================================
    const juce::String getName() const override { return "RedemptionVerb"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    //==========================================================================
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return juce::String::fromUTF8("默认"); }
    void changeProgramName(int, const juce::String&) override {}

    //==========================================================================
    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    //==========================================================================
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    juce::AudioProcessorValueTreeState& getAPVTS() noexcept { return apvts; }
    const juce::AudioProcessorValueTreeState& getAPVTS() const noexcept { return apvts; }

    // UI visibility & lock-free telemetry accessors
    void setEditorVisible(bool visible) noexcept { editorVisible.store(visible, std::memory_order_relaxed); }
    [[nodiscard]] bool isEditorVisible() const noexcept { return editorVisible.load(std::memory_order_relaxed); }

    [[nodiscard]] float getInputPeakL() const noexcept { return inputPeakL.load(std::memory_order_relaxed); }
    [[nodiscard]] float getInputPeakR() const noexcept { return inputPeakR.load(std::memory_order_relaxed); }
    [[nodiscard]] float getOutputPeakL() const noexcept { return outputPeakL.load(std::memory_order_relaxed); }
    [[nodiscard]] float getOutputPeakR() const noexcept { return outputPeakR.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t getTelemetryUpdateCount() const noexcept { return telemetryUpdates.load(std::memory_order_relaxed); }

    [[nodiscard]] int getRequestedModeIndex() const noexcept;
    [[nodiscard]] int getActiveResolvedModeIndex() const noexcept { return activeResolvedModeIndex.load(std::memory_order_relaxed); }

    [[nodiscard]] double getPreparedSampleRate() const noexcept { return preparedSampleRate.load(std::memory_order_relaxed); }
    [[nodiscard]] int getLastObservedBlockSize() const noexcept { return lastObservedBlockSize.load(std::memory_order_relaxed); }
    [[nodiscard]] int getLastInputChannelCount() const noexcept { return lastInputChannelCount.load(std::memory_order_relaxed); }

private:
    void processSubBlock(float* chL, float* chR, int numSamples, bool captureUiTelemetry,
                         float& inPeakL, float& inPeakR, float& outPeakL, float& outPeakR) noexcept;

    juce::AudioProcessorValueTreeState apvts;
    std::atomic<float>* modeParamAtomic = nullptr;

    // Pre-allocated fixed 64-sample scratch buffers (zero heap allocation in processBlock)
    std::array<float, redemption::dsp::kSubBlockSize> scratchL {};
    std::array<float, redemption::dsp::kSubBlockSize> scratchR {};

    // Lock-free UI visibility gate & telemetry
    std::atomic<bool> editorVisible { false };
    std::atomic<float> inputPeakL { 0.0f };
    std::atomic<float> inputPeakR { 0.0f };
    std::atomic<float> outputPeakL { 0.0f };
    std::atomic<float> outputPeakR { 0.0f };
    std::atomic<std::uint64_t> telemetryUpdates { 0 };

    std::atomic<int> activeResolvedModeIndex { 0 };
    std::atomic<double> preparedSampleRate { 48000.0 };
    std::atomic<int> lastObservedBlockSize { 0 };
    std::atomic<int> lastInputChannelCount { 2 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RedemptionVerbProcessor)
};
