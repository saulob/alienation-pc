// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>

namespace Vulkan {
class WaitDiagnostics {
public:
    struct Entry {
        std::string_view file{};
        unsigned line{}, calls{};
        uint64_t submit_ns{}, wait_ns{}, max_wait_ns{};
    };
    using Entries = std::array<Entry, 64>;

    void Add(std::string_view file, unsigned line, uint64_t submit, uint64_t wait) {
        std::scoped_lock lock{mutex};
        auto* entry = &entries.back();
        for (unsigned i = 0; i + 1 < entries.size(); ++i) {
            if (!entries[i].calls || (entries[i].line == line && entries[i].file == file)) {
                entry = &entries[i];
                entry->file = file;
                entry->line = line;
                break;
            }
        }
        if (entry == &entries.back()) {
            entry->file = "other wait sites";
            entry->line = 0;
        }
        ++entry->calls;
        entry->submit_ns += submit;
        entry->wait_ns += wait;
        entry->max_wait_ns = std::max(entry->max_wait_ns, wait);
    }
    Entries Take() {
        std::scoped_lock lock{mutex};
        const auto result = entries;
        entries = {};
        return result;
    }
    static bool Enabled() {
        static const bool enabled = [] {
            const char* value = std::getenv("ALN_PERF_DIAG");
            return value && value[0] == '1';
        }();
        return enabled;
    }
    static WaitDiagnostics& Get() {
        static WaitDiagnostics stats;
        return stats;
    }
    static std::string_view FileName(std::string_view path) {
        const auto slash = path.find_last_of("/\\");
        return slash == std::string_view::npos ? path : path.substr(slash + 1);
    }

    // The minute summary: every wait for a GPU tick, the three sites that waited longest, and the presentation
    // frames the GPU command thread waited for (not GPU ticks, so outside "waiting for the GPU").
    static std::string SummaryLine(Entries rows, uint64_t frames, uint64_t frame_wait_ns) {
        std::sort(rows.begin(), rows.end(), [](const Entry& a, const Entry& b) {
            return (a.calls != 0) != (b.calls != 0) ? a.calls != 0 : a.wait_ns > b.wait_ns;
        });
        uint64_t calls = 0, wait_ns = 0, longest_ns = 0;
        unsigned sites = 0;
        for (const auto& row : rows) {
            if (!row.calls) continue;
            ++sites;
            calls += row.calls;
            wait_ns += row.wait_ns;
            longest_ns = std::max(longest_ns, row.max_wait_ns);
        }
        char part[160];
        std::string text;
        if (calls == 0) {
            text = "GPU waits: none";
        } else {
            std::snprintf(part, sizeof(part), "GPU waits: %.2f s in %llu, longest %.1f ms", wait_ns / 1e9,
                          static_cast<unsigned long long>(calls), longest_ns / 1e6);
            text = part;
        }
        constexpr unsigned kShownSites = 3;
        uint64_t rest_ns = 0;
        for (unsigned i = 0; i < sites; ++i) {
            const auto& row = rows[i];
            if (i >= kShownSites) {
                rest_ns += row.wait_ns;
                continue;
            }
            const auto name = FileName(row.file);
            const std::string site = row.line ? std::string(name) + ":" + std::to_string(row.line) : std::string(name);
            std::snprintf(part, sizeof(part), "; %s %.2f s in %u (max %.1f ms)", site.c_str(), row.wait_ns / 1e9,
                          row.calls, row.max_wait_ns / 1e6);
            text += part;
        }
        if (sites > kShownSites) {
            std::snprintf(part, sizeof(part), "; %u more sites %.2f s", sites - kShownSites, rest_ns / 1e9);
            text += part;
        }
        std::snprintf(part, sizeof(part), "; presentation frame waits %.2f s over %llu frames", frame_wait_ns / 1e9,
                      static_cast<unsigned long long>(frames));
        return text + part;
    }

    static void Report() {
        if (!Enabled()) return;
        auto rows = Get().Take();
        std::sort(rows.begin(), rows.end(), [](const Entry& a, const Entry& b) {
            return a.submit_ns + a.wait_ns > b.submit_ns + b.wait_ns;
        });
        for (const auto& row : rows) {
            if (!row.calls) continue;
            const auto filename = FileName(row.file);
            std::printf("Wait profile: %.*s:%u; %u calls, CPU submit %.3f ms, semaphore wait %.3f ms, max wait %.3f ms\n",
                        int(filename.size()), filename.data(), row.line, row.calls,
                        row.submit_ns / 1e6, row.wait_ns / 1e6, row.max_wait_ns / 1e6);
        }
    }
private:
    std::mutex mutex;
    Entries entries{};
};
}
