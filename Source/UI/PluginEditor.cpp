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

// 12 dB/oct (2nd-order Butterworth) combined HPF + LPF magnitude in dB
float eqFilterResponseDb(float freqHz, float lowCutHz, float highCutHz) noexcept
{
    const float hpMag2 = (lowCutHz <= 20.5f)
        ? 1.0f
        : (1.0f / (1.0f + std::pow(lowCutHz / juce::jmax(freqHz, 1.0f), 4.0f)));
    const float lpMag2 = (highCutHz >= 19950.0f)
        ? 1.0f
        : (1.0f / (1.0f + std::pow(freqHz / juce::jmax(highCutHz, 1.0f), 4.0f)));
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
    syncUiFromProcessorState();

    syncEditorVisibility();
}

RedemptionVerbEditor::~RedemptionVerbEditor()
{
    juce::PopupMenu::dismissAllActiveMenus();
    stopTimer();
    processorRef.setEditorVisible(false);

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
    freezeAtt.reset();

    setLookAndFeel(nullptr);
}

void RedemptionVerbEditor::setupControls()
{
    using namespace redemption::ui;
    using namespace redemption::presets;

    auto& apvts = processorRef.getAPVTS();
    auto enterHint = [this](const juce::String& txt) { setHoverHint(txt); };
    auto exitHint  = [this]() { clearHoverHint(); };

    // --- Top HUD: Unified Cyberpunk HUD Dropdown Button for Mode (v0.2: 6 spaces 0..5) ---
    modeButton.getProperties().set("hudDropdown", true);
    modeButton.setColour(juce::TextButton::buttonColourId, colours::bgControl);
    modeButton.setColour(juce::TextButton::buttonOnColourId, colours::cyberYellow);
    modeButton.setColour(juce::TextButton::textColourOffId, colours::textPrimary);
    modeButton.onClick = [this]() { openModeMenu(); };
    contentCanvas.addAndMakeVisible(modeButton);

    // --- Top HUD: 3-way Color Mode segmented pills (LIVE bound to APVTS color_mode) ---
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
        btn.onClick = [this, i]()
        {
            if (auto* p = processorRef.getAPVTS().getParameter(kColorModeParamId))
                p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(i)));

            const std::array<const char*, 3> tips {
                "质感染色 · 清澈现代：全通透明直出，高频通透干净。",
                "质感染色 · 温暖模拟：轻度偶次谐波软饱和 + 10 kHz 温和滚降。",
                "质感染色 · 复古颗粒：7.2 kHz 抗混叠 + 80s 时钟质感 + TPDF 抖动，绝无尾音沙砾。"
            };
            setHoverHint(juce::String::fromUTF8(tips[i]));
        };
        contentCanvas.addAndMakeVisible(btn);
    }

    // --- Top HUD: Preset Selector Button (12 Chinese factory presets + User .rvpreset Save/Delete) ---
    presetButton.getProperties().set("hudDropdown", true);
    presetButton.setColour(juce::TextButton::buttonColourId, colours::bgControl);
    presetButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    presetButton.setColour(juce::TextButton::textColourOffId, colours::textPrimary);
    presetButton.onClick = [this]() { openPresetMenu(); };
    contentCanvas.addAndMakeVisible(presetButton);

    // --- Top HUD: A/B Compare, A->B Copy, & Non-Automated Mix Lock ---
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
    slotAButton.onClick = [this]()
    {
        processorRef.selectAbSlot(0);
        syncUiFromProcessorState();
        setHoverHint(juce::String::fromUTF8("已切换至对比槽 A（切换 A/B 允许对比不同干湿比）。"));
    };
    slotBButton.onClick = [this]()
    {
        processorRef.selectAbSlot(1);
        syncUiFromProcessorState();
        setHoverHint(juce::String::fromUTF8("已切换至对比槽 B（切换 A/B 允许对比不同干湿比）。"));
    };

    stylePill(abCopyButton, "A->B", colours::neonCyan, false, 0);
    abCopyButton.onClick = [this]()
    {
        processorRef.copyActiveAbToOther();
        setHoverHint(processorRef.getActiveAbSlot() == 0
                         ? juce::String::fromUTF8("已将槽位 A 的全部参数复制至槽位 B。")
                         : juce::String::fromUTF8("已将槽位 B 的全部参数复制至槽位 A。"));
    };

    stylePill(mixLockButton, "锁干湿", colours::cyberYellow, true, 0);
    mixLockButton.onClick = [this]()
    {
        processorRef.setMixLock(mixLockButton.getToggleState());
        setHoverHint(processorRef.isMixLock()
                         ? juce::String::fromUTF8("干湿比已锁定：切换预设时保持当前干湿比不变（发送轨 100% 必开）。")
                         : juce::String::fromUTF8("干湿比未锁定：切换预设时会随预设更新干湿比。"));
    };

    // --- Top HUD: Discrete Zoom Selector (85% .. 200%) ---
    zoomButton.getProperties().set("hudDropdown", true);
    zoomButton.setColour(juce::TextButton::buttonColourId, colours::bgControl);
    zoomButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    zoomButton.setColour(juce::TextButton::textColourOffId, colours::neonCyan);
    zoomButton.onClick = [this]() { openZoomMenu(); };
    contentCanvas.addAndMakeVisible(zoomButton);

    // --- Bottom Deck: Upper Row (6 Core Large Rotary Knobs — ALL LIVE APVTS) ---
    auto refreshViz = [this](double) { contentCanvas.repaint(); };

    decayKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("衰减时间"),
        juce::String::fromUTF8("衰减时间 (RT60)：混响尾音自然衰减时长；主唱人声常用 1.5 ~ 3.0 s，氛围铺底可用 5 s 以上。"),
        colours::cyberYellow, 0.20, 20.0, 2.20, 2.5,
        [](double v) { return juce::String(v, v >= 10.0 ? 1 : 2) + " s"; });
    decayKnob->setHoverCallbacks(enterHint, exitHint);
    decayKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*decayKnob);
    decayAtt = std::make_unique<SliderAttachment>(apvts, kDecaySecParamId, decayKnob->getSlider());
    decayKnob->getSlider().setDoubleClickReturnValue(true, 2.20);

    preDelayKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("预延迟"),
        juce::String::fromUTF8("预延迟：让干声先出来几十毫秒再出混响，人声咬字更贴耳不糊；点击下方按钮可同步 Ableton BPM。"),
        colours::cyberYellow, 0.0, 250.0, 20.0, 60.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + " ms"; });
    preDelayKnob->setHoverCallbacks(enterHint, exitHint);
    preDelayKnob->setValueChangedCallback([this](double)
    {
        updatePreDelayDisplay();
        contentCanvas.repaint();
    });
    contentCanvas.addAndMakeVisible(*preDelayKnob);
    preDelayAtt = std::make_unique<SliderAttachment>(apvts, kPreDelayMsParamId, preDelayKnob->getSlider());
    preDelayKnob->getSlider().setDoubleClickReturnValue(true, 20.0);

    syncPillButton.getProperties().set("hudDropdown", true);
    syncPillButton.setColour(juce::TextButton::buttonColourId, colours::bgCavity);
    syncPillButton.setColour(juce::TextButton::buttonOnColourId, colours::neonCyan);
    syncPillButton.setColour(juce::TextButton::textColourOffId, colours::neonCyan);
    syncPillButton.onClick = [this]() { openSyncMenu(); };
    contentCanvas.addAndMakeVisible(syncPillButton);

    sizeKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("空间大小"),
        juce::String::fromUTF8("空间大小 (0.5x ~ 1.5x)：改变板式空间尺寸与密度，同时自动补偿反馈维持 RT60 标尺。"),
        colours::cyberYellow, 0.0, 100.0, 55.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    sizeKnob->setHoverCallbacks(enterHint, exitHint);
    sizeKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*sizeKnob);
    sizeAtt = std::make_unique<SliderAttachment>(apvts, kSizeParamId, sizeKnob->getSlider());
    sizeKnob->getSlider().setDoubleClickReturnValue(true, 55.0);

    dampingKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("高频阻尼"),
        juce::String::fromUTF8("高频阻尼：吸收混响尾音高频能量，数值越高尾音越暗暖不刺耳。"),
        colours::cyberYellow, 0.0, 100.0, 45.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    dampingKnob->setHoverCallbacks(enterHint, exitHint);
    dampingKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*dampingKnob);
    dampingAtt = std::make_unique<SliderAttachment>(apvts, kDampingParamId, dampingKnob->getSlider());
    dampingKnob->getSlider().setDoubleClickReturnValue(true, 45.0);

    duckingKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("智能闪避"),
        juce::String::fromUTF8("智能闪避 (最高 -18 dB)：人声发声时自动压低混响，停顿瞬间 80 ms 丝滑浮出；对应右侧猩红 GR 条。"),
        colours::cyberCrimson, 0.0, 100.0, 0.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    duckingKnob->setHoverCallbacks(enterHint, exitHint);
    duckingKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*duckingKnob);
    duckingAtt = std::make_unique<SliderAttachment>(apvts, kDuckingParamId, duckingKnob->getSlider());
    duckingKnob->getSlider().setDoubleClickReturnValue(true, 0.0);

    mixKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("干湿比"),
        juce::String::fromUTF8("干湿比 (Mix)：直插人声轨道常用 15% ~ 30%，挂载在 Ableton Return 发送轨请设为 100%。"),
        colours::cyberYellow, 0.0, 100.0, 25.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    mixKnob->setHoverCallbacks(enterHint, exitHint);
    mixKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*mixKnob);
    mixAtt = std::make_unique<SliderAttachment>(apvts, kMixParamId, mixKnob->getSlider());
    mixKnob->getSlider().setDoubleClickReturnValue(true, 25.0);

    // --- Bottom Deck: Lower Row (3 Live v0.1 EQ/Mod Knobs + 2 Disabled Upcoming Slots + Live Freeze) ---
    lowCutKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("低切"),
        juce::String::fromUTF8("输入低切 (12 dB/oct SVF)：切掉混响低频轰隆声，保持主唱和鼓组低频干净。"),
        colours::neonCyan, 20.0, 1000.0, 140.0, 180.0,
        [](double v) { return formatHz(v); });
    lowCutKnob->setHoverCallbacks(enterHint, exitHint);
    lowCutKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*lowCutKnob);
    lowCutAtt = std::make_unique<SliderAttachment>(apvts, kLowCutHzParamId, lowCutKnob->getSlider());
    lowCutKnob->getSlider().setDoubleClickReturnValue(true, 140.0);

    highCutKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("高切"),
        juce::String::fromUTF8("输入高切 (12 dB/oct SVF)：削弱混响齿音与高频毛刺。"),
        colours::neonCyan, 1500.0, 20000.0, 9500.0, 6000.0,
        [](double v) { return formatHz(v); });
    highCutKnob->setHoverCallbacks(enterHint, exitHint);
    highCutKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*highCutKnob);
    highCutAtt = std::make_unique<SliderAttachment>(apvts, kHighCutHzParamId, highCutKnob->getSlider());
    highCutKnob->getSlider().setDoubleClickReturnValue(true, 9500.0);

    modDepthKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("调制深度"),
        juce::String::fromUTF8("调制深度：轻微正交晃动板式延迟线消除金属共振声，拉高可获得复古合唱氛围。"),
        colours::neonCyan, 0.0, 100.0, 30.0, 50.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    modDepthKnob->setHoverCallbacks(enterHint, exitHint);
    modDepthKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*modDepthKnob);
    modDepthAtt = std::make_unique<SliderAttachment>(apvts, kModDepthParamId, modDepthKnob->getSlider());
    modDepthKnob->getSlider().setDoubleClickReturnValue(true, 30.0);

    // Live v0.2 M/S Stereo Width knob (0% mono .. 100% natural .. 150% expanded)
    widthKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("立体声宽度"),
        juce::String::fromUTF8("立体声宽度 (M/S)：0% 为纯单声道，100% 为自然立体声，150% 进一步加宽；请结合右侧相位条监控单声道兼容。"),
        colours::neonCyan, 0.0, 150.0, 100.0, 75.0,
        [](double v) { return juce::String(static_cast<int>(std::lround(v))) + "%"; });
    widthKnob->setHoverCallbacks(enterHint, exitHint);
    widthKnob->setValueChangedCallback(refreshViz);
    contentCanvas.addAndMakeVisible(*widthKnob);
    widthAtt = std::make_unique<SliderAttachment>(apvts, kWidthParamId, widthKnob->getSlider());
    widthKnob->getSlider().setDoubleClickReturnValue(true, 100.0);

    // Upcoming v0.3 contextual extension slot clearly dimmed & disabled in v0.2
    bassMultKnob = std::make_unique<CyberKnobTile>(
        juce::String::fromUTF8("低频倍率"),
        juce::String::fromUTF8("低频倍率 / 上下文扩展槽（Phase 3 / v0.3 随 Shimmer / Nonlin 一起点亮）。"),
        colours::neonCyan, 0.25, 2.00, 1.00, 1.00,
        [](double v) { return juce::String(v, 2) + "x"; },
        "v0.3");
    bassMultKnob->setHoverCallbacks(enterHint, exitHint);
    bassMultKnob->getSlider().setEnabled(false);
    contentCanvas.addAndMakeVisible(*bassMultKnob);

    // Live APVTS Freeze button
    freezeButton.setClickingTogglesState(true);
    freezeButton.setColour(juce::TextButton::buttonColourId, colours::bgControl);
    freezeButton.setColour(juce::TextButton::buttonOnColourId, colours::cyberCrimson);
    freezeButton.setColour(juce::TextButton::textColourOffId, colours::cyberYellow);
    freezeButton.onClick = [this]()
    {
        updateFreezeButtonLabel();
        setHoverHint(freezeButton.getToggleState()
                         ? juce::String::fromUTF8("一键冻结已激活：15 ms 无漂移定格当前混响尾音成氛围 Pad。")
                         : juce::String::fromUTF8("一键冻结已关闭：恢复正常衰减。"));
        contentCanvas.repaint();
    };
    contentCanvas.addAndMakeVisible(freezeButton);
    freezeAtt = std::make_unique<ButtonAttachment>(apvts, kFreezeParamId, freezeButton);
    updateFreezeButtonLabel();
}

