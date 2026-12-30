// The six difficulty levels of CUSA00062 1.06 in the older builds: the scripts of each prepared build that define, list,
// lock, choose, win, save and load a level run as patched, beside the definitions of 1.06, and the difficulty screen's
// layout is fitted and served from each installed stream.dat. No file of the game is written.
//   aln-six-difficulties-tests
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include "controller_prompts.h"
#include "mutant_switch.h"
#include "runtime.h"
#include "stated_runner.h"
#include "ultrawide_layout.h"

using stated::Address;
using stated::Cell;
using stated::Items;
using stated::Runner;
using stated::Table;

namespace {

constexpr const char* Builds[] = {"CUSA00062-1.00", "CUSA04430-1.00", "CUSA00062-1.06"};
constexpr size_t kOlder = 2; // the first two lack the levels

uint64_t g_served = 0;

struct Change {
    const char *mutant, *edit, *from, *to;
};
constexpr Change Changes[] = {
    {"legend-adds-14", "six difficulty levels", "06140b0114a08462e1", "060e0b0114a08462e1"},
    {"expert-needs-another-mission", "six difficulty levels", "0740060000", "0741060000"},
    {"legend-needs-expert", "six difficulty levels", "06040b0114ce9030d3", "06030b0114ce9030d3"},
    {"melee-kills-left-out", "the status page has the counters of 1.01", "0d0111e0c7db001f1302", "0d010f01000000000000"},
    {"no-accuracy-once-shots-were-fired", "the status page has the counters of 1.01", "0601311c", "0601311d"},
    {"ark-ship-adds-14", "two difficulty levels of the Ark Ship", "06140b0114a08462e1", "060e0b0114a08462e1"},
    {"won-only-where-it-was-won", "a won difficulty level is completed", "0b00128f7afecb1c", "0b00128f7afecb1d"},
    {"focus-past-the-last-level", "last chosen difficulty is focused", "06012a", "06002a"},
    {"ark-ship-heroes-from-level-20", "Ark Ship heroes count as level 30 in the level of a mission", "061d08", "061408"},
    {"locked-level-can-be-chosen", "locked difficulty levels cannot be chosen", "030b0214c8cf6eea", "040b0214c8cf6eea"},
    {"first-level-has-the-rewards-of-the-second", "the second level of the Ark Ship has its own rewards", "06002f", "06ff2f"},
    {"any-mission-has-the-rewards", "the second level of the Ark Ship has its own rewards", "042c1d", "032d1d"},
};

} // namespace

const ParityEdit* MutatedEdits(const ParityEdit* edits, size_t count) {
    static std::vector<ParityEdit> copy;
    static std::string changed;
    copy.assign(edits, edits + count);
    for (ParityEdit& edit : copy) {
        std::string without = std::string{"without-"} + edit.name;
        std::ranges::replace(without, ' ', '-');
        if (MutantOn(without.c_str())) edit.after = edit.before, edit.appended = nullptr;
        for (const Change& change : Changes) {
            if (std::strcmp(edit.name, change.edit) || !edit.appended) continue;
            const char* found = std::strstr(edit.appended, change.from);
            if (!found) throw std::runtime_error(std::string{"nothing to change for "} + change.mutant);
            if (!MutantOn(change.mutant)) continue;
            changed = edit.appended;
            changed.replace(size_t(found - edit.appended), std::strlen(change.from), change.to);
            edit.appended = changed.c_str();
        }
    }
    return copy.data();
}

extern "C" int runtime_file_overlay(const char*, uint64_t, const RuntimeFilePatch* patches, size_t count) {
    for (size_t i = 0; i < count; ++i) g_served += patches[i].size;
    return 0;
}

namespace {

const std::vector<uint8_t>& Original(size_t build) {
    static std::vector<uint8_t> blocks[std::size(Builds)];
    if (blocks[build].empty() && !LoadBlock(Builds[build], blocks[build]))
        throw std::runtime_error(std::string{"no script block of "} + Builds[build] + " in game/prepared");
    return blocks[build];
}

struct Pair {
    uint32_t start[3], stop[3];
    stated::Site In(size_t build) const { return {start[build], {stop[build]}}; }
};
// The same piece of CUSA00062 1.00, of CUSA04430 and, where the test needs it, of 1.06.
constexpr Pair kCampaign{{0x11a46d, 0x122826, 0x14c5ce}, {0x11a494, 0x12284d, 0x14c679}};
constexpr Pair kArkShip{{0x11a232, 0x1225eb, 0x14c20d}, {0x11a26c, 0x122625, 0x14c285}};
constexpr Pair kAdded{{0x24c24d, 0x253524, 0x24ba1b}, {0x24c2c6, 0x25359d, 0x24ba94}};
constexpr Pair kIcons{{0x6e35ce, 0x6f5dd0, 0}, {0x6e3667, 0x6f5e69, 0}};
constexpr Pair kRows{{0x6e36d9, 0x6f5edb, 0}, {0x6e38ba, 0x6f60bc, 0}};
constexpr Pair kLargeIcon{{0x6e6bc3, 0x6f93ff, 0}, {0x6e6bcb, 0x6f9407, 0}};
constexpr Pair kColours{{0x6e6c34, 0x6f9470, 0}, {0x6e6ca7, 0x6f94e3, 0}};
constexpr Pair kFocus{{0x6e3767, 0x6f5f69, 0}, {0x6e3772, 0x6f5f74, 0}};
constexpr Pair kSquadFocus{{0x6e392a, 0x6f612c, 0}, {0x6e3935, 0x6f6137, 0}};
constexpr Pair kKeep{{0x6e58db, 0x6f80e2, 0}, {0x6e58e0, 0x6f80e7, 0}};
constexpr Pair kNames{{0x236e21, 0x23de96, 0}, {0x236e28, 0x23de9d, 0}};
constexpr Pair kMapName{{0x6dbe61, 0x6ee254, 0}, {0x6dbe71, 0x6ee264, 0}};
constexpr Pair kGameName{{0x6e0056, 0x6f245f, 0}, {0x6e0066, 0x6f246f, 0}};
constexpr Pair kWon{{0x128d37, 0x13242a, 0}, {0x128d3e, 0x132431, 0}};
constexpr Pair kSaved{{0x122aad, 0x12b512, 0}, {0x122ab4, 0x12b519, 0}};
constexpr Pair kLoaded{{0x11d5ad, 0x125a36, 0}, {0x11d5b6, 0x125a3f, 0}};
// Jumps of the original scripts to the functions a test stands in for.
constexpr uint32_t kLocalText[] = {0x6e380f, 0x6f6011}, kTranslate[] = {0x236de8, 0x23de5d}, kHudLevel[] = {0x6e35d3, 0x6f5dd5},
                   kPlace[] = {0x6e365e, 0x6f5e60};
constexpr int kMothership = 1600, kArkShipId = 1601;

/// One start of the game: the build's scripts with the port's patches, or as released.
struct Game {
    explicit Game(size_t build_, bool patched = true) : build{build_}, run{Block(build_, patched)} {
        run.Know("completed_difficulty_level", 0xd33090ce);
        run.Know("DIFFICULTY_LEVEL4", 0x0ceaf985);
        run.Know("DIFFICULTY_LEVEL5", 0x1292a360);
        run.Know("DIFFICULTY_LEVEL6", 0x7c6b9cbe);
        run.Know("completed", 0xcbfe7a8f);
        GiveLists(run);
        run.natives["vec4_1"] = [](Runner& r) { r.Push(1.0); };
        run.natives["vec4"] = [](Runner& r) {
            const double a = r.Pop<double>(), blue = r.Pop<double>(), green = r.Pop<double>(), red = r.Pop<double>();
            if (a != 1) throw std::runtime_error("a colour one can see through");
            r.Push(std::round(red * 1000) + std::round(green * 10) * 10 + std::round(blue * 10));
        };
        run.natives["str_local"] = [](Runner& r) { r.Pop(), r.Push(std::string{"in the player's language"}); };
        run.natives["genmesh_new"] = [this](Runner& r) {
            r.Pop(), glyphs.push_back(std::get<std::string>(r.At(0)));
            r.Pop(), r.Pop(), r.Push(&r.New());
        };
        if (build < kOlder) {
            run.functions[Target(kLocalText[build])] = [](Runner& r) {
                const std::string key = r.Pop<std::string>();
                r.Pop(), r.Push(key);
            };
            run.functions[Target(kTranslate[build])] = [](Runner& r) {
                const std::string text = r.Pop<std::string>();
                r.Push(r.Pop<std::string>() + "=" + text);
            };
            run.functions[Target(kHudLevel[build])] = [](Runner& r) { r.Push(0.0); };
            run.functions[Target(kPlace[build])] = [this](Runner& r) {
                r.Pop(), r.Pop(), places.push_back(r.Pop<std::string>());
                if (r.Pop<std::string>() != "Menu_Mission_Difficulty") throw std::runtime_error("an icon on another page");
                r.Pop(), r.Push(0.0);
            };
        }
        run.Set(run.self, "state_machine", std::string{"AN.Menu.Screens.Missions"});
    }

