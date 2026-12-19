#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <string>

#include <juce_audio_processors/juce_audio_processors.h>

#include "DSP/AudioGuardrails.h"
#include "DSP/ColorProcessor.h"
#include "DSP/DattorroPlateEngine.h"
#include "DSP/EngineSwitcher.h"
#include "DSP/InputFilterSVF.h"
#include "DSP/ModernFDNEngine.h"
#include "DSP/NonlinEngine.h"
#include "DSP/PreDelay.h"
#include "DSP/ShimmerEngine.h"
#include "DSP/SmartDucker.h"
#include "DSP/SpectrumFifo.h"
#include "DSP/StereoWidthAndPhase.h"
#include "Presets/PresetManager.h"
#include "Presets/PresetSchema.h"

class RedemptionVerbProcessor final : public juce::AudioProcessor,
                                      private juce::AudioProcessorValueTreeState::Listener
{
public:
    using ParamMap = std::map<std::string, float>;

    struct AbSlotSnapshot
    {
        ParamMap params;
        juce::String presetName { juce::String::fromUTF8("默认") };
        juce::String presetDescription;
        juce::File presetFile;
        bool isUserPreset = false;
        bool isModified   = false;
    };

    struct PresetIdentitySnapshot
    {
        juce::String name { juce::String::fromUTF8("默认") };
        juce::String description;
        juce::File   file;
        bool         isUserPreset = false;
        bool         isModified   = false;
    };

    RedemptionVerbProcessor();
    ~RedemptionVerbProcessor() override;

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
    double getTailLengthSeconds() const override { return 20.0; }
    juce::AudioProcessorParameter* getBypassParameter() const override;

    //==========================================================================
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return getCurrentPresetName(); }
    void changeProgramName(int, const juce::String&) override {}

    //==========================================================================
    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    //==========================================================================
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    juce::AudioProcessorValueTreeState& getAPVTS() noexcept { return apvts; }
    const juce::AudioProcessorValueTreeState& getAPVTS() const noexcept { return apvts; }

    // Non-real-time thread-safe state: Mix Lock, A/B Slots, & Presets (guarded by stateLock; NEVER touched in processBlock)
    void setMixLock(bool locked) noexcept
    {
        const juce::ScopedLock sl(stateLock);
        mixLock = locked;
    }
    [[nodiscard]] bool isMixLock() const noexcept
    {
        const juce::ScopedLock sl(stateLock);
        return mixLock;
    }
    [[nodiscard]] bool isBypassed() const noexcept;

    [[nodiscard]] int getActiveAbSlot() const noexcept
    {
        const juce::ScopedLock sl(stateLock);
        return activeAbSlot;
    }
    void selectAbSlot(int slotIndex);
    void copyActiveAbToOther();

    [[nodiscard]] const redemption::presets::PresetManager& getPresetManager() const noexcept { return presetManager; }
    [[nodiscard]] PresetIdentitySnapshot getPresetIdentitySnapshot() const
    {
        const juce::ScopedLock sl(stateLock);
        PresetIdentitySnapshot out;
        out.name         = currentPresetName;
        out.description  = currentPresetDescription;
        out.file         = currentPresetFile;
        out.isUserPreset = currentPresetIsUser;
        out.isModified   = currentPresetModified || presetModifiedFlag.load(std::memory_order_relaxed);
        return out;
    }
    [[nodiscard]] juce::String getCurrentPresetName() const
    {
        const juce::ScopedLock sl(stateLock);
        return currentPresetName;
    }
    [[nodiscard]] juce::String getCurrentPresetDescription() const
    {
        const juce::ScopedLock sl(stateLock);
        return currentPresetDescription;
    }
    [[nodiscard]] juce::File getCurrentPresetFile() const
    {
        const juce::ScopedLock sl(stateLock);
        return currentPresetFile;
    }
    [[nodiscard]] bool isCurrentPresetUser() const
    {
        const juce::ScopedLock sl(stateLock);
        return currentPresetIsUser;
    }
    [[nodiscard]] bool isCurrentPresetModified() const
    {
        const juce::ScopedLock sl(stateLock);
        return currentPresetModified || presetModifiedFlag.load(std::memory_order_relaxed);
    }
    void markCurrentPresetModified() noexcept
    {
        if (suppressModifyCounter.load(std::memory_order_relaxed) == 0)
            presetModifiedFlag.store(true, std::memory_order_relaxed);
    }
    void setCurrentPresetCustom()
    {
        const juce::ScopedLock sl(stateLock);
        currentPresetName = juce::String::fromUTF8("自定义");
        currentPresetDescription.clear();
        currentPresetFile = {};
        currentPresetIsUser = false;
        currentPresetModified = false;
        presetModifiedFlag.store(false, std::memory_order_relaxed);
        abSlots[static_cast<size_t>(activeAbSlot)] = captureCurrentSlotSnapshotLocked();
    }

    bool applyPresetData(const redemption::presets::PresetData& preset, bool respectMixLock = true);
    bool loadFactoryPreset(int factoryIndex);
    bool loadUserPresetFile(const juce::File& file);
    bool saveCurrentAsUserPreset(const juce::String& name,
                                 juce::File& outSavedFile,
                                 const juce::File& userDir = redemption::presets::PresetManager::getDefaultUserPresetsDirectory());
    bool deleteCurrentUserPreset();

    // UI visibility & lock-free audio-to-UI telemetry
    void setEditorVisible(bool visible) noexcept { editorVisible.store(visible, std::memory_order_relaxed); }
    [[nodiscard]] bool isEditorVisible() const noexcept { return editorVisible.load(std::memory_order_relaxed); }

    [[nodiscard]] float getInputPeakL() const noexcept { return inputPeakL.load(std::memory_order_relaxed); }
    [[nodiscard]] float getInputPeakR() const noexcept { return inputPeakR.load(std::memory_order_relaxed); }
    [[nodiscard]] float getOutputPeakL() const noexcept { return outputPeakL.load(std::memory_order_relaxed); }
    [[nodiscard]] float getOutputPeakR() const noexcept { return outputPeakR.load(std::memory_order_relaxed); }
    [[nodiscard]] float getDryRmsLevel() const noexcept { return dryRmsLevel.load(std::memory_order_relaxed); }
    [[nodiscard]] float getWetRmsLevel() const noexcept { return wetRmsLevel.load(std::memory_order_relaxed); }
    [[nodiscard]] float getDuckingGrDb() const noexcept { return duckingGrDb.load(std::memory_order_relaxed); }
    [[nodiscard]] float getStereoCorrelation() const noexcept { return stereoCorrelation.load(std::memory_order_relaxed); }
    [[nodiscard]] double getHostBpm() const noexcept { return lastHostBpm.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t getTelemetryUpdateCount() const noexcept { return telemetryUpdates.load(std::memory_order_relaxed); }

    redemption::dsp::LockFreeSpectrumFifo& getSpectrumFifo() noexcept { return spectrumFifo; }
    const redemption::dsp::LockFreeSpectrumFifo& getSpectrumFifo() const noexcept { return spectrumFifo; }

    [[nodiscard]] int getRequestedModeIndex() const noexcept;
    [[nodiscard]] int getActiveResolvedModeIndex() const noexcept { return activeResolvedModeIndex.load(std::memory_order_relaxed); }

    [[nodiscard]] double getPreparedSampleRate() const noexcept { return preparedSampleRate.load(std::memory_order_relaxed); }
    [[nodiscard]] int getLastObservedBlockSize() const noexcept { return lastObservedBlockSize.load(std::memory_order_relaxed); }
    [[nodiscard]] int getLastInputChannelCount() const noexcept { return lastInputChannelCount.load(std::memory_order_relaxed); }

    // Test/diagnostic helper to allow deterministic BPM override in offline tests when no DAW PlayHead exists
    void setOfflineBpmOverride(double bpmOrZeroForDefault) noexcept
    {
        offlineBpmOverride.store(bpmOrZeroForDefault, std::memory_order_relaxed);
    }

private:
    void parameterChanged(const juce::String& parameterID, float newValue) override;

    ParamMap captureCurrentParams() const;
    AbSlotSnapshot captureCurrentSlotSnapshotLocked() const;
    void restoreParams(const ParamMap& map, bool respectMixLock, bool restoreBypass);
    void resolvePresetMetadata(const juce::String& name,
                               bool hasExplicitIsUser,
                               bool explicitIsUser,
                               const juce::String& explicitFilePath,
                               juce::String& outDesc,
                               juce::File& outFile,
                               bool& outIsUser) const;

    void processSubBlock(float* chL, float* chR, int numSamples,
                         int safeModeIdx, double effectiveBpm, bool captureUiTelemetry,
                         float& inPeakL, float& inPeakR, float& outPeakL, float& outPeakR,
                         float& drySqSum, float& wetSqSum) noexcept;

    juce::AudioProcessorValueTreeState apvts;

    // Cached atomic parameter pointers (audio thread reads ONLY these; zero ValueTree access)
    std::atomic<float>* modeParam          = nullptr;
    std::atomic<float>* mixParam           = nullptr;
    std::atomic<float>* preDelayMsParam    = nullptr;
    std::atomic<float>* preDelaySyncParam  = nullptr;
    std::atomic<float>* decaySecParam      = nullptr;
    std::atomic<float>* sizeParam          = nullptr;
    std::atomic<float>* dampingParam       = nullptr;
    std::atomic<float>* modDepthParam      = nullptr;
    std::atomic<float>* lowCutHzParam      = nullptr;
    std::atomic<float>* highCutHzParam     = nullptr;
    std::atomic<float>* duckingParam       = nullptr;
    std::atomic<float>* colorModeParam     = nullptr;
    std::atomic<float>* widthParam         = nullptr;
    std::atomic<float>* bassMultParam      = nullptr;
    std::atomic<float>* shimmerAmountParam = nullptr;
    std::atomic<float>* shimmerPitchParam  = nullptr;
    std::atomic<float>* bypassParam        = nullptr;
    std::atomic<float>* lowCutSlopeParam   = nullptr;
    std::atomic<float>* highCutSlopeParam  = nullptr;

    // Shared outer shell + multi-engine slots (Plate + Dual FDN A/B + Shimmer + Nonlin)
    redemption::dsp::DualTapPreDelay     preDelay;
    redemption::dsp::InputFilterSVF      inputFilter;
    redemption::dsp::DattorroPlateEngine plateEngine;
    redemption::dsp::ModernFDNEngine     fdnSlotA;
    redemption::dsp::ModernFDNEngine     fdnSlotB;
    redemption::dsp::ShimmerEngine       shimmerEngine;
    redemption::dsp::NonlinEngine        nonlinEngine;
    redemption::dsp::EngineSwitcher      engineSwitcher;
    redemption::dsp::ColorProcessor      colorProcessor;
    redemption::dsp::StereoWidthAndPhase stereoWidthAndPhase;
    redemption::dsp::SmartDucker         smartDucker;

    // Pre-allocated fixed 64-sample scratch buffers (zero heap allocation in processBlock)
    std::array<float, redemption::dsp::kSubBlockSize> dryScratchL {};
    std::array<float, redemption::dsp::kSubBlockSize> dryScratchR {};
    std::array<float, redemption::dsp::kSubBlockSize> preScratchL {};
    std::array<float, redemption::dsp::kSubBlockSize> preScratchR {};
    std::array<float, redemption::dsp::kSubBlockSize> wetScratchL {};
    std::array<float, redemption::dsp::kSubBlockSize> wetScratchR {};
    std::array<float, redemption::dsp::kSubBlockSize> zeroScratch {};

    // Smooth equal-power Dry/Wet & click-free Bypass state (15 ms smoothing)
    float mixSmoothCoeff    = 0.0014f;
    float currentMixNorm    = 0.0f;
    bool  mixInitialized    = false;
    float currentBypassNorm = 0.0f;
    bool  bypassInitialized = false;

    // Non-real-time thread-safe state guarded by stateLock (NEVER acquired in processBlock!)
    mutable juce::CriticalSection stateLock;
    bool mixLock = false;
    int  activeAbSlot = 0;
    std::array<AbSlotSnapshot, 2> abSlots;
    redemption::presets::PresetManager presetManager;
    juce::String currentPresetName { juce::String::fromUTF8("默认") };
    juce::String currentPresetDescription;
    juce::File   currentPresetFile;
    bool         currentPresetIsUser   = false;
    bool         currentPresetModified = false;
    std::atomic<bool> presetModifiedFlag    { false };
    std::atomic<int>  suppressModifyCounter { 0 };

    // Lock-free UI visibility gate, FFT FIFO, & telemetry
    redemption::dsp::LockFreeSpectrumFifo spectrumFifo;
    std::atomic<bool> editorVisible { false };
    std::atomic<float> inputPeakL   { 0.0f };
    std::atomic<float> inputPeakR   { 0.0f };
    std::atomic<float> outputPeakL  { 0.0f };
    std::atomic<float> outputPeakR  { 0.0f };
    std::atomic<float> dryRmsLevel  { 0.0f };
    std::atomic<float> wetRmsLevel  { 0.0f };
    std::atomic<float> duckingGrDb       { 0.0f };
    std::atomic<float> stereoCorrelation { 1.0f };
    std::atomic<double> lastHostBpm      { 120.0 };
    std::atomic<double> offlineBpmOverride { 0.0 };
    std::atomic<std::uint64_t> telemetryUpdates { 0 };

    std::atomic<int> activeResolvedModeIndex { 0 };
    std::atomic<double> preparedSampleRate { 48000.0 };
    std::atomic<int> lastObservedBlockSize { 0 };
    std::atomic<int> lastInputChannelCount { 2 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RedemptionVerbProcessor)
};
