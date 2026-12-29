#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <list>
#include <string>
#include <vector>

#include <zlib.h>

#include "runtime.h"
#include "league_names.h"
#include "text_fix.h"
#include "utf8.h"

namespace {

constexpr uint32_t kLocalizationType = 0x52415744u;  // "DWAR"
constexpr uint32_t kUnit = 64;
constexpr size_t kNamesRoom = 1024;

struct TextBlock {
    uint64_t block;
    uint32_t zsize, dsize, units, crc;
    const AlnTextFix *fix;
    const AlnLeagueNames *names;
};

struct Storage {
    std::vector<unsigned char> payload;
    uint32_t sizes[2] = {0, 0};  // compressed and inflated, as the block's header has them
};

int Fail(char *detail, size_t size, const std::string &text) {
    if (detail && size) std::snprintf(detail, size, "%s", text.c_str());
    return -1;
}

bool ReadAt(std::ifstream &file, uint64_t offset, void *data, size_t size) {
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    file.read(static_cast<char *>(data), static_cast<std::streamsize>(size));
    return file && file.gcount() == static_cast<std::streamsize>(size);
}

// Which memory level packs a text block best depends on the language.
bool DeflateInto(const std::vector<unsigned char> &data, size_t capacity, std::vector<unsigned char> &out) {
    for (const int memory_level : {8, 9, 7, 6}) {
        z_stream stream{};
        if (deflateInit2(&stream, 9, Z_DEFLATED, 15, memory_level, Z_DEFAULT_STRATEGY) != Z_OK) return false;
        out.resize(deflateBound(&stream, static_cast<uLong>(data.size())));
        stream.next_in = const_cast<unsigned char *>(data.data());
        stream.avail_in = static_cast<uInt>(data.size());
        stream.next_out = out.data();
        stream.avail_out = static_cast<uInt>(out.size());
        const int result = deflate(&stream, Z_FINISH);
        out.resize(stream.total_out);
        deflateEnd(&stream);
        if (result == Z_STREAM_END && out.size() <= capacity) return true;
    }
    return false;
}

std::vector<TextBlock> BlocksOf(const char *build) {
    std::vector<TextBlock> blocks;
    size_t count = 0;
    const AlnTextFix *fixes = aln_text_fixes(build, &count);
    for (size_t i = 0; i < count; ++i)
        blocks.push_back({fixes[i].block, fixes[i].zsize, fixes[i].dsize, fixes[i].units, fixes[i].crc, &fixes[i], nullptr});
    const AlnLeagueNames *names = aln_league_names(build, &count);
    for (size_t i = 0; i < count; ++i) {
        const auto same = std::ranges::find(blocks, names[i].block, &TextBlock::block);
        if (same != blocks.end()) same->names = &names[i];
        else blocks.push_back({names[i].block, names[i].zsize, names[i].dsize, names[i].units, names[i].crc, nullptr, &names[i]});
    }
    return blocks;
}

bool Change(std::vector<unsigned char> &text, const TextBlock &block) {
    if (block.fix && !aln_text_fix_apply(text.data(), text.size(), block.fix)) return false;
    if (!block.names) return true;
    const size_t size = text.size();
    text.resize(size + kNamesRoom);
    const size_t changed = aln_league_names_apply(text.data(), size, text.size(), block.names);
    text.resize(changed);
    return changed != 0;
}

// Packs one language with its new texts; what is in the way otherwise, and then `packed` is not to be used.
const char *Pack(std::ifstream &file, uint64_t stream_size, const TextBlock &fix, Storage &packed) {
    const uint64_t capacity = static_cast<uint64_t>(fix.units) * kUnit - ALN_TEXT_FIX_PAYLOAD;
    uint32_t header[6];
    if (fix.block + static_cast<uint64_t>(fix.units) * kUnit > stream_size ||
        !ReadAt(file, fix.block, header, sizeof(header)))
        return "the localization block cannot be read";
    const uint32_t id = static_cast<uint32_t>(fix.block / kUnit);
    if (header[0] != id || header[4] != id || header[5] != kLocalizationType || header[1] != fix.zsize ||
        header[2] != fix.dsize || header[3] != fix.units)
        return "unexpected localization block";
    std::vector<unsigned char> compressed(fix.zsize);
    if (!ReadAt(file, fix.block + ALN_TEXT_FIX_PAYLOAD, compressed.data(), compressed.size()) ||
        crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) != fix.crc)
        return "localization identity mismatch";
    std::vector<unsigned char> text(fix.dsize);
    uLongf inflated = fix.dsize;
    if (uncompress(text.data(), &inflated, compressed.data(), static_cast<uLong>(compressed.size())) != Z_OK ||
        inflated != fix.dsize)
        return "the localization block does not inflate";
    if (!Change(text, fix)) return "the localization text differs";
    if (!DeflateInto(text, static_cast<size_t>(capacity), packed.payload)) return "the changed texts do not fit";
    packed.sizes[0] = static_cast<uint32_t>(packed.payload.size());
    packed.sizes[1] = static_cast<uint32_t>(text.size());
    return nullptr;
}

