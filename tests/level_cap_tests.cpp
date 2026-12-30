// The hero levels above the 30th up to the highest one, 299 in the scripts and 300 on the screen: each prepared build's own
// code beside that of 1.06, and the port's own values. No file of the game is written.
//   aln-level-cap-tests
#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>

#include "mutant_switch.h"
#include "runtime.h"
#include "stated_runner.h"
#include "unx/unx_value.h"

using stated::Address;
using stated::Cell;
using stated::Runner;
using stated::Table;

namespace {

constexpr const char* Builds[] = {"CUSA00062-1.00", "CUSA04430-1.00", "CUSA00062-1.06"};
constexpr size_t kOfficial = 2;
constexpr int kHighest = 299;
constexpr int Levels[] = {0, 1, 28, 29, 30, 248, 249, 250, 254, 255, 256, 257, 298, 299, 300, 301};
constexpr uint32_t kDone = 0xfffffff0;

struct Change {
    const char* mutant;
    const char* after;
};
constexpr char kCapEdit[] = "default_armor_props.paragon_level_cap";
constexpr char kXpEdit[] = "XP inside a level above the old limit";
constexpr Change CapChanges[] = {
    {"limit-cut-to-a-byte", "072b0000000b0114466412a9"},
    {"limit-of-a-byte", "07ff0000000b0114466412a9"},
    {"limit-one-too-high", "072c0100000b0114466412a9"},
};
struct Swap {
    const char *mutant, *from, *to;
};
constexpr Swap XpSwaps[] = {
    {"XP-weighed-against-the-level-itself", "0b02060122", "0b02060022"},
    {"XP-kept-from-the-old-limit-on", "072b010000", "07f9000000"},
    {"XP-lost-at-the-new-limit", "072b010000", "072c010000"},
};
// A mistake in one place of the scripts of 1.00.
struct Damage {
    const char* mutant;
    uint32_t at;
    uint8_t from, to;
};
constexpr Damage Damages[] = {
    {"two-levels-at-once", 0x116e09, 1, 2},
    {"next-level-too-cheap", 0x116a4c, 1, 0},
    {"another-curve-on-one-screen", 0x87ac8, 10, 20},
    {"one-place-counts-otherwise", 0x193905, 1, 2},
    {"screen-shows-the-inner-level", 0x8d05b, 1, 0},
};

} // namespace

extern "C" int runtime_file_overlay(const char*, uint64_t, const RuntimeFilePatch*, size_t) { return 0; }

const ParityEdit* MutatedEdits(const ParityEdit* edits, size_t count) {
    static std::vector<ParityEdit> copy;
    static std::string appended;
    copy.assign(edits, edits + count);
    for (ParityEdit& edit : copy) {
        if (!std::strcmp(edit.name, kXpEdit)) {
            if (MutantOn("XP-emptied-as-in-the-released-game")) edit.after = edit.before, edit.appended = nullptr;
            for (const Swap& swap : XpSwaps) {
                if (!MutantOn(swap.mutant)) continue;
                appended = edit.appended;
                const size_t at = appended.find(swap.from);
                if (at == std::string::npos) throw std::runtime_error(std::string{"nothing to change for "} + swap.mutant);
                edit.appended = appended.replace(at, std::strlen(swap.from), swap.to).c_str();
            }
        }
        if (std::strcmp(edit.name, kCapEdit)) continue;
        if (MutantOn("limit-of-the-older-builds")) edit.after = edit.before;
        for (const Change& change : CapChanges)
            if (MutantOn(change.mutant)) edit.after = change.after;
    }
    return copy.data();
}

