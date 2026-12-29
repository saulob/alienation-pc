#include "unx/save_heroes.h"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <map>

#include "net/crypto.h"
#include "net/json.h"

namespace aln::unx {
namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t kSlots = 0x550f0246, kId = 0xecad18b7, kVersion = 0xe8211302, kMode = 0xd0eaf594, kStamp = 0x0802e5c0,
                   kLastLogin = 0x3ae64ae0, kLatestSlot = 0x5f92f416, kLevelXp = 0x34c4d6ab, kLevelData = 0x65b8794b, kWorldLevel = 0x372f710f,
                   kMissions = 0x526f0512, kCompleted = 0xcbfe7a8f, kDifficultyLevels = 0x597eacb1;
constexpr uint32_t kMissionPlace[] = {kId, 0xb89b1202, 0x13c4ce57, 0x989d23c2}; // id, x, y, random_seed
constexpr size_t kHeader = 20, kMaxPayload = 8u << 20, kGameFile = (1u << 20) + kHeader;
constexpr int kMaxDepth = 24, kGameSlots = 10;
constexpr char kMagic[] = "ALNHERO1";
constexpr uint32_t kFormat = 2; // 2 added the completed difficulty levels
constexpr uint8_t kNil = 0x01, kBool = 0x02, kInt = 0x03, kText = 0x0e, kList = 0x10, kTable = 0x12;

uint32_t Get32(const Bytes& b, size_t at) {
    return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24;
}
void Put32(Bytes& b, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + size_t(i)] = uint8_t(v >> (8 * i));
}
void Add32(Bytes& b, uint32_t v) {
    b.resize(b.size() + 4);
    Put32(b, b.size() - 4, v);
}
void AddBytes(Bytes& b, const Bytes& more) {
    Add32(b, uint32_t(more.size()));
    b.insert(b.end(), more.begin(), more.end());
}
uint32_t CrcFrom(const Bytes& b, size_t from, size_t to) { return uint32_t(crc32(0, b.data() + from, uInt(to - from))); }

struct Reader {
    const Bytes& b;
    size_t end, pos;
    bool ok = true;

    bool Need(size_t n) { return ok = ok && n <= end - pos; }
    uint8_t U8() { return Need(1) ? b[pos++] : uint8_t(0); }
    uint16_t U16() {
        if (!Need(2)) return 0;
        pos += 2;
        return uint16_t(b[pos - 2] | b[pos - 1] << 8);
    }
    uint32_t U32() {
        if (!Need(4)) return 0;
        pos += 4;
        return Get32(b, pos - 4);
    }
    Bytes Block() {
        const uint32_t n = U32();
        if (!Need(n)) return {};
        pos += n;
        return Bytes(b.begin() + long(pos - n), b.begin() + long(pos));
    }
};

// What the slot walk collects. The two times change with every save and are left out of the fingerprint.
struct Facts {
    std::string id, mode;
    std::optional<uint32_t> version, xp;
    std::vector<std::pair<size_t, size_t>> times;
};

void Walk(Reader& r, int depth, Facts* facts, std::string* text, std::optional<uint32_t>* number) {
    if (depth > kMaxDepth) return void(r.ok = false);
    switch (r.U8()) {
    case kNil: return void(r.ok);
    case kBool: return void(r.U8());
    case kInt: {
        const uint32_t v = r.U32();
        if (number) *number = v;
        return;
    }
    case 0x05: return void(r.U32());
    case 0x0a: if (r.Need(8)) r.pos += 8; return;
    case 0x0b: if (r.Need(12)) r.pos += 12; return;
    case 0x0c: if (r.Need(16)) r.pos += 16; return;
    case kText: {
        const Bytes b = r.Block();
        if (text) text->assign(b.begin(), b.end());
        return;
    }
    case kList:
    case 0x11: {
        const uint16_t n = r.U16();
        for (uint16_t i = 0; i < n && r.ok; ++i) Walk(r, depth + 1, facts, nullptr, nullptr);
        return;
    }
    case kTable: {
        const uint16_t n = r.U16();
        for (uint16_t i = 0; i < n && r.ok; ++i) {
            const uint32_t key = r.U32();
            const size_t at = r.pos;
            const bool top = facts && depth == 0;
            Walk(r, depth + 1, facts, top && key == kId ? &facts->id : top && key == kMode ? &facts->mode : nullptr,
                 top && key == kVersion ? &facts->version : facts && key == kLevelXp && !facts->xp ? &facts->xp : nullptr);
            if (top && (key == kStamp || key == kLastLogin)) facts->times.push_back({at, r.pos});
        }
        return;
    }
    default: r.ok = false;
    }
}

