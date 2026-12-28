// The whole XP of a league's rows. The Worker's `score` stops at the largest number the scripts can hold; a row that reaches
// it also names its sum in two 32-bit words, as the country statistics do (docs/UNX.md).
#pragma once

#include <cstdint>
#include <string>

#include "net/json.h"

namespace aln::unx {

inline constexpr int64_t kScriptMost = INT32_MAX;
inline constexpr int64_t kLeagueMost = (int64_t{1} << 53) - 1; // where the Worker's sums stop

enum class LeagueScoreKind {
    kWhole,
    kCapped,  // from a Worker that sends no words: the sum is at least this
    kInvalid, // the words do not belong to `score`, which stays
};

struct LeagueScore {
    int64_t xp = 0;
    LeagueScoreKind kind = LeagueScoreKind::kWhole;
};
LeagueScore read_league_score(const net::Json& member);

bool answers_with_league(const std::string& req);

// The league data for the scripts, whose long integers are decimal texts: longint_add and pretty_format_number of the League
// rows take them, and a plain number for everything that fits one.
net::Json league_for_scripts(const net::Json& league);

// What the log says about rows whose XP is no plain number; empty without any.
std::string describe_league_scores(const net::Json& league);

} // namespace aln::unx
