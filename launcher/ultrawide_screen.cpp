#include "ultrawide_screen.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include <zlib.h>

#include "aln_ultrawide.h"
#include "runtime.h"
#include "utf8.h"

namespace {

constexpr uint32_t kSceneType = 0x53434E45u;  // "ENCS"
constexpr uint32_t kUnit = 64;
constexpr double kRetailAspect = 16.0 / 9.0;
constexpr uint32_t kMatrixRecord[2] = {1, 72};

const AlnMenuScreenPiece kPieces[] = {
    {"CUSA00062-1.00", 0x1ad7b680u, 179, 568, 4, 0xde5bcfb9u, 0x40},
    {"CUSA00062-1.00", 0x1ad79480u, 179, 568, 4, 0xfe243c67u, 0x40},
    {"CUSA00062-1.00", 0x1ad61a00u, 179, 568, 4, 0xae142dc0u, 0x40},
    {"CUSA00062-1.06", 0x1c03c8c0u, 179, 568, 4, 0xde5bcfb9u, 0x40},
    {"CUSA00062-1.06", 0x1c03a6c0u, 179, 568, 4, 0xfe243c67u, 0x40},
    {"CUSA00062-1.06", 0x1c022c40u, 179, 568, 4, 0xae142dc0u, 0x40},
    {"CUSA04430-1.00", 0x1bad0780u, 179, 568, 4, 0xde5bcfb9u, 0x40},
    {"CUSA04430-1.00", 0x1bace580u, 179, 568, 4, 0xfe243c67u, 0x40},
    {"CUSA04430-1.00", 0x1bab6b00u, 179, 568, 4, 0xae142dc0u, 0x40},
};

struct Storage {
    std::vector<unsigned char> payload;
    uint32_t zsize = 0;
    uint32_t dsize = 0;
};

struct Edited {
    std::vector<unsigned char> payload;
    uint32_t dsize = 0;
    AlnMenuScreenScale scale = {};
};

using Produce = bool (*)(const std::vector<unsigned char> &original, AlnMenuScreenScale scale, size_t capacity, Edited &out);

bool Compress(const std::vector<unsigned char> &scene, size_t capacity, std::vector<unsigned char> &packed) {
    uLongf size = compressBound(static_cast<uLong>(scene.size()));
    packed.resize(size);
    if (compress2(packed.data(), &size, scene.data(), static_cast<uLong>(scene.size()), 9) != Z_OK || size > capacity) return false;
    packed.resize(size);
    return true;
}

std::array<Storage, ALN_MENU_SCREEN_PIECES> g_storage;

float ReadFloat(const std::vector<unsigned char> &data, size_t at) {
    float value;
    std::memcpy(&value, data.data() + at, sizeof(value));
    return value;
}

void WriteFloat(std::vector<unsigned char> &data, size_t at, float value) {
    std::memcpy(data.data() + at, &value, sizeof(value));
}

bool HasMatrixRecord(const std::vector<unsigned char> &scene, size_t at) {
    uint32_t record[2];
    std::memcpy(record, scene.data() + at - sizeof(record), sizeof(record));
    return !std::memcmp(record, kMatrixRecord, sizeof(record));
}

bool ReadAt(std::ifstream &file, uint64_t offset, void *data, size_t size) {
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    file.read(static_cast<char *>(data), static_cast<std::streamsize>(size));
    return file && file.gcount() == static_cast<std::streamsize>(size);
}

int Report(char *detail, size_t size, int result, const std::string &text) {
    if (detail && size) std::snprintf(detail, size, "%s", text.c_str());
    return result;
}

bool ProduceMenuScreen(const std::vector<unsigned char> &original, AlnMenuScreenScale scale, size_t capacity, Edited &out) {
    std::vector<unsigned char> scene = original;
    if (!aln::ScaleMenuScreen(scene, scale.x, scale.y) || !Compress(scene, capacity, out.payload)) return false;
    out.dsize = static_cast<uint32_t>(scene.size());
    out.scale = scale;
    return true;
}

// Reads each piece from the user's stream.dat, checks it against the table, edits it, and serves the result through the
// overlay; nothing is registered unless every piece passes. `scale` is set to the scale the first piece used.
int InstallScenes(const AlnMenuScreenPiece *pieces, Storage *storage, size_t count, Produce produce, AlnMenuScreenScale &scale,
                  const char *app0, char *detail, size_t detail_size, const std::string &what) {
    if (!app0 || !*app0) return Report(detail, detail_size, -1, "no game folder");
    const std::filesystem::path archive = aln::PathFromUtf8(app0) / "stream.dat";
    std::error_code ec;
    const uint64_t stream_size = std::filesystem::file_size(archive, ec);
    if (ec) return Report(detail, detail_size, -1, "stream.dat cannot be read");
    std::ifstream file(archive, std::ios::binary);
    std::vector<Storage> staged(count);
    AlnMenuScreenScale used = {};
    for (size_t i = 0; i < count; ++i) {
        const AlnMenuScreenPiece &piece = pieces[i];
        uint32_t header[6];
        const uint32_t id = static_cast<uint32_t>(piece.offset / kUnit);
        if (piece.offset + uint64_t(piece.units) * kUnit > stream_size || !ReadAt(file, piece.offset, header, sizeof(header)) ||
            header[0] != id || header[4] != id || header[5] != kSceneType || header[1] != piece.zsize ||
            header[2] != piece.dsize || header[3] != piece.units)
            return Report(detail, detail_size, -1, "unexpected " + what + " block");
        std::vector<unsigned char> compressed(piece.zsize), scene(piece.dsize);
        uLongf inflated = piece.dsize;
        if (!ReadAt(file, piece.offset + piece.payload_offset, compressed.data(), compressed.size()) ||
            crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) != piece.crc ||
            uncompress(scene.data(), &inflated, compressed.data(), piece.zsize) != Z_OK || inflated != piece.dsize)
            return Report(detail, detail_size, -1, what + " identity mismatch");
        Edited edited;
        if (!produce(scene, scale, uint64_t(piece.units) * kUnit - piece.payload_offset, edited))
            return Report(detail, detail_size, -1, "the changed " + what + " is not valid or does not fit its block");
        staged[i].payload = std::move(edited.payload);
        staged[i].zsize = static_cast<uint32_t>(staged[i].payload.size());
        staged[i].dsize = edited.dsize;
        if (!i) used = edited.scale;
    }
    for (size_t i = 0; i < count; ++i) storage[i] = std::move(staged[i]);
    std::vector<RuntimeFilePatch> patches(3 * count);
    for (size_t i = 0; i < count; ++i) {
        patches[3 * i] = {pieces[i].offset + 4, 4, &storage[i].zsize};
        patches[3 * i + 1] = {pieces[i].offset + 8, 4, &storage[i].dsize};
        patches[3 * i + 2] = {pieces[i].offset + pieces[i].payload_offset, storage[i].zsize, storage[i].payload.data()};
    }
    if (runtime_file_overlay("/app0/stream.dat", stream_size, patches.data(), patches.size()) != 0)
        return Report(detail, detail_size, -1, "the file overlay was refused");
    scale = used;
    return 1;
}

} // namespace

