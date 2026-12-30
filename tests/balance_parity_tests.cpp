// The numbers of aliens and hazards, the rooms of a battleship, the rarity of gear and the health of players and aliens in the three builds: the tables of each prepared
// stream.dat as the port serves them beside those of 1.06, and the game's own health code run in each build. No file of the
// game is written.
//   aln-balance-parity-tests
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "balance_tables.h"
#include "loot_rarity_run.h"
#include "mutant_switch.h"
#include "runtime.h"
#include "stated_runner.h"

using stated::Cell;
using stated::Runner;
using stated::Table;

namespace {

constexpr const char* Builds[] = {"CUSA00062-1.00", "CUSA04430-1.00", "CUSA00062-1.06"};
constexpr size_t kLevels = 101;
constexpr uint64_t kTables[][5] = {{0x31927140, 0x3aa18d00, 0x4759cc80, 0x3a9931c0, 0x3abe4e40}, {0x32c3f700, 0x3bcd4380, 0x488eb380, 0x3bc4e840, 0x3bea1080}, {0x33660f40, 0x3c6f51c0, 0x49316880, 0x3c66f600, 0x3c8c1d80}};
constexpr uint32_t kUnits[][5] = {{1001, 271, 22, 10, 22}, {1049, 312, 22, 10, 22}, {1007, 300, 22, 12, 22}};
constexpr size_t kAliens = 0, kHazards = 1, kRooms = 2, kDrops = 3, kSubstitutes = 4;
constexpr size_t kServed[] = {kAliens, kHazards, kRooms, kSubstitutes}; // in the order of the port's list; the last in 1.00 only

struct Laid {
    uint64_t offset;
    std::vector<uint8_t> bytes;
};
std::vector<Laid> g_laid;
bool g_overlay_refuses = false;
int g_other_table = -1;
size_t g_rooms[4] = {}; // the room a test leaves for a table; 0: the block's own
bool g_packing_stops = false, g_unpacking_stops = false;

}  // namespace

extern "C" int runtime_file_overlay(const char*, uint64_t, const RuntimeFilePatch* patches, size_t count) {
    if (g_overlay_refuses) return -1;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* data = static_cast<const uint8_t*>(patches[i].data);
        g_laid.push_back({patches[i].offset, {data, data + patches[i].size}});
    }
    return 0;
}

/// What the check sum of a table is off by.
uint32_t OtherTable(int content) { return content == g_other_table; }
size_t RoomOf(int content, size_t room) { return g_rooms[content] ? g_rooms[content] : room; }
bool PackingStops() { return g_packing_stops; }
bool UnpackingStops() { return g_unpacking_stops; }

const ParityEdit* MutatedEdits(const ParityEdit* edits, size_t count) {
    static std::vector<ParityEdit> copy;
    copy.assign(edits, edits + count);
    for (ParityEdit& edit : copy)
        if (!std::strcmp(edit.name, "Arch Vile spreads its damage over attack_time") && MutantOn("damage-not-spread"))
            edit.after = edit.before, edit.appended = nullptr;
    return copy.data();
}

