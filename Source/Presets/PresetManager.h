#pragma once

#include <cmath>
#include <map>
#include <string>
#include <vector>

#include <juce_core/juce_core.h>

#include "PresetSchema.h"

namespace redemption::presets
{

struct PresetData
{
    int schemaVersion = kCurrentSchemaVersion;
    juce::String name;
    juce::String category;    // Use-case category (主唱与和声 / 鼓组与打击 / 合成器与键盘 / 氛围与特色 / 发送轨通用 / 用户预设)
    juce::String description; // Evidence-based Chinese mixing / acoustic rationale shown in tooltip bar
    bool isFactory = false;
    juce::File sourceFile;
    std::map<std::string, float> params; // Denormalized values keyed by Param ID (never includes mix_lock)

    [[nodiscard]] int getModeIndex() const noexcept
    {
        const auto it = params.find(kModeParamId);
        if (it == params.end())
            return 0;
        return juce::jlimit(0, 7, static_cast<int>(std::lround(it->second)));
    }

    [[nodiscard]] float getDecaySec() const noexcept
    {
        const auto it = params.find(kDecaySecParamId);
        return (it != params.end()) ? it->second : 2.20f;
    }
};

[[nodiscard]] inline juce::String getModeBilingualBadge(int modeIndex)
{
    const std::array<const char*, 8> badges {{
        "板式 Plate",
        "房间 Room",
        "混响室 Chamber",
        "大厅 Hall",
        "教堂 Cathedral",
        "深空 Space",
        "仙气 Shimmer",
        "门限 Nonlin"
    }};
    return juce::String::fromUTF8(badges[static_cast<size_t>(juce::jlimit(0, 7, modeIndex))]);
}

[[nodiscard]] inline juce::String formatPresetMenuLabel(const PresetData& p)
{
    const juce::String modeBadge = getModeBilingualBadge(p.getModeIndex());
    const float decay = p.getDecaySec();
    const juce::String decayStr = juce::String(decay, decay >= 10.0f ? 0 : 1) + "s";
    return p.name + "   [" + modeBadge + " · " + decayStr + "]";
}

class PresetManager final
{
public:
    PresetManager()
    {
        buildFactoryPresets();
    }

    [[nodiscard]] static juce::File getDefaultUserPresetsDirectory()
    {
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("RedemptionAudio")
            .getChildFile("RedemptionVerb")
            .getChildFile("UserPresets");
    }

    [[nodiscard]] static juce::StringArray getUseCaseCategoryOrder()
    {
        return {
            juce::String::fromUTF8("主唱与和声"),
            juce::String::fromUTF8("鼓组与打击"),
            juce::String::fromUTF8("合成器与键盘"),
            juce::String::fromUTF8("氛围与特色"),
            juce::String::fromUTF8("发送轨通用")
        };
    }

    [[nodiscard]] const std::vector<PresetData>& getFactoryPresets() const noexcept
    {
        return factoryPresets;
    }

    [[nodiscard]] std::vector<PresetData> listAllPresets(const juce::File& userDir = getDefaultUserPresetsDirectory()) const
    {
        std::vector<PresetData> all = factoryPresets;

        if (userDir.isDirectory())
        {
            juce::Array<juce::File> files;
            userDir.findChildFiles(files, juce::File::findFiles, false, "*.rvpreset");
            files.sort();

            for (const auto& f : files)
            {
                PresetData parsed;
                if (loadPresetFile(f, parsed))
                    all.push_back(std::move(parsed));
            }
        }
        return all;
    }

    [[nodiscard]] static bool loadPresetFile(const juce::File& file, PresetData& outPreset)
    {
        if (! file.existsAsFile())
            return false;

        const juce::String text = file.loadFileAsString();
        if (text.isEmpty())
            return false;

        return parsePresetJson(text, outPreset, file);
    }