namespace {

const std::vector<uint8_t>& Original(size_t build) {
    static std::vector<uint8_t> blocks[std::size(Builds)];
    if (blocks[build].empty() && !LoadBlock(Builds[build], blocks[build]))
        throw std::runtime_error(std::string{"no script block of "} + Builds[build] + " in game/prepared");
    return blocks[build];
}

std::vector<uint8_t> Patched(size_t build) {
    std::vector<uint8_t> block = Original(build);
    size_t size = block.size();
    block.resize(size + PARITY_GROUPS * build_parity_script_extra());
    for (const ParityGroup group : {PARITY_LEAGUES, PARITY_OFFICIAL_FIXES, PARITY_DIFFICULTIES}) {
        const char* why = "";
        size = build_parity_script_patch(block.data(), size, block.size(), Builds[build], group, &why);
        if (!size) throw std::runtime_error(std::string{Builds[build]} + ": " + why);
    }
    block.resize(size);
    for (const Damage& damage : Damages) {
        if (build || !MutantOn(damage.mutant)) continue;
        uint8_t& byte = block.at(size_t{Get32(&block[0x14])} + damage.at);
        if (byte != damage.from) throw std::runtime_error(std::string{"nothing to change for "} + damage.mutant);
        byte = damage.to;
    }
    return block;
}

std::string In(size_t build, const std::string& seen) { return std::string{Builds[build]} + ": " + seen; }

/// A made-up price of the first thirty levels: the real ones are data of the game, the same file for every build.
double FirstLevels(double level) { return 6000 * (level + 1) * (level + 1); }

struct Hero {
    explicit Hero(size_t build) : Hero{Patched(build), build} {}
    Hero(std::vector<uint8_t> block, size_t build) : run{std::move(block)} {
        constexpr std::pair<const char*, uint32_t> names[] = {{"upgrade_level", 0xe0b744b0}, {"PLAYER_LEVEL", 0x92d57497}, {"level", 0xefcf46ec},
            {"paragon_level", 0xfa951185}, {"XP", 0x6edb579b}, {"item", 0x011c912b}, {"level_cap", 0x3c9eb74f}, {"paragon_level_cap", 0xa9126446}};
        for (const auto& [name, hash] : names) run.Know(name, hash);
        props = &run.New(), armor = &run.New();
        run.Set(*props, "level_cap", 29.0);
        constexpr uint32_t limits[] = {0x6f9566, 0x70c571, 0x57baa2};
        run.stack = {props};
        run.Run({limits[build], {limits[build] + 12}});
        GiveLists(run);
        GiveProperties(run, {{"default_armor_props", props}});
        run.natives["extconfig_get_player_level_xp"] = [](Runner& r) { r.Push(FirstLevels(r.Pop<double>())); };
        run.natives["min"] = [](Runner& r) {
            const double right = r.Pop<double>();
            r.Push(std::fmin(right, r.Pop<double>()));
        };
        run.natives["max"] = [](Runner& r) {
            const double right = r.Pop<double>();
            r.Push(std::fmax(right, r.Pop<double>()));
        };
    }
    int Limit() const { return int(std::get<double>(run.Get(*props, "paragon_level_cap"))); }
    void Be(int level, int above, double xp = 0) {
        for (const char* name : {"upgrade_level", "PLAYER_LEVEL", "level"}) run.Set(*armor, name, double(level));
        run.Set(*armor, "paragon_level", double(above));
        run.Set(*armor, "XP", xp);
    }
    int Number(const char* name) const { return int(std::get<double>(run.Get(*armor, name))); }

