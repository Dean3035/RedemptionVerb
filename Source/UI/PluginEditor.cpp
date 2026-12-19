#include "PluginEditor.h"

#include <cmath>

namespace
{
constexpr int kActiveTimerHz = 30;
constexpr int kHiddenPollHz  = 4;

struct SyncDivision
{
    const char* label;
    double beatsAtQuarter; // 0.0 means free ms
};

constexpr std::array<SyncDivision, 9> kSyncDivisions {{
    { "自由",   0.0     },
    { "1/64",   0.0625  },
    { "1/32",   0.125   },
    { "1/16",   0.25    },
    { "1/16D",  0.375   },
    { "1/8T",   0.33333 },
    { "1/8",    0.5     },
    { "1/8D",   0.75    },
    { "1/4",    1.0     }
}};

float freqToNormX(float freqHz) noexcept
{
    const float clamped = juce::jlimit(20.0f, 20000.0f, freqHz);
    return std::log10(clamped / 20.0f) / 3.0f; // log10(20000/20) = 3.0
}

float normXToFreq(float normX) noexcept
{
    return 20.0f * std::pow(10.0f, 3.0f * juce::jlimit(0.0f, 1.0f, normX));
}

// 12 dB/oct (2nd-order Butterworth) combined HPF + LPF magnitude in dB
float eqFilterResponseDb(float freqHz, float lowCutHz, float highCutHz) noexcept
{
    const float rHp = lowCutHz / juce::jmax(freqHz, 1.0f);
    const float rLp = freqHz / juce::jmax(highCutHz, 1.0f);
    const float hpMag2 = 1.0f / (1.0f + rHp * rHp * rHp * rHp);
    const float lpMag2 = 1.0f / (1.0f + rLp * rLp * rLp * rLp);
    return 10.0f * std::log10(juce::jmax(hpMag2 * lpMag2, 1.0e-7f));
}

juce::String formatHz(double hz)
{
    if (hz >= 1000.0)
        return juce::String(hz / 1000.0, hz >= 10000.0 ? 1 : 2) + " kHz";
    return juce::String(static_cast<int>(std::lround(hz))) + " Hz";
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

    syncEditorVisibility();
}

RedemptionVerbEditor::~RedemptionVerbEditor()
{
    stopTimer();
    processorRef.setEditorVisible(false);
    modeAttachment.reset();
    setLookAndFeel(nullptr);
}

void RedemptionVerbEditor::setupControls()
{
    using namespace redemption::ui;

    auto enterHint = [this](const juce::String& txt) { setHoverHint(txt); };
    auto exitHint  = [this]() { clearHoverHint(); };

    // --- Top HUD: Mode ComboBox bound directly to APVTS `mode` (8 fixed slots) ---
    const auto modeNames = redemption::presets::getModeSlotDisplayNames();
    for (int i = 0; i < modeNames.size(); ++i)
        modeCombo.addItem(modeNames[i], i + 1);
    modeCombo.setColour(juce::ComboBox::arrowColourId, colours::cyberYellow);
    modeCombo.setTooltip(juce::String::fromUTF8("切换混响空间核心（底层已固定 8 枚举槽位）"));
    contentCanvas.addAndMakeVisible(modeCombo);
    modeAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        processorRef.getAPVTS(), redemption::presets::kModeParamId, modeCombo);

    // --- Top HUD: 3-way Color Mode segmented pills ---
    const std::array<const char*, 3> colorLabels { "清澈", "温暖", "复古" };
    for (size_t i = 0; i < colorButtons.size(); ++i)
    {
        auto& btn = colorButtons[i];
        btn.setButtonText(juce::String::fromUTF8(colorLabels[i]));
        btn.setClickingTogglesState(true);
        btn.setRadioGroupId(1001);
        btn.setColour(juce::TextButton::buttonColourId, colours::bgControl);
        btn.setColour(juce::TextButton::buttonOnColourId, colours::cyberYellow);
        btn.setColour(juce::TextButton::textColourOffId, colours::textSecondary);
        btn.setToggleState(i == 1, juce::dontSendNotification); // default: 温暖
        btn.onClick = [this, i]()
        {
            const std::array<const char*, 3> tips {
                "质感染色 · 清澈现代：全通透明直出，高频通透干净（Phase 1 接入 DSP）。",
                "质感染色 · 温暖模拟：轻度偶次谐波软饱和 + 10 kHz 温和滚降（Phase 1 接入 DSP）。",
                "质感染色 · 复古颗粒：7.5 kHz 抗混叠 + 80s 时钟质感，绝无尾音沙砾（Phase 1 接入 DSP）。"
            };
            setHoverHint(juce::String::fromUTF8(tips[i]));
            contentCanvas.repaint();
        };
        contentCanvas.addAndMakeVisible(btn);
    }

    // --- Top HUD: A/B & Mix Lock pills ---
    auto styleTogglePill = [&](juce::TextButton& b, const char* text, juce::Colour onCol, int radioId)
    {
        b.setButtonText(juce::String::fromUTF8(text));
        b.setClickingTogglesState(true);
        if (radioId > 0)
            b.setRadioGroupId(radioId);
        b.setColour(juce::TextButton::buttonColourId, colours::bgControl);
        b.setColour(juce::TextButton::buttonOnColourId, onCol);
        b.setColour(juce::TextButton::textColourOffId, colours::textSecondary);
        contentCanvas.addAndMakeVisible(b);
    };

    styleTogglePill(slotAButton, "A", colours::neonCyan, 1002);
    styleTogglePill(slotBButton, "B", colours::neonCyan, 1002);
    slotAButton.setToggleState(true, juce::dontSendNotification);
    slotAButton.onClick = [this]() { setHoverHint(juce::String::fromUTF8("A/B 对比槽 A：一键盲听对比两套混响参数（Phase 1 接入状态快照）。")); };
    slotBButton.onClick = [this]() { setHoverHint(juce::String::fromUTF8("A/B 对比槽 B：切换 A/B 允许对比不同干湿比（Phase 1 接入状态快照）。")); };