    [[nodiscard]] static bool parsePresetJson(const juce::String& jsonText, PresetData& outPreset,
                                              const juce::File& originFile = {})
    {
        juce::var parsed;
        if (juce::JSON::parse(jsonText, parsed).failed() || ! parsed.isObject())
            return false;

        const auto* root = parsed.getDynamicObject();
        if (root == nullptr)
            return false;

        const auto schemaVar = root->getProperty("schemaVersion");
        if (! (schemaVar.isInt() || schemaVar.isInt64()) || static_cast<int>(schemaVar) < 1)
            return false;

        const auto paramsVar = root->getProperty("params");
        if (! paramsVar.isObject())
            return false;

        const auto* paramsObj = paramsVar.getDynamicObject();
        if (paramsObj == nullptr)
            return false;

        PresetData result;
        result.schemaVersion = static_cast<int>(schemaVar);
        result.name          = root->getProperty("name").toString().trim();
        if (result.name.isEmpty())
            result.name = originFile.existsAsFile() ? originFile.getFileNameWithoutExtension()
                                                    : juce::String::fromUTF8("未命名预设");
        result.category      = root->getProperty("category").toString();
        if (result.category.isEmpty())
            result.category = juce::String::fromUTF8("用户预设");
        result.description   = root->getProperty("description").toString();
        result.isFactory     = false;
        result.sourceFile    = originFile;

        const auto& props = paramsObj->getProperties();
        for (int i = 0; i < props.size(); ++i)
        {
            const juce::String key = props.getName(i).toString();
            if (key == "mix_lock")
                continue;

            const auto& val = props.getValueAt(i);
            if (val.isDouble() || val.isInt() || val.isInt64() || val.isBool())
                result.params[key.toStdString()] = static_cast<float>(static_cast<double>(val));
        }

        if (result.params.empty())
            return false;

        outPreset = std::move(result);
        return true;
    }

    [[nodiscard]] static juce::String serializePresetJson(const PresetData& preset)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        root->setProperty("schemaVersion", kCurrentSchemaVersion);
        root->setProperty("name", preset.name);
        root->setProperty("category", preset.category.isNotEmpty() ? preset.category : juce::String::fromUTF8("用户预设"));
        if (preset.description.isNotEmpty())
            root->setProperty("description", preset.description);

        auto paramsObj = std::make_unique<juce::DynamicObject>();
        for (const auto& [k, v] : preset.params)
        {
            if (k == "mix_lock")
                continue;
            paramsObj->setProperty(juce::Identifier(k), static_cast<double>(v));
        }
        root->setProperty("params", juce::var(paramsObj.release()));
        return juce::JSON::toString(juce::var(root.release()), true);
    }

    [[nodiscard]] static juce::File resolveUserPresetFile(const juce::String& presetName,
                                                          const juce::File& userDir = getDefaultUserPresetsDirectory())
    {
        const juce::String safeStem = sanitizePresetFilename(presetName);
        return userDir.getChildFile(safeStem + ".rvpreset");
    }

    [[nodiscard]] static bool saveUserPreset(const PresetData& preset,
                                             juce::File& outSavedFile,
                                             const juce::File& userDir = getDefaultUserPresetsDirectory())
    {
        if (! userDir.createDirectory())
            return false;

        outSavedFile = resolveUserPresetFile(preset.name, userDir);
        const juce::String json = serializePresetJson(preset);
        return outSavedFile.replaceWithText(json, false, false, "\n");
    }

