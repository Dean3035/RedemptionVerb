#include "PluginEditor.h"

#include <cmath>

namespace
{
constexpr int kActiveTimerHz = 30;
constexpr int kHiddenPollHz  = 4;

float freqToNormX(float freqHz) noexcept
{
    const float clamped = juce::jlimit(20.0f, 20000.0f, freqHz);
    return std::log10(clamped / 20.0f) / 3.0f;
}

float normXToFreq(float normX) noexcept
{
    return 20.0f * std::pow(10.0f, 3.0f * juce::jlimit(0.0f, 1.0f, normX));
}

// Exact Butterworth combined HPF + LPF magnitude in dB for selectable 12 / 24 / 36 dB/oct (order 2 / 4 / 6)
float eqFilterResponseDb(float freqHz, float lowCutHz, int lowSlopeIdx, float highCutHz, int highSlopeIdx) noexcept
{
    const float safeF = juce::jmax(freqHz, 1.0f);
    const float hpExp = 4.0f * static_cast<float>(juce::jlimit(0, 2, lowSlopeIdx) + 1);
    const float lpExp = 4.0f * static_cast<float>(juce::jlimit(0, 2, highSlopeIdx) + 1);

    float hpMag2 = 1.0f;
    if (lowCutHz > 20.5f)
    {
        const float ratio = juce::jmin(lowCutHz / safeF, 50.0f);
        hpMag2 = 1.0f / (1.0f + std::pow(ratio, hpExp));
    }

    float lpMag2 = 1.0f;
    if (highCutHz < 19950.0f)
    {
        const float ratio = juce::jmin(safeF / juce::jmax(highCutHz, 1.0f), 50.0f);
        lpMag2 = 1.0f / (1.0f + std::pow(ratio, lpExp));
    }

    return 10.0f * std::log10(juce::jmax(hpMag2 * lpMag2, 1.0e-8f));
}

juce::String formatHz(double hz)
{
    if (hz >= 1000.0)
        return juce::String(hz / 1000.0, hz >= 10000.0 ? 1 : 2) + " kHz";
    return juce::String(static_cast<int>(std::lround(hz))) + " Hz";
}

int getSlopeDbValue(int slopeIdx) noexcept
{
    constexpr std::array<int, 3> kVals { 12, 24, 36 };
    return kVals[static_cast<size_t>(juce::jlimit(0, 2, slopeIdx))];
}
} // namespace

RedemptionVerbEditor::RedemptionVerbEditor(RedemptionVerbProcessor& processor)
    : juce::AudioProcessorEditor(&processor),
      processorRef(processor),
      contentCanvas(*this)
{
    setLookAndFeel(&cyberLnf);
    setOpaque(true);

    addAndMakeVisible(contentCanvas);
    setupControls();

    // Programmatic discrete zoom via top-bar button (no drag-corner jitter in DAW wrappers).
    setResizable(true, false);
    setResizeLimits(static_cast<int>(std::lround(redemption::ui::kBaseWidth  * 0.85f)),
                    static_cast<int>(std::lround(redemption::ui::kBaseHeight * 0.85f)),
                    static_cast<int>(std::lround(redemption::ui::kBaseWidth  * 2.00f)),
                    static_cast<int>(std::lround(redemption::ui::kBaseHeight * 2.00f)));

    const auto savedSettings = redemption::ui::UiSettings::loadFromFile();
    applyUiScale(savedSettings.uiScale, false);
    layoutCanvas();
    syncUiFromProcessorState();

    syncEditorVisibility();
}

RedemptionVerbEditor::~RedemptionVerbEditor()
{
    if (activeEqGestureParam != nullptr)
    {
        activeEqGestureParam->endChangeGesture();
        activeEqGestureParam = nullptr;
    }
    juce::PopupMenu::dismissAllActiveMenus();
    stopTimer();
    processorRef.setEditorVisible(false);

    modeButton.removeMouseListener(this);
    presetButton.removeMouseListener(this);
    zoomButton.removeMouseListener(this);
    syncPillButton.removeMouseListener(this);
    lowCutSlopeButton.removeMouseListener(this);
    highCutSlopeButton.removeMouseListener(this);
    shimmerPitchButton.removeMouseListener(this);

    decayAtt.reset();
    preDelayAtt.reset();
    sizeAtt.reset();
    dampingAtt.reset();
    duckingAtt.reset();
    mixAtt.reset();
    lowCutAtt.reset();
    highCutAtt.reset();
    modDepthAtt.reset();
    widthAtt.reset();
    bassMultAtt.reset();
    shimmerAmountAtt.reset();
    bypassAtt.reset();

    setLookAndFeel(nullptr);
}

void RedemptionVerbEditor::setParamWithGesture(juce::RangedAudioParameter* param, float denormVal)
{
    if (param == nullptr)
        return;
    param->beginChangeGesture();
    param->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, param->convertTo0to1(denormVal)));
    param->endChangeGesture();
}

void RedemptionVerbEditor::disengagePreDelaySyncIfActive()
{
    int syncIdx = 0;
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kPreDelaySyncParamId))
        syncIdx = juce::jlimit(0, 8, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));
    if (syncIdx == 0)
        return;

    setParamWithGesture(processorRef.getAPVTS().getParameter(redemption::presets::kPreDelaySyncParamId), 0.0f);
    updatePreDelayDisplay();
    setHoverHint(juce::String::fromUTF8("已自动退出节拍同步，切换为手动毫秒预延迟调节。"));
    contentCanvas.repaint();
}

void RedemptionVerbEditor::mouseUp(const juce::MouseEvent& e)
{
    if (suppressNextClickTrigger != nullptr && e.eventComponent == suppressNextClickTrigger)
        suppressNextClickTrigger = nullptr;
}

void RedemptionVerbEditor::setupControls()
{
    using namespace redemption::ui;
    using namespace redemption::presets;

    auto& apvts = processorRef.getAPVTS();
    auto enterHint = [this](const juce::String& txt) { setHoverHint(txt); };
    auto exitHint  = [this]() { clearHoverHint(); };
    auto bindKnobGesture = [this, &apvts](CyberKnobTile& knob, const char* paramId)
    {
        knob.setGestureCommitCallback([this, &apvts, paramId](double val)
        {
            setParamWithGesture(apvts.getParameter(paramId), static_cast<float>(val));
            contentCanvas.repaint();
        });
    };

    // --- Top HUD: Click-Free Bypass Switch ---
    bypassButton.getProperties().set("bypassPill", true);
    bypassButton.setClickingTogglesState(true);
    bypassButton.onClick = [this]()
    {
        updateBypassButtonDisplay();
        setHoverHint(bypassButton.getToggleState()
                         ? juce::String::fromUTF8("已旁通：暂时关闭混响、仅输出原声，再点一次立即恢复混响做对比。")
                         : juce::String::fromUTF8("混响已生效：点击此按钮可一键旁通，快速对比开/关混响的听感差异。"));
        contentCanvas.repaint();
    };
    contentCanvas.addAndMakeVisible(bypassButton);
    bypassAtt = std::make_unique<ButtonAttachment>(apvts, kBypassParamId, bypassButton);

    // --- Top HUD: Unified Cyberpunk HUD Dropdown Button for Mode ---
    modeButton.getProperties().set("hudDropdown", true);
    modeButton.setColour(juce::TextButton::buttonColourId, colours::bgControl);
    modeButton.setColour(juce::TextButton::buttonOnColourId, colours::cyberYellow);
    modeButton.setColour(juce::TextButton::textColourOffId, colours::textPrimary);
    modeButton.onClick = [this]() { openModeMenu(); };
    modeButton.addMouseListener(this, false);
    contentCanvas.addAndMakeVisible(modeButton);

    // --- Top HUD: 3-way Color Mode flush-joined segmented control ---
    const std::array<const char*, 3> colorLabels { "清澈", "温暖", "复古" };
    for (size_t i = 0; i < colorButtons.size(); ++i)
    {
        auto& btn = colorButtons[i];
        btn.getProperties().set("colorPill", true);
        btn.getProperties().set("segPos", static_cast<int>(i + 1)); // 1=left, 2=mid, 3=right
        btn.setButtonText(juce::String::fromUTF8(colorLabels[i]));
        btn.setClickingTogglesState(true);
        btn.setRadioGroupId(1001);
        btn.setColour(juce::TextButton::buttonColourId, colours::bgControl);
        btn.setColour(juce::TextButton::buttonOnColourId, colours::cyberYellow);
        btn.setColour(juce::TextButton::textColourOffId, colours::textSecondary);
        btn.onClick = [this, i]()
        {
            colorButtons[i].toFront(false);
            setParamWithGesture(processorRef.getAPVTS().getParameter(kColorModeParamId), static_cast<float>(i));

            const std::array<const char*, 3> tips {
                "质感染色（清澈）：现代通透直出，高低频干净不染色。",
                "质感染色（温暖）：模拟硬件轻度温暖饱和与柔和高频，听感更顺耳。",
                "质感染色（复古）：80 年代老式数字混响的暗暖柔边质感，尾音干净无杂音。"
            };
            setHoverHint(juce::String::fromUTF8(tips[i]));
        };
        contentCanvas.addAndMakeVisible(btn);
    }

    // --- Top HUD: Preset Selector Button (64 Chinese factory presets + User .rvpreset) ---
    presetButton.getProperties().set("hudDropdown", true);
    presetButton.setColour(juce::TextButton::buttonColourId, colours::bgControl);
    presetButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    presetButton.setColour(juce::TextButton::textColourOffId, colours::textPrimary);
    presetButton.onClick = [this]() { openPresetMenu(); };
    presetButton.addMouseListener(this, false);
    contentCanvas.addAndMakeVisible(presetButton);

    // --- Top HUD: A/B Compare, Copy, & Non-Automated Mix Lock ---
    auto stylePill = [&](juce::TextButton& b, const char* text, juce::Colour onCol, bool toggle, int radioId)
    {
        b.setButtonText(juce::String::fromUTF8(text));
        b.setClickingTogglesState(toggle);
        if (radioId > 0)
            b.setRadioGroupId(radioId);
        b.setColour(juce::TextButton::buttonColourId, colours::bgControl);
        b.setColour(juce::TextButton::buttonOnColourId, onCol);
        b.setColour(juce::TextButton::textColourOffId, colours::textSecondary);
        contentCanvas.addAndMakeVisible(b);
    };

    stylePill(slotAButton, "A", colours::neonCyan, true, 1002);
    stylePill(slotBButton, "B", colours::neonCyan, true, 1002);
    slotAButton.getProperties().set("segPos", 1); // left half of joined A|B pair
    slotBButton.getProperties().set("segPos", 3); // right half of joined A|B pair
    slotAButton.onClick = [this]()
    {
        processorRef.selectAbSlot(0);
        syncUiFromProcessorState();
        contentCanvas.repaint();
        setHoverHint(juce::String::fromUTF8("已切换至对比槽 A（当前预设：")
                     + processorRef.getCurrentPresetName() + juce::String::fromUTF8("）。"));
    };
    slotBButton.onClick = [this]()
    {
        processorRef.selectAbSlot(1);
        syncUiFromProcessorState();
        contentCanvas.repaint();
        setHoverHint(juce::String::fromUTF8("已切换至对比槽 B（当前预设：")
                     + processorRef.getCurrentPresetName() + juce::String::fromUTF8("）。"));
    };

    stylePill(abCopyButton, "A→B", colours::neonCyan, false, 0);
    abCopyButton.onClick = [this]()
    {
        processorRef.copyActiveAbToOther();
        setHoverHint(processorRef.getActiveAbSlot() == 0
                         ? juce::String::fromUTF8("已将槽位 A 的全部参数与当前预设复制至槽位 B。")
                         : juce::String::fromUTF8("已将槽位 B 的全部参数与当前预设复制至槽位 A。"));
    };

    stylePill(mixLockButton, "锁干湿", colours::cyberYellow, true, 0);
    mixLockButton.getProperties().set("lockPill", true);
    mixLockButton.onClick = [this]()
    {
        processorRef.setMixLock(mixLockButton.getToggleState());
        setHoverHint(processorRef.isMixLock()
                         ? juce::String::fromUTF8("已锁定干湿比：切换预设时保持当前干湿比不变（挂在发送轨 100% 必开）。")
                         : juce::String::fromUTF8("已解锁干湿比：切换预设时自动应用该预设推荐的干湿比。"));
    };

    // --- Top HUD: Discrete Zoom Selector (85% .. 200%) ---
    zoomButton.getProperties().set("hudDropdown", true);
    zoomButton.setColour(juce::TextButton::buttonColourId, colours::bgControl);
    zoomButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    zoomButton.setColour(juce::TextButton::textColourOffId, colours::neonCyan);
    zoomButton.onClick = [this]() { openZoomMenu(); };
    zoomButton.addMouseListener(this, false);
    contentCanvas.addAndMakeVisible(zoomButton);

    // --- Bottom Deck: Upper Row (6 Core Rotary Knobs) ---
    auto refreshViz = [this](double) { contentCanvas.repaint(); };

    decayKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("衰减时间"),
        juce::String::fromUTF8("衰减时间：混响尾音消散需要多少秒。鼓组常用 0.6~1.4 秒，主唱常用 1.5~3.2 秒，氛围铺底可用 5 秒以上。"),
        colours::cyberYellow, 0.20, 20.0, 2.20, 2.5,
        [](double v) { return juce::String(v, v >= 10.0 ? 1 : 2) + " s"; },
        CyberKnobTile::ValueUnit::TimeSeconds);
    decayKnob->setHoverCallbacks(enterHint, exitHint);
    decayKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*decayKnob, kDecaySecParamId);
    decayKnob->setCustomTextInputHandler([this](const juce::String& text) -> int
    {
        const int modeIdx = redemption::dsp::resolveSafeModeIndex(
            processorRef.getRequestedModeIndex(), redemption::dsp::kMaxEnabledModeIndex);
        if (modeIdx != static_cast<int>(redemption::dsp::ReverbMode::Nonlin))
            return -1; // Standard TimeSeconds parser + bound gesture handles all other modes

        double parsed = 0.0;
        if (! redemption::ui::CyberKnobTile::parseNumericValue(text, CyberKnobTile::ValueUnit::TimeSeconds, parsed))
            return 0; // Explicitly rejected invalid/mismatched input

        const float gateSec = juce::jlimit(0.10f, 1.20f, static_cast<float>(parsed));
        const float mappedDecay = redemption::dsp::computeDecaySecForNonlinGate(gateSec);
        setParamWithGesture(processorRef.getAPVTS().getParameter(redemption::presets::kDecaySecParamId), mappedDecay);
        updateContextualControls();
        contentCanvas.repaint();
        return 1;
    });
    contentCanvas.addAndMakeVisible(*decayKnob);
    decayAtt = std::make_unique<SliderAttachment>(apvts, kDecaySecParamId, decayKnob->getSlider());
    decayKnob->getSlider().setDoubleClickReturnValue(true, 2.20);

    preDelayKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("预延迟"),
        juce::String::fromUTF8("预延迟：让原声先出来几十毫秒再响起混响，人声咬字更清楚贴耳；点下方按钮可对齐工程节拍。"),
        colours::cyberYellow, 0.0, 250.0, 20.0, 60.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + " ms"; },
        CyberKnobTile::ValueUnit::TimeMilliseconds);
    preDelayKnob->setHoverCallbacks(enterHint, exitHint);
    preDelayKnob->getSlider().onDragStart = [this]() { disengagePreDelaySyncIfActive(); };
    preDelayKnob->setValueChangedCallback([this](double)
    {
        if (preDelayKnob != nullptr && preDelayKnob->getSlider().isMouseOverOrDragging())
            disengagePreDelaySyncIfActive();
        updatePreDelayDisplay();
        contentCanvas.repaint();
    });
    bindKnobGesture(*preDelayKnob, kPreDelayMsParamId);
    preDelayKnob->setCustomTextInputHandler([this](const juce::String& text) -> int
    {
        double parsed = 0.0;
        if (! redemption::ui::CyberKnobTile::parseNumericValue(text, CyberKnobTile::ValueUnit::TimeMilliseconds, parsed))
            return 0; // Explicitly reject invalid/mismatched unit

        const float clampedMs = juce::jlimit(0.0f, 250.0f, static_cast<float>(parsed));
        disengagePreDelaySyncIfActive();
        setParamWithGesture(processorRef.getAPVTS().getParameter(redemption::presets::kPreDelayMsParamId), clampedMs);
        updatePreDelayDisplay();
        contentCanvas.repaint();
        return 1;
    });
    contentCanvas.addAndMakeVisible(*preDelayKnob);
    preDelayAtt = std::make_unique<SliderAttachment>(apvts, kPreDelayMsParamId, preDelayKnob->getSlider());
    preDelayKnob->getSlider().setDoubleClickReturnValue(true, 20.0);

    // Unified Row 1 color: syncPillButton matches its parent Cyber Yellow "预延迟" knob
    syncPillButton.getProperties().set("hudDropdown", true);
    syncPillButton.setColour(juce::TextButton::buttonColourId, colours::bgCavity);
    syncPillButton.setColour(juce::TextButton::buttonOnColourId, colours::cyberYellow);
    syncPillButton.setColour(juce::TextButton::textColourOffId, colours::cyberYellow);
    syncPillButton.onClick = [this]() { openSyncMenu(); };
    syncPillButton.addMouseListener(this, false);
    contentCanvas.addAndMakeVisible(syncPillButton);

    sizeKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("空间大小"),
        juce::String::fromUTF8("空间大小：拉小更紧致贴身，拉大更开阔宏大，且会自动稳住你设好的尾音时长。"),
        colours::cyberYellow, 0.0, 100.0, 55.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; },
        CyberKnobTile::ValueUnit::Percent);
    sizeKnob->setHoverCallbacks(enterHint, exitHint);
    sizeKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*sizeKnob, kSizeParamId);
    contentCanvas.addAndMakeVisible(*sizeKnob);
    sizeAtt = std::make_unique<SliderAttachment>(apvts, kSizeParamId, sizeKnob->getSlider());
    sizeKnob->getSlider().setDoubleClickReturnValue(true, 55.0);

    dampingKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("高频阻尼"),
        juce::String::fromUTF8("高频阻尼：数值越高，混响尾音里的尖锐高频消散得越快，声音越温暖柔和不刺耳。"),
        colours::cyberYellow, 0.0, 100.0, 45.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; },
        CyberKnobTile::ValueUnit::Percent);
    dampingKnob->setHoverCallbacks(enterHint, exitHint);
    dampingKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*dampingKnob, kDampingParamId);
    contentCanvas.addAndMakeVisible(*dampingKnob);
    dampingAtt = std::make_unique<SliderAttachment>(apvts, kDampingParamId, dampingKnob->getSlider());
    dampingKnob->getSlider().setDoubleClickReturnValue(true, 45.0);

    duckingKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("智能闪避"),
        juce::String::fromUTF8("智能闪避：唱歌或主奏响起时自动把混响压低，一停顿混响立刻丝滑浮出，避免混响盖住原声。"),
        colours::cyberCrimson, 0.0, 100.0, 0.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; },
        CyberKnobTile::ValueUnit::Percent);
    duckingKnob->setHoverCallbacks(enterHint, exitHint);
    duckingKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*duckingKnob, kDuckingParamId);
    contentCanvas.addAndMakeVisible(*duckingKnob);
    duckingAtt = std::make_unique<SliderAttachment>(apvts, kDuckingParamId, duckingKnob->getSlider());
    duckingKnob->getSlider().setDoubleClickReturnValue(true, 0.0);

    mixKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("干湿比"),
        juce::String::fromUTF8("干湿比：默认 0% 纯原声；直插轨道常用 15%~35%，挂在发送轨请拉到 100% 并点亮「锁干湿」。"),
        colours::cyberYellow, 0.0, 100.0, 0.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; },
        CyberKnobTile::ValueUnit::Percent);
    mixKnob->setHoverCallbacks(enterHint, exitHint);
    mixKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*mixKnob, kMixParamId);
    contentCanvas.addAndMakeVisible(*mixKnob);
    mixAtt = std::make_unique<SliderAttachment>(apvts, kMixParamId, mixKnob->getSlider());
    mixKnob->getSlider().setDoubleClickReturnValue(true, 0.0);

    // --- Bottom Deck: Lower Row (5 Full-Width Symmetrical Auxiliary Knobs) ---
    lowCutKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("低切"),
        juce::String::fromUTF8("低切：切掉混响里浑浊轰隆的低频，让人声和鼓组保持干净；点下方按钮可选 12 / 24 / 36 dB 陡峭度。"),
        colours::neonCyan, 20.0, 1000.0, 140.0, 180.0,
        [](double v) { return formatHz(v); },
        CyberKnobTile::ValueUnit::FrequencyHz);
    lowCutKnob->setHoverCallbacks(enterHint, exitHint);
    lowCutKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*lowCutKnob, kLowCutHzParamId);
    contentCanvas.addAndMakeVisible(*lowCutKnob);
    lowCutAtt = std::make_unique<SliderAttachment>(apvts, kLowCutHzParamId, lowCutKnob->getSlider());
    lowCutKnob->getSlider().setDoubleClickReturnValue(true, 140.0);

    lowCutSlopeButton.getProperties().set("hudDropdown", true);
    lowCutSlopeButton.setColour(juce::TextButton::buttonColourId, colours::bgCavity);
    lowCutSlopeButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    lowCutSlopeButton.setColour(juce::TextButton::textColourOffId, colours::neonCyan);
    lowCutSlopeButton.onClick = [this]() { openSlopeMenu(true); };
    lowCutSlopeButton.addMouseListener(this, false);
    contentCanvas.addAndMakeVisible(lowCutSlopeButton);

    highCutKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("高切"),
        juce::String::fromUTF8("高切：切掉混响里刺耳的齿音与毛刺；点下方按钮可选 12 / 24 / 36 dB 陡峭度。"),
        colours::neonCyan, 1500.0, 20000.0, 9500.0, 6000.0,
        [](double v) { return formatHz(v); },
        CyberKnobTile::ValueUnit::FrequencyHz);
    highCutKnob->setHoverCallbacks(enterHint, exitHint);
    highCutKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*highCutKnob, kHighCutHzParamId);
    contentCanvas.addAndMakeVisible(*highCutKnob);
    highCutAtt = std::make_unique<SliderAttachment>(apvts, kHighCutHzParamId, highCutKnob->getSlider());
    highCutKnob->getSlider().setDoubleClickReturnValue(true, 9500.0);

    // Unified Row 2 EQ color: both LowCut & HighCut slope dropdowns share exact Neon Cyan!
    highCutSlopeButton.getProperties().set("hudDropdown", true);
    highCutSlopeButton.setColour(juce::TextButton::buttonColourId, colours::bgCavity);
    highCutSlopeButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    highCutSlopeButton.setColour(juce::TextButton::textColourOffId, colours::neonCyan);
    highCutSlopeButton.onClick = [this]() { openSlopeMenu(false); };
    highCutSlopeButton.addMouseListener(this, false);
    contentCanvas.addAndMakeVisible(highCutSlopeButton);

    modDepthKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("调制深度"),
        juce::String::fromUTF8("调制深度：轻轻晃动混响尾音去掉金属僵硬感，拉高可获得梦幻复古的合唱流动感。"),
        colours::neonCyan, 0.0, 100.0, 30.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; },
        CyberKnobTile::ValueUnit::Percent);
    modDepthKnob->setHoverCallbacks(enterHint, exitHint);
    modDepthKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*modDepthKnob, kModDepthParamId);
    contentCanvas.addAndMakeVisible(*modDepthKnob);
    modDepthAtt = std::make_unique<SliderAttachment>(apvts, kModDepthParamId, modDepthKnob->getSlider());
    modDepthKnob->getSlider().setDoubleClickReturnValue(true, 30.0);

    widthKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("立体声宽度"),
        juce::String::fromUTF8("立体声宽度：0% 居中单声道，100% 自然立体声，150% 加宽环绕；如右侧竖向相位表掉进红区请适当调小。"),
        colours::neonCyan, 0.0, 150.0, 100.0, 75.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; },
        CyberKnobTile::ValueUnit::Percent);
    widthKnob->setHoverCallbacks(enterHint, exitHint);
    widthKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*widthKnob, kWidthParamId);
    contentCanvas.addAndMakeVisible(*widthKnob);
    widthAtt = std::make_unique<SliderAttachment>(apvts, kWidthParamId, widthKnob->getSlider());
    widthKnob->getSlider().setDoubleClickReturnValue(true, 100.0);

    bassMultKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("低频倍率"),
        juce::String::fromUTF8("低频倍率：单独调节低频尾音的长短。调小 (<1.0x) 让节奏干净利落，调大 (>1.0x) 让钢琴弦乐更厚实温暖。"),
        colours::neonCyan, 0.25, 2.00, 1.00, 1.00,
        [](double v) { return juce::String(v, 2) + "x"; },
        CyberKnobTile::ValueUnit::Multiplier);
    bassMultKnob->setHoverCallbacks(enterHint, exitHint);
    bassMultKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*bassMultKnob, kBassMultParamId);
    contentCanvas.addAndMakeVisible(*bassMultKnob);
    bassMultAtt = std::make_unique<SliderAttachment>(apvts, kBassMultParamId, bassMultKnob->getSlider());
    bassMultKnob->getSlider().setDoubleClickReturnValue(true, 1.00);

    shimmerAmountKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("仙气比例"),
        juce::String::fromUTF8("仙气比例：往混响尾音里混入多少高音泛音，已内置高频护耳保护，拉满也不会刺耳啸叫。"),
        colours::cyberYellow, 0.0, 100.0, 35.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; },
        CyberKnobTile::ValueUnit::Percent);
    shimmerAmountKnob->setHoverCallbacks(enterHint, exitHint);
    shimmerAmountKnob->setValueChangedCallback(refreshViz);
    bindKnobGesture(*shimmerAmountKnob, kShimmerAmountParamId);
    contentCanvas.addChildComponent(*shimmerAmountKnob);
    shimmerAmountAtt = std::make_unique<SliderAttachment>(apvts, kShimmerAmountParamId, shimmerAmountKnob->getSlider());
    shimmerAmountKnob->getSlider().setDoubleClickReturnValue(true, 35.0);

    shimmerPitchButton.getProperties().set("hudDropdown", true);
    shimmerPitchButton.setColour(juce::TextButton::buttonColourId, colours::bgCavity);
    shimmerPitchButton.setColour(juce::TextButton::buttonOnColourId, colours::cyberYellow);
    shimmerPitchButton.setColour(juce::TextButton::textColourOffId, colours::cyberYellow);
    shimmerPitchButton.onClick = [this]() { openShimmerPitchMenu(); };
    shimmerPitchButton.addMouseListener(this, false);
    contentCanvas.addChildComponent(shimmerPitchButton);

    contextFlipButton.setColour(juce::TextButton::buttonColourId, colours::bgCavity);
    contextFlipButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    contextFlipButton.setColour(juce::TextButton::textColourOffId, colours::neonCyan);
    contextFlipButton.onClick = [this]()
    {
        shimmerShowBassMult = ! shimmerShowBassMult;
        updateContextualControls();
        setHoverHint(shimmerShowBassMult
                         ? juce::String::fromUTF8("已切到「低频倍率」旋钮（仙气比例与音程继续在后台生效）。")
                         : juce::String::fromUTF8("已切回「仙气比例」旋钮（低频倍率继续在后台生效）。"));
        contentCanvas.repaint();
    };
    contentCanvas.addChildComponent(contextFlipButton);

    updateContextualControls();
    updateSlopeButtonsDisplay();
    updateBypassButtonDisplay();
}

