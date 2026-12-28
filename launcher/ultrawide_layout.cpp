#include "ultrawide_layout.h"

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <list>
#include <string_view>

#include <zlib.h>

#include "aln_ultrawide.h"
#include "controller_prompts.h"
#include "runtime.h"
#include "utf8.h"

namespace {

constexpr uint32_t kScriptType = 0x53435249u;  // "IRCS"
constexpr uint32_t kUnit = 64;
constexpr size_t kSourceOffset = 0x18;
constexpr char kRetailLeft[] = "-1.78";
constexpr char kRetailRight[] = "1.78";

struct Token {
    size_t begin = 0, end = 0;
};

class Cursor {
public:
    Cursor(std::string_view text, size_t at) : text_(text), at_(at) {}

    bool Field(std::string_view key, Token &value) {
        Skip();
        if (text_.compare(at_, key.size(), key) != 0) return false;
        at_ += key.size();
        Skip();
        if (at_ >= text_.size() || text_[at_] != '=') return false;
        ++at_;
        Skip();
        value.begin = at_;
        if (at_ < text_.size() && text_[at_] == '"') {
            const size_t close = text_.find('"', at_ + 1);
            if (close == std::string_view::npos) return false;
            at_ = close + 1;
        } else {
            while (at_ < text_.size() && (std::isdigit(static_cast<unsigned char>(text_[at_])) || text_[at_] == '-' ||
                                          text_[at_] == '.'))
                ++at_;
        }
        value.end = at_;
        Skip();
        if (at_ >= text_.size() || text_[at_] != ',' || value.end == value.begin) return false;
        ++at_;
        return true;
    }

private:
    void Skip() {
        while (at_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[at_]))) ++at_;
    }

    std::string_view text_;
    size_t at_;
};

std::string_view Slice(std::string_view text, const Token &token) {
    return text.substr(token.begin, token.end - token.begin);
}

std::string Number(double value, int decimals) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
    return buffer;
}

// The widened text must compress into the original block: Lua keeps a line's meaning without its indentation, except
// inside long brackets and escaped line breaks.
bool DropIndentation(std::string &text) {
    if (text.find("[[") != std::string::npos || text.find("[=") != std::string::npos ||
        text.find("\\\n") != std::string::npos)
        return false;
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        out.push_back(text[i]);
        if (text[i] != '\n') continue;
        while (i + 1 < text.size() && (text[i + 1] == ' ' || text[i + 1] == '\t')) ++i;
    }
    text.swap(out);
    return true;
}

bool Inflate(const unsigned char *data, size_t size, size_t expected, std::vector<unsigned char> &out) {
    out.resize(expected);
    uLongf inflated = static_cast<uLongf>(expected);
    return uncompress(out.data(), &inflated, data, static_cast<uLong>(size)) == Z_OK && inflated == expected;
}

