// ALN-B2J5JN: a league's whole XP on its way to the screen. A loopback lobby running the Worker counts the missions of the
// report, the port's UNX connection and Router take the league to the game, and the League row of each prepared build's
// scripts and its own number formatting make the text and lay it out. Players and characters are synthetic; no picture is drawn.
//   aln-bugreports07-league-xp-tests      ALN_TEST_LOBBY=ws://127.0.0.1:<port>/ names the lobby (tools/test.ps1 starts one)
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>

#include "unx_player.h" // before windows.h

#include "league_formatter.h"
#include "league_row_layout.h"
#include "mutant_switch.h"
#include "rankings_model.h"
#include "script_blocks.h"
#include "test_temp_dir.h"
#include "unx/league_score.h"

using namespace aln;
using b2j5jn::Formatter;
using b2j5jn::Number;

namespace {

constexpr int64_t kMost = INT32_MAX, kExact = (int64_t{1} << 53) - 1;
constexpr int64_t kReport[] = {4'973'592'691, 4'616'497'043, 4'332'612'883, 2'147'483'647};
constexpr int64_t kTotals[] = {0, 1, 9, 10, 99, 100, 999, 1000, 9999, 999'999, 1'000'000, 9'999'999, 10'000'000, 10'000'001, 16'777'215, 16'777'216,
    16'777'217, 999'999'999, 1'000'000'000, kMost - 2, kMost - 1, kMost, kMost + 1, kMost + 2, 3'000'000'000, 4'000'000'000, 4'294'967'294, 4'294'967'295,
    4'294'967'296, 4'294'967'297, 4'326'665'701, 4'332'612'883, 4'616'497'043, 4'973'592'691, 5'000'000'000, 9'999'999'999, 10'000'000'000,
    99'999'999'999, 100'000'000'000, 999'999'999'999, 1'000'000'000'000, 9'999'999'999'999, 10'000'000'000'000, 99'999'999'999'999, 100'000'000'000'000,
    999'999'999'999'999, 1'000'000'000'000'000, kExact - 1, kExact};
// The totals of a row on the screen: each length, and the widest digits.
constexpr int64_t kRowTotals[] = {0, 999, 1000, 999'999, 1'000'000, 999'999'999, 1'000'000'000, kMost, kMost + 1, 4'294'967'295, 4'294'967'296, 4'973'592'691,
    8'888'888'888, 9'999'999'999, 10'000'000'000, 99'999'999'999, 100'000'000'000, 999'999'999'999, 1'000'000'000'000, 9'999'999'999'999, 10'000'000'000'000,
    99'999'999'999'999, 100'000'000'000'000, 444'444'444'444'444, 999'999'999'999'999, 1'000'000'000'000'000, 4'444'444'444'444'444, 8'888'888'888'888'888, kExact};

// ---- the Workers a client can meet; the turns of server/lobby/test/bugreports07.test.js hold their answers ----

enum class Worker { Corrected, Previous, Released030 };
constexpr const char* WorkerNames[] = {"this Worker", "the one before it", "the one of 0.3.0"};
Worker g_worker = Worker::Corrected;
std::vector<std::unique_ptr<Formatter>> g_formatters; // of the three builds

net::Json RowOf(Worker worker, int64_t xp, int64_t id) {
    net::Json row = net::Json::Object();
    row.set("id", id);
    row.set("user_id", "Synthetic");
    row.set("country", 29282);
    row.set("score", std::min(xp, worker == Worker::Released030 ? int64_t{UINT32_MAX} : kMost));
    if (worker == Worker::Corrected && xp >= kMost) {
        row.set("score_high_bits", xp >> 32);
        row.set("score_low_bits", xp & UINT32_MAX);
    }
    return row;
}

net::Json AsAnswered(const net::Json& answer) {
    if (g_worker == Worker::Corrected) return answer;
    if (answer.is_array()) {
        net::Json out = net::Json::Array();
        for (const net::Json& item : answer.items()) out.push(AsAnswered(item));
        return out;
    }
    if (!answer.is_object()) return answer;
    const int64_t whole = answer.has("score_high_bits") ? answer["score_high_bits"].as_int() << 32 | answer["score_low_bits"].as_int() : 0;
    net::Json out = net::Json::Object();
    for (const auto& [name, value] : answer.members()) {
        if (name == "score_high_bits" || name == "score_low_bits") continue;
        out.set(name, name == "score" && whole ? RowOf(g_worker, whole, 0)["score"] : AsAnswered(value));
    }
    return out;
}

} // namespace

namespace aln::online {
bool lobby_call(const std::string& op, net::Json body, net::Json* reply, std::string* code, int) {
    const bool league = unx::answers_with_league(body["req"].as_string());
    std::optional<net::Json> answer = g_lobby->call(op, std::move(body), code);
    if (!answer) return false;
    *reply = league ? AsAnswered(*answer) : std::move(*answer);
    return true;
}
} // namespace aln::online

/// The text of a row's XP in the copy of league_score.cpp (bugreports07_mutants.cmake).
std::string MutatedText(int64_t xp) {
    if (MutantOn("text-stops-at-31-bits")) return std::to_string(std::min(xp, kMost));
    if (MutantOn("text-stops-at-32-bits")) return std::to_string(std::min(xp, int64_t{UINT32_MAX}));
    if (MutantOn("text-of-the-low-word")) return std::to_string(uint32_t(xp));
    if (MutantOn("text-of-a-signed-word")) return std::to_string(int32_t(uint32_t(xp)));
    if (MutantOn("text-of-a-float")) return std::to_string(int64_t(float(xp)));
    if (MutantOn("one-xp-lost")) return std::to_string(xp - 1);
    if (MutantOn("text-cut-short")) return std::to_string(xp).substr(0, 9);
    if (MutantOn("last-digit-lost")) return std::to_string(xp).substr(0, std::to_string(xp).size() - 1);
    if (MutantOn("first-digit-lost")) return std::to_string(xp).substr(1);
    if (MutantOn("ten-digits-at-most")) return std::to_string(xp).substr(0, 10);
    if (MutantOn("fifteen-digits-at-most")) return std::to_string(xp).substr(0, 15);
    if (MutantOn("launcher-and-game-part")) return std::to_string(xp ^ 1);
    if (MutantOn("text-with-an-exponent")) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.3e", double(xp));
        return text;
    }
    if (MutantOn("separators-in-the-text")) {
        std::string text = std::to_string(xp);
        for (std::ptrdiff_t at = std::ptrdiff_t(text.size()) - 3; at > 0; at -= 3) text.insert(size_t(at), ",");
        return text;
    }
    return std::to_string(xp);
}

/// The room of the XP and the size its text starts at, in the copy of league_row_script.c.
float MutatedRoom(float room) {
    if (MutantOn("room-of-the-name-taken")) return 0.45f;
    if (MutantOn("too-little-room")) return 0.2f;
    if (MutantOn("xp-over-the-flag") || MutantOn("xp-over-the-place")) return 3;
    return room;
}
void MutatedStart(uint8_t* scale) {
    float start = 1;
    if (MutantOn("small-numbers-grow")) start = 2;
    if (MutantOn("small-numbers-shrink")) start = 0.3f;
    if (MutantOn("xp-over-the-flag")) start = 1.85f;
    if (MutantOn("xp-over-the-place")) start = 2.1f;
    if (start != 1) std::memcpy(scale, &start, sizeof(start));
}

namespace {

// ---- the League row's own code ----

struct RowSite {
    const char* build;
    uint32_t row, counting; // where the row is made and where its number counts up read `score`
};
constexpr RowSite RowSites[] = {
    {"CUSA00062-1.06", 0x51ed26, 0x51e8d9}, {"CUSA00062-1.00", 0x6a4b3c, 0x6a46cf}, {"CUSA04430-1.00", 0x6b57ac, 0x6b533e}};
constexpr uint32_t kItem = 0x11c912b, kData = 0x349e4fe4, kScoreDelta = 0xdab43792;

class LeagueRow {
public:
    LeagueRow(const RowSite& site_, std::vector<uint8_t> block_, Formatter& game_) : site{site_}, block{std::move(block_)}, game{game_} {}