    styleTogglePill(mixLockButton, "锁干湿", colours::cyberYellow, 0);
    mixLockButton.onClick = [this]()
    {
        setHoverHint(mixLockButton.getToggleState()
                         ? juce::String::fromUTF8("干湿比已锁定：切换预设时保持当前干湿比不变（发送轨设为 100% 必开）。")
                         : juce::String::fromUTF8("干湿比未锁定：切换预设时会随预设更新干湿比。"));
    };

    // --- Top HUD: Discrete Zoom Selector Button (85% .. 200%, persisted in ui_settings.json) ---
    zoomButton.setColour(juce::TextButton::buttonColourId, colours::bgControl);
    zoomButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    zoomButton.setColour(juce::TextButton::textColourOffId, colours::neonCyan);
    zoomButton.onClick = [this]() { openZoomMenu(); };
    contentCanvas.addAndMakeVisible(zoomButton);

    // --- Bottom Deck: Upper Row (6 Core Large Rotary Knobs) ---
    auto refreshViz = [this](double) { contentCanvas.repaint(); };

    decayKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("衰减时间"),
        juce::String::fromUTF8("衰减时间 (RT60)：混响尾音自然衰减时长；主唱人声常用 1.5 ~ 3.0 s，氛围铺底可用 5 s 以上。"),
        colours::cyberYellow, 0.20, 20.0, 2.20, 2.5,
        [](double v) { return juce::String(v, v >= 10.0 ? 1 : 2) + " s"; });
    decayKnob->setHoverCallbacks(enterHint, exitHint);
    decayKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*decayKnob);

    preDelayKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("预延迟"),
        juce::String::fromUTF8("预延迟：让干声先出来几十毫秒再出混响，人声咬字更贴耳不糊；点击下方按钮可同步宿主 BPM。"),
        colours::cyberYellow, 0.0, 250.0, 20.0, 60.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + " ms"; });
    preDelayKnob->setHoverCallbacks(enterHint, exitHint);
    preDelayKnob->setValueChangedCallback([this](double)
    {
        if (preDelaySyncIndex != 0)
        {
            preDelaySyncIndex = 0;
            updatePreDelayDisplay();
        }
        contentCanvas.repaint();
    });
    contentCanvas.addAndMakeVisible(*preDelayKnob);

    syncPillButton.setButtonText(juce::String::fromUTF8("同步: 自由 ▾"));
    syncPillButton.setColour(juce::TextButton::buttonColourId, colours::bgCavity);
    syncPillButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    syncPillButton.setColour(juce::TextButton::textColourOffId, colours::neonCyan);
    syncPillButton.onClick = [this]() { openSyncMenu(); };
    contentCanvas.addAndMakeVisible(syncPillButton);

    sizeKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("空间大小"),
        juce::String::fromUTF8("空间大小 (0.5x ~ 1.5x)：改变空间物理尺寸与反射密度，同时自动补偿反馈维持 RT60 标尺。"),
        colours::cyberYellow, 0.0, 100.0, 55.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    sizeKnob->setHoverCallbacks(enterHint, exitHint);
    sizeKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*sizeKnob);

    dampingKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("高频阻尼"),
        juce::String::fromUTF8("高频阻尼：吸收混响尾音高频能量，数值越高尾音越暗暖不刺耳。"),
        colours::cyberYellow, 0.0, 100.0, 45.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    dampingKnob->setHoverCallbacks(enterHint, exitHint);
    dampingKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*dampingKnob);

    duckingKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("智能闪避"),
        juce::String::fromUTF8("智能闪避 (最高 -18 dB)：人声发声时自动压低混响，唱完停顿瞬间丝滑浮出；对应右侧猩红 GR 条。"),
        colours::cyberCrimson, 0.0, 100.0, 0.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    duckingKnob->setHoverCallbacks(enterHint, exitHint);
    duckingKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*duckingKnob);

    mixKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("干湿比"),
        juce::String::fromUTF8("干湿比 (Mix)：直插人声轨道常用 15% ~ 30%，挂载在 Ableton Return 发送轨请设为 100%。"),
        colours::cyberYellow, 0.0, 100.0, 25.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    mixKnob->setHoverCallbacks(enterHint, exitHint);
    mixKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*mixKnob);

    // --- Bottom Deck: Lower Row (5 Aux/EQ Knobs + Right Independent Freeze Button) ---
    lowCutKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("低切"),
        juce::String::fromUTF8("输入低切 (12 dB/oct)：切掉混响低频轰隆声，保持主唱和鼓组低频干净（联动上方 EQ 曲线）。"),
        colours::neonCyan, 20.0, 1000.0, 140.0, 180.0,
        [](double v) { return formatHz(v); });
    lowCutKnob->setHoverCallbacks(enterHint, exitHint);
    lowCutKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*lowCutKnob);

    highCutKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("高切"),
        juce::String::fromUTF8("输入高切 (12 dB/oct)：削弱混响齿音与高频毛刺（联动上方 EQ 曲线）。"),
        colours::neonCyan, 1500.0, 20000.0, 9500.0, 6000.0,
        [](double v) { return formatHz(v); });
    highCutKnob->setHoverCallbacks(enterHint, exitHint);
    highCutKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*highCutKnob);

    modDepthKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("调制深度"),
        juce::String::fromUTF8("调制深度：轻微晃动内部延迟线消除金属共振声，拉高可获得复古合唱氛围。"),
        colours::neonCyan, 0.0, 100.0, 30.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    modDepthKnob->setHoverCallbacks(enterHint, exitHint);
    modDepthKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*modDepthKnob);

    widthKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("立体声宽度"),
        juce::String::fromUTF8("立体声宽度 (v0.2 上线)：0% 严格单声道，100% 自然声场，150% 宽广立体声展开。"),
        colours::neonCyan, 0.0, 150.0, 100.0, 75.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; },
        "v0.2");
    widthKnob->setHoverCallbacks(enterHint, exitHint);
    widthKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*widthKnob);

    bassMultKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("低频倍率"),
        juce::String::fromUTF8("低频倍率 / 上下文扩展槽 (v0.3 上线)：独立调节低频尾音衰减倍数；Shimmer 模式切换为仙气控制。"),
        colours::neonCyan, 0.25, 2.00, 1.00, 1.00,
        [](double v) { return juce::String(v, 2) + "x"; },
        "v0.3");
    bassMultKnob->setHoverCallbacks(enterHint, exitHint);
    bassMultKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*bassMultKnob);

    freezeButton.setButtonText(juce::String::fromUTF8("一键冻结\nFREEZE"));
    freezeButton.setClickingTogglesState(true);
    freezeButton.setColour(juce::TextButton::buttonColourId, colours::bgControl);
    freezeButton.setColour(juce::TextButton::buttonOnColourId, colours::cyberCrimson);
    freezeButton.setColour(juce::TextButton::textColourOffId, colours::cyberYellow);
    freezeButton.onClick = [this]()
    {
        freezeButton.setButtonText(freezeButton.getToggleState()
                                       ? juce::String::fromUTF8("冻结锁定\nFREEZE ON")
                                       : juce::String::fromUTF8("一键冻结\nFREEZE"));
        setHoverHint(freezeButton.getToggleState()
                         ? juce::String::fromUTF8("一键冻结已激活：将当前混响尾音无限定格成氛围 Pad（Phase 1 接入无漂移引擎冻结）。")
                         : juce::String::fromUTF8("一键冻结已关闭：恢复正常衰减包络。"));
        contentCanvas.repaint();
    };
    contentCanvas.addAndMakeVisible(freezeButton);

    updatePreDelayDisplay();
}

