// What the three supported builds of the game have in common and what the port brings to the older ones: the settings and
// tables of their own scripts, the official fixes as values and as behaviour beside 1.06, and the port's own script sites.
//   aln-build-parity-tests
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>

#include "exit_game_stream.h"
#include "mutant_switch.h"
#include "net/online_version.h"
#include "packing_memo.h"
#include "runtime.h"
#include "script_hook.h"
#include "script_copies.h"
#include "stated_runner.h"

using stated::Cell;
using stated::Runner;
using stated::Table;

namespace {

constexpr const char* Builds[] = {"CUSA00062-1.00", "CUSA04430-1.00", "CUSA00062-1.06"};

struct Fix {
    const char* name;
    const char* field;
    uint32_t at[3]; // the constant, `pick 1` and `set field` in each build, as in Builds
    float released[3];
    float fixed;
};
constexpr Fix Fixes[] = {
    {"alien_core_props.collect_distance", "collect_distance", {0x6f2937, 0x705523, 0x574421}, {1.5f, 2.5f, 2.5f}, 2.5f},
    {"key_props.collect_distance", "collect_distance", {0x6f294a, 0x705536, 0x574434}, {1.5f, 2.5f, 2.5f}, 2.5f},
    {"weapon_collectible_props.suck_distance", "suck_distance", {0x6f2d2b, 0x705917, 0x574815}, {1.5f, 2.5f, 2.5f}, 2.5f},
    {"hazard_mortar_flower_props.mortar_predict_mult_max", "mortar_predict_mult_max", {0x6f8229, 0x70af80, 0x579fda}, {0.3f, 0.35f, 0.35f}, 0.35f},
    {"leaper_phasing_props.jump_attack_speed", "jump_attack_speed", {0x5ae97e, 0x5bc8d4, 0x419fb5}, {0.85f, 0.8f, 0.8f}, 0.8f},
    {"health_regen_props.poison_cone_slowdown_multiplier", "poison_cone_slowdown_multiplier", {0x6f8d73, 0x70bd7e, 0x57b26c}, {0.7f, 0.7f, 0.6f}, 0.6f},
    {"Sniper Shooter ranged_attack_interval_min", "ranged_attack_interval_min", {0x5a147d, 0x5af3a5, 0x40c9af}, {2, 2.6f, 2.6f}, 2.6f},
    {"flamethrower_spawn_args.proximity_detection_radius_2d", "proximity_detection_radius_2d", {0x6f71c6, 0x709f13, 0x578f6d}, {1, 0.5f, 0.5f}, 0.5f},
    {"Blob aim_assist_radius", "aim_assist_radius", {0x59ce52, 0x5aad7a, 0x408384}, {0.1f, 0.5f, 0.5f}, 0.5f},
    {"default_armor_props.paragon_level_cap", "paragon_level_cap", {0x6f9566, 0x70c571, 0x57baa2}, {249, 249, 299}, 299},
};
constexpr const char* kTrophy = "no-shots trophy needs a played mission";
constexpr const char* kHitPerks = "hit perks are for enemies";

} // namespace

/// What the game start of the test lays over stream.dat; no file is written.
std::vector<uint8_t> g_overlay;
size_t g_packed = 0;
/// How far the room of the block is from what the scripts need; 1 << 20 for the room it really has.
int64_t g_spare = 1 << 20;
uint64_t g_capacity = 0;
/// On while a check reads what was laid over and not its packed size: the scripts are then packed fast, and any size fits.
bool g_quick = false;
struct QuickPacking {
    explicit QuickPacking(bool on = true) : before(std::exchange(g_quick, on)) {}
    ~QuickPacking() { g_quick = before; }
    QuickPacking(const QuickPacking&) = delete;
    bool before;
};
uint64_t RoomOf(uint64_t capacity, uint64_t payload) {
    g_capacity = capacity;
    if (g_quick) return uint64_t{1} << 40;
    return g_spare == 1 << 20 ? capacity : payload + uint64_t(g_spare);
}

using Clock = std::chrono::steady_clock;
double Seconds(Clock::time_point since) { return std::chrono::duration<double>(Clock::now() - since).count(); }

/// What the game starts of this run cost, for one line at its end.
struct Cost {
    size_t starts = 0, packed = 0, reused = 0, quick = 0, bytes = 0;
    double starting = 0, packing = 0, quick_packing = 0;
} g_cost;
PackingMemo g_memo;
Clock::time_point g_packing_since;

std::vector<unsigned char> Packed(const std::vector<unsigned char>& data, int level) {
    std::vector<unsigned char> out(compressBound(uLong(data.size())));
    uLongf size = uLongf(out.size());
    if (compress2(out.data(), &size, data.data(), uLong(data.size()), level) != Z_OK) throw std::runtime_error("nothing packs");
    out.resize(size);
    return out;
}
bool PackedBefore(const std::vector<unsigned char>& data, std::vector<unsigned char>& out) {
    if (g_quick) {
        const auto since = Clock::now();
        if (MutantOn("quick-packing-of-other-content")) {
            std::vector<unsigned char> other = data;
            other[Get32(&other[0x14])] ^= 1;
            out = Packed(other, 1);
        } else {
            out = Packed(data, 1);
        }
        ++g_cost.quick, g_cost.quick_packing += Seconds(since);
        return true;
    }
    if (g_memo.Find(data, out)) return ++g_cost.reused, true;
    g_packing_since = Clock::now();
    return false;
}
void KeepPacked(const std::vector<unsigned char>& data, const std::vector<unsigned char>& out) {
    ++g_cost.packed, g_cost.bytes += data.size(), g_cost.packing += Seconds(g_packing_since);
    g_memo.Keep(data, out);
}

bool g_refused = false;
extern "C" int runtime_file_overlay(const char*, uint64_t, const RuntimeFilePatch* patches, size_t count) {
    if (count != 3 || g_refused) return -1;
    const uint8_t* packed = static_cast<const uint8_t*>(patches[2].data);
    g_overlay.assign(Get32(static_cast<const uint8_t*>(patches[1].data)), 0);
    g_packed = patches[2].size;
    uLongf size = uLongf(g_overlay.size());
    return uncompress(g_overlay.data(), &size, packed, uLong(patches[2].size)) == Z_OK && size == g_overlay.size() ? 0 : -1;
}

/// The edits of a group in the copy of build_parity_script.c: a mutant "without-<edit>" leaves that one out.
const ParityEdit* MutatedEdits(const ParityEdit* edits, size_t count) {
    static std::vector<ParityEdit> copy;
    copy.assign(edits, edits + count);
    for (ParityEdit& edit : copy) {
        std::string without = std::string{"without-"} + edit.name;
        std::ranges::replace(without, ' ', '-');
        const bool circle = std::strncmp(edit.name, "area circle", 11) == 0;
        static std::string beside;
        if (circle && MutantOn("circles-return-beside")) {
            beside = edit.appended;
            beside[21] = beside[21] == '0' ? '1' : '0';
            edit.appended = beside.c_str();
        }
        if (circle && MutantOn("without-the-area-circles")) edit.appended = nullptr, edit.after = edit.before;
        if (MutantOn(without.c_str())) edit.after = edit.before, edit.appended = nullptr;
        if (edit.name == std::string{kTrophy}) {
            if (MutantOn("trophy-never")) edit.appended = "1b83821200";
            if (MutantOn("trophy-for-squads-too")) edit.appended = "00020b15116cc076a806052f1d838212001bea821200";
            if (MutantOn("trophy-after-a-longer-mission")) edit.appended = "00020b151101fe146806012c1d8382120000020b15116cc076a8067f2f1d838212001bea821200";
        }
        if (edit.name == std::string{kHitPerks}) {
            if (MutantOn("hit-perks-never")) edit.appended = "1beb531600";
            if (MutantOn("hit-perks-at-every-hit")) edit.appended = "000218de06d200124d1ba48f18726caf8b12304917b9124d1ba48f2c1df35316001beb531600";
        }
        if (edit.at == Fixes[5].at[1] && MutantOn("CUSA04430-left-as-released")) edit.after = edit.before;
        if (edit.name == std::string{Fixes[0].name} && MutantOn("a-value-of-another-build")) edit.after = "050000a0400b0114a42c19f3";
    }
    return copy.data();
}

