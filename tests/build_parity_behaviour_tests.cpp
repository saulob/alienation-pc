// What the second set of 1.06 fixes does in the older builds: the changed piece of each build's own scripts runs beside the
// same piece of 1.06, and the league names go through the installer of the text blocks. No file of the game is written.
//   aln-build-parity-behaviour-tests
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <utility>

#include "league_names.h"
#include "mutant_switch.h"
#include "runtime.h"
#include "stated_runner.h"
#include "step_recovery.h"
#include "text_fix.h"

using stated::Address;
using stated::Cell;
using stated::Items;
using stated::Runner;
using stated::Site;
using stated::Table;

namespace {

constexpr const char* Builds[] = {"CUSA00062-1.00", "CUSA04430-1.00", "CUSA00062-1.06"};
constexpr uint32_t kLeagueOverRefresh = 0xab0d1792;

struct Laid {
    uint64_t offset;
    std::vector<uint8_t> bytes;
};
std::vector<Laid> g_laid;

} // namespace

extern "C" int runtime_file_overlay(const char*, uint64_t, const RuntimeFilePatch* patches, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* data = static_cast<const uint8_t*>(patches[i].data);
        g_laid.push_back({patches[i].offset, {data, data + patches[i].size}});
    }
    return 0;
}

struct Swap {
    const char *mutant, *edit, *from, *to;
};
constexpr Swap Swaps[] = {
    {"kills-of-another-enemy", "the bestiary tells how many aliens were killed", "2c1c@", "2c1d@"},
    {"cores-behind-an-empty-slot-stay", "a core taken out goes back to the stock", "0f01060122", "0f01067f22"},
    {"bonus-for-a-beacon-that-ended", "a beacon that ends explodes", "1e251d106b4d00", "1e250f01131313"},
    {"core-counted-for-nothing", "a core taken out goes back to the stock", "0601220d01", "0600220d01"},
    {"squad-asked-for-twice", "a squad is made on the BATTLES screen", "106aa51a911c@", "102d09115b1c@"},
    {"cloud-strikes-twice-as-often", "poison cloud hurts every 0.25 s", "050000803e26", "050000003e26"},
    {"cloud-strikes-with-the-damage-of-a-step", "poison cloud hurts every 0.25 s", "050000803e1b", "1f38001b"},
    {"cloud-strikes-in-every-step", "poison cloud hurts every 0.25 s", "1f3800311c", "060147311c"},
    {"cloud-strikes-by-its-own-age", "poison cloud hurts every 0.25 s", "0b0011a35e1800", "000217a35e1800"},
    {"pool-turned-upside-down", "toxic pool hurts below it as in 1.06", "000321", "000347"},
    {"pool-hurts-past-its-end", "toxic pool hurts below it as in 1.06", "310e01", "300e01"},
    {"pool-sleeps-near-the-players", "a toxic pool far from the players sleeps", "0500002042", "050000a041"},
    {"recoil-of-every-shot-twice", "recoil seen by others 4", "17cb1d163b19cf20ebc5", "17cb1d163b19cb1d163b"},
    {"squad-forgotten-by-another-screen", "the offer of a squad and the wait for one", "102d09115b1d@", "106aa51a911d@"},
};

/// A level table that takes the names of levels four and five from two divisions of the league, by build.
constexpr const char* kTableOfDivisions[] = {
    "00040b0114bfa77f1c08b41608b51609@00000191b95b4220000030b011485f9ea0c08b61608b71609@00000321b95b4220000030b011460"
    "a39212087e24060006201f9e0008d20b0a0208ff2109@00000571b95b4220000010b0114be9c6b7c1b286e2300",
    "00040b0114bfa77f1c08ef1608f01609@00000191bac22230000030b011485f9ea0c08f11608f21609@00000321bac22230000030b011460"
    "a3921208e524060006201f9e0008e90b0a0208642209@00000571bac22230000010b0114be9c6b7c1b9dde2300"};

const ParityEdit* MutatedEdits(const ParityEdit* edits, size_t count) {
    static std::vector<ParityEdit> copy;
    static std::string appended;
    copy.assign(edits, edits + count);
    for (ParityEdit& edit : copy) {
        std::string without = std::string{"without-"} + edit.name;
        std::ranges::replace(without, ' ', '-');
        const std::string group = without.substr(0, without.find_last_not_of("0123456789") + 1) + "all";
        if (MutantOn(without.c_str()) || MutantOn(group.c_str())) edit.after = edit.before, edit.appended = nullptr;
        if (!std::strcmp(edit.name, "names of the added difficulty levels") && MutantOn("screen-asks-for-the-division"))
            edit.appended = kTableOfDivisions[edit.at != 0x236e21];
        for (const Swap& swap : Swaps) {
            if (std::strcmp(edit.name, swap.edit) || !MutantOn(swap.mutant)) continue;
            appended = edit.appended;
            const size_t at = appended.find(swap.from);
            if (at == std::string::npos) throw std::runtime_error(std::string{"nothing to change for "} + swap.mutant);
            edit.appended = appended.replace(at, std::strlen(swap.from), swap.to).c_str();
        }
    }
    return copy.data();
}

namespace {

const std::vector<uint8_t>& Original(const std::string& build) {
    static std::map<std::string, std::vector<uint8_t>> blocks;
    std::vector<uint8_t>& block = blocks[build];
    if (block.empty() && !LoadBlock(build.c_str(), block)) throw std::runtime_error("no script block of " + build + " in game/prepared");
    return block;
}

std::vector<uint8_t> PatchedBlock(size_t build) {
    std::vector<uint8_t> block = Original(Builds[build]);
    size_t size = block.size();
    block.resize(size + PARITY_GROUPS * build_parity_script_extra());
    for (const ParityGroup group : {PARITY_LEAGUES, PARITY_OFFICIAL_FIXES, PARITY_SQUADS}) {
        const char* why = "";
        size = build_parity_script_patch(block.data(), size, block.size(), Builds[build], group, &why);
        if (!size) throw std::runtime_error(std::string{Builds[build]} + ": " + why);
    }
    block.resize(size);
    return block;
}
Runner Patched(size_t build) { return Runner{PatchedBlock(build)}; }

std::string In(size_t build, const std::string& seen) { return std::string{Builds[build]} + ": " + seen; }

struct Direction {
    const char *name, *axis;
    int sign;
    uint32_t start[3], pressed[3];
};
constexpr Direction Directions[] = {
    {"down", "ry", -1, {0x69934e, 0x6a9c96, 0x512077}, {0x6997e4, 0x6aa12c, 0x512529}},
    {"up", "ry", 1, {0x699372, 0x6a9cba, 0x5120a2}, {0x699790, 0x6aa0d8, 0x5124d5}},
    {"left", "rx", -1, {0x699396, 0x6a9cde, 0x5120cd}, {0x69973c, 0x6aa084, 0x512481}},
    {"right", "rx", 1, {0x6993ba, 0x6a9d02, 0x5120f8}, {0x6996e8, 0x6aa030, 0x51242d}},
};
std::string SecondFlickCounts() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        const uint32_t next = b == 2 ? 0x1b : 0x14;
        for (const Direction& way : Directions) {
            const std::string delay = std::string{way.name} + "_delay";
            for (const double tilt : {-1.0, 0.0, 1.0}) {
                Table& stick = run.New();
                run.Set(stick, "rx", tilt);
                run.Set(stick, "ry", tilt);
                run.stack.assign(4, &stick);
                run.Set(run.self, delay, 0.17);
                const uint32_t at = run.Run({way.start[b], {way.start[b] + next, way.pressed[b]}});
                const bool held = tilt * way.sign > 0;
                if (held != (at == way.pressed[b])) return In(b, std::string{way.name} + " is read wrong");
                if (std::get<double>(run.Get(run.self, delay)) != (held ? 0.17 : 0.0)) return In(b, std::string{way.name} + (held ? " repeats at once" : " waits after the stick was let go"));
            }
        }
    }
    return {};
}

struct BruteSite {
    uint32_t start, speed, set;
};
constexpr BruteSite Brutes[] = {{0x52ed40, 0x51d607, 0x519b0f}, {0x53bb48, 0x529d24, 0x52622c}, {0x393adb, 0x381a4f, 0x37db92}};
std::string SlowedBruteIsSlower() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        run.functions[Brutes[b].speed] = [](Runner& r) { r.Pop(), r.Push(10.0); };
        Table& props = run.New();
        run.Set(props, "speed_ranges_rush", 1.0);
        run.Set(run.self, "props", &props);
        for (const int slowed : {-1, 0, 1}) {
            Table& movement = run.New();
            run.Set(movement, "slowdown_multiplier", 0.5);
            run.Set(movement, "is_slowed_down", slowed == 1);
            run.Set(run.self, "_movement_vis", slowed < 0 ? Cell{} : Cell{&movement});
            run.stack.clear();
            run.Run({Brutes[b].start, {Brutes[b].set}});
            const double speed = std::get<double>(run.At(3));
            if (speed != (slowed == 1 ? 5 : 10)) return In(b, "a Brute that is " + std::string{slowed == 1 ? "" : "not "} + "slowed rushes at " + std::to_string(speed));
        }
    }
    return {};
}

struct WraithSite {
    uint32_t start, follow, leave;
};
constexpr WraithSite Wraiths[] = {{0x5637f3, 0x5637c5, 0x5637a2}, {0x570a8d, 0x570a5f, 0x570a3c}, {0x3cda6b, 0x3cda25, 0x3cda02}};
std::string WraithFollowsWhatHasAPlace() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        for (const bool alive : {true, false})
            for (const bool placed : {true, false}) {
                Table& target = run.New();
                run.Set(target, "alive", alive);
                if (placed) run.Set(target, "transform", 1.0);
                run.Set(run.self, "target", &target);
                run.stack.clear();
                const bool follows = run.Run({Wraiths[b].start, {Wraiths[b].follow, Wraiths[b].leave}}) == Wraiths[b].follow;
                if (follows != (alive && placed)) return In(b, std::string{"a Wraith "} + (follows ? "follows" : "leaves") + " a target " + (placed ? "with" : "without") + " a place");
            }
    }
    return {};
}

struct CameraSite {
    uint32_t start, after;
};
constexpr CameraSite Cameras[] = {{0x5f3478, 0x5f3486}, {0x6010d5, 0x6010e3}, {0x4652d7, 0x4652ec}};
std::string EffectsAlwaysHaveACamera() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        run.natives["max"] = [](Runner& r) { const double x = r.Pop<double>(); r.Push(std::max(x, r.Pop<double>())); };
        double asked = 0;
        run.natives["list_get"] = [&asked](Runner& r) { asked = r.Pop<double>(), r.Pop(), r.Push({}); };
        for (const double player : {-1.0, 0.0, 1.0, 3.0}) {
            Table& game = run.New();
            run.Set(game, "camera_proxies", stated::List{&run.New()});
            run.stack = {player, &game};
            run.Run({Cameras[b].start, {Cameras[b].after}});
            if (asked != std::max(player, 0.0)) return In(b, "camera " + std::to_string(int(asked)) + " for player " + std::to_string(int(player)));
        }
    }
    return {};
}

constexpr uint32_t TextBoxes[] = {0x489d2b, 0x492278, 0x2e3a0b};
std::string TextBoxIsThere() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        Table& box = run.New();
        run.Set(run.self, "layout_box", &box);
        run.stack.clear();
        try {
            run.Run({TextBoxes[b], {TextBoxes[b] + 5}});
        } catch (const std::exception& error) {
            return In(b, std::string{"the text box: "} + error.what());
        }
        if (run.At(0) != Cell{&box}) return In(b, "another box");
    }
    return {};
}

struct ShieldSite {
    uint32_t start, set;
};
constexpr ShieldSite Shields[] = {{0xfc6ca, 0xfc6d4}, {0x103272, 0x10327c}, {0x117e9b, 0x117ea3}};
std::string ShieldHasItsOwnSize() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        Table &props = run.New(), &body = run.New();
        run.Set(props, "aim_assist_radius", 0.1);
        run.Set(run.self, "props", &props);
        run.Set(run.self, "rigidbody", &body);
        run.natives["rigidbody_get_radius"] = [&body](Runner& r) { r.Push(r.Pop<Table*>() == &body ? 1.5 : 0.0); };
        run.stack.clear();
        run.Run({Shields[b].start, {Shields[b].set}});
        if (run.stack.size() != 1 || std::get<double>(run.At(0)) != 1.5) return In(b, "the shield is hit within " + std::to_string(std::get<double>(run.At(0))));
    }
    return {};
}

struct HiveSite {
    uint32_t start;
    std::set<uint32_t> out;
};
const HiveSite Hives[] = {{0xb8a7c, {0xb8ac2}}, {0xbc6f6, {0xbc73c}}, {0xcf7ef, {0xcf844, 0xcf845}}};
std::string EmptyHiveOpens() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        for (const double aliens : {0.0, 4.0})
            for (const bool cleared : {false, true})
                for (const double seconds : {0.0, 10.0, 10.1, 600.0}) {
                    run.natives["time_in_state"] = [seconds](Runner& r) { r.Push(seconds); };
                    run.Set(run.self, "max_num_aliens", aliens);
                    run.Set(run.self, "hive_cleared", cleared);
                    run.stack.clear();
                    const bool open = run.Run({Hives[b].start, Hives[b].out}) != 0;
                    if (open != (cleared || (aliens == 0 && seconds > 10)))
                        return In(b, std::string{"the way out of a hive of "} + std::to_string(int(aliens)) + " aliens is " + (open ? "open" : "closed") + " after " + std::to_string(int(seconds)) + " seconds");
                }
    }
    return {};
}

std::string MeleeKillsCountOnce() {
    const uint32_t at[3][2] = {{}, {0x8c8cb, 0x8c651}, {0x999e4, 0x99727}};
    for (size_t b = 1; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        run.natives["longint_add"] = [](Runner& r) { r.Push(r.Pop<double>() + r.Pop<double>()); };
        Table& weapon = run.New();
        run.Set(weapon, "kills", 7.0);
        run.Set(weapon, "melee_kills", 3.0);
        run.stack = {100.0, 0.0, &weapon};
        run.Run({at[b][0], {at[b][1]}});
        if (std::get<double>(run.At(1)) != 107) return In(b, "7 kills, 3 of them melee, count as " + std::to_string(int(std::get<double>(run.At(1)) - 100)));
    }
    return {};
}

struct Multiplier {
    const char* where;
    uint32_t start[2], end[2];
    bool gain;
};
constexpr Multiplier Multipliers[] = {{"the XP", {0x190d62, 0x19b91a}, {0x190d6a, 0x19b922}, true}, {"the HUD", {0x280593, 0x2887e4}, {0x28059b, 0x2887ec}, false}};

/// What 1.06 makes of a multiplier of the Rush bar, the boosts and the league's reward, by its own code.
double Official(double bar, double boosts, double reward) {
    static Runner run{Original(Builds[2])};
    run.natives["to_int"] = [](Runner& r) { r.Push(std::trunc(r.Pop<double>())); };
    run.stack = {reward, boosts, bar};
    run.Run({0x1bd4b6, {0x1bd4c1}});
    return std::get<double>(run.At(0));
}
std::string LeagueGivesItsMultiplier() {
    for (size_t b = 0; b < 2; ++b) {
        Runner run = Patched(b);
        run.natives["to_int"] = [](Runner& r) { r.Push(std::trunc(r.Pop<double>())); };
        run.natives["min"] = [](Runner& r) { const double x = r.Pop<double>(); r.Push(std::min(x, r.Pop<double>())); };
        for (const Multiplier& part : Multipliers)
            for (const bool remote : {false, true})
                for (int tier = -1; tier < 9; ++tier)
                    for (const double bar : {1.0, 2.9, 15.0})
                        for (const double boosts : {1.0, 1.5, 3.0}) {
                            Table& league = run.New();
                            if (tier >= 0) run.Set(league, "tier_index", double(tier));
                            stated::GiveProperties(run, {{"menu_data_league", &league}});
                            run.natives["is_sm_remotely_owned_synced"] = [remote](Runner& r) { r.Pop(), r.Push(remote); };
                            run.stack = {boosts, bar};
                            run.Run({part.start[b], {part.end[b]}});
                            const double reward = part.gain && remote ? 0 : std::clamp(tier, 0, 4), want = Official(bar, boosts, reward), seen = std::get<double>(run.At(0));
                            if (run.stack.size() != 2 || seen != want)
                                return In(b, std::string{part.where} + " of " + (remote ? "another player" : "a player") + " in division " + std::to_string(tier) + " is " + std::to_string(seen) + ", not " + std::to_string(want));
                        }
    }
    return {};
}

