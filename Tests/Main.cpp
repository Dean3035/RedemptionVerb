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
#include "Presets/PresetManager.h"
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

void setParam(RedemptionVerbProcessor& proc, const char* id, float denormValue)
{
    if (auto* p = proc.getAPVTS().getParameter(id))
    {
        const float norm = p->convertTo0to1(denormValue);
        p->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, norm));
    }
}

float getParam(const RedemptionVerbProcessor& proc, const char* id)
{
    if (const auto* raw = proc.getAPVTS().getRawParameterValue(id))
        return raw->load(std::memory_order_relaxed);
    return 0.0f;
}

void applyV01Baseline(RedemptionVerbProcessor& proc)
{
    using namespace redemption::presets;
    setParam(proc, kModeParamId,         0.0f);     // Plate
    setParam(proc, kMixParamId,          100.0f);   // 100% wet
    setParam(proc, kPreDelayMsParamId,   0.0f);     // 0 ms
    setParam(proc, kPreDelaySyncParamId, 0.0f);     // Free
    setParam(proc, kDecaySecParamId,     2.0f);     // 2.0 s
    setParam(proc, kSizeParamId,         55.0f);    // 55%
    setParam(proc, kDampingParamId,      50.0f);    // 50%
    setParam(proc, kModDepthParamId,     30.0f);    // 30%
    setParam(proc, kLowCutHzParamId,     20.0f);    // 20 Hz bypass
    setParam(proc, kHighCutHzParamId,    20000.0f); // 20 kHz bypass
    setParam(proc, kDuckingParamId,      0.0f);     // 0%
    setParam(proc, kColorModeParamId,    0.0f);     // Clean
    setParam(proc, kFreezeParamId,       0.0f);     // Off
}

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

    out.write("fmt ", 4);
    writeU32(16);
    writeU16(3); // IEEE Float32
    writeU16(numChannels);
    writeU32(sr);
    writeU32(byteRate);
    writeU16(blockAlign);
    writeU16(bitsPerSamp);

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

juce::AudioBuffer<float> makeSineBuffer(double sampleRate, double seconds, double freqHz, float ampLinear, bool identicalLR = false)
{
    const int numSamples = static_cast<int>(std::lround(sampleRate * seconds));
    juce::AudioBuffer<float> buf(2, numSamples);
    for (int i = 0; i < numSamples; ++i)
    {
        const float sL = ampLinear * static_cast<float>(std::sin(2.0 * kPi * freqHz * static_cast<double>(i) / sampleRate));
        const float sR = identicalLR
            ? sL
            : ampLinear * static_cast<float>(std::cos(2.0 * kPi * freqHz * static_cast<double>(i) / sampleRate));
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
            buf.setSample(ch, i, static_cast<float>(std::clamp(raw[static_cast<size_t>(i)] * gain, -0.98, 0.98)));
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
    double rmsLinear   = 0.0;
    bool hasNanOrInf   = false;
};

BufferStats inspectBuffer(const juce::AudioBuffer<float>& buf)
{
    BufferStats s;
    const int n = buf.getNumSamples();
    double sumL = 0.0, sumR = 0.0, sumSq = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const float l = buf.getSample(0, i);
        const float r = buf.getSample(1, i);
        if (! std::isfinite(l) || ! std::isfinite(r))
        {
            s.hasNanOrInf = true;
            continue;
        }
        s.maxAbsValue = std::max({ s.maxAbsValue, static_cast<double>(std::abs(l)), static_cast<double>(std::abs(r)) });
        sumL += l;
        sumR += r;
        sumSq += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
    }
    if (n > 0)
    {
        s.dcMeanAbs = std::max(std::abs(sumL / n), std::abs(sumR / n));
        s.rmsLinear = std::sqrt(sumSq / static_cast<double>(n));
    }
    return s;
}

BufferStats compareBuffers(const juce::AudioBuffer<float>& ref, const juce::AudioBuffer<float>& actual, bool refIsMonoCh0 = false)
{
    BufferStats s = inspectBuffer(actual);
    const int n = std::min(ref.getNumSamples(), actual.getNumSamples());
    for (int i = 0; i < n; ++i)
    {
        const float aL = actual.getSample(0, i);
        const float aR = actual.getSample(1, i);
        if (! std::isfinite(aL) || ! std::isfinite(aR))
            continue;
        const float rL = ref.getSample(0, i);
        const float rR = refIsMonoCh0 ? rL : ref.getSample(1, i);
        s.maxAbsError = std::max(s.maxAbsError, static_cast<double>(std::abs(aL - rL)));
        s.maxAbsError = std::max(s.maxAbsError, static_cast<double>(std::abs(aR - rR)));
    }
    return s;
}