namespace {

void StartGame(const std::string& build, int wanted, AlnScriptPatches& done) {
    const auto since = Clock::now();
    g_overlay.clear();
    aln_script_stream_install((std::string{ALN_SOURCE_DIR} + "/game/prepared/" + build).c_str(), build.c_str(), wanted, &done);
    ++g_cost.starts, g_cost.starting += Seconds(since);
}

const std::vector<uint8_t>& Original(const std::string& build) {
    static std::map<std::string, std::vector<uint8_t>> blocks;
    std::vector<uint8_t>& block = blocks[build];
    if (block.empty() && !LoadBlock(build.c_str(), block)) throw std::runtime_error("no script block of " + build + " in game/prepared");
    return block;
}

std::vector<uint8_t> Fixed(const std::string& build) {
    std::vector<uint8_t> block = Original(build);
    const size_t size = block.size();
    block.resize(size + build_parity_script_extra());
    const char* why = "";
    const size_t patched = build_parity_script_patch(block.data(), size, block.size(), build.c_str(), PARITY_OFFICIAL_FIXES, &why);
    if (!patched) throw std::runtime_error(build + ": " + why);
    block.resize(patched);
    return block;
}

/// What the scripts give a field, by running the constant and its `set`.
float ValueOf(Runner& run, const Fix& fix, uint32_t at) {
    Table& props = run.New();
    run.stack = {&props};
    run.Run({at, {at + 12}});
    const Cell value = run.Get(props, fix.field);
    if (!std::holds_alternative<double>(value)) throw std::runtime_error(std::string{"nothing is set there: "} + fix.name);
    return float(std::get<double>(value));
}

std::string ValuesAreThoseOf106() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run{Fixed(Builds[b])};
        for (const Fix& fix : Fixes)
            if (const float value = ValueOf(run, fix, fix.at[b]); value != fix.fixed)
                return std::string{Builds[b]} + ": " + fix.name + " is " + std::to_string(value);
    }
    return {};
}

struct TrophySite {
    uint32_t start, unlock, end[2]; // the check, the call that gives the trophy, and where the scripts go on
};
constexpr TrophySite Trophies[] = {{0x128300, 0x1282de, {0x128283, 0x1282c8}}, {0x1319e3, 0x1319ab, {0x131950, 0x131995}}, {}};

/// Whether a mission of `seconds` with `shots` gives trophy 18, the one for a mission without a shot.
bool GivesTrophy(Runner& run, const TrophySite& site, double seconds, double shots, double players) {
    Table& last = run.New();
    run.Set(last, "last_mission_time", seconds);
    run.Set(last, "last_shots_fired", shots);
    run.Set(last, "max_players_connected", players);
    int trophy = 0;
    run.natives["trophy_unlock"] = [&trophy](Runner& r) { trophy = int(r.Pop<double>()); };
    run.stack.assign(1, &last);
    run.stack.resize(22);
    run.Run({site.start, {site.end[0], site.end[1]}});
    if (trophy != 0 && trophy != 18) throw std::runtime_error("another trophy: " + std::to_string(trophy));
    return trophy == 18;
}

std::string TrophyNeedsAMission() {
    for (size_t b = 0; b < 2; ++b) {
        Runner run{Fixed(Builds[b])};
        for (const double seconds : {0.0, 1.0, 5.0, 6.0, 90.0, 3600.0})
            for (const double shots : {0.0, 1.0})
                for (const double players : {1.0, 2.0})
                    if (const bool given = GivesTrophy(run, Trophies[b], seconds, shots, players); given != (seconds > 5 && shots == 0 && players == 1))
                        return std::string{Builds[b]} + ": " + (given ? "the trophy for " : "no trophy for ") + std::to_string(int(seconds)) + " seconds, " +
                               std::to_string(int(shots)) + " shots, " + std::to_string(int(players)) + " players";
    }
    return {};
}

struct HitSite {
    uint32_t start, perks, none; // a bullet that hits, and where its perks for a hit enemy are asked or passed over
};
constexpr HitSite Hits[] = {{0x1654e3, 0x1653f3, 0x1653eb}, {0x16f869, 0x16f753, 0x16f74b}, {0x1a2208, 0x1a20f2, 0x1a20ea}};

/// Whether the shooter's perks for a hit enemy are asked: `invader` is a player's own field, which no alien has.
bool AsksHitPerks(Runner& run, const HitSite& site, bool shooter, Cell target, bool before) {
    Table &owner = run.New(), &ray = run.New(), &hit = run.New();
    run.Set(owner, "is_invader", shooter);
    run.Set(hit, "can_be_damaged", true);
    run.Set(hit, "is_invader", std::move(target));
    run.Set(ray, "to", &hit);
    run.self.fields.clear();
    run.Set(run.self, "owner", &owner);
    run.Set(run.self, "ray_info", &ray);
    run.Set(run.self, "perks", stated::List{&run.New()});
    if (before) run.Set(run.self, "previous_hit_obj", &hit);
    run.natives["list_size"] = [](Runner& r) { r.Push(double(r.Pop<stated::List>().size())); };
    run.stack.clear();
    return run.Run({site.start, {site.perks, site.none}}) == site.perks;
}

std::string HitPerksIn(const std::string& build, Runner run, const HitSite& site) {
    struct Hit {
        const char* what;
        bool shooter;
        Cell target;
        bool before, asks;
    };
    const Hit hits[] = {{"an alien", false, {}, false, true}, {"an alien hit by an invader", true, {}, false, true}, {"the invader", false, true, false, true},
                        {"a player hit by the invader", true, false, false, true}, {"a squad mate", false, false, false, false}, {"an alien hit before", false, {}, true, false}};
    for (const Hit& hit : hits)
        if (AsksHitPerks(run, site, hit.shooter, hit.target, hit.before) != hit.asks) return build + ": " + (hit.asks ? "no hit perks for " : "the hit perks for ") + hit.what;
    return {};
}
std::string HitPerksAreForEnemies() {
    for (size_t b = 0; b < std::size(Builds); ++b)
        if (std::string seen = HitPerksIn(Builds[b], Runner{Fixed(Builds[b])}, Hits[b]); !seen.empty()) return seen;
    return {};
}

struct TeleportSite {
    uint32_t start, gone;
};
constexpr TeleportSite Teleports[] = {{0x70d974, 0x70d983}, {0x72107c, 0x72108b}, {0x59056e, 0x59057d}};

/// How many frames at 60 a second a teleporting enemy can still be seen and hit.
int FramesBeforeTeleport(Runner& run, const TeleportSite& site) {
    for (int frame = 0; frame < 120; ++frame) {
        run.natives["time_in_state"] = [frame](Runner& r) { r.Push(frame / 60.0); };
        run.stack.clear();
        if (run.Run({site.start, {site.gone}}) == site.gone) return frame;
    }
    return -1;
}
std::string TeleportsLeaveTime() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        Runner run{Fixed(Builds[b])};
        if (const int frames = FramesBeforeTeleport(run, Teleports[b]); frames != 31) return std::string{Builds[b]} + ": gone after " + std::to_string(frames) + " frames";
    }
    return {};
}