bool IsValue(const Bytes& b) {
    Reader r{b, b.size(), 0};
    Walk(r, 1, nullptr, nullptr, nullptr);
    return r.ok && r.pos == b.size();
}

std::string Fingerprint(const Bytes& b) {
    const net::Digest digest = net::sha256(b.data(), b.size());
    return net::hex_encode(digest.data(), digest.size());
}

// One state of a character: the slot as the game wrote it.
struct State {
    Bytes slot;
    int index = 0;
    uint32_t version = 0, xp = 0;
    bool hardcore = false;
    std::string id, progress; // fingerprint without the times
};

std::optional<State> StateOf(const Bytes& slot, int index) {
    if (slot.empty() || slot[0] != kTable) return std::nullopt;
    Reader r{slot, slot.size(), 0};
    Facts facts;
    Walk(r, 0, &facts, nullptr, nullptr);
    if (!r.ok || r.pos != slot.size() || facts.id.empty() || !facts.version) return std::nullopt;
    Bytes steady = slot;
    for (const auto& [from, to] : facts.times) std::fill(steady.begin() + long(from), steady.begin() + long(to), uint8_t(0));
    return State{slot, index, *facts.version, facts.xp.value_or(0), facts.mode == "hardcore", facts.id, Fingerprint(steady)};
}

struct Hero {
    std::optional<State> old_state, new_state;
    bool gone_in_new = false;       // deleted in the newer build; an older one still has it
    uint32_t common_xp = 0;         // the XP both states had when they parted
    std::string first_new_progress; // the newer state as the newer build first wrote it
};

struct Shown {
    std::string id;
    int index;
};

// The difficulty levels a character of the older builds completed, as its slot last had them. Port 0.3.0 writes such a slot
// without them.
struct WonLevels {
    struct Mission {
        bool completed = false;
        Bytes levels;
    };
    uint32_t xp = 0;
    std::string world;
    std::map<std::string, Mission> missions; // by the place the mission has in its campaign
};

struct Heroes {
    std::map<std::string, Hero> by_id;
    std::vector<Shown> shown;
    std::map<std::string, WonLevels> won;
};

void AddState(Bytes& b, const std::optional<State>& state) {
    b.push_back(state ? 1 : 0);
    if (!state) return;
    Add32(b, uint32_t(state->index));
    AddBytes(b, state->slot);
}

Bytes Encode(const Heroes& heroes) {
    Bytes b(kMagic, kMagic + 8);
    Add32(b, 0);
    Add32(b, kFormat);
    Add32(b, uint32_t(heroes.by_id.size()));
    for (const auto& [id, hero] : heroes.by_id) {
        AddBytes(b, Bytes(id.begin(), id.end()));
        b.push_back(hero.gone_in_new ? 1 : 0);
        Add32(b, hero.common_xp);
        AddBytes(b, Bytes(hero.first_new_progress.begin(), hero.first_new_progress.end()));
        AddState(b, hero.old_state);
        AddState(b, hero.new_state);
    }
    Add32(b, uint32_t(heroes.shown.size()));
    for (const Shown& s : heroes.shown) {
        AddBytes(b, Bytes(s.id.begin(), s.id.end()));
        Add32(b, uint32_t(s.index));
    }
    Add32(b, uint32_t(heroes.won.size()));
    for (const auto& [id, won] : heroes.won) {
        AddBytes(b, Bytes(id.begin(), id.end()));
        Add32(b, won.xp);
        AddBytes(b, Bytes(won.world.begin(), won.world.end()));
        Add32(b, uint32_t(won.missions.size()));
        for (const auto& [place, mission] : won.missions) {
            AddBytes(b, Bytes(place.begin(), place.end()));
            b.push_back(mission.completed ? 1 : 0);
            AddBytes(b, mission.levels);
        }
    }
    Put32(b, 8, CrcFrom(b, 12, b.size()));
    return b;
}