bool Deflate(const std::vector<unsigned char> &data, std::vector<unsigned char> &out) {
    uLongf size = compressBound(static_cast<uLong>(data.size()));
    out.resize(size);
    if (compress2(out.data(), &size, data.data(), static_cast<uLong>(data.size()), 9) != Z_OK) return false;
    out.resize(size);
    return true;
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

struct Storage {
    std::vector<unsigned char> payload;
    uint32_t zsize = 0;
    uint32_t dsize = 0;
};

// Writes a changed layout back in the length it had.
bool Store(std::vector<unsigned char> &payload, size_t source_offset, std::string &edited) {
    const size_t length = payload.size() - source_offset;
    if (!DropIndentation(edited)) return false;
    while (!edited.empty() && std::isspace(static_cast<unsigned char>(edited.back()))) edited.pop_back();
    if (edited.size() > length) return false;
    edited.append(length - edited.size(), ' ');
    std::memcpy(payload.data() + source_offset, edited.data(), edited.size());
    return true;
}

struct DifficultyBox {
    const char *name, *from[4], *to[4], *height; // left, right, top, bottom
};
struct DifficultyIcon {
    const char *name, *top, *bottom;
};

// The places 1.06 gives the same boxes for its six rows.
constexpr DifficultyBox kDifficultyBoxes[] = {
    {"\"Icon1\"", {"-1.63625", "-1.48625", "0.5925", "0.4425"}, {"-1.59625", "-1.48625", "0.5925", "0.4825"}, "0.11"},
    {"\"Icon2\"", {"-1.63625", "-1.48625", "0.4425", "0.2925"}, {"-1.59625", "-1.48625", "0.4825", "0.3725"}, "0.11"},
    {"\"Icon3\"", {"-1.63625", "-1.48625", "0.2925", "0.1425"}, {"-1.59625", "-1.48625", "0.3725", "0.2625"}, "0.11"},
    {"\"Box1_Item\"", {"-1.47625", "-0.50125", "0.5925", "0.4425"}, {"-1.47625", "-0.50125", "0.5925", "0.4825"}, "0.11"},
    {"\"Box1\"", {"-1.47625", "-0.50125", "0.5925", "-0.0325"}, {"-1.47625", "-0.50125", "0.5925", "-0.3125"}, "0.905"},
    {"\"Difficulty_Image\"", {"-1.57", "0.191", "0.07625", "-0.82375"}, {"-1.56", "-0.079", "-0.08375", "-0.82375"}, "0.74"},
};
// One place for each row, by a name the scripts of 1.00 and CUSA04430 can build.
constexpr DifficultyIcon kDifficultyIcons[] = {
    {"\"Icon1_1\"", "0.5925", "0.4825"}, {"\"Icon1_2\"", "0.4825", "0.3725"}, {"\"Icon1_3\"", "0.3725", "0.2625"},
    {"\"Icon1_4\"", "0.2625", "0.1525"}, {"\"Icon1_5\"", "0.1525", "0.0425"}, {"\"Icon1_6\"", "0.0425", "-0.0675"},
};

constexpr char kStatusBoxes[] =
    ",\n{ box_page = \"Menu_Player\", box_name = \"Stats_Text\", left = 0.65, right = 1.43, top = -0.48, bottom = -0.69,\n"
    "align_horz = HORZ_LEFT, align_vert = VERT_TOP, type = LINE_MULTI, line_height = 0.06, line_spacing_factor = 1.1 }"
    ",\n{ box_page = \"Menu_Player\", box_name = \"Value\", left = 0.73, right = 1.54, top = -0.48, bottom = -0.69,\n"
    "align_horz = HORZ_RIGHT, align_vert = VERT_TOP, type = LINE_MULTI, line_height = 0.06, line_spacing_factor = 1.1 }";

} // namespace

