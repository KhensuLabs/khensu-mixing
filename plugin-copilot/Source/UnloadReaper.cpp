// plugin-copilot/Source/UnloadReaper.cpp
#include "UnloadReaper.h"
#include "ModuleLifetime.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace khensu::copilot {

namespace {

/// The reaper is a deliberate process-lifetime allocation; the Debug CRT
/// marks it "ignore" so its exit-time dump reports only real leaks (the
/// PluginWorkerPool / bridge scheduler pattern, CORE-14).
class IntentionalLeakScope {
  public:
#if defined(_MSC_VER) && defined(_DEBUG)
    IntentionalLeakScope() : previous_(_CrtSetDbgFlag(_CRTDBG_REPORT_FLAG))
    {
        _CrtSetDbgFlag(previous_ & ~_CRTDBG_ALLOC_MEM_DF);
    }
    ~IntentionalLeakScope() { _CrtSetDbgFlag(previous_); }
    IntentionalLeakScope(const IntentionalLeakScope&) = delete;
    IntentionalLeakScope& operator=(const IntentionalLeakScope&) = delete;

  private:
    int previous_;
#else
    IntentionalLeakScope() {} // user-provided: an unused trivial local would warn (C4101, /WX)
#endif
};

struct Entry {
    std::function<bool()> finished;
    std::function<void()> destroy;
};

struct Reaper {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<Entry> entries;
    int destroying = 0; ///< taken out of `entries`, destroy() still running
    std::thread thread;

    static bool isFinished(Entry& entry) noexcept
    {
        try {
            return !entry.finished || entry.finished();
        } catch (...) {
            return false; // ask again next time; never destroy what may still run
        }
    }

    void run()
    {
        for (;;) {
            std::vector<Entry> done;
            {
                std::unique_lock<std::mutex> lock(mutex);
                static_cast<void>(cv.wait_for(lock, std::chrono::milliseconds(UnloadReaper::kPollMs)));
                IntentionalLeakScope leak;
                for (auto it = entries.begin(); it != entries.end();) {
                    if (isFinished(*it)) {
                        done.push_back(std::move(*it));
                        it = entries.erase(it);
                    } else {
                        ++it;
                    }
                }
                destroying += static_cast<int>(done.size());
            }
            // Outside the lock: a pool's destructor stops its (idle) threads.
            for (auto& entry : done) {
                try {
                    if (entry.destroy) entry.destroy();
                } catch (...) {
                    // A destructor must never take the reaper down.
                }
                entry = Entry{};
            }
            if (!done.empty()) {
                const std::lock_guard<std::mutex> lock(mutex);
                destroying -= static_cast<int>(done.size());
            }
        }
    }
};

Reaper* makeReaper() noexcept
{
    try {
        // A thread that lives for the process runs plugin code: the module
        // must outlive every host unload from here on.
        pinPluginModuleForProcessLifetime();
        IntentionalLeakScope leak;
        auto* r = new Reaper();
        r->thread = std::thread([r] { r->run(); });
        return r;
    } catch (...) {
        return nullptr;
    }
}

Reaper* reaper() noexcept
{
    static Reaper* instance = makeReaper();
    return instance;
}

} // namespace

bool UnloadReaper::adopt(std::function<bool()> finished, std::function<void()> destroy) noexcept
{
    pinPluginModuleForProcessLifetime();
    auto* r = reaper();
    if (r == nullptr || !r->thread.joinable()) return false;
    try {
        {
            const std::lock_guard<std::mutex> lock(r->mutex);
            IntentionalLeakScope leak;
            r->entries.push_back(Entry{std::move(finished), std::move(destroy)});
        }
        r->cv.notify_one();
        return true;
    } catch (...) {
        return false;
    }
}

int UnloadReaper::pendingForTesting() noexcept
{
    auto* r = reaper();
    if (r == nullptr) return 0;
    const std::lock_guard<std::mutex> lock(r->mutex);
    return static_cast<int>(r->entries.size()) + r->destroying;
}

} // namespace khensu::copilot
