#pragma once

#include <array>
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
// Cyberpunk 2077 Night City HUD Palette (Series-wide visual identity)
inline const juce::Colour bgChassis     { 0xff07090e }; // Deep Night City obsidian
inline const juce::Colour bgHeader      { 0xff0d111a }; // Elevated HUD header / footer
inline const juce::Colour bgPanel       { 0xff101520 }; // Primary chamfered panel
inline const juce::Colour bgCavity      { 0xff080b12 }; // Recessed EQ / envelope display cavity
inline const juce::Colour bgControl     { 0xff161d2b }; // Tactile control & dial surface
inline const juce::Colour bgControlHi   { 0xff1f283b }; // Hover highlight surface

inline const juce::Colour borderSubtle  { 0xff222c40 }; // Crisp slate hairline
inline const juce::Colour borderBright  { 0xff34435f }; // Highlighted HUD bevel
inline const juce::Colour gridLine      { 0xff162033 }; // EQ logarithmic grid

// Iconic Cyberpunk 2077 Neon Accents
inline const juce::Colour cyberYellow   { 0xfffcee0a }; // Primary brand / Wet spectrum / Core knobs
inline const juce::Colour cyberYellowLo { 0x33fcee0a }; // Subtle yellow glow fill
inline const juce::Colour neonCyan      { 0xff00f0ff }; // Dry spectrum / EQ & Aux knobs / Tech info
inline const juce::Colour neonCyanLo    { 0x2900f0ff }; // Subtle cyan glow fill
inline const juce::Colour cyberCrimson  { 0xffff003c }; // Ducking GR / CLIP / Freeze active / Accent notch
inline const juce::Colour cyberCrimsonLo{ 0x33ff003c }; // Crimson glow fill
inline const juce::Colour signalGreen   { 0xff2ef29b }; // Healthy / Live telemetry dot

// High-Contrast Typography
inline const juce::Colour textPrimary   { 0xfff0f5fc };
inline const juce::Colour textSecondary { 0xff93a4bd };
inline const juce::Colour textMuted     { 0xff5c6b82 };
inline const juce::Colour textOnYellow  { 0xff080a0f };
} // namespace colours

[[nodiscard]] inline juce::Font makeChineseFont(float heightPx, bool bold = false)
{
    return juce::Font(juce::FontOptions("Microsoft YaHei UI",
                                        heightPx,
                                        bold ? juce::Font::bold : juce::Font::plain));
}

// Create a signature Cyberpunk 2077 chamfered polygon (45-degree bevel cuts on TR and BL corners)
[[nodiscard]] inline juce::Path makeChamferedRect(juce::Rectangle<float> r,
                                                  float cutTopRight = 10.0f,
                                                  float cutBottomLeft = 10.0f,
                                                  float cutTopLeft = 0.0f,
                                                  float cutBottomRight = 0.0f)
{
    juce::Path p;
    const float x = r.getX();
    const float y = r.getY();
    const float right = r.getRight();
    const float bottom = r.getBottom();

    p.startNewSubPath(x + cutTopLeft, y);
    p.lineTo(right - cutTopRight, y);
    if (cutTopRight > 0.0f)
        p.lineTo(right, y + cutTopRight);
    p.lineTo(right, bottom - cutBottomRight);
    if (cutBottomRight > 0.0f)
        p.lineTo(right - cutBottomRight, bottom);
    p.lineTo(x + cutBottomLeft, bottom);
    if (cutBottomLeft > 0.0f)
        p.lineTo(x, bottom - cutBottomLeft);
    p.lineTo(x, y + cutTopLeft);
    p.closeSubPath();
    return p;
}

// Draw subtle Cyberpunk HUD corner bracket accents
inline void drawHudCornerBrackets(juce::Graphics& g, juce::Rectangle<float> r,
                                  juce::Colour colour, float len = 7.0f, float thickness = 1.5f)
{
    g.setColour(colour);
    // Top-left bracket
    g.fillRect(r.getX(), r.getY(), len, thickness);
    g.fillRect(r.getX(), r.getY(), thickness, len);
    // Bottom-right bracket
    g.fillRect(r.getRight() - len, r.getBottom() - thickness, len, thickness);
    g.fillRect(r.getRight() - thickness, r.getBottom() - len, thickness, len);
}

} // namespace redemption::ui