void RedemptionVerbEditor::syncUiFromProcessorState()
{
    // Sync mode button label from APVTS (safe-clamped to v0.2 enabled slots 0..5)
    {
        const int rawMode = processorRef.getRequestedModeIndex();
        const int safeMode = redemption::dsp::resolveSafeModeIndex(rawMode, redemption::dsp::kMaxEnabledModeIndex);
        modeButton.setButtonText(redemption::presets::getModeBilingualBadge(safeMode));
    }

    // Sync color mode radio pills from APVTS
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kColorModeParamId))
    {
        const int idx = juce::jlimit(0, 2, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));
        for (size_t i = 0; i < colorButtons.size(); ++i)
            colorButtons[i].setToggleState(static_cast<int>(i) == idx, juce::dontSendNotification);
    }

    // Sync Preset button text (chevron drawn cleanly by CyberLookAndFeel)
    presetButton.setButtonText(processorRef.getCurrentPresetName());

    // Sync A/B & Mix Lock
    const int ab = processorRef.getActiveAbSlot();
    slotAButton.setToggleState(ab == 0, juce::dontSendNotification);
    slotBButton.setToggleState(ab == 1, juce::dontSendNotification);
    abCopyButton.setButtonText(ab == 0 ? "A->B" : "B->A");
    mixLockButton.setToggleState(processorRef.isMixLock(), juce::dontSendNotification);

    updatePreDelayDisplay();
    updateFreezeButtonLabel();
}

