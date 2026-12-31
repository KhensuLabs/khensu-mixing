#include "KhensuAraDocumentController.h"

#if JucePlugin_Enable_ARA

#include "../CopilotAnalysisController.h"
#include "../ModuleLifetime.h"
#include "../live/WindowIssueScanner.h"

#include <khensu/analysis/AudioAnalyzer.h>
#include <khensu/recommendations/RecommendationEngine.h>
#include <khensu/session/AudioFileRef.h>
#include <khensu/targets/CreativeTarget.h>
#include <khensu/targets/GenreEntry.h>

#include <algorithm>

namespace khensu::ara {

namespace {

constexpr int kArchiveVersion = 1;
/// The controller's destructor waits this long, once, for cancelled jobs;
/// what is still running then is leaked, never freed or killed (CRIT-03).
/// Removing a single source never waits (MED-19).
constexpr int kTeardownWaitMs = 1000;

juce::String nameOf(const char* utf8, const juce::String& fallback)
{
    return utf8 != nullptr && *utf8 != 0 ? juce::String(juce::CharPointer_UTF8(utf8)) : fallback;
}

} // namespace

/// The job's output, read by the controller's timer on the message thread.
struct KhensuAraDocumentController::SharedResult {
    std::mutex mutex;
    std::vector<timeline::TimedIssue> issues; ///< source time
    juce::String status;
    bool analysed = false; ///< true when the source was measured (status is informational)
    std::atomic<bool> finished{false};
    std::atomic<bool> cancelled{false};
};

/// Reads one audio source and analyses it. Runs on the controller's pool; it
/// borrows the reader, which the controller owns and destroys on the message
/// thread only after this job has left the pool (through the JobReaper when
/// the job was cancelled while running).
class KhensuAraDocumentController::AnalysisJob final : public juce::ThreadPoolJob {
  public:
    AnalysisJob(juce::ARAAudioSourceReader& reader, std::shared_ptr<SharedResult> result, juce::String name)
        : juce::ThreadPoolJob("khensu-ara-analysis"), reader_(reader), result_(std::move(result)),
          name_(std::move(name))
    {
    }