std::string Text(const Bytes& b) { return std::string(b.begin(), b.end()); }

HeroesError Decode(const Bytes& b, Heroes& out) {
    if (b.size() < 24 || std::memcmp(b.data(), kMagic, 8) != 0 || Get32(b, 8) != CrcFrom(b, 12, b.size())) return HeroesError::Unreadable;
    Reader r{b, b.size(), 12};
    const uint32_t format = r.U32();
    if (format > kFormat) return HeroesError::NewerPort;
    const auto state = [&]() -> std::optional<State> {
        if (!r.U8()) return std::nullopt;
        const uint32_t index = r.U32();
        std::optional<State> s = StateOf(r.Block(), int(index));
        if (!s || index > UINT16_MAX) r.ok = false;
        return s;
    };
    for (uint32_t n = r.U32(); n && r.ok; --n) {
        const std::string id = Text(r.Block());
        Hero hero;
        hero.gone_in_new = r.U8() != 0;
        hero.common_xp = r.U32();
        hero.first_new_progress = Text(r.Block());
        hero.old_state = state();
        hero.new_state = state();
        out.by_id[id] = std::move(hero);
    }
    for (uint32_t n = r.U32(); n && r.ok; --n) {
        const std::string id = Text(r.Block());
        const uint32_t index = r.U32();
        if (index > UINT16_MAX) r.ok = false;
        out.shown.push_back({id, int(index)});
    }
    for (uint32_t n = format >= 2 ? r.U32() : 0; n && r.ok; --n) {
        WonLevels& won = out.won[Text(r.Block())];
        won.xp = r.U32();
        won.world = Text(r.Block());
        for (uint32_t m = r.U32(); m && r.ok; --m) {
            WonLevels::Mission& mission = won.missions[Text(r.Block())];
            mission.completed = r.U8() != 0;
            mission.levels = r.Block();
            if (!IsValue(mission.levels)) r.ok = false;
        }
    }
    return r.ok && r.pos == b.size() ? HeroesError::None : HeroesError::Unreadable;
}

// The save file taken apart around its character list, so that everything else stays byte for byte.
struct Container {
    Bytes before, after; // payload up to the list's tag, and behind the list
    std::vector<Bytes> slots;
    std::optional<size_t> latest_at; // of the four bytes in `before` or, from before.size(), in `after`
    size_t file_size = 0;
};

std::optional<Container> Open(const Bytes& file) {
    if (file.size() < kHeader + 2 || std::memcmp(file.data(), "AYE!", 4) != 0) return std::nullopt;
    const uint32_t payload = Get32(file, 12);
    if (Get32(file, 8) != kHeader || payload < 2 || payload > kMaxPayload || size_t(payload) + kHeader > file.size()) return std::nullopt;
    const size_t end = kHeader + payload;
    if (CrcFrom(file, 8, end) != Get32(file, 4)) return std::nullopt;
    Container c;
    c.file_size = file.size();
    Reader r{file, end, kHeader + 1};
    if (r.U8() != kTable) return std::nullopt;
    size_t list_from = 0, list_to = 0, latest = 0;
    for (uint16_t n = r.U16(); n && r.ok; --n) {
        const uint32_t key = r.U32();
        const size_t at = r.pos;
        if (key != kSlots) {
            std::optional<uint32_t> number;
            Walk(r, 1, nullptr, nullptr, &number);
            if (key == kLatestSlot && number) latest = at + 1;
            continue;
        }
        if (r.U8() != kList) return std::nullopt;
        for (uint16_t s = r.U16(); s && r.ok; --s) {
            const size_t slot = r.pos;
            Walk(r, 1, nullptr, nullptr, nullptr);
            if (r.ok) c.slots.emplace_back(file.begin() + long(slot), file.begin() + long(r.pos));
        }
        list_from = at, list_to = r.pos;
    }
    if (!r.ok || r.pos != end || !list_from) return std::nullopt;
    c.before.assign(file.begin(), file.begin() + long(list_from));
    c.after.assign(file.begin() + long(list_to), file.begin() + long(end));
    if (latest) c.latest_at = latest < list_from ? latest : c.before.size() + latest - list_to;
    return c;
}

