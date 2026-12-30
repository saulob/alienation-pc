#include "balance_tables.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <zlib.h>

#include "runtime.h"
#include "utf8.h"

namespace {

constexpr uint32_t kFileType = 0x52415744u;    // "DWAR"
constexpr uint32_t kScriptType = 0x53435249u;  // "IRCS"
constexpr uint32_t kUnit = 64;
constexpr uint32_t kPayload = 0x30;
constexpr size_t kFileHeader = 16;
constexpr size_t kFileSizeAt = 8;
constexpr size_t kLevels = 101;

// Levels up to `last`: the number before times `by`, or plus `by` times the number the run starts from.
struct Run {
    size_t last;
    enum { None, Times, Plus } kind;
    double by;
};

// The build's own numbers times `factor` up to level `own`, then the runs.
struct Rule {
    const char *owner;  // null: everyone who has the number
    const char *number;
    double factor;
    size_t own;
    Run runs[5];
    bool whole = false;
};

constexpr size_t kAll = kLevels - 1;
constexpr Run kGrowth = {34, Run::Times, 1.27821}, kLateGrowth = {kAll, Run::Plus, 0.25};

// The alien table names its aliens and their numbers by hash.
constexpr char kXp[] = "1424153446", kHitPoints[] = "329064506", kSlash[] = "2072453775", kRush[] = "3711637901",
               kSmash[] = "534601831", kBulletSpeed[] = "1087158835", kRevengeDamage[] = "3023665505",
               kWeaponDamage[] = "3269631040", kTeleportStart[] = "1423490174", kAttackDamage[] = "2208083885";
constexpr char kBlobRevenge[] = "1092855638", kBlobExploding[] = "2892426001", kBrute1[] = "3129237896",
               kBrute2[] = "320275431", kCreeperMelee[] = "172339742", kSniper[] = "1207810414",
               kArchVile[] = "3003784171", kXenohuman[] = "676763592", kXenohumanProto[] = "1680803519";

constexpr Rule kXpRule = {nullptr, kXp, 1, 30, {{39, Run::Times, 1.2}, {47, Run::Times, 1.1}, {kAll, Run::Times, 1.07}}, true};
constexpr Rule kAliensKr[] = {kXpRule};
constexpr Rule kAliens100[] = {
    kXpRule,
    {kBlobRevenge, kRevengeDamage, 12 / 13.5, kAll, {}},
    {kBlobRevenge, kBulletSpeed, 4.69 / 5.6, kAll, {}},
    {kBlobExploding, kBulletSpeed, 5.46 / 5.6, kAll, {}},
    {kBrute1, kSlash, 40 / 45.0, kAll, {}},
    {kBrute1, kSmash, 40 / 45.0, kAll, {}},
    {kBrute2, kHitPoints, 180 / 138.88, kAll, {}},
    {kBrute2, kSlash, 34 / 36.0, kAll, {}},
    {kBrute2, kRush, 34 / 45.0, kAll, {}},
    {kCreeperMelee, kTeleportStart, 0.6 / 0.25, kAll, {}},
    {kSniper, kWeaponDamage, 27 / 45.0, kAll, {}},
    {kArchVile, kAttackDamage, 69 / 20.7, kAll, {}},
    {kXenohuman, kHitPoints, 1, 0, {{3, Run::Times, 1.25}, {22, Run::Times, 1.27821}, {23, Run::Times, 2.358}, {34, Run::Times, 1.31305}, kLateGrowth}},
    {kXenohumanProto, kHitPoints, 1, 10, {{11, Run::Times, 1.9668}, {34, Run::Times, 1.33071}, kLateGrowth}},
};

#define HEALTH_OF_HAZARDS                                                        \
    {"alien_spawner", "max_health", 1, 3, {kGrowth, kLateGrowth}},               \
    {"damageable_object", "health_multiplier", 1, 3, {kGrowth, kLateGrowth}},    \
    {"exploding_car", "max_health", 1, 3, {kGrowth, kLateGrowth}},               \
    {"exploding_car", "dps_when_smoking", 11.57 / 16.67, 3, {kGrowth, kLateGrowth}}, \
    {"mortar_flower", "health", 1, 3, {kGrowth, kLateGrowth}},                   \
    {"respawn_beacon", "max_health", 30 / 20.83, 3, {kGrowth, kLateGrowth}},     \
    {"shield_generator", "health", 1, 3, {kGrowth, kLateGrowth}},                \
    {"shield_projector", "health", 1, 3, {kGrowth, kLateGrowth}},                \
    {"turret", "health", 1, 3, {kGrowth, kLateGrowth}},                          \
    {"turret_minigun", "health", 1, 3, {kGrowth, kLateGrowth}},                  \
    {"turret_player", "health", 1, 3, {kGrowth, kLateGrowth}}

constexpr Rule kHazardsKr[] = {
    HEALTH_OF_HAZARDS,
    {"mortar_flower_big", "health", 1, 3, {kGrowth, kLateGrowth}},
};
constexpr Rule kHazards100[] = {
    HEALTH_OF_HAZARDS,
    {"massive_horde", "num_waves", 1, 14, {{15, Run::Times, 5 / 4.0}, {kAll, Run::Times, 1}}},
    {"toxic_puddle_spawner", "dps_high", 8 / 160.0, kAll, {}},
    {"mortar_flower", "danger_radius", 13 / 20.0, kAll, {}},
    {"mortar_flower", "mortar_damage", 20 / 16.0, 0, {{1, Run::Times, 1.1}, {34, Run::Times, 1.1158}, kLateGrowth}},
    {"mortar_flower", "mortar_explosion_radius", 2 / 2.2, 0, {{30, Run::Plus, 0.0111}, {kAll, Run::Times, 1.003}}},
    {"mortar_flower", "mortar_fall_time", 1 / 1.75, kAll, {}},
    {"mortar_flower", "mortar_cooldown", 1.5 / 1.87, kAll, {}},
    {"mortar_flower", "poison_dps", 8 / 7.6, kAll, {}},
    {"mortar_flower", "poison_duration", 6 / 5.5, kAll, {}},
};
#undef HEALTH_OF_HAZARDS

enum class Content { Aliens, Hazards, Rooms, Substitutes };

struct Table {
    const char *build;
    Content content;
    uint64_t block;
    uint32_t zsize, dsize, units, crc;
    const Rule *rules;
    size_t count;
};
constexpr Table kTables[] = {
    {"CUSA00062-1.00", Content::Aliens, 0x31927140u, 63987, 616928, 1001, 0x66a88c4bu, kAliens100, std::size(kAliens100)},
    {"CUSA00062-1.00", Content::Hazards, 0x3aa18d00u, 17289, 409724, 271, 0xc0f9d3c4u, kHazards100, std::size(kHazards100)},
    {"CUSA00062-1.00", Content::Rooms, 0x4759cc80u, 1345, 9555, 22, 0xb42dbfd7u, nullptr, 0},
    {"CUSA00062-1.00", Content::Substitutes, 0x3abe4e40u, 1312, 43222, 22, 0x90b17f4fu, nullptr, 0},
    {"CUSA04430-1.00", Content::Aliens, 0x32c3f700u, 67040, 641434, 1049, 0x6cf492d0u, kAliensKr, std::size(kAliensKr)},
    {"CUSA04430-1.00", Content::Hazards, 0x3bcd4380u, 19883, 464030, 312, 0x10da6261u, kHazardsKr, std::size(kHazardsKr)},
    {"CUSA04430-1.00", Content::Rooms, 0x488eb380u, 1345, 9555, 22, 0xb42dbfd7u, nullptr, 0},
};

// One number of a table: where its text stands and what it says.
struct Number {
    size_t at, length;
    double value;
};
using Series = std::map<std::pair<std::string_view, std::string_view>, std::vector<Number>>;

class Reader {
public:
    explicit Reader(std::string_view text) : text_(text) {}