struct RoundSite {
    uint32_t over, end, tell, ask, ready, show, stay;
};
constexpr RoundSite Rounds[] = {{0x5e853d, 0x5e85f6, 0x5e8218, 0x5e8247, 0x5e9aa1, 0x5e9a96, 0x5e9a8d}, {0x5f6004, 0x5f60ff, 0x5f5cda, 0x5f5d09, 0x5f7682, 0x5f765d, 0x5f7668}};
std::string NextLeagueComesAtOnce() {
    for (size_t b = 0; b < 2; ++b) {
        for (const bool offline : {false, true}) {
            Runner run = Patched(b);
            int asked = 0, told = 0;
            const auto take = [](Runner& r) { r.Pop(), r.Pop(), r.Pop(), r.Push({}); };
            run.functions[Rounds[b].tell] = [&](Runner& r) { ++told, take(r); };
            run.functions[Rounds[b].ask] = [&](Runner& r) {
                if (r.Get(*std::get<Table*>(r.At(0)), "req") == Cell{std::string{"getCurrentLeagueGroupData"}}) ++asked;
                take(r);
            };
            const auto shown = [&] {
                run.stack.clear();
                return run.Run({Rounds[b].ready, {Rounds[b].show, Rounds[b].stay}}) == Rounds[b].show;
            };
            Table& league = run.New();
            run.Set(league, "end_time", std::string{"2026-12-28T00:00:00Z"});
            run.Set(run.self, "Data", &run.New());
            run.Set(run.self, "League", &league);
            if (offline) run.Set(run.self, "fake_league", &league);
            if (!shown()) return In(b, "a league that goes on is not refreshed");
            for (int frame = 0; frame < 120; ++frame) {
                run.stack.clear();
                run.Run({Rounds[b].over, {Rounds[b].end}});
                if (run.stack.size() != 1) return In(b, "the stack is left with " + std::to_string(run.stack.size()));
            }
            if (asked != (offline ? 0 : 1)) return In(b, "a round that ended asks " + std::to_string(asked) + " times for the next league");
            if (!offline && told == 0) return In(b, "the end of the round is not told");
            if (shown() == offline) return In(b, offline ? "a league that was not asked for is shown" : "the next league is not shown");
            run.self.fields.erase(kLeagueOverRefresh);
            if (shown()) return In(b, "the result is gone before the next league was asked for");
        }
    }
    return {};
}

std::vector<uint8_t> Inflate(const uint8_t* packed, size_t size, size_t inflated) {
    std::vector<uint8_t> out(inflated);
    uLongf length = uLongf(inflated);
    if (uncompress(out.data(), &length, packed, uLong(size)) != Z_OK || length != inflated) throw std::runtime_error("a text block does not inflate");
    return out;
}
std::string Installed(const std::string& build) {
    g_laid.clear();
    char detail[160] = "";
    int complete = 1;
    const int done = aln_text_fix_install((std::string{ALN_SOURCE_DIR} + "/game/prepared/" + build).c_str(), build.c_str(), &complete, detail, sizeof(detail));
    if (complete != (done > 0)) return "completeness " + std::to_string(complete) + " with " + std::to_string(done);
    return std::to_string(done) + (done < 0 ? std::string{" "} + detail : "");
}
using Texts = std::vector<std::pair<uint32_t, std::string>>;
/// The texts of a language in their order, each with its key: from the 16th byte on the key, a zero, how many places the text
/// marks, four bytes for each, the text and a zero.
Texts TextsOf(const std::vector<uint8_t>& block) {
    Texts texts;
    for (size_t at = 16; at < block.size();) {
        const size_t text = at + 6 < block.size() ? at + 6 + 4 * size_t{block[at + 5]} : block.size();
        const auto end = text < block.size() ? std::find(block.begin() + std::ptrdiff_t(text), block.end(), 0) : block.end();
        if (end == block.end() || block[at + 4]) throw std::runtime_error("the texts of a language cannot be told apart");
        texts.emplace_back(Get32(&block[at]), std::string(block.begin() + std::ptrdiff_t(at + 6), end));
        at = size_t(end - block.begin()) + 1;
    }
    return texts;
}
constexpr size_t kNowhere = size_t(-1);
/// Where a text stands, or kNowhere unless it is there once.
size_t PlaceOf(const Texts& texts, uint32_t key) {
    size_t place = kNowhere;
    for (size_t i = 0; i < texts.size(); ++i)
        if (texts[i].first == key && std::exchange(place, i) != kNowhere) return kNowhere;
    return place;
}
std::string TextAt(const Texts& texts, size_t place) { return place == kNowhere ? "no text" : texts[place].second; }

/// The key of a text by the name the build's own scripts ask for it with; the blocks keep it with its bytes turned round.
uint32_t KeyOf(size_t build, const std::string& name) {
    static std::map<size_t, Runner> scripts;
    const uint32_t hash = scripts.try_emplace(build, Original(Builds[build])).first->second.Name(name);
    return hash >> 24 | (hash >> 8 & 0xff00) | (hash << 8 & 0xff0000) | hash << 24;
}
uint32_t LeagueKey(size_t name) {
    return KeyOf(0, "menu__league__tier" + std::to_string(name % 9) + (name < 9 ? "_title" : ""));
}

std::vector<uint8_t> ReadTexts(size_t build, uint64_t block, size_t zsize, size_t dsize) {
    std::ifstream stream(std::string{ALN_SOURCE_DIR} + "/game/prepared/" + Builds[build] + "/stream.dat", std::ios::binary);
    std::vector<uint8_t> packed(zsize);
    stream.seekg(std::streamoff(block + ALN_TEXT_FIX_PAYLOAD));
    stream.read(reinterpret_cast<char*>(packed.data()), std::streamsize(packed.size()));
    return Inflate(packed.data(), packed.size(), dsize);
}

/// The languages of 1.06, in the order the older builds have them too.
struct OfficialBlock {
    uint64_t block;
    uint32_t zsize, dsize;
};
constexpr size_t kLanguages = 18, kEnglish = 4, kJapanese = 9, kKorean = 10, kDutch = 12, kNorwegian = 13;
constexpr OfficialBlock OfficialBlocks[kLanguages] = {
    {0x3ca74900, 78908, 188849}, {0x3ca87d80, 75195, 165554}, {0x3ca9a380, 78222, 181161}, {0x3caad540, 82599, 196679}, {0x3cac1840, 86513, 200100}, {0x3cad6a80, 79165, 191417},
    {0x3caea000, 78576, 183122}, {0x3cafd340, 82510, 202197}, {0x3cb115c0, 81722, 196447}, {0x3cb25540, 73960, 201389}, {0x3cb37680, 78778, 205042}, {0x3cb4aa80, 79804, 192821},
    {0x3cb5e280, 77041, 182158}, {0x3cb70fc0, 78094, 182287}, {0x3cb84100, 82950, 188215}, {0x3cb98540, 79339, 190566}, {0x3cbabb80, 88817, 269431}, {0x3cbc16c0, 78065, 183725}};
const Texts& OfficialTexts(size_t language) {
    static Texts read[kLanguages];
    const OfficialBlock& from = OfficialBlocks[language];
    if (read[language].empty()) read[language] = TextsOf(ReadTexts(2, from.block, from.zsize, from.dsize));
    return read[language];
}
/// A name of 1.06 without the blank or the new line that ends some of them.
std::string OfficialName(size_t language, uint32_t key) {
    const Texts& texts = OfficialTexts(language);
    const size_t place = PlaceOf(texts, key);
    if (place == kNowhere) throw std::runtime_error("1.06 has no such text in language " + std::to_string(language));
    return texts[place].second.substr(0, texts[place].second.find_last_not_of(" \n") + 1);
}
/// The name a league (0 to 8) or a division (9 to 17) should have: that of 1.06, but for those too long for the room of 1.00.
std::string WantedName(size_t language, size_t name) {
    constexpr const char* kNorwegianNames[] = {"Bronse", "Sølv", "Gull", "Platina", "Diamant", "Kriger", "Ekspert", "Mester", "Elite"};
    if (language == kNorwegian) return kNorwegianNames[name % 9];
    if (language == kDutch && name < 9) return OfficialName(language, LeagueKey(name + 9));
    if (language == kJapanese && name == 16) return "マスター";
    if (language == kKorean && name == 11) return "골드";
    return OfficialName(language, LeagueKey(name));
}

struct Language {
    const AlnLeagueNames* names;
    Texts old, now;
    std::string broken; // why the game could not read the block of the port
};
struct Languages {
    std::string refused; // what the installer says instead of the number of its languages
    std::vector<Language> all;
};
Languages InstallLanguages(size_t b) {
    Languages read;
    size_t count = 0;
    const AlnLeagueNames* names = aln_league_names(Builds[b], &count);
    if (const std::string done = Installed(Builds[b]); done != std::to_string(kLanguages) || g_laid.size() != 2 * kLanguages || count != kLanguages) {
        read.refused = "languages with names: " + done;
        return read;
    }
    for (size_t i = 0; i < count; ++i) {
        Language& language = read.all.emplace_back(Language{names + i, TextsOf(ReadTexts(b, names[i].block, names[i].zsize, names[i].dsize)), {}, {}});
        const auto sizes = std::ranges::find(g_laid, names[i].block + 4, &Laid::offset), payload = std::ranges::find(g_laid, names[i].block + ALN_TEXT_FIX_PAYLOAD, &Laid::offset);
        if (sizes == g_laid.end() || payload == g_laid.end() || sizes->bytes.size() != 8 || Get32(sizes->bytes.data()) != payload->bytes.size() ||
            ALN_TEXT_FIX_PAYLOAD + payload->bytes.size() > size_t{names[i].units} * 64) {
            language.broken = "the block is written wrong";
            continue;
        }
        const std::vector<uint8_t> after = Inflate(payload->bytes.data(), payload->bytes.size(), Get32(sizes->bytes.data() + 4));
        if (Get32(&after[8]) != after.size()) language.broken = "the block's own size is wrong";
        try {
            language.now = TextsOf(after);
        } catch (const std::runtime_error& error) {
            language.broken = error.what();
        }
    }
    return read;
}
const Languages& LanguagesOf(size_t b) {
    static Languages plain[2], changed;
    if (g_active_mutant.load()) return changed = InstallLanguages(b);
    if (plain[b].all.empty()) plain[b] = InstallLanguages(b);
    return plain[b];
}

/// What is wrong in all languages of a build: each of them by its number, and the first few texts in full.
class Faults {
public:
    explicit Faults(size_t build_) : build{build_} {}
    void Add(size_t language, const std::string& what) {
        if (languages.empty() || languages.back() != language) languages.push_back(language);
        if (++count <= kShown) shown += "; language " + std::to_string(language) + ": " + what;
    }
    /// A text with its places in the block before and after the port, and what each side of the change has.
    void Add(size_t language, const char* purpose, uint32_t key, const Language& texts, const std::string& wanted) {
        const size_t before = PlaceOf(texts.old, key), now = PlaceOf(texts.now, key);
        char id[80];
        std::snprintf(id, sizeof(id), "%08x (text %d, now %d)", unsigned(key), int(before), int(now));
        Add(language, std::string{purpose} + " " + id + " was \"" + TextAt(texts.old, before) + "\", wanted \"" + wanted + "\", is \"" + TextAt(texts.now, now) + "\"");
    }
    std::string Text() const {
        if (!count) return {};
        std::string numbers;
        for (const size_t language : languages) numbers += " " + std::to_string(language);
        std::string readable = shown;
        std::ranges::replace_if(readable, [](char c) { return uint8_t(c) < 0x20; }, '.');
        return In(build, std::to_string(count) + " texts are wrong in languages" + numbers + readable + (count > kShown ? "; and " + std::to_string(count - kShown) + " more" : ""));
    }

private:
    static constexpr size_t kShown = 6;
    size_t build, count = 0;
    std::vector<size_t> languages;
    std::string shown;
};

std::string LeaguesHaveNames() {
    const Languages& languages = LanguagesOf(0);
    if (!languages.refused.empty()) return In(0, languages.refused);
    Faults faults(0);
    for (size_t i = 0; i < kLanguages; ++i) {
        const Language& language = languages.all[i];
        for (size_t name = 0; name < ALN_LEAGUE_NAMES; ++name) {
            const uint32_t key = LeagueKey(name);
            const std::string numbered = "TIER" + std::to_string(name % 9) + (name < 9 ? " LEAGUE" : "");
            if (i == kEnglish && TextAt(language.old, PlaceOf(language.old, key)) != numbered) return In(0, "the released English block has no " + numbered + " under that name");
            if (const std::string wanted = WantedName(i, name); TextAt(language.now, PlaceOf(language.now, key)) != wanted) faults.Add(i, name < 9 ? "league" : "division", key, language, wanted);
        }
        for (size_t first = 0; first < ALN_LEAGUE_NAMES; first += 9) {
            std::set<std::string> names;
            for (size_t name = first; name < first + 9; ++name) names.insert(TextAt(language.now, PlaceOf(language.now, LeagueKey(name))));
            if (names.size() != 9) faults.Add(i, "two leagues share a name");
        }
    }
    return faults.Text();
}

/// The table of names the scripts of each build make for the League screen: which text each league and division asks for.
std::string LeaguesAskForTheirNames() {
    constexpr uint32_t starts[] = {0x22bf01, 0x232d18, 0x2287f2}, kLength = 0x1c2, kTranslate = 12;
    for (size_t b = 0; b < std::size(Builds); ++b) {
        const std::vector<uint8_t>& block = Original(Builds[b]);
        Runner run{block};
        run.functions[Get32(&block[Get32(&block[0x14]) + starts[b] + kTranslate])] = [](Runner& r) { r.Pop(); };
        Table& names = run.New();
        run.stack.assign(1, &names);
        run.Run({starts[b], {starts[b] + kLength}});
        for (int i = 0; i < 9; ++i)
            for (const bool title : {true, false}) {
                const std::string field = "LEAGUE" + std::to_string(i) + (title ? "_TITLE" : ""), wanted = "menu__league__tier" + std::to_string(i) + (title ? "_title" : "");
                if (run.Get(names, field) != Cell{wanted}) return In(b, field + " is another text than " + wanted);
                if (KeyOf(b, wanted) != LeagueKey(size_t(i) + (title ? 0 : 9))) return In(b, wanted + " has another key");
            }
    }
    return {};
}

std::string SixthLevelHasItsName() {
    for (const size_t b : {1, 0}) {
        const Languages& languages = LanguagesOf(b);
        if (!languages.refused.empty()) return In(b, languages.refused);
        Faults faults(b);
        const uint32_t key = KeyOf(2, "menu__missions__difficulty_level6");
        for (size_t i = 0; i < kLanguages; ++i) {
            const Language& language = languages.all[i];
            const std::string wanted = OfficialName(i, key);
            if (PlaceOf(language.old, key) != kNowhere || TextAt(language.now, PlaceOf(language.now, key)) != wanted) faults.Add(i, "the sixth level", key, language, wanted);
        }
        if (std::string wrong = faults.Text(); !wrong.empty()) return wrong;
    }
    return {};
}

/// The names the difficulty screen of an older build asks for, from its first level to its sixth, by running the table itself.
std::vector<std::string> LevelNamesAskedFor(size_t b) {
    constexpr uint32_t kFrom[] = {0x236ddd, 0x23de52}, kTo[] = {0x236e28, 0x23de9d}, kTranslate[] = {0x236de8, 0x23de5d};
    std::vector<uint8_t> block = Original(Builds[b]);
    const size_t size = block.size();
    block.resize(size + build_parity_script_extra());
    const char* why = "";
    const size_t patched = build_parity_script_patch(block.data(), size, block.size(), Builds[b], PARITY_DIFFICULTIES, &why);
    if (!patched) throw std::runtime_error(std::string{Builds[b]} + ": " + why);
    block.resize(patched);
    Runner run{block};
    GiveLists(run);
    for (const auto& [field, hash] : {std::pair{"DIFFICULTY_LEVEL4", 0x0ceaf985u}, std::pair{"DIFFICULTY_LEVEL5", 0x1292a360u}, std::pair{"DIFFICULTY_LEVEL6", 0x7c6b9cbeu}})
        run.Know(field, hash);
    run.functions[Get32(&block[Get32(&block[0x14]) + kTranslate[b] + 1])] = [](Runner& r) {
        r.Pop();
        const std::string key = r.Pop<std::string>();
        r.Push(key);
    };
    Table& names = run.New();
    run.stack.assign(1, &names);
    run.Run({kFrom[b], {kTo[b]}});
    std::vector<std::string> asked;
    for (int level = 1; level <= 6; ++level) asked.push_back(std::get<std::string>(run.Get(names, "DIFFICULTY_LEVEL" + std::to_string(level))));
    return asked;
}