    Runner run;
    Table *props, *armor;
};

/// What the script asks for the level after `level`, in each of the places that work it out.
double Price(Hero& hero, size_t build, size_t place, int level) {
    constexpr uint32_t places[][4] = {{0x11685b, 0x87abb, 0x17de99, 0x4a3872}, {0x11e9ae, 0x8b245, 0x188675, 0x4acca7}, {0x148265, 0x98028, 0x1bae6a, 0x2fe4ef}};
    hero.run.stack = {double(level), Address{kDone}};
    hero.run.Run({places[build][place], {kDone}});
    return std::get<double>(hero.run.At(0));
}

/// The hero gets `xp` more, through the function the end of a mission uses.
void Gain(Hero& hero, size_t build, double xp) {
    constexpr uint32_t starts[] = {0x1169f8, 0x11eb4b, 0x1482e5}, stops[] = {0x116a74, 0x11ebc7, 0x148361};
    hero.run.stack = {hero.armor, xp, Address{kDone}};
    hero.run.Run({starts[build], {stops[build]}});
}

std::string HighestLevel() {
    for (size_t b = 0; b < std::size(Builds); ++b)
        if (const int limit = Hero{b}.Limit(); limit != kHighest) return In(b, "the highest level is " + std::to_string(limit));
    return {};
}

std::string PriceOfALevel() {
    Hero official{kOfficial};
    double before = 0;
    for (const int level : Levels) {
        const double wanted = Price(official, kOfficial, 0, level);
        if (wanted < before || wanted <= 0 || wanted > 2147483647) return "1.06 asks " + std::to_string(wanted) + " XP for level " + std::to_string(level);
        before = wanted;
    }
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Hero hero{b};
        for (size_t place = 0; place < 4; ++place)
            for (const int level : Levels)
                if (Price(hero, b, place, level) != Price(official, kOfficial, 0, level))
                    return In(b, "place " + std::to_string(place + 1) + " asks another price for level " + std::to_string(level));
    }
    return {};
}

std::string OneLevelAtATime() {
    Hero official{kOfficial};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Hero hero{b};
        for (const int level : Levels) {
            const double price = std::ceil(Price(official, kOfficial, 0, level + 1));
            hero.Be(29, level, price - 2);
            Gain(hero, b, 1);
            if (hero.Number("paragon_level") != level || hero.Number("XP") != int(price) - 1)
                return In(b, "level " + std::to_string(level) + " rises too early");
            Gain(hero, b, 1);
            const int wanted = std::min(level + 1, kHighest);
            if (hero.Number("paragon_level") != wanted) return In(b, "level " + std::to_string(level) + " goes to " + std::to_string(hero.Number("paragon_level")));
            if (hero.Number("upgrade_level") != 29) return In(b, "the first thirty levels change");
            if (level < kHighest && hero.Number("XP")) return In(b, "level " + std::to_string(level) + " leaves " + std::to_string(hero.Number("XP")) + " XP");
        }
        // The first thirty levels, and the first one above them.
        for (const int level : {0, 1, 27, 28}) {
            hero.Be(level, 0, FirstLevels(level + 1) - 1);
            Gain(hero, b, 1);
            if (hero.Number("upgrade_level") != level + 1 || hero.Number("paragon_level")) return In(b, "hero level " + std::to_string(level) + " does not rise by one");
        }
        // One big reward, and the same one at the limit.
        for (const int level : {0, 240, 250, 299}) {
            for (Hero* one : {&hero, &official}) one->Be(29, level), Gain(*one, one == &hero ? b : kOfficial, 5e8);
            for (const char* field : {"paragon_level", "XP"})
                if (hero.Number(field) != official.Number(field)) return In(b, std::string{"a big reward at level "} + std::to_string(level) + " gives another " + field);
            if (hero.Number("paragon_level") > kHighest) return In(b, "a big reward goes past the limit");
        }
    }
    return {};
}

std::string EveryPlaceHasTheLimit() {
    constexpr uint32_t places[][7] = {{0x116e01, 0x190583, 0x19082d, 0x192238, 0x1923d2, 0x193763, 0x1938fd},
                                      {0x11ef54, 0x19b13b, 0x19b3e5, 0x19ce1a, 0x19cfb4, 0x19e36f, 0x19e509},
                                      {0x1488c2, 0x1ce249, 0x1ce565, 0x1cff22, 0x1d012e, 0x1d149b, 0x1d16a7}};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Hero hero{b};
        for (size_t place = 0; place < 7; ++place)
            for (const int level : Levels) {
                hero.Be(29, level);
                hero.run.stack.assign(12, hero.armor);
                hero.run.Run({places[b][place], {places[b][place] + 29}});
                if (const int now = hero.Number("paragon_level"); now != std::min(level + 1, kHighest))
                    return In(b, "place " + std::to_string(place + 1) + " makes level " + std::to_string(level) + " " + std::to_string(now));
            }
    }
    return {};
}