void RedemptionVerbEditor::syncUiFromProcessorState()
{
    updateBypassButtonDisplay();

    // Sync mode button label from APVTS
    {
        const int rawMode = processorRef.getRequestedModeIndex();
        const int safeMode = redemption::dsp::resolveSafeModeIndex(rawMode, redemption::dsp::kMaxEnabledModeIndex);
        modeButton.setButtonText(redemption::presets::getModeBilingualBadge(safeMode));
    }

    // Sync color mode radio pills from APVTS & elevate active segment border cleanly over shared seam
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kColorModeParamId))
    {
        const int idx = juce::jlimit(0, 2, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));
        for (size_t i = 0; i < colorButtons.size(); ++i)
            colorButtons[i].setToggleState(static_cast<int>(i) == idx, juce::dontSendNotification);
        colorButtons[static_cast<size_t>(idx)].toFront(false);
    }

    // Sync Preset button text (thread-safe snapshot + '*' modified marker!)
    {
        const auto id = processorRef.getPresetIdentitySnapshot();
        const bool showStar = id.isModified && id.name != juce::String::fromUTF8("自定义");
        presetButton.setButtonText(showStar ? (id.name + " *") : id.name);
    }

    // Sync A/B & Mix Lock
    const int ab = processorRef.getActiveAbSlot();
    slotAButton.setToggleState(ab == 0, juce::dontSendNotification);
    slotBButton.setToggleState(ab == 1, juce::dontSendNotification);
    (ab == 0 ? slotAButton : slotBButton).toFront(false);
    abCopyButton.setButtonText(ab == 0 ? juce::String::fromUTF8("A→B") : juce::String::fromUTF8("B→A"));
    mixLockButton.setToggleState(processorRef.isMixLock(), juce::dontSendNotification);

    updatePreDelayDisplay();
    updateSlopeButtonsDisplay();
    updateContextualControls();
}

void RedemptionVerbEditor::updateBypassButtonDisplay()
{
    const bool bypassed = processorRef.isBypassed();
    bypassButton.setButtonText(bypassed
                                   ? juce::String::fromUTF8("旁通")
                                   : juce::String::fromUTF8("生效"));
}

void RedemptionVerbEditor::updateSlopeButtonsDisplay()
{
    int loIdx = 0, hiIdx = 0;
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kLowCutSlopeParamId))
        loIdx = juce::jlimit(0, 2, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kHighCutSlopeParamId))
        hiIdx = juce::jlimit(0, 2, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));

    lowCutSlopeButton.setButtonText(juce::String::fromUTF8("斜率 ") + juce::String(getSlopeDbValue(loIdx)) + "dB");
    highCutSlopeButton.setButtonText(juce::String::fromUTF8("斜率 ") + juce::String(getSlopeDbValue(hiIdx)) + "dB");
}

void RedemptionVerbEditor::updateContextualControls()
{
    const int modeIdx = redemption::dsp::resolveSafeModeIndex(
        processorRef.getRequestedModeIndex(), redemption::dsp::kMaxEnabledModeIndex);
    const bool isShimmer = (modeIdx == static_cast<int>(redemption::dsp::ReverbMode::Shimmer));
    const bool isNonlin  = (modeIdx == static_cast<int>(redemption::dsp::ReverbMode::Nonlin));

    // 1. Decay knob dynamically maps to Nonlin Gate Duration (0.10..1.20 s)
    if (decayKnob != nullptr)
    {
        if (isNonlin)
        {
            const float gateSec = redemption::dsp::computeNonlinGateSeconds(static_cast<float>(decayKnob->getValue()));
            decayKnob->setTitleText(juce::String::fromUTF8("门限时效"));
            decayKnob->setCustomValueOverride(juce::String(gateSec, 2) + " s");
            decayKnob->setTooltipText(juce::String::fromUTF8("门限时效：80 年代门限混响持续平推多长时间后瞬间切断（常用 0.25~0.50 秒）。"));
        }
        else
        {
            decayKnob->setTitleText(juce::String::fromUTF8("衰减时间"));
            decayKnob->setCustomValueOverride({});
            decayKnob->setTooltipText(juce::String::fromUTF8("衰减时间：混响尾音消散需要多少秒。鼓组常用 0.6~1.4 秒，主唱常用 1.5~3.2 秒，氛围铺底可用 5 秒以上。"));
        }
    }

    // 2. Slot 5 contextual swap
    const bool showShimmerKnob = isShimmer && (! shimmerShowBassMult);
    if (shimmerAmountKnob != nullptr)
        shimmerAmountKnob->setVisible(showShimmerKnob);
    if (bassMultKnob != nullptr)
    {
        bassMultKnob->setVisible(! showShimmerKnob);
        bassMultKnob->getSlider().setEnabled(! isNonlin);
        bassMultKnob->setTooltipText(isNonlin
            ? juce::String::fromUTF8("门限模式会直接平推并瞬间切断尾音，此模式下无需低频倍率。")
            : juce::String::fromUTF8("低频倍率：单独调节低频尾音的长短。调小 (<1.0x) 让节奏干净利落，调大 (>1.0x) 让钢琴弦乐更厚实温暖。"));
    }

    shimmerPitchButton.setVisible(isShimmer);
    contextFlipButton.setVisible(isShimmer);
    if (isShimmer)
    {
        const auto pitchNames = redemption::presets::getShimmerPitchDisplayNames();
        int pIdx = 0;
        if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kShimmerPitchParamId))
            pIdx = juce::jlimit(0, pitchNames.size() - 1, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));
        shimmerPitchButton.setButtonText(pitchNames[pIdx]);
        contextFlipButton.setButtonText(shimmerShowBassMult
                                            ? juce::String::fromUTF8("仙气")
                                            : juce::String::fromUTF8("低频"));
        const auto flipCol = shimmerShowBassMult
            ? redemption::ui::colours::cyberYellow
            : redemption::ui::colours::neonCyan;
        contextFlipButton.setColour(juce::TextButton::buttonOnColourId, flipCol);
        contextFlipButton.setColour(juce::TextButton::textColourOffId, flipCol);
    }
}

juce::PopupMenu::Options RedemptionVerbEditor::makeHudMenuOptions(juce::Component& trigger,
                                                                    int minWidth,
                                                                    bool preferDownwards)
{
    auto localRect = contentCanvas.getLocalArea(&trigger, trigger.getLocalBounds());
    if (preferDownwards)
        localRect = localRect.withBottom(localRect.getBottom() + 4);
    else
        localRect = localRect.withY(localRect.getY() - 4);

    // Native top-level desktop popup window (unchained from 960x560 canvas so 2nd/3rd-level preset menus
    // NEVER clip or bounce back over root menu; JUCE scales cleanly via shouldPopupMenuScaleWithTargetComponent).
    const auto screenRect = contentCanvas.localAreaToGlobal(localRect);
    return juce::PopupMenu::Options()
        .withTargetComponent(&trigger) // Enables JUCE native scaling + click-same-button-to-close dismissal!
        .withTargetScreenArea(screenRect)
        .withDeletionCheck(trigger)
        .withMinimumWidth(minWidth)
        .withPreferredPopupDirection(preferDownwards
                                         ? juce::PopupMenu::Options::PopupDirection::downwards
                                         : juce::PopupMenu::Options::PopupDirection::upwards);
}

