// tests/plugin/PluginWorkerPoolLaneTest.cpp
// LOW-10: a short job (capture write, reference decode) on the short lane
// runs while every long-load worker is busy with other instances' loads.
#include <catch2/catch_test_macros.hpp>
#include "../../plugin-copilot/Source/PluginWorkerPool.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using khensu::copilot::PluginWorkerPool;

TEST_CASE("the short lane is not held up by long loads (LOW-10)", "[plugin][background][low10]")
{
    std::mutex m;
    std::condition_variable cv;
    bool release = false;
    int blocking = 0;
    std::set<std::thread::id> longThreads;

    // Two session loads occupy both long workers.
    for (int i = 0; i < PluginWorkerPool::kWorkers; ++i) {
        REQUIRE(PluginWorkerPool::submit([&] {
            std::unique_lock<std::mutex> lock(m);
            longThreads.insert(std::this_thread::get_id());
            ++blocking;
            cv.notify_all();
            cv.wait(lock, [&] { return release; });
            --blocking;
            cv.notify_all();
        }));
    }
    {
        std::unique_lock<std::mutex> lock(m);
        REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return blocking == PluginWorkerPool::kWorkers; }));
    }

    // A third long job would wait; a short one does not.
    std::atomic<bool> longRan{false};
    REQUIRE(PluginWorkerPool::submit([&] { longRan = true; }));
    std::atomic<bool> shortRan{false};
    std::thread::id shortThread;
    REQUIRE(PluginWorkerPool::submitShort([&] {
        std::lock_guard<std::mutex> lock(m);
        shortThread = std::this_thread::get_id();
        shortRan = true;
        cv.notify_all();
    }));
    {
        std::unique_lock<std::mutex> lock(m);
        CHECK(cv.wait_for(lock, std::chrono::seconds(5), [&] { return shortRan.load(); }));
        CHECK(longThreads.count(shortThread) == 0);
    }
    CHECK_FALSE(longRan.load());

    // Release the loads; the queued long job runs after them.
    {
        std::lock_guard<std::mutex> lock(m);
        release = true;
    }
    cv.notify_all();
    {
        std::unique_lock<std::mutex> lock(m);
        REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return blocking == 0; }));
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!longRan.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(longRan.load());
}

TEST_CASE("the short lane runs its jobs in order on its own thread (LOW-10)", "[plugin][background][low10]")
{
    std::mutex m;
    std::condition_variable cv;
    std::vector<int> order;
    std::set<std::thread::id> threads;
    for (int i = 0; i < 5; ++i) {
        REQUIRE(PluginWorkerPool::submitShort([&, i] {
            std::lock_guard<std::mutex> lock(m);
            order.push_back(i);
            threads.insert(std::this_thread::get_id());
            cv.notify_all();
        }));
    }
    std::unique_lock<std::mutex> lock(m);
    REQUIRE(cv.wait_for(lock, std::chrono::seconds(5), [&] { return order.size() == 5; }));
    CHECK(order == std::vector<int>{0, 1, 2, 3, 4});
    CHECK(static_cast<int>(threads.size()) <= PluginWorkerPool::kShortWorkers);
    CHECK(threads.count(std::this_thread::get_id()) == 0);
}