Bytes Close(const Container& c, int latest) {
    Bytes file = c.before;
    file.push_back(kList);
    file.push_back(uint8_t(c.slots.size()));
    file.push_back(uint8_t(c.slots.size() >> 8));
    for (const Bytes& slot : c.slots) file.insert(file.end(), slot.begin(), slot.end());
    const size_t after = file.size();
    file.insert(file.end(), c.after.begin(), c.after.end());
    if (c.latest_at) Put32(file, *c.latest_at < c.before.size() ? *c.latest_at : after + *c.latest_at - c.before.size(), uint32_t(latest));
    Put32(file, 12, uint32_t(file.size() - kHeader));
    Put32(file, 4, CrcFrom(file, 8, file.size()));
    if (file.size() < c.file_size) file.resize(c.file_size, 0);
    return file;
}

int Latest(const Container& c) {
    if (!c.latest_at) return 0;
    const bool before = *c.latest_at < c.before.size();
    return int(Get32(before ? c.before : c.after, before ? *c.latest_at : *c.latest_at - c.before.size()));
}

struct SlotMission {
    size_t count_at = 0, end = 0; // of its table: the number of entries, and behind the last one
    std::string place;
    bool completed = false;
    Bytes levels; // empty: the slot does not say
};
struct SlotProgress {
    std::string world;
    std::vector<SlotMission> missions;
};

std::optional<SlotProgress> ProgressOf(const Bytes& slot) {
    SlotProgress p;
    Reader r{slot, slot.size(), 0};
    const auto value = [&](size_t from) {
        Walk(r, 1, nullptr, nullptr, nullptr);
        return Bytes(slot.begin() + long(from), slot.begin() + long(r.pos));
    };
    const auto table = [&](const auto& entry) {
        if (r.U8() != kTable) return void(r.ok = false);
        for (uint16_t n = r.U16(); n && r.ok; --n) {
            const uint32_t key = r.U32();
            entry(key, r.pos);
        }
    };
    const auto next_is = [&](uint8_t tag) { return r.pos < r.end && slot[r.pos] == tag; };
    table([&](uint32_t key, size_t at) {
        if (key == kLevelData && next_is(kTable)) {
            table([&](uint32_t field, size_t from) {
                const Bytes v = value(from);
                if (field == kWorldLevel) p.world = Text(v);
            });
        } else if (key == kMissions && next_is(kList)) {
            ++r.pos;
            for (uint16_t n = r.U16(); n && r.ok; --n) {
                if (!next_is(kTable)) {
                    value(r.pos);
                    continue;
                }
                SlotMission m;
                m.count_at = r.pos + 1;
                std::map<uint32_t, Bytes> fields;
                table([&](uint32_t field, size_t from) { fields[field] = value(from); });
                m.end = r.pos;
                Bytes place;
                for (const uint32_t field : kMissionPlace) AddBytes(place, fields[field]);
                m.place = Text(place);
                m.completed = fields[kCompleted] == Bytes{kBool, 1};
                m.levels = fields[kDifficultyLevels];
                p.missions.push_back(std::move(m));
            }
        } else {
            value(at);
        }
    });
    return r.ok && r.pos == slot.size() ? std::optional(std::move(p)) : std::nullopt;
}

bool AnyWon(const Bytes& levels) {
    if (levels.size() < 3 || levels[0] != kList) return false;
    bool won = false;
    for (size_t i = 3; i + 1 < levels.size(); i += 2) {
        if (levels[i] != kBool) return false;
        won |= levels[i + 1] != 0;
    }
    return won;
}