namespace {

std::string Game(size_t build) { return std::string{ALN_SOURCE_DIR} + "/game/prepared/" + Builds[build]; }
std::string In(size_t build, const std::string& seen) { return std::string{Builds[build]} + ": " + seen; }
std::string Short(double value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.6g", value);
    return text;
}

const std::vector<uint8_t>& Scripts(size_t build) {
    static std::map<size_t, std::vector<uint8_t>> blocks;
    std::vector<uint8_t>& block = blocks[build];
    if (block.empty() && !LoadBlock(Builds[build], block)) throw std::runtime_error(In(build, "no script block in game/prepared"));
    return block;
}

/// A table block of the installed game, with what the port laid over it when asked for.
std::vector<uint8_t> Block(size_t build, size_t table, bool served) {
    GameBuildRead(Builds[build]);
    const uint64_t at = kTables[build][table];
    std::vector<uint8_t> block(size_t{kUnits[build][table]} * 64);
    std::ifstream file(Game(build) + "/stream.dat", std::ios::binary);
    file.seekg(std::streamoff(at));
    if (!file.read(reinterpret_cast<char*>(block.data()), std::streamsize(block.size()))) throw std::runtime_error(In(build, "a table cannot be read"));
    for (const Laid& laid : g_laid) {
        if (!served || laid.offset < at || laid.offset >= at + block.size()) continue;
        if (laid.offset + laid.bytes.size() > at + block.size()) throw std::runtime_error(In(build, "a table reaches into the next block"));
        std::ranges::copy(laid.bytes, block.begin() + std::ptrdiff_t(laid.offset - at));
    }
    return block;
}

/// The file inside a table block, read by the block's own header.
std::string File(size_t build, size_t table, bool served) {
    const std::vector<uint8_t> block = Block(build, table, served);
    const uint32_t packed = Get32(&block[4]), size = Get32(&block[8]);
    std::string file(size, 0);
    uLongf inflated = size;
    if (packed > block.size() - 0x30 || uncompress(reinterpret_cast<Bytef*>(file.data()), &inflated, &block[0x30], packed) != Z_OK || inflated != size)
        throw std::runtime_error(In(build, "a served table does not inflate"));
    if (table == kRooms) return file.substr(12);
    if (Get32(reinterpret_cast<const uint8_t*>(&file[8])) != size) throw std::runtime_error(In(build, "a served table has another size inside"));
    return file.substr(16);
}

using Numbers = std::map<std::pair<std::string, std::string>, std::vector<double>>;

/// Every number of a table by its owner, its name and the level. The aliens' table is lists of hash and value in turn; the
/// hazards' has its names in quotes.
Numbers Read(const std::string& text, size_t table) {
    Numbers out;
    std::string owner, name, last;
    int lists = 0, braces = 0;
    for (size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (c == '"') {
            const size_t end = text.find('"', i + 1);
            const std::string said = text.substr(i + 1, end - i - 1);
            if (last == "name") name = said;
            if (braces == 1) owner = said;
            last = said;
            i = end + 1;
        } else if ((c >= '0' && c <= '9') || c == '-') {
            const size_t end = text.find_first_not_of("-.0123456789", i);
            const std::string said = text.substr(i, end - i);
            if (table == kHazards) {
                if (last == "v") out[{owner, name}].push_back(std::stod(said));
            } else if (lists == 1) {
                owner = said;
            } else if (name.empty()) {
                name = said;
            } else {
                out[{owner, name}].push_back(std::stod(said)), name.clear();
            }
            i = end;
        } else {
            lists += (c == '[') - (c == ']');
            braces += (c == '{') - (c == '}');
            ++i;
        }
    }
    return out;
}

/// Prepares and installs the tables of a build; what is wrong with the answer, if anything.
std::string Serve(size_t build) {
    g_laid.clear();
    char detail[160] = "";
    const int ready = aln_balance_prepare(Game(build).c_str(), Builds[build], detail, sizeof(detail));
    if (ready != (build == 2 ? 0 : 1)) return In(build, "the tables are not ready: ") + detail;
    if (!g_laid.empty()) return In(build, "something is served before it is asked for");
    if (build != 2 && !aln_balance_install()) return In(build, "the tables are not served");
    return {};
}

bool Same(double a, double b) { return std::abs(a - b) <= std::max(0.0101, std::abs(b) * 0.005); }

std::string NumbersAreThoseOf106() {
    for (const size_t b : {0, 1}) {
        if (const std::string wrong = Serve(b); !wrong.empty()) return wrong;
        for (const size_t table : {kAliens, kHazards}) {
            const Numbers now = Read(File(b, table, true), table), wanted = Read(File(2, table, false), table);
            size_t compared = 0;
            for (const auto& [name, values] : now) {
                const auto official = wanted.find(name);
                if (official == wanted.end()) return In(b, name.first + " has " + name.second + ", which 1.06 lacks");
                if (values.size() != official->second.size()) return In(b, name.first + " " + name.second + " has another number of levels");
                for (size_t level = 0; level < values.size(); ++level, ++compared) {
                    const double is = values[level], should = official->second[level];
                    // 1.06 wrote two rows of times with fewer digits.
                    const bool close = std::abs(is - should) <= std::abs(should) * 0.02 && level && values[0] == official->second[0];
                    if (!Same(is, should) && !close)
                        return In(b, name.first + " " + name.second + " is " + Short(is) + " at level " + std::to_string(level) + ", in 1.06 " + Short(should));
                }
            }
            if (compared < 6000) return In(b, "only " + std::to_string(compared) + " numbers were compared");
        }
    }
    return {};
}

/// What a rule does not name keeps its text, and a build that needs nothing is left alone.
std::string OtherNumbersStay() {
    constexpr size_t changed[][2] = {{39, 20}, {27, 12}};
    for (const size_t b : {0, 1}) {
        if (const std::string wrong = Serve(b); !wrong.empty()) return wrong;
        for (const size_t table : {kAliens, kHazards}) {
            const Numbers before = Read(File(b, table, false), table), now = Read(File(b, table, true), table);
            size_t others = 0;
            for (const auto& [name, values] : before) {
                const auto after = now.find(name);
                if (after == now.end()) return In(b, name.first + " lost " + name.second);
                others += after->second != values;
            }
            if (now.size() != before.size() || others != changed[b][table]) return In(b, std::to_string(others) + " rows of numbers changed in table " + std::to_string(table));
        }
    }
    if (const std::string wrong = Serve(2); !wrong.empty()) return wrong;
    return g_laid.empty() && !aln_balance_install() ? "" : In(2, "its own tables are replaced");
}

/// How many rooms with a reward the maker of a battleship asks for: at least and at most.
std::string RewardRooms(const std::string& rooms) {
    const size_t ship = rooms.find("debug_name = 'Long Mainpath'");
    std::string said;
    for (const char* name : {"min_reward_rooms = ", "max_reward_rooms = "}) said += rooms.at(rooms.find(name, ship) + std::strlen(name));
    return said;
}

/// The list of a battleship names this configuration alone, in every build.
std::string BattleshipHasItsReward() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        if (const std::string wrong = Serve(b); !wrong.empty()) return wrong;
        const std::string before = File(b, kRooms, false), now = File(b, kRooms, true);
        if (RewardRooms(now) != "11") return In(b, "a battleship has " + RewardRooms(now) + " rooms with a reward");
        if (RewardRooms(before) != (b == 2 ? "11" : "00")) return In(b, "the released battleship has " + RewardRooms(before) + " rooms with a reward");
        size_t changed = 0;
        for (size_t i = 0; i < before.size() && before.size() == now.size(); ++i) changed += before[i] != now[i];
        if (before.size() != now.size() || changed != (b == 2 ? 0u : 2u)) return In(b, "other rooms changed");
        const size_t list = now.find("config_battleship = {"), end = now.find('}', list);
        const std::string names = now.substr(list, end - list);
        if (names.find("\t config_long_mainpath,") == std::string::npos || names.find("-- config_basic,") == std::string::npos) return In(b, "a battleship is made in another way");
    }
    return {};
}

std::string XpIsWhole() {
    for (const size_t b : {0, 1}) {
        if (const std::string wrong = Serve(b); !wrong.empty()) return wrong;
        for (const auto& [name, values] : Read(File(b, kAliens, true), kAliens))
            if (name.second == "1424153446" && std::ranges::any_of(values, [](double value) { return value != std::floor(value); }))
                return In(b, "an alien gives a part of an XP point");
    }
    return {};
}

