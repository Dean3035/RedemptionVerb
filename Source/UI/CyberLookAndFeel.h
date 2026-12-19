#pragma once

#include <cmath>
#include <functional>
#include <juce_gui_basics/juce_gui_basics.h>

#include "Theme.h"

namespace redemption::ui
{

// Clean Regular-Geometry Cyberpunk 2077 Cyberdeck LookAndFeel:
// - Crisp regular rounded-rectangle controls (ZERO crooked asymmetric polygons)
// - Uniform aligned top HUD buttons, joined segmented switches, glowing neon rails & hardware LEDs
// - Segmented 24-LED outer telemetry rotary dials + knurled machined gunmetal caps
// - Double-click rotary dial = reset to default; Double-click digital readout box = inline keyboard input!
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
        setColour(juce::AlertWindow::backgroundColourId, colours::bgPanel);
        setColour(juce::AlertWindow::outlineColourId, colours::cyberYellow);
        setColour(juce::AlertWindow::textColourId, colours::textPrimary);
        setColour(juce::TextEditor::backgroundColourId, colours::bgCavity);
        setColour(juce::TextEditor::textColourId, colours::textPrimary);
        setColour(juce::TextEditor::outlineColourId, colours::borderBright);
        setColour(juce::TextEditor::focusedOutlineColourId, colours::neonCyan);
        setColour(juce::TextEditor::highlightColourId, colours::cyberYellow.withAlpha(0.32f));
        setColour(juce::TextEditor::highlightedTextColourId, colours::textPrimary);
    }

    void setUiScaleForMenus(float scale) noexcept { menuScale = juce::jlimit(0.85f, 2.0f, scale); }
    [[nodiscard]] float getUiScaleForMenus() const noexcept { return menuScale; }

    bool shouldPopupMenuScaleWithTargetComponent(const juce::PopupMenu::Options&) override
    {
        return menuScale > 0.0f;
    }

    juce::Font getPopupMenuFont() override
    {
        return makeChineseFont(12.5f, false);
    }

    int getMenuWindowFlags() override { return 0; }
    int getPopupMenuBorderSize() override { return 6; }
    int getPopupMenuBorderSizeWithOptions(const juce::PopupMenu::Options&) override { return 6; }

    void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override
    {
        auto full = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));
        auto card = full.reduced(2.0f, 2.0f);
        auto cardPath = makeCleanRoundedRect(card, 6.0f);

        for (int pass = 2; pass >= 1; --pass)
        {
            const float expand = static_cast<float>(pass) * 1.2f;
            auto shPath = makeCleanRoundedRect(card.expanded(expand, expand).translated(0.0f, 1.5f), 6.5f);
            g.setColour(juce::Colours::black.withAlpha(pass == 2 ? 0.42f : 0.56f));
            g.fillPath(shPath);
        }

        juce::ColourGradient bgGrad(juce::Colour(0xF8131B2C), 0.0f, card.getY(),
                                    juce::Colour(0xFC070B13), 0.0f, card.getBottom(), false);
        g.setGradientFill(bgGrad);
        g.fillPath(cardPath);

        g.setColour(colours::borderBright.brighter(0.24f));
        g.strokePath(cardPath, juce::PathStrokeType(1.1f));

        // Clean Cyberpunk top neon rail + bottom-right cyan micro-rail
        g.setColour(colours::cyberYellow);
        g.fillRoundedRectangle(card.getX() + 10.0f, card.getY(), juce::jmin(52.0f, card.getWidth() * 0.34f), 2.2f, 1.0f);
        g.setColour(colours::neonCyan.withAlpha(0.85f));
        g.fillRoundedRectangle(card.getRight() - 24.0f, card.getBottom() - 2.2f, 14.0f, 1.8f, 1.0f);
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
        g.setColour(colours::neonCyan.withAlpha(0.92f));
        g.setFont(makeChineseFont(10.5f, true));
        g.drawText(sectionName, r.withTrimmedBottom(3), juce::Justification::centredLeft, true);

        juce::ColourGradient rule(colours::neonCyan.withAlpha(0.55f), static_cast<float>(r.getX()), 0.0f,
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
            g.setColour(colours::borderSubtle.brighter(0.22f));
            g.drawHorizontalLine(static_cast<int>(y), sep.getX(), sep.getRight());
            return;
        }

        auto row = area.reduced(4, 1).toFloat();
        auto pillPath = makeCleanRoundedRect(row, 4.0f);

        if (isHighlighted && isActive)
        {
            g.setColour(juce::Colour(0xFF1B2740));
            g.fillPath(pillPath);
            g.setColour(colours::cyberYellow.withAlpha(0.72f));
            g.strokePath(pillPath, juce::PathStrokeType(1.0f));

            g.setColour(colours::cyberYellow);
            g.fillRoundedRectangle(row.getX() + 1.5f, row.getY() + 4.0f, 3.0f, row.getHeight() - 8.0f, 1.0f);
        }
        else if (isTicked && isActive)
        {
            g.setColour(colours::cyberYellow.withAlpha(0.11f));
            g.fillPath(pillPath);
            g.setColour(colours::cyberYellow.withAlpha(0.36f));
            g.strokePath(pillPath, juce::PathStrokeType(0.85f));

            g.setColour(colours::cyberYellow);
            g.fillRoundedRectangle(row.getX() + 2.0f, row.getY() + 5.0f, 3.0f, row.getHeight() - 10.0f, 1.0f);
        }

        auto content = area.reduced(12, 0);
        if (isTicked)
        {
            const float dotR = 2.6f;
            const float dx = static_cast<float>(content.getX()) + 3.0f;
            const float dy = static_cast<float>(content.getCentreY());
            g.setColour(colours::cyberYellow.withAlpha(0.35f));
            g.fillEllipse(dx - dotR - 2.0f, dy - dotR - 2.0f, (dotR + 2.0f) * 2.0f, (dotR + 2.0f) * 2.0f);
            g.setColour(colours::cyberYellow);
            g.fillEllipse(dx - dotR, dy - dotR, dotR * 2.0f, dotR * 2.0f);
        }
        content.removeFromLeft(12);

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
                             : (isTicked ? colours::cyberYellow.withAlpha(0.78f) : colours::textSecondary));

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

    //==========================================================================
    // Clean Regular Rounded-Rectangle Cyberpunk Hardware Buttons & HUD Dropdowns
    //==========================================================================
    void drawButtonBackground(juce::Graphics& g, juce::Button& button,
                              const juce::Colour& /*backgroundColour*/,
                              bool shouldDrawButtonAsHighlighted,
                              bool shouldDrawButtonAsDown) override
    {
        auto bounds = button.getLocalBounds().toFloat().reduced(0.5f);
        const auto& props = button.getProperties();
        const bool isDropdown   = static_cast<bool>(props.getWithDefault("hudDropdown", false));
        const bool isBypassPill = static_cast<bool>(props.getWithDefault("bypassPill",  false));
        const bool isColorPill  = static_cast<bool>(props.getWithDefault("colorPill",   false));
        const bool isLockPill   = static_cast<bool>(props.getWithDefault("lockPill",    false));
        const int  segPos       = static_cast<int>(props.getWithDefault("segPos", 0)); // 0=standalone, 1=left, 2=mid, 3=right
        const bool toggled      = button.getToggleState();

        const auto baseCol = button.findColour(juce::TextButton::buttonColourId);
        const auto accent  = button.findColour(juce::TextButton::buttonOnColourId);

        const float radius = bounds.getHeight() <= 20.0f ? 3.5f : 4.5f;
        const bool roundL  = (segPos == 0 || segPos == 1);
        const bool roundR  = (segPos == 0 || segPos == 3);
        auto path = makeCleanRoundedRect(bounds, radius, roundL, roundR, roundL, roundR);

        // 1. Hardware Power / Bypass Rocker Switch (exact same height & clean 4.5 px rounded corners)
        if (isBypassPill)
        {
            const auto col = toggled ? colours::cyberCrimson : colours::signalGreen;
            juce::ColourGradient grad(col.withAlpha(toggled ? 0.28f : (shouldDrawButtonAsHighlighted ? 0.18f : 0.11f)),
                                      0.0f, bounds.getY(),
                                      colours::bgCavity, 0.0f, bounds.getBottom(), false);
            g.setGradientFill(grad);
            g.fillPath(path);

            if (toggled)
                drawHazardStripesInPath(g, path, bounds, colours::cyberCrimson.withAlpha(0.18f), 7.0f, 1.4f);

            if (toggled)
            {
                g.setColour(col.withAlpha(0.28f));
                g.strokePath(path, juce::PathStrokeType(3.4f));
            }
            g.setColour(col.withAlpha(toggled ? 1.0f : (shouldDrawButtonAsHighlighted ? 0.95f : 0.80f)));
            g.strokePath(path, juce::PathStrokeType(toggled ? 1.55f : 1.2f));

            // Recessed vertical LED power bar on left
            auto ledSlot = juce::Rectangle<float>(bounds.getX() + 6.0f, bounds.getY() + 6.0f, 3.5f, bounds.getHeight() - 12.0f);
            g.setColour(col.withAlpha(0.35f));
            g.fillRoundedRectangle(ledSlot.expanded(1.8f, 1.2f), 2.0f);
            g.setColour(col);
            g.fillRoundedRectangle(ledSlot, 1.2f);
            return;
        }

        // 2. Unified Cyberdeck HUD Dropdowns (Mode / Preset / Zoom / Sync / Slopes / Pitch)
        if (isDropdown)
        {
            const bool activeGlow = toggled || shouldDrawButtonAsHighlighted || shouldDrawButtonAsDown;

            const auto topFill = toggled
                ? baseCol.interpolatedWith(accent, shouldDrawButtonAsDown ? 0.28f : 0.18f)
                : (shouldDrawButtonAsDown ? colours::bgControlHi
                                          : (shouldDrawButtonAsHighlighted ? colours::bgControlHi.darker(0.08f) : baseCol.brighter(0.06f)));
            const auto botFill = toggled
                ? colours::bgCavity.interpolatedWith(accent, 0.08f)
                : baseCol.darker(0.24f);

            juce::ColourGradient grad(topFill, 0.0f, bounds.getY(), botFill, 0.0f, bounds.getBottom(), false);
            g.setGradientFill(grad);
            g.fillPath(path);

            g.setColour(colours::textPrimary.withAlpha(activeGlow ? 0.13f : 0.055f));
            g.drawLine(bounds.getX() + 5.0f, bounds.getY() + 1.2f, bounds.getRight() - 5.0f, bounds.getY() + 1.2f, 1.0f);

            if (toggled)
            {
                g.setColour(accent.withAlpha(0.20f));
                g.strokePath(path, juce::PathStrokeType(3.0f));
            }
            g.setColour(activeGlow ? accent.withAlpha(toggled ? 1.0f : 0.88f) : colours::borderBright);
            g.strokePath(path, juce::PathStrokeType(toggled ? 1.45f : (shouldDrawButtonAsHighlighted ? 1.25f : 1.0f)));

            // Left glowing neon vertical indicator rail (cleanly inset inside rounded edge)
            const float railH = bounds.getHeight() - 8.0f;
            g.setColour(accent);
            g.fillRoundedRectangle(bounds.getX() + 2.5f, bounds.getY() + 4.0f, 2.5f, railH, 1.0f);

            // Clean right downward chevron
            const float cx = bounds.getRight() - (bounds.getHeight() <= 20.0f ? 10.0f : 12.5f);
            const float cy = bounds.getCentreY();
            const float sz = bounds.getHeight() <= 20.0f ? 3.0f : 3.6f;
            juce::Path arrow;
            arrow.startNewSubPath(cx - sz, cy - sz * 0.48f);
            arrow.lineTo(cx, cy + sz * 0.60f);
            arrow.lineTo(cx + sz, cy - sz * 0.48f);
            g.setColour(activeGlow ? accent : accent.withAlpha(0.84f));
            g.strokePath(arrow, juce::PathStrokeType(1.55f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
            return;
        }

        // 3. Regular Tactical Buttons & Joined Segmented Switches (Color Mode / A-B / A->B / Mix Lock)
        if (toggled)
        {
            juce::ColourGradient onGrad(accent.withAlpha(shouldDrawButtonAsDown ? 0.34f : 0.22f), 0.0f, bounds.getY(),
                                        accent.withAlpha(0.08f), 0.0f, bounds.getBottom(), false);
            g.setGradientFill(onGrad);
            g.fillPath(path);

            if (isLockPill)
                drawHazardStripesInPath(g, path, bounds, accent.withAlpha(0.14f), 7.5f, 1.3f);

            g.setColour(accent.withAlpha(0.24f));
            g.strokePath(path, juce::PathStrokeType(3.2f));
            g.setColour(accent);
            g.strokePath(path, juce::PathStrokeType(1.5f));

            // Glowing hardware LED accent strip along top (Color Mode) or bottom (A/B & Lock)
            if (isColorPill)
            {
                g.setColour(accent);
                g.fillRoundedRectangle(bounds.getX() + 6.0f, bounds.getY() + 1.5f, bounds.getWidth() - 12.0f, 2.2f, 1.0f);
            }
            else
            {
                g.setColour(accent);
                g.fillRoundedRectangle(bounds.getX() + 6.0f, bounds.getBottom() - 3.4f, bounds.getWidth() - 12.0f, 2.2f, 1.0f);
            }
        }
        else
        {
            const auto topC = shouldDrawButtonAsDown ? colours::bgControlHi
                            : (shouldDrawButtonAsHighlighted ? colours::bgControlHi.darker(0.08f) : baseCol.brighter(0.05f));
            juce::ColourGradient offGrad(topC, 0.0f, bounds.getY(), baseCol.darker(0.24f), 0.0f, bounds.getBottom(), false);
            g.setGradientFill(offGrad);
            g.fillPath(path);

            g.setColour(colours::textPrimary.withAlpha(shouldDrawButtonAsHighlighted ? 0.11f : 0.05f));
            g.drawLine(bounds.getX() + 4.0f, bounds.getY() + 1.2f, bounds.getRight() - 4.0f, bounds.getY() + 1.2f, 1.0f);

            g.setColour(shouldDrawButtonAsHighlighted ? accent.withAlpha(0.82f) : colours::borderBright);
            g.strokePath(path, juce::PathStrokeType(shouldDrawButtonAsHighlighted ? 1.25f : 1.0f));
        }
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& button,
                        bool shouldDrawButtonAsHighlighted, bool /*shouldDrawButtonAsDown*/) override
    {
        const auto& props = button.getProperties();
        const bool isDropdown   = static_cast<bool>(props.getWithDefault("hudDropdown", false));
        const bool isBypassPill = static_cast<bool>(props.getWithDefault("bypassPill",  false));
        const bool isLockPill   = static_cast<bool>(props.getWithDefault("lockPill",    false));
        const bool toggled      = button.getToggleState();
        const auto accent       = button.findColour(juce::TextButton::buttonOnColourId);

        if (isBypassPill)
        {
            g.setFont(makeChineseFont(11.5f, true));
            g.setColour(toggled ? colours::cyberCrimson.brighter(0.35f) : colours::signalGreen);
            auto textArea = button.getLocalBounds().withTrimmedLeft(12).withTrimmedRight(4);
            g.drawFittedText(button.getButtonText(), textArea, juce::Justification::centred, 1);
            return;
        }

        if (isDropdown)
        {
            const bool isCompact = button.getHeight() <= 20;
            g.setFont(makeChineseFont(isCompact ? 10.5f : 12.0f, toggled || ! isCompact));
            const auto txtCol = toggled
                ? colours::textPrimary
                : (shouldDrawButtonAsHighlighted ? colours::textPrimary
                                                 : button.findColour(juce::TextButton::textColourOffId));
            g.setColour(txtCol);
            auto textArea = button.getLocalBounds().withTrimmedLeft(10).withTrimmedRight(isCompact ? 18 : 22);
            g.drawFittedText(button.getButtonText(), textArea, juce::Justification::centredLeft, 1);
            return;
        }

        if (isLockPill)
        {
            const auto col = toggled ? accent : (shouldDrawButtonAsHighlighted ? colours::textPrimary
                                                                               : button.findColour(juce::TextButton::textColourOffId));
            drawPadlockIcon(g, 13.0f, static_cast<float>(button.getHeight()) * 0.5f, 10.5f, toggled, col);
            g.setFont(makeChineseFont(11.0f, true));
            g.setColour(col);
            g.drawFittedText(button.getButtonText(), button.getLocalBounds().withTrimmedLeft(19).withTrimmedRight(4),
                             juce::Justification::centred, 1);
            return;
        }

        g.setFont(makeChineseFont(11.5f, true));
        g.setColour(toggled ? accent : (shouldDrawButtonAsHighlighted ? colours::textPrimary
                                                                      : button.findColour(juce::TextButton::textColourOffId)));
        g.drawFittedText(button.getButtonText(), button.getLocalBounds().reduced(4, 2),
                         juce::Justification::centred, 1);
    }

    //==========================================================================
    // Machined Cyberpunk Rotary Dial (24-LED Segmented Arc + Knurled Cap)
    //==========================================================================
    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPosProportional, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider& slider) override
    {
        const float size   = static_cast<float>(juce::jmin(width, height));
        const float cx     = static_cast<float>(x) + static_cast<float>(width) * 0.5f;
        const float cy     = static_cast<float>(y) + static_cast<float>(height) * 0.5f;
        const float outerR = size * 0.455f;
        const float dialR  = size * 0.325f;

        const bool hovered = slider.isMouseOverOrDragging();
        const bool enabled = slider.isEnabled();
        const auto accent  = slider.findColour(juce::Slider::rotarySliderFillColourId).withMultipliedAlpha(enabled ? 1.0f : 0.32f);
        const float sweep  = rotaryEndAngle - rotaryStartAngle;
        float drawProp = sliderPosProportional;
        if (slider.getProperties().contains("visualPropOverride"))
        {
            const double overrideProp = static_cast<double>(slider.getProperties()["visualPropOverride"]);
            if (overrideProp >= 0.0)
                drawProp = static_cast<float>(juce::jlimit(0.0, 1.0, overrideProp));
        }
        const float angle  = rotaryStartAngle + drawProp * sweep;

        // 1. 24-Segment Cyberpunk Neon LED Telemetry Arc
        constexpr int kLedSegs = 24;
        const float segArcSpan = sweep / static_cast<float>(kLedSegs);
        const float gapRad     = 0.042f;
        for (int i = 0; i < kLedSegs; ++i)
        {
            const float a0   = rotaryStartAngle + static_cast<float>(i) * segArcSpan + gapRad * 0.5f;
            const float a1   = rotaryStartAngle + static_cast<float>(i + 1) * segArcSpan - gapRad * 0.5f;
            const float frac = (static_cast<float>(i) + 0.5f) / static_cast<float>(kLedSegs);
            const bool lit   = (drawProp > 0.004f) && (frac <= drawProp + 0.015f);

            juce::Path seg;
            seg.addCentredArc(cx, cy, outerR - 1.0f, outerR - 1.0f, 0.0f, a0, a1, true);

            if (lit)
            {
                g.setColour(accent.withAlpha(hovered ? 0.34f : 0.20f));
                g.strokePath(seg, juce::PathStrokeType(6.8f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
                g.setColour(accent.withAlpha(0.82f + 0.18f * frac));
                g.strokePath(seg, juce::PathStrokeType(3.1f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
            }
            else
            {
                g.setColour(colours::borderSubtle.brighter(0.10f));
                g.strokePath(seg, juce::PathStrokeType(2.4f, juce::PathStrokeType::curved, juce::PathStrokeType::butt));
            }
        }

        // 2. Endpoint & Midpoint calibration ticks
        for (int idx : { 0, 12, 24 })
        {
            const float frac = static_cast<float>(idx) / 24.0f;
            const float a = rotaryStartAngle + frac * sweep - juce::MathConstants<float>::halfPi;
            const float r0 = outerR + 1.8f;
            const float r1 = outerR + 4.4f;
            g.setColour(frac <= drawProp + 0.02f ? accent.withAlpha(0.85f) : colours::borderBright);
            g.drawLine(cx + std::cos(a) * r0, cy + std::sin(a) * r0,
                       cx + std::cos(a) * r1, cy + std::sin(a) * r1, 1.25f);
        }

        // 3. Recessed shadow well
        g.setColour(juce::Colours::black.withAlpha(0.55f));
        g.fillEllipse(cx - dialR - 1.8f, cy - dialR - 0.8f, (dialR + 1.8f) * 2.0f, (dialR + 1.8f) * 2.0f);

        // 4. Machined Gunmetal Knurled Dial Cap
        juce::ColourGradient capGrad(colours::bgControlHi.brighter(hovered ? 0.20f : 0.08f), cx, cy - dialR,
                                     colours::bgCavity.darker(0.25f), cx, cy + dialR, false);
        g.setGradientFill(capGrad);
        g.fillEllipse(cx - dialR, cy - dialR, dialR * 2.0f, dialR * 2.0f);

        constexpr int kKnurls = 12;
        for (int k = 0; k < kKnurls; ++k)
        {
            const float ka = angle + static_cast<float>(k) * (juce::MathConstants<float>::twoPi / static_cast<float>(kKnurls));
            const float rIn  = dialR * 0.80f;
            const float rOut = dialR * 0.96f;
            g.setColour(colours::textPrimary.withAlpha(hovered ? 0.22f : 0.12f));
            g.drawLine(cx + std::cos(ka) * rIn,  cy + std::sin(ka) * rIn,
                       cx + std::cos(ka) * rOut, cy + std::sin(ka) * rOut, 1.0f);
        }

        g.setColour(hovered ? accent : colours::borderBright.brighter(0.15f));
        g.drawEllipse(cx - dialR, cy - dialR, dialR * 2.0f, dialR * 2.0f, hovered ? 1.55f : 1.15f);

        const float coreR = dialR * 0.64f;
        g.setColour(colours::bgChassis.withAlpha(0.88f));
        g.fillEllipse(cx - coreR, cy - coreR, coreR * 2.0f, coreR * 2.0f);
        g.setColour(colours::borderSubtle);
        g.drawEllipse(cx - coreR, cy - coreR, coreR * 2.0f, coreR * 2.0f, 0.85f);

        g.setColour(accent.withAlpha(0.45f));
        g.fillEllipse(cx - 2.2f, cy - 2.2f, 4.4f, 4.4f);

        // 5. Laser-Etched Glowing Indicator Blade with white-hot tip
        const float rad = angle - juce::MathConstants<float>::halfPi;
        const float p0  = dialR * 0.22f;
        const float p1  = dialR * 0.90f;
        g.setColour(accent.withAlpha(0.45f));
        g.drawLine(cx + std::cos(rad) * p0, cy + std::sin(rad) * p0,
                   cx + std::cos(rad) * p1, cy + std::sin(rad) * p1, 4.5f);
        g.setColour(enabled ? accent : colours::textMuted);
        g.drawLine(cx + std::cos(rad) * p0, cy + std::sin(rad) * p0,
                   cx + std::cos(rad) * p1, cy + std::sin(rad) * p1, 2.2f);
        if (enabled)
        {
            g.setColour(colours::textPrimary);
            g.fillEllipse(cx + std::cos(rad) * (p1 - 1.0f) - 1.4f,
                          cy + std::sin(rad) * (p1 - 1.0f) - 1.4f, 2.8f, 2.8f);
        }
    }

private:
    float menuScale = kDefaultUiScale;
};

// Reusable Cyberpunk Rotary Knob Tile:
// - Double-click rotary dial = reset to default value
// - Double-click digital value pod beneath dial = inline keyboard numeric editing (supports k / kHz / ms / s / % / x)!
class CyberKnobTile final : public juce::Component
{
public:
    enum class ValueUnit
    {
        TimeSeconds = 0,
        TimeMilliseconds,
        FrequencyHz,
        Percent,
        Multiplier
    };

    // CustomTextHandler returns: >0 = handled & accepted, 0 = handled & rejected, <0 = not handled (use default)
    using Formatter         = std::function<juce::String(double)>;
    using HoverCallback     = std::function<void(const juce::String&)>;
    using CustomTextHandler = std::function<int(const juce::String&)>;
    using GestureCommitCb   = std::function<void(double)>;

    CyberKnobTile(juce::String titleText,
                  juce::String tooltipText,
                  juce::Colour accentColour,
                  double minVal,
                  double maxVal,
                  double defaultVal,
                  double skewMidpoint,
                  Formatter valueFormatter,
                  ValueUnit unit = ValueUnit::Percent,
                  juce::String stageTagText = {})
        : title(std::move(titleText)),
          tooltip(std::move(tooltipText)),
          accent(accentColour),
          formatter(std::move(valueFormatter)),
          unitKind(unit),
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

        // Inline numeric keyboard editor (shown only when user double-clicks the digital readout pod)
        inlineEditor.setMultiLine(false);
        inlineEditor.setReturnKeyStartsNewLine(false);
        inlineEditor.setJustification(juce::Justification::centred);
        inlineEditor.setFont(makeChineseFont(11.0f, true));
        inlineEditor.setColour(juce::TextEditor::backgroundColourId, colours::bgChassis);
        inlineEditor.setColour(juce::TextEditor::textColourId, colours::textPrimary);
        inlineEditor.setColour(juce::TextEditor::outlineColourId, accent);
        inlineEditor.setColour(juce::TextEditor::focusedOutlineColourId, accent);
        inlineEditor.setColour(juce::TextEditor::highlightColourId, accent.withAlpha(0.32f));
        inlineEditor.setColour(juce::CaretComponent::caretColourId, accent);
        inlineEditor.setBorder(juce::BorderSize<int>(1, 3, 1, 3));
        inlineEditor.onReturnKey = [this]() { commitInlineEdit(); };
        inlineEditor.onEscapeKey = [this]() { cancelInlineEdit(); };
        inlineEditor.onFocusLost = [this]() { commitInlineEdit(); };
        addChildComponent(inlineEditor);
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

    void setCustomTextInputHandler(CustomTextHandler handler)
    {
        customTextHandler = std::move(handler);
    }

    void setGestureCommitCallback(GestureCommitCb cb)
    {
        onGestureCommit = std::move(cb);
    }

    void setVisualProportionOverride(double prop0to1)
    {
        slider.getProperties().set("visualPropOverride", juce::jlimit(0.0, 1.0, prop0to1));
        slider.repaint();
    }

    void clearVisualProportionOverride()
    {
        if (slider.getProperties().contains("visualPropOverride"))
        {
            slider.getProperties().remove("visualPropOverride");
            slider.repaint();
        }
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

    // Dimension-aware parser: converts ms <-> s for time units, k / kHz -> x1000 ONLY for FrequencyHz,
    // rejects negative numbers, empty/garbage text, and mismatched unit suffixes!
    [[nodiscard]] static bool parseNumericValue(const juce::String& rawText,
                                                ValueUnit unit,
                                                double& outValue) noexcept
    {
        enum class Suffix { None, KHz, Hz, K, Ms, Sec, Pct, Mult };

        juce::String s = rawText.trim().toLowerCase();
        if (s.isEmpty())
            return false;

        Suffix suf = Suffix::None;
        if (s.endsWith("khz"))
        {
            suf = Suffix::KHz;
            s = s.dropLastCharacters(3).trim();
        }
        else if (s.endsWith("hz"))
        {
            suf = Suffix::Hz;
            s = s.dropLastCharacters(2).trim();
        }
        else if (s.endsWith("ms"))
        {
            suf = Suffix::Ms;
            s = s.dropLastCharacters(2).trim();
        }
        else if (s.endsWithChar('k'))
        {
            suf = Suffix::K;
            s = s.dropLastCharacters(1).trim();
        }
        else if (s.endsWithChar('s'))
        {
            suf = Suffix::Sec;
            s = s.dropLastCharacters(1).trim();
        }
        else if (s.endsWithChar('%'))
        {
            suf = Suffix::Pct;
            s = s.dropLastCharacters(1).trim();
        }
        else if (s.endsWithChar('x'))
        {
            suf = Suffix::Mult;
            s = s.dropLastCharacters(1).trim();
        }

        // Validate characters: optional leading '+', digits, and at most one decimal point (reject negative values!)
        bool hasDigit = false;
        bool hasDot   = false;
        for (int i = 0; i < s.length(); ++i)
        {
            const auto ch = s[i];
            if (ch >= '0' && ch <= '9')
            {
                hasDigit = true;
            }
            else if (ch == '.' && ! hasDot)
            {
                hasDot = true;
            }
            else if (ch == '+' && i == 0)
            {
                continue;
            }
            else
            {
                return false;
            }
        }
        if (! hasDigit)
            return false;

        const double v = s.getDoubleValue();
        if (! std::isfinite(v) || v < 0.0)
            return false;

        switch (unit)
        {
            case ValueUnit::TimeSeconds:
                if (suf == Suffix::None || suf == Suffix::Sec) { outValue = v; return true; }
                if (suf == Suffix::Ms)                         { outValue = v * 0.001; return true; }
                return false;

            case ValueUnit::TimeMilliseconds:
                if (suf == Suffix::None || suf == Suffix::Ms)  { outValue = v; return true; }
                if (suf == Suffix::Sec)                        { outValue = v * 1000.0; return true; }
                return false;

            case ValueUnit::FrequencyHz:
                if (suf == Suffix::None || suf == Suffix::Hz)  { outValue = v; return true; }
                if (suf == Suffix::KHz  || suf == Suffix::K)   { outValue = v * 1000.0; return true; }
                return false;

            case ValueUnit::Percent:
                if (suf == Suffix::None || suf == Suffix::Pct) { outValue = v; return true; }
                return false;

            case ValueUnit::Multiplier:
                if (suf == Suffix::None || suf == Suffix::Mult){ outValue = v; return true; }
                return false;
        }
        return false;
    }

    // Programmatic helper for headless unit tests & direct text commitment (with full DAW change gesture)
    bool applyTypedValueString(const juce::String& text)
    {
        if (! slider.isEnabled())
            return false;
        if (customTextHandler)
        {
            const int handled = customTextHandler(text);
            if (handled >= 0)
                return handled > 0;
        }

        double parsed = 0.0;
        if (! parseNumericValue(text, unitKind, parsed))
            return false;

        const double clamped = juce::jlimit(slider.getMinimum(), slider.getMaximum(), parsed);
        if (onGestureCommit)
            onGestureCommit(clamped);
        else
            slider.setValue(clamped, juce::sendNotificationSync);
        return true;
    }

    void beginInlineEdit()
    {
        if (! slider.isEnabled() || editingInline)
            return;

        editingInline = true;
        juce::String initialText;
        if (customValueOverride.isNotEmpty())
        {
            const int openParen  = customValueOverride.indexOfChar('(');
            const int closeParen = customValueOverride.indexOfChar(')');
            if (openParen >= 0 && closeParen > openParen + 1)
                initialText = customValueOverride.substring(openParen + 1, closeParen).trim();
            else
                initialText = customValueOverride;
        }
        else
        {
            initialText = formatter ? formatter(slider.getValue()) : juce::String(slider.getValue(), 2);
        }

        inlineEditor.setBounds(valuePodBounds.toNearestInt());
        inlineEditor.setText(initialText, false);
        inlineEditor.setVisible(true);
        inlineEditor.toFront(true);
        inlineEditor.grabKeyboardFocus();
        inlineEditor.selectAll();
        repaint();
    }

    void commitInlineEdit()
    {
        if (! editingInline)
            return;
        editingInline = false;
        const juce::String entered = inlineEditor.getText();
        inlineEditor.setVisible(false);
        applyTypedValueString(entered);
        repaint();
    }

    void cancelInlineEdit()
    {
        if (! editingInline)
            return;
        editingInline = false;
        inlineEditor.setVisible(false);
        repaint();
    }

    void resized() override
    {
        auto r = getLocalBounds();
        r.removeFromTop(17);
        auto valRow = r.removeFromBottom(19);
        slider.setBounds(r.reduced(2, 0));

        const int podW = juce::jmin(valRow.getWidth() - 10, 88);
        valuePodBounds = juce::Rectangle<float>(static_cast<float>(valRow.getCentreX() - podW / 2),
                                                static_cast<float>(valRow.getY() + 1),
                                                static_cast<float>(podW),
                                                17.0f);
        if (editingInline)
            inlineEditor.setBounds(valuePodBounds.toNearestInt());
    }

    void paint(juce::Graphics& g) override
    {
        auto r = getLocalBounds();
        const bool enabled = slider.isEnabled();
        const bool hot     = slider.isMouseOverOrDragging() || hoveringValuePod || editingInline;

        // Top parameter label
        auto topBar = r.removeFromTop(17);
        g.setColour((hot ? accent : colours::textPrimary).withMultipliedAlpha(enabled ? 1.0f : 0.40f));
        g.setFont(makeChineseFont(11.8f, true));
        g.drawText(title, topBar, juce::Justification::centred, true);

        if (editingInline)
            return;

        // Clean Regular Rounded-Rectangle Cyberpunk Digital Readout Pod
        auto podPath = makeCleanRoundedRect(valuePodBounds, 3.5f);
        g.setColour(colours::bgCavity.withAlpha(enabled ? 0.94f : 0.45f));
        g.fillPath(podPath);
        g.setColour(((hoveringValuePod || hot) ? accent.withAlpha(0.88f) : colours::borderSubtle.brighter(0.18f))
                        .withMultipliedAlpha(enabled ? 1.0f : 0.35f));
        g.strokePath(podPath, juce::PathStrokeType((hoveringValuePod || hot) ? 1.15f : 0.85f));

        // Subtle left glowing data pip
        g.setColour(accent.withAlpha(enabled ? (hot ? 0.95f : 0.58f) : 0.18f));
        g.fillRoundedRectangle(valuePodBounds.getX() + 2.0f, valuePodBounds.getY() + 3.5f, 2.0f, valuePodBounds.getHeight() - 7.0f, 0.8f);

        const juce::String valStr = customValueOverride.isNotEmpty()
            ? customValueOverride
            : (formatter ? formatter(slider.getValue()) : juce::String(slider.getValue(), 2));

        g.setColour((hot ? colours::textPrimary : accent.withAlpha(0.94f))
                        .withMultipliedAlpha(enabled ? 1.0f : 0.38f));
        g.setFont(makeChineseFont(10.8f, hot));
        g.drawText(valStr, valuePodBounds.toNearestInt().reduced(4, 0), juce::Justification::centred, true);
    }

    void mouseMove(const juce::MouseEvent& e) override
    {
        const auto pos = e.getEventRelativeTo(this).position;
        const bool overPod = slider.isEnabled() && valuePodBounds.expanded(2.0f).contains(pos);
        if (overPod != hoveringValuePod)
        {
            hoveringValuePod = overPod;
            setMouseCursor(overPod ? juce::MouseCursor::IBeamCursor : juce::MouseCursor::NormalCursor);
            if (overPod && onHoverEnter)
                onHoverEnter(title + juce::String::fromUTF8("数值框：双击可直接键盘输入精确数值（回车确认，Esc 取消）；双击旋钮复位默认。"));
            else if (! overPod && onHoverEnter)
                onHoverEnter(tooltip);
            repaint();
        }
    }

    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        const auto pos = e.getEventRelativeTo(this).position;
        if (slider.isEnabled() && valuePodBounds.expanded(3.0f).contains(pos))
            beginInlineEdit();
    }

    void mouseEnter(const juce::MouseEvent&) override
    {
        if (onHoverEnter)
            onHoverEnter(tooltip);
        repaint();
    }

    void mouseExit(const juce::MouseEvent&) override
    {
        if (hoveringValuePod)
        {
            hoveringValuePod = false;
            setMouseCursor(juce::MouseCursor::NormalCursor);
        }
        if (onHoverExit)
            onHoverExit();
        repaint();
    }

private:
    juce::String title;
    juce::String tooltip;
    juce::Colour accent;
    Formatter formatter;
    ValueUnit unitKind = ValueUnit::Percent;
    juce::String stageTag;
    juce::String customValueOverride;

    juce::Rectangle<float> valuePodBounds;
    juce::Slider slider;
    juce::TextEditor inlineEditor;
    bool hoveringValuePod = false;
    bool editingInline    = false;

    HoverCallback onHoverEnter;
    std::function<void()> onHoverExit;
    std::function<void(double)> onValueChanged;
    CustomTextHandler customTextHandler;
    GestureCommitCb onGestureCommit;
};

} // namespace redemption::ui