std::string LevelsHaveTheirNames() {
    for (const size_t b : {1, 0}) {
        const std::vector<std::string> asked = LevelNamesAskedFor(b);
        for (int level = 0; level < 6; ++level)
            if (const std::string wanted = "menu__missions__difficulty_level" + std::to_string(level + 1); asked[size_t(level)] != wanted)
                return In(b, "level " + std::to_string(level + 1) + " asks for " + asked[size_t(level)]);
        const Languages& languages = LanguagesOf(b);
        if (!languages.refused.empty()) return In(b, languages.refused);
        Faults faults(b);
        for (size_t i = 0; i < kLanguages; ++i) {
            const Language& language = languages.all[i];
            if (!language.broken.empty()) {
                faults.Add(i, language.broken);
                continue;
            }
            for (int level = 0; level < 6; ++level) {
                const uint32_t key = KeyOf(2, asked[size_t(level)]);
                const std::string wanted = OfficialName(i, key);
                if (const std::string is = TextAt(language.now, PlaceOf(language.now, key)); is.substr(0, is.find_last_not_of(" \n") + 1) != wanted)
                    faults.Add(i, ("level " + std::to_string(level + 1)).c_str(), key, language, wanted);
            }
        }
        if (std::string wrong = faults.Text(); !wrong.empty()) return wrong;
    }
    return {};
}

/// The port's own words in 1.00, behind the button they start with, which the block counts as a marked place.
std::string WordsHaveTheirButton(const char* purpose, const char* name, const std::string& button, const char* AlnLeagueNames::*words) {
    const Languages& languages = LanguagesOf(0);
    if (!languages.refused.empty()) return In(0, languages.refused);
    Faults faults(0);
    const uint32_t key = KeyOf(0, name);
    for (size_t i = 0; i < kLanguages; ++i) {
        const Language& language = languages.all[i];
        const char* text = language.names->*words;
        if (!text || !*text) faults.Add(i, std::string{purpose} + " have no words");
        const std::string wanted = std::string(3, '\0') + char(button.size()) + button + " " + (text ? text : "");
        if (PlaceOf(language.old, key) != kNowhere || TextAt(language.now, PlaceOf(language.now, key)) != wanted) faults.Add(i, purpose, key, language, wanted);
    }
    return faults.Text();
}
std::string CoreHasItsWords() { return WordsHaveTheirButton("the words for taking out a core", "remove_core_highlight", "<<CTRL_SQUARE>>", &AlnLeagueNames::remove_core); }
std::string SquadHasItsWords() { return WordsHaveTheirButton("the words for making a squad", "Squad_Prompt", "<<CTRL_TRIANGLE>>", &AlnLeagueNames::make_squad); }

/// Every other text of a language keeps its words and its place in the row; CUSA04430 keeps the league names of its region.
std::string OtherTextsStay() {
    constexpr size_t kMostDropped = 16;
    for (const size_t b : {1, 0}) {
        const Languages& languages = LanguagesOf(b);
        if (!languages.refused.empty()) return In(b, languages.refused);
        std::set<uint32_t> named, added;
        for (const char* level : {"4", "5", "6"}) added.insert(KeyOf(2, std::string{"menu__missions__difficulty_level"} + level));
        for (size_t name = 0; b == 0 && name < ALN_LEAGUE_NAMES; ++name) named.insert(LeagueKey(name));
        if (b == 0) added.insert({KeyOf(0, "remove_core_highlight"), KeyOf(0, "Squad_Prompt")});
        Faults faults(b);
        for (size_t i = 0; i < kLanguages; ++i) {
            const auto& [names, old, now, broken] = languages.all[i];
            if (!broken.empty()) faults.Add(i, broken);
            size_t at = 0, dropped = 0, fixed = 0;
            for (const auto& [key, text] : old) {
                if (at < now.size() && now[at].first == key) {
                    const bool renamed = named.contains(key) || (languages.all[i].names->professional && key == KeyOf(2, "menu__missions__difficulty_level2"));
                    if (now[at].second != text && !renamed && ++fixed > size_t{names->block == 0x3c053c00 || names->block == 0x3c16d200}) faults.Add(i, "another text", key, languages.all[i], text);
                    ++at;
                } else if (text != "NOT USED IN GAME" || ++dropped > kMostDropped) {
                    faults.Add(i, "a text that is gone", key, languages.all[i], text);
                }
            }
            std::set<uint32_t> last;
            for (; at < now.size(); ++at) last.insert(now[at].first);
            if (last != added) faults.Add(i, std::to_string(last.size()) + " texts are added");
        }
        if (std::string wrong = faults.Text(); !wrong.empty()) return wrong;
    }
    return {};
}
std::string OfficialTextsStay() {
    if (const std::string done = Installed(Builds[2]); done != "0" || !g_laid.empty()) return In(2, "texts are changed: " + done);
    return {};
}

std::string NamesAreRefusedWhereTheyDoNotFit() {
    size_t count = 0;
    const AlnLeagueNames* names = aln_league_names(Builds[0], &count);
    std::vector<uint8_t> text(16, 0);
    if (aln_league_names_apply(text.data(), text.size(), text.size(), names) || aln_league_names_apply(nullptr, 64, 64, names)) return "a block without the texts is changed";
    std::vector<uint8_t> block = ReadTexts(0, names[kEnglish].block, names[kEnglish].zsize, names[kEnglish].dsize);
    const size_t size = block.size();
    block.resize(size + 4096);
    size_t made = 0;
    for (size_t room = size; !made; ++room) {
        if (room == block.size()) return "names never fit";
        std::vector<uint8_t> copy = block;
        made = aln_league_names_apply(copy.data(), size, room, names + kEnglish);
        if (made > room) return "names are written past the end of the block";
    }
    return {};
}

struct Value {
    const char *name, *field;
    uint32_t at[3];
    double fixed;
};
constexpr Value ArchVile[] = {
    {"min_pursuit_time", "min_pursuit_time", {0x598c97, 0x5a6b35, 0x404123}, 3},
    {"attack_time", "attack_time", {0x598caf, 0x5a6b4d, 0x40413b}, 5.4},
    {"max_attack_range", "max_attack_range", {0x598d30, 0x5a6bce, 0x4041bc}, 20},
};
double ValueAt(Runner& run, const char* field, uint32_t at) {
    Table& props = run.New();
    run.stack.assign(1, &props);
    run.Run({at, {at + 9, at + 12}});
    return std::get<double>(run.Get(props, field));
}
constexpr uint32_t BossSpawn[] = {0x530e13, 0x53dc1b, 0x395bdc};
std::string EnemiesHaveTheLastValues() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        for (const Value& value : ArchVile)
            if (const double seen = ValueAt(run, value.field, value.at[b]); std::abs(seen - value.fixed) > 0.001) return In(b, std::string{"Arch Vile "} + value.name + " is " + std::to_string(seen));
        run.stack.clear();
        run.Run({BossSpawn[b], {BossSpawn[b] + 8}});
        if (!std::get<bool>(run.Get(run.self, "high_priority_spawn"))) return In(b, "a hive boss waits for other enemies");
    }
    return {};
}

const std::vector<uint32_t> SecondUpgrades[] = {
    {0x118d89, 0x11adfd, 0x11bc34, 0x11c986, 0x11e1a1, 0x11f270, 0x11f721, 0x11fbd2, 0x1220b7},
    {0x121142, 0x1231b6, 0x123fed, 0x124d3f, 0x126b58, 0x127c9a, 0x12814b, 0x1285fc, 0x12aae1},
    {0x14ad39, 0x14cedd, 0x14dd41, 0x14e1f2, 0x14ef4c, 0x14f407, 0x14fc8e, 0x150db0, 0x151261, 0x151712, 0x153c4c},
};
std::string WeaponsHaveTheLastChances() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        for (const uint32_t at : SecondUpgrades[b])
            if (const double seen = ValueAt(run, "prob", at); seen != 0.75) return In(b, "a weapon's second upgrade has the chance " + std::to_string(seen));
    }
    return {};
}

constexpr uint32_t Layers[][5] = {
    {0xc31f6, 0xc3547, 0xc3698, 0x488ea6, 0x4d571e}, {0xc6e76, 0xc71c7, 0xc7318, 0x49138b, 0x4df9d0}, {0xda5d8, 0xda929, 0xdaaa7, 0x2e2ac1, 0x334b12}};
std::string SceneryIsOnItsLayer() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        for (const uint32_t at : Layers[b]) {
            run.stack.clear();
            run.Run({at, {at + 2}});
            if (const double layer = run.Pop<double>(); layer != 2) return In(b, "scenery is on layer " + std::to_string(int(layer)));
        }
    }
    return {};
}

struct UnlockSite {
    uint32_t start, opened, waits;
};
constexpr UnlockSite Unlocks[] = {{0x6dfae3, 0x6dfa29, 0x6dfa73}, {0x6f1ed6, 0x6f1e1c, 0x6f1e66}, {0x55d817, 0x55d75d, 0x55d7a7}};
constexpr uint32_t Focus[] = {0x534e7b, 0x54211d, 0x39c2f4};
std::string MenusHaveTheLastValues() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        run.natives["time_in_state"] = [](Runner& r) { r.Push(1.0); };
        run.stack.clear();
        if (run.Run({Unlocks[b].start, {Unlocks[b].opened, Unlocks[b].waits}}) != Unlocks[b].opened) return In(b, "an unlocked place on the map stays shut for a second");
        run.stack.clear();
        run.Run({Focus[b], {Focus[b] + 5}});
        if (const double z = run.Pop<double>(); std::abs(z - 0.02) > 0.0001) return In(b, "the menu focus lies " + std::to_string(z) + " from its row");
    }
    return {};
}

/// The places of a fix that stands in many copies of one routine, from the patch's own table.
std::vector<const ParityEdit*> EditsNamed(size_t build, const char* start) {
    size_t count = 0;
    const ParityEdit* edits = build_parity_script_edits(Builds[build], PARITY_OFFICIAL_FIXES, &count);
    std::vector<const ParityEdit*> found;
    for (size_t i = 0; i < count; ++i)
        if (std::string_view{edits[i].name}.starts_with(start)) found.push_back(&edits[i]);
    return found;
}

struct TrophySite {
    uint32_t start, end;
    size_t counter, dropped, target, damage; // places on the stack
};
std::string ExplosivesCountKills() {
    const size_t copies[] = {19, 20};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        std::vector<TrophySite> sites = {{0xbf728, 0xc0c72, 14, 11, 10, 6}, {0x19fd5f, 0x1a08b7, 14, 11, 10, 6}, {0x43f5cc, 0x440919, 14, 11, 10, 6},
                                         {0x494fa1, 0x4962ee, 14, 11, 10, 6}, {0x3480c8, 0x349151, 9, 6, 5, 1}, {0x38260b, 0x3837cb, 9, 6, 5, 1}};
        if (b < 2) {
            sites.clear();
            const std::vector<uint8_t>& block = Original(Builds[b]);
            for (const ParityEdit* edit : EditsNamed(b, "explosive trophy counts kills ")) {
                const bool wide = std::string_view{edit->before}.starts_with("0b0e");
                const uint32_t end = Get32(&block[Get32(&block[0x14]) + edit->at + 10]);
                sites.push_back(wide ? TrophySite{edit->at - 2, end, 14, 11, 10, 6} : TrophySite{edit->at - 2, end, 9, 6, 5, 1});
            }
            if (sites.size() != copies[b]) return In(b, std::to_string(sites.size()) + " places count for the trophy");
        }
        Runner run = Patched(b);
        run.natives["max"] = [](Runner& r) { r.Push(std::max(r.Pop<double>(), r.Pop<double>())); };
        struct { const char* what; const char* part; double health, share; bool counts; } const hits[] = {
            {"killed", "_health", 5, 0, true}, {"hurt", "_health", 50, 0, false}, {"killed to the point", "_health", 10, 0, true},
            {"killed on another PC", "_health_vis", 100, 0.05, true}, {"hurt on another PC", "_health_vis", 100, 0.5, false}};
        for (const TrophySite& site : sites)
            for (const auto& hit : hits) {
                Table &alien = run.New(), &health = run.New();
                run.Set(alien, hit.part, &health);
                run.Set(health, hit.share == 0 ? "hitpoints" : "max_hitpoints", hit.health);
                if (hit.share != 0) run.Set(health, "health_percent", hit.share);
                run.stack.assign(40, 0.0);
                run.At(site.target) = &alien, run.At(site.damage) = 10.0, run.At(site.counter) = 3.0;
                run.Run({site.start, {site.end}});
                const double seen = std::get<double>(run.At(site.counter - site.dropped));
                if (run.stack.size() != 40 - site.dropped || seen != (hit.counts ? 4 : 3))
                    return In(b, std::string{"an alien "} + hit.what + (seen == 3 ? " does not count" : " counts") + " for the trophy at " + std::to_string(site.start));
            }
    }
    return {};
}

std::string EmptyWeaponClicksInTurn() {
    constexpr uint32_t starts[] = {0x98ed3, 0x9cb11, 0xaf1be};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        int sounds = 0;
        run.natives["mtx_offset"] = [](Runner&) {};
        run.natives["vec3_up"] = [](Runner& r) { r.Push(0.0); };
        run.natives["wwise_trigger_event_3d"] = [&sounds](Runner& r) { r.stack.resize(r.stack.size() - 3), ++sounds; };
        for (const char* weapon : {"launcher", "machine_gun", "flamethrower", "powershot", "revolver", "shotgun", "xenorifle", "energy_gun", "smg"}) {
            run.self.fields.clear();
            run.Set(run.self, "name", std::string{weapon});
            run.Set(run.self, "transform", 0.0);
            if (b == 2) run.Set(run.self, "last_out_of_ammo_time", -1.0);
            sounds = 0;
            for (int frame = 0; frame < 60; ++frame) {
                run.Set(run.self, "time_alive", 1 + frame / 60.0);
                run.stack.clear();
                run.Run({starts[b], {}});
            }
            if (sounds != 5) return In(b, std::string{"an empty "} + weapon + " clicks " + std::to_string(sounds) + " times in a second");
        }
    }
    return {};
}

std::string DeadPlayersGetNoPrompt() {
    struct { uint32_t start, prompt, none; } const sites[2][3] = {{{0xaf922, 0xaee1f, 0xaf910}, {0xb3594, 0xb2a91, 0xb3582}, {0xc66e0, 0xc5bb0, 0xc6686}},
                                                                  {{0x48ae91, 0x48a78c, 0x48ae7f}, {0x4933de, 0x492cd9, 0x4933cc}, {0x2e4dd1, 0x2e469f, 0x2e4d77}}};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        run.Set(run.self, "disable_for_invader", true);
        for (const auto& site : sites)
            for (const bool alive : {true, false})
                for (const bool invader : {false, true}) {
                    Table& player = run.New();
                    run.Set(player, "alive", alive);
                    if (invader) run.Set(player, "is_invader", true);
                    run.stack = {1.0, 2.0, 3.0, &player};
                    const bool prompt = run.Run({site[b].start, {site[b].prompt, site[b].none}}) == site[b].prompt;
                    if (prompt != (alive && !invader)) return In(b, std::string{alive ? "a living " : "a dead "} + (invader ? "invader" : "player") + (prompt ? " gets a prompt" : " gets no prompt"));
                }
    }
    return {};
}

std::string HavreLeavesOnARestart() {
    constexpr uint32_t sites[][3][2] = {{{0x59a3ad, 0x59a3bd}, {0x5a8248, 0x5a8258}, {0x405836, 0x40584e}}, {{0x59a424, 0x59a434}, {0x5a82bf, 0x5a82cf}, {0x4058b5, 0x4058cd}},
                                        {{0x5a3ae0, 0x5a3af2}, {0x5b1a08, 0x5b1a1a}, {0x40f012, 0x40f02c}}};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        for (const auto& site : sites) {
            Table& props = run.New();
            run.stack = {&props};
            run.Run({site[b][0], {site[b][1]}});
            const Cell stays = run.Get(props, "persist_on_restart");
            if (!std::holds_alternative<bool>(stays) || std::get<bool>(stays)) return In(b, "a captain of Havre stays after a restart");
        }
    }
    return {};
}