    /// The text of Item_Score of a new row, or of one that still counts `delta` up or down.
    std::string Show(const unx::Value& member, std::optional<Number> delta = std::nullopt) {
        const unx::Value* score = member.find(H("score"));
        if (score == nullptr) throw std::runtime_error("a row without a score");
        const bool text = score->tag == unx::Tag::kString;
        if (!text && score->tag != unx::Tag::kInt) throw std::runtime_error("a score that is no number");
        uint32_t pc = (delta ? site.counting : site.row) - 10;
        Expect(pc, 0x17, kItem);
        Expect(pc += 5, 0x11, kData);
        Expect(pc += 5, 0x11, H("score"));
        pc += 5;
        Number value = text ? Number{score->text} : Number{int32_t(uint32_t(score->integer))};
        if (delta) {
            Expect(pc, 0x17, kScoreDelta);
            Native(pc + 5, "longint_add");
            value = game.Add(value, *delta);
            pc = site.counting + 0x21;
        }
        Native(pc, "pretty_format_number");
        return game.Format(value);
    }

private:
    const uint8_t* Code(uint32_t pc) const { return &block.at(Get32(&block.at(0x14)) + pc); }
    void Expect(uint32_t pc, uint8_t op, uint32_t name) const {
        if (*Code(pc) != op || Get32(Code(pc) + 1) != name) throw std::runtime_error("other script code at " + std::to_string(pc));
    }
    void Native(uint32_t pc, std::string_view name) const {
        const uint8_t* code = Code(pc);
        const uint8_t* import = &block.at(Get32(&block.at(0x0c)) + 4u * (code[1] | uint32_t(code[2]) << 8));
        const uint32_t text = Get32(&block.at(Get32(&block.at(0x20)) + 8u * (import[0] | uint32_t(import[1]) << 8) + 4u));
        if (code[0] != 0x1f || name != reinterpret_cast<const char*>(&block.at(text))) throw std::runtime_error("no call of " + std::string{name});
    }