    JobStatus runJob() override
    {
        const auto finish = [this](std::vector<timeline::TimedIssue> issues, const juce::String& status,
                                   bool analysed = false) {
            {
                const std::lock_guard<std::mutex> lock(result_->mutex);
                result_->issues = std::move(issues);
                result_->status = status;
                result_->analysed = analysed;
            }
            result_->finished.store(true, std::memory_order_release);
            return jobHasFinished;
        };
        const auto cancelled = [this] {
            return shouldExit() || result_->cancelled.load(std::memory_order_relaxed);
        };

        const double sr = reader_.sampleRate;
        const int channels = static_cast<int>(juce::jlimit(1u, 8u, reader_.numChannels));
        const juce::int64 total = reader_.lengthInSamples;
        if (sr <= 0.0 || total <= 0) return finish({}, TRANS("No audio in this source"));
        const juce::int64 limit = std::min<juce::int64>(total, static_cast<juce::int64>(kMaxAnalysedSeconds * sr));

        // 1) Read through the host (never on the audio thread), measuring in
        //    windows and writing the temp WAV the service will analyse.
        const auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("KhensuARA");
        tempDir.createDirectory();
        const auto wavFile = tempDir.getNonexistentChildFile("source", ".wav");
        const juce::ScopeGuard removeTemp{[wavFile] { wavFile.deleteFile(); }};

        std::unique_ptr<juce::AudioFormatWriter> writer;
        {
            juce::WavAudioFormat wav;
            if (auto stream = std::make_unique<juce::FileOutputStream>(wavFile); stream->openedOk()) {
                const auto options = juce::AudioFormatWriterOptions{}
                                         .withSampleRate(sr)
                                         .withNumChannels(channels)
                                         .withBitsPerSample(24);
                std::unique_ptr<juce::OutputStream> out = std::move(stream);
                writer = wav.createWriterFor(out, options);
            }
        }
        if (writer == nullptr) return finish({}, TRANS("Could not write a temporary WAV for analysis"));

        live::WindowIssueScanner scanner(timeline::IssueSource::Ara, "ara");
        std::vector<timeline::TimedIssue> issues;
        const auto sink = [&issues](live::WindowIssueScanner::Window&& w) {
            for (auto& i : w.issues) issues.push_back(std::move(i));
        };

        juce::AudioBuffer<float> block(channels, kReadBlockSamples);
        for (juce::int64 pos = 0; pos < limit; pos += kReadBlockSamples) {
            if (cancelled()) return finish({}, TRANS("Analysis cancelled"));
            const int count = static_cast<int>(std::min<juce::int64>(kReadBlockSamples, limit - pos));
            if (!reader_.isValid() || !reader_.read(block.getArrayOfWritePointers(), channels, pos, count))
                return finish({}, TRANS("The host withdrew access to the audio"));
            const double t = static_cast<double>(pos) / sr;
            scanner.feed(block.getArrayOfReadPointers(), channels, count, t, sr, sink);
            if (!writer->writeFromAudioSampleBuffer(block, 0, count))
                return finish({}, TRANS("Could not write a temporary WAV for analysis"));
        }
        scanner.flush(sink);
        writer.reset(); // closes the file

        // 2) The whole source: shared-core analysis, the service's deep
        //    analysis through the plugin's client (cancellable job), then the
        //    recommenders. Cards with a time range land there; the rest span
        //    the analysed audio.
        AudioFileRef ref;
        ref.id = "ara";
        ref.path = wavFile.getFullPathName().toStdString();
        ref.format = "wav";
        AudioAnalyzer analyzer;
        auto analysed = analyzer.analyze(ref, {}, cancelled);
        if (cancelled()) return finish({}, TRANS("Analysis cancelled"));
        bool serviceRan = false;
        if (analysed.is_ok()) {
            auto analysis = std::move(analysed.value());
            serviceRan = CopilotAnalysisController::enrichFromService(analysis, ref.path, cancelled);
            if (cancelled()) return finish({}, TRANS("Analysis cancelled"));
            RecommendationEngine engine;
            const auto recs = engine.generate(analysis, GenreEntry{}, CreativeTarget{});
            const double lengthSec = static_cast<double>(limit) / sr;
            auto whole = timeline::issuesFromRecommendations(recs, 0.0, 0.0, lengthSec, timeline::IssueSource::Ara,
                                                             "ara", name_.toStdString());
            for (auto& i : whole) issues.push_back(std::move(i));
        }

        juce::String status = serviceRan ? TRANS("Analyzed (with the Khensu service)")
                                         : TRANS("Analyzed in the plug-in (Khensu service not reachable)");
        if (limit < total) status << " - " << TRANS("first 30 minutes only");
        return finish(std::move(issues), status, true);
    }

