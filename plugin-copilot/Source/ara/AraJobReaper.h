#pragma once

// CRIT-03 / MED-19: hands a cancelled background job, and what it borrows,
// to a reaper instead of waiting for it on the host's message thread.
//
// The ARA document controller runs one analysis job per audio source on a
// juce::ThreadPool that does NOT own the jobs (addJob(job, false)). A job
// borrows its reader and result, so neither may be freed while a pool thread
// still runs the job - and one stage (the shared-core analyzer) cannot be
// interrupted. Before this, removing a source waited up to 5 s on the
// message thread, and the controller's destructor freed job + reader after a
// timed-out wait (use-after-free), then let ~ThreadPool kill the worker.
//
// JobReaper keeps a payload (the job and everything it borrows) alive until
// its job has left the pool:
//  - retire()  never blocks: it signals the job to exit, drops it from the
//              queue when it has not started, and frees the payload at once
//              when the job is not running; otherwise it is kept.
//  - reap()    (message-thread timer) frees payloads whose job has finished.
//  - abandon() (teardown overrun) leaks every payload still kept, never
//              freeing memory a running job reads. The destructor abandons.
//
// The pool is only ever asked non-blocking questions (removeJob with a 0 ms
// timeout, contains()), so a long job costs a little memory, never a stall.
// Header-only and free of ARA types, so KhensuPluginTests (built from the
// non-ARA KhensuCopilot target) can test it.

#include <JuceHeader.h>

#include <cstddef>
#include <memory>
#include <vector>

namespace khensu::ara {

template <typename Payload> class JobReaper {
  public:
    explicit JobReaper(juce::ThreadPool& pool) noexcept : pool_(&pool) {}

    /// Leaks (never frees) whatever is still kept: a payload left here may
    /// belong to a job that is still running.
    ~JobReaper() { juce::ignoreUnused(abandon()); }

    JobReaper(const JobReaper&) = delete;
    JobReaper& operator=(const JobReaper&) = delete;

    /// THREAD_CONTEXT(UIThread). Never blocks. The job must already have
    /// been told why to stop (a cancel flag it polls); this also signals
    /// ThreadPoolJob::shouldExit(). Returns true when the payload was freed
    /// now (the job had not started, had finished, or was null).
    bool retire(juce::ThreadPoolJob* job, std::unique_ptr<Payload> payload)
    {
        if (job == nullptr || pool_->removeJob(job, true, 0)) {
            payload.reset();
            return true;
        }
        dying_.push_back(Entry{job, std::move(payload)});
        return false;
    }

    /// THREAD_CONTEXT(UIThread). Frees every kept payload whose job has left
    /// the pool. The pool removes a finished job under its lock and never
    /// touches it again, so contains() == false makes freeing safe. Returns
    /// how many payloads are still kept.
    std::size_t reap()
    {
        for (auto it = dying_.begin(); it != dying_.end();) {
            if (pool_->contains(it->job)) {
                ++it;
                continue;
            }
            it->payload.reset();
            it = dying_.erase(it);
        }
        return dying_.size();
    }

    /// THREAD_CONTEXT(UIThread). Teardown after a bounded wait failed:
    /// releases (leaks) every kept payload instead of freeing it under a
    /// running job. Never calls into the pool. Returns the leaked payloads
    /// (tests free them once their job has really stopped; production
    /// ignores the result).
    std::vector<Payload*> abandon()
    {
        std::vector<Payload*> leaked;
        leaked.reserve(dying_.size());
        for (auto& entry : dying_)
            leaked.push_back(entry.payload.release());
        dying_.clear();
        return leaked;
    }

    /// Payloads kept because their job was still running.
    std::size_t pending() const noexcept { return dying_.size(); }

  private:
    struct Entry {
        juce::ThreadPoolJob* job = nullptr;
        std::unique_ptr<Payload> payload;
    };

    juce::ThreadPool* pool_;
    std::vector<Entry> dying_;
};

} // namespace khensu::ara