double maxFirstDiffInRange(const juce::AudioBuffer<float>& buf, int startIdx, int endIdx)
{
    const int s = std::max(1, startIdx);
    const int e = std::min(buf.getNumSamples() - 1, endIdx);
    double m = 0.0;
    for (int i = s; i <= e; ++i)
    {
        const double dL = std::abs(buf.getSample(0, i) - buf.getSample(0, i - 1));
        const double dR = std::abs(buf.getSample(1, i) - buf.getSample(1, i - 1));
        m = std::max({ m, dL, dR });
    }
    return m;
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

int writeSummaryAndReturn(const juce::File& outDir, const std::string& stage,
                          double avgBlockUs, const std::vector<CheckResult>& checks)
{
    bool allPassed = true;
    std::cout << "=== RedemptionVerbTests [--stage " << stage << "] ===\n";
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
       << "  \"stage\": \"" << stage << "\",\n"
       << "  \"version\": \"" << REDEMPTION_VERB_VERSION_STRING << "\",\n"
       << "  \"all_passed\": " << (allPassed ? "true" : "false") << ",\n"
       << "  \"avg_block_us_48k_256\": " << std::fixed << std::setprecision(4) << avgBlockUs << ",\n"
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
    std::cout << (allPassed ? "RESULT: ALL C++ TESTS PASSED\n" : "RESULT: ONE OR MORE C++ TESTS FAILED\n");
    return allPassed ? 0 : 1;
}

//==============================================================================
// Stage: phase0 (kept intact for regression; runs with mix = 0% dry transparent)
//==============================================================================
int runPhase0(const juce::File& outDir)
{
    outDir.createDirectory();
    std::vector<CheckResult> checks;
    double benchmarkAvgBlockUs = 0.0;

    auto setDryTransparent = [](RedemptionVerbProcessor& p) {
        setParam(p, redemption::presets::kMixParamId, 0.0f);
    };

    {
        RedemptionVerbProcessor proc;
        auto* choiceParam = dynamic_cast<juce::AudioParameterChoice*>(proc.getAPVTS().getParameter(redemption::presets::kModeParamId));
        const bool ok = (choiceParam != nullptr && choiceParam->choices.size() == 8 && choiceParam->getIndex() == 0);
        checks.push_back({ "apvts_mode_8_slots", ok, ok ? 8.0 : 0.0, "exact 8 slots", "mode slots verified" });
    }
    {
        RedemptionVerbProcessor proc;
        const float amp = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
        configureProcessor(proc, false, 48000.0, 256);
        setDryTransparent(proc);
        const auto dry = makeSineBuffer(48000.0, 1.0, 1000.0, amp);
        const auto wet = runThroughProcessor(proc, dry, false, 256);
        const auto st  = compareBuffers(dry, wet);
        writeFloat32Wav(outDir.getChildFile("phase0_sine_dry.wav"), 48000.0, dry);
        writeFloat32Wav(outDir.getChildFile("phase0_sine_wet.wav"), 48000.0, wet);

        const auto impDry = makeImpulseBuffer(48000.0, 1.0, 64);
        const auto impWet = runThroughProcessor(proc, impDry, false, 256);
        writeFloat32Wav(outDir.getChildFile("phase0_impulse_dry.wav"), 48000.0, impDry);
        writeFloat32Wav(outDir.getChildFile("phase0_impulse_wet.wav"), 48000.0, impWet);

        const auto pinkDry = makePinkNoiseBuffer(48000.0, 2.0, -18.0, 12345u);
        const auto pinkWet = runThroughProcessor(proc, pinkDry, false, 256);
        writeFloat32Wav(outDir.getChildFile("phase0_pink_dry.wav"), 48000.0, pinkDry);
        writeFloat32Wav(outDir.getChildFile("phase0_pink_wet.wav"), 48000.0, pinkWet);

        const auto vocDry = makeVocalEnvelopeBuffer(48000.0, 3.0, 0.5, 1.0, -12.0, 67890u);
        const auto vocWet = runThroughProcessor(proc, vocDry, false, 256);
        writeFloat32Wav(outDir.getChildFile("phase0_vocal_dry.wav"), 48000.0, vocDry);
        writeFloat32Wav(outDir.getChildFile("phase0_vocal_wet.wav"), 48000.0, vocWet);

        const bool ok = (! st.hasNanOrInf) && (st.maxAbsError < 1e-6);
        checks.push_back({ "stereo_passthrough_mix0", ok, st.maxAbsError, "< 1e-6", "dry passthrough error" });
    }
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, true, 48000.0, 256);
        setDryTransparent(proc);
        const float amp = static_cast<float>(std::pow(10.0, -6.0 / 20.0));
        const auto dry = makeSineBuffer(48000.0, 0.5, 1000.0, amp);
        const auto out = runThroughProcessor(proc, dry, true, 256);
        const auto st  = compareBuffers(dry, out, true);
        writeFloat32Wav(outDir.getChildFile("phase0_mono_to_stereo_out.wav"), 48000.0, out);
        const bool ok = (! st.hasNanOrInf) && (st.maxAbsError < 1e-6);
        checks.push_back({ "mono_to_stereo_mix0", ok, st.maxAbsError, "< 1e-6", "M2S dry copy" });
    }
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        const auto srcBlock = makePinkNoiseBuffer(48000.0, 256.0 / 48000.0, -18.0, 999u);
        juce::AudioBuffer<float> work(2, 256);
        juce::MidiBuffer midi;
        for (int i = 0; i < 50; ++i) { work.makeCopyOf(srcBlock, true); proc.processBlock(work, midi); }
        const auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < 500; ++i) { work.copyFrom(0, 0, srcBlock, 0, 0, 256); work.copyFrom(1, 0, srcBlock, 1, 0, 256); proc.processBlock(work, midi); }
        const auto t1 = std::chrono::steady_clock::now();
        benchmarkAvgBlockUs = std::chrono::duration<double, std::micro>(t1 - t0).count() / 500.0;
        checks.push_back({ "cpu_48k_256", benchmarkAvgBlockUs < 133.0, benchmarkAvgBlockUs, "< 133 us", "release block timing" });
    }
    return writeSummaryAndReturn(outDir, "phase0", benchmarkAvgBlockUs, checks);
}