    static std::vector<uint8_t> Block(size_t build, bool patched) {
        std::vector<uint8_t> block = Original(build);
        if (!patched || build >= kOlder) return block;
        size_t size = block.size();
        block.resize(size + PARITY_GROUPS * build_parity_script_extra());
        const char* why = "";
        for (const ParityGroup group : {PARITY_DIFFICULTIES, PARITY_STATUS}) {
            size = build_parity_script_patch(block.data(), size, block.size(), Builds[build], group, &why);
            if (!size) throw std::runtime_error(std::string{Builds[build]} + ": " + why);
        }
        block.resize(size);
        return block;
    }
    uint32_t Target(uint32_t jump) const {
        if (run.Byte(jump) != 0x1b) throw std::runtime_error("no jump to a function of the menus");
        uint32_t to = 0;
        for (int i = 3; i >= 0; --i) to = to << 8 | run.Byte(jump + 1 + uint32_t(i));
        return to;
    }

    Table& Mission(int id) {
        Table& mission = run.New();
        run.Set(mission, "id", double(id));
        run.Set(mission, "completed", false);
        run.stack = {&mission};
        run.Run((id == kArkShipId ? kArkShip : kCampaign).In(build));
        return mission;
    }
    std::vector<Cell> Levels(const Table& mission) const {
        const Cell levels = run.Get(mission, "difficulty_levels");
        return std::holds_alternative<std::monostate>(levels) ? std::vector<Cell>{} : Runner::Held(levels);
    }
    void Complete(Table& mission, size_t level) { run.Set(*std::get<Table*>(Levels(mission).at(level)), "completed", true); }
    std::string Won(const Table& mission) const {
        std::string won;
        for (const Cell& level : Levels(mission)) won += run.Get(*std::get<Table*>(level), "completed") == Cell{true} ? '1' : '0';
        return won;
    }
    void Story(std::vector<Cell> missions) {
        Table& data = run.New();
        run.Set(data, "Data", &run.NewItems(std::move(missions)));
        GiveProperties(run, {{"menu_data_story_missions", &data}});
    }
    /// The difficulty screen of a mission, opened.
    void Open(Table& mission) {
        Table &start = run.New(), &boxes = run.New();
        run.Set(start, "mission", &mission);
        run.Set(run.self, "start", &start);
        glyphs.clear(), places.clear();
        run.stack = {&boxes, 0.0, 0.0, 0.0};
        run.Run(kIcons.In(build));
        if (run.stack.size() != 4) throw std::runtime_error("the icons leave the stack changed");
    }
    std::vector<Table*> Rows() {
        std::vector<Table*> rows;
        run.natives["list_add"] = [&rows](Runner& r) { rows.push_back(r.Pop<Table*>()), r.Pop(); };
        run.stack.clear();
        run.Run(kRows.In(build));
        GiveLists(run);
        return rows;
    }
    std::string RowTexts() {
        std::string all;
        for (const Table* row : Rows()) {
            const Cell enabled = run.Get(*row, "enabled");
            all += (all.empty() ? "" : ", ") + std::get<std::string>(run.Get(*row, "text"));
            all += enabled == Cell{false} && std::get<double>(run.Get(*row, "tag")) == -1 ? " locked" : "";
        }
        return all;
    }