    const RowSite& site;
    std::vector<uint8_t> block;
    Formatter& game;
};

/// The languages of a build whose groups are parted by a dot instead of a thin space, and those that keep four digits together.
struct Languages {
    std::set<int> dots = {6, 8, 9, 14, 18}, four_together = {11, 12, 17};
};
Languages LanguagesOf(const std::string& build) {
    return build == "CUSA00062-1.00" ? Languages{{3, 4, 5, 10, 12}, {7, 8, 11, 15, 16}} : Languages{};
}

int WideLanguage(const std::string& build) {
    const std::set<int> dots = LanguagesOf(build).dots;
    int id = *dots.begin();
    while (dots.contains(id)) ++id;
    return id;
}

std::string Grouped(int64_t xp, bool dot = true) {
    std::string text = std::to_string(xp);
    for (std::ptrdiff_t at = std::ptrdiff_t(text.size()) - 3; at > 0; at -= 3) text.insert(size_t(at), dot ? "." : "\u2009");
    return text;
}
std::string Grouped(int64_t xp, const Languages& languages, int id) {
    if (xp > 999 && xp < 10'000 && languages.four_together.contains(id)) return std::to_string(xp);
    return Grouped(xp, languages.dots.contains(id));
}

// ---- a league on its way through the Router and the wire ----

unx::Value Wired(const unx::Value& value) {
    std::vector<uint8_t> bytes;
    if (!unx::marshal(value, bytes)) throw std::runtime_error("the answer does not fit a message");
    std::optional<unx::Value> read = unx::unmarshal(bytes.data(), bytes.size());
    if (!read) throw std::runtime_error("the game cannot read the answer");
    return std::move(*read);
}

unx::Value Routed(const std::string& request, const net::Json& league) {
    net::Json body = net::Json::Object();
    body.set("status", "ok");
    body.set("result", league);
    unx::Router router([&body](const net::Json&) { return unx::BackendReply{true, body}; });
    unx::Value message = unx::Value::Table(), data = unx::Value::Table();
    data.set(H("score"), unx::Value::Int(1));
    data.set(H("aliens_killed"), unx::Value::Int(1));
    message.set(H("req"), unx::Value::String(request));
    message.set(H("seq"), unx::Value::Int(1));
    message.set(H("data"), std::move(data));
    const std::optional<unx::Value> answer = router.handle(message);
    if (!answer || !answer->find(H("result"))) throw std::runtime_error("no answer to " + request);
    return Wired(*answer->find(H("result")));
}

/// As the Router of 0.3.0 hands the league over: nothing is known of the words.
unx::Value RoutedBy030(const net::Json& league) {
    unx::Value value;
    if (!unx::from_json(league, value)) throw std::runtime_error("0.3.0 refuses the answer");
    return Wired(value);
}

std::vector<unx::Value> Rows(const unx::Value& group) {
    std::vector<unx::Value> rows;
    for (const char* zone : {"members_promote", "members_remain", "members_demote"})
        if (const unx::Value* members = group.find(H(zone))) rows.insert(rows.end(), members->list.begin(), members->list.end());
    return rows;
}

net::Json GroupOf(const std::vector<net::Json>& rows) {
    net::Json group = net::Json::Object();
    group.set("id", 7);
    const char* const zones[] = {"members_promote", "members_remain", "members_demote"};
    for (size_t zone = 0; zone < 3; ++zone) {
        net::Json members = net::Json::Array();
        for (size_t i = zone; i < rows.size(); i += 3) members.push(rows[i]);
        group.set(zones[zone], std::move(members));
    }
    return group;
}

net::Json LeagueOf(const std::vector<net::Json>& rows) {
    net::Json league = net::Json::Object(), concluded = net::Json::Array();
    league.set("current", GroupOf(rows));
    concluded.push(GroupOf(rows));
    concluded.push(GroupOf({}));
    concluded.push(GroupOf(rows));
    league.set("concluded", std::move(concluded));
    return league;
}

std::string Say(const unx::Value& score) {
    return score.tag == unx::Tag::kString ? "'" + score.text + "'" : std::to_string(score.integer);
}

// ---- the properties ----

std::string TotalsReachTheScripts() {
    std::vector<net::Json> rows;
    for (const int64_t xp : kTotals) rows.push_back(RowOf(Worker::Corrected, xp, int64_t(rows.size()) + 1));
    for (const char* request : {"getCurrentLeagueGroupData", "joinLeague", "submitMissionEndStats"}) {
        const unx::Value league = Routed(request, LeagueOf(rows));
        std::vector<std::pair<std::string, const unx::Value*>> groups{{"the round", league.find(H("current"))}};
        for (const unx::Value& group : league.find(H("concluded"))->list) groups.emplace_back("an ended round", &group);
        if (groups.size() != 4) return "rounds are missing";
        for (const auto& [name, group] : groups) {
            const std::vector<unx::Value> read = Rows(*group);
            if (read.size() != (group == groups[2].second ? 0 : rows.size())) return name + " has " + std::to_string(read.size()) + " rows";
            for (const unx::Value& row : read) {
                const int64_t xp = kTotals[row.find(H("id"))->integer - 1];
                const unx::Value& score = *row.find(H("score"));
                const std::string where = std::string{request} + ", " + name + ": " + std::to_string(xp) + " XP is ";
                if (row.table.size() != 4) return where + "in a row of " + std::to_string(row.table.size()) + " fields";
                if (xp <= kMost ? score.tag != unx::Tag::kInt || score.integer != xp : score.tag != unx::Tag::kString || score.text != std::to_string(xp))
                    return where + Say(score);
            }
        }
    }
    return {};
}

struct Broken {
    const char* what;
    const char* row;
    int64_t xp;
    unx::LeagueScoreKind kind;
};
using Kind = unx::LeagueScoreKind;
constexpr Broken BrokenRows[] = {
    {"an older Worker's largest number", R"({"score":2147483647})", kMost, Kind::kCapped},
    {"the largest number of 0.3.0's Worker", R"({"score":4294967295})", UINT32_MAX, Kind::kCapped},
    {"a sum of 0.3.0's Worker", R"({"score":3000000000})", 3'000'000'000, Kind::kWhole},
    {"exactly the largest number", R"({"score":2147483647,"score_high_bits":0,"score_low_bits":2147483647})", kMost, Kind::kWhole},
    {"words of another score", R"({"score":2147483647,"score_high_bits":0,"score_low_bits":5})", kMost, Kind::kInvalid},
    {"words above a small score", R"({"score":900,"score_high_bits":1,"score_low_bits":0})", 900, Kind::kInvalid},
    {"no low word", R"({"score":2147483647,"score_high_bits":1})", kMost, Kind::kInvalid},
    {"no high word", R"({"score":2147483647,"score_low_bits":4000000000})", kMost, Kind::kInvalid},
    {"a sum above 53 bits", R"({"score":2147483647,"score_high_bits":2097152,"score_low_bits":0})", kMost, Kind::kInvalid},
    {"a high word of its own size", R"({"score":2147483647,"score_high_bits":4294967296,"score_low_bits":0})", kMost, Kind::kInvalid},
    {"a low word above 32 bits", R"({"score":2147483647,"score_high_bits":1,"score_low_bits":4294967296})", kMost, Kind::kInvalid},
    {"a negative word", R"({"score":2147483647,"score_high_bits":-1,"score_low_bits":0})", kMost, Kind::kInvalid},
    {"a negative low word", R"({"score":2147483647,"score_high_bits":1,"score_low_bits":-1})", kMost, Kind::kInvalid},
    {"a fraction", R"({"score":2147483647,"score_high_bits":1.5,"score_low_bits":0})", kMost, Kind::kInvalid},
    {"words as texts", R"({"score":2147483647,"score_high_bits":"1","score_low_bits":"678625395"})", kMost, Kind::kInvalid},
    {"an empty text", R"({"score":2147483647,"score_high_bits":"","score_low_bits":""})", kMost, Kind::kInvalid},
    {"nothing in the words", R"({"score":2147483647,"score_high_bits":null,"score_low_bits":null})", kMost, Kind::kInvalid},
};

std::string BrokenRowsStayAsSent() {
    for (const Broken& row : BrokenRows) {
        const std::optional<net::Json> json = net::Json::parse(row.row);
        if (!json) return std::string{"unreadable: "} + row.row;
        const unx::LeagueScore score = unx::read_league_score(*json);
        if (score.xp != row.xp || score.kind != row.kind)
            return std::string{row.what} + ": " + std::to_string(score.xp) + " XP, kind " + std::to_string(int(score.kind));
        const std::vector<unx::Value> rows = Rows(*Routed("getCurrentLeagueGroupData", LeagueOf({*json})).find(H("current")));
        const unx::Value* seen = rows.size() == 1 ? rows[0].find(H("score")) : nullptr;
        if (seen == nullptr || Say(*seen) != (row.xp > kMost ? "'" + std::to_string(row.xp) + "'" : std::to_string(row.xp)))
            return std::string{row.what} + ": the game reads " + (seen ? Say(*seen) : "nothing");
    }
    return {};
}

// ---- the text ----

struct Screen {
    std::string build;
    Formatter& game;
    LeagueRow row;
};

void TestTexts(Screen& screen) {
    const Languages languages = LanguagesOf(screen.build);
    size_t longest = 0;
    for (int language = 0; language < b2j5jn::Languages; ++language) {
        const CheckedInput input("language " + std::to_string(language));
        screen.game.Language(language);
        std::vector<net::Json> rows;
        for (const int64_t xp : kTotals) rows.push_back(RowOf(Worker::Corrected, xp, int64_t(rows.size()) + 1));
        for (const unx::Value& row : Rows(*Routed("getCurrentLeagueGroupData", LeagueOf(rows)).find(H("current")))) {
            const int64_t xp = kTotals[row.find(H("id"))->integer - 1];
            const std::string text = screen.row.Show(row);
            CHECK_SEEN(text == Grouped(xp, languages, language), std::to_string(xp) + " XP: " + text);
            longest = std::max(longest, size_t(std::count_if(text.begin(), text.end(), [](char c) { return (c & 0xc0) != 0x80; })));
        }
    }
    CHECK_SEEN(longest == 21, std::to_string(longest) + " characters");

    // the row counts from the last seen sum to the new one; the country row makes its XP of the same two words
    screen.game.Language(*LanguagesOf(screen.build).dots.begin());
    const unx::Value row = Rows(*Routed("getCurrentLeagueGroupData", LeagueOf({RowOf(Worker::Corrected, kReport[0], 1)})).find(H("current")))[0];
    for (const int32_t delta : {0, -1, -357'095'648, -2'147'483'647}) {
        const std::string text = screen.row.Show(row, Number{delta});
        CHECK_SEEN(text == Grouped(kReport[0] + delta), "counting from " + std::to_string(delta) + ": " + text);
    }
    CHECK(screen.row.Show(row, Number{std::to_string(-kReport[0])}) == "0");
    for (const int64_t xp : kTotals) {
        const std::string text = screen.game.Format(screen.game.Words(uint32_t(xp >> 32), uint32_t(xp)));
        CHECK_SEEN(text == Grouped(xp), "a country's " + std::to_string(xp) + " XP: " + text);
    }
}

// ---- the room for it ----

using b2j5jn::Row;
using b2j5jn::RowScreen;

std::vector<std::unique_ptr<RowScreen>> g_screens; // of the three builds, with the port's patches

constexpr const char* kNames[] = {"", "Al", "Synthetic", "Sixteen_Letters_", "WWWWWWWWWWWWWWWW", "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", "J\u00f3s\u00e9 \u00c5ngstr\u00f6m",
    "a name in words", "\u30a8\u30a4\u30ea\u30a2\u30f3\u30cf\u30f3\u30bf\u30fc", "\uc678\uacc4\uc778\uc0ac\ub0e5\uafbc", "\u5916\u661f\u4eba\u72e9\u730e\u8005", "-_x.[42]!"};
constexpr float kLeastScale = 0.45f; // a line of 13 pixels at 720p
constexpr const char* kSeparators[] = {"dots", "wide separators"};

Number NumberOf(int64_t xp) {
    return xp <= kMost ? Number{int32_t(xp)} : Number{std::to_string(xp)};
}

void Speak(RowScreen& screen, Formatter& game, bool wide) {
    game.Language(wide ? WideLanguage(screen.Build()) : *LanguagesOf(screen.Build()).dots.begin());
}

std::string Say(const Row& row) {
    char text[256];
    std::snprintf(text, sizeof(text), "%s (%.3f to %.3f, scale %.2f) and '%s' (%.3f to %.3f)", row.xp.text.c_str(), double(row.xp.Left()), double(row.xp.Right()),
                  double(row.xp.scale), row.name.text.c_str(), double(row.name.Left()), double(row.name.Right()));
    return text;
}

/// What a row's XP runs over, the farthest thing only, or nothing.
struct Over {
    int reach = 0;
    std::string what;
};
Over RunsOver(const RowScreen& screen, const Row& row) {
    constexpr float kRounding = 1e-4f;
    if (row.xp.Right() > screen.BoxOf("Item_Reward").left) return {4, "the XP is over the reward: " + Say(row)};
    if (row.xp.Left() < screen.BoxOf("Item_Pos").right) return {3, "the XP is over the place: " + Say(row)};
    if (row.xp.Left() < screen.BoxOf("Item_Flag").right) return {2, "the XP is over the flag: " + Say(row)};
    if (row.xp.Left() < row.name.Right() - kRounding) return {1, "the XP is over the name: " + Say(row)};
    return {};
}

/// The screens with the League patch alone, made anew from the game's own scripts.
std::string PatchScreens() {
    static std::map<std::string, std::vector<uint8_t>> originals;
    for (const std::unique_ptr<RowScreen>& screen : g_screens) {
        std::vector<uint8_t>& original = originals[screen->Build()];
        if (original.empty() && !LoadBlock(screen->Build(), original)) return std::string{"no script block of "} + screen->Build();
        std::vector<uint8_t> block = original;
        block.resize(original.size() + league_row_script_extra());
        const char* why = nullptr;
        if (league_row_script_patch(block.data(), original.size(), block.size(), screen->Build(), &why) == 0) return std::string{screen->Build()} + ": " + why;
        screen->Scripts(std::move(block));
    }
    return {};
}

/// The XP a row shows when it is made and once it stopped counting from another one, in every font of the game.
std::string RowsStayApart(bool wide) {
    if (std::string broken = PatchScreens(); !broken.empty()) return broken;
    static const int64_t from[] = {0, kMost};
    for (size_t build = 0; build < g_screens.size(); ++build) {
        RowScreen& screen = *g_screens[build];
        Speak(screen, *g_formatters[build], wide);
        for (const b2j5jn::GameFont& font : screen.Fonts()) {
            screen.Use(font);
            Over worst;
            const auto see = [&](const Row& row, const std::string& how) {
                if (Over over = RunsOver(screen, row); over.reach > worst.reach) worst = {over.reach, how + ": " + over.what};
            };
            for (const char* name : kNames) {
                for (const int64_t xp : kRowTotals) {
                    see(screen.Make(name, NumberOf(xp)), "a new row");
                    for (const int64_t before : from) {
                        if (before >= xp) continue;
                        screen.Make(name, NumberOf(before));
                        see(screen.Count({NumberOf((xp - before) / 2), NumberOf(xp - before - (xp - before) / 2)}), "counted up from " + std::to_string(before));
                    }
                }
            }
            if (worst.reach) return std::string{screen.Build()} + ", font " + std::to_string(font.offset) + ", " + kSeparators[wide] + ", " + worst.what;
        }
    }
    return {};
}
std::string RowsStayApartWithDots() { return RowsStayApart(false); }
std::string RowsStayApartWithWideSeparators() { return RowsStayApart(true); }

/// What `wrong` finds on a new row and on a counted one, in every font.
template <typename Wrong>
std::string SizesOf(const std::vector<int64_t>& totals, Wrong wrong) {
    if (std::string broken = PatchScreens(); !broken.empty()) return broken;
    for (size_t build = 0; build < g_screens.size(); ++build) {
        RowScreen& screen = *g_screens[build];
        for (const bool wide : {false, true}) {
            Speak(screen, *g_formatters[build], wide);
            for (const b2j5jn::GameFont& font : screen.Fonts()) {
                screen.Use(font);
                for (const int64_t xp : totals) {
                    const Row made = screen.Make("Synthetic", NumberOf(xp));
                    screen.Make("Synthetic", 0);
                    const Row counted = screen.Count({NumberOf(xp)});
                    for (const Row& row : {made, counted}) {
                        if (wrong(row.xp.scale, screen.Measure(row.xp.text, row.xp.box.line_height)))
                            return std::string{screen.Build()} + ", " + std::to_string(xp) + " XP is drawn at " + std::to_string(row.xp.scale);
                    }
                }
            }
        }
    }
    return {};
}
std::string FittingNumbersKeepTheirSize() {
    return SizesOf({std::begin(kRowTotals), std::end(kRowTotals)}, [](float scale, float whole) { return whole <= LEAGUE_ROW_XP_WIDTH ? scale != 1.0f : scale > 1.0f; });
}
std::string LargestNumbersStayLegible() {
    return SizesOf({kExact, 8'888'888'888'888'888}, [](float scale, float) { return scale < kLeastScale; });
}

/// Only the League screen of the build itself is changed, and a refused block stays as it was.
std::string OtherScriptsAreRefused() {
    for (const char* build : b2j5jn::Builds) {
        std::vector<uint8_t> original;
        if (!LoadBlock(build, original)) return std::string{"no script block of "} + build;
        const size_t size = original.size();
        original.resize(size + league_row_script_extra());
        const LeagueRowBuild* sites = league_row_script_build(build);
        const uint32_t code = Get32(&original[0x14]);
        const auto refused = [&](std::vector<uint8_t> block, size_t capacity, const char* as) {
            const std::vector<uint8_t> before = block;
            const char* why = nullptr;
            return league_row_script_patch(block.data(), size, capacity, as, &why) == 0 && why != nullptr && block == before;
        };
        for (const char* as : b2j5jn::Builds)
            if (as != std::string{build} && !refused(original, original.size(), as)) return std::string{build} + " is patched as " + as;
        for (const char* as : {"CUSA00062-1.05", "CUSA00063-1.00", ""})
            if (!refused(original, original.size(), as)) return std::string{build} + " is patched as the unknown build '" + as + "'";
        if (!refused(original, original.size() - 1, build)) return std::string{build} + ": patched without the room for it";
        for (const uint32_t at : {sites->count, sites->fit + 30, sites->new_name, sites->new_score}) {
            if (at == 0) continue;
            std::vector<uint8_t> changed = original;
            changed[code + at] ^= 1;
            if (!refused(changed, changed.size(), build)) return std::string{build} + ": patched over other code at " + std::to_string(at);
        }
        std::vector<uint8_t> patched = original;
        const char* why = nullptr;
        if (league_row_script_patch(patched.data(), size, patched.size(), build, &why) == 0) return std::string{build} + ": " + why;
        size_t changed = 0;
        for (size_t i = 0; i < size; ++i) changed += patched[i] != original[i];
        if (changed > (sites->new_name ? 15u : 5u)) return std::string{build} + ": " + std::to_string(changed) + " bytes of the game's own code changed";
        if (!refused(patched, patched.size(), build)) return std::string{build} + ": patched twice";
    }
    return {};
}

/// The launcher's Rankings page reads the same answer and shows the same digits.
std::string LauncherAndGameAgree() {
    std::vector<net::Json> rows;
    for (const int64_t xp : kTotals) rows.push_back(RowOf(Worker::Corrected, xp, int64_t(rows.size()) + 1));
    net::Json league = LeagueOf(rows), current = league["current"];
    current.set("tier_index", 0);
    current.set("end_time", "2026-12-07T00:00:00Z");
    league.set("current", std::move(current));
    const std::optional<rankings::LeagueState> launcher = rankings::ParseLeague(league);
    if (!launcher || !launcher->current || launcher->current->members.size() != rows.size()) return "the launcher reads no league";
    std::map<int64_t, std::string> shown;
    for (const rankings::LeagueMember& member : launcher->current->members) shown[member.id] = rankings::FormatNumber(member.score);
    const auto digits = [](const std::string& text) {
        std::string out;
        std::copy_if(text.begin(), text.end(), std::back_inserter(out), [](char c) { return (c >= '0' && c <= '9') || c == '-'; });
        return out;
    };
    const unx::Value routed = Routed("getCurrentLeagueGroupData", league);
    for (const unx::Value& row : Rows(*routed.find(H("current")))) {
        const unx::Value& score = *row.find(H("score"));
        const std::string game = g_formatters.at(0)->Format(score.tag == unx::Tag::kString ? Number{score.text} : Number{int32_t(score.integer)});
        const std::string& own = shown.at(row.find(H("id"))->integer);
        if (digits(game) != digits(own)) return "the launcher shows " + own + " and the game " + digits(game);
    }
    return {};
}

/// Ten players at once: one right edge, nobody over a name, and the same after every XP moved.
void TestTenPlayers(RowScreen& screen, Formatter& game) {
    Speak(screen, game, true);
    for (const b2j5jn::GameFont& font : screen.Fonts()) {
        screen.Use(font);
        const CheckedInput input(std::string{screen.Build()} + ", font " + std::to_string(font.offset));
        for (int player = 0; player < 10; ++player) {
            const int64_t xp = 98'765'432'101 * (player * player * 900 + 1) + player;
            const std::string name = kNames[size_t(player) % std::size(kNames)];
            for (const Row& row : {screen.Make(name, NumberOf(xp)), screen.Count({7, NumberOf(987'654'321)})}) {
                CHECK_SEEN(RunsOver(screen, row).reach == 0, RunsOver(screen, row).what);
                CHECK_SEEN(row.xp.Right() == screen.BoxOf("Item_Score").right && row.xp.box.from_right, Say(row));
            }
        }
    }
}

// The menus are laid out in half screen heights around the middle, whatever the resolution and the scale of the desktop. The
// closest texts are the largest XP beside the widest name.
void TestResolutions(RowScreen& screen, Formatter& game) {
    Speak(screen, game, true);
    constexpr int sizes[][2] = {{1280, 720}, {1280, 800}, {1920, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}, {5120, 1440}};
    float least = 1;
    for (const b2j5jn::GameFont& font : screen.Fonts()) {
        screen.Use(font);
        const Row row = screen.Make(kNames[5], NumberOf(kExact));
        least = std::min(least, row.xp.scale);
        for (const auto& [width, height] : sizes) {
            const auto pixel = [&](float x) { return float(width) * 0.5f + x * float(height) * 0.5f; };
            const std::string at = std::to_string(width) + "x" + std::to_string(height);
            CHECK_SEEN(pixel(row.name.Right()) < pixel(row.xp.Left()) + 0.1f, at + ": " + Say(row));
            CHECK_SEEN(pixel(screen.BoxOf("Item_Pos").left) >= 0 && pixel(row.xp.Right()) < float(width), at + ": a row leaves the picture");
            CHECK_SEEN(row.xp.box.line_height * row.xp.scale * float(height) * 0.5f >= 13.0f, at + ": the XP is too small to read");
        }
    }
    std::printf("%s: sixteen digits are drawn at %.2f of the size, a line of %.1f pixels at 720p and %.1f at 1080p\n", screen.Build(), double(least),
                double(least) * 0.08 * 360, double(least) * 0.08 * 540);
}

/// What the players of 0.3.0 saw: without the patch the XP runs into the name.
void TestOriginalRows() {
    for (int build = 0; build < 3; ++build) {
        RowScreen& screen = *g_screens[size_t(build)];
        std::vector<uint8_t> original;
        CHECK(LoadBlock(b2j5jn::Builds[build], original));
        screen.Scripts(std::move(original));
        Speak(screen, *g_formatters[size_t(build)], true);
        bool counted = false, made = false;
        for (const b2j5jn::GameFont& font : screen.Fonts()) {
            screen.Use(font);
            made |= RunsOver(screen, screen.Make(kNames[5], NumberOf(kExact))).reach > 0;
            const Row row = screen.Count({0});
            screen.Make(kNames[5], 0);
            const Row up = screen.Count({NumberOf(kExact)});
            const Over over = RunsOver(screen, up);
            if (over.reach && !counted) std::printf("%s without the patch: %s\n", screen.Build(), over.what.c_str());
            counted |= over.reach > 0;
            CHECK(row.xp.text == up.xp.text);
        }
        for (const b2j5jn::GameFont& font : screen.Fonts()) CHECK_SEEN(font.Has(0x2009) && font.Has('?') && font.Has('9'), "a font without the letters of a number");
        CHECK_SEEN(counted, "the game's own scripts keep the counted XP apart");
        CHECK_SEEN(made == (build == 1), "a new row of the game's own scripts");
    }
}

/// The scripts of CUSA00062 1.00 and CUSA04430 switch their League screens off themselves and the port switches them on;
/// 1.06 has no such switch.
void TestLeagueSwitch(const std::string& build, const std::vector<uint8_t>& block, bool patched) {
    const uint32_t code = Get32(&block.at(0x14)), size = Get32(&block.at(0x18)), enable_league = 0x59895bdd;
    int on = 0, off = 0, other = 0;
    for (uint32_t at = 3; at + 5 <= size; ++at) {
        const uint8_t* op = &block[code + at];
        if (*op != 0x14 || Get32(op + 1) != enable_league) continue;
        const uint8_t value = op[-2] == 0x0b && op[-1] == 0x01 ? op[-3] : op[-1];
        ++(value == 0x04 ? on : value == 0x03 ? off : other);
    }
    const int there = build == "CUSA00062-1.06" ? 0 : 1;
    CHECK_SEEN(other == 0 && on == (patched ? there : 0) && off == (patched ? 0 : there),
               std::to_string(on) + " times on, " + std::to_string(off) + " times off, " + std::to_string(other) + " otherwise");
}

// Each client with each Worker: the text of the report's four players.
void TestClientsAndWorkers(Screen& screen) {
    screen.game.Language(*LanguagesOf(screen.build).dots.begin());
    const char* const whole[] = {"4.973.592.691", "4.616.497.043", "4.332.612.883", "2.147.483.647"};
    for (const Worker worker : {Worker::Corrected, Worker::Previous, Worker::Released030}) {
        for (const bool released : {false, true}) {
            const CheckedInput input(std::string{released ? "the client of 0.3.0, " : "this client, "} + WorkerNames[int(worker)]);
            for (size_t i = 0; i < std::size(kReport); ++i) {
                const net::Json league = LeagueOf({RowOf(worker, kReport[i], 1)});
                const unx::Value got = released ? RoutedBy030(league) : Routed("getCurrentLeagueGroupData", league);
                const std::string text = screen.row.Show(Rows(*got.find(H("current")))[0]);
                std::string expected = whole[i];
                if (worker == Worker::Previous || released) expected = whole[3];
                if (worker == Worker::Released030 && i < 3) expected = released ? "-1" : "4.294.967.295"; // the scripts read 0xffffffff as -1
                CHECK_SEEN(text == expected, std::to_string(kReport[i]) + " XP: " + text);
            }
        }
    }
}

struct Property {
    const char* name;
    std::string (*check)();
};
constexpr Property Properties[] = {
    {"every total of every round reaches the scripts whole", TotalsReachTheScripts},
    {"what an older lobby or a broken row says is never made larger", BrokenRowsStayAsSent},
    {"the XP of a row stays clear of the name, the flag and the place", RowsStayApartWithDots},
    {"so it does with the widest separators", RowsStayApartWithWideSeparators},
    {"an XP that fits keeps its size", FittingNumbersKeepTheirSize},
    {"the largest XP stays legible", LargestNumbersStayLegible},
    {"only the League row of the build itself is changed", OtherScriptsAreRefused},
    {"the launcher and the game show the same XP", LauncherAndGameAgree},
};

struct Proof {
    const char* mutant;
    const char* build;
    const char* symptom;
    int property;
};
constexpr Proof Proofs[] = {
    {"numbers-only", "", "in a row of 6 fields", 0},
    {"text-stops-at-31-bits", "", "3000000000 XP is '2147483647'", 0},
    {"text-stops-at-32-bits", "", "4326665701 XP is '4294967295'", 0},
    {"text-of-the-low-word", "", "4326665701 XP is '31698405'", 0},
    {"text-of-a-signed-word", "", "XP is '-", 0},
    {"text-of-a-float", "", "4294967295 XP is '4294967296'", 0},
    {"one-xp-lost", "", "3000000000 XP is '2999999999'", 0},
    {"text-cut-short", "", "3000000000 XP is '300000000'", 0},
    {"text-with-an-exponent", "", "XP is '3.000e+09'", 0},
    {"separators-in-the-text", "", "XP is '3,000,000,000'", 0},
    {"small-scores-as-text", "", "0 XP is '0'", 0},
    {"words-stay-in-the-row", "", "in a row of 6 fields", 0},
    {"a-zone-left-out", "", "in a row of 6 fields", 0},
    {"ended-rounds-left-out", "", "an ended round", 0},
    {"mission-answer-left-out", "", "submitMissionEndStats, the round", 0},
    {"low-word-signed", "", "XP is 2147483647", 0},
    {"cap-called-exact", "", "an older Worker's largest number: 2147483647 XP, kind 0", 1},
    {"words-of-another-score", "", "words of another score: 5 XP", 1},
    {"one-word-is-enough", "", "no low word: 2147483647 XP, kind 1", 1},
    {"high-word-unlimited", "", "a sum above 53 bits: 9007199254740992 XP", 1},
    {"last-digit-lost", "", " XP is '300000000'", 0},
    {"first-digit-lost", "", "3000000000 XP is '000000000'", 0},
    {"ten-digits-at-most", "", "10000000000 XP is '1000000000'", 0},
    {"fifteen-digits-at-most", "", " XP is '900719925474099'", 0},
    {"counted-xp-not-fitted", "", "the XP is over the name", 2},
    {"new-rows-not-fitted", "", "CUSA00062-1.00, font", 2},
    {"names-not-fitted", "", "a new row: the XP is over the name", 2},
    {"xp-over-the-flag", "", "the XP is over the flag", 2},
    {"xp-over-the-place", "", "the XP is over the place", 2},
    {"room-of-the-name-taken", "", "wide separators, counted up from", 3},
    {"small-numbers-grow", "", "0 XP is drawn at 2.0", 4},
    {"small-numbers-shrink", "", "0 XP is drawn at 0.3", 4},
    {"too-little-room", "", "9007199254740991 XP is drawn at 0.", 5},
    {"every-build-is-1-06", "", "is patched as the unknown build", 6},
    {"other-code-patched", "", "patched over other code", 6},
    {"room-not-checked", "", "patched without the room for it", 6},
    {"launcher-and-game-part", "", "the launcher shows", 7},
};

void TestProperties() {
    std::string seen[std::size(Properties)];
    for (size_t i = 0; i < std::size(Properties); ++i) seen[i] = CheckProperty(Properties[i].name, Properties[i].check);
    for (const Proof& proof : Proofs) {
        const Property& property = Properties[proof.property];
        CheckMutant({proof.mutant, property.name, proof.symptom}, seen[proof.property], [&] {
            const ActiveMutant on(proof.mutant);
            return property.check();
        });
    }
    CHECK(unx::describe_league_scores(LeagueOf({RowOf(Worker::Corrected, kMost - 1, 1)})).empty());
    const std::string line = [] {
        net::Json league = net::Json::Object();
        league.set("current", GroupOf({RowOf(Worker::Corrected, kReport[0], 1), RowOf(Worker::Previous, kReport[1], 2),
                                                                                              *net::Json::parse(BrokenRows[4].row)}));
        return unx::describe_league_scores(league);
    }();
    CHECK_SEEN(line == "league rows: 1 above 2147483647 given to the game whole, 1 capped by an older lobby, 1 with a malformed XP", line);
}

// ---- the report's group over the lobby ----

void Finish(Player& player, int64_t xp) {
    while (xp > 0) {
        const int64_t mission = std::min(xp, kMost);
        unx::Value data = unx::Value::Table();
        data.set(H("score"), unx::Value::Int(mission));
        data.set(H("aliens_killed"), unx::Value::Int(100));
        data.set(H("league_group_id"), unx::Value::Int(1));
        if (!Player::Accepted(player.Ask("submitMissionEndStats", std::move(data)))) throw std::runtime_error("a mission was refused");
        xp -= mission;
    }
}

std::vector<unx::Value> LeagueRows(Player& player) {
    const unx::Value answer = player.Ask("getCurrentLeagueGroupData");
    const unx::Value* result = answer.find(H("result"));
    if (result == nullptr || result->find(H("current")) == nullptr) throw std::runtime_error("in no league");
    return Rows(*result->find(H("current")));
}

void TestReportedGroup(const std::string& url, std::vector<Screen>& screens) {
    const TestTempDir folder("aln-bugreports07");
    std::vector<std::unique_ptr<Player>> group;
    for (int i = 0; i < 4; ++i) group.push_back(std::make_unique<Player>(url, folder.path, b2j5jn::Builds[0]));
    Player& reporter = *group[0];
    for (Screen& screen : screens) screen.game.Language(*LanguagesOf(screen.build).dots.begin());
    for (size_t i = 1; i < 4; ++i) Finish(*group[i], kReport[i]);
    Finish(reporter, 4'326'665'701);
    const auto own = [&](size_t of) {
        for (const unx::Value& row : LeagueRows(reporter))
            if (row.find(H("id"))->integer == group[of]->Id()) return row;
        throw std::runtime_error("a player is missing");
    };
    const std::pair<int64_t, const char*> steps[] = {{5'947'182, "4.332.612.883"}, {283'884'160, "4.616.497.043"}, {357'095'648, "4.973.592.691"}};
    for (const auto& [xp, text] : steps) {
        Finish(reporter, xp);
        for (Screen& screen : screens) CHECK_SEEN(screen.row.Show(own(0)) == text, screen.build + ": " + screen.row.Show(own(0)));
    }
    for (const Worker worker : {Worker::Corrected, Worker::Previous, Worker::Released030, Worker::Corrected}) {
        const CheckedInput input(WorkerNames[int(worker)]);
        g_worker = worker;
        const std::vector<unx::Value> rows = LeagueRows(reporter);
        CHECK_SEEN(rows.size() == 4, std::to_string(rows.size()) + " rows");
        for (size_t i = 0; i < rows.size() && i < 4; ++i) {
            CHECK_SEEN(rows[i].find(H("id"))->integer == group[i]->Id(), "place " + std::to_string(i + 1) + " is another player's");
            const int64_t most = worker == Worker::Previous ? kMost : worker == Worker::Released030 ? int64_t{UINT32_MAX} : kExact;
            for (Screen& screen : screens) {
                const std::string text = screen.row.Show(rows[i]);
                CHECK_SEEN(text == Grouped(std::min(kReport[i], most)), screen.build + ": " + text);
                if (worker == Worker::Corrected) std::printf("%s: place %zu, %lld XP, the League row reads %s\n", screen.build.c_str(), i + 1, static_cast<long long>(kReport[i]), text.c_str());
            }
        }
    }
    g_worker = Worker::Corrected;
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
    const char* url = std::getenv("ALN_TEST_LOBBY");
    if (url == nullptr || *url == '\0') {
        std::printf("set ALN_TEST_LOBBY to a running development lobby (tools/test.ps1 does)\n");
        return 1;
    }
    online::unx_set_integrity_source([](const std::string&) { return g_integrity; });
    std::string broken;
    try {
        for (int i = 0; i < 3; ++i) g_formatters.push_back(std::make_unique<Formatter>(i));
        for (const bool patched : {false, true}) {
            std::vector<Screen> screens;
            for (int i = 0; i < 3; ++i) {
                const char* build = b2j5jn::Builds[i];
                const CheckedInput input(std::string{build} + (patched ? " as the port starts it" : " as the game has it"));
                std::vector<uint8_t> block;
                const bool loaded = LoadBlock(build, block) && (!patched || PatchAll(build, block, true));
                CHECK_SEEN(loaded, "no script block of this build in game/prepared, or a patch does not apply");
                if (!loaded) continue;
                TestLeagueSwitch(build, block, patched);
                if (!patched) g_screens.push_back(std::make_unique<RowScreen>(i, *g_formatters[size_t(i)]));
                else g_screens.at(size_t(i))->Scripts(block);
                screens.push_back({build, *g_formatters[size_t(i)], LeagueRow(RowSites[i], std::move(block), *g_formatters[size_t(i)])});
                TestTexts(screens.back());
                TestClientsAndWorkers(screens.back());
                if (!patched) continue;
                TestTenPlayers(*g_screens.at(size_t(i)), *g_formatters[size_t(i)]);
                TestResolutions(*g_screens.at(size_t(i)), *g_formatters[size_t(i)]);
            }
            if (patched) TestReportedGroup(url, screens);
            else TestOriginalRows();
        }
        TestProperties();
    } catch (const std::exception& error) {
        broken = error.what();
    }
    CHECK_SEEN(broken.empty(), broken);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