  private:
    juce::ARAAudioSourceReader& reader_;
    std::shared_ptr<SharedResult> result_;
    juce::String name_;
};

/// What a cancelled job still uses. Members are destroyed in reverse order:
/// the result and the reader go before the job, which by then has left the
/// pool. The reader is destroyed on the message thread (reaper or teardown).
struct KhensuAraDocumentController::RetiredAnalysis {
    std::unique_ptr<AnalysisJob> job;
    std::unique_ptr<juce::ARAAudioSourceReader> reader;
    std::shared_ptr<SharedResult> result;
};

// ---- playback renderer (HIGH-01) --------------------------------------------

/// One read-ahead thread shared by every renderer in the process, as in
/// JUCE's ARAPluginDemo: above normal priority so playback keeps up, below
/// the audio thread.
struct KhensuAraPlaybackRenderer::ReadAheadThread final : public juce::TimeSliceThread {
    ReadAheadThread() : juce::TimeSliceThread("Khensu ARA read-ahead") { startThread(juce::Thread::Priority::high); }
};

KhensuAraPlaybackRenderer::KhensuAraPlaybackRenderer(ARA::PlugIn::DocumentController* documentController,
                                                     juce::SpinLock& modelLock)
    : juce::ARAPlaybackRenderer(documentController), modelLock_(modelLock)
{
}

KhensuAraPlaybackRenderer::~KhensuAraPlaybackRenderer() { releaseResources(); }

void KhensuAraPlaybackRenderer::prepareToPlay(double sampleRate, int maximumSamplesPerBlock, int numChannels,
                                              juce::AudioProcessor::ProcessingPrecision precision,
                                              AlwaysNonRealtime alwaysNonRealtime)
{
    juce::ARAPlaybackRenderer::prepareToPlay(sampleRate, maximumSamplesPerBlock, numChannels, precision,
                                             alwaysNonRealtime);
    prepared_ = false;
    readers_.clear();
    sampleRate_ = sampleRate;
    const int block = std::max(1, maximumSamplesPerBlock);
    scratch_.setSize(std::max(1, numChannels), block, false, true, false);

    // A renderer that is ever used in realtime reads through a read-ahead
    // buffer (never the host's reader on the audio thread); one that is only
    // used offline reads the host directly.
    const bool buffered = alwaysNonRealtime == AlwaysNonRealtime::no;
    if (buffered && readAhead_ == nullptr)
        readAhead_ = std::make_unique<juce::SharedResourcePointer<ReadAheadThread>>();
    const int readAheadSamples = std::max(4 * block, juce::roundToInt(2.0 * sampleRate));

    // The host may only add or remove this renderer's regions while it is
    // not prepared, so the readers made here cover every region it renders.
    const auto& regions = getPlaybackRegions();
    slices_.clear();
    slices_.reserve(regions.size());
    for (auto* region : regions) {
        auto* source = region->getAudioModification()->getAudioSource();
        if (source == nullptr || readerIndexFor(source) < readers_.size()) continue;
        SourceReader entry;
        entry.source = source;
        auto reader = std::make_unique<juce::ARAAudioSourceReader>(source);
        if (buffered) {
            auto bufferedReader = std::make_unique<juce::BufferingAudioReader>(reader.release(), readAhead_->get(),
                                                                              readAheadSamples);
            entry.buffered = bufferedReader.get();
            entry.reader = std::move(bufferedReader);
        } else {
            entry.reader = std::move(reader);
        }
        readers_.push_back(std::move(entry));
    }
    prepared_ = true;
}

void KhensuAraPlaybackRenderer::releaseResources()
{
    prepared_ = false;
    readers_.clear();
    slices_.clear();
    slices_.shrink_to_fit();
    scratch_.setSize(0, 0);
    juce::ARAPlaybackRenderer::releaseResources();
}

std::size_t KhensuAraPlaybackRenderer::readerIndexFor(const juce::ARAAudioSource* source) const noexcept
{
    for (std::size_t i = 0; i < readers_.size(); ++i)
        if (readers_[i].source == source) return i;
    return readers_.size();
}

bool KhensuAraPlaybackRenderer::processBlock(juce::AudioBuffer<float>& buffer, juce::AudioProcessor::Realtime realtime,
                                             const juce::AudioPlayHead::PositionInfo& positionInfo) noexcept
{
    // THREAD_CONTEXT(AudioThread): no allocation, no blocking lock.
    const juce::SpinLock::ScopedTryLockType lock(modelLock_);
    if (!lock.isLocked() || !prepared_) return false; // the host is editing the model: leave its audio

    // No region assigned to this instance: nothing to render, so the
    // host's audio (an empty track, live input) passes through.
    if (getPlaybackRegions().empty()) return false;

    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0) return true;
    if (!positionInfo.getIsPlaying()) {
        buffer.clear();
        return true;
    }

