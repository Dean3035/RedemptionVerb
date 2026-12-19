#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "DSP/AudioGuardrails.h"
#include "PluginProcessor.h"
#include "Presets/PresetSchema.h"
#include "UI/PluginEditor.h"
#include "UI/Theme.h"
#include "UI/UiSettings.h"

namespace
{

constexpr double kPi = 3.14159265358979323846;

struct CheckResult
{
    std::string name;
    bool passed = false;
    double measured = 0.0;
    std::string threshold;
    std::string detail;
};

bool writeFloat32Wav(const juce::File& file, double sampleRate, const juce::AudioBuffer<float>& buffer)
{
    file.getParentDirectory().createDirectory();

    const std::uint16_t numChannels = static_cast<std::uint16_t>(buffer.getNumChannels());
    const std::uint32_t numFrames   = static_cast<std::uint32_t>(buffer.getNumSamples());
    const std::uint32_t sr          = static_cast<std::uint32_t>(std::lround(sampleRate));
    const std::uint16_t bitsPerSamp = 32;
    const std::uint16_t blockAlign  = static_cast<std::uint16_t>(numChannels * (bitsPerSamp / 8));
    const std::uint32_t byteRate    = sr * blockAlign;
    const std::uint32_t dataBytes   = numFrames * blockAlign;
    const std::uint32_t riffSize    = 4 + (8 + 16) + (8 + dataBytes);

    std::ofstream out(file.getFullPathName().toStdString(), std::ios::binary | std::ios::trunc);
    if (! out)
        return false;

    auto writeU16 = [&](std::uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    auto writeU32 = [&](std::uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };

    out.write("RIFF", 4);
    writeU32(riffSize);
    out.write("WAVE", 4);

    // fmt chunk (IEEE Float = 3)
    out.write("fmt ", 4);
    writeU32(16);
    writeU16(3);
    writeU16(numChannels);
    writeU32(sr);
    writeU32(byteRate);
    writeU16(blockAlign);
    writeU16(bitsPerSamp);

    // data chunk
    out.write("data", 4);
    writeU32(dataBytes);

    std::vector<float> interleaved(static_cast<size_t>(numFrames) * numChannels);
    for (std::uint32_t f = 0; f < numFrames; ++f)
    {
        for (std::uint16_t c = 0; c < numChannels; ++c)
            interleaved[static_cast<size_t>(f) * numChannels + c] = buffer.getSample(c, static_cast<int>(f));
    }
    out.write(reinterpret_cast<const char*>(interleaved.data()),
              static_cast<std::streamsize>(interleaved.size() * sizeof(float)));

    return out.good();
}

juce::AudioBuffer<float> makeSineBuffer(double sampleRate, double seconds, double freqHz, float ampLinear)
{
    const int numSamples = static_cast<int>(std::lround(sampleRate * seconds));
    juce::AudioBuffer<float> buf(2, numSamples);
    for (int i = 0; i < numSamples; ++i)
    {
        const float sL = ampLinear * static_cast<float>(std::sin(2.0 * kPi * freqHz * static_cast<double>(i) / sampleRate));
        const float sR = ampLinear * static_cast<float>(std::cos(2.0 * kPi * freqHz * static_cast<double>(i) / sampleRate));
        buf.setSample(0, i, sL);
        buf.setSample(1, i, sR);
    }
    return buf;
}

juce::AudioBuffer<float> makeImpulseBuffer(double sampleRate, double seconds, int offsetSamples = 64)
{
    const int numSamples = static_cast<int>(std::lround(sampleRate * seconds));
    juce::AudioBuffer<float> buf(2, numSamples);
    buf.clear();
    if (offsetSamples >= 0 && offsetSamples < numSamples)
    {
        buf.setSample(0, offsetSamples, 1.0f);
        buf.setSample(1, offsetSamples, 1.0f);
    }
    return buf;
}

juce::AudioBuffer<float> makePinkNoiseBuffer(double sampleRate, double seconds, double targetRmsDb, std::uint32_t seed)
{
    const int numSamples = static_cast<int>(std::lround(sampleRate * seconds));
    juce::AudioBuffer<float> buf(2, numSamples);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> dist(-1.0, 1.0);

    for (int ch = 0; ch < 2; ++ch)
    {
        // Paul Kellet 7-pole pinking filter
        double b0 = 0.0, b1 = 0.0, b2 = 0.0, b3 = 0.0, b4 = 0.0, b5 = 0.0, b6 = 0.0;
        double sumSq = 0.0;
        std::vector<double> raw(static_cast<size_t>(numSamples));

        for (int i = 0; i < numSamples; ++i)
        {
            const double white = dist(rng);
            b0 = 0.99886 * b0 + white * 0.0555179;
            b1 = 0.99332 * b1 + white * 0.0750759;
            b2 = 0.96900 * b2 + white * 0.1538520;
            b3 = 0.86650 * b3 + white * 0.3104856;
            b4 = 0.55000 * b4 + white * 0.5329522;
            b5 = -0.7616 * b5 - white * 0.0168980;
            const double pink = b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362;
            b6 = white * 0.115926;

            raw[static_cast<size_t>(i)] = pink;
            sumSq += pink * pink;
        }

        const double rms = std::sqrt(sumSq / static_cast<double>(numSamples));
        const double targetRms = std::pow(10.0, targetRmsDb / 20.0);
        const double gain = (rms > 1e-12) ? (targetRms / rms) : 0.0;

        for (int i = 0; i < numSamples; ++i)
        {
            const double scaled = std::clamp(raw[static_cast<size_t>(i)] * gain, -0.98, 0.98);
            buf.setSample(ch, i, static_cast<float>(scaled));
        }
    }
    return buf;
}

juce::AudioBuffer<float> makeVocalEnvelopeBuffer(double sampleRate, double seconds,
                                                 double activeSec, double pauseSec,
                                                 double activeRmsDb, std::uint32_t seed)
{
    const int numSamples = static_cast<int>(std::lround(sampleRate * seconds));
    juce::AudioBuffer<float> buf(2, numSamples);
    buf.clear();

    const double cycleSec = activeSec + pauseSec;
    const double fadeSec  = 0.005;
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> dist(-1.0, 1.0);

    std::vector<double> mono(static_cast<size_t>(numSamples), 0.0);
    double activeSumSq = 0.0;
    int activeCount = 0;

    for (int i = 0; i < numSamples; ++i)
    {
        const double t = static_cast<double>(i) / sampleRate;
        const double tMod = std::fmod(t, cycleSec);
        if (tMod < activeSec)
        {
            double env = 1.0;
            if (tMod < fadeSec)
                env = 0.5 * (1.0 - std::cos(kPi * tMod / fadeSec));
            else if (tMod > activeSec - fadeSec)
                env = 0.5 * (1.0 - std::cos(kPi * (activeSec - tMod) / fadeSec));

            // Speech-like multi-harmonic + gentle breath noise carrier
            const double voice = 0.55 * std::sin(2.0 * kPi * 220.0 * t)
                               + 0.30 * std::sin(2.0 * kPi * 440.0 * t + 0.3)
                               + 0.20 * std::sin(2.0 * kPi * 880.0 * t + 1.1)
                               + 0.12 * std::sin(2.0 * kPi * 1760.0 * t + 0.7)
                               + 0.08 * dist(rng);
            mono[static_cast<size_t>(i)] = voice * env;
            if (tMod >= fadeSec && tMod <= activeSec - fadeSec)
            {
                activeSumSq += voice * voice;
                ++activeCount;
            }
        }
    }

    const double rms = (activeCount > 0) ? std::sqrt(activeSumSq / static_cast<double>(activeCount)) : 1.0;
    const double targetRms = std::pow(10.0, activeRmsDb / 20.0);
    const double gain = (rms > 1e-12) ? (targetRms / rms) : 0.0;

    for (int i = 0; i < numSamples; ++i)
    {
        const float s = static_cast<float>(std::clamp(mono[static_cast<size_t>(i)] * gain, -0.95, 0.95));
        buf.setSample(0, i, s);
        buf.setSample(1, i, s);
    }
    return buf;
}

bool configureProcessor(RedemptionVerbProcessor& proc, bool monoIn, double sampleRate, int maxBlockSize)
{
    juce::AudioProcessor::BusesLayout layout;
    layout.inputBuses.add(monoIn ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
    layout.outputBuses.add(juce::AudioChannelSet::stereo());

    if (! proc.setBusesLayout(layout))
        return false;

    proc.prepareToPlay(sampleRate, maxBlockSize);
    return true;
}

juce::AudioBuffer<float> runThroughProcessor(RedemptionVerbProcessor& proc,
                                             const juce::AudioBuffer<float>& dryInput,
                                             bool monoInputMode,
                                             int fixedBlockSize,
                                             std::uint32_t variableBlockSeed = 0)
{
    const int totalSamples = dryInput.getNumSamples();
    juce::AudioBuffer<float> output(2, totalSamples);
    output.clear();

    std::mt19937 rng(variableBlockSeed);
    std::uniform_int_distribution<int> blockDist(17, 733);

    juce::MidiBuffer midi;
    int offset = 0;
    while (offset < totalSamples)
    {
        const int requested = (variableBlockSeed != 0) ? blockDist(rng) : fixedBlockSize;
        const int n = std::min(requested, totalSamples - offset);

        juce::AudioBuffer<float> block(2, n);
        block.copyFrom(0, 0, dryInput, 0, offset, n);
        if (monoInputMode)
        {
            // Fill ch1 with a non-zero sentinel to prove Mono->Stereo truly overwrites ch1 from ch0.
            for (int i = 0; i < n; ++i)
                block.setSample(1, i, 0.777f);
        }
        else
        {
            block.copyFrom(1, 0, dryInput, 1, offset, n);
        }

        proc.processBlock(block, midi);

        output.copyFrom(0, offset, block, 0, 0, n);
        output.copyFrom(1, offset, block, 1, 0, n);
        offset += n;
    }
    return output;
}

struct BufferStats
{
    double maxAbsError = 0.0;
    double maxAbsValue = 0.0;
    double dcMeanAbs   = 0.0;
    bool hasNanOrInf   = false;
};

BufferStats compareBuffers(const juce::AudioBuffer<float>& ref, const juce::AudioBuffer<float>& actual, bool refIsMonoCh0 = false)
{
    BufferStats s;
    const int n = std::min(ref.getNumSamples(), actual.getNumSamples());
    double sumL = 0.0, sumR = 0.0;

    for (int i = 0; i < n; ++i)
    {
        const float aL = actual.getSample(0, i);
        const float aR = actual.getSample(1, i);
        if (! std::isfinite(aL) || ! std::isfinite(aR))
        {
            s.hasNanOrInf = true;
            continue;
        }
        const float rL = ref.getSample(0, i);
        const float rR = refIsMonoCh0 ? rL : ref.getSample(1, i);

        s.maxAbsError = std::max(s.maxAbsError, static_cast<double>(std::abs(aL - rL)));
        s.maxAbsError = std::max(s.maxAbsError, static_cast<double>(std::abs(aR - rR)));
        s.maxAbsValue = std::max(s.maxAbsValue, static_cast<double>(std::max(std::abs(aL), std::abs(aR))));
        sumL += aL;
        sumR += aR;
    }

    if (n > 0)
        s.dcMeanAbs = std::max(std::abs(sumL / n), std::abs(sumR / n));
    return s;
}

std::string jsonEscape(const std::string& input)
{
    std::ostringstream oss;
    for (char c : input)
    {
        switch (c)
        {
            case '\\': oss << "\\\\"; break;
            case '"':  oss << "\\\""; break;
            case '\n': oss << "\\n";  break;
            case '\r': oss << "\\r";  break;
            case '\t': oss << "\\t";  break;
            default:   oss << c;      break;
        }
    }
    return oss.str();
}

int runPhase0(const juce::File& outDir)
{
    outDir.createDirectory();
    std::vector<CheckResult> checks;
    double benchmarkAvgBlockUs = 0.0;

    // -------------------------------------------------------------------------
    // 1. APVTS Mode 8-slot contract & fallback check
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        auto* rawParam = proc.getAPVTS().getParameter(redemption::presets::kModeParamId);
        auto* choiceParam = dynamic_cast<juce::AudioParameterChoice*>(rawParam);

        bool ok = (choiceParam != nullptr);
        std::string detail;

        if (ok)
        {
            const auto expectedChoices = redemption::presets::getModeSlotDisplayNames();
            const bool nameOk   = (choiceParam->getName(64) == juce::String::fromUTF8("空间模式"));
            const bool countOk  = (choiceParam->choices.size() == redemption::dsp::kTotalModeSlots);
            const bool valuesOk = (choiceParam->choices == expectedChoices);
            const bool defOk    = (choiceParam->getIndex() == 0);

            bool fallbackOk = true;
            proc.prepareToPlay(48000.0, 256);
            juce::AudioBuffer<float> tmp(2, 64);
            juce::MidiBuffer midi;
            for (int idx = 0; idx < redemption::dsp::kTotalModeSlots; ++idx)
            {
                const float norm = choiceParam->convertTo0to1(static_cast<float>(idx));
                choiceParam->setValueNotifyingHost(norm);
                tmp.clear();
                proc.processBlock(tmp, midi);
                if (proc.getRequestedModeIndex() != idx || proc.getActiveResolvedModeIndex() != 0)
                    fallbackOk = false;
            }

            ok = nameOk && countOk && valuesOk && defOk && fallbackOk;
            detail = "slots=" + std::to_string(choiceParam->choices.size())
                   + ", nameOk=" + (nameOk ? "true" : "false")
                   + ", fallbackOk=" + (fallbackOk ? "true" : "false");
        }
        else
        {
            detail = "mode parameter missing or wrong type";
        }

        checks.push_back({ "apvts_mode_8_slots", ok, ok ? 8.0 : 0.0, "exact 8 slots + safe fallback to 0", detail });
    }

    // -------------------------------------------------------------------------
    // 2. Bus layout support check (Stereo->Stereo, Mono->Stereo only)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        auto makeLayout = [](juce::AudioChannelSet inSet, juce::AudioChannelSet outSet) {
            juce::AudioProcessor::BusesLayout l;
            l.inputBuses.add(inSet);
            l.outputBuses.add(outSet);
            return l;
        };

        const bool s2s = proc.isBusesLayoutSupported(makeLayout(juce::AudioChannelSet::stereo(), juce::AudioChannelSet::stereo()));
        const bool m2s = proc.isBusesLayoutSupported(makeLayout(juce::AudioChannelSet::mono(),   juce::AudioChannelSet::stereo()));
        const bool m2m = proc.isBusesLayoutSupported(makeLayout(juce::AudioChannelSet::mono(),   juce::AudioChannelSet::mono()));
        const bool s51 = proc.isBusesLayoutSupported(makeLayout(juce::AudioChannelSet::create5point1(), juce::AudioChannelSet::create5point1()));

        const bool ok = s2s && m2s && (! m2m) && (! s51);
        checks.push_back({
            "bus_layout_support", ok, ok ? 1.0 : 0.0,
            "Stereo->Stereo=true, Mono->Stereo=true, others=false",
            "S2S=" + std::to_string(s2s) + ", M2S=" + std::to_string(m2s)
                + ", M2M=" + std::to_string(m2m) + ", 5.1=" + std::to_string(s51)
        });
    }