    bool Aliens(Series &out) {
        Need('[');
        do {
            const std::string_view owner = Digits();
            Need(','), Need('[');
            do {
                Need('[');
                do {
                    const std::string_view name = Digits();
                    Need(',');
                    Add(out, owner, name, Digits());
                } while (Take(','));
                Need(']');
            } while (Take(','));
            Need(']');
        } while (Take(','));
        Need(']');
        return Ended();
    }

    bool Hazards(Series &out) {
        Need('{');
        do {
            const std::string_view owner = Quoted();
            Need(':'), Need('{');
            do {
                const std::string_view key = Quoted();
                Need(':');
                if (key == "data") Levels(out, owner);
                else Scalar();
            } while (Take(','));
            Need('}');
        } while (Take(','));
        Need('}');
        return Ended();
    }

private:
    void Levels(Series &out, std::string_view owner) {
        Need('[');
        do {
            Need('[');
            do {
                Need('{');
                std::string_view name, value;
                do {
                    const std::string_view key = Quoted();
                    Need(':');
                    const std::string_view said = Scalar();
                    if (key == "name") name = said;
                    if (key == "v") value = said;
                } while (Take(','));
                Need('}');
                Add(out, owner, name, value);
            } while (Take(','));
            Need(']');
        } while (Take(','));
        Need(']');
    }