/// A table that is not the known one, a refused overlay and a missing game leave both tables as released.
std::string BothTablesOrNone() {
    for (const size_t b : {0, 1}) {
        g_laid.clear();
        char detail[160] = "";
        g_other_table = int(kHazards);
        const int changed = aln_balance_prepare(Game(b).c_str(), Builds[b], detail, sizeof(detail));
        g_other_table = -1;
        if (changed != -1) return In(b, "a changed table is taken for the known one");
        if (std::string{detail} != "table identity mismatch" || aln_balance_install() || !g_laid.empty()) return In(b, std::string{"half of the numbers are in place: "} + detail);
        if (aln_balance_prepare("no such folder", Builds[b], detail, sizeof(detail)) != -1 || aln_balance_install()) return In(b, "tables of no game are served");
        if (aln_balance_prepare(Game(1 - b).c_str(), Builds[b], detail, sizeof(detail)) != -1 || aln_balance_install()) return In(b, "tables of another build are served");
        if (aln_balance_prepare(Game(b).c_str(), Builds[b], detail, sizeof(detail)) != 1) return In(b, detail);
        g_overlay_refuses = true;
        const bool said = aln_balance_install() != 0;
        g_overlay_refuses = false;
        if (said) return In(b, "a refused overlay is called installed");
    }
    char detail[160] = "";
    return aln_balance_prepare("", "CUSA00000-1.00", detail, sizeof(detail)) == 0 && aln_balance_prepare("", nullptr, detail, sizeof(detail)) == 0 ? "" : "an unknown build has tables";
}

/// The game starts with both, with neither, or not at all.
std::string ScriptsAndNumbersGoTogether() {
    for (const size_t b : {0, 1}) {
        g_laid.clear();
        char detail[160] = "";
        if (aln_balance_prepare(Game(b).c_str(), Builds[b], detail, sizeof(detail)) != 1) return In(b, detail);
        if (!aln_balance_follow(1, 0) || !g_laid.empty()) return In(b, "released scripts do not keep the released numbers");
        g_overlay_refuses = true;
        const bool starts = aln_balance_follow(1, 1) != 0;
        g_overlay_refuses = false;
        if (starts) return In(b, "corrected scripts run with the released numbers");
        if (!aln_balance_follow(1, 1) || g_laid.empty()) return In(b, "corrected scripts are left without their numbers");
    }
    g_laid.clear();
    return aln_balance_follow(0, 1) && aln_balance_follow(-1, 0) && g_laid.empty() ? "" : In(2, "waits for numbers it does not need");
}

/// Which alien takes the place of another one in a world state.
std::string SubstitutesAreThoseOf106() {
    const std::string official = File(2, kSubstitutes, false);
    for (const size_t b : {0, 1}) {
        if (const std::string wrong = Serve(b); !wrong.empty()) return wrong;
        if ((File(b, kSubstitutes, false) == official) != (b == 1)) return In(b, "the released substitutes are not the known ones");
        if (File(b, kSubstitutes, true) != official) return In(b, "aliens are replaced in another way than in 1.06");
    }
    return {};
}

/// Whether the tables are refused with `why`, with nothing of them served.
std::string AreRefused(size_t build, const std::string& why) {
    g_laid.clear();
    char detail[160] = "";
    if (aln_balance_prepare(Game(build).c_str(), Builds[build], detail, sizeof(detail)) != -1) return "is not refused";
    if (std::string{detail}.find(why) == std::string::npos) return std::string{"is refused for another reason: "} + detail;
    return aln_balance_install() || !g_laid.empty() ? "leaves other tables in place" : "";
}

/// Each table in a room made to the byte, one byte less, and a step that stops; afterwards all go in as before.
std::string TablesFitToTheByte() {
    struct Undo {
        ~Undo() { std::ranges::fill(g_rooms, 0), g_other_table = -1, g_packing_stops = g_unpacking_stops = false; }
    } const undo{};
    for (const size_t b : {0, 1}) {
        if (const std::string wrong = Serve(b); !wrong.empty()) return wrong;
        std::vector<std::vector<uint8_t>> served(b == 0 ? 4 : 3);
        for (size_t table = 0; table < served.size(); ++table) {
            served[table] = Block(b, kServed[table], true);
            const size_t packed = Get32(&served[table][4]), room = served[table].size() - 0x30;
            if (!g_active_mutant) std::printf("%s: table %zu uses %zu of %zu bytes, %zu free\n", Builds[b], table, packed, room, room - packed);
            g_rooms[table] = packed;
        }
        const auto as_before = [&]() -> std::string {
            if (const std::string wrong = Serve(b); !wrong.empty()) return wrong;
            for (size_t table = 0; table < served.size(); ++table)
                if (Block(b, kServed[table], true) != served[table]) return In(b, "table " + std::to_string(table) + " is packed in another way");
            return {};
        };
        if (const std::string wrong = as_before(); !wrong.empty()) return wrong;
        for (size_t table = 0; table < served.size(); ++table) {
            const std::string name = "table " + std::to_string(table);
            --g_rooms[table];
            const std::string over = AreRefused(b, "does not fit");
            ++g_rooms[table];
            if (!over.empty()) return In(b, name + " one byte over its room " + over);
            g_other_table = int(table);
            const std::string other = AreRefused(b, "identity");
            g_other_table = -1;
            if (!other.empty()) return In(b, name + " with other content " + other);
        }
        g_packing_stops = true;
        const std::string unpacked = AreRefused(b, "does not fit");
        g_packing_stops = false, g_unpacking_stops = true;
        const std::string unread = AreRefused(b, "does not inflate");
        g_unpacking_stops = false;
        if (!unpacked.empty() || !unread.empty()) return In(b, "a table that is not packed or read whole " + unpacked + unread);
        std::ranges::fill(g_rooms, 0);
        if (const std::string wrong = as_before(); !wrong.empty()) return wrong;
    }
    return {};
}

