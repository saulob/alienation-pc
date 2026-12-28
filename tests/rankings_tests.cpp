// The launcher's Rankings page without a window: the board mappings of the original Leaderboard screen, the requests it makes,
// the Worker's answers parsed (country, Ark Ship, Invasion, leagues, own standing), malformed and empty answers, pagination,
// the countdown, and the request cache that keeps a late answer from showing on another tab or filter.
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "net/json.h"
#include "rankings_model.h"

using namespace aln;
using namespace aln::rankings;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

net::Json J(const char* text) {
    const std::optional<net::Json> parsed = net::Json::parse(text);
    if (!parsed) std::printf("FAIL: bad test JSON: %s\n", text);
    return parsed ? *parsed : net::Json();
}

void Boards() {
    CHECK(kBoardCount == 14 && kArkShipTypes == 6 && kInvasionTypes == 2 && kFirstInvasionBoard == 12);
    for (int type = 0; type < kArkShipTypes; ++type) {
        CHECK(ArkShipBoard(type, false) == type);
        CHECK(ArkShipBoard(type, true) == type + 6);
    }
    CHECK(ArkShipBoard(6, false) == -1 && ArkShipBoard(-1, true) == -1);
    CHECK(InvasionBoard(0) == 12 && InvasionBoard(1) == 13 && InvasionBoard(2) == -1);
    CHECK(std::string(ArkShipTypeLabel(0)) == "1 Bio-specialist" && std::string(ArkShipTypeLabel(1)) == "1 Tank" &&
          std::string(ArkShipTypeLabel(2)) == "1 Saboteur" && std::string(ArkShipTypeLabel(3)) == "2 Players" &&
          std::string(ArkShipTypeLabel(4)) == "3 Players" && std::string(ArkShipTypeLabel(5)) == "4 Players");
    CHECK(std::string(InvasionTypeLabel(0)) == "Invasion" && std::string(InvasionTypeLabel(1)) == "Defense");
    for (int board = 0; board < kBoardCount; ++board) {
        const std::optional<BoardInfo> info = DescribeBoard(board);
        CHECK(info.has_value());
        if (!info) continue;
        CHECK(info->invasion == (board >= 12));
        CHECK(info->invasion ? InvasionBoard(info->type) == board : ArkShipBoard(info->type, info->hardcore) == board);
    }
    CHECK(!DescribeBoard(-1) && !DescribeBoard(14));
    CHECK(BoardName(7) == "Ark Ship \xC2\xB7 1 Tank \xC2\xB7 Hardcore");
    CHECK(BoardName(5) == "Ark Ship \xC2\xB7 4 Players \xC2\xB7 Normal");
    CHECK(BoardName(13) == "Invasion \xC2\xB7 Defense" && BoardName(14).empty());
    CHECK(std::string(TabLabel(Tab::kCountry)) == "Country" && std::string(TabLabel(Tab::kArkShip)) == "Ark Ship" &&
          std::string(TabLabel(Tab::kInvasion)) == "Invasion" && std::string(TabLabel(Tab::kLeagues)) == "Leagues" &&
          std::string(TabLabel(Tab::kMyRecords)) == "My Records");
}

void Requests() {
    const net::Json range = RangeBody(8, 2, true);
    CHECK(range["req"].as_string() == "score.range" && range["board"].as_int() == 8 && range["start"].as_int() == 40 &&
          range["count"].as_int() == kPageSize && range["friends"].as_bool());
    CHECK(!RangeBody(0, 0, false)["friends"].as_bool() && RangeBody(0, -3, false)["start"].as_int() == 0);
    const net::Json own = OwnBody(13, false);
    CHECK(own["req"].as_string() == "score.board" && own["board"].as_int() == 13 && !own["friends"].as_bool());
    CHECK(UnxBody("countryStatsReport")["req"].as_string() == "countryStatsReport");
    CHECK(RangeKey(1, 0, false) != RangeKey(1, 0, true) && RangeKey(1, 0, false) != RangeKey(1, 1, false) &&
          RangeKey(1, 0, false) != RangeKey(7, 0, false) && OwnKey(1, false) != OwnKey(1, true));
}

