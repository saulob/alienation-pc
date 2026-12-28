// What a player who leaves takes along: the hook of the older builds in the game's own function, run from each boot image, and
// the list it leaves beside the one 1.06's own code leaves. No game process, no network; the images are only read.
//   aln-departed-player-tests [folder of the boot images]
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <vector>

#include "departed_player.h"
#include "effect_counts_image.h"
#include "guest_hook.h"
#include "mutant_switch.h"

namespace {

struct Older {
    const char* build;
    std::uint32_t leaves, find, range, erase;
};
constexpr Older Olders[] = {
    {"CUSA00062-1.00", 0x2bf330, 0x2af130, 0x14e1d20, 0x14e1e70},
    {"CUSA04430-1.00", 0x2c0930, 0x2b0730, 0x14e3d90, 0x14e3ee0},
};
constexpr char Official[] = "CUSA00062-1.06";
constexpr std::uint32_t OfficialClear = 0x2b4270;

using Id = std::int32_t;
using Ids = std::vector<Id>;
constexpr Id IdOf(int player, int number) {
    return -((player << 24) + number);
}
constexpr int OwnerOf(Id id) {
    return -id >> 24;
}

struct Entry {
    Id id;
    std::array<std::uint32_t, 12> body;
    std::uint32_t unused;
};
static_assert(sizeof(Entry) == DEPARTED_ENTRY_BYTES);

std::vector<Entry> Entries(const Ids& ids) {
    std::vector<Entry> entries;
    for (const Id id : ids) {
        Entry entry{id, {}, 0};
        for (std::uint32_t i = 0; i < entry.body.size(); ++i) entry.body[i] = std::uint32_t(id) * 31 + i;
        entries.push_back(entry);
    }
    return entries;
}

std::string Shown(const std::vector<Entry>& entries) {
    std::string text;
    for (const Entry& entry : entries) {
        text += (text.empty() ? "" : " ") + std::to_string(OwnerOf(entry.id)) + "." + std::to_string(-entry.id & 0xffffff);
        if (entry.body != Entries({entry.id})[0].body) text += "(another's data)";
    }
    return text.empty() ? "nothing" : text;
}

// ---- the game's own code

std::uint64_t g_guard = 0x5afe5afe5afe5afe;

struct Game {
    std::vector<std::uint8_t> file;
    Executable memory;
    std::size_t size;
    explicit Game(const std::filesystem::path& path)
        : file(ReadImage(path)), memory(file.size() + 4096), size(file.size()) {
        if (file.empty()) throw std::runtime_error("no boot image " + path.string());
        if (!memory.at) throw std::runtime_error("no memory for " + path.string());
        Restore();
    }
    void Restore() { std::memcpy(memory.at, file.data(), size); }
    /// The stack guard of the function at `mov rax, [rip + n]`.
    void Guard(std::uint32_t load) {
        std::int32_t distance = 0;
        std::memcpy(&distance, memory.at + load + 3, sizeof(distance));
        const std::uint64_t slot = load + 7 + std::int64_t(distance), guard = Address(&g_guard);
        if (memory.at[load] != 0x48 || memory.at[load + 1] != 0x8b || memory.at[load + 2] != 0x05 || slot + 8 > size) throw std::runtime_error("the stack guard is not where it was");
        std::memcpy(memory.at + slot, &guard, sizeof(guard));
    }
    void Replace(std::uint32_t function, std::uint64_t with) {
        const std::uint8_t load[] = {0x48, 0xb8}, jump[] = {0xff, 0xe0};
        std::memcpy(memory.at + function, load, 2);
        std::memcpy(memory.at + function + 2, &with, 8);
        std::memcpy(memory.at + function + 10, jump, 2);
    }
};

struct Range {
    std::uint64_t value[6];
};
constexpr Range Found = {{11, 12, 13, 14, 15, 13}};
struct Erased {
    int calls;
    std::uint64_t map;
    Range range;
} g_erased;

GUEST_HOOK_ABI void GiveRange(Range* out) {
    *out = Found;
}
GUEST_HOOK_ABI void Erase(void*, std::uint64_t map, Range range) {
    ++g_erased.calls;
    g_erased.map = map;
    g_erased.range = range;
}
struct Node {
    Node* next;
    std::uint64_t unused;
    Id id;
    std::uint32_t slot;
};
GUEST_HOOK_ABI void* Registry(void*) {
    static std::uint8_t registry[0x100];
    return registry;
}
GUEST_HOOK_ABI void Unexpected() {
    g_erased.calls += 100;
}

/// The object with the list, as the game's functions see it.
struct Objects {
    alignas(16) std::uint8_t bytes[0x100] = {};
    std::uint64_t table[24];
    std::vector<Entry> entries;
    explicit Objects(const Ids& ids) : entries(Entries(ids)) {
        std::ranges::fill(table, Address(&Unexpected));
        table[0x70 / 8] = Address(&Registry);
        const std::uint64_t first = Address(table);
        std::memcpy(bytes, &first, 8);
        const DepartedList list = List();
        std::memcpy(bytes + 0x60, &list, sizeof(list));
    }
    DepartedList List() {
        std::uint8_t* begin = reinterpret_cast<std::uint8_t*>(entries.data());
        return {begin, begin + entries.size() * sizeof(Entry), begin + entries.capacity() * sizeof(Entry)};
    }
    std::vector<Entry> Left() const {
        DepartedList list;
        std::memcpy(&list, bytes + 0x60, sizeof(list));
        const std::ptrdiff_t left = list.end - list.begin;
        if (left < 0 || left % std::ptrdiff_t(sizeof(Entry)) || std::size_t(left) > entries.size() * sizeof(Entry)) throw std::runtime_error("the list is broken");
        return {entries.begin(), entries.begin() + left / std::ptrdiff_t(sizeof(Entry))};
    }
};

/// The whole function of an older build; `others` are objects of players who stay, in the replication's own map.
std::string Leave(Game& game, const Older& older, Objects& objects, const std::vector<int>& players) {
    alignas(16) static std::uint8_t replication[0x400];
    Node head{}, other{};
    head.next = &other;
    other.next = &head;
    const std::uint64_t first = Address(&head);
    std::memset(replication, 0, sizeof(replication));
    std::memcpy(replication + 0xd0, &first, 8);
    const auto leaves = reinterpret_cast<void(GUEST_HOOK_ABI*)(void*, void*, std::int32_t)>(game.memory.at + older.leaves);
    for (const int player : players) {
        other.id = IdOf(player == 5 ? 6 : 5, 77);
        g_erased = {};
        leaves(replication, objects.bytes, player);
        if (g_erased.calls != 1 || g_erased.map != Address(replication) + 0x220 || std::memcmp(&g_erased.range, &Found, sizeof(Found)))
            return "the function's last call is not made as before";
    }
    return {};
}

std::vector<Entry> OfficialLeft(Game& game, const Ids& ids, const std::vector<int>& players) {
    Objects objects(ids);
    const auto clear = reinterpret_cast<void(GUEST_HOOK_ABI*)(void*, std::int32_t)>(game.memory.at + OfficialClear);
    for (const int player : players) clear(objects.bytes, player);
    return objects.Left();
}

struct Case {
    const char* what;
    Ids ids;
    std::vector<int> leaving;
};
const Case Cases[] = {
    {"an empty list", {}, {1}},
    {"the only entry", {IdOf(1, 1)}, {1}},
    {"a player without entries", {IdOf(0, 1), IdOf(2, 1)}, {1}},
    {"the first and the last entry", {IdOf(1, 1), IdOf(0, 1), IdOf(2, 9), IdOf(1, 2)}, {1}},
    {"neighbouring entries", {IdOf(0, 1), IdOf(1, 1), IdOf(1, 2), IdOf(1, 3), IdOf(2, 1), IdOf(3, 1)}, {1}},
    {"every entry", {IdOf(3, 1), IdOf(3, 2), IdOf(3, 3)}, {3}},
    {"the host, player 0", {IdOf(0, 1), IdOf(1, 1), IdOf(0, 0xffffff), IdOf(2, 1)}, {0}},
    {"two players at once", {IdOf(0, 1), IdOf(1, 1), IdOf(2, 1), IdOf(3, 1), IdOf(1, 2), IdOf(2, 2)}, {1, 2}},
    {"a player who is told to have left twice", {IdOf(0, 1), IdOf(1, 1), IdOf(2, 1)}, {1, 1}},
    {"everybody, one after another", {IdOf(0, 1), IdOf(1, 1), IdOf(2, 1), IdOf(3, 1), IdOf(0, 2)}, {3, 1, 0, 2}},
    {"the largest numbers", {IdOf(7, 0xffffff), IdOf(8, 0xffffff), IdOf(7, 0), IdOf(8, 1)}, {7}},
};

struct Games {
    Game first, second, official;
    explicit Games(const std::filesystem::path& folder)
        : first(folder / Olders[0].build / "boot.bin"), second(folder / Olders[1].build / "boot.bin"), official(folder / Official / "boot.bin") {
        official.Guard(OfficialClear + 0x11);
    }
    Game& Of(std::size_t older) { return older ? second : first; }
};

/// An older build as the loader leaves it, with or without the hook.
std::string Prepare(Game& game, const Older& older, bool hooked) {
    game.Restore();
    game.Guard(older.leaves + 0x14);
    game.Replace(older.range, Address(&GiveRange));
    game.Replace(older.erase, Address(&Erase));
    const char* why = "";
    if (hooked && departed_player_install(game.memory.at, game.size, older.build, game.memory.at + game.size, 4096, &why) != 1) return std::string{"not installed: "} + why;
    return {};
}

// ---- what has to hold

std::string LeaversTakeTheirEntries(Games& games) {
    for (std::size_t b = 0; b < std::size(Olders); ++b) {
        const std::string in = std::string{Olders[b].build} + ": ";
        if (const std::string wrong = Prepare(games.Of(b), Olders[b], true); !wrong.empty()) return in + wrong;
        for (const Case& one : Cases) {
            Objects objects(one.ids);
            if (const std::string wrong = Leave(games.Of(b), Olders[b], objects, one.leaving); !wrong.empty()) return in + one.what + ": " + wrong;
            const std::string left = Shown(objects.Left()), official = Shown(OfficialLeft(games.official, one.ids, one.leaving));
            if (left != official) return in + one.what + ": left is " + left + ", in 1.06 " + official;
        }
    }
    return {};
}

std::string ReturningPlayersStartAnew(Games& games) {
    for (std::size_t b = 0; b < std::size(Olders); ++b) {
        const std::string in = std::string{Olders[b].build} + ": ";
        if (const std::string wrong = Prepare(games.Of(b), Olders[b], true); !wrong.empty()) return in + wrong;
        Ids ids = {IdOf(0, 1), IdOf(1, 1), IdOf(2, 1)};
        for (int round = 0; round < 50; ++round) {
            Objects objects(ids);
            if (const std::string wrong = Leave(games.Of(b), Olders[b], objects, {1}); !wrong.empty()) return in + wrong;
            ids.clear();
            for (const Entry& entry : objects.Left()) ids.push_back(entry.id);
            if (ids != Ids{IdOf(0, 1), IdOf(2, 1)}) return in + "round " + std::to_string(round) + " leaves " + Shown(objects.Left());
            ids.insert(ids.begin() + round % 3, IdOf(1, 2 + round));
        }
    }
    return {};
}

/// A changed byte anywhere the hook relies on, another build and too little room: refused, with nothing written.
std::string OnlyKnownCodeIsChanged(Games& games) {
    const char* why = "";
    for (std::size_t b = 0; b < std::size(Olders); ++b) {
        const Older& older = Olders[b];
        Game& game = games.Of(b);
        const std::string in = std::string{older.build} + ": ";
        for (const std::uint32_t at : {older.leaves, older.leaves + 0x10, older.leaves + 0x21, older.leaves + 0x35, older.leaves + 0x3ae, older.leaves + 0x3bb, older.find + 3, older.find + 0x3a}) {
            game.Restore();
            game.memory.at[at] ^= 0x40;
            const std::vector<std::uint8_t> before(game.memory.at + older.leaves, game.memory.at + older.leaves + 0x400);
            if (departed_player_install(game.memory.at, game.size, older.build, game.memory.at + game.size, 4096, &why) || !*why) return in + "installed over other code";
            if (std::memcmp(before.data(), game.memory.at + older.leaves, before.size())) return in + "written although refused";
        }
        game.Restore();
        if (departed_player_install(game.memory.at, game.size, older.build, game.memory.at + game.size, departed_player_stub_bytes(older.build) - 1, &why) || !*why) return in + "installed without room";
        if (departed_player_install(game.memory.at, game.size, Olders[1 - b].build, game.memory.at + game.size, 4096, &why) || !*why) return in + "installed as another build";
        if (std::memcmp(game.memory.at, game.file.data(), game.size)) return in + "written although refused";
    }
    if (departed_player_stub_bytes(Official) || departed_player_stub_bytes("CUSA00000-1.00") || departed_player_stub_bytes(nullptr)) return "a build that does not need the hook gets room for it";
    if (departed_player_install(games.official.memory.at, games.official.size, Official, games.official.memory.at + games.official.size, 4096, &why) || *why) return "1.06 is changed";
    return {};
}

/// Without the hook the older builds keep the entries: the defect the hook is there for.
void TestDefect(Games& games) {
    for (std::size_t b = 0; b < std::size(Olders); ++b) {
        const CheckedInput input{std::string{Olders[b].build} + ", as released"};
        const Ids ids = {IdOf(0, 1), IdOf(1, 1), IdOf(1, 2)};
        Objects objects(ids);
        std::string wrong = Prepare(games.Of(b), Olders[b], false);
        if (wrong.empty()) wrong = Leave(games.Of(b), Olders[b], objects, {1});
        CHECK_SEEN(wrong.empty(), wrong);
        CHECK_SEEN(objects.Left().size() == ids.size(), Shown(objects.Left()));
    }
}

/// A list the game would never have is left alone.
void TestBrokenLists() {
    std::vector<Entry> entries = Entries({IdOf(1, 1), IdOf(1, 2)});
    std::uint8_t* at = reinterpret_cast<std::uint8_t*>(entries.data());
    for (DepartedList list : {DepartedList{nullptr, nullptr, nullptr}, DepartedList{at, at + sizeof(Entry) + 1, at + 2 * sizeof(Entry)}, DepartedList{at + sizeof(Entry), at, at}}) {
        const std::uint8_t* end = list.end;
        CHECK(departed_player_clear(&list, 1) == 0 && list.end == end);
    }
    CHECK(Shown(entries) == "1.1 1.2");
}

struct Property {
    const char* name;
    std::string (*check)(Games&);
};
constexpr Property Properties[] = {
    {"a player who leaves takes the same entries along as in 1.06", LeaversTakeTheirEntries},
    {"a player who comes back and leaves again takes only the new entries along", ReturningPlayersStartAnew},
    {"only the code the hook knows is changed", OnlyKnownCodeIsChanged},
};

struct Proof {
    const char* mutant;
    const char* symptom;
    int property;
};
constexpr Proof Proofs[] = {
    {"nobody-leaves", "the only entry: left is 1.1, in 1.06 nothing", 0},
    {"everybody-leaves", "a player without entries: left is nothing", 0},
    {"owner-is-the-whole-id", "the only entry: left is 1.1", 0},
    {"entries-stay-in-place", "left is", 0},
    {"only-one-entry-goes", "the first and the last entry: left is 0.1 2.9 1.2", 0},
    {"whole-list-goes", "round 0 leaves nothing", 1},
    {"other-code-is-hooked", "installed over other code", 2},
};

void TestProperties(Games& games) {
    std::string seen[std::size(Properties)];
    for (std::size_t i = 0; i < std::size(Properties); ++i) seen[i] = CheckProperty(Properties[i].name, [&] { return Properties[i].check(games); });
    for (const Proof& proof : Proofs) {
        const Property& property = Properties[proof.property];
        CheckMutant({proof.mutant, property.name, proof.symptom}, seen[proof.property], [&] {
            const ActiveMutant on(proof.mutant);
            return property.check(games);
        });
    }
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string broken;
    try {
        TestBrokenLists();
        Games games(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(ALN_SOURCE_DIR) / "build" / "image");
        TestDefect(games);
        TestProperties(games);
    } catch (const std::exception& error) {
        broken = error.what();
    }
    CHECK_SEEN(broken.empty(), broken);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
