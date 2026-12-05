// The Rankings page's data: the original Country, Ark Ship, Invasion and League requests of the UNX service (docs/UNX.md)
// as the lobby Worker answers them, parsed into plain rows, plus the request cache. No ImGui here.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "net/json.h"

namespace aln::rankings {

enum class Tab { kCountry, kArkShip, kInvasion, kLeagues, kMyRecords };
inline constexpr Tab kTabs[] = {Tab::kCountry, Tab::kArkShip, Tab::kInvasion, Tab::kLeagues, Tab::kMyRecords};
const char* TabLabel(Tab tab);

// The Leaderboard screen's 14 boards: 0..5 Ark Ship normal, 6..11 Ark Ship hardcore, 12 and 13 Invasion.
inline constexpr int kBoardCount = 14;
inline constexpr int kArkShipTypes = 6;
inline constexpr int kInvasionTypes = 2;
inline constexpr int kFirstInvasionBoard = 12;
const char* ArkShipTypeLabel(int type);
const char* InvasionTypeLabel(int type);
int ArkShipBoard(int type, bool hardcore);
int InvasionBoard(int type);
struct BoardInfo {
    bool invasion = false;
    bool hardcore = false;
    int type = 0;
};
std::optional<BoardInfo> DescribeBoard(int board);
std::string BoardName(int board);

inline constexpr int kPageSize = 20;
int PageCount(int64_t total);
int PageOfIndex(int64_t index);

// Bodies and cache keys of the lobby operations the page makes. Every ranking read is the game's own UNX request.
net::Json UnxBody(const char* request);
net::Json RangeBody(int board, int page, bool friends);
net::Json OwnBody(int board, bool friends);
inline constexpr char kUnxOp[] = "unx.request";
inline constexpr char kMeOp[] = "rankings.me";
inline constexpr char kCountryKey[] = "country";
inline constexpr char kLeagueKey[] = "league";
inline constexpr char kMeKey[] = "me";
std::string RangeKey(int board, int page, bool friends);
std::string OwnKey(int board, bool friends);

// How the Worker answered a unx.request: the lobby's code, then the request's own status. `limited` carries its wait.
struct UnxReply {
    bool ok = false;
    std::string code;
    int64_t retry_ms = 0;
};
UnxReply ClassifyUnx(std::string_view lobby_code, const net::Json& body);
// The request's result object, null when the answer was not a successful one.
const net::Json* UnxResult(const net::Json& body);

std::optional<int64_t> ParseUtcMs(std::string_view rfc3339);

struct CountryRow {
    int rank = 0;
    std::string code;
    std::string name;
    int64_t average_xp = 0;
    double ratio = 0;
    int64_t aliens_killed = 0;
};
struct CountryReport {
    int64_t created_ms = 0;
    std::vector<CountryRow> rows;
    const CountryRow* Find(std::string_view code) const;
};
std::optional<CountryReport> ParseCountryReport(const net::Json& result);

struct ScoreRow {
    int64_t index = 0;
    int rank = 0;
    std::string name;
    int64_t score = 0;
    int64_t time_ms = 0;
};
struct RankPage {
    int64_t total = 0;
    std::vector<ScoreRow> rows;
};
std::optional<RankPage> ParseRankPage(const net::Json& result);

struct OwnRank {
    int64_t entry_count = 0;
    int64_t own_index = -1;
    bool ranked = false;
    int rank = 0;
    std::string name;
    int64_t score = 0;
    int64_t time_ms = 0;
};
std::optional<OwnRank> ParseOwnRank(const net::Json& result);
// The rank shown for the selected scope: the board's rank, or the place among friends when Friends Only is on.
int DisplayRank(const OwnRank& own, bool friends);

enum class Zone { kPromote, kRemain, kDemote };
const char* ZoneLabel(Zone zone);
struct LeagueMember {
    int rank = 0;
    int64_t id = 0;
    std::string name;
    std::string country;
    int64_t score = 0;
    Zone zone = Zone::kRemain;
};
struct League {
    int64_t id = 0;
    int tier = 0;
    int64_t starts_ms = 0;
    int64_t ends_ms = 0;
    std::vector<LeagueMember> members;
};
struct LeagueState {
    std::optional<League> current;
    size_t concluded = 0;
};
std::optional<LeagueState> ParseLeague(const net::Json& result);
// The 16-bit region the game builds from a country (first character low): "" for 0.
std::string CountryFromRegion(int64_t region);
// The game names its nine tiers "TIER0" to "TIER8"; no division names exist in the client.
constexpr int kLeagueTiers = 9;
// The game's own name of a league tier (its English localization of that build), or "" for a build without names.
std::string LeagueTierName(const std::string& build, int tier);
// The name, or "Tier N" when the build has none.
std::string TierLabel(int tier, const std::string& build = {});
std::string TierTitle(int tier, const std::string& build = {});

// The Worker's clock at the moment the launcher's monotonic clock read `local_s`.
struct ServerClock {
    int64_t server_ms = 0;
    double local_s = 0;
    bool known = false;
    int64_t NowMs(double local_now_s) const;
};
int64_t RemainingMs(int64_t end_ms, const ServerClock& clock, double local_now_s);
std::string FormatRemaining(int64_t remaining_ms);

// What `rankings.me` says about the account's own eligibility; the character is never named.
struct Standing {
    bool known = false;
    bool participating = false;
    bool counted = false;
    std::string integrity; // verified, unknown, modified or none
    std::string country;
    int64_t player_id = 0;
};
std::optional<Standing> ParseStanding(const net::Json& body);
struct IntegrityText {
    const char* label;
    const char* detail;
};
IntegrityText DescribeIntegrity(std::string_view state);

enum class Medal { kNone, kGold, kSilver, kBronze };
Medal MedalOf(int rank);

// How the page's compact controls adapt to the width they get (`scale` is the launcher's DPI scale).
int CardColumns(float width, float scale, int wanted);
// The number of lines that `widths` take side by side in `available`, each wrapping to a new line when it does not fit.
int FlowLines(const std::vector<float>& widths, float available, float gap);
// The league standings sit beside the ladder (70 / 30) from this content width on, and above it below.
bool LeagueSideBySide(float width, float scale);
inline constexpr float kLeagueTableShare = 0.7f;

// A character's integrity as the page tones it: verified is clean, modified can never rank, the rest is unknown.
enum class IntegrityTone { kClean, kIneligible, kUnknown };
IntegrityTone IntegrityToneOf(std::string_view state);

std::string FormatDate(int64_t unix_ms);
std::string FormatNumber(int64_t value);
std::string Ellipsize(std::string_view text, size_t max_chars);

// Answers kept by request key. One request is in flight at a time, so fast tab and filter changes queue nothing: the page
// asks for whatever it shows once the slot is free, and an answer only ever fills its own key, so a late answer for an
// earlier tab or filter can never show on the current one. A request without an answer fails after kTimeoutSeconds.
class AnswerCache {
public:
    static constexpr double kTtlSeconds = 60.0;
    static constexpr double kTimeoutSeconds = 15.0;
    static constexpr double kRetrySeconds = 10.0;
    static constexpr double kManualGapSeconds = 3.0;
    static constexpr size_t kMaxKeys = 64;