void Replies() {
    CHECK(ClassifyUnx("ok", J(R"({"status":"ok","result":{}})")).ok);
    const UnxReply refused = ClassifyUnx("ok", J(R"({"status":"bad_req"})"));
    CHECK(!refused.ok && refused.code == "bad_request");
    const UnxReply limited = ClassifyUnx("ok", J(R"({"status":"bad_req","limited":true,"retry_ms":2000})"));
    CHECK(!limited.ok && limited.code == "limit" && limited.retry_ms == 2000);
    CHECK(AnswerCache::Classify(limited.code) == AnswerCache::Failure::kLimited);
    const UnxReply unauthorized = ClassifyUnx("unauthorized", net::Json());
    CHECK(!unauthorized.ok && unauthorized.code == "unauthorized" &&
          AnswerCache::Classify(unauthorized.code) == AnswerCache::Failure::kTransient);
    CHECK(!ClassifyUnx("link_lost", net::Json()).ok);
    CHECK(UnxResult(J(R"({"status":"ok","result":{"a":1}})")) != nullptr);
    CHECK(UnxResult(J(R"({"status":"bad_req"})")) == nullptr && UnxResult(J(R"({"status":"ok"})")) == nullptr);
    // A Worker that predates rankings.me answers bad_request: refused for good, not retried.
    CHECK(AnswerCache::Classify("bad_request") == AnswerCache::Failure::kRefused);
}

void Time() {
    CHECK(ParseUtcMs("1970-01-01T00:00:00Z") == 0);
    CHECK(ParseUtcMs("2024-01-01T00:00:00Z") == 1704067200000LL);
    CHECK(ParseUtcMs("2024-01-08T00:00:00Z") == 1704067200000LL + 7 * 86400000LL);
    CHECK(ParseUtcMs("2026-12-03T10:20:30.250Z") == 1796293230250LL);
    CHECK(!ParseUtcMs("") && !ParseUtcMs("2024-01-01") && !ParseUtcMs("2024-13-01T00:00:00Z") &&
          !ParseUtcMs("2024-01-01T00:00:00") && !ParseUtcMs("abcd-ef-ghTij:kl:mnZ"));
    CHECK(FormatDate(1704067200000LL) == "2024-01-01" && FormatDate(0) == "--" && FormatDate(-5) == "--");
}

void Country() {
    // The Worker's answer: stats in country order, `score` the average XP split in two words, `score_ratio` the sort key.
    const net::Json answer = J(R"({"current_stats":{"created_at":"2026-12-03T10:00:00Z","stats":[
        {"country":"br","score_high_bits":0,"score_low_bits":1500,"score_ratio":1500.4,"total_aliens_killed_high_bits":0,"total_aliens_killed_low_bits":90},
        {"country":"de","score_high_bits":0,"score_low_bits":1500,"score_ratio":1500.4,"total_aliens_killed_high_bits":0,"total_aliens_killed_low_bits":10},
        {"country":"jp","score_high_bits":1,"score_low_bits":5,"score_ratio":4294967301,"total_aliens_killed_high_bits":0,"total_aliens_killed_low_bits":1},
        {"country":"zz","score_high_bits":0,"score_low_bits":7,"score_ratio":7,"total_aliens_killed_high_bits":0,"total_aliens_killed_low_bits":0}]}})");
    const std::optional<CountryReport> report = ParseCountryReport(answer);
    CHECK(report && report->rows.size() == 4);
    if (!report) return;
    CHECK(report->created_ms == ParseUtcMs("2026-12-03T10:00:00Z").value());
    CHECK(report->rows[0].code == "jp" && report->rows[0].rank == 1 && report->rows[0].average_xp == 4294967301LL);
    CHECK(report->rows[0].name == "Japan");
    CHECK(report->rows[1].code == "br" && report->rows[2].code == "de" && report->rows[2].rank == 3);
    CHECK(report->rows[1].average_xp == 1500 && report->rows[1].aliens_killed == 90 && report->rows[1].name == "Brazil");
    CHECK(report->rows[3].code == "zz" && report->rows[3].name == "ZZ" && report->rows[3].rank == 4);
    CHECK(report->Find("br") == &report->rows[1] && report->Find("xx") == nullptr);

    const std::optional<CountryReport> empty = ParseCountryReport(J(R"({"current_stats":{"created_at":"2026-12-03T10:00:00Z","stats":[]}})"));
    CHECK(empty && empty->rows.empty() && empty->Find("br") == nullptr);

    CHECK(!ParseCountryReport(J("{}")) && !ParseCountryReport(J(R"({"current_stats":{"stats":"x"}})")));
    CHECK(!ParseCountryReport(J(R"({"current_stats":{"stats":[{"country":"b","score_ratio":1}]}})")));
    CHECK(!ParseCountryReport(J(R"({"current_stats":{"stats":[{"country":"br"}]}})")));
}