// The languages left as they are, by their place in the table, under what was in the way.
struct Left {
    const char *why;
    std::string languages;
};

void Leave(std::vector<Left> &left, const char *why, size_t language) {
    const auto same = std::ranges::find_if(left, [&](const Left &entry) { return entry.why == std::string(why); });
    Left &entry = same != left.end() ? *same : left.emplace_back(Left{why, {}});
    entry.languages += (entry.languages.empty() ? "" : ", ") + std::to_string(language + 1);
}

std::string Describe(const std::vector<Left> &left) {
    std::string text;
    for (const Left &entry : left) text += (text.empty() ? "" : "; ") + std::string(entry.why) + " (" + entry.languages + ")";
    return text;
}

}  // namespace

extern "C" int aln_text_fix_install(const char *app0, const char *build_key, int *complete, char *detail, size_t detail_size) {
    if (complete) *complete = 0;
    const std::vector<TextBlock> blocks = BlocksOf(build_key);
    const size_t count = blocks.size();
    if (!count) return 0;
    if (!app0 || !*app0) return Fail(detail, detail_size, "no game folder");
    const std::filesystem::path archive = aln::PathFromUtf8(app0) / "stream.dat";
    std::error_code ec;
    const uint64_t stream_size = std::filesystem::file_size(archive, ec);
    if (ec) return Fail(detail, detail_size, "stream.dat cannot be read");
    std::ifstream file(archive, std::ios::binary);

    // The overlay keeps pointers to these bytes for as long as the game runs.
    static std::list<Storage> served;
    const size_t kept = served.size();
    std::vector<RuntimeFilePatch> patches;
    patches.reserve(count * 2);
    std::vector<Left> left;
    size_t changed = 0;
    for (size_t i = 0; i < count; ++i) {
        Storage packed;
        if (const char *why = Pack(file, stream_size, blocks[i], packed)) {
            Leave(left, why, i);
            continue;
        }
        const Storage &storage = served.emplace_back(std::move(packed));
        patches.push_back({blocks[i].block + 4, 8, storage.sizes});
        patches.push_back({blocks[i].block + ALN_TEXT_FIX_PAYLOAD, storage.sizes[0], storage.payload.data()});
        ++changed;
    }
    if (!changed) return Fail(detail, detail_size, Describe(left));
    if (runtime_file_overlay("/app0/stream.dat", stream_size, patches.data(), patches.size()) != 0) {
        served.resize(kept);
        return Fail(detail, detail_size, "the file overlay was refused");
    }
    if (complete) *complete = left.empty();
    std::string done = std::to_string(changed);
    if (!left.empty()) done += " of " + std::to_string(count);
    done += blocks[0].fix ? " languages, with the Portuguese voice language texts" : " languages with league and difficulty names";
    if (!left.empty()) done += "; as released: " + Describe(left);
    if (detail && detail_size) std::snprintf(detail, detail_size, "%s", done.c_str());
    return static_cast<int>(changed);
}