void RedemptionVerbEditor::showHudPopupMenu(juce::Component& trigger,
                                            juce::PopupMenu& menu,
                                            int minWidth,
                                            bool preferDownwards,
                                            std::function<void(int)> onChosen)
{
    // Commit any active inline numeric box before displaying a popup menu
    juce::Component::unfocusAllComponents();

    const juce::uint32 now = juce::Time::getMillisecondCounter();
    if (suppressNextClickTrigger == &trigger && static_cast<juce::int32>(suppressClickUntilMs - now) > 0)
    {
        suppressNextClickTrigger = nullptr;
        return;
    }
    suppressNextClickTrigger = nullptr;

    if (activePopupTrigger == &trigger)
    {
        activePopupTrigger = nullptr;
        juce::PopupMenu::dismissAllActiveMenus();
        return;
    }

    activePopupTrigger = &trigger;
    juce::Component::SafePointer<juce::Component> safeTrigger(&trigger);

    menu.showMenuAsync(makeHudMenuOptions(trigger, minWidth, preferDownwards),
                       [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this),
                        safeTrigger,
                        cb = std::move(onChosen)](int choice)
    {
        if (safeThis == nullptr)
            return;

        juce::Component* triggerPtr = safeTrigger.getComponent();
        if (safeThis->activePopupTrigger == triggerPtr)
            safeThis->activePopupTrigger = nullptr;

        // Belt-and-suspenders guard for nested submenus (whose Options::forSubmenu clears targetComponent):
        // if dismissal happened during a click directly on the same trigger button while it's held down,
        // suppress the impending mouseUp onClick so clicking the trigger cleanly closes without re-opening!
        if (choice == 0 && triggerPtr != nullptr)
        {
            if (auto* btn = dynamic_cast<juce::Button*>(triggerPtr))
            {
                if (btn->isDown() && btn->isMouseOver())
                {
                    safeThis->suppressNextClickTrigger = triggerPtr;
                    safeThis->suppressClickUntilMs     = juce::Time::getMillisecondCounter() + 400;
                }
            }
        }

        if (choice > 0 && cb)
            cb(choice);
    });
}

void RedemptionVerbEditor::openModeMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(&cyberLnf);

    const int curMode = redemption::dsp::resolveSafeModeIndex(
        processorRef.getRequestedModeIndex(), redemption::dsp::kMaxEnabledModeIndex);

    menu.addSectionHeader(juce::String::fromUTF8("选择混响空间"));

    const std::array<std::pair<const char*, const char*>, 8> items {{
        { "板式",   "Plate · 致密贴耳" },
        { "房间",   "Room · 自然紧凑" },
        { "混响室", "Chamber · 温暖中频" },
        { "大厅",   "Hall · 宽阔音乐厅" },
        { "教堂",   "Cathedral · 宏大穹顶" },
        { "深空",   "Space · 无边云层" },
        { "仙气",   "Shimmer · 高音泛音" },
        { "门限",   "Nonlin · 平推切断" }
    }};
    for (int i = 0; i < static_cast<int>(items.size()); ++i)
    {
        if (i == 6)
            menu.addSeparator();
        menu.addItem(i + 1,
                     juce::String::fromUTF8(items[static_cast<size_t>(i)].first) + "\t"
                         + juce::String::fromUTF8(items[static_cast<size_t>(i)].second),
                     true,
                     i == curMode);
    }

    showHudPopupMenu(modeButton, menu, 232, true,
                     [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this)](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;

        const int chosenIdx = juce::jlimit(0, redemption::dsp::kMaxEnabledModeIndex, choice - 1);
        safeThis->setParamWithGesture(safeThis->processorRef.getAPVTS().getParameter(redemption::presets::kModeParamId),
                                      static_cast<float>(chosenIdx));

        if (chosenIdx == static_cast<int>(redemption::dsp::ReverbMode::Shimmer))
            safeThis->shimmerShowBassMult = false;

        const std::array<const char*, 8> modeTips {{
            "板式 Plate：经典金属板混响，密实顺滑又贴耳，流行主唱与军鼓首选。",
            "房间 Room：自然紧凑的录音棚房间感，适合鼓组粘合、吉他与日常轻空间。",
            "混响室 Chamber：参考 Abbey Road 混响室，温暖饱满的中频包裹，R&B 与电钢绝配。",
            "大厅 Hall：宽阔大气的音乐厅纵深，适合抒情副歌主唱、弦乐与电音大场。",
            "教堂 Cathedral：宏大石质穹顶长残响，石墙柔化高频，适合史诗弦乐、钢琴与推浪过门。",
            "深空 Space：几乎听不到墙面边界的梦幻星云扩散，适合氛围铺底与后摇音墙。",
            "仙气 Shimmer：在尾音里持续生长出高八度/五度圣光泛音，自带护耳保护不刺耳。",
            "门限 Nonlin：80 年代经典爆发式平台混响，时间一到干脆切断，军鼓与复古人声利器。"
        }};
        safeThis->syncUiFromProcessorState();
        safeThis->setHoverHint(juce::String::fromUTF8(modeTips[static_cast<size_t>(chosenIdx)]));
        safeThis->contentCanvas.repaint();
    });
}

void RedemptionVerbEditor::openSlopeMenu(bool isLowCut)
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(&cyberLnf);

    const char* paramId = isLowCut
        ? redemption::presets::kLowCutSlopeParamId
        : redemption::presets::kHighCutSlopeParamId;

    int curIdx = 0;
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(paramId))
        curIdx = juce::jlimit(0, 2, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));

    menu.addSectionHeader(juce::String::fromUTF8(isLowCut ? "低切斜率" : "高切斜率"));

    const std::array<std::pair<const char*, const char*>, 3> opts = isLowCut
        ? std::array<std::pair<const char*, const char*>, 3> {{
            { "12 dB", "柔和自然 · 保留暖度" },
            { "24 dB", "精准干净 · 流行电音常用" },
            { "36 dB", "陡峭切除 · 彻底清净低频" }
          }}
        : std::array<std::pair<const char*, const char*>, 3> {{
            { "12 dB", "自然柔切 · 保留空气感" },
            { "24 dB", "压低齿音 · 暗暖贴耳" },
            { "36 dB", "陡峭暗切 · 滚雷与暗黑音效" }
          }};

    for (int i = 0; i < 3; ++i)
    {
        menu.addItem(i + 1,
                     juce::String::fromUTF8(opts[static_cast<size_t>(i)].first) + "\t"
                         + juce::String::fromUTF8(opts[static_cast<size_t>(i)].second),
                     true,
                     i == curIdx);
    }

    auto& trigger = isLowCut ? lowCutSlopeButton : highCutSlopeButton;
    showHudPopupMenu(trigger, menu, 214, false,
                     [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this), paramId, isLowCut](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;
        const int idx = juce::jlimit(0, 2, choice - 1);
        safeThis->setParamWithGesture(safeThis->processorRef.getAPVTS().getParameter(paramId),
                                      static_cast<float>(idx));
        safeThis->updateSlopeButtonsDisplay();
        safeThis->setHoverHint(juce::String::fromUTF8(isLowCut ? "低切斜率已切换为 " : "高切斜率已切换为 ")
                               + juce::String(getSlopeDbValue(idx))
                               + juce::String::fromUTF8(" dB/倍频（上方白色滤波曲线已实时变陡）。"));
        safeThis->contentCanvas.repaint();
    });
}

void RedemptionVerbEditor::openShimmerPitchMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(&cyberLnf);

    menu.addSectionHeader(juce::String::fromUTF8("仙气泛音音程"));

    int curIdx = 0;
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kShimmerPitchParamId))
        curIdx = juce::jlimit(0, 2, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));

    const std::array<std::pair<const char*, const char*>, 3> pitchOpts {{
        { "+12st",  "高八度 · 空灵圣光" },
        { "+7st",   "纯五度 · 温暖梦幻" },
        { "双声部", "左右微失谐 · 宽广环绕" }
    }};
    for (int i = 0; i < 3; ++i)
    {
        menu.addItem(i + 1,
                     juce::String::fromUTF8(pitchOpts[static_cast<size_t>(i)].first) + "\t"
                         + juce::String::fromUTF8(pitchOpts[static_cast<size_t>(i)].second),
                     true,
                     i == curIdx);
    }

    showHudPopupMenu(shimmerPitchButton, menu, 206, false,
                     [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this)](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;
        safeThis->setParamWithGesture(safeThis->processorRef.getAPVTS().getParameter(redemption::presets::kShimmerPitchParamId),
                                      static_cast<float>(choice - 1));
        safeThis->updateContextualControls();
        safeThis->contentCanvas.repaint();
    });
}

void RedemptionVerbEditor::openZoomMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(&cyberLnf);

    menu.addSectionHeader(juce::String::fromUTF8("界面缩放比例"));

    for (size_t i = 0; i < redemption::ui::kSupportedUiScales.size(); ++i)
    {
        const float s = redemption::ui::kSupportedUiScales[i];
        const int pct = static_cast<int>(std::lround(s * 100.0f));
        const int w   = static_cast<int>(std::lround(redemption::ui::kBaseWidth * s));
        const int h   = static_cast<int>(std::lround(redemption::ui::kBaseHeight * s));
        const bool isCurrent = std::abs(s - currentUiScale) < 0.01f;

        menu.addItem(static_cast<int>(i + 1),
                     juce::String(pct) + "%\t" + juce::String(w) + juce::String::fromUTF8(" × ") + juce::String(h),
                     true,
                     isCurrent);
    }

    showHudPopupMenu(zoomButton, menu, 182, true,
                     [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this)](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;
        const size_t idx = static_cast<size_t>(choice - 1);
        if (idx < redemption::ui::kSupportedUiScales.size())
            safeThis->applyUiScale(redemption::ui::kSupportedUiScales[idx], true);
    });
}

void RedemptionVerbEditor::openSyncMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(&cyberLnf);

    const auto syncNames = redemption::presets::getPreDelaySyncDisplayNames();
    const double bpm = processorRef.getHostBpm();
    int curIdx = 0;
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kPreDelaySyncParamId))
        curIdx = juce::jlimit(0, syncNames.size() - 1, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));

    menu.addSectionHeader(juce::String::fromUTF8("预延迟节拍同步（")
                          + juce::String(static_cast<int>(std::lround(bpm))) + " BPM）");

    for (int i = 0; i < syncNames.size(); ++i)
    {
        juce::String label = syncNames[i];
        if (i == 0)
        {
            label += juce::String::fromUTF8("\t手动毫秒");
        }
        else
        {
            const double ms = redemption::dsp::DualTapPreDelay::computeTargetMs(0.0f, i, bpm);
            label += "\t" + juce::String(static_cast<int>(std::lround(ms))) + " ms";
        }
        menu.addItem(i + 1, label, true, i == curIdx);
    }

    showHudPopupMenu(syncPillButton, menu, 192, false,
                     [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this)](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;
        safeThis->setParamWithGesture(safeThis->processorRef.getAPVTS().getParameter(redemption::presets::kPreDelaySyncParamId),
                                      static_cast<float>(choice - 1));
        safeThis->updatePreDelayDisplay();
        safeThis->contentCanvas.repaint();
    });
}

void RedemptionVerbEditor::openPresetMenu()
{
    using namespace redemption::presets;

    juce::PopupMenu menu;
    menu.setLookAndFeel(&cyberLnf);

    const auto allPresets = processorRef.getPresetManager().listAllPresets();
    const auto curId      = processorRef.getPresetIdentitySnapshot();
    const auto curName    = curId.name;
    auto isPresetTicked = [&](const PresetData& p) -> bool
    {
        if (p.isFactory)
            return (! curId.isUserPreset) && (p.name == curName);
        if (! curId.isUserPreset)
            return false;
        if (curId.file.existsAsFile() && p.sourceFile.existsAsFile())
            return p.sourceFile == curId.file;
        return p.name == curName;
    };

    constexpr int kModeBrowseOffset = 1000;

    menu.addSectionHeader(juce::String::fromUTF8("按轨道用途选预设（共 ")
                          + juce::String(static_cast<int>(processorRef.getPresetManager().getFactoryPresets().size()))
                          + juce::String::fromUTF8(" 个）"));

    const auto categoryOrder = PresetManager::getUseCaseCategoryOrder();
    for (const auto& cat : categoryOrder)
    {
        juce::PopupMenu sub;
        sub.setLookAndFeel(&cyberLnf);
        int countInCat = 0;

        for (size_t i = 0; i < allPresets.size(); ++i)
        {
            if (allPresets[i].isFactory && allPresets[i].category == cat)
            {
                sub.addItem(static_cast<int>(i + 1),
                            formatPresetMenuTwoColumn(allPresets[i]),
                            true,
                            isPresetTicked(allPresets[i]));
                ++countInCat;
            }
        }

        if (countInCat > 0)
            menu.addSubMenu(cat + "\t" + juce::String(countInCat), sub);
    }

    // User presets submenu
    {
        juce::PopupMenu userSub;
        userSub.setLookAndFeel(&cyberLnf);
        int userCount = 0;
        for (size_t i = 0; i < allPresets.size(); ++i)
        {
            if (! allPresets[i].isFactory)
            {
                userSub.addItem(static_cast<int>(i + 1),
                                formatPresetMenuTwoColumn(allPresets[i]),
                                true,
                                isPresetTicked(allPresets[i]));
                ++userCount;
            }
        }
        if (userCount > 0)
            menu.addSubMenu(juce::String::fromUTF8("用户预设\t") + juce::String(userCount), userSub);
    }

    // Secondary dimension: Browse the exact same 64 presets by Reverb Space Mode
    menu.addSeparator();
    {
        juce::PopupMenu bySpaceRoot;
        bySpaceRoot.setLookAndFeel(&cyberLnf);

        for (int m = 0; m < redemption::dsp::kTotalModeSlots; ++m)
        {
            juce::PopupMenu modeSub;
            modeSub.setLookAndFeel(&cyberLnf);
            int modeCount = 0;

            for (size_t i = 0; i < allPresets.size(); ++i)
            {
                if (allPresets[i].getModeIndex() == m)
                {
                    const float d = allPresets[i].getDisplayDurationSec();
                    const bool isNonlin = (m == static_cast<int>(redemption::dsp::ReverbMode::Nonlin));
                    const juce::String label = allPresets[i].name + "\t" + allPresets[i].category
                                             + juce::String::fromUTF8(" · ")
                                             + formatDurationForMenu(d, isNonlin);
                    modeSub.addItem(kModeBrowseOffset + static_cast<int>(i + 1),
                                    label,
                                    true,
                                    isPresetTicked(allPresets[i]));
                    ++modeCount;
                }
            }

            if (modeCount > 0)
                bySpaceRoot.addSubMenu(getModeBilingualBadge(m) + "\t" + juce::String(modeCount), modeSub);
        }

        menu.addSubMenu(juce::String::fromUTF8("按混响类型浏览"), bySpaceRoot);
    }

    menu.addSeparator();
    constexpr int kSaveDirectId = 10000;
    constexpr int kSaveAsId     = 10001;
    constexpr int kDeleteId     = 10002;
    constexpr int kOpenFolderId = 10003;
    const bool hasActiveUserPreset = curId.isUserPreset && curId.file.existsAsFile();

    if (hasActiveUserPreset)
        menu.addItem(kSaveDirectId, juce::String::fromUTF8("保存覆盖当前用户预设"));
    menu.addItem(kSaveAsId, hasActiveUserPreset
                                ? juce::String::fromUTF8("另存为新用户预设...")
                                : juce::String::fromUTF8("保存当前预设..."));
    menu.addItem(kDeleteId, juce::String::fromUTF8("删除当前用户预设..."), hasActiveUserPreset);
    menu.addItem(kOpenFolderId, juce::String::fromUTF8("打开用户预设目录"));

    showHudPopupMenu(presetButton, menu, 218, true,
                     [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this), allPresets](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;

        if (choice == kSaveDirectId)
        {
            juce::File saved;
            if (safeThis->processorRef.saveCurrentAsUserPreset(safeThis->processorRef.getCurrentPresetName(), saved))
            {
                safeThis->syncUiFromProcessorState();
                safeThis->setHoverHint(juce::String::fromUTF8("已更新用户预设：") + saved.getFileName());
            }
            return;
        }
        if (choice == kSaveAsId)
        {
            safeThis->promptSaveUserPreset();
            return;
        }
        if (choice == kOpenFolderId)
        {
            const auto dir = redemption::presets::PresetManager::getDefaultUserPresetsDirectory();
            dir.createDirectory();
            dir.revealToUser();
            safeThis->setHoverHint(juce::String::fromUTF8("已打开用户预设目录：") + dir.getFullPathName());
            return;
        }
        if (choice == kDeleteId)
        {
            const juce::String targetName = safeThis->processorRef.getCurrentPresetName();
            juce::AlertWindow::showOkCancelBox(
                juce::MessageBoxIconType::WarningIcon,
                juce::String::fromUTF8("删除用户预设"),
                juce::String::fromUTF8("确定永久删除用户预设「") + targetName + juce::String::fromUTF8("」吗？"),
                juce::String::fromUTF8("删除"),
                juce::String::fromUTF8("取消"),
                safeThis.getComponent(),
                juce::ModalCallbackFunction::create([safeThis](int confirm)
                {
                    if (safeThis != nullptr && confirm == 1 && safeThis->processorRef.deleteCurrentUserPreset())
                    {
                        safeThis->syncUiFromProcessorState();
                        safeThis->setHoverHint(juce::String::fromUTF8("已删除用户预设，名称回退为「自定义」。"));
                    }
                }));
            return;
        }

        const int rawIdx = (choice > kModeBrowseOffset) ? (choice - kModeBrowseOffset - 1) : (choice - 1);
        if (rawIdx >= 0 && rawIdx < static_cast<int>(allPresets.size()))
        {
            const auto& chosen = allPresets[static_cast<size_t>(rawIdx)];
            safeThis->processorRef.applyPresetData(chosen, /*respectMixLock=*/true);
            safeThis->syncUiFromProcessorState();
            safeThis->contentCanvas.repaint();

            juce::String hint = chosen.description.isNotEmpty()
                ? chosen.description
                : (juce::String::fromUTF8("已加载预设：") + formatPresetMenuLabel(chosen));
            if (safeThis->processorRef.isMixLock())
                hint += juce::String::fromUTF8("（已锁干湿比）");
            safeThis->setHoverHint(hint);
        }
    });
}