/// The script block with a piece of its code replaced while the counter-proof is on.
std::vector<uint8_t> With(size_t build, uint32_t at, const std::vector<uint8_t>& code, const char* mutant) {
    std::vector<uint8_t> block = Scripts(build);
    if (mutant && MutantOn(mutant)) std::ranges::copy(code, block.begin() + std::ptrdiff_t(Get32(&block[0x14]) + at));
    return block;
}

constexpr std::pair<double, double> kMaximums[] = {{100, 250}, {250, 100}, {100, 100}, {77, 100.5}, {1, 3}};
constexpr double kShares[] = {1, 0.75, 0.5, 0.25, 0.01, 1.0 / 3, 0};

/// A player's highest health changes (a level, a perk, a multiplier): the share of it stays, however often.
std::string ShareSurvivesANewMaximum() {
    struct { uint32_t start, hidden, shown, share; const char* mutants[2]; } const sites[] = {
        {0x17368b, 0x1736bd, 0x1736fe, 0x1736d3, {"health-refilled-in-1.00", "health-lost-in-1.00"}},
        {0x17dbe7, 0x17dc19, 0x17dc5a, 0x17dc2f, {"health-refilled-in-KR", "health-lost-in-KR"}},
        {0x1affe0, 0x1b0012, 0x1b0053, 0x1b0028, {"health-refilled-in-1.06", "health-lost-in-1.06"}}};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        std::vector<uint8_t> block = With(b, sites[b].share, {0x05, 0, 0, 0x80, 0x3f, 0x47, 0x47, 0x47, 0x47, 0x47}, sites[b].mutants[0]);
        if (MutantOn(sites[b].mutants[1])) block = With(b, sites[b].share, {0x05, 0, 0, 0, 0x3f, 0x47, 0x47, 0x47, 0x47, 0x47}, sites[b].mutants[1]);
        Runner run{block};
        for (const auto& [old, next] : kMaximums)
            for (const double share : kShares) {
                Table &health = run.New(), &shown = run.New();
                run.Set(health, "max_hitpoints", old), run.Set(health, "hitpoints", old * share), run.Set(shown, "health_percent", share);
                run.Set(run.self, "_health", &health), run.Set(run.self, "_health_vis", &shown);
                for (int again = 0; again < 3; ++again) {
                    run.stack = {next};
                    if (run.Run({sites[b].start, {sites[b].hidden, sites[b].shown}}) != sites[b].shown) return In(b, "a shown player is taken for a hidden one");
                    const double is = std::get<double>(run.Get(health, "hitpoints"));
                    if (std::abs(is - next * share) > 1e-6 * next) return In(b, Short(share * 100) + " % of " + Short(old) + " becomes " + Short(is) + " of " + Short(next));
                    if (run.Get(health, "max_hitpoints") != Cell{next} || run.Get(shown, "max_hitpoints") != Cell{next}) return In(b, "the highest health is not the new one");
                }
            }
    }
    return {};
}

std::vector<uint32_t> Places(size_t build, const std::vector<uint8_t>& wanted) {
    const std::vector<uint8_t>& block = Scripts(build);
    const auto code = block.begin() + std::ptrdiff_t(Get32(&block[0x14])), end = code + std::ptrdiff_t(Get32(&block[0x18]));
    std::vector<uint32_t> places;
    for (auto at = std::search(code, end, wanted.begin(), wanted.end()); at != end; at = std::search(at + 1, end, wanted.begin(), wanted.end()))
        places.push_back(uint32_t(at - code));
    return places;
}

std::vector<uint8_t> Code(const Runner& run, std::initializer_list<std::pair<int, const char*>> pieces) {
    std::vector<uint8_t> code;
    for (const auto& [op, name] : pieces) {
        code.push_back(uint8_t(op));
        for (int i = 0; name && i < 4; ++i) code.push_back(uint8_t(run.Name(name) >> (8 * i)));
    }
    return code;
}

/// The 28 places that make the health of a player, an alien or a boss: where the health is built and where it is kept.
const std::vector<std::pair<uint32_t, uint32_t>>& Makers(size_t build, const Runner& run) {
    static std::map<size_t, std::vector<std::pair<uint32_t, uint32_t>>> known;
    std::vector<std::pair<uint32_t, uint32_t>>& makers = known[build];
    if (!makers.empty()) return makers;
    const std::vector<uint32_t> starts = Places(build, Code(run, {{0x13, nullptr}, {0x16, "health_override_current_hitpoint_amount"}}));
    for (const uint32_t kept : Places(build, Code(run, {{0x19, "_health"}}))) {
        std::vector<uint8_t> leave = {0x0b, 0x00, 0x0c, 0x02, 0x01, 0x1b};
        for (int i = 0; i < 4; ++i) leave.push_back(uint8_t(kept >> (8 * i)));
        const std::vector<uint32_t> ends = Places(build, leave);
        const auto after = ends.empty() ? starts.begin() : std::ranges::lower_bound(starts, ends[0]);
        if (after == starts.begin()) throw std::runtime_error(In(build, "a health is kept that is made nowhere"));
        makers.emplace_back(*(after - 1), kept);
    }
    return makers;
}