void ArkShip() {
    const net::Json page = J(R"({"entries":[
        {"index":0,"rank":1,"name":"Alpha","score":42,"info":"","date":"2026-12-01T10:00:00Z","time":1796119200000},
        {"index":1,"rank":2,"name":"Bravo","score":40,"info":"","date":"2026-12-02T10:00:00Z","time":1796205600000},
        {"index":2,"rank":2,"name":"Charlie","score":40,"info":"","date":"2026-12-02T11:00:00Z","time":1796209200000}],"total":23})");
    const std::optional<RankPage> ranks = ParseRankPage(page);
    CHECK(ranks && ranks->total == 23 && ranks->rows.size() == 3);
    if (!ranks) return;
    CHECK(ranks->rows[0].name == "Alpha" && ranks->rows[0].score == 42 && ranks->rows[0].rank == 1);
    CHECK(ranks->rows[1].rank == 2 && ranks->rows[2].rank == 2 && ranks->rows[2].index == 2);
    CHECK(FormatDate(ranks->rows[1].time_ms) == "2026-12-02");

    const std::optional<RankPage> empty = ParseRankPage(J(R"({"entries":[],"total":0})"));
    CHECK(empty && empty->total == 0 && empty->rows.empty());
    CHECK(!ParseRankPage(J("{}")) && !ParseRankPage(J(R"({"entries":{},"total":1})")) && !ParseRankPage(J(R"({"entries":[]})")));
    CHECK(!ParseRankPage(J(R"({"entries":[{"index":0,"rank":1,"name":"A"}],"total":1})")));
    CHECK(!ParseRankPage(J(R"({"entries":[{"index":0,"rank":1,"name":5,"score":1}],"total":1})")));

    CHECK(PageCount(0) == 1 && PageCount(20) == 1 && PageCount(21) == 2 && PageCount(1000) == 50 && PageCount(-4) == 1);
    CHECK(PageOfIndex(0) == 0 && PageOfIndex(19) == 0 && PageOfIndex(20) == 1 && PageOfIndex(-1) == 0);
}

void OwnRanking() {
    const std::optional<OwnRank> ranked = ParseOwnRank(J(
        R"({"entry_count":9,"own_index":4,"own":{"rank":3,"name":"Me","score":77,"info":"","time":1796119200000}})"));
    CHECK(ranked && ranked->ranked && ranked->entry_count == 9 && ranked->own_index == 4 && ranked->rank == 3 &&
          ranked->score == 77 && ranked->name == "Me");
    if (ranked) {
        CHECK(DisplayRank(*ranked, false) == 3);
        CHECK(DisplayRank(*ranked, true) == 5);
    }
    const std::optional<OwnRank> none = ParseOwnRank(J(R"({"entry_count":0,"own_index":-1})"));
    CHECK(none && !none->ranked && none->own_index == -1 && DisplayRank(*none, false) == 0 && DisplayRank(*none, true) == 0);
    CHECK(!ParseOwnRank(J("{}")) && !ParseOwnRank(J(R"({"entry_count":1,"own":{"rank":"x"}})")));
}