    void Space() {
        while (at_ < text_.size() && std::string_view(" \t\r\n").find(text_[at_]) != std::string_view::npos) ++at_;
    }
    bool Take(char wanted) {
        Space();
        if (!good_ || at_ >= text_.size() || text_[at_] != wanted) return false;
        ++at_;
        return true;
    }
    void Need(char wanted) {
        if (!Take(wanted)) good_ = false;
    }
    std::string_view While(std::string_view allowed) {
        const size_t start = at_;
        while (at_ < text_.size() && allowed.find(text_[at_]) != std::string_view::npos) ++at_;
        if (at_ == start) good_ = false;
        return text_.substr(start, at_ - start);
    }
    std::string_view Digits() {
        Space();
        return While("-0123456789.");
    }
    std::string_view Quoted() {
        Need('"');
        const std::string_view said = While("abcdefghijklmnopqrstuvwxyz_0123456789");
        Need('"');
        return said;
    }
    std::string_view Scalar() {
        Space();
        return at_ < text_.size() && text_[at_] == '"' ? Quoted() : Digits();
    }
    bool Ended() {
        Space();
        return good_ && at_ == text_.size();
    }

    // The tables have plain decimals; the C library would read them by the player's locale.
    void Add(Series &out, std::string_view owner, std::string_view name, std::string_view text) {
        if (!good_ || text.empty()) return void(good_ = false);
        double value = 0, scale = 0;
        for (const char c : text) {
            if (c == '.') scale = 1;
            else if (c != '-') value = value * 10 + (c - '0'), scale *= 10;
        }
        if (scale > 1) value /= scale;
        if (text[0] == '-') value = -value;
        out[{owner, name}].push_back({size_t(text.data() - text_.data()), text.size(), value});
    }