double MadeHealth(Runner& run, std::pair<uint32_t, uint32_t> maker, double highest, std::optional<double> share, const Cell& left = {}) {
    Table &options = run.New(), &props = run.New();
    if (share) run.Set(options, "health_percentage", *share);
    run.Set(props, "knockback_points", 0.0);
    run.self.fields.clear();
    run.Set(run.self, "props", &props);
    if (left != Cell{}) run.Set(run.self, "health_override_current_hitpoint_amount", left);
    run.stack = {&options, &options, highest}; // a boss keeps one more value above its options
    if (run.Run({maker.first, {maker.second}}) != maker.second) throw std::runtime_error("no health is made");
    const Table& health = *std::get<Table*>(run.Pop());
    if (run.Get(health, "max_hitpoints") != Cell{highest}) throw std::runtime_error("the highest health is another one");
    return std::get<double>(run.Get(health, "hitpoints"));
}

void GiveVectors(Runner& run) {
    run.natives["vec3_0"] = [](Runner& r) { r.Push(0.0); };
    run.natives["vec3"] = [](Runner& r) { r.stack.resize(r.stack.size() - 3), r.Push(0.0); };
}

std::string EveryoneStartsWhole() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner names{Scripts(b)};
        const std::vector<std::pair<uint32_t, uint32_t>>& makers = Makers(b, names);
        if (makers.size() != 28) return In(b, std::to_string(makers.size()) + " places make a health");
        std::vector<uint8_t> block = Scripts(b);
        if (MutantOn(b == 0 ? "half-a-boss-in-1.00" : b == 1 ? "half-a-boss-in-KR" : "half-a-boss-in-1.06")) {
            // new; vhas (5); jt (5); 1.06 asks for its option here (14); resv; pick 1
            const size_t at = Get32(&block[0x14]) + makers[17].first + 11 + (b == 2 ? 14 : 0) + 2;
            const uint8_t half[] = {0x06, 0x32};
            std::copy(std::begin(half), std::end(half), block.begin() + std::ptrdiff_t(at));
        }
        Runner run{block};
        GiveVectors(run);
        for (const auto& maker : makers)
            for (const double highest : {1.0, 100.0, 1234.5})
                if (const double is = MadeHealth(run, maker, highest, {}); is != highest) return In(b, "place " + std::to_string(&maker - makers.data()) + " makes " + Short(is) + " of " + Short(highest));
    }
    return {};
}

/// Someone revived starts with the share of the rule, by every place that makes a health; without the revival, whole.
std::string TheRevivedStartWithTheirShare() {
    constexpr uint32_t revived[] = {0x187447, 0x191db2, 0x1c48de};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run{With(b, revived[b] + 20, {0x22}, "revived-with-a-sum")};
        GiveVectors(run);
        for (const double highest : {100.0, 1234.5})
            for (const double share : {0.25, 0.5, 1.0}) {
                Table& props = run.New();
                run.Set(props, "revive_health", share), run.Set(props, "hit_points", highest);
                run.self.fields.clear();
                run.Set(run.self, "props", &props), run.Set(run.self, "transform", 1.0), run.Set(run.self, "rigidbody", 2.0);
                run.stack.clear();
                if (run.Run({revived[b], {}}) || !run.ended) return In(b, "a revival does not end");
                if (run.Get(run.self, "was_revive") != Cell{true}) return In(b, "a revival is not remembered");
                const Cell left = run.Get(run.self, "health_override_current_hitpoint_amount");
                for (const auto& maker : Makers(b, run)) {
                    if (const double is = MadeHealth(run, maker, highest, {}, left); is != share * highest)
                        return In(b, "a player revived with " + Short(share) + " of " + Short(highest) + " has " + Short(is));
                    if (const double is = MadeHealth(run, maker, highest, {}); is != highest) return In(b, "a new start has " + Short(is) + " of " + Short(highest));
                }
            }
    }
    return {};
}

/// Damage is taken off once and stops at the least health, in the 28 machines that take it by this code.
std::string AHitIsTakenOnce() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run{Scripts(b)};
        run.natives["max"] = [](Runner& r) {
            const double right = r.Pop<double>(), left = r.Pop<double>();
            r.Push(MutantOn("health-below-the-least") ? right : std::max(left, right));
        };
        std::vector<uint8_t> wanted = {0x0b, 0x07};
        const std::vector<uint8_t> least = Code(run, {{0x11, "min_hitpoints"}}), now = Code(run, {{0x11, "hitpoints"}});
        wanted.insert(wanted.end(), least.begin(), least.end());
        wanted.insert(wanted.end(), {0x0b, 0x08});
        wanted.insert(wanted.end(), now.begin(), now.end());
        wanted.insert(wanted.end(), {0x0b, 0x03, 0x2a});
        const std::vector<uint32_t> places = Places(b, wanted);
        if (places.size() != 28) return In(b, std::to_string(places.size()) + " places take damage");
        for (const uint32_t place : places)
            for (const auto& [had, damage, floor, then_is] :
                 {std::tuple{100.0, 30.0, -1.0, 70.0}, std::tuple{100.0, 0.0, -1.0, 100.0}, std::tuple{20.0, 50.0, -1.0, -1.0}, std::tuple{20.0, 50.0, 5.0, 5.0}, std::tuple{0.5, 0.25, 0.0, 0.25}}) {
                Table& health = run.New();
                run.Set(health, "hitpoints", had), run.Set(health, "min_hitpoints", floor);
                for (int times = MutantOn("hit-taken-twice") ? 2 : 1; times > 0; --times) {
                    run.stack = {&health, Cell{}, Cell{}, Cell{}, Cell{}, Cell{}, damage, Cell{}};
                    run.Run({place, {place + 27}});
                }
                const double is = std::get<double>(run.Get(health, "hitpoints"));
                if (is != then_is) return In(b, Short(had) + " hit by " + Short(damage) + " is " + Short(is));
            }
    }
    return {};
}