    const juce::int64 blockStart = positionInfo.getTimeInSamples().orFallback(0);
    const auto block = juce::Range<juce::int64>::withStartAndLength(blockStart, numSamples);
    slices_.clear();
    for (auto* region : getPlaybackRegions()) {
        const auto playback = region->getSampleRange(sampleRate_, juce::ARAPlaybackRegion::IncludeHeadAndTail::no);
        if (!playback.intersects(block)) continue;
        const auto* source = region->getAudioModification()->getAudioSource();
        const std::size_t index = readerIndexFor(source);
        // No resampling here: a source at another rate (or one without a
        // reader) is not rendered, and the host's audio is left untouched.
        if (index >= readers_.size() || !juce::approximatelyEqual(source->getSampleRate(), sampleRate_)) return false;

        render::RegionSpan span;
        span.playbackStart = playback.getStart();
        span.playbackEnd = playback.getEnd();
        span.modificationStart = region->getStartInAudioModificationSamples();
        span.modificationEnd = region->getEndInAudioModificationSamples();
        auto slice = render::sliceForBlock(blockStart, numSamples, span);
        if (!slice.has_value()) continue;
        if (slices_.size() == slices_.capacity()) break; // never reallocate on the audio thread
        slice->readerIndex = index;
        slices_.push_back(*slice);
    }

    const int readTimeoutMs = realtime == juce::AudioProcessor::Realtime::yes ? 0 : kOfflineReadTimeoutMs;
    const auto outcome = render::mixRegionSlices(
        buffer, scratch_, slices_.data(), slices_.size(),
        [this, readTimeoutMs](const render::RegionSlice& slice, juce::AudioBuffer<float>& dest, int destStart,
                              juce::int64 sourceStart, int count) {
            auto& entry = readers_[slice.readerIndex];
            if (entry.buffered != nullptr) entry.buffered->setReadTimeout(readTimeoutMs);
            return entry.reader->read(&dest, destStart, count, sourceStart, true, true);
        });
    return outcome.allRead;
}

// ---- document controller ----------------------------------------------------

KhensuAraDocumentController::KhensuAraDocumentController(const ARA::PlugIn::PlugInEntry* entry,
                                                         const ARA::ARADocumentControllerHostInstance* instance)
    : juce::ARADocumentControllerSpecialisation(entry, instance)
{
    startTimerHz(4);
}

KhensuAraDocumentController::~KhensuAraDocumentController()
{
    stopTimer();
    if (editing_) {
        editing_ = false;
        modelLock_.exit();
    }
    // Every job goes to the reaper (CRIT-03): one that has not started is
    // dropped now, one that is running keeps its reader and result alive.
    for (auto& [source, record] : sources_) {
        juce::ignoreUnused(source);
        if (record.job != nullptr) retire(record);
    }
    sources_.clear();

    // The read and service stages poll the cancel flag, so a job normally
    // stops well inside this one bounded wait. The shared-core analyzer
    // stage cannot be interrupted: a job still in it is leaked with its
    // reader and the pool's thread, and the module is pinned so the code it
    // runs stays mapped. Never free it under the thread, never let
    // ~ThreadPool kill the thread inside the host.
    const bool stopped = pool_->removeAllJobs(true, kTeardownWaitMs);
    reaper_.reap();
    if (stopped && reaper_.pending() == 0) return; // ~ThreadPool finds nothing to wait for

    juce::Logger::writeToLog("Khensu ARA: an analysis job outlived its document; leaking it");
    juce::ignoreUnused(reaper_.abandon());
    khensu::pinPluginModuleForProcessLifetime();
    juce::ignoreUnused(pool_.release());
}

