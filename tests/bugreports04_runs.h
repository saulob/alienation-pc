// What tells the missions of a session apart while their resends cross (src/unx/mission_runs.h), and what the router makes
// of them (src/unx/unx_router.h). The checks take the source or a changed copy of it (bugreports04_mutants.cmake).
#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "issue26_check.h"
#include "unx/mission_runs.h"
#include "unx/unx_router.h"

namespace BugReports04 {

struct Property {
    const char* name;
    std::string (*check)();
};
struct Mutant {
    const char* id;
    std::vector<Property> properties;
};

struct Current {
    using Runs = aln::unx::MissionRuns;
    static std::string Reason(const aln::net::Json& answer) { return aln::unx::MissionReason(answer); }
    using Router = aln::unx::Router;
    using Reply = aln::unx::BackendReply;
};

inline aln::net::Json Answer(const char* status, const char* reason = nullptr, const char* note = nullptr) {
    aln::net::Json answer = aln::net::Json::Object();
    answer.set("status", status);
    if (reason) answer.set("reason", reason);
    if (note) answer.set("note", note);
    return answer;
}

inline constexpr int64_t kResendMs = 5000;

template <typename Parts>
std::string ResendsKeepTheirMission() {
    typename Parts::Runs runs;
    std::set<std::string> seen;
    int64_t now = 1000;
    for (int mission = 1; mission <= 2; ++mission) { // the second with the figures of the first
        std::string run;
        for (int64_t retry = 0; retry < 4; ++retry, now += kResendMs) {
            const auto attempt = runs.Identify(118'951'216, 900, retry, now);
            const std::string where = "attempt " + std::to_string(retry + 1) + " of mission " + std::to_string(mission);
            if (retry == 0) run = attempt.run;
            if (attempt.run != run) return where + " has another id";
            if (attempt.number != retry + 1) return where + " is numbered " + std::to_string(attempt.number);
        }
        if (run.size() != 32 || run.find_first_not_of("0123456789abcdef") != std::string::npos) return "the id is '" + run + "'";
        if (!seen.insert(run).second) return "the next mission has the id of the one before";
    }
    return {};
}

template <typename Parts>
std::string CrossingResendsStayApart() {
    for (const int64_t second_xp : {200, 100}) {
        typename Parts::Runs runs;
        std::string ids[2];
        for (int64_t retry = 0; retry < 4; ++retry) {
            for (int mission = 0; mission < 2; ++mission) {
                const auto attempt = runs.Identify(mission ? second_xp : 100, 40, retry, retry * kResendMs + mission);
                if (retry == 0) ids[mission] = attempt.run;
                if (ids[0] == ids[1]) return "two missions share an id";
                if (attempt.run != ids[mission]) {
                    return "resend " + std::to_string(retry) + " of mission " + std::to_string(mission + 1) + " has " +
                           (attempt.run == ids[1 - mission] ? "the id of the other one" : "a new id") +
                           (second_xp == 100 ? ", with equal figures" : "");
                }
            }
        }
    }
    return {};
}

template <typename Parts>
std::string ResendsFollowTheRefusedMission() {
    typename Parts::Runs runs;
    const auto counted = runs.Identify(700, 3, 0, 0);
    runs.Note(counted, true, Answer("ok", "counted"));
    const auto refused = runs.Identify(700, 3, 0, 10);
    runs.Note(refused, true, Answer("bad_req", "rate_limited"));
    if (runs.Identify(700, 3, 1, 10 + kResendMs).run != refused.run) return "the resend of the refused mission has the id of the counted one";
    const auto late = runs.Identify(700, 3, 1, 60 * 60 * 1000);
    if (late.run == refused.run || late.run == counted.run) return "a mission an hour later has the id of an old one";
    return {};
}

template <typename Parts>
std::string TotalsTellEveryMissionOnce() {
    typename Parts::Runs runs;
    int64_t now = 0;
    const auto send = [&](int64_t xp, int64_t retry, bool answered, const aln::net::Json& answer) {
        return runs.Note(runs.Identify(xp, 1, retry, now += kResendMs), answered, answer);
    };
    send(10, 0, true, Answer("ok", "counted"));
    std::vector<bool> worth;
    for (int64_t retry = 0; retry < 4; ++retry) worth.push_back(send(200, retry, true, Answer("bad_req", "invalid_kills")));
    send(3000, 0, false, aln::net::Json());
    send(3000, 1, true, Answer("ok", "duplicate_submission"));
    send(40000, 0, true, Answer("ok", "character_not_verified"));
    send(0, 0, true, Answer("ok", "counted_without_xp"));
    send(500000, 0, true, Answer("bad_req", "rate_limited"));
    const std::string expected =
        "UNX missions so far: finished 6 (counted 3, accepted without counting 1, lost 1, open 1); submissions 10 (accepted 4, "
        "refused 5, unanswered 1); XP counted 3010, not counted 40200; reasons: character_not_verified 1, counted 1, "
        "counted_without_xp 1, duplicate_submission 1, invalid_kills 4, no_answer 1, rate_limited 1";
    if (runs.Totals() != expected) return "the line says: " + runs.Totals();
    if (worth != std::vector<bool>{true, false, false, true}) return "a mission refused four times is told at the wrong attempts";
    return {};
}

template <typename Parts>
std::string TotalsStayShort() {
    typename Parts::Runs runs;
    for (int i = 0; i < 400; ++i) {
        const std::string reason{'r', char('a' + i / 20), char('a' + i % 20)};
        runs.Note(runs.Identify(i, 1, 0, i), true, Answer("ok", reason.c_str()));
        runs.Note(runs.Identify(i, 1, 0, i), true, Answer("ok", "raa"));
    }
    const std::string line = runs.Totals();
    if (line.size() > 600) return "a line of " + std::to_string(line.size()) + " characters";
    if (line.find("other 368") == std::string::npos || line.find("raa 401") == std::string::npos) return "the line says: " + line;
    return {};
}

template <typename Parts>
std::string ReasonsAreNames() {
    const std::pair<aln::net::Json, const char*> cases[] = {
        {Answer("bad_req", "invalid_xp", "not counted: score 5 is outside"), "invalid_xp"},
        {Answer("bad_req", "PrivateText"), "refused"},
        {Answer("bad_req", "a reason in words"), "refused"},
        {Answer("bad_req", "a_reason_that_is_much_longer_than_any_the_worker_has"), "refused"},
        {Answer("ok", "", ""), "accepted"},
        // what the Worker of 0.3.0 says
        {Answer("ok", nullptr, "counted: league round 154"), "counted"},
        {Answer("ok", nullptr, "already counted (a resend)"), "duplicate_submission"},
        {Answer("ok", nullptr, "saved but not counted: character not verified"), "character_not_verified"},
        {Answer("bad_req", nullptr, "not counted: the mission data is malformed"), "malformed"},
        {Answer("bad_req", nullptr, "not counted: no login for this account"), "no_login"},
        {Answer("ok"), "accepted"},
        {Answer("bad_req"), "refused"},
    };
    for (const auto& [answer, expected] : cases) {
        const std::string reason = Parts::Reason(answer);
        if (reason != expected) return answer.dump() + " is '" + reason + "', not '" + expected + "'";
    }
    aln::net::Json limited = Answer("bad_req");
    limited.set("limited", true);
    return Parts::Reason(limited) == "rate_limited" ? std::string{} : "a rate limit without a reason is '" + Parts::Reason(limited) + "'";
}

template <typename Parts>
std::string MissionsKeepTheirCharacter() {
    typename Parts::Runs runs;
    const auto first = runs.Identify(700, 3, 0, 0, "character-a");
    const auto resent = runs.Identify(700, 3, 1, kResendMs, "character-b");
    if (resent.run != first.run) return "a resend after a change of the character has another id";
    if (resent.character != "character-a") return "a resend after a change of the character belongs to '" + resent.character + "'";
    const auto next = runs.Identify(700, 3, 0, 2 * kResendMs, "character-b");
    return next.character == "character-b" ? std::string{} : "the next mission belongs to '" + next.character + "'";
}

/// One connection of the game to a Worker that answers `status`, or nothing.
template <typename Parts>
struct Connection {
    bool reachable = true;
    const char* status = "ok";
    std::vector<aln::net::Json> asked;
    typename Parts::Router router{[this](const aln::net::Json& request) {
        asked.push_back(request);
        return typename Parts::Reply{reachable, reachable ? Answer(status) : aln::net::Json()};
    }};