std::string ScreensShowOneMore() {
    struct Text {
        uint32_t start, stop;
    };
    const std::vector<Text> texts[] = {
        {{0x8d046, 0x8d064}, {0xc66f2, 0xc6714}, {0xc6c49, 0xc6c65}, {0xfe47a, 0xfe498}, {0xfea4d, 0xfea6b}, {0xfef3c, 0xfef5a}, {0xff1fd, 0xff21b},
         {0xff6ba, 0xff6d8}, {0xff97b, 0xff999}, {0x4a3930, 0x4a394e}},
        {{0x90c19, 0x90c37}, {0xca372, 0xca394}, {0xca8c9, 0xca8e5}, {0x10505a, 0x105078}, {0x10562d, 0x10564b}, {0x1059ac, 0x1059ca}, {0x105c6d, 0x105c8b},
         {0x1061ab, 0x1061c9}, {0x10646c, 0x10648a}, {0x1067d6, 0x1067f4}, {0x106a97, 0x106ab5}, {0x106fa3, 0x106fc1}, {0x107264, 0x107282}, {0x1075ce, 0x1075ec},
         {0x10788f, 0x1078ad}, {0x4acd65, 0x4acd83}},
        {{0xa2773, 0xa2791}, {0xddf84, 0xddfa6}, {0xde5e3, 0xde5ff}, {0x119c6f, 0x119c8d}, {0x2fe5ad, 0x2fe5cb}}};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Hero hero{b};
        hero.run.Set(hero.run.self, "item", hero.armor);
        for (const Text& text : texts[b])
            for (const int level : Levels) {
                hero.Be(29, level);
                hero.run.stack.assign(24, hero.armor);
                hero.run.Run({text.start, {text.stop}});
                if (const std::string shown = std::get<std::string>(hero.run.At(0)); shown != "30 / " + std::to_string(level + 1))
                    return In(b, "level " + std::to_string(level) + " is shown as " + shown);
            }
    }
    return {};
}

std::string LevelsTravel() {
    using aln::unx::Value;
    const uint32_t key = aln::unx::name_hash("paragon_level").value();
    for (const int level : Levels) {
        Value sent = Value::Table();
        sent.set(key, Value::Int(level));
        std::vector<uint8_t> wire;
        if (!aln::unx::marshal(sent, wire)) return "level " + std::to_string(level) + " cannot be sent";
        const std::optional<Value> read = aln::unx::unmarshal(wire.data(), wire.size());
        const Value* there = read ? read->find(key) : nullptr;
        if (!there) return "level " + std::to_string(level) + " does not arrive";
        if (there->integer != level) return "level " + std::to_string(level) + " arrives as " + std::to_string(there->integer);
        Value back;
        if (!aln::unx::from_json(aln::unx::to_json(*read), back) || !back.find(key) || back.find(key)->integer != level)
            return "level " + std::to_string(level) + " is another one for the Worker";
    }
    return {};
}

/// The XP a hero of a slot saved by `version` has once 1.06 restored it; nil stays nil.
Cell Restored(Hero& hero, int version, int level, int above, const Cell& xp) {
    Runner& run = hero.run;
    constexpr std::pair<const char*, uint32_t> names[] = {{"Version", 0xe8211302}, {"inventory", 0xd8d3c623}, {"armor", 0xd72c4e0e}};
    for (const auto& [name, hash] : names) run.Know(name, hash);
    run.natives["print_magenta"] = [](Runner& r) { r.Pop(); };
    hero.Be(level, above);
    if (std::holds_alternative<std::monostate>(xp)) hero.armor->fields.erase(run.Name("XP"));
    else run.Set(*hero.armor, "XP", xp);
    Table &slot = run.New(), &inventory = run.New();
    run.Set(slot, "Version", double(version));
    run.Set(slot, "inventory", &inventory);
    run.Set(inventory, "armor", hero.armor);
    run.stack.assign(8, Cell{});
    run.stack[0] = &slot;
    run.Run({0x134e66, {0x134ca3}});
    if (run.stack.size() != 8) throw std::runtime_error("the restore leaves the stack at " + std::to_string(run.stack.size()));
    return run.Get(*hero.armor, "XP");
}

