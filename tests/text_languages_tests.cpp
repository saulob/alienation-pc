// The installer of the game's new texts, language by language, on made-up games of 18 languages: a language is changed whole or
// stays as released, and none keeps the others from being changed. No file of the game is read.
//   aln-text-languages-tests
#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#include <zlib.h>

#include "league_names.h"
#include "mutant_switch.h"
#include "runtime.h"
#include "text_fix.h"
#include "utf8.h"

// The tables of blocks are the test's own, what changes a text is the port's.
#define aln_league_names league_names_of_the_game
#define aln_text_fixes text_fixes_of_the_game
#include "../launcher/league_names.c"
#include "../launcher/text_fix.c"
#undef aln_league_names
#undef aln_text_fixes

namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;

namespace {

constexpr size_t kLanguages = 18;
constexpr uint32_t kUnitBytes = 64, kBlockRoom = 0x20000;
constexpr char kVoice[] = " Ingl\xc3\xaas";

bool g_packing_fails = false, g_refused = false;
std::vector<RuntimeFilePatch> g_patches;
std::vector<AlnLeagueNames> g_names;
std::vector<AlnTextFix> g_fixes;
fs::path g_root;

uint32_t Get32(const unsigned char* at) { return at[0] | at[1] << 8 | at[2] << 16 | uint32_t{at[3]} << 24; }
void Put32(unsigned char* at, uint32_t value) {
    for (int i = 0; i < 4; ++i) at[i] = static_cast<unsigned char>(value >> (8 * i));
}

}  // namespace

bool PackingFails() { return g_packing_fails; }

extern "C" const AlnLeagueNames* aln_league_names(const char* build, size_t* count) {
    *count = std::string(build) == "none" ? 0 : g_names.size();
    return *count ? g_names.data() : nullptr;
}
extern "C" const AlnTextFix* aln_text_fixes(const char* build, size_t* count) {
    *count = std::string(build) == "none" ? 0 : g_fixes.size();
    return *count ? g_fixes.data() : nullptr;
}
extern "C" int runtime_file_overlay(const char* guest, uint64_t length, const RuntimeFilePatch* patches, size_t count) {
    if (g_refused || std::string(guest) != "/app0/stream.dat") return -1;
    for (size_t i = 0; i < count; ++i)
        if (patches[i].offset > length || patches[i].size > length - patches[i].offset) return -1;
    g_patches.insert(g_patches.end(), patches, patches + count);
    return 0;
}