void RedemptionVerbEditor::updateFreezeButtonLabel()
{
    freezeButton.setButtonText(freezeButton.getToggleState()
                                   ? juce::String::fromUTF8("冻结锁定\nFREEZE ON")
                                   : juce::String::fromUTF8("一键冻结\nFREEZE"));
}

juce::PopupMenu::Options RedemptionVerbEditor::makeHudMenuOptions(juce::Component& trigger,
                                                                    int minWidth,
                                                                    bool preferDownwards)
{
    // Anchor strictly in contentCanvas logical space with a uniform 4 px gap -> pixel-locked Y alignment!
    auto localRect = contentCanvas.getLocalArea(&trigger, trigger.getLocalBounds());
    if (preferDownwards)
        localRect = localRect.withBottom(localRect.getBottom() + 4);
    else
        localRect = localRect.withY(localRect.getY() - 4);

    const auto screenRect = contentCanvas.localAreaToGlobal(localRect);
    return juce::PopupMenu::Options()
        .withParentComponent(&contentCanvas)
        .withTargetScreenArea(screenRect)
        .withMinimumWidth(minWidth)
        .withPreferredPopupDirection(preferDownwards
                                         ? juce::PopupMenu::Options::PopupDirection::downwards
                                         : juce::PopupMenu::Options::PopupDirection::upwards);
}