// A slot without any levels gets those kept for it, only in the campaign they were won in.
Bytes WithLevels(const Bytes& slot, const SlotProgress& progress, const WonLevels& won) {
    Bytes out = slot;
    for (size_t i = progress.missions.size(); i-- > 0;) {
        const SlotMission& m = progress.missions[i];
        const auto kept = won.missions.find(m.place);
        if (kept == won.missions.end() || (kept->second.completed && !m.completed)) continue;
        Bytes entry;
        Add32(entry, kDifficultyLevels);
        entry.insert(entry.end(), kept->second.levels.begin(), kept->second.levels.end());
        out.insert(out.begin() + long(m.end), entry.begin(), entry.end());
        const unsigned count = unsigned(out[m.count_at] | out[m.count_at + 1] << 8) + 1;
        out[m.count_at] = uint8_t(count), out[m.count_at + 1] = uint8_t(count >> 8);
    }
    return out;
}

// True when a slot of the save got its levels back.
bool KeepLevels(Container& c, Heroes& heroes, std::vector<std::string>& notes) {
    size_t bytes = c.before.size() + c.after.size() + 3;
    for (const Bytes& slot : c.slots) bytes += slot.size();
    bool any = false;
    for (Bytes& slot : c.slots) {
        const std::optional<State> state = StateOf(slot, 0);
        if (!state || state->version > kOldSlotVersion) continue;
        std::optional<SlotProgress> progress = ProgressOf(slot);
        if (!progress) continue;
        const auto says = [](const SlotMission& m) { return !m.levels.empty(); };
        if (std::none_of(progress->missions.begin(), progress->missions.end(), says)) {
            const auto kept = heroes.won.find(state->id);
            if (kept == heroes.won.end()) continue;
            if (state->xp < kept->second.xp || progress->world != kept->second.world) {
                heroes.won.erase(kept);
                continue;
            }
            Bytes with = WithLevels(slot, *progress, kept->second);
            if (with == slot) continue;
            if (c.file_size <= kGameFile && bytes + with.size() - slot.size() > kGameFile) {
                notes.push_back("the difficulty levels of character " + short_id(state->id) + " do not fit the save; they are kept beside it");
                continue;
            }
            bytes += with.size() - slot.size();
            slot = std::move(with);
            any = true;
            notes.push_back("character " + short_id(state->id) + " gets back the difficulty levels an older version of the port left out");
            progress = ProgressOf(slot);
        }
        WonLevels won{state->xp, progress->world, {}};
        for (const SlotMission& m : progress->missions)
            if (AnyWon(m.levels)) won.missions[m.place] = {m.completed, m.levels};
        if (won.missions.empty()) heroes.won.erase(state->id);
        else heroes.won[state->id] = std::move(won);
    }
    return any;
}

// Takes in what the last writer left: its characters, and those it was shown that are no longer there.
void Harvest(Heroes& heroes, const std::vector<std::optional<State>>& now, const std::vector<Bytes>& slots, uint32_t writer) {
    for (const auto& state : now) {
        if (!state) continue;
        Hero& hero = heroes.by_id[state->id];
        if (state->version <= kOldSlotVersion) {
            hero.old_state = *state;
            continue;
        }
        if (!hero.new_state) {
            hero.common_xp = hero.old_state ? hero.old_state->xp : state->xp;
            hero.first_new_progress = state->progress;
        }
        hero.new_state = *state;
        hero.gone_in_new = false;
    }
    for (const Shown& shown : heroes.shown) {
        const auto here = [&](const std::optional<State>& s) { return s && s->id == shown.id; };
        const auto hero = heroes.by_id.find(shown.id);
        if (hero == heroes.by_id.end() || std::any_of(now.begin(), now.end(), here)) continue;
        // Another character in its place is a build that saw an empty slot; only an emptied slot is the player's decision.
        if (shown.index < int(now.size()) && now[size_t(shown.index)]) continue;
        if (shown.index < int(slots.size()) && !now[size_t(shown.index)] && slots[size_t(shown.index)] != Bytes{kNil}) continue;
        Hero& h = hero->second;
        const bool hardcore = (h.old_state && h.old_state->hardcore) || (h.new_state && h.new_state->hardcore);
        if (hardcore || writer <= kOldSlotVersion) h.old_state.reset();
        if (hardcore || writer > kOldSlotVersion) h.new_state.reset(), h.gone_in_new = h.old_state.has_value();
        if (!h.old_state && !h.new_state) heroes.by_id.erase(hero);
    }
}