void RedemptionVerbEditor::openZoomMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(&cyberLnf);

    for (size_t i = 0; i < redemption::ui::kSupportedUiScales.size(); ++i)
    {
        const float s = redemption::ui::kSupportedUiScales[i];
        const int pct = static_cast<int>(std::lround(s * 100.0f));
        const int w   = static_cast<int>(std::lround(redemption::ui::kBaseWidth * s));
        const int h   = static_cast<int>(std::lround(redemption::ui::kBaseHeight * s));
        const bool isCurrent = std::abs(s - currentUiScale) < 0.01f;

        menu.addItem(static_cast<int>(i + 1),
                     juce::String(pct) + "%   (" + juce::String(w) + " x " + juce::String(h) + ")",
                     true,
                     isCurrent);
    }

    auto options = juce::PopupMenu::Options().withTargetComponent(&zoomButton);
    menu.showMenuAsync(options, [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this)](int choice)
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

    for (size_t i = 0; i < kSyncDivisions.size(); ++i)
    {
        const bool isCurrent = (static_cast<int>(i) == preDelaySyncIndex);
        juce::String label = juce::String::fromUTF8(kSyncDivisions[i].label);
        if (kSyncDivisions[i].beatsAtQuarter > 0.0)
        {
            const int ms120 = static_cast<int>(std::lround(kSyncDivisions[i].beatsAtQuarter * 500.0));
            label += "   (" + juce::String(ms120) + " ms @ 120 BPM)";
        }
        menu.addItem(static_cast<int>(i + 1), label, true, isCurrent);
    }

    auto options = juce::PopupMenu::Options().withTargetComponent(&syncPillButton);
    menu.showMenuAsync(options, [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this)](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;
        const int idx = choice - 1;
        if (idx >= 0 && idx < static_cast<int>(kSyncDivisions.size()))
        {
            safeThis->preDelaySyncIndex = idx;
            safeThis->updatePreDelayDisplay();
            safeThis->contentCanvas.repaint();
        }
    });
}

void RedemptionVerbEditor::updatePreDelayDisplay()
{
    const auto& div = kSyncDivisions[static_cast<size_t>(juce::jlimit(0, static_cast<int>(kSyncDivisions.size()) - 1, preDelaySyncIndex))];
    syncPillButton.setButtonText(juce::String::fromUTF8("同步: ") + juce::String::fromUTF8(div.label) + juce::String::fromUTF8(" ▾"));
    syncPillButton.setToggleState(preDelaySyncIndex != 0, juce::dontSendNotification);

    if (preDelayKnob != nullptr)
    {
        if (preDelaySyncIndex == 0)
        {
            preDelayKnob->setCustomValueOverride({});
        }
        else
        {
            const int ms120 = static_cast<int>(std::lround(div.beatsAtQuarter * 500.0));
            preDelayKnob->setCustomValueOverride(juce::String::fromUTF8(div.label) + " (" + juce::String(ms120) + "ms)");
        }
    }
}

void RedemptionVerbEditor::applyUiScale(float newScale, bool persistToDisk)
{
    currentUiScale = redemption::ui::UiSettings::snapToSupportedScale(newScale);
    cyberLnf.setUiScaleForMenus(currentUiScale);

    const int pct = static_cast<int>(std::lround(currentUiScale * 100.0f));
    zoomButton.setButtonText(juce::String::fromUTF8("缩放 ") + juce::String(pct) + juce::String::fromUTF8("% ▾"));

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
        return; // Zero FFT / zero repaint overhead when hidden
    }

    if (! lastVisibleState)
    {
        lastVisibleState = true;
        startTimerHz(kActiveTimerHz);
    }

    const float inPeak  = juce::jmax(processorRef.getInputPeakL(),  processorRef.getInputPeakR());
    const float outPeak = juce::jmax(processorRef.getOutputPeakL(), processorRef.getOutputPeakR());

    constexpr float decay = 0.84f;
    displayDryPeak = juce::jmax(inPeak,  displayDryPeak * decay);
    displayOutPeak = juce::jmax(outPeak, displayOutPeak * decay);

    if (outPeak > 1.0f)
        clipHoldIntensity = 1.0f;
    else
        clipHoldIntensity = juce::jmax(0.0f, clipHoldIntensity - 0.05f);

    // Phase 0 visual preview of SmartDucker GR meter driven by live dry input & ducking knob
    const float duckAmt = duckingKnob != nullptr ? static_cast<float>(duckingKnob->getValue() / 100.0) : 0.0f;
    const float dryDb   = 20.0f * std::log10(juce::jmax(displayDryPeak, 1.0e-5f));
    const float normDry = juce::jlimit(0.0f, 1.0f, (dryDb - (-36.0f)) / 24.0f);
    const float targetGr = normDry * duckAmt * 18.0f;
    displayDuckGrDb = displayDuckGrDb * 0.72f + targetGr * 0.28f;

    animPhase += 0.08f;
    if (animPhase > juce::MathConstants<float>::twoPi)
        animPhase -= juce::MathConstants<float>::twoPi;

    contentCanvas.repaint();
}