    [[nodiscard]] static bool deleteUserPreset(const juce::File& presetFile)
    {
        if (! presetFile.existsAsFile())
            return false;
        return presetFile.deleteFile();
    }

private:
    static PresetData makeFactory(const char* utf8Name, const char* utf8Category, const char* utf8Desc,
                                  float mixPct, float preDelayMs, int preDelaySync,
                                  float decaySec, float sizePct, float dampPct, float modPct,
                                  float lowCutHz, float highCutHz, float duckPct, int colorMode)
    {
        PresetData p;
        p.schemaVersion = kCurrentSchemaVersion;
        p.name          = juce::String::fromUTF8(utf8Name);
        p.category      = juce::String::fromUTF8(utf8Category);
        p.description   = juce::String::fromUTF8(utf8Desc);
        p.isFactory     = true;
        p.params = {
            { kModeParamId,         0.0f }, // Plate
            { kMixParamId,          mixPct },
            { kPreDelayMsParamId,   preDelayMs },
            { kPreDelaySyncParamId, static_cast<float>(preDelaySync) },
            { kDecaySecParamId,     decaySec },
            { kSizeParamId,         sizePct },
            { kDampingParamId,      dampPct },
            { kModDepthParamId,     modPct },
            { kLowCutHzParamId,     lowCutHz },
            { kHighCutHzParamId,    highCutHz },
            { kDuckingParamId,      duckPct },
            { kColorModeParamId,    static_cast<float>(colorMode) },
            { kFreezeParamId,       0.0f }
        };
        return p;
    }

    void buildFactoryPresets()
    {
        factoryPresets.clear();
        // 6 evidence-based v0.1 Plate presets with natural Chinese names (space badge shown in UI)
        factoryPresets.push_back(makeFactory(
            "贴耳主唱", "主唱与和声",
            "贴耳主唱 [板式 Plate]：参考 EMT 140 流行人声板；28 ms 预延迟让开辅音咬字，160 Hz 低切去浑浊，35% 智能闪避保持人声贴耳。",
            24.0f, 28.0f, 0, 2.10f, 55.0f, 42.0f, 28.0f, 160.0f, 9500.0f, 35.0f, 1));

        factoryPresets.push_back(makeFactory(
            "抒情长尾主唱", "主唱与和声",
            "抒情长尾主唱 [板式 Plate]：参考华语抒情副歌人声；45 ms 预延迟拉出前后纵深，7.8 kHz 高切避开齿音，45% 闪避让句尾停顿丝滑浮出。",
            32.0f, 45.0f, 0, 3.40f, 70.0f, 52.0f, 35.0f, 180.0f, 7800.0f, 45.0f, 1));

        factoryPresets.push_back(makeFactory(
            "弹性军鼓", "鼓组与打击",
            "弹性军鼓 [板式 Plate]：参考流行摇滚军鼓短板；12 ms 预延迟护住鼓皮瞬态，1.15 s 紧凑收尾不抢下一拍，清澈染色保留明亮弹性。",
            22.0f, 12.0f, 0, 1.15f, 40.0f, 35.0f, 20.0f, 140.0f, 11000.0f, 0.0f, 0));

        factoryPresets.push_back(makeFactory(
            "80s 复古合成器", "合成器与键盘",
            "80s 复古合成器 [板式 Plate]：参考 Synthwave 复古数字板；1/16 节拍预延迟贴合律动，复古染色柔化 7 kHz 以上，55% 调制营造微合唱宽广感。",
            38.0f, 20.0f, 3 /* 1/16 */, 2.80f, 65.0f, 55.0f, 55.0f, 120.0f, 7000.0f, 15.0f, 2));

        factoryPresets.push_back(makeFactory(
            "人声发送轨", "发送轨通用",
            "人声发送轨 [板式 Plate]：标准 Ableton Return 轨配置；100% 全湿输出 + Abbey Road 式 150 Hz–10 kHz 滤波，挂在发送轨直接推 Send 即可。",
            100.0f, 25.0f, 0, 2.20f, 55.0f, 40.0f, 25.0f, 150.0f, 10000.0f, 0.0f, 0));

        factoryPresets.push_back(makeFactory(
            "深空星河铺底", "氛围与特色",
            "深空星河铺底 [板式 Plate]：适合 Emo / 段落衔接氛围铺底；6.5 s 绵长尾音 + 88% 大空间 + 60 ms 预延迟，配合一键冻结可直接定格成氛围 Pad。",
            52.0f, 60.0f, 0, 6.50f, 88.0f, 30.0f, 48.0f, 110.0f, 12000.0f, 25.0f, 1));
    }

    std::vector<PresetData> factoryPresets;
};

} // namespace redemption::presets
