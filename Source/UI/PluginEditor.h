#pragma once

#include <array>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

#include "../PluginProcessor.h"
#include "CyberLookAndFeel.h"
#include "SpectrumAnalyzer.h"
#include "Theme.h"
#include "UiSettings.h"

class RedemptionVerbEditor final : public juce::AudioProcessorEditor,
                                   private juce::Timer
{
public:
    explicit RedemptionVerbEditor(RedemptionVerbProcessor& processor);
    ~RedemptionVerbEditor() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;

    void applyUiScale(float newScale, bool persistToDisk = true);
    [[nodiscard]] float getCurrentUiScale() const noexcept { return currentUiScale; }

    // Headless QA helpers for verifying 1D EQ horizontal drag, inline keyboard numeric entry, live FIFO/FFT & contextual mode states
    [[nodiscard]] juce::Rectangle<int> getEqPlotLogicalBounds() const noexcept { return eqPlotBounds; }
    bool simulateEqHorizontalDragForTest(bool isLowCut, float targetHz, float verticalJitterPx);
    bool simulateTypedKnobInputForTest(const char* paramId, const juce::String& text);
    void simulateColorButtonClickForTest(int colorIdx);
    void simulateMenuParamChangeForTest(const char* paramId, float denormVal);
    bool simulatePreDelayDragWhileSyncedForTest(float newMs);
    [[nodiscard]] double getPreDelayVisualPropForTest() noexcept;
    void runTelemetryRefreshForTest();
    [[nodiscard]] const redemption::ui::LiveSpectrumAnalyzer& getSpectrumAnalyzerForTest() const noexcept { return spectrumAnalyzer; }
    [[nodiscard]] bool isBassMultControlEnabledForTest() const noexcept { return bassMultKnob != nullptr && bassMultKnob->getSlider().isEnabled(); }

private:
    enum class EqDragHandle
    {
        None = 0,
        LowCut,
        HighCut
    };

    enum class VizHoverZone
    {
        None = 0,
        EqCanvas,
        TailShape,
        ClipLed,
        DuckMeter,
        PhaseMeter
    };

    class ContentCanvas final : public juce::Component
    {
    public:
        explicit ContentCanvas(RedemptionVerbEditor& ownerEditor) : owner(ownerEditor)
        {
            setOpaque(true);
        }

        void paint(juce::Graphics& g) override { owner.paintCanvas(g); }
        void resized() override { owner.layoutCanvas(); }
        void mouseMove(const juce::MouseEvent& e) override { owner.handleCanvasMouseMove(e); }
        void mouseExit(const juce::MouseEvent& e) override { owner.handleCanvasMouseExit(e); }
        void mouseDown(const juce::MouseEvent& e) override { owner.handleCanvasMouseDown(e); }
        void mouseDrag(const juce::MouseEvent& e) override { owner.handleCanvasMouseDrag(e); }
        void mouseUp(const juce::MouseEvent& e) override { owner.handleCanvasMouseUp(e); }
        void mouseDoubleClick(const juce::MouseEvent& e) override { owner.handleCanvasMouseDoubleClick(e); }

    private:
        RedemptionVerbEditor& owner;
    };

    void timerCallback() override;
    void mouseUp(const juce::MouseEvent& e) override;
    void updateTelemetryAndVisuals();
    void syncEditorVisibility();
    void setupControls();
    void syncUiFromProcessorState();
    void setParamWithGesture(juce::RangedAudioParameter* param, float denormVal);
    void disengagePreDelaySyncIfActive();

    void openModeMenu();
    void openZoomMenu();
    void openSyncMenu();
    void openShimmerPitchMenu();
    void openSlopeMenu(bool isLowCut);
    void openPresetMenu();
    void showHudPopupMenu(juce::Component& trigger,
                          juce::PopupMenu& menu,
                          int minWidth,
                          bool preferDownwards,
                          std::function<void(int)> onChosen);
    [[nodiscard]] juce::PopupMenu::Options makeHudMenuOptions(juce::Component& trigger,
                                                              int minWidth,
                                                              bool preferDownwards = true);
    void promptSaveUserPreset();
    void updatePreDelayDisplay();
    void updateSlopeButtonsDisplay();
    void updateBypassButtonDisplay();
    void updateContextualControls();
    void setHoverHint(const juce::String& text);
    void clearHoverHint();
    [[nodiscard]] juce::String buildTailShapeHoverSummary() const;

    // 1D Horizontal-Only EQ Drag Handlers (strictly ignores vertical mouse delta)
    [[nodiscard]] EqDragHandle hitTestEqHandle(juce::Point<float> logicalPos) const noexcept;
    void applyEqDragHorizontalPos(EqDragHandle handle, float logicalX);
    void handleCanvasMouseMove(const juce::MouseEvent& e);
    void handleCanvasMouseExit(const juce::MouseEvent& e);
    void handleCanvasMouseDown(const juce::MouseEvent& e);
    void handleCanvasMouseDrag(const juce::MouseEvent& e);
    void handleCanvasMouseUp(const juce::MouseEvent& e);
    void handleCanvasMouseDoubleClick(const juce::MouseEvent& e);

    void paintCanvas(juce::Graphics& g) const;
    void layoutCanvas();

    void drawHeaderBackdrop(juce::Graphics& g, juce::Rectangle<int> bounds) const;
    void drawEqSpectrumZone(juce::Graphics& g, juce::Rectangle<int> bounds) const;
    void drawTimeEnvelopeZone(juce::Graphics& g, juce::Rectangle<int> bounds) const;
    void drawSlimMeterStrip(juce::Graphics& g, juce::Rectangle<int> bounds) const;
    void drawControlDeckBackdrop(juce::Graphics& g, juce::Rectangle<int> bounds) const;
    void drawTooltipFooter(juce::Graphics& g, juce::Rectangle<int> bounds) const;

    RedemptionVerbProcessor& processorRef;
    redemption::ui::CyberLookAndFeel cyberLnf;
    ContentCanvas contentCanvas;
    redemption::ui::LiveSpectrumAnalyzer spectrumAnalyzer;

    float currentUiScale = redemption::ui::kDefaultUiScale;
    bool lastVisibleState = false;

    // Top HUD controls
    juce::TextButton bypassButton;
    juce::TextButton modeButton;
    std::array<juce::TextButton, 3> colorButtons;
    juce::TextButton presetButton;
    juce::TextButton slotAButton;
    juce::TextButton slotBButton;
    juce::TextButton abCopyButton;
    juce::TextButton mixLockButton;
    juce::TextButton zoomButton;

    // Bottom interactive knobs (Symmetric 6-over-5 full-width deck)
    std::unique_ptr<redemption::ui::CyberKnobTile> decayKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> preDelayKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> sizeKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> dampingKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> duckingKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> mixKnob;

    std::unique_ptr<redemption::ui::CyberKnobTile> lowCutKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> highCutKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> modDepthKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> widthKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> bassMultKnob;
    std::unique_ptr<redemption::ui::CyberKnobTile> shimmerAmountKnob;

    // Sub-strip compact selector pills (anchored strictly beneath their own knob)
    juce::TextButton syncPillButton;
    juce::TextButton lowCutSlopeButton;
    juce::TextButton highCutSlopeButton;
    juce::TextButton shimmerPitchButton;
    juce::TextButton contextFlipButton;

    // Live APVTS attachments (destroyed before knobs/buttons via declaration order)
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
    std::unique_ptr<SliderAttachment> decayAtt;
    std::unique_ptr<SliderAttachment> preDelayAtt;
    std::unique_ptr<SliderAttachment> sizeAtt;
    std::unique_ptr<SliderAttachment> dampingAtt;
    std::unique_ptr<SliderAttachment> duckingAtt;
    std::unique_ptr<SliderAttachment> mixAtt;
    std::unique_ptr<SliderAttachment> lowCutAtt;
    std::unique_ptr<SliderAttachment> highCutAtt;
    std::unique_ptr<SliderAttachment> modDepthAtt;
    std::unique_ptr<SliderAttachment> widthAtt;
    std::unique_ptr<SliderAttachment> bassMultAtt;
    std::unique_ptr<SliderAttachment> shimmerAmountAtt;
    std::unique_ptr<ButtonAttachment> bypassAtt;

    bool shimmerShowBassMult = false;
    juce::Component* activePopupTrigger       = nullptr;
    juce::Component* suppressNextClickTrigger = nullptr;
    juce::uint32     suppressClickUntilMs     = 0;
    EqDragHandle hoveredEqHandle = EqDragHandle::None;
    EqDragHandle activeEqHandle  = EqDragHandle::None;
    VizHoverZone hoveredVizZone  = VizHoverZone::None;
    juce::RangedAudioParameter* activeEqGestureParam = nullptr;

    juce::String activeHoverHint;

    // Cached layout regions inside logical 960 x 560 canvas
    juce::Rectangle<int> headerBounds;
    juce::Rectangle<int> eqZoneBounds;
    juce::Rectangle<int> eqPlotBounds;
    juce::Rectangle<int> timeZoneBounds;
    juce::Rectangle<int> meterZoneBounds;
    juce::Rectangle<int> clipMeterBounds;
    juce::Rectangle<int> duckMeterBounds;
    juce::Rectangle<int> phaseMeterBounds;
    juce::Rectangle<int> deckBounds;
    juce::Rectangle<int> footerBounds;
    int deckDividerY = 408;

    // Smoothed live UI telemetry & 18-column segmented LED bar tail visualizer state
    static constexpr int kTailBarCount = 18;
    float displayOutPeak     = 0.0f;
    float displayDuckGrDb    = 0.0f;
    float displayCorrelation = 1.0f;
    float clipHoldIntensity  = 0.0f;

    std::array<float, kTailBarCount> dryBarHistory {};
    std::array<float, kTailBarCount> wetBarHistory {};
    std::array<float, kTailBarCount> wetPeakHold   {};
    float accumDryNorm      = 0.0f;
    float accumWetNorm      = 0.0f;
    int   barScrollCounter  = 0;
    int   liveHoldFrames    = 0;
    float previewPulsePhase = 0.24f; // sweeping light-wave phase [0..1) for idle LED bar preview

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RedemptionVerbEditor)
};
