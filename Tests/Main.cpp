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
#include <set>
#include <sstream>
#include <string>
#include <thread>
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
    setParam(proc, kColorModeParamId,     0.0f);     // Clean
    setParam(proc, kWidthParamId,         100.0f);   // 100% natural stereo
    setParam(proc, kBassMultParamId,      1.00f);    // 1.00x unity LF decay
    setParam(proc, kShimmerAmountParamId, 35.0f);    // 35%
    setParam(proc, kShimmerPitchParamId,  0.0f);     // +12st
    setParam(proc, kBypassParamId,        0.0f);     // Active (not bypassed)
    setParam(proc, kLowCutSlopeParamId,   0.0f);     // 12 dB/oct
    setParam(proc, kHighCutSlopeParamId,  0.0f);     // 12 dB/oct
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
    // 6. Click-Free Bypass & Dry Passthrough Verification (Freeze retired in v1.0)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        applyV01Baseline(proc);
        setParam(proc, kBypassParamId, 1.0f);
        const auto dry = makeSineBuffer(48000.0, 0.5, 1000.0, 0.5f, false);
        const auto out = runThroughProcessor(proc, dry, false, 256);
        const auto st  = compareBuffers(dry, out);
        const bool wavOk = writeFloat32Wav(outDir.getChildFile("v01_bypass_dry.wav"), 48000.0, dry)
                        && writeFloat32Wav(outDir.getChildFile("v01_bypass_out.wav"), 48000.0, out);
        const bool ok  = wavOk && (! st.hasNanOrInf) && (st.maxAbsError < 1e-6);
        checks.push_back({
            "v01_bypass_transparent_passthrough", ok, st.maxAbsError,
            "maxAbsError < 1e-6 when bypassed + WAV export",
            "err=" + std::to_string(st.maxAbsError) + ", wavOk=" + std::to_string(wavOk)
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

        // 8a. Batch run factory presets (at least 6 from v0.1 onward)
        const auto& factory = proc.getPresetManager().getFactoryPresets();
        bool factoryCountOk = (factory.size() >= 6);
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

//==============================================================================
// Stage: v0.2 (Phase 2 Multi-Space FDN + Three-Way Calibration + Width/Phase)
//==============================================================================
int runV02(const juce::File& outDir)
{
    using namespace redemption::presets;
    outDir.createDirectory();
    std::vector<CheckResult> checks;
    double benchmarkAvgBlockUs = 0.0;

    // -------------------------------------------------------------------------
    // 1. APVTS 14-Param Contract + v0.1 Backward State Migration (RV-PARAM-02)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        bool allPresent = true;
        for (const char* id : kV02ParamIds)
        {
            if (proc.getAPVTS().getParameter(id) == nullptr || proc.getAPVTS().getRawParameterValue(id) == nullptr)
                allPresent = false;
        }
        auto* modeChoice = dynamic_cast<juce::AudioParameterChoice*>(proc.getAPVTS().getParameter(kModeParamId));
        auto* widthP     = proc.getAPVTS().getParameter(kWidthParamId);
        const bool namesOk = (modeChoice != nullptr && modeChoice->choices.size() == 8
                           && widthP != nullptr && widthP->getName(64) == juce::String::fromUTF8("立体声宽度"));
        const bool noMixLockInApvts = (proc.getAPVTS().getParameter("mix_lock") == nullptr);

        // Simulate loading a legacy v0.1 DAW state JSON that lacks `width`
        setParam(proc, kWidthParamId, 35.0f);
        const std::string legacyV01Json = R"({
            "schemaVersion": 1,
            "plugin": "RedemptionVerb",
            "version": "0.1.0",
            "currentPresetName": "贴耳主唱",
            "mixLock": false,
            "activeAbSlot": 0,
            "params": {
                "mode": 0.0,
                "mix": 33.0,
                "pre_delay_ms": 28.0,
                "pre_delay_sync": 0.0,
                "decay_sec": 2.40,
                "size": 55.0,
                "damping": 42.0,
                "mod_depth": 28.0,
                "low_cut_hz": 160.0,
                "high_cut_hz": 9500.0,
                "ducking": 35.0,
                "color_mode": 1.0,
                "freeze": 0.0
            }
        })";
        proc.setStateInformation(legacyV01Json.data(), static_cast<int>(legacyV01Json.size()));
        const bool legacyRestoredOk = (std::abs(getParam(proc, kMixParamId) - 33.0f) < 1e-3f)
                                   && (std::abs(getParam(proc, kDecaySecParamId) - 2.40f) < 0.02f)
                                   && (std::abs(getParam(proc, kWidthParamId) - 100.0f) < 1e-3f);

        const bool ok = allPresent && namesOk && noMixLockInApvts && legacyRestoredOk;
        checks.push_back({
            "v02_apvts_14_params_and_v01_migration", ok, ok ? 14.0 : 0.0,
            "14 params, width defaults to 100% on v0.1 state load",
            "allPresent=" + std::to_string(allPresent) + ", namesOk=" + std::to_string(namesOk)
                + ", legacyWidth=" + std::to_string(getParam(proc, kWidthParamId))
        });
    }

    // -------------------------------------------------------------------------
    // 2. All 6 Modes IR (5.5s), Pink Noise (3.0s, width=100% & 0%), & FDN Multi-SR/Size
    // -------------------------------------------------------------------------
    {
        const auto pinkDry = makePinkNoiseBuffer(48000.0, 3.0, -18.0, 202602u);
        const auto imp48   = makeImpulseBuffer(48000.0, 5.5, 64);

        bool allWavOk = true;
        bool anyNan = false;
        double maxDc = 0.0;
        double worstMonoDiffDb = -200.0;
        double worstMonoDropDb = 0.0;
        std::ostringstream monoOss;

        for (int m = 0; m <= 5; ++m)
        {
            // 2a. Impulse response (decay = 2.0s baseline)
            {
                RedemptionVerbProcessor proc;
                configureProcessor(proc, false, 48000.0, 256);
                applyV01Baseline(proc);
                setParam(proc, kModeParamId, static_cast<float>(m));
                const auto irOut = runThroughProcessor(proc, imp48, false, 256);
                const auto st = inspectBuffer(irOut);
                maxDc = std::max(maxDc, st.dcMeanAbs);
                anyNan = anyNan || st.hasNanOrInf;
                allWavOk = allWavOk && (st.rmsLinear > 1e-4)
                        && writeFloat32Wav(outDir.getChildFile("v02_ir_mode" + juce::String(m) + ".wav"), 48000.0, irOut);
            }

            // 2b. Stereo pink noise (width = 100%)
            double stereoRmsDb = -120.0;
            {
                RedemptionVerbProcessor proc;
                configureProcessor(proc, false, 48000.0, 256);
                applyV01Baseline(proc);
                setParam(proc, kModeParamId, static_cast<float>(m));
                setParam(proc, kWidthParamId, 100.0f);
                const auto wet = runThroughProcessor(proc, pinkDry, false, 256);
                const auto st = inspectBuffer(wet);
                anyNan = anyNan || st.hasNanOrInf;
                allWavOk = allWavOk && writeFloat32Wav(outDir.getChildFile("v02_pink_mode" + juce::String(m) + ".wav"), 48000.0, wet);

                // Steady RMS over [0.8s .. 3.0s]
                double sumSq = 0.0;
                const int i0 = static_cast<int>(48000 * 0.8);
                const int cnt = wet.getNumSamples() - i0;
                for (int i = i0; i < wet.getNumSamples(); ++i)
                {
                    const double l = wet.getSample(0, i);
                    const double r = wet.getSample(1, i);
                    sumSq += 0.5 * (l * l + r * r);
                }
                stereoRmsDb = 10.0 * std::log10(std::max(sumSq / std::max(1, cnt), 1e-18));
            }

            // 2c. Strict Mono (width = 0%)
            {
                RedemptionVerbProcessor proc;
                configureProcessor(proc, false, 48000.0, 256);
                applyV01Baseline(proc);
                setParam(proc, kModeParamId, static_cast<float>(m));
                setParam(proc, kWidthParamId, 0.0f);
                const auto mono = runThroughProcessor(proc, pinkDry, false, 256);
                const auto st = inspectBuffer(mono);
                anyNan = anyNan || st.hasNanOrInf;
                allWavOk = allWavOk && writeFloat32Wav(outDir.getChildFile("v02_mono_mode" + juce::String(m) + ".wav"), 48000.0, mono);

                double sumSq = 0.0, diffSq = 0.0;
                const int i0 = static_cast<int>(48000 * 0.8);
                const int cnt = mono.getNumSamples() - i0;
                for (int i = i0; i < mono.getNumSamples(); ++i)
                {
                    const double l = mono.getSample(0, i);
                    const double r = mono.getSample(1, i);
                    sumSq  += 0.5 * (l * l + r * r);
                    diffSq += (l - r) * (l - r);
                }
                const double monoRmsDb = 10.0 * std::log10(std::max(sumSq / std::max(1, cnt), 1e-18));
                const double diffDb    = 10.0 * std::log10(std::max(diffSq / std::max(1, cnt), 1e-24));
                const double dropDb    = stereoRmsDb - monoRmsDb;
                worstMonoDiffDb = std::max(worstMonoDiffDb, diffDb);
                worstMonoDropDb = std::max(worstMonoDropDb, dropDb);
                monoOss << "m" << m << "(drop=" << std::fixed << std::setprecision(2) << dropDb << "dB) ";
            }
        }

        // 2d. FDN Hall Multi-SR (44.1 / 96 kHz) & Size (10% / 90%) RT60 exports
        struct FdnIrCase { double sr; float sizePct; const char* fname; };
        const FdnIrCase fdnCases[] = {
            { 44100.0, 55.0f, "v02_ir_hall_44100.wav"  },
            { 96000.0, 55.0f, "v02_ir_hall_96000.wav"  },
            { 48000.0, 10.0f, "v02_ir_hall_size10.wav" },
            { 48000.0, 90.0f, "v02_ir_hall_size90.wav" }
        };
        for (const auto& fc : fdnCases)
        {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, fc.sr, 256);
            applyV01Baseline(proc);
            setParam(proc, kModeParamId, 3.0f); // Hall
            setParam(proc, kSizeParamId, fc.sizePct);
            const auto imp = makeImpulseBuffer(fc.sr, 5.5, 64);
            const auto wet = runThroughProcessor(proc, imp, false, 256);
            const auto st  = inspectBuffer(wet);
            maxDc = std::max(maxDc, st.dcMeanAbs);
            anyNan = anyNan || st.hasNanOrInf;
            allWavOk = allWavOk && (st.rmsLinear > 1e-4) && writeFloat32Wav(outDir.getChildFile(fc.fname), fc.sr, wet);
        }

        const bool ok = allWavOk && (! anyNan) && (maxDc < 1e-4)
                     && (worstMonoDiffDb < -90.0) && (worstMonoDropDb <= 4.5);
        checks.push_back({
            "v02_6modes_export_dc_and_mono_fold", ok, worstMonoDropDb,
            "all 6 modes DC < 1e-4, width=0% L-R < -90 dBFS & drop <= 4.5 dB",
            "maxDc=" + std::to_string(maxDc) + ", worstLminusR=" + std::to_string(worstMonoDiffDb) + "dB, " + monoOss.str()
        });
    }

    // -------------------------------------------------------------------------
    // 3. Rapid Mode Switching inside 100 ms: plate -> room -> hall -> cathedral
    //    (exercises dual FDN Slot A/B crossfade + mid-fade pendingMode queue!)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        const int sr = 48000;
        configureProcessor(proc, false, sr, 256);
        applyV01Baseline(proc);
        setParam(proc, kModeParamId, 0.0f); // Start in Plate

        const float ampM18 = static_cast<float>(std::pow(10.0, -18.0 / 20.0));
        const int totalN = static_cast<int>(sr * 1.20);
        const auto dry = makeSineBuffer(sr, 1.20, 1000.0, ampM18, true);
        juce::AudioBuffer<float> out(2, totalN);
        juce::MidiBuffer midi;

        // Schedule 3 transitions within 70 ms (< 100 ms):
        //   t = 0.350 s: Plate (0) -> Room (1)
        //   t = 0.362 s: Room (1)  -> Hall (3) [arrives mid-20ms-fade -> queues in pendingMode!]
        //   t = 0.415 s: Hall (3)  -> Cathedral (4) [FDN Slot A <-> Slot B crossfade!]
        const int tSw1 = static_cast<int>(sr * 0.350);
        const int tSw2 = static_cast<int>(sr * 0.362);
        const int tSw3 = static_cast<int>(sr * 0.415);

        int offset = 0;
        while (offset < totalN)
        {
            const int n = std::min(64, totalN - offset);
            if (offset >= tSw3)      setParam(proc, kModeParamId, 4.0f);
            else if (offset >= tSw2) setParam(proc, kModeParamId, 3.0f);
            else if (offset >= tSw1) setParam(proc, kModeParamId, 1.0f);

            juce::AudioBuffer<float> blk(2, n);
            blk.copyFrom(0, 0, dry, 0, offset, n);
            blk.copyFrom(1, 0, dry, 1, offset, n);
            proc.processBlock(blk, midi);
            out.copyFrom(0, offset, blk, 0, 0, n);
            out.copyFrom(1, offset, blk, 1, 0, n);
            offset += n;
        }

        writeFloat32Wav(outDir.getChildFile("v02_mode_switch_100ms.wav"), sr, out);

        const auto st = inspectBuffer(out);
        const double sBefore = maxFirstDiffInRange(out, static_cast<int>(sr * 0.20), tSw1 - 64);
        const double sAfter  = maxFirstDiffInRange(out, static_cast<int>(sr * 0.70), totalN - 64);
        const double sRef    = std::max({ sBefore, sAfter, 1e-6 });
        const double sSwitch = maxFirstDiffInRange(out, tSw1, static_cast<int>(sr * 0.55));
        const double ratio   = sSwitch / sRef;

        // Check no isolated 2nd-diff discontinuity spike (> 3.5x steady 2nd-diff ref)
        auto maxSecondDiff = [&](int a, int b) {
            double m = 0.0;
            for (int i = std::max(2, a); i <= std::min(totalN - 1, b); ++i)
            {
                const double d2L = std::abs(out.getSample(0, i) - 2.0 * out.getSample(0, i - 1) + out.getSample(0, i - 2));
                const double d2R = std::abs(out.getSample(1, i) - 2.0 * out.getSample(1, i - 1) + out.getSample(1, i - 2));
                m = std::max({ m, d2L, d2R });
            }
            return m;
        };
        const double d2Ref = std::max({ maxSecondDiff(static_cast<int>(sr * 0.20), tSw1 - 64),
                                        maxSecondDiff(static_cast<int>(sr * 0.70), totalN - 64), 1e-6 });
        const double d2Sw  = maxSecondDiff(tSw1, static_cast<int>(sr * 0.55));
        const double d2Ratio = d2Sw / d2Ref;

        const bool landedOnCathedral = (proc.getActiveResolvedModeIndex() == 4);
        const bool ok = (! st.hasNanOrInf) && landedOnCathedral && (ratio <= 2.5) && (d2Ratio <= 4.0);
        checks.push_back({
            "v02_rapid_mode_switch_100ms_click_free", ok, ratio,
            "max(|dy|) <= 2.5 * S_ref, no 2nd-diff spike, pendingMode lands on Cathedral",
            "d1_ratio=" + std::to_string(ratio) + "x, d2_ratio=" + std::to_string(d2Ratio)
                + "x, activeMode=" + std::to_string(proc.getActiveResolvedModeIndex())
        });
    }

    // -------------------------------------------------------------------------
    // 4 & 5. Legacy Freeze Retired at v1.0 (EngineSwitcher remains active & tested via rapid switch)
    // -------------------------------------------------------------------------

    // -------------------------------------------------------------------------
    // 6. Width Sweep (0% -> 150%) Zipper-Free & Live Correlation Telemetry
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        const int sr = 48000;
        configureProcessor(proc, false, sr, 256);
        applyV01Baseline(proc);
        setParam(proc, kModeParamId, 3.0f); // Hall
        setParam(proc, kWidthParamId, 0.0f);
        proc.setEditorVisible(true);

        const auto pink = makePinkNoiseBuffer(sr, 0.4, -18.0, 3333u);
        runThroughProcessor(proc, pink, false, 256);
        const float corrMono = proc.getStereoCorrelation();

        setParam(proc, kWidthParamId, 100.0f);
        runThroughProcessor(proc, pink, false, 256);
        const float corrStereo = proc.getStereoCorrelation();

        // Rapid width 0% -> 150% sweep on 1 kHz sine
        RedemptionVerbProcessor procSw;
        configureProcessor(procSw, false, sr, 256);
        applyV01Baseline(procSw);
        setParam(procSw, kModeParamId, 3.0f);
        setParam(procSw, kWidthParamId, 0.0f);

        const int preN = static_cast<int>(sr * 0.35);
        const int swN  = static_cast<int>(sr * 0.10);
        const int totN = preN + swN + static_cast<int>(sr * 0.40);
        const auto dry = makeSineBuffer(sr, static_cast<double>(totN) / sr, 1000.0,
                                        static_cast<float>(std::pow(10.0, -18.0 / 20.0)), true);
        juce::AudioBuffer<float> out(2, totN);
        juce::MidiBuffer midi;
        int off = 0;
        while (off < totN)
        {
            const int n = std::min(64, totN - off);
            if (off >= preN && off < preN + swN)
                setParam(procSw, kWidthParamId, 150.0f * static_cast<float>(off - preN) / static_cast<float>(swN));
            else if (off >= preN + swN)
                setParam(procSw, kWidthParamId, 150.0f);

            juce::AudioBuffer<float> blk(2, n);
            blk.copyFrom(0, 0, dry, 0, off, n);
            blk.copyFrom(1, 0, dry, 1, off, n);
            procSw.processBlock(blk, midi);
            out.copyFrom(0, off, blk, 0, 0, n);
            out.copyFrom(1, off, blk, 1, 0, n);
            off += n;
        }
        const double sRef = std::max({ maxFirstDiffInRange(out, static_cast<int>(sr * 0.20), preN - 64),
                                       maxFirstDiffInRange(out, preN + swN + static_cast<int>(sr * 0.20), totN - 64), 1e-6 });
        const double ratio = maxFirstDiffInRange(out, preN, preN + swN + static_cast<int>(sr * 0.08)) / sRef;

        const bool ok = (corrMono > 0.99f) && (corrStereo > -0.1f && corrStereo < 0.85f)
                     && (! inspectBuffer(out).hasNanOrInf) && (ratio <= 2.5);
        checks.push_back({
            "v02_width_sweep_and_phase_telemetry", ok, ratio,
            "mono corr > 0.99, stereo corr in (-0.1, 0.85), sweep <= 2.5*S_ref",
            "corrMono=" + std::to_string(corrMono) + ", corrStereo=" + std::to_string(corrStereo)
                + ", sweepRatio=" + std::to_string(ratio) + "x"
        });
    }

    // -------------------------------------------------------------------------
    // 7. 12 Factory Presets Batch (all 6 modes covered) + Live v0.2 UI Snapshot
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        const auto& factory = proc.getPresetManager().getFactoryPresets();
        std::array<bool, 6> modeCovered {};
        bool allRunOk = (factory.size() >= 12);
        const auto testBurst = makePinkNoiseBuffer(48000.0, 0.30, -18.0, 777u);
        for (int i = 0; i < static_cast<int>(factory.size()); ++i)
        {
            if (! proc.loadFactoryPreset(i))
                allRunOk = false;
            const int m = factory[static_cast<size_t>(i)].getModeIndex();
            if (m >= 0 && m < 6)
                modeCovered[static_cast<size_t>(m)] = true;
            const auto out = runThroughProcessor(proc, testBurst, false, 256);
            const auto st = inspectBuffer(out);
            if (st.hasNanOrInf || st.rmsLinear < 1e-4)
                allRunOk = false;
        }
        bool all6Covered = true;
        for (bool b : modeCovered) all6Covered = all6Covered && b;

        // Render live v0.2 UI preview PNG at 125% (1200x700) on Hall preset (index 3: 副歌大厅)
        bool uiOk = false;
        {
            RedemptionVerbProcessor uiProc;
            configureProcessor(uiProc, false, 48000.0, 256);
            uiProc.loadFactoryPreset(3); // 副歌大厅 [大厅 Hall]
            uiProc.setEditorVisible(true);
            const auto uiAudio = makePinkNoiseBuffer(48000.0, 0.30, -14.0, 888u);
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
                if (auto stream = outDir.getChildFile("ui_preview_v02.png").createOutputStream())
                {
                    stream->setPosition(0);
                    stream->truncate();
                    juce::PNGImageFormat pngFmt;
                    pngFmt.writeImageToStream(snap, *stream);
                }

                // Also render visual preview of the redesigned Cyberpunk HUD PopupMenus (Mode + Preset + Submenu)
                // anchored at exact y = 45 logical baseline to verify pixel-locked alignment & aesthetics
                {
                    juce::Image popupSnap = snap.createCopy();
                    juce::Graphics pg(popupSnap);
                    pg.addTransform(juce::AffineTransform::scale(1.25f, 1.25f));

                    redemption::ui::CyberLookAndFeel lnf;
                    auto paintMockMenu = [&](int mx, int my, int mw, const juce::String& hdr,
                                             const std::vector<std::tuple<juce::String, bool, bool, bool>>& rows)
                    {
                        const int pad = lnf.getPopupMenuBorderSize();
                        int mh = pad * 2 + (hdr.isNotEmpty() ? 24 : 0);
                        for (const auto& r : rows)
                            mh += (std::get<0>(r) == "---") ? 9 : 30;

                        juce::Graphics::ScopedSaveState ss(pg);
                        pg.setOrigin(mx, my);
                        lnf.drawPopupMenuBackground(pg, mw, mh);
                        int cy = pad;
                        if (hdr.isNotEmpty())
                        {
                            lnf.drawPopupMenuSectionHeader(pg, juce::Rectangle<int>(pad, cy, mw - pad * 2, 24), hdr);
                            cy += 24;
                        }
                        for (const auto& [txt, ticked, hi, sub] : rows)
                        {
                            const bool sep = (txt == "---");
                            const int rh = sep ? 9 : 30;
                            lnf.drawPopupMenuItem(pg, juce::Rectangle<int>(pad, cy, mw - pad * 2, rh),
                                                  sep, true, hi, ticked, sub, txt, {}, nullptr, nullptr);
                            cy += rh;
                        }
                    };

                    paintMockMenu(188, 45, 186, juce::String::fromUTF8("混响空间 // ENGINE"), {
                        { juce::String::fromUTF8("板式\tPlate"),     false, false, false },
                        { juce::String::fromUTF8("房间\tRoom"),      false, false, false },
                        { juce::String::fromUTF8("混响室\tChamber"), false, true,  false },
                        { juce::String::fromUTF8("大厅\tHall"),      true,  false, false },
                        { juce::String::fromUTF8("教堂\tCathedral"), false, false, false },
                        { juce::String::fromUTF8("深空\tSpace"),     false, false, false }
                    });

                    paintMockMenu(460, 45, 204, juce::String::fromUTF8("按用途浏览 // PRESETS"), {
                        { juce::String::fromUTF8("主唱与和声\t4"),   false, true,  true  },
                        { juce::String::fromUTF8("鼓组与打击\t2"),   false, false, true  },
                        { juce::String::fromUTF8("合成器与键盘\t3"), false, false, true  },
                        { juce::String::fromUTF8("氛围与特色\t2"),   false, false, true  },
                        { juce::String::fromUTF8("发送轨通用\t1"),   false, false, true  },
                        { "---",                                     false, false, false },
                        { juce::String::fromUTF8("按混响空间浏览"),   false, false, true  },
                        { "---",                                     false, false, false },
                        { juce::String::fromUTF8("保存当前预设..."),  false, false, false }
                    });

                    paintMockMenu(666, 72, 260, {}, {
                        { juce::String::fromUTF8("贴耳主唱\t板式 Plate · 2.1s"),      false, false, false },
                        { juce::String::fromUTF8("抒情主唱\t板式 Plate · 3.4s"),      false, false, false },
                        { juce::String::fromUTF8("温暖人声\t混响室 Chamber · 1.6s"),  false, true,  false },
                        { juce::String::fromUTF8("副歌主唱\t大厅 Hall · 2.9s"),       true,  false, false }
                    });

                    if (auto stream = outDir.getChildFile("ui_popup_preview_v02.png").createOutputStream())
                    {
                        stream->setPosition(0);
                        stream->truncate();
                        juce::PNGImageFormat pngFmt;
                        pngFmt.writeImageToStream(popupSnap, *stream);
                    }
                }
                ed->setVisible(false);
                ed->visibilityChanged();
                uiOk = (! uiProc.isEditorVisible());
            }
        }

        const bool ok = allRunOk && all6Covered && uiOk;
        checks.push_back({
            "v02_12_presets_all_6_modes_and_ui_snapshot", ok, static_cast<double>(factory.size()),
            "12 presets covering all 6 modes (0..5) + v0.2 UI PNG",
            "count=" + std::to_string(factory.size()) + ", all6Covered=" + std::to_string(all6Covered)
                + ", uiOk=" + std::to_string(uiOk)
        });
    }

    // -------------------------------------------------------------------------
    // 8. Single-Core Release CPU Timing Budget (< 240 us at 48 kHz / 256 samples, 8ch FDN Hall)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        proc.loadFactoryPreset(3); // 副歌大厅: 8ch FDN Hall + Warm Color + Width + SmartDucker + SVF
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
        const bool ok = (benchmarkAvgBlockUs < 240.0);
        checks.push_back({
            "v02_cpu_single_core_48k_256_fdn", ok, benchmarkAvgBlockUs,
            "< 240.0 us/block (4.5% RT budget, 8ch FDN full chain)",
            "avg_us=" + std::to_string(benchmarkAvgBlockUs)
        });
    }

    return writeSummaryAndReturn(outDir, "v0.2", benchmarkAvgBlockUs, checks);
}