void Leagues() {
    CHECK(CountryFromRegion(0x7262) == "br" && CountryFromRegion(0) .empty() && CountryFromRegion(-1).empty() &&
          CountryFromRegion(0x10000).empty() && CountryFromRegion(0x0062).empty());
    const net::Json answer = J(R"({"current":{"id":7,"tier_index":3,"starts_at":"2026-11-30T00:00:00Z","end_time":"2026-12-07T00:00:00Z",
        "members_promote":[{"id":11,"user_id":"Ann","country":29282,"score":900}],
        "members_remain":[{"id":12,"user_id":"Bob","country":0,"score":500},{"id":13,"user_id":"Cy","country":28261,"score":100}],
        "members_demote":[{"id":14,"user_id":"Di","country":29282,"score":0}]},"concluded":[{},{}]})");
    const std::optional<LeagueState> state = ParseLeague(answer);
    CHECK(state && state->current && state->concluded == 2);
    if (!state || !state->current) return;
    const League& league = *state->current;
    CHECK(league.id == 7 && league.tier == 3 && league.members.size() == 4);
    CHECK(league.ends_ms - league.starts_ms == 7 * 86400000LL);
    CHECK(league.members[0].rank == 1 && league.members[0].zone == Zone::kPromote && league.members[0].country == "br");
    CHECK(league.members[1].zone == Zone::kRemain && league.members[1].country.empty() && league.members[2].country == "en");
    CHECK(league.members[3].rank == 4 && league.members[3].zone == Zone::kDemote && league.members[3].name == "Di");
    CHECK(std::string(ZoneLabel(Zone::kPromote)) == "Promotion" && std::string(ZoneLabel(Zone::kRemain)) == "Staying" &&
          std::string(ZoneLabel(Zone::kDemote)) == "Relegation");

    // ALN-B2J5JN: whole sums above 31 bits, a sum an older lobby cut, and words that belong to no such score.
    const std::optional<LeagueState> large = ParseLeague(J(R"({"current":{"id":7,"tier_index":1,"starts_at":"2026-11-30T00:00:00Z",
        "end_time":"2026-12-07T00:00:00Z","members_promote":[{"id":1,"user_id":"A","country":0,"score":2147483647,"score_high_bits":1,"score_low_bits":678625395}],
        "members_remain":[{"id":2,"user_id":"B","country":0,"score":2147483647},{"id":3,"user_id":"C","country":0,"score":900,"score_high_bits":9,"score_low_bits":9}],
        "members_demote":[{"id":4,"user_id":"D","country":0,"score":2147483647,"score_high_bits":2097151,"score_low_bits":4294967295}]},"concluded":[]})"));
    CHECK(large && large->current && large->current->members.size() == 4);
    if (large && large->current && large->current->members.size() == 4) {
        const auto& rows = large->current->members;
        CHECK(rows[0].score == 4973592691 && rows[1].score == 2147483647 && rows[2].score == 900 && rows[3].score == 9007199254740991);
        CHECK(FormatNumber(rows[0].score) == "4,973,592,691" && FormatNumber(rows[3].score) == "9,007,199,254,740,991");
    }

    const std::optional<LeagueState> none = ParseLeague(J(R"({"concluded":[]})"));
    CHECK(none && !none->current && none->concluded == 0);
    CHECK(!ParseLeague(J("{}")) && !ParseLeague(J(R"({"concluded":[],"current":{"tier_index":1}})")));
    CHECK(!ParseLeague(J(R"({"concluded":[],"current":{"tier_index":1,"end_time":"2026-12-07T00:00:00Z","members_promote":[]}})")));

    // The game names nine tiers TIER0..TIER8 and no division names.
    CHECK(TierLabel(0) == "Tier 0" && TierLabel(8) == "Tier 8" && TierLabel(-2) == "Tier 0");
    const char* const bronze[] = {"Bronze", "Silver", "Gold", "Platinum", "Diamond", "Warrior", "Expert", "Master", "Elite"};
    const char* const recruit[] = {"Recruit", "Trainee", "Grunt", "Fighter", "Soldier", "Warrior", "Expert", "Master", "Elite"};
    for (int tier = 0; tier < kLeagueTiers; ++tier) {
        CHECK(LeagueTierName("CUSA00062-1.06", tier) == bronze[tier]);
        CHECK(LeagueTierName("CUSA04430-1.00", tier) == recruit[tier]);
        CHECK(TierTitle(tier, "CUSA00062-1.06") == std::string(bronze[tier]) + " League");
        CHECK(LeagueTierName("CUSA00062-1.00", tier).empty() && TierLabel(tier, "CUSA00062-1.00") == "Tier " + std::to_string(tier));
    }
    CHECK(LeagueTierName("CUSA00062-1.06", 9).empty() && LeagueTierName("CUSA00062-1.06", -1).empty() && LeagueTierName("", 0).empty());
    CHECK(TierTitle(0, "CUSA00062-1.06") == "Bronze League" && TierTitle(0) == "Tier 0");
}