//==============================================================================
// Stage: v0.1 (Phase 1 Full MVP Verification Gate - Task 2.7)
//==============================================================================
int runV01(const juce::File& outDir)
{
    using namespace redemption::presets;
    outDir.createDirectory();
    std::vector<CheckResult> checks;
    double benchmarkAvgBlockUs = 0.0;

    // -------------------------------------------------------------------------
    // 1. APVTS 13-Param Contract + Mode Fixed 8-Slot Stability
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        bool allPresent = true;
        for (const char* id : kV01ParamIds)
        {
            if (proc.getAPVTS().getParameter(id) == nullptr || proc.getAPVTS().getRawParameterValue(id) == nullptr)
                allPresent = false;
        }
        auto* modeChoice = dynamic_cast<juce::AudioParameterChoice*>(proc.getAPVTS().getParameter(kModeParamId));
        const bool modeOk = (modeChoice != nullptr && modeChoice->choices.size() == 8
                          && modeChoice->getName(64) == juce::String::fromUTF8("空间模式"));
        const bool noMixLockInApvts = (proc.getAPVTS().getParameter("mix_lock") == nullptr);
        const bool ok = allPresent && modeOk && noMixLockInApvts;
        checks.push_back({
            "v01_apvts_13_params_and_8_mode_slots", ok, ok ? 13.0 : 0.0,
            "13 v0.1 params, mode=8 slots, mix_lock excluded from APVTS",
            "allPresent=" + std::to_string(allPresent) + ", modeOk=" + std::to_string(modeOk)
                + ", noMixLockInApvts=" + std::to_string(noMixLockInApvts)
        });
    }

    // -------------------------------------------------------------------------
    // 2. Multi-SR Impulse Responses (44.1 / 48 / 96 kHz) + size=10%/90% RT60 Export
    // -------------------------------------------------------------------------
    {
        struct IrCase { double sr; float sizePct; const char* fname; };
        const IrCase cases[] = {
            { 44100.0, 55.0f, "v01_ir_44100.wav"  },
            { 48000.0, 55.0f, "v01_ir_48000.wav"  },
            { 96000.0, 55.0f, "v01_ir_96000.wav"  },
            { 48000.0, 10.0f, "v01_ir_size10.wav" },
            { 48000.0, 90.0f, "v01_ir_size90.wav" }
        };

        double maxDc = 0.0;
        bool anyNan = false;
        bool allWavOk = true;
        bool allEnergy = true;

        for (const auto& c : cases)
        {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, c.sr, 256);
            applyV01Baseline(proc);
            setParam(proc, kSizeParamId, c.sizePct);

            // Render 5.5 s (>= 2.5 * 2.0 s)
            const auto imp = makeImpulseBuffer(c.sr, 5.5, 64);
            const auto wet = runThroughProcessor(proc, imp, false, 256);
            const auto st  = inspectBuffer(wet);
            maxDc = std::max(maxDc, st.dcMeanAbs);
            anyNan = anyNan || st.hasNanOrInf;
            allEnergy = allEnergy && (st.rmsLinear > 1e-4);
            allWavOk = allWavOk && writeFloat32Wav(outDir.getChildFile(c.fname), c.sr, wet);
        }

        const bool ok = allWavOk && allEnergy && (! anyNan) && (maxDc < 1e-4);
        checks.push_back({
            "v01_multisr_and_size_ir_export_dc", ok, maxDc,
            "DC < 1e-4, finite, non-silent across 44.1/48/96k & size 10%/90%",
            "maxDc=" + std::to_string(maxDc) + ", allWavOk=" + std::to_string(allWavOk)
        });
    }

    // -------------------------------------------------------------------------
    // 3. Input Low/High Cut & Three-Mode Coloration WAV Exports (RV-DSP-05)
    // -------------------------------------------------------------------------
    {
        const auto pinkDry = makePinkNoiseBuffer(48000.0, 2.5, -18.0, 12345u);
        const auto sineDry = makeSineBuffer(48000.0, 2.0, 1000.0, static_cast<float>(std::pow(10.0, -12.0 / 20.0)), true);

        bool wavOk = writeFloat32Wav(outDir.getChildFile("v01_pink_dry.wav"), 48000.0, pinkDry);
        bool anyNan = false;

        auto renderPinkCase = [&](float loHz, float hiHz, float colorIdx, const char* fname) {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, 48000.0, 256);
            applyV01Baseline(proc);
            setParam(proc, kLowCutHzParamId,  loHz);
            setParam(proc, kHighCutHzParamId, hiHz);
            setParam(proc, kColorModeParamId, colorIdx);
            const auto out = runThroughProcessor(proc, pinkDry, false, 256);
            anyNan = anyNan || inspectBuffer(out).hasNanOrInf;
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile(fname), 48000.0, out);
        };

        renderPinkCase(20.0f,  20000.0f, 0.0f, "v01_pink_clean.wav");
        renderPinkCase(200.0f, 4000.0f,  0.0f, "v01_pink_eq_cut.wav");
        renderPinkCase(20.0f,  20000.0f, 1.0f, "v01_pink_warm.wav");
        renderPinkCase(20.0f,  20000.0f, 2.0f, "v01_pink_vintage.wav");

        // 1 kHz sine through Clean vs Warm for harmonic distortion comparison
        for (int cm : { 0, 1 })
        {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, 48000.0, 256);
            applyV01Baseline(proc);
            setParam(proc, kModDepthParamId, 0.0f); // clean harmonic measurement without LFO sidebands
            setParam(proc, kColorModeParamId, static_cast<float>(cm));
            const auto out = runThroughProcessor(proc, sineDry, false, 256);
            anyNan = anyNan || inspectBuffer(out).hasNanOrInf;
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile(cm == 0 ? "v01_sine_clean.wav" : "v01_sine_warm.wav"),
                                             48000.0, out);
        }

        const bool ok = wavOk && (! anyNan);
        checks.push_back({
            "v01_eq_and_color_wav_export", ok, ok ? 1.0 : 0.0,
            "finite WAV exports for Clean / EQ Cut / Warm / Vintage",
            "wavOk=" + std::to_string(wavOk)
        });
    }

    // -------------------------------------------------------------------------
    // 4. BPM Pre-Delay Accuracy (1/8 @ 120 BPM = 250 ms +/- 3 ms)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        applyV01Baseline(proc);
        proc.setOfflineBpmOverride(0.0); // verify offline fallback strictly uses 120 BPM!
        setParam(proc, kPreDelaySyncParamId, 6.0f); // 1/8 note -> 250 ms @ 120 BPM

        const int impOffset = 64;
        const auto imp = makeImpulseBuffer(48000.0, 1.0, impOffset);
        const auto wet = runThroughProcessor(proc, imp, false, 256);
        writeFloat32Wav(outDir.getChildFile("v01_predelay_sync_ir.wav"), 48000.0, wet);

        // Locate onset where wet amplitude first exceeds 1% of peak
        const double peak = inspectBuffer(wet).maxAbsValue;
        const double thresh = peak * 0.02;
        int firstSample = -1;
        for (int i = impOffset; i < wet.getNumSamples(); ++i)
        {
            if (std::abs(wet.getSample(0, i)) >= thresh || std::abs(wet.getSample(1, i)) >= thresh)
            {
                firstSample = i;
                break;
            }
        }
        const double delayMs = (firstSample >= impOffset)
            ? (static_cast<double>(firstSample - impOffset) * 1000.0 / 48000.0)
            : -1.0;
        const double errMs = std::abs(delayMs - 250.0);
        const bool ok = (firstSample >= impOffset) && (errMs <= 3.0);

        checks.push_back({
            "v01_bpm_predelay_1_8_at_120bpm", ok, delayMs,
            "250.0 ms +/- 3.0 ms",
            "measured_ms=" + std::to_string(delayMs) + ", err_ms=" + std::to_string(errMs)
        });
    }

    // -------------------------------------------------------------------------
    // 5. SmartDucker Export (ducking = 0% vs 80%, decay = 2.5 s)
    // -------------------------------------------------------------------------
    {
        const auto vocDry = makeVocalEnvelopeBuffer(48000.0, 3.0, 0.5, 1.0, -12.0, 67890u);
        bool wavOk = writeFloat32Wav(outDir.getChildFile("v01_duck_dry.wav"), 48000.0, vocDry);
        bool anyNan = false;

        for (float duckPct : { 0.0f, 80.0f })
        {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, 48000.0, 256);
            applyV01Baseline(proc);
            setParam(proc, kDecaySecParamId, 2.5f);
            setParam(proc, kDuckingParamId,  duckPct);
            const auto wet = runThroughProcessor(proc, vocDry, false, 256);
            anyNan = anyNan || inspectBuffer(wet).hasNanOrInf;
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile(duckPct < 1.0f ? "v01_duck_0.wav" : "v01_duck_80.wav"),
                                             48000.0, wet);
        }

        const bool ok = wavOk && (! anyNan);
        checks.push_back({
            "v01_smart_ducker_wav_export", ok, ok ? 1.0 : 0.0,
            "finite WAV exports for ducking 0% & 80%",
            "wavOk=" + std::to_string(wavOk)
        });
    }

    // -------------------------------------------------------------------------
    // 6. Zero-Drift Freeze (5s active stability <= +/-1.5 dB, peak <= 0 dBFS; silent < -100 dBFS)
    // -------------------------------------------------------------------------
    {
        // 6a. Active audio -> Freeze -> 5.5s silence
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        applyV01Baseline(proc);
        setParam(proc, kDecaySecParamId, 2.2f);
        setParam(proc, kDampingParamId,  45.0f);

        const auto excite = makePinkNoiseBuffer(48000.0, 0.5, -18.0, 4242u);
        juce::AudioBuffer<float> tailSilence(2, 48000 * 6);
        tailSilence.clear();

        const auto part1 = runThroughProcessor(proc, excite, false, 256);
        setParam(proc, kFreezeParamId, 1.0f);
        const auto part2 = runThroughProcessor(proc, tailSilence, false, 256);

        writeFloat32Wav(outDir.getChildFile("v01_freeze_active.wav"), 48000.0, part2);

        // Compute per-second RMS over 5 steady seconds [0.5 s .. 5.5 s] inside part2
        std::array<double, 5> secDb {};
        double maxFreezePeak = 0.0;
        bool freezeNan = false;
        for (int sec = 0; sec < 5; ++sec)
        {
            const int i0 = static_cast<int>(48000 * (0.5 + sec));
            const int i1 = i0 + 48000;
            double sumSq = 0.0;
            for (int i = i0; i < i1; ++i)
            {
                const float l = part2.getSample(0, i);
                const float r = part2.getSample(1, i);
                if (! std::isfinite(l) || ! std::isfinite(r)) { freezeNan = true; continue; }
                maxFreezePeak = std::max({ maxFreezePeak, static_cast<double>(std::abs(l)), static_cast<double>(std::abs(r)) });
                sumSq += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
            }
            secDb[static_cast<size_t>(sec)] = 10.0 * std::log10(std::max(sumSq / 48000.0, 1e-18));
        }
        const double minSecDb = *std::min_element(secDb.begin(), secDb.end());
        const double maxSecDb = *std::max_element(secDb.begin(), secDb.end());
        const double driftDb  = maxSecDb - minSecDb;

        // 6b. Silent freeze -> 5.0 s silence must remain < -100 dBFS
        RedemptionVerbProcessor procSil;
        configureProcessor(procSil, false, 48000.0, 256);
        applyV01Baseline(procSil);
        setParam(procSil, kFreezeParamId, 1.0f);
        juce::AudioBuffer<float> pureSil(2, 48000 * 5);
        pureSil.clear();
        const auto silOut = runThroughProcessor(procSil, pureSil, false, 256);
        const auto silSt  = inspectBuffer(silOut);
        const double silPeakDb = 20.0 * std::log10(std::max(silSt.maxAbsValue, 1e-12));

        const bool ok = (! freezeNan) && (! silSt.hasNanOrInf)
                     && (driftDb <= 3.0) && (maxSecDb - secDb[0] <= 1.5 && secDb[0] - minSecDb <= 1.5)
                     && (maxFreezePeak <= 1.0) && (minSecDb > -50.0) && (silPeakDb < -100.0);

        checks.push_back({
            "v01_freeze_5s_stability_and_silent_floor", ok, driftDb,
            "5s drift <= +/-1.5 dB, peak <= 0 dBFS, silent < -100 dBFS",
            "secDb=[" + std::to_string(secDb[0]) + "," + std::to_string(secDb[4]) + "], span="
                + std::to_string(driftDb) + "dB, peak=" + std::to_string(maxFreezePeak)
                + ", silPeakDb=" + std::to_string(silPeakDb)
        });
    }

    // -------------------------------------------------------------------------
    // 7. Zipper-Free Rapid Parameter Sweeps (RV-PARAM-01 & RV-DSP-05)
    // -------------------------------------------------------------------------
    {
        struct SweepCase { const char* paramId; float vStart; float vEnd; double sweepSec; };
        const SweepCase sweeps[] = {
            { kMixParamId,        0.0f,   100.0f,  0.100 },
            { kLowCutHzParamId,   20.0f,  1000.0f, 0.100 },
            { kPreDelayMsParamId, 0.0f,   250.0f,  0.050 },
            { kSizeParamId,       0.0f,   100.0f,  0.100 }
        };

        const float ampM18 = static_cast<float>(std::pow(10.0, -18.0 / 20.0));
        double worstRatio = 0.0;
        bool allPass = true;
        std::ostringstream detailOss;

        for (const auto& sw : sweeps)
        {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, 48000.0, 256);
            applyV01Baseline(proc);
            if (std::string(sw.paramId) != kMixParamId)
                setParam(proc, kMixParamId, 50.0f);
            setParam(proc, sw.paramId, sw.vStart);

            // 0.35s pre-settle + sweep + 0.35s post-settle = ~0.8s
            const int sr = 48000;
            const int preSamples   = static_cast<int>(sr * 0.35);
            const int sweepSamples = static_cast<int>(sr * sw.sweepSec);
            const int postSamples  = static_cast<int>(sr * 0.40);
            const int totalN       = preSamples + sweepSamples + postSamples;

            const auto dry = makeSineBuffer(sr, static_cast<double>(totalN) / sr, 1000.0, ampM18, true);
            juce::AudioBuffer<float> out(2, totalN);
            juce::MidiBuffer midi;

            int offset = 0;
            while (offset < totalN)
            {
                const int n = std::min(64, totalN - offset);
                if (offset >= preSamples && offset < preSamples + sweepSamples)
                {
                    const float frac = static_cast<float>(offset - preSamples) / static_cast<float>(sweepSamples);
                    setParam(proc, sw.paramId, sw.vStart + frac * (sw.vEnd - sw.vStart));
                }
                else if (offset >= preSamples + sweepSamples)
                {
                    setParam(proc, sw.paramId, sw.vEnd);
                }

                juce::AudioBuffer<float> blk(2, n);
                blk.copyFrom(0, 0, dry, 0, offset, n);
                blk.copyFrom(1, 0, dry, 1, offset, n);
                proc.processBlock(blk, midi);
                out.copyFrom(0, offset, blk, 0, 0, n);
                out.copyFrom(1, offset, blk, 1, 0, n);
                offset += n;
            }

            const double sBefore = maxFirstDiffInRange(out, static_cast<int>(sr * 0.20), preSamples - 64);
            const double sAfter  = maxFirstDiffInRange(out, preSamples + sweepSamples + static_cast<int>(sr * 0.20), totalN - 64);
            const double sRef    = std::max({ sBefore, sAfter, 1e-6 });
            const double sSweep  = maxFirstDiffInRange(out, preSamples, preSamples + sweepSamples + static_cast<int>(sr * 0.08));
            const double ratio   = sSweep / sRef;
            worstRatio = std::max(worstRatio, ratio);
            if (inspectBuffer(out).hasNanOrInf || ratio > 2.5)
                allPass = false;

            detailOss << sw.paramId << "=" << std::fixed << std::setprecision(2) << ratio << "x ";
        }

        checks.push_back({
            "v01_rapid_sweeps_zipper_free", allPass, worstRatio,
            "max(|dy|) <= 2.5 * S_ref across mix/low_cut/pre_delay/size",
            detailOss.str()
        });
    }

    // -------------------------------------------------------------------------
    // 8. 6 Factory Presets Batch, Mix Lock, A/B Slots, .rvpreset & Corrupt Resilience
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);

        // 8a. Batch run all 6 factory presets
        const auto& factory = proc.getPresetManager().getFactoryPresets();
        bool factoryCountOk = (factory.size() == 6);
        bool factoryRunOk = true;
        const auto testBurst = makePinkNoiseBuffer(48000.0, 0.35, -18.0, 777u);
        for (int i = 0; i < static_cast<int>(factory.size()); ++i)
        {
            if (! proc.loadFactoryPreset(i))
                factoryRunOk = false;
            const auto out = runThroughProcessor(proc, testBurst, false, 256);
            if (inspectBuffer(out).hasNanOrInf)
                factoryRunOk = false;
        }

        // 8b. Mix Lock protects Mix on preset load, but A/B switch still compares Mix (RV-PARAM-03)
        setParam(proc, kMixParamId, 40.0f);
        proc.copyActiveAbToOther(); // Save mix=40% into slot B as well
        setParam(proc, kMixParamId, 100.0f);
        proc.setMixLock(true);
        proc.loadFactoryPreset(0); // 微光主唱板式 has mix=24%, decay=2.10 s
        const bool mixLockedOnPreset = (std::abs(getParam(proc, kMixParamId) - 100.0f) < 1e-3f)
                                    && (std::abs(getParam(proc, kDecaySecParamId) - 2.10f) < 0.02f);

        proc.selectAbSlot(1); // Switch to slot B (mix=40%)
        const bool abOverridesMixLock = (std::abs(getParam(proc, kMixParamId) - 40.0f) < 1e-3f);
        proc.selectAbSlot(0);
        const bool abBackOk = (std::abs(getParam(proc, kMixParamId) - 100.0f) < 1e-3f);

        // 8c. User .rvpreset save with illegal Windows filename chars, reload, no mix_lock written, delete -> 自定义
        const juce::File tmpPresetDir = outDir.getChildFile("tmp_user_presets");
        tmpPresetDir.deleteRecursively();
        juce::File savedFile;
        const juce::String rawName = juce::String::fromUTF8("我的Emo:主唱/长尾?");
        setParam(proc, kDecaySecParamId, 3.75f);
        setParam(proc, kLowCutHzParamId, 215.0f);
        const bool saveOk = proc.saveCurrentAsUserPreset(rawName, savedFile, tmpPresetDir);
        const juce::String fname = savedFile.getFileName();
        const bool cleanFnameOk = (! fname.containsAnyOf("\\/:*?\"<>|")) && fname.endsWith(".rvpreset");
        const juce::String jsonBody = savedFile.loadFileAsString();
        const bool noMixLockInFile = (! jsonBody.contains("mix_lock")) && jsonBody.contains("\"schemaVersion\": 1");

        // Change params and reload saved preset (with mixLock off)
        proc.setMixLock(false);
        setParam(proc, kDecaySecParamId, 0.50f);
        setParam(proc, kLowCutHzParamId, 50.0f);
        const bool reloadOk = proc.loadUserPresetFile(savedFile)
                           && (std::abs(getParam(proc, kDecaySecParamId) - 3.75f) < 1e-4f)
                           && (std::abs(getParam(proc, kLowCutHzParamId) - 215.0f) < 1e-3f);

        // Corrupt preset file must be rejected cleanly without mutating current params
        const juce::File corruptFile = tmpPresetDir.getChildFile("broken.rvpreset");
        corruptFile.replaceWithText("{\"schemaVersion\": 1, \"params\": { BROKEN", false, false, "\n");
        const bool corruptRejected = (! proc.loadUserPresetFile(corruptFile))
                                  && (std::abs(getParam(proc, kDecaySecParamId) - 3.75f) < 1e-4f);

        // Delete current user preset -> name falls back to 自定义
        const bool deleteOk = proc.deleteCurrentUserPreset()
                           && (proc.getCurrentPresetName() == juce::String::fromUTF8("自定义"));
        tmpPresetDir.deleteRecursively();

        // 8d. Full DAW state round-trip (bypasses mixLock) + corrupted DAW blob immunity
        proc.setMixLock(true);
        setParam(proc, kMixParamId, 63.0f);
        setParam(proc, kDecaySecParamId, 4.44f);
        juce::MemoryBlock stateBlob;
        proc.getStateInformation(stateBlob);

        setParam(proc, kMixParamId, 12.0f);
        setParam(proc, kDecaySecParamId, 0.80f);
        proc.setMixLock(true);
        proc.setStateInformation(stateBlob.getData(), static_cast<int>(stateBlob.getSize()));
        const bool dawRestoreOk = (std::abs(getParam(proc, kMixParamId) - 63.0f) < 1e-3f)
                               && (std::abs(getParam(proc, kDecaySecParamId) - 4.44f) < 0.02f)
                               && proc.isMixLock();

        const unsigned char garbage[12] = { 0xff, 0x00, 0xde, 0xad, 0xbe, 0xef, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
        proc.setStateInformation(garbage, 12);
        const bool dawCorruptSafe = (std::abs(getParam(proc, kDecaySecParamId) - 4.44f) < 0.02f);

        const bool ok = factoryCountOk && factoryRunOk && mixLockedOnPreset && abOverridesMixLock && abBackOk
                     && saveOk && cleanFnameOk && noMixLockInFile && reloadOk && corruptRejected && deleteOk
                     && dawRestoreOk && dawCorruptSafe;
        checks.push_back({
            "v01_presets_mixlock_ab_and_state_resilience", ok, ok ? 6.0 : 0.0,
            "6 presets, Mix Lock, A/B, safe .rvpreset, DAW restore & corrupt immunity",
            "factory=" + std::to_string(factory.size()) + ", mixLock=" + std::to_string(mixLockedOnPreset)
                + ", ab=" + std::to_string(abOverridesMixLock) + ", file=" + std::to_string(cleanFnameOk && reloadOk)
                + ", del=" + std::to_string(deleteOk) + ", daw=" + std::to_string(dawRestoreOk && dawCorruptSafe)
        });
    }

    // -------------------------------------------------------------------------
    // 9. Mono->Stereo, Variable Blocks (17..733), Silence, Soft Limiter, & Zero-FIFO Gate
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, true, 48000.0, 256);
        applyV01Baseline(proc);
        setParam(proc, kMixParamId, 100.0f);

        const auto monoIn = makePinkNoiseBuffer(48000.0, 0.5, -18.0, 31415u);
        const auto m2sOut = runThroughProcessor(proc, monoIn, true, 256, 5150u); // variable blocks 17..733 in M2S!
        const auto m2sSt  = inspectBuffer(m2sOut);
        double lrDiffRms = 0.0;
        for (int i = 0; i < m2sOut.getNumSamples(); ++i)
        {
            const double d = m2sOut.getSample(0, i) - m2sOut.getSample(1, i);
            lrDiffRms += d * d;
        }
        lrDiffRms = std::sqrt(lrDiffRms / std::max(1, m2sOut.getNumSamples()));
        const bool m2sStereoWetOk = (! m2sSt.hasNanOrInf) && (m2sSt.rmsLinear > 1e-3) && (lrDiffRms > 1e-3);

        // Zero-FIFO gate when editorVisible == false
        proc.setEditorVisible(false);
        const auto fifoBefore = proc.getSpectrumFifo().getTotalPushedSamples();
        const auto blk = makeSineBuffer(48000.0, 256.0 / 48000.0, 440.0, 0.5f, true);
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> work(2, 256);
        work.makeCopyOf(blk, true);
        proc.processBlock(work, midi);
        const bool fifoHiddenSkipped = (proc.getSpectrumFifo().getTotalPushedSamples() == fifoBefore);

        proc.setEditorVisible(true);
        work.makeCopyOf(blk, true);
        proc.processBlock(work, midi);
        const bool fifoVisiblePushed = (proc.getSpectrumFifo().getTotalPushedSamples() == fifoBefore + 256);

        // Extreme +12 dBFS burst & NaN -> bounded <= +6 dBFS (2.0) and finite
        juce::AudioBuffer<float> extreme(2, 512);
        for (int i = 0; i < 512; ++i)
        {
            float v = (i < 128) ? ((i % 16 < 8) ? 4.0f : -4.0f) : 0.0f;
            if (i == 200) v = std::numeric_limits<float>::quiet_NaN();
            if (i == 201) v = std::numeric_limits<float>::infinity();
            extreme.setSample(0, i, v);
            extreme.setSample(1, i, v);
        }
        const auto extOut = runThroughProcessor(proc, extreme, false, 193);
        const auto extSt  = inspectBuffer(extOut);
        const bool extSafe = (! extSt.hasNanOrInf) && (extSt.maxAbsValue <= 2.00001);

        // Render live v0.1 UI preview PNG at 125% (1200x700) after loading preset 0 & feeding audio
        bool uiOk = false;
        {
            RedemptionVerbProcessor uiProc;
            configureProcessor(uiProc, false, 48000.0, 256);
            uiProc.loadFactoryPreset(0);
            uiProc.setEditorVisible(true);
            const auto uiAudio = makePinkNoiseBuffer(48000.0, 0.25, -14.0, 888u);
            runThroughProcessor(uiProc, uiAudio, false, 256);

            std::unique_ptr<juce::AudioProcessorEditor> rawEd(uiProc.createEditor());
            if (auto* ed = dynamic_cast<RedemptionVerbEditor*>(rawEd.get()))
            {
                ed->applyUiScale(1.25f, false);
                juce::Image snap(juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true, juce::SoftwareImageType());
                {
                    juce::Graphics g(snap);
                    ed->paintEntireComponent(g, true);
                }
                if (auto stream = outDir.getChildFile("ui_preview_v01.png").createOutputStream())
                {
                    stream->setPosition(0);
                    stream->truncate();
                    juce::PNGImageFormat pngFmt;
                    pngFmt.writeImageToStream(snap, *stream);
                }
                ed->setVisible(false);
                ed->visibilityChanged();
                uiOk = (! uiProc.isEditorVisible());
            }
        }

        const bool ok = m2sStereoWetOk && fifoHiddenSkipped && fifoVisiblePushed && extSafe && uiOk;
        checks.push_back({
            "v01_m2s_varblocks_limiter_and_zero_fifo_gate", ok, ok ? 1.0 : 0.0,
            "M2S lush stereo wet, hidden skips FIFO, extreme <= +6 dBFS",
            "m2s=" + std::to_string(m2sStereoWetOk) + ", fifoSkip=" + std::to_string(fifoHiddenSkipped)
                + ", fifoPush=" + std::to_string(fifoVisiblePushed) + ", extSafe=" + std::to_string(extSafe)
        });
    }

    // -------------------------------------------------------------------------
    // 10. Single-Core Release CPU Timing Budget (< 133 us at 48 kHz / 256 samples)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        proc.loadFactoryPreset(0); // Realistic active Plate + Warm Color + SmartDucker + Low/High Cut SVF
        proc.setEditorVisible(false);

        const auto srcBlock = makePinkNoiseBuffer(48000.0, 256.0 / 48000.0, -18.0, 999u);
        juce::AudioBuffer<float> work(2, 256);
        juce::MidiBuffer midi;

        for (int i = 0; i < 100; ++i)
        {
            work.copyFrom(0, 0, srcBlock, 0, 0, 256);
            work.copyFrom(1, 0, srcBlock, 1, 0, 256);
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

        benchmarkAvgBlockUs = std::chrono::duration<double, std::micro>(t1 - t0).count() / static_cast<double>(kIters);
        const bool ok = (benchmarkAvgBlockUs < 133.0);
        checks.push_back({
            "v01_cpu_single_core_48k_256", ok, benchmarkAvgBlockUs,
            "< 133.0 us/block (2.5% RT budget)",
            "avg_us=" + std::to_string(benchmarkAvgBlockUs)
        });
    }

    return writeSummaryAndReturn(outDir, "v0.1", benchmarkAvgBlockUs, checks);
}

} // namespace

int main(int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    std::string stage = "v0.1";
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
    if (stage == "v0.1")
        return runV01(outDir);

    std::cerr << "[ERROR] Stage '" << stage
              << "' is not implemented yet. Currently built at v0.1; run with --stage phase0 or --stage v0.1.\n";
    return 2;
}