std::string NegativeBonusesHaveALimit() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        std::vector<uint32_t> starts = {0x23aca};
        if (b < 2) {
            starts.clear();
            for (const ParityEdit* edit : EditsNamed(b, "negative bonus stays within its value ")) starts.push_back(edit->at);
            if (starts.size() != 10) return In(b, std::to_string(starts.size()) + " places give a bonus");
        }
        Runner run = Patched(b);
        run.natives["clamp"] = [](Runner& r) { const double high = r.Pop<double>(), low = r.Pop<double>(); r.Push(std::max(low, std::min(high, r.Pop<double>()))); };
        for (const uint32_t start : starts)
            for (const double delta : {-50.0, -20.0, -5.0, 0.0, 5.0, 50.0}) {
                Table &bonus = run.New(), &item = run.New();
                run.Set(bonus, "value", 20.0);
                run.Set(bonus, "delta", delta);
                run.stack = {&item, 0.0, 0.0, 0.0, 0.0, 0.0, &bonus};
                run.Run({start, b == 2 ? std::set<uint32_t>{0x23ae2, 0x23b9f} : std::set<uint32_t>{start + 7}});
                if (const double seen = std::get<double>(run.Get(bonus, "delta")); seen != std::max(delta, -20.0)) return In(b, "a bonus of " + std::to_string(int(delta)) + " on 20 is " + std::to_string(int(seen)));
            }
    }
    return {};
}

std::string RewardRoomsGiveTheirs() {
    struct { uint32_t start, event, mission; } const sites[] = {{0x62af14, 0x629d6b, 0x62a0c7}, {0x639bf3, 0x638a4a, 0x638da6}, {0x49fe8f, 0x49ed06, 0}};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        int given = 0;
        Table &mission = run.New(), &extra = run.New();
        run.functions[sites[b].event] = [&given](Runner& r) { given += r.Pop<std::string>() == "ufo_spawn_reward", r.Push({}); };
        if (sites[b].mission) run.functions[sites[b].mission] = [&mission](Runner& r) { r.Push(&mission); };
        for (const bool ufo : {true, false})
            for (const bool room : {true, false}) {
                given = 0;
                run.Set(extra, "ufo", ufo);
                run.Set(mission, "extra_params", &extra);
                run.Set(run.self, "is_reward", room);
                run.stack.clear();
                run.Run({sites[b].start, {}});
                if (given != (room ? 1 : 0)) return In(b, std::string{room ? "a reward room" : "another room"} + (ufo ? " of a UFO" : " of another mission") + " gives " + std::to_string(given) + " rewards");
            }
    }
    return {};
}

std::string MusicFollowsAliens() {
    struct { uint32_t start, on, none; } const sites[] = {{0x49c35b, 0x49c38d, 0x49c2fc}, {0x4a573f, 0x4a5771, 0x4a56e0}, {0x2f6dce, 0x2f6dff, 0x2f6d6f}};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        run.natives["extconfig_get_alien_parameter"] = [](Runner& r) { r.stack.resize(r.stack.size() - 3), r.Push(100.0); };
        for (const bool alien : {true, false}) {
            Table &target = run.New(), &props = run.New();
            run.Set(target, "tag", std::string{alien ? "alien" : "crate"});
            run.Set(target, "props", &props);
            run.Set(props, "config_name", std::string{"brute"});
            run.stack = {1.0, 2.0, &target};
            if ((run.Run({sites[b].start, {sites[b].on, sites[b].none}}) == sites[b].on) != alien) return In(b, alien ? "an alien makes no combat music" : "a crate makes combat music");
        }
    }
    return {};
}

/// The Arch Vile's attack: when it is over, by the time in the state, the target's distance and when it was seen.
std::string ArchVileKeepsItsAttack() {
    constexpr uint32_t starts[] = {0x2259b9, 0x22c751, 0x221ed4};
    std::vector<std::string> seen[3];
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run = Patched(b);
        run.natives["mtx_offset"] = [](Runner&) {};
        run.natives["distance_between_xz"] = [](Runner& r) { r.Push(std::abs(r.Pop<double>() - r.Pop<double>())); };
        for (const double state : {0.1, 0.3, 0.6, 1.1})
            for (const double distance : {5.0, 15.0})
                for (const double range : {0.0, 0.1, 0.5})
                    for (const double sight : {0.1, 0.5})
                        for (const double alive : {0.1, 3.0}) {
                            run.natives["time_in_state"] = [state](Runner& r) { r.Push(state); };
                            run.self.fields.clear();
                            Table &props = run.New(), &eyes = run.New();
                            run.Set(props, "attack_time", 1.0), run.Set(props, "max_attack_range", 10.0);
                            run.Set(eyes, "last_seen_pos", distance), run.Set(eyes, "target_seen_time", alive - sight);
                            run.Set(run.self, "time_alive", alive), run.Set(run.self, "transform", 0.0);
                            run.Set(run.self, "props", &props), run.Set(run.self, "_sight", &eyes);
                            if (range != 0) run.self.fields[0x489cd8c2] = alive - range; // last_range_time, a name 1.00 does not have
                            run.stack.clear();
                            run.Run({starts[b], {}});
                            seen[b].push_back(std::string{run.ended ? "over " : "goes on "} + std::to_string(state) + " s into its attack, target " + std::to_string(int(distance)) + " away");
                        }
        if (seen[b] != seen[0]) {
            const auto other = std::ranges::mismatch(seen[0], seen[b]);
            return "the Arch Vile's attack is " + *other.in1 + " in 1.00 and " + *other.in2 + " in " + Builds[b];
        }
    }
    return {};
}

/// One look of a poison cloud at its targets: where it goes through them, what one of them is hurt or spared at, and its end.
struct CloudSite {
    uint32_t loop, hurt, spared, end;
};
constexpr CloudSite Clouds[] = {{0x4b6146, 0x4b61cc, 0x4b6427, 0x4b6049}, {0x4bf91b, 0x4bf9a1, 0x4bfbfc, 0x4bf81e}, {0x313fac, 0x314031, 0x3142a8, 0x313eaf}};
constexpr uint32_t kOfficialInterval = 0x313ea1;
constexpr float kSteps[] = {float(1 / 29.97), float(1 / 59.94)}; // Original 30 and Enhanced 60

struct Target {
    Table* table;
    float age;
};
class Cloud {
public:
    Cloud(std::vector<uint8_t> block, size_t build, float step) : site{Clouds[build]}, run{std::move(block)} {
        run.single = true;
        run.Set(run.self, "dps", 40.0);
        run.natives["delta_t"] = [step](Runner& r) { r.Push(double(step)); };
        if (build != 2) return;
        run.Run({kOfficialInterval, {kOfficialInterval + 5}});
        interval = run.Pop();
    }
    Cloud(const Cloud&) = delete;
    Table& NewTarget() { return run.New(); }
    void Set(Table& target, const char* field, bool value) { run.Set(target, field, value); }

    /// The damage each target is sent in one step of the simulation; 0 where none is.
    std::vector<double> Step(const std::vector<Target>& targets, float age) {
        stated::List inside;
        for (const Target& target : targets) run.Set(*target.table, "time_alive", double(target.age)), inside.push_back(target.table);
        run.Set(run.self, "time_alive", double(age));
        run.stack.assign(1, interval);
        run.stack.resize(8);
        run.Push(std::move(inside));
        std::vector<double> sent(targets.size());
        for (uint32_t at = run.Run({site.loop, {site.hurt, site.end}}); at == site.hurt; at = run.Run({site.spared, {site.hurt, site.end}})) {
            const double damage = run.Pop<double>();
            const Table* hurt = run.Pop<Table*>();
            for (size_t i = 0; i < targets.size(); ++i) sent[i] += targets[i].table == hurt ? damage : 0;
        }
        if (run.stack.size() != 1) throw std::runtime_error("a poison cloud leaves the stack changed");
        return sent;
    }

private:
    const CloudSite& site;
    Runner run;
    Cell interval;
};

/// A target of a cloud: its age when it is first watched, and from when to when, in seconds, it stands in the cloud.
struct Visitor {
    double age, enters = 0, leaves = 1e9, returns = 1e9;
    bool friendly = false, unhurt = false;
};
struct Hit {
    float age;
    double damage;
    bool operator==(const Hit&) const = default;
};
/// Targets and a cloud over them, one step of the simulation after the other.
class Scene {
public:
    Scene(Cloud& cloud_, float step_, std::vector<Visitor> visitors_) : cloud{cloud_}, step{step_}, visitors{std::move(visitors_)}, hits(visitors.size()) {
        for (const Visitor& visitor : visitors) {
            all.push_back({&cloud.NewTarget(), float(visitor.age)});
            if (visitor.friendly) cloud.Set(*all.back().table, "is_friendly", true);
            if (visitor.unhurt) cloud.Set(*all.back().table, "can_be_damaged", false);
        }
    }
    /// How many targets the cloud hurts in this step.
    size_t Step() {
        const double now = double(steps++) * step;
        std::vector<Target> inside;
        std::vector<size_t> who;
        for (size_t i = 0; i < all.size(); ++i)
            if (now >= visitors[i].enters && (now < visitors[i].leaves || now >= visitors[i].returns)) inside.push_back(all[i]), who.push_back(i);
        const std::vector<double> sent = cloud.Step(inside, age);
        for (size_t i = 0; i < all.size(); ++i) hits[i].push_back({all[i].age, 0});
        for (size_t i = 0; i < who.size(); ++i) hits[who[i]].back().damage = sent[i];
        for (Target& target : all) target.age += step;
        age += step;
        return size_t(std::ranges::count_if(sent, [](double damage) { return damage != 0; }));
    }
    const std::vector<std::vector<Hit>>& Steps(size_t count) {
        while (steps < count) Step();
        return hits;
    }

private:
    Cloud& cloud;
    float step, age = 0;
    std::vector<Visitor> visitors;
    std::vector<Target> all;
    std::vector<std::vector<Hit>> hits;
    size_t steps = 0;
};

std::string Short(double value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.5g", value);
    return text;
}
/// The first steps in which a target is hurt otherwise than in 1.06, with what the scripts of the step compare.
std::string Timeline(const std::vector<Hit>& seen, const std::vector<Hit>& official, float step) {
    std::string lines;
    int shown = 0;
    for (size_t i = 0; i < seen.size() && i < official.size() && shown < 3; ++i) {
        if (seen[i] == official[i]) continue;
        ++shown;
        lines += "; step " + std::to_string(i) + " at " + Short(double(i) * step) + " s, age " + Short(seen[i].age) + ", " + Short(std::fmod(seen[i].age, 0.25f)) + " into its quarter of a second, a step is " + Short(step) +
                 ": hurt by " + Short(seen[i].damage) + ", in 1.06 by " + Short(official[i].damage);
    }
    return lines;
}
/// How many of the first steps hurt: those before `seconds`, and with `closed` the one at that very moment too.
long HitsIn(const std::vector<Hit>& hits, float step, double seconds, bool closed) {
    long count = 0;
    for (size_t i = 0; i < hits.size(); ++i) {
        const double at = double(i) * step;
        count += hits[i].damage != 0 && (at < seconds - 1e-9 || (closed && at <= seconds + 1e-9));
    }
    return count;
}

std::string PoisonCloudHurtsInTurn() {
    struct Life {
        double age, seconds;
    };
    constexpr double kDurations[] = {2, 0.24, 0.25, 0.26, 0.49, 0.5, 0.51, 0.99, 1, 1.01, 1.99, 2.01, 9.99, 10, 10.01, 59.99, 60, 60.01};
    for (const float step : kSteps)
        for (const Life& life : {Life{0, 10.1}, Life{0.1, 10.1}, Life{7.3, 60.1}, Life{1000, 10.1}}) {
            const size_t steps = size_t(life.seconds / step);
            Cloud cloud106(Original(Builds[2]), 2, step);
            Scene scene106(cloud106, step, {{life.age}});
            const std::vector<Hit> official = scene106.Steps(steps)[0];
            for (const size_t b : {0, 1}) {
                Cloud cloud(PatchedBlock(b), b, step);
                Scene scene(cloud, step, {{life.age}});
                const std::vector<Hit>& hits = scene.Steps(steps)[0];
                for (const double seconds : kDurations) {
                    if (seconds > life.seconds) continue;
                    const long quarters = long(seconds / 0.25 + 1e-6);
                    for (const bool closed : {false, true}) {
                        const long wanted = HitsIn(official, step, seconds, closed), count = HitsIn(hits, step, seconds, closed);
                        if (wanted < quarters || wanted > quarters + 2) return In(2, "the poison cloud was not read: " + std::to_string(wanted) + " times in " + Short(seconds) + " seconds");
                        if (count != wanted)
                            return In(b, "a poison cloud hurts " + std::to_string(count) + " times in " + Short(seconds) + " seconds, in 1.06 " + std::to_string(wanted) + Timeline(hits, official, step));
                    }
                }
                if (hits != official) return In(b, "a poison cloud hurts by another damage" + Timeline(hits, official, step));
            }
        }
    return {};
}

/// The game behind a display: a frame runs the steps that are due, as many as the port's recovery allows; between two frames
/// of the simulation's own rate the last one is shown again.
class Frames {
public:
    explicit Frames(float step) : length{step} {}
    int StepsAfter(double seconds) {
        now += seconds;
        if (now + 1e-6 < next) return 0;
        const float passed = float(now - last);
        last = now, next = std::max(next + length, now);
        const uint64_t ticks = uint64_t(now * kTicks), step = uint64_t(length * kTicks);
        const int extra = step_recovery_begin(&recovery, ticks, &clock, passed, float(length));
        int ran = 1, dropped = 0;
        clock += step;
        for (; int64_t(ticks - clock) >= int64_t(step); clock += step) ++(ran <= extra ? ran : dropped);
        step_recovery_end(&recovery, ran, dropped, 0.5f * float(ran), float(length));
        return ran;
    }

private:
    static constexpr double kTicks = 1e9;
    double length, now = 10, last = 10, next = 10;
    StepRecovery recovery{};
    uint64_t clock = uint64_t(10 * kTicks);
};
/// What a display shows for two seconds and more; in a pause the frames go on and the simulation does not.
struct Showing {
    std::string name;
    std::vector<double> frames;
    double paused_from = 1e9, paused_to = 1e9;
    bool keeps_up = true;
};
std::vector<Showing> Showings(double rate) {
    std::vector<Showing> all;
    for (const double fps : {10.0, 15.0, 20.0, 25.0, 29.97, 30.0, 35.0, 40.0, 45.0, 50.0, 59.94, 60.0, 90.0, 120.0, 144.0, 240.0})
        all.push_back({Short(fps) + " FPS", std::vector<double>(size_t(2 * fps + 0.5), 1 / fps), 1e9, 1e9, fps * (STEP_RECOVERY_MOST_EXTRA + 1) >= rate});
    const std::vector<double> steady(150, 1.0 / 60);
    std::vector<double> uneven, stalled = steady;
    for (int i = 0; i < 20; ++i) uneven.insert(uneven.end(), {0.008, 0.033, 0.05, 0.017});
    stalled[60] = 0.7;
    all.push_back({"uneven frames", uneven});
    all.push_back({"a stall of 0.7 seconds", stalled, 1e9, 1e9, false});
    all.push_back({"a pause and the way back", steady, 0.6, 1.3, false});
    return all;
}
std::string PoisonCloudFollowsTheSteps() {
    for (const float step : kSteps) {
        Cloud cloud106(Original(Builds[2]), 2, step);
        Scene scene106(cloud106, step, {{0.1}});
        for (const size_t b : {0, 1}) {
            Cloud cloud(PatchedBlock(b), b, step);
            for (const Showing& showing : Showings(1 / double(step))) {
                const std::string where = showing.name + " with " + Short(1 / step) + " steps a second: ";
                Frames frames(step);
                Scene scene(cloud, step, {{0.1}});
                double now = 0, played = 0;
                size_t steps = 0;
                for (const double frame : showing.frames) {
                    now += frame;
                    const int due = frames.StepsAfter(frame);
                    if (now >= showing.paused_from && now < showing.paused_to) continue;
                    played += frame;
                    size_t hurt = 0;
                    for (int i = 0; i < due; ++i, ++steps) hurt += scene.Step();
                    if (hurt > 1) return In(b, where + "a frame of " + std::to_string(due) + " steps hurts " + std::to_string(hurt) + " times");
                }
                if (showing.keeps_up && double(steps) < played / step - 5) return In(b, where + "only " + std::to_string(steps) + " steps in " + Short(played) + " seconds");
                const std::vector<Hit>& hits = scene.Steps(steps)[0];
                const std::vector<Hit>& all = scene106.Steps(steps)[0];
                const std::vector<Hit> official(all.begin(), all.begin() + std::ptrdiff_t(steps));
                if (hits != official) return In(b, where + "a poison cloud hurts otherwise than in 1.06" + Timeline(hits, official, step));
            }
        }
    }
    return {};
}