void Countdown() {
    ServerClock clock;
    clock.server_ms = 1000000;
    clock.local_s = 50.0;
    clock.known = true;
    CHECK(clock.NowMs(50.0) == 1000000 && clock.NowMs(52.5) == 1002500 && clock.NowMs(10.0) == 1000000);
    CHECK(RemainingMs(1060000, clock, 50.0) == 60000 && RemainingMs(1060000, clock, 80.0) == 30000);
    CHECK(RemainingMs(1060000, clock, 200.0) < 0);
    CHECK(RemainingMs(1060000, ServerClock{}, 1.0) == 0);
    CHECK(FormatRemaining(6 * 86400000LL + 23 * 3600000LL + 59 * 60000LL) == "6d 23h 59m");
    CHECK(FormatRemaining(3 * 3600000LL + 5 * 60000LL + 9000) == "3h 05m 09s");
    CHECK(FormatRemaining(59 * 60000LL + 1) == "59m 01s");
    CHECK(FormatRemaining(1) == "0m 01s" && FormatRemaining(0) == "Round ended" && FormatRemaining(-5) == "Round ended");
}

void Standings() {
    const std::optional<Standing> verified = ParseStanding(
        J(R"({"known":true,"participating":true,"counted":true,"integrity":"verified","country":"br","player_id":12})"));
    CHECK(verified && verified->known && verified->participating && verified->counted && verified->integrity == "verified" &&
          verified->country == "br" && verified->player_id == 12);
    const std::optional<Standing> unknown = ParseStanding(
        J(R"({"known":true,"participating":true,"counted":false,"integrity":"unknown","country":"","player_id":3})"));
    CHECK(unknown && !unknown->counted && unknown->integrity == "unknown");
    const std::optional<Standing> quiet = ParseStanding(
        J(R"({"known":true,"participating":false,"counted":false,"integrity":"verified","country":"br","player_id":3})"));
    CHECK(quiet && !quiet->participating && !quiet->counted);
    const std::optional<Standing> stranger = ParseStanding(J(R"({"known":false,"participating":false,"counted":false,"integrity":"none"})"));
    CHECK(stranger && !stranger->known && stranger->player_id == 0);
    CHECK(!ParseStanding(J("{}")) && !ParseStanding(J(R"({"known":true})")) && !ParseStanding(net::Json()));

    CHECK(std::string(DescribeIntegrity("verified").label) == "Verified");
    CHECK(std::string(DescribeIntegrity("modified").label) == "Modified");
    CHECK(std::string(DescribeIntegrity("unknown").label) == "Not verified");
    CHECK(std::string(DescribeIntegrity("none").label) == "No character yet" && std::string(DescribeIntegrity("?").label) == "No character yet");
}

void Formatting() {
    CHECK(FormatNumber(0) == "0" && FormatNumber(999) == "999" && FormatNumber(1000) == "1,000" &&
          FormatNumber(1234567) == "1,234,567" && FormatNumber(-1234) == "-1,234");
    CHECK(Ellipsize("short", 10) == "short" && Ellipsize("abcdefghij", 10) == "abcdefghij" && Ellipsize("abcdefghijk", 10) == "abcdefg...");
    CHECK(Ellipsize("\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", 5) == "\xC3\xA9\xC3\xA9...");
    const std::string long_name(200, 'x');
    CHECK(Ellipsize(long_name, 28).size() == 28);
}