void RedemptionVerbEditor::resized()
{
    if (getWidth() <= 0 || getHeight() <= 0)
        return;

    // Scale child ContentCanvas purely via AffineTransform while keeping logical 960 x 560 coordinates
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

    // Central visualizer stage: 72% EQ Frequency Canvas | 20% Time Envelope | 8% Slim Reverb Strip
    auto vizRow = body.removeFromTop(218);
    const int gap = 8;
    const int availW = vizRow.getWidth() - gap * 2;
    const int wEq   = static_cast<int>(std::lround(availW * 0.72));
    const int wTime = static_cast<int>(std::lround(availW * 0.20));

    eqZoneBounds = vizRow.removeFromLeft(wEq);
    vizRow.removeFromLeft(gap);
    timeZoneBounds = vizRow.removeFromLeft(wTime);
    vizRow.removeFromLeft(gap);
    meterZoneBounds = vizRow;

    body.removeFromTop(10);
    deckBounds = body;

    // --- Top HUD Control Placement ---
    modeCombo.setBounds(218, 13, 138, 28);

    int cx = 368;
    for (auto& btn : colorButtons)
    {
        btn.setBounds(cx, 13, 52, 28);
        cx += 55;
    }

    slotAButton.setBounds(546, 13, 30, 28);
    slotBButton.setBounds(579, 13, 30, 28);
    mixLockButton.setBounds(617, 13, 68, 28);

    zoomButton.setBounds(842, 13, 104, 28);

    // --- Bottom 2-Row Real Interactive Control Deck ---
    auto deckInner = deckBounds.reduced(12, 6);
    auto topRow = deckInner.removeFromTop(100);
    auto syncStrip = deckInner.removeFromTop(20);
    deckInner.removeFromTop(4);
    auto botRow = deckInner;

    // Upper Row: 6 Core Large Knobs (uniform dial diameters & aligned centers)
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

        if (i == 1) // Sync pill neatly seated in dedicated strip directly below Pre-Delay
            syncPillButton.setBounds(cell.getCentreX() - 48, syncStrip.getY() + 1, 96, 18);
    }

    // Lower Row: 5 Aux/EQ Knobs + Right Independent Freeze Button
    std::array<redemption::ui::CyberKnobTile*, 5> botKnobs {
        lowCutKnob.get(), highCutKnob.get(), modDepthKnob.get(),
        widthKnob.get(), bassMultKnob.get()
    };
    const int freezeW = 162;
    auto freezeArea = botRow.removeFromRight(freezeW).reduced(8, 10);
    freezeButton.setBounds(freezeArea);

    const int botColW = botRow.getWidth() / 5;
    for (int i = 0; i < 5; ++i)
    {
        auto cell = botRow.removeFromLeft(i == 4 ? botRow.getWidth() : botColW);
        if (botKnobs[static_cast<size_t>(i)] != nullptr)
            botKnobs[static_cast<size_t>(i)]->setBounds(cell.reduced(8, 0));
    }
}

void RedemptionVerbEditor::paint(juce::Graphics& g)
{
    g.fillAll(redemption::ui::colours::bgChassis);
}

void RedemptionVerbEditor::paintCanvas(juce::Graphics& g) const
{
    using namespace redemption::ui;

    g.fillAll(colours::bgChassis);

    // Subtle cyberpunk scan/dot grid in chassis background
    g.setColour(colours::gridLine.withAlpha(0.28f));
    for (int y = 60; y < kBaseHeight - 30; y += 24)
        g.drawHorizontalLine(y, 0.0f, static_cast<float>(kBaseWidth));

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

    g.setColour(colours::bgHeader);
    g.fillRect(bounds);

    // Iconic CP2077 top cyber-yellow accent stripe + crimson micro accent
    g.setColour(colours::cyberYellow);
    g.fillRect(0, 0, 212, 2);
    g.setColour(colours::cyberCrimson);
    g.fillRect(212, 0, 42, 2);
    g.setColour(colours::neonCyan.withAlpha(0.55f));
    g.fillRect(254, 0, bounds.getWidth() - 254, 1);

    g.setColour(colours::borderSubtle);
    g.drawHorizontalLine(bounds.getBottom() - 1, 0.0f, static_cast<float>(bounds.getRight()));

    // Iconic Cyberpunk 2077 Yellow Brand Tag Block
    auto brandTag = juce::Rectangle<float>(14.0f, 10.0f, 102.0f, 34.0f);
    auto tagPath = makeChamferedRect(brandTag, 8.0f, 8.0f);
    g.setColour(colours::cyberYellow);
    g.fillPath(tagPath);

    // Crimson left micro-notch on yellow tag
    g.setColour(colours::cyberCrimson);
    g.fillRect(14.0f, 10.0f, 4.0f, 18.0f);

    g.setColour(colours::textOnYellow);
    g.setFont(makeChineseFont(19.0f, true));
    g.drawText(juce::String::fromUTF8("救赎混响"), brandTag.toNearestInt().withTrimmedLeft(5), juce::Justification::centred, false);

    // Subtitle next to brand tag
    g.setColour(colours::textPrimary);
    g.setFont(makeChineseFont(10.5f, true));
    g.drawText("REDEMPTION", 122, 12, 88, 15, juce::Justification::centredLeft, false);
    g.setColour(colours::neonCyan);
    g.setFont(makeChineseFont(10.0f, false));
    g.drawText(juce::String("VERB // v") + REDEMPTION_VERB_VERSION_STRING, 122, 27, 88, 15, juce::Justification::centredLeft, false);

    // Status pill between Mix Lock and Zoom button
    const int reqIdx = processorRef.getRequestedModeIndex();
    const int actIdx = processorRef.getActiveResolvedModeIndex();
    const bool fellBack = (reqIdx != actIdx);

    auto statusRect = juce::Rectangle<float>(696.0f, 13.0f, 136.0f, 28.0f);
    auto stPath = makeChamferedRect(statusRect, 6.0f, 6.0f);
    g.setColour(fellBack ? colours::cyberCrimsonLo : colours::bgCavity);
    g.fillPath(stPath);
    g.setColour(fellBack ? colours::cyberCrimson : colours::borderSubtle);
    g.strokePath(stPath, juce::PathStrokeType(1.0f));

    g.setColour(fellBack ? colours::cyberCrimson : colours::textSecondary);
    g.setFont(makeChineseFont(10.5f, true));
    g.drawText(fellBack ? juce::String::fromUTF8("槽位安全回落: 板式")
                        : juce::String::fromUTF8("PHASE 0 · 透明直通"),
               statusRect.toNearestInt(), juce::Justification::centred, true);
}