std::string PoisonCloudKnowsItsTargets() {
    struct Case {
        const char* name;
        std::vector<Visitor> visitors;
    };
    const Case cases[] = {
        {"two targets", {{0}, {0.13}}},
        {"a target that comes later", {{0}, {0.05, 0.4}}},
        {"a target that leaves and returns", {{0.2, 0, 0.6, 1.1}}},
        {"a target that dies or is removed", {{0}, {0.1, 0, 0.55}}},
        {"a friend", {{0}, {0, 0, 1e9, 1e9, true}}},
        {"a target that cannot be damaged", {{0.1, 0, 1e9, 1e9, false, true}}},
        {"nobody", {}},
    };
    const auto wrong = [](size_t b, const std::string& name, const std::vector<std::vector<Hit>>& seen, const std::vector<std::vector<Hit>>& official, float step) -> std::string {
        for (size_t i = 0; i < official.size(); ++i)
            if (seen[i] != official[i]) return In(b, name + ": target " + std::to_string(i) + " is hurt otherwise than in 1.06" + Timeline(seen[i], official[i], step));
        return {};
    };
    for (const float step : kSteps) {
        const size_t steps = size_t(2 / step);
        Cloud cloud106(Original(Builds[2]), 2, step), other106(Original(Builds[2]), 2, step);
        for (const size_t b : {0, 1}) {
            Cloud cloud(PatchedBlock(b), b, step), other(PatchedBlock(b), b, step);
            for (const Case& one : cases) {
                Scene scene106(cloud106, step, one.visitors), scene(cloud, step, one.visitors);
                const std::vector<std::vector<Hit>>& official = scene106.Steps(steps);
                if (std::string seen = wrong(b, one.name, scene.Steps(steps), official, step); !seen.empty()) return seen;
                for (size_t i = 0; i < official.size(); ++i) {
                    const Visitor& visitor = one.visitors[i];
                    const auto first = std::ranges::find_if(official[i], [](const Hit& hit) { return hit.damage != 0; });
                    if ((first == official[i].end()) != visitor.friendly) return In(2, std::string{one.name} + ": the cloud was not read");
                    if (!visitor.friendly && double(first - official[i].begin()) * step > visitor.enters + 0.25 + 2 * step) return In(2, std::string{one.name} + ": the first damage comes late");
                }
                Scene again(cloud, step, one.visitors); // the same mission once more
                if (std::string seen = wrong(b, std::string{one.name} + " after a restart", again.Steps(steps), official, step); !seen.empty()) return seen;
            }
            // Two clouds over one target do not wait for each other.
            const std::vector<Visitor> early = {{0.1}}, late = {{0.1, 0.4}};
            Scene first(cloud, step, early), second(other, step, late), first106(cloud106, step, early), second106(other106, step, late);
            std::vector<std::vector<Hit>> both(1), both106(1);
            for (size_t i = 0; i < steps; ++i) {
                const Hit a = first.Steps(i + 1)[0].back(), c = second.Steps(i + 1)[0].back(), a106 = first106.Steps(i + 1)[0].back(), c106 = second106.Steps(i + 1)[0].back();
                both[0].push_back({a.age, a.damage + c.damage}), both106[0].push_back({a106.age, a106.damage + c106.damage});
            }
            if (std::string seen = wrong(b, "two clouds", both, both106, step); !seen.empty()) return seen;
        }
    }
    return {};
}

/// The first and the second particle of a mortar shell where each of the four scripts makes them: made, then what 1.06 gives it.
struct ShellParticle {
    uint32_t made[3];
    uint32_t official_end;
};
constexpr ShellParticle ShellParticles[] = {
    {{0xba7a5, 0xbe43d, 0xd15b0}, 0xd15dc},    {{0xba7c5, 0xbe45d, 0xd15f5}, 0xd1621},    {{0xbdefc, 0xc1bce, 0xd50ed}, 0xd5119},    {{0xbdf0c, 0xc1bde, 0xd5132}, 0xd515e},
    {{0x27fc90, 0x287edc, 0x28874b}, 0x288777}, {{0x27fcb0, 0x287efc, 0x288790}, 0x2887bc}, {{0x27ff7c, 0x2881cd, 0x288aa3}, 0x288acf}, {{0x27ff9c, 0x2881ed, 0x288ae8}, 0x288b14},
};
/// Every colour given after a particle was made, as "particle:colour", and what is left on the stack.
std::string ShellColours(size_t build, const ShellParticle& particle, bool second) {
    Runner run = Patched(build);
    Table &trail = run.New(), &rocket = run.New();
    std::string seen;
    run.natives["vec4"] = [](Runner& r) {
        double part[4];
        for (int i = 3; i >= 0; --i) part[i] = std::get<double>(r.Pop());
        char text[64];
        std::snprintf(text, sizeof text, "%.2f %.2f %.2f %.2f", part[0], part[1], part[2], part[3]);
        r.Push(std::string{text});
    };
    run.natives["ngparticle_set_tracked_data"] = [&](Runner& r) {
        Table* data = std::get<Table*>(r.Pop());
        const Cell on = r.Pop();
        seen += on == Cell{&trail} ? "trail:" : on == Cell{&rocket} ? "rocket:" : "other:";
        seen += std::get<std::string>(r.Get(*data, "color")) + (data->fields.size() == 1 ? ";" : " and more;");
    };
    if (second) run.Set(run.self, "mortar_particle", &trail);
    run.stack.assign(3, 7.0);
    run.Push(second ? &rocket : &trail);
    const uint32_t end = build == 2 ? particle.official_end : particle.made[build] + 5;
    if (run.Run({particle.made[build], {end}}) != end) return "the script does not go on";
    if (run.Get(run.self, second ? "mortar_particle2" : "mortar_particle") != Cell{second ? &rocket : &trail}) return "the particle is lost";
    return seen + std::to_string(run.stack.size());
}
std::string MortarShellsHaveTheirColours() {
    for (size_t i = 0; i < std::size(ShellParticles); ++i) {
        const std::string official = ShellColours(2, ShellParticles[i], i % 2);
        if (official.find(i % 2 ? "0.10 0.10 0.10 1.00;" : "1.00 0.20 0.05 1.00;") == std::string::npos) return In(2, "the shell's colour was not read: " + official);
        for (size_t b = 0; b < 2; ++b)
            if (const std::string seen = ShellColours(b, ShellParticles[i], i % 2); seen != official)
                return In(b, std::string{i % 2 ? "the smoke" : "the flame"} + " of a mortar shell is '" + seen + "', in 1.06 '" + official + "'");
    }
    return {};
}

/// A weapon with these cores loses the one of `slot`, or gets one of kind 1 and level 3 there: its slots and the stock after it.
struct Slot {
    int branch, root; // 0 for none
};
struct CoreCase {
    std::vector<Slot> slots;
    unsigned filled;
    int slot;
    bool put;
};
std::string CoresAfter(Runner& run, size_t build, const CoreCase& now) {
    const Site sites[] = {{0x125137, {0x1251df}}, {0x12dd9d, {0x12e23d}}};
    Table &message = run.New(), &inventory = run.New(), &weapon = run.New(), &stocked = run.New();
    std::vector<Cell> slots;
    double cores = 3;
    for (size_t i = 0; i < now.slots.size(); ++i) {
        Table& slot = run.New();
        run.Set(slot, "type", std::string{"core"});
        if (now.slots[i].branch) run.Set(slot, "branch", double(now.slots[i].branch));
        if (now.slots[i].root) run.Set(slot, "branch_root", double(now.slots[i].root));
        if (now.filled >> i & 1) run.Set(slot, "core", &run.NewItems({"core" + std::to_string(i % 2 + 1), double(i % 3)})), ++cores;
        slots.push_back(&slot);
    }
    run.Set(weapon, "upgrades", &run.NewItems(slots));
    run.Set(stocked, "name", std::string{"core1_3"});
    run.Set(stocked, "count", 3.0);
    Items& stock = run.NewItems({&stocked});
    run.Set(inventory, "weapons", &run.NewItems({&run.New(), &weapon}));
    run.Set(inventory, "armor", &run.New());
    run.Set(inventory, "Resources", &stock);
    run.Set(message, "type", std::string{"weapon"});
    run.Set(message, "idx", 1.0);
    run.Set(message, "upgrade_idx", double(now.slot));
    if (now.put) run.Set(message, "core_type", 1.0), run.Set(message, "core_level", 3.0);
    run.stack = {&message, &inventory};
    try {
        run.Run(sites[build]);
    } catch (const std::exception& error) {
        return std::string{"nothing, for "} + error.what();
    }
    std::string seen;
    for (const Cell& slot : slots) {
        const Cell core = run.Get(*std::get<Table*>(slot), "core");
        const std::vector<Cell> parts = std::holds_alternative<Items*>(core) ? Runner::Held(core) : std::vector<Cell>{};
        seen += parts.empty() ? "- " : std::get<std::string>(parts.at(0)) + "_" + std::to_string(int(std::get<double>(parts.at(1))) + 1) + " ";
        cores -= !parts.empty();
    }
    std::map<std::string, double> left;
    for (const Cell& kind : stock.cells) {
        const std::string name = std::get<std::string>(run.Get(*std::get<Table*>(kind), "name"));
        if (left.contains(name)) return seen + "and " + name + " twice in the stock";
        cores -= left[name] = std::get<double>(run.Get(*std::get<Table*>(kind), "count"));
    }
    for (const auto& [name, count] : left) seen += "| " + name + " x" + std::to_string(int(count)) + " ";
    if (cores) seen += "| " + std::to_string(int(cores)) + " cores lost ";
    return build || run.stack.size() == 4 ? seen : seen + "| something on the stack ";
}
void GiveCoreNatives(Runner& run) {
    GiveLists(run);
    run.natives["list_range"] = [](Runner& r) {
        const double last = r.Pop<double>();
        Items& range = r.NewItems();
        for (double i = r.Pop<double>(); i <= last; ++i) range.cells.push_back(i);
        r.Push(&range);
    };
    run.natives["list_contains"] = [](Runner& r) {
        const Cell wanted = r.Pop();
        const std::vector<Cell> cells = Runner::Held(r.Pop());
        r.Push(std::ranges::find(cells, wanted) != cells.end());
    };
    run.natives["list_back"] = [](Runner& r) { r.Push(Runner::Held(r.Pop()).back()); };
    run.natives["min"] = [](Runner& r) {
        const double right = r.Pop<double>();
        r.Push(std::fmin(right, r.Pop<double>()));
    };
}
std::string CoresGoBackToTheStock() {
    const std::vector<Slot> weapons[] = {{{0, 0}, {0, 0}, {0, 0}, {0, 0}}, {{0, 1}, {1, 0}, {1, 2}, {2, 0}, {3, 0}, {0, 0}}};
    Runner runs[] = {Patched(0), Patched(1)};
    for (Runner& run : runs) GiveCoreNatives(run);
    for (const std::vector<Slot>& slots : weapons)
        for (unsigned filled = 0; filled < 1u << slots.size(); ++filled)
            for (int slot = 0; slot <= int(slots.size()); ++slot)
                for (const bool put : {false, true}) {
                    const CoreCase now{slots, filled, slot, put};
                    const std::string official = CoresAfter(runs[1], 1, now), seen = CoresAfter(runs[0], 0, now);
                    if (official.find("lost") != std::string::npos) return In(1, "the case was not read: " + official);
                    if (seen != official)
                        return In(0, std::string{put ? "putting a core in" : "taking a core out of"} + " slot " + std::to_string(slot) + " of " + std::to_string(filled) + " leaves " + seen + ", in CUSA04430 " + official);
                }
    return {};
}

/// What Square does on a slot of the core page.
struct Press {
    bool square, core, available, menu;
    int index;
};
std::string AfterSquare(Runner& run, size_t build, const Press& now) {
    const Site sites[] = {{0x509d0, {0x509b2}}, {0x512dd, {0x511cd}}};
    std::string sent;
    run.natives["wwise_trigger_event"] = [&](Runner& r) { sent += r.Pop<std::string>() + " "; };
    run.natives["copy"] = [](Runner&) {};
    run.natives["spawn"] = [&](Runner& r) {
        const Table& told = *std::get<Table*>(r.Pop());
        sent += r.Pop<std::string>() + " " + std::get<std::string>(r.Get(told, "id")) + " to " + std::get<std::string>(r.Get(told, "tag")) + " for " + std::get<std::string>(r.Get(told, "type"));
        for (const char* number : {"idx", "upgrade_idx"}) sent += " " + std::to_string(int(std::get<double>(r.Get(told, number))));
        if (r.Get(told, "from") != Cell{&r.self}) sent += " from nobody";
        if (told.fields.size() != 6) sent += " and more";
    };
    run.self.fields.clear();
    Table &input = run.New(), &owner = run.New(), &held = run.New(), &thing = run.New();
    std::vector<Cell> slots;
    for (int i = 0; i < 3; ++i) {
        Table& slot = run.New();
        run.Set(slot, "available", now.available);
        if (now.core) run.Set(slot, "core", &run.NewItems({std::string{"core1"}, 0.0}));
        slots.push_back(&slot);
    }
    run.Set(input, "square", now.square);
    run.Set(held, "type", std::string{"weapon"});
    run.Set(held, "idx", 4.0);
    run.Set(owner, "inventory_thing", &held);
    run.Set(thing, "upgrades", &run.NewItems(slots));
    run.Set(run.self, "input", &input);
    run.Set(run.self, "owner", &owner);
    run.Set(run.self, "spec", &held);
    run.Set(run.self, "thing", &thing);
    run.Set(run.self, "index", double(now.index));
    if (now.menu) run.Set(run.self, "core_menu", &run.New());
    run.stack = {Cell{}};
    const uint32_t end = run.Run(sites[build]);
    return sent + (end ? "| the list of cores" : "| wait");
}
std::string SquareTakesACoreOut() {
    Runner runs[] = {Patched(0), Patched(1)};
    for (Runner& run : runs) GiveLists(run);
    for (unsigned bits = 0; bits < 16; ++bits)
        for (const int index : {-1, 0, 2}) {
            const Press now{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0, index};
            const std::string official = AfterSquare(runs[1], 1, now), seen = AfterSquare(runs[0], 0, now);
            if (bits == 7 && index == 2 && official != "Play_menu_upgrades_abilities_deactivate Msg upgrade_item to Data for weapon 4 2| wait") return In(1, "the case was not read: " + official);
            if (seen != official) return In(0, "Square on slot " + std::to_string(index) + " does '" + seen + "', in CUSA04430 '" + official + "'");
        }
    return {};
}

/// The line of buttons under the core page after the page was told about a slot; "none" where the slot cannot take a core.
std::string GuideOf(Runner& run, size_t build, bool can, bool core, int slot, int told) {
    std::string text;
    run.natives["layout_box_set_text"] = [&](Runner& r) { text = r.Pop<std::string>(), r.Pop(); };
    run.natives["str_local"] = [](Runner& r) { r.Push("<" + r.Pop<std::string>() + ">"); };
    run.functions[build ? 0x2a4df1 : 0x29cb07] = [](Runner& r) {
        const std::string key = r.Pop<std::string>();
        r.Push(r.Pop<std::string>() == "strings_AN.Menu.Gear" ? "<" + key + ">" : "another list of texts");
    };
    run.self.fields.clear();
    Table &options = run.New(), &held = run.New(), &thing = run.New(), &with = run.New(), &message = run.New();
    if (core) run.Set(with, "core", &run.NewItems({std::string{"core1"}, 0.0}));
    run.Set(thing, "upgrades", &run.NewItems({&run.New(), &with}));
    run.Set(held, "thing", &thing);
    run.Set(run.self, "inventory_thing", &held);
    run.Set(run.self, "state_machine", std::string{"AN.Menu.Gear"});
    run.Set(options, "can_assign", can);
    if (build) run.Set(options, "can_remove", core && slot == 1);
    if (!build && told) {
        if (told > 1) run.Set(message, "index", double(slot));
        if (told > 2) run.Set(message, "core_enabled", true);
        run.stack = {&message, &message};
        if (run.Run({0x2a698b, {0x2a691e, 0x2a696f}}) != (told > 2 ? 0x2a691eu : 0x2a696fu) || run.stack.size() != 1) return "the page goes on elsewhere";
    }
    run.stack = {&options, Address{0xfffffff0}, std::string{"box"}};
    const Site sites[] = {{0x29e6d2, {0x29e6c9, 0x29e5dc}}, {0x2a6c3f, {0x2a6b94, 0x2a6c23, 0x2a6a6a}}};
    const uint32_t end = run.Run(sites[build]);
    return end == 0x29e5dc || end == 0x2a6a6a ? "none" : text;
}
std::string GuideOffersToTakeACoreOut() {
    Runner runs[] = {Patched(0), Patched(1)};
    for (Runner& run : runs) GiveLists(run);
    for (const bool can : {false, true})
        for (const bool core : {false, true})
            for (const int slot : {0, 1})
                for (const int told : {2, 3}) {
                    std::string official = GuideOf(runs[1], 1, can, core, slot, told);
                    const std::string seen = GuideOf(runs[0], 0, can, core, slot, told);
                    if (const size_t at = official.find("GUIDE_REMOVE_CORE"); at != std::string::npos) official.replace(at, 17, "remove_core_highlight");
                    if (seen != official) return In(0, "the guide of slot " + std::to_string(slot) + (core ? " with" : " without") + " a core is '" + seen + "', in CUSA04430 '" + official + "'");
                }
    // A page that was told of no slot, and one that still has the slot of a longer weapon.
    const std::string plain = GuideOf(runs[1], 1, true, false, 0, 0);
    if (GuideOf(runs[0], 0, true, true, 0, 0) != plain || GuideOf(runs[0], 0, true, true, 1, 1) != plain || GuideOf(runs[0], 0, true, true, 9, 2) != plain) return In(0, "the guide offers a core of no slot");
    return {};
}