    enum class Failure { kNone, kTransient, kLimited, kRefused, kUnsupported };
    struct Entry {
        std::optional<net::Json> body;
        std::string error;
        Failure failure = Failure::kNone;
        double fetched_at = -1e9, started_at = -1e9, retry_at = -1e9;
        int retries = 0;
        bool loading = false;
    };
    static Failure Classify(const std::string& code);

    bool Due(const std::string& key, double now) const;
    bool Busy() const { return in_flight_ != nullptr; }
    void Begin(const std::string& key, double now);
    void Answer(const std::string& key, const net::Json& body, double now);
    void Fail(const std::string& key, const std::string& code, double now, int64_t retry_ms = 0);
    void Expire(double now);
    void Retry(const std::string& key);
    // Every key is due again, unless one was refreshed a moment ago.
    bool Refresh(double now);
    // The Refresh button: the same, and the page says Updating until every key it shows has its answer.
    bool RefreshByUser(double now);
    // Nothing the page shows is due or in flight: a refresh the player asked for is over.
    void Settle() { by_user_ = false; }
    // What the header says: only a refresh the player asked for, or the first load, reads as Updating. Background reads
    // of answers already shown keep "Updated ..." so the header never alternates between the two.
    bool Updating() const { return by_user_ || (Busy() && !last_success_); }
    // One answered key is read again the next time it is wanted.
    void MarkStale(const std::string& key);
    const Entry* Find(const std::string& key) const;
    void Clear();
    // Counts the clears: an answer to a request sent before the last one belongs to another link or account.
    uint64_t generation() const { return generation_; }
    std::optional<double> last_success() const { return last_success_; }

private:
    void Trim();
    std::map<std::string, Entry> entries_;
    const std::string* in_flight_ = nullptr;
    std::optional<double> last_success_;
    double refreshed_at_ = -1e9;
    uint64_t generation_ = 0;
    bool by_user_ = false;
};

} // namespace aln::rankings
