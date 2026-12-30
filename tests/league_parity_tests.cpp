// The leagues of CUSA00062 1.00 and CUSA04430: their own scripts, as the game has them and as the port starts them, beside
// those of 1.06, and one league of players of all three builds on a loopback lobby running the Worker. Players are synthetic.
//   aln-league-parity-tests      ALN_TEST_LOBBY=ws://127.0.0.1:<port>/ names the lobby (tools/test.ps1 starts one)
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "unx_player.h" // before windows.h

#include "mutant_switch.h"
#include "stated_runner.h"
#include "test_temp_dir.h"

using namespace aln;
using stated::Cell;
using stated::Runner;
using stated::Table;

namespace {

bool g_offline = false;

} // namespace

namespace aln::online {
bool lobby_call(const std::string& op, net::Json body, net::Json* reply, std::string* code, int) {
    std::optional<net::Json> answer = g_offline ? std::nullopt : g_lobby->call(op, std::move(body), code);
    if (!answer) return false;
    *reply = std::move(*answer);
    return true;
}
} // namespace aln::online

/// The edits of a group in the copy of build_parity_script.c (build_parity_mutants.cmake).
const ParityEdit* MutatedEdits(const ParityEdit* edits, size_t count) {
    static std::vector<ParityEdit> copy;
    copy.assign(edits, edits + count);
    const auto edit = [](const char* name) -> ParityEdit& {
        static ParityEdit none;
        for (ParityEdit& one : copy)
            if (one.name == std::string{name}) return one;
        return none = {"", 0, "", "", nullptr};
    };
    const auto leave = [&edit](const char* name) { edit(name).after = edit(name).before, edit(name).appended = nullptr; };
    if (MutantOn("leagues-left-off")) leave("enable_league");
    if (MutantOn("another-setting-on")) edit("enable_league") = {"enable_league", 0x588942, "030b01140b2b15fe", "040b01140b2b15fe", nullptr};
    if (MutantOn("summary-forgotten")) leave("League exit keeps Summary");
    if (MutantOn("focus-only-after-summary")) leave("map focus after League");
    if (MutantOn("focus-also-when-kicked"))
        edit("map focus after League").appended = "000218a0d9913708d82f2c1c67fc2500000218a0d99137082f0e2c1d4c0926001b67fc2500";
    if (MutantOn("focus-from-the-menu"))
        edit("map focus after League").appended = "000218a0d9913708d82f2c1c67fc2500000218a0d99137082f0e2c1d4c09260000010b0610c390e9ea1c4c0926001b67fc2500";
    if (MutantOn("focus-not-after-summary")) edit("map focus after League").appended = "000218a0d99137082f0e2c1d4c0926001b67fc2500";
    if (MutantOn("half-a-minute-late")) leave("league refresh, now"), leave("league refresh, before");
    if (MutantOn("asked-every-frame")) leave("league refresh, before");
    if (MutantOn("asked-never")) leave("league refresh, now"), edit("league refresh, before").after = "11a35e18000b0126050000000031";
    return copy.data();
}

