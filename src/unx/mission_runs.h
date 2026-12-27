#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "net/crypto.h"
#include "net/json.h"
#include "unx/mission_clock.h"

namespace aln::unx {

// The result screen sends a finished mission once and up to three times more, `retry_count` raised, while it is refused.
inline constexpr int64_t kMissionAttempts = 4;
inline constexpr char kMissionTotals[] = "UNX missions so far: ";

// Why the Worker did or did not count a mission; a Worker from before the reasons says it only in its note.
inline std::string MissionReason(const net::Json& answer) {
    const std::string& reason = answer["reason"].as_string();
    const auto plain = [](char c) { return (c >= 'a' && c <= 'z') || c == '_'; };
    if (!reason.empty() && reason.size() <= 40 && std::all_of(reason.begin(), reason.end(), plain)) return reason;
    constexpr std::pair<std::string_view, const char*> kNotes[] = {
        {"counted: ", "counted"},
        {"already counted", "duplicate_submission"},
        {"saved but not counted", "character_not_verified"},
        {"not counted: the character", "character_modified"},
        {"not counted: statistics", "statistics_private"},
        {"not counted: no login", "no_login"},
        {"not counted: the mission data", "malformed"},
    };
    for (const auto& [start, name] : kNotes)
        if (answer["note"].as_string().starts_with(start)) return name;
    if (answer["limited"].as_bool()) return "rate_limited";
    return answer["status"].as_string() == "ok" ? "accepted" : "refused";
}

// The missions this session reported at their end: the identity each keeps over its resends, and what became of them.
class MissionRuns {
public:
    struct Attempt {
        std::string run; // 32 lowercase hex digits
        int64_t number = 1;
        std::string character; // who was signed in when the mission ended
        int64_t began = MissionClock::kNever;
    };

    // Two missions can wait for their resends at once, even with the same figures: a resend continues the one whose last
    // attempt it follows, the oldest first, and keeps its character and when it began.
    Attempt Identify(int64_t xp, int64_t kills, int64_t retry_count, int64_t now_ms, const std::string& character = {},
                     int64_t began = MissionClock::kNever) {
        std::lock_guard<std::mutex> lock(mutex_);
        Mission* found = nullptr;
        const auto rank = [&](const Mission& m) { return std::pair(retry_count - m.retry != 1, m.end != End::kOpen); };
        for (Mission& m : missions_) {
            const bool same = m.xp == xp && m.kills == kills && m.retry <= retry_count && now_ms - m.at <= kChainMs;
            if (retry_count > 0 && same && (!found || rank(m) < rank(*found))) found = &m;
        }
        if (!found) {
            if (missions_.size() == kKept) missions_.pop_front();
            found = &missions_.emplace_back(Mission{NewId(), character, began, xp, kills});
            ++finished_;
        }
        found->retry = std::max<int64_t>(retry_count, 0);
        found->at = now_ms;
        return {found->run, found->retry + 1, found->character, found->began};
    }

    // What the Worker answered to an attempt (`answered` false: nothing). False for one more refusal of a mission that still
    // has attempts left: the totals are not worth a line.
    bool Note(const Attempt& attempt, bool answered, const net::Json& answer) {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string reason = answered ? MissionReason(answer) : "no_answer";
        const bool accepted = answered && answer["status"].as_string() == "ok";
        ++submissions_;
        ++reasons_[reasons_.size() < kReasons || reasons_.contains(reason) ? reason : "other"];
        ++(accepted ? accepted_ : answered ? refused_ : unanswered_);
        const auto at = std::find_if(missions_.begin(), missions_.end(), [&](const Mission& m) { return m.run == attempt.run; });
        if (at == missions_.end() || at->end != End::kOpen) return true;
        const bool counted = accepted && (reason.starts_with("counted") || reason == "duplicate_submission");
        const bool last = attempt.number >= kMissionAttempts;
        if (!accepted && !last) return !std::exchange(at->failed, true);
        at->end = counted ? End::kCounted : accepted ? End::kApart : End::kLost;
        ++(counted ? counted_ : accepted ? apart_ : lost_);
        (counted ? counted_xp_ : apart_xp_) += at->xp;
        return true;
    }

    std::string Totals() const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto n = [](int64_t v) { return std::to_string(v); };
        std::string text = std::string(kMissionTotals) + "finished " + n(finished_) + " (counted " + n(counted_) +
                           ", accepted without counting " + n(apart_) + ", lost " + n(lost_) + ", open " +
                           n(finished_ - counted_ - apart_ - lost_) + "); submissions " + n(submissions_) + " (accepted " + n(accepted_) +
                           ", refused " + n(refused_) + ", unanswered " + n(unanswered_) + "); XP counted " + n(counted_xp_) +
                           ", not counted " + n(apart_xp_) + "; reasons:";
        const char* separator = " ";
        for (const auto& [reason, count] : reasons_) text += std::exchange(separator, ", ") + reason + " " + n(count);
        return text;
    }

private:
    enum class End { kOpen, kCounted, kApart, kLost };
    struct Mission {
        std::string run, character;
        int64_t began = MissionClock::kNever;
        int64_t xp = 0, kills = 0, retry = 0, at = 0;
        End end = End::kOpen;
        bool failed = false;
    };
    static constexpr size_t kKept = 16;
    static constexpr size_t kReasons = 32;
    static constexpr int64_t kChainMs = 5 * 60 * 1000;

    static std::string NewId() {
        uint8_t bytes[16];
        net::random_bytes(bytes, sizeof(bytes));
        std::string id;
        for (const uint8_t b : bytes) id += {"0123456789abcdef"[b >> 4], "0123456789abcdef"[b & 15]};
        return id;
    }

    mutable std::mutex mutex_;
    std::deque<Mission> missions_;
    std::map<std::string, int64_t> reasons_;
    int64_t finished_ = 0, counted_ = 0, apart_ = 0, lost_ = 0;
    int64_t submissions_ = 0, accepted_ = 0, refused_ = 0, unanswered_ = 0;
    int64_t counted_xp_ = 0, apart_xp_ = 0;
};

} // namespace aln::unx