//==============================================================================
// Stage: v0.3 (Phase 3 Shimmer / Nonlin + bass_mult + 1D Drag EQ + Multi-Scale)
//==============================================================================
int runV03(const juce::File& outDir)
{
    using namespace redemption::presets;
    outDir.createDirectory();
    std::vector<CheckResult> checks;
    double benchmarkAvgBlockUs = 0.0;

    // -------------------------------------------------------------------------
    // 1. Full 17-Param APVTS Contract + Legacy v0.1/v0.2 Backward Migration
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        bool allPresent = true;
        for (const char* id : kV03ParamIds)
        {
            if (proc.getAPVTS().getParameter(id) == nullptr || proc.getAPVTS().getRawParameterValue(id) == nullptr)
                allPresent = false;
        }
        auto* bassP  = proc.getAPVTS().getParameter(kBassMultParamId);
        auto* sAmtP  = proc.getAPVTS().getParameter(kShimmerAmountParamId);
        auto* sPitP  = dynamic_cast<juce::AudioParameterChoice*>(proc.getAPVTS().getParameter(kShimmerPitchParamId));
        const bool namesOk = (bassP != nullptr && bassP->getName(64) == juce::String::fromUTF8("低频倍率")
                           && sAmtP != nullptr && sAmtP->getName(64) == juce::String::fromUTF8("仙气比例")
                           && sPitP != nullptr && sPitP->getName(64) == juce::String::fromUTF8("仙气音程")
                           && sPitP->choices.size() == 3);
        const bool noMixLock = (proc.getAPVTS().getParameter("mix_lock") == nullptr);

        // Mutate new v0.3 params away from default, then load a legacy v0.1 state -> must reset new params to defaults!
        setParam(proc, kWidthParamId, 40.0f);
        setParam(proc, kBassMultParamId, 1.75f);
        setParam(proc, kShimmerAmountParamId, 90.0f);
        setParam(proc, kShimmerPitchParamId, 2.0f);

        const std::string legacyV01 = R"({
            "schemaVersion": 1,
            "plugin": "RedemptionVerb",
            "version": "0.1.0",
            "currentPresetName": "贴耳主唱",
            "mixLock": false,
            "activeAbSlot": 0,
            "params": {
                "mode": 0.0, "mix": 24.0, "pre_delay_ms": 28.0, "pre_delay_sync": 0.0,
                "decay_sec": 2.10, "size": 55.0, "damping": 42.0, "mod_depth": 28.0,
                "low_cut_hz": 160.0, "high_cut_hz": 9500.0, "ducking": 35.0, "color_mode": 1.0, "freeze": 0.0
            }
        })";
        proc.setStateInformation(legacyV01.data(), static_cast<int>(legacyV01.size()));
        const bool migratedOk = (std::abs(getParam(proc, kWidthParamId) - 100.0f) < 1e-3f)
                             && (std::abs(getParam(proc, kBassMultParamId) - 1.00f) < 1e-3f)
                             && (std::abs(getParam(proc, kShimmerAmountParamId) - 35.0f) < 1e-3f)
                             && (std::abs(getParam(proc, kShimmerPitchParamId) - 0.0f) < 1e-3f);

        const bool ok = allPresent && namesOk && noMixLock && migratedOk;
        checks.push_back({
            "v03_apvts_17_params_and_legacy_migration", ok, ok ? 17.0 : 0.0,
            "all 17 pure DSP params + v0.1 state defaults new params",
            "allPresent=" + std::to_string(allPresent) + ", namesOk=" + std::to_string(namesOk)
                + ", migratedOk=" + std::to_string(migratedOk)
        });
    }

    // -------------------------------------------------------------------------
    // 2. Shimmer: 440 Hz (+12st / +7st / Dual) Export + 10s Extreme Stability + Freeze
    // -------------------------------------------------------------------------
    {
        const double sr = 48000.0;
        const float ampM18 = static_cast<float>(std::pow(10.0, -18.0 / 20.0));
        // 1.0 s 440 Hz tone + 3.5 s silence = 4.5 s total (Python analyzes t = 1.0..4.0 s window)
        juce::AudioBuffer<float> tone440(2, static_cast<int>(sr * 4.5));
        tone440.clear();
        const int toneN = static_cast<int>(sr * 1.0);
        for (int i = 0; i < toneN; ++i)
        {
            const float env = (i < 240) ? (static_cast<float>(i) / 240.0f)
                            : ((i > toneN - 240) ? (static_cast<float>(toneN - i) / 240.0f) : 1.0f);
            const float s = ampM18 * env * static_cast<float>(std::sin(2.0 * kPi * 440.0 * static_cast<double>(i) / sr));
            tone440.setSample(0, i, s);
            tone440.setSample(1, i, s);
        }

        bool wavOk = true;
        bool anyNan = false;
        const std::array<std::pair<int, const char*>, 3> pitchRuns {{
            { 0, "v03_shimmer_440_oct.wav"   },
            { 1, "v03_shimmer_440_fifth.wav" },
            { 2, "v03_shimmer_440_dual.wav"  }
        }};
        for (const auto& [pIdx, fname] : pitchRuns)
        {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, sr, 256);
            applyV01Baseline(proc);
            setParam(proc, kModeParamId, 6.0f); // Shimmer
            setParam(proc, kDecaySecParamId, 3.0f);
            setParam(proc, kDampingParamId, 30.0f);
            setParam(proc, kShimmerAmountParamId, 50.0f);
            setParam(proc, kShimmerPitchParamId, static_cast<float>(pIdx));
            const auto out = runThroughProcessor(proc, tone440, false, 256);
            const auto st = inspectBuffer(out);
            anyNan = anyNan || st.hasNanOrInf;
            wavOk = wavOk && (st.rmsLinear > 1e-4) && writeFloat32Wav(outDir.getChildFile(fname), sr, out);
        }

        // Extreme stability: shimmer_amount = 100%, decay_sec = 20.0 s, 10.0 s continuous -12 dBFS pink noise
        RedemptionVerbProcessor procExt;
        configureProcessor(procExt, false, sr, 256);
        applyV01Baseline(procExt);
        setParam(procExt, kModeParamId, 6.0f);
        setParam(procExt, kDecaySecParamId, 20.0f);
        setParam(procExt, kDampingParamId, 0.0f);
        setParam(procExt, kShimmerAmountParamId, 100.0f);
        setParam(procExt, kShimmerPitchParamId, 0.0f);

        const auto extremePink = makePinkNoiseBuffer(sr, 10.0, -12.0, 202603u);
        const auto extOut = runThroughProcessor(procExt, extremePink, false, 256);
        const auto extSt  = inspectBuffer(extOut);
        wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v03_shimmer_extreme_10s.wav"), sr, extOut);

        // Compare RMS of seconds 2..5 vs seconds 7..10 to prove non-divergence
        auto segRmsDb = [&](const juce::AudioBuffer<float>& b, double t0, double t1) {
            const int i0 = static_cast<int>(sr * t0);
            const int i1 = std::min(b.getNumSamples(), static_cast<int>(sr * t1));
            double sq = 0.0;
            for (int i = i0; i < i1; ++i)
                sq += 0.5 * (static_cast<double>(b.getSample(0, i)) * b.getSample(0, i)
                           + static_cast<double>(b.getSample(1, i)) * b.getSample(1, i));
            return 10.0 * std::log10(std::max(sq / std::max(1, i1 - i0), 1e-18));
        };
        const double rmsEarly = segRmsDb(extOut, 2.0, 5.0);
        const double rmsLate  = segRmsDb(extOut, 7.0, 10.0);
        const bool extStable  = (! extSt.hasNanOrInf) && (extSt.maxAbsValue <= 2.0001) && (rmsLate - rmsEarly < 4.5);

        // Also export baseline -18 dBFS pink noise for Shimmer loudness check
        {
            RedemptionVerbProcessor pPink;
            configureProcessor(pPink, false, sr, 256);
            applyV01Baseline(pPink);
            setParam(pPink, kModeParamId, 6.0f);
            setParam(pPink, kShimmerAmountParamId, 35.0f);
            const auto pink = makePinkNoiseBuffer(sr, 3.0, -18.0, 202602u);
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v03_pink_shimmer.wav"), sr,
                                             runThroughProcessor(pPink, pink, false, 256));
        }

        const bool ok = wavOk && (! anyNan) && extStable;
        checks.push_back({
            "v03_shimmer_exports_extreme_10s", ok, extSt.maxAbsValue,
            "10s @ 100%/20s bounded <= +6 dBFS",
            "extPeak=" + std::to_string(extSt.maxAbsValue) + ", earlyDb=" + std::to_string(rmsEarly)
                + ", lateDb=" + std::to_string(rmsLate)
        });
    }

    // -------------------------------------------------------------------------
    // 3. Nonlin: 0.40 s Gate Plateau IR Export + Pink Check
    // -------------------------------------------------------------------------
    {
        const double sr = 48000.0;
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, sr, 256);
        applyV01Baseline(proc);
        setParam(proc, kModeParamId, 7.0f); // Nonlin
        setParam(proc, kDecaySecParamId, redemption::dsp::computeDecaySecForNonlinGate(0.40f));
        setParam(proc, kDampingParamId, 35.0f);

        const auto imp = makeImpulseBuffer(sr, 1.2, 64);
        const auto irOut = runThroughProcessor(proc, imp, false, 256);
        const auto st = inspectBuffer(irOut);
        bool wavOk = writeFloat32Wav(outDir.getChildFile("v03_nonlin_ir_040.wav"), sr, irOut);

        // Pink noise export for loudness calibration check
        {
            RedemptionVerbProcessor pPink;
            configureProcessor(pPink, false, sr, 256);
            applyV01Baseline(pPink);
            setParam(pPink, kModeParamId, 7.0f);
            setParam(pPink, kDecaySecParamId, redemption::dsp::computeDecaySecForNonlinGate(0.40f));
            const auto pink = makePinkNoiseBuffer(sr, 3.0, -18.0, 202602u);
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v03_pink_nonlin.wav"), sr,
                                             runThroughProcessor(pPink, pink, false, 256));
        }

        const bool ok = wavOk && (! st.hasNanOrInf) && (st.rmsLinear > 1e-4);
        checks.push_back({
            "v03_nonlin_ir_040", ok, ok ? 1.0 : 0.0,
            "finite 0.40s gate IR",
            "rms=" + std::to_string(st.rmsLinear)
        });
    }

    // -------------------------------------------------------------------------
    // 4. Bass Mult (0.35x vs 1.80x on Hall @ 2.0s) + Extreme 2.0x / 20s Stability
    // -------------------------------------------------------------------------
    {
        const double sr = 48000.0;
        const auto imp6 = makeImpulseBuffer(sr, 6.5, 64);
        bool wavOk = true;
        bool anyNan = false;

        for (const auto& [bm, fname] : std::array<std::pair<float, const char*>, 2> {{
                 { 0.35f, "v03_bass_hall_035.wav" },
                 { 1.80f, "v03_bass_hall_180.wav" }
             }})
        {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, sr, 256);
            applyV01Baseline(proc);
            setParam(proc, kModeParamId, 3.0f); // Hall
            setParam(proc, kDecaySecParamId, 2.0f);
            setParam(proc, kBassMultParamId, bm);
            const auto out = runThroughProcessor(proc, imp6, false, 256);
            anyNan = anyNan || inspectBuffer(out).hasNanOrInf;
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile(fname), sr, out);
        }

        // Verify extreme bass_mult = 2.0x @ decay = 20.0 s on BOTH Plate & Hall never self-oscillates
        bool extremeLfSafe = true;
        for (float mIdx : { 0.0f, 3.0f })
        {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, sr, 256);
            applyV01Baseline(proc);
            setParam(proc, kModeParamId, mIdx);
            setParam(proc, kDecaySecParamId, 20.0f);
            setParam(proc, kDampingParamId, 100.0f);
            setParam(proc, kBassMultParamId, 2.00f);
            const auto pink = makePinkNoiseBuffer(sr, 4.0, -18.0, 5555u);
            const auto out = runThroughProcessor(proc, pink, false, 256);
            const auto st  = inspectBuffer(out);
            if (st.hasNanOrInf || st.maxAbsValue > 1.8)
                extremeLfSafe = false;
        }

        const bool ok = wavOk && (! anyNan) && extremeLfSafe;
        checks.push_back({
            "v03_bass_mult_exports_and_lf_stability", ok, extremeLfSafe ? 1.0 : 0.0,
            "0.35x & 1.80x Hall IR exported + 2.0x/20s zero LF runaway",
            "wavOk=" + std::to_string(wavOk) + ", extremeLfSafe=" + std::to_string(extremeLfSafe)
        });
    }

    // -------------------------------------------------------------------------
    // 5. 1D Horizontal Drag EQ Across All 6 Zoom Scales (85%..200%) + Context UI
    // -------------------------------------------------------------------------
    {
        auto findPresetByMode = [](const RedemptionVerbProcessor& p, int modeIdx) {
            const auto& list = p.getPresetManager().getFactoryPresets();
            for (int i = 0; i < static_cast<int>(list.size()); ++i)
                if (list[static_cast<size_t>(i)].getModeIndex() == modeIdx)
                    return i;
            return 0;
        };

        RedemptionVerbProcessor uiProc;
        configureProcessor(uiProc, false, 48000.0, 256);
        const int shimmerPresetIdx = findPresetByMode(uiProc, 6);
        const int nonlinPresetIdx  = findPresetByMode(uiProc, 7);
        uiProc.loadFactoryPreset(shimmerPresetIdx);
        uiProc.setEditorVisible(true);
        const auto uiAudio = makePinkNoiseBuffer(48000.0, 0.25, -14.0, 888u);
        runThroughProcessor(uiProc, uiAudio, false, 256);

        bool allScalesEqOk = true;
        bool contextOk = false;
        double worstLowErr = 0.0;

        std::unique_ptr<juce::AudioProcessorEditor> rawEd(uiProc.createEditor());
        if (auto* ed = dynamic_cast<RedemptionVerbEditor*>(rawEd.get()))
        {
            for (float s : redemption::ui::kSupportedUiScales)
            {
                ed->applyUiScale(s, false);
                setParam(uiProc, kLowCutHzParamId, 140.0f);
                setParam(uiProc, kHighCutHzParamId, 9500.0f);
                const bool dragLo = ed->simulateEqHorizontalDragForTest(true,  300.0f,  48.0f);
                const bool dragHi = ed->simulateEqHorizontalDragForTest(false, 4500.0f, -55.0f);
                const double loHz = getParam(uiProc, kLowCutHzParamId);
                const double hiHz = getParam(uiProc, kHighCutHzParamId);
                worstLowErr = std::max(worstLowErr, std::abs(loHz - 300.0));
                if (! dragLo || ! dragHi || std::abs(loHz - 300.0) > 10.0 || std::abs(hiHz - 4500.0) > 180.0)
                    allScalesEqOk = false;
            }

            // Snapshot 1: Shimmer mode at 125%
            uiProc.loadFactoryPreset(shimmerPresetIdx);
            ed->applyUiScale(1.25f, false);
            {
                juce::Image snap(juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true, juce::SoftwareImageType());
                juce::Graphics g(snap);
                ed->paintEntireComponent(g, true);
                if (auto strm = outDir.getChildFile("ui_preview_v03_shimmer.png").createOutputStream())
                {
                    strm->setPosition(0); strm->truncate();
                    juce::PNGImageFormat().writeImageToStream(snap, *strm);
                }
            }

            // Snapshot 2: Nonlin mode at 125% -> BassMult MUST disable!
            uiProc.loadFactoryPreset(nonlinPresetIdx);
            std::unique_ptr<juce::AudioProcessorEditor> rawEdNonlin(uiProc.createEditor());
            if (auto* edN = dynamic_cast<RedemptionVerbEditor*>(rawEdNonlin.get()))
            {
                edN->applyUiScale(1.25f, false);
                contextOk = (! edN->isBassMultControlEnabledForTest());

                juce::Image snapN(juce::Image::ARGB, edN->getWidth(), edN->getHeight(), true, juce::SoftwareImageType());
                juce::Graphics gN(snapN);
                edN->paintEntireComponent(gN, true);
                if (auto strm = outDir.getChildFile("ui_preview_v03_nonlin.png").createOutputStream())
                {
                    strm->setPosition(0); strm->truncate();
                    juce::PNGImageFormat().writeImageToStream(snapN, *strm);
                }
            }
        }

        const bool ok = allScalesEqOk && contextOk;
        checks.push_back({
            "v03_1d_drag_eq_all_6_scales_and_context_ui", ok, worstLowErr,
            "1D EQ drag accurate across 85%~200%, Nonlin disables freeze/bass_mult",
            "allScalesEqOk=" + std::to_string(allScalesEqOk) + ", contextOk=" + std::to_string(contextOk)
                + ", worstLowErrHz=" + std::to_string(worstLowErr)
        });
    }

    // -------------------------------------------------------------------------
    // 6. Factory Presets Covering All 8 Modes (0..7) Batch Verification
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        const auto& factory = proc.getPresetManager().getFactoryPresets();
        std::array<bool, 8> covered {};
        bool batchOk = (factory.size() >= 18);
        const auto burst = makePinkNoiseBuffer(48000.0, 0.30, -18.0, 1234u);
        for (int i = 0; i < static_cast<int>(factory.size()); ++i)
        {
            if (! proc.loadFactoryPreset(i))
                batchOk = false;
            const int m = factory[static_cast<size_t>(i)].getModeIndex();
            if (m >= 0 && m < 8)
                covered[static_cast<size_t>(m)] = true;
            const auto out = runThroughProcessor(proc, burst, false, 256);
            const auto st = inspectBuffer(out);
            if (st.hasNanOrInf || st.rmsLinear < 1e-4)
                batchOk = false;
        }
        bool all8 = true;
        for (bool b : covered) all8 = all8 && b;

        const bool ok = batchOk && all8;
        checks.push_back({
            "v03_18_presets_all_8_modes_batch", ok, static_cast<double>(factory.size()),
            ">=18 factory presets covering all 8 modes (0..7) with zero NaN",
            "count=" + std::to_string(factory.size()) + ", all8Covered=" + std::to_string(all8)
        });
    }

    // -------------------------------------------------------------------------
    // 7. Single-Core Release CPU Budget (< 240 us at 48 kHz / 256 samples, Shimmer & Nonlin)
    // -------------------------------------------------------------------------
    {
        const auto srcBlock = makePinkNoiseBuffer(48000.0, 256.0 / 48000.0, -18.0, 999u);
        auto benchMode = [&](int modeIdx) -> double {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, 48000.0, 256);
            const auto& list = proc.getPresetManager().getFactoryPresets();
            for (int i = 0; i < static_cast<int>(list.size()); ++i)
                if (list[static_cast<size_t>(i)].getModeIndex() == modeIdx) { proc.loadFactoryPreset(i); break; }
            proc.setEditorVisible(false);
            juce::AudioBuffer<float> work(2, 256);
            juce::MidiBuffer midi;
            for (int i = 0; i < 100; ++i) { work.copyFrom(0, 0, srcBlock, 0, 0, 256); work.copyFrom(1, 0, srcBlock, 1, 0, 256); proc.processBlock(work, midi); }
            constexpr int kIters = 1000;
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < kIters; ++i) { work.copyFrom(0, 0, srcBlock, 0, 0, 256); work.copyFrom(1, 0, srcBlock, 1, 0, 256); proc.processBlock(work, midi); }
            const auto t1 = std::chrono::steady_clock::now();
            return std::chrono::duration<double, std::micro>(t1 - t0).count() / static_cast<double>(kIters);
        };

        const double shimmerUs = benchMode(6);
        const double nonlinUs  = benchMode(7);
        benchmarkAvgBlockUs    = std::max(shimmerUs, nonlinUs);

        const bool ok = (shimmerUs < 240.0) && (nonlinUs < 240.0);
        checks.push_back({
            "v03_cpu_single_core_48k_256_shimmer_nonlin", ok, benchmarkAvgBlockUs,
            "< 240.0 us/block (4.5% RT budget for Shimmer & Nonlin)",
            "shimmer_us=" + std::to_string(shimmerUs) + ", nonlin_us=" + std::to_string(nonlinUs)
        });
    }

    return writeSummaryAndReturn(outDir, "v0.3", benchmarkAvgBlockUs, checks);
}

