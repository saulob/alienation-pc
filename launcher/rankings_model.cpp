#include "rankings_model.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>

#include "net/countries.h"
#include "unx/league_score.h"

namespace aln::rankings {
namespace {

constexpr const char* kArkShipTypeLabels[kArkShipTypes] = {"1 Bio-specialist", "1 Tank", "1 Saboteur",
                                                           "2 Players",        "3 Players", "4 Players"};
constexpr const char* kInvasionTypeLabels[kInvasionTypes] = {"Invasion", "Defense"};

int64_t Words(const net::Json& high, const net::Json& low) {
    return int64_t((uint64_t(high.as_int()) << 32) | (uint64_t(low.as_int()) & 0xffffffffull));
}

bool Digits(std::string_view text, size_t at, size_t count, int& out) {
    if (at + count > text.size()) return false;
    int value = 0;
    for (size_t i = 0; i < count; ++i) {
        const char c = text[at + i];
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
    }
    out = value;
    return true;
}

int64_t DaysFromCivil(int64_t y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

} // namespace

const char* TabLabel(Tab tab) {
    switch (tab) {
    case Tab::kCountry: return "Country";
    case Tab::kArkShip: return "Ark Ship";
    case Tab::kInvasion: return "Invasion";
    case Tab::kLeagues: return "Leagues";
    case Tab::kMyRecords: return "My Records";
    }
    return "";
}

const char* ArkShipTypeLabel(int type) { return type >= 0 && type < kArkShipTypes ? kArkShipTypeLabels[type] : ""; }

const char* InvasionTypeLabel(int type) { return type >= 0 && type < kInvasionTypes ? kInvasionTypeLabels[type] : ""; }

int ArkShipBoard(int type, bool hardcore) {
    return type >= 0 && type < kArkShipTypes ? type + (hardcore ? kArkShipTypes : 0) : -1;
}

int InvasionBoard(int type) { return type >= 0 && type < kInvasionTypes ? kFirstInvasionBoard + type : -1; }

std::optional<BoardInfo> DescribeBoard(int board) {
    if (board < 0 || board >= kBoardCount) return std::nullopt;
    if (board >= kFirstInvasionBoard) return BoardInfo{true, false, board - kFirstInvasionBoard};
    return BoardInfo{false, board >= kArkShipTypes, board % kArkShipTypes};
}

std::string BoardName(int board) {
    const std::optional<BoardInfo> info = DescribeBoard(board);
    if (!info) return {};
    if (info->invasion) return std::string("Invasion \xC2\xB7 ") + InvasionTypeLabel(info->type);
    return std::string("Ark Ship \xC2\xB7 ") + ArkShipTypeLabel(info->type) + " \xC2\xB7 " +
           (info->hardcore ? "Hardcore" : "Normal");
}

int PageCount(int64_t total) { return total <= 0 ? 1 : int((total + kPageSize - 1) / kPageSize); }

int PageOfIndex(int64_t index) { return index < 0 ? 0 : int(index / kPageSize); }

net::Json UnxBody(const char* request) {
    net::Json body = net::Json::Object();
    body.set("req", request);
    return body;
}

net::Json RangeBody(int board, int page, bool friends) {
    net::Json body = UnxBody("score.range");
    body.set("board", board);
    body.set("start", int64_t(std::max(page, 0)) * kPageSize);
    body.set("count", kPageSize);
    body.set("friends", friends);
    return body;
}

net::Json OwnBody(int board, bool friends) {
    net::Json body = UnxBody("score.board");
    body.set("board", board);
    body.set("friends", friends);
    return body;
}

std::string RangeKey(int board, int page, bool friends) {
    return "range:" + std::to_string(board) + ":" + (friends ? "f" : "a") + ":" + std::to_string(page);
}

std::string OwnKey(int board, bool friends) { return "own:" + std::to_string(board) + ":" + (friends ? "f" : "a"); }

UnxReply ClassifyUnx(std::string_view lobby_code, const net::Json& body) {
    UnxReply reply;
    if (lobby_code != "ok") {
        reply.code = std::string(lobby_code);
        return reply;
    }
    if (body["status"].as_string() == "ok") {
        reply.ok = true;
        reply.code = "ok";
    } else if (body["limited"].as_bool()) {
        reply.code = "limit";
        reply.retry_ms = body["retry_ms"].as_int();
    } else {
        reply.code = "bad_request";
    }
    return reply;
}

const net::Json* UnxResult(const net::Json& body) {
    if (body["status"].as_string() != "ok" || !body["result"].is_object()) return nullptr;
    return &body["result"];
}

std::optional<int64_t> ParseUtcMs(std::string_view text) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (text.size() < 20 || !Digits(text, 0, 4, year) || text[4] != '-' || !Digits(text, 5, 2, month) || text[7] != '-' ||
        !Digits(text, 8, 2, day) || (text[10] != 'T' && text[10] != ' ') || !Digits(text, 11, 2, hour) || text[13] != ':' ||
        !Digits(text, 14, 2, minute) || text[16] != ':' || !Digits(text, 17, 2, second)) {
        return std::nullopt;
    }
    size_t at = 19;
    int64_t millis = 0;
    if (at < text.size() && text[at] == '.') {
        int scale = 100;
        for (++at; at < text.size() && std::isdigit(static_cast<unsigned char>(text[at])); ++at) {
            millis += (text[at] - '0') * scale;
            scale /= 10;
        }
    }
    if (at + 1 != text.size() || text[at] != 'Z') return std::nullopt;
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) return std::nullopt;
    const int64_t days = DaysFromCivil(year, month, day);
    return ((days * 24 + hour) * 60 + minute) * 60000 + second * 1000 + millis;
}