void RedemptionVerbEditor::drawEqSpectrumZone(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    auto outerF = bounds.toFloat();
    auto panelPath = makeChamferedRect(outerF, 12.0f, 10.0f);
    g.setColour(colours::bgPanel);
    g.fillPath(panelPath);
    g.setColour(colours::borderBright);
    g.strokePath(panelPath, juce::PathStrokeType(1.0f));
    drawHudCornerBrackets(g, outerF.reduced(1.0f), colours::neonCyan.withAlpha(0.7f), 8.0f, 1.5f);

    auto inner = bounds.reduced(10, 8);
    auto topBar = inner.removeFromTop(20);

    // Section Title + Legend
    g.setColour(colours::cyberYellow);
    g.setFont(makeChineseFont(12.0f, true));
    g.drawText(juce::String::fromUTF8("频域主视窗 // EQ 滤波与干湿频谱"), topBar.removeFromLeft(230), juce::Justification::centredLeft, false);

    g.setFont(makeChineseFont(10.5f, false));
    g.setColour(colours::neonCyan);
    g.drawText(juce::String::fromUTF8("■ 干声 DRY"), topBar.removeFromLeft(74), juce::Justification::centredLeft, false);
    g.setColour(colours::cyberYellow);
    g.drawText(juce::String::fromUTF8("■ 湿声 WET"), topBar.removeFromLeft(76), juce::Justification::centredLeft, false);
    g.setColour(colours::textPrimary);
    g.drawText(juce::String::fromUTF8("— 12dB/oct 高低切"), topBar.removeFromLeft(108), juce::Justification::centredLeft, false);
    g.setColour(colours::textMuted);
    g.drawText(juce::String::fromUTF8("实时 FFT 于 Phase 1 接入"), topBar, juce::Justification::centredRight, true);

    inner.removeFromTop(4);
    auto plot = inner.withTrimmedLeft(28).withTrimmedBottom(18).withTrimmedRight(6);
    auto plotF = plot.toFloat();

    // Recessed EQ display cavity
    g.setColour(colours::bgCavity);
    g.fillRect(plotF);
    g.setColour(colours::borderSubtle);
    g.drawRect(plotF, 1.0f);

    // Horizontal dB Grid (-48 .. +6 dB range, 0 dB line clearly marked)
    constexpr float dbTop = 6.0f;
    constexpr float dbBot = -54.0f;
    auto dbToY = [&](float db) -> float
    {
        const float norm = (db - dbBot) / (dbTop - dbBot);
        return plotF.getBottom() - juce::jlimit(0.0f, 1.0f, norm) * plotF.getHeight();
    };

    const std::array<int, 5> dbMarks { 0, -12, -24, -36, -48 };
    g.setFont(makeChineseFont(9.5f, false));
    for (int db : dbMarks)
    {
        const float y = dbToY(static_cast<float>(db));
        g.setColour(db == 0 ? colours::borderBright : colours::gridLine);
        g.drawHorizontalLine(static_cast<int>(std::lround(y)), plotF.getX(), plotF.getRight());
        g.setColour(colours::textMuted);
        g.drawText(juce::String(db), inner.getX(), static_cast<int>(y) - 6, 24, 12, juce::Justification::centredRight, false);
    }

    // Logarithmic Hz Grid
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

    // Current interactive knob values driving live EQ & spectrum visualization
    const float lowCutHz  = lowCutKnob  != nullptr ? static_cast<float>(lowCutKnob->getValue())  : 140.0f;
    const float highCutHz = highCutKnob != nullptr ? static_cast<float>(highCutKnob->getValue()) : 9500.0f;
    const float dampNorm  = dampingKnob != nullptr ? static_cast<float>(dampingKnob->getValue() / 100.0) : 0.45f;
    const float mixNorm   = mixKnob     != nullptr ? static_cast<float>(mixKnob->getValue() / 100.0) : 0.25f;

    // Live-reactive schematic Dry/Wet spectrum preview (scales cleanly with incoming audio level!)
    const float liveBoostDb = (displayDryPeak > 1.0e-4f)
        ? juce::jlimit(-22.0f, 4.0f, 20.0f * std::log10(displayDryPeak) + 6.0f)
        : -22.0f;

    juce::Graphics::ScopedSaveState clipState(g);
    g.reduceClipRegion(plot);

    juce::Path drySpecPath, wetSpecPath, eqCurvePath, eqShadePath;
    constexpr int kSteps = 160;
    const float y0Db = dbToY(0.0f);

    for (int i = 0; i <= kSteps; ++i)
    {
        const float normX = static_cast<float>(i) / static_cast<float>(kSteps);
        const float px    = plotF.getX() + normX * plotF.getWidth();
        const float freq  = normXToFreq(normX);

        // Smooth pink-like vocal energy profile reacting to live incoming signal
        const float pinkTilt = -4.2f * std::log2(juce::jmax(freq, 20.0f) / 100.0f);
        const float ripple = 2.2f * std::sin(normX * 14.0f + animPhase * 0.8f)
                           + 1.4f * std::cos(normX * 29.0f - animPhase * 1.1f);
        const float dryDb = juce::jlimit(dbBot, -4.0f, liveBoostDb - 10.0f + pinkTilt + ripple);

        const float eqDb = eqFilterResponseDb(freq, lowCutHz, highCutHz);
        const float dampRoll = (freq > 1200.0f) ? (-dampNorm * 10.0f * std::log2(freq / 1200.0f)) : 0.0f;
        const float wetDb = juce::jlimit(dbBot, -4.0f, dryDb + eqDb + dampRoll - (1.0f - mixNorm) * 8.0f);

        const float pyDry = dbToY(dryDb);
        const float pyWet = dbToY(wetDb);
        const float pyEq  = dbToY(eqDb);

        if (i == 0)
        {
            drySpecPath.startNewSubPath(px, plotF.getBottom());
            drySpecPath.lineTo(px, pyDry);
            wetSpecPath.startNewSubPath(px, plotF.getBottom());
            wetSpecPath.lineTo(px, pyWet);
            eqCurvePath.startNewSubPath(px, pyEq);
            eqShadePath.startNewSubPath(px, y0Db);
            eqShadePath.lineTo(px, pyEq);
        }
        else
        {
            drySpecPath.lineTo(px, pyDry);
            wetSpecPath.lineTo(px, pyWet);
            eqCurvePath.lineTo(px, pyEq);
            eqShadePath.lineTo(px, pyEq);
        }
    }

    drySpecPath.lineTo(plotF.getRight(), plotF.getBottom());
    drySpecPath.closeSubPath();
    wetSpecPath.lineTo(plotF.getRight(), plotF.getBottom());
    wetSpecPath.closeSubPath();
    eqShadePath.lineTo(plotF.getRight(), y0Db);
    eqShadePath.closeSubPath();

    // 1. Dry Spectrum Fill (Neon Cyan)
    g.setGradientFill(juce::ColourGradient(colours::neonCyan.withAlpha(0.24f), 0.0f, plotF.getY(),
                                           colours::neonCyan.withAlpha(0.02f), 0.0f, plotF.getBottom(), false));
    g.fillPath(drySpecPath);
    g.setColour(colours::neonCyan.withAlpha(0.75f));
    g.strokePath(drySpecPath, juce::PathStrokeType(1.3f));

    // 2. Wet Spectrum Fill (Cyber Yellow)
    g.setGradientFill(juce::ColourGradient(colours::cyberYellow.withAlpha(0.26f), 0.0f, plotF.getY(),
                                           colours::cyberYellow.withAlpha(0.02f), 0.0f, plotF.getBottom(), false));
    g.fillPath(wetSpecPath);
    g.setColour(colours::cyberYellow.withAlpha(0.85f));
    g.strokePath(wetSpecPath, juce::PathStrokeType(1.5f));

    // 3. EQ Cut Shading + Composite 12 dB/oct Curve (FabFilter Pro-Q style!)
    g.setColour(colours::cyberCrimson.withAlpha(0.11f));
    g.fillPath(eqShadePath);
    g.setColour(colours::textPrimary.withAlpha(0.95f));
    g.strokePath(eqCurvePath, juce::PathStrokeType(2.0f));

    // 4. Glowing Low-Cut & High-Cut EQ Filter Nodes
    auto drawEqNode = [&](float hz, juce::Colour nodeCol, const juce::String& tag)
    {
        const float nx = plotF.getX() + freqToNormX(hz) * plotF.getWidth();
        const float ny = dbToY(eqFilterResponseDb(hz, lowCutHz, highCutHz));

        g.setColour(nodeCol.withAlpha(0.22f));
        g.drawVerticalLine(static_cast<int>(std::lround(nx)), plotF.getY(), plotF.getBottom());

        g.setColour(nodeCol.withAlpha(0.32f));
        g.fillEllipse(nx - 9.0f, ny - 9.0f, 18.0f, 18.0f);
        g.setColour(colours::bgChassis);
        g.fillEllipse(nx - 5.0f, ny - 5.0f, 10.0f, 10.0f);
        g.setColour(nodeCol);
        g.drawEllipse(nx - 5.0f, ny - 5.0f, 10.0f, 10.0f, 2.0f);

        const float labelX = juce::jlimit(plotF.getX() + 4.0f, plotF.getRight() - 62.0f, nx - 28.0f);
        auto pill = juce::Rectangle<float>(labelX, plotF.getY() + 4.0f, 58.0f, 16.0f);
        g.setColour(colours::bgChassis.withAlpha(0.85f));
        g.fillRect(pill);
        g.setColour(nodeCol);
        g.drawRect(pill, 0.9f);
        g.setFont(makeChineseFont(9.5f, true));
        g.drawText(tag, pill.toNearestInt(), juce::Justification::centred, false);
    };

    drawEqNode(lowCutHz,  colours::neonCyan,    formatHz(lowCutHz));
    drawEqNode(highCutHz, colours::cyberYellow, formatHz(highCutHz));
}