void Cache() {
    AnswerCache cache;
    const std::string country = "country", ark = RangeKey(0, 0, false), hard = RangeKey(6, 0, false);
    CHECK(cache.Due(country, 0) && !cache.Busy());
    cache.Begin(ark, 1.0);
    CHECK(cache.Busy() && !cache.Due(ark, 2.0));
    // The player moves on to Hardcore: nothing is queued behind the request in flight.
    // Its answer still lands in its own key and never in the new one.
    cache.Answer(ark, J(R"({"status":"ok","result":{"total":1}})"), 3.0);
    CHECK(!cache.Busy() && cache.Find(ark) && cache.Find(ark)->body && !cache.Find(hard) && cache.Due(hard, 3.0));
    cache.Begin(hard, 3.1);
    // A late answer for the first key does not free the slot of the second.
    cache.Answer(ark, J(R"({"status":"ok","result":{"total":2}})"), 3.2);
    CHECK(cache.Busy() && cache.Find(hard)->loading && !cache.Find(hard)->body);
    CHECK((*cache.Find(ark)->body)["result"]["total"].as_int() == 2);
    cache.Answer(hard, J(R"({"status":"ok","result":{"total":9}})"), 3.3);
    CHECK(!cache.Busy());

    // The answer stays until it is stale, then it is read again; a refresh makes everything due, but not twice in a row.
    CHECK(!cache.Due(ark, 3.4) && cache.Due(ark, 3.0 + AnswerCache::kTtlSeconds + 1));
    CHECK(cache.Refresh(10.0) && cache.Due(ark, 10.0) && !cache.Refresh(11.0) && cache.Refresh(14.0));
    cache.MarkStale(hard);
    CHECK(cache.Due(hard, 14.0));

    // Timeout, then one retry, then it waits for the player.
    AnswerCache slow;
    slow.Begin(country, 0.0);
    slow.Expire(AnswerCache::kTimeoutSeconds - 1);
    CHECK(slow.Busy());
    slow.Expire(AnswerCache::kTimeoutSeconds + 1);
    CHECK(!slow.Busy() && slow.Find(country)->error == "timeout" && !slow.Due(country, AnswerCache::kTimeoutSeconds + 2));
    CHECK(slow.Due(country, AnswerCache::kTimeoutSeconds + 1 + AnswerCache::kRetrySeconds));
    slow.Begin(country, 40.0);
    slow.Fail(country, "link_lost", 41.0);
    CHECK(!slow.Due(country, 1e6));
    slow.Retry(country);
    CHECK(slow.Due(country, 42.0));
    // A late answer after the timeout still fills its own key.
    slow.Begin(country, 50.0);
    slow.Fail(country, "timeout", 66.0);
    slow.Answer(country, J(R"({"status":"ok","result":{}})"), 67.0);
    CHECK(slow.Find(country)->body && slow.Find(country)->error.empty());

    // The service's own pause is honoured; a refusal is final.
    AnswerCache limited;
    limited.Begin(ark, 0.0);
    limited.Fail(ark, "limit", 1.0, 3000);
    CHECK(!limited.Due(ark, 3.9) && limited.Due(ark, 4.1));
    limited.Refresh(10.0);
    CHECK(!limited.Due(ark, 10.0) || limited.Find(ark)->failure == AnswerCache::Failure::kLimited);
    AnswerCache refused;
    refused.Begin(kMeKey, 0.0);
    refused.Fail(kMeKey, "bad_request", 1.0);
    CHECK(!refused.Due(kMeKey, 1e9) && refused.Find(kMeKey)->failure == AnswerCache::Failure::kRefused);

    // Going offline drops everything.
    const uint64_t before_clear = cache.generation();
    cache.Clear();
    CHECK(!cache.Find(ark) && !cache.Busy() && !cache.last_success() && cache.generation() == before_clear + 1);

    // A bounded number of keys, the one in flight never evicted.
    AnswerCache many;
    many.Begin("a", 0.0);
    for (int i = 0; i < 200; ++i) many.Answer("k" + std::to_string(i), J("{}"), double(i));
    CHECK(many.Find("a") != nullptr);
}