bool KhensuAraDocumentController::doRestoreObjectsFromStream(juce::ARAInputStream& input,
                                                              const juce::ARARestoreObjectsFilter*) noexcept
{
    // Findings are recomputed from the audio, never archived, so a project
    // always shows what its audio measures today.
    if (input.getNumBytesRemaining() >= 4) juce::ignoreUnused(input.readInt());
    return !input.failed();
}

bool KhensuAraDocumentController::doStoreObjectsToStream(juce::ARAOutputStream& output,
                                                          const juce::ARAStoreObjectsFilter*) noexcept
{
    return output.writeInt(kArchiveVersion);
}

juce::ARAPlaybackRenderer* KhensuAraDocumentController::doCreatePlaybackRenderer() noexcept
{
    return new KhensuAraPlaybackRenderer(getDocumentController(), modelLock_);
}

void KhensuAraDocumentController::willBeginEditing(juce::ARADocument*)
{
    // Waits at most one audio block: the renderer only try-locks.
    if (!editing_) modelLock_.enter();
    editing_ = true;
}

void KhensuAraDocumentController::didEndEditing(juce::ARADocument*)
{
    if (editing_) modelLock_.exit();
    editing_ = false;
    startPending();
    bump(); // regions may have moved
}

void KhensuAraDocumentController::didEnableAudioSourceSamplesAccess(juce::ARAAudioSource* source, bool enable)
{
    if (enable)
        scheduleAnalysis(source);
    else
        cancelAnalysis(source, false);
}

void KhensuAraDocumentController::doUpdateAudioSourceContent(juce::ARAAudioSource* source,
                                                             juce::ARAContentUpdateScopes scopes)
{
    if (scopes.affectSamples() && source->isSampleAccessEnabled()) scheduleAnalysis(source);
}

void KhensuAraDocumentController::willDestroyAudioSource(juce::ARAAudioSource* source)
{
    cancelAnalysis(source, true);
    bump();
}

void KhensuAraDocumentController::didUpdatePlaybackRegionProperties(juce::ARAPlaybackRegion*) { bump(); }
void KhensuAraDocumentController::willDestroyPlaybackRegion(juce::ARAPlaybackRegion*) { bump(); }
void KhensuAraDocumentController::didAddPlaybackRegionToAudioModification(juce::ARAAudioModification*,
                                                                          juce::ARAPlaybackRegion*)
{
    bump();
}

void KhensuAraDocumentController::scheduleAnalysis(juce::ARAAudioSource* source)
{
    if (source == nullptr) return;
    cancelAnalysis(source, false);
    auto& record = sources_[source];
    record.pending = true;
    record.analysed = false;
    record.status = TRANS("Waiting to analyze");
    if (!editing_) startPending();
    bump();
}

void KhensuAraDocumentController::startPending()
{
    for (auto& [source, record] : sources_) {
        if (!record.pending || record.job != nullptr) continue;
        if (!source->isSampleAccessEnabled()) continue;
        record.pending = false;
        // The reader registers itself as a model listener, so it is created
        // (and later destroyed) here on the message thread.
        record.reader = std::make_unique<juce::ARAAudioSourceReader>(source);
        record.result = std::make_shared<SharedResult>();
        record.job = std::make_unique<AnalysisJob>(*record.reader, record.result,
                                                   nameOf(source->getName(), TRANS("Audio source")));
        record.status = TRANS("Analyzing...");
        pool_->addJob(record.job.get(), false);
    }
}

void KhensuAraDocumentController::cancelAnalysis(juce::ARAAudioSource* source, bool forget)
{
    const auto it = sources_.find(source);
    if (it == sources_.end()) return;
    auto& record = it->second;
    // Never waits on the message thread (MED-19): a running job is signalled
    // and handed to the reaper, which frees it once it has left the pool.
    if (record.job != nullptr) retire(record);
    record.pending = false;
    if (forget)
        sources_.erase(it);
    else
        record.status = TRANS("Waiting for the host");
}

