#pragma once

#include <array>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>

#include "../PluginProcessor.h"
#include "CyberLookAndFeel.h"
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

    // Programmatic discrete zoom (85%..200%); scales child ContentComponent cleanly
    // without touching AudioProcessorEditor's VST3 hostScaleTransform.
    void applyUiScale(float newScale, bool persistToDisk = true);
    [[nodiscard]] float getCurrentUiScale() const noexcept { return currentUiScale; }

private:
    class ContentCanvas final : public juce::Component
    {
    public:
        explicit ContentCanvas(RedemptionVerbEditor& ownerEditor) : owner(ownerEditor)
        {
            setOpaque(true);
        }

        void paint(juce::Graphics& g) override { owner.paintCanvas(g); }
        void resized() override { owner.layoutCanvas(); }

    private:
        RedemptionVerbEditor& owner;
    };

    void timerCallback() override;
    void syncEditorVisibility();
    void setupControls();
    void openZoomMenu();
    void openSyncMenu();
    void updatePreDelayDisplay();
    void setHoverHint(const juce::String& text);
    void clearHoverHint();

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

    float currentUiScale = redemption::ui::kDefaultUiScale;
    bool lastVisibleState = false;

    // Top HUD controls
    juce::ComboBox modeCombo;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> modeAttachment;

    std::array<juce::TextButton, 3> colorButtons;
    juce::TextButton slotAButton;
    juce::TextButton slotBButton;
    juce::TextButton mixLockButton;
    juce::TextButton zoomButton;

    // Bottom interactive knobs & buttons (UI preview wired to live EQ/Envelope visualizer in Phase 0;
    // APVTS DSP attachments arrive cleanly in Phase 1 / v0.2 / v0.3)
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

    juce::TextButton syncPillButton;
    juce::TextButton freezeButton;

    int preDelaySyncIndex = 0; // 0 = 自由(ms), 1..8 = beat divisions
    juce::String activeHoverHint;

    // Cached layout regions inside logical 960 x 560 canvas
    juce::Rectangle<int> headerBounds;
    juce::Rectangle<int> eqZoneBounds;
    juce::Rectangle<int> timeZoneBounds;
    juce::Rectangle<int> meterZoneBounds;
    juce::Rectangle<int> deckBounds;
    juce::Rectangle<int> footerBounds;

    // Smoothed live UI telemetry (fed strictly from lock-free processor atomics)
    float displayDryPeak    = 0.0f;
    float displayOutPeak    = 0.0f;
    float displayDuckGrDb   = 0.0f;
    float clipHoldIntensity = 0.0f;
    float animPhase         = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RedemptionVerbEditor)
};
