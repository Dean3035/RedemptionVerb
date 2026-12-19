#pragma once

#include <cmath>
#include <juce_core/juce_core.h>

#include "Theme.h"

namespace redemption::ui
{

struct UiSettings
{
    int schemaVersion = 1;
    float uiScale = kDefaultUiScale;

    [[nodiscard]] static float snapToSupportedScale(float candidate) noexcept
    {
        if (! std::isfinite(candidate))
            return kDefaultUiScale;

        float best = kDefaultUiScale;
        float bestDiff = 1.0e9f;
        for (float s : kSupportedUiScales)
        {
            const float d = std::abs(candidate - s);
            if (d < bestDiff)
            {
                bestDiff = d;
                best = s;
            }
        }
        return best;
    }

    [[nodiscard]] static juce::File getDefaultSettingsFile()
    {
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("RedemptionAudio")
            .getChildFile("RedemptionVerb")
            .getChildFile("ui_settings.json");
    }

    [[nodiscard]] static UiSettings loadFromFile(const juce::File& file = getDefaultSettingsFile())
    {
        UiSettings settings;
        if (! file.existsAsFile())
            return settings;

        const juce::String text = file.loadFileAsString();
        if (text.isEmpty())
            return settings;

        juce::var parsed;
        if (juce::JSON::parse(text, parsed).failed() || ! parsed.isObject())
            return settings;

        if (const auto* obj = parsed.getDynamicObject())
        {
            const auto scaleVar = obj->getProperty("uiScale");
            if (scaleVar.isDouble() || scaleVar.isInt() || scaleVar.isInt64())
                settings.uiScale = snapToSupportedScale(static_cast<float>(static_cast<double>(scaleVar)));
        }
        return settings;
    }

    static bool saveToFile(const UiSettings& settings, const juce::File& file = getDefaultSettingsFile())
    {
        if (! file.getParentDirectory().createDirectory())
            return false;

        auto obj = std::make_unique<juce::DynamicObject>();
        obj->setProperty("schemaVersion", settings.schemaVersion);
        obj->setProperty("uiScale", static_cast<double>(snapToSupportedScale(settings.uiScale)));

        const juce::String json = juce::JSON::toString(juce::var(obj.release()), true);
        return file.replaceWithText(json, false, false, "\n");
    }
};

} // namespace redemption::ui