void RedemptionVerbEditor::promptSaveUserPreset()
{
    auto* aw = new juce::AlertWindow(juce::String::fromUTF8("保存用户预设"),
                                     juce::String::fromUTF8("输入中文或英文预设名（非法文件名字符将自动过滤）："),
                                     juce::MessageBoxIconType::QuestionIcon);
    aw->setLookAndFeel(&cyberLnf);
    aw->addTextEditor("name", processorRef.getCurrentPresetName(), juce::String::fromUTF8("预设名："));
    aw->addButton(juce::String::fromUTF8("保存"), 1, juce::KeyPress(juce::KeyPress::returnKey));
    aw->addButton(juce::String::fromUTF8("取消"), 0, juce::KeyPress(juce::KeyPress::escapeKey));

    aw->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this), aw](int res)
        {
            const juce::String enteredName = aw->getTextEditorContents("name").trim();
            aw->setLookAndFeel(nullptr);
            delete aw;

            if (safeThis == nullptr || res != 1 || enteredName.isEmpty())
                return;

            const juce::File targetFile = redemption::presets::PresetManager::resolveUserPresetFile(enteredName);
            auto doSave = [safeThis, enteredName]()
            {
                juce::File saved;
                if (safeThis->processorRef.saveCurrentAsUserPreset(enteredName, saved))
                {
                    safeThis->syncUiFromProcessorState();
                    safeThis->setHoverHint(juce::String::fromUTF8("预设已保存：") + saved.getFileName());
                }
            };

            if (targetFile.existsAsFile())
            {
                juce::AlertWindow::showOkCancelBox(
                    juce::MessageBoxIconType::WarningIcon,
                    juce::String::fromUTF8("覆盖确认"),
                    juce::String::fromUTF8("同名预设已存在，是否覆盖？\n") + targetFile.getFileName(),
                    juce::String::fromUTF8("覆盖"),
                    juce::String::fromUTF8("取消"),
                    safeThis.getComponent(),
                    juce::ModalCallbackFunction::create([doSave](int confirm)
                    {
                        if (confirm == 1)
                            doSave();
                    }));
            }
            else
            {
                doSave();
            }
        }), false);
}

void RedemptionVerbEditor::updatePreDelayDisplay()
{
    const auto syncNames = redemption::presets::getPreDelaySyncDisplayNames();
    int syncIdx = 0;
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kPreDelaySyncParamId))
        syncIdx = juce::jlimit(0, syncNames.size() - 1, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));

    syncPillButton.setButtonText(juce::String::fromUTF8("同步 ") + syncNames[syncIdx]);
    syncPillButton.setToggleState(syncIdx != 0, juce::dontSendNotification);

    if (preDelayKnob != nullptr)
    {
        if (syncIdx == 0)
        {
            preDelayKnob->setCustomValueOverride({});
            preDelayKnob->clearVisualProportionOverride();
        }
        else
        {
            const double ms = redemption::dsp::DualTapPreDelay::computeTargetMs(0.0f, syncIdx, processorRef.getHostBpm());
            preDelayKnob->setCustomValueOverride(syncNames[syncIdx] + " (" + juce::String(static_cast<int>(std::lround(ms))) + "ms)");
            const double visualProp = preDelayKnob->getSlider().valueToProportionOfLength(juce::jlimit(0.0, 250.0, ms));
            preDelayKnob->setVisualProportionOverride(visualProp);
        }
    }
}

void RedemptionVerbEditor::applyUiScale(float newScale, bool persistToDisk)
{
    currentUiScale = redemption::ui::UiSettings::snapToSupportedScale(newScale);
    cyberLnf.setUiScaleForMenus(currentUiScale);

    const int pct = static_cast<int>(std::lround(currentUiScale * 100.0f));
    zoomButton.setButtonText(juce::String::fromUTF8("缩放 ") + juce::String(pct) + "%");

    const int targetW = static_cast<int>(std::lround(static_cast<float>(redemption::ui::kBaseWidth)  * currentUiScale));
    const int targetH = static_cast<int>(std::lround(static_cast<float>(redemption::ui::kBaseHeight) * currentUiScale));
    setSize(targetW, targetH);

    if (persistToDisk)
    {
        redemption::ui::UiSettings s;
        s.uiScale = currentUiScale;
        redemption::ui::UiSettings::saveToFile(s);
    }
}

void RedemptionVerbEditor::setHoverHint(const juce::String& text)
{
    activeHoverHint = text;
    contentCanvas.repaint(footerBounds);
}

void RedemptionVerbEditor::clearHoverHint()
{
    activeHoverHint.clear();
    contentCanvas.repaint(footerBounds);
}

juce::String RedemptionVerbEditor::buildTailShapeHoverSummary() const
{
    const int activeM = redemption::dsp::resolveSafeModeIndex(
        processorRef.getRequestedModeIndex(), redemption::dsp::kMaxEnabledModeIndex);
    const bool isNonlin  = (activeM == static_cast<int>(redemption::dsp::ReverbMode::Nonlin));
    const bool isShimmer = (activeM == static_cast<int>(redemption::dsp::ReverbMode::Shimmer));
    const float decaySec = decayKnob != nullptr ? static_cast<float>(decayKnob->getValue()) : 2.2f;
    const float gateSec  = redemption::dsp::computeNonlinGateSeconds(decaySec);

    int syncIdx = 0;
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kPreDelaySyncParamId))
        syncIdx = juce::jlimit(0, 8, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));
    const float freeMs = preDelayKnob != nullptr ? static_cast<float>(preDelayKnob->getValue()) : 20.0f;
    const int preMs = static_cast<int>(std::lround(
        redemption::dsp::DualTapPreDelay::computeTargetMs(freeMs, syncIdx, processorRef.getHostBpm())));

    if (isNonlin)
    {
        return juce::String::fromUTF8("尾音动态：青条是原声，暗格是留白 ") + juce::String(preMs)
             + juce::String::fromUTF8("ms，亮青方阵持续平推 ") + juce::String(gateSec, 2)
             + juce::String::fromUTF8(" 秒后在红条处干脆切断；播放时实时跟随音频滚动。");
    }
    if (isShimmer)
    {
        return juce::String::fromUTF8("尾音动态：青条是原声，黄条是 ") + juce::String(decaySec, 1)
             + juce::String::fromUTF8(" 秒主尾音，顶部跳动的青光格代表仙气泛音；播放时实时跟随音频滚动。");
    }
    return juce::String::fromUTF8("尾音动态：青条是原声，中间暗格是留白 ") + juce::String(preMs)
         + juce::String::fromUTF8("ms，黄条高低展示 ") + juce::String(decaySec, 1)
         + juce::String::fromUTF8(" 秒混响消散过程；播放音乐时 18 柱灯条实时滚动。");
}

void RedemptionVerbEditor::visibilityChanged()
{
    syncEditorVisibility();
}

void RedemptionVerbEditor::parentHierarchyChanged()
{
    syncEditorVisibility();
}

void RedemptionVerbEditor::syncEditorVisibility()
{
    const bool visibleNow = isVisible() && isShowing();
    processorRef.setEditorVisible(visibleNow);

    if (visibleNow)
    {
        if (! lastVisibleState || ! isTimerRunning())
            startTimerHz(kActiveTimerHz);
        lastVisibleState = true;
    }
    else
    {
        lastVisibleState = false;
        if (isVisible())
            startTimerHz(kHiddenPollHz);
        else
            stopTimer();
    }
}

void RedemptionVerbEditor::timerCallback()
{
    const bool visibleNow = isVisible() && isShowing();
    processorRef.setEditorVisible(visibleNow);

    if (! visibleNow)
    {
        if (lastVisibleState)
        {
            lastVisibleState = false;
            startTimerHz(kHiddenPollHz);
        }
        return; // Zero FIFO drain / zero FFT / zero repaint when hidden!
    }

    if (! lastVisibleState)
    {
        lastVisibleState = true;
        startTimerHz(kActiveTimerHz);
    }

    updateTelemetryAndVisuals();
}

void RedemptionVerbEditor::runTelemetryRefreshForTest()
{
    updateTelemetryAndVisuals();
}

void RedemptionVerbEditor::updateTelemetryAndVisuals()
{
    // Drain live Dry/Wet Lock-Free FFT FIFO & compute adaptive FFT spectrum
    spectrumAnalyzer.updateFromFifo(processorRef.getSpectrumFifo(), processorRef.getPreparedSampleRate());

    // Sync live meters & host automation updates
    const float outPeak = juce::jmax(processorRef.getOutputPeakL(), processorRef.getOutputPeakR());
    displayOutPeak = juce::jmax(outPeak, displayOutPeak * 0.84f);
    if (outPeak > 1.0f)
        clipHoldIntensity = 1.0f;
    else
        clipHoldIntensity = juce::jmax(0.0f, clipHoldIntensity - 0.05f);

    const float liveGr = processorRef.getDuckingGrDb();
    displayDuckGrDb = (liveGr > displayDuckGrDb)
        ? (displayDuckGrDb * 0.35f + liveGr * 0.65f)
        : (displayDuckGrDb * 0.78f + liveGr * 0.22f);

    const float liveCorr = juce::jlimit(-1.0f, 1.0f, processorRef.getStereoCorrelation());
    displayCorrelation = displayCorrelation * 0.72f + liveCorr * 0.28f;

    // Update 18-column live scrolling LED bar trail (maps -56..0 dBFS -> 0..1)
    auto rmsToBarNorm = [](float rms) noexcept -> float
    {
        if (rms <= 1.0e-4f)
            return 0.0f;
        const float db = 20.0f * std::log10(rms);
        return juce::jlimit(0.0f, 1.0f, (db + 56.0f) / 52.0f);
    };
    const float dryNow = rmsToBarNorm(processorRef.getDryRmsLevel());
    const float wetNow = rmsToBarNorm(processorRef.getWetRmsLevel());
    accumDryNorm = juce::jmax(accumDryNorm, dryNow);
    accumWetNorm = juce::jmax(accumWetNorm, wetNow);

    if (dryNow > 0.03f || wetNow > 0.03f)
        liveHoldFrames = 36; // stay in live scrolling mode for ~1.2s after audio stops
    else if (liveHoldFrames > 0)
        --liveHoldFrames;

    // Rightmost column tracks current block peak cleanly without decay-dip before shifting
    dryBarHistory[kTailBarCount - 1] = accumDryNorm;
    wetBarHistory[kTailBarCount - 1] = accumWetNorm;
    for (int i = 0; i < kTailBarCount; ++i)
        wetPeakHold[static_cast<size_t>(i)] = juce::jmax(wetBarHistory[static_cast<size_t>(i)],
                                                         wetPeakHold[static_cast<size_t>(i)] * 0.94f);

    if (++barScrollCounter >= 4)
    {
        barScrollCounter = 0;
        for (int i = 0; i < kTailBarCount - 1; ++i)
        {
            dryBarHistory[static_cast<size_t>(i)] = dryBarHistory[static_cast<size_t>(i + 1)];
            wetBarHistory[static_cast<size_t>(i)] = wetBarHistory[static_cast<size_t>(i + 1)];
            wetPeakHold[static_cast<size_t>(i)]   = wetPeakHold[static_cast<size_t>(i + 1)];
        }
        dryBarHistory[kTailBarCount - 1] = dryNow;
        wetBarHistory[kTailBarCount - 1] = wetNow;
        wetPeakHold[kTailBarCount - 1]   = wetNow;
        accumDryNorm = dryNow;
        accumWetNorm = wetNow;
    }

    // Advance sleek left-to-right light-wave pulse for animated idle preview
    const float decaySecNow = decayKnob != nullptr ? static_cast<float>(decayKnob->getValue()) : 2.2f;
    const float waveRate = juce::jlimit(0.012f, 0.036f, 0.042f / std::sqrt(juce::jmax(decaySecNow, 0.4f)));
    previewPulsePhase += waveRate;
    if (previewPulsePhase >= 1.0f)
        previewPulsePhase -= 1.0f;

    syncUiFromProcessorState();
    contentCanvas.repaint();
}

void RedemptionVerbEditor::resized()
{
    if (getWidth() <= 0 || getHeight() <= 0)
        return;

    const float sx = static_cast<float>(getWidth())  / static_cast<float>(redemption::ui::kBaseWidth);
    const float sy = static_cast<float>(getHeight()) / static_cast<float>(redemption::ui::kBaseHeight);
    contentCanvas.setBounds(0, 0, redemption::ui::kBaseWidth, redemption::ui::kBaseHeight);
    contentCanvas.setTransform(juce::AffineTransform::scale(sx, sy));
}

void RedemptionVerbEditor::layoutCanvas()
{
    auto area = contentCanvas.getLocalBounds();
    headerBounds = area.removeFromTop(54);
    footerBounds = area.removeFromBottom(30);

    auto body = area.reduced(14, 10);

    // Central visualizer stage: 612 px EQ Spectrum | 212 px Tail Shape | 92 px Vertical Meters (total 916 + 16 = 932)
    auto vizRow = body.removeFromTop(218);
    const int gap = 8;
    const int wMeter = 92;
    const int wTime  = 212;
    const int wEq    = vizRow.getWidth() - wTime - wMeter - gap * 2;

    eqZoneBounds = vizRow.removeFromLeft(wEq);
    eqPlotBounds = eqZoneBounds.reduced(10, 8).withTrimmedTop(24).withTrimmedLeft(28).withTrimmedBottom(18).withTrimmedRight(6);
    vizRow.removeFromLeft(gap);
    timeZoneBounds = vizRow.removeFromLeft(wTime);
    vizRow.removeFromLeft(gap);
    meterZoneBounds = vizRow;

    // Cache sub-regions of meterZoneBounds for hover teaching hints
    {
        auto mInner = meterZoneBounds.reduced(7, 8);
        clipMeterBounds = mInner.removeFromTop(20);
        mInner.removeFromTop(6);
        const int halfW = (mInner.getWidth() - 4) / 2;
        duckMeterBounds  = mInner.removeFromLeft(halfW);
        mInner.removeFromLeft(4);
        phaseMeterBounds = mInner;
    }

    body.removeFromTop(10);
    deckBounds = body;

    // --- Top HUD Control Placement: Laser-Aligned Uniform y = 12, h = 30 across ALL 10 elements ---
    // Brand nameplate occupies [14..106, y=12..42]; symmetric 14 px left/right margins; 8 px standard gaps
    bypassButton.setBounds(114, 12, 60, 30);
    modeButton.setBounds(182, 12, 116, 30);

    // Flush-joined 3-way Color Mode segmented switch [306..433] (-1 px overlap shares crisp 1 px divider)
    colorButtons[0].setBounds(306, 12, 43, 30);
    colorButtons[1].setBounds(348, 12, 43, 30);
    colorButtons[2].setBounds(390, 12, 43, 30);

    presetButton.setBounds(441, 12, 196, 30);

    // Flush-joined A|B segmented pair [645..702] + tight A->B copy button [708..752]
    slotAButton.setBounds(645, 12, 29, 30);
    slotBButton.setBounds(673, 12, 29, 30);
    abCopyButton.setBounds(708, 12, 44, 30);

    mixLockButton.setBounds(760, 12, 72, 30);
    zoomButton.setBounds(840, 12, 106, 30);

    // --- Bottom Symmetric 6-over-5 Full-Width Control Deck (zero pill collision!) ---
    auto deckInner   = deckBounds.reduced(12, 6); // 908 x 216
    auto topRow      = deckInner.removeFromTop(86);
    auto topSubStrip = deckInner.removeFromTop(18);
    auto dividerGap  = deckInner.removeFromTop(8);
    deckDividerY     = dividerGap.getCentreY();
    auto botRow      = deckInner.removeFromTop(86);
    auto botSubStrip = deckInner; // 18 px

    std::array<redemption::ui::CyberKnobTile*, 6> topKnobs {
        decayKnob.get(), preDelayKnob.get(), sizeKnob.get(),
        dampingKnob.get(), duckingKnob.get(), mixKnob.get()
    };
    const int topColW = topRow.getWidth() / 6;
    for (int i = 0; i < 6; ++i)
    {
        auto cell = topRow.removeFromLeft(i == 5 ? topRow.getWidth() : topColW);
        if (topKnobs[static_cast<size_t>(i)] != nullptr)
            topKnobs[static_cast<size_t>(i)]->setBounds(cell.reduced(6, 0));

        if (i == 1)
            syncPillButton.setBounds(cell.getCentreX() - 44, topSubStrip.getY(), 88, 18);
    }

    std::array<redemption::ui::CyberKnobTile*, 5> botKnobs {
        lowCutKnob.get(), highCutKnob.get(), modDepthKnob.get(),
        widthKnob.get(), bassMultKnob.get()
    };
    const int botColW = botRow.getWidth() / 5;
    for (int i = 0; i < 5; ++i)
    {
        auto cell = botRow.removeFromLeft(i == 4 ? botRow.getWidth() : botColW);
        if (botKnobs[static_cast<size_t>(i)] != nullptr)
            botKnobs[static_cast<size_t>(i)]->setBounds(cell.reduced(8, 0));

        if (i == 0)
            lowCutSlopeButton.setBounds(cell.getCentreX() - 44, botSubStrip.getY(), 88, 18);
        else if (i == 1)
            highCutSlopeButton.setBounds(cell.getCentreX() - 44, botSubStrip.getY(), 88, 18);
        else if (i == 4)
        {
            if (shimmerAmountKnob != nullptr)
                shimmerAmountKnob->setBounds(cell.reduced(8, 0));
            const int pitchW = 80;
            const int flipW  = 46;
            const int groupX = cell.getCentreX() - (pitchW + 4 + flipW) / 2;
            shimmerPitchButton.setBounds(groupX, botSubStrip.getY(), pitchW, 18);
            contextFlipButton.setBounds(groupX + pitchW + 4, botSubStrip.getY(), flipW, 18);
        }
    }
}

