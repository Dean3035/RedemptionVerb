#pragma once

#include <array>
#include <juce_core/juce_core.h>

namespace redemption::presets
{

inline constexpr int kCurrentSchemaVersion = 1;

// Stable cross-version APVTS Parameter IDs (v1.0: 19 pure DSP params; freeze retired at v1.0)
inline constexpr const char* kModeParamId          = "mode";
inline constexpr const char* kMixParamId           = "mix";
inline constexpr const char* kPreDelayMsParamId    = "pre_delay_ms";
inline constexpr const char* kPreDelaySyncParamId  = "pre_delay_sync";
inline constexpr const char* kDecaySecParamId      = "decay_sec";
inline constexpr const char* kSizeParamId          = "size";
inline constexpr const char* kDampingParamId       = "damping";
inline constexpr const char* kModDepthParamId      = "mod_depth";
inline constexpr const char* kLowCutHzParamId      = "low_cut_hz";
inline constexpr const char* kHighCutHzParamId     = "high_cut_hz";
inline constexpr const char* kDuckingParamId       = "ducking";
inline constexpr const char* kColorModeParamId     = "color_mode";
inline constexpr const char* kWidthParamId         = "width";
inline constexpr const char* kBassMultParamId      = "bass_mult";
inline constexpr const char* kShimmerAmountParamId = "shimmer_amount";
inline constexpr const char* kShimmerPitchParamId  = "shimmer_pitch";
inline constexpr const char* kBypassParamId        = "bypass";
inline constexpr const char* kLowCutSlopeParamId   = "low_cut_slope";
inline constexpr const char* kHighCutSlopeParamId  = "high_cut_slope";

inline constexpr std::array<const char*, 19> kV10ParamIds {{
    kModeParamId,
    kMixParamId,
    kPreDelayMsParamId,
    kPreDelaySyncParamId,
    kDecaySecParamId,
    kSizeParamId,
    kDampingParamId,
    kModDepthParamId,
    kLowCutHzParamId,
    kHighCutHzParamId,
    kDuckingParamId,
    kColorModeParamId,
    kWidthParamId,
    kBassMultParamId,
    kShimmerAmountParamId,
    kShimmerPitchParamId,
    kBypassParamId,
    kLowCutSlopeParamId,
    kHighCutSlopeParamId
}};

inline constexpr std::array<const char*, 16> kV03ParamIds {{
    kModeParamId,
    kMixParamId,
    kPreDelayMsParamId,
    kPreDelaySyncParamId,
    kDecaySecParamId,
    kSizeParamId,
    kDampingParamId,
    kModDepthParamId,
    kLowCutHzParamId,
    kHighCutHzParamId,
    kDuckingParamId,
    kColorModeParamId,
    kWidthParamId,
    kBassMultParamId,
    kShimmerAmountParamId,
    kShimmerPitchParamId
}};

inline constexpr std::array<const char*, 13> kV02ParamIds {{
    kModeParamId,
    kMixParamId,
    kPreDelayMsParamId,
    kPreDelaySyncParamId,
    kDecaySecParamId,
    kSizeParamId,
    kDampingParamId,
    kModDepthParamId,
    kLowCutHzParamId,
    kHighCutHzParamId,
    kDuckingParamId,
    kColorModeParamId,
    kWidthParamId
}};

inline constexpr std::array<const char*, 12> kV01ParamIds {{
    kModeParamId,
    kMixParamId,
    kPreDelayMsParamId,
    kPreDelaySyncParamId,
    kDecaySecParamId,
    kSizeParamId,
    kDampingParamId,
    kModDepthParamId,
    kLowCutHzParamId,
    kHighCutHzParamId,
    kDuckingParamId,
    kColorModeParamId
}};

[[nodiscard]] inline juce::StringArray getModeSlotDisplayNames()
{
    return {
        juce::String::fromUTF8("板式"),
        juce::String::fromUTF8("房间"),
        juce::String::fromUTF8("混响室"),
        juce::String::fromUTF8("大厅"),
        juce::String::fromUTF8("教堂"),
        juce::String::fromUTF8("深空"),
        juce::String::fromUTF8("仙气"),
        juce::String::fromUTF8("门限")
    };
}

[[nodiscard]] inline juce::StringArray getModeSlotCanonicalIds()
{
    return { "plate", "room", "chamber", "hall", "cathedral", "space", "shimmer", "nonlin" };
}

[[nodiscard]] inline juce::StringArray getPreDelaySyncDisplayNames()
{
    return {
        juce::String::fromUTF8("自由"),
        "1/64", "1/32", "1/16", "1/16D", "1/8T", "1/8", "1/8D", "1/4"
    };
}

[[nodiscard]] inline juce::StringArray getColorModeDisplayNames()
{
    return {
        juce::String::fromUTF8("清澈现代"),
        juce::String::fromUTF8("温暖模拟"),
        juce::String::fromUTF8("复古颗粒")
    };
}

[[nodiscard]] inline juce::StringArray getShimmerPitchDisplayNames()
{
    return {
        "+12st",
        "+7st",
        juce::String::fromUTF8("双声部")
    };
}

[[nodiscard]] inline juce::StringArray getFilterSlopeDisplayNames()
{
    return {
        "12 dB",
        "24 dB",
        "36 dB"
    };
}

// Sanitize arbitrary Chinese/English preset name into a safe Windows filename stem
// (strips \ / : * ? " < > | and control characters, trims trailing dots/spaces).
[[nodiscard]] inline juce::String sanitizePresetFilename(const juce::String& rawName)
{
    juce::String cleaned;
    const juce::String illegal = "\\/:*?\"<>|";

    for (auto ptr = rawName.getCharPointer(); ! ptr.isEmpty(); ++ptr)
    {
        const juce::juce_wchar ch = *ptr;
        if (ch < 32)
            continue;
        if (illegal.containsChar(ch))
            cleaned += '_';
        else
            cleaned += ch;
    }

    cleaned = cleaned.trim();
    while (cleaned.endsWithChar('.') || cleaned.endsWithChar(' '))
        cleaned = cleaned.dropLastCharacters(1);

    if (cleaned.isEmpty())
        cleaned = juce::String::fromUTF8("未命名预设");

    return cleaned;
}

} // namespace redemption::presets