    std::string_view text_;
    size_t at_ = 0;
    bool good_ = true;
};

std::vector<double> Follow(const std::vector<Number> &own, const Rule &rule) {
    std::vector<double> values;
    for (size_t level = 0; level <= rule.own; ++level) values.push_back(own[level].value * rule.factor);
    for (const Run &run : rule.runs) {
        const double start = values.back();
        while (run.kind != Run::None && values.size() <= run.last)
            values.push_back(run.kind == Run::Times ? values.back() * run.by : values.back() + start * run.by);
    }
    return values;
}

// As the tables write them: two decimals at most and one at least.
std::string Written(double value, bool whole) {
    const long long hundredths = whole ? std::llround(value) * 100 : std::llround(value * 100);
    std::string text = std::to_string(hundredths / 100) + "." + std::to_string(hundredths / 10 % 10);
    if (hundredths % 10) text += std::to_string(hundredths % 10);
    return text;
}

// Every battleship is made with these rooms; 1.06 gives it one with a reward.
std::vector<unsigned char> WithRewardRoom(std::vector<unsigned char> file) {
    const std::string_view text(reinterpret_cast<const char *>(file.data()), file.size());
    const size_t battleship = text.find("debug_name = 'Long Mainpath'");
    for (const std::string_view rooms : {"min_reward_rooms = 0,", "max_reward_rooms = 0,"}) {
        const size_t at = battleship == std::string_view::npos ? battleship : text.find(rooms, battleship);
        if (at == std::string_view::npos) return {};
        file[at + rooms.size() - 2] = '1';
    }
    return file;
}

// In the first world state 1.06 turns a weak soldier into a flamethrower and a sniper into a strong one, 1.00 the other way.
std::vector<unsigned char> WithLaterSoldiers(std::vector<unsigned char> file) {
    constexpr std::pair<std::string_view, std::string_view> kRules[] = {
        {"\"2497234738\": {\"probability\": 0.2, \"substitute\": 3776389071, \"substitute_strength_class\": 3812293437", "3876042419"},
        {"\"2546043964\": {\"probability\": 0.2, \"substitute\": 3776389071, \"substitute_strength_class\": 3876042419", "3812293437"}};
    const std::string_view text(reinterpret_cast<const char *>(file.data()), file.size());
    for (const auto &[rule, later] : kRules) {
        const size_t at = text.find(rule);
        if (at == std::string_view::npos) return {};
        std::copy(later.begin(), later.end(), file.begin() + std::ptrdiff_t(at + rule.size() - later.size()));
    }
    return file;
}

// The table with the numbers of 1.06; empty when it is not the one the rules were written for.
std::vector<unsigned char> Changed(const std::vector<unsigned char> &file, const Table &table) {
    if (table.content == Content::Rooms) return WithRewardRoom(file);
    if (table.content == Content::Substitutes) return WithLaterSoldiers(file);
    if (file.size() <= kFileHeader) return {};
    const std::string_view text(reinterpret_cast<const char *>(file.data()) + kFileHeader, file.size() - kFileHeader);
    Series series;
    if (Reader reader(text); !(table.content == Content::Aliens ? reader.Aliens(series) : reader.Hazards(series))) return {};
    std::map<size_t, std::pair<size_t, std::string>> texts;
    for (size_t i = 0; i < table.count; ++i) {
        const Rule &rule = table.rules[i];
        size_t found = 0;
        for (const auto &[name, own] : series) {
            if (name.second != rule.number || (rule.owner && name.first != rule.owner)) continue;
            if (own.size() != kLevels) return {};
            const std::vector<double> values = Follow(own, rule);
            for (size_t level = 0; level < kLevels; ++level)
                texts[own[level].at] = {own[level].length, Written(values.at(level), rule.whole)};
            ++found;
        }
        if (!found) return {};
    }
    std::vector<unsigned char> out(file.begin(), file.begin() + kFileHeader);
    size_t done = 0;
    for (const auto &[at, change] : texts) {
        out.insert(out.end(), text.begin() + std::ptrdiff_t(done), text.begin() + std::ptrdiff_t(at));
        out.insert(out.end(), change.second.begin(), change.second.end());
        done = at + change.first;
    }
    out.insert(out.end(), text.begin() + std::ptrdiff_t(done), text.end());
    for (size_t i = 0; i < 4; ++i) out[kFileSizeAt + i] = static_cast<unsigned char>(out.size() >> (8 * i));
    return out;
}

bool Deflate(const std::vector<unsigned char> &data, int strategy, size_t capacity, std::vector<unsigned char> &out) {
    z_stream stream{};
    if (deflateInit2(&stream, 9, Z_DEFLATED, 15, 5, strategy) != Z_OK) return false;
    out.resize(deflateBound(&stream, static_cast<uLong>(data.size())));
    stream.next_in = const_cast<unsigned char *>(data.data());
    stream.avail_in = static_cast<uInt>(data.size());
    stream.next_out = out.data();
    stream.avail_out = static_cast<uInt>(out.size());
    const int result = deflate(&stream, Z_FINISH);
    out.resize(stream.total_out);
    deflateEnd(&stream);
    return result == Z_STREAM_END && out.size() <= capacity;
}

bool ReadAt(std::ifstream &file, uint64_t offset, void *data, size_t size) {
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    file.read(static_cast<char *>(data), static_cast<std::streamsize>(size));
    return file && file.gcount() == static_cast<std::streamsize>(size);
}

struct Packed {
    uint64_t block;
    uint32_t sizes[2];  // compressed and inflated, as the block's header has them
    std::vector<unsigned char> payload;
};

// What is in the way, or null with `packed` filled.
const char *Pack(std::ifstream &file, const Table &table, Packed &packed) {
    uint32_t header[6];
    if (!ReadAt(file, table.block, header, sizeof(header))) return "a table cannot be read";
    const uint32_t id = static_cast<uint32_t>(table.block / kUnit);
    if (header[0] != id || header[4] != id || header[5] != (table.content == Content::Rooms ? kScriptType : kFileType) || header[1] != table.zsize ||
        header[2] != table.dsize || header[3] != table.units)
        return "unexpected table block";
    std::vector<unsigned char> compressed(table.zsize), inflated(table.dsize);
    if (!ReadAt(file, table.block + kPayload, compressed.data(), compressed.size()) ||
        crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) != table.crc)
        return "table identity mismatch";
    uLongf size = table.dsize;
    if (uncompress(inflated.data(), &size, compressed.data(), static_cast<uLong>(compressed.size())) != Z_OK || size != table.dsize)
        return "a table does not inflate";
    const std::vector<unsigned char> changed = Changed(inflated, table);
    if (changed.empty()) return "a table has another content";
    // The tables of numbers pack smaller with the filtered strategy, the others with the default one.
    const int strategy = table.rules ? Z_FILTERED : Z_DEFAULT_STRATEGY;
    if (!Deflate(changed, strategy, static_cast<size_t>(table.units) * kUnit - kPayload, packed.payload)) return "a table does not fit its block";
    packed.block = table.block;
    packed.sizes[0] = static_cast<uint32_t>(packed.payload.size());
    packed.sizes[1] = static_cast<uint32_t>(changed.size());
    return nullptr;
}