//==============================================================================
// 1D Horizontal-Only Drag EQ + Full Visualizer Hover Teaching Hints
//==============================================================================
RedemptionVerbEditor::EqDragHandle RedemptionVerbEditor::hitTestEqHandle(juce::Point<float> logicalPos) const noexcept
{
    if (eqPlotBounds.isEmpty() || ! eqPlotBounds.expanded(12, 10).toFloat().contains(logicalPos))
        return EqDragHandle::None;

    const float lowCutHz  = lowCutKnob  != nullptr ? static_cast<float>(lowCutKnob->getValue())  : 140.0f;
    const float highCutHz = highCutKnob != nullptr ? static_cast<float>(highCutKnob->getValue()) : 9500.0f;
    int loSlope = 0, hiSlope = 0;
    if (const auto* r = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kLowCutSlopeParamId))
        loSlope = juce::jlimit(0, 2, static_cast<int>(std::lround(r->load(std::memory_order_relaxed))));
    if (const auto* r = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kHighCutSlopeParamId))
        hiSlope = juce::jlimit(0, 2, static_cast<int>(std::lround(r->load(std::memory_order_relaxed))));

    const auto plotF = eqPlotBounds.toFloat();
    constexpr float dbTop = 6.0f;
    constexpr float dbBot = -66.0f;
    auto dbToY = [&](float db) -> float
    {
        const float norm = (db - dbBot) / (dbTop - dbBot);
        return plotF.getBottom() - juce::jlimit(0.0f, 1.0f, norm) * plotF.getHeight();
    };

    const float nxLo = plotF.getX() + freqToNormX(lowCutHz) * plotF.getWidth();
    const float nyLo = dbToY(eqFilterResponseDb(lowCutHz, lowCutHz, loSlope, highCutHz, hiSlope));
    const float nxHi = plotF.getX() + freqToNormX(highCutHz) * plotF.getWidth();
    const float nyHi = dbToY(eqFilterResponseDb(highCutHz, lowCutHz, loSlope, highCutHz, hiSlope));

    const float distLo = logicalPos.getDistanceFrom({ nxLo, nyLo });
    const float distHi = logicalPos.getDistanceFrom({ nxHi, nyHi });
    const float dxLo   = std::abs(logicalPos.x - nxLo);
    const float dxHi   = std::abs(logicalPos.x - nxHi);

    const bool hitLo = (distLo <= 16.0f) || (dxLo <= 8.0f && plotF.contains(logicalPos));
    const bool hitHi = (distHi <= 16.0f) || (dxHi <= 8.0f && plotF.contains(logicalPos));

    if (hitLo && hitHi)
        return (distLo <= distHi) ? EqDragHandle::LowCut : EqDragHandle::HighCut;
    if (hitLo)
        return EqDragHandle::LowCut;
    if (hitHi)
        return EqDragHandle::HighCut;
    return EqDragHandle::None;
}

void RedemptionVerbEditor::applyEqDragHorizontalPos(EqDragHandle handle, float logicalX)
{
    if (handle == EqDragHandle::None || eqPlotBounds.getWidth() <= 0)
        return;

    const auto plotF = eqPlotBounds.toFloat();
    const float normX = juce::jlimit(0.0f, 1.0f, (logicalX - plotF.getX()) / plotF.getWidth());
    const float rawHz = normXToFreq(normX);

    if (handle == EqDragHandle::LowCut)
    {
        const float hz = juce::jlimit(20.0f, 1000.0f, rawHz);
        if (auto* p = processorRef.getAPVTS().getParameter(redemption::presets::kLowCutHzParamId))
            p->setValueNotifyingHost(p->convertTo0to1(hz));
        setHoverHint(juce::String::fromUTF8("正在左右拖动低切频点：") + formatHz(hz)
                     + juce::String::fromUTF8("（双击圆点可复位 140 Hz）"));
    }
    else if (handle == EqDragHandle::HighCut)
    {
        const float hz = juce::jlimit(1500.0f, 20000.0f, rawHz);
        if (auto* p = processorRef.getAPVTS().getParameter(redemption::presets::kHighCutHzParamId))
            p->setValueNotifyingHost(p->convertTo0to1(hz));
        setHoverHint(juce::String::fromUTF8("正在左右拖动高切频点：") + formatHz(hz)
                     + juce::String::fromUTF8("（双击圆点可复位 9.50 kHz）"));
    }
    contentCanvas.repaint(eqZoneBounds);
}

void RedemptionVerbEditor::handleCanvasMouseMove(const juce::MouseEvent& e)
{
    if (activeEqHandle != EqDragHandle::None)
        return;

    const auto prevEq  = hoveredEqHandle;
    const auto prevViz = hoveredVizZone;
    hoveredEqHandle = hitTestEqHandle(e.position);

    if (hoveredEqHandle != EqDragHandle::None)
    {
        hoveredVizZone = VizHoverZone::EqCanvas;
        contentCanvas.setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        if (hoveredEqHandle == EqDragHandle::LowCut)
        {
            const float hz = lowCutKnob != nullptr ? static_cast<float>(lowCutKnob->getValue()) : 140.0f;
            int s = 0;
            if (const auto* r = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kLowCutSlopeParamId))
                s = juce::jlimit(0, 2, static_cast<int>(std::lround(r->load(std::memory_order_relaxed))));
            setHoverHint(juce::String::fromUTF8("按住左右拖动低切圆点（当前 ") + formatHz(hz)
                         + " / " + juce::String(getSlopeDbValue(s))
                         + juce::String::fromUTF8(" dB）：切掉混响低频浑浊，双击复位。"));
        }
        else
        {
            const float hz = highCutKnob != nullptr ? static_cast<float>(highCutKnob->getValue()) : 9500.0f;
            int s = 0;
            if (const auto* r = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kHighCutSlopeParamId))
                s = juce::jlimit(0, 2, static_cast<int>(std::lround(r->load(std::memory_order_relaxed))));
            setHoverHint(juce::String::fromUTF8("按住左右拖动高切圆点（当前 ") + formatHz(hz)
                         + " / " + juce::String(getSlopeDbValue(s))
                         + juce::String::fromUTF8(" dB）：削弱混响刺耳齿音，双击复位。"));
        }
    }
    else
    {
        contentCanvas.setMouseCursor(juce::MouseCursor::NormalCursor);

        const auto pt = e.position.toInt();
        if (timeZoneBounds.contains(pt))
        {
            hoveredVizZone = VizHoverZone::TailShape;
            setHoverHint(buildTailShapeHoverSummary());
        }
        else if (clipMeterBounds.contains(pt))
        {
            hoveredVizZone = VizHoverZone::ClipLed;
            setHoverHint(juce::String::fromUTF8("过载指示灯：平时保持暗色，仅当输出超过 0 dB 时亮红提醒（已内置柔和保护防破音）。"));
        }
        else if (duckMeterBounds.contains(pt))
        {
            hoveredVizZone = VizHoverZone::DuckMeter;
            setHoverHint(juce::String::fromUTF8("闪避压低表：原声响起时红条向下压低混响音量，声音停顿时迅速回弹，让歌词和节奏始终清晰。"));
        }
        else if (phaseMeterBounds.contains(pt))
        {
            hoveredVizZone = VizHoverZone::PhaseMeter;
            setHoverHint(juce::String::fromUTF8("竖向相位安全表：越靠上 (+1 绿区) 越居中安全；中间 (0 青区) 宽广立体声；掉进下方 (-1 红区) 容易反相发虚，请调小立体声宽度。"));
        }
        else if (eqZoneBounds.contains(pt))
        {
            hoveredVizZone = VizHoverZone::EqCanvas;
            setHoverHint(juce::String::fromUTF8("混响滤波与频谱：青色曲线是原声，黄色曲线是混响声，白线是当前高低切形状；直接左右拖动圆点就能切频。"));
        }
        else
        {
            hoveredVizZone = VizHoverZone::None;
            if (prevEq != EqDragHandle::None || prevViz != VizHoverZone::None)
                clearHoverHint();
        }
    }

    if (hoveredEqHandle != prevEq)
        contentCanvas.repaint(eqZoneBounds);
}

void RedemptionVerbEditor::handleCanvasMouseExit(const juce::MouseEvent&)
{
    if (activeEqHandle == EqDragHandle::None)
    {
        const bool hadHover = (hoveredEqHandle != EqDragHandle::None) || (hoveredVizZone != VizHoverZone::None);
        hoveredEqHandle = EqDragHandle::None;
        hoveredVizZone  = VizHoverZone::None;
        contentCanvas.setMouseCursor(juce::MouseCursor::NormalCursor);
        if (hadHover)
        {
            clearHoverHint();
            contentCanvas.repaint(eqZoneBounds);
        }
    }
}

void RedemptionVerbEditor::handleCanvasMouseDown(const juce::MouseEvent& e)
{
    // Clicking anywhere on the canvas commits/dismisses any active inline numeric box
    juce::Component::unfocusAllComponents();

    if (! e.mods.isLeftButtonDown())
        return;

    const auto hit = hitTestEqHandle(e.position);
    if (hit == EqDragHandle::None)
        return;

    activeEqHandle  = hit;
    hoveredEqHandle = hit;
    const char* paramId = (hit == EqDragHandle::LowCut)
        ? redemption::presets::kLowCutHzParamId
        : redemption::presets::kHighCutHzParamId;
    activeEqGestureParam = processorRef.getAPVTS().getParameter(paramId);
    if (activeEqGestureParam != nullptr)
        activeEqGestureParam->beginChangeGesture();

    contentCanvas.setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
    applyEqDragHorizontalPos(activeEqHandle, e.position.x);
}

void RedemptionVerbEditor::handleCanvasMouseDrag(const juce::MouseEvent& e)
{
    if (activeEqHandle == EqDragHandle::None)
        return;

    // Strictly 1D horizontal: vertical mouse offset e.position.y is completely ignored!
    applyEqDragHorizontalPos(activeEqHandle, e.position.x);
}

void RedemptionVerbEditor::handleCanvasMouseUp(const juce::MouseEvent&)
{
    if (activeEqGestureParam != nullptr)
    {
        activeEqGestureParam->endChangeGesture();
        activeEqGestureParam = nullptr;
    }
    if (activeEqHandle != EqDragHandle::None)
    {
        activeEqHandle = EqDragHandle::None;
        contentCanvas.setMouseCursor(hoveredEqHandle != EqDragHandle::None
                                         ? juce::MouseCursor::LeftRightResizeCursor
                                         : juce::MouseCursor::NormalCursor);
        contentCanvas.repaint(eqZoneBounds);
    }
}

void RedemptionVerbEditor::handleCanvasMouseDoubleClick(const juce::MouseEvent& e)
{
    const auto hit = hitTestEqHandle(e.position);
    if (hit == EqDragHandle::None)
        return;

    const char* paramId = (hit == EqDragHandle::LowCut)
        ? redemption::presets::kLowCutHzParamId
        : redemption::presets::kHighCutHzParamId;
    const float defaultHz = (hit == EqDragHandle::LowCut) ? 140.0f : 9500.0f;

    if (auto* p = processorRef.getAPVTS().getParameter(paramId))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost(p->convertTo0to1(defaultHz));
        p->endChangeGesture();
    }
    contentCanvas.repaint(eqZoneBounds);
}

bool RedemptionVerbEditor::simulateEqHorizontalDragForTest(bool isLowCut, float targetHz, float verticalJitterPx)
{
    if (eqPlotBounds.isEmpty())
        layoutCanvas();

    const auto plotF = eqPlotBounds.toFloat();
    const float startHz = isLowCut
        ? (lowCutKnob != nullptr ? static_cast<float>(lowCutKnob->getValue()) : 140.0f)
        : (highCutKnob != nullptr ? static_cast<float>(highCutKnob->getValue()) : 9500.0f);
    const float startX = plotF.getX() + freqToNormX(startHz) * plotF.getWidth();
    const float startY = plotF.getCentreY();

    const auto hit = hitTestEqHandle({ startX, startY });
    const auto expected = isLowCut ? EqDragHandle::LowCut : EqDragHandle::HighCut;
    if (hit != expected)
        return false;

    const char* paramId = isLowCut ? redemption::presets::kLowCutHzParamId : redemption::presets::kHighCutHzParamId;
    activeEqHandle = expected;
    activeEqGestureParam = processorRef.getAPVTS().getParameter(paramId);
    if (activeEqGestureParam != nullptr)
        activeEqGestureParam->beginChangeGesture();

    const float targetX = plotF.getX() + freqToNormX(targetHz) * plotF.getWidth();
    (void) verticalJitterPx;
    applyEqDragHorizontalPos(activeEqHandle, targetX);

    if (activeEqGestureParam != nullptr)
    {
        activeEqGestureParam->endChangeGesture();
        activeEqGestureParam = nullptr;
    }
    activeEqHandle = EqDragHandle::None;
    return true;
}

bool RedemptionVerbEditor::simulateTypedKnobInputForTest(const char* paramId, const juce::String& text)
{
    using namespace redemption::presets;
    const juce::String id(paramId);
    redemption::ui::CyberKnobTile* target = nullptr;
    if      (id == kDecaySecParamId)      target = decayKnob.get();
    else if (id == kPreDelayMsParamId)    target = preDelayKnob.get();
    else if (id == kSizeParamId)          target = sizeKnob.get();
    else if (id == kDampingParamId)       target = dampingKnob.get();
    else if (id == kDuckingParamId)       target = duckingKnob.get();
    else if (id == kMixParamId)           target = mixKnob.get();
    else if (id == kLowCutHzParamId)      target = lowCutKnob.get();
    else if (id == kHighCutHzParamId)     target = highCutKnob.get();
    else if (id == kModDepthParamId)      target = modDepthKnob.get();
    else if (id == kWidthParamId)         target = widthKnob.get();
    else if (id == kBassMultParamId)      target = bassMultKnob.get();
    else if (id == kShimmerAmountParamId) target = shimmerAmountKnob.get();

    if (target == nullptr)
        return false;

    return target->applyTypedValueString(text);
}

void RedemptionVerbEditor::simulateColorButtonClickForTest(int colorIdx)
{
    const int safe = juce::jlimit(0, 2, colorIdx);
    colorButtons[static_cast<size_t>(safe)].triggerClick();
}

void RedemptionVerbEditor::simulateMenuParamChangeForTest(const char* paramId, float denormVal)
{
    setParamWithGesture(processorRef.getAPVTS().getParameter(paramId), denormVal);
    syncUiFromProcessorState();
}

bool RedemptionVerbEditor::simulatePreDelayDragWhileSyncedForTest(float newMs)
{
    if (preDelayKnob == nullptr)
        return false;
    disengagePreDelaySyncIfActive();
    setParamWithGesture(processorRef.getAPVTS().getParameter(redemption::presets::kPreDelayMsParamId),
                        juce::jlimit(0.0f, 250.0f, newMs));
    updatePreDelayDisplay();
    return true;
}

double RedemptionVerbEditor::getPreDelayVisualPropForTest() noexcept
{
    if (preDelayKnob == nullptr)
        return -1.0;
    auto& s = preDelayKnob->getSlider();
    if (s.getProperties().contains("visualPropOverride"))
        return static_cast<double>(s.getProperties()["visualPropOverride"]);
    return s.valueToProportionOfLength(s.getValue());
}

void RedemptionVerbEditor::paint(juce::Graphics& g)
{
    g.fillAll(redemption::ui::colours::bgChassis);
}

