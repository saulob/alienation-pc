#include "unx/league_score.h"

namespace aln::unx {
namespace {

using net::Json;

constexpr const char* kZones[] = {"members_promote", "members_remain", "members_demote"};
constexpr const char* kHigh = "score_high_bits";
constexpr const char* kLow = "score_low_bits";

bool WholeIn(const Json& value, int64_t most) {
    return value.type() == Json::Type::kInt && value.as_int() >= 0 && value.as_int() <= most;
}

Json RowForScripts(const Json& member) {
    if (!member.is_object()) return member;
    const LeagueScore score = read_league_score(member);
    Json row = Json::Object();
    for (const auto& [name, value] : member.members()) {
        if (name == kHigh || name == kLow) continue;
        row.set(name, name == "score" && score.xp > kScriptMost ? Json(std::to_string(score.xp)) : value);
    }
    return row;
}

Json GroupForScripts(const Json& group) {
    if (!group.is_object()) return group;
    Json out = group;
    for (const char* zone : kZones) {
        if (!group[zone].is_array()) continue;
        Json rows = Json::Array();
        for (const Json& member : group[zone].items()) rows.push(RowForScripts(member));
        out.set(zone, std::move(rows));
    }
    return out;
}

struct Counts {
    int whole = 0, capped = 0, invalid = 0;

    void Add(const Json& group) {
        for (const char* zone : kZones) {
            for (const Json& member : group[zone].items()) {
                const LeagueScore score = read_league_score(member);
                invalid += score.kind == LeagueScoreKind::kInvalid;
                capped += score.kind == LeagueScoreKind::kCapped;
                whole += score.kind == LeagueScoreKind::kWhole && score.xp > kScriptMost;
            }
        }
    }
};

} // namespace

LeagueScore read_league_score(const Json& member) {
    const Json& score = member["score"];
    const int64_t shown = score.as_int();
    if (!WholeIn(score, UINT32_MAX)) return {shown, LeagueScoreKind::kInvalid};
    if (!member.has(kHigh) && !member.has(kLow)) {
        // The Worker of 0.3.0 stopped at UINT32_MAX, the one after it at INT32_MAX.
        const bool capped = shown == kScriptMost || shown == UINT32_MAX;
        return {shown, capped ? LeagueScoreKind::kCapped : LeagueScoreKind::kWhole};
    }
    if (!WholeIn(member[kHigh], kLeagueMost >> 32) || !WholeIn(member[kLow], UINT32_MAX)) return {shown, LeagueScoreKind::kInvalid};
    const int64_t sum = member[kHigh].as_int() << 32 | member[kLow].as_int();
    if (shown != (sum < kScriptMost ? sum : kScriptMost)) return {shown, LeagueScoreKind::kInvalid};
    return {sum, LeagueScoreKind::kWhole};
}

bool answers_with_league(const std::string& req) {
    return req == "getCurrentLeagueGroupData" || req == "joinLeague" || req == "submitMissionEndStats";
}

Json league_for_scripts(const Json& league) {
    if (!league.is_object()) return league;
    Json out = league;
    if (league.has("current")) out.set("current", GroupForScripts(league["current"]));
    if (league["concluded"].is_array()) {
        Json concluded = Json::Array();
        for (const Json& group : league["concluded"].items()) concluded.push(GroupForScripts(group));
        out.set("concluded", std::move(concluded));
    }
    return out;
}

std::string describe_league_scores(const Json& league) {
    Counts counts;
    counts.Add(league["current"]);
    for (const Json& group : league["concluded"].items()) counts.Add(group);
    std::string text;
    const auto say = [&text](int rows, const char* what) {
        if (rows) text += (text.empty() ? "" : ", ") + std::to_string(rows) + what;
    };
    say(counts.whole, " above 2147483647 given to the game whole");
    say(counts.capped, " capped by an older lobby");
    say(counts.invalid, " with a malformed XP");
    return text.empty() ? text : "league rows: " + text;
}

} // namespace aln::unx