    size_t build;
    Runner run;
    std::vector<std::string> glyphs, places;
};

std::string In(size_t build, const std::string& seen) { return std::string{Builds[build]} + ": " + seen; }
std::string Joined(const std::vector<std::string>& texts) {
    std::string all;
    for (const std::string& text : texts) all += (all.empty() ? "" : " ") + text;
    return all;
}

/// What the levels of a mission add to its aliens, through the function that gives a mission its level.
std::string Added(size_t build, int id, bool patched = true) {
    Game game(build, patched);
    Table& mission = game.Mission(id);
    std::string added;
    for (int level = 0; level < 7; ++level) {
        game.run.Set(mission, "difficulty", double(level));
        game.run.stack = {&mission, 0.0};
        game.run.Run(kAdded.In(build));
        added += (added.empty() ? "" : " ") + std::to_string(int(std::get<double>(game.run.At(0))));
    }
    return added;
}

std::string LevelsAreThoseOf106() {
    for (const int id : {1, kArkShipId}) {
        const std::string official = Added(2, id);
        if (official != (id == 1 ? "0 2 4 8 14 20 20" : "4 20 20 20 20 20 20")) return "1.06 itself adds " + official;
        for (size_t b = 0; b < kOlder; ++b) {
            if (const std::string released = Added(b, id, false); released != (id == 1 ? "0 2 4 4 4 4 4" : "4 4 4 4 4 4 4"))
                return In(b, "as released its levels add " + released);
            if (const std::string added = Added(b, id); added != official) return In(b, std::string{id == 1 ? "the levels of the campaign" : "the levels of the Ark Ship"} + " add " + added);
        }
    }
    return {};
}

/// A character: the level a new one starts from is 0, shown as 1, and 29 is the last, shown as 30.
struct Hero {
    int level, ship, world;
};
void Play(Game& game, const Hero& hero) {
    Runner& run = game.run;
    Table &inventory = run.New(), &armor = run.New(), &settings = run.New(), &props = run.New();
    if (hero.level >= 0) run.Set(armor, "upgrade_level", double(hero.level)), run.Set(inventory, "armor", &armor);
    run.Set(inventory, "battleship_level", double(hero.ship));
    run.Set(inventory, "world_level", double(hero.world));
    run.Set(settings, "demo_mode", false);
    run.Set(props, "level_cap", 29.0);
    if (game.build == 2) {
        Table& players = run.New();
        run.Set(players, "player_data", &run.NewItems({&inventory}));
        GiveProperties(run, {{"menu_data_inventory", &players}, {"global_settings", &settings}, {"default_armor_props", &props}});
    } else {
        GiveProperties(run, {{"menu_data_inventory", &inventory}, {"global_settings", &settings}, {"default_armor_props", &props}});
    }
    run.natives["is_debug_enabled"] = [](Runner& r) { r.Push(false); };
    run.natives["tweakable_get"] = [](Runner& r) { r.Pop(), r.Push(-1.0); };
    run.natives["max"] = [](Runner& r) {
        const double right = r.Pop<double>();
        r.Push(std::fmax(right, r.Pop<double>()));
    };
}
/// The level of a mission's aliens: the function that gives it, whole.
int AlienLevel(size_t build, int id, int level, const Hero& hero) {
    constexpr uint32_t starts[] = {0x24c24b, 0x253522, 0x24ba19}, kDone = 0xfffffff0;
    Game game(build);
    Play(game, hero);
    Table& mission = game.Mission(id);
    game.run.Set(mission, "difficulty", double(level));
    game.run.stack = {&mission, Address{kDone}};
    game.run.Run({starts[build], {kDone}});
    return int(std::get<double>(game.run.At(0)));
}
/// 1.00 computes it in three more places: a random game, a started mission and the level a screen shows.
int AlienLevelIn(size_t place, int id, int level, const Hero& hero) {
    constexpr uint32_t starts[] = {0x27a844, 0x6bf655, 0x6d4c02}, kDone = 0xfffffff0;
    Game game(0);
    Play(game, hero);
    Table& mission = game.Mission(id);
    game.run.stack = {Address{kDone}, &mission, game.Levels(mission).at(size_t(level))};
    game.run.Run({starts[place], {0x27a668, 0x27a715, 0x6bf4c5, 0x6bf531, 0x6bf57e, 0x6c1ee4, 0x6c1f31, 0x6c1f6d, kDone}});
    return int(std::get<double>(game.run.At(0)));
}
constexpr Hero Heroes[] = {{-1, 0, 0}, {0, 0, 0}, {1, 0, 0}, {9, 3, 0}, {28, 0, 0}, {29, 0, 0}, {29, 10, 1}, {29, 60, 1}, {29, 249, 1}, {29, 255, 1}, {29, 256, 1}, {29, 299, 1}, {29, 300, 1}};
std::string AliensHaveTheLevelOf106() {
    for (const int id : {1, kArkShipId})
        for (const Hero& hero : Heroes)
            for (int level = 0; level < (id == 1 ? 6 : 2); ++level) {
                const int wanted = AlienLevel(2, id, level, hero);
                const std::string what = std::string{id == 1 ? "a mission" : "the Ark Ship"} + " at level " + std::to_string(level) + " with a hero of level " + std::to_string(hero.level) + " has aliens of level ";
                if (wanted < 0 || wanted > 99) return "1.06 itself: " + what + std::to_string(wanted);
                for (size_t b = 0; b < kOlder; ++b)
                    if (const int seen = AlienLevel(b, id, level, hero); seen != wanted) return In(b, what + std::to_string(seen) + ", in 1.06 " + std::to_string(wanted));
                for (size_t place = 0; place < 3; ++place)
                    if (const int seen = AlienLevelIn(place, id, level, hero); seen != wanted) return "1.00, place " + std::to_string(place) + ": " + what + std::to_string(seen) + ", in 1.06 " + std::to_string(wanted);
            }
    return {};
}

/// What a level needs, as 1.06 has it.
std::string Needs(Game& game, const Table& mission) {
    std::string needs;
    for (const Cell& level : game.Levels(mission)) {
        const Cell given = game.run.Get(*std::get<Table*>(level), "prerequisites");
        needs += needs.empty() ? "" : " ";
        if (!std::holds_alternative<Table*>(given)) {
            needs += "-";
            continue;
        }
        for (const char* field : {"completed_story_mission", "completed_difficulty_level"})
            if (const Cell value = game.run.Get(*std::get<Table*>(given), field); std::holds_alternative<double>(value))
                needs += (field[10] == 's' ? "mission" : "level") + std::to_string(int(std::get<double>(value)));
    }
    return needs;
}
std::string NeedsAreThoseOf106() {
    for (const int id : {1, kArkShipId}) {
        Game official(2);
        const std::string wanted = Needs(official, official.Mission(id));
        for (size_t b = 0; b < kOlder; ++b) {
            Game game(b);
            if (const std::string needs = Needs(game, game.Mission(id)); needs != wanted) return In(b, "the levels need " + needs + ", in 1.06 " + wanted);
        }
    }
    return {};
}

std::string LockedLevelsSayWhy() {
    for (size_t b = 0; b < kOlder; ++b) {
        Game game(b);
        Table &mission = game.Mission(1), &mothership = game.Mission(kMothership), &ark = game.Mission(kArkShipId);
        game.run.Set(mothership, "title", std::string{"Mothership"});
        game.Story({&mission, &mothership, &ark});
        const std::string open = "DIFFICULTY_LEVEL1, DIFFICULTY_LEVEL2, DIFFICULTY_LEVEL3, ";
        const std::string master = "DIFFICULTY_LEVEL5 (DIFFICULTY_LEVEL4) locked", legend = "DIFFICULTY_LEVEL6 (DIFFICULTY_LEVEL5) locked";
        const auto seen = [&](Table& of, const std::string& wanted, const char* when) {
            game.Open(of);
            const std::string rows = game.RowTexts();
            return rows == wanted ? std::string{} : In(b, std::string{when} + " the screen has " + rows);
        };
        std::string wrong = seen(mission, open + "DIFFICULTY_LEVEL4 (Mothership) locked, " + master + ", " + legend, "before the Mothership");
        if (wrong.empty()) wrong = seen(ark, "DIFFICULTY_LEVEL3, DIFFICULTY_LEVEL6 (DIFFICULTY_LEVEL3) locked", "on the Ark Ship");
        game.run.Set(mothership, "completed", true);
        if (wrong.empty()) wrong = seen(mission, open + "DIFFICULTY_LEVEL4, " + master + ", " + legend, "after the Mothership");
        game.Complete(mission, 3);
        if (wrong.empty()) wrong = seen(mission, open + "DIFFICULTY_LEVEL4, DIFFICULTY_LEVEL5, " + legend, "after Expert");
        game.Complete(mission, 4);
        if (wrong.empty()) wrong = seen(mission, open + "DIFFICULTY_LEVEL4, DIFFICULTY_LEVEL5, DIFFICULTY_LEVEL6", "after Master");
        game.Complete(ark, 0);
        if (wrong.empty()) wrong = seen(ark, "DIFFICULTY_LEVEL3, DIFFICULTY_LEVEL6", "on the Ark Ship after its first level");
        if (!wrong.empty()) return wrong;
        // Another character has its own missions, whatever its place in the list of characters.
        Game other(b);
        Table &again = other.Mission(1), &undone = other.Mission(kMothership);
        other.run.Set(undone, "title", std::string{"Mothership"});
        other.Story({&again, &undone});
        other.Open(again);
        if (other.RowTexts().find("LEVEL4 (Mothership) locked") == std::string::npos) return In(b, "a new character has levels of another");
    }
    return {};
}

std::string IconsShowTheState() {
    for (size_t b = 0; b < kOlder; ++b)
        for (const bool done : {false, true}) {
            Game game(b);
            Table &mission = game.Mission(1), &mothership = game.Mission(kMothership);
            game.run.Set(mothership, "title", std::string{"Mothership"});
            game.run.Set(mothership, "completed", done);
            if (done) game.Complete(mission, 3), game.Complete(mission, 4);
            game.Story({&mission, &mothership});
            game.Open(mission);
            if (Joined(game.places) != "Icon1_1 Icon1_2 Icon1_3 Icon1_4 Icon1_5 Icon1_6") return In(b, "the icons are in " + Joined(game.places));
            const std::string glyphs = Joined(game.glyphs), hard = done ? "GAME_MODE_HARDCORE" : "MAP_LOCK";
            if (glyphs != "GAME_MODE_NORMAL GAME_MODE_NORMAL GAME_MODE_HARDCORE " + hard + " " + hard + " " + hard) return In(b, "the icons are " + glyphs);
            for (const int level : {0, 2, 3, 4, 5}) {
                constexpr int wanted[] = {3, 3120, 3, 3120, 3000, 3240};
                game.run.stack = {double(level), 0.0, 0.0, 0.0, 0.0, 0.0};
                game.run.Run(kLargeIcon.In(b));
                if (std::lround(std::get<double>(game.run.At(1)) * 3) != wanted[level]) return In(b, "the large icon of level " + std::to_string(level + 1) + " has another colour");
            }
            for (int focused = 0; focused < 6; ++focused) {
                std::vector<int> colours;
                game.run.natives["genmesh_set_color"] = [&colours](Runner& r) { colours.push_back(int(std::round(r.Pop<double>() * 3))), r.Pop(); };
                game.run.stack = {double(focused), 0.0, 0.0};
                game.run.Run(kColours.In(b));
                // White is 3, a locked one 1, the focused one black.
                std::vector<int> wanted = done ? std::vector<int>{3, 3120, 3, 3120, 3000, 3240} : std::vector<int>{3, 3120, 3, 1, 1, 1};
                wanted[size_t(focused)] = 0;
                if (colours != wanted) {
                    std::string seen;
                    for (const int colour : colours) seen += " " + std::to_string(colour);
                    return In(b, "with level " + std::to_string(focused + 1) + " focused the icons have the colours" + seen);
                }
            }
        }
    return {};
}

std::string ChoiceIsKept() {
    for (size_t b = 0; b < kOlder; ++b)
        for (const size_t levels : {3u, 6u})
            for (const Pair& focus : {kFocus, kSquadFocus})
                for (const int chosen : {-1, 0, 1, 2, 3, 5, 9}) {
                    Game game(b);
                    Table &start = game.run.New(), &mission = game.run.New(), &map = game.run.New(), &kept = game.run.New();
                    if (chosen >= 0) game.run.Set(mission, "difficulty", double(chosen));
                    game.run.Set(start, "mission", &mission);
                    game.run.Set(game.run.self, "start", &start);
                    game.run.Set(map, "savedata", &kept);
                    game.run.stack = {&map};
                    game.run.Run(kKeep.In(b));
                    if (game.run.stack.size() != 3 || game.run.At(0) != Cell{&map} || game.run.At(1) != Cell{std::string{"menu_mission_select"}}) return In(b, "the map is left wrong");
                    game.run.Set(game.run.self, "props", &map);
                    game.run.stack = {&game.run.NewItems(std::vector<Cell>(levels, Cell{0.0})), 0.0, 0.0, 0.0};
                    game.run.Run(focus.In(b));
                    const double at = std::get<double>(game.run.At(0)), wanted = chosen < 0 ? 1 : std::min(double(chosen), double(levels) - 1);
                    if (at != wanted) return In(b, "level " + std::to_string(int(at)) + " is focused after " + std::to_string(chosen) + " of " + std::to_string(levels));
                }
    return {};
}

std::string NamesAreTranslated() {
    for (size_t b = 0; b < kOlder; ++b) {
        Game game(b);
        Table& names = game.run.New();
        game.run.stack = {&names, std::string{"HARD"}};
        game.run.Run(kNames.In(b));
        const char* wanted[] = {"HARD", "menu__missions__difficulty_level4=HARD", "menu__missions__difficulty_level5=HARD", "menu__missions__difficulty_level6=LEGENDARY"};
        for (int i = 0; i < 4; ++i)
            if (const Cell name = game.run.Get(names, "DIFFICULTY_LEVEL" + std::to_string(i + 3)); name != Cell{std::string{wanted[i]}})
                return In(b, "level " + std::to_string(i + 3) + " has another name");
    }
    return {};
}

std::string ArkShipHasItsNames() {
    for (size_t b = 0; b < kOlder; ++b)
        for (const int id : {1, kArkShipId}) {
            Game game(b);
            Table &mission = game.Mission(id), &session = game.run.New();
            game.run.Set(game.run.self, "focus_mission", &mission);
            for (int level = 0; level < int(game.Levels(mission).size()); ++level) {
                game.run.Set(session, "difficulty", double(level));
                const std::string wanted = "DIFFICULTY_LEVEL" + std::to_string(id == 1 ? level + 1 : level * 3 + 3);
                game.run.stack = {&session, 0.0, 0.0};
                game.run.Run(kMapName.In(b));
                if (game.run.At(0) != Cell{wanted}) return In(b, "the map calls it " + std::get<std::string>(game.run.At(0)) + ", not " + wanted);
                game.run.stack.assign(12, 0.0);
                game.run.At(4) = &session, game.run.At(11) = &mission;
                game.run.Run(kGameName.In(b));
                if (game.run.At(0) != Cell{wanted}) return In(b, "an open game calls it " + std::get<std::string>(game.run.At(0)) + ", not " + wanted);
            }
        }
    return {};
}

/// A mission is won at a level; what is completed afterwards.
std::string After(size_t build, int id, const std::vector<size_t>& before, bool mothership_done, int won_at) {
    Game game(build);
    Table &mission = game.Mission(id), &mothership = game.Mission(kMothership), &session = game.run.New();
    game.run.Set(mothership, "completed", mothership_done);
    for (const size_t level : before) game.Complete(mission, level);
    game.Story({&mission, &mothership});
    if (won_at >= 0) game.run.Set(session, "difficulty", double(won_at));
    game.run.stack.assign(26, 0.0);
    game.run.At(6) = &mission, game.run.At(22) = &session;
    game.run.Run(kWon.In(build));
    if (game.run.stack.size() != 27 || game.run.At(0) != Cell{false}) return "the mission's own mark is lost";
    return game.Won(mission);
}
std::string WonLevelsCount() {
    struct Win {
        int id;
        std::vector<size_t> before;
        bool mothership;
        int at;
        const char* after;
    };
    const Win wins[] = {{1, {}, false, 0, "100000"}, {1, {}, false, 2, "001000"}, {1, {}, true, 3, "000100"}, {1, {3}, true, 4, "000110"},
                        {1, {3, 4}, true, 5, "000111"}, {1, {3}, true, 3, "000100"}, {1, {}, false, 3, "000000"}, {1, {}, true, 4, "000000"},
                        {1, {3}, true, 5, "000100"}, {1, {}, true, 6, "000000"}, {1, {}, true, -1, "000000"}, {kArkShipId, {}, true, 0, "10"},
                        {kArkShipId, {}, true, 1, "00"}, {kArkShipId, {0}, true, 1, "11"}};
    for (size_t b = 0; b < kOlder; ++b)
        for (const Win& win : wins)
            if (const std::string after = After(b, win.id, win.before, win.mothership, win.at); after != win.after)
                return In(b, "mission " + std::to_string(win.id) + " won at level " + std::to_string(win.at) + " has " + after + ", not " + win.after);
    return {};
}

std::string LevelsAreSaved() {
    for (size_t b = 0; b < kOlder; ++b)
        for (const int id : {1, kArkShipId})
            for (unsigned set = 0; set < 64; set += id == 1 ? 1 : 21) {
                Game game(b);
                Table &mission = game.Mission(id), &saved = game.run.New(), &loaded = game.Mission(id);
                std::string won(game.Levels(mission).size(), '0');
                for (size_t level = 0; level < won.size(); ++level)
                    if (set >> level & 1) game.Complete(mission, level), won[level] = '1';
                game.run.stack = {&mission, &saved};
                game.run.Run(kSaved.In(b));
                if (game.Levels(saved).size() != won.size()) return In(b, "the save has " + std::to_string(game.Levels(saved).size()) + " levels");
                for (const Cell& level : game.Levels(saved))
                    if (!std::holds_alternative<bool>(level)) return In(b, "the save has something else than yes and no, which 1.06 cannot read");
                game.run.stack = {&saved, 0.0, &loaded};
                game.run.Run(kLoaded.In(b));
                if (game.Won(loaded) != won) return In(b, won + " comes back as " + game.Won(loaded));
            }
    return {};
}

std::string OtherSavesAreRead() {
    for (size_t b = 0; b < kOlder; ++b)
        for (const int stored : {-1, 0, 1, 3, 6, 9}) {
            Game game(b);
            Table &saved = game.run.New(), &loaded = game.Mission(1);
            if (stored >= 0) game.run.Set(saved, "difficulty_levels", &game.run.NewItems(std::vector<Cell>(size_t(stored), Cell{true})));
            game.run.stack = {&saved, 0.0, &loaded};
            game.run.Run(kLoaded.In(b));
            const std::string won = game.Won(loaded), wanted = std::string(size_t(std::clamp(stored, 0, 6)), '1') + std::string(size_t(6 - std::clamp(stored, 0, 6)), '0');
            if (won != wanted) return In(b, "a save with " + std::to_string(stored) + " levels gives " + won);
            Table &plain = game.run.New(), &row = game.run.New();
            game.run.stack = {&plain, &row};
            game.run.Run(kSaved.In(b));
            if (!game.Levels(row).empty()) return In(b, "a mission without levels is saved with some");
        }
    return {};
}

const AlnControllerScenePatch* Layout(const char* build) {
    size_t count = 0;
    const AlnControllerScenePatch* table = AlnControllerScenePatches(&count);
    for (size_t i = 0; i < count; ++i)
        if (!std::strcmp(table[i].build, build) && !std::strcmp(table[i].name, "menu_layout")) return &table[i];
    throw std::runtime_error(std::string{"no menu layout of "} + build);
}
constexpr size_t kSource = 0x18;
std::vector<unsigned char> Payload(const char* build, bool xbox) {
    const AlnControllerScenePatch* block = Layout(build);
    std::vector<unsigned char> packed(block->original_zsize), payload(block->original_dsize);
    const std::string path = std::string{ALN_SOURCE_DIR} + "/game/prepared/" + build + "/stream.dat";
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) throw std::runtime_error("no " + path);
    const bool read = !std::fseek(file, long(block->offset + block->payload_offset), SEEK_SET) && std::fread(packed.data(), 1, packed.size(), file) == packed.size();
    std::fclose(file);
    uLongf size = uLongf(payload.size());
    if (!read || uncompress(payload.data(), &size, xbox ? block->data : packed.data(), xbox ? uLong(block->zsize) : uLong(packed.size())) != Z_OK)
        throw std::runtime_error("the menu layout does not inflate");
    return payload;
}
struct Box {
    double left, right, top, bottom, line;
};
std::map<std::string, Box> Boxes(const std::vector<unsigned char>& payload, const std::string& of = "Menu_Mission_Difficulty") {
    std::string text;
    for (size_t i = kSource; i < payload.size(); ++i)
        if (!std::isspace(payload[i])) text += char(payload[i]);
    std::map<std::string, Box> boxes;
    const std::string page = "{box_page=\"" + of + "\",box_name=\"";
    for (size_t at = text.find(page); at != std::string::npos; at = text.find(page, at + 1)) {
        const std::string entry = text.substr(at, text.find('}', at) - at);
        const auto number = [&entry](const char* field) {
            const size_t found = entry.find(std::string{","} + field + "=");
            return found == std::string::npos ? 0.0 : std::strtod(entry.c_str() + found + std::strlen(field) + 2, nullptr);
        };
        const size_t name = page.size();
        boxes[entry.substr(name, entry.find('"', name) - name)] = {number("left"), number("right"), number("top"), number("bottom"), number("line_height")};
    }
    return boxes;
}
std::string RowsHaveTheirPlaces() {
    for (size_t b = 0; b < kOlder; ++b)
        for (const bool xbox : {false, true}) {
            const std::vector<unsigned char> before = Payload(Builds[b], xbox);
            std::vector<unsigned char> payload = before;
            std::string error;
            if (!aln::FitSixDifficulties(payload, kSource, error)) return In(b, error);
            if (payload.size() != before.size() || !std::equal(before.begin(), before.begin() + kSource, payload.begin())) return In(b, "another size or header");
            std::map<std::string, Box> old = Boxes(before), now = Boxes(payload);
            const Box list = now["Box1"], first = now["Box1_Item"];
            if (std::lround((list.top - list.bottom) / (first.top - first.bottom) * 100) < 600) return In(b, "the list has no room for six rows");
            for (int row = 0; row < 6; ++row) {
                const Box icon = now["Icon1_" + std::to_string(row + 1)];
                if (std::fabs(icon.top - (first.top - row * 0.11)) > 1e-6 || std::fabs(icon.top - icon.bottom - 0.11) > 1e-6 || icon.right > first.left || icon.left >= icon.right)
                    return In(b, "the icon of row " + std::to_string(row + 1) + " is not beside it");
            }
            if (now["Difficulty_Image"].top > first.top - 6 * 0.11) return In(b, "the picture covers the list");
            for (const auto& [name, box] : old)
                if (name != "Icon1" && name != "Icon2" && name != "Icon3" && name != "Box1" && name != "Box1_Item" && name != "Difficulty_Image" &&
                    std::memcmp(&box, &now[name], sizeof(box)))
                    return In(b, "another box moved: " + name);
            if (now.size() != old.size() + 6) return In(b, "not one place for each icon");
        }
    return {};
}
std::string OtherLayoutsAreRefused() {
    for (size_t b = 0; b < kOlder; ++b) {
        const std::vector<unsigned char> known = Payload(Builds[b], false);
        for (const char* text : {"\"Icon2\"", "-0.82375", "\"Difficulty_Image\""}) {
            std::vector<unsigned char> payload = known;
            const std::string page = "\"Menu_Mission_Difficulty\"", all(payload.begin(), payload.end());
            size_t at = std::string::npos;
            for (size_t entry = all.find(page); entry != std::string::npos && at == std::string::npos; entry = all.find(page, entry + 1))
                if (const size_t found = all.find(text, entry); found < all.find('}', entry)) at = found;
            if (at == std::string::npos) return In(b, std::string{"the layout has no "} + text);
            payload[at + 3] ^= 1;
            const std::vector<unsigned char> before = payload;
            std::string error;
            if (aln::FitSixDifficulties(payload, kSource, error) || payload != before || error.empty()) return In(b, std::string{"changed although it has another "} + text);
        }
        std::vector<unsigned char> fitted = known;
        std::string error;
        if (!aln::FitSixDifficulties(fitted, kSource, error)) return In(b, error);
        const std::vector<unsigned char> once = fitted;
        if (aln::FitSixDifficulties(fitted, kSource, error) || fitted != once) return In(b, "fitted twice");
    }
    return {};
}
struct Counters {
    std::vector<std::array<double, 2>> kills; // of each enemy: shot, by melee
    double fired, hit;
};
/// The words and numbers of kills, shots and accuracy on the status page.
std::array<std::string, 2> StatusOf(size_t build, const Counters& counters) {
    Runner run{Game::Block(build, true)};
    GiveLists(run);
    Table &data = run.New(), &none = run.New();
    std::vector<Cell> kills;
    for (const auto& [shot, melee] : counters.kills) {
        Table& row = run.New();
        run.Set(row, "kills", shot);
        run.Set(row, "melee_kills", melee);
        kills.push_back(&row);
    }
    run.Set(data, "alien_stats", &run.NewItems(std::move(kills)));
    run.Set(data, "shots_fired", counters.fired);
    run.Set(data, "shots_hit", counters.hit);
    run.natives["property_set_get"] = [&](Runner& r) {
        if (r.Pop<std::string>() != "menu_data_stats") throw std::runtime_error("other data is asked for");
        r.Push(&data);
    };
    run.natives["longint_new"] = run.natives["longint_toint"] = [](Runner&) {};
    run.natives["longint_add"] = [](Runner& r) { const double b = r.Pop<double>(); r.Push(r.Pop<double>() + b); };
    run.natives["longint_mul"] = [](Runner& r) { const double b = r.Pop<double>(); r.Push(r.Pop<double>() * b); };
    run.natives["longint_div"] = [](Runner& r) { const double b = r.Pop<double>(); r.Push(std::trunc(r.Pop<double>() / b)); };
    run.natives["pretty_format_number"] = [](Runner& r) { r.Push("#" + std::to_string(int64_t(r.Pop<double>()))); };
    run.natives["vec4_1"] = [](Runner& r) { r.Push(1.0); };
    run.natives["str_format"] = [](Runner& r) {
        const double value = r.Pop<double>();
        if (r.Pop<std::string>() != "%.1f%%") throw std::runtime_error("another number is written");
        char text[32];
        std::snprintf(text, sizeof(text), "%.1f%%", value);
        r.Push(std::string{text});
    };
    run.functions[build ? 0x89597 : 0x87a5b] = [](Runner& r) {
        const std::string key = r.Pop<std::string>();
        r.Push(r.Pop<std::string>() + "/" + key);
    };
    run.Set(run.self, "state_machine", std::string{"AN.Menu.Screens.Player"});
    std::array<std::string, 2> page;
    if (!build) {
        run.Set(run.self, "bb", &none);
        run.natives["layout_box_new"] = [&](Runner& r) {
            const Cell text = r.Get(*r.Pop<Table*>(), "text");
            const std::string box = r.Pop<std::string>();
            if (r.Pop<std::string>() != "Menu_Player") throw std::runtime_error("a box of another page");
            page.at(box == "Stats_Text" ? 0u : box == "Value" ? 1u : 2u) = std::get<std::string>(text);
            r.Push(&none);
        };
        run.stack = {0.0};
        run.Run({0x8d90b, {0x8d910}});
        if (run.stack.size() != 0) throw std::runtime_error("the status page leaves the stack changed");
        return page;
    }
    for (const char* event : {"BOUNTIES_CLAIMED", "CHALLENGE_EVENTS_COMPLETED", "HITMAN_EVENTS_COMPLETED"}) run.Set(data, event, 0.0);
    run.natives["spawn"] = [&](Runner& r) {
        const std::vector<Cell> items = Runner::Held(r.Get(*r.Pop<Table*>(), "items"));
        r.Pop();
        for (size_t i = 0; i < 3; ++i)
            for (const auto& [side, field] : {std::pair{0, "text"}, std::pair{1, "value"}})
                page[size_t(side)] += (i ? "\n" : "") + std::get<std::string>(r.Get(*std::get<Table*>(items.at(i)), field));
    };
    run.stack = {&data, std::string{"leaf"}};
    run.Run({0x8c641, {}});
    return page;
}
std::string StatusHasTheCounters() {
    const Counters cases[] = {{{}, 0, 0}, {{{5, 2}}, 3, 1}, {{{1200, 34}, {0, 0}, {7, 0}}, 250000, 100001}, {{{3e9, 1}}, 8e9, 8e9}};
    for (const Counters& counters : cases) {
        const auto official = StatusOf(1, counters), seen = StatusOf(0, counters);
        if (counters.fired == 3 && official[1] != "#7\n#3\n33.3%") return In(1, "the page was not read: " + official[1]);
        if (seen != official) return In(0, "the status page has " + seen[0] + " " + seen[1] + ", in CUSA04430 " + official[0] + " " + official[1]);
    }
    return {};
}
/// The counters stand below the last line of the right column, above the player's name, and only where the page has none.
std::string StatusCountersHaveTheirPlace() {
    for (size_t b = 0; b < kOlder; ++b)
        for (const bool xbox : {false, true}) {
            const std::vector<unsigned char> before = Payload(Builds[b], xbox);
            std::vector<unsigned char> payload = before;
            std::string error;
            if (!aln::AddStatusCounters(payload, kSource, error)) return In(b, error);
            if (b) {
                if (payload != before) return In(b, "a page with counters is changed");
                continue;
            }
            const std::string page = "Menu_Player";
            std::map<std::string, Box> old = Boxes(before, page), now = Boxes(payload, page);
            if (payload.size() != before.size() || now.size() != old.size() + 2) return In(b, "the status page has " + std::to_string(now.size()) + " boxes");
            for (const char* name : {"Stats_Text", "Value"}) {
                const Box box = now[name];
                if (box.top > now["LINE4"].bottom || box.top - 3 * 1.1 * box.line < now["Username"].top || box.left < now["LINE4"].left || box.right > now["LINE4"].right)
                    return In(b, std::string{name} + " covers another box");
            }
            std::vector<unsigned char> other = before;
            const std::string text(other.begin(), other.end());
            other[text.find("\"INVASION_DATA\"") + 1] ^= 1;
            const std::vector<unsigned char> kept = other;
            if (aln::AddStatusCounters(other, kSource, error) || other != kept) return In(b, "another page is changed");
        }
    return {};
}
/// A page that is not the known one goes without its boxes and leaves the other page its own.
std::string PagesStandAlone() {
    constexpr int kBoth = ALN_LAYOUT_DIFFICULTIES | ALN_LAYOUT_STATUS;
    for (const bool xbox : {false, true})
        for (const auto& [known, left] : {std::pair{"", kBoth}, std::pair{"\"Difficulty_Image\"", int(ALN_LAYOUT_STATUS)}, std::pair{"\"INVASION_DATA\"", int(ALN_LAYOUT_DIFFICULTIES)}}) {
            std::vector<unsigned char> payload = Payload(Builds[0], xbox);
            const std::string text(payload.begin(), payload.end());
            if (*known) payload[text.find(known) + 1] ^= 1;
            std::string lost;
            const int seen = aln::FitMenuBoxes(payload, kSource, kBoth, lost);
            const std::string now(payload.begin(), payload.end());
            if (seen != left || lost.empty() != (left == kBoth)) return In(0, std::string{"without "} + known + " the pages " + std::to_string(seen) + " have their boxes");
            if ((now.find("\"Icon1_6\"") != std::string::npos) != ((left & ALN_LAYOUT_DIFFICULTIES) != 0) || Boxes(payload, "Menu_Player").contains("Stats_Text") != ((left & ALN_LAYOUT_STATUS) != 0)) return In(0, std::string{"without "} + known + " the layout has other boxes than it tells");
        }
    return {};
}
std::string LayoutFitsItsBlock() {
    for (size_t b = 0; b < kOlder; ++b)
        for (const int xbox : {0, 1})
            for (const auto& [width, height] : {std::pair{0, 0}, std::pair{1920, 1080}, std::pair{3440, 1440}, std::pair{5120, 1440}}) {
                char detail[256] = "";
                g_served = 0;
                const int wanted = ALN_LAYOUT_DIFFICULTIES | (b ? 0 : ALN_LAYOUT_STATUS);
                int boxes = wanted;
                const int result = aln_menu_layout_install((std::string{ALN_SOURCE_DIR} + "/game/prepared/" + Builds[b]).c_str(), Builds[b], width, height, xbox, &boxes, detail, sizeof(detail));
                const AlnControllerScenePatch* block = Layout(Builds[b]);
                if (result != 1 || boxes != wanted || g_served <= 8 || g_served > uint64_t{block->block_units} * 64) return In(b, std::string{"not served: "} + detail);
            }
    return {};
}

