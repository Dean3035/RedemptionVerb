#pragma once

#include <cmath>
#include <functional>
#include <juce_gui_basics/juce_gui_basics.h>

#include "Theme.h"

namespace redemption::ui
{

// Custom Cyberpunk 2077 LookAndFeel for rotary knobs, chamfered buttons, and HUD combo boxes.
class CyberLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    CyberLookAndFeel()
    {
        setDefaultSansSerifTypefaceName("Microsoft YaHei UI");
        setColour(juce::ResizableWindow::backgroundColourId, colours::bgChassis);
        setColour(juce::Label::textColourId, colours::textPrimary);
        setColour(juce::ComboBox::backgroundColourId, colours::bgControl);
        setColour(juce::ComboBox::outlineColourId, colours::borderBright);
        setColour(juce::ComboBox::textColourId, colours::textPrimary);
        setColour(juce::ComboBox::arrowColourId, colours::cyberYellow);
        setColour(juce::PopupMenu::backgroundColourId, juce::Colours::transparentBlack);
        setColour(juce::PopupMenu::textColourId, colours::textPrimary);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, colours::bgControlHi);
        setColour(juce::PopupMenu::highlightedTextColourId, colours::textPrimary);
        setColour(juce::PopupMenu::headerTextColourId, colours::neonCyan);
    }

    void setUiScaleForMenus(float scale) noexcept { menuScale = juce::jlimit(0.85f, 2.0f, scale); }

    // Menus live inside contentCanvas (which applies AffineTransform scale), so keep logical 1:1 font sizes.
    juce::Font getPopupMenuFont() override
    {
        return makeChineseFont(12.5f, false);
    }

    int getMenuWindowFlags() override
    {
        return 0; // Suppress generic Win32 rectangular drop-shadow frame; we paint our own HUD shadow & chamfer.
    }

    int getPopupMenuBorderSize() override
    {
        return 6;
    }

    int getPopupMenuBorderSizeWithOptions(const juce::PopupMenu::Options&) override
    {
        return 6;
    }

    void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override
    {
        auto full = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));
        auto card = full.reduced(2.0f, 2.0f);
        auto cardPath = makeChamferedRect(card, 9.0f, 9.0f);

        // 1. Soft multi-pass floating HUD drop shadow
        for (int pass = 2; pass >= 1; --pass)
        {
            const float expand = static_cast<float>(pass) * 1.1f;
            auto shPath = makeChamferedRect(card.expanded(expand, expand).translated(0.0f, 1.5f), 9.5f, 9.5f);
            g.setColour(juce::Colours::black.withAlpha(pass == 2 ? 0.34f : 0.48f));
            g.fillPath(shPath);
        }

        // 2. Deep obsidian translucent HUD body with subtle top-to-bottom depth gradient
        juce::ColourGradient bgGrad(juce::Colour(0xF6131A28), 0.0f, card.getY(),
                                    juce::Colour(0xFA090D16), 0.0f, card.getBottom(), false);
        g.setGradientFill(bgGrad);
        g.fillPath(cardPath);

        // 3. Crisp outer frame + signature Cyberpunk top yellow rail & bottom-right cyan micro-bracket
        g.setColour(colours::borderBright.brighter(0.18f));
        g.strokePath(cardPath, juce::PathStrokeType(1.1f));

        // Top cyber-yellow accent bar
        g.setColour(colours::cyberYellow);
        g.fillRect(card.getX() + 10.0f, card.getY(), juce::jmin(48.0f, card.getWidth() * 0.32f), 2.0f);

        // Subtle cyan inner corner tick at bottom-right
        g.setColour(colours::neonCyan.withAlpha(0.75f));
        g.fillRect(card.getRight() - 18.0f, card.getBottom() - 2.0f, 10.0f, 1.5f);
    }

    void drawPopupMenuBackgroundWithOptions(juce::Graphics& g, int width, int height,
                                            const juce::PopupMenu::Options&) override
    {
        drawPopupMenuBackground(g, width, height);
    }

    void getIdealPopupMenuItemSize(const juce::String& text, bool isSeparator,
                                   int /*standardMenuItemHeight*/,
                                   int& idealWidth, int& idealHeight) override
    {
        if (isSeparator)
        {
            idealWidth  = 80;
            idealHeight = 9;
            return;
        }

        const auto mainFont = makeChineseFont(12.5f, false);
        const auto metaFont = makeChineseFont(11.0f, false);

        const int tabIdx = text.indexOfChar('\t');
        if (tabIdx >= 0)
        {
            const juce::String leftStr  = text.substring(0, tabIdx);
            const juce::String rightStr = text.substring(tabIdx + 1);
            const int leftW  = juce::GlyphArrangement::getStringWidthInt(mainFont, leftStr);
            const int rightW = juce::GlyphArrangement::getStringWidthInt(metaFont, rightStr);
            idealWidth = 24 + leftW + 24 + rightW + 28;
        }
        else
        {
            idealWidth = 24 + juce::GlyphArrangement::getStringWidthInt(mainFont, text) + 34;
        }

        idealHeight = 30;
    }

    void getIdealPopupMenuItemSizeWithOptions(const juce::String& text, bool isSeparator,
                                              int standardMenuItemHeight,
                                              int& idealWidth, int& idealHeight,
                                              const juce::PopupMenu::Options&) override
    {
        getIdealPopupMenuItemSize(text, isSeparator, standardMenuItemHeight, idealWidth, idealHeight);
    }

    void getIdealPopupMenuSectionHeaderSizeWithOptions(const juce::String& text,
                                                       int /*standardMenuItemHeight*/,
                                                       int& idealWidth, int& idealHeight,
                                                       const juce::PopupMenu::Options&) override
    {
        const auto hdrFont = makeChineseFont(10.5f, true);
        idealWidth  = 24 + juce::GlyphArrangement::getStringWidthInt(hdrFont, text) + 20;
        idealHeight = 24;
    }

    void drawPopupMenuSectionHeader(juce::Graphics& g, const juce::Rectangle<int>& area,
                                    const juce::String& sectionName) override
    {
        auto r = area.reduced(10, 2);
        g.setColour(colours::neonCyan.withAlpha(0.88f));
        g.setFont(makeChineseFont(10.5f, true));
        g.drawText(sectionName, r.withTrimmedBottom(3), juce::Justification::centredLeft, true);

        // Thin fading cyan divider under section header
        juce::ColourGradient rule(colours::neonCyan.withAlpha(0.45f), static_cast<float>(r.getX()), 0.0f,
                                  colours::neonCyan.withAlpha(0.02f), static_cast<float>(r.getRight()), 0.0f, false);
        g.setGradientFill(rule);
        g.fillRect(static_cast<float>(r.getX()), static_cast<float>(r.getBottom() - 1),
                   static_cast<float>(r.getWidth()), 1.0f);
    }

    void drawPopupMenuSectionHeaderWithOptions(juce::Graphics& g, const juce::Rectangle<int>& area,
                                               const juce::String& sectionName,
                                               const juce::PopupMenu::Options&) override
    {
        drawPopupMenuSectionHeader(g, area, sectionName);
    }

    void drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& area,
                           bool isSeparator, bool isActive, bool isHighlighted,
                           bool isTicked, bool hasSubMenu,
                           const juce::String& text, const juce::String& /*shortcutKeyText*/,
                           const juce::Drawable* /*icon*/, const juce::Colour* textColourToUse) override
    {
        if (isSeparator)
        {
            auto sep = area.reduced(10, 0).toFloat();
            const float y = std::floor(sep.getCentreY()) + 0.5f;
            g.setColour(colours::borderSubtle.brighter(0.18f));
            g.drawHorizontalLine(static_cast<int>(y), sep.getX(), sep.getRight());
            return;
        }

        auto row = area.reduced(4, 1).toFloat();
        auto pillPath = makeChamferedRect(row, 4.5f, 4.5f);

        // 1. Sleek HUD hover / active-selected highlight (no garish full-yellow brick!)
        if (isHighlighted && isActive)
        {
            g.setColour(juce::Colour(0xFF1A253A));
            g.fillPath(pillPath);
            g.setColour(colours::cyberYellow.withAlpha(0.62f));
            g.strokePath(pillPath, juce::PathStrokeType(1.0f));

            // Glowing left hover bar
            g.setColour(colours::cyberYellow);
            g.fillRect(row.getX() + 1.0f, row.getY() + 4.0f, 3.0f, row.getHeight() - 8.0f);
        }
        else if (isTicked && isActive)
        {
            g.setColour(colours::cyberYellow.withAlpha(0.10f));
            g.fillPath(pillPath);
            g.setColour(colours::cyberYellow.withAlpha(0.32f));
            g.strokePath(pillPath, juce::PathStrokeType(0.8f));

            // Active glowing yellow pill bar on left
            g.setColour(colours::cyberYellow);
            g.fillRect(row.getX() + 2.0f, row.getY() + 5.0f, 3.0f, row.getHeight() - 10.0f);
        }

        // 2. Active indicator dot (for ticked items inside hover or idle)
        auto content = area.reduced(12, 0);
        if (isTicked)
        {
            const float dotR = 2.6f;
            const float dx = static_cast<float>(content.getX()) + 3.0f;
            const float dy = static_cast<float>(content.getCentreY());
            g.setColour(colours::cyberYellow.withAlpha(0.32f));
            g.fillEllipse(dx - dotR - 2.0f, dy - dotR - 2.0f, (dotR + 2.0f) * 2.0f, (dotR + 2.0f) * 2.0f);
            g.setColour(colours::cyberYellow);
            g.fillEllipse(dx - dotR, dy - dotR, dotR * 2.0f, dotR * 2.0f);
        }
        content.removeFromLeft(12);

        // 3. Clean stroked submenu chevron on the right
        if (hasSubMenu)
        {
            auto arrowBox = content.removeFromRight(14).toFloat();
            const float ax = arrowBox.getCentreX();
            const float ay = arrowBox.getCentreY();
            juce::Path chev;
            chev.startNewSubPath(ax - 2.5f, ay - 4.0f);
            chev.lineTo(ax + 2.0f, ay);
            chev.lineTo(ax - 2.5f, ay + 4.0f);
            g.setColour(isHighlighted ? colours::cyberYellow : colours::textMuted);
            g.strokePath(chev, juce::PathStrokeType(1.5f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
            content.removeFromRight(4);
        }

        // 4. Two-tone typography: left primary label + optional right-aligned subtle metadata (after `\t`)
        const int tabIdx = text.indexOfChar('\t');
        const juce::String leftStr  = (tabIdx >= 0) ? text.substring(0, tabIdx) : text;
        const juce::String rightStr = (tabIdx >= 0) ? text.substring(tabIdx + 1) : juce::String();

        const auto mainCol = ! isActive
            ? colours::textMuted.withAlpha(0.45f)
            : (isTicked ? colours::cyberYellow
                        : (isHighlighted ? colours::textPrimary
                                         : (textColourToUse != nullptr ? *textColourToUse : colours::textPrimary)));

        const auto metaCol = ! isActive
            ? colours::textMuted.withAlpha(0.35f)
            : (isHighlighted ? colours::neonCyan
                             : (isTicked ? colours::cyberYellow.withAlpha(0.75f) : colours::textSecondary));

        if (rightStr.isNotEmpty())
        {
            const auto metaFont = makeChineseFont(11.0f, false);
            const int metaW = juce::GlyphArrangement::getStringWidthInt(metaFont, rightStr) + 6;
            auto rightArea = content.removeFromRight(juce::jmin(metaW, content.getWidth() * 2 / 3));

            g.setFont(metaFont);
            g.setColour(metaCol);
            g.drawText(rightStr, rightArea, juce::Justification::centredRight, true);
            content.removeFromRight(10);
        }

        g.setFont(makeChineseFont(12.5f, isTicked || isHighlighted));
        g.setColour(mainCol);
        g.drawText(leftStr, content, juce::Justification::centredLeft, true);
    }

    void drawPopupMenuItemWithOptions(juce::Graphics& g, const juce::Rectangle<int>& area,
                                      bool isHighlighted, const juce::PopupMenu::Item& item,
                                      const juce::PopupMenu::Options&) override
    {
        drawPopupMenuItem(g, area, item.isSeparator, item.isEnabled, isHighlighted,
                          item.isTicked, item.subMenu != nullptr, item.text, item.shortcutKeyDescription,
                          item.image.get(), item.colour.isTransparent() ? nullptr : &item.colour);
    }

    juce::Font getComboBoxFont(juce::ComboBox&) override
    {
        return makeChineseFont(12.5f, true);
    }

    void drawComboBox(juce::Graphics& g, int width, int height, bool isButtonDown,
                      int /*buttonX*/, int /*buttonY*/, int /*buttonW*/, int /*buttonH*/,
                      juce::ComboBox& box) override
    {
        auto bounds = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)).reduced(0.5f);
        auto path = makeChamferedRect(bounds, 7.0f, 7.0f);

        const bool hovered = box.isMouseOver();
        g.setColour(isButtonDown ? colours::bgControlHi : (hovered ? colours::bgControlHi.darker(0.15f) : colours::bgControl));
        g.fillPath(path);

        const auto accent = box.findColour(juce::ComboBox::arrowColourId);
        g.setColour(hovered || isButtonDown ? accent : colours::borderBright);
        g.strokePath(path, juce::PathStrokeType(hovered ? 1.4f : 1.0f));

        // Left signature neon micro-bar
        g.setColour(accent);
        g.fillRect(bounds.getX() + 1.0f, bounds.getY() + 4.0f, 2.5f, bounds.getHeight() - 11.0f);

        // Clean chevron arrow on right
        const float cx = bounds.getRight() - 14.0f;
        const float cy = bounds.getCentreY();
        juce::Path arrow;
        arrow.startNewSubPath(cx - 4.0f, cy - 2.0f);
        arrow.lineTo(cx, cy + 2.5f);
        arrow.lineTo(cx + 4.0f, cy - 2.0f);
        g.setColour(accent);
        g.strokePath(arrow, juce::PathStrokeType(1.6f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
    }

    void drawButtonBackground(juce::Graphics& g, juce::Button& button,
                              const juce::Colour& backgroundColour,
                              bool shouldDrawButtonAsHighlighted,
                              bool shouldDrawButtonAsDown) override
    {
        auto bounds = button.getLocalBounds().toFloat().reduced(0.5f);
        const bool isDropdown = static_cast<bool>(button.getProperties().getWithDefault("hudDropdown", false));
        const float cut = bounds.getHeight() > 30.0f ? 10.0f : (isDropdown ? 7.0f : 6.0f);
        auto path = makeChamferedRect(bounds, cut, cut);

        const bool toggled = button.getToggleState();
        const auto accent = button.findColour(juce::TextButton::buttonOnColourId);

        if (toggled && ! isDropdown)
        {
            // Neon active fill with subtle glow border
            g.setColour(accent.withAlpha(shouldDrawButtonAsDown ? 0.34f : 0.22f));
            g.fillPath(path);
            g.setColour(accent);
            g.strokePath(path, juce::PathStrokeType(1.8f));
            g.setColour(accent.withAlpha(0.28f));
            g.strokePath(path, juce::PathStrokeType(4.0f));
        }
        else
        {
            auto fill = shouldDrawButtonAsDown ? colours::bgControlHi
                      : (shouldDrawButtonAsHighlighted ? colours::bgControlHi.darker(0.15f) : backgroundColour);
            g.setColour(fill);
            g.fillPath(path);

            const bool hi = shouldDrawButtonAsHighlighted || shouldDrawButtonAsDown || (isDropdown && toggled);
            g.setColour(hi ? accent.withAlpha(0.90f) : colours::borderBright);
            g.strokePath(path, juce::PathStrokeType(hi ? 1.35f : 1.0f));

            if (isDropdown)
            {
                // Unified HUD dropdown signature: left accent bar + clean right downward chevron
                g.setColour(accent);
                g.fillRect(bounds.getX() + 1.0f, bounds.getY() + 4.0f, 2.5f, bounds.getHeight() - 10.5f);

                const float cx = bounds.getRight() - 12.0f;
                const float cy = bounds.getCentreY();
                juce::Path arrow;
                arrow.startNewSubPath(cx - 3.6f, cy - 1.8f);
                arrow.lineTo(cx, cy + 2.2f);
                arrow.lineTo(cx + 3.6f, cy - 1.8f);
                g.setColour(hi ? accent : accent.withAlpha(0.85f));
                g.strokePath(arrow, juce::PathStrokeType(1.5f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
            }
        }
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& button,
                        bool shouldDrawButtonAsHighlighted, bool /*shouldDrawButtonAsDown*/) override
    {
        const bool isDropdown = static_cast<bool>(button.getProperties().getWithDefault("hudDropdown", false));
        const bool toggled = button.getToggleState();
        const bool isLarge = button.getHeight() >= 40;
        const auto accent = button.findColour(juce::TextButton::buttonOnColourId);

        if (isDropdown)
        {
            const bool isCompact = button.getHeight() <= 20;
            g.setFont(makeChineseFont(isCompact ? 10.5f : 12.0f, ! isCompact));
            g.setColour(shouldDrawButtonAsHighlighted ? colours::textPrimary
                                                      : button.findColour(juce::TextButton::textColourOffId));
            auto textArea = button.getLocalBounds().withTrimmedLeft(10).withTrimmedRight(22);
            g.drawFittedText(button.getButtonText(), textArea, juce::Justification::centredLeft, 1);
            return;
        }

        g.setFont(makeChineseFont(isLarge ? 13.5f : 11.5f, true));
        g.setColour(toggled ? accent : (shouldDrawButtonAsHighlighted ? colours::textPrimary
                                                                      : button.findColour(juce::TextButton::textColourOffId)));
        g.drawFittedText(button.getButtonText(), button.getLocalBounds().reduced(6, 2),
                         juce::Justification::centred, isLarge ? 2 : 1);
    }

    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPosProportional, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider& slider) override
    {
        const float size = static_cast<float>(juce::jmin(width, height));
        const float cx = static_cast<float>(x) + static_cast<float>(width) * 0.5f;
        const float cy = static_cast<float>(y) + static_cast<float>(height) * 0.5f;
        const float outerR = size * 0.45f;
        const float dialR  = size * 0.34f;

        const bool hovered  = slider.isMouseOverOrDragging();
        const bool enabled  = slider.isEnabled();
        const auto accent   = slider.findColour(juce::Slider::rotarySliderFillColourId).withMultipliedAlpha(enabled ? 1.0f : 0.35f);
        const float angle   = rotaryStartAngle + sliderPosProportional * (rotaryEndAngle - rotaryStartAngle);

        // 1. Subtle outer HUD scale ticks
        const int numTicks = 11;
        for (int i = 0; i < numTicks; ++i)
        {
            const float frac = static_cast<float>(i) / static_cast<float>(numTicks - 1);
            const float a = rotaryStartAngle + frac * (rotaryEndAngle - rotaryStartAngle) - juce::MathConstants<float>::halfPi;
            const float r0 = outerR + 1.5f;
            const float r1 = outerR + ((i == 0 || i == 5 || i == 10) ? 4.5f : 3.0f);
            g.setColour(frac <= sliderPosProportional + 0.01f ? accent.withAlpha(0.75f) : colours::borderBright.withAlpha(0.55f));
            g.drawLine(cx + std::cos(a) * r0, cy + std::sin(a) * r0,
                       cx + std::cos(a) * r1, cy + std::sin(a) * r1, 1.1f);
        }

        // 2. Background track arc
        juce::Path bgArc;
        bgArc.addCentredArc(cx, cy, outerR - 1.0f, outerR - 1.0f, 0.0f, rotaryStartAngle, rotaryEndAngle, true);
        g.setColour(colours::borderSubtle);
        g.strokePath(bgArc, juce::PathStrokeType(3.2f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));

        // 3. Active glowing neon arc
        if (sliderPosProportional > 0.002f)
        {
            juce::Path valArc;
            valArc.addCentredArc(cx, cy, outerR - 1.0f, outerR - 1.0f, 0.0f, rotaryStartAngle, angle, true);

            // Soft outer neon bloom
            g.setColour(accent.withAlpha(hovered ? 0.30f : 0.18f));
            g.strokePath(valArc, juce::PathStrokeType(7.5f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));

            // Sharp neon core
            g.setColour(accent);
            g.strokePath(valArc, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
        }

        // 4. Machined dark metallic dial cap
        juce::ColourGradient capGrad(colours::bgControlHi.brighter(hovered ? 0.12f : 0.03f), cx, cy - dialR,
                                     colours::bgCavity, cx, cy + dialR, false);
        g.setGradientFill(capGrad);
        g.fillEllipse(cx - dialR, cy - dialR, dialR * 2.0f, dialR * 2.0f);

        // Dial rim
        g.setColour(hovered ? accent.withAlpha(0.9f) : colours::borderBright);
        g.drawEllipse(cx - dialR, cy - dialR, dialR * 2.0f, dialR * 2.0f, hovered ? 1.5f : 1.1f);

        // Inner subtle ring
        const float innerRingR = dialR * 0.72f;
        g.setColour(colours::bgChassis.withAlpha(0.65f));
        g.drawEllipse(cx - innerRingR, cy - innerRingR, innerRingR * 2.0f, innerRingR * 2.0f, 1.0f);

        // 5. Crisp glowing indicator needle
        const float rad = angle - juce::MathConstants<float>::halfPi;
        const float p0 = dialR * 0.28f;
        const float p1 = dialR * 0.86f;
        g.setColour(accent.withAlpha(0.35f));
        g.drawLine(cx + std::cos(rad) * p0, cy + std::sin(rad) * p0,
                   cx + std::cos(rad) * p1, cy + std::sin(rad) * p1, 4.2f);
        g.setColour(enabled ? colours::textPrimary : colours::textMuted);
        g.drawLine(cx + std::cos(rad) * p0, cy + std::sin(rad) * p0,
                   cx + std::cos(rad) * p1, cy + std::sin(rad) * p1, 2.0f);
    }

private:
    float menuScale = kDefaultUiScale;
};

// Reusable interactive rotary knob tile (Title + Cyber Rotary Dial + Live Value Readout + Hover Tooltip)
class CyberKnobTile final : public juce::Component
{
public:
    using Formatter = std::function<juce::String(double)>;
    using HoverCallback = std::function<void(const juce::String&)>;

    CyberKnobTile(juce::String titleText,
                  juce::String tooltipText,
                  juce::Colour accentColour,
                  double minVal,
                  double maxVal,
                  double defaultVal,
                  double skewMidpoint,
                  Formatter valueFormatter,
                  juce::String stageTagText = {})
        : title(std::move(titleText)),
          tooltip(std::move(tooltipText)),
          accent(accentColour),
          formatter(std::move(valueFormatter)),
          stageTag(std::move(stageTagText))
    {
        slider.setSliderStyle(juce::Slider::RotaryVerticalDrag);
        slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        slider.setRange(minVal, maxVal, 0.0);
        if (skewMidpoint > minVal && skewMidpoint < maxVal)
            slider.setSkewFactorFromMidPoint(skewMidpoint);
        slider.setValue(defaultVal, juce::dontSendNotification);
        slider.setDoubleClickReturnValue(true, defaultVal);
        slider.setMouseDragSensitivity(175);
        slider.setVelocityBasedMode(false);
        slider.setColour(juce::Slider::rotarySliderFillColourId, accent);
        slider.addMouseListener(this, false);
        slider.onValueChange = [this]()
        {
            repaint();
            if (onValueChanged)
                onValueChanged(slider.getValue());
        };
        addAndMakeVisible(slider);
    }

    ~CyberKnobTile() override
    {
        slider.removeMouseListener(this);
    }

    juce::Slider& getSlider() noexcept { return slider; }
    [[nodiscard]] double getValue() const noexcept { return slider.getValue(); }

    void setHoverCallbacks(HoverCallback enterCb, std::function<void()> exitCb)
    {
        onHoverEnter = std::move(enterCb);
        onHoverExit  = std::move(exitCb);
    }

    void setValueChangedCallback(std::function<void(double)> cb)
    {
        onValueChanged = std::move(cb);
    }

    void setCustomValueOverride(juce::String overrideText)
    {
        customValueOverride = std::move(overrideText);
        repaint();
    }

    void setTitleText(juce::String newTitle)
    {
        if (title != newTitle)
        {
            title = std::move(newTitle);
            repaint();
        }
    }

    void setTooltipText(juce::String newTooltip)
    {
        tooltip = std::move(newTooltip);
    }

    void setExtraBottomPadding(int px) noexcept
    {
        extraBottomPad = px;
        resized();
    }

    void resized() override
    {
        auto r = getLocalBounds();
        r.removeFromTop(18);
        r.removeFromBottom(18 + extraBottomPad);
        slider.setBounds(r.reduced(2, 0));
    }

    void paint(juce::Graphics& g) override
    {
        auto r = getLocalBounds();

        const bool enabled = slider.isEnabled();

        // Top parameter name
        auto topBar = r.removeFromTop(18);
        g.setColour((slider.isMouseOverOrDragging() ? accent : colours::textPrimary)
                        .withMultipliedAlpha(enabled ? 1.0f : 0.42f));
        g.setFont(makeChineseFont(12.0f, true));
        g.drawText(title, topBar, juce::Justification::centred, true);

        // Optional future-stage micro badge in top-right corner
        if (stageTag.isNotEmpty())
        {
            auto badge = juce::Rectangle<float>(static_cast<float>(getWidth() - 30), 2.0f, 28.0f, 13.0f);
            g.setColour(colours::bgChassis.withAlpha(0.9f));
            g.fillRect(badge);
            g.setColour(colours::borderBright);
            g.drawRect(badge, 0.8f);
            g.setColour(colours::textMuted);
            g.setFont(makeChineseFont(9.0f, true));
            g.drawText(stageTag, badge.toNearestInt(), juce::Justification::centred, false);
        }

        // Value readout right beneath the dial
        auto bottomArea = r.removeFromBottom(18 + extraBottomPad);
        auto valBox = bottomArea.removeFromTop(18);
        const juce::String valStr = customValueOverride.isNotEmpty()
            ? customValueOverride
            : (formatter ? formatter(slider.getValue()) : juce::String(slider.getValue(), 2));

        g.setColour((slider.isMouseOverOrDragging() ? colours::textPrimary : accent.withAlpha(0.92f))
                        .withMultipliedAlpha(enabled ? 1.0f : 0.40f));
        g.setFont(makeChineseFont(11.5f, false));
        g.drawText(valStr, valBox, juce::Justification::centred, true);
    }

    void mouseEnter(const juce::MouseEvent&) override
    {
        if (onHoverEnter)
            onHoverEnter(tooltip);
        repaint();
    }

    void mouseExit(const juce::MouseEvent&) override
    {
        if (onHoverExit)
            onHoverExit();
        repaint();
    }

private:
    juce::String title;
    juce::String tooltip;
    juce::Colour accent;
    Formatter formatter;
    juce::String stageTag;
    juce::String customValueOverride;
    int extraBottomPad = 0;

    juce::Slider slider;
    HoverCallback onHoverEnter;
    std::function<void()> onHoverExit;
    std::function<void(double)> onValueChanged;
};

} // namespace redemption::ui
