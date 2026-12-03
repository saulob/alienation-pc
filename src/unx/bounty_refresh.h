// When the game's UNX connection asks the Worker for the assignments again (docs/UNX.md, Assignments): the game takes the list
// from `getBounties` once per connection and from the `bountiesUpdated` event afterwards, and the Worker never pushes, so
// the port asks again at the rotation boundary the last list named and delivers the answer as that event. Times are
// milliseconds on one monotonic clock; the Worker's own clock only gives the distance to the boundary, never an absolute time.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace aln::unx {

// "2026-12-03T00:00:00.000Z" (the only form the Worker writes) as milliseconds since 1970; -1 for anything else.
inline int64_t parse_utc_ms(const std::string& text) {
    int y, mo, d, h, mi, s;
    char tail[8] = {};
    if (text.size() < 20 || std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d%7s", &y, &mo, &d, &h, &mi, &s, tail) < 6) return -1;
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 60) return -1;
    int64_t ms = 0;
    const char* rest = tail;
    if (*rest == '.') {
        int digits = 0;
        for (++rest; *rest >= '0' && *rest <= '9'; ++rest, ++digits)
            if (digits < 3) ms = ms * 10 + (*rest - '0');
        for (; digits < 3; ++digits) ms *= 10;
    }
    if (*rest != 'Z' || rest[1]) return -1;
    const int64_t year = mo <= 2 ? y - 1 : y;
    const int64_t era = (year >= 0 ? year : year - 399) / 400;
    const int64_t yoe = year - era * 400;
    const int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = era * 146097 + doe - 719468;
    return ((days * 24 + h) * 60 + mi) * 60000 + int64_t(s) * 1000 + ms;
}

class BountyRefresh {
public:
    static constexpr int64_t kBoundarySlackMs = 300;
    static constexpr int kMaxAttempts = 6;

    enum class Outcome { kDelivered, kDuplicate, kFailed };

    // A list the game now has (its own getBounties, or an event this class delivered): `until_boundary_ms` is the Worker's
    // distance from "now" to the earliest expires_at of the list.
    void Learn(const std::string& signature, int64_t now, int64_t until_boundary_ms) {
        known_ = true;
        gave_up_ = false;
        attempts_ = 0;
        signature_ = signature;
        due_ = now + (until_boundary_ms > 0 ? until_boundary_ms : 0) + kBoundarySlackMs;
    }

    bool known() const { return known_; }
    bool due(int64_t now) const { return known_ && !gave_up_ && now >= due_; }
    bool waiting() const { return known_ && !gave_up_; }
    int64_t due_at() const { return due_; }
    int attempts() const { return attempts_; }
    const std::string& signature() const { return signature_; }

    // An answer to a refresh. A list the game already has is a duplicate (the Worker's rotation had not changed yet), a
    // failed or refused ask the same for retry purposes; both retry after 1, 2, 4 ... 32 seconds, then stop until the next
    // list of the game's own request.
    Outcome Offer(bool answered, const std::string& signature, int64_t now, int64_t until_boundary_ms) {
        if (answered && signature != signature_) {
            Learn(signature, now, until_boundary_ms);
            return Outcome::kDelivered;
        }
        Retry(now);
        return answered ? Outcome::kDuplicate : Outcome::kFailed;
    }

    void AskNow(int64_t now) {
        if (!known_) return;
        gave_up_ = false;
        attempts_ = 0;
        due_ = now;
    }

    int64_t RetryDelayMs() const { return int64_t(1000) << (attempts_ > 0 ? attempts_ - 1 : 0); }

private:
    void Retry(int64_t now) {
        if (++attempts_ > kMaxAttempts) {
            gave_up_ = true;
            return;
        }
        due_ = now + RetryDelayMs();
    }

    bool known_ = false, gave_up_ = false;
    int attempts_ = 0;
    int64_t due_ = 0;
    std::string signature_;
};

} // namespace aln::unx