// INV-H8D462: the header alternated between Updating and Updated just now while the visible keys were read again one
// after another. The loop below is the page's own rule (one request in flight, the first due key) at 60 frames a second
// with a 0.25 s answer, over two TTL periods.
void RefreshStatus() {
    const std::vector<std::string> keys = {kCountryKey, kLeagueKey, kMeKey, OwnKey(0, false), RangeKey(0, 0, false)};
    AnswerCache cache;
    std::optional<std::pair<std::string, double>> pending;
    int requests = 0, updating_frames = 0, status_changes = 0;
    bool was_updating = false;
    const auto frame = [&](double now) {
        if (pending && now >= pending->second) {
            cache.Answer(pending->first, J(R"({"status":"ok","result":{}})"), now);
            pending.reset();
        }
        if (!cache.Busy()) {
            bool sent = false;
            for (const std::string& key : keys) {
                if (!cache.Due(key, now)) continue;
                cache.Begin(key, now);
                pending = std::make_pair(key, now + 0.25);
                ++requests;
                sent = true;
                break;
            }
            if (!sent) cache.Settle();
        }
        const bool updating = cache.Updating();
        updating_frames += updating ? 1 : 0;
        status_changes += updating != was_updating ? 1 : 0;
        was_updating = updating;
    };
    double now = 0;
    for (; now < 2.0; now += 1.0 / 60.0) frame(now);
    // The first load: one request per key, Updating until the first answer only.
    CHECK(requests == int(keys.size()) && status_changes == 2 && updating_frames > 0 && updating_frames <= 16);
    const int first_load = updating_frames;
    for (; now < 2.0 * AnswerCache::kTtlSeconds + 2.0; now += 1.0 / 60.0) frame(now);
    // Each key once per TTL, never a request just because another one was answered, and no status change at all.
    CHECK(requests == 3 * int(keys.size()));
    CHECK(updating_frames == first_load && status_changes == 2);

    // The Refresh button: Updating until every key it shows has been read again, then Updated, once.
    CHECK(cache.RefreshByUser(now));
    const int before = requests;
    status_changes = 0;
    for (const double end = now + 3.0; now < end; now += 1.0 / 60.0) frame(now);
    CHECK(requests == before + int(keys.size()) && status_changes == 2 && !cache.Updating());
    // Pressed again at once: refused, nothing sent, nothing shown.
    CHECK(!cache.RefreshByUser(now - 1.0) && !cache.Updating());

    // Going offline forgets the player's refresh with the answers.
    CHECK(cache.RefreshByUser(now + AnswerCache::kManualGapSeconds) && cache.Updating());
    cache.Clear();
    CHECK(!cache.Updating() && !cache.last_success());
}

void Presentation() {
    CHECK(MedalOf(1) == Medal::kGold && MedalOf(2) == Medal::kSilver && MedalOf(3) == Medal::kBronze);
    CHECK(MedalOf(4) == Medal::kNone && MedalOf(0) == Medal::kNone && MedalOf(-1) == Medal::kNone);
    CHECK(CardColumns(700.0f, 1.0f, 4) == 4 && CardColumns(500.0f, 1.0f, 4) == 2 && CardColumns(500.0f, 0.9f, 4) == 4);
    CHECK(CardColumns(100.0f, 1.0f, 1) == 1 && CardColumns(100.0f, 1.0f, 0) == 1);
    CHECK(FlowLines({190, 120, 130}, 600, 6) == 1 && FlowLines({190, 120, 130}, 400, 6) == 2);
    CHECK(FlowLines({190, 120, 130}, 200, 6) == 3 && FlowLines({500}, 300, 6) == 1 && FlowLines({}, 300, 6) == 0);
    CHECK(LeagueSideBySide(650.0f, 1.0f) && !LeagueSideBySide(560.0f, 1.0f) && LeagueSideBySide(1350.0f, 2.25f));
    CHECK(kLeagueTableShare > 0.69f && kLeagueTableShare < 0.71f);
    CHECK(IntegrityToneOf("verified") == IntegrityTone::kClean && IntegrityToneOf("modified") == IntegrityTone::kIneligible);
    CHECK(IntegrityToneOf("unknown") == IntegrityTone::kUnknown && IntegrityToneOf("none") == IntegrityTone::kUnknown);
}

} // namespace

int main() {
    Boards();
    Requests();
    Replies();
    Time();
    Country();
    ArkShip();
    OwnRanking();
    Leagues();
    Countdown();
    Standings();
    Formatting();
    Cache();
    RefreshStatus();
    Presentation();
    std::printf("%s (%d checks, %d failures)\n", g_failures ? "FAILED" : "rankings tests OK", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