/// What a chest of the Ark Ship gives at a level of the mission; no level: a mission without one.
std::string Rewards(size_t build, int chest, bool ark, int level) {
    constexpr Pair chests{{0x6f0ab7, 0x7036a3, 0x572244}, {0x6f0f58, 0x703b44, 0x572a42}}, opened{{0x243a54, 0x24ace4, 0x2426a0}, {0x243a5e, 0x24acee, 0x2426ac}};
    Game game(build);
    Runner& run = game.run;
    run.natives["vec4"] = [](Runner& r) { r.Pop(), r.Pop(), r.Pop(), r.Pop(), r.Push(1.0); };
    run.natives["is_deterministic"] = [](Runner& r) { r.Push(true); };
    Table &all = run.New(), &systems = run.New(), &extra = run.New();
    run.stack = {&all};
    run.Run(chests.In(build));
    if (run.stack.size() != 1) throw std::runtime_error("the chests leave the stack changed");
    if (ark) run.Set(extra, "dreadnought", true);
    if (level >= 0) run.Set(extra, "difficulty", double(level));
    run.Set(systems, "extra_params", &extra);
    run.Set(run.self, "gamesystems", &systems);
    run.Set(run.self, "quality_info", run.Get(all, "dreadnought_reward_" + std::to_string(chest)));
    run.stack.clear();
    run.Run(opened.In(build));
    if (run.stack.size() != 1) throw std::runtime_error("the open chest leaves the stack changed");
    std::string given;
    for (const Cell& cell : Runner::Held(run.At(0))) {
        const std::vector<Cell> item = Runner::Held(cell);
        const std::string kind = std::get<std::string>(item.at(0));
        if (kind == "color_pack") continue; // armor paint, which only 1.06 has
        given += given.empty() ? kind : " " + kind;
        for (size_t i = 1; i < item.size(); ++i) given += "," + std::to_string(std::lround(std::get<double>(item[i]) * 10));
    }
    return given;
}
std::string ArkShipRewardsAreThoseOf106() {
    for (int chest = 1; chest <= 5; ++chest) {
        const std::string first = Rewards(2, chest, true, 0), second = Rewards(2, chest, true, 1);
        if (first == second || first.empty()) return "1.06 itself gives " + first;
        for (size_t b = 0; b < kOlder; ++b) {
            const std::string where = "chest " + std::to_string(chest) + " of the Ark Ship ";
            if (const std::string seen = Rewards(b, chest, true, 1); seen != second) return In(b, where + "at its second level gives " + seen + ", in 1.06 " + second);
            if (const std::string seen = Rewards(b, chest, true, 0); seen != first) return In(b, where + "at its first level gives " + seen + ", in 1.06 " + first);
            if (const std::string seen = Rewards(b, chest, true, -1); seen != first) return In(b, where + "without a level gives " + seen);
            if (const std::string seen = Rewards(b, chest, false, 1); seen != first) return In(b, "chest " + std::to_string(chest) + " of another mission gives " + seen);
        }
    }
    return {};
}