    // -------------------------------------------------------------------------
    // 3. Stereo->Stereo dry passthrough (-6 dBFS 1 kHz sine) & WAV export
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        const bool cfgOk = configureProcessor(proc, false, 48000.0, 256);
        const float ampMinus6Db = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
        const auto dry = makeSineBuffer(48000.0, 1.0, 1000.0, ampMinus6Db);
        const auto wet = runThroughProcessor(proc, dry, false, 256);
        const auto st  = compareBuffers(dry, wet);

        const bool wavOk = writeFloat32Wav(outDir.getChildFile("phase0_sine_dry.wav"), 48000.0, dry)
                        && writeFloat32Wav(outDir.getChildFile("phase0_sine_wet.wav"), 48000.0, wet);

        const bool ok = cfgOk && wavOk && (! st.hasNanOrInf) && (st.maxAbsError < 1e-6) && (st.dcMeanAbs < 1e-5);
        checks.push_back({
            "stereo_passthrough_sine", ok, st.maxAbsError, "< 1e-6",
            "maxAbsErr=" + std::to_string(st.maxAbsError) + ", dc=" + std::to_string(st.dcMeanAbs)
        });
    }

    // -------------------------------------------------------------------------
    // 4. Programmatic stimulus generators (Impulse, Pink Noise, Vocal Envelope)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        const bool cfgOk = configureProcessor(proc, false, 48000.0, 256);

        const auto impDry   = makeImpulseBuffer(48000.0, 1.0, 64);
        const auto impWet   = runThroughProcessor(proc, impDry, false, 256);
        const auto impStats = compareBuffers(impDry, impWet);

        const auto pinkDry   = makePinkNoiseBuffer(48000.0, 2.0, -18.0, 12345u);
        const auto pinkWet   = runThroughProcessor(proc, pinkDry, false, 256);
        const auto pinkStats = compareBuffers(pinkDry, pinkWet);

        const auto vocDry   = makeVocalEnvelopeBuffer(48000.0, 3.0, 0.5, 1.0, -12.0, 67890u);
        const auto vocWet   = runThroughProcessor(proc, vocDry, false, 256);
        const auto vocStats = compareBuffers(vocDry, vocWet);

        const bool wavOk = writeFloat32Wav(outDir.getChildFile("phase0_impulse_dry.wav"), 48000.0, impDry)
                        && writeFloat32Wav(outDir.getChildFile("phase0_impulse_wet.wav"), 48000.0, impWet)
                        && writeFloat32Wav(outDir.getChildFile("phase0_pink_dry.wav"),    48000.0, pinkDry)
                        && writeFloat32Wav(outDir.getChildFile("phase0_pink_wet.wav"),    48000.0, pinkWet)
                        && writeFloat32Wav(outDir.getChildFile("phase0_vocal_dry.wav"),   48000.0, vocDry)
                        && writeFloat32Wav(outDir.getChildFile("phase0_vocal_wet.wav"),   48000.0, vocWet);

        const double worstErr = std::max({ impStats.maxAbsError, pinkStats.maxAbsError, vocStats.maxAbsError });
        const bool anyBad     = impStats.hasNanOrInf || pinkStats.hasNanOrInf || vocStats.hasNanOrInf;
        const bool ok         = cfgOk && wavOk && (! anyBad) && (worstErr < 1e-6);

        checks.push_back({
            "programmatic_stimuli_export", ok, worstErr, "< 1e-6 across impulse/pink/vocal",
            "worstErr=" + std::to_string(worstErr) + ", wavExport=" + (wavOk ? "ok" : "fail")
        });
    }

    // -------------------------------------------------------------------------
    // 5. Mono -> Stereo equal-amplitude dry copy verification
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        const bool cfgOk = configureProcessor(proc, true, 48000.0, 256);
        const float ampMinus6Db = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
        const auto dry = makeSineBuffer(48000.0, 0.5, 1000.0, ampMinus6Db);
        const auto out = runThroughProcessor(proc, dry, true, 256);
        const auto st  = compareBuffers(dry, out, true);

        double maxLrDiff = 0.0;
        for (int i = 0; i < out.getNumSamples(); ++i)
            maxLrDiff = std::max(maxLrDiff, static_cast<double>(std::abs(out.getSample(0, i) - out.getSample(1, i))));

        const bool wavOk = writeFloat32Wav(outDir.getChildFile("phase0_mono_to_stereo_out.wav"), 48000.0, out);
        const bool ok    = cfgOk && wavOk && (! st.hasNanOrInf) && (st.maxAbsError < 1e-6) && (maxLrDiff < 1e-6);

        checks.push_back({
            "mono_to_stereo_passthrough", ok, std::max(st.maxAbsError, maxLrDiff), "< 1e-6",
            "maxErr=" + std::to_string(st.maxAbsError) + ", maxLrDiff=" + std::to_string(maxLrDiff)
        });
    }

    // -------------------------------------------------------------------------
    // 6. Variable & oversized block sizes (17..733) across 44.1/48/88.2/96 kHz
    // -------------------------------------------------------------------------
    {
        const double sampleRates[] = { 44100.0, 48000.0, 88200.0, 96000.0 };
        double worstErr = 0.0;
        bool anyBad = false;
        bool allCfg = true;

        for (double sr : sampleRates)
        {
            for (bool monoIn : { false, true })
            {
                RedemptionVerbProcessor proc;
                // Intentionally prepare with 256 while sending variable blocks up to 733!
                if (! configureProcessor(proc, monoIn, sr, 256))
                {
                    allCfg = false;
                    continue;
                }
                const auto dry = makeSineBuffer(sr, 0.25, 1000.0, 0.5f);
                const auto out = runThroughProcessor(proc, dry, monoIn, 256, monoIn ? 2026u : 1013u);
                const auto st  = compareBuffers(dry, out, monoIn);
                worstErr = std::max(worstErr, st.maxAbsError);
                anyBad = anyBad || st.hasNanOrInf;
            }
        }

        const bool ok = allCfg && (! anyBad) && (worstErr < 1e-6);
        checks.push_back({
            "variable_blocks_17_to_733_multi_sr", ok, worstErr, "< 1e-6 across 44.1/48/88.2/96 kHz (S2S & M2S)",
            "worstErr=" + std::to_string(worstErr)
        });
    }

    // -------------------------------------------------------------------------
    // 7. 10s silence (< -120 dBFS) + extreme +6/+24 dBFS soft limiter & NaN safety
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        const bool cfgOk = configureProcessor(proc, false, 48000.0, 256);

        // 10s pure silence
        juce::AudioBuffer<float> silence(2, 48000 * 10);
        silence.clear();
        const auto silOut = runThroughProcessor(proc, silence, false, 512);
        double silMax = 0.0;
        bool silNan = false;
        for (int i = 0; i < silOut.getNumSamples(); ++i)
        {
            const float l = silOut.getSample(0, i);
            const float r = silOut.getSample(1, i);
            if (! std::isfinite(l) || ! std::isfinite(r))
                silNan = true;
            else
                silMax = std::max({ silMax, static_cast<double>(std::abs(l)), static_cast<double>(std::abs(r)) });
        }

        // Extreme +6 dBFS square burst + +24 dBFS spike + NaN/Inf sanitization
        juce::AudioBuffer<float> extreme(2, 1024);
        for (int i = 0; i < 1024; ++i)
        {
            float v = 0.0f;
            if (i < 256)      v = (i % 32 < 16) ? 2.0f : -2.0f;       // +6 dBFS square
            else if (i < 512) v = (i % 2 == 0)  ? 16.0f : -16.0f;     // +24 dBFS spike
            else if (i < 768) v = (i % 2 == 0)  ? 1.0f : -1.0f;       // exact 0 dBFS boundary
            else if (i == 800) v = std::numeric_limits<float>::quiet_NaN();
            else if (i == 801) v = std::numeric_limits<float>::infinity();
            else if (i == 802) v = -std::numeric_limits<float>::infinity();
            else              v = 0.25f * static_cast<float>(std::sin(0.1 * i));
            extreme.setSample(0, i, v);
            extreme.setSample(1, i, v);
        }

        const auto extOut = runThroughProcessor(proc, extreme, false, 193); // non-power-of-two block
        bool extNan = false;
        double extMax = 0.0;
        double clipFormulaErr = 0.0;
        for (int i = 0; i < extOut.getNumSamples(); ++i)
        {
            const float inVal  = extreme.getSample(0, i);
            const float outL   = extOut.getSample(0, i);
            const float outR   = extOut.getSample(1, i);
            if (! std::isfinite(outL) || ! std::isfinite(outR))
            {
                extNan = true;
                continue;
            }
            extMax = std::max({ extMax, static_cast<double>(std::abs(outL)), static_cast<double>(std::abs(outR)) });
            const float expected = redemption::dsp::softClipPiecewise(inVal);
            clipFormulaErr = std::max(clipFormulaErr, static_cast<double>(std::abs(outL - expected)));
            clipFormulaErr = std::max(clipFormulaErr, static_cast<double>(std::abs(outR - expected)));
        }

        const bool ok = cfgOk && (! silNan) && (silMax < 1e-6)
                     && (! extNan) && (extMax <= 2.000001) && (clipFormulaErr < 1e-6);

        checks.push_back({
            "silence_and_piecewise_soft_limiter", ok, extMax,
            "silence < -120 dBFS, extreme <= +6 dBFS (2.0), zero NaN/Inf",
            "silMax=" + std::to_string(silMax) + ", extMax=" + std::to_string(extMax)
                + ", formulaErr=" + std::to_string(clipFormulaErr)
        });
    }

    // -------------------------------------------------------------------------
    // 8. State round-trip & corrupted payload resilience
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        auto* modeParam = proc.getAPVTS().getParameter(redemption::presets::kModeParamId);
        bool ok = (modeParam != nullptr);
        std::string detail;

        if (ok)
        {
            // Set mode to 3 (Hall) and save state
            modeParam->setValueNotifyingHost(modeParam->convertTo0to1(3.0f));
            juce::MemoryBlock saved;
            proc.getStateInformation(saved);

            // Reset to 0 and restore
            modeParam->setValueNotifyingHost(modeParam->convertTo0to1(0.0f));
            proc.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
            const bool restoredOk = (proc.getRequestedModeIndex() == 3);

            // Feed corrupted / truncated / garbage payloads: mode MUST remain 3 without crash
            const std::string truncated = "{\"schemaVersion\": 1, \"params\": {\"mode\":";
            proc.setStateInformation(truncated.data(), static_cast<int>(truncated.size()));
            const bool afterTruncOk = (proc.getRequestedModeIndex() == 3);

            const unsigned char garbage[16] = { 0xff, 0xfe, 0x00, 0x81, 0x99, 0xde, 0xad, 0xbe,
                                                0xef, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70 };
            proc.setStateInformation(garbage, static_cast<int>(sizeof(garbage)));
            const bool afterGarbageOk = (proc.getRequestedModeIndex() == 3);

            const std::string badSchema = "{\"schemaVersion\": 0, \"params\": {\"mode\": 0}}";
            proc.setStateInformation(badSchema.data(), static_cast<int>(badSchema.size()));
            const bool afterBadSchemaOk = (proc.getRequestedModeIndex() == 3);

            ok = restoredOk && afterTruncOk && afterGarbageOk && afterBadSchemaOk;
            detail = "restored=" + std::to_string(restoredOk)
                   + ", truncSafe=" + std::to_string(afterTruncOk)
                   + ", garbageSafe=" + std::to_string(afterGarbageOk)
                   + ", badSchemaSafe=" + std::to_string(afterBadSchemaOk);
        }

        checks.push_back({
            "state_roundtrip_and_corrupt_resilience", ok, ok ? 1.0 : 0.0,
            "exact restore + zero mutation on corrupt payload", detail
        });
    }

    // -------------------------------------------------------------------------
    // 9. editorVisible telemetry gate, Editor 85%~200% zoom, & UiSettings persistence
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);

        juce::AudioBuffer<float> block = makeSineBuffer(48000.0, 256.0 / 48000.0, 1000.0, 0.5f);
        juce::MidiBuffer midi;

        proc.setEditorVisible(false);
        const auto beforeHidden = proc.getTelemetryUpdateCount();
        proc.processBlock(block, midi);
        const bool hiddenSkipped = (proc.getTelemetryUpdateCount() == beforeHidden);

        proc.setEditorVisible(true);
        proc.processBlock(block, midi);
        const bool visibleUpdated = (proc.getTelemetryUpdateCount() == beforeHidden + 1)
                                 && (proc.getOutputPeakL() > 0.4f);

        // Verify UiSettings persistence & corrupt JSON fallback on a temp file in outDir
        const juce::File tmpUiFile = outDir.getChildFile("test_ui_settings.json");
        redemption::ui::UiSettings toSave;
        toSave.uiScale = 1.75f;
        const bool savedUiOk = redemption::ui::UiSettings::saveToFile(toSave, tmpUiFile);
        const auto loadedUi  = redemption::ui::UiSettings::loadFromFile(tmpUiFile);
        const bool loadedUiOk = std::abs(loadedUi.uiScale - 1.75f) < 1e-4f;
        tmpUiFile.replaceWithText("{corrupted json", false, false, "\n");
        const auto corruptUi = redemption::ui::UiSettings::loadFromFile(tmpUiFile);
        const bool corruptUiOk = std::abs(corruptUi.uiScale - redemption::ui::kDefaultUiScale) < 1e-4f;
        tmpUiFile.deleteFile();

        bool editorLifecycleOk = false;
        bool zoomOk = false;
        {
            std::unique_ptr<juce::AudioProcessorEditor> rawEd(proc.createEditor());
            auto* ed = dynamic_cast<RedemptionVerbEditor*>(rawEd.get());
            if (ed != nullptr)
            {
                ed->applyUiScale(1.00f, false);
                const bool s100 = (ed->getWidth() == 960 && ed->getHeight() == 560);
                ed->applyUiScale(1.50f, false);
                const bool s150 = (ed->getWidth() == 1440 && ed->getHeight() == 840);
                ed->applyUiScale(2.00f, false);
                const bool s200 = (ed->getWidth() == 1920 && ed->getHeight() == 1120);
                ed->applyUiScale(1.25f, false);
                const bool s125 = (ed->getWidth() == 1200 && ed->getHeight() == 700);
                zoomOk = s100 && s150 && s200 && s125;

                // Export a visual UI snapshot at 125% (1200 x 700) using headless-safe SoftwareImageType
                juce::Image snapshot(juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true, juce::SoftwareImageType());
                {
                    juce::Graphics g(snapshot);
                    ed->paintEntireComponent(g, true);
                }
                if (snapshot.isValid())
                {
                    juce::File snapFile = outDir.getChildFile("ui_preview_phase0.png");
                    if (auto stream = snapFile.createOutputStream())
                    {
                        stream->setPosition(0);
                        stream->truncate();
                        juce::PNGImageFormat pngFmt;
                        pngFmt.writeImageToStream(snapshot, *stream);
                    }
                }

                ed->setVisible(false);
                ed->visibilityChanged();
                const bool hideSynced = (! proc.isEditorVisible());
                editorLifecycleOk = hideSynced;
            }
        }
        const bool destroyedSynced = (! proc.isEditorVisible());

        const bool ok = hiddenSkipped && visibleUpdated && savedUiOk && loadedUiOk && corruptUiOk
                     && zoomOk && editorLifecycleOk && destroyedSynced;
        checks.push_back({
            "editor_visibility_zoom_and_lifecycle", ok, ok ? 1.0 : 0.0,
            "hidden skips telemetry, 85%-200% zoom + ui_settings persistence ok",
            "hiddenSkip=" + std::to_string(hiddenSkipped)
                + ", visUpd=" + std::to_string(visibleUpdated)
                + ", zoomOk=" + std::to_string(zoomOk)
                + ", uiSettingsOk=" + std::to_string(savedUiOk && loadedUiOk && corruptUiOk)
        });
    }

    // -------------------------------------------------------------------------
    // 10. Single-core Release CPU timing benchmark (48 kHz / 256 samples)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        proc.setEditorVisible(false);

        const auto srcBlock = makePinkNoiseBuffer(48000.0, 256.0 / 48000.0, -18.0, 999u);
        juce::AudioBuffer<float> work(2, 256);
        juce::MidiBuffer midi;

        // Warm-up
        for (int i = 0; i < 100; ++i)
        {
            work.makeCopyOf(srcBlock, true);
            proc.processBlock(work, midi);
        }

        constexpr int kIters = 1000;
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < kIters; ++i)
        {
            work.copyFrom(0, 0, srcBlock, 0, 0, 256);
            work.copyFrom(1, 0, srcBlock, 1, 0, 256);
            proc.processBlock(work, midi);
        }
        const auto t1 = std::chrono::steady_clock::now();

        const double totalUs = std::chrono::duration<double, std::micro>(t1 - t0).count();
        benchmarkAvgBlockUs = totalUs / static_cast<double>(kIters);

        const bool ok = (benchmarkAvgBlockUs < 133.0);
        checks.push_back({
            "cpu_single_core_48k_256", ok, benchmarkAvgBlockUs, "< 133.0 us/block (2.5% RT budget)",
            "avg_us=" + std::to_string(benchmarkAvgBlockUs)
        });
    }

    // -------------------------------------------------------------------------
    // Write tests_summary.json & print console summary
    // -------------------------------------------------------------------------
    bool allPassed = true;
    std::cout << "=== RedemptionVerbTests [--stage phase0] ===\n";
    for (const auto& c : checks)
    {
        allPassed = allPassed && c.passed;
        std::cout << (c.passed ? "[PASS] " : "[FAIL] ")
                  << c.name << " | measured=" << std::setprecision(8) << c.measured
                  << " | threshold=" << c.threshold
                  << " | " << c.detail << "\n";
    }

    const juce::File summaryFile = outDir.getChildFile("tests_summary.json");
    std::ofstream jf(summaryFile.getFullPathName().toStdString(), std::ios::trunc);
    jf << "{\n"
       << "  \"stage\": \"phase0\",\n"
       << "  \"version\": \"" << REDEMPTION_VERB_VERSION_STRING << "\",\n"
       << "  \"all_passed\": " << (allPassed ? "true" : "false") << ",\n"
       << "  \"avg_block_us_48k_256\": " << std::fixed << std::setprecision(4) << benchmarkAvgBlockUs << ",\n"
       << "  \"checks\": [\n";
    for (size_t i = 0; i < checks.size(); ++i)
    {
        const auto& c = checks[i];
        jf << "    {\n"
           << "      \"name\": \"" << jsonEscape(c.name) << "\",\n"
           << "      \"passed\": " << (c.passed ? "true" : "false") << ",\n"
           << "      \"measured\": " << std::setprecision(10) << c.measured << ",\n"
           << "      \"threshold\": \"" << jsonEscape(c.threshold) << "\",\n"
           << "      \"detail\": \"" << jsonEscape(c.detail) << "\"\n"
           << "    }" << (i + 1 < checks.size() ? "," : "") << "\n";
    }
    jf << "  ]\n"
       << "}\n";
    jf.close();

    std::cout << "Summary written to: " << summaryFile.getFullPathName() << "\n";
    std::cout << (allPassed ? "RESULT: ALL PHASE 0 C++ TESTS PASSED\n"
                            : "RESULT: ONE OR MORE PHASE 0 C++ TESTS FAILED\n");
    return allPassed ? 0 : 1;
}

} // namespace

int main(int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    std::string stage = "phase0";
    std::string outDirStr = "build/qa_out";

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--stage" && i + 1 < argc)
            stage = argv[++i];
        else if (arg == "--out-dir" && i + 1 < argc)
            outDirStr = argv[++i];
    }

    const juce::File outDir = juce::File::getCurrentWorkingDirectory().getChildFile(outDirStr);

    if (stage == "phase0")
        return runPhase0(outDir);

    std::cerr << "[ERROR] Stage '" << stage
              << "' is not implemented yet. Currently built at Phase 0 skeleton; run with --stage phase0.\n";
    return 2;
}