// The state `reader` gets of a character, or null.
const State* Choose(Hero& hero, uint32_t reader, std::vector<std::string>& notes, const std::string& id) {
    if (reader <= kOldSlotVersion) return hero.old_state ? &*hero.old_state : nullptr;
    if (hero.old_state && hero.new_state && hero.old_state->xp > hero.common_xp && hero.new_state->xp == hero.common_xp &&
        hero.new_state->progress == hero.first_new_progress) {
        notes.push_back("character " + short_id(id) + " continues from the older game version, where it went on");
        hero.new_state.reset();
    }
    if (hero.new_state) return &*hero.new_state;
    return hero.old_state && !hero.gone_in_new ? &*hero.old_state : nullptr;
}

} // namespace

HeroesResult settle_heroes(const Bytes& save, const Bytes& heroes_file, uint32_t writer, uint32_t reader) {
    HeroesResult out;
    out.save = save;
    out.heroes = heroes_file;
    std::optional<Container> container = Open(save);
    if (!container) return out.error = HeroesError::Unreadable, out;
    Heroes heroes;
    if (!heroes_file.empty()) {
        const HeroesError error = Decode(heroes_file, heroes);
        if (error == HeroesError::NewerPort) return out.error = error, out;
        if (error != HeroesError::None) heroes = Heroes{}, out.heroes_damaged = true;
    }
    const bool restored = KeepLevels(*container, heroes, out.notes);
    std::vector<std::optional<State>> now;
    bool new_slots = false;
    for (size_t i = 0; i < container->slots.size(); ++i) {
        now.push_back(StateOf(container->slots[i], int(i)));
        new_slots |= now.back() && now.back()->version > kOldSlotVersion;
    }
    const bool any = std::any_of(now.begin(), now.end(), [](const auto& s) { return s.has_value(); });
    const auto forget_deleted = [&] {
        std::erase_if(heroes.won, [&](const auto& won) {
            return !heroes.by_id.contains(won.first) && std::none_of(now.begin(), now.end(), [&](const auto& s) { return s && s->id == won.first; });
        });
    };
    const bool one_build = !out.heroes_damaged && heroes.by_id.empty() && heroes.shown.empty();
    if (one_build && !new_slots && (std::min(writer, reader) <= kOldSlotVersion || !any)) {
        forget_deleted();
        if (restored) out.save = Close(*container, Latest(*container)), out.save_changed = true;
        if (!heroes_file.empty() || !heroes.won.empty()) out.heroes = Encode(heroes);
        out.heroes_changed = out.heroes != heroes_file;
        return out;
    }
    Harvest(heroes, now, container->slots, writer);
    forget_deleted();

    // The characters only the newer build reads come first; one keeps the slot it has, then the one it had.
    std::vector<const State*> wanted, view(std::max<size_t>(container->slots.size(), size_t(kGameSlots)), nullptr);
    for (auto& [id, hero] : heroes.by_id)
        if (const State* state = Choose(hero, reader, out.notes, id)) wanted.push_back(state);
    const auto rank = [&](const State* s) {
        const bool stays = s->index < int(now.size()) && now[size_t(s->index)] && now[size_t(s->index)]->id == s->id;
        return (s->version > kOldSlotVersion ? 0 : 2) + (stays ? 0 : 1);
    };
    std::stable_sort(wanted.begin(), wanted.end(), [&](const State* a, const State* b) { return rank(a) < rank(b); });
    // A slot nobody understands stays as it is: only the game may know what it holds.
    const auto foreign = [&](int i) {
        return i >= 0 && i < int(now.size()) && !now[size_t(i)] && container->slots[size_t(i)] != Bytes{kNil};
    };
    std::vector<const State*> homeless;
    size_t bytes = container->before.size() + container->after.size() + 3 + view.size();
    for (int i = 0; i < int(now.size()); ++i)
        if (foreign(i)) bytes += container->slots[size_t(i)].size();
    for (const State* s : wanted) {
        if (container->file_size <= kGameFile && bytes + s->slot.size() > kGameFile) {
            out.notes.push_back("character " + short_id(s->id) + " does not fit the save; it is kept beside it");
            continue;
        }
        bytes += s->slot.size();
        if (!foreign(s->index) && s->index >= 0 && s->index < int(view.size()) && !view[size_t(s->index)]) view[size_t(s->index)] = s;
        else homeless.push_back(s);
    }
    for (const State* s : homeless) {
        auto free = std::find(view.begin(), view.end(), nullptr);
        while (free != view.end() && foreign(int(free - view.begin()))) free = std::find(free + 1, view.end(), nullptr);
        if (free != view.end()) *free = s;
        else out.notes.push_back("character " + short_id(s->id) + " waits for a free slot; it is kept beside the save");
    }

    const int latest = Latest(*container);
    const std::string played = latest >= 0 && latest < int(now.size()) && now[size_t(latest)] ? now[size_t(latest)]->id : std::string();
    std::vector<Bytes> slots;
    for (size_t i = 0; i < view.size(); ++i)
        slots.push_back(view[i] ? view[i]->slot : foreign(int(i)) ? container->slots[i] : Bytes{kNil});
    if (slots.size() > container->slots.size() &&
        std::all_of(slots.begin() + long(container->slots.size()), slots.end(), [](const Bytes& b) { return b == Bytes{kNil}; }))
        slots.resize(container->slots.size());
    if (restored || slots != container->slots) {
        const auto at = [&](const auto& matches) { return int(std::find_if(view.begin(), view.end(), matches) - view.begin()); };
        int next = at([&](const State* s) { return s && s->id == played; });
        if (next == int(view.size())) next = at([](const State* s) { return s != nullptr; });
        container->slots = std::move(slots);
        out.save = Close(*container, next == int(view.size()) ? 0 : next);
        out.save_changed = true;
    }
    heroes.shown.clear();
    for (size_t i = 0; i < view.size(); ++i)
        if (view[i]) heroes.shown.push_back({view[i]->id, int(i)});
    out.heroes = Encode(heroes);
    out.heroes_changed = out.heroes != heroes_file;
    return out;
}