const CountryRow* CountryReport::Find(std::string_view code) const {
    for (const CountryRow& row : rows)
        if (row.code == code) return &row;
    return nullptr;
}

std::optional<CountryReport> ParseCountryReport(const net::Json& result) {
    const net::Json& current = result["current_stats"];
    if (!current.is_object() || !current["stats"].is_array()) return std::nullopt;
    CountryReport report;
    if (const std::optional<int64_t> created = ParseUtcMs(current["created_at"].as_string())) report.created_ms = *created;
    for (const net::Json& stat : current["stats"].items()) {
        if (!stat.is_object() || !stat["country"].is_string() || !stat["score_ratio"].is_number()) return std::nullopt;
        CountryRow row;
        row.code = net::normalize_country(stat["country"].as_string());
        if (row.code.empty()) return std::nullopt;
        row.name = row.code;
        for (const net::Country& country : net::map_countries())
            if (row.code == country.code) row.name = country.name;
        if (row.name == row.code) std::transform(row.name.begin(), row.name.end(), row.name.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        row.average_xp = Words(stat["score_high_bits"], stat["score_low_bits"]);
        row.ratio = stat["score_ratio"].as_double();
        row.aliens_killed = Words(stat["total_aliens_killed_high_bits"], stat["total_aliens_killed_low_bits"]);
        report.rows.push_back(std::move(row));
    }
    std::stable_sort(report.rows.begin(), report.rows.end(), [](const CountryRow& a, const CountryRow& b) {
        return a.ratio != b.ratio ? a.ratio > b.ratio : a.code < b.code;
    });
    int rank = 0;
    for (CountryRow& row : report.rows) row.rank = ++rank;
    return report;
}

std::optional<RankPage> ParseRankPage(const net::Json& result) {
    if (!result["entries"].is_array() || !result["total"].is_number()) return std::nullopt;
    RankPage page;
    page.total = result["total"].as_int();
    for (const net::Json& entry : result["entries"].items()) {
        if (!entry.is_object() || !entry["name"].is_string() || !entry["score"].is_number() || !entry["rank"].is_number() ||
            !entry["index"].is_number()) {
            return std::nullopt;
        }
        ScoreRow row;
        row.index = entry["index"].as_int();
        row.rank = int(entry["rank"].as_int());
        row.name = entry["name"].as_string();
        row.score = entry["score"].as_int();
        row.time_ms = entry["time"].as_int();
        page.rows.push_back(std::move(row));
    }
    return page;
}

std::optional<OwnRank> ParseOwnRank(const net::Json& result) {
    if (!result.is_object() || !result["entry_count"].is_number()) return std::nullopt;
    OwnRank own;
    own.entry_count = result["entry_count"].as_int();
    own.own_index = result["own_index"].is_number() ? result["own_index"].as_int() : -1;
    const net::Json& mine = result["own"];
    if (mine.is_object()) {
        if (!mine["rank"].is_number() || !mine["score"].is_number()) return std::nullopt;
        own.ranked = true;
        own.rank = int(mine["rank"].as_int());
        own.name = mine["name"].as_string();
        own.score = mine["score"].as_int();
        own.time_ms = mine["time"].as_int();
    }
    return own;
}

int DisplayRank(const OwnRank& own, bool friends) {
    if (!own.ranked) return 0;
    return friends && own.own_index >= 0 ? int(own.own_index) + 1 : own.rank;
}

const char* ZoneLabel(Zone zone) {
    switch (zone) {
    case Zone::kPromote: return "Promotion";
    case Zone::kRemain: return "Staying";
    case Zone::kDemote: return "Relegation";
    }
    return "";
}

std::string CountryFromRegion(int64_t region) {
    if (region <= 0 || region > 0xffff) return {};
    const char text[3] = {char(region & 0xff), char((region >> 8) & 0xff), 0};
    return net::normalize_country(text);
}

std::string LeagueTierName(const std::string& build, int tier) {
    static constexpr const char* kBronzeToElite[kLeagueTiers] = {"Bronze", "Silver", "Gold", "Platinum", "Diamond",
                                                                 "Warrior", "Expert", "Master", "Elite"};
    static constexpr const char* kRecruitToElite[kLeagueTiers] = {"Recruit", "Trainee", "Grunt", "Fighter", "Soldier",
                                                                  "Warrior", "Expert", "Master", "Elite"};
    if (tier < 0 || tier >= kLeagueTiers) return {};
    if (build == "CUSA00062-1.06" || build == "CUSA00062-1.00") return kBronzeToElite[tier];
    if (build == "CUSA04430-1.00") return kRecruitToElite[tier];
    return {};
}

std::string TierLabel(int tier, const std::string& build) {
    const std::string name = LeagueTierName(build, tier);
    return name.empty() ? "Tier " + std::to_string(std::max(tier, 0)) : name;
}

std::string TierTitle(int tier, const std::string& build) {
    const std::string name = LeagueTierName(build, tier);
    return name.empty() ? "Tier " + std::to_string(std::max(tier, 0)) : name + " League";
}

std::optional<LeagueState> ParseLeague(const net::Json& result) {
    if (!result.is_object() || !result["concluded"].is_array()) return std::nullopt;
    LeagueState state;
    state.concluded = result["concluded"].size();
    const net::Json& current = result["current"];
    if (current.is_null()) return state;
    if (!current.is_object() || !current["tier_index"].is_number()) return std::nullopt;
    League league;
    league.id = current["id"].as_int();
    league.tier = int(current["tier_index"].as_int());
    league.starts_ms = ParseUtcMs(current["starts_at"].as_string()).value_or(0);
    const std::optional<int64_t> ends = ParseUtcMs(current["end_time"].as_string());
    if (!ends) return std::nullopt;
    league.ends_ms = *ends;
    const struct {
        const char* key;
        Zone zone;
    } zones[] = {{"members_promote", Zone::kPromote}, {"members_remain", Zone::kRemain}, {"members_demote", Zone::kDemote}};
    int rank = 0;
    for (const auto& zone : zones) {
        const net::Json& list = current[zone.key];
        if (!list.is_array()) return std::nullopt;
        for (const net::Json& member : list.items()) {
            if (!member.is_object() || !member["score"].is_number()) return std::nullopt;
            LeagueMember row;
            row.rank = ++rank;
            row.id = member["id"].as_int();
            row.name = member["user_id"].as_string();
            row.country = CountryFromRegion(member["country"].as_int());
            row.score = unx::read_league_score(member).xp;
            row.zone = zone.zone;
            league.members.push_back(std::move(row));
        }
    }
    state.current = std::move(league);
    return state;
}

int64_t ServerClock::NowMs(double local_now_s) const {
    return server_ms + int64_t(std::llround(std::max(0.0, local_now_s - local_s) * 1000.0));
}

int64_t RemainingMs(int64_t end_ms, const ServerClock& clock, double local_now_s) {
    return clock.known ? end_ms - clock.NowMs(local_now_s) : 0;
}

std::string FormatRemaining(int64_t remaining_ms) {
    if (remaining_ms <= 0) return "Round ended";
    const int64_t seconds = (remaining_ms + 999) / 1000;
    const int64_t days = seconds / 86400, hours = seconds / 3600 % 24, minutes = seconds / 60 % 60, rest = seconds % 60;
    char text[48];
    if (days > 0) std::snprintf(text, sizeof(text), "%lldd %lldh %02lldm", (long long)days, (long long)hours, (long long)minutes);
    else if (hours > 0) std::snprintf(text, sizeof(text), "%lldh %02lldm %02llds", (long long)hours, (long long)minutes, (long long)rest);
    else std::snprintf(text, sizeof(text), "%lldm %02llds", (long long)minutes, (long long)rest);
    return text;
}

std::optional<Standing> ParseStanding(const net::Json& body) {
    if (!body.is_object() || !body.has("known") || !body.has("participating") || !body.has("counted") ||
        !body["integrity"].is_string()) {
        return std::nullopt;
    }
    Standing standing;
    standing.known = body["known"].as_bool();
    standing.participating = body["participating"].as_bool();
    standing.counted = body["counted"].as_bool();
    standing.integrity = body["integrity"].as_string();
    standing.country = body["country"].as_string();
    standing.player_id = body["player_id"].as_int();
    return standing;
}

IntegrityText DescribeIntegrity(std::string_view state) {
    if (state == "verified") return {"Verified", "The game saw this character created, so its results can rank."};
    if (state == "unknown") {
        return {"Not verified", "This PC did not see the character created, so its results are saved but never ranked."};
    }
    if (state == "modified") return {"Modified", "A cheat or an editor touched this character, so its results never rank."};
    return {"No character yet", "Start the game online once so the service learns your character."};
}

std::string FormatDate(int64_t unix_ms) {
    if (unix_ms <= 0) return "--";
    const std::time_t seconds = std::time_t(unix_ms / 1000);
    std::tm utc{};
#ifdef _WIN32
    if (gmtime_s(&utc, &seconds) != 0) return "--";
#else
    if (!gmtime_r(&seconds, &utc)) return "--";
#endif
    char text[16];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02d", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday);
    return text;
}

std::string FormatNumber(int64_t value) {
    const bool negative = value < 0;
    const uint64_t magnitude = negative ? uint64_t(0) - uint64_t(value) : uint64_t(value);
    std::string digits = std::to_string(magnitude);
    for (int at = int(digits.size()) - 3; at > 0; at -= 3) digits.insert(size_t(at), ",");
    return negative ? "-" + digits : digits;
}

Medal MedalOf(int rank) {
    switch (rank) {
    case 1: return Medal::kGold;
    case 2: return Medal::kSilver;
    case 3: return Medal::kBronze;
    default: return Medal::kNone;
    }
}

int CardColumns(float width, float scale, int wanted) {
    return std::max(1, std::min(wanted, width < 520.0f * scale ? 2 : wanted));
}

int FlowLines(const std::vector<float>& widths, float available, float gap) {
    int lines = 0;
    float used = 0;
    for (const float raw : widths) {
        const float width = std::min(raw, available);
        if (lines > 0 && used + gap + width <= available + 0.5f) {
            used += gap + width;
        } else {
            ++lines;
            used = width;
        }
    }
    return lines;
}

bool LeagueSideBySide(float width, float scale) { return width >= 600.0f * scale; }

IntegrityTone IntegrityToneOf(std::string_view state) {
    if (state == "verified") return IntegrityTone::kClean;
    if (state == "modified") return IntegrityTone::kIneligible;
    return IntegrityTone::kUnknown;
}

std::string Ellipsize(std::string_view text, size_t max_chars) {
    std::vector<size_t> starts;
    for (size_t i = 0; i < text.size();) {
        starts.push_back(i);
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        const size_t length = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
        i += std::min(length, text.size() - i);
    }
    if (starts.size() <= max_chars) return std::string(text);
    const size_t keep = max_chars > 3 ? max_chars - 3 : 0;
    return std::string(text.substr(0, starts[keep])) + "...";
}

AnswerCache::Failure AnswerCache::Classify(const std::string& code) {
    if (code == "limit") return Failure::kLimited;
    if (code == "bad_request" || code == "no_session") return Failure::kRefused;
    if (code == "unsupported") return Failure::kUnsupported;
    return Failure::kTransient;
}

bool AnswerCache::Due(const std::string& key, double now) const {
    const auto it = entries_.find(key);
    if (it == entries_.end()) return true;
    const Entry& e = it->second;
    if (e.loading) return false;
    if (!e.error.empty()) return now >= e.retry_at;
    return !e.body || now - e.fetched_at >= kTtlSeconds || e.fetched_at < refreshed_at_;
}

void AnswerCache::Begin(const std::string& key, double now) {
    const auto [it, created] = entries_.try_emplace(key);
    it->second.loading = true;
    it->second.started_at = now;
    in_flight_ = &it->first;
    Trim();
}

void AnswerCache::Answer(const std::string& key, const net::Json& body, double now) {
    Entry& e = entries_[key];
    e.body = body;
    e.error.clear();
    e.failure = Failure::kNone;
    e.retries = 0;
    e.fetched_at = now;
    e.loading = false;
    if (in_flight_ && *in_flight_ == key) in_flight_ = nullptr;
    last_success_ = now;
    Trim();
}

void AnswerCache::Fail(const std::string& key, const std::string& code, double now, int64_t retry_ms) {
    Entry& e = entries_[key];
    if (!e.loading && !e.error.empty()) return;
    e.error = code.empty() ? "unavailable" : code;
    e.failure = Classify(e.error);
    e.loading = false;
    if (in_flight_ && *in_flight_ == key) in_flight_ = nullptr;
    switch (e.failure) {
    case Failure::kLimited: e.retry_at = now + std::max(1.0, double(retry_ms) / 1000.0); break;
    case Failure::kTransient: e.retry_at = e.retries++ == 0 ? now + kRetrySeconds : 1e18; break;
    default: e.retry_at = 1e18; break;
    }
}

void AnswerCache::Expire(double now) {
    if (!in_flight_) return;
    const std::string key = *in_flight_;
    const Entry& e = entries_.at(key);
    if (e.loading && now - e.started_at >= kTimeoutSeconds) Fail(key, "timeout", now);
}

void AnswerCache::Retry(const std::string& key) {
    if (const auto it = entries_.find(key); it != entries_.end() && !it->second.loading) {
        it->second.error.clear();
        it->second.failure = Failure::kNone;
        it->second.retries = 0;
        it->second.retry_at = -1e9;
    }
}

bool AnswerCache::Refresh(double now) {
    if (now - refreshed_at_ < kManualGapSeconds) return false;
    refreshed_at_ = now;
    for (auto& [key, e] : entries_) {
        if (e.failure == Failure::kLimited) continue;
        e.error.clear();
        e.failure = Failure::kNone;
        e.retries = 0;
        e.retry_at = -1e9;
    }
    return true;
}

bool AnswerCache::RefreshByUser(double now) {
    if (!Refresh(now)) return false;
    by_user_ = true;
    return true;
}

void AnswerCache::MarkStale(const std::string& key) {
    if (const auto it = entries_.find(key); it != entries_.end() && !it->second.loading) it->second.fetched_at = -1e9;
}

const AnswerCache::Entry* AnswerCache::Find(const std::string& key) const {
    const auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : &it->second;
}

void AnswerCache::Clear() {
    ++generation_;
    entries_.clear();
    in_flight_ = nullptr;
    last_success_.reset();
    refreshed_at_ = -1e9;
    by_user_ = false;
}

void AnswerCache::Trim() {
    while (entries_.size() > kMaxKeys) {
        auto oldest = entries_.end();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->second.loading) continue;
            if (oldest == entries_.end() || it->second.fetched_at < oldest->second.fetched_at) oldest = it;
        }
        if (oldest == entries_.end()) return;
        entries_.erase(oldest);
    }
}

} // namespace aln::rankings