namespace {

std::string Letters(std::mt19937& random, size_t count) {
    std::string text;
    while (text.size() < count) text += static_cast<char>('a' + random() % 26);
    return text;
}

struct Language {
    Bytes text, packed;
    std::vector<std::string> words;
    uint32_t units = 0, voice = 0;
    // What the file has instead of what the table says.
    bool other_crc = false, other_type = false, cut_off = false;
};

struct Game {
    bool regional = false;  // league names of its own, and the voice text in two languages
    std::array<Language, kLanguages> languages;
};

void Add(Bytes& text, const unsigned char* key, const std::string& words) {
    text.insert(text.end(), key, key + KEY);
    text.insert(text.end(), 2, 0);
    text.insert(text.end(), words.begin(), words.end());
    text.push_back(0);
}

Bytes Packed(const Bytes& text, int memory_level) {
    z_stream stream{};
    if (deflateInit2(&stream, 9, Z_DEFLATED, 15, memory_level, Z_DEFAULT_STRATEGY) != Z_OK) throw std::runtime_error("no packing");
    Bytes out(deflateBound(&stream, static_cast<uLong>(text.size())));
    stream.next_in = const_cast<unsigned char*>(text.data());
    stream.avail_in = static_cast<uInt>(text.size());
    stream.next_out = out.data();
    stream.avail_out = static_cast<uInt>(out.size());
    const int result = deflate(&stream, Z_FINISH);
    out.resize(stream.total_out);
    deflateEnd(&stream);
    if (result != Z_STREAM_END) throw std::runtime_error("a text does not pack");
    return out;
}
size_t Smallest(const Bytes& text) {
    size_t size = Packed(text, 8).size();
    for (const int level : {9, 7, 6}) size = std::min(size, Packed(text, level).size());
    return size;
}
uint32_t UnitsFor(size_t payload) { return static_cast<uint32_t>((payload + ALN_TEXT_FIX_PAYLOAD + kUnitBytes - 1) / kUnitBytes); }

AlnLeagueNames NamesOf(const Game& game, size_t language) {
    const std::vector<std::string>& words = game.languages[language].words;
    AlnLeagueNames names{};
    names.build = "made up";
    for (size_t i = 0; !game.regional && i < ALN_LEAGUE_NAMES; ++i) names.text[i] = words[i].c_str();
    names.expert = words[18].c_str();
    names.master = words[19].c_str();
    names.legend = words[20].c_str();
    if (game.regional) return names;
    names.remove_core = words[21].c_str();
    names.make_squad = words[22].c_str();
    return names;
}

/// The text a changed language has; empty where the port's own change refuses it.
Bytes Wanted(const Game& game, size_t language) {
    Bytes text = game.languages[language].text;
    const AlnTextFix fix{"made up", 0, 0, 0, 0, 0, game.languages[language].voice};
    if (fix.offset && !aln_text_fix_apply(text.data(), text.size(), &fix)) return {};
    const AlnLeagueNames names = NamesOf(game, language);
    const size_t size = text.size();
    text.resize(size + 4096);
    text.resize(aln_league_names_apply(text.data(), size, text.size(), &names));
    return text;
}

struct Odd {
    const unsigned char *missing = nullptr, *twice = nullptr;
    size_t padding = 0;
};
void Write(Game& game, size_t index, const Odd& odd = {}) {
    std::mt19937 random(static_cast<uint32_t>(100 + index));
    Language& language = game.languages[index];
    language = {};
    for (size_t i = 0; i < 23; ++i) language.words.push_back(Letters(random, 14) + "-" + std::to_string(index));
    language.text.assign(FIRST_TEXT, 0);
    for (size_t i = 0; i < ALN_LEAGUE_NAMES; ++i)
        if (kKeys[i] != odd.missing) Add(language.text, kKeys[i], (game.regional ? "REGION" : "TIER") + std::to_string(i));
    if (odd.twice) Add(language.text, odd.twice, "there already");
    if (game.regional && (index == 4 || index == 14)) {
        const unsigned char key[KEY] = {0xfe, 1, 1, 1};
        language.voice = static_cast<uint32_t>(language.text.size() + HEAD);
        Add(language.text, key, kVoice);
    }
    for (int i = 0; i < 300; ++i) {
        const unsigned char key[KEY] = {0xff, static_cast<unsigned char>(1 + i / 200), static_cast<unsigned char>(1 + i % 200), 1};
        Add(language.text, key, Letters(random, 20));
    }
    const unsigned char last[KEY] = {0xfd, 1, 1, 1};
    Add(language.text, last, Letters(random, odd.padding));
    Put32(&language.text[8], static_cast<uint32_t>(language.text.size()));
    language.packed = Packed(language.text, 8);
    const Bytes wanted = Wanted(game, index);
    language.units = UnitsFor(std::max(language.packed.size(), wanted.empty() ? 0 : Smallest(wanted))) + 2;
}
Game Made(bool regional = false) {
    Game game;
    game.regional = regional;
    for (size_t i = 0; i < kLanguages; ++i) Write(game, i);
    return game;
}
const Game& European() {
    static const Game game = Made();
    return game;
}

/// Leaves the block of a language as large as its released text needs, which is too small for the new ones.
void TakeTheRoom(Game& game, size_t index) {
    Language& language = game.languages[index];
    language.units = UnitsFor(language.packed.size());
    if (Smallest(Wanted(game, index)) + ALN_TEXT_FIX_PAYLOAD <= size_t{language.units} * kUnitBytes)
        throw std::runtime_error("the made-up texts fit after all");
}

uint64_t BlockAt(size_t index) { return (index + 1) * uint64_t{kBlockRoom}; }

struct Answer {
    int done = 0, complete = 0;
    std::string detail;
};
Answer Install(const char* build = "made up", const fs::path& folder = g_root) {
    char detail[1024] = "";
    Answer answer;
    answer.complete = 7;
    answer.done = aln_text_fix_install(aln::Utf8(folder).c_str(), build, &answer.complete, detail, sizeof(detail));
    answer.detail = detail;
    return answer;
}

/// Writes the game's file and the tables that go with it.
void Prepare(const Game& game) {
    g_patches.clear();
    g_names.clear();
    g_fixes.clear();
    Bytes file(BlockAt(kLanguages), 0);
    for (size_t i = 0; i < kLanguages; ++i) {
        const Language& language = game.languages[i];
        const uint32_t id = static_cast<uint32_t>(BlockAt(i) / kUnitBytes);
        const uint32_t fields[] = {id, static_cast<uint32_t>(language.packed.size()), static_cast<uint32_t>(language.text.size()),
                                   language.units, id, language.other_type ? 1u : 0x52415744u};
        AlnLeagueNames names = NamesOf(game, i);
        names.block = language.cut_off ? file.size() - kUnitBytes : BlockAt(i);
        names.zsize = fields[1], names.dsize = fields[2], names.units = fields[3];
        names.crc = static_cast<uint32_t>(crc32(0, language.packed.data(), static_cast<uInt>(language.packed.size()))) ^ (language.other_crc ? 1 : 0);
        g_names.push_back(names);
        if (language.voice) g_fixes.push_back({names.build, names.block, names.zsize, names.dsize, names.units, names.crc, language.voice});
        if (ALN_TEXT_FIX_PAYLOAD + language.packed.size() > kBlockRoom) throw std::runtime_error("a made-up text is too long");
        for (size_t f = 0; f < std::size(fields); ++f) Put32(&file[BlockAt(i) + 4 * f], fields[f]);
        std::copy(language.packed.begin(), language.packed.end(), file.begin() + static_cast<std::ptrdiff_t>(BlockAt(i) + ALN_TEXT_FIX_PAYLOAD));
    }
    std::ofstream out(g_root / "stream.dat", std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    if (!out.flush()) throw std::runtime_error("the made-up game cannot be written");
}

/// What the game reads in each language: N the new texts, - the released block to the byte, X anything else.
std::string Read(const Game& game, const std::vector<RuntimeFilePatch>& patches = g_patches) {
    std::ifstream in(g_root / "stream.dat", std::ios::binary);
    const Bytes released((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Bytes file = released;
    for (const RuntimeFilePatch& patch : patches)
        std::copy_n(static_cast<const unsigned char*>(patch.data), patch.size, file.begin() + static_cast<std::ptrdiff_t>(patch.offset));
    std::string seen;
    for (size_t i = 0; i < kLanguages; ++i) {
        const auto at = static_cast<std::ptrdiff_t>(BlockAt(i));
        if (std::equal(file.begin() + at, file.begin() + at + kBlockRoom, released.begin() + at)) {
            seen += '-';
            continue;
        }
        const uint32_t zsize = Get32(&file[BlockAt(i) + 4]), dsize = Get32(&file[BlockAt(i) + 8]);
        Bytes text(std::min<size_t>(dsize, 1 << 20));
        uLongf size = static_cast<uLongf>(text.size());
        const bool fits = zsize + uint64_t{ALN_TEXT_FIX_PAYLOAD} <= uint64_t{game.languages[i].units} * kUnitBytes;
        const bool reads = fits && !text.empty() && uncompress(text.data(), &size, &file[BlockAt(i) + ALN_TEXT_FIX_PAYLOAD], zsize) == Z_OK;
        seen += reads && size == dsize && text == Wanted(game, i) ? 'N' : 'X';
    }
    return seen;
}

std::string Without(std::initializer_list<size_t> left) {
    std::string wanted(kLanguages, 'N');
    for (const size_t i : left) wanted[i] = '-';
    return wanted;
}

/// Installs the texts of a game: which languages are to be changed, the reason given for the others and, where they are not the
/// numbers of the languages, their places in the table.
std::string Check(const Game& game, const std::string& wanted, const std::string& why = "", std::string left = "") {
    Prepare(game);
    const Answer answer = Install();
    const std::string seen = Read(game);
    if (seen != wanted) return "languages " + seen + ", not " + wanted + ": " + answer.detail;
    const int changed = static_cast<int>(std::ranges::count(wanted, 'N')), done = changed ? changed : -1;
    if (answer.done != done) return "returned " + std::to_string(answer.done) + ", not " + std::to_string(done);
    if (answer.complete != (changed == static_cast<int>(kLanguages))) return "called complete: " + std::to_string(answer.complete);
    std::string numbers;
    for (size_t i = 0; i < kLanguages; ++i)
        if (wanted[i] == '-') numbers += (numbers.empty() ? "" : ", ") + std::to_string(i + 1);
    if (left.empty()) left = numbers;
    if (!left.empty() && answer.detail.find(why + " (" + left + ")") == std::string::npos) return "does not say \"" + why + " (" + left + ")\": " + answer.detail;
    return {};
}

std::string EveryLanguage() {
    if (const std::string seen = Check(European(), Without({})); !seen.empty()) return seen;
    const Answer answer = Install();
    return answer.detail == "18 languages with league and difficulty names" ? "" : "says " + answer.detail;
}

constexpr char kNoRoom[] = "the changed texts do not fit";

std::string OneWithoutRoom() {
    for (size_t i = 0; i < kLanguages; ++i) {
        Game game = European();
        TakeTheRoom(game, i);
        if (const std::string seen = Check(game, Without({i}), kNoRoom); !seen.empty()) return seen;
    }
    return {};
}
std::string SeveralWithoutRoom() {
    for (const auto& [a, b] : {std::pair<size_t, size_t>{0, 17}, std::pair<size_t, size_t>{2, 9}, std::pair<size_t, size_t>{4, 5}}) {
        Game game = European();
        TakeTheRoom(game, a);
        TakeTheRoom(game, b);
        if (const std::string seen = Check(game, Without({a, b}), kNoRoom); !seen.empty()) return seen;
    }
    Game game = European();
    for (size_t i = 0; i < kLanguages; ++i) TakeTheRoom(game, i);
    return Check(game, std::string(kLanguages, '-'), kNoRoom);
}

/// A game whose language 5 needs `over` bytes more than a whole number of units, and has just those units.
Game Tight(size_t over) {
    Game game = European();
    for (size_t padding = 0; padding < 4000; ++padding) {
        Write(game, 5, {nullptr, nullptr, padding});
        const size_t needed = Smallest(Wanted(game, 5)) + ALN_TEXT_FIX_PAYLOAD;
        if (needed % kUnitBytes != over) continue;
        game.languages[5].units = static_cast<uint32_t>(needed / kUnitBytes);
        return game;
    }
    throw std::runtime_error("no made-up text has that length");
}
std::string RoomToTheByte() {
    if (const std::string seen = Check(Tight(0), Without({})); !seen.empty()) return "exactly enough room: " + seen;
    if (const std::string seen = Check(Tight(1), Without({5}), kNoRoom); !seen.empty()) return "one byte short: " + seen;
    return {};
}

std::string AnotherBlock() {
    struct Case {
        const char* why;
        std::function<void(Language&)> change;
    };
    const Case cases[] = {
        {"localization identity mismatch", [](Language& l) { l.other_crc = true; }},
        {"unexpected localization block", [](Language& l) { l.other_type = true; }},
        {"the localization block cannot be read", [](Language& l) { l.cut_off = true; }},
        {"the localization block does not inflate", [](Language& l) { std::fill(l.packed.begin(), l.packed.end(), 0x5a); }},
        {"the localization block does not inflate", [](Language& l) { l.text.push_back(0); }},
    };
    for (const Case& c : cases)
        for (const size_t i : {size_t{0}, size_t{8}, size_t{17}}) {
            Game game = European();
            c.change(game.languages[i]);
            if (const std::string seen = Check(game, Without({i}), c.why); !seen.empty()) return std::string(c.why) + ": " + seen;
        }
    return {};
}

std::string TextsNotAsKnown() {
    for (const Odd& odd : {Odd{kKeys[0]}, Odd{kKeys[17]}, Odd{nullptr, kExpertKey}, Odd{nullptr, kMakeSquadKey}}) {
        Game game = European();
        Write(game, 7, odd);
        if (const std::string seen = Check(game, Without({7}), "the localization text differs"); !seen.empty()) return seen;
    }
    return {};
}

std::string PackingFailsEverywhere() {
    Prepare(European());
    g_packing_fails = true;
    const Answer answer = Install();
    g_packing_fails = false;
    if (answer.done != -1 || answer.complete || !g_patches.empty()) return "returned " + std::to_string(answer.done) + " without packing";
    return answer.detail.starts_with(kNoRoom) ? "" : "says " + answer.detail;
}

std::string InstalledAgain() {
    Game game = European();
    TakeTheRoom(game, 3);
    if (const std::string seen = Check(game, Without({3}), kNoRoom); !seen.empty()) return seen;
    const std::vector<RuntimeFilePatch> first = g_patches;
    if (const Answer again = Install(); again.done != 17 || again.complete) return "the second time returned " + std::to_string(again.done);
    if (const std::string seen = Read(game); seen != Without({3})) return "after a second time languages " + seen;
    if (const std::string seen = Read(game, first); seen != Without({3})) return "the texts laid first are gone: " + seen;
    g_refused = true;
    const Answer refused = Install();
    g_refused = false;
    if (refused.done != -1) return "returned " + std::to_string(refused.done) + " though the overlay was refused";
    const std::string seen = Read(game);
    return seen == Without({3}) ? "" : "after a refused time languages " + seen;
}

std::string RefusedOverlay() {
    Prepare(European());
    g_refused = true;
    const Answer answer = Install();
    g_refused = false;
    if (answer.done != -1) return "returned " + std::to_string(answer.done) + " though the overlay was refused";
    if (answer.complete || answer.detail != "the file overlay was refused") return "says " + answer.detail;
    const std::string seen = Read(European());
    return seen == std::string(kLanguages, '-') ? "" : "languages " + seen;
}

std::string NoGame() {
    Prepare(European());
    if (const Answer answer = Install("none"); answer.done != 0 || answer.complete) return "a build without new texts: " + std::to_string(answer.done);
    if (const Answer answer = Install("made up", g_root / "nowhere"); answer.done != -1 || answer.complete) return "no stream.dat: " + std::to_string(answer.done);
    return g_patches.empty() ? "" : "something is laid over no game";
}

/// The Asian build keeps the names of its region; its Portuguese has two changes in one block, made together or not at all.
std::string RegionalNames() {
    const Game game = Made(true);
    if (const std::string seen = Check(game, Without({})); !seen.empty()) return seen;
    for (size_t i = 0; i < kLanguages; ++i) {
        const Bytes text = Wanted(game, i);
        const std::string words(text.begin(), text.end());
        for (size_t name = 0; name < ALN_LEAGUE_NAMES; ++name)
            if (words.find("REGION" + std::to_string(name)) == std::string::npos) return "a league name of the region is gone";
        if (words.find(kVoice) != std::string::npos) return "the voice text is as released";
    }
    Game odd = game;
    odd.languages[4].voice += 1;
    return Check(odd, Without({4}), "the localization text differs", "1"); // the languages with a voice text come first
}

struct Property {
    const char* name;
    std::string (*check)();
};
constexpr Property kProperties[] = {
    {"every language gets its texts", EveryLanguage},
    {"a language without room stays as released, the others do not", OneWithoutRoom},
    {"several languages without room, up to all of them", SeveralWithoutRoom},
    {"room is counted to the byte", RoomToTheByte},
    {"a block that is not the known one is left alone", AnotherBlock},
    {"a language whose texts are not the known ones is left alone", TextsNotAsKnown},
    {"nothing is laid when nothing can be packed", PackingFailsEverywhere},
    {"texts installed again keep the earlier ones readable", InstalledAgain},
    {"a refused overlay changes no language", RefusedOverlay},
    {"no game, no texts", NoGame},
    {"the names of a region stay, two changes of one language go together", RegionalNames},
};
struct Proof {
    const char* mutant;
    std::string (*check)();
    const char* symptom;
};
constexpr Proof kProofs[] = {
    {"one-language-stops-all", OneWithoutRoom, "languages ------------------, not -NNNN"},
    {"failed-language-half-written", OneWithoutRoom, "languages XNNNNNNNNNNNNNNNNN"},
    {"left-out-in-silence", OneWithoutRoom, "does not say"},
    {"some-called-complete", OneWithoutRoom, "called complete: 1"},
    {"none-changed-is-fine", SeveralWithoutRoom, "returned 0, not -1"},
    {"one-byte-too-many", RoomToTheByte, "languages NNNNNXNNNN"},
    {"identity-not-compared", AnotherBlock, "localization identity mismatch: languages NNNN"},
    {"block-not-compared", AnotherBlock, "unexpected localization block: languages NNNN"},
    {"other-texts-written", TextsNotAsKnown, "languages NNNNNNNXNNNN"},
    {"earlier-texts-dropped", InstalledAgain, "the texts laid first are gone: XXX-XXXX"},
    {"refusal-not-noticed", RefusedOverlay, "returned 18 though the overlay was refused"},
};

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_root = fs::temp_directory_path() / ("aln-text-languages-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(g_root)) return std::puts("FAIL: no temporary folder"), 2;
    std::map<std::string (*)(), std::string> baselines;
    std::map<std::string (*)(), const char*> names;
    for (const Property& p : kProperties) baselines[p.check] = CheckProperty(p.name, p.check), names[p.check] = p.name;
    for (const Proof& proof : kProofs)
        CheckMutant({proof.mutant, names[proof.check], proof.symptom}, baselines[proof.check], [&] {
            const ActiveMutant active(proof.mutant);
            return proof.check();
        });
    std::error_code ec;
    fs::remove_all(g_root, ec);
    std::printf("text languages: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
