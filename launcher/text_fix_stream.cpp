#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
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

std::vector<Storage> g_storage;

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

}  // namespace

extern "C" int aln_text_fix_install(const char *app0, const char *build_key, char *detail, size_t detail_size) {
    const std::vector<TextBlock> blocks = BlocksOf(build_key);
    const size_t count = blocks.size();
    if (!count) return 0;
    if (!app0 || !*app0) return Fail(detail, detail_size, "no game folder");
    const std::filesystem::path archive = aln::PathFromUtf8(app0) / "stream.dat";
    std::error_code ec;
    const uint64_t stream_size = std::filesystem::file_size(archive, ec);
    if (ec) return Fail(detail, detail_size, "stream.dat cannot be read");
    std::ifstream file(archive, std::ios::binary);

    std::vector<Storage> storage(count);
    std::vector<RuntimeFilePatch> patches;
    patches.reserve(count * 2);
    for (size_t i = 0; i < count; ++i) {
        const TextBlock &fix = blocks[i];
        const uint64_t capacity = static_cast<uint64_t>(fix.units) * kUnit - ALN_TEXT_FIX_PAYLOAD;
        uint32_t header[6];
        if (fix.block + static_cast<uint64_t>(fix.units) * kUnit > stream_size ||
            !ReadAt(file, fix.block, header, sizeof(header)))
            return Fail(detail, detail_size, "the localization block cannot be read");
        const uint32_t id = static_cast<uint32_t>(fix.block / kUnit);
        if (header[0] != id || header[4] != id || header[5] != kLocalizationType || header[1] != fix.zsize ||
            header[2] != fix.dsize || header[3] != fix.units)
            return Fail(detail, detail_size, "unexpected localization block");
        std::vector<unsigned char> compressed(fix.zsize);
        if (!ReadAt(file, fix.block + ALN_TEXT_FIX_PAYLOAD, compressed.data(), compressed.size()) ||
            crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) != fix.crc)
            return Fail(detail, detail_size, "localization identity mismatch");
        std::vector<unsigned char> text(fix.dsize);
        uLongf inflated = fix.dsize;
        if (uncompress(text.data(), &inflated, compressed.data(), static_cast<uLong>(compressed.size())) != Z_OK ||
            inflated != fix.dsize)
            return Fail(detail, detail_size, "the localization block does not inflate");
        if (!Change(text, fix))
            return Fail(detail, detail_size, "the localization text differs");
        if (!DeflateInto(text, static_cast<size_t>(capacity), storage[i].payload))
            return Fail(detail, detail_size, "the fixed localization block does not fit");
        storage[i].sizes[0] = static_cast<uint32_t>(storage[i].payload.size());
        storage[i].sizes[1] = static_cast<uint32_t>(text.size());
    }
    g_storage = std::move(storage);
    for (size_t i = 0; i < count; ++i) {
        patches.push_back({blocks[i].block + 4, 8, g_storage[i].sizes});
        patches.push_back({blocks[i].block + ALN_TEXT_FIX_PAYLOAD, g_storage[i].sizes[0], g_storage[i].payload.data()});
    }
    if (runtime_file_overlay("/app0/stream.dat", stream_size, patches.data(), patches.size()) != 0)
        return Fail(detail, detail_size, "the file overlay was refused");
    if (detail && detail_size) std::snprintf(detail, detail_size, "%zu languages%s", count, blocks[0].fix ? ", with the Portuguese voice language texts" : " with league and difficulty names");
    return static_cast<int>(count);
}