void RedemptionVerbEditor::paintCanvas(juce::Graphics& g) const
{
    using namespace redemption::ui;

    g.fillAll(colours::bgChassis);

    // Subtle Night City Cyberdeck micro-dot matrix & circuit rails on chassis
    g.setColour(colours::gridLine.withAlpha(0.32f));
    for (int y = 60; y < kBaseHeight - 30; y += 24)
        g.drawHorizontalLine(y, 0.0f, static_cast<float>(kBaseWidth));

    g.setColour(colours::neonCyan.withAlpha(0.11f));
    for (int y = 72; y < kBaseHeight - 36; y += 24)
    {
        for (int x = 24; x < kBaseWidth - 20; x += 48)
            g.fillRect(static_cast<float>(x), static_cast<float>(y), 1.5f, 1.5f);
    }

    // Subtle vertical circuit traces along extreme left/right chassis gutters
    g.setColour(colours::cyberYellow.withAlpha(0.22f));
    g.fillRect(4.0f, 70.0f, 1.5f, 90.0f);
    g.setColour(colours::neonCyan.withAlpha(0.24f));
    g.fillRect(static_cast<float>(kBaseWidth) - 5.5f, 180.0f, 1.5f, 110.0f);
    g.setColour(colours::cyberCrimson.withAlpha(0.26f));
    g.fillRect(4.0f, 340.0f, 1.5f, 68.0f);

    drawHeaderBackdrop(g, headerBounds);
    drawEqSpectrumZone(g, eqZoneBounds);
    drawTimeEnvelopeZone(g, timeZoneBounds);
    drawSlimMeterStrip(g, meterZoneBounds);
    drawControlDeckBackdrop(g, deckBounds);
    drawTooltipFooter(g, footerBounds);
}

void RedemptionVerbEditor::drawHeaderBackdrop(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    juce::ColourGradient hdrGrad(colours::bgHeader.brighter(0.06f), 0.0f, 0.0f,
                                 colours::bgChassis, 0.0f, static_cast<float>(bounds.getBottom()), false);
    g.setGradientFill(hdrGrad);
    g.fillRect(bounds);

    // Cyberpunk 2077 multi-segment high-voltage top power rail
    g.setColour(colours::cyberYellow);
    g.fillRect(0, 0, 114, 2);
    g.setColour(processorRef.isBypassed() ? colours::cyberCrimson : colours::signalGreen);
    g.fillRect(114, 0, 64, 2);
    g.setColour(colours::neonCyan.withAlpha(0.75f));
    g.fillRect(178, 0, bounds.getWidth() - 250, 1);
    g.setColour(colours::cyberCrimson.withAlpha(0.85f));
    g.fillRect(bounds.getWidth() - 72, 0, 72, 2);

    g.setColour(colours::borderBright.withAlpha(0.75f));
    g.drawHorizontalLine(bounds.getBottom() - 1, 0.0f, static_cast<float>(bounds.getRight()));

    // Clean Regular Rounded CP2077 Cyberdeck Yellow Brand Nameplate (EXACT y = 12, h = 30 aligned with all buttons!)
    auto brandTag = juce::Rectangle<float>(14.0f, 12.0f, 92.0f, 30.0f);
    auto tagPath  = makeCleanRoundedRect(brandTag, 4.5f);
    g.setColour(colours::cyberYellow);
    g.fillPath(tagPath);

    // Arasaka crimson left power accent cleanly clipped inside the rounded left edge
    {
        juce::Graphics::ScopedSaveState ss(g);
        g.reduceClipRegion(tagPath);
        g.setColour(colours::cyberCrimson);
        g.fillRect(brandTag.getX(), brandTag.getY(), 4.5f, brandTag.getHeight());
    }

    g.setColour(colours::textOnYellow);
    g.setFont(makeChineseFont(16.0f, true));
    g.drawText(juce::String::fromUTF8("救赎混响"), brandTag.toNearestInt().withTrimmedLeft(5), juce::Justification::centred, false);
}

void RedemptionVerbEditor::drawEqSpectrumZone(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    const bool bypassed = processorRef.isBypassed();
    const float activeAlpha = bypassed ? 0.45f : 1.0f;

    auto outerF = bounds.toFloat();
    drawCyberPanelFrame(g, outerF, bypassed ? colours::cyberCrimson : colours::neonCyan, 6.0f);

    auto inner = bounds.reduced(10, 8);
    auto topBar = inner.removeFromTop(20);

    int loSlope = 0, hiSlope = 0;
    if (const auto* r = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kLowCutSlopeParamId))
        loSlope = juce::jlimit(0, 2, static_cast<int>(std::lround(r->load(std::memory_order_relaxed))));
    if (const auto* r = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kHighCutSlopeParamId))
        hiSlope = juce::jlimit(0, 2, static_cast<int>(std::lround(r->load(std::memory_order_relaxed))));

    g.setColour(colours::cyberYellow);
    g.setFont(makeChineseFont(12.5f, true));
    g.drawText(juce::String::fromUTF8("混响滤波与频谱"), topBar.removeFromLeft(110), juce::Justification::centredLeft, false);

    g.setFont(makeChineseFont(10.5f, false));
    g.setColour(colours::neonCyan);
    g.drawText(juce::String::fromUTF8("■ 原声"), topBar.removeFromLeft(50), juce::Justification::centredLeft, false);
    g.setColour(colours::cyberYellow.withMultipliedAlpha(activeAlpha));
    g.drawText(juce::String::fromUTF8("■ 混响声"), topBar.removeFromLeft(62), juce::Justification::centredLeft, false);
    g.setColour(colours::textSecondary);
    g.drawText(juce::String::fromUTF8("↔ 拖准星切高低频"), topBar.removeFromLeft(118), juce::Justification::centredLeft, false);

    if (bypassed)
    {
        auto bpTag = topBar.removeFromRight(126).reduced(0, 1).toFloat();
        auto bpPath = makeCleanRoundedRect(bpTag, 3.5f);
        g.setColour(colours::cyberCrimson.withAlpha(0.24f));
        g.fillPath(bpPath);
        drawHazardStripesInPath(g, bpPath, bpTag, colours::cyberCrimson.withAlpha(0.22f), 6.0f, 1.3f);
        g.setColour(colours::cyberCrimson);
        g.strokePath(bpPath, juce::PathStrokeType(1.1f));
        g.setFont(makeChineseFont(10.0f, true));
        g.drawText(juce::String::fromUTF8("已旁通 · 仅原声"), bpTag.toNearestInt(), juce::Justification::centred, false);
    }
    else
    {
        auto slTag = topBar.removeFromRight(136).reduced(0, 1).toFloat();
        auto slPath = makeCleanRoundedRect(slTag, 3.5f);
        g.setColour(colours::bgCavity.withAlpha(0.85f));
        g.fillPath(slPath);
        g.setColour(colours::borderSubtle.brighter(0.15f));
        g.strokePath(slPath, juce::PathStrokeType(0.85f));
        g.setColour(colours::neonCyan.withAlpha(0.92f));
        g.setFont(makeChineseFont(9.8f, true));
        const juce::String slopeTxt = juce::String::fromUTF8("低切 ") + juce::String(getSlopeDbValue(loSlope))
                                    + juce::String::fromUTF8("dB · 高切 ") + juce::String(getSlopeDbValue(hiSlope)) + "dB";
        g.drawText(slopeTxt, slTag.toNearestInt(), juce::Justification::centred, true);
    }

    inner.removeFromTop(4);
    auto plot = inner.withTrimmedLeft(28).withTrimmedBottom(18).withTrimmedRight(6);
    auto plotF = plot.toFloat();

    // Recessed Kiroshi Optical Visor Cavity with subtle CRT scanlines
    g.setColour(colours::bgCavity);
    g.fillRect(plotF);
    drawCrtScanlines(g, plotF, 0.14f, 3);
    g.setColour(colours::borderBright.withAlpha(0.75f));
    g.drawRect(plotF, 1.0f);

    constexpr float dbTop = 6.0f;
    constexpr float dbBot = -66.0f;
    auto dbToY = [&](float db) -> float
    {
        const float norm = (db - dbBot) / (dbTop - dbBot);
        return plotF.getBottom() - juce::jlimit(0.0f, 1.0f, norm) * plotF.getHeight();
    };

    const std::array<int, 6> dbMarks { 0, -12, -24, -36, -48, -60 };
    g.setFont(makeChineseFont(9.5f, false));
    for (int db : dbMarks)
    {
        const float y = dbToY(static_cast<float>(db));
        g.setColour(db == 0 ? colours::borderBright : colours::gridLine);
        g.drawHorizontalLine(static_cast<int>(std::lround(y)), plotF.getX(), plotF.getRight());
        g.setColour(colours::textMuted);
        g.drawText(juce::String(db), inner.getX(), static_cast<int>(y) - 6, 24, 12, juce::Justification::centredRight, false);
    }

    const std::array<std::pair<float, const char*>, 10> hzMarks {{
        { 20.0f, "20" }, { 50.0f, "50" }, { 100.0f, "100" }, { 200.0f, "200" }, { 500.0f, "500" },
        { 1000.0f, "1k" }, { 2000.0f, "2k" }, { 5000.0f, "5k" }, { 10000.0f, "10k" }, { 20000.0f, "20k" }
    }};
    for (const auto& [hz, label] : hzMarks)
    {
        const float x = plotF.getX() + freqToNormX(hz) * plotF.getWidth();
        g.setColour(colours::gridLine);
        g.drawVerticalLine(static_cast<int>(std::lround(x)), plotF.getY(), plotF.getBottom());
        g.setColour(colours::textMuted);
        g.drawText(label, static_cast<int>(x) - 16, plot.getBottom() + 2, 32, 14, juce::Justification::centred, false);
    }

    const float lowCutHz  = lowCutKnob  != nullptr ? static_cast<float>(lowCutKnob->getValue())  : 140.0f;
    const float highCutHz = highCutKnob != nullptr ? static_cast<float>(highCutKnob->getValue()) : 9500.0f;

    juce::Graphics::ScopedSaveState clipState(g);
    g.reduceClipRegion(plot);

    // 1. Live Dry & Wet Dual Spectrum with Dual-Pass Neon Bloom
    const auto& dryBins = spectrumAnalyzer.getDryDb();
    const auto& wetBins = spectrumAnalyzer.getWetDb();
    juce::Path dryFill, dryStroke, wetFill, wetStroke;
    constexpr int nBins = LiveSpectrumAnalyzer::kDisplayPts;

    for (int i = 0; i < nBins; ++i)
    {
        const float normX = static_cast<float>(i) / static_cast<float>(nBins - 1);
        const float px    = plotF.getX() + normX * plotF.getWidth();
        const float pyDry = dbToY(dryBins[static_cast<size_t>(i)]);
        const float pyWet = dbToY(wetBins[static_cast<size_t>(i)]);

        if (i == 0)
        {
            dryFill.startNewSubPath(px, plotF.getBottom());
            dryFill.lineTo(px, pyDry);
            dryStroke.startNewSubPath(px, pyDry);

            wetFill.startNewSubPath(px, plotF.getBottom());
            wetFill.lineTo(px, pyWet);
            wetStroke.startNewSubPath(px, pyWet);
        }
        else
        {
            dryFill.lineTo(px, pyDry);
            dryStroke.lineTo(px, pyDry);
            wetFill.lineTo(px, pyWet);
            wetStroke.lineTo(px, pyWet);
        }
    }
    dryFill.lineTo(plotF.getRight(), plotF.getBottom());
    dryFill.closeSubPath();
    wetFill.lineTo(plotF.getRight(), plotF.getBottom());
    wetFill.closeSubPath();

    g.setGradientFill(juce::ColourGradient(colours::neonCyan.withAlpha(0.24f), 0.0f, plotF.getY(),
                                           colours::neonCyan.withAlpha(0.02f), 0.0f, plotF.getBottom(), false));
    g.fillPath(dryFill);
    g.setColour(colours::neonCyan.withAlpha(0.24f));
    g.strokePath(dryStroke, juce::PathStrokeType(4.2f));
    g.setColour(colours::neonCyan.withAlpha(0.92f));
    g.strokePath(dryStroke, juce::PathStrokeType(1.45f));

    if (! bypassed)
    {
        g.setGradientFill(juce::ColourGradient(colours::cyberYellow.withAlpha(0.28f), 0.0f, plotF.getY(),
                                               colours::cyberYellow.withAlpha(0.03f), 0.0f, plotF.getBottom(), false));
        g.fillPath(wetFill);
        g.setColour(colours::cyberYellow.withAlpha(0.26f));
        g.strokePath(wetStroke, juce::PathStrokeType(4.6f));
        g.setColour(colours::cyberYellow.withAlpha(0.95f));
        g.strokePath(wetStroke, juce::PathStrokeType(1.65f));
    }

    // 2. Exact 12 / 24 / 36 dB/oct Butterworth Curve + 45-deg Crimson Hazard Hatching inside Cut-Off Zones!
    juce::Path eqCurvePath, eqShadePath;
    constexpr int kEqSteps = 180;
    const float y0Db = dbToY(0.0f);
    for (int i = 0; i <= kEqSteps; ++i)
    {
        const float normX = static_cast<float>(i) / static_cast<float>(kEqSteps);
        const float px    = plotF.getX() + normX * plotF.getWidth();
        const float freq  = normXToFreq(normX);
        const float pyEq  = dbToY(eqFilterResponseDb(freq, lowCutHz, loSlope, highCutHz, hiSlope));

        if (i == 0)
        {
            eqCurvePath.startNewSubPath(px, pyEq);
            eqShadePath.startNewSubPath(px, y0Db);
            eqShadePath.lineTo(px, pyEq);
        }
        else
        {
            eqCurvePath.lineTo(px, pyEq);
            eqShadePath.lineTo(px, pyEq);
        }
    }
    eqShadePath.lineTo(plotF.getRight(), y0Db);
    eqShadePath.closeSubPath();

    // Base crimson tint + signature Cyberpunk 45-degree hazard hatch lines inside cut-off regions!
    g.setColour(colours::cyberCrimson.withAlpha(0.11f * activeAlpha));
    g.fillPath(eqShadePath);
    drawHazardStripesInPath(g, eqShadePath, plotF, colours::cyberCrimson.withAlpha(0.17f * activeAlpha), 9.0f, 1.15f);

    // Subtle neon outer bloom + razor-sharp white EQ curve
    g.setColour(colours::neonCyan.withAlpha(0.20f * activeAlpha));
    g.strokePath(eqCurvePath, juce::PathStrokeType(4.5f));
    g.setColour(colours::textPrimary.withAlpha(0.96f * activeAlpha));
    g.strokePath(eqCurvePath, juce::PathStrokeType(2.0f));

    // 3. Interactive 1D Horizontal-Drag Kiroshi Optical Targeting Reticle Nodes
    auto drawEqNode = [&](float hz, juce::Colour nodeCol, const juce::String& tag, EqDragHandle handleKind)
    {
        const bool isActive = (activeEqHandle == handleKind);
        const bool isHover  = (hoveredEqHandle == handleKind) || isActive;
        const float nx = plotF.getX() + freqToNormX(hz) * plotF.getWidth();
        const float ny = dbToY(eqFilterResponseDb(hz, lowCutHz, loSlope, highCutHz, hiSlope));
        const auto col = nodeCol.withMultipliedAlpha(activeAlpha);

        // Vertical glowing laser guide beam
        g.setColour(col.withAlpha((isHover ? 0.58f : 0.25f) * activeAlpha));
        g.drawVerticalLine(static_cast<int>(std::lround(nx)), plotF.getY(), plotF.getBottom());

        // Kiroshi Diamond Targeting Reticle + Crosshair Ticks
        const float rOuter = isActive ? 11.0f : (isHover ? 9.5f : 8.0f);
        juce::Path diamond;
        diamond.startNewSubPath(nx, ny - rOuter);
        diamond.lineTo(nx + rOuter, ny);
        diamond.lineTo(nx, ny + rOuter);
        diamond.lineTo(nx - rOuter, ny);
        diamond.closeSubPath();

        g.setColour(col.withAlpha((isHover ? 0.34f : 0.18f) * activeAlpha));
        g.fillPath(diamond);
        g.setColour(col.withAlpha((isHover ? 0.98f : 0.78f) * activeAlpha));
        g.strokePath(diamond, juce::PathStrokeType(isHover ? 1.75f : 1.35f));

        // 4 optical crosshair ticks extending outside diamond
        const float t0 = rOuter + 1.5f;
        const float t1 = rOuter + (isHover ? 5.5f : 3.5f);
        g.drawLine(nx - t1, ny, nx - t0, ny, 1.3f);
        g.drawLine(nx + t0, ny, nx + t1, ny, 1.3f);
        g.drawLine(nx, ny - t1, nx, ny - t0, 1.1f);
        g.drawLine(nx, ny + t0, nx, ny + t1, 1.1f);

        // Luminous inner core dot
        g.setColour(isActive ? colours::textPrimary : col);
        g.fillEllipse(nx - 2.6f, ny - 2.6f, 5.2f, 5.2f);

        // Clean Regular Rounded Floating Frequency Tag (unified Neon Cyan for both LowCut & HighCut!)
        const float labelX = juce::jlimit(plotF.getX() + 4.0f, plotF.getRight() - 66.0f, nx - 31.0f);
        auto pill = juce::Rectangle<float>(labelX, plotF.getY() + 4.0f, 62.0f, 17.0f);
        auto pillPath = makeCleanRoundedRect(pill, 3.5f);
        g.setColour(isActive ? col : colours::bgChassis.withAlpha(0.92f));
        g.fillPath(pillPath);
        g.setColour(col);
        g.strokePath(pillPath, juce::PathStrokeType(isHover ? 1.4f : 1.0f));
        g.setColour(isActive ? colours::textOnYellow : col);
        g.setFont(makeChineseFont(9.8f, true));
        g.drawText(tag, pill.toNearestInt(), juce::Justification::centred, false);
    };

    drawEqNode(lowCutHz,  colours::neonCyan, formatHz(lowCutHz),  EqDragHandle::LowCut);
    drawEqNode(highCutHz, colours::neonCyan, formatHz(highCutHz), EqDragHandle::HighCut);
}

