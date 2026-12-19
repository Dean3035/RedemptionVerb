#pragma once

#include <cmath>
#include <map>
#include <string>
#include <vector>

#include <juce_core/juce_core.h>

#include "../DSP/AudioGuardrails.h"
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

    [[nodiscard]] float getDisplayDurationSec() const noexcept
    {
        const float d = getDecaySec();
        if (getModeIndex() == static_cast<int>(redemption::dsp::ReverbMode::Nonlin))
            return redemption::dsp::computeNonlinGateSeconds(d);
        return d;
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
    const float decay = p.getDisplayDurationSec();
    const juce::String decayStr = juce::String(decay, decay >= 10.0f ? 0 : 1) + "s";
    return p.name + " - " + modeBadge + juce::String::fromUTF8(" · ") + decayStr;
}

[[nodiscard]] inline juce::String formatPresetMenuTwoColumn(const PresetData& p)
{
    const juce::String modeBadge = getModeBilingualBadge(p.getModeIndex());
    const float decay = p.getDisplayDurationSec();
    const juce::String decayStr = juce::String(decay, decay >= 10.0f ? 0 : 1) + "s";
    return p.name + "\t" + modeBadge + juce::String::fromUTF8(" · ") + decayStr;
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
    static PresetData makeFactory(int modeIdx, const char* utf8Name, const char* utf8Category, const char* utf8Desc,
                                  float mixPct, float preDelayMs, int preDelaySync,
                                  float decaySec, float sizePct, float dampPct, float modPct,
                                  float lowCutHz, float highCutHz, float duckPct, int colorMode,
                                  float widthPct = 100.0f, float bassMult = 1.00f,
                                  float shimmerAmount = 35.0f, int shimmerPitch = 0)
    {
        PresetData p;
        p.schemaVersion = kCurrentSchemaVersion;
        p.name          = juce::String::fromUTF8(utf8Name);
        p.category      = juce::String::fromUTF8(utf8Category);
        p.description   = juce::String::fromUTF8(utf8Desc);
        p.isFactory     = true;
        p.params = {
            { kModeParamId,          static_cast<float>(modeIdx) },
            { kMixParamId,           mixPct },
            { kPreDelayMsParamId,    preDelayMs },
            { kPreDelaySyncParamId,  static_cast<float>(preDelaySync) },
            { kDecaySecParamId,      decaySec },
            { kSizeParamId,          sizePct },
            { kDampingParamId,       dampPct },
            { kModDepthParamId,      modPct },
            { kLowCutHzParamId,      lowCutHz },
            { kHighCutHzParamId,     highCutHz },
            { kDuckingParamId,       duckPct },
            { kColorModeParamId,     static_cast<float>(colorMode) },
            { kFreezeParamId,        0.0f },
            { kWidthParamId,         widthPct },
            { kBassMultParamId,      bassMult },
            { kShimmerAmountParamId, shimmerAmount },
            { kShimmerPitchParamId,  static_cast<float>(shimmerPitch) }
        };
        return p;
    }

    void buildFactoryPresets()
    {
        factoryPresets.clear();
        // 18 evidence-based v0.3 factory presets covering all 8 spaces (Plate + 5 FDN + Shimmer + Nonlin).
        // Plain, concise Chinese names (no redundant space/tail adjectives; menu right column shows `空间 · 时长`).

        // --- 主唱与和声 (5) ---
        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "贴耳主唱", "主唱与和声",
            "贴耳主唱 - 板式 Plate：参考 EMT 140 流行人声板；28 ms 预延迟让开咬字，160 Hz 低切去浑浊，35% 闪避保持人声贴耳。",
            24.0f, 28.0f, 0, 2.10f, 55.0f, 42.0f, 28.0f, 160.0f, 9500.0f, 35.0f, 1, 100.0f, 0.85f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "抒情主唱", "主唱与和声",
            "抒情主唱 - 板式 Plate：参考华语抒情副歌人声；45 ms 预延迟拉出纵深，7.8 kHz 高切避开齿音，45% 闪避让句尾丝滑浮出。",
            32.0f, 45.0f, 0, 3.40f, 70.0f, 52.0f, 35.0f, 180.0f, 7800.0f, 45.0f, 1, 105.0f, 0.90f));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "温暖人声", "主唱与和声",
            "温暖人声 - 混响室 Chamber：参考 Abbey Road 混响室；1.6 s 中频致密温暖 + 92% 凝聚宽度，适合 R&B / Neo-Soul 人声。",
            26.0f, 22.0f, 0, 1.60f, 52.0f, 48.0f, 26.0f, 150.0f, 8500.0f, 25.0f, 1, 92.0f, 1.15f));

        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "副歌主唱", "主唱与和声",
            "副歌主唱 - 大厅 Hall：参考 Lexicon 480L 大厅人声；42 ms 预延迟拉开空间，115% 立体声铺开，40% 闪避防止副歌糊词。",
            30.0f, 42.0f, 0, 2.90f, 68.0f, 50.0f, 38.0f, 170.0f, 8200.0f, 40.0f, 1, 115.0f, 0.95f));

        factoryPresets.push_back(makeFactory(
            7 /* Nonlin */, "复古人声", "主唱与和声",
            "复古人声 - 门限 Nonlin：参考 80s 流行/合成器波人声；0.48 s 平台残响在句间干脆截断，空间感厚实却不拖尾。",
            24.0f, 32.0f, 0, redemption::dsp::computeDecaySecForNonlinGate(0.48f),
            55.0f, 45.0f, 32.0f, 180.0f, 8000.0f, 20.0f, 2, 108.0f));

        // --- 鼓组与打击 (4) ---
        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "弹性军鼓", "鼓组与打击",
            "弹性军鼓 - 板式 Plate：参考流行摇滚军鼓短板；12 ms 预延迟护住鼓皮瞬态，1.15 s 紧凑收尾不抢下一拍。",
            22.0f, 12.0f, 0, 1.15f, 40.0f, 35.0f, 20.0f, 140.0f, 11000.0f, 0.0f, 0, 95.0f, 0.75f));

        factoryPresets.push_back(makeFactory(
            1 /* Room */, "鼓组总线", "鼓组与打击",
            "鼓组总线 - 房间 Room：参考录音棚鼓房环境麦；6 ms 贴身早期反射 + 0.65 s 干脆收尾 + 85% 居中聚拢，把整套鼓粘成一体。",
            18.0f, 6.0f, 0, 0.65f, 42.0f, 36.0f, 16.0f, 110.0f, 12000.0f, 0.0f, 0, 85.0f, 0.70f));

        factoryPresets.push_back(makeFactory(
            7 /* Nonlin */, "80s 军鼓", "鼓组与打击",
            "80s 军鼓 - 门限 Nonlin：经典 AMS RMX16 / Phil Collins 门限军鼓；0.38 s 致密平台在下一拍前 15 ms 陡峭截断，拳拳到肉。",
            34.0f, 8.0f, 0, redemption::dsp::computeDecaySecForNonlinGate(0.38f),
            58.0f, 32.0f, 24.0f, 130.0f, 11500.0f, 0.0f, 2, 110.0f));

        factoryPresets.push_back(makeFactory(
            7 /* Nonlin */, "紧凑鼓组", "鼓组与打击",
            "紧凑鼓组 - 门限 Nonlin：0.22 s 超短平台扩展鼓组冲击力与宽度，零尾音拖泥带水，适合快节奏电子与流行鼓组。",
            20.0f, 4.0f, 0, redemption::dsp::computeDecaySecForNonlinGate(0.22f),
            45.0f, 40.0f, 15.0f, 120.0f, 12500.0f, 0.0f, 0, 95.0f));

        // --- 合成器与键盘 (4) ---
        factoryPresets.push_back(makeFactory(
            1 /* Room */, "原声乐器", "合成器与键盘",
            "原声乐器 - 房间 Room：适合钢琴、电钢与木吉他；14 ms 预延迟 + 0.95 s 温暖吸收，为干涩音源补上自然录棚空间。",
            22.0f, 14.0f, 0, 0.95f, 52.0f, 48.0f, 22.0f, 95.0f, 10500.0f, 0.0f, 1, 96.0f, 1.10f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "80s 合成器", "合成器与键盘",
            "80s 合成器 - 板式 Plate：参考 Synthwave 复古数字板；1/16 节拍预延迟贴合律动，复古染色柔化 7 kHz 以上，55% 调制微合唱感。",
            38.0f, 20.0f, 3 /* 1/16 */, 2.80f, 65.0f, 55.0f, 55.0f, 120.0f, 7000.0f, 15.0f, 2, 115.0f, 1.00f));

        factoryPresets.push_back(makeFactory(
            4 /* Cathedral */, "弦乐钢琴", "合成器与键盘",
            "弦乐钢琴 - 教堂 Cathedral：适合弦乐、电影钢琴与管风琴；5.2 s 石质长残响 + 1.35x 低频延伸 + 125% 宽声场。",
            42.0f, 50.0f, 0, 5.20f, 82.0f, 58.0f, 42.0f, 110.0f, 7500.0f, 20.0f, 1, 125.0f, 1.35f));

        factoryPresets.push_back(makeFactory(
            6 /* Shimmer */, "双声部铺底", "合成器与键盘",
            "双声部铺底 - 仙气 Shimmer：L/R 独立 +12st ±7c 微失谐八度圣光；6.2 s 绵长尾音 + 45% 仙气比例，电钢/吉他瞬间变管弦云。",
            46.0f, 45.0f, 0, 6.20f, 84.0f, 34.0f, 48.0f, 130.0f, 11500.0f, 20.0f, 1, 130.0f, 1.10f, 45.0f, 2 /* Dual */));

        // --- 氛围与特色 (4) ---
        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "氛围铺底", "氛围与特色",
            "氛围铺底 - 板式 Plate：适合 Emo / 段落衔接铺底；6.5 s 长尾 + 88% 大空间 + 60 ms 预延迟，配合一键冻结可定格成氛围 Pad。",
            52.0f, 60.0f, 0, 6.50f, 88.0f, 30.0f, 48.0f, 110.0f, 12000.0f, 25.0f, 1, 120.0f, 1.25f));

        factoryPresets.push_back(makeFactory(
            5 /* Space */, "环境铺底", "氛围与特色",
            "环境铺底 - 深空 Space：四级 Hadamard 超密扩散；8.5 s 无边界绵延尾音 + 135% 环绕宽度，适合 Dream-Pop / Ambient。",
            58.0f, 65.0f, 0, 8.50f, 92.0f, 28.0f, 55.0f, 100.0f, 14000.0f, 20.0f, 0, 135.0f, 1.20f));

        factoryPresets.push_back(makeFactory(
            6 /* Shimmer */, "高八度铺底", "氛围与特色",
            "高八度铺底 - 仙气 Shimmer：经典 Brian Eno / ValhallaShimmer 高八度 (+12st) 环路移调；50% 仙气 + 9 kHz 护耳低通，空灵不刺耳。",
            50.0f, 55.0f, 0, 5.80f, 85.0f, 32.0f, 45.0f, 140.0f, 12000.0f, 25.0f, 0, 128.0f, 1.00f, 50.0f, 0 /* +12st */));

        factoryPresets.push_back(makeFactory(
            6 /* Shimmer */, "五度铺底", "氛围与特色",
            "五度铺底 - 仙气 Shimmer：+7st 纯五度环路移调；比高八度更温润梦幻、带电影配乐和声张力，适合合成器与间奏铺底。",
            44.0f, 40.0f, 0, 4.60f, 78.0f, 40.0f, 40.0f, 130.0f, 10500.0f, 20.0f, 1, 122.0f, 1.05f, 40.0f, 1 /* +7st */));

        // --- 发送轨通用 (1) ---
        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "人声发送轨", "发送轨通用",
            "人声发送轨 - 板式 Plate：标准 Ableton Return 轨配置；100% 全湿输出 + Abbey Road 式 150 Hz–10 kHz 滤波，挂发送轨直接推 Send。",
            100.0f, 25.0f, 0, 2.20f, 55.0f, 40.0f, 25.0f, 150.0f, 10000.0f, 0.0f, 0, 100.0f, 0.85f));
    }

    std::vector<PresetData> factoryPresets;
};

} // namespace redemption::presets