void RedemptionVerbEditor::openModeMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(&cyberLnf);

    const int curMode = redemption::dsp::resolveSafeModeIndex(
        processorRef.getRequestedModeIndex(), redemption::dsp::kMaxEnabledModeIndex);

    menu.addSectionHeader(juce::String::fromUTF8("混响空间 // ENGINE"));

    const std::array<std::pair<const char*, const char*>, 6> items {{
        { "板式",   "Plate" },
        { "房间",   "Room" },
        { "混响室", "Chamber" },
        { "大厅",   "Hall" },
        { "教堂",   "Cathedral" },
        { "深空",   "Space" }
    }};
    for (int i = 0; i < static_cast<int>(items.size()); ++i)
    {
        menu.addItem(i + 1,
                     juce::String::fromUTF8(items[static_cast<size_t>(i)].first) + "\t"
                         + items[static_cast<size_t>(i)].second,
                     true,
                     i == curMode);
    }

    menu.showMenuAsync(makeHudMenuOptions(modeButton, 186, true),
                       [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this)](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;

        const int chosenIdx = juce::jlimit(0, redemption::dsp::kMaxEnabledModeIndex, choice - 1);
        if (auto* p = safeThis->processorRef.getAPVTS().getParameter(redemption::presets::kModeParamId))
            p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(chosenIdx)));

        const std::array<const char*, 6> modeTips {{
            "板式 Plate：经典 Jon Dattorro 8 字形金属板，瞬态致密贴耳，流行主唱与军鼓首选。",
            "房间 Room：短距早期反射 + 紧凑 8 通道 FDN，适合鼓组粘合、钢琴与自然录棚空气感。",
            "混响室 Chamber：参考 Abbey Road 混响室，丝滑温暖的中频密度，R&B / 复古人声利器。",
            "大厅 Hall：宽阔音乐厅声场 + 自然中频扩散，适合抒情副歌主唱、吉他与流行铺底。",
            "教堂 Cathedral：宏大石质穹顶残响 + 柔和石墙高频吸收，适合弦乐、管风琴与电影感大空间。",
            "深空 Space：四级 Hadamard 超密云层扩散，弱化早期反射边界，打造无垠氛围铺底。"
        }};
        safeThis->syncUiFromProcessorState();
        safeThis->setHoverHint(juce::String::fromUTF8(modeTips[static_cast<size_t>(chosenIdx)]));
        safeThis->contentCanvas.repaint();
    });
}