//==============================================================================
// BOLD CYBERPUNK 18-Column Segmented LED Matrix & Live Motion Visualizer ("尾音动态")
//==============================================================================
void RedemptionVerbEditor::drawTimeEnvelopeZone(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    const bool bypassed = processorRef.isBypassed();
    const float activeAlpha = bypassed ? 0.42f : 1.0f;

    const int activeM = redemption::dsp::resolveSafeModeIndex(
        processorRef.getRequestedModeIndex(), redemption::dsp::kMaxEnabledModeIndex);
    const bool isNonlin  = (activeM == static_cast<int>(redemption::dsp::ReverbMode::Nonlin));
    const bool isShimmer = (activeM == static_cast<int>(redemption::dsp::ReverbMode::Shimmer));
    const float decaySec = decayKnob != nullptr ? static_cast<float>(decayKnob->getValue()) : 2.2f;
    const float gateSec  = redemption::dsp::computeNonlinGateSeconds(decaySec);
    const float dampNorm = dampingKnob != nullptr ? static_cast<float>(dampingKnob->getValue() / 100.0) : 0.45f;
    const float shimNorm = shimmerAmountKnob != nullptr ? static_cast<float>(shimmerAmountKnob->getValue() / 100.0) : 0.35f;

    int syncIdx = 0;
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kPreDelaySyncParamId))
        syncIdx = juce::jlimit(0, 8, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));
    const float freeMs = preDelayKnob != nullptr ? static_cast<float>(preDelayKnob->getValue()) : 20.0f;
    const float preDelayMs = static_cast<float>(
        redemption::dsp::DualTapPreDelay::computeTargetMs(freeMs, syncIdx, processorRef.getHostBpm()));

    const bool isLiveScrolling = (! bypassed) && (liveHoldFrames > 0);

    auto outerF = bounds.toFloat();
    drawCyberPanelFrame(g, outerF,
                        bypassed ? colours::cyberCrimson : (isNonlin ? colours::neonCyan : colours::cyberYellow),
                        6.0f);

    auto inner = bounds.reduced(10, 8);

    // Header Row 1: Plain title "尾音动态" + Clean Rounded Live / Preview / Bypass status badge
    auto titleRow = inner.removeFromTop(18);
    g.setColour(colours::cyberYellow);
    g.setFont(makeChineseFont(12.0f, true));
    g.drawText(juce::String::fromUTF8("尾音动态"), titleRow.removeFromLeft(68), juce::Justification::centredLeft, false);

    const juce::String modePillTxt = bypassed
        ? juce::String::fromUTF8("已旁通")
        : (isLiveScrolling ? juce::String::fromUTF8("● 实时") : juce::String::fromUTF8("▶ 动效预览"));
    const auto pillCol = bypassed
        ? colours::cyberCrimson
        : (isLiveScrolling ? colours::signalGreen : (isNonlin ? colours::neonCyan : colours::cyberYellow));
    auto badgeRect = titleRow.removeFromRight(66).reduced(0, 1).toFloat();
    auto badgePath = makeCleanRoundedRect(badgeRect, 3.5f);
    g.setColour(pillCol.withAlpha(0.16f));
    g.fillPath(badgePath);
    g.setColour(pillCol.withAlpha(0.78f));
    g.strokePath(badgePath, juce::PathStrokeType(0.95f));
    g.setColour(pillCol);
    g.setFont(makeChineseFont(9.5f, true));
    g.drawText(modePillTxt, badgeRect.toNearestInt(), juce::Justification::centred, false);

    // Header Row 2: Two clean telemetry pills
    auto statRow = inner.removeFromTop(16);
    g.setFont(makeChineseFont(10.0f, true));
    g.setColour(colours::neonCyan.withMultipliedAlpha(activeAlpha));
    const juce::String gapLabel = juce::String::fromUTF8("留白 ")
                                + juce::String(static_cast<int>(std::lround(preDelayMs))) + "ms";
    g.drawText(gapLabel, statRow.removeFromLeft(statRow.getWidth() / 2), juce::Justification::centredLeft, true);

    g.setColour((isNonlin ? colours::neonCyan : colours::cyberYellow).withMultipliedAlpha(activeAlpha));
    const juce::String lenLabel = isNonlin
        ? (juce::String::fromUTF8("切断 ") + juce::String(gateSec, 2) + juce::String::fromUTF8("秒"))
        : (juce::String::fromUTF8("尾音 ") + juce::String(decaySec, decaySec >= 10.0f ? 0 : 1) + juce::String::fromUTF8("秒"));
    g.drawText(lenLabel, statRow, juce::Justification::centredRight, true);

    inner.removeFromTop(4);
    auto legendRow = inner.removeFromBottom(15);
    inner.removeFromBottom(3);
    auto plot  = inner;
    auto plotF = plot.toFloat();

    // Recessed Holographic LED Matrix Cavity + CRT Scanlines
    g.setColour(colours::bgCavity);
    g.fillRect(plotF);
    drawCrtScanlines(g, plotF, 0.16f, 3);
    g.setColour(colours::borderBright.withAlpha(0.75f));
    g.drawRect(plotF, 1.0f);

    // 18 Vertical Segmented LED Columns x 14 Stacked Horizontal Micro-Blocks
    constexpr int kCols = kTailBarCount; // 18
    constexpr int kSegs = 14;
    const float padX     = 5.0f;
    const float padY     = 5.0f;
    const float usableW  = plotF.getWidth()  - padX * 2.0f;
    const float usableH  = plotF.getHeight() - padY * 2.0f;
    const float colPitch = usableW / static_cast<float>(kCols);
    const float barW     = juce::jmax(4.5f, colPitch - 2.8f);
    const float segPitch = usableH / static_cast<float>(kSegs);
    const float segH     = juce::jmax(3.0f, segPitch - 2.2f);

    auto colXOf = [&](int colIdx) noexcept -> float
    {
        return plotF.getX() + padX + static_cast<float>(colIdx) * colPitch + (colPitch - barW) * 0.5f;
    };
    auto segYOf = [&](int segIdx) noexcept -> float
    {
        return plotF.getBottom() - padY - static_cast<float>(segIdx + 1) * segPitch + (segPitch - segH) * 0.5f;
    };

    auto drawColumnLedBlocks = [&](int colIdx, int litSegs, juce::Colour baseCol, juce::Colour capCol,
                                   float pulseBoost, bool isCutoffWall)
    {
        const float bx = colXOf(colIdx);

        // Subtle glowing neon floor reflection beneath lit columns
        if (litSegs > 0)
        {
            const auto floorCol = isCutoffWall ? colours::cyberCrimson : baseCol;
            g.setColour(floorCol.withAlpha((0.28f + 0.30f * pulseBoost) * activeAlpha));
            g.fillRect(bx, plotF.getBottom() - 2.5f, barW, 1.8f);
        }

        for (int s = 0; s < kSegs; ++s)
        {
            const float by = segYOf(s);
            const auto segRect = juce::Rectangle<float>(bx, by, barW, segH);

            if (isCutoffWall)
            {
                const float alpha = (s < litSegs) ? ((0.88f + 0.12f * pulseBoost) * activeAlpha) : (0.14f * activeAlpha);
                g.setColour(colours::cyberCrimson.withAlpha(alpha));
                g.fillRoundedRectangle(segRect, 1.0f);
                if (s == litSegs - 1)
                {
                    g.setColour(colours::cyberCrimson.withAlpha(0.35f * activeAlpha));
                    g.fillRoundedRectangle(segRect.expanded(1.5f, 1.2f), 1.5f);
                }
                continue;
            }

            if (s < litSegs)
            {
                const float hFrac = static_cast<float>(s) / static_cast<float>(kSegs - 1);
                const bool isCap  = (s == litSegs - 1);
                juce::Colour segCol = isCap ? capCol : baseCol.interpolatedWith(capCol, hFrac * 0.45f);
                const float lum = juce::jlimit(0.48f, 1.0f, (0.60f + 0.30f * hFrac + pulseBoost * 0.32f)) * activeAlpha;
                g.setColour(segCol.withAlpha(lum));
                g.fillRoundedRectangle(segRect, 1.2f);

                if (isCap && pulseBoost > 0.22f)
                {
                    g.setColour(capCol.withAlpha(0.34f * pulseBoost * activeAlpha));
                    g.fillRoundedRectangle(segRect.expanded(1.4f, 1.1f), 1.6f);
                }
            }
            else
            {
                g.setColour(colours::gridLine.withAlpha(0.42f));
                g.fillRoundedRectangle(segRect, 1.0f);
            }
        }
    };

    if (isLiveScrolling)
    {
        // --- LIVE REAL-TIME SCROLLING LED BAR TRAIL WITH PEAK-HOLD CAPS ---
        for (int c = 0; c < kCols; ++c)
        {
            const float dryN  = dryBarHistory[static_cast<size_t>(c)];
            const float wetN  = wetBarHistory[static_cast<size_t>(c)];
            const float holdN = wetPeakHold[static_cast<size_t>(c)];
            const int drySegs  = static_cast<int>(std::lround(dryN  * static_cast<float>(kSegs)));
            const int wetSegs  = static_cast<int>(std::lround(wetN  * static_cast<float>(kSegs)));
            const int holdSeg  = static_cast<int>(std::lround(holdN * static_cast<float>(kSegs))) - 1;
            const float freshBoost = (c >= kCols - 2) ? 0.65f : 0.12f;

            const auto wetBase = isNonlin ? colours::neonCyan.darker(0.15f) : colours::cyberYellow;
            const auto wetCap  = isShimmer ? colours::neonCyan : (isNonlin ? colours::textPrimary : colours::cyberYellow.brighter(0.35f));

            drawColumnLedBlocks(c, wetSegs, wetBase, wetCap, freshBoost, false);

            // Floating Cyberpunk peak-hold LED cap above decaying wet bars
            if (holdSeg >= wetSegs && holdSeg >= 1 && holdSeg < kSegs)
            {
                const float bx = colXOf(c);
                const float by = segYOf(holdSeg);
                g.setColour(wetCap.withAlpha(0.82f));
                g.fillRoundedRectangle(bx, by + segH * 0.25f, barW, segH * 0.55f, 1.0f);
            }

            // Crisp bright Cyan Dry inner core blocks
            if (drySegs > 0)
            {
                const float bx = colXOf(c);
                const float innerW = juce::jmax(2.8f, barW * 0.48f);
                const float ix = bx + (barW - innerW) * 0.5f;
                for (int s = 0; s < drySegs; ++s)
                {
                    const float by = segYOf(s);
                    g.setColour(colours::neonCyan.withAlpha(s == drySegs - 1 ? 1.0f : 0.85f));
                    g.fillRoundedRectangle(ix, by, innerW, segH, 1.0f);
                }
            }
        }
    }
    else
    {
        // --- CALIBRATED ANIMATED LASER-SCAN LED BAR PREVIEW ---
        // Exact perceptible Pre-Delay gap buckets: <3ms->0, 3..22ms->1, 23..65ms->2, 66..150ms->3, >150ms->4
        int gapCols = 0;
        if      (preDelayMs > 150.0f) gapCols = 4;
        else if (preDelayMs > 65.0f)  gapCols = 3;
        else if (preDelayMs > 22.0f)  gapCols = 2;
        else if (preDelayMs >= 3.0f)  gapCols = 1;

        const int tailStartCol = 1 + gapCols;
        const int tailCols     = juce::jmax(1, kCols - tailStartCol);

        // Sweeping Cyberpunk laser scanbeam column position across [0..17]
        const float waveCol = previewPulsePhase * static_cast<float>(kCols + 2) - 1.0f;
        if (! bypassed && waveCol >= 0.0f && waveCol < static_cast<float>(kCols))
        {
            const float scanX = plotF.getX() + padX + (waveCol + 0.5f) * colPitch;
            const auto scanCol = isNonlin ? colours::neonCyan : colours::cyberYellow;
            g.setGradientFill(juce::ColourGradient(scanCol.withAlpha(0.0f),  scanX - colPitch * 1.6f, 0.0f,
                                                   scanCol.withAlpha(0.14f), scanX, 0.0f, false));
            g.fillRect(juce::Rectangle<float>(scanX - colPitch * 1.6f, plotF.getY() + 1.0f, colPitch * 1.6f, plotF.getHeight() - 2.0f).getIntersection(plotF));
        }

        auto pulseAt = [&](int col) noexcept -> float
        {
            const float d = std::abs(static_cast<float>(col) - waveCol);
            return juce::jlimit(0.0f, 1.0f, 1.0f - d * 0.36f);
        };

        // Top block color reflects Damping (bright icy-gold = airy, deep warm amber = dark damped)
        const auto tailWarmCap = colours::warmAmber.interpolatedWith(juce::Colour(0xFFFFFAAB), 1.0f - dampNorm);

        // Nonlin cutoff column index (scales cleanly with gateSec 0.10..1.20 s)
        const int nonlinSpan = juce::jlimit(2, juce::jmax(2, tailCols - 2),
                                            static_cast<int>(std::lround(static_cast<float>(tailCols - 1) * juce::jlimit(0.16f, 0.88f, gateSec / 1.15f))));
        const int nonlinCutCol = juce::jmin(kCols - 1, tailStartCol + nonlinSpan);

        for (int c = 0; c < kCols; ++c)
        {
            const float p = bypassed ? 0.0f : pulseAt(c);

            if (c == 0)
            {
                drawColumnLedBlocks(0, kSegs - 1, colours::neonCyan, colours::textPrimary, p, false);
            }
            else if (c < tailStartCol)
            {
                // Pre-Delay Gap columns: empty matrix cells + crisp glowing bottom cyan delay-ticks
                drawColumnLedBlocks(c, 0, colours::neonCyan, colours::neonCyan, 0.0f, false);
                const float bx = colXOf(c);
                const float by = segYOf(0);
                g.setColour(colours::neonCyan.withAlpha((0.30f + 0.42f * p) * activeAlpha));
                g.fillRoundedRectangle(bx, by + segH * 0.35f, barW, segH * 0.60f, 1.0f);
            }
            else if (isNonlin)
            {
                if (c < nonlinCutCol)
                {
                    drawColumnLedBlocks(c, kSegs - 3, colours::neonCyan, colours::textPrimary, p, false);
                }
                else if (c == nonlinCutCol)
                {
                    drawColumnLedBlocks(c, kSegs - 2, colours::cyberCrimson, colours::cyberCrimson, p, true);
                }
                else
                {
                    drawColumnLedBlocks(c, 0, colours::neonCyan, colours::neonCyan, 0.0f, false);
                }
            }
            else
            {
                // Distinct perceptual decay contrast across 0.2s .. 20s (0.5s short stairs vs 2.5s mid vs 7.5s+ lush!)
                const float u = static_cast<float>(c - tailStartCol) / static_cast<float>(juce::jmax(1, tailCols - 1));
                const float normDecay = std::log10(juce::jlimit(0.2f, 20.0f, decaySec) / 0.2f) / 2.0f; // 0..1
                const float decayRate = 5.4f - 4.45f * std::pow(normDecay, 0.78f);
                const float amp = std::exp(-decayRate * u);
                const int litSegs = juce::jlimit(0, kSegs - 2, static_cast<int>(std::lround(amp * static_cast<float>(kSegs - 2))));

                const auto capCol = isShimmer
                    ? colours::cyberYellow.interpolatedWith(colours::neonCyan, 0.45f + 0.55f * shimNorm)
                    : tailWarmCap;
                drawColumnLedBlocks(c, litSegs, colours::cyberYellow, capCol, p, false);

                if (isShimmer && shimNorm > 0.08f && litSegs >= 3 && ! bypassed)
                {
                    const int shimTop = juce::jmin(kSegs - 1, litSegs + (shimNorm > 0.45f ? 2 : 1));
                    const float bx = colXOf(c);
                    for (int s = litSegs; s < shimTop; ++s)
                    {
                        const float by = segYOf(s);
                        g.setColour(colours::neonCyan.withAlpha((0.72f + 0.28f * p) * activeAlpha));
                        g.fillRoundedRectangle(bx, by, barW, segH, 1.2f);
                    }
                }
            }
        }
    }

    // Minimalist Bottom Legend Row
    g.setFont(makeChineseFont(9.5f, false));
    auto lBox = legendRow;
    g.setColour(colours::neonCyan);
    g.drawText(juce::String::fromUTF8("■ 原声"), lBox.removeFromLeft(48), juce::Justification::centredLeft, false);

    if (isNonlin && ! isLiveScrolling)
    {
        g.setColour(colours::neonCyan.brighter(0.25f));
        g.drawText(juce::String::fromUTF8("■ 平推"), lBox.removeFromLeft(48), juce::Justification::centredLeft, false);
        g.setColour(colours::cyberCrimson);
        g.drawText(juce::String::fromUTF8("■ 切断"), lBox, juce::Justification::centredRight, false);
    }
    else if (isShimmer && ! isLiveScrolling)
    {
        g.setColour(colours::cyberYellow);
        g.drawText(juce::String::fromUTF8("■ 尾音"), lBox.removeFromLeft(48), juce::Justification::centredLeft, false);
        g.setColour(colours::neonCyan);
        g.drawText(juce::String::fromUTF8("■ 仙气泛音"), lBox, juce::Justification::centredRight, false);
    }
    else
    {
        g.setColour(colours::cyberYellow);
        g.drawText(juce::String::fromUTF8("■ 尾音"), lBox.removeFromLeft(50), juce::Justification::centredLeft, false);
        g.setColour(colours::textMuted);
        g.drawText(isLiveScrolling ? juce::String::fromUTF8("实时滚动") : juce::String::fromUTF8("左→右消散"),
                   lBox, juce::Justification::centredRight, false);
    }
}