//==============================================================================
// Stage: v1.0 (Phase 4 Full Release Certification & Stress Regression - Task 5.3)
//==============================================================================
int runV10(const juce::File& outDir)
{
    using namespace redemption::presets;
    outDir.createDirectory();
    std::vector<CheckResult> checks;
    double benchmarkAvgBlockUs = 0.0;

    // -------------------------------------------------------------------------
    // 0. v1.0 19-Param APVTS Contract, Default Mix = 0%, Bypass, & 12/24/36 dB Slopes
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);

        bool all19Present = true;
        for (const char* id : kV10ParamIds)
        {
            if (proc.getAPVTS().getParameter(id) == nullptr || proc.getAPVTS().getRawParameterValue(id) == nullptr)
                all19Present = false;
        }
        const bool freezeRemoved = (proc.getAPVTS().getParameter("freeze") == nullptr);
        const bool mixLockOut    = (proc.getAPVTS().getParameter("mix_lock") == nullptr);
        const bool bypassHookOk  = (proc.getBypassParameter() == proc.getAPVTS().getParameter(kBypassParamId));
        const bool freshDefaults = (std::abs(getParam(proc, kMixParamId) - 0.0f) < 1e-4f)
                                && (getParam(proc, kBypassParamId) < 0.5f)
                                && (std::abs(getParam(proc, kLowCutSlopeParamId) - 0.0f) < 1e-4f)
                                && (std::abs(getParam(proc, kHighCutSlopeParamId) - 0.0f) < 1e-4f)
                                && (proc.getCurrentPresetName() == juce::String::fromUTF8("默认"));

        // Fresh load dry passthrough (mix = 0% by default -> strictly y = x!)
        const auto drySine = makeSineBuffer(48000.0, 0.3, 1000.0, 0.5f, false);
        const auto freshOut = runThroughProcessor(proc, drySine, false, 256);
        const double freshErr = compareBuffers(drySine, freshOut).maxAbsError;

        // Bypass = ON with mix = 100% -> strictly y = x!
        applyV01Baseline(proc); // sets mix = 100%
        setParam(proc, kBypassParamId, 1.0f);
        proc.prepareToPlay(48000.0, 256);
        const auto bpOut = runThroughProcessor(proc, drySine, false, 256);
        const double bpErr = compareBuffers(drySine, bpOut).maxAbsError;

        // Click-free live Bypass toggle & live 12->24->36 dB slope switching on 1 kHz sine
        auto checkToggleClickFree = [&](const char* paramId, std::initializer_list<float> steps) -> double {
            RedemptionVerbProcessor p;
            const int sr = 48000;
            configureProcessor(p, false, sr, 256);
            applyV01Baseline(p);
            setParam(p, kLowCutHzParamId, 200.0f);
            setParam(p, kHighCutHzParamId, 4000.0f);
            const int segN = static_cast<int>(sr * 0.25);
            const int totN = segN * static_cast<int>(steps.size());
            const auto sDry = makeSineBuffer(sr, static_cast<double>(totN) / sr, 1000.0,
                                             static_cast<float>(std::pow(10.0, -18.0 / 20.0)), true);
            juce::AudioBuffer<float> sOut(2, totN);
            juce::MidiBuffer midi;
            std::vector<float> vals(steps);
            int off = 0;
            while (off < totN)
            {
                const int n = std::min(64, totN - off);
                const size_t segIdx = std::min(vals.size() - 1, static_cast<size_t>(off / segN));
                setParam(p, paramId, vals[segIdx]);
                juce::AudioBuffer<float> blk(2, n);
                blk.copyFrom(0, 0, sDry, 0, off, n);
                blk.copyFrom(1, 0, sDry, 1, off, n);
                p.processBlock(blk, midi);
                sOut.copyFrom(0, off, blk, 0, 0, n);
                sOut.copyFrom(1, off, blk, 1, 0, n);
                off += n;
            }
            const double sRef = std::max({ maxFirstDiffInRange(sOut, static_cast<int>(sr * 0.12), segN - 64),
                                           maxFirstDiffInRange(sOut, totN - static_cast<int>(sr * 0.12), totN - 64), 1e-6 });
            const double sMid = maxFirstDiffInRange(sOut, segN - 64, totN - static_cast<int>(sr * 0.12));
            return inspectBuffer(sOut).hasNanOrInf ? 999.0 : (sMid / sRef);
        };
        const double bpRatio    = checkToggleClickFree(kBypassParamId,      { 0.0f, 1.0f, 0.0f });
        const double slopeRatio = checkToggleClickFree(kLowCutSlopeParamId, { 0.0f, 1.0f, 2.0f, 0.0f });

        // Legacy v0.1 state with `"freeze": 1.0` must migrate cleanly without crash or error
        const std::string legacyBlob = R"({
            "schemaVersion": 1, "plugin": "RedemptionVerb", "version": "0.1.0",
            "currentPresetName": "贴耳主唱", "mixLock": false, "activeAbSlot": 0,
            "params": { "mode": 0.0, "mix": 28.0, "decay_sec": 2.4, "freeze": 1.0 }
        })";
        setParam(proc, kLowCutSlopeParamId, 2.0f);
        setParam(proc, kBypassParamId, 1.0f);
        proc.setStateInformation(legacyBlob.data(), static_cast<int>(legacyBlob.size()));
        const bool legacyOk = (std::abs(getParam(proc, kMixParamId) - 28.0f) < 1e-3f)
                           && (getParam(proc, kBypassParamId) < 0.5f)
                           && (std::abs(getParam(proc, kLowCutSlopeParamId) - 0.0f) < 1e-3f);

        const bool ok = all19Present && freezeRemoved && mixLockOut && bypassHookOk && freshDefaults
                     && (freshErr < 1e-6) && (bpErr < 1e-6) && (bpRatio <= 2.5) && (slopeRatio <= 2.5) && legacyOk;
        checks.push_back({
            "v10_19params_default_mix0_bypass_slopes_and_legacy", ok, std::max(bpRatio, slopeRatio),
            "19 APVTS params (no freeze), default mix=0%, bypass<1e-6, click-free<=2.5x",
            "all19=" + std::to_string(all19Present) + ", noFrz=" + std::to_string(freezeRemoved)
                + ", defMix0=" + std::to_string(freshDefaults) + ", freshErr=" + std::to_string(freshErr)
                + ", bpErr=" + std::to_string(bpErr) + ", bpRat=" + std::to_string(bpRatio)
                + ", slpRat=" + std::to_string(slopeRatio) + ", legacy=" + std::to_string(legacyOk)
        });
    }

    // -------------------------------------------------------------------------
    // 1. 4-Sample-Rate Matrix (44.1 / 48 / 88.2 / 96 kHz) across Plate, Hall, Shimmer, Nonlin
    // -------------------------------------------------------------------------
    {
        const std::array<double, 4> srs { 44100.0, 48000.0, 88200.0, 96000.0 };
        bool allOk = true;
        double maxDc = 0.0;

        for (double sr : srs)
        {
            const int srInt = static_cast<int>(std::lround(sr));
            const auto imp5 = makeImpulseBuffer(sr, 5.5, 64);

            // Plate & Hall IR exports at all 4 sample rates for Python RT60 verification
            for (const auto& [mIdx, tag] : std::array<std::pair<int, const char*>, 2> {{ { 0, "plate" }, { 3, "hall" } }})
            {
                RedemptionVerbProcessor proc;
                configureProcessor(proc, false, sr, 256);
                applyV01Baseline(proc);
                setParam(proc, kModeParamId, static_cast<float>(mIdx));
                const auto out = runThroughProcessor(proc, imp5, false, 256);
                const auto st = inspectBuffer(out);
                maxDc = std::max(maxDc, st.dcMeanAbs);
                if (st.hasNanOrInf || st.rmsLinear < 1e-4)
                    allOk = false;
                allOk = allOk && writeFloat32Wav(outDir.getChildFile("v10_ir_" + juce::String(tag) + "_" + juce::String(srInt) + ".wav"), sr, out);
            }

            // Shimmer & Nonlin finite sanity across all 4 sample rates
            const auto burst = makePinkNoiseBuffer(sr, 0.4, -18.0, 202610u);
            for (int mIdx : { 6, 7 })
            {
                RedemptionVerbProcessor proc;
                configureProcessor(proc, false, sr, 256);
                applyV01Baseline(proc);
                setParam(proc, kModeParamId, static_cast<float>(mIdx));
                const auto out = runThroughProcessor(proc, burst, false, 256);
                const auto st = inspectBuffer(out);
                if (st.hasNanOrInf || st.rmsLinear < 1e-4 || st.maxAbsValue > 2.0001)
                    allOk = false;
            }
        }

        const bool ok = allOk && (maxDc < 1e-4);
        checks.push_back({
            "v10_4sr_matrix_44k_48k_88k_96k", ok, maxDc,
            "44.1/48/88.2/96 kHz finite, DC < 1e-4 across Plate/Hall/Shimmer/Nonlin",
            "allOk=" + std::to_string(allOk) + ", maxDc=" + std::to_string(maxDc)
        });
    }

    // -------------------------------------------------------------------------
    // 2. All 8 Modes x (Stereo + Mono->Stereo) x Variable Blocks (17..733) + 10s Silence + Extreme Burst
    // -------------------------------------------------------------------------
    {
        const double sr = 48000.0;
        const auto pink05 = makePinkNoiseBuffer(sr, 0.45, -18.0, 424242u);
        bool allModesVarOk = true;

        for (int m = 0; m < 8; ++m)
        {
            for (bool monoIn : { false, true })
            {
                RedemptionVerbProcessor proc;
                configureProcessor(proc, monoIn, sr, 256);
                applyV01Baseline(proc);
                setParam(proc, kModeParamId, static_cast<float>(m));
                const auto out = runThroughProcessor(proc, pink05, monoIn, 256, static_cast<std::uint32_t>(7000 + m * 17 + (monoIn ? 1 : 0)));
                const auto st = inspectBuffer(out);
                double lrDiffSq = 0.0;
                for (int i = 0; i < out.getNumSamples(); ++i)
                {
                    const double d = out.getSample(0, i) - out.getSample(1, i);
                    lrDiffSq += d * d;
                }
                const double lrDiffRms = std::sqrt(lrDiffSq / std::max(1, out.getNumSamples()));
                if (st.hasNanOrInf || st.rmsLinear < 1e-3 || st.maxAbsValue > 2.0001 || lrDiffRms < 5e-4)
                    allModesVarOk = false;
            }
        }

        // 10s pure silence floor (< -120 dBFS) & +12 dBFS / NaN / Inf extreme transient limiter (<= +6 dBFS)
        RedemptionVerbProcessor procSil;
        configureProcessor(procSil, false, sr, 256);
        applyV01Baseline(procSil);
        setParam(procSil, kModeParamId, 3.0f); // Hall
        juce::AudioBuffer<float> sil10(2, static_cast<int>(sr * 10.0));
        sil10.clear();
        const auto silOut = runThroughProcessor(procSil, sil10, false, 256);
        const double silDb = 20.0 * std::log10(std::max(inspectBuffer(silOut).maxAbsValue, 1e-12));

        juce::AudioBuffer<float> ext(2, 512);
        for (int i = 0; i < 512; ++i)
        {
            float v = (i < 128) ? ((i % 12 < 6) ? 4.0f : -4.0f) : 0.0f;
            if (i == 200) v = std::numeric_limits<float>::quiet_NaN();
            if (i == 201) v = std::numeric_limits<float>::infinity();
            ext.setSample(0, i, v);
            ext.setSample(1, i, v);
        }
        const auto extOut = runThroughProcessor(procSil, ext, false, 193);
        const auto extSt  = inspectBuffer(extOut);
        const bool ok = allModesVarOk && (silDb < -120.0) && (! extSt.hasNanOrInf) && (extSt.maxAbsValue <= 2.0001);

        checks.push_back({
            "v10_all_8modes_m2s_varblocks_10s_silence_limiter", ok, extSt.maxAbsValue,
            "all 8 modes ST & M2S var-blocks 17..733, 10s silence < -120 dBFS, burst <= +6 dBFS",
            "allModesVarOk=" + std::to_string(allModesVarOk) + ", silDb=" + std::to_string(silDb)
                + ", extPeak=" + std::to_string(extSt.maxAbsValue)
        });
    }

    // -------------------------------------------------------------------------
    // 3. 64 Factory Presets Complete Audit (8 Categories x 8, All 8 Modes, Unique Names, Send Rule, Zero Anomaly)
    // -------------------------------------------------------------------------
    {
        RedemptionVerbProcessor proc;
        configureProcessor(proc, false, 48000.0, 256);
        const auto& factory = proc.getPresetManager().getFactoryPresets();
        std::map<juce::String, int> catCounts;
        std::set<juce::String> uniqueNames;
        std::array<int, 8> modeCounts {};

        bool batchOk = (factory.size() == 64);
        bool allDescribed = true;
        bool sendsClean = true;
        bool allPureWetIaccOk = true;
        bool technoMonoOk = false;
        bool allShimmerRt60Ok = true;
        double minPureWetIacc = 1.0;
        double worstShimmerErrPct = 0.0;
        double maxPresetPeak = 0.0;
        std::string iaccFailList;
        std::string shimDetail;
        const auto burst = makePinkNoiseBuffer(48000.0, 1.20, -18.0, 2424u);

        auto measureStereoIacc = [](const juce::AudioBuffer<float>& buf, int skipSamples) -> double {
            const int n = buf.getNumSamples();
            if (n <= skipSamples + 64) return 1.0;
            double mL = 0.0, mR = 0.0;
            const int cnt = n - skipSamples;
            for (int i = skipSamples; i < n; ++i)
            {
                mL += buf.getSample(0, i);
                mR += buf.getSample(1, i);
            }
            mL /= static_cast<double>(cnt);
            mR /= static_cast<double>(cnt);
            double cov = 0.0, pL = 0.0, pR = 0.0;
            for (int i = skipSamples; i < n; ++i)
            {
                const double l = buf.getSample(0, i) - mL;
                const double r = buf.getSample(1, i) - mR;
                cov += l * r;
                pL  += l * l;
                pR  += r * r;
            }
            const double den = std::sqrt(std::max(0.0, pL * pR));
            return den > 1e-18 ? std::clamp(cov / den, -1.0, 1.0) : 1.0;
        };

        auto estimateWidebandT30Sec = [](const juce::AudioBuffer<float>& ir, double sampleRate) -> double {
            const int n = ir.getNumSamples();
            std::vector<double> edc(static_cast<size_t>(n), 0.0);
            double acc = 0.0;
            for (int i = n - 1; i >= 0; --i)
            {
                const double m = 0.5 * (static_cast<double>(ir.getSample(0, i)) + static_cast<double>(ir.getSample(1, i)));
                acc += m * m;
                edc[static_cast<size_t>(i)] = acc;
            }
            if (acc <= 1e-18) return 0.0;
            double sumT = 0.0, sumY = 0.0, sumTT = 0.0, sumTY = 0.0;
            int cnt = 0;
            for (int i = 0; i < n; ++i)
            {
                const double db = 10.0 * std::log10(std::max(edc[static_cast<size_t>(i)] / acc, 1e-15));
                if (db <= -5.0 && db >= -35.0)
                {
                    const double t = static_cast<double>(i) / sampleRate;
                    sumT += t; sumY += db; sumTT += t * t; sumTY += t * db;
                    ++cnt;
                }
            }
            if (cnt < 64) return 0.0;
            const double denom = static_cast<double>(cnt) * sumTT - sumT * sumT;
            if (std::abs(denom) <= 1e-12) return 0.0;
            const double slope = (static_cast<double>(cnt) * sumTY - sumT * sumY) / denom;
            return slope < -1e-6 ? (-60.0 / slope) : 0.0;
        };

        for (int i = 0; i < static_cast<int>(factory.size()); ++i)
        {
            const auto& p = factory[static_cast<size_t>(i)];
            catCounts[p.category]++;
            uniqueNames.insert(p.name);
            if (p.description.trim().length() < 15)
                allDescribed = false;
            if (p.category == juce::String::fromUTF8("发送轨专用"))
            {
                const auto itMix = p.params.find(kMixParamId);
                const auto itDuck = p.params.find(kDuckingParamId);
                if (itMix == p.params.end() || std::abs(itMix->second - 100.0f) > 1e-3f
                    || itDuck == p.params.end() || std::abs(itDuck->second - 0.0f) > 1e-3f)
                    sendsClean = false;
            }
            const int m = p.getModeIndex();
            if (m >= 0 && m < 8)
                modeCounts[static_cast<size_t>(m)]++;

            auto pRun = std::make_unique<RedemptionVerbProcessor>();
            configureProcessor(*pRun, false, 48000.0, 256);
            if (! pRun->loadFactoryPreset(i))
                batchOk = false;
            const auto out = runThroughProcessor(*pRun, burst, false, 256);
            const auto st  = inspectBuffer(out);
            maxPresetPeak  = std::max(maxPresetPeak, st.maxAbsValue);
            if (st.hasNanOrInf || st.rmsLinear < 1e-4 || st.maxAbsValue > 1.05)
                batchOk = false;

            // Measure 100% pure-wet IACC (guarantees ZERO factory presets ever trigger red '反相!' alarm!)
            auto pWet = std::make_unique<RedemptionVerbProcessor>();
            configureProcessor(*pWet, false, 48000.0, 256);
            pWet->loadFactoryPreset(i);
            setParam(*pWet, kMixParamId, 100.0f);
            setParam(*pWet, kDuckingParamId, 0.0f);
            const auto wetOut = runThroughProcessor(*pWet, burst, false, 256);
            const double iacc = measureStereoIacc(wetOut, static_cast<int>(48000.0 * 0.55));
            minPureWetIacc = std::min(minPureWetIacc, iacc);
            if (iacc < 0.0)
            {
                allPureWetIaccOk = false;
                iaccFailList += "#" + std::to_string(i + 1) + "(" + std::to_string(iacc) + ") ";
            }
            if (p.name == juce::String::fromUTF8("科技舞曲滚雷"))
                technoMonoOk = (iacc >= 0.99);

            // For all 6 Shimmer factory presets, verify actual wideband T30 RT60 within +/-15% of nominal decay_sec!
            if (m == static_cast<int>(redemption::dsp::ReverbMode::Shimmer))
            {
                const float nomDecay = p.getDecaySec();
                const double irSec = std::min(16.0, std::max(6.0, static_cast<double>(nomDecay) * 2.2));
                auto pSh = std::make_unique<RedemptionVerbProcessor>();
                configureProcessor(*pSh, false, 48000.0, 256);
                pSh->loadFactoryPreset(i);
                setParam(*pSh, kMixParamId, 100.0f);
                setParam(*pSh, kPreDelayMsParamId, 0.0f);
                setParam(*pSh, kPreDelaySyncParamId, 0.0f);
                setParam(*pSh, kDuckingParamId, 0.0f);
                const auto irOut = runThroughProcessor(*pSh, makeImpulseBuffer(48000.0, irSec, 64), false, 256);
                const double rt60 = estimateWidebandT30Sec(irOut, 48000.0);
                const double errPct = std::abs(rt60 - static_cast<double>(nomDecay)) / static_cast<double>(nomDecay) * 100.0;
                worstShimmerErrPct = std::max(worstShimmerErrPct, errPct);
                if (errPct > 15.0)
                    allShimmerRt60Ok = false;
                shimDetail += "#" + std::to_string(i + 1) + "=" + std::to_string(rt60).substr(0, 4)
                            + "s/" + std::to_string(nomDecay).substr(0, 4) + "s ";
            }
        }

        const auto expectedCats = PresetManager::getUseCaseCategoryOrder();
        bool catBalanced = (expectedCats.size() == 8);
        for (const auto& c : expectedCats)
            catBalanced = catBalanced && (catCounts[c] == 8);

        bool all8Modes = true;
        for (int c : modeCounts)
            all8Modes = all8Modes && (c >= 5);

        const bool ok = batchOk && catBalanced && all8Modes && allDescribed && sendsClean
                     && (uniqueNames.size() == 64) && allPureWetIaccOk && technoMonoOk && allShimmerRt60Ok;
        checks.push_back({
            "v10_64_factory_presets_8x8_audit", ok, minPureWetIacc,
            "64 unique 8x8 presets, 100% pure-wet IACC >= 0.0, Techno rumble mono >= 0.99, all 6 Shimmer RT60 +/-15%",
            "count=" + std::to_string(factory.size()) + ", unique=" + std::to_string(uniqueNames.size())
                + ", minPureWetIACC=" + std::to_string(minPureWetIacc) + ", iaccFails=[" + iaccFailList + "]"
                + ", technoMono=" + std::to_string(technoMonoOk)
                + ", shimmerRT60Ok=" + std::to_string(allShimmerRt60Ok) + " [" + shimDetail + "]"
                + ", maxPeak=" + std::to_string(maxPresetPeak)
        });
    }

    // -------------------------------------------------------------------------
    // 4. Multi-Instance DAW Persistence + A/B Preset-Name Sync + User Preset Full Flow + Corrupt Tolerance
    // -------------------------------------------------------------------------
    {
        auto findPresetIdx = [](const RedemptionVerbProcessor& p, const char* utf8Name) {
            const auto target = juce::String::fromUTF8(utf8Name);
            const auto& list = p.getPresetManager().getFactoryPresets();
            for (int i = 0; i < static_cast<int>(list.size()); ++i)
                if (list[static_cast<size_t>(i)].name == target)
                    return i;
            return -1;
        };

        // 4a. Multi-instance simultaneous state save -> destroy -> fresh construct -> restore (INCLUDING A/B Preset Names!)
        juce::MemoryBlock blobA, blobB;
        {
            RedemptionVerbProcessor instA, instB;
            configureProcessor(instA, false, 48000.0, 256);
            configureProcessor(instB, false, 48000.0, 256);

            const int idxShimmer = findPresetIdx(instA, "极光八度云层");
            const int idxEdmHall = findPresetIdx(instA, "电音副歌大场");
            const int idx80sSnare = findPresetIdx(instB, "80s 爆发军鼓");

            // Instance A: Slot A = 极光八度云层 (Shimmer), Slot B = 电音副歌大场 (Hall), Mix Lock ON
            instA.loadFactoryPreset(idxShimmer);
            instA.selectAbSlot(1);
            instA.loadFactoryPreset(idxEdmHall);
            setParam(instA, kMixParamId, 44.5f);
            setParam(instA, kLowCutSlopeParamId, 2.0f); // 36 dB
            instA.setMixLock(true);
            instA.getStateInformation(blobA);

            // Instance B: 80s 爆发军鼓 (Nonlin) with custom tweaks & Bypass = ON
            instB.loadFactoryPreset(idx80sSnare);
            setParam(instB, kLowCutHzParamId, 210.0f);
            setParam(instB, kMixParamId, 37.5f);
            setParam(instB, kBypassParamId, 1.0f);
            instB.setMixLock(false);
            instB.getStateInformation(blobB);
        }

        bool multiRestoreOk = false;
        {
            RedemptionVerbProcessor restoredA, restoredB;
            configureProcessor(restoredA, false, 48000.0, 256);
            configureProcessor(restoredB, false, 48000.0, 256);

            restoredA.setStateInformation(blobA.getData(), static_cast<int>(blobA.getSize()));
            restoredB.setStateInformation(blobB.getData(), static_cast<int>(blobB.getSize()));

            const bool aSlotBOk = (restoredA.getActiveAbSlot() == 1)
                               && restoredA.isMixLock()
                               && (restoredA.getCurrentPresetName() == juce::String::fromUTF8("电音副歌大场"))
                               && (std::abs(getParam(restoredA, kModeParamId) - 3.0f) < 1e-4f)
                               && (std::abs(getParam(restoredA, kMixParamId) - 44.5f) < 1e-4f)
                               && (std::abs(getParam(restoredA, kLowCutSlopeParamId) - 2.0f) < 1e-4f);

            // Switch Instance A back to Slot A -> MUST switch preset name back to "极光八度云层" AND Shimmer params!
            restoredA.selectAbSlot(0);
            const bool aSlotAOk = (restoredA.getCurrentPresetName() == juce::String::fromUTF8("极光八度云层"))
                               && restoredA.getCurrentPresetDescription().isNotEmpty()
                               && (std::abs(getParam(restoredA, kModeParamId) - 6.0f) < 1e-4f)
                               && (std::abs(getParam(restoredA, kShimmerAmountParamId) - 52.0f) < 1e-4f);

            // Switch back to Slot B -> MUST switch preset name right back to "电音副歌大场"!
            restoredA.selectAbSlot(1);
            const bool aBackBOk = (restoredA.getCurrentPresetName() == juce::String::fromUTF8("电音副歌大场"))
                               && (std::abs(getParam(restoredA, kModeParamId) - 3.0f) < 1e-4f);

            const bool bOk = (restoredB.getCurrentPresetName() == juce::String::fromUTF8("80s 爆发军鼓"))
                          && (! restoredB.isMixLock())
                          && restoredB.isBypassed()
                          && (std::abs(getParam(restoredB, kModeParamId) - 7.0f) < 1e-4f)
                          && (std::abs(getParam(restoredB, kLowCutHzParamId) - 210.0f) < 1e-3f)
                          && (std::abs(getParam(restoredB, kMixParamId) - 37.5f) < 1e-4f);

            // Corrupt blob immunity must leave restoredB completely untouched
            const unsigned char junk[16] = { 0xde, 0xad, 0xbe, 0xef, 0x00, 0xff, 0x7b, 0x22, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 };
            restoredB.setStateInformation(junk, 16);
            const bool corruptSafe = (std::abs(getParam(restoredB, kMixParamId) - 37.5f) < 1e-4f);

            multiRestoreOk = aSlotBOk && aSlotAOk && aBackBOk && bOk && corruptSafe;
        }

        // 4b. User preset full lifecycle (save illegal name, overwrite, Mix Lock load, corrupt reject, delete -> 自定义)
        bool userPresetOk = false;
        {
            RedemptionVerbProcessor p;
            configureProcessor(p, false, 48000.0, 256);
            const juce::File tmpDir = outDir.getChildFile("tmp_v10_user_presets");
            tmpDir.deleteRecursively();

            setParam(p, kModeParamId, 6.0f);
            setParam(p, kDecaySecParamId, 4.25f);
            setParam(p, kBassMultParamId, 1.35f);
            setParam(p, kLowCutSlopeParamId, 2.0f);
            setParam(p, kHighCutSlopeParamId, 1.0f);
            setParam(p, kShimmerAmountParamId, 62.0f);
            setParam(p, kShimmerPitchParamId, 2.0f);
            setParam(p, kMixParamId, 28.0f);

            juce::File f1, f2;
            const bool saved1 = p.saveCurrentAsUserPreset(juce::String::fromUTF8("我的:仙气/主唱?"), f1, tmpDir);
            const bool cleanName = (! f1.getFileName().containsAnyOf("\\/:*?\"<>|")) && f1.getFileName().endsWith(".rvpreset");
            const juce::String f1Text = f1.loadFileAsString();
            const bool noLeakJson = (! f1Text.contains("mix_lock")) && (! f1Text.contains("\"bypass\""));

            // Overwrite same name with updated shimmer_amount = 74%
            setParam(p, kShimmerAmountParamId, 74.0f);
            const bool saved2 = p.saveCurrentAsUserPreset(juce::String::fromUTF8("我的:仙气/主唱?"), f2, tmpDir) && (f1 == f2);

            // Load with Mix Lock ON at mix = 100% -> mix stays 100%, shimmer_amount=74%, slopes restored!
            setParam(p, kMixParamId, 100.0f);
            setParam(p, kShimmerAmountParamId, 10.0f);
            setParam(p, kLowCutSlopeParamId, 0.0f);
            p.setMixLock(true);
            const bool loadedWithLock = p.loadUserPresetFile(f2)
                                     && (std::abs(getParam(p, kMixParamId) - 100.0f) < 1e-4f)
                                     && (std::abs(getParam(p, kShimmerAmountParamId) - 74.0f) < 1e-4f)
                                     && (std::abs(getParam(p, kLowCutSlopeParamId) - 2.0f) < 1e-4f)
                                     && (std::abs(getParam(p, kHighCutSlopeParamId) - 1.0f) < 1e-4f);

            const bool deleted = p.deleteCurrentUserPreset()
                              && (p.getCurrentPresetName() == juce::String::fromUTF8("自定义"))
                              && (! f2.existsAsFile());
            tmpDir.deleteRecursively();

            userPresetOk = saved1 && cleanName && noLeakJson && saved2 && loadedWithLock && deleted;
        }

        const bool ok = multiRestoreOk && userPresetOk;
        checks.push_back({
            "v10_ab_preset_sync_multi_instance_and_user_presets", ok, ok ? 1.0 : 0.0,
            "A/B preset-name & param sync + 2-instance DAW restore (<1e-5) + .rvpreset lifecycle",
            "multiRestoreOk=" + std::to_string(multiRestoreOk) + ", userPresetOk=" + std::to_string(userPresetOk)
        });
    }

    // -------------------------------------------------------------------------
    // 5. Export Full Acoustic Regression Suite for Python v1.0 Gate
    //    (All 8 modes pink/IR/mono + Shimmer 440Hz + Nonlin 0.40s + BassMult + SmartDucker)
    // -------------------------------------------------------------------------
    {
        const double sr = 48000.0;
        const auto pink3 = makePinkNoiseBuffer(sr, 3.0, -18.0, 202602u);
        const auto imp5  = makeImpulseBuffer(sr, 5.5, 64);
        bool wavOk = true;

        for (int m = 0; m <= 5; ++m)
        {
            RedemptionVerbProcessor pIr, pSt, pMo;
            configureProcessor(pIr, false, sr, 256); applyV01Baseline(pIr); setParam(pIr, kModeParamId, static_cast<float>(m));
            configureProcessor(pSt, false, sr, 256); applyV01Baseline(pSt); setParam(pSt, kModeParamId, static_cast<float>(m));
            configureProcessor(pMo, false, sr, 256); applyV01Baseline(pMo); setParam(pMo, kModeParamId, static_cast<float>(m)); setParam(pMo, kWidthParamId, 0.0f);

            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v10_ir_mode"   + juce::String(m) + ".wav"), sr, runThroughProcessor(pIr, imp5,  false, 256));
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v10_pink_mode" + juce::String(m) + ".wav"), sr, runThroughProcessor(pSt, pink3, false, 256));
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v10_mono_mode" + juce::String(m) + ".wav"), sr, runThroughProcessor(pMo, pink3, false, 256));
        }

        // Shimmer 440 Hz octave export
        {
            const float ampM18 = static_cast<float>(std::pow(10.0, -18.0 / 20.0));
            juce::AudioBuffer<float> tone440(2, static_cast<int>(sr * 4.5));
            tone440.clear();
            for (int i = 0; i < static_cast<int>(sr); ++i)
            {
                const float s = ampM18 * static_cast<float>(std::sin(2.0 * kPi * 440.0 * static_cast<double>(i) / sr));
                tone440.setSample(0, i, s);
                tone440.setSample(1, i, s);
            }
            RedemptionVerbProcessor pSh;
            configureProcessor(pSh, false, sr, 256); applyV01Baseline(pSh);
            setParam(pSh, kModeParamId, 6.0f); setParam(pSh, kDecaySecParamId, 3.0f);
            setParam(pSh, kDampingParamId, 30.0f); setParam(pSh, kShimmerAmountParamId, 50.0f);
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v10_shimmer_440_oct.wav"), sr, runThroughProcessor(pSh, tone440, false, 256));
        }

        // Nonlin 0.40s gate IR export
        {
            RedemptionVerbProcessor pNl;
            configureProcessor(pNl, false, sr, 256); applyV01Baseline(pNl);
            setParam(pNl, kModeParamId, 7.0f);
            setParam(pNl, kDecaySecParamId, redemption::dsp::computeDecaySecForNonlinGate(0.40f));
            setParam(pNl, kDampingParamId, 35.0f);
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v10_nonlin_ir_040.wav"), sr, runThroughProcessor(pNl, makeImpulseBuffer(sr, 1.2, 64), false, 256));
        }

        // Bass Mult 0.35x vs 1.80x Hall IR export
        {
            const auto imp6 = makeImpulseBuffer(sr, 6.5, 64);
            for (const auto& [bm, fn] : std::array<std::pair<float, const char*>, 2> {{ { 0.35f, "v10_bass_035.wav" }, { 1.80f, "v10_bass_180.wav" } }})
            {
                RedemptionVerbProcessor pB;
                configureProcessor(pB, false, sr, 256); applyV01Baseline(pB);
                setParam(pB, kModeParamId, 3.0f); setParam(pB, kDecaySecParamId, 2.0f); setParam(pB, kBassMultParamId, bm);
                wavOk = wavOk && writeFloat32Wav(outDir.getChildFile(fn), sr, runThroughProcessor(pB, imp6, false, 256));
            }
        }

        // SmartDucker 0% vs 80% vocal envelope export
        {
            const auto voc = makeVocalEnvelopeBuffer(sr, 3.0, 0.5, 1.0, -12.0, 67890u);
            for (const auto& [dk, fn] : std::array<std::pair<float, const char*>, 2> {{ { 0.0f, "v10_duck_0.wav" }, { 80.0f, "v10_duck_80.wav" } }})
            {
                RedemptionVerbProcessor pD;
                configureProcessor(pD, false, sr, 256); applyV01Baseline(pD);
                setParam(pD, kDecaySecParamId, 2.5f); setParam(pD, kDuckingParamId, dk);
                wavOk = wavOk && writeFloat32Wav(outDir.getChildFile(fn), sr, runThroughProcessor(pD, voc, false, 256));
            }
        }

        // Input EQ 12 / 24 / 36 dB/oct Butterworth slope verification exports (200 Hz / 4 kHz)
        {
            RedemptionVerbProcessor pFlat;
            configureProcessor(pFlat, false, sr, 256); applyV01Baseline(pFlat);
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v10_pink_eq_clean.wav"), sr, runThroughProcessor(pFlat, pink3, false, 256));

            for (const auto& [slIdx, fn] : std::array<std::pair<int, const char*>, 3> {{
                     { 0, "v10_pink_eq_12.wav" }, { 1, "v10_pink_eq_24.wav" }, { 2, "v10_pink_eq_36.wav" }
                 }})
            {
                RedemptionVerbProcessor pEq;
                configureProcessor(pEq, false, sr, 256); applyV01Baseline(pEq);
                setParam(pEq, kLowCutHzParamId, 200.0f);
                setParam(pEq, kHighCutHzParamId, 4000.0f);
                setParam(pEq, kLowCutSlopeParamId, static_cast<float>(slIdx));
                setParam(pEq, kHighCutSlopeParamId, static_cast<float>(slIdx));
                wavOk = wavOk && writeFloat32Wav(outDir.getChildFile(fn), sr, runThroughProcessor(pEq, pink3, false, 256));
            }
        }

        // Render v1.0 release UI preview PNGs at 125% (1200x700) WITH REAL LIVE FIFO/TIMER TELEMETRY!
        bool uiOk = true;
        auto renderUiPreview = [&](int presetIdx, bool setBypass, const char* pngName) {
            RedemptionVerbProcessor uiProc;
            configureProcessor(uiProc, false, sr, 256);
            uiProc.loadFactoryPreset(presetIdx);
            if (setBypass)
                setParam(uiProc, kBypassParamId, 1.0f);
            std::unique_ptr<juce::AudioProcessorEditor> rawEd(uiProc.createEditor());
            if (auto* ed = dynamic_cast<RedemptionVerbEditor*>(rawEd.get()))
            {
                ed->applyUiScale(1.25f, false);
                uiProc.setEditorVisible(true);
                const auto src = makePinkNoiseBuffer(sr, 0.60, -14.0, 888u);
                juce::MidiBuffer midi;
                constexpr int kFrameSamp = 1600; // ~33 ms (30 Hz UI refresh cadence)
                for (int off = 0; off < src.getNumSamples(); off += kFrameSamp)
                {
                    const int n = std::min(kFrameSamp, src.getNumSamples() - off);
                    juce::AudioBuffer<float> chunk(2, n);
                    chunk.copyFrom(0, 0, src, 0, off, n);
                    chunk.copyFrom(1, 0, src, 1, off, n);
                    uiProc.processBlock(chunk, midi);
                    ed->runTelemetryRefreshForTest();
                }

                juce::Image snap(juce::Image::ARGB, ed->getWidth(), ed->getHeight(), true, juce::SoftwareImageType());
                juce::Graphics g(snap);
                ed->paintEntireComponent(g, true);
                if (auto strm = outDir.getChildFile(pngName).createOutputStream())
                {
                    strm->setPosition(0); strm->truncate();
                    juce::PNGImageFormat().writeImageToStream(snap, *strm);
                }
                return true;
            }
            return false;
        };
        uiOk = uiOk && renderUiPreview(3,  false, "ui_preview_v10.png");         // 华丽大厅主唱 (Hall, 24dB LC)
        uiOk = uiOk && renderUiPreview(12, false, "ui_preview_v10_sync.png");    // 深空人声铺底 (Space, 1/16 Sync Active + 7.5s!)
        uiOk = uiOk && renderUiPreview(48, false, "ui_preview_v10_shimmer.png"); // 极光八度云层 (Shimmer)
        uiOk = uiOk && renderUiPreview(18, false, "ui_preview_v10_nonlin.png");  // 80s 爆发军鼓 (Nonlin)
        uiOk = uiOk && renderUiPreview(47, true,  "ui_preview_v10_bypass.png");  // 贝斯高频空间层 (36dB LC + Bypass ON)

        // Export additional redteam WAVs: default bass_mult=1.00x vs 1.01x @ damping=100% + Shimmer 3s IR
        {
            const auto imp6 = makeImpulseBuffer(sr, 6.5, 64);
            for (const auto& [mIdx, bm, fn] : std::array<std::tuple<int, float, const char*>, 3> {{
                     { 3, 1.00f, "v10_hall_bass100_damp100.wav" },
                     { 3, 1.01f, "v10_hall_bass101_damp100.wav" },
                     { 0, 1.00f, "v10_plate_bass100_damp100.wav" }
                 }})
            {
                auto pLf = std::make_unique<RedemptionVerbProcessor>();
                configureProcessor(*pLf, false, sr, 256); applyV01Baseline(*pLf);
                setParam(*pLf, kModeParamId, static_cast<float>(mIdx));
                setParam(*pLf, kDecaySecParamId, 2.0f);
                setParam(*pLf, kDampingParamId, 100.0f);
                setParam(*pLf, kBassMultParamId, bm);
                wavOk = wavOk && writeFloat32Wav(outDir.getChildFile(fn), sr, runThroughProcessor(*pLf, imp6, false, 256));
            }

            auto pShIr = std::make_unique<RedemptionVerbProcessor>();
            configureProcessor(*pShIr, false, sr, 256); applyV01Baseline(*pShIr);
            setParam(*pShIr, kModeParamId, 6.0f);
            setParam(*pShIr, kDecaySecParamId, 3.0f);
            setParam(*pShIr, kDampingParamId, 30.0f);
            setParam(*pShIr, kShimmerAmountParamId, 50.0f);
            wavOk = wavOk && writeFloat32Wav(outDir.getChildFile("v10_shimmer_ir_3s.wav"), sr,
                                             runThroughProcessor(*pShIr, makeImpulseBuffer(sr, 7.5, 64), false, 256));
        }

        // Verify double-click numeric readout keyboard typing across unit boundaries, rejections, & DAW automation gestures!
        bool inlineInputOk = false;
        bool gesturePairsOk = false;
        bool syncedKnobDragOk = false;
        {
            struct GestureSpy final : public juce::AudioProcessorParameter::Listener
            {
                int begins = 0;
                int ends   = 0;
                void parameterValueChanged(int, float) override {}
                void parameterGestureChanged(int, bool gestureIsStarting) override
                {
                    if (gestureIsStarting) ++begins;
                    else                   ++ends;
                }
            };

            RedemptionVerbProcessor tp;
            configureProcessor(tp, false, sr, 256);
            tp.loadFactoryPreset(12); // 深空人声铺底 (pre_delay_sync = 3 -> 1/16 = 125ms @ 120 BPM)

            GestureSpy spy;
            const std::array<const char*, 9> watchedIds {{
                kHighCutHzParamId, kLowCutHzParamId, kMixParamId, kDecaySecParamId,
                kPreDelayMsParamId, kPreDelaySyncParamId, kColorModeParamId, kModeParamId, kLowCutSlopeParamId
            }};
            for (const char* pid : watchedIds)
                if (auto* p = tp.getAPVTS().getParameter(pid))
                    p->addListener(&spy);

            std::unique_ptr<juce::AudioProcessorEditor> rawEd(tp.createEditor());
            if (auto* ed = dynamic_cast<RedemptionVerbEditor*>(rawEd.get()))
            {
                // Verify synced pre-delay knob visual pointer points at synced 125ms (NOT stored 30ms!)
                const double syncedProp = ed->getPreDelayVisualPropForTest();
                const bool visualAligned = (syncedProp > 0.65); // 125ms on 0..250ms skew=60ms is ~0.72; 30ms is ~0.34

                // Verify cross-unit & strict rejection rules (P1-7)
                const bool tHi   = ed->simulateTypedKnobInputForTest(kHighCutHzParamId, "8.5k")
                                && std::abs(getParam(tp, kHighCutHzParamId) - 8500.0f) < 1.0f;
                const bool tLo   = ed->simulateTypedKnobInputForTest(kLowCutHzParamId, "180Hz")
                                && std::abs(getParam(tp, kLowCutHzParamId) - 180.0f) < 0.5f;
                const bool tMix  = ed->simulateTypedKnobInputForTest(kMixParamId, "35%")
                                && std::abs(getParam(tp, kMixParamId) - 35.0f) < 0.2f;
                // Seconds knob typed "350ms" -> 0.35 s (NOT 20.0 s!)
                const bool tMsToSec = ed->simulateTypedKnobInputForTest(kDecaySecParamId, "350ms")
                                   && std::abs(getParam(tp, kDecaySecParamId) - 0.35f) < 0.02f;
                // Milliseconds knob typed "0.05s" -> 50 ms & auto-unsyncs!
                const bool tSecToMs = (std::abs(getParam(tp, kPreDelaySyncParamId) - 3.0f) < 0.1f)
                                   && ed->simulateTypedKnobInputForTest(kPreDelayMsParamId, "0.05s")
                                   && (std::abs(getParam(tp, kPreDelaySyncParamId) - 0.0f) < 0.1f)
                                   && (std::abs(getParam(tp, kPreDelayMsParamId) - 50.0f) < 0.5f);
                // Reject invalid / negative / empty / wrong-dimension inputs without changing values!
                const bool tReject = (! ed->simulateTypedKnobInputForTest(kMixParamId, "-50"))
                                  && (! ed->simulateTypedKnobInputForTest(kMixParamId, ""))
                                  && (! ed->simulateTypedKnobInputForTest(kMixParamId, "abc"))
                                  && (! ed->simulateTypedKnobInputForTest(kMixParamId, "1k"))
                                  && (! ed->simulateTypedKnobInputForTest(kDecaySecParamId, "1k"))
                                  && (! ed->simulateTypedKnobInputForTest(kPreDelayMsParamId, "1k"))
                                  && std::abs(getParam(tp, kMixParamId) - 35.0f) < 0.2f
                                  && std::abs(getParam(tp, kDecaySecParamId) - 0.35f) < 0.02f;

                // Nonlin gate supports both "350ms" and "0.50s"
                ed->simulateMenuParamChangeForTest(kModeParamId, 7.0f); // Nonlin
                const bool tNonlinMs = ed->simulateTypedKnobInputForTest(kDecaySecParamId, "350ms")
                                    && std::abs(redemption::dsp::computeNonlinGateSeconds(getParam(tp, kDecaySecParamId)) - 0.35f) < 0.015f;
                const bool tNonlinS  = ed->simulateTypedKnobInputForTest(kDecaySecParamId, "0.50s")
                                    && std::abs(redemption::dsp::computeNonlinGateSeconds(getParam(tp, kDecaySecParamId)) - 0.50f) < 0.015f;

                // Color button & menu selectors must emit paired begin/end gestures!
                ed->simulateColorButtonClickForTest(2);
                ed->simulateMenuParamChangeForTest(kLowCutSlopeParamId, 2.0f);
                ed->simulateMenuParamChangeForTest(kPreDelaySyncParamId, 6.0f); // re-enable 1/8 sync
                const bool draggedOk = ed->simulatePreDelayDragWhileSyncedForTest(42.0f)
                                    && (std::abs(getParam(tp, kPreDelaySyncParamId) - 0.0f) < 0.1f)
                                    && (std::abs(getParam(tp, kPreDelayMsParamId) - 42.0f) < 0.5f);

                inlineInputOk    = tHi && tLo && tMix && tMsToSec && tSecToMs && tReject && tNonlinMs && tNonlinS;
                syncedKnobDragOk = visualAligned && draggedOk;
                gesturePairsOk   = (spy.begins >= 10) && (spy.begins == spy.ends);
            }

            for (const char* pid : watchedIds)
                if (auto* p = tp.getAPVTS().getParameter(pid))
                    p->removeListener(&spy);
        }

        checks.push_back({
            "v10_full_regression_wav_and_ui_export",
            wavOk && uiOk && inlineInputOk && gesturePairsOk && syncedKnobDragOk,
            (wavOk && uiOk && inlineInputOk && gesturePairsOk && syncedKnobDragOk) ? 1.0 : 0.0,
            "v1.0 WAVs, 5 live UI PNGs, cross-unit typed input & rejections, paired DAW gestures, synced knob drag",
            "wavOk=" + std::to_string(wavOk) + ", uiOk=" + std::to_string(uiOk)
                + ", inlineInputOk=" + std::to_string(inlineInputOk)
                + ", gesturePairsOk=" + std::to_string(gesturePairsOk)
                + ", syncedKnobDragOk=" + std::to_string(syncedKnobDragOk)
        });
    }

    // -------------------------------------------------------------------------
    // 5b. Redteam Blind-Spot Gates #1, #3b, #5, #6, #8 (heap-allocated processors to stay light on stack!)
    // -------------------------------------------------------------------------
    // Gate #1: 192 kHz + 1/64-sample small blocks + pendingMode rapid-switch worst-case single-block latency
    {
        auto proc192Ptr = std::make_unique<RedemptionVerbProcessor>();
        auto& proc192 = *proc192Ptr;
        configureProcessor(proc192, false, 192000.0, 64);
        applyV01Baseline(proc192);
        proc192.setEditorVisible(false);

        // 1-sample block smoke check @ 192 kHz
        bool oneSampleOk = true;
        {
            juce::AudioBuffer<float> s1(2, 1);
            juce::MidiBuffer midi;
            for (int i = 0; i < 256; ++i)
            {
                const float v = 0.1f * std::sin(static_cast<float>(i) * 0.1f);
                s1.setSample(0, 0, v);
                s1.setSample(1, 0, v);
                proc192.processBlock(s1, midi);
                if (! std::isfinite(s1.getSample(0, 0)) || ! std::isfinite(s1.getSample(1, 0)))
                    oneSampleOk = false;
            }
        }

        // Measure worst-case single 64-sample block latency across forced pendingMode rapid switches @ 192 kHz
        const auto blkSrc = makePinkNoiseBuffer(192000.0, 64.0 / 192000.0, -18.0, 19200u);
        juce::AudioBuffer<float> work(2, 64);
        juce::MidiBuffer midi;
        std::vector<double> switchPeaksUs;
        bool finite192 = true;
        const std::array<int, 8> seq { 0, 1, 3, 4, 5, 6, 7, 2 };

        for (int trial = 0; trial < 5; ++trial)
        {
            double trialMaxUs = 0.0;
            for (int blk = 0; blk < 180; ++blk)
            {
                if (blk % 15 == 0)
                    setParam(proc192, kModeParamId, static_cast<float>(seq[static_cast<size_t>((blk / 15 + trial) % 8)]));
                work.copyFrom(0, 0, blkSrc, 0, 0, 64);
                work.copyFrom(1, 0, blkSrc, 1, 0, 64);
                const auto t0 = std::chrono::steady_clock::now();
                proc192.processBlock(work, midi);
                const auto t1 = std::chrono::steady_clock::now();
                const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
                if (blk >= 10)
                    trialMaxUs = std::max(trialMaxUs, us);
                if (inspectBuffer(work).hasNanOrInf)
                    finite192 = false;
            }
            switchPeaksUs.push_back(trialMaxUs);
        }
        std::sort(switchPeaksUs.begin(), switchPeaksUs.end());
        const double medianWorstUs = switchPeaksUs[switchPeaksUs.size() / 2]; // robust against single OS preemption spike
        const bool ok = oneSampleOk && finite192 && (medianWorstUs < 200.0); // 64 samples @ 192kHz budget = 333 us
        checks.push_back({
            "v10_192khz_small_block_and_switch_latency", ok, medianWorstUs,
            "192kHz 1/64-sample zero NaN & median worst-case pendingMode switch block < 200 us (RT budget 333 us)",
            "oneSampleOk=" + std::to_string(oneSampleOk) + ", medianWorstBlockUs=" + std::to_string(medianWorstUs)
        });
    }

    // Gate #3b: Shimmer extreme 20s / 100% / 0% damping stability (10s pink + 10s 440 Hz sine)
    {
        bool ok = true;
        double worstPeak = 0.0;
        for (int kind = 0; kind < 2; ++kind)
        {
            auto pExtPtr = std::make_unique<RedemptionVerbProcessor>();
            auto& pExt = *pExtPtr;
            configureProcessor(pExt, false, 48000.0, 256);
            applyV01Baseline(pExt);
            setParam(pExt, kModeParamId, 6.0f);
            setParam(pExt, kDecaySecParamId, 20.0f);
            setParam(pExt, kShimmerAmountParamId, 100.0f);
            setParam(pExt, kDampingParamId, 0.0f);
            const auto src = (kind == 0)
                ? makePinkNoiseBuffer(48000.0, 10.0, -18.0, 3333u)
                : makeSineBuffer(48000.0, 10.0, 440.0, static_cast<float>(std::pow(10.0, -18.0 / 20.0)), true);
            const auto out = runThroughProcessor(pExt, src, false, 256);
            const auto st  = inspectBuffer(out);
            worstPeak = std::max(worstPeak, st.maxAbsValue);
            if (st.hasNanOrInf || st.maxAbsValue > 2.0001)
                ok = false;
        }
        checks.push_back({
            "v10_shimmer_extreme_20s_100pct_0damp_stability", ok, worstPeak,
            "10s pink & 440Hz sine @ decay=20s/shimmer=100%/damp=0% finite & peak <= 2.0",
            "worstPeak=" + std::to_string(worstPeak)
        });
    }

    // Gate #5: Crossfade pending turn-out-and-back + Color 3-way switch no -6 dB dip + SVF 44.1k passthrough & endpoints + Nonlin sweep
    {
        const float ampM18 = static_cast<float>(std::pow(10.0, -18.0 / 20.0));
        auto maxFirstDiffWindow = [](const juce::AudioBuffer<float>& buf, int i0, int i1) -> double {
            double maxD = 0.0;
            const int end = std::min(i1, buf.getNumSamples() - 1);
            for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            {
                const float* p = buf.getReadPointer(ch);
                for (int i = std::max(1, i0); i <= end; ++i)
                    maxD = std::max(maxD, std::abs(static_cast<double>(p[i] - p[i - 1])));
            }
            return maxD;
        };

        // 5a. EngineSwitcher pending cancel (Plate -> Hall, mid-fade touch Room -> back to Hall)
        bool pendingCancelOk = true;
        {
            auto pSwPtr = std::make_unique<RedemptionVerbProcessor>();
            auto& pSw = *pSwPtr;
            configureProcessor(pSw, false, 48000.0, 64);
            applyV01Baseline(pSw);
            setParam(pSw, kModeParamId, 0.0f); // Plate
            const auto sine = makeSineBuffer(48000.0, 0.25, 1000.0, ampM18, true);
            juce::AudioBuffer<float> out(2, sine.getNumSamples());
            juce::MidiBuffer midi;
            for (int off = 0; off < sine.getNumSamples(); off += 64)
            {
                const int n = std::min(64, sine.getNumSamples() - off);
                if (off == 4800) setParam(pSw, kModeParamId, 3.0f); // t=100ms: Plate -> Hall (20ms fade)
                if (off == 5056) setParam(pSw, kModeParamId, 1.0f); // t=105ms: touch Room mid-fade
                if (off == 5248) setParam(pSw, kModeParamId, 3.0f); // t=109ms: return to Hall before fade ends!
                juce::AudioBuffer<float> blk(2, n);
                blk.copyFrom(0, 0, sine, 0, off, n);
                blk.copyFrom(1, 0, sine, 1, off, n);
                pSw.processBlock(blk, midi);
                out.copyFrom(0, off, blk, 0, 0, n);
                out.copyFrom(1, off, blk, 1, 0, n);
            }
            const double sBefore = maxFirstDiffWindow(out, 1200, 4400);
            const double sAfter  = maxFirstDiffWindow(out, 8500, out.getNumSamples() - 64);
            const double sRef    = std::max({ sBefore, sAfter, 1e-6 });
            const double sMid    = maxFirstDiffWindow(out, 4700, 8200);
            pendingCancelOk = (! inspectBuffer(out).hasNanOrInf) && (sMid <= 2.5 * sRef);
        }

        // 5b. ColorProcessor 3-way rapid switch Clean -> Warm -> (10ms) Vintage envelope dip <= 1.5 dB
        double colorDipDb = 0.0;
        bool colorOk = true;
        {
            redemption::dsp::ColorProcessor cp;
            cp.prepare(48000.0);
            cp.setTargetMode(0); // Clean
            const int totalN = 4800; // 100 ms
            std::vector<float> bufL(static_cast<size_t>(totalN)), bufR(static_cast<size_t>(totalN));
            for (int i = 0; i < totalN; ++i)
            {
                const float s = ampM18 * static_cast<float>(std::sin(2.0 * kPi * 1000.0 * static_cast<double>(i) / 48000.0));
                bufL[static_cast<size_t>(i)] = s;
                bufR[static_cast<size_t>(i)] = s;
            }
            for (int off = 0; off < totalN; off += 64)
            {
                const int n = std::min(64, totalN - off);
                if (off == 960)  cp.setTargetMode(1); // t=20ms: Clean -> Warm
                if (off == 1408) cp.setTargetMode(2); // t=29.3ms (halfway!): Warm -> Vintage
                cp.processSubBlock(bufL.data() + off, bufR.data() + off, n);
            }
            // Measure 2 ms sliding RMS across the transition (10ms .. 90ms)
            const int win = 96; // 2 ms = 2 full 1kHz cycles
            double refRms = 0.0;
            for (int i = 200; i < 200 + win; ++i)
                refRms += static_cast<double>(bufL[static_cast<size_t>(i)]) * bufL[static_cast<size_t>(i)];
            refRms = std::sqrt(refRms / static_cast<double>(win));
            double minRms = refRms;
            for (int start = 800; start + win < 4200; start += 24)
            {
                double sq = 0.0;
                for (int i = start; i < start + win; ++i)
                    sq += static_cast<double>(bufL[static_cast<size_t>(i)]) * bufL[static_cast<size_t>(i)];
                minRms = std::min(minRms, std::sqrt(sq / static_cast<double>(win)));
            }
            colorDipDb = 20.0 * std::log10(std::max(refRms, 1e-12) / std::max(minRms, 1e-12));
            colorOk = (colorDipDb <= 1.5);
        }

        // 5c. InputFilterSVF: 44.1 kHz @ 20 kHz exact passthrough + click-free sweep across 20.5 Hz & 19950 Hz @ 36 dB/oct
        bool svf441BypassOk = false;
        bool svfSweepClickFree = false;
        {
            redemption::dsp::InputFilterSVF svf441;
            svf441.prepare(44100.0);
            svf441.setTargets(20.0f, 20000.0f, 2, 2); // 36 dB/oct at both endpoints
            std::vector<float> aL(2048), aR(2048), refL(2048);
            for (int i = 0; i < 2048; ++i)
            {
                const float s = 0.5f * static_cast<float>(std::sin(2.0 * kPi * 10000.0 * static_cast<double>(i) / 44100.0));
                aL[static_cast<size_t>(i)] = aR[static_cast<size_t>(i)] = refL[static_cast<size_t>(i)] = s;
            }
            for (int off = 0; off < 2048; off += 64)
                svf441.processSubBlock(aL.data() + off, aR.data() + off, 64);
            double maxErr = 0.0;
            for (int i = 0; i < 2048; ++i)
                maxErr = std::max(maxErr, std::abs(static_cast<double>(aL[static_cast<size_t>(i)] - refL[static_cast<size_t>(i)])));
            svf441BypassOk = (maxErr < 1e-6);

            // Sweep across 20.5 Hz & 19950 Hz at 36 dB/oct on 8 kHz sine @ 48 kHz
            redemption::dsp::InputFilterSVF svfSw;
            svfSw.prepare(48000.0);
            svfSw.setTargets(180.0f, 18000.0f, 2, 2);
            const int N = 14400; // 300 ms
            juce::AudioBuffer<float> sb(2, N);
            for (int i = 0; i < N; ++i)
            {
                const float s = ampM18 * static_cast<float>(std::sin(2.0 * kPi * 2000.0 * static_cast<double>(i) / 48000.0));
                sb.setSample(0, i, s);
                sb.setSample(1, i, s);
            }
            for (int off = 0; off < N; off += 64)
            {
                const int n = std::min(64, N - off);
                if (off == 3200)      svfSw.setTargets(20.0f, 20000.0f, 2, 2);  // fade out both filters
                else if (off == 7680) svfSw.setTargets(120.0f, 16000.0f, 2, 2); // fade back in
                svfSw.processSubBlock(sb.getWritePointer(0, off), sb.getWritePointer(1, off), n);
            }
            const double sRef = std::max({ maxFirstDiffWindow(sb, 512, 2800), maxFirstDiffWindow(sb, 10500, N - 64), 1e-6 });
            const double sMid = maxFirstDiffWindow(sb, 3000, 10200);
            svfSweepClickFree = (! inspectBuffer(sb).hasNanOrInf) && (sMid <= 2.5 * sRef);
        }

        // 5d. Nonlin rapid gate sweep click-free (P2-3 tap gain interpolation)
        bool nonlinSweepOk = false;
        {
            auto pNlPtr = std::make_unique<RedemptionVerbProcessor>();
            auto& pNl = *pNlPtr;
            configureProcessor(pNl, false, 48000.0, 64);
            applyV01Baseline(pNl);
            setParam(pNl, kModeParamId, 7.0f);
            setParam(pNl, kDecaySecParamId, redemption::dsp::computeDecaySecForNonlinGate(0.15f));
            const int totalN = 28800; // 0.6s
            const auto src = makeSineBuffer(48000.0, 0.6, 1000.0, ampM18, true);
            juce::AudioBuffer<float> out(2, totalN);
            juce::MidiBuffer midi;
            for (int off = 0; off < totalN; off += 64)
            {
                const int n = std::min(64, totalN - off);
                if (off >= 9600 && off < 14400)
                {
                    const float u = static_cast<float>(off - 9600) / 4800.0f;
                    setParam(pNl, kDecaySecParamId, redemption::dsp::computeDecaySecForNonlinGate(0.15f + 0.95f * u));
                }
                juce::AudioBuffer<float> blk(2, n);
                blk.copyFrom(0, 0, src, 0, off, n);
                blk.copyFrom(1, 0, src, 1, off, n);
                pNl.processBlock(blk, midi);
                out.copyFrom(0, off, blk, 0, 0, n);
                out.copyFrom(1, off, blk, 1, 0, n);
            }
            const double sRef = std::max({ maxFirstDiffWindow(out, 2400, 9000), maxFirstDiffWindow(out, 18000, totalN - 64), 1e-6 });
            const double sSw  = maxFirstDiffWindow(out, 9500, 17500);
            nonlinSweepOk = (! inspectBuffer(out).hasNanOrInf) && (sSw <= 2.5 * sRef);
        }

        const bool ok = pendingCancelOk && colorOk && svf441BypassOk && svfSweepClickFree && nonlinSweepOk;
        checks.push_back({
            "v10_crossfade_pending_color_dip_svf_and_nonlin_sweep", ok, colorDipDb,
            "pending cancel ok, 3-way color dip <= 1.5 dB, SVF 44.1k 20kHz passthrough & click-free endpoints, Nonlin sweep ok",
            "pendingCancel=" + std::to_string(pendingCancelOk) + ", colorDipDb=" + std::to_string(colorDipDb)
                + ", svf441Bypass=" + std::to_string(svf441BypassOk)
                + ", svfClickFree=" + std::to_string(svfSweepClickFree)
                + ", nonlinSweep=" + std::to_string(nonlinSweepOk)
        });
    }

    // Gate #6: Live UI Timer FIFO consumption -> mix=0% strictly silent wet spectrum, mix=40% live spectrum & ducking, 192kHz 8192-pt FFT
    {
        auto procUiPtr = std::make_unique<RedemptionVerbProcessor>();
        auto& procUi = *procUiPtr;
        configureProcessor(procUi, false, 48000.0, 256); // Default fresh load -> mix = 0%!
        std::unique_ptr<juce::AudioProcessorEditor> rawEd(procUi.createEditor());
        bool zeroMixSilent = false;
        bool activeMixLive = false;
        bool fft192Adaptive = false;
        float maxWetAtZeroMix = 0.0f;
        float maxWetAt40Mix   = -72.0f;

        if (auto* ed = dynamic_cast<RedemptionVerbEditor*>(rawEd.get()))
        {
            procUi.setEditorVisible(true);
            const auto pink = makePinkNoiseBuffer(48000.0, 0.45, -14.0, 5151u);
            juce::MidiBuffer midi;
            for (int off = 0; off < pink.getNumSamples(); off += 1600)
            {
                const int n = std::min(1600, pink.getNumSamples() - off);
                juce::AudioBuffer<float> blk(2, n);
                blk.copyFrom(0, 0, pink, 0, off, n);
                blk.copyFrom(1, 0, pink, 1, off, n);
                procUi.processBlock(blk, midi);
                ed->runTelemetryRefreshForTest();
            }
            const auto& dryDb0 = ed->getSpectrumAnalyzerForTest().getDryDb();
            const auto& wetDb0 = ed->getSpectrumAnalyzerForTest().getWetDb();
            const float maxDry0 = *std::max_element(dryDb0.begin(), dryDb0.end());
            maxWetAtZeroMix     = *std::max_element(wetDb0.begin(), wetDb0.end());
            zeroMixSilent = (maxDry0 > -35.0f) && (maxWetAtZeroMix <= -71.5f);

            // Raise mix to 40% & ducking to 50% -> wet spectrum and ducking meter MUST respond!
            setParam(procUi, kMixParamId, 40.0f);
            setParam(procUi, kDuckingParamId, 50.0f);
            for (int off = 0; off < pink.getNumSamples(); off += 1600)
            {
                const int n = std::min(1600, pink.getNumSamples() - off);
                juce::AudioBuffer<float> blk(2, n);
                blk.copyFrom(0, 0, pink, 0, off, n);
                blk.copyFrom(1, 0, pink, 1, off, n);
                procUi.processBlock(blk, midi);
                ed->runTelemetryRefreshForTest();
            }
            const auto& wetDb40 = ed->getSpectrumAnalyzerForTest().getWetDb();
            maxWetAt40Mix = *std::max_element(wetDb40.begin(), wetDb40.end());
            activeMixLive = (maxWetAt40Mix > -45.0f) && (procUi.getDuckingGrDb() > 1.5f);

            // 192 kHz adaptive 8192-point FFT verification (P2-4)
            configureProcessor(procUi, false, 192000.0, 256);
            procUi.setEditorVisible(true);
            auto blk192 = makePinkNoiseBuffer(192000.0, 0.05, -14.0, 6161u);
            procUi.processBlock(blk192, midi);
            ed->runTelemetryRefreshForTest();
            fft192Adaptive = (ed->getSpectrumAnalyzerForTest().getActiveFftSize() == 8192);
        }

        const bool ok = zeroMixSilent && activeMixLive && fft192Adaptive;
        checks.push_back({
            "v10_live_ui_fifo_zero_mix_and_192k_fft", ok, static_cast<double>(maxWetAtZeroMix),
            "mix=0% wetDb <= -71.5 dB, mix=40% wetDb > -45 dB & duckGR > 1.5 dB, 192kHz FFT == 8192",
            "maxWetAt0%=" + std::to_string(maxWetAtZeroMix) + "dB, maxWetAt40%=" + std::to_string(maxWetAt40Mix)
                + "dB, fft192Adaptive=" + std::to_string(fft192Adaptive)
        });
    }

    // Gate #8: Multi-threaded concurrent getState/setState/UI-read/processBlock stress + P2-1 same-name user preset & '*' modified state
    {
        bool concurrentOk = true;
        {
            auto procMtPtr = std::make_unique<RedemptionVerbProcessor>();
            auto& procMt = *procMtPtr;
            configureProcessor(procMt, false, 48000.0, 256);
            juce::MemoryBlock blob1, blob2;
            procMt.loadFactoryPreset(0);
            procMt.getStateInformation(blob1);
            procMt.loadFactoryPreset(12);
            procMt.getStateInformation(blob2);

            std::atomic<bool> stopFlag { false };
            std::atomic<bool> workerErr { false };

            std::thread tGet([&]() {
                for (int i = 0; i < 200; ++i)
                {
                    juce::MemoryBlock out;
                    procMt.getStateInformation(out);
                    if (out.getSize() < 32)
                        workerErr.store(true);
                }
            });
            std::thread tSet([&]() {
                for (int i = 0; i < 200; ++i)
                {
                    const auto& b = (i & 1) ? blob1 : blob2;
                    procMt.setStateInformation(b.getData(), static_cast<int>(b.getSize()));
                }
            });
            std::thread tUi([&]() {
                while (! stopFlag.load(std::memory_order_relaxed))
                {
                    const auto snap = procMt.getPresetIdentitySnapshot();
                    if (snap.name.isEmpty())
                        workerErr.store(true);
                    (void) procMt.getActiveAbSlot();
                    (void) procMt.isMixLock();
                }
            });

            // Simultaneously run real-time processBlock on main thread (verifying zero lock contention!)
            const auto blk = makePinkNoiseBuffer(48000.0, 256.0 / 48000.0, -18.0, 7777u);
            juce::AudioBuffer<float> work(2, 256);
            juce::MidiBuffer midi;
            for (int i = 0; i < 120; ++i)
            {
                work.copyFrom(0, 0, blk, 0, 0, 256);
                work.copyFrom(1, 0, blk, 1, 0, 256);
                procMt.processBlock(work, midi);
            }

            tGet.join();
            tSet.join();
            stopFlag.store(true, std::memory_order_relaxed);
            tUi.join();
            concurrentOk = ! workerErr.load();
        }

        // P2-1: Modified '*' flag & same-name user preset reload preserving file handle and NOT reverting to factory description
        bool sameNameUserOk = false;
        {
            const juce::File tmpDir = outDir.getChildFile("tmp_v10_samename_user");
            tmpDir.deleteRecursively();

            auto pSavePtr = std::make_unique<RedemptionVerbProcessor>();
            auto& pSave = *pSavePtr;
            configureProcessor(pSave, false, 48000.0, 256);
            pSave.loadFactoryPreset(0); // "贴耳主唱"
            const bool cleanInitially = ! pSave.isCurrentPresetModified() && ! pSave.isCurrentPresetUser();
            setParam(pSave, kDecaySecParamId, 3.33f);
            const bool dirtyAfterTweak = pSave.isCurrentPresetModified();

            juce::File savedFile;
            const bool saved = pSave.saveCurrentAsUserPreset(juce::String::fromUTF8("贴耳主唱"), savedFile, tmpDir);
            const bool userAfterSave = pSave.isCurrentPresetUser() && ! pSave.isCurrentPresetModified() && (pSave.getCurrentPresetFile() == savedFile);

            juce::MemoryBlock stateBlob;
            pSave.getStateInformation(stateBlob);

            auto pReloadPtr = std::make_unique<RedemptionVerbProcessor>();
            auto& pReload = *pReloadPtr;
            configureProcessor(pReload, false, 48000.0, 256);
            pReload.setStateInformation(stateBlob.getData(), static_cast<int>(stateBlob.getSize()));
            const bool reloadedUserPreserved = pReload.isCurrentPresetUser()
                                            && (pReload.getCurrentPresetName() == juce::String::fromUTF8("贴耳主唱"))
                                            && (pReload.getCurrentPresetFile() == savedFile)
                                            && pReload.getCurrentPresetDescription().isEmpty();

            tmpDir.deleteRecursively();
            sameNameUserOk = cleanInitially && dirtyAfterTweak && saved && userAfterSave && reloadedUserPreserved;
        }

        const bool ok = concurrentOk && sameNameUserOk;
        checks.push_back({
            "v10_concurrent_state_safety_and_same_name_user_preset", ok, ok ? 1.0 : 0.0,
            "3-thread concurrent get/set/UI + RT processBlock zero race + P2-1 modified '*' & same-name user reload",
            "concurrentOk=" + std::to_string(concurrentOk) + ", sameNameUserOk=" + std::to_string(sameNameUserOk)
        });
    }

    // -------------------------------------------------------------------------
    // 6. All 4 Engine Families Single-Core Release CPU Budget (48 kHz / 256 samples)
    // -------------------------------------------------------------------------
    {
        const auto srcBlock = makePinkNoiseBuffer(48000.0, 256.0 / 48000.0, -18.0, 999u);
        auto benchMode = [&](int modeIdx) -> double {
            RedemptionVerbProcessor proc;
            configureProcessor(proc, false, 48000.0, 256);
            const auto& list = proc.getPresetManager().getFactoryPresets();
            for (int i = 0; i < static_cast<int>(list.size()); ++i)
                if (list[static_cast<size_t>(i)].getModeIndex() == modeIdx) { proc.loadFactoryPreset(i); break; }
            proc.setEditorVisible(false);
            juce::AudioBuffer<float> work(2, 256);
            juce::MidiBuffer midi;
            for (int i = 0; i < 100; ++i) { work.copyFrom(0, 0, srcBlock, 0, 0, 256); work.copyFrom(1, 0, srcBlock, 1, 0, 256); proc.processBlock(work, midi); }
            constexpr int kIters = 1000;
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < kIters; ++i) { work.copyFrom(0, 0, srcBlock, 0, 0, 256); work.copyFrom(1, 0, srcBlock, 1, 0, 256); proc.processBlock(work, midi); }
            const auto t1 = std::chrono::steady_clock::now();
            return std::chrono::duration<double, std::micro>(t1 - t0).count() / static_cast<double>(kIters);
        };

        const double plateUs   = benchMode(0);
        const double fdnUs     = benchMode(3);
        const double shimmerUs = benchMode(6);
        const double nonlinUs  = benchMode(7);
        benchmarkAvgBlockUs    = std::max({ plateUs, fdnUs, shimmerUs, nonlinUs });

        const bool ok = (plateUs < 133.0) && (fdnUs < 240.0) && (shimmerUs < 240.0) && (nonlinUs < 240.0);
        checks.push_back({
            "v10_cpu_all_4_engines_48k_256", ok, benchmarkAvgBlockUs,
            "Plate < 133 us, FDN/Shimmer/Nonlin < 240 us",
            "plate=" + std::to_string(plateUs) + "us, fdn=" + std::to_string(fdnUs)
                + "us, shimmer=" + std::to_string(shimmerUs) + "us, nonlin=" + std::to_string(nonlinUs) + "us"
        });
    }

    return writeSummaryAndReturn(outDir, "v1.0", benchmarkAvgBlockUs, checks);
}

} // namespace

int main(int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    std::string stage = "v1.0";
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
    if (stage == "v0.2")
        return runV02(outDir);
    if (stage == "v0.3")
        return runV03(outDir);
    if (stage == "v1.0")
        return runV10(outDir);

    std::cerr << "[ERROR] Unknown stage '" << stage
              << "'. Valid stages: phase0, v0.1, v0.2, v0.3, v1.0.\n";
    return 2;
}