struct Property {
    const char* name;
    std::string (*check)();
};
constexpr Property Properties[] = {
    {"each level adds what it adds in 1.06", LevelsAreThoseOf106},
    {"each level needs what it needs in 1.06", NeedsAreThoseOf106},
    {"a locked level says what it needs and cannot be chosen", LockedLevelsSayWhy},
    {"an icon in each row shows its level and state", IconsShowTheState},
    {"the last choice is focused again", ChoiceIsKept},
    {"the added levels have translated names", NamesAreTranslated},
    {"the levels of the Ark Ship have their own names", ArkShipHasItsNames},
    {"a win counts for an unlocked level only", WonLevelsCount},
    {"completed levels come back from a save", LevelsAreSaved},
    {"a save with other levels is read", OtherSavesAreRead},
    {"six rows and their icons have a place", RowsHaveTheirPlaces},
    {"only the known layout is changed, whole or not at all", OtherLayoutsAreRefused},
    {"the layout fits its block at every width", LayoutFitsItsBlock},
    {"aliens have the level of 1.06 for every character", AliensHaveTheLevelOf106},
    {"the status page has the counters of 1.01", StatusHasTheCounters},
    {"the counters of the status page have a place", StatusCountersHaveTheirPlace},
    {"a page of another layout goes without its boxes alone", PagesStandAlone},
    {"the second level of the Ark Ship gives the rewards of 1.06", ArkShipRewardsAreThoseOf106},
};