// The overlay keeps pointers to these bytes for as long as the game runs.
std::vector<Packed> g_packed;
uint64_t g_stream_size;

int Refuse(char *detail, size_t size, const char *why) {
    g_packed.clear();
    if (detail && size) std::snprintf(detail, size, "%s", why);
    return -1;
}

}  // namespace

extern "C" int aln_balance_prepare(const char *app0, const char *build_key, char *detail, size_t detail_size) {
    const std::string_view build = build_key ? build_key : "";
    std::vector<const Table *> tables;
    for (const Table &table : kTables)
        if (build == table.build) tables.push_back(&table);
    g_packed.clear();
    if (tables.empty()) return 0;
    if (!app0 || !*app0) return Refuse(detail, detail_size, "no game folder");
    const std::filesystem::path archive = aln::PathFromUtf8(app0) / "stream.dat";
    std::error_code ec;
    g_stream_size = std::filesystem::file_size(archive, ec);
    if (ec) return Refuse(detail, detail_size, "stream.dat cannot be read");
    std::ifstream file(archive, std::ios::binary);
    for (const Table *table : tables)
        if (const char *why = Pack(file, *table, g_packed.emplace_back())) return Refuse(detail, detail_size, why);
    if (detail && detail_size) std::snprintf(detail, detail_size, "%s", "health, damage, XP and timing of aliens and hazards, the reward room of a battleship and the substitutes of soldiers as in 1.06");
    return 1;
}

extern "C" int aln_balance_install(void) {
    std::vector<RuntimeFilePatch> patches;
    for (const Packed &packed : g_packed) {
        patches.push_back({packed.block + 4, sizeof(packed.sizes), packed.sizes});
        patches.push_back({packed.block + kPayload, packed.payload.size(), packed.payload.data()});
    }
    return !patches.empty() && runtime_file_overlay("/app0/stream.dat", g_stream_size, patches.data(), patches.size()) == 0;
}

extern "C" int aln_balance_follow(int prepared, int corrected) {
    return prepared <= 0 || !corrected || aln_balance_install();
}