std::string Xp(const Cell& cell) {
    const double* number = std::get_if<double>(&cell);
    return number ? std::to_string(int64_t(*number)) : "no";
}

std::string XpSurvivesTheUpdate() {
    Hero hero{kOfficial};
    Hero released{Original(kOfficial), kOfficial};
    for (const int above : {248, 249, 250, 254, 255, 256, 298}) {
        const double price = std::ceil(Price(hero, kOfficial, 0, above + 1));
        for (const double xp : {0.0, 1.0, std::floor(price / 4), std::floor(price / 2), price - 1}) {
            if (above >= 249 && Xp(Restored(released, 47, 29, above, xp)) != "0") return "1.06 as released keeps the XP of level " + std::to_string(above);
            for (const int version : {46, 47})
                if (const Cell kept = Restored(hero, version, 29, above, xp); kept != Cell{xp})
                    return "level " + std::to_string(above) + " with " + Xp(xp) + " XP has " + Xp(kept) + " after the update";
        }
        // What one point more was before the update it is after it.
        Restored(hero, 47, 29, above, price - 1);
        Gain(hero, kOfficial, 1);
        if (hero.Number("paragon_level") != above + 1 || hero.Number("XP")) return "the update costs level " + std::to_string(above) + " the point before the next one";
        for (const double more : {0.0, 1.0, 1e12})
            if (const Cell kept = Restored(hero, 47, 29, above, price + more); Xp(kept) != (above == 248 ? Xp(price + more) : "0"))
                return "level " + std::to_string(above) + " keeps " + Xp(kept) + " XP, more than its level holds";
    }
    for (const double xp : {0.0, 1.0, 1e12})
        if (const Cell kept = Restored(hero, 47, 29, 299, xp); kept != Cell{xp}) return "the highest level with " + Xp(xp) + " XP has " + Xp(kept) + " after the update";
    // A hero who goes on at the old limit never has the price of a level left, so what is emptied was not earned.
    Hero older{Original(0), 0};
    for (const double earned : {1.0, 1e6, 5e8, 2e9}) {
        older.Be(29, 249), Gain(older, 0, earned);
        if (older.Number("paragon_level") != 249 || older.Number("XP") >= std::ceil(Price(older, 0, 0, 250))) return "1.00 as released leaves " + std::to_string(older.Number("XP")) + " XP at its limit";
        const double left = older.Number("XP");
        for (int again = 0; again < 3; ++again)
            if (const Cell kept = Restored(hero, 47, 29, 249, left); kept != Cell{left}) return "update " + std::to_string(again + 1) + " of the same save leaves " + Xp(kept) + " of " + Xp(left) + " XP";
    }
    // Less than nothing is no debt: the next point starts at nothing.
    Restored(hero, 47, 29, 260, -5.0), Gain(hero, kOfficial, 1);
    if (hero.Number("paragon_level") != 260 || hero.Number("XP")) return "a hero with less than no XP goes on with " + std::to_string(hero.Number("XP"));
    // No XP noted, a hero below level 30, and the saves of the later versions, which had other limits.
    if (const Cell none = Restored(hero, 47, 29, 260, {}); Xp(none) != "no") return "a hero without XP gets " + Xp(none);
    if (const Cell kept = Restored(hero, 47, 28, 260, 5.0); kept != Cell{5.0}) return "a hero below level 30 has " + Xp(kept);
    for (const int version : {48, 49, 50, 51})
        for (const int above : Levels)
            for (const double xp : {0.0, 5.0, 1e12})
                if (Restored(hero, version, 29, above, xp) != Restored(released, version, 29, above, xp))
                    return "a save of version " + std::to_string(version) + " at level " + std::to_string(above) + " is read otherwise than in 1.06";
    return {};
}

