// SPDX-License-Identifier: GPL-2.0-or-later
// aln: helpers of the background pipeline cache warm-up (vk_pipeline_serialization.cpp).

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Vulkan {

/// Warm-up threads: one on four cores or fewer, otherwise all but two, at most six.
inline unsigned WarmupThreadCount(unsigned cores) {
    return cores <= 4 ? 1u : std::min(cores - 2, 6u);
}

/// Items made on worker threads, handed to the GPU thread a few at a time so that a frame
/// never pays for the whole cache at once.
template <typename T>
class WarmupInbox {
public:
    void Push(T item) {
        std::scoped_lock lock{mutex};
        items.push_back(std::move(item));
    }

    /// At most `max` items, oldest first.
    std::vector<T> Take(std::size_t max) {
        std::scoped_lock lock{mutex};
        const std::size_t count = std::min(max, items.size());
        std::vector<T> out;
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            out.push_back(std::move(items.front()));
            items.pop_front();
        }
        return out;
    }

    bool Empty() {
        std::scoped_lock lock{mutex};
        return items.empty();
    }

private:
    std::mutex mutex;
    std::deque<T> items;
};

/// The first pipeline ready for a key is kept: a warm-up pipeline that arrives after the
/// game compiled the same one (or the reverse) is dropped. True when `value` was stored.
template <typename Map, typename Key, typename Value>
bool PublishFirst(Map& map, const Key& key, Value&& value) {
    return map.try_emplace(key, std::forward<Value>(value)).second;
}

template <typename Key>
class WarmupClaimSet {
public:
    void Mark(const Key& key) {
        std::scoped_lock lock{mutex};
        keys.insert(key);
    }

    [[nodiscard]] bool Contains(const Key& key) const {
        std::scoped_lock lock{mutex};
        return keys.contains(key);
    }

private:
    mutable std::mutex mutex;
    std::unordered_set<Key> keys;
};

class WarmupPool {
public:
    explicit WarmupPool(std::uint32_t count, std::function<void()> on_thread_start = {},
                        std::function<void(std::string_view)> on_error = {})
        : error_cb{std::move(on_error)} {
        for (std::uint32_t i = 0; i < count; ++i) {
            threads.emplace_back([this, start_cb = on_thread_start] {
                if (start_cb) {
                    start_cb();
                }
                Run();
            });
        }
    }

    ~WarmupPool() {
        {
            std::scoped_lock lock{mutex};
            jobs.clear();
            closing = true;
        }
        cv.notify_all();
        for (auto& thread : threads) {
            thread.join();
        }
    }

    bool Push(std::function<bool()> job) {
        {
            std::scoped_lock lock{mutex};
            if (closing || drained) {
                return false;
            }
            jobs.push_back(std::move(job));
        }
        cv.notify_one();
        return true;
    }

    void Wait(const std::function<void()>& tick) {
        std::unique_lock lock{mutex};
        while (!jobs.empty() || running) {
            idle.wait_for(lock, std::chrono::milliseconds(50));
            lock.unlock();
            tick();
            lock.lock();
        }
    }

    /// Rejects future pushes, drops queued jobs, and waits for running ones; threads stay parked.
    void Drain() {
        std::unique_lock lock{mutex};
        drained = true;
        jobs.clear();
        idle.wait(lock, [this] { return running == 0; });
    }

    bool Idle() {
        std::scoped_lock lock{mutex};
        return jobs.empty() && !running;
    }

    std::atomic<std::uint32_t> built{0};
    std::atomic<std::uint32_t> failed{0};

private:
    void Run() {
        std::unique_lock lock{mutex};
        while (true) {
            cv.wait(lock, [this] { return closing || !jobs.empty(); });
            if (jobs.empty()) {
                return;
            }
            auto job = std::move(jobs.front());
            jobs.pop_front();
            ++running;
            lock.unlock();
            bool ok = false;
            try {
                ok = job();
            } catch (const std::exception& e) {
                if (error_cb) {
                    error_cb(e.what());
                }
            } catch (...) {
                if (error_cb) {
                    error_cb({});
                }
            }
            (ok ? built : failed).fetch_add(1, std::memory_order_relaxed);
            lock.lock();
            --running;
            idle.notify_all();
        }
    }

    std::function<void(std::string_view)> error_cb;
    std::mutex mutex;
    std::condition_variable cv, idle;
    std::deque<std::function<bool()>> jobs;
    std::vector<std::thread> threads;
    std::uint32_t running = 0;
    bool closing = false;
    bool drained = false;
};

} // namespace Vulkan