std::vector<uint8_t> forget_shown(const Bytes& heroes_file) {
    Heroes heroes;
    if (heroes_file.empty() || Decode(heroes_file, heroes) != HeroesError::None) return heroes_file;
    heroes.shown.clear();
    return Encode(heroes);
}

std::optional<std::vector<SaveCharacter>> stored_characters(const Bytes& save, const Bytes& heroes_file, std::string* why, uint32_t reader) {
    if (reader) {
        const HeroesResult opened = settle_heroes(save, heroes_file, kNewSlotVersion, reader);
        if (opened.error == HeroesError::None) return stored_characters(opened.save, opened.heroes, why);
    }
    auto characters = parse_save(save.data(), save.size(), why);
    Heroes heroes;
    if (!characters || heroes_file.empty() || Decode(heroes_file, heroes) != HeroesError::None) return characters;
    for (const auto& [id, hero] : heroes.by_id) {
        const std::string older = hero.old_state ? Fingerprint(hero.old_state->slot) : "", newer = hero.new_state ? Fingerprint(hero.new_state->slot) : "";
        const auto known = std::find_if(characters->begin(), characters->end(), [&](const SaveCharacter& c) { return c.id == id; });
        if (known == characters->end()) characters->push_back({id, older + newer});
        else if (known->fingerprint != older && known->fingerprint != newer) known->fingerprint += older + newer;
        else known->fingerprint = older + newer;
    }
    return characters;
}

} // namespace aln::unx