void RedemptionVerbEditor::drawTimeEnvelopeZone(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    auto outerF = bounds.toFloat();
    auto panelPath = makeChamferedRect(outerF, 10.0f, 10.0f);
    g.setColour(colours::bgPanel);
    g.fillPath(panelPath);
    g.setColour(colours::borderBright);
    g.strokePath(panelPath, juce::PathStrokeType(1.0f));

    auto inner = bounds.reduced(10, 8);
    g.setColour(colours::cyberYellow);
    g.setFont(makeChineseFont(11.5f, true));
    g.drawText(juce::String::fromUTF8("时域包络 // 秒"), inner.removeFromTop(18), juce::Justification::centredLeft, true);

    const bool frozen = freezeButton.getToggleState();
    const float decaySec = decayKnob != nullptr ? static_cast<float>(decayKnob->getValue()) : 2.2f;
    const float dampNorm = dampingKnob != nullptr ? static_cast<float>(dampingKnob->getValue() / 100.0) : 0.45f;
    const float preDelayMs = (preDelaySyncIndex > 0)
        ? static_cast<float>(kSyncDivisions[static_cast<size_t>(preDelaySyncIndex)].beatsAtQuarter * 500.0)
        : (preDelayKnob != nullptr ? static_cast<float>(preDelayKnob->getValue()) : 20.0f);

    g.setColour(frozen ? colours::cyberCrimson : colours::textSecondary);
    g.setFont(makeChineseFont(10.0f, frozen));
    g.drawText(frozen ? juce::String::fromUTF8("FREEZE 无限稳态锁定")
                      : (juce::String::fromUTF8("预延迟 ") + juce::String(static_cast<int>(std::lround(preDelayMs)))
                         + "ms · RT60 " + juce::String(decaySec, 1) + "s"),
               inner.removeFromTop(16), juce::Justification::centredLeft, true);

    inner.removeFromTop(4);
    auto plot = inner.withTrimmedBottom(16);
    auto plotF = plot.toFloat();

    g.setColour(colours::bgCavity);
    g.fillRect(plotF);
    g.setColour(colours::borderSubtle);
    g.drawRect(plotF, 1.0f);

    const float maxT = juce::jmax(2.5f, decaySec * 1.15f);
    const float preSec = preDelayMs / 1000.0f;

    // Subtle time grid
    for (int k = 1; k <= 3; ++k)
    {
        const float gx = plotF.getX() + (static_cast<float>(k) / 4.0f) * plotF.getWidth();
        g.setColour(colours::gridLine);
        g.drawVerticalLine(static_cast<int>(std::lround(gx)), plotF.getY(), plotF.getBottom());
    }

    // Pre-delay gap highlight
    const float preFrac = juce::jlimit(0.0f, 0.35f, preSec / maxT);
    const float xStart = plotF.getX() + 6.0f + preFrac * (plotF.getWidth() - 12.0f);
    if (preFrac > 0.005f)
    {
        g.setColour(colours::neonCyan.withAlpha(0.16f));
        g.fillRect(plotF.getX() + 6.0f, plotF.getY() + 2.0f, xStart - (plotF.getX() + 6.0f), plotF.getHeight() - 4.0f);
    }

    // Dry impulse tick at t = 0
    g.setColour(colours::neonCyan);
    g.drawLine(plotF.getX() + 6.0f, plotF.getBottom() - 4.0f, plotF.getX() + 6.0f, plotF.getY() + 10.0f, 2.0f);

    // Main Decay Envelope + Damped High-Frequency Tail
    juce::Path envFill, envLine, hfLine;
    constexpr int kPts = 80;
    const float yTop  = plotF.getY() + 16.0f;
    const float yBase = plotF.getBottom() - 4.0f;
    const float spanX = plotF.getRight() - 6.0f - xStart;

    for (int i = 0; i <= kPts; ++i)
    {
        const float u = static_cast<float>(i) / static_cast<float>(kPts);
        const float px = xStart + u * spanX;
        const float t  = u * (maxT - preSec);

        const float amp = frozen ? (0.82f + 0.03f * std::sin(u * 12.0f + animPhase))
                                 : std::exp(-3.6f * t / juce::jmax(decaySec, 0.1f));
        const float hfAmp = frozen ? amp * 0.90f
                                   : std::exp(-(3.6f + 4.5f * dampNorm) * t / juce::jmax(decaySec, 0.1f));

        const float py   = yBase - amp * (yBase - yTop);
        const float pyHf = yBase - hfAmp * (yBase - yTop);

        if (i == 0)
        {
            envFill.startNewSubPath(xStart, yBase);
            envFill.lineTo(px, py);
            envLine.startNewSubPath(px, py);
            hfLine.startNewSubPath(px, pyHf);
        }
        else
        {
            envFill.lineTo(px, py);
            envLine.lineTo(px, py);
            hfLine.lineTo(px, pyHf);
        }
    }
    envFill.lineTo(plotF.getRight() - 6.0f, yBase);
    envFill.closeSubPath();

    const auto envCol = frozen ? colours::cyberCrimson : colours::cyberYellow;
    g.setColour(envCol.withAlpha(0.22f));
    g.fillPath(envFill);
    g.setColour(envCol);
    g.strokePath(envLine, juce::PathStrokeType(2.0f));

    if (! frozen)
    {
        g.setColour(colours::neonCyan.withAlpha(0.65f));
        g.strokePath(hfLine, juce::PathStrokeType(1.1f));
    }

    // Bottom seconds axis labels
    g.setColour(colours::textMuted);
    g.setFont(makeChineseFont(9.5f, false));
    g.drawText("0s", plot.getX(), plot.getBottom() + 2, 24, 14, juce::Justification::centredLeft, false);
    g.drawText(juce::String(maxT * 0.5f, 1) + "s", plot.getCentreX() - 18, plot.getBottom() + 2, 36, 14, juce::Justification::centred, false);
    g.drawText(juce::String(maxT, 1) + "s", plot.getRight() - 32, plot.getBottom() + 2, 32, 14, juce::Justification::centredRight, false);
}