/// Where the last beacon goes once another one is activated: the target of that transition in the table of its states.
std::string TargetOf(const Runner& run, const std::vector<uint8_t>& block, uint32_t handler) {
    constexpr uint32_t kMachine = 0x80, kState = 0x3c, kRecord = 24;
    for (uint32_t m = 0; m < Get32(&block[8]); ++m) {
        const uint32_t machine = Get32(&block[4]) + kMachine * m;
        if (run.Text(Get32(&block.at(machine))) != "AN.Objects.Activators.Respawn_Beacon") continue;
        const uint32_t states = Get32(&block.at(machine + 12)), count = Get32(&block.at(machine + 16));
        const auto name = [&](uint32_t state) { return state < count ? run.Text(Get32(&block.at(states + kState * state))) : "nowhere"; };
        for (uint32_t state = 0; state < count; ++state) {
            const uint32_t records = Get32(&block.at(states + kState * state + 20)), length = Get32(&block.at(states + kState * state + 24));
            for (uint32_t i = 0; i < length; ++i)
                if (Get32(&block.at(records + kRecord * i + 4)) == handler) return name(state) + " to " + name(Get32(&block.at(records + kRecord * i)));
        }
    }
    return "no such transition";
}
struct BeaconSite {
    uint32_t handler, enter, explode, query, tell, players, bonus;
    Site hears, ends, blast;
};
constexpr uint32_t kNoAddress = 0xffffffff;
const BeaconSite Beacons[] = {
    {0x4d4ec5, 0x4d4959, 0x4d4ced, 0x4d459e, 0x4d4361, 0x4d43cd, 0x4d440a, {0x4d4ec5, {kNoAddress}}, {0x4d4959, {kNoAddress}}, {0x4d4ced, {0x4d4e1f, 0x4d4e42}}},
    {0x4ded87, 0x4de87a, 0x4debaf, 0x4de4ba, 0x4de27d, kNoAddress, kNoAddress, {0x4ded87, {kNoAddress}}, {0x4de87a, {kNoAddress}}, {0x4debaf, {0x4dece1, 0x4ded04}}},
};
std::string OldBeaconExplodes() {
    for (size_t b = 0; b < std::size(Beacons); ++b) {
        const BeaconSite& site = Beacons[b];
        const std::vector<uint8_t> block = PatchedBlock(b);
        if (const std::string way = TargetOf(Runner{block}, block, site.handler); way != "Active to Destroyed") return In(b, "another beacon takes this one from " + way);
        for (const bool told : {false, true})
            for (const double seconds : {0.0, 1.0}) {
                Runner run = Patched(b);
                run.functions[site.query] = [&](Runner& r) {
                    if (r.Pop<std::string>() != "_respawn_beacon_activated") throw std::runtime_error("another message is asked for");
                    r.Push(told);
                };
                run.natives["time_in_state"] = [&](Runner& r) { r.Push(seconds); };
                run.natives["q_single_v3"] = [](Runner& r) { for (int i = 0; i < 6; ++i) r.Pop(); r.Push({}); };
                run.natives["is_reference"] = [](Runner& r) { r.Push(!std::holds_alternative<std::monostate>(r.Pop())); };
                run.Run(site.hears);
                if (run.ended != (told && seconds > 0)) return In(b, std::string{"a beacon active for "} + (seconds > 0 ? "a second" : "no time") + (told ? " does not hear of another one" : " ends by itself"));
            }
        for (const bool shot : {true, false}) {
            Runner run = Patched(b);
            int bonus = 0;
            run.functions[site.tell] = [](Runner& r) { r.Pop(), r.Push({}); };
            run.functions[site.players] = [](Runner& r) { r.Push(&r.NewItems({&r.New(), &r.New()})); };
            run.functions[site.bonus] = [&](Runner& r) { ++bonus, r.Pop(), r.Pop(), r.Pop(), r.Push({}); };
            run.natives["is_sm_remotely_owned_synced"] = [](Runner& r) { r.Pop(), r.Push(false); };
            run.Set(run.self, "button_kill_id", std::string{"button"});
            if (shot) run.Set(run.self, "health", 0.0);
            run.Run(site.ends);
            if (!std::holds_alternative<bool>(run.Get(run.self, "is_destroyed"))) return In(b, "a beacon that ended does not warn of its explosion");
            if (b == 0 && bonus != (shot ? 2 : 0)) return In(b, std::to_string(bonus) + (shot ? " of 2 players get the bonus for a beacon that was shot" : " players get the bonus for a beacon that ended"));
        }
        Runner run = Patched(b);
        std::string blasts;
        run.natives["mtx_offset"] = [](Runner& r) { r.Pop(), r.Push(5.0); };
        run.natives["vec3_up"] = [](Runner& r) { r.Push(1.0); };
        run.natives["copy_as_table"] = [](Runner& r) { Table& copy = r.New(); copy = *r.Pop<Table*>(), r.Push(&copy); };
        run.natives["is_sm_locally_owned_unsynced"] = [](Runner& r) { r.Pop(), r.Push(false); };
        run.natives["time_in_state"] = [](Runner& r) { r.Push(3.0); };
        run.natives["extconfig_get_hazard_parameter"] = [](Runner& r) {
            const std::string what = r.Pop<std::string>();
            const double level = r.Pop<double>();
            r.Push(r.Pop<std::string>() != "beacon" ? -1.0 : what == "explosion_timeout" ? 2.0 : what == "explosion_radius" ? 7.0 : 100 * level);
        };
        run.natives["spawn"] = [&](Runner& r) {
            const Table& blast = *r.Pop<Table*>();
            blasts += r.Pop<std::string>();
            for (const char* field : {"pos", "radius", "force", "damage_level"}) blasts += " " + std::to_string(int(std::get<double>(r.Get(blast, field))));
            blasts += " " + std::get<std::string>(r.Get(blast, "explosion_type")) + ";";
        };
        Table& props = run.New();
        run.Set(props, "config_name", std::string{"beacon"});
        run.Set(run.self, "props", &props);
        run.Set(run.self, "level", 12.0);
        run.Set(run.self, "transform", 0.0);
        if (!run.Run(site.blast) || blasts != "AN.Explosion 6 7 1 1200 explosion_type_beacon;") return In(b, "a beacon that ended explodes as '" + blasts + "'");
    }
    return {};
}

/// The line of kills a page of the bestiary shows for "brute", and in 1.00 the description that has to follow it.
std::string KillsShown(size_t build, const std::vector<std::pair<std::string, double>>& stats) {
    Runner run = Patched(build);
    GiveLists(run);
    std::vector<Cell> kept;
    for (const auto& [name, kills] : stats) {
        Table& row = run.New();
        run.Set(row, "name", name);
        run.Set(row, "kills", kills);
        kept.push_back(&row);
    }
    Table &data = run.New(), &alien = run.New();
    run.Set(data, "alien_stats", &run.NewItems(std::move(kept)));
    run.Set(alien, "code", std::string{"brute"});
    std::string shown = "none";
    run.natives["property_set_get"] = [&](Runner& r) { r.Pop<std::string>() == "menu_data_stats" ? r.Push(&data) : r.Push({}); };
    run.natives["pretty_format_number"] = [](Runner& r) { r.Push("#" + std::to_string(int(r.Pop<double>()))); };
    run.natives["layout_box_set_text"] = [&](Runner& r) { shown = r.Pop<std::string>(), r.Pop(); };
    run.functions[build ? 0x4b32d5 : 0x4a9ca0] = [](Runner& r) {
        const std::string key = r.Pop<std::string>();
        r.Push(r.Pop<std::string>() + "/" + key);
    };
    if (build) {
        run.Set(run.self, "Info_Kills", std::string{"box"});
        run.stack = {&alien, Cell{}};
        run.Run({0x4b3909, {0x4b361c}});
        return run.stack.size() == 1 ? shown : "a stack left behind";
    }
    const std::string about = "about it";
    run.stack = {&alien, std::string{"name"}, std::string{"box"}, 1.0, std::string{"%s\n"}, about};
    run.Run({0x4a9fb6, {0x4a9fbd}});
    if (run.stack.size() != 6) return "a stack left behind";
    const std::string text = run.Pop<std::string>(), rest = about + "\n";
    if (text == rest) return "none";
    return text.ends_with("\n\n" + rest) ? text.substr(0, text.size() - rest.size() - 2) : "a lost description: " + text;
}
std::string BestiaryTellsTheKills() {
    const std::vector<std::vector<std::pair<std::string, double>>> cases = {
        {}, {{"brute", 7}}, {{"xenoid", 3}, {"brute", 1234567}}, {{"brute", 0}, {"xenoid", 3}}, {{"xenoid", 3}}};
    for (size_t i = 0; i < cases.size(); ++i) {
        const std::string official = KillsShown(1, cases[i]), seen = KillsShown(0, cases[i]);
        if (i == 1 && official != "#7 strings_AN.Menu.Screens.Summary/COMPARE_KILLS") return In(1, "the page was not read: " + official);
        if (seen != official) return In(0, "the bestiary shows '" + seen + "' in case " + std::to_string(i) + ", in CUSA04430 '" + official + "'");
    }
    return {};
}

/// The damage of an explosion of each level, made once in each of the two places that work it out.
std::string ExplosionsGrowAsIn106() {
    const Site places[][2] = {{{0x2835b0, {0x2835d2}}, {0x285f38, {0x285f5a}}}, {{0x28b83f, {0x28b861}}, {0x28e1f4, {0x28e216}}}, {{0x28c2f1, {0x28c337}}, {0x28efce, {0x28f014}}}};
    Runner runs[] = {Patched(0), Patched(1), Patched(2)};
    for (Runner& run : runs) {
        run.natives["pow"] = [](Runner& r) { const double to = r.Pop<double>(); r.Push(std::pow(r.Pop<double>(), to)); };
        run.natives["min"] = [](Runner& r) { const double b = r.Pop<double>(); r.Push(std::fmin(r.Pop<double>(), b)); };
        run.natives["max"] = [](Runner& r) { const double b = r.Pop<double>(); r.Push(std::fmax(r.Pop<double>(), b)); };
    }
    for (const int place : {0, 1})
        for (int level = 0; level <= 70; ++level) {
            double damage[3];
            for (size_t b = 0; b < 3; ++b) {
                Runner& run = runs[b];
                run.Set(run.self, "damage_level", 80.0);
                run.Set(run.self, "level", double(level));
                run.stack.clear();
                run.Run(places[b][place]);
                damage[b] = run.Pop<double>();
                if (!run.stack.empty()) return In(b, "an explosion leaves the stack changed");
            }
            if (level == 35 && (damage[2] < 80 * 80 || damage[2] > 80 * 100)) return In(2, "the damage was not read");
            for (const size_t b : {size_t{0}, size_t{1}})
                if (std::fabs(damage[b] / damage[2] - 1) > 1e-9)
                    return In(b, "place " + std::to_string(place) + ": an explosion of level " + std::to_string(level) + " does " + std::to_string(damage[b] / damage[2]) + " times the damage of 1.06");
        }
    return {};
}

/// The BATTLES screen of a build with the network behind it: △ and the look at the network, each run once a frame.
class Battles {
public:
    explicit Battles(size_t build_) : build{build_}, run{Patched(build_)} {
        for (const auto& [name, hash] : {std::pair{"creating", 0x911aa56au}, std::pair{"create_effect", 0x25e4bee9u}, std::pair{"host_effect", 0x8563c7d3u}, std::pair{"squad_members", 0xa4bb97ddu}}) run.Know(name, hash);
        GiveLists(run);
        run.natives["is_reference"] = [](Runner& r) { r.Push(!std::holds_alternative<std::monostate>(r.Pop())); };
        run.natives["online_user_can_play_online"] = [this](Runner& r) { r.Pop(), r.Push(online); };
        run.natives["q_single_v1"] = [this](Runner& r) { r.Pop<std::string>() == "Network_Manager" ? r.Push(network) : r.Push({}), r.stack.erase(r.stack.end() - 2); };
        run.natives["property_set_get_value"] = [](Runner& r) { const Cell key = r.Pop(); r.Pop(), r.Push(key); };
        run.natives["str_local"] = [this](Runner& r) { r.Push(Words(r.Pop<std::string>())); };
        run.natives["property_set_get"] = [this](Runner& r) { r.Push(r.Pop<std::string>() == "menu_mission_select" ? &options : &inventory); };
        run.natives["is_debug_enabled"] = [](Runner& r) { r.Push(false); };
        run.natives["rand_int"] = [this](Runner& r) { r.Push(double(++rolled % 3 ? 0 : 7)); };
        run.natives["copy"] = [](Runner& r) { Table& copy = r.New(); copy = *r.Pop<Table*>(), r.Push(&copy); };
        run.natives["vec4"] = [](Runner& r) { for (int i = 0; i < 4; ++i) r.Pop(); r.Push(0.0); };
        run.natives["wwise_trigger_event"] = [this](Runner& r) { sounds += r.Pop<std::string>() == "Play_menu_generic_select"; };
        run.natives["list_back"] = [](Runner& r) { r.Push(Runner::Held(r.Pop()).back()); };
        run.natives["list_range"] = [](Runner& r) {
            const double last = r.Pop<double>();
            stated::Items& range = r.NewItems();
            for (double i = r.Pop<double>(); i <= last; ++i) range.cells.push_back(i);
            r.Push(&range);
        };
        run.natives["layout_box_set_text"] = [this](Runner& r) { const std::string text = r.Pop<std::string>(); (r.Pop<std::string>() == "members" ? words : other) = text; };
        run.natives["layout_box_set_effect"] = [this](Runner& r) {
            const Cell effect = r.Pop();
            r.Pop(), waving = std::holds_alternative<Table*>(effect) && std::get<std::string>(r.Get(*std::get<Table*>(effect), "type")) == "wave_color";
        };
        run.natives["layout_box_set_text_visible"] = [this](Runner& r) { const bool on = r.Pop<bool>(); shown[r.Pop<std::string>()] = on; };
        run.natives["layout_box_set_visible"] = [this](Runner& r) {
            const bool on = r.Pop<bool>();
            const std::string box = r.Pop<std::string>();
            box == "Box" ? shown[box] = on : shown["lost " + box] = !on; // the words of a hidden box stay hidden
        };
        run.natives["spawn"] = [this](Runner& r) {
            const Table& message = *r.Pop<Table*>();
            r.Pop(), sent += " " + std::get<std::string>(r.Get(message, "id"));
            const Cell asked = r.Get(message, "create_game");
            if (std::holds_alternative<std::monostate>(asked)) return;
            const Table& room = *std::get<Table*>(asked);
            for (const char* field : {"type", "level_name"}) sent += " '" + std::get<std::string>(r.Get(room, field)) + "'";
            for (const char* field : {"id", "difficulty", "world_level", "random_seed"}) sent += " " + std::to_string(int(std::get<double>(r.Get(room, field))));
            for (const char* field : {"is_private", "friends_only", "invasion_allowed"}) sent += std::get<bool>(r.Get(room, field)) ? " yes" : " no";
        };
        Table &saved = run.New(), &wave = run.New(), &host = run.New();
        run.Set(saved, "is_private", true), run.Set(saved, "friends_only", false), run.Set(saved, "invasion_allowed", true);
        run.Set(options, "savedata", &saved), run.Set(inventory, "world_level", 3.0);
        run.Set(wave, "type", std::string{"wave_color"}), run.Set(host, "type", std::string{"color_markup"});
        for (const char* box : {"Box", "members", "prompt"}) run.Set(squad, box, std::string{box});
        run.Set(squad, "create_effect", &wave), run.Set(squad, "host_effect", &host);
        run.Set(squad, "List", &run.NewItems()), run.Set(squad, "visible", false);
        run.Set(input, "triangle", true), run.Set(net, "scan_games", true);
        run.Set(run.self, "SQUAD", &squad), run.Set(run.self, "input", &input), run.Set(run.self, "cursor", &run.New()), run.Set(run.self, "owner", &owner);
        run.Set(run.self, "squad_members", std::string{"members"}), run.Set(run.self, "state_machine", std::string{"AN.Menu.Screens.Missions"});
    }
    Battles(const Battles&) = delete;