namespace aln {

bool WidenMenuLayout(std::vector<unsigned char> &payload, size_t source_offset, double half_width,
                     UltrawideLayoutCount &count, std::string &error) {
    count = {};
    if (source_offset > payload.size() || !std::isfinite(half_width) || half_width <= ALN_ULTRAWIDE_RETAIL_HALF_WIDTH ||
        half_width >= 10.0) {
        error = "invalid layout or width";
        return false;
    }
    const std::string original(payload.begin() + static_cast<std::ptrdiff_t>(source_offset), payload.end());
    const std::string_view text(original);
    const std::string right = Number(half_width, 2), left = "-" + right;
    std::string edited;
    edited.reserve(text.size());
    size_t copied = 0;
    for (size_t at = text.find("box_page"); at != std::string_view::npos; at = text.find("box_page", at + 1)) {
        Cursor cursor(text, at);
        Token page, name, l, r, t, b;
        if (!cursor.Field("box_page", page) || !cursor.Field("box_name", name) || !cursor.Field("left", l) ||
            !cursor.Field("right", r) || !cursor.Field("top", t) || !cursor.Field("bottom", b))
            continue;
        const std::string_view box = Slice(text, name);
        const bool backdrop = box == "\"Background\"";
        const bool bar = box == "\"Bar_Background\"" || box == "\"Bottom_Bar\"";
        const std::string_view owner = Slice(text, page);
        if ((!backdrop && !bar) || (backdrop && (owner == "\"Menu_Title\"" || owner == "\"Menu_Country_Ranking\"")) || Slice(text, l) != kRetailLeft ||
            Slice(text, r) != kRetailRight)
            continue;
        edited.append(text.substr(copied, l.begin - copied)).append(left);
        edited.append(text.substr(l.end, r.begin - l.end)).append(right);
        copied = r.end;
        ++(backdrop ? count.backdrops : count.bars);
    }
    if (!count.backdrops && !count.bars) {
        error = "no full-width menu box";
        return false;
    }
    edited.append(text.substr(copied));
    if (Store(payload, source_offset, edited)) return true;
    count = {};
    error = "the widened layout does not fit";
    return false;
}

bool FitSixDifficulties(std::vector<unsigned char> &payload, size_t source_offset, std::string &error) {
    error = "the difficulty screen's boxes are not the known ones";
    if (source_offset > payload.size()) return false;
    const std::string original(payload.begin() + static_cast<std::ptrdiff_t>(source_offset), payload.end());
    const std::string_view text(original);
    std::string edited;
    size_t copied = 0, boxes = 0;
    for (size_t at = text.find("box_page"); at != std::string_view::npos; at = text.find("box_page", at + 1)) {
        Cursor cursor(text, at);
        Token page, name, field[4], height;
        if (!cursor.Field("box_page", page) || Slice(text, page) != "\"Menu_Mission_Difficulty\"" ||
            !cursor.Field("box_name", name))
            continue;
        const DifficultyBox *box = nullptr;
        for (const DifficultyBox &known : kDifficultyBoxes)
            if (Slice(text, name) == known.name) box = &known;
        if (!box) continue;
        const size_t begin = text.rfind('{', at), end = text.find('}', at), line = text.find("line_height", at);
        if (begin < copied || end == std::string_view::npos || line > end || !cursor.Field("left", field[0]) ||
            !cursor.Field("right", field[1]) || !cursor.Field("top", field[2]) || !cursor.Field("bottom", field[3]) ||
            !Cursor(text, line).Field("line_height", height))
            return false;
        for (int i = 0; i < 4; ++i)
            if (Slice(text, field[i]) != box->from[i]) return false;
        const auto write = [&](std::string_view as, const char *const (&to)[4], const char *tall) {
            edited.append(text.substr(begin, name.begin - begin)).append(as);
            size_t from = name.end;
            for (int i = 0; i < 4; ++i) {
                edited.append(text.substr(from, field[i].begin - from)).append(to[i]);
                from = field[i].end;
            }
            edited.append(text.substr(from, height.begin - from)).append(tall);
            edited.append(text.substr(height.end, end + 1 - height.end));
        };
        edited.append(text.substr(copied, begin - copied));
        write(box->name, box->to, box->height);
        if (box == &kDifficultyBoxes[0]) {
            for (const DifficultyIcon &icon : kDifficultyIcons) {
                edited.append(",\n");
                write(icon.name, {box->to[0], box->to[1], icon.top, icon.bottom}, box->height);
            }
        }
        copied = end + 1;
        ++boxes;
    }
    if (boxes != std::size(kDifficultyBoxes)) return false;
    edited.append(text.substr(copied));
    if (Store(payload, source_offset, edited)) return true;
    error = "the difficulty screen's boxes do not fit";
    return false;
}

bool AddStatusCounters(std::vector<unsigned char> &payload, size_t source_offset, std::string &error) {
    error = "the status page's boxes are not the known ones";
    if (source_offset > payload.size()) return false;
    std::string text(payload.begin() + static_cast<std::ptrdiff_t>(source_offset), payload.end());
    if (text.find("\"STATS_LIST\"") != std::string::npos) return true;
    const size_t known = text.find("\"INVASION_DATA\""), end = text.find('}', known);
    if (known == std::string::npos || end == std::string::npos || text.find("\"INVASION_DATA\"", end) != std::string::npos)
        return false;
    text.insert(end + 1, kStatusBoxes);
    if (Store(payload, source_offset, text)) return true;
    error = "the status page's boxes do not fit";
    return false;
}

int FitMenuBoxes(std::vector<unsigned char> &payload, size_t source_offset, int wanted, std::string &lost) {
    std::string error;
    lost.clear();
    if ((wanted & ALN_LAYOUT_DIFFICULTIES) && !FitSixDifficulties(payload, source_offset, error))
        wanted &= ~ALN_LAYOUT_DIFFICULTIES, lost = error;
    if ((wanted & ALN_LAYOUT_STATUS) && !AddStatusCounters(payload, source_offset, error))
        wanted &= ~ALN_LAYOUT_STATUS, lost += (lost.empty() ? "" : "; ") + error;
    return wanted;
}

} // namespace aln