void RedemptionVerbEditor::drawSlimMeterStrip(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    auto outerF = bounds.toFloat();
    auto panelPath = makeChamferedRect(outerF, 8.0f, 8.0f);
    g.setColour(colours::bgPanel);
    g.fillPath(panelPath);
    g.setColour(colours::borderBright);
    g.strokePath(panelPath, juce::PathStrokeType(1.0f));

    auto inner = bounds.reduced(7, 8);

    // 1. Minimal CLIP overload alert LED (top)
    auto clipBox = inner.removeFromTop(20).toFloat();
    const bool clipping = clipHoldIntensity > 0.05f;
    g.setColour(clipping ? colours::cyberCrimson.withAlpha(0.25f + 0.65f * clipHoldIntensity) : colours::bgCavity);
    g.fillRect(clipBox);
    g.setColour(clipping ? colours::cyberCrimson : colours::borderSubtle);
    g.drawRect(clipBox, 1.0f);
    g.setColour(clipping ? colours::textPrimary : colours::textMuted);
    g.setFont(makeChineseFont(9.5f, true));
    g.drawText("CLIP", clipBox.toNearestInt(), juce::Justification::centred, false);

    inner.removeFromTop(6);

    // 2. Reverb-essential Ducking GR bar (top-down Cyber Crimson attenuation meter)
    g.setColour(colours::cyberCrimson);
    g.setFont(makeChineseFont(10.0f, true));
    g.drawText(juce::String::fromUTF8("闪避 GR"), inner.removeFromTop(14), juce::Justification::centred, false);

    auto liveDotArea = inner.removeFromBottom(14);
    auto phaseBox    = inner.removeFromBottom(24);
    inner.removeFromBottom(4);
    auto grReadout   = inner.removeFromBottom(16);

    auto grTrack = inner.reduced(14, 3).toFloat();
    g.setColour(colours::bgCavity);
    g.fillRect(grTrack);

    const float grNorm = juce::jlimit(0.0f, 1.0f, displayDuckGrDb / 18.0f);
    if (grNorm > 0.01f)
    {
        const float hFill = grTrack.getHeight() * grNorm;
        g.setColour(colours::cyberCrimson);
        g.fillRect(grTrack.getX() + 1.0f, grTrack.getY() + 1.0f, grTrack.getWidth() - 2.0f, hFill);
    }
    g.setColour(colours::borderSubtle);
    g.drawRect(grTrack, 1.0f);

    g.setColour(displayDuckGrDb > 0.2f ? colours::cyberCrimson : colours::textMuted);
    g.setFont(makeChineseFont(9.5f, false));
    g.drawText(displayDuckGrDb > 0.1f ? ("-" + juce::String(displayDuckGrDb, 1) + "dB") : "0.0dB",
               grReadout, juce::Justification::centred, false);

    // 3. Compact Stereo Phase Correlation bar (-1 .. +1, lights up in v0.2)
    g.setColour(colours::textMuted);
    g.setFont(makeChineseFont(9.0f, false));
    g.drawText(juce::String::fromUTF8("相位 v0.2"), phaseBox.removeFromTop(12), juce::Justification::centred, false);

    auto phBar = phaseBox.reduced(2, 2).toFloat();
    g.setColour(colours::bgCavity);
    g.fillRect(phBar);
    // Center tick at 0 and positive (+1) indicator
    g.setColour(colours::neonCyan.withAlpha(0.55f));
    g.fillRect(phBar.getCentreX(), phBar.getY() + 1.0f, phBar.getWidth() * 0.42f, phBar.getHeight() - 2.0f);
    g.setColour(colours::borderBright);
    g.drawRect(phBar, 0.9f);

    // 4. Tiny editorVisible live telemetry dot
    const bool vis = processorRef.isEditorVisible();
    g.setColour(vis ? colours::signalGreen : colours::textMuted);
    g.setFont(makeChineseFont(9.0f, true));
    g.drawText(vis ? juce::String::fromUTF8("● LIVE") : juce::String::fromUTF8("○ IDLE"),
               liveDotArea, juce::Justification::centred, false);
}

