#pragma once

// ARA2 document controller of the KhensuCopilotARA target (CE-DAW-1).
// Compiled only when the target is an ARA effect; the regular KhensuCopilot
// target never sees these types.
#include <JuceHeader.h>

#if JucePlugin_Enable_ARA

#include "AraJobReaper.h"
#include "AraRegionRender.h"
#include "AraSession.h"
#include "../timeline/IssueTimeline.h"
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace khensu::ara {

/// HIGH-01: renders the playback regions the host assigns to this instance
/// from their audio sources, as an ARA2 playback renderer must - a host
/// that has handed a region to the renderer need not play that region
/// itself, so the old pass-through could leave the Copilot chain, meters and
/// live analysis running on silence. Readers are made in prepareToPlay
/// (message thread); realtime reads go through a BufferingAudioReader fed
/// by a shared read-ahead thread, with no wait (a late block is a short
/// dropout, never a stall). processBlock never allocates. The model is only
/// read under a try-lock the document controller holds while the host edits
/// it; while it is held (or a region's source rate differs from the
/// playback rate, which this renderer does not resample) the host's audio
/// is left untouched and processBlock returns false (fallback rendering).
/// The Copilot's own chain then runs on the rendered audio as it does
/// without ARA.
class KhensuAraPlaybackRenderer final : public juce::ARAPlaybackRenderer {
  public:
    KhensuAraPlaybackRenderer(ARA::PlugIn::DocumentController* documentController, juce::SpinLock& modelLock);
    ~KhensuAraPlaybackRenderer() override;

    /// Offline (non-realtime) reads wait this long for the read-ahead.
    static constexpr int kOfflineReadTimeoutMs = 2000;

    void prepareToPlay(double sampleRate, int maximumSamplesPerBlock, int numChannels,
                       juce::AudioProcessor::ProcessingPrecision precision,
                       AlwaysNonRealtime alwaysNonRealtime) override;
    void releaseResources() override;
    bool processBlock(juce::AudioBuffer<float>& buffer, juce::AudioProcessor::Realtime realtime,
                      const juce::AudioPlayHead::PositionInfo& positionInfo) noexcept override;
    using juce::ARAPlaybackRenderer::processBlock;

  private:
    struct ReadAheadThread; // shared juce::TimeSliceThread for every renderer
    struct SourceReader {
        juce::ARAAudioSource* source = nullptr;
        std::unique_ptr<juce::AudioFormatReader> reader;
        juce::BufferingAudioReader* buffered = nullptr; ///< reader, when buffered
    };

    std::size_t readerIndexFor(const juce::ARAAudioSource* source) const noexcept;

    juce::SpinLock& modelLock_;
    std::unique_ptr<juce::SharedResourcePointer<ReadAheadThread>> readAhead_;
    std::vector<SourceReader> readers_;
    std::vector<render::RegionSlice> slices_; ///< capacity = region count, set in prepareToPlay
    juce::AudioBuffer<float> scratch_;
    double sampleRate_ = 0.0;
    bool prepared_ = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(KhensuAraPlaybackRenderer)
};

/// Reads each audio source through ARAAudioSourceReader on a background job
/// (bounded, cancellable, never the audio thread), writes it to a temp WAV,
/// measures it with the shared-core analyzers in windows plus as a whole,
/// asks the desktop-owned service for its deep analysis through the plugin's
/// existing client, and keeps the findings in SOURCE time. regionIssues()
/// maps them onto every playback region that plays the source.
class KhensuAraDocumentController final : public juce::ARADocumentControllerSpecialisation,
                                          public IAraSession,
                                          private juce::Timer {
  public:
    KhensuAraDocumentController(const ARA::PlugIn::PlugInEntry* entry,
                                const ARA::ARADocumentControllerHostInstance* instance);
    ~KhensuAraDocumentController() override;

    /// Longest stretch of a source that is analysed (the rest is reported).
    static constexpr double kMaxAnalysedSeconds = 30.0 * 60.0;
    static constexpr int kReadBlockSamples = 1 << 16;

    // IAraSession
    std::vector<timeline::TimedIssue> regionIssues() override;
    bool requestPlaybackPosition(double timeSec) override;
    juce::String statusText() override;
    uint64_t generation() const noexcept override { return generation_.load(std::memory_order_acquire); }

  protected:
    bool doRestoreObjectsFromStream(juce::ARAInputStream& input,
                                    const juce::ARARestoreObjectsFilter* filter) noexcept override;
    bool doStoreObjectsToStream(juce::ARAOutputStream& output,
                                const juce::ARAStoreObjectsFilter* filter) noexcept override;
    juce::ARAPlaybackRenderer* doCreatePlaybackRenderer() noexcept override;

    // Model notifications (message thread).
    void willBeginEditing(juce::ARADocument*) override;
    void didEndEditing(juce::ARADocument*) override;
    void didEnableAudioSourceSamplesAccess(juce::ARAAudioSource* source, bool enable) override;
    void doUpdateAudioSourceContent(juce::ARAAudioSource* source, juce::ARAContentUpdateScopes scopes) override;
    void willDestroyAudioSource(juce::ARAAudioSource* source) override;
    void didUpdatePlaybackRegionProperties(juce::ARAPlaybackRegion*) override;
    void willDestroyPlaybackRegion(juce::ARAPlaybackRegion*) override;
    void didAddPlaybackRegionToAudioModification(juce::ARAAudioModification*, juce::ARAPlaybackRegion*) override;

  private:
    struct SharedResult; // job <-> controller, guarded by its own mutex
    class AnalysisJob;
    struct RetiredAnalysis; // a cancelled job + the reader/result it borrows

    struct SourceRecord {
        std::unique_ptr<juce::ARAAudioSourceReader> reader; ///< created/destroyed on the message thread
        std::unique_ptr<AnalysisJob> job;
        std::shared_ptr<SharedResult> result;
        std::vector<timeline::TimedIssue> issues; ///< source time, published
        juce::String status;
        bool analysed = false; ///< the last job measured the source
        bool pending = false; ///< waiting for the host to finish editing
    };

    void timerCallback() override;
    void scheduleAnalysis(juce::ARAAudioSource* source);
    void startPending();
    void cancelAnalysis(juce::ARAAudioSource* source, bool forget);
    /// Hands the record's job, reader and result to the reaper (never blocks).
    void retire(SourceRecord& record);
    void bump() noexcept { generation_.fetch_add(1, std::memory_order_acq_rel); }

    std::map<juce::ARAAudioSource*, SourceRecord> sources_; ///< message thread only
    /// Held by pointer so a teardown overrun can leak it: ~ThreadPool would
    /// wait again and then kill the worker inside the host (CRIT-03).
    std::unique_ptr<juce::ThreadPool> pool_ = std::make_unique<juce::ThreadPool>(1);
    /// Cancelled jobs still running; reaped by the timer (MED-19). Declared
    /// after pool_ so it is destroyed first.
    JobReaper<RetiredAnalysis> reaper_{*pool_};
    /// Held (message thread) from willBeginEditing to didEndEditing; the
    /// playback renderer only reads the model under a try-lock of it.
    juce::SpinLock modelLock_;
    bool editing_ = false;
    std::atomic<uint64_t> generation_{1};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(KhensuAraDocumentController)
};

} // namespace khensu::ara

#endif // JucePlugin_Enable_ARA