    void Press() {
        const int before = sounds;
        Go({build ? 0x6fe2b8u : 0x6eb9aeu, {}});
        said += std::string{" pressed"} + (run.over ? ", squad screen" : "") + (sounds > before ? ", heard" : "");
    }
    void Look() { Go({build ? 0x6feda4u : 0x6ec323u, {}}); }
    /// Whether a region or a mission can be chosen: the script goes on to ask for it.
    bool Chooses(bool mission) {
        if (mission) return Go(build ? Site{0x6fd8ad, {0x6fd844, 0x6fd875}} : Site{0x6eafa8, {0x6eaf66, 0x6eaf97}}) == (build ? 0x6fd875u : 0x6eaf97u);
        return Go(build ? Site{0x6f8cd9, {0x6f896f, 0x6f8c9f}} : Site{0x6e649d, {0x6e615a, 0x6e648a}}) == (build ? 0x6f8c9fu : 0x6e648au);
    }
    void Members(std::vector<Cell> names) {
        std::vector<Cell> ids;
        for (size_t i = 0; i < names.size(); ++i) ids.push_back(double(i + 1));
        run.Set(net, "game_mode", std::string{"campaign"}), run.Set(net, "room_member_list", &run.NewItems(ids)), run.Set(net, "room_member_names", &run.NewItems(std::move(names)));
    }
    void Forget(const char* field) { net.fields.erase(run.Name(field)); }
    void Tell(const char* field) { run.Set(net, field, field == std::string{"create_game"} ? Cell{&run.New()} : Cell{true}); }
    void Creating(bool on) { on ? run.Set(squad, "creating", true) : void(squad.fields.erase(run.Name("creating"))); }
    void NewScreen() { Creating(false), run.Set(squad, "visible", false), run.Set(squad, "List", &run.NewItems()), words.clear(), shown.clear(), waving = false; }
    void Leaving(bool on) { on ? run.Set(owner, "transition", true) : void(owner.fields.erase(run.Name("transition"))); }

    /// What the player sees and the network hears since the last look at it.
    std::string Seen() {
        std::string seen = "'" + words + "'";
        for (const auto& [name, on] : shown) seen += on ? " " + name : "";
        seen += (waving ? " waving" : "") + said + sent + (squad.fields.contains(run.Name("creating")) ? " waiting" : "");
        said.clear(), sent.clear();
        return seen;
    }

    bool online = true;

private:
    uint32_t Go(const Site& site) { return run.stack.clear(), run.Run(site); }
    std::string Words(const std::string& key) const {
        if (key == (build ? "SQUAD" : "Squad_Prompt")) return "offer";
        if (key == (build ? "CREATING_SQUAD" : "menu__missions__lobby_creating_room")) return "wait";
        return key;
    }

    size_t build;
    Runner run;
    Table net, squad, owner, input, options, inventory;
    Table* network = &net;
    std::map<std::string, bool> shown;
    std::string words, other, said, sent;
    int sounds = 0, rolled = 0;
    bool waving = false;
};
std::string LifeOfASquad(size_t build) {
    Battles screen(build);
    std::string life;
    const auto look = [&](const char* when) { screen.Look(), life += std::string{when} + ": " + screen.Seen() + "\n"; };
    screen.online = false;
    look("offline"), screen.Press(), look("offline, pressed");
    screen.online = true;
    look("online");
    screen.Leaving(true), screen.Press(), screen.Leaving(false), look("on the way out");
    screen.Forget("scan_games"), screen.Press(), screen.Tell("scan_games"), look("not looking for games");
    screen.Press(), look("asked"), screen.Press(), screen.Press(), look("asked again");
    screen.Tell("create_game"), screen.Forget("scan_games"), look("being made");
    screen.NewScreen(), look("another screen"), look("still being made");
    screen.Forget("create_game"), screen.Members({std::string{"ana"}}), look("made"), screen.Press(), look("alone in it");
    screen.Members({std::string{"ana"}, std::string{"bia"}}), look("joined");
    screen.Members({std::string{"ana"}}), look("the other one left");
    screen.Members({}), look("nobody in it"), screen.Members({std::string{"ana"}}), look("in it again");
    for (const char* field : {"game_mode", "room_member_list", "room_member_names"}) screen.Forget(field);
    screen.Tell("scan_games"), look("left"), look("after it"), screen.Press(), look("asked once more");
    screen.Tell("network_error"), look("failed"), screen.Forget("network_error"), look("after the failure");
    screen.Press(), screen.online = false, look("connection lost");
    for (const auto& [from, to] : {std::pair{" (ONLINE_HOST)", ""}, std::pair{"\2", ""}, std::pair{"\1", ""}})
        for (size_t at; (at = life.find(from)) != std::string::npos;) life.replace(at, std::strlen(from), to);
    return life;
}
std::string SquadsAreMadeOnTheScreen() {
    const std::string official = LifeOfASquad(1), seen = LifeOfASquad(0);
    for (const char* known : {"online: 'offer' Box members\n", "asked: 'wait' Box members waving pressed, heard stop_scan '' '' 0 0 3 7 yes no yes waiting\n", "made: 'ana' Box members prompt\n"})
        if (official.find(known) == std::string::npos) return In(1, std::string{"the screen was not read, without "} + known + official);
    for (size_t at = 0, line = 0; at < official.size() || at < seen.size(); at = line + 1) {
        line = official.find('\n', at);
        if (seen.compare(at, line - at + 1, official, at, line - at + 1)) return In(0, seen.substr(at, seen.find('\n', at) - at) + ", in CUSA04430 " + official.substr(at, line - at));
    }
    return {};
}
/// While a squad is being made nothing else starts, on the world map and in the missions of a region.
std::string NothingStartsWhileASquadIsMade() {
    for (const size_t b : {size_t{1}, size_t{0}})
        for (const bool mission : {false, true})
            for (const bool creating : {false, true}) {
                Battles screen(b);
                screen.Creating(creating);
                if (screen.Chooses(mission) == creating) return In(b, std::string{mission ? "a mission" : "a region"} + (creating ? " is chosen while a squad is made" : " cannot be chosen"));
            }
    return {};
}

/// The height test of a toxic pool, from a target that is alive to its damage or the next one.
struct PoolSite {
    uint32_t start, hurt, next;
};
constexpr PoolSite Pools[] = {{0x4bbbc6, 0x4bb997, 0x4bb974}, {0x4c539b, 0x4c516c, 0x4c5149}, {0x319c59, 0x319a2a, 0x319a07}};

/// Whether a pool at `pool` hurts a target at `target`, both by their height.
bool PoolHurts(const std::vector<uint8_t>& block, size_t build, float height, float pool, float target) {
    Runner run{block};
    run.single = true;
    run.natives["mtx_offset"] = [](Runner&) {};
    run.natives["vec_y"] = [](Runner&) {};
    Table &props = run.New(), &other = run.New();
    run.Set(props, "damage_area_height", double(height));
    run.Set(run.self, "props", &props);
    run.Set(run.self, "transform", double(pool));
    run.Set(other, "transform", double(target));
    run.stack.assign(1, Cell{1.0});
    run.Push(&other);
    const PoolSite& site = Pools[build];
    const bool hurts = run.Run({site.start, {site.hurt, site.next}}) == site.hurt;
    if (run.stack.size() != (hurts ? 2u : 1u)) throw std::runtime_error("a toxic pool leaves the stack changed");
    return hurts;
}
std::string PoolHurtsAsFarAsIn106() {
    const std::vector<uint8_t>& official = Original(Builds[2]);
    if (!PoolHurts(official, 2, 0.6f, 0, -0.5f) || PoolHurts(official, 2, 0.6f, 0, 0.5f)) return In(2, "the toxic pool was not read");
    for (const size_t b : {0, 1}) {
        const std::vector<uint8_t> block = PatchedBlock(b);
        for (const float height : {0.6f, 1.5f})
            for (const float pool : {0.0f, 12.0f, -7.5f})
                for (const float part : {-2.0f, -1.01f, -1.0f, -0.99f, -0.75f, -0.51f, -0.5f, -0.49f, 0.0f, 0.49f, 0.5f, 0.51f, 0.75f, 1.0f, 2.0f}) {
                    const float target = pool + part * height;
                    const bool wanted = PoolHurts(official, 2, height, pool, target);
                    if (PoolHurts(block, b, height, pool, target) != wanted)
                        return In(b, "a target " + Short(part) + " heights from a toxic pool is " + (wanted ? "spared" : "hurt"));
                }
    }
    return {};
}

/// A pool's look at its time, and at the players before it shows its effect.
struct PoolRestSite {
    uint32_t start, passing, effect, hidden, shown;
};
constexpr PoolRestSite PoolRests[] = {{0x4bb666, 0x4bb677, 0x4bbdb2, 0x4bbd9f, 0x4bbdc6},
                                      {0x4c4e3b, 0x4c4e4c, 0x4c5587, 0x4c5574, 0x4c559b},
                                      {0x319685, 0x3196a5, 0x319dd3, 0x319dc0, 0x319de7}};

/// How far from the players a pool with `auto_off` sleeps, or 0.
double PoolSleepsPast(const std::vector<uint8_t>& block, size_t build, double auto_off) {
    Runner run{block};
    double past = 0;
    run.natives["hibernation_hibernate_mtx"] = [&past](Runner& r) {
        past = r.Pop<double>();
        if (r.Pop<std::string>() != "the pool") throw std::runtime_error("something else than the pool sleeps");
    };
    run.Set(run.self, "auto_off", auto_off);
    run.Set(run.self, "transform", std::string{"the pool"});
    const PoolRestSite& site = PoolRests[build];
    if ((run.Run({site.start, {site.passing}}) == site.passing) != (auto_off > 0)) throw std::runtime_error("a toxic pool ends at the wrong time");
    if (!run.stack.empty()) throw std::runtime_error("a toxic pool leaves the stack changed");
    return past;
}
/// Whether the effect of a pool is shown to a player at `distance`.
bool PoolIsShown(const std::vector<uint8_t>& block, size_t build, double distance) {
    Runner run{block};
    run.natives["proximity_manager_is_anything_in_range"] = [distance](Runner& r) {
        const double range = r.Pop<double>();
        r.Pop<std::string>(), r.Pop<std::string>();
        r.Push(distance <= range);
    };
    Table& world = run.New();
    run.Set(world, "player_proximity_manager", std::string{"the players"});
    run.Set(run.self, "transform", std::string{"the pool"});
    run.Push(&world);
    const PoolRestSite& site = PoolRests[build];
    return run.Run({site.effect, {site.hidden, site.shown}}) == site.shown;
}
std::string PoolRestsAsIn106() {
    const std::vector<uint8_t>& official = Original(Builds[2]);
    if (PoolSleepsPast(official, 2, 0) != 40 || !PoolIsShown(official, 2, 30) || PoolIsShown(official, 2, 31)) return In(2, "the toxic pool was not read");
    for (const size_t b : {0, 1}) {
        const std::vector<uint8_t> block = PatchedBlock(b);
        for (const double auto_off : {-1.0, 0.0, 0.5, 6.0}) {
            const double past = PoolSleepsPast(block, b, auto_off);
            if (past != PoolSleepsPast(official, 2, auto_off)) return In(b, "a toxic pool that lasts " + Short(float(auto_off)) + " sleeps past " + Short(float(past)));
        }
        for (const double distance : {0.0, 29.0, 30.0, 31.0, 39.0, 40.0, 41.0})
            if (PoolIsShown(block, b, distance) != PoolIsShown(official, 2, distance)) return In(b, "the effect of a toxic pool is wrong at " + Short(float(distance)));
    }
    return {};
}

struct RecoilSite {
    uint32_t start, started, voice, handler, done, prompt, fields, sent; // voice, prompt: functions a test stands in for
};
constexpr RecoilSite Recoils[] = {{0x18d3df, 0x18d3eb, 0x16f65f, 0x19625d, 0x19630e, 0x17e08c, 0x71cbb0, 0x71cd32},
                                  {0x197e92, 0x197e9e, 0x179acd, 0x1a0efa, 0x1a0fab, 0x188868, 0x730022, 0x7301a4},
                                  {0x1cae1c, 0x1cae47, 0x1abd8b, 0x1d4174, 0x1d426c, 0x1bb05d, 0x59fed9, 0x5a006b}};

/// The fields of a player the build sends to the others.
std::multiset<std::string> FieldsSent(Runner& run, size_t build) {
    std::multiset<std::string> names;
    run.natives["substated_register_output_fields_for_sm"] = [&names](Runner& r) {
        for (const Cell& field : Runner::Held(r.Pop())) {
            std::string name;
            for (const Cell& part : Runner::Held(field)) name += (name.empty() ? "" : " ") + std::get<std::string>(part);
            names.insert(name);
        }
        if (r.Pop<std::string>() != "AN.Player.Player_Character") throw std::runtime_error("the fields of another object");
    };
    run.stack.clear();
    run.Run({Recoils[build].fields, {Recoils[build].sent}});
    if (!run.stack.empty()) throw std::runtime_error("the fields leave the stack changed");
    return names;
}

/// A player as one machine of a session has it.
struct Shooter {
    Shooter(const std::vector<uint8_t>& block, size_t build_, double counter) : build{build_}, run{block} {
        const RecoilSite& site = Recoils[build];
        run.functions[site.voice] = [](Runner&) {};
        run.functions[site.prompt] = [](Runner& r) { r.Push(false); };
        run.natives["is_reference"] = [](Runner& r) { r.Push(std::holds_alternative<Table*>(r.Pop())); };
        run.natives["havok_behavior_character_trigger_event"] = [this](Runner& r) { recoils += r.Pop<std::string>() == "to_recoil", r.Pop(); };
        run.Set(run.self, "beh_char", 1.0);
        if (counter >= 0) run.Set(run.self, "recoil_counter", counter);
        run.Run({site.start, {site.started}});
    }
    void Step(bool shot) {
        run.natives["q_single_v3"] = [shot](Runner& r) {
            r.stack.resize(r.stack.size() - 6);
            r.Push(shot ? Cell{&r.New()} : Cell{});
        };
        run.stack.clear();
        const RecoilSite& site = Recoils[build];
        run.Run({site.handler, build == 2 ? std::set<uint32_t>{site.done, 0x1d4282} : std::set<uint32_t>{site.done}});
        if (run.stack.size() != 1) throw std::runtime_error("a shot leaves the stack changed");
    }
    size_t build;
    Runner run;
    int recoils = 0;
};