/// Only 1.06 can be asked for a share, and asks for one itself for a player of this computer who comes back at once.
std::string OnlyALocalPlayerReturnsHurt() {
    Runner run{Scripts(2)};
    GiveVectors(run);
    for (const auto& maker : Makers(2, run))
        if (const double is = MadeHealth(run, maker, 200, 0.5); is != 100) return In(2, "half of 200 is " + Short(is));
    Table &game = run.New(), &options = run.New();
    run.Set(game, "seen_local_player_names", &run.NewItems({std::string{"ana"}}));
    run.functions[0x1abd8b] = [&game](Runner& r) { r.Push(&game); };
    run.natives["list_contains"] = [](Runner& r) {
        const Cell wanted = r.Pop();
        const std::vector<Cell> held = Runner::Held(r.Pop());
        r.Push(std::ranges::find(held, wanted) != held.end());
    };
    const double soon = MutantOn("return-forgotten-at-once") ? 0.2 : 0.05;
    for (const auto& [name, alive, share] : {std::tuple{"ana", soon, 0.5}, std::tuple{"ana", 0.15, 0.0}, std::tuple{"rui", 0.05, 0.0}}) {
        run.self.fields.clear(), options.fields.clear();
        run.Set(run.self, "time_alive", alive), run.Set(run.self, "name", std::string{name});
        run.stack = {&options};
        run.Run({0x1c09ed, {0x1c0a09, 0x1c13ed}});
        if (run.Get(options, "health_percentage") != (share != 0 ? Cell{share} : Cell{})) return In(2, std::string{name} + " after " + Short(alive) + " s starts otherwise");
    }
    for (const size_t b : {0, 1}) {
        Runner older{Scripts(b)};
        try {
            static_cast<void>(older.Name("seen_local_player_names"));
            return In(b, "remembers local players");
        } catch (const std::runtime_error&) {
        }
    }
    return {};
}

/// Healing stops at the highest health and never goes below the least, in the 25 machines that heal by this code.
std::string HealingStaysWithinTheMaximum() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run{Scripts(b)};
        run.natives["clamp"] = [](Runner& r) {
            const double high = r.Pop<double>(), low = r.Pop<double>(), value = r.Pop<double>();
            r.Push(MutantOn("healing-past-the-maximum") ? value : std::clamp(value, low, high));
        };
        std::vector<uint8_t> wanted = Code(run, {{0x17, "_health"}});
        const std::vector<uint8_t> then = Code(run, {{0x11, "hitpoints"}});
        wanted.insert(wanted.end(), {0x0b, 0x00});
        wanted.insert(wanted.end(), then.begin(), then.end());
        wanted.insert(wanted.end(), {0x0b, 0x03, 0x22});
        const std::vector<uint32_t> places = Places(b, wanted);
        if (places.size() != 25) return In(b, std::to_string(places.size()) + " places heal");
        for (const uint32_t place : places)
            for (const auto& [now, amount, then_is] : {std::tuple{0.0, 5.0, 5.0}, std::tuple{50.0, 25.0, 75.0}, std::tuple{99.0, 25.0, 100.0}, std::tuple{100.0, 1.0, 100.0}, std::tuple{10.0, -50.0, -1.0}}) {
                Table& health = run.New();
                run.Set(health, "hitpoints", now), run.Set(health, "min_hitpoints", -1.0), run.Set(health, "max_hitpoints", 100.0);
                run.self.fields.clear();
                run.Set(run.self, "_health", &health);
                run.stack = {amount, Cell{}};
                run.Run({place, {place + 39}});
                if (run.Get(health, "hitpoints") != Cell{then_is}) return In(b, Short(now) + " healed by " + Short(amount) + " is " + Short(std::get<double>(run.Get(health, "hitpoints"))));
            }
    }
    return {};
}

/// The Arch Vile's beam over a whole attack, with the damage of the table and the time of the scripts the port gives it.
std::string BeamHurtsAsIn106() {
    constexpr uint32_t starts[] = {0x222aeb, 0x22984e, 0x21ed73}, ends[] = {0x222af7, 0x22985d, 0x21ed82};
    double damage[3];
    for (size_t b = 0; b < std::size(Builds); ++b) {
        if (const std::string wrong = Serve(b); !wrong.empty()) return wrong;
        const Numbers aliens = Read(File(b, kAliens, true), kAliens);
        const auto row = aliens.find({"3003784171", "2208083885"});
        if (row == aliens.end()) return In(b, "the Arch Vile has no damage");
        damage[b] = row->second.at(10);
    }
    for (const double frames : {29.97, 59.94}) {
        double whole[3] = {};
        for (size_t b = 0; b < std::size(Builds); ++b) {
            std::vector<uint8_t> block = Scripts(b);
            size_t size = block.size();
            block.resize(size + build_parity_script_extra());
            const char* why = "";
            size = build_parity_script_patch(block.data(), size, block.size(), Builds[b], PARITY_OFFICIAL_FIXES, &why);
            if (!size) return In(b, why);
            block.resize(size);
            Runner run{block};
            constexpr double kAttack = 5.4;
            run.natives["delta_t"] = [frames](Runner& r) { r.Push(1 / frames); };
            Table& props = run.New();
            run.Set(props, "attack_time", kAttack), run.Set(run.self, "props", &props);
            const int steps = int(std::lround(kAttack * frames));
            for (int step = 0; step < steps; ++step) {
                const double phase = (step + 0.5) / steps;
                run.stack = {0.0, phase, 0.0, 0.0, 0.0, damage[b]};
                run.Run({starts[b], {ends[b]}});
                const double hurt = run.Pop<double>();
                if (step == 0 && std::abs(hurt * steps / damage[2] - 1) > 0.01) return In(b, "the beam starts with " + Short(hurt * steps / damage[2]) + " of its damage");
                whole[b] += hurt;
            }
            if (std::abs(whole[b] / damage[2] - 1) > 0.01) return In(b, "a whole attack hurts " + Short(whole[b]) + ", in 1.06 " + Short(damage[2]));
        }
    }
    return {};
}