struct Property {
    const char* name;
    std::string (*check)();
};
constexpr Property Properties[] = {
    {"the highest level is the one of 1.06", HighestLevel},
    {"every place asks the XP of 1.06 for a level", PriceOfALevel},
    {"a hero rises level by level up to the limit", OneLevelAtATime},
    {"every place that raises a level keeps the limit", EveryPlaceHasTheLimit},
    {"every screen shows the level counted from one", ScreensShowOneMore},
    {"a level arrives as it was sent", LevelsTravel},
    {"the XP of a level comes along to 1.06", XpSurvivesTheUpdate},
};
struct Proof {
    const char* mutant;
    const char* symptom;
    size_t property;
};
constexpr Proof Proofs[] = {
    {"limit-of-the-older-builds", "the highest level is 249", 0},
    {"limit-cut-to-a-byte", "level 248 goes to 43", 2},
    {"limit-of-a-byte", "makes level 255 255", 3},
    {"limit-one-too-high", "level 299 goes to 300", 2},
    {"another-curve-on-one-screen", "place 2 asks another price", 1},
    {"two-levels-at-once", "level 0 goes to 2", 2},
    {"next-level-too-cheap", "level 0 rises too early", 2},
    {"one-place-counts-otherwise", "place 7 makes level 0 2", 3},
    {"screen-shows-the-inner-level", "level 0 is shown as 30 / 0", 4},
    {"level-in-one-byte", "level 256 arrives as 0", 5},
    {"XP-emptied-as-in-the-released-game", "level 249 with 1 XP has 0 after the update", 6},
    {"XP-weighed-against-the-level-itself", "level 249 with ", 6},
    {"XP-kept-from-the-old-limit-on", "level 249 keeps ", 6},
    {"XP-lost-at-the-new-limit", "the highest level with 1000000000000 XP has 0 after the update", 6},
};

/// How long the last levels take. The XP of a level is what the scripts ask; the XP and minutes of a mission are assumptions.
void TestPace() {
    constexpr double kMissionXp[] = {1e6, 5e6, 2e7};
    constexpr double kMissionMinutes = 12;
    constexpr int From[] = {249, 255, 256, 298};
    for (const int from : From) {
        double asked[std::size(Builds)] = {};
        for (size_t b = 0; b < std::size(Builds); ++b) {
            Hero hero{b};
            for (int level = from; level < kHighest; ++level) asked[b] += std::ceil(Price(hero, b, 0, level + 1));
        }
        CHECK_SEEN(asked[0] == asked[kOfficial] && asked[1] == asked[kOfficial] && asked[kOfficial] > 0, std::to_string(asked[0]) + " / " + std::to_string(asked[1]) + " / " + std::to_string(asked[kOfficial]));
        std::printf("XP PACE from level %d to %d | XP asked by the scripts of each build: %.0f\n", from, kHighest, asked[kOfficial]);
        for (const double xp : kMissionXp)
            for (int reward = 0; reward <= 4; ++reward)
                std::printf("  MODEL, not measured | %.0f XP a mission of %.0f minutes, league reward +%d | %.1f hours\n", xp, kMissionMinutes, reward,
                    std::ceil(asked[kOfficial] / (xp * (1 + reward))) * kMissionMinutes / 60);
    }
}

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

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string broken;
    try {
        TestPace();
        TestProperties();
    } catch (const std::exception& error) {
        broken = error.what();
    }
    CHECK_SEEN(broken.empty(), broken);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
