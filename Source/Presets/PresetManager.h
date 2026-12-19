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
    juce::String category;    // Use-case category (8 categories x 8 presets = 64 factory + 用户预设)
    juce::String description; // Evidence-based Chinese mixing / acoustic rationale shown in tooltip bar
    bool isFactory = false;
    juce::File sourceFile;
    std::map<std::string, float> params; // Denormalized values keyed by Param ID (never includes mix_lock or bypass)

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

[[nodiscard]] inline juce::String formatDurationForMenu(float sec, bool isNonlin)
{
    if (isNonlin || sec < 1.0f)
        return juce::String(sec, 2) + "s";
    return juce::String(sec, sec >= 10.0f ? 0 : 1) + "s";
}

[[nodiscard]] inline juce::String formatPresetMenuLabel(const PresetData& p)
{
    const juce::String modeBadge = getModeBilingualBadge(p.getModeIndex());
    const bool isNonlin = (p.getModeIndex() == static_cast<int>(redemption::dsp::ReverbMode::Nonlin));
    const juce::String decayStr = formatDurationForMenu(p.getDisplayDurationSec(), isNonlin);
    return p.name + " - " + modeBadge + juce::String::fromUTF8(" · ") + decayStr;
}

[[nodiscard]] inline juce::String formatPresetMenuTwoColumn(const PresetData& p)
{
    const juce::String modeBadge = getModeBilingualBadge(p.getModeIndex());
    const bool isNonlin = (p.getModeIndex() == static_cast<int>(redemption::dsp::ReverbMode::Nonlin));
    const juce::String decayStr = formatDurationForMenu(p.getDisplayDurationSec(), isNonlin);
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
            juce::String::fromUTF8("流行人声"),
            juce::String::fromUTF8("电子人声与切片"),
            juce::String::fromUTF8("鼓组与打击"),
            juce::String::fromUTF8("吉他与弦乐"),
            juce::String::fromUTF8("钢琴与键盘"),
            juce::String::fromUTF8("电子合成器"),
            juce::String::fromUTF8("氛围与转场"),
            juce::String::fromUTF8("发送轨专用")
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
            if (key == "mix_lock" || key == "freeze" || key == kBypassParamId)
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
            if (k == "mix_lock" || k == "freeze" || k == kBypassParamId)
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
    // Slope indices: 0 = 12 dB/oct, 1 = 24 dB/oct, 2 = 36 dB/oct
    // Sync indices : 0 = 自由, 1 = 1/64, 2 = 1/32, 3 = 1/16, 4 = 1/16D, 5 = 1/8T, 6 = 1/8, 7 = 1/8D, 8 = 1/4
    // Color indices: 0 = 清澈现代, 1 = 温暖模拟, 2 = 复古颗粒
    static PresetData makeFactory(int modeIdx, const char* utf8Name, const char* utf8Category, const char* utf8Desc,
                                  float mixPct, float preDelayMs, int preDelaySync,
                                  float decaySec, float sizePct, float dampPct, float modPct,
                                  float lowCutHz, int lowSlopeIdx, float highCutHz, int highSlopeIdx,
                                  float duckPct, int colorMode,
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
            { kLowCutSlopeParamId,   static_cast<float>(lowSlopeIdx) },
            { kHighCutHzParamId,     highCutHz },
            { kHighCutSlopeParamId,  static_cast<float>(highSlopeIdx) },
            { kDuckingParamId,       duckPct },
            { kColorModeParamId,     static_cast<float>(colorMode) },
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
        factoryPresets.reserve(64);
        // 64 evidence-based factory presets: 8 track/genre categories x 8 presets each,
        // spanning Pop, Electronic/EDM, Acoustic/Band, Ambient/Transitions, & 100%-Wet Return Buses.
        // Every parameter is grounded in studio mixing & acoustic principles documented in `description`.

        // ==================== 1. 流行人声 (8) ====================
        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "贴耳主唱", "流行人声",
            "参考 EMT 140 流行人声板：28ms 留白避开辅音咬字，180Hz/24dB 低切清理胸腔浑浊，0.80x 收紧低频尾音，35% 闪避保持主唱靠前。",
            22.0f, 28.0f, 0, 2.10f, 55.0f, 42.0f, 28.0f, 180.0f, 1, 9000.0f, 0, 35.0f, 1, 100.0f, 0.80f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "抒情副歌", "流行人声",
            "参考华语抒情副歌长板：48ms 预延迟拉开纵深，7.5kHz 高切压低人声齿音，45% 闪避让唱歌时干净、句尾自然涌出 3.4 秒尾音。",
            30.0f, 48.0f, 0, 3.40f, 72.0f, 52.0f, 34.0f, 200.0f, 1, 7500.0f, 0, 45.0f, 1, 102.0f, 0.85f));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "温暖节奏蓝调", "流行人声",
            "参考 Abbey Road 混响室：1.6 秒温暖致密中频 + 1.12x 低频包裹感，92% 略收窄宽度让 R&B / Neo-Soul 人声亲密厚实。",
            24.0f, 22.0f, 0, 1.60f, 52.0f, 50.0f, 24.0f, 160.0f, 0, 8200.0f, 0, 25.0f, 1, 92.0f, 1.12f));

        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "华丽大厅主唱", "流行人声",
            "参考 Lexicon 480L 音乐厅人声：42ms 留白 + 116% 立体声环绕，190Hz/24dB 低切防止大空间发糊，42% 闪避兼顾大气与清晰度。",
            28.0f, 42.0f, 0, 2.90f, 68.0f, 48.0f, 36.0f, 190.0f, 1, 8500.0f, 0, 42.0f, 0, 116.0f, 0.90f));

        factoryPresets.push_back(makeFactory(
            1 /* Room */, "说唱紧凑贴面", "流行人声",
            "说唱/快嘴人声棚内空气感：0.55 秒短尾绝不粘连十六分音符，220Hz/24dB 陡切低频、82% 居中凝聚，只添立体感不抢节奏。",
            14.0f, 10.0f, 0, 0.55f, 38.0f, 40.0f, 14.0f, 220.0f, 1, 7000.0f, 0, 30.0f, 0, 82.0f, 0.60f));

        factoryPresets.push_back(makeFactory(
            1 /* Room */, "清透女声空气", "流行人声",
            "民谣/独立流行女声气声氛围：28% 轻阻尼与 12kHz 高切保留清亮空气感，240Hz/24dB 低切去鼻音浑浊，1.15 秒自然收尾。",
            18.0f, 18.0f, 0, 1.15f, 48.0f, 28.0f, 22.0f, 240.0f, 1, 12000.0f, 0, 22.0f, 0, 106.0f, 0.72f));

        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "宽广和声包裹", "流行人声",
            "和声退居主唱后方技巧：12ms 短留白把和声推向纵深，6.8kHz/24dB 切暗让出主唱明亮度，135% 宽声场从两侧托起主唱。",
            44.0f, 12.0f, 0, 3.60f, 76.0f, 56.0f, 44.0f, 240.0f, 1, 6800.0f, 1, 15.0f, 1, 135.0f, 0.80f));

        factoryPresets.push_back(makeFactory(
            7 /* Nonlin */, "复古门限人声", "流行人声",
            "参考 80s 流行/城市流行门限人声：0.48 秒密集平台在句间干脆切断，搭配复古染色与 200Hz/24dB 低切，空间丰满却毫不拖尾。",
            22.0f, 32.0f, 0, redemption::dsp::computeDecaySecForNonlinGate(0.48f),
            55.0f, 45.0f, 30.0f, 200.0f, 1, 7800.0f, 0, 20.0f, 2, 108.0f, 1.00f));

        // ==================== 2. 电子人声与切片 (8) ====================
        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "电音副歌大场", "电子人声与切片",
            "EDM 主歌转副歌宽阔大场：55ms 留白 + 58% 强闪避让干声刺穿密集电音配器，260Hz/24dB 高位低切彻底避让底鼓与贝斯。",
            34.0f, 55.0f, 0, 3.80f, 78.0f, 36.0f, 42.0f, 260.0f, 1, 10500.0f, 0, 58.0f, 0, 126.0f, 0.65f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "闪亮高频人声", "电子人声与切片",
            "现代电子流行 / Hyperpop 亮泽金属板：1/32 紧凑节拍预延迟贴合舞曲律动，24% 低阻尼 + 13kHz 留亮打造通透玻璃光泽。",
            26.0f, 20.0f, 2 /* 1/32 */, 2.40f, 62.0f, 24.0f, 38.0f, 280.0f, 1, 13000.0f, 0, 48.0f, 0, 106.0f, 0.62f));

        factoryPresets.push_back(makeFactory(
            1 /* Room */, "人声切片律动", "电子人声与切片",
            "Future Bass / Tropical House 人声切片：1/32 节拍留白形成利落律动弹跳，0.95 秒短空间绝不把密集切片糊成一片。",
            28.0f, 20.0f, 2 /* 1/32 */, 0.95f, 50.0f, 32.0f, 26.0f, 250.0f, 1, 11000.0f, 0, 32.0f, 0, 120.0f, 0.65f));

        factoryPresets.push_back(makeFactory(
            6 /* Shimmer */, "仙气人声拖尾", "电子人声与切片",
            "旋律电音间奏八度拖尾：5.2 秒长尾 + 38% 高八度泛音 + 52% 强闪避，保证发声字字清晰、句尾瞬间绽放升腾的空灵高音尾韵。",
            36.0f, 50.0f, 0, 5.20f, 82.0f, 34.0f, 46.0f, 260.0f, 1, 10500.0f, 0, 52.0f, 0, 124.0f, 0.78f, 38.0f, 0 /* +12st */));

        factoryPresets.push_back(makeFactory(
            5 /* Space */, "深空人声铺底", "电子人声与切片",
            "Chillout / 旋律 Techno 人声氛围化：1/16 节拍预延迟 + 7.5 秒无边声云 + 126% 环绕宽度，把单句人声延展成整段空间织体。",
            52.0f, 30.0f, 3 /* 1/16 */, 7.50f, 90.0f, 42.0f, 54.0f, 220.0f, 1, 9000.0f, 0, 35.0f, 0, 126.0f, 0.85f));

        factoryPresets.push_back(makeFactory(
            4 /* Cathedral */, "暗黑人声圣堂", "电子人声与切片",
            "Dark Pop / Trap / Emo-Rap 暗黑穹顶：6.5kHz/24dB 陡切高频并拉高 62% 阻尼，保留深邃冷峻的大空间压迫感而毫无刺耳毛刺。",
            38.0f, 45.0f, 0, 4.80f, 84.0f, 62.0f, 40.0f, 240.0f, 1, 6500.0f, 1, 40.0f, 1, 122.0f, 0.90f));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "复古合成器人声", "电子人声与切片",
            "Synthwave 复古人声混响室：1/32 节拍对齐避免回声脱节 + 48% 复古合唱调制 + 复古染色与 7.2kHz 柔切，还原 80 年代模拟质感。",
            28.0f, 20.0f, 2 /* 1/32 */, 2.20f, 60.0f, 54.0f, 48.0f, 180.0f, 1, 7200.0f, 0, 28.0f, 2, 112.0f, 0.95f));

        factoryPresets.push_back(makeFactory(
            7 /* Nonlin */, "短促人声截断", "电子人声与切片",
            "House / Techno 人声点缀短切：1/64 留白 + 0.20 秒短门限（128 BPM 下合计约 225ms，紧贴半拍前切断），绝不糊住反拍开镲。",
            26.0f, 15.0f, 1 /* 1/64 */, redemption::dsp::computeDecaySecForNonlinGate(0.20f),
            48.0f, 38.0f, 20.0f, 240.0f, 1, 9500.0f, 0, 18.0f, 0, 112.0f, 1.00f));

        // ==================== 3. 鼓组与打击 (8) ====================
        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "流行弹性军鼓", "鼓组与打击",
            "经典流行摇滚军鼓短板：14ms 预延迟护住鼓槌瞬态冲击，1.15 秒紧致收尾并在 150Hz/24dB 切净低频，绝不干扰下一拍底鼓。",
            22.0f, 14.0f, 0, 1.15f, 42.0f, 34.0f, 20.0f, 150.0f, 1, 11000.0f, 0, 0.0f, 0, 96.0f, 0.72f));

        factoryPresets.push_back(makeFactory(
            1 /* Room */, "录音棚鼓房", "鼓组与打击",
            "参考真实录棚鼓组环境麦：6ms 哈斯融合窗把底鼓军鼓通鼓粘成同一房间，0.65 秒干脆衰减 + 86% 居中聚拢保持鼓组拳拳有力。",
            18.0f, 6.0f, 0, 0.65f, 42.0f, 36.0f, 14.0f, 120.0f, 0, 11500.0f, 0, 0.0f, 1, 86.0f, 0.70f));

        factoryPresets.push_back(makeFactory(
            7 /* Nonlin */, "80s 爆发军鼓", "鼓组与打击",
            "致敬 AMS RMX16 / Phil Collins 门限军鼓：8ms 留出鼓皮裂响，0.38 秒固定能量平台后以 15ms 陡峭斜坡切断，极具复古爆发力。",
            34.0f, 8.0f, 0, redemption::dsp::computeDecaySecForNonlinGate(0.38f),
            58.0f, 32.0f, 22.0f, 140.0f, 1, 11500.0f, 0, 0.0f, 2, 110.0f, 1.00f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "电音拍手宽板", "鼓组与打击",
            "House / EDM 拍手与叠加军鼓：1/32 节拍留白 + 240Hz/24dB 彻底清掉低频，106% 宽立体声把拍手横向撑开且保持单声道安全。",
            28.0f, 12.0f, 2 /* 1/32 */, 1.45f, 54.0f, 28.0f, 26.0f, 240.0f, 1, 12500.0f, 0, 18.0f, 0, 106.0f, 0.60f));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "浑厚灵魂军鼓", "鼓组与打击",
            "Neo-Soul / Indie 温暖木质军鼓：1.50 秒混响室中频体量 + 8.8kHz 柔切去尖锐，130Hz/12dB 保留军鼓下胸腔厚度。",
            26.0f, 15.0f, 0, 1.50f, 52.0f, 48.0f, 18.0f, 130.0f, 0, 8800.0f, 0, 0.0f, 1, 96.0f, 0.88f));

        factoryPresets.push_back(makeFactory(
            7 /* Nonlin */, "紧凑电子打击", "鼓组与打击",
            "Techno / DnB / Trap 打击乐增宽：0.22 秒超短平台只放大瞬态体量与宽度、零尾音拖尾，适合高速拍点与碎拍打击乐。",
            20.0f, 4.0f, 0, redemption::dsp::computeDecaySecForNonlinGate(0.22f),
            44.0f, 38.0f, 14.0f, 220.0f, 1, 12000.0f, 0, 0.0f, 0, 104.0f, 1.00f));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "科技舞曲滚雷", "鼓组与打击",
            "柏林 Techno 底鼓滚雷：1/16 反拍留白 + 45Hz/24dB 与 1.5kHz/36dB 带通 + 92% 阻尼 + 0% 单声道护低频 + 45% 闪避（亦推荐 100% 全湿并联发送以无损保底鼓瞬态）。",
            24.0f, 20.0f, 3 /* 1/16 */, 0.75f, 48.0f, 92.0f, 12.0f, 45.0f, 1, 1500.0f, 2, 45.0f, 1, 0.0f, 1.45f));

        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "宏大通鼓大厅", "鼓组与打击",
            "流行摇滚/电影感通鼓与大鼓：110Hz/12dB 缓切 + 1.15x 低频延伸保留鼓腔震撼体量，2.35 秒音乐厅纵深托出过门张力。",
            30.0f, 18.0f, 0, 2.35f, 68.0f, 46.0f, 22.0f, 110.0f, 0, 9500.0f, 0, 0.0f, 1, 114.0f, 1.15f));

        // ==================== 4. 吉他与弦乐 (8) ====================
        factoryPresets.push_back(makeFactory(
            1 /* Room */, "木吉他自然录棚", "吉他与弦乐",
            "近距录制的干涩木吉他救星：14ms 保留拨片颗粒感，0.95 秒温暖录棚房间 + 110Hz/12dB 缓切保留木箱共鸣。",
            20.0f, 14.0f, 0, 0.95f, 48.0f, 44.0f, 20.0f, 110.0f, 0, 10000.0f, 0, 0.0f, 1, 96.0f, 1.05f));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "指弹木吉他温暖", "吉他与弦乐",
            "独奏指弹木吉他专用：24ms 留白护住指弹拨弦细节，1.85 秒温润混响室 + 1.12x 低频暖意让单把吉他撑满整个声场。",
            26.0f, 24.0f, 0, 1.85f, 56.0f, 50.0f, 26.0f, 120.0f, 0, 8500.0f, 0, 10.0f, 1, 108.0f, 1.12f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "流行清音电吉他", "吉他与弦乐",
            "流行 / R&B 分解和弦与清音扫弦：1.90 秒顺滑金属板 + 32% 温和调制带来丝绒流动感，160Hz/12dB 保持中低频清爽。",
            24.0f, 20.0f, 0, 1.90f, 54.0f, 40.0f, 32.0f, 160.0f, 0, 8500.0f, 0, 15.0f, 1, 106.0f, 0.85f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "独立摇滚紧致板", "吉他与弦乐",
            "Indie / 蓝调复古吉他箱头味：38% 紧凑尺寸 + 复古染色 + 7.5kHz 模拟箱体高切 + 90% 聚焦宽度，模拟老式紧凑金属残响。",
            22.0f, 10.0f, 0, 1.25f, 38.0f, 32.0f, 24.0f, 180.0f, 1, 7500.0f, 0, 0.0f, 2, 90.0f, 0.72f));

        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "电吉他独奏大厅", "吉他与弦乐",
            "摇滚/流行失真电吉他 Solo：7.2kHz 高切抹去失真高频毛刺，36ms 留白 + 32% 闪避让速弹音符粒粒分明、长音延展大气。",
            28.0f, 36.0f, 0, 2.60f, 66.0f, 46.0f, 30.0f, 180.0f, 1, 7200.0f, 0, 32.0f, 1, 116.0f, 0.85f));

        factoryPresets.push_back(makeFactory(
            5 /* Space */, "后摇自赏吉他墙", "吉他与弦乐",
            "Post-Rock / Shoegaze 音墙织体：56% 高干湿比 + 7.8 秒辽阔声云 + 56% 梦幻调制，单音拨弦即可叠出翻涌的立体声浪。",
            56.0f, 25.0f, 0, 7.80f, 88.0f, 38.0f, 56.0f, 150.0f, 1, 9500.0f, 0, 18.0f, 1, 126.0f, 1.08f));

        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "弦乐管弦音乐厅", "吉他与弦乐",
            "参考交响音乐厅声学（Sabine 吸收规律）：90Hz/12dB 保留大提琴温暖基频，1.25x 低频自然绵长，3.4 秒厅堂融合弦乐群奏。",
            36.0f, 30.0f, 0, 3.40f, 78.0f, 52.0f, 28.0f, 90.0f, 0, 9000.0f, 0, 0.0f, 0, 122.0f, 1.25f));

        factoryPresets.push_back(makeFactory(
            4 /* Cathedral */, "弦乐圣堂穹顶", "吉他与弦乐",
            "电影史诗弦乐与铜管群奏：5.6 秒石质大穹顶 + 58% 石墙高频吸收 + 1.38x 厚重低频烘托，呈现宏阔庄严的影院纵深。",
            42.0f, 48.0f, 0, 5.60f, 86.0f, 58.0f, 36.0f, 95.0f, 0, 7800.0f, 0, 0.0f, 1, 128.0f, 1.38f));

        // ==================== 5. 钢琴与键盘 (8) ====================
        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "三角钢琴音乐厅", "钢琴与键盘",
            "经典独奏与室内乐三角钢琴：28ms 护住琴槌击弦清晰度，90Hz/12dB 保留左手低音区共鸣，2.8 秒清澈大厅自然辉煌。",
            28.0f, 28.0f, 0, 2.80f, 72.0f, 46.0f, 24.0f, 90.0f, 0, 10000.0f, 0, 0.0f, 0, 114.0f, 1.18f));

        factoryPresets.push_back(makeFactory(
            1 /* Room */, "立式钢琴木质房", "钢琴与键盘",
            "毛毡立式钢琴 / 卧室独立流行：0.90 秒紧致木房 + 54% 高频吸收 + 7.8kHz 柔切，还原贴耳温暖的私人房间听感。",
            20.0f, 12.0f, 0, 0.90f, 46.0f, 54.0f, 16.0f, 100.0f, 0, 7800.0f, 0, 0.0f, 1, 92.0f, 1.08f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "流行抒情钢琴", "钢琴与键盘",
            "流行编曲伴奏钢琴：140Hz/24dB 切清左手低频给贝斯让路，22% 轻闪避让柱式和弦清晰利落、不与主唱中频打架。",
            26.0f, 34.0f, 0, 2.50f, 60.0f, 44.0f, 28.0f, 140.0f, 1, 9000.0f, 0, 22.0f, 1, 104.0f, 0.88f));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "电钢和弦包裹", "钢琴与键盘",
            "Rhodes / Wurlitzer 灵魂乐电钢：28ms 顺滑留白贴合慢速和弦 + 1.9 秒温暖混响室 + 36% 微调制，把干燥电钢融成绵软包裹感。",
            30.0f, 28.0f, 0, 1.90f, 58.0f, 54.0f, 36.0f, 130.0f, 0, 8000.0f, 0, 12.0f, 1, 110.0f, 1.12f));

        factoryPresets.push_back(makeFactory(
            4 /* Cathedral */, "电影暗色钢琴", "钢琴与键盘",
            "配乐独奏深沉钢琴：5.2 秒石质大空间 + 62% 阻尼与 7kHz 柔切营造低沉呼吸感，1.35x 低频余韵增强情绪重量。",
            40.0f, 46.0f, 0, 5.20f, 84.0f, 62.0f, 40.0f, 95.0f, 0, 7000.0f, 0, 15.0f, 1, 124.0f, 1.35f));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "复古低保真键盘", "钢琴与键盘",
            "Lo-Fi Hip-Hop / Chillwave 磁带旧键盘：5.5kHz/24dB 陡切模拟老磁带暗感 + 52% 晃动调制 + 复古颗粒染色，氛围瞬间拉满。",
            32.0f, 16.0f, 0, 1.70f, 50.0f, 66.0f, 52.0f, 180.0f, 1, 5500.0f, 1, 0.0f, 2, 100.0f, 0.90f));

        factoryPresets.push_back(makeFactory(
            4 /* Cathedral */, "管风琴宏大圣堂", "钢琴与键盘",
            "管风琴 / 合唱垫音教堂声学：低至 75Hz/12dB 完整保留低音管踏板，6.4 秒残响与 1.45x 低频延伸还原欧洲大教堂空间感。",
            46.0f, 55.0f, 0, 6.40f, 90.0f, 52.0f, 32.0f, 75.0f, 0, 8500.0f, 0, 0.0f, 1, 130.0f, 1.45f));

        factoryPresets.push_back(makeFactory(
            6 /* Shimmer */, "电钢八度云层", "钢琴与键盘",
            "双声部 (±7音分微失谐) 八度仙气：5.8 秒长尾 + 42% 仙气比例 + 124% 宽声场，轻轻弹下电钢或键盘和弦即可化作宽广梦幻的管弦声云。",
            44.0f, 42.0f, 0, 5.80f, 82.0f, 36.0f, 48.0f, 150.0f, 1, 11000.0f, 0, 20.0f, 1, 124.0f, 1.05f, 42.0f, 2 /* Dual */));

        // ==================== 6. 电子合成器 (8) ====================
        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "未来贝斯大场", "电子合成器",
            "Future Bass / 旋律电音锯齿波和弦：62% 强闪避 + 260Hz/24dB 切净低频，让 Drop 切分冲击锋利无比、休止瞬间巨型大厅炸裂铺满。",
            34.0f, 35.0f, 0, 3.40f, 76.0f, 34.0f, 36.0f, 260.0f, 1, 11500.0f, 0, 62.0f, 0, 128.0f, 0.58f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "合成器波复古板", "电子合成器",
            "Synthwave 80s 模拟复音合成器与铜管：1/16 节拍预延迟 + 54% 浓郁合唱调制 + 复古染色与 7.2kHz 柔切，精准还原霓虹复古味。",
            36.0f, 20.0f, 3 /* 1/16 */, 2.80f, 66.0f, 54.0f, 54.0f, 160.0f, 1, 7200.0f, 0, 18.0f, 2, 106.0f, 0.92f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "弹拨音色律动", "电子合成器",
            "Progressive House / Trance 弹拨 Pluck：1/32 紧凑节拍留白紧咬律动不脱节，240Hz/24dB 低切 + 30% 闪避保持颗粒清晰。",
            28.0f, 20.0f, 2 /* 1/32 */, 1.65f, 54.0f, 30.0f, 28.0f, 240.0f, 1, 12000.0f, 0, 30.0f, 0, 106.0f, 0.65f));

        factoryPresets.push_back(makeFactory(
            1 /* Room */, "琶音器紧致空间", "电子合成器",
            "高速十六分音符电子琶音：1/32 留白 + 0.85 秒紧凑清澈房间 + 0.60x 收紧低频，为快速滚奏加上立体光泽而绝不粘连。",
            24.0f, 12.0f, 2 /* 1/32 */, 0.85f, 44.0f, 36.0f, 22.0f, 260.0f, 1, 10500.0f, 0, 25.0f, 0, 118.0f, 0.60f));

        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "主音合成器大厅", "电子合成器",
            "EDM / 电子流行 Lead 主音旋律：38ms 预延迟 + 48% 智能闪避保住锯齿波/方波主音锋利度，长音落拍立刻撑开 124% 宽场尾音。",
            30.0f, 38.0f, 0, 2.60f, 68.0f, 38.0f, 32.0f, 220.0f, 1, 10500.0f, 0, 48.0f, 0, 124.0f, 0.72f));

        factoryPresets.push_back(makeFactory(
            1 /* Room */, "浩室暗房和弦", "电子合成器",
            "Deep House / UK Garage 暗色地下俱乐部和弦：1/32 短留白贴合短促 Stab 和弦 + 6.2kHz/24dB 陡峭暗切 + 62% 阻尼，紧致深邃。",
            26.0f, 20.0f, 2 /* 1/32 */, 1.10f, 50.0f, 62.0f, 24.0f, 220.0f, 1, 6200.0f, 1, 24.0f, 1, 108.0f, 0.70f));

        factoryPresets.push_back(makeFactory(
            6 /* Shimmer */, "迷幻电音高八度", "电子合成器",
            "Trance / 史诗电音间奏高八度铺垫：1/16 紧凑节拍预延迟 + 5.4 秒长尾 + 48% 高八度泛音 + 280Hz/24dB 低切 + 45% 闪避，直推云端。",
            42.0f, 30.0f, 3 /* 1/16 */, 5.40f, 84.0f, 28.0f, 44.0f, 280.0f, 1, 12500.0f, 0, 45.0f, 0, 124.0f, 0.72f, 48.0f, 0 /* +12st */));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "贝斯高频空间层", "电子合成器",
            "Reese / 中频合成贝斯立体声增宽技法：380Hz/36dB 砖墙低切 + 0.45x 低频倍率，确保超低音 100% 干净单声道，只给中高频添宽阔空间。",
            20.0f, 18.0f, 0, 1.35f, 52.0f, 42.0f, 26.0f, 380.0f, 2, 8500.0f, 0, 35.0f, 0, 116.0f, 0.45f));

        // ==================== 7. 氛围与转场 (8) ====================
        factoryPresets.push_back(makeFactory(
            6 /* Shimmer */, "极光八度云层", "氛围与转场",
            "致敬 Brian Eno 环境音乐经典八度仙气：6.5 秒长尾 + 52% 高八度泛音 + 内置 9kHz 护耳防啸叫，打造空灵澄澈的圣光铺底。",
            52.0f, 55.0f, 0, 6.50f, 88.0f, 30.0f, 46.0f, 160.0f, 1, 12000.0f, 0, 22.0f, 0, 124.0f, 0.95f, 52.0f, 0 /* +12st */));

        factoryPresets.push_back(makeFactory(
            6 /* Shimmer */, "梦幻纯五度圣光", "氛围与转场",
            "+7 半音纯五度环路泛音：4.8 秒长尾 + 40% 纯五度泛音，比高八度更温润神秘、自带电影配乐和声张力，适合长音铺底与梦幻段落。",
            44.0f, 40.0f, 0, 4.80f, 80.0f, 40.0f, 42.0f, 150.0f, 1, 10000.0f, 0, 18.0f, 1, 122.0f, 1.05f, 40.0f, 1 /* +7st */));

        factoryPresets.push_back(makeFactory(
            5 /* Space */, "无垠深空铺底", "氛围与转场",
            "Dream-Pop / Ambient 无边界声云：9.5 秒绵长尾音 + 94% 宏大空间尺寸 + 126% 宽广声场，弱化墙面反射感，适合营造失重悬浮感。",
            60.0f, 65.0f, 0, 9.50f, 94.0f, 28.0f, 58.0f, 120.0f, 0, 13500.0f, 0, 18.0f, 0, 126.0f, 1.15f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "情绪长尾铺底", "氛围与转场",
            "Emo / 另类流行段落铺底长板：6.5 秒密集丝滑金属尾音 + 60ms 留白 + 200Hz/24dB 低切清理低频淤积 + 25% 轻闪避，柔和包裹人声吉他。",
            50.0f, 60.0f, 0, 6.50f, 88.0f, 32.0f, 48.0f, 200.0f, 1, 11500.0f, 0, 25.0f, 1, 106.0f, 1.18f));

        factoryPresets.push_back(makeFactory(
            4 /* Cathedral */, "副歌前推浪过门", "氛围与转场",
            "流行与电音副歌前自动化推浪：9.5 秒巨型圣堂 + 1.35x 低频洪流 + 132% 环绕宽度，配合干湿比自动化拉升制造爆发前张力。",
            58.0f, 50.0f, 0, 9.50f, 94.0f, 44.0f, 48.0f, 140.0f, 1, 9500.0f, 0, 15.0f, 1, 132.0f, 1.35f));

        factoryPresets.push_back(makeFactory(
            5 /* Space */, "深渊暗黑无人机", "氛围与转场",
            "赛博朋克/科幻氛围暗黑底噪织体：14 秒超长暗空 + 4.2kHz/24dB 陡峭高切 + 76% 阻尼 + 复古染色，单音即可生成电影低鸣氛围。",
            68.0f, 40.0f, 0, 14.00f, 98.0f, 76.0f, 62.0f, 85.0f, 0, 4200.0f, 1, 0.0f, 2, 126.0f, 1.40f));

        factoryPresets.push_back(makeFactory(
            7 /* Nonlin */, "转场冲击门限", "氛围与转场",
            "电音 Drop 前或预告片转场冲击波：0.85 秒致密平推墙体到期后 15ms 陡峭切断为绝对静音，112% 宽场极具戏剧冲击反差。",
            48.0f, 10.0f, 0, redemption::dsp::computeDecaySecForNonlinGate(0.85f),
            76.0f, 34.0f, 30.0f, 160.0f, 1, 11000.0f, 0, 0.0f, 0, 112.0f, 1.00f));

        factoryPresets.push_back(makeFactory(
            5 /* Space */, "星际极长余韵", "氛围与转场",
            "前奏/尾奏无垠声景：1/8 节拍预延迟 + 12 秒无尽星云 + 60% 漂浮调制 + 126% 宽广环绕，给极简钢琴或合成器披上宇宙背景。",
            62.0f, 30.0f, 6 /* 1/8 */, 12.00f, 96.0f, 34.0f, 60.0f, 130.0f, 1, 12000.0f, 0, 20.0f, 0, 126.0f, 1.12f));

        // ==================== 8. 发送轨专用 (8 · 100% 全湿 · 闪避 0%) ====================
        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "流行主唱发送", "发送轨专用",
            "标准 Ableton Return 人声板式发送轨：100% 全湿 + Abbey Road 180Hz/24dB 与 9.5kHz 滤波，建议同时点亮顶栏「锁干湿」。",
            100.0f, 26.0f, 0, 2.20f, 56.0f, 40.0f, 26.0f, 180.0f, 1, 9500.0f, 0, 0.0f, 1, 102.0f, 0.82f));

        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "抒情宽场发送", "发送轨专用",
            "通用副歌主唱与旋律乐器大厅发送轨：100% 全湿 + 42ms 留白 + 3.2 秒平衡音乐厅，方便多轨道统一送入同一大空间。",
            100.0f, 42.0f, 0, 3.20f, 72.0f, 46.0f, 34.0f, 190.0f, 1, 8500.0f, 0, 0.0f, 0, 118.0f, 0.90f));

        factoryPresets.push_back(makeFactory(
            2 /* Chamber */, "温暖中频发送", "发送轨专用",
            "Abbey Road 风格中频粘合发送轨：100% 全湿 + 1.75 秒温润混响室，适合把人声、电钢、木吉他与管乐统一粘合在同一空间。",
            100.0f, 20.0f, 0, 1.75f, 54.0f, 50.0f, 24.0f, 150.0f, 0, 8200.0f, 0, 0.0f, 1, 96.0f, 1.10f));

        factoryPresets.push_back(makeFactory(
            1 /* Room */, "录音棚鼓房发送", "发送轨专用",
            "鼓组统一房间发送轨：100% 全湿 + 8ms 贴身早期反射 + 0.75 秒紧致鼓房，军鼓、通鼓与打击乐按不同发送量共享同一录棚。",
            100.0f, 8.0f, 0, 0.75f, 45.0f, 36.0f, 14.0f, 120.0f, 1, 11500.0f, 0, 0.0f, 0, 88.0f, 0.72f));

        factoryPresets.push_back(makeFactory(
            3 /* Hall */, "电子宽场发送", "发送轨专用",
            "EDM / 电子合成器专用发送轨：100% 全湿 + 260Hz/24dB 洁净低切 + 30ms 通用留白 + 124% 宽声场，多轨发送绝不弄糊低频。",
            100.0f, 30.0f, 0, 2.80f, 70.0f, 32.0f, 36.0f, 260.0f, 1, 11500.0f, 0, 0.0f, 0, 124.0f, 0.62f));

        factoryPresets.push_back(makeFactory(
            0 /* Plate */, "复古短板发送", "发送轨专用",
            "80s / Indie / Synthwave 复古短板发送轨：100% 全湿 + 1.30 秒紧凑板式 + 复古染色与 7.5kHz 滚降，一轨给全曲加上年代感。",
            100.0f, 14.0f, 0, 1.30f, 44.0f, 48.0f, 38.0f, 170.0f, 1, 7500.0f, 0, 0.0f, 2, 104.0f, 0.80f));

        factoryPresets.push_back(makeFactory(
            6 /* Shimmer */, "仙气泛音发送", "发送轨专用",
            "独立仙气特效发送轨：100% 全湿 + 5.5 秒长尾 + 46% 高八度泛音 + 240Hz/24dB 低切，句尾或高潮短暂推发送量即可点石成金。",
            100.0f, 45.0f, 0, 5.50f, 84.0f, 32.0f, 46.0f, 240.0f, 1, 11000.0f, 0, 0.0f, 0, 124.0f, 0.88f, 46.0f, 0 /* +12st */));

        factoryPresets.push_back(makeFactory(
            5 /* Space */, "深空氛围发送", "发送轨专用",
            "独立深空铺底发送轨：100% 全湿 + 8.5 秒辽阔空间 (92% 尺寸) + 126% 环绕宽度，适合给单音吉他、人声尾音或转场音效刷出辽阔氛围。",
            100.0f, 55.0f, 0, 8.50f, 92.0f, 34.0f, 54.0f, 160.0f, 1, 11500.0f, 0, 0.0f, 0, 126.0f, 1.05f));
    }

    std::vector<PresetData> factoryPresets;
};

} // namespace redemption::presets
