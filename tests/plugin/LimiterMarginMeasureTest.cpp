// tests/plugin/LimiterMarginMeasureTest.cpp
// Limiter margin measurement for scripts/measure_limiter_margin.py. Hidden
// ([.measure]): it runs only when asked
//
//   KHENSU_LIMITER_LIST=<file of "<input.wav>\t<output prefix>" lines>
//   KhensuPluginTests.exe "[.measure][limiter]"
//
// Each input (already driven by the script, 32-bit float so it may pass
// 0 dBFS) goes through the three native limiters at a -1 dBTP ceiling, and
// each result is written as a 32-bit float WAV beside the prefix, latency
// removed, for the script to meter with the service's own BS.1770 meters:
//   <prefix>.native_chain.wav    OfflineChainRenderer, chain [Limiter -1 dB]
//                                (LimiterStage: 8x detector, 0.05 dB margin,
//                                the residual trim - the native Fix render)
//   <prefix>.native_preview.wav  RealtimeChain's Limiter stand-in (lookahead
//                                brickwall keyed on 4x true peak, MH-6)
//   <prefix>.plugin.wav          CopilotOutputStage, limiter on at -1 dB
//                                (the VST3's output ceiling, 4x detector)
#include <catch2/catch_test_macros.hpp>
#include "../../plugin-copilot/Source/CopilotOutputStage.h"
#include <khensu/dsp/ChainProcessor.h>
#include <khensu/dsp/OfflineChainRenderer.h>
#include <khensu/dsp/RealtimeChain.h>

#include <cmath>
#include <fstream>
#include <string>

namespace {
constexpr float kCeilingDb = -1.0f;
constexpr int kBlock = 512;

bool readWav(const juce::File& file, juce::AudioBuffer<float>& out, double& sampleRate)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (reader == nullptr || reader->lengthInSamples <= 0) return false;
    sampleRate = reader->sampleRate;
    const int channels = juce::jlimit(1, 2, static_cast<int>(reader->numChannels));
    out.setSize(channels, static_cast<int>(reader->lengthInSamples));
    return reader->read(&out, 0, out.getNumSamples(), 0, true, channels > 1);
}

bool writeWav(const juce::File& file, const juce::AudioBuffer<float>& buf, double sampleRate)
{
    file.deleteFile();
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    if (stream == nullptr) return false;
    const auto options = juce::AudioFormatWriterOptions{}
                             .withSampleRate(sampleRate)
                             .withNumChannels(buf.getNumChannels())
                             .withBitsPerSample(32)
                             .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor(stream, options);
    return writer != nullptr && writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

/// Runs `process(block)` over `in` plus `latency` samples of silence and
/// returns the output with the first `latency` samples dropped.
template <typename Process>
juce::AudioBuffer<float> runStreamed(const juce::AudioBuffer<float>& in, int latency, Process&& process)
{
    const int channels = in.getNumChannels();
    const int total = in.getNumSamples() + latency;
    juce::AudioBuffer<float> padded(channels, total);
    padded.clear();
    for (int c = 0; c < channels; ++c) padded.copyFrom(c, 0, in, c, 0, in.getNumSamples());
    juce::AudioBuffer<float> block(channels, kBlock);
    for (int start = 0; start < total; start += kBlock) {
        const int n = juce::jmin(kBlock, total - start);
        juce::AudioBuffer<float> view(padded.getArrayOfWritePointers(), channels, start, n);
        process(view);
    }
    juce::AudioBuffer<float> out(channels, in.getNumSamples());
    for (int c = 0; c < channels; ++c) out.copyFrom(c, 0, padded, c, latency, in.getNumSamples());
    return out;
}
} // namespace

TEST_CASE("Limiter margin measurement", "[.measure][limiter]")
{
    const auto listPath = juce::SystemStats::getEnvironmentVariable("KHENSU_LIMITER_LIST", {});
    if (listPath.isEmpty()) SKIP("set KHENSU_LIMITER_LIST");
    juce::StringArray lines;
    juce::File(listPath).readLines(lines);

    int measured = 0;
    for (const auto& rawLine : lines) {
        const auto line = rawLine.trim();
        if (line.isEmpty()) continue;
        const auto input = juce::File(line.upToFirstOccurrenceOf("\t", false, false));
        const auto prefix = line.fromFirstOccurrenceOf("\t", false, false);
        INFO(input.getFullPathName().toStdString());

        juce::AudioBuffer<float> audio;
        double sr = 0.0;
        REQUIRE(readWav(input, audio, sr));
        const int channels = audio.getNumChannels();

        // 1. The native chain render (the Fix render without the service).
        {
            khensu::dsp::ChainStageSpec limiter{"Limiter", {{"threshold_db", kCeilingDb}, {"release_ms", 60.0f}}};
            khensu::dsp::OfflineRenderOptions options;
            options.enforceGuardrail = false;
            const auto result = khensu::dsp::OfflineChainRenderer::renderFile(
                input, juce::File(prefix + ".native_chain.wav"), {limiter}, options);
            CHECK(result.status == khensu::dsp::OfflineRenderResult::Status::Rendered);
        }

        // 2. The live preview's stand-in: RealtimeChain's Limiter (keyed on 4x
        //    true peak since MH-6) at the limiter's own target.
        {
            khensu::dsp::RealtimeChain live;
            live.setLoudnessMatch(false);
            std::string error;
            REQUIRE(live.prepare({{"Limiter", {{"threshold_db", kCeilingDb}}}}, sr, channels, kBlock, error));
            const auto out = runStreamed(audio, live.latencySamples(), [&](juce::AudioBuffer<float>& b) {
                live.process(b.getArrayOfWritePointers(), b.getNumChannels(), b.getNumSamples());
            });
            CHECK(writeWav(juce::File(prefix + ".native_preview.wav"), out, sr));
        }

        // 3. The plugin's output stage with its limiter on at -1 dB.
        {
            khensu::CopilotOutputStage stage;
            stage.prepareToPlay(sr, kBlock, channels);
            const auto out = runStreamed(audio, stage.latencySamples(), [&](juce::AudioBuffer<float>& b) {
                stage.captureDry(b, 0);
                stage.process(b, false, true, kCeilingDb, 0, 0);
            });
            CHECK(writeWav(juce::File(prefix + ".plugin.wav"), out, sr));
        }
        ++measured;
    }
    CHECK(measured > 0);
}