/// The chances of each rarity in a build's own table: two groups of two kinds, by difficulty.
RarityTable Rarities(size_t build) {
    const std::string text = File(build, kDrops, false);
    std::vector<float> chances;
    for (size_t at = text.find("\"rarity_levels\""); (at = text.find_first_of("0123456789", at)) != std::string::npos; at = text.find_first_not_of(".0123456789", at))
        chances.push_back(std::stof(text.substr(at, 8)));
    const size_t difficulties = chances.size() / (4 * LOOT_RARITIES);
    if (difficulties != (build == 2 ? 6u : 3u) || chances.size() % (4 * LOOT_RARITIES)) throw std::runtime_error(In(build, "another number of chances"));
    const RarityTable::value_type kinds(2, std::vector<std::vector<float>>(difficulties));
    RarityTable table(2, kinds);
    auto next = chances.begin();
    for (auto& group : table)
        for (auto& kind : group)
            for (auto& row : kind) row.assign(next, next + LOOT_RARITIES), next += LOOT_RARITIES;
    return table;
}

RarityGame& GearOf(size_t build) {
    static std::map<size_t, RarityGame> games;
    return games.try_emplace(build, std::string{ALN_SOURCE_DIR} + "/build/image/" + Builds[build] + "/boot.bin").first->second;
}

/// Where the older build with its own chances picks another rarity than 1.06.
std::string OtherRarity(size_t build, bool hooked) {
    RarityGame &older = GearOf(build), &official = GearOf(2);
    std::string wrong = older.Prepare(hooked ? Builds[build] : nullptr);
    if (wrong.empty()) wrong = official.Prepare(nullptr);
    if (!wrong.empty()) return In(build, wrong);
    const RarityTable own = Rarities(build), wanted = Rarities(2);
    constexpr std::pair<int, int> limits[] = {{0, 5}, {0, 2}, {1, 4}, {2, 3}, {3, 3}, {-1, 9}, {0, 0}};
    for (int difficulty = 0; difficulty <= 7; ++difficulty)
        for (int group = 0; group <= 2; ++group)
            for (int kind = 0; kind <= 2; ++kind)
                for (const auto& [lowest, highest] : limits)
                    for (int step = 0; step <= 100; ++step) {
                        const std::array<int, 5> asked = {group, kind, difficulty, lowest, highest};
                        const float share = std::min(0.99999f, float(step) / 100 + 0.0013f);
                        const int is = older.Pick(own, asked, share), should = official.Pick(wanted, asked, share);
                        if (is != should)
                            return In(build, "at difficulty " + std::to_string(difficulty) + " group " + std::to_string(group) + " kind " + std::to_string(kind) + " picks rarity " +
                                                 std::to_string(is) + ", 1.06 " + std::to_string(should));
                    }
    return {};
}

std::string GearIsAsRareAsIn106() {
    for (const size_t b : {0, 1})
        if (const std::string wrong = OtherRarity(b, true); !wrong.empty()) return wrong;
    return {};
}

std::string OnlyKnownRarityCodeIsChanged() {
    const char* why = "";
    for (const size_t b : {0, 1}) {
        RarityGame& game = GearOf(b);
        const auto install = [&](const char* build, size_t room) { return loot_rarity_install(game.Image(), game.Size(), build, game.Image() + game.Size(), room, &why); };
        for (const uint32_t at : {0x00, 0x13d, 0x15b, 0x290, 0x2b0, 0x2d6}) {
            game.Restore();
            game.Image()[RarityGame::Function + at] ^= 0x40;
            const uint8_t jumped = game.Image()[RarityGame::Function + 0x2d5];
            if (install(Builds[b], RarityGame::Room) || !*why) return In(b, "installed over other code");
            if (game.Image()[RarityGame::Function + 0x2d5] != jumped) return In(b, "written although refused");
        }
        game.Restore();
        if (install(Builds[b], loot_rarity_stub_bytes(Builds[b]) - 1) || !*why) return In(b, "installed without room");
        if (install(Builds[2], RarityGame::Room) || *why || !game.Untouched()) return In(b, "changed for a build that does not need it");
    }
    return loot_rarity_stub_bytes(Builds[2]) || loot_rarity_stub_bytes(nullptr) || !loot_rarity_stub_bytes(Builds[1]) ? "room for the wrong builds" : "";
}

struct Property {
    const char* name;
    std::string (*check)();
};
constexpr Property Properties[] = {
    {"aliens and hazards have the numbers of 1.06 at every level", NumbersAreThoseOf106},
    {"the other numbers stay as they were", OtherNumbersStay},
    {"XP is given in whole points", XpIsWhole},
    {"all tables are served or none", BothTablesOrNone},
    {"a new highest health keeps the share a player had", ShareSurvivesANewMaximum},
    {"players, aliens and bosses start with their whole health", EveryoneStartsWhole},
    {"a share at the start is for a returning local player of 1.06", OnlyALocalPlayerReturnsHurt},
    {"healing stops at the highest health", HealingStaysWithinTheMaximum},
    {"the Arch Vile's beam hurts as in 1.06", BeamHurtsAsIn106},
    {"a battleship has a room with a reward as in 1.06", BattleshipHasItsReward},
    {"gear is as rare as in 1.06 at each of the six difficulties", GearIsAsRareAsIn106},
    {"only the known choice of a rarity is changed", OnlyKnownRarityCodeIsChanged},
    {"the tables fit their rooms to the byte, all or none", TablesFitToTheByte},
    {"someone revived starts with a share, everyone else whole", TheRevivedStartWithTheirShare},
    {"a hit is taken once and stops at the least health", AHitIsTakenOnce},
    {"aliens replace each other as in 1.06", SubstitutesAreThoseOf106},
    {"corrected scripts and numbers go in together or the game does not start", ScriptsAndNumbersGoTogether},
};

