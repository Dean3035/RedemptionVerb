#pragma once

#include <array>
#include <cmath>
#include <juce_gui_basics/juce_gui_basics.h>

namespace redemption::ui
{

// Logical baseline dimensions; scaled purely via child ContentComponent AffineTransform
// so the VST3 hostScaleTransform on AudioProcessorEditor is never overwritten.
inline constexpr int kBaseWidth  = 960;
inline constexpr int kBaseHeight = 560;

inline constexpr float kDefaultUiScale = 1.25f;
inline constexpr std::array<float, 6> kSupportedUiScales { 0.85f, 1.00f, 1.25f, 1.50f, 1.75f, 2.00f };

namespace colours
{
// Cyberpunk 2077 Night City Cyberdeck HUD Palette (Series-wide visual identity)
inline const juce::Colour bgChassis     { 0xff05070c }; // Deep Night City obsidian black
inline const juce::Colour bgHeader      { 0xff0b0f18 }; // Elevated Cyberdeck HUD header / footer
inline const juce::Colour bgPanel       { 0xff0e131e }; // Primary panel housing
inline const juce::Colour bgPanelHi     { 0xff151d2e }; // Top bevel sheen
inline const juce::Colour bgCavity      { 0xff060910 }; // Recessed holographic visor cavity
inline const juce::Colour bgControl     { 0xff131a28 }; // Machined gunmetal button / dial surface
inline const juce::Colour bgControlHi   { 0xff1c263a }; // Active hover surface

inline const juce::Colour borderSubtle  { 0xff1f2a3f }; // Crisp slate hairline
inline const juce::Colour borderBright  { 0xff354666 }; // Highlighted HUD machined bevel
inline const juce::Colour gridLine      { 0xff141e30 }; // Logarithmic visor grid

// Iconic Cyberpunk 2077 High-Voltage Neon Accents
inline const juce::Colour cyberYellow   { 0xfffcee0a }; // Signature CP2077 Yellow (Core row / Wet)
inline const juce::Colour cyberYellowLo { 0x33fcee0a };
inline const juce::Colour neonCyan      { 0xff00f0ff }; // Kiroshi Electric Cyan (EQ & Aux row / Dry)
inline const juce::Colour neonCyanLo    { 0x2900f0ff };
inline const juce::Colour cyberCrimson  { 0xffff003c }; // Arasaka / Danger Crimson (Ducker / Bypass / Clip)
inline const juce::Colour cyberCrimsonLo{ 0x33ff003c };
inline const juce::Colour signalGreen   { 0xff2ef29b }; // System Active / Phase Safe Emerald
inline const juce::Colour warmAmber     { 0xffff9f1c }; // Warm damped gold

// High-Contrast Typography
inline const juce::Colour textPrimary   { 0xfff2f7ff };
inline const juce::Colour textSecondary { 0xff93a6c2 };
inline const juce::Colour textMuted     { 0xff5a6a84 };
inline const juce::Colour textOnYellow  { 0xff06080d };
} // namespace colours

[[nodiscard]] inline juce::Font makeChineseFont(float heightPx, bool bold = false)
{
    return juce::Font(juce::FontOptions("Microsoft YaHei UI",
                                        heightPx,
                                        bold ? juce::Font::bold : juce::Font::plain));
}

// Clean regular rounded rectangle path (supports optional selective corner rounding for joined segmented buttons)
[[nodiscard]] inline juce::Path makeCleanRoundedRect(juce::Rectangle<float> r,
                                                     float radius = 4.5f,
                                                     bool roundTL = true,
                                                     bool roundTR = true,
                                                     bool roundBL = true,
                                                     bool roundBR = true)
{
    juce::Path p;
    p.addRoundedRectangle(r.getX(), r.getY(), r.getWidth(), r.getHeight(),
                          radius, radius, roundTL, roundTR, roundBL, roundBR);
    return p;
}

// Crisp Kiroshi HUD corner accents along a clean regular rounded panel
inline void drawHudCornerBrackets(juce::Graphics& g, juce::Rectangle<float> r,
                                  juce::Colour colour, float len = 9.0f, float thickness = 1.6f)
{
    g.setColour(colour);
    // Top-left accent rail
    g.fillRect(r.getX() + 4.0f, r.getY(), len, thickness);
    // Bottom-right accent rail
    g.fillRect(r.getRight() - len - 4.0f, r.getBottom() - thickness, len, thickness);
}

// Draw 45-degree Cyberpunk diagonal hazard stripes cleanly clipped inside any rectangle
inline void drawHazardStripes(juce::Graphics& g, juce::Rectangle<float> area,
                              juce::Colour stripeColour, float spacing = 8.0f, float strokeWidth = 1.6f)
{
    if (area.isEmpty())
        return;
    juce::Graphics::ScopedSaveState ss(g);
    g.reduceClipRegion(area.toNearestInt());
    g.setColour(stripeColour);

    const float h = area.getHeight();
    for (float x = area.getX() - h; x < area.getRight() + h; x += spacing)
        g.drawLine(x, area.getBottom(), x + h, area.getY(), strokeWidth);
}

// Draw 45-degree Cyberpunk diagonal hazard stripes clipped inside an arbitrary Path (e.g. EQ cut region)
inline void drawHazardStripesInPath(juce::Graphics& g, const juce::Path& clipPath,
                                    juce::Rectangle<float> bounds, juce::Colour stripeColour,
                                    float spacing = 9.0f, float strokeWidth = 1.15f)
{
    if (bounds.isEmpty() || clipPath.isEmpty())
        return;
    juce::Graphics::ScopedSaveState ss(g);
    g.reduceClipRegion(clipPath);
    g.setColour(stripeColour);

    const float h = bounds.getHeight();
    for (float x = bounds.getX() - h; x < bounds.getRight() + h; x += spacing)
        g.drawLine(x, bounds.getBottom(), x + h, bounds.getY(), strokeWidth);
}

// Subtle holographic CRT visor scanlines for recessed displays
inline void drawCrtScanlines(juce::Graphics& g, juce::Rectangle<float> area, float alpha = 0.08f, int stepPx = 3)
{
    g.setColour(juce::Colours::black.withAlpha(alpha));
    const int y0 = static_cast<int>(area.getY());
    const int y1 = static_cast<int>(area.getBottom());
    for (int y = y0; y < y1; y += stepPx)
        g.drawHorizontalLine(y, area.getX(), area.getRight());
}

// Crisp regular Cyberdeck rounded panel with machined top bevel and neon top rail
inline void drawCyberPanelFrame(juce::Graphics& g, juce::Rectangle<float> outerF,
                                juce::Colour accentColour, float radius = 6.0f)
{
    auto panelPath = makeCleanRoundedRect(outerF, radius);

    juce::ColourGradient panelGrad(colours::bgPanelHi.darker(0.18f), 0.0f, outerF.getY(),
                                   colours::bgPanel.darker(0.12f),   0.0f, outerF.getBottom(), false);
    g.setGradientFill(panelGrad);
    g.fillPath(panelPath);

    // Subtle inner top metallic sheen
    g.setColour(colours::textPrimary.withAlpha(0.055f));
    g.drawLine(outerF.getX() + radius + 2.0f, outerF.getY() + 1.5f,
               outerF.getRight() - radius - 2.0f, outerF.getY() + 1.5f, 1.0f);

    // Clean outer frame
    g.setColour(colours::borderBright);
    g.strokePath(panelPath, juce::PathStrokeType(1.05f));

    // Signature Cyberpunk neon top accent rail (cleanly inset inside rounded corners)
    g.setColour(accentColour.withAlpha(0.92f));
    g.fillRoundedRectangle(outerF.getX() + 10.0f, outerF.getY(),
                           juce::jmin(44.0f, outerF.getWidth() * 0.28f), 2.2f, 1.0f);
    g.setColour(accentColour.withAlpha(0.65f));
    g.fillRoundedRectangle(outerF.getRight() - 24.0f, outerF.getBottom() - 2.2f, 14.0f, 2.0f, 1.0f);
}

// Crisp vector padlock icon for "锁干湿" button
inline void drawPadlockIcon(juce::Graphics& g, float cx, float cy, float size, bool locked, juce::Colour col)
{
    const float w = size * 0.78f;
    const float h = size * 0.56f;
    const float bodyY = cy + size * 0.02f;

    juce::Path shackle;
    const float r = w * 0.32f;
    const float archTop = bodyY - r * 1.45f;
    if (locked)
    {
        shackle.startNewSubPath(cx - r, bodyY);
        shackle.lineTo(cx - r, archTop + r);
        shackle.addCentredArc(cx, archTop + r, r, r, 0.0f, -juce::MathConstants<float>::halfPi, juce::MathConstants<float>::halfPi, false);
        shackle.lineTo(cx + r, bodyY);
    }
    else
    {
        shackle.startNewSubPath(cx - r, bodyY - 1.5f);
        shackle.lineTo(cx - r, archTop + r - 1.0f);
        shackle.addCentredArc(cx, archTop + r - 1.0f, r, r, 0.0f, -juce::MathConstants<float>::halfPi, juce::MathConstants<float>::halfPi * 0.85f, false);
    }
    g.setColour(col);
    g.strokePath(shackle, juce::PathStrokeType(1.35f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    const auto body = juce::Rectangle<float>(cx - w * 0.5f, bodyY, w, h);
    if (locked)
    {
        g.fillRoundedRectangle(body, 1.5f);
        g.setColour(colours::bgChassis);
        g.fillEllipse(cx - 1.1f, bodyY + h * 0.34f, 2.2f, 2.2f);
    }
    else
    {
        g.drawRoundedRectangle(body, 1.5f, 1.2f);
    }
}

} // namespace redemption::ui