namespace {

struct Sites {
    const char* build;
    stated::Site settings, login, tabs, summary, leave, focus;
    uint32_t request;          // where login goes to ask for the league
    uint32_t battleship_level; // the scripts' function that knows it
    stated::Site refresh;      // of the League screen, once a frame
    uint32_t refresh_request;
};
const Sites kSites[] = {
    {"CUSA00062-1.00", {0x58893a, {0x58894a}}, {0x320b, {0x2df4, 0x31e3}}, {0x2525cf, {0x252641}}, {0x100204, {}}, {0x5e99ca, {0x5e8218}},
     {0x25fcf4, {0x26094f}}, 0x2df4, 0x24c177, {0x5e9a37, {0x5e8247, 0x5e9a71}}, 0x5e8247},
    {"CUSA04430-1.00", {0x5967b8, {0x5967d0}}, {0x3212, {0x2dfb, 0x31ea}}, {0x259906, {0x259978}}, {0x108118, {}}, {0x5f7542, {0x5f5cda}},
     {0x2673ca, {0x268025}}, 0x2dfb, 0x25344e, {0x5f75c8, {0x5f5d09, 0x5f7693, 0x5f7608}}, 0x5f5d09},
    {"CUSA00062-1.06", {}, {}, {0x252a7e, {0x252b0d}}, {0x11cdd1, {}}, {0x458fcb, {0x454c0d}}, {0x267397, {0x268300}}, 0, 0x24b921, {}, 0},
};
constexpr size_t kOld = 2; // of kSites, those the port completes

const std::vector<uint8_t>& Original(const std::string& build) {
    static std::map<std::string, std::vector<uint8_t>> blocks;
    std::vector<uint8_t>& block = blocks[build];
    if (block.empty() && !LoadBlock(build.c_str(), block)) throw std::runtime_error("no script block of " + build + " in game/prepared");
    return block;
}

enum class Scripts { Game, Patched, Whole };

std::vector<uint8_t> BlockOf(const std::string& build, Scripts scripts) {
    std::vector<uint8_t> block = Original(build);
    if (scripts == Scripts::Whole && !PatchAll(build.c_str(), block, true)) throw std::runtime_error(build + ": a script patch does not apply");
    if (scripts != Scripts::Patched) return block;
    const size_t size = block.size();
    block.resize(size + build_parity_script_extra());
    const char* why = "";
    const size_t patched = build_parity_script_patch(block.data(), size, block.size(), build.c_str(), PARITY_LEAGUES, &why);
    if (!patched) throw std::runtime_error(build + ": " + why);
    block.resize(patched);
    return block;
}

Runner RunnerOf(const Sites& sites, Scripts scripts) {
    static std::map<std::string, std::vector<uint8_t>> whole;
    if (scripts != Scripts::Whole) return Runner{BlockOf(sites.build, scripts)};
    std::vector<uint8_t>& block = whole[sites.build];
    if (block.empty()) block = BlockOf(sites.build, scripts);
    return Runner{block};
}

/// The build's own global settings, from the code that makes them.
Table& GlobalSettings(Runner& run, const Sites& sites) {
    Table& settings = run.New();
    if (sites.settings.start) {
        run.stack = {&settings};
        run.Run(sites.settings);
    }
    run.Set(settings, "demo_mode", false);
    return settings;
}

void Network(Runner& run, bool online) {
    Table& network = run.New();
    run.Set(network, "online", online);
    run.natives["online_user_can_use_online_services"] = [online](Runner& r) { r.Pop(), r.Push(online); };
    run.natives["q_single_v1"] = [&network](Runner& r) { r.Pop(), r.Pop(), r.Push(&network); };
    run.natives["q_single_v2"] = [&network](Runner& r) { r.Pop(), r.Pop(), r.Pop(), r.Pop(), r.Push(&network); };
}

// ---- the properties ----

std::string OpenIn(const Sites& sites, Scripts scripts) {
    Runner run = RunnerOf(sites, scripts);
    Table& settings = GlobalSettings(run, sites);
    stated::GiveProperties(run, {{"global_settings", &settings}});
    const std::string build = std::string{sites.build} + ": ";
    if (sites.login.start) {
        run.stack.clear();
        if (run.Run(sites.login) != sites.request) return build + "the login asks for no league";
        if (run.At(2) != Cell{std::string{"getCurrentLeagueGroupData"}}) return build + "the login asks for something else";
    }
    Table& rankings = run.New();
    run.stack = {&rankings};
    run.Run(sites.tabs);
    const stated::List tabs = std::get<stated::List>(run.Get(rankings, "sub_screens"));
    if (tabs.size() != 4 || run.Get(*tabs[3], "id") != Cell{std::string{"League"}}) return build + "no League page among " + std::to_string(tabs.size()) + " rankings";

    Table& owner = run.New();
    for (const bool online : {true, false}) {
        for (const bool submits : {true, false}) {
            Network(run, online);
            owner.fields.clear();
            if (submits) run.Set(owner, "score_submit", true);
            run.self.fields.clear();
            run.Set(run.self, "owner", &owner);
            run.stack.clear();
            run.Run(sites.summary);
            const Cell next = run.Get(run.self, "next_screen_params");
            const bool league = std::holds_alternative<Table*>(next) && run.Get(*std::get<Table*>(next), "next_screen") == Cell{std::string{"League"}};
            if (league != (online && submits))
                return build + (league ? "the League opens without a counted mission" : "the summary of a mission leads to no League");
            if (league && run.Get(*std::get<Table*>(run.Get(*std::get<Table*>(next), "params")), "Summary") != Cell{true}) return build + "the League is not told of the summary";
        }
    }
    return {};
}
std::string LeaguesAreOpen() {
    for (const Sites& sites : kSites)
        if (std::string seen = OpenIn(sites, Scripts::Patched); !seen.empty()) return seen;
    return {};
}

struct Mission {
    const char* what;
    bool world_level, battleship;
    double before;
    const char* focus;
};
constexpr Mission Missions[] = {{"a mission", false, false, 0, nullptr}, {"World Level 2", true, false, 0, "mothership"},
                                {"World Level 3", true, false, 1, "mothership2"}, {"the first battleship", false, true, 0, "battleship"},
                                {"the second battleship", false, true, 1, "battleship2"}};
enum class Way { Summary, SummaryAndLeague, LeagueFromTheMenu, KickedInTheLeague };
constexpr const char* Ways[] = {"after the summary", "after the League", "after the League of the menu", "kicked in the League"};

/// What the map points at once the player is back on it.
Cell FocusOf(Runner& run, const Sites& sites, const Mission& mission, Way way) {
    Cell message = &run.New();
    if (way != Way::Summary) {
        run.self.fields.clear();
        run.Set(run.self, "owner", &run.New());
        if (way != Way::LeagueFromTheMenu) {
            Table& params = run.New();
            run.Set(params, "Summary", true);
            run.Set(run.self, "params", &params);
        }
        if (way == Way::KickedInTheLeague) run.Set(run.self, "squad_world_level_error", true);
        run.stack.clear();
        run.Run(sites.leave);
        message = run.At(1);
        if (run.At(2) != Cell{std::string{"screen_exit"}}) throw std::runtime_error("the League does not close");
    }
    Table& last = run.New();
    run.Set(last, "world_level_increased", mission.world_level ? Cell{true} : Cell{false});
    run.Set(last, "battleship_level_increased", mission.battleship);
    run.Set(last, "previous_world_level", mission.before);
    run.Set(last, "player_data", stated::List{&last}); // CUSA00062 1.06 keeps one for each local player
    stated::GiveProperties(run, {{"menu_data_last_mission", &last}});
    run.natives["list_get"] = [](Runner& r) {
        const size_t index = size_t(r.Pop<double>());
        r.Push(r.Pop<stated::List>().at(index));
    };
    run.functions[sites.battleship_level] = [&mission](Runner& r) { r.Push(mission.before); };
    run.self.fields.clear();
    run.Set(run.self, "last_screen", std::string{way == Way::Summary ? "Summary" : "League"});
    run.stack.assign(1, message);
    run.stack.resize(7);
    run.Run(sites.focus);
    return run.At(0);
}

std::string FocusIn(const Sites& sites, Scripts scripts) {
    Runner run = RunnerOf(sites, scripts);
    for (const Mission& mission : Missions) {
        for (const Way way : {Way::Summary, Way::SummaryAndLeague, Way::LeagueFromTheMenu, Way::KickedInTheLeague}) {
            const bool told = mission.focus && (way == Way::Summary || way == Way::SummaryAndLeague);
            const std::string where = std::string{sites.build} + ", " + mission.what + ", " + Ways[int(way)] + ": ";
            Cell focus;
            try {
                focus = FocusOf(run, sites, mission, way);
            } catch (const std::exception& error) {
                return where + error.what();
            }
            const std::string* name = std::get_if<std::string>(&focus);
            if (focus != (told ? Cell{std::string{mission.focus}} : Cell{})) return where + "the map points at " + (name ? *name : "nothing");
        }
    }
    return {};
}
std::string MapKeepsItsFocus() {
    for (const Sites& sites : kSites)
        if (std::string seen = FocusIn(sites, Scripts::Patched); !seen.empty()) return seen;
    return {};
}

/// When the open League screen asks for the league, in seconds since it opened.
std::vector<double> Requests(const Sites& sites, Scripts scripts, int rate, int seconds) {
    Runner run = RunnerOf(sites, scripts);
    Table& owner = run.New();
    double entered = 0, now = 0;
    run.natives["time_in_state"] = [&](Runner& r) { r.Push(now - entered); };
    run.natives["delta_t"] = [&](Runner& r) { r.Push(1.0 / rate); };
    run.Set(run.self, "owner", &owner);
    std::vector<double> asked;
    for (int frame = 0; frame <= seconds * rate; ++frame) {
        run.Set(run.before, "time_alive", now);
        now = double(frame) / rate;
        run.Set(run.self, "time_alive", now);
        run.stack.clear();
        if (run.Run(sites.refresh) != sites.refresh_request) continue;
        if (run.Get(*std::get<Table*>(run.At(1)), "req") != Cell{std::string{"getCurrentLeagueGroupData"}}) throw std::runtime_error("the screen asks for something else");
        asked.push_back(now);
        entered = now; // the answer opens the state anew
    }
    return asked;
}

std::string RefreshIn(const Sites& sites, Scripts scripts) {
    for (const int rate : {20, 30, 60, 240}) {
        const std::vector<double> asked = Requests(sites, scripts, rate, 200);
        char text[128];
        std::snprintf(text, sizeof(text), "%s at %d FPS asks %zu times in 200 s, first after %.1f s", sites.build, rate, asked.size(), asked.empty() ? -1.0 : asked[0]);
        if (asked.size() != 4 || asked[0] > 1.0 + 1.5 / rate) return text;
        for (size_t i = 1; i < asked.size(); ++i)
            if (std::abs(asked[i] - asked[i - 1] - 60) > 1.5 / rate) return std::string{text} + ", not once a minute";
    }
    return {};
}
std::string LeagueIsAskedForInTime() {
    for (size_t i = 0; i < kOld; ++i)
        if (std::string seen = RefreshIn(kSites[i], Scripts::Patched); !seen.empty()) return seen;
    return {};
}

std::string OnlyTheLeaguesAreSwitchedOn() {
    for (size_t i = 0; i < kOld; ++i) {
        Runner run = RunnerOf(kSites[i], Scripts::Patched);
        const Table& settings = GlobalSettings(run, kSites[i]);
        if (run.Get(settings, "enable_global_missions") != Cell{false}) return std::string{kSites[i].build} + ": the global missions are on";
        if (i == 1 && run.Get(settings, "enable_suit_colors") != Cell{false}) return std::string{kSites[i].build} + ": the suit colours are on";
        if (run.Get(settings, "enable_league") != Cell{true}) return std::string{kSites[i].build} + ": the leagues are off";
    }
    return {};
}

std::string OtherScriptsAreRefused() {
    for (const Sites& sites : kSites) {
        const std::string build = sites.build;
        std::vector<uint8_t> block = Original(build);
        const size_t size = block.size();
        block.resize(size + build_parity_script_extra());
        const uint32_t code = Get32(&block[0x14]);
        size_t count = 0, added = 0, allowed = 0;
        const ParityEdit* edits = build_parity_script_edits(sites.build, PARITY_LEAGUES, &count);
        const auto refused = [&](std::vector<uint8_t> changed, size_t capacity, const char* as) {
            const std::vector<uint8_t> before = changed;
            const char* why = nullptr;
            return build_parity_script_patch(changed.data(), size, capacity, as, PARITY_LEAGUES, &why) == 0 && why && changed == before;
        };
        for (const char* as : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00", "CUSA00062-1.05", "CUSA00063-1.00", ""})
            if (as != build && !refused(block, block.size(), as)) return build + " is patched as '" + as + "'";
        if ((count == 0) != (build == "CUSA00062-1.06")) return build + " has " + std::to_string(count) + " edits";
        for (size_t i = 0; i < count; ++i) {
            added += edits[i].appended ? std::strlen(edits[i].appended) / 2 : 0;
            const std::string original = edits[i].before, after = edits[i].after ? edits[i].after : "";
            for (size_t byte = 0; byte < after.size(); byte += 2) allowed += after.compare(byte, 2, original, byte, 2) != 0;
            allowed += edits[i].appended ? 5 : 0;
            std::vector<uint8_t> changed = block;
            changed[code + edits[i].at + 3] ^= 1;
            if (!refused(changed, changed.size(), sites.build)) return build + ": written although other code is at '" + edits[i].name + "'";
        }
        if (added && !refused(block, size + added - 1, sites.build)) return build + ": patched without the room for it";
        std::vector<uint8_t> patched = block;
        const char* why = "";
        const size_t end = build_parity_script_patch(patched.data(), size, patched.size(), sites.build, PARITY_LEAGUES, &why);
        if (end != size + added) return build + ": " + why;
        size_t changed = 0;
        for (size_t i = 0; i < size; ++i) changed += patched[i] != block[i];
        if (changed > allowed) return build + ": " + std::to_string(changed) + " bytes of the game's own code changed";
        if (count && !refused(patched, patched.size(), sites.build)) return build + ": patched twice";
    }
    return {};
}

struct Property {
    const char* name;
    std::string (*check)();
};
constexpr Property Properties[] = {
    {"the leagues open from the login, the rankings and the summary of a mission", LeaguesAreOpen},
    {"the map points at a new World Level or battleship after the League too", MapKeepsItsFocus},
    {"an open League screen asks for its league at once and every minute", LeagueIsAskedForInTime},
    {"no other setting of the game is switched on", OnlyTheLeaguesAreSwitchedOn},
    {"only the known code of the build itself is changed, whole or not at all", OtherScriptsAreRefused},
};

struct Proof {
    const char* mutant;
    const char* symptom;
    int property;
};
constexpr Proof Proofs[] = {
    {"leagues-left-off", "CUSA00062-1.00: the login asks for no league", 0},
    {"another-setting-on", "the global missions are on", 3},
    {"summary-forgotten", "World Level 2, after the League: the map points at nothing", 1},
    {"focus-only-after-summary", "World Level 2, after the League: the map points at nothing", 1},
    {"focus-also-when-kicked", "after the League of the menu: the map points at mothership", 1},
    {"focus-from-the-menu", "after the League of the menu: the map points at mothership", 1},
    {"focus-not-after-summary", "World Level 2, after the summary: the map points at nothing", 1},
    {"half-a-minute-late", "first after 30.0 s", 2},
    {"asked-every-frame", "at 20 FPS asks 2", 2},
    {"asked-never", "asks 0 times", 2},
    {"code-not-checked", "written although other code is at", 4},
    {"every-build-is-1-00", "is patched as 'CUSA00062-1.05'", 4},
    {"room-not-checked", "patched without the room for it", 4},
    {"half-applied", "written although other code is at", 4},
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
}

// The game's own scripts have the faults, and every script patch of a game start together mends them.
void TestAsStarted() {
    for (size_t i = 0; i < std::size(kSites); ++i) {
        const Sites& sites = kSites[i];
        const CheckedInput input(sites.build);
        const bool old = i < kOld, first = i == 0;
        const std::string open = OpenIn(sites, Scripts::Game), focus = FocusIn(sites, Scripts::Game);
        CHECK_SEEN(open.empty() != old, "the game's own leagues: " + open);
        CHECK_SEEN(focus.empty() != first, "the game's own map: " + focus);
        CHECK_SEEN(OpenIn(sites, Scripts::Whole).empty(), OpenIn(sites, Scripts::Whole));
        CHECK_SEEN(FocusIn(sites, Scripts::Whole).empty(), FocusIn(sites, Scripts::Whole));
        if (!old) continue;
        const std::string refresh = RefreshIn(sites, Scripts::Game);
        CHECK_SEEN(refresh.empty() != first, "the game's own refresh: " + refresh);
        CHECK_SEEN(RefreshIn(sites, Scripts::Whole).empty(), RefreshIn(sites, Scripts::Whole));
        if (!open.empty()) std::printf("as released, %s\n", open.c_str());
        if (!focus.empty()) std::printf("as released, %s\n", focus.c_str());
        if (!refresh.empty()) std::printf("as released, %s\n", refresh.c_str());
    }
}

// ---- one league for the three builds ----

void Finish(Player& player, int64_t xp) {
    while (xp > 0) {
        const int64_t mission = std::min<int64_t>(xp, INT32_MAX);
        unx::Value data = unx::Value::Table();
        data.set(H("score"), unx::Value::Int(mission));
        data.set(H("aliens_killed"), unx::Value::Int(100));
        data.set(H("league_group_id"), unx::Value::Int(1));
        if (!Player::Accepted(player.Ask("submitMissionEndStats", std::move(data)))) throw std::runtime_error("a mission was refused");
        xp -= mission;
    }
}

struct Seen {
    int64_t group = 0, tier = -1;
    std::vector<std::pair<int64_t, std::string>> rows; // player and XP, by place
    bool operator==(const Seen&) const = default;
};
Seen LeagueOf(Player& player) {
    const unx::Value answer = player.Ask("getCurrentLeagueGroupData");
    const unx::Value* result = answer.find(H("result"));
    const unx::Value* current = result ? result->find(H("current")) : nullptr;
    if (!current) throw std::runtime_error("in no league");
    Seen seen{current->find(H("id"))->integer, current->find(H("tier_index"))->integer, {}};
    for (const char* zone : {"members_promote", "members_remain", "members_demote"})
        for (const unx::Value& row : current->find(H(zone))->list) {
            const unx::Value& score = *row.find(H("score"));
            seen.rows.emplace_back(row.find(H("id"))->integer, score.tag == unx::Tag::kString ? score.text : std::to_string(score.integer));
        }
    return seen;
}

// A league takes ten characters: one that another suite left changes every place.
std::string Strangers(const Seen& seen, const std::vector<std::unique_ptr<Player>>& players) {
    size_t strangers = 0;
    for (const auto& row : seen.rows)
        strangers += std::none_of(players.begin(), players.end(), [&](const auto& player) { return player->Id() == row.first; });
    return strangers ? std::to_string(strangers) + " character(s) of another suite in the league" : std::string{};
}

void TestOneLeague(const std::string& url) {
    const TestTempDir folder("aln-league-parity");
    std::vector<std::unique_ptr<Player>> players;
    for (const char* build : {"CUSA00062-1.00", "CUSA04430-1.00", "CUSA00062-1.06", "CUSA00062-1.00"}) players.push_back(std::make_unique<Player>(url, folder.path, build));
    const int64_t totals[] = {4'973'592'691, 4'294'967'296, 2'147'483'648, 77};
    for (size_t i = 0; i < players.size(); ++i) Finish(*players[i], totals[i]);
    Seen expected = LeagueOf(*players[0]);
    CHECK_SEEN(expected.rows.size() == 4 && expected.tier == 0, std::to_string(expected.rows.size()) + " rows");
    for (size_t i = 0; i < expected.rows.size() && i < 4; ++i)
        CHECK_SEEN(expected.rows[i] == std::pair(players[i]->Id(), std::to_string(totals[i])), "place " + std::to_string(i + 1) + ": " + expected.rows[i].second + " XP");
    for (const std::unique_ptr<Player>& player : players) CHECK_SEEN(LeagueOf(*player) == expected, "a player sees another league");

    // the player of 1.00 falls behind, comes back over a new connection and wins again
    Finish(*players[1], 1'000'000'000);
    CHECK(LeagueOf(*players[2]).rows[0].first == players[1]->Id());
    players[0]->Relink(url);
    players[0]->SignIn();
    Finish(*players[0], 1'000'000'000);
    Finish(*players[1], 1);
    const Seen after = LeagueOf(*players[1]);
    CHECK(after.group == expected.group && after.rows[0] == std::pair(players[0]->Id(), std::string{"5973592691"}) && after.rows[1].second == "5294967297");

    // a character with cheats and one whose state is not known add nothing, in either old build
    for (const int integrity : {unx::kIntegrityCheat, unx::kIntegrityUnknown}) {
        for (size_t i : {size_t{0}, size_t{1}}) {
            const std::string suffix = "-" + std::to_string(integrity) + std::to_string(i);
            Player other(url, *players[i], suffix.c_str(), integrity);
            Finish(other, 5000);
            CHECK_SEEN(LeagueOf(*players[2]) == LeagueOf(*players[1]) && LeagueOf(*players[2]).rows == after.rows, "integrity " + std::to_string(integrity) + " counts");
        }
    }

    // without the server the game's connection ends, and its next login finds the same league
    for (size_t i = 0; i < 3; ++i) {
        bool answered = false;
        g_offline = true;
        try {
            answered = Player::Accepted(players[i]->Ask("getCurrentLeagueGroupData"));
        } catch (const std::runtime_error&) {
        }
        g_offline = false;
        CHECK_SEEN(!answered, "a league without a server");
        players[i]->SignIn();
        CHECK(LeagueOf(*players[i]).rows == after.rows);
    }

    // last, because the stranger stays in the lobby
    constexpr const char* Own = "the league holds the characters of this suite alone";
    const std::string seen = CheckProperty(Own, [&] { return Strangers(LeagueOf(*players[0]), players); });
    CheckMutant({"another-suites-character", Own, "of another suite"}, seen, [&] {
        const ActiveMutant on("another-suites-character");
        std::unique_ptr<Player> stranger;
        if (MutantOn("another-suites-character")) {
            stranger = std::make_unique<Player>(url, folder.path, "CUSA00062-1.06");
            Finish(*stranger, 5000);
        }
        return Strangers(LeagueOf(*players[0]), players);
    });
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
        TestAsStarted();
        TestProperties();
        TestOneLeague(url);
    } catch (const std::exception& error) {
        broken = error.what();
    }
    CHECK_SEEN(broken.empty(), broken);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