    std::string Ask(const char* request, aln::unx::Value data) {
        using aln::unx::Value;
        Value message = Value::Table();
        message.set(*aln::unx::name_hash("req"), Value::String(request));
        message.set(*aln::unx::name_hash("data"), std::move(data));
        const std::optional<Value> answer = router.handle(message);
        return answer ? answer->find(*aln::unx::name_hash("status"))->text : "nothing";
    }
    std::string Finish(int32_t xp, int32_t retry) {
        aln::unx::Value data = aln::unx::Value::Table();
        data.set(*aln::unx::name_hash("score"), aln::unx::Value::Int(xp));
        data.set(*aln::unx::name_hash("aliens_killed"), aln::unx::Value::Int(9));
        if (retry > 0) data.set(*aln::unx::name_hash("retry_count"), aln::unx::Value::Int(retry));
        return Ask("submitMissionEndStats", std::move(data));
    }
    std::string SignIn(const char* character) {
        aln::unx::Value own = aln::unx::Value::Table(), data = aln::unx::Value::Table();
        own.set(*aln::unx::name_hash("id"), aln::unx::Value::String(character));
        data.set(*aln::unx::name_hash("character"), std::move(own));
        return Ask("login", std::move(data));
    }
    [[nodiscard]] std::string Named() const { return asked.back()["character"].as_string(); }
};

template <typename Parts>
std::string UnansweredMissionsAreSentAgain() {
    Connection<Parts> game;
    game.SignIn("character-a");
    game.reachable = false;
    std::set<std::string> runs;
    for (int32_t retry = 0; retry < 4; ++retry) {
        const std::string answer = game.Finish(8100, retry);
        const std::string where = "attempt " + std::to_string(retry + 1) + " without an answer: the game reads " + answer +
                                  (game.router.lost() ? ", the connection ends" : ", the connection goes on");
        if (retry < 3 ? answer != "bad_req" || game.router.lost() : answer != "nothing" || !game.router.lost()) return where;
        runs.insert(game.asked.back()["run"].as_string());
    }
    if (runs.size() != 1) return "the attempts have " + std::to_string(runs.size()) + " ids";
    Connection<Parts> other;
    other.reachable = false;
    other.Ask("getCurrentLeagueGroupData", aln::unx::Value::Table());
    return other.router.lost() ? std::string{} : "another request without an answer keeps the connection";
}

template <typename Parts>
std::string RequestsNameTheirCharacter() {
    Connection<Parts> game;
    game.Finish(8200, 0);
    if (game.asked.back().has("character")) return "a mission before any login names '" + game.Named() + "'";
    game.SignIn("character-a");
    game.Finish(8201, 0);
    if (game.Named() != "character-a") return "a mission names '" + game.Named() + "'";
    game.status = "bad_req";
    game.SignIn("character-c");
    game.status = "ok";
    game.Finish(8202, 0);
    if (game.Named() != "character-a") return "a mission after a refused login names '" + game.Named() + "'";
    game.SignIn("character-b");
    game.Finish(8202, 1);
    if (game.Named() != "character-a") return "a resend after a change of the character names '" + game.Named() + "'";
    game.Finish(8203, 0);
    if (game.Named() != "character-b") return "the first mission of the next character names '" + game.Named() + "'";
    game.Ask("updateOwnPlayerData", aln::unx::Value::Table());
    if (game.Named() != "character-b") return "a level names '" + game.Named() + "'";
    game.Ask("getBounties", aln::unx::Value::Table());
    return game.asked.back().has("character") ? "a request about no character names one" : std::string{};
}

template <typename Parts>
std::vector<Property> RouterProperties() {
    return {
        {"a mission without an answer is sent again", UnansweredMissionsAreSentAgain<Parts>},
        {"a request names the character it is about", RequestsNameTheirCharacter<Parts>},
    };
}

template <typename Parts>
std::vector<Property> Properties() {
    return {
        {"a mission keeps its id over its resends", ResendsKeepTheirMission<Parts>},
        {"missions whose resends cross keep their ids", CrossingResendsStayApart<Parts>},
        {"a resend belongs to the mission that was refused", ResendsFollowTheRefusedMission<Parts>},
        {"a mission keeps its character over its resends", MissionsKeepTheirCharacter<Parts>},
        {"the totals tell what became of every mission once", TotalsTellEveryMissionOnce<Parts>},
        {"the totals stay one short line whatever the answers are", TotalsStayShort<Parts>},
        {"the reason in the log is one of the Worker's names", ReasonsAreNames<Parts>},
    };
}

} // namespace BugReports04

extern const std::vector<BugReports04::Mutant> BugReports04Mutants;