void RedemptionVerbEditor::openZoomMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(&cyberLnf);

    menu.addSectionHeader(juce::String::fromUTF8("界面缩放 // ZOOM"));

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

    menu.showMenuAsync(makeHudMenuOptions(zoomButton, 178, true),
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

    menu.addSectionHeader(juce::String::fromUTF8("节拍同步 // ") + juce::String(static_cast<int>(std::lround(bpm))) + " BPM");

    for (int i = 0; i < syncNames.size(); ++i)
    {
        juce::String label = syncNames[i];
        if (i == 0)
        {
            label += "\tms";
        }
        else
        {
            const double ms = redemption::dsp::DualTapPreDelay::computeTargetMs(0.0f, i, bpm);
            label += "\t" + juce::String(static_cast<int>(std::lround(ms))) + " ms";
        }
        menu.addItem(i + 1, label, true, i == curIdx);
    }

    menu.showMenuAsync(makeHudMenuOptions(syncPillButton, 168, false),
                       [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this)](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;
        if (auto* p = safeThis->processorRef.getAPVTS().getParameter(redemption::presets::kPreDelaySyncParamId))
            p->setValueNotifyingHost(p->convertTo0to1(static_cast<float>(choice - 1)));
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
    const auto curName    = processorRef.getCurrentPresetName();

    // Two-dimensional lookup without duplicating data:
    // Item IDs [1..N] come from Use-Case SubMenus; [1001..1000+N] come from Space-Mode SubMenus.
    constexpr int kModeBrowseOffset = 1000;

    menu.addSectionHeader(juce::String::fromUTF8("按用途浏览 // PRESETS"));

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
                            allPresets[i].name == curName);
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
                                allPresets[i].name == curName);
                ++userCount;
            }
        }
        if (userCount > 0)
            menu.addSubMenu(juce::String::fromUTF8("用户预设\t") + juce::String(userCount), userSub);
    }

    // Secondary dimension: Browse the exact same preset library by Reverb Space Mode (Plate / Room / Hall...)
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
                    const float d = allPresets[i].getDecaySec();
                    const juce::String label = allPresets[i].name + "\t" + allPresets[i].category
                                             + juce::String::fromUTF8(" · ")
                                             + juce::String(d, d >= 10.0f ? 0 : 1) + "s";
                    modeSub.addItem(kModeBrowseOffset + static_cast<int>(i + 1),
                                    label,
                                    true,
                                    allPresets[i].name == curName);
                    ++modeCount;
                }
            }

            if (modeCount > 0)
                bySpaceRoot.addSubMenu(getModeBilingualBadge(m) + "\t" + juce::String(modeCount), modeSub);
        }

        menu.addSubMenu(juce::String::fromUTF8("按混响空间浏览"), bySpaceRoot);
    }

    menu.addSeparator();
    constexpr int kSaveId   = 10001;
    constexpr int kDeleteId = 10002;
    menu.addItem(kSaveId, juce::String::fromUTF8("保存当前预设..."));
    menu.addItem(kDeleteId, juce::String::fromUTF8("删除当前用户预设"),
                 processorRef.getCurrentPresetFile().existsAsFile());

    menu.showMenuAsync(makeHudMenuOptions(presetButton, 204, true),
                       [safeThis = juce::Component::SafePointer<RedemptionVerbEditor>(this), allPresets](int choice)
    {
        if (safeThis == nullptr || choice <= 0)
            return;

        if (choice == kSaveId)
        {
            safeThis->promptSaveUserPreset();
            return;
        }
        if (choice == kDeleteId)
        {
            if (safeThis->processorRef.deleteCurrentUserPreset())
            {
                safeThis->syncUiFromProcessorState();
                safeThis->setHoverHint(juce::String::fromUTF8("已删除用户预设，名称回退为「自定义」。"));
            }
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

    syncPillButton.setButtonText(juce::String::fromUTF8("同步: ") + syncNames[syncIdx]);
    syncPillButton.setToggleState(syncIdx != 0, juce::dontSendNotification);

    if (preDelayKnob != nullptr)
    {
        if (syncIdx == 0)
        {
            preDelayKnob->setCustomValueOverride({});
        }
        else
        {
            const double ms = redemption::dsp::DualTapPreDelay::computeTargetMs(0.0f, syncIdx, processorRef.getHostBpm());
            preDelayKnob->setCustomValueOverride(syncNames[syncIdx] + " (" + juce::String(static_cast<int>(std::lround(ms))) + "ms)");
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

    // Drain live Dry/Wet Lock-Free FFT FIFO & compute 2048-pt spectrum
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

    syncUiFromProcessorState();

    animPhase += 0.08f;
    if (animPhase > juce::MathConstants<float>::twoPi)
        animPhase -= juce::MathConstants<float>::twoPi;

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

    // --- Top HUD Control Placement (960 px logical width, 14 px symmetric outer margins) ---
    modeButton.setBounds(188, 13, 118, 28);

    int cx = 312;
    for (auto& btn : colorButtons)
    {
        btn.setBounds(cx, 13, 45, 28);
        cx += 48;
    }

    presetButton.setBounds(460, 13, 186, 28);
    slotAButton.setBounds(654, 13, 28, 28);
    slotBButton.setBounds(684, 13, 28, 28);
    abCopyButton.setBounds(716, 13, 46, 28);
    mixLockButton.setBounds(768, 13, 64, 28);
    zoomButton.setBounds(840, 13, 106, 28);

    // --- Bottom 2-Row Real Interactive Control Deck ---
    auto deckInner = deckBounds.reduced(12, 6);
    auto topRow    = deckInner.removeFromTop(100);
    auto syncStrip = deckInner.removeFromTop(20);
    deckInner.removeFromTop(4);
    auto botRow = deckInner;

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
            syncPillButton.setBounds(cell.getCentreX() - 48, syncStrip.getY() + 1, 96, 18);
    }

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

    // Cyberpunk 2077 top neon accent line
    g.setColour(colours::cyberYellow);
    g.fillRect(0, 0, 188, 2);
    g.setColour(colours::cyberCrimson);
    g.fillRect(188, 0, 36, 2);
    g.setColour(colours::neonCyan.withAlpha(0.55f));
    g.fillRect(224, 0, bounds.getWidth() - 224, 1);

    g.setColour(colours::borderSubtle);
    g.drawHorizontalLine(bounds.getBottom() - 1, 0.0f, static_cast<float>(bounds.getRight()));

    // Iconic CP2077 Yellow Brand Tag
    auto brandTag = juce::Rectangle<float>(14.0f, 10.0f, 96.0f, 34.0f);
    auto tagPath  = makeChamferedRect(brandTag, 8.0f, 8.0f);
    g.setColour(colours::cyberYellow);
    g.fillPath(tagPath);

    g.setColour(colours::cyberCrimson);
    g.fillRect(14.0f, 10.0f, 4.0f, 18.0f);

    g.setColour(colours::textOnYellow);
    g.setFont(makeChineseFont(18.0f, true));
    g.drawText(juce::String::fromUTF8("救赎混响"), brandTag.toNearestInt().withTrimmedLeft(5), juce::Justification::centred, false);

    g.setColour(colours::textPrimary);
    g.setFont(makeChineseFont(10.0f, true));
    g.drawText("REDEMPTION", 114, 12, 74, 15, juce::Justification::centredLeft, false);
    g.setColour(colours::neonCyan);
    g.setFont(makeChineseFont(9.5f, false));
    g.drawText(juce::String("VERB v") + REDEMPTION_VERB_VERSION_STRING, 114, 27, 74, 15, juce::Justification::centredLeft, false);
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

    g.setColour(colours::cyberYellow);
    g.setFont(makeChineseFont(12.0f, true));
    g.drawText(juce::String::fromUTF8("频域主视窗 // 实时干湿 FFT 与 EQ 滤波"), topBar.removeFromLeft(248), juce::Justification::centredLeft, false);

    g.setFont(makeChineseFont(10.5f, false));
    g.setColour(colours::neonCyan);
    g.drawText(juce::String::fromUTF8("■ 干声 DRY"), topBar.removeFromLeft(74), juce::Justification::centredLeft, false);
    g.setColour(colours::cyberYellow);
    g.drawText(juce::String::fromUTF8("■ 湿声 WET"), topBar.removeFromLeft(76), juce::Justification::centredLeft, false);
    g.setColour(colours::textPrimary);
    g.drawText(juce::String::fromUTF8("— 12dB/oct 高低切"), topBar.removeFromLeft(110), juce::Justification::centredLeft, false);
    g.setColour(colours::signalGreen);
    g.drawText(juce::String::fromUTF8("● 2048-FFT 实时"), topBar, juce::Justification::centredRight, true);

    inner.removeFromTop(4);
    auto plot = inner.withTrimmedLeft(28).withTrimmedBottom(18).withTrimmedRight(6);
    auto plotF = plot.toFloat();

    g.setColour(colours::bgCavity);
    g.fillRect(plotF);
    g.setColour(colours::borderSubtle);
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

    // 1. REAL LIVE 2048-pt FFT Dry & Wet Dual Spectrum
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
    g.setColour(colours::neonCyan.withAlpha(0.85f));
    g.strokePath(dryStroke, juce::PathStrokeType(1.4f));

    g.setGradientFill(juce::ColourGradient(colours::cyberYellow.withAlpha(0.28f), 0.0f, plotF.getY(),
                                           colours::cyberYellow.withAlpha(0.03f), 0.0f, plotF.getBottom(), false));
    g.fillPath(wetFill);
    g.setColour(colours::cyberYellow.withAlpha(0.92f));
    g.strokePath(wetStroke, juce::PathStrokeType(1.6f));

    // 2. REAL 12 dB/oct Input Low-Cut + High-Cut SVF Transfer Curve
    juce::Path eqCurvePath, eqShadePath;
    constexpr int kEqSteps = 160;
    const float y0Db = dbToY(0.0f);
    for (int i = 0; i <= kEqSteps; ++i)
    {
        const float normX = static_cast<float>(i) / static_cast<float>(kEqSteps);
        const float px    = plotF.getX() + normX * plotF.getWidth();
        const float freq  = normXToFreq(normX);
        const float pyEq  = dbToY(eqFilterResponseDb(freq, lowCutHz, highCutHz));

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

    g.setColour(colours::cyberCrimson.withAlpha(0.12f));
    g.fillPath(eqShadePath);
    g.setColour(colours::textPrimary.withAlpha(0.95f));
    g.strokePath(eqCurvePath, juce::PathStrokeType(2.0f));

    // 3. Low-Cut & High-Cut EQ Filter Nodes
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
        g.setColour(colours::bgChassis.withAlpha(0.88f));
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

    int syncIdx = 0;
    if (const auto* raw = processorRef.getAPVTS().getRawParameterValue(redemption::presets::kPreDelaySyncParamId))
        syncIdx = juce::jlimit(0, 8, static_cast<int>(std::lround(raw->load(std::memory_order_relaxed))));
    const float freeMs = preDelayKnob != nullptr ? static_cast<float>(preDelayKnob->getValue()) : 20.0f;
    const float preDelayMs = static_cast<float>(
        redemption::dsp::DualTapPreDelay::computeTargetMs(freeMs, syncIdx, processorRef.getHostBpm()));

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

    for (int k = 1; k <= 3; ++k)
    {
        const float gx = plotF.getX() + (static_cast<float>(k) / 4.0f) * plotF.getWidth();
        g.setColour(colours::gridLine);
        g.drawVerticalLine(static_cast<int>(std::lround(gx)), plotF.getY(), plotF.getBottom());
    }

    const float preFrac = juce::jlimit(0.0f, 0.35f, preSec / maxT);
    const float xStart = plotF.getX() + 6.0f + preFrac * (plotF.getWidth() - 12.0f);
    if (preFrac > 0.005f)
    {
        g.setColour(colours::neonCyan.withAlpha(0.16f));
        g.fillRect(plotF.getX() + 6.0f, plotF.getY() + 2.0f, xStart - (plotF.getX() + 6.0f), plotF.getHeight() - 4.0f);
    }

    g.setColour(colours::neonCyan);
    g.drawLine(plotF.getX() + 6.0f, plotF.getBottom() - 4.0f, plotF.getX() + 6.0f, plotF.getY() + 10.0f, 2.0f);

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

    // 1. Minimal CLIP overload alert LED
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

    // 2. Live SmartDucker GR attenuation bar (from real DSP atomic)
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

    // 3. Live Stereo Phase Correlation meter (-1.0 .. +1.0, active in v0.2)
    const float corr = juce::jlimit(-1.0f, 1.0f, displayCorrelation);
    const juce::Colour corrCol = (corr < 0.0f)
        ? colours::cyberCrimson
        : (corr >= 0.20f ? colours::signalGreen : colours::neonCyan);

    const juce::String corrText = (corr >= 0.0f ? "+" : "") + juce::String(corr, 2);
    g.setColour(corrCol);
    g.setFont(makeChineseFont(9.0f, true));
    g.drawText(juce::String::fromUTF8("相位 ") + corrText, phaseBox.removeFromTop(12), juce::Justification::centred, false);

    auto phBar = phaseBox.reduced(2, 2).toFloat();
    g.setColour(colours::bgCavity);
    g.fillRect(phBar);
    const float midX = phBar.getCentreX();
    const float halfW = (phBar.getWidth() - 2.0f) * 0.5f;
    if (corr >= 0.0f)
    {
        g.setColour(corrCol.withAlpha(0.88f));
        g.fillRect(midX, phBar.getY() + 1.0f, juce::jmax(1.5f, halfW * corr), phBar.getHeight() - 2.0f);
    }
    else
    {
        const float wNeg = juce::jmax(1.5f, halfW * (-corr));
        g.setColour(colours::cyberCrimson.withAlpha(0.92f));
        g.fillRect(midX - wNeg, phBar.getY() + 1.0f, wNeg, phBar.getHeight() - 2.0f);
    }
    g.setColour(colours::textMuted.withAlpha(0.8f));
    g.drawVerticalLine(static_cast<int>(std::lround(midX)), phBar.getY(), phBar.getBottom());
    g.setColour(colours::borderBright);
    g.drawRect(phBar, 0.9f);

    // 4. editorVisible live status dot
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

    const float dividerY = static_cast<float>(bounds.getY() + 128);
    g.setColour(colours::borderSubtle.withAlpha(0.85f));
    g.drawHorizontalLine(static_cast<int>(dividerY), outerF.getX() + 14.0f, outerF.getRight() - 14.0f);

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

    const int inCh = processorRef.getLastInputChannelCount();
    const juce::String busStr = (inCh == 1) ? "MONO->ST" : "ST->ST";
    const int srTenthKhz = static_cast<int>(std::lround(processorRef.getPreparedSampleRate() / 100.0));
    const int bpmInt = static_cast<int>(std::lround(processorRef.getHostBpm()));
    const juce::String rtInfo = busStr + " | " + juce::String(static_cast<double>(srTenthKhz) / 10.0, 1)
                              + "kHz | " + juce::String(bpmInt) + "BPM";
    auto rtArea = inner.removeFromRight(185);
    g.setColour(colours::neonCyan);
    g.setFont(makeChineseFont(10.0f, true));
    g.drawText(rtInfo, rtArea, juce::Justification::centredRight, false);

    const std::array<const char*, 6> modeIdleTips {{
        "板式 Plate（v0.2）：经典 Jon Dattorro 8 字形板式混响 · 6 空间热切自动响度与 RT60 对齐 · Shift 精调 / 双击复位。",
        "房间 Room（v0.2）：8 通道 Hadamard FDN 短距录音棚房间 · 6 空间 20 ms 零爆音热切 · 悬停旋钮查看教学。",
        "混响室 Chamber（v0.2）：Abbey Road 风格丝滑混响室 · 温暖致密中频，主唱与吉他极佳伴侣。",
        "大厅 Hall（v0.2）：Lexicon 风格宽阔音乐厅 · 副歌人声与流行编曲万能大空间 · 右侧相位条实时监看单声道兼容。",
        "教堂 Cathedral（v0.2）：宏大石质穹顶长残响 · 柔和石墙高频吸收，弦乐/钢琴/电影氛围首选。",
        "深空 Space（v0.2）：四级 Hadamard 超密星际云层 · 配合一键冻结与 135% 立体声宽度打造无垠氛围 Pad。"
    }};
    const int activeM = juce::jlimit(0, 5, processorRef.getActiveResolvedModeIndex());
    const juce::String defaultDesc = processorRef.getCurrentPresetDescription().isNotEmpty()
        ? processorRef.getCurrentPresetDescription()
        : juce::String::fromUTF8(modeIdleTips[static_cast<size_t>(activeM)]);

    const juce::String textToShow = activeHoverHint.isNotEmpty() ? activeHoverHint : defaultDesc;

    g.setColour(activeHoverHint.isNotEmpty() ? colours::textPrimary : colours::textSecondary);
    g.setFont(makeChineseFont(11.5f, false));
    g.drawText(textToShow, inner, juce::Justification::centredLeft, true);
}