extern "C" int aln_menu_layout_install(const char *app0, const char *build_key, int width, int height, int xbox_layout,
                                       int *boxes, char *detail, size_t detail_size) {
    int fitted = boxes ? *boxes : 0;
    if (boxes) *boxes = 0;
    const double half_width = aln_ultrawide_box_half_width(width, height);
    if (half_width <= 0 && !fitted) return Report(detail, detail_size, 0, "not wider than 16:9");
    size_t count = 0;
    const AlnControllerScenePatch *table = AlnControllerScenePatches(&count);
    const AlnControllerScenePatch *block = nullptr;
    for (size_t i = 0; build_key && i < count; ++i)
        if (!std::strcmp(table[i].build, build_key) && !std::strcmp(table[i].name, "menu_layout")) block = &table[i];
    if (!block) return Report(detail, detail_size, -1, "not a supported build");
    if (!app0 || !*app0) return Report(detail, detail_size, -1, "no game folder");
    const std::filesystem::path archive = aln::PathFromUtf8(app0) / "stream.dat";
    std::error_code ec;
    const uint64_t stream_size = std::filesystem::file_size(archive, ec);
    const uint64_t capacity = static_cast<uint64_t>(block->block_units) * kUnit - block->payload_offset;
    if (ec || block->offset + static_cast<uint64_t>(block->block_units) * kUnit > stream_size)
        return Report(detail, detail_size, -1, "stream.dat is shorter than the build's");
    std::ifstream file(archive, std::ios::binary);
    uint32_t header[6];
    const uint32_t id = static_cast<uint32_t>(block->offset / kUnit);
    if (!file || !ReadAt(file, block->offset, header, sizeof(header)) || header[0] != id || header[4] != id ||
        header[5] != kScriptType || header[1] != block->original_zsize || header[2] != block->original_dsize ||
        header[3] != block->block_units)
        return Report(detail, detail_size, -1, "unexpected menu layout block");
    std::vector<unsigned char> compressed(block->original_zsize);
    if (!ReadAt(file, block->offset + block->payload_offset, compressed.data(), compressed.size()) ||
        crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) != block->original_crc32)
        return Report(detail, detail_size, -1, "menu layout identity mismatch");
    std::vector<unsigned char> payload;
    const bool inflated = xbox_layout ? Inflate(block->data, block->zsize, block->original_dsize, payload)
                                      : Inflate(compressed.data(), compressed.size(), block->original_dsize, payload);
    if (!inflated) return Report(detail, detail_size, -1, "the menu layout does not inflate");
    aln::UltrawideLayoutCount widened;
    std::string error, lost;
    if (half_width > 0 && !aln::WidenMenuLayout(payload, kSourceOffset, half_width, widened, error))
        return Report(detail, detail_size, -1, error);
    fitted = aln::FitMenuBoxes(payload, kSourceOffset, fitted, lost);
    // The layout served before has the boxes the scripts already use.
    if (!lost.empty() && (half_width > 0 || !fitted)) return Report(detail, detail_size, -1, lost);
    Storage storage;
    if (!Deflate(payload, storage.payload) || storage.payload.size() > capacity)
        return Report(detail, detail_size, -1, "the changed menu layout does not fit its block");
    storage.zsize = static_cast<uint32_t>(storage.payload.size());
    storage.dsize = static_cast<uint32_t>(payload.size());
    // An earlier layout stays in the overlay's list, so its bytes have to live on.
    static std::list<Storage> served;
    const Storage &kept = served.emplace_back(std::move(storage));
    const RuntimeFilePatch patches[] = {
        {block->offset + 4, 4, &kept.zsize},
        {block->offset + 8, 4, &kept.dsize},
        {block->offset + block->payload_offset, kept.zsize, kept.payload.data()},
    };
    if (runtime_file_overlay("/app0/stream.dat", stream_size, patches, sizeof(patches) / sizeof(*patches)) != 0)
        return Report(detail, detail_size, -1, "the file overlay was refused");
    if (boxes) *boxes = fitted;
    if (half_width <= 0) return Report(detail, detail_size, 1, lost.empty() ? "every box has its place" : lost);
    return Report(detail, detail_size, 1,
                  std::to_string(widened.backdrops) + " menu backdrops and " + std::to_string(widened.bars) +
                      " bars span +-" + Number(half_width, 2) + " HUD units");
}