struct Proof {
    const char* mutant;
    const char* symptom;
    int property;
};
constexpr Proof Proofs[] = {
    {"numbers-left-in-KR", "CUSA04430-1.00: the tables are not ready", 0},
    {"numbers-left-in-1.00", "CUSA00062-1.00: the tables are not ready", 0},
    {"first-number-of-the-older-build", "in 1.06", 0},
    {"growth-without-an-end", "at level 36, in 1.06", 0},
    {"hazards-left-out", "alien_spawner max_health is", 0},
    {"number-of-every-owner", "rows of numbers changed in table 0", 1},
    {"parts-of-a-point", "an alien gives a part of an XP point", 2},
    {"size-of-the-released-file", "a served table has another size inside", 0},
    {"table-not-recognised", "a changed table is taken for the known one", 3},
    {"health-refilled-in-1.00", "CUSA00062-1.00: 75 % of 100 becomes 250 of 250", 4},
    {"health-refilled-in-KR", "CUSA04430-1.00: 75 % of 100 becomes 250 of 250", 4},
    {"health-refilled-in-1.06", "CUSA00062-1.06: 75 % of 100 becomes 250 of 250", 4},
    {"health-lost-in-1.00", "CUSA00062-1.00: 100 % of 100 becomes 125 of 250", 4},
    {"health-lost-in-KR", "CUSA04430-1.00: 100 % of 100 becomes 125 of 250", 4},
    {"health-lost-in-1.06", "CUSA00062-1.06: 100 % of 100 becomes 125 of 250", 4},
    {"half-a-boss-in-1.00", "CUSA00062-1.00: place 17 makes 50 of 1", 5},
    {"half-a-boss-in-KR", "CUSA04430-1.00: place 17 makes 50 of 1", 5},
    {"half-a-boss-in-1.06", "CUSA00062-1.06: place 17 makes 50 of 1", 5},
    {"return-forgotten-at-once", "ana after 0.2 s starts otherwise", 6},
    {"healing-past-the-maximum", "99 healed by 25 is 124", 7},
    {"damage-not-spread", "the beam starts with", 8},
    {"battleship-without-a-reward", "a battleship has 00 rooms with a reward", 9},
    {"reward-in-another-ship", "a battleship has 00 rooms with a reward", 9},
    {"rarity-of-the-third-difficulty", "CUSA00062-1.00: at difficulty 3", 10},
    {"rarity-of-the-fourth-for-all", "at difficulty 4", 10},
    {"rarity-of-another-kind", "kind 0 picks rarity", 10},
    {"rarity-in-other-code", "installed over other code", 11},
    {"one-byte-over-the-room", "table 0 one byte over its room is not refused", 12},
    {"tables-before-the-refused-one", "leaves other tables in place", 12},
    {"revived-with-a-sum", "CUSA00062-1.00: a player revived with 0.25 of 100 has 100.25", 13},
    {"hit-taken-twice", "100 hit by 30 is 40", 14},
    {"health-below-the-least", "20 hit by 50 is -30", 14},
    {"soldiers-of-the-older-build", "CUSA00062-1.00: aliens are replaced in another way than in 1.06", 15},
    {"scripts-without-their-numbers", "corrected scripts run with the released numbers", 16},
};

/// A table or a piece of code that cannot be read is what the check saw.
std::string Seen(const Property& property) {
    try {
        return property.check();
    } catch (const std::runtime_error& error) {
        return error.what();
    }
}

void TestProperties() {
    std::string seen[std::size(Properties)];
    for (size_t i = 0; i < std::size(Properties); ++i) seen[i] = CheckProperty(Properties[i].name, [&] { return Seen(Properties[i]); });
    for (const Proof& proof : Proofs) {
        const Property& property = Properties[proof.property];
        CheckMutant({proof.mutant, property.name, proof.symptom}, seen[proof.property], [&] {
            const ActiveMutant on(proof.mutant);
            return Seen(property);
        });
    }
}

/// The released numbers really differ from those of 1.06, and the released beam with the port's time does too much.
void TestReleasedNumbers() {
    for (const size_t b : {0, 1}) {
        const CheckedInput input(Builds[b]);
        const Numbers released = Read(File(b, kHazards, false), kHazards), official = Read(File(2, kHazards, false), kHazards);
        const std::pair<std::string, std::string> spawner{"alien_spawner", "max_health"};
        CHECK_SEEN(released.at(spawner).size() == kLevels && released.at(spawner)[60] > 10 * official.at(spawner)[60], Short(released.at(spawner)[60]));
    }
    const Numbers released = Read(File(0, kHazards, false), kHazards);
    CHECK_SEEN(released.at({"toxic_puddle_spawner", "dps_high"})[0] == 160, "a toxic pool of 1.00 has another damage");
    for (const size_t b : {0, 1}) {
        const std::string other = OtherRarity(b, false);
        CHECK_SEEN(other.starts_with(In(b, "at difficulty 3 ")), other);
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string broken;
    try {
        TestReleasedNumbers();
        TestProperties();
    } catch (const std::exception& error) {
        broken = error.what();
    }
    CHECK_SEEN(broken.empty(), broken);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
