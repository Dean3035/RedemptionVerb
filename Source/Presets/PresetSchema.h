#pragma once

#include <juce_core/juce_core.h>

namespace redemption::presets
{

inline constexpr int kCurrentSchemaVersion = 1;
inline constexpr const char* kModeParamId = "mode";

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
    return {
        "plate",
        "room",
        "chamber",
        "hall",
        "cathedral",
        "space",
        "shimmer",
        "nonlin"
    };
}

} // namespace redemption::presets