void RedemptionVerbEditor::drawControlDeckBackdrop(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    auto outerF = bounds.toFloat();
    auto path = makeChamferedRect(outerF, 12.0f, 12.0f);
    g.setColour(colours::bgPanel);
    g.fillPath(path);
    g.setColour(colours::borderBright);
    g.strokePath(path, juce::PathStrokeType(1.0f));
    drawHudCornerBrackets(g, outerF.reduced(1.0f), colours::cyberYellow.withAlpha(0.8f), 9.0f, 1.5f);

    // Crisp horizontal divider separating Upper 6 Core Knobs from Lower Aux/EQ + Freeze Row
    const float dividerY = static_cast<float>(bounds.getY() + 128);
    g.setColour(colours::borderSubtle.withAlpha(0.85f));
    g.drawHorizontalLine(static_cast<int>(dividerY), outerF.getX() + 14.0f, outerF.getRight() - 14.0f);

    // Subtle vertical divider separating lower 5 knobs from independent Freeze zone
    const float freezeSplitX = static_cast<float>(bounds.getRight() - 174);
    g.setColour(colours::cyberCrimson.withAlpha(0.35f));
    g.drawVerticalLine(static_cast<int>(freezeSplitX), dividerY + 8.0f, outerF.getBottom() - 10.0f);
}

void RedemptionVerbEditor::drawTooltipFooter(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    using namespace redemption::ui;

    g.setColour(colours::bgHeader);
    g.fillRect(bounds);
    g.setColour(colours::borderSubtle);
    g.drawHorizontalLine(bounds.getY(), 0.0f, static_cast<float>(bounds.getRight()));

    auto inner = bounds.reduced(14, 0);
    auto tagRect = inner.removeFromLeft(66).reduced(0, 5);
    g.setColour(colours::cyberYellow);
    g.fillRect(tagRect);
    g.setColour(colours::textOnYellow);
    g.setFont(makeChineseFont(10.5f, true));
    g.drawText(juce::String::fromUTF8("教学提示"), tagRect, juce::Justification::centred, false);

    inner.removeFromLeft(10);

    // Right-side live audio bus / sample rate / block size readout
    const int inCh = processorRef.getLastInputChannelCount();
    const juce::String busStr = (inCh == 1) ? "MONO->ST" : "ST->ST";
    const int srTenthKhz = static_cast<int>(std::lround(processorRef.getPreparedSampleRate() / 100.0));
    const juce::String rtInfo = busStr + " | " + juce::String(static_cast<double>(srTenthKhz) / 10.0, 1) + "kHz";
    auto rtArea = inner.removeFromRight(136);
    g.setColour(colours::neonCyan);
    g.setFont(makeChineseFont(10.5f, true));
    g.drawText(rtInfo, rtArea, juce::Justification::centredRight, false);

    const juce::String textToShow = activeHoverHint.isNotEmpty()
        ? activeHoverHint
        : juce::String::fromUTF8("悬停任意旋钮查看大白话混音解释 · Shift+拖动精细微调 · 双击旋钮复位 · 顶栏可一键切换 85%~200% 窗口缩放。");

    g.setColour(activeHoverHint.isNotEmpty() ? colours::textPrimary : colours::textSecondary);
    g.setFont(makeChineseFont(11.5f, false));
    g.drawText(textToShow, inner, juce::Justification::centredLeft, true);
}