namespace aln {

bool ScaleMenuScreen(std::vector<unsigned char> &scene, double scale_x, double scale_y) {
    if (scene.size() != kMenuScreenSize || !std::isfinite(scale_x) || !std::isfinite(scale_y) || scale_x <= 1.0 || scale_x > 8.0 ||
        scale_y <= 0.1 || scale_y >= 1.0)
        return false;
    for (size_t at : kMenuScreenNodeScalesX)
        if (!HasMatrixRecord(scene, at) || ReadFloat(scene, at) != 1.0f) return false;
    for (size_t at : kMenuScreenNodeScalesY)
        if (ReadFloat(scene, at) != 1.0f) return false;
    const float min_x = ReadFloat(scene, kMenuScreenBoundsX[0]), max_x = ReadFloat(scene, kMenuScreenBoundsX[1]);
    if (!(min_x < 0.0f) || min_x != -max_x) return false;
    for (size_t at : kMenuScreenNodeScalesX) WriteFloat(scene, at, static_cast<float>(scale_x));
    for (size_t at : kMenuScreenNodeScalesY) WriteFloat(scene, at, static_cast<float>(scale_y));
    for (size_t at : kMenuScreenBoundsX) WriteFloat(scene, at, static_cast<float>(ReadFloat(scene, at) * scale_x));
    for (size_t at : kMenuScreenBoundsY) WriteFloat(scene, at, static_cast<float>(ReadFloat(scene, at) * scale_y));
    return true;
}

} // namespace aln

extern "C" const AlnMenuScreenPiece *aln_menu_screen_pieces(const char *build) {
    for (size_t i = 0; build && i + ALN_MENU_SCREEN_PIECES <= std::size(kPieces); i += ALN_MENU_SCREEN_PIECES)
        if (!std::strcmp(kPieces[i].build, build)) return &kPieces[i];
    return nullptr;
}

extern "C" AlnMenuScreenScale aln_menu_screen_scale(int width, int height) {
    if (!aln_ultrawide_active(width, height)) return {1.0, 1.0};
    const double aspect = aln_ultrawide_aspect(width, height), zoom = std::sqrt((1.0 + kRetailAspect) / (1.0 + aspect));
    return {aspect / kRetailAspect * zoom, zoom};
}

extern "C" int aln_ultrawide_menu_screen_install(const char *app0, const char *build_key, int width, int height,
                                                 char *detail, size_t detail_size) {
    const AlnMenuScreenScale scale = aln_menu_screen_scale(width, height);
    if (scale.x <= 1.0) return Report(detail, detail_size, 0, "not wider than 16:9");
    const AlnMenuScreenPiece *pieces = aln_menu_screen_pieces(build_key);
    if (!pieces) return Report(detail, detail_size, -1, "not a supported build");
    AlnMenuScreenScale used = scale;
    const int result = InstallScenes(pieces, g_storage.data(), g_storage.size(), ProduceMenuScreen, used, app0, detail,
                                     detail_size, "menu screen");
    if (result != 1) return result;
    char text[64];
    std::snprintf(text, sizeof(text), "menu screen scale x%.4f y%.4f", used.x, used.y);
    return Report(detail, detail_size, 1, text);
}
