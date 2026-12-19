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

    // Headless QA helpers for verifying 1D EQ horizontal drag & contextual mode states across zoom scales
    [[nodiscard]] juce::Rectangle<int> getEqPlotLogicalBounds() const noexcept { return eqPlotBounds; }
    bool simulateEqHorizontalDragForTest(bool isLowCut, float targetHz, float verticalJitterPx);
    [[nodiscard]] bool isFreezeControlEnabledForTest() const noexcept { return freezeButton.isEnabled(); }
    [[nodiscard]] bool isBassMultControlEnabledForTest() const noexcept { return bassMultKnob != nullptr && bassMultKnob->getSlider().isEnabled(); }

private:
    enum class EqDragHandle
    {
        None = 0,
        LowCut,
        HighCut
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
    void syncEditorVisibility();
    void setupControls();
    void syncUiFromProcessorState();

    void openModeMenu();
    void openZoomMenu();
    void openSyncMenu();
    void openShimmerPitchMenu();
    void openPresetMenu();
    [[nodiscard]] juce::PopupMenu::Options makeHudMenuOptions(juce::Component& trigger,
                                                              int minWidth,
                                                              bool preferDownwards = true);
    void promptSaveUserPreset();
    void updatePreDelayDisplay();
    void updateContextualControls();
    void updateFreezeButtonLabel();
    void setHoverHint(const juce::String& text);
    void clearHoverHint();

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
    juce::TextButton modeButton;
    std::array<juce::TextButton, 3> colorButtons;
    juce::TextButton presetButton;
    juce::TextButton slotAButton;
    juce::TextButton slotBButton;
    juce::TextButton abCopyButton;
    juce::TextButton mixLockButton;
    juce::TextButton zoomButton;

    // Bottom interactive knobs & buttons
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

    juce::TextButton syncPillButton;
    juce::TextButton shimmerPitchButton;
    juce::TextButton contextFlipButton;
    juce::TextButton freezeButton;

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
    std::unique_ptr<ButtonAttachment> freezeAtt;

    bool shimmerShowBassMult = false;
    EqDragHandle hoveredEqHandle = EqDragHandle::None;
    EqDragHandle activeEqHandle  = EqDragHandle::None;
    juce::RangedAudioParameter* activeEqGestureParam = nullptr;

    juce::String activeHoverHint;

    // Cached layout regions inside logical 960 x 560 canvas
    juce::Rectangle<int> headerBounds;
    juce::Rectangle<int> eqZoneBounds;
    juce::Rectangle<int> eqPlotBounds;
    juce::Rectangle<int> timeZoneBounds;
    juce::Rectangle<int> meterZoneBounds;
    juce::Rectangle<int> deckBounds;
    juce::Rectangle<int> footerBounds;

    // Smoothed live UI telemetry (fed strictly from lock-free processor atomics)
    float displayOutPeak     = 0.0f;
    float displayDuckGrDb    = 0.0f;
    float displayCorrelation = 1.0f;
    float clipHoldIntensity  = 0.0f;
    float animPhase          = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RedemptionVerbEditor)
};