//==============================================================================
// BOLD CYBERPUNK Segmented Vertical Telemetry Strip (过载 + 14-LED 闪避 + 16-LED 竖向相位)
//==============================================================================
void RedemptionVerbEditor::drawSlimMeterStrip(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    const bool bypassed = processorRef.isBypassed();
    const float activeAlpha = bypassed ? 0.45f : 1.0f;

    auto outerF = bounds.toFloat();
    drawCyberPanelFrame(g, outerF, colours::cyberCrimson, 6.0f);

    auto inner = bounds.reduced(7, 8);

    // 1. Clean Rounded Hardware Overload Alarm Lamp ("过载")
    auto clipBox  = inner.removeFromTop(20).toFloat();
    auto clipPath = makeCleanRoundedRect(clipBox, 4.0f);
    const bool clipping = clipHoldIntensity > 0.05f;
    g.setColour(clipping ? colours::cyberCrimson.withAlpha(0.28f + 0.60f * clipHoldIntensity) : colours::bgCavity);
    g.fillPath(clipPath);
    if (clipping)
        drawHazardStripesInPath(g, clipPath, clipBox, colours::cyberCrimson.withAlpha(0.32f), 6.0f, 1.3f);
    g.setColour(clipping ? colours::cyberCrimson : colours::borderSubtle.brighter(0.15f));
    g.strokePath(clipPath, juce::PathStrokeType(clipping ? 1.35f : 0.95f));
    g.setColour(clipping ? colours::textPrimary : colours::textMuted);
    g.setFont(makeChineseFont(10.0f, true));
    g.drawText(clipping ? juce::String::fromUTF8("过载!") : juce::String::fromUTF8("过载"),
               clipBox.toNearestInt(), juce::Justification::centred, false);

    inner.removeFromTop(6);

    const int leftW = (inner.getWidth() - 4) / 2;
    auto duckCol  = inner.removeFromLeft(leftW);
    inner.removeFromLeft(4);
    auto phaseCol = inner;

    // --- Left Column: 14-Segment Downward Crimson LED Ducking Meter ("闪避") ---
    {
        g.setColour(colours::cyberCrimson.withMultipliedAlpha(activeAlpha));
        g.setFont(makeChineseFont(10.5f, true));
        g.drawText(juce::String::fromUTF8("闪避"), duckCol.removeFromTop(15), juce::Justification::centred, false);

        auto readout = duckCol.removeFromBottom(17);
        duckCol.removeFromTop(3);
        duckCol.removeFromBottom(3);

        const float barW = 13.0f;
        auto track = juce::Rectangle<float>(static_cast<float>(duckCol.getCentreX()) - barW * 0.5f,
                                            static_cast<float>(duckCol.getY()),
                                            barW,
                                            static_cast<float>(duckCol.getHeight()));
        g.setColour(colours::bgCavity);
        g.fillRect(track);

        constexpr int kDuckSegs = 14;
        const float grNorm  = bypassed ? 0.0f : juce::jlimit(0.0f, 1.0f, displayDuckGrDb / 18.0f);
        const int   litSegs = static_cast<int>(std::lround(grNorm * static_cast<float>(kDuckSegs)));
        const float pitch   = (track.getHeight() - 4.0f) / static_cast<float>(kDuckSegs);
        const float sh      = juce::jmax(2.6f, pitch - 2.0f);

        for (int s = 0; s < kDuckSegs; ++s)
        {
            const float sy = track.getY() + 2.0f + static_cast<float>(s) * pitch + (pitch - sh) * 0.5f;
            const auto segR = juce::Rectangle<float>(track.getX() + 2.0f, sy, track.getWidth() - 4.0f, sh);
            if (s < litSegs)
            {
                const bool isTip = (s == litSegs - 1);
                g.setColour(isTip ? colours::cyberCrimson.brighter(0.25f) : colours::cyberCrimson.withAlpha(0.88f));
                g.fillRoundedRectangle(segR, 1.0f);
            }
            else
            {
                g.setColour(colours::gridLine.withAlpha(0.55f));
                g.fillRoundedRectangle(segR, 1.0f);
            }
        }

        g.setColour(colours::borderBright.withAlpha(0.80f));
        g.drawRect(track, 0.95f);

        g.setColour((! bypassed && displayDuckGrDb > 0.2f) ? colours::cyberCrimson : colours::textMuted);
        g.setFont(makeChineseFont(9.5f, ! bypassed && displayDuckGrDb > 0.2f));
        const juce::String grTxt = (! bypassed && displayDuckGrDb > 0.1f)
            ? ("-" + juce::String(displayDuckGrDb, displayDuckGrDb >= 10.0f ? 0 : 1) + "dB")
            : "0dB";
        g.drawText(grTxt, readout, juce::Justification::centred, false);
    }

    // --- Right Column: 16-Segment STRICTLY VERTICAL LED Phase Correlation Meter ("相位") ---
    {
        const float corr = bypassed ? 1.0f : juce::jlimit(-1.0f, 1.0f, displayCorrelation);
        const juce::Colour corrCol = (corr < 0.0f)
            ? colours::cyberCrimson
            : (corr >= 0.20f ? colours::signalGreen : colours::neonCyan);

        g.setColour(corrCol.withMultipliedAlpha(activeAlpha));
        g.setFont(makeChineseFont(10.5f, true));
        g.drawText(juce::String::fromUTF8("相位"), phaseCol.removeFromTop(15), juce::Justification::centred, false);

        auto statusRow = phaseCol.removeFromBottom(17);
        phaseCol.removeFromTop(3);
        phaseCol.removeFromBottom(3);

        const float barX = static_cast<float>(phaseCol.getX() + 1);
        const float barW = 12.0f;
        auto track = juce::Rectangle<float>(barX,
                                            static_cast<float>(phaseCol.getY()),
                                            barW,
                                            static_cast<float>(phaseCol.getHeight()));
        g.setColour(colours::bgCavity);
        g.fillRect(track);

        const float midY  = track.getCentreY();
        const float halfH = (track.getHeight() - 4.0f) * 0.5f;

        // 16 vertical LED segments: top 8 = [0..+1] safe/wide, bottom 8 = [-1..0] phase danger
        constexpr int kHalfSegs = 8;
        const float pitch = halfH / static_cast<float>(kHalfSegs);
        const float sh    = juce::jmax(2.4f, pitch - 1.8f);

        const int posLit = (! bypassed && corr > 0.0f) ? static_cast<int>(std::lround(corr * static_cast<float>(kHalfSegs))) : 0;
        const int negLit = (! bypassed && corr < 0.0f) ? static_cast<int>(std::lround((-corr) * static_cast<float>(kHalfSegs))) : 0;

        // Top 8 segments (rising UP from 0 -> +1)
        for (int s = 0; s < kHalfSegs; ++s)
        {
            const float sy = midY - static_cast<float>(s + 1) * pitch + (pitch - sh) * 0.5f;
            const auto segR = juce::Rectangle<float>(track.getX() + 2.0f, sy, track.getWidth() - 4.0f, sh);
            const auto zoneCol = (s < 2) ? colours::neonCyan : colours::signalGreen;
            if (s < posLit)
            {
                g.setColour(zoneCol.withAlpha(0.86f * activeAlpha));
                g.fillRoundedRectangle(segR, 1.0f);
            }
            else
            {
                g.setColour(zoneCol.withAlpha(0.11f * activeAlpha));
                g.fillRoundedRectangle(segR, 1.0f);
            }
        }
        // Bottom 8 segments (dropping DOWN from 0 -> -1)
        for (int s = 0; s < kHalfSegs; ++s)
        {
            const float sy = midY + static_cast<float>(s) * pitch + (pitch - sh) * 0.5f;
            const auto segR = juce::Rectangle<float>(track.getX() + 2.0f, sy, track.getWidth() - 4.0f, sh);
            if (s < negLit)
            {
                g.setColour(colours::cyberCrimson.withAlpha(0.92f * activeAlpha));
                g.fillRoundedRectangle(segR, 1.0f);
            }
            else
            {
                g.setColour(colours::cyberCrimson.withAlpha(0.12f * activeAlpha));
                g.fillRoundedRectangle(segR, 1.0f);
            }
        }

        // Crisp center 0 divider line
        g.setColour(colours::textSecondary.withAlpha(0.85f));
        g.drawHorizontalLine(static_cast<int>(std::lround(midY)), track.getX(), track.getRight());

        // Glowing Kiroshi laser reticle cursor at exact vertical correlation height
        if (! bypassed)
        {
            const float indicatorY = midY - corr * halfH;
            g.setColour(corrCol.withAlpha(0.42f));
            g.fillRect(track.getX() - 2.0f, indicatorY - 2.2f, track.getWidth() + 4.0f, 4.4f);
            g.setColour(colours::textPrimary);
            g.fillRect(track.getX() - 1.5f, indicatorY - 1.0f, track.getWidth() + 3.0f, 2.0f);
        }

        g.setColour(colours::borderBright.withAlpha(0.85f));
        g.drawRect(track, 0.95f);

        // Vertical scale ticks (+1 / 0 / -1)
        const int tickX = static_cast<int>(track.getRight()) + 2;
        const int tickW = juce::jmax(16, phaseCol.getRight() - tickX);
        g.setFont(makeChineseFont(8.5f, true));
        g.setColour(colours::signalGreen.withMultipliedAlpha(activeAlpha));
        g.drawText("+1", tickX, static_cast<int>(track.getY()) - 2, tickW, 12, juce::Justification::centredLeft, false);
        g.setColour(colours::textMuted);
        g.drawText("0",  tickX, static_cast<int>(midY) - 6, tickW, 12, juce::Justification::centredLeft, false);
        g.setColour(colours::cyberCrimson.withMultipliedAlpha(activeAlpha));
        g.drawText("-1", tickX, static_cast<int>(track.getBottom()) - 10, tickW, 12, juce::Justification::centredLeft, false);

        // Clean Rounded Cyberpunk Status Badge at bottom ("安全" / "宽广" / "反相!")
        const juce::String statusWord = bypassed
            ? juce::String::fromUTF8("旁通")
            : (corr < 0.0f ? juce::String::fromUTF8("反相!")
                           : (corr >= 0.20f ? juce::String::fromUTF8("安全") : juce::String::fromUTF8("宽广")));
        const auto stCol = bypassed ? colours::textMuted : corrCol;
        auto stBox  = statusRow.reduced(0, 1).toFloat();
        auto stPath = makeCleanRoundedRect(stBox, 3.5f);
        g.setColour(stCol.withAlpha(bypassed ? 0.08f : 0.16f));
        g.fillPath(stPath);
        g.setColour(stCol.withAlpha(bypassed ? 0.35f : 0.72f));
        g.strokePath(stPath, juce::PathStrokeType(0.85f));
        g.setColour(stCol);
        g.setFont(makeChineseFont(9.5f, true));
        g.drawText(statusWord, stBox.toNearestInt(), juce::Justification::centred, false);
    }
}

void RedemptionVerbEditor::drawControlDeckBackdrop(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    auto outerF = bounds.toFloat();
    drawCyberPanelFrame(g, outerF, colours::cyberYellow, 6.0f);

    // Machined Cyberpunk horizontal circuit trace separating Upper Row (6 core) and Lower Row (5 aux)
    const float x0 = outerF.getX() + 18.0f;
    const float x1 = outerF.getRight() - 18.0f;
    const float y  = static_cast<float>(deckDividerY);
    g.setColour(colours::borderBright.withAlpha(0.70f));
    g.drawLine(x0, y, x1, y, 1.0f);
    // Glowing neon trace endpoints
    g.setColour(colours::cyberYellow);
    g.fillRoundedRectangle(x0 - 4.0f, y - 1.5f, 18.0f, 3.0f, 1.0f);
    g.setColour(colours::neonCyan);
    g.fillRoundedRectangle(x1 - 14.0f, y - 1.5f, 18.0f, 3.0f, 1.0f);
}

void RedemptionVerbEditor::drawTooltipFooter(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    g.setColour(colours::bgHeader);
    g.fillRect(bounds);
    g.setColour(colours::borderBright.withAlpha(0.75f));
    g.drawHorizontalLine(bounds.getY(), 0.0f, static_cast<float>(bounds.getRight()));

    auto inner = bounds.reduced(14, 0);
    auto tagRect = inner.removeFromLeft(68).reduced(0, 5).toFloat();
    auto tagPath = makeCleanRoundedRect(tagRect, 4.0f);
    g.setColour(colours::cyberYellow);
    g.fillPath(tagPath);
    g.setColour(colours::textOnYellow);
    g.setFont(makeChineseFont(10.5f, true));
    g.drawText(juce::String::fromUTF8("使用提示"), tagRect.toNearestInt(), juce::Justification::centred, false);

    // Tiny Cyberpunk caution ticks next to badge
    drawHazardStripes(g, juce::Rectangle<float>(tagRect.getRight() + 4.0f, tagRect.getY() + 3.0f, 14.0f, tagRect.getHeight() - 6.0f),
                      colours::cyberYellow.withAlpha(0.45f), 5.0f, 1.3f);

    inner.removeFromLeft(22);

    const int inCh = processorRef.getLastInputChannelCount();
    const juce::String busStr = (inCh == 1)
        ? juce::String::fromUTF8("单转立体声")
        : juce::String::fromUTF8("立体声");
    const int srTenthKhz = static_cast<int>(std::lround(processorRef.getPreparedSampleRate() / 100.0));
    const int bpmInt = static_cast<int>(std::lround(processorRef.getHostBpm()));
    const juce::String rtInfo = busStr + juce::String::fromUTF8(" · ")
                              + juce::String(static_cast<double>(srTenthKhz) / 10.0, 1)
                              + juce::String::fromUTF8("kHz · ") + juce::String(bpmInt) + " BPM";
    auto rtPod = inner.removeFromRight(188).reduced(0, 4).toFloat();
    auto rtPath = makeCleanRoundedRect(rtPod, 4.0f);
    g.setColour(colours::bgCavity);
    g.fillPath(rtPath);
    g.setColour(colours::borderSubtle.brighter(0.20f));
    g.strokePath(rtPath, juce::PathStrokeType(0.9f));
    g.setColour(colours::neonCyan);
    g.setFont(makeChineseFont(10.0f, true));
    g.drawText(rtInfo, rtPod.toNearestInt(), juce::Justification::centred, false);

    inner.removeFromRight(8);

    const std::array<const char*, 8> modeIdleTips {{
        "板式 Plate：密实贴耳的经典金属板混响 · 双击旋钮复位，双击下方数值框可直接输入精确数值。",
        "房间 Room：自然紧凑的录音棚空间感 · 适合鼓组粘合与原声乐器 · 双击下方数值框可直接键盘输入。",
        "混响室 Chamber：温暖饱满的中频混响室 · 适合 R&B 人声与电钢 · 顶栏预设菜单内含 64 个实战预设。",
        "大厅 Hall：宽阔大气的音乐厅纵深 · 可调低频倍率与智能闪避 · 右侧竖向相位表实时监测单声道安全。",
        "教堂 Cathedral：宏大石质穹顶长残响 · 柔和石墙高频吸收，弦乐、钢琴与过门推浪首选。",
        "深空 Space：无墙面边界的梦幻声云扩散 · 适合 Dream-Pop、环境铺底与后摇音墙。",
        "仙气 Shimmer：尾音融入高八度/五度圣光泛音 · 点下方「低频」按钮可切换调节低频倍率。",
        "门限 Nonlin：80 年代经典平推截断混响 · 上排已切为「门限时效」，双击数值框可直接输入切断秒数。"
    }};
    const int activeM = juce::jlimit(0, 7, processorRef.getActiveResolvedModeIndex());
    const auto curIdentity = processorRef.getPresetIdentitySnapshot();
    const juce::String defaultDesc = curIdentity.description.isNotEmpty()
        ? (curIdentity.isModified
               ? (juce::String::fromUTF8("已微调 · ") + curIdentity.description)
               : curIdentity.description)
        : juce::String::fromUTF8(modeIdleTips[static_cast<size_t>(activeM)]);

    const juce::String textToShow = activeHoverHint.isNotEmpty() ? activeHoverHint : defaultDesc;

    g.setColour(activeHoverHint.isNotEmpty() ? colours::textPrimary : colours::textSecondary);
    g.setFont(makeChineseFont(11.5f, false));
    g.drawText(textToShow, inner, juce::Justification::centredLeft, true);
}