std::string RecoilIsSeen(const std::vector<uint8_t>& block, size_t build) {
    Runner fields{block};
    const std::multiset<std::string> names = FieldsSent(fields, build);
    if (names.size() != (build == 2 ? 47u : 46u)) return "a player has " + std::to_string(names.size()) + " fields";
    const bool sent = names.contains("recoil_counter int8");
    Shooter shooter(block, build, -1), other(block, build, -1);
    const auto told = [&](Shooter& to) {
        if (const Cell counter = shooter.run.Get(shooter.run.self, "recoil_counter"); sent && !std::holds_alternative<std::monostate>(counter)) to.run.Set(to.run.self, "recoil_counter", counter);
    };
    const auto play = [&](int frames, std::vector<Shooter*> watching) {
        int shots = 0;
        for (int frame = 0; frame < frames; ++frame) {
            const bool shot = frame % 3 == 0;
            shots += shot;
            shooter.Step(shot);
            for (Shooter* one : watching) told(*one), one->Step(false);
        }
        return shots;
    };
    int shots = play(630, {&other});
    if (shooter.recoils != shots) return "a player who shoots " + std::to_string(shots) + " times recoils " + std::to_string(shooter.recoils) + " times";
    if (other.recoils != shots) return "others see " + std::to_string(other.recoils) + " of " + std::to_string(shots) + " shots";
    Shooter late(block, build, std::get<double>(shooter.run.Get(shooter.run.self, "recoil_counter")));
    late.Step(false);
    if (late.recoils) return "who joins later sees a shot of before";
    shots = play(9, {&late});
    if (late.recoils != shots) return "who joins later sees " + std::to_string(late.recoils) + " of " + std::to_string(shots) + " shots";
    return {};
}
std::string OthersSeeTheRecoil() {
    for (size_t b = std::size(Builds); b-- > 0;) {
        if (const std::string seen = RecoilIsSeen(b == 2 ? Original(Builds[b]) : PatchedBlock(b), b); !seen.empty()) return In(b, seen);
        if (b == 2) continue;
        Runner released{Original(Builds[b])}, patched = Patched(b);
        std::multiset<std::string> before = FieldsSent(released, b);
        before.insert("recoil_counter int8");
        if (FieldsSent(patched, b) != before) return In(b, "another field of a player is sent");
    }
    return {};
}

struct Property {
    const char* name;
    std::string (*check)();
};
constexpr Property Properties[] = {
    {"a second flick of the stick moves the menu at once", SecondFlickCounts},
    {"what slows a Brute slows its rush", SlowedBruteIsSlower},
    {"a Wraith follows only a target that has a place", WraithFollowsWhatHasAPlace},
    {"an effect that belongs to no player uses the first camera", EffectsAlwaysHaveACamera},
    {"the background of a fading text belongs to its own box", TextBoxIsThere},
    {"a shield is as large as its body", ShieldHasItsOwnSize},
    {"a hive without aliens lets the players out after ten seconds", EmptyHiveOpens},
    {"a melee kill counts once", MeleeKillsCountOnce},
    {"a division gives the XP multiplier 1.06 gives", LeagueGivesItsMultiplier},
    {"the next league is asked for once and shown when a round ends", NextLeagueComesAtOnce},
    {"the leagues of 1.00 have names in all 18 languages", LeaguesHaveNames},
    {"names are written only where they fit", NamesAreRefusedWhereTheyDoNotFit},
    {"enemies have the values of the last update", EnemiesHaveTheLastValues},
    {"a weapon's second upgrade has the chance of the last update", WeaponsHaveTheLastChances},
    {"scenery is on the layer of the last update", SceneryIsOnItsLayer},
    {"the map and the menu focus have the values of the last update", MenusHaveTheLastValues},
    {"the trophy for one explosive counts dead aliens only", ExplosivesCountKills},
    {"an empty weapon clicks five times a second", EmptyWeaponClicksInTurn},
    {"a dead player gets no prompt", DeadPlayersGetNoPrompt},
    {"the captains of Havre leave on a restart", HavreLeavesOnARestart},
    {"a negative bonus stays within its value", NegativeBonusesHaveALimit},
    {"combat music follows aliens only", MusicFollowsAliens},
    {"the Arch Vile's attack goes on and ends as in 1.06", ArchVileKeepsItsAttack},
    {"every reward room gives its reward", RewardRoomsGiveTheirs},
    {"a poison cloud hurts every quarter of a second", PoisonCloudHurtsInTurn},
    {"the shells of the mortar boss have the colours of the last update", MortarShellsHaveTheirColours},
    {"a core taken out of a weapon goes back to the stock, with those that need it", CoresGoBackToTheStock},
    {"Square takes a core out of its slot", SquareTakesACoreOut},
    {"the guide offers to take a core out where there is one", GuideOffersToTakeACoreOut},
    {"an active beacon explodes when another one is activated", OldBeaconExplodes},
    {"the bestiary tells how many of an enemy were killed", BestiaryTellsTheKills},
    {"explosions grow with their level as in 1.06", ExplosionsGrowAsIn106},
    {"a squad is made on the BATTLES screen, once, and the offer returns when it ends", SquadsAreMadeOnTheScreen},
    {"nothing else starts while a squad is made", NothingStartsWhileASquadIsMade},
    {"the League screen of every build asks for a league by its own number", LeaguesAskForTheirNames},
    {"the sixth difficulty level is called as in 1.06 in all 18 languages", SixthLevelHasItsName},
    {"taking out a core has its words and its button in all 18 languages", CoreHasItsWords},
    {"making a squad has its words and its button in all 18 languages", SquadHasItsWords},
    {"every other text of a language stays as it was", OtherTextsStay},
    {"1.06 keeps all its texts", OfficialTextsStay},
    {"a poison cloud hurts as often however many frames are drawn", PoisonCloudFollowsTheSteps},
    {"a poison cloud hurts each target by its own age", PoisonCloudKnowsItsTargets},
    {"the six difficulties are named in every language as in 1.06", LevelsHaveTheirNames},
    {"a toxic pool hurts as far above and below as in 1.06", PoolHurtsAsFarAsIn106},
    {"the others see a player's recoil, each shot once", OthersSeeTheRecoil},
    {"a toxic pool far from the players sleeps and hides its effect as in 1.06", PoolRestsAsIn106},
};

struct Proof {
    const char* mutant;
    const char* symptom;
    int property;
};
constexpr Proof Proofs[] = {
    {"without-down-is-free-once-the-stick-is-let-go", "down waits after the stick was let go", 0},
    {"without-up-is-free-once-the-stick-is-let-go", "up waits after the stick was let go", 0},
    {"without-left-is-free-once-the-stick-is-let-go", "left waits after the stick was let go", 0},
    {"without-right-is-free-once-the-stick-is-let-go", "right waits after the stick was let go", 0},
    {"without-a-slowed-Brute-rushes-slower", "slowed rushes at 10", 1},
    {"without-a-Wraith-target-needs-a-place", "follows a target without a place", 2},
    {"without-effects-of-no-player-use-the-first-camera", "camera -1 for player -1", 3},
    {"without-text-box-background", "a field that is not there", 4},
    {"without-shield-size", "the shield is hit within 0.1", 5},
    {"without-way-out-of-an-empty-hive", "of 0 aliens is closed after 10 seconds", 6},
    {"without-melee-kills-counted-once", "count as 10", 7},
    {"without-league-XP-multiplier", "the XP of a player in division 1", 8},
    {"without-league-XP-multiplier-on-the-HUD", "the HUD of a player in division 1", 8},
    {"without-new-league-right-after-the-round", "asks 0 times for the next league", 9},
    {"without-new-league-replaces-the-ended-one", "the next league is not shown", 9},
    {"names-with-the-old-size", "the block's own size is wrong", 38},
    {"names-of-another-build", "texts are changed", 39},
    {"names-one-league-off", "wanted \"LIGA DE BRONZE\", is \"ELITE\"", 10},
    {"the-last-language-keeps-its-numbers", "texts are wrong in languages 17;", 10},
    {"the-text-beside-a-name-is-changed", "another text 436d454d", 38},
    {"names-without-room", "past the end of the block", 11},
    {"sixth-name-without-room", "past the end of the block", 11},
    {"sixth-level-without-a-name", "wanted \"LENDA\", is \"no text\"", 35},
    {"without-Arch-Vile-min_pursuit_time", "min_pursuit_time is 2", 12},
    {"without-Arch-Vile-attack_time", "attack_time is 3.4", 12},
    {"without-Arch-Vile-max_attack_range", "max_attack_range is 17", 12},
    {"without-hive-boss-comes-first", "a hive boss waits", 12},
    {"without-second-weapon-upgrade-9", "the chance 0.5", 13},
    {"without-scenery-layer-5", "scenery is on layer 5", 14},
    {"without-unlocked-place-on-the-map-has-no-wait", "stays shut for a second", 15},
    {"without-menu-focus-lies-before-its-row", "lies 0.01", 15},
    {"without-explosive-trophy-counts-kills-all", "an alien hurt counts for the trophy", 16},
    {"without-explosive-trophy-counts-kills-19", "an alien hurt counts for the trophy at 7337264", 16},
    {"without-empty-weapon-clicks-at-most-every-0.2-s", "clicks 60 times in a second", 17},
    {"without-dead-players-get-no-prompt", "a dead player gets a prompt", 18},
    {"without-dead-players-get-no-prompt-of-an-activator", "a dead player gets a prompt", 18},
    {"without-meta_Havre_ambush-leaves-on-a-restart", "a captain of Havre stays", 19},
    {"without-meta_Havre_ambush_02-leaves-on-a-restart", "a captain of Havre stays", 19},
    {"without-havre_growth-leaves-on-a-restart", "a captain of Havre stays", 19},
    {"without-negative-bonus-stays-within-its-value-all", "a bonus of -50 on 20 is -50", 20},
    {"without-negative-bonus-stays-within-its-value-10", "a bonus of -50 on 20 is -50", 20},
    {"without-combat-music-follows-aliens-only", "a crate makes combat music", 21},
    {"without-Arch-Vile-waits-a-quarter-of-attack_time", "the Arch Vile's attack is", 22},
    {"without-Arch-Vile-remembers-when-its-target-was-out-of-range", "the Arch Vile's attack is", 22},
    {"without-Arch-Vile-goes-on-0.2-s-after-the-target-is-back-in-range", "the Arch Vile's attack is", 22},
    {"without-every-reward-room-gives-its-reward", "a reward room of another mission gives 0 rewards", 23},
    {"without-poison-cloud-hurts-every-0.25-s", "a poison cloud hurts 60 times in 2 seconds", 24},
    {"cloud-strikes-twice-as-often", "a poison cloud hurts 16 times in 2 seconds", 24},
    {"cloud-strikes-with-the-damage-of-a-step", "a poison cloud hurts by another damage", 24},
    {"cloud-strikes-in-every-step", "a frame of 3 steps hurts 3 times", 40},
    {"cloud-strikes-by-its-own-age", "two targets: target 1 is hurt otherwise", 41},
    {"without-mortar-shell-flame-colour-all", "the flame of a mortar shell is", 25},
    {"without-mortar-shell-smoke-colour-all", "the smoke of a mortar shell is", 25},
    {"without-a-core-taken-out-goes-back-to-the-stock", "leaves nothing, for a field that is not there", 26},
    {"cores-behind-an-empty-slot-stay", "taking a core out of slot 0 of ", 26},
    {"core-counted-for-nothing", " cores lost", 26},
    {"without-Square-takes-the-core-out-of-its-slot", "Square on slot 0 does '| wait'", 27},
    {"without-the-core-page-remembers-the-slot", "the guide of slot 1 with a core is", 28},
    {"without-the-guide-offers-to-take-a-core-out", "the guide of slot 1 with a core is", 28},
    {"without-an-active-beacon-ends-when-another-one-is-activated", "takes this one from Active to Inactive", 29},
    {"without-a-beacon-that-ends-explodes", "does not warn of its explosion", 29},
    {"bonus-for-a-beacon-that-ended", "2 players get the bonus for a beacon that ended", 29},
    {"without-the-bestiary-tells-how-many-aliens-were-killed", "the bestiary shows 'none' in case 1", 30},
    {"kills-of-another-enemy", "the bestiary shows 'none' in case 1", 30},
    {"without-damage-of-an-explosion-above-level-35-1", "place 0: an explosion of level 36 does 1.136", 31},
    {"without-damage-of-an-explosion-above-level-35-2", "place 1: an explosion of level 36 does 1.136", 31},
    {"core-text-without-its-button", "the words for taking out a core", 36},
    {"without-a-squad-is-made-on-the-BATTLES-screen", "'offer' Box members pressed, in CUSA04430", 32},
    {"without-the-offer-of-a-squad-and-the-wait-for-one", "online: ''", 32},
    {"without-the-offer-returns-when-the-squad-is-left", "nobody in it: 'SQUAD'", 32},
    {"without-a-squad-that-was-made-ends-the-wait", "made: 'ana' Box members prompt waving", 32},
    {"without-the-offer-returns-when-the-network-fails", "lost members", 32},
    {"squad-asked-for-twice", "asked again: 'wait' Box members waving pressed, heard pressed, heard stop_scan", 32},
    {"squad-forgotten-by-another-screen", "still being made: 'offer'", 32},
    {"without-no-region-is-chosen-while-a-squad-is-made", "a region is chosen while a squad is made", 33},
    {"without-no-mission-is-chosen-while-a-squad-is-made", "a mission is chosen while a squad is made", 33},
    {"squad-text-without-a-word", "the words for making a squad", 37},
    {"screen-asks-for-the-division", "level 4 asks for menu__league__tier6", 42},
    {"expert-named-as-a-league", "wanted \"ESPECIALISTA\", is \"LIGA ESPECIALISTA\"", 42},
    {"master-named-as-a-division", "wanted \"MAESTRO\", is \"MASTER\"", 42},
    {"legend-under-another-key", "wanted \"LENDA\", is \"no text\"", 42},
    {"difficulty-name-left-empty", "wanted \"ESPECIALISTA\", is \"\"", 42},
    {"expert-and-master-swapped", "wanted \"ESPECIALISTA\", is \"MESTRE\"", 42},
    {"expert-of-another-language", "wanted \"EXPERT\", is \"EKSPERT\"", 42},
    {"expert-right-in-english-only", "wanted \"ESPECIALISTA\", is \"LENDA\"", 42},
    {"professional-left-as-normal", "wanted \"專業\", is \"正常\"", 42},
    {"name-without-its-end", "cannot be told apart", 42},
    {"regional-name-written-over", "another text", 38},
    {"without-toxic-pool-hurts-below-it-as-in-1.06", "a target -0.99 heights from a toxic pool is spared", 43},
    {"pool-turned-upside-down", "a target -0.99 heights from a toxic pool is spared", 43},
    {"pool-hurts-past-its-end", "a target -1 heights from a toxic pool is hurt", 43},
    {"without-recoil-seen-by-others-all", "a player has 45 fields", 44},
    {"without-recoil-seen-by-others-5", "others see 0 of 210 shots", 44},
    {"recoil-of-every-shot-twice", "recoils", 44},
    {"without-a-toxic-pool-far-from-the-players-sleeps", "a toxic pool that lasts -1 sleeps past 0", 45},
    {"pool-sleeps-near-the-players", "a toxic pool that lasts -1 sleeps past 20", 45},
    {"without-a-toxic-pool-shows-its-effect-within-30", "the effect of a toxic pool is wrong at 31", 45},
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

// What the cloud of the released scripts does: it hurts in every step, by the damage of one.
void TestReleasedCloud() {
    for (const size_t b : {0, 1})
        for (const float step : kSteps) {
            const CheckedInput input(In(b, Short(1 / step) + " steps a second"));
            Cloud cloud(Original(Builds[b]), b, step);
            Scene scene(cloud, step, {{0.1}});
            const std::vector<Hit>& hits = scene.Steps(60)[0];
            const auto spared = std::ranges::find_if(hits, [step](const Hit& hit) { return float(hit.damage) != 40 * step; });
            CHECK_SEEN(spared == hits.end(), "hurt by " + Short(spared->damage));
        }
}

// The reward of each division in 1.06's own table, and that every group has its room.
void TestOfficialTable() {
    const std::vector<uint8_t>& official = Original(Builds[2]);
    const uint8_t rewards[] = {0x01, 0x06, 1, 0x06, 2, 0x06, 3, 0x06, 4, 0x3f, 5};
    CHECK_SEEN(std::equal(std::begin(rewards), std::end(rewards), official.begin() + std::ptrdiff_t(Get32(&official[0x14]) + 0x5c47)), "1.06 has other rewards");
    for (size_t b = 0; b < std::size(Builds); ++b)
        for (const ParityGroup group : {PARITY_LEAGUES, PARITY_OFFICIAL_FIXES}) {
            size_t count = 0, added = 0;
            const ParityEdit* edits = build_parity_script_edits(Builds[b], group, &count);
            for (size_t i = 0; i < count; ++i) added += edits[i].appended ? std::strlen(edits[i].appended) / 2 : 0;
            CHECK_SEEN((count == 0) == (b == 2 && group == PARITY_LEAGUES) && added <= build_parity_script_extra(), std::to_string(added) + " bytes");
        }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string broken;
    try {
        TestOfficialTable();
        TestReleasedCloud();
        TestProperties();
    } catch (const std::exception& error) {
        broken = error.what();
    }
    CHECK_SEEN(broken.empty(), broken);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