void KhensuAraDocumentController::retire(SourceRecord& record)
{
    if (record.result != nullptr) record.result->cancelled.store(true, std::memory_order_relaxed);
    auto* job = record.job.get();
    auto retired = std::make_unique<RetiredAnalysis>();
    retired->job = std::move(record.job);
    retired->reader = std::move(record.reader);
    retired->result = std::move(record.result);
    if (!reaper_.retire(job, std::move(retired)))
        juce::Logger::writeToLog("Khensu ARA: a cancelled analysis job is still running; it is freed when it stops");
}

void KhensuAraDocumentController::timerCallback()
{
    reaper_.reap(); // cancelled jobs that have stopped since the last tick
    bool changed = false;
    for (auto& [source, record] : sources_) {
        if (record.job == nullptr || record.result == nullptr) continue;
        if (!record.result->finished.load(std::memory_order_acquire)) continue;
        if (pool_->contains(record.job.get())) continue; // still unwinding; next tick
        {
            const std::lock_guard<std::mutex> lock(record.result->mutex);
            record.issues = std::move(record.result->issues);
            record.status = record.result->status;
            record.analysed = record.result->analysed;
        }
        record.job.reset();
        record.reader.reset();
        record.result.reset();
        changed = true;
    }
    if (!editing_) startPending();
    if (changed) bump();
}

std::vector<timeline::TimedIssue> KhensuAraDocumentController::regionIssues()
{
    std::vector<timeline::TimedIssue> out;
    auto* document = getDocument();
    if (document == nullptr) return out;
    for (auto* source : document->getAudioSources<juce::ARAAudioSource>()) {
        const auto it = sources_.find(source);
        if (it == sources_.end() || it->second.issues.empty()) continue;
        const auto sourceName = nameOf(source->getName(), TRANS("Audio source"));
        for (auto* modification : source->getAudioModifications<juce::ARAAudioModification>()) {
            for (auto* region : modification->getPlaybackRegions<juce::ARAPlaybackRegion>()) {
                const auto regionName = nameOf(region->getName(), sourceName);
                auto mapped = timeline::mapSourceIssuesToRegion(
                    it->second.issues, region->getStartInAudioModificationTime(),
                    region->getDurationInAudioModificationTime(), region->getStartInPlaybackTime(),
                    regionName.toStdString());
                for (auto& i : mapped) out.push_back(std::move(i));
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.startSec < b.startSec; });
    return out;
}

bool KhensuAraDocumentController::requestPlaybackPosition(double timeSec)
{
    if (auto* controller = getDocumentController()->getHostPlaybackController()) {
        controller->requestSetPlaybackPosition(std::max(0.0, timeSec));
        return true;
    }
    return false;
}

juce::String KhensuAraDocumentController::statusText()
{
    int done = 0, running = 0, waiting = 0;
    juce::String lastProblem;
    for (const auto& [source, record] : sources_) {
        juce::ignoreUnused(source);
        if (record.job != nullptr)
            ++running;
        else if (record.pending)
            ++waiting;
        else if (record.analysed)
            ++done;
        else if (record.status.isNotEmpty())
            lastProblem = record.status;
    }
    if (sources_.empty()) return TRANS("ARA: no audio source shared by the host yet");
    juce::String s = "ARA: " + juce::String(done) + " " + TRANS("analyzed");
    if (running > 0) s << ", " << running << " " << TRANS("analyzing");
    if (waiting > 0) s << ", " << waiting << " " << TRANS("waiting");
    if (lastProblem.isNotEmpty()) s << " (" << lastProblem << ")";
    return s;
}

} // namespace khensu::ara

/// The ARA factory entry point JUCE's VST3 wrapper looks up.
const ARA::ARAFactory* JUCE_CALLTYPE createARAFactory()
{
    return juce::ARADocumentControllerSpecialisation::createARAFactory<khensu::ara::KhensuAraDocumentController>();
}

#endif // JucePlugin_Enable_ARA