std::string FixesAreWholeOrNotAtAll() {
    for (const char* build : Builds) {
        std::vector<uint8_t> block = Original(build);
        const size_t size = block.size();
        block.resize(size + build_parity_script_extra());
        const uint32_t code = Get32(&block[0x14]);
        size_t count = 0, own = 0;
        const ParityEdit* edits = build_parity_script_edits(build, PARITY_OFFICIAL_FIXES, &count);
        for (size_t i = 0; i < count; ++i) own += std::strlen(edits[i].before) / 2;
        const std::vector<uint8_t> before = block;
        const auto refused = [&](const char* as) {
            const char* why = nullptr;
            return build_parity_script_patch(block.data(), size, block.size(), as, PARITY_OFFICIAL_FIXES, &why) == 0 && why;
        };
        for (const char* as : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00", "CUSA00062-1.04", ""})
            if (as != std::string{build} && (!refused(as) || block != before)) return std::string{build} + " is patched as '" + as + "'";
        for (size_t i = 0; i < count; ++i) {
            uint8_t& other = block[code + edits[i].at + 4];
            other ^= 0x10;
            const bool no = refused(build);
            other ^= 0x10;
            if (!no || block != before) return std::string{build} + ": written although other code is at '" + edits[i].name + "'";
        }
        const std::vector<uint8_t> fixed = Fixed(build);
        size_t changed = 0;
        for (size_t i = 0; i < size; ++i) changed += fixed[i] != block[i];
        if (changed > own || (count == 0 && fixed != Original(build))) return std::string{build} + ": " + std::to_string(changed) + " bytes changed";
    }
    return {};
}

/// The constant `pick 1; set name` stores: 0 off, 1 on, -1 where the build has no such setting.
int SettingOf(const std::vector<uint8_t>& block, uint32_t name) {
    const uint32_t code = Get32(&block[0x14]), size = Get32(&block[0x18]);
    int found = -1;
    for (uint32_t at = 3; at + 5 <= size; ++at) {
        const uint8_t* op = &block[code + at];
        if (*op != 0x14 || Get32(op + 1) != name || op[-2] != 0x0b || op[-1] != 0x01) continue;
        if (found != -1) return 100; // more than one
        found = op[-3] == 0x03 ? 0 : op[-3] == 0x04 ? 1 : 100;
    }
    return found;
}

/// The script patches a game start asks for (src/loader.c), on the installed stream.dat of each build.
std::string GameStartIn(const std::string& build, size_t b, bool online) {
    constexpr uint32_t kLeague = 0x59895bdd;
    int wanted = ALN_SCRIPT_EXIT_GAME | ALN_SCRIPT_ONLINE_STATUS | ALN_SCRIPT_STORE_SHORTCUT | ALN_SCRIPT_UNX_EVENT | ALN_SCRIPT_AIM | ALN_SCRIPT_OFFICIAL_FIXES |
                 ALN_SCRIPT_DIFFICULTIES | ALN_SCRIPT_STATUS;
    if (online) wanted |= ALN_SCRIPT_ROOM_LEAVE | ALN_SCRIPT_STALE_MISSIONS | ALN_SCRIPT_LEAGUE_ROW | ALN_SCRIPT_LEAGUES | ALN_SCRIPT_SQUADS;
    const std::string where = build + (online ? " with Online Play: " : " without Online Play: ");
    AlnScriptPatches done;
    StartGame(build, wanted, done);
    if (g_overlay.empty()) return where + "nothing is laid over the scripts: " + done.official_fixes;
    const int own = b == 2 ? -1 : 0;
    if (const int league = SettingOf(g_overlay, kLeague); league != (online && b < 2 ? 1 : own)) return where + "the league setting is " + std::to_string(league);
    Runner run{g_overlay};
    for (const Fix& fix : Fixes)
        if (ValueOf(run, fix, fix.at[b]) != fix.fixed) return where + fix.name + " is not that of 1.06";
    if (((done.applied & ALN_SCRIPT_LEAGUES) != 0) != online || !(done.applied & ALN_SCRIPT_OFFICIAL_FIXES)) return where + "the log says something else";
    if (!(done.applied & ALN_SCRIPT_DIFFICULTIES)) return where + "the difficulty levels are left out";
    if (!(done.applied & ALN_SCRIPT_STATUS)) return where + "the counters of the status page are left out";
    if (((done.applied & ALN_SCRIPT_SQUADS) != 0) != online) return where + "the squads of the BATTLES screen are " + (online ? "left out" : "there");
    return {};
}
std::string GameStartCompletesTheBuild() {
    // The counter-proofs of this one leave a part out or in; none of them depends on the size.
    const QuickPacking quick{g_active_mutant.load() != nullptr};
    for (size_t b = 0; b < std::size(Builds); ++b)
        for (const bool online : {true, false})
            if (std::string seen = GameStartIn(Builds[b], b, online); !seen.empty()) return seen;
    return {};
}

/// The lobby hears what the scripts of this very start have: a game that lacks a part of the changes never meets a whole one.
std::string ProtocolFollowsTheScripts() {
    struct Start {
        int wanted;
        bool refused;
        int protocol[3];
        const char* what;
    };
    constexpr Start starts[] = {{ALN_SCRIPT_OFFICIAL_FIXES | ALN_SCRIPT_DIFFICULTIES, false, {2, 2, 1}, "a whole game"},
                                {ALN_SCRIPT_OFFICIAL_FIXES, false, {3, 3, 1}, "a game with three levels"},
                                {ALN_SCRIPT_DIFFICULTIES, false, {4, 4, 1}, "a game without the corrections"},
                                {ALN_SCRIPT_OFFICIAL_FIXES | ALN_SCRIPT_DIFFICULTIES | ALN_SCRIPT_STATUS | ALN_SCRIPT_SQUADS, false, {2, 2, 1}, "a whole game with its screens"},
                                {ALN_SCRIPT_STATUS | ALN_SCRIPT_SQUADS, false, {1, 1, 1}, "a game with the screens only"},
                                {ALN_SCRIPT_OFFICIAL_FIXES | ALN_SCRIPT_DIFFICULTIES, true, {1, 1, 1}, "a game with the released scripts"}};
    struct Refusal {
        explicit Refusal(bool on) { g_refused = on; }
        ~Refusal() { g_refused = false; }
    };
    const QuickPacking quick;
    for (size_t b = 0; b < std::size(Builds); ++b)
        for (const Start& start : starts) {
            AlnScriptPatches done;
            const Refusal refusal(start.refused);
            StartGame(Builds[b], start.wanted, done);
            if (start.refused && done.applied) return std::string{Builds[b]} + ": refused scripts count as installed";
            const int protocol = aln::net::online_protocol(Builds[b], {(done.applied & ALN_SCRIPT_OFFICIAL_FIXES) != 0, (done.applied & ALN_SCRIPT_DIFFICULTIES) != 0});
            if (protocol != start.protocol[b]) return std::string{Builds[b]} + ": " + start.what + " has protocol " + std::to_string(protocol);
        }
    return {};
}

/// The levels the later updates opened go on with the same curve: the code that gives the XP of a level is the same in the
/// three builds, but for where it jumps to.
std::string LevelsGoOnWithTheSameCurve() {
    constexpr uint32_t starts[] = {0x116867, 0x11e9ba, 0x148271}, kLength = 0x37, kJump = 0x1b;
    std::vector<uint8_t> first;
    for (size_t b = 0; b < std::size(Builds); ++b) {
        const std::vector<uint8_t> block = Fixed(Builds[b]);
        const uint8_t* code = &block[Get32(&block[0x14]) + starts[b]];
        std::vector<uint8_t> curve(code, code + kLength);
        if (curve[0] != 0x06 || curve[1] != 10 || curve[kJump] != 0x1c || curve.back() != 0x1e) return std::string{Builds[b]} + ": the curve is somewhere else";
        const uint32_t to = Get32(&curve[kJump + 1]) - starts[b];
        for (int k = 0; k < 4; ++k) curve[kJump + 1 + k] = uint8_t(to >> (8 * k));
        if (b == 0) first = curve;
        else if (curve != first) return std::string{Builds[b]} + ": another curve";
    }
    return {};
}

// The area circles of 1.00: `int 6` twice and `int 5`, where the later builds start with `int 300`.
std::string CirclesKeepTheirVertices() {
    Runner run{Fixed(Builds[0])};
    size_t count = 0, circles = 0;
    const ParityEdit* edits = build_parity_script_edits(Builds[0], PARITY_OFFICIAL_FIXES, &count);
    for (size_t i = 0; i < count; ++i) {
        if (std::strncmp(edits[i].name, "area circle", 11)) continue;
        ++circles;
        run.stack.clear();
        try {
            run.Run({edits[i].at, {edits[i].at + 6}});
        } catch (const std::exception&) {
            return std::string{edits[i].name} + ": the script does not go on behind the circle";
        }
        const std::vector<double> seen{std::get<double>(run.stack.at(0)), std::get<double>(run.stack.at(1)), std::get<double>(run.stack.at(2))};
        if (run.stack.size() != 3 || seen != std::vector<double>{300, 6, 5})
            return std::string{edits[i].name} + ": the circle has " + std::to_string(int(seen[0])) + " vertices";
    }
    return circles == 41 ? std::string{} : std::to_string(circles) + " circles";
}

/// Whether sharing changed anything but whole copies of a routine, each now a jump to a routine that is the same.
std::string SharedWrong(const std::vector<uint8_t>& before, const std::vector<uint8_t>& after, const char* build, size_t shared) {
    const uint32_t code = Get32(&before[0x14]);
    size_t count = 0, seen = 0;
    const ScriptCopy* copies = script_copies(build, &count);
    std::vector<uint8_t> want = before;
    for (size_t i = 0; i < count; ++i) {
        const ScriptCopy& copy = copies[i];
        if (std::memcmp(&before[code + copy.at], &before[code + copy.same], copy.length)) continue;
        ++seen;
        std::fill_n(&want[code + copy.at], copy.length, uint8_t{0});
        want[code + copy.at] = 0x1b;
        for (int k = 0; k < 4; ++k) want[code + copy.at + 1 + k] = uint8_t(copy.same >> (8 * k));
    }
    for (size_t i = 0; i < want.size(); ++i)
        if (after[i] != want[i]) return "other bytes at " + std::to_string(i);
    // No instruction of the port enters a routine that is gone: its references lie in what it changed or appended.
    const std::vector<uint8_t>& original = Original(build);
    for (size_t at = code; at + 5 <= after.size(); ++at) {
        const bool own = at + 5 > original.size() || std::memcmp(&after[at], &original[at], 5) != 0;
        const uint8_t op = after[at];
        if (!own || (op != 0x1b && op != 0x1c && op != 0x1d && op != 0x1f && op != 0x35)) continue;
        for (size_t i = 0; i < count; ++i)
            if (const uint32_t to = Get32(&after[at + 1]); to > copies[i].at && to < copies[i].at + copies[i].length &&
                                                            after[code + copies[i].at + 5] == 0 && after[code + copies[i].at] == 0x1b &&
                                                            original[code + copies[i].at] != 0x1b)
                return "a jump into the routine that was at " + std::to_string(copies[i].at);
    }
    return seen == shared ? std::string{} : std::to_string(shared) + " copies shared of " + std::to_string(seen);
}

/// The block with every script patch, made once without a counter-proof on and only read after that.
std::vector<uint8_t> WithEveryPatch(const char* build) {
    static std::map<std::string, std::vector<uint8_t>> made;
    if (const auto found = made.find(build); found != made.end()) return found->second;
    std::vector<uint8_t> block = Original(build);
    if (!PatchAll(build, block, true)) return {};
    if (!g_active_mutant.load()) made.emplace(build, block);
    return block;
}

std::string CopiesAreSharedWhole() {
    for (const char* build : Builds) {
        const std::string where = std::string{build} + ": ";
        const std::vector<uint8_t> patched = WithEveryPatch(build);
        if (patched.empty()) return where + "a script patch does not apply";
        // A routine the port changed is no copy any more.
        std::vector<uint8_t> touched = Original(build);
        size_t count = 0;
        const ScriptCopy* copies = script_copies(build, &count);
        if (count < 200) return where + "only " + std::to_string(count) + " copies";
        touched[Get32(&touched[0x14]) + copies[0].at + copies[0].length - 1] ^= 1;
        for (const std::vector<uint8_t>& block : {Original(build), patched, touched}) {
            std::vector<uint8_t> shared = block;
            const char* why = nullptr;
            const size_t number = script_copies_share(shared.data(), shared.size(), build, &why);
            if (std::string wrong = SharedWrong(block, shared, build, number); !wrong.empty()) return where + wrong;
            std::vector<uint8_t> again = shared;
            if (script_copies_share(again.data(), again.size(), build, &why) != 0 || again != shared) return where + "shared twice";
        }
        for (const char* as : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00", "CUSA00062-1.04", ""}) {
            if (as == std::string{build}) continue;
            std::vector<uint8_t> other = Original(build);
            const char* why = nullptr;
            if (script_copies_share(other.data(), other.size(), as, &why) || !why || other != Original(build)) return where + "shared as '" + as + "'";
        }
    }
    return {};
}

/// The port traps some of the game's instructions after its loader ran; one in a shared routine would never be reached.
std::string HooksKeepTheirCode() {
    for (const char* build : Builds) {
        const ScriptBuild* script = script_hook_build(build);
        const unsigned every = script_build_cheats(script) | script_build_aim(script) | script_build_mission(script) | script_build_invasion(script) |
                               script_build_hosting(script) | script_build_unx_diag(script);
        std::vector<uint8_t> block = Original(build);
        const char* why = nullptr;
        if (script_sites_verify(block.data(), block.size(), script, every, &why) != every) return std::string{build} + ": before sharing: " + why;
        const size_t code = Get32(&block[0x14]);
        if (!script_copies_share(block.data(), block.size(), build, &why)) return std::string{build} + ": nothing is shared: " + why;
        size_t count = 0;
        const ScriptCopy* copies = script_copies(build, &count);
        // One-byte instructions, so that the check of the sites can still walk over what is gone.
        for (size_t i = 0; i < count; ++i) std::fill_n(&block[code + copies[i].at + 5], copies[i].length - 5, uint8_t{0x13});
        if (script_sites_verify(block.data(), block.size(), script, every, &why) != every) return std::string{build} + ": a hook is gone: " + why;
    }
    return {};
}

/// The patched scripts only fit packed by zlib itself: the Linux program must not take the system's, which may be zlib-ng.
std::string ZlibIsThePrograms() {
    if (std::strcmp(zlibVersion(), ZLIB_VERSION) != 0) return std::string{"built for zlib "} + ZLIB_VERSION + ", runs with " + zlibVersion();
    if (std::strstr(zlibVersion(), "ng")) return std::string{"another deflate packs the scripts: "} + zlibVersion();
#ifdef __linux__
    const uintptr_t at = reinterpret_cast<uintptr_t>(zlibVersion());
    std::ifstream maps("/proc/self/maps");
    for (std::string line; std::getline(maps, line);) {
        unsigned long long from = 0, to = 0;
        if (std::sscanf(line.c_str(), "%llx-%llx", &from, &to) != 2 || at < from || at >= to) continue;
        return line.find("/aln-build-parity-tests") != std::string::npos ? "" : "zlib comes from " + line.substr(line.find_last_of(' ') + 1);
    }
    return "zlib is nowhere";
#else
    return {};
#endif
}

/// A game start with every patch, in the room the block has and in a room made to the byte.
std::string EverythingFitsTheBlock() {
    constexpr int kAll = ALN_SCRIPT_EXIT_GAME | ALN_SCRIPT_ONLINE_STATUS | ALN_SCRIPT_STORE_SHORTCUT | ALN_SCRIPT_UNX_EVENT | ALN_SCRIPT_AIM |
                         ALN_SCRIPT_OFFICIAL_FIXES | ALN_SCRIPT_ROOM_LEAVE | ALN_SCRIPT_STALE_MISSIONS | ALN_SCRIPT_LEAGUE_ROW | ALN_SCRIPT_LEAGUES |
                         ALN_SCRIPT_CHEATS | ALN_SCRIPT_ULTRAWIDE | ALN_SCRIPT_UNX_ASSIGNMENTS | ALN_SCRIPT_INVASION | ALN_SCRIPT_HOSTING |
                         ALN_SCRIPT_DIFFICULTIES | ALN_SCRIPT_STATUS | ALN_SCRIPT_SQUADS;
    const auto start = [](const char* build, int64_t spare) {
        AlnScriptPatches done;
        g_spare = spare;
        StartGame(build, kAll, done);
        g_spare = 1 << 20;
        return std::string{done.official_fixes};
    };
    for (const char* build : Builds) {
        const std::string why = start(build, 1 << 20);
        if (g_overlay.empty()) return std::string{build} + ": nothing is laid over the scripts: " + why;
        if (!MutantOn("one-byte-over-the-block"))
            std::printf("%s: %zu of %llu bytes used, %lld free\n", build, g_packed, static_cast<unsigned long long>(g_capacity),
                        static_cast<long long>(g_capacity) - static_cast<long long>(g_packed));
        if (g_packed > g_capacity) return std::string{build} + ": more than the block holds";
    }
    start(Builds[0], 0);
    if (g_overlay.empty()) return "refused although it fits to the byte";
    if (const std::string why = start(Builds[0], -1); !g_overlay.empty() || why.find("does not fit") == std::string::npos) return "written one byte over the block";
    return {};
}

struct Property {
    const char* name;
    std::string (*check)();
};
/// What the launcher's Hosting Preferences set reaches the message of a squad made on the BATTLES screen, the port's own in 1.00.
std::string PreferencesReachEverySquad() {
    const std::string windows[] = {{"\x0b\0\x12\x62\xac\x39\x2e\x0b\2", 9}, {"\x0b\0\x12\xa3\x3c\x7e\xc9\x0b\2", 9}, {"\x0b\0\x12\xf9\x8e\x98\x32\x0b\2", 9}};
    const QuickPacking quick;
    for (const char* build : Builds)
        for (const bool squads : {false, true}) {
            AlnScriptPatches done;
            StartGame(build, ALN_SCRIPT_HOSTING | (squads ? ALN_SCRIPT_SQUADS : 0), done);
            const unsigned stores = script_traps_of(SCRIPT_HOSTING_BIT, nullptr), known = build == Builds[0] && !squads ? 8 : 11;
            script_traps_reset();
            if (stores != known) return std::string{build} + ": the preferences reach " + std::to_string(stores) + " of " + std::to_string(known) + " stores: " + done.hosting;
            if (build != Builds[0] || !squads) continue;
            const std::string code(g_overlay.begin(), g_overlay.end());
            for (const std::string& window : windows)
                if (code.find(window + char(SCRIPT_TRAP_OPCODE)) == std::string::npos) return std::string{build} + ": a store of the squad message is not marked";
        }
    return {};
}

/// Without the interpreter hook nothing in the scripts asks for it; with it every trap of the start is there.
std::string TrapsNeedTheirHook() {
    const QuickPacking quick;
    for (const char* build : Builds)
        for (const int online : {0, 1})
            for (const int hosting : {0, 1})
                for (const int hooked : {0, 1}) {
                    int traps = aln_script_traps_wanted(hooked, online, hosting);
                    if (MutantOn("aim-trap-without-the-hook")) traps |= ALN_SCRIPT_AIM;
                    AlnScriptPatches done;
                    script_traps_reset();
                    StartGame(build, ALN_SCRIPT_STORE_SHORTCUT | ALN_SCRIPT_OFFICIAL_FIXES | traps, done);
                    const unsigned trapped = script_traps_of(~0u, nullptr);
                    script_traps_reset();
                    const int expected = !hooked ? 0 : ALN_SCRIPT_AIM | (!online ? ALN_SCRIPT_CHEATS : ALN_SCRIPT_INVASION | ALN_SCRIPT_MISSION | (hosting ? ALN_SCRIPT_HOSTING : 0));
                    constexpr int every = ALN_SCRIPT_AIM | ALN_SCRIPT_CHEATS | ALN_SCRIPT_INVASION | ALN_SCRIPT_MISSION | ALN_SCRIPT_HOSTING;
                    const std::string where = std::string{build} + (hooked ? " with" : " without") + " the interpreter hook: ";
                    if ((trapped != 0) != (hooked != 0)) return where + std::to_string(trapped) + " traps";
                    if ((done.applied & every) != expected) return where + "the traps are " + std::to_string(done.applied & every) + ", not " + std::to_string(expected);
                }
    return {};
}

/// Other code at one place of a group keeps that whole group out, and no other one.
std::string GroupsStandAlone() {
    for (const char* build : {Builds[0], Builds[1]})
        for (int broken = 0; broken < PARITY_GROUPS; ++broken) {
            size_t count = 0;
            const ParityEdit* edits = build_parity_script_edits(build, ParityGroup(broken), &count);
            if (!count) continue;
            const ParityEdit last = edits[count - 1];
            std::vector<uint8_t> block;
            if (!LoadBlock(build, block)) return std::string{"no script block of "} + build + " in game/prepared";
            const size_t original = block.size(), code = Get32(&block[0x14]);
            block[code + last.at] ^= 0x40;
            const std::vector<uint8_t> before = block;
            size_t size = original, expected = original;
            block.resize(original + PARITY_GROUPS * build_parity_script_extra());
            for (int group = 0; group < PARITY_GROUPS; ++group) {
                const char* why = "";
                const std::string where = std::string{build} + ", group " + std::to_string(broken) + " broken: group " + std::to_string(group);
                const size_t patched = build_parity_script_patch(block.data(), size, block.size(), build, ParityGroup(group), &why);
                if ((patched != 0) != (group != broken)) return where + (patched ? " goes in over other code" : std::string{" is kept out: "} + why);
                if (group == broken && std::string{why} != last.name) return where + " gives the reason " + why;
                if (patched) size = patched;
                edits = build_parity_script_edits(build, ParityGroup(group), &count);
                for (size_t i = 0; i < count; ++i) {
                    if (group == broken && !std::equal(&block[code + edits[i].at], &block[code + edits[i].at] + 5, &before[code + edits[i].at])) return where + " is written in part: " + edits[i].name;
                    if (group != broken && edits[i].appended) expected += std::strlen(edits[i].appended) / 2;
                }
            }
            if (size != expected) return std::string{build} + ": the block has another size";
        }
    return {};
}

/// The instruction of each of these natives in the game's executable: its registration first gives the native a number, by a
/// call of the function below, and then its function, which only returns, and its name.
std::string NativesHaveTheirNumbers() {
    constexpr uint8_t kSetNumber[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0xc6, 0x43, 0x48, 0x01, 0x89, 0x73, 0x4c};
    constexpr size_t kReach = 0x400000, kCount = 45;
    for (const char* build : Builds) {
        std::ifstream file(std::string{ALN_SOURCE_DIR} + "/game/prepared/" + build + "/eboot.bin", std::ios::binary | std::ios::ate);
        if (!file) return std::string{build} + ": no eboot.bin in game/prepared";
        std::vector<uint8_t> image(size_t(file.tellg()));
        file.seekg(0);
        file.read(reinterpret_cast<char*>(image.data()), std::streamsize(image.size()));
        const auto start = std::search(image.begin(), image.end(), std::begin(kSetNumber), std::end(kSetNumber));
        const size_t set = size_t(start - image.begin());
        if (start == image.end() || image.size() - set < kReach + 0x300) return std::string{build} + ": the natives' numbers are given somewhere else";
        const auto target = [&image](size_t displacement) { return displacement + 4 + size_t(int64_t(int32_t(Get32(&image.at(displacement))))); };
        const auto is = [&image](size_t at, std::initializer_list<uint8_t> bytes) { return std::equal(bytes.begin(), bytes.end(), image.begin() + std::ptrdiff_t(at)); };
        std::set<uint32_t> found;
        for (size_t call = set; call < set + kReach; ++call) {
            if (image[call] != 0xe8 || target(call + 1) != set) continue;
            size_t number = call - 5, native = call;
            while (number > call - 24 && image[number] != 0xbe) --number;
            while (native < call + 0x200 && !(is(native, {0x48, 0x8d, 0x35}) && is(native + 7, {0x48, 0x8d, 0x0d}) && is(native + 14, {0x48, 0x89, 0xda, 0xe8}))) ++native;
            const uint32_t instruction = Get32(&image[number + 1]);
            const std::string name = reinterpret_cast<const char*>(&image.at(target(native + 10)));
            const char* known = instruction < 0x100 ? build_parity_numbered_native(uint8_t(instruction)) : nullptr;
            if (!known || name != known) return std::string{build} + ": instruction " + std::to_string(instruction) + " is " + name + ", not " + (known ? known : "unknown");
            if (image.at(target(native + 3)) != 0xc3) return std::string{build} + ": the function of " + name + " does something";
            found.insert(instruction);
        }
        if (found.size() != kCount) return std::string{build} + ": " + std::to_string(found.size()) + " natives have a number";
        // The same by the block's own list of natives, which its calls name them by.
        const std::vector<uint8_t>& block = Original(build);
        const Runner run{block};
        size_t listed = 0;
        for (uint32_t native = 0; native < Get32(&block[0x10]); ++native) {
            const uint8_t instruction = build_parity_native_instruction(block.data(), block.size(), native);
            if (!instruction) continue;
            const uint8_t* entry = &block[Get32(&block[0x0c]) + 4 * native];
            const std::string name = run.Text(entry[0] | uint32_t(entry[1]) << 8);
            const char* known = build_parity_numbered_native(instruction);
            if (!known || name != known) return std::string{build} + ": " + name + " gets the instruction of " + (known ? known : "nothing");
            ++listed;
        }
        if (!listed) return std::string{build} + ": no native of the scripts has a number";
    }
    return {};
}

/// Where the game's loader numbers a call: it walks the declared code once, from its start, by the length of each instruction.
std::set<uint32_t> CallsNumberedIn(const std::vector<uint8_t>& block) {
    const uint32_t code = Get32(&block[0x14]), size = Get32(&block[0x18]);
    const uint8_t* lengths = script_loader_lengths();
    std::set<uint32_t> calls;
    for (uint32_t at = 0; at + 3 <= size; at += block[code + at] < 0x40 ? lengths[block[code + at]] : 1)
        if (block[code + at] == SCRIPT_LOADER_NATIVE_CALL && build_parity_native_instruction(block.data(), block.size(), block[code + at + 1] | uint32_t(block[code + at + 2]) << 8)) calls.insert(at);
    return calls;
}
/// A native with a number works by its instruction only. The loader writes it inside the declared code; the port has to in
/// what it appends, and must not move the loader's walk elsewhere.
std::string NewCodeCallsWorkingNatives() {
    for (const char* build : Builds) {
        std::vector<uint8_t> block = Original(build);
        const uint32_t code = Get32(&block[0x14]);
        size_t size = block.size(), numbered = 0;
        block.resize(size + PARITY_GROUPS * build_parity_script_extra());
        std::vector<std::pair<uint32_t, uint32_t>> replaced;
        for (int group = 0; group < PARITY_GROUPS; ++group) {
            const char* why = "";
            size = build_parity_script_patch(block.data(), size, block.size(), build, ParityGroup(group), &why);
            if (!size) return std::string{build} + ": " + why;
        }
        block.resize(size);
        for (int group = 0; group < PARITY_GROUPS; ++group) {
            size_t count = 0;
            const ParityEdit* edits = build_parity_script_edits(build, ParityGroup(group), &count);
            for (size_t i = 0; i < count; ++i) {
                replaced.emplace_back(edits[i].at, edits[i].at + uint32_t(std::strlen(edits[i].before) / 2));
                if (!edits[i].appended) continue;
                const std::string where = std::string{build} + ": '" + edits[i].name + "' ";
                size_t at = code + Get32(&block[code + edits[i].at + 1]);
                const size_t end = at + std::strlen(edits[i].appended) / 2;
                while (at < end) {
                    const uint8_t op = block.at(at);
                    if (op == SCRIPT_LOADER_NATIVE_CALL) {
                        const uint8_t instruction = build_parity_native_instruction(block.data(), block.size(), block.at(at + 1) | uint32_t(block.at(at + 2)) << 8);
                        if (instruction) return where + "calls the empty function of " + build_parity_numbered_native(instruction);
                    }
                    numbered += build_parity_numbered_native(op) != nullptr;
                    at += op < 0x40 ? script_loader_lengths()[op] : 1;
                }
                if (at != end) return where + "ends inside an instruction";
            }
        }
        if ((numbered != 0) != (build != Builds[2])) return std::string{build} + ": " + std::to_string(numbered) + " natives are called by their number";
        const std::set<uint32_t> before = CallsNumberedIn(Original(build)), after = CallsNumberedIn(block);
        std::vector<uint32_t> moved;
        std::ranges::set_symmetric_difference(before, after, std::back_inserter(moved));
        for (const uint32_t at : moved)
            if (std::ranges::none_of(replaced, [at](const auto& range) { return at >= range.first && at < range.second; })) return std::string{build} + ": the loader misses the call at " + std::to_string(at);
    }
    return {};
}

std::string PackingsAreReusedExactly() {
    std::vector<unsigned char> first(1 << 16);
    for (size_t i = 0; i < first.size(); ++i) first[i] = uint8_t((i * i >> 7) ^ i);
    PackingMemo memo;
    std::vector<unsigned char> out;
    if (memo.Find(first, out)) return "an empty memo has a packing";
    const std::vector<unsigned char> packed = Packed(first, 9), elsewhere = first;
    memo.Keep(first, packed);
    if (!memo.Find(elsewhere, out) || out != packed) return "the same content at another place is packed again";
    for (const size_t at : {size_t{0}, first.size() / 2, first.size() - 1}) {
        std::vector<unsigned char> other = elsewhere;
        other[at] ^= 1;
        if (memo.Find(other, out)) return "content with another byte at " + std::to_string(at) + " gets the packing";
    }
    if (memo.Find({elsewhere.begin(), elsewhere.end() - 1}, out)) return "shorter content gets the packing";
    first[100] ^= 1;
    if (memo.Find(first, out)) return "a buffer changed after it was kept gets its old packing";
    for (size_t i = 0; i < PackingMemo::kMost + 4; ++i) {
        std::vector<unsigned char> other = elsewhere;
        other[1] = uint8_t(i), other[2] = 0x5a;
        memo.Keep(other, Packed(other, 1));
    }
    if (memo.Size() > PackingMemo::kMost) return "the memo keeps " + std::to_string(memo.Size()) + " packings";
    if (!memo.Find(elsewhere, out) || out != packed) return "the first packing is lost";
    return {};
}

/// The same game start packed for real and fast: what it applies, says and lays over is the same.
std::string QuickPackingChangesNothing() {
    constexpr int kWanted = ALN_SCRIPT_OFFICIAL_FIXES | ALN_SCRIPT_DIFFICULTIES | ALN_SCRIPT_STATUS | ALN_SCRIPT_SQUADS | ALN_SCRIPT_HOSTING;
    const auto laid = [](bool quick) {
        const QuickPacking packing{quick};
        AlnScriptPatches done;
        StartGame(Builds[0], kWanted, done);
        std::string said = std::to_string(done.applied);
        for (const char* detail : {done.official_fixes, done.difficulties, done.status, done.squads, done.hosting}) said += std::string{"|"} + detail;
        // A start shares copies only when it needs the room; shared in both, the blocks compare.
        std::vector<uint8_t> block = g_overlay;
        const char* why = "";
        if (!block.empty()) script_copies_share(block.data(), block.size(), Builds[0], &why);
        return std::pair{said, block};
    };
    const auto real = laid(false);
    const size_t kept = g_memo.Size();
    const auto quick = laid(true);
    if (g_memo.Size() != kept) return "a quick packing is kept for a later real one";
    if (real.second.empty()) return "nothing is laid over the scripts";
    if (quick.first != real.first) return "the quick packing says " + quick.first + ", the real one " + real.first;
    if (quick.second != real.second) return "the quick packing lays other scripts";
    return {};
}

constexpr Property Properties[] = {
    {"the official values of the later updates hold in every build", ValuesAreThoseOf106},
    {"the trophy for a mission without a shot needs a played mission", TrophyNeedsAMission},
    {"only the known code of the build itself is changed, whole or not at all", FixesAreWholeOrNotAtAll},
    {"the perks for a hit enemy are not for a squad mate", HitPerksAreForEnemies},
    {"a game start opens the leagues with Online Play and always gives the fixes", GameStartCompletesTheBuild},
    {"a teleporting enemy can be hit for half a second", TeleportsLeaveTime},
    {"an area circle keeps 300 vertices", CirclesKeepTheirVertices},
    {"a shared routine is whole, the same and entered only at its start", CopiesAreSharedWhole},
    {"every patch together fits the block of each build", EverythingFitsTheBlock},
    {"the levels of the later updates need the XP of the same curve", LevelsGoOnWithTheSameCurve},
    {"no hook of the port lies in a shared routine", HooksKeepTheirCode},
    {"the online protocol tells what the scripts of this start have", ProtocolFollowsTheScripts},
    {"a group with other code at one place stays out alone", GroupsStandAlone},
    {"the hosting preferences reach a squad made on the BATTLES screen", PreferencesReachEverySquad},
    {"no script asks for the interpreter hook without it", TrapsNeedTheirHook},
    {"the natives with a number have the one of the executable", NativesHaveTheirNumbers},
    {"the code of the port calls natives that work", NewCodeCallsWorkingNatives},
    {"a packing is reused only for the very same content", PackingsAreReusedExactly},
    {"a quick packing changes nothing a check reads", QuickPackingChangesNothing},
    {"the program packs with a zlib of its own", ZlibIsThePrograms},
};

struct Proof {
    const char* mutant;
    const char* symptom;
    std::string (*check)();
};
constexpr Proof Proofs[] = {
    {"aim-trap-without-the-hook", "CUSA00062-1.00 without the interpreter hook: ", TrapsNeedTheirHook},
    {"squads-without-the-preferences", "CUSA00062-1.00: the preferences reach 8 of 11 stores", PreferencesReachEverySquad},
    {"without-alien_core_props.collect_distance", "alien_core_props.collect_distance is 1.5", ValuesAreThoseOf106},
    {"without-key_props.collect_distance", "key_props.collect_distance is 1.5", ValuesAreThoseOf106},
    {"without-weapon_collectible_props.suck_distance", "weapon_collectible_props.suck_distance is 1.5", ValuesAreThoseOf106},
    {"without-hazard_mortar_flower_props.mortar_predict_mult_max", "mortar_predict_mult_max is 0.3", ValuesAreThoseOf106},
    {"without-leaper_phasing_props.jump_attack_speed", "jump_attack_speed is 0.85", ValuesAreThoseOf106},
    {"without-health_regen_props.poison_cone_slowdown_multiplier", "poison_cone_slowdown_multiplier is 0.7", ValuesAreThoseOf106},
    {"without-Sniper-Shooter-ranged_attack_interval_min", "ranged_attack_interval_min is 2.0", ValuesAreThoseOf106},
    {"without-flamethrower_spawn_args.proximity_detection_radius_2d", "proximity_detection_radius_2d is 1.0", ValuesAreThoseOf106},
    {"without-Blob-aim_assist_radius", "aim_assist_radius is 0.1", ValuesAreThoseOf106},
    {"without-default_armor_props.paragon_level_cap", "paragon_level_cap is 249", ValuesAreThoseOf106},
    {"CUSA04430-left-as-released", "CUSA04430-1.00: health_regen_props.poison_cone_slowdown_multiplier is 0.7", ValuesAreThoseOf106},
    {"a-value-of-another-build", "alien_core_props.collect_distance is 5.0", ValuesAreThoseOf106},
    {"without-no-shots-trophy-needs-a-played-mission", "the trophy for 0 seconds", TrophyNeedsAMission},
    {"trophy-never", "no trophy for 6 seconds", TrophyNeedsAMission},
    {"trophy-for-squads-too", "the trophy for 6 seconds, 0 shots, 2 players", TrophyNeedsAMission},
    {"trophy-after-a-longer-mission", "no trophy for 6 seconds", TrophyNeedsAMission},
    {"without-hit-perks-are-for-enemies", "the hit perks for a squad mate", HitPerksAreForEnemies},
    {"hit-perks-never", "no hit perks for an alien", HitPerksAreForEnemies},
    {"hit-perks-at-every-hit", "the hit perks for an alien hit before", HitPerksAreForEnemies},
    {"code-not-checked", "written although other code is at", FixesAreWholeOrNotAtAll},
    {"every-build-is-1-00", "is patched as 'CUSA00062-1.04'", FixesAreWholeOrNotAtAll},
    {"half-applied", "written although other code is at", FixesAreWholeOrNotAtAll},
    {"without-teleport-wait", "CUSA00062-1.00: gone after 13 frames", TeleportsLeaveTime},
    {"leagues-left-out-at-start", "with Online Play: the league setting is 0", GameStartCompletesTheBuild},
    {"leagues-without-online-play", "without Online Play: the league setting is 1", GameStartCompletesTheBuild},
    {"without-the-area-circles", "the circle has 6 vertices", CirclesKeepTheirVertices},
    {"circles-return-beside", "the script does not go on behind the circle", CirclesKeepTheirVertices},
    {"shared-without-comparing", "shared twice", CopiesAreSharedWhole},
    {"shared-jump-beside-the-routine", "other bytes at", CopiesAreSharedWhole},
    {"shared-one-byte-too-long", "other bytes at", CopiesAreSharedWhole},
    {"copies-of-any-build", "shared as 'CUSA00062-1.04'", CopiesAreSharedWhole},
    {"copies-not-shared", "nothing is laid over the scripts: the patched bytecode does not fit its block", EverythingFitsTheBlock},
    {"one-byte-over-the-block", "written one byte over the block", EverythingFitsTheBlock},
    {"fixes-left-out-at-start", "collect_distance is not that of 1.06", GameStartCompletesTheBuild},
    {"difficulties-left-out-at-start", "the difficulty levels are left out", GameStartCompletesTheBuild},
    {"protocol-of-a-whole-game", "a game with three levels has protocol 2", ProtocolFollowsTheScripts},
    {"protocol-of-a-released-port", "a game with three levels has protocol 1", ProtocolFollowsTheScripts},
    {"hook-in-a-shared-routine", "CUSA00062-1.00: a hook is gone", HooksKeepTheirCode},
    {"status-left-out-at-start", "the counters of the status page are left out", GameStartCompletesTheBuild},
    {"squads-left-out-at-start", "the squads of the BATTLES screen are left out", GameStartCompletesTheBuild},
    {"group-checked-at-its-start-only", "goes in over other code", GroupsStandAlone},
    {"calls-without-their-number", "CUSA00062-1.00: 'league XP multiplier' calls the empty function of", NewCodeCallsWorkingNatives},
    {"calls-with-the-number-beside", " gets the instruction of ", NativesHaveTheirNumbers},
    {"packing-reused-by-size", "content with another byte at 0 gets the packing", PackingsAreReusedExactly},
    {"packing-kept-without-bound", "the memo keeps", PackingsAreReusedExactly},
    {"quick-packing-of-other-content", "the quick packing lays other scripts", QuickPackingChangesNothing},
};

void TestProperties() {
    std::string seen[std::size(Properties)];
    double ms[std::size(Properties)] = {};
    const auto timed = [&ms](size_t property) {
        const auto start = std::chrono::steady_clock::now();
        std::string wrong = Properties[property].check();
        ms[property] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return wrong;
    };
    for (size_t i = 0; i < std::size(Properties); ++i) seen[i] = CheckProperty(Properties[i].name, [&] { return timed(i); });
    const auto proofs = Clock::now();
    for (const Proof& proof : Proofs) {
        const size_t property = size_t(std::ranges::find(Properties, proof.check, &Property::check) - std::begin(Properties));
        CheckMutant({proof.mutant, Properties[property].name, proof.symptom}, seen[property], [&] {
            const ActiveMutant on(proof.mutant);
            return timed(property);
        });
    }
    std::printf("counter-proofs: %.1f s\n", Seconds(proofs));
    for (size_t i = 0; i < std::size(Properties); ++i)
        if (ms[i] >= 1000) std::printf("%.1f s with its counter-proofs: %s\n", ms[i] / 1000, Properties[i].name);
    std::printf("game starts: %zu in %.1f s; packings: %zu real (%.1f s, %zu MB), %zu reused, %zu quick (%.1f s), %zu kept\n", g_cost.starts, g_cost.starting,
                g_cost.packed, g_cost.packing, g_cost.bytes >> 20, g_cost.reused, g_cost.quick, g_cost.quick_packing, g_memo.Size());
}

// What each fix replaces, in the game's own scripts.
void TestReleasedValues() {
    for (size_t b = 0; b < std::size(Builds); ++b) {
        const CheckedInput input(Builds[b]);
        Runner run{Original(Builds[b])};
        for (const Fix& fix : Fixes) {
            const float value = ValueOf(run, fix, fix.at[b]);
            CHECK_SEEN(value == fix.released[b], std::string{fix.name} + " is " + std::to_string(value));
        }
        if (b < 2) CHECK_SEEN(GivesTrophy(run, Trophies[b], 1, 0, 1) == (b == 0), "the trophy for a mission of one second");
        CHECK_SEEN(FramesBeforeTeleport(run, Teleports[b]) == (b == 0 ? 13 : 31), std::to_string(FramesBeforeTeleport(run, Teleports[b])) + " frames");
        const std::string perks = HitPerksIn(Builds[b], Runner{Original(Builds[b])}, Hits[b]);
        CHECK_SEEN(perks == (b == 0 ? "CUSA00062-1.00: the hit perks for a squad mate" : ""), perks);
    }
}

std::vector<int> DifficultiesOf(const std::vector<uint8_t>& block, uint32_t from, uint32_t to) {
    const uint32_t code = Get32(&block[0x14]);
    std::vector<int> deltas;
    for (uint32_t at = from; at < to; ++at) {
        const uint8_t* op = &block[code + at];
        if (op[0] == 0x06 && op[2] == 0x0b && op[3] == 0x01 && op[4] == 0x14 && Get32(op + 5) == 0xe16284a0) deltas.push_back(int8_t(op[1]));
    }
    return deltas;
}

// The inventory of docs/BUILD_PARITY.md: what the game itself has in each build, and that the port leaves the rest alone.
void TestInventory() {
    constexpr uint32_t kLeague = 0x59895bdd, kGlobalMissions = 0xfe152b0b, kSuitColors = 0x6650e5aa;
    const uint32_t range[3][2] = {{0x11a46b, 0x11a494}, {0x122824, 0x12284d}, {0x14c5c0, 0x14c690}};
    const std::vector<int> levels[3] = {{0, 2, 4}, {0, 2, 4}, {0, 2, 4, 8, 14, 20}};
    const int settings[3][3] = {{0, 0, -1}, {0, 0, 0}, {-1, -1, -1}};
    for (size_t b = 0; b < std::size(Builds); ++b) {
        const CheckedInput input(Builds[b]);
        const std::vector<uint8_t>& original = Original(Builds[b]);
        std::vector<uint8_t> started = original;
        const auto before = std::chrono::steady_clock::now();
        CHECK(PatchAll(Builds[b], started, true));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count();
        std::printf("%s: %u bytes of code, %u names, %zu bytes added by every script patch together, %.0f ms\n", Builds[b], unsigned(Get32(&original[0x18])),
                    unsigned(Get32(&original[0x24])), started.size() - original.size(), ms);
        CHECK_SEEN(started.size() - original.size() < 12288, "the patches add too much");
        for (const bool port : {false, true}) {
            const std::vector<uint8_t>& block = port ? started : original;
            CHECK_SEEN(SettingOf(block, kLeague) == (port && b < 2 ? 1 : settings[b][0]), std::to_string(SettingOf(block, kLeague)));
            CHECK_SEEN(SettingOf(block, kGlobalMissions) == settings[b][1], std::to_string(SettingOf(block, kGlobalMissions)));
            CHECK_SEEN(SettingOf(block, kSuitColors) == settings[b][2], std::to_string(SettingOf(block, kSuitColors)));
            const std::vector<int> deltas = DifficultiesOf(block, range[b][0], range[b][1]);
            CHECK_SEEN(deltas == levels[b], std::to_string(deltas.size()) + " difficulties");
        }
        const ScriptBuild* script = script_hook_build(Builds[b]);
        CHECK(script_build_cheats(script) == script_build_cheats(script_hook_build(Builds[2])));
        CHECK(script_build_aim(script) != 0 && script_build_mission(script) != 0 && script_build_invasion(script) != 0 && script_build_hosting(script) != 0);
        Runner run{started};
        for (const Fix& fix : Fixes) CHECK_SEEN(ValueOf(run, fix, fix.at[b]) == fix.fixed, fix.name);
        CHECK_SEEN(FramesBeforeTeleport(run, Teleports[b]) == 31, std::to_string(FramesBeforeTeleport(run, Teleports[b])) + " frames");
        CHECK_SEEN(HitPerksIn(Builds[b], Runner{started}, Hits[b]).empty(), "the hit perks for a squad mate");
        if (b < 2) CHECK(!GivesTrophy(run, Trophies[b], 1, 0, 1) && GivesTrophy(run, Trophies[b], 90, 0, 1));
    }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
    std::string broken;
    try {
        const auto since = Clock::now();
        TestReleasedValues();
        TestInventory();
        std::printf("released values and inventory: %.1f s\n", Seconds(since));
        TestProperties();
    } catch (const std::exception& error) {
        broken = error.what();
    }
    CHECK_SEEN(broken.empty(), broken);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