struct Proof {
    const char* mutant;
    const char* symptom;
    int property;
};
constexpr Proof Proofs[] = {
    {"without-six-difficulty-levels", "the levels of the campaign add 0 2 4 4", 0},
    {"legend-adds-14", "add 0 2 4 8 14 14", 0},
    {"without-two-difficulty-levels-of-the-Ark-Ship", "the levels of the Ark Ship add 4 4", 0},
    {"ark-ship-adds-14", "the levels of the Ark Ship add 4 14", 0},
    {"expert-needs-another-mission", "mission1601 level3 level4", 1},
    {"legend-needs-expert", "mission1600 level3 level3", 1},
    {"without-locked-difficulty-levels-cannot-be-chosen", "before the Mothership the screen has", 2},
    {"locked-level-can-be-chosen", "before the Mothership the screen has", 2},
    {"without-names-of-the-Ark-Ship-levels-in-the-list", "on the Ark Ship the screen has DIFFICULTY_LEVEL1", 2},
    {"store-read-as-a-drop", "before the Mothership the screen has", 2},
    {"without-icon-colours-of-the-difficulty-levels", "a field that is not there", 3},
    {"without-large-icon-of-a-difficulty-level", "the large icon of level 4 has another colour", 3},
    {"without-last-chosen-difficulty-is-kept", "level 1 is focused after 0", 4},
    {"without-last-chosen-difficulty-is-focused", "is focused after", 4},
    {"without-last-chosen-difficulty-is-focused-in-a-squad", "is focused after", 4},
    {"focus-past-the-last-level", "level 3 is focused after 3 of 3", 4},
    {"without-names-of-the-added-difficulty-levels", "level 4 has another name", 5},
    {"without-names-of-the-Ark-Ship-levels-on-the-map", "the map calls it DIFFICULTY_LEVEL1", 6},
    {"without-names-of-the-Ark-Ship-levels-in-open-games", "an open game calls it DIFFICULTY_LEVEL1", 6},
    {"without-a-won-difficulty-level-is-completed", "won at level 0 has 000000", 7},
    {"won-only-where-it-was-won", "won at level 0 has 000000", 7},
    {"without-difficulty-levels-are-saved", "the save has 0 levels", 8},
    {"without-difficulty-levels-are-loaded", "100000 comes back as 000000", 8},
    {"icons-without-a-place", "is not beside it", 10},
    {"boxes-not-counted", "changed although it has another \"Icon2\"", 11},
    {"places-not-compared", "changed although it has another -0.82375", 11},
    {"without-Ark-Ship-heroes-count-as-level-30-in-the-level-of-a-mission", "CUSA00062-1.00: the Ark Ship at level 0 with a hero of level -1 has aliens of level 4, in 1.06 33", 13},
    {"without-Ark-Ship-heroes-count-as-level-30-in-a-random-game", "place 0: the Ark Ship at level 0", 13},
    {"without-Ark-Ship-heroes-count-as-level-30-in-a-started-mission", "place 1: the Ark Ship at level 0", 13},
    {"without-Ark-Ship-heroes-count-as-level-30-in-the-shown-level", "place 2: the Ark Ship at level 0", 13},
    {"ark-ship-heroes-from-level-20", "has aliens of level 24, in 1.06 33", 13},
    {"without-the-status-page-has-the-counters-of-1.01", "the status page has  , in CUSA04430", 14},
    {"melee-kills-left-out", "#5", 14},
    {"no-accuracy-once-shots-were-fired", "nan", 14},
    {"counters-over-the-name", "Value covers another box", 15},
    {"one-page-needs-the-other", "without \"Difficulty_Image\" the pages 0 have their boxes", 16},
    {"without-the-second-level-of-the-Ark-Ship-has-its-own-rewards", "chest 1 of the Ark Ship at its second level gives", 17},
    {"without-rewards-of-the-second-level-of-the-Ark-Ship-1", "chest 1 of the Ark Ship at its second level gives", 17},
    {"without-rewards-of-the-second-level-of-the-Ark-Ship-2", "chest 2 of the Ark Ship at its second level gives", 17},
    {"without-rewards-of-the-second-level-of-the-Ark-Ship-3", "chest 3 of the Ark Ship at its second level gives", 17},
    {"without-rewards-of-the-second-level-of-the-Ark-Ship-4", "chest 4 of the Ark Ship at its second level gives", 17},
    {"without-rewards-of-the-second-level-of-the-Ark-Ship-5", "chest 5 of the Ark Ship at its second level gives", 17},
    {"first-level-has-the-rewards-of-the-second", "chest 1 of the Ark Ship at its first level gives", 17},
    {"any-mission-has-the-rewards", "chest 1 of another mission gives", 17},
};

void TestProperties() {
    std::string seen[std::size(Properties)];
    for (size_t i = 0; i < std::size(Properties); ++i) seen[i] = CheckProperty(Properties[i].name, Properties[i].check);
    for (const Proof& proof : Proofs) {
        const Property& property = Properties[proof.property];
        CheckMutant({proof.mutant, property.name, proof.symptom}, seen[proof.property], [&] {
            const ActiveMutant on(proof.mutant);
            // A check that breaks saw the change too: the exception is its symptom.
            try {
                return property.check();
            } catch (const std::exception& error) {
                return std::string{"the check broke: "} + error.what();
            }
        });
    }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TestProperties();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
