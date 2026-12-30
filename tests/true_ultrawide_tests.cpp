#include "test_temp_dir.h"
// True Ultrawide: aspect math for the supported shapes, the in-game pause covers on the real bytecode together with the
// other script patches, the video side fill, and that the menu UI stays retail.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>
#include <vector>

#include <zlib.h>

#include "aln_renderer.h"
#include "aln_resolution.h"
#include "aln_ultrawide.h"
#include "controller_prompts.h"
#include "exit_game_script.h"
#include "game_build_run.h"
#include "online_status_script.h"
#include "runtime.h"
#include "video_side_fill.h"
#include "ultrawide_camera.h"
#include "ultrawide_layout.h"
#include "ultrawide_screen.h"
#include "ultrawide_script.h"

namespace {

int checks = 0, failures = 0;
#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(condition)) {                                                                                            \
            ++failures;                                                                                                \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);                                                   \
        }                                                                                                              \
    } while (0)

const std::filesystem::path kRoot = ALN_SOURCE_DIR;
constexpr const char *kBuilds[] = {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"};

struct Shape {
    int width, height;
};
constexpr Shape kWide[] = {{2560, 1080}, {3360, 1440}, {3440, 1440}, {3840, 1600}, {5120, 1440}, {2520, 1080}, {3840, 1080}};

void TestAspectMath() {
    CHECK(!aln_ultrawide_active(1920, 1080) && !aln_ultrawide_active(3840, 2160) && !aln_ultrawide_active(2560, 1440));
        CHECK(!aln_ultrawide_active(1920, 1200) && !aln_ultrawide_active(1440, 1080) && !aln_ultrawide_active(1350, 1080));
    CHECK(!aln_ultrawide_active(0, 1080) && !aln_ultrawide_active(1920, 0) && !aln_ultrawide_active(-3360, 1440));
    for (const Shape &shape : kWide) {
        const double aspect = aln_ultrawide_aspect(shape.width, shape.height);
        CHECK(aln_ultrawide_active(shape.width, shape.height) && std::isfinite(aspect));
    }
    CHECK(aln_ultrawide_aspect(5120, 1440) > aln_ultrawide_aspect(3440, 1440));
}

// The pause and screen-change covers span [-2, 2] of a camera that spans [-aspect, aspect]: beyond 2.0 the retail covers
// leave undimmed strips, and the widened ones reach every launcher shape.
void TestPauseCoverReach() {
    constexpr double kRetailCover = 2.0;
    for (const Shape &shape : kWide) {
        const double aspect = aln_ultrawide_aspect(shape.width, shape.height);
        CHECK(ALN_ULTRAWIDE_COVER_HALF_WIDTH >= aspect && ALN_ULTRAWIDE_COVER_HALF_WIDTH < 8);
        if (aspect > kRetailCover) {
            const double uncovered = 1.0 - kRetailCover / aspect;
            CHECK(uncovered > 0.04);
        }
    }
    for (int r = 0; r < ALN_RESOLUTION_COUNT; ++r) {
        for (int a = 0; a < ALN_ASPECT_COUNT; ++a) {
            const AlnResolution target = aln_render_target(&aln_resolutions[r], &aln_aspect_ratios[a]);
            const double aspect = aln_ultrawide_aspect(target.width, target.height);
            CHECK(ALN_ULTRAWIDE_COVER_HALF_WIDTH >= aspect);
        }
    }
    CHECK(aln_ultrawide_aspect(3840, 1080) < ALN_ULTRAWIDE_COVER_HALF_WIDTH && aln_ultrawide_aspect(5120, 1440) < ALN_ULTRAWIDE_COVER_HALF_WIDTH);
}

// The launcher's shapes: only 21:9 and 32:9 are wider than 16:9.
void TestLauncherShapes() {
    for (int r = 0; r < ALN_RESOLUTION_COUNT; ++r) {
        for (int a = 0; a < ALN_ASPECT_COUNT; ++a) {
            const AlnResolution target = aln_render_target(&aln_resolutions[r], &aln_aspect_ratios[a]);
            const bool wide = std::strcmp(aln_aspect_ratios[a].key, "21:9") == 0 || std::strcmp(aln_aspect_ratios[a].key, "32:9") == 0;
            CHECK(aln_ultrawide_active(target.width, target.height) == wide);
            if (!wide)
                CHECK(aln_ultrawide_video_half_extent(target.width, target.height) == 0.5f);
        }
    }
    const AlnResolution uw = aln_render_target(&aln_resolutions[3], &aln_aspect_ratios[2]);
    CHECK(uw.width == 3360 && uw.height == 1440);
}

bool ReadBlock(std::ifstream &file, uint64_t offset, std::vector<unsigned char> &out) {
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset));
    file.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(out.size()));
    return file && file.gcount() == static_cast<std::streamsize>(out.size());
}

bool Inflate(const unsigned char *data, size_t size, std::vector<unsigned char> &out) {
    uLongf length = static_cast<uLongf>(out.size());
    return uncompress(out.data(), &length, data, static_cast<uLong>(size)) == Z_OK && length == out.size();
}

uint32_t Word(const std::vector<unsigned char> &bytecode, size_t at) {
    return static_cast<uint32_t>(bytecode[at]) | static_cast<uint32_t>(bytecode[at + 1]) << 8 |
           static_cast<uint32_t>(bytecode[at + 2]) << 16 | static_cast<uint32_t>(bytecode[at + 3]) << 24;
}

std::string NameAt(const std::vector<unsigned char> &bytecode, uint32_t index) {
    const uint32_t text = Word(bytecode, Word(bytecode, 8 * 4) + 8 * index + 4);
    return reinterpret_cast<const char *>(bytecode.data() + text);
}

std::string ImportName(const std::vector<unsigned char> &bytecode, unsigned index) {
    const size_t at = Word(bytecode, 3 * 4) + 4u * index;
    return NameAt(bytecode, bytecode[at] | bytecode[at + 1] << 8);
}

size_t PushCount(const std::vector<unsigned char> &bytecode, uint32_t code_base, uint32_t code_size, const char *constant) {
    size_t found = 0;
    for (uint32_t index = 0; index < Word(bytecode, 7 * 4); ++index) {
        if (NameAt(bytecode, index) != constant) continue;
        for (uint32_t at = 0; at + 3 <= code_size; ++at)
            found += bytecode[code_base + at] == 0x08 && (bytecode[code_base + at + 1] | bytecode[code_base + at + 2] << 8) == int(index);
    }
    return found;
}

int ImportIndex(const std::vector<unsigned char> &bytecode, const char *name) {
    for (unsigned i = 0; i < Word(bytecode, 4 * 4); ++i)
        if (ImportName(bytecode, i) == name) return static_cast<int>(i);
    return -1;
}

// The pause dimmer and the covers that fade the in-game screens in and out are black HUD boxes. Each is identified in
// the real bytecode by its vec3 and vec2 calls and its mesh variable; the patch moves only the two x operands.
void TestRealPauseCovers(const char *build, const UltrawideScriptBuild &table, const std::vector<unsigned char> &original,
                         const std::vector<unsigned char> &patched) {
    const std::pair<uint32_t, int> meshes[] = {{0x77a7e40e, 0}, {0xbe2835a0, 1}, {0xf7eb4f03, 2}};
    const int hud_box = ImportIndex(original, "genmesh_add_hud_box");
    CHECK(hud_box >= 0);
    int per_mesh[3] = {};
    for (const UltrawideCoverSite &cover : table.covers) {
        const size_t at = table.code_base + cover.offset, length = std::strlen(cover.window) / 2, prefix = at + 6;
        CHECK(original[prefix + 9] == 0x1f && ImportName(original, original[prefix + 10] | original[prefix + 11] << 8) == "vec3");
        CHECK(original[prefix + 16] == 0x1f && ImportName(original, original[prefix + 17] | original[prefix + 18] << 8) == "vec2");
        float z;
        std::memcpy(&z, original.data() + prefix + 5, sizeof(z));
        CHECK(std::fabs(z + 0.89f) < 1e-4f || std::fabs(z - 8.9f) < 1e-4f);
        long best = 1000;
        int mesh = -1;
        for (long i = -12; i < 140; ++i) {
            const unsigned char op = original[prefix + i];
            if (op != 0x17 && op != 0x19 && op != 0x1a) continue;
            for (const auto &known : meshes)
                if (Word(original, prefix + i + 1) == known.first && std::labs(i) < best) best = std::labs(i), mesh = known.second;
        }
        CHECK(mesh >= 0);
        if (mesh >= 0) ++per_mesh[mesh];
        bool calls_box = false;
        for (size_t i = 0; i < 260; ++i)
            calls_box = calls_box || (original[prefix + i] == 0x1f && (original[prefix + i + 1] | original[prefix + i + 2] << 8) == hud_box);
        CHECK(calls_box);
        CHECK(original[at + ULTRAWIDE_COVER_LEFT] == 0xfe && original[at + ULTRAWIDE_COVER_RIGHT] == 0x02);
        CHECK(static_cast<int8_t>(patched[at + ULTRAWIDE_COVER_LEFT]) == -ALN_ULTRAWIDE_COVER_HALF_WIDTH &&
              static_cast<int8_t>(patched[at + ULTRAWIDE_COVER_RIGHT]) == ALN_ULTRAWIDE_COVER_HALF_WIDTH);
        for (size_t b = 0; b < length; ++b)
            if (b != ULTRAWIDE_COVER_LEFT && b != ULTRAWIDE_COVER_RIGHT) CHECK(patched[at + b] == original[at + b]);
    }
    CHECK(per_mesh[0] == 1 && per_mesh[1] == 4 && per_mesh[2] == 5);
    CHECK(PushCount(original, table.code_base, table.code_size, "USE_MENU_RENDERING") == 2);
    CHECK(PushCount(original, table.code_base, table.code_size, "hud_level") > 0);
    std::printf("%s pause: dimmer, %d game and %d menu covers span +-%d HUD units\n", build, per_mesh[1],
                per_mesh[2], ALN_ULTRAWIDE_COVER_HALF_WIDTH);
}

void TestRealMapAndVideoSites(const char *build, const UltrawideScriptBuild &table, const std::vector<unsigned char> &original,
                              const std::vector<unsigned char> &patched);

void TestRealBytecode(const char *build, std::ifstream &file) {
    const ExitGameScriptSite *site = exit_game_script_site(build);
    const UltrawideScriptBuild *table = ultrawide_script_build(build);
    CHECK(site && table && table->code_base == site->code);
    if (!site || !table) return;
    std::vector<unsigned char> compressed(site->zsize);
    CHECK(ReadBlock(file, site->block + EXIT_GAME_BLOCK_HEADER, compressed));
    CHECK(crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) == site->crc);
    std::vector<unsigned char> code(site->dsize + exit_game_script_extra(site) + online_status_script_extra());
    std::vector<unsigned char> inflated(site->dsize);
    CHECK(Inflate(compressed.data(), compressed.size(), inflated));
    std::copy(inflated.begin(), inflated.end(), code.begin());
    const char *why = "";
    CHECK(ultrawide_script_patch(code.data(), site->dsize, build, &why) == 1);
    size_t changed = 0;
    for (size_t i = 0; i < site->dsize; ++i) changed += code[i] != inflated[i];
    CHECK(changed >= ULTRAWIDE_PAGE_SITES + 2 * ULTRAWIDE_COVER_SITES &&
          changed <= 2 * ULTRAWIDE_PAGE_SITES + 2 * ULTRAWIDE_COVER_SITES);
    std::vector<bool> allowed(site->dsize, false);
    for (const UltrawideVideoSite &placement : table->sites)
        allowed[table->code_base + placement.offset + 1] = allowed[table->code_base + placement.offset + 2] = true;
    for (const UltrawideCoverSite &cover : table->covers)
        allowed[table->code_base + cover.offset + ULTRAWIDE_COVER_LEFT] =
            allowed[table->code_base + cover.offset + ULTRAWIDE_COVER_RIGHT] = true;
    bool only_the_sites = true;
    for (size_t i = 0; i < site->dsize; ++i) only_the_sites = only_the_sites && (allowed[i] || code[i] == inflated[i]);
    CHECK(only_the_sites);
    TestRealPauseCovers(build, *table, inflated, std::vector<unsigned char>(code.begin(), code.begin() + site->dsize));
    TestRealMapAndVideoSites(build, *table, inflated, std::vector<unsigned char>(code.begin(), code.begin() + site->dsize));
    std::vector<unsigned char> again = code;
    CHECK(ultrawide_script_patch(again.data(), site->dsize, build, &why) == 0 && again == code);
    std::vector<uint64_t> patched_sites;
    for (const UltrawideVideoSite &redirect : table->sites) patched_sites.push_back(table->code_base + redirect.offset);
    for (const UltrawideCoverSite &cover : table->covers) patched_sites.push_back(table->code_base + cover.offset);
    for (uint64_t at : patched_sites)
        for (uint32_t exit_site : {site->item, site->guard, site->fail, site->campaign_list, site->campaign_guard})
            CHECK(at > exit_site + 0x100 || exit_site > at + 0x100);
    const std::vector<unsigned char> covered(code.begin(), code.begin() + site->dsize);
    size_t size = exit_game_script_patch(code.data(), code.size(), site, &why);
    CHECK(size == site->dsize + exit_game_script_extra(site));
    size = online_status_script_patch(code.data(), size, code.size(), &why);
    CHECK(size > site->dsize);
    size_t rewritten = 0;
    for (size_t i = 0; i < site->dsize; ++i) rewritten += code[i] != covered[i];
    CHECK(rewritten > 0 && rewritten < 64);
    for (const UltrawideCoverSite &cover : table->covers) {
        const unsigned char *at = code.data() + table->code_base + cover.offset;
        CHECK(static_cast<int8_t>(at[ULTRAWIDE_COVER_LEFT]) == -ALN_ULTRAWIDE_COVER_HALF_WIDTH &&
              static_cast<int8_t>(at[ULTRAWIDE_COVER_RIGHT]) == ALN_ULTRAWIDE_COVER_HALF_WIDTH);
    }
    z_stream stream{};
    CHECK(deflateInit2(&stream, 9, Z_DEFLATED, 15, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    std::vector<unsigned char> packed(deflateBound(&stream, static_cast<uLong>(size)));
    stream.next_in = code.data();
    stream.avail_in = static_cast<uInt>(size);
    stream.next_out = packed.data();
    stream.avail_out = static_cast<uInt>(packed.size());
    CHECK(deflate(&stream, Z_FINISH) == Z_STREAM_END);
    CHECK(stream.total_out <= static_cast<uint64_t>(site->units) * 64 - EXIT_GAME_BLOCK_HEADER);
    deflateEnd(&stream);
    for (const UltrawideCoverSite &cover : table->covers) {
        std::vector<unsigned char> stale = inflated;
        stale[table->code_base + cover.offset + 10] ^= 0x01;
        const std::vector<unsigned char> stale_original = stale;
        CHECK(ultrawide_script_patch(stale.data(), site->dsize, build, &why) == 0 && stale == stale_original &&
              std::strcmp(why, "a pause cover differs") == 0);
        stale = inflated;
        stale[table->code_base + cover.offset + ULTRAWIDE_COVER_LEFT] = 0xfc;
        CHECK(ultrawide_script_patch(stale.data(), site->dsize, build, &why) == 0);
    }
    CHECK(ultrawide_script_patch(inflated.data(), site->dsize, "CUSA99999-1.00", &why) == 0);
    std::printf("%s bytecode: %d pause covers widened, nothing else\n", build, ULTRAWIDE_COVER_SITES);
}

struct ScriptBlock {
    uint32_t dsize = 0;
    std::vector<unsigned char> payload;
};

// The prepared build's SCRI block whose Lua source contains `needle`.
ScriptBlock FindScript(std::ifstream &file, const char *needle) {
    file.clear();
    file.seekg(0, std::ios::end);
    const uint64_t size = static_cast<uint64_t>(file.tellg());
    for (uint64_t offset = 0; offset + 24 <= size;) {
        uint32_t header[6];
        file.clear();
        file.seekg(static_cast<std::streamoff>(offset));
        file.read(reinterpret_cast<char *>(header), sizeof(header));
        if (header[0] != offset / 64 || header[4] != offset / 64 || !header[3] || header[3] > (1u << 20)) {
            offset += 64;
            continue;
        }
        if (header[5] == 0x53435249u) {
            std::vector<unsigned char> compressed(header[1]), payload(header[2]);
            file.seekg(static_cast<std::streamoff>(offset + 0x30));
            file.read(reinterpret_cast<char *>(compressed.data()), static_cast<std::streamsize>(compressed.size()));
            uLongf length = header[2];
            if (file && uncompress(payload.data(), &length, compressed.data(), header[1]) == Z_OK && length == header[2] &&
                std::search(payload.begin(), payload.end(), needle, needle + std::strlen(needle)) != payload.end())
                return {header[2], payload};
        }
        offset += static_cast<uint64_t>(header[3]) * 64;
    }
    return {};
}

// Every script payload records its own length at +0x10: a rewrite that changes the text without updating it makes the
// engine read past the buffer. The menu render script, Bloom_New and the loading script stay retail.
void TestMenuScriptsRetail(const char *build, std::ifstream &file) {
    for (const char *needle : {"Bloom_New( pre_bloom_frontbuffer", "function Bloom_New(", "Bloom_New( \"temp\""}) {
        const ScriptBlock block = FindScript(file, needle);
        CHECK(block.dsize && block.payload.size() == block.dsize);
        if (!block.dsize) continue;
        uint64_t recorded;
        std::memcpy(&recorded, block.payload.data() + 0x10, sizeof(recorded));
        CHECK(recorded == block.dsize);
        const std::string text(block.payload.begin(), block.payload.end());
        CHECK(text.find("Viewport") == std::string::npos);
        for (size_t i = 0x18; i < block.payload.size(); ++i) {
            const unsigned char c = block.payload[i];
            CHECK(c == '\t' || c == '\n' || c == '\r' || (c >= 0x20 && c < 0x7f));
        }
    }
    std::printf("%s menu scripts: retail, length field matches\n", build);
}

struct Box {
    std::string page, name;
    double left, right, top, bottom;
};

std::vector<Box> Boxes(const std::string &text) {
    static const std::regex entry(
        R"re(box_page\s*=\s*"([^"]*)"\s*,\s*box_name\s*=\s*"([^"]*)"\s*,\s*left\s*=\s*(-?[\d.]+)\s*,\s*right\s*=\s*(-?[\d.]+)\s*,\s*top\s*=\s*(-?[\d.]+)\s*,\s*bottom\s*=\s*(-?[\d.]+))re");
    std::vector<Box> out;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), entry); it != std::sregex_iterator(); ++it)
        out.push_back({(*it)[1], (*it)[2], std::stod((*it)[3]), std::stod((*it)[4]), std::stod((*it)[5]), std::stod((*it)[6])});
    return out;
}

bool Target(const Box &box) {
    const bool retail_background = box.name == "Background" && (box.page == "Menu_Title" || box.page == "Menu_Country_Ranking");
    return !retail_background && (box.name == "Background" || box.name == "Bar_Background" || box.name == "Bottom_Bar") &&
           box.left == -1.78 && box.right == 1.78;
}

// Targets get only a wider left and right; every other box, and every top and bottom, is the retail value.
void CheckWidened(const std::string &before, const std::string &after, double half, int expected_targets) {
    const std::vector<Box> old_boxes = Boxes(before), new_boxes = Boxes(after);
    CHECK(old_boxes.size() == new_boxes.size() && !old_boxes.empty());
    int targets = 0;
    for (size_t i = 0; i < old_boxes.size() && i < new_boxes.size(); ++i) {
        const Box &o = old_boxes[i], &n = new_boxes[i];
        CHECK(o.page == n.page && o.name == n.name && o.top == n.top && o.bottom == n.bottom);
        if (!Target(o)) {
            CHECK(o.left == n.left && o.right == n.right);
            continue;
        }
        ++targets;
        CHECK(n.left == -half && n.right == half);
    }
    CHECK(targets == expected_targets);
    for (const Box &n : new_boxes)
        if ((n.page == "Menu_Title" || n.page == "Menu_Country_Ranking") && n.name == "Background")
            CHECK(n.left == -1.78 && n.right == 1.78 && n.top == 1 && n.bottom == -1.1);
}

const AlnControllerScenePatch *MenuLayout(const char *build) {
    size_t count = 0;
    const AlnControllerScenePatch *table = AlnControllerScenePatches(&count);
    for (size_t i = 0; i < count; ++i)
        if (!std::strcmp(table[i].build, build) && !std::strcmp(table[i].name, "menu_layout")) return &table[i];
    return nullptr;
}

constexpr size_t kLayoutSource = 0x18;

void TestSyntheticLayout() {
    const std::string source =
        "gui_start_data()\nsetup_config_array(\n  {\n"
        "    { box_page = \"Menu_Main\", box_name = \"Background\", left = -1.78,\n"
        "      right = 1.78, top = 1, bottom = -1.1, align_horz = HORZ_CENTER },\n"
        "    { box_page = \"Menu_Title\", box_name = \"Background\", left = -1.78,\n"
        "      right = 1.78, top = 1, bottom = -1.1, align_horz = HORZ_CENTER },\n"
        "    { box_page = \"Menu_Country_Ranking\", box_name = \"Background\", left = -1.78,\n"
        "      right = 1.78, top = 1, bottom = -1.1, align_horz = HORZ_CENTER },\n"
        "    { box_page = \"Menu_Bestiary\", box_name = \"Bar_Background\", left = -1.78,\n"
        "      right = 1.78, top = 1.01, bottom = 0.575, align_horz = HORZ_CENTER },\n"
        "    {box_page=\"Menu_Map_Base\",box_name=\"Bottom_Bar\",left=-1.78,right=1.78,top=-0.595,bottom=-1,align_horz=HORZ_CENTER},\n"
        "    { box_page = \"Menu_Options_Main\", box_name = \"List\", left = -1.47,\n"
        "      right = 0.65625, top = 0.57, bottom = -0.575, align_horz = HORZ_LEFT },\n"
        "    { box_page = \"Menu_Pause\", box_name = \"Background\", left = -1.6,\n"
        "      right = 1.6, top = 1, bottom = -1.1 },\n"
        "  }\n)\ngui_end_data()\n";
    std::vector<unsigned char> header(kLayoutSource, 0xAB), payload = header;
    payload.insert(payload.end(), source.begin(), source.end());
    for (const Shape &shape : kWide) {
        const double half = aln_ultrawide_box_half_width(shape.width, shape.height);
        std::vector<unsigned char> edited = payload;
        aln::UltrawideLayoutCount count;
        std::string error;
        CHECK(aln::WidenMenuLayout(edited, kLayoutSource, half, count, error));
        CHECK(count.backdrops == 1 && count.bars == 2 && edited.size() == payload.size());
        CHECK(std::equal(header.begin(), header.end(), edited.begin()));
        CheckWidened(source, std::string(edited.begin() + kLayoutSource, edited.end()), half, 3);
    }
    std::vector<unsigned char> unchanged = payload;
    aln::UltrawideLayoutCount count;
    std::string error;
    for (double refused : {1.7778, 1.78, 10.0, std::nan(""), HUGE_VAL})
        CHECK(!aln::WidenMenuLayout(unchanged, kLayoutSource, refused, count, error) && unchanged == payload);
    CHECK(!aln::WidenMenuLayout(unchanged, payload.size() + 1, 2.34, count, error) && unchanged == payload);
}

void TestRealLayout(const char *build, std::ifstream &file) {
    const AlnControllerScenePatch *block = MenuLayout(build);
    CHECK(block != nullptr);
    if (!block) return;
    std::vector<unsigned char> compressed(block->original_zsize), original(block->original_dsize), xbox(block->original_dsize);
    CHECK(ReadBlock(file, block->offset + block->payload_offset, compressed));
    CHECK(crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) == block->original_crc32);
    CHECK(Inflate(compressed.data(), compressed.size(), original) && Inflate(block->data, block->zsize, xbox));
    const uint64_t capacity = static_cast<uint64_t>(block->block_units) * 64 - block->payload_offset;
    for (const Shape &shape : kWide) {
        const double half = aln_ultrawide_box_half_width(shape.width, shape.height);
        for (int style = 0; style < 2; ++style) {
            std::vector<unsigned char> edited = style ? xbox : original;
            const std::string base(edited.begin() + kLayoutSource, edited.end());
            int targets = 0;
            for (const Box &box : Boxes(base)) targets += Target(box);
            aln::UltrawideLayoutCount count;
            std::string error;
            CHECK(aln::WidenMenuLayout(edited, kLayoutSource, half, count, error));
            CHECK(count.backdrops + count.bars == targets && edited.size() == original.size());
            CheckWidened(base, std::string(edited.begin() + kLayoutSource, edited.end()), half, targets);
            uLongf packed = compressBound(static_cast<uLong>(edited.size()));
            std::vector<unsigned char> out(packed);
            CHECK(compress2(out.data(), &packed, edited.data(), static_cast<uLong>(edited.size()), 9) == Z_OK && packed <= capacity);
            if (shape.width == 3360 && style == 0)
                std::printf("%s menu_layout: %d boxes, %lu of %llu bytes at +-%.2f\n", build, targets, static_cast<unsigned long>(packed),
                            static_cast<unsigned long long>(capacity), half);
        }
    }
}

void TestMenuScreenScale() {
    const auto retail = [](int width, int height) {
        const AlnMenuScreenScale scale = aln_menu_screen_scale(width, height);
        return scale.x == 1.0 && scale.y == 1.0;
    };
    CHECK(retail(1920, 1080) && retail(2560, 1440) && retail(1920, 1200) && retail(1440, 1080) && retail(1350, 1080) && retail(0, 0) &&
          retail(-1, 1080));
    const double a0 = 16.0 / 9.0;
    struct Case {
        int width, height;
        double x, y;
    };
    for (const Case &c : {Case{3360, 1440, 1.198143094, 0.912870929}, Case{5120, 1440, 1.561737619, 0.780868809}}) {
        const AlnMenuScreenScale scale = aln_menu_screen_scale(c.width, c.height);
        CHECK(std::fabs(scale.x - c.x) < 1e-6 && std::fabs(scale.y - c.y) < 1e-6);
    }
    for (const Shape &shape : kWide) {
        const AlnMenuScreenScale scale = aln_menu_screen_scale(shape.width, shape.height);
        const double aspect = aln_ultrawide_aspect(shape.width, shape.height);
        const double zoom = std::sqrt((1 + a0) / (1 + aspect));
        CHECK(std::fabs(scale.x - aspect / a0 * zoom) < 1e-12 && std::fabs(scale.y - zoom) < 1e-12);
        CHECK(scale.x > 1.0 && scale.y < 1.0);
        // The scaled screen spans the same fraction of the frame as at 16:9 in both directions.
        const double horizontal = scale.x * std::sqrt(1 + aspect) / aspect, retail_horizontal = std::sqrt(1 + a0) / a0;
        CHECK(std::fabs(horizontal - retail_horizontal) < 1e-9);
        CHECK(std::fabs(scale.y * std::sqrt(1 + aspect) - std::sqrt(1 + a0)) < 1e-9);
    }
    std::vector<unsigned char> wrong(aln::kMenuScreenSize + 1, 0);
    CHECK(!aln::ScaleMenuScreen(wrong, 1.2, 0.9));
    CHECK(aln_menu_screen_pieces("CUSA99999-1.00") == nullptr);
    for (const char *build : kBuilds) CHECK(aln_menu_screen_pieces(build) != nullptr);
}

// The three bended pieces change only their child nodes' x and y scale and the x and y bounds: z and everything else stay.
void TestRealMenuScreen(const char *build, std::ifstream &file) {
    const AlnMenuScreenPiece *pieces = aln_menu_screen_pieces(build);
    CHECK(pieces != nullptr);
    if (!pieces) return;
    const auto in = [](size_t b, const size_t (&offsets)[2]) { return (b >= offsets[0] && b < offsets[0] + 4) || (b >= offsets[1] && b < offsets[1] + 4); };
    const auto floatAt = [](const std::vector<unsigned char> &scene, size_t at) {
        float value;
        std::memcpy(&value, scene.data() + at, sizeof(value));
        return value;
    };
    for (int i = 0; i < ALN_MENU_SCREEN_PIECES; ++i) {
        const AlnMenuScreenPiece &piece = pieces[i];
        std::vector<unsigned char> compressed(piece.zsize), scene(piece.dsize);
        CHECK(ReadBlock(file, piece.offset + piece.payload_offset, compressed));
        CHECK(crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) == piece.crc);
        CHECK(Inflate(compressed.data(), compressed.size(), scene));
        std::vector<unsigned char> same = scene;
        CHECK(!aln::ScaleMenuScreen(same, 1.0, 1.0) && !aln::ScaleMenuScreen(same, 1.2, 1.0) && !aln::ScaleMenuScreen(same, 1.2, 1.1) &&
              same == scene);
        for (const Shape &shape : kWide) {
            const AlnMenuScreenScale scale = aln_menu_screen_scale(shape.width, shape.height);
            std::vector<unsigned char> scaled = scene;
            CHECK(aln::ScaleMenuScreen(scaled, scale.x, scale.y));
            for (size_t b = 0; b < scaled.size(); ++b)
                if (!in(b, aln::kMenuScreenNodeScalesX) && !in(b, aln::kMenuScreenNodeScalesY) && !in(b, aln::kMenuScreenBoundsX) &&
                    !in(b, aln::kMenuScreenBoundsY))
                    CHECK(scaled[b] == scene[b]);
            for (size_t at : aln::kMenuScreenNodeScalesX) CHECK(std::fabs(floatAt(scaled, at) - scale.x) < 1e-6);
            for (size_t at : aln::kMenuScreenNodeScalesY) CHECK(std::fabs(floatAt(scaled, at) - scale.y) < 1e-6);
            for (size_t at : aln::kMenuScreenBoundsX) CHECK(std::fabs(floatAt(scaled, at) - floatAt(scene, at) * scale.x) < 1e-5);
            for (size_t at : aln::kMenuScreenBoundsY) CHECK(std::fabs(floatAt(scaled, at) - floatAt(scene, at) * scale.y) < 1e-5);
            CHECK(floatAt(scaled, 0x10) == floatAt(scene, 0x10) && floatAt(scaled, 0x1c) == floatAt(scene, 0x1c));
            CHECK(!aln::ScaleMenuScreen(scaled, scale.x, scale.y));
            uLongf packed = compressBound(static_cast<uLong>(scaled.size()));
            std::vector<unsigned char> out(packed);
            CHECK(compress2(out.data(), &packed, scaled.data(), static_cast<uLong>(scaled.size()), 9) == Z_OK &&
                  packed <= uint64_t(piece.units) * 64 - piece.payload_offset);
        }
    }
}

// Videos and the world-map art read the retail boxes: the redirected page constants are the only bytecode change besides
// the pause covers, and Battles and Select Mission's map helper has exactly the five callers that name the map.
void TestRealMapAndVideoSites(const char *build, const UltrawideScriptBuild &table, const std::vector<unsigned char> &original,
                              const std::vector<unsigned char> &patched) {
    int map_name = -1;
    for (uint32_t index = 0; index < Word(original, 7 * 4); ++index)
        if (NameAt(original, index) == "menu_backdrop_map") map_name = static_cast<int>(index);
    CHECK(map_name >= 0);
    const UltrawideVideoSite &helper_site = table.sites[ULTRAWIDE_PAGE_SITES - 1];
    const uint32_t helper = helper_site.offset - helper_site.before;
    size_t jumps = 0;
    for (uint32_t at = 12; at + 5 <= table.code_size; ++at) {
        const size_t pos = table.code_base + at;
        if (original[pos] != 0x1b || Word(original, pos + 1) != helper) continue;
        ++jumps;
        bool named = false;
        for (size_t back = 3; back <= 12; ++back)
            named = named || (original[pos - back] == 0x08 && (original[pos - back + 1] | original[pos - back + 2] << 8) == map_name);
        CHECK(named);
    }
    CHECK(jumps == 5);
    CHECK(PushCount(original, table.code_base, table.code_size, "menu_backdrop_map") == jumps + 1);
    for (size_t i = 0; i < ULTRAWIDE_PAGE_SITES; ++i) {
        const bool video = i < ULTRAWIDE_VIDEO_SITES;
        const unsigned char *at = patched.data() + table.code_base + table.sites[i].offset;
        CHECK(at[0] == 0x08 && (at[1] | at[2] << 8) == (video ? table.menu_title : table.country_ranking));
        CHECK(at[3] == 0x08 && at[6] == (video ? 0x1f : 0x13));
    }
    std::printf("%s bytecode: %d page sites redirected, map helper has %zu callers\n", build, ULTRAWIDE_PAGE_SITES, jumps);
}

// The guest's read of stream.dat after the overlays: menu_layout widened on the Xbox layout, the screen pieces widened,
// and nothing registered at 16:9.
void TestOverlay(const char *build, const std::filesystem::path &app0) {
    const AlnControllerScenePatch *block = MenuLayout(build);
    if (!block) return;
    const TestTempDir fixture("aln-true-ultrawide");
    const auto& user = fixture.path;
    runtime_file_configure(app0.string().c_str(), user.string().c_str());
    char detail[160] = "";
    CHECK(aln_menu_layout_install(app0.string().c_str(), build, 1920, 1080, 0, 0, detail, sizeof(detail)) == 0);
    CHECK(aln_menu_layout_install(app0.string().c_str(), build, 2560, 1440, 0, 0, detail, sizeof(detail)) == 0);
    CHECK(aln_ultrawide_menu_screen_install(app0.string().c_str(), build, 2560, 1440, detail, sizeof(detail)) == 0);
    CHECK(aln_menu_layout_install(app0.string().c_str(), "CUSA99999-1.00", 3360, 1440, 0, 0, detail, sizeof(detail)) < 0);
    CHECK(aln_menu_layout_install(app0.string().c_str(), build, 3360, 1440, 1, 0, detail, sizeof(detail)) == 1);
    std::printf("%s overlay: %s\n", build, detail);
    CHECK(aln_ultrawide_menu_screen_install(app0.string().c_str(), build, 3360, 1440, detail, sizeof(detail)) == 1);
    std::printf("%s overlay: %s\n", build, detail);
    const int64_t fd = runtime_file_open("/app0/stream.dat", 0, 0);
    CHECK(fd >= 0);
    if (fd < 0) return;
    const AlnMenuScreenPiece *pieces = aln_menu_screen_pieces(build);
    for (int i = 0; pieces && i < ALN_MENU_SCREEN_PIECES; ++i) {
        uint32_t piece_header[6] = {};
        CHECK(runtime_file_pread(static_cast<int>(fd), piece_header, sizeof(piece_header), static_cast<int64_t>(pieces[i].offset)) ==
              sizeof(piece_header));
        std::vector<unsigned char> packed(piece_header[1]), scene(pieces[i].dsize);
        CHECK(runtime_file_pread(static_cast<int>(fd), packed.data(), packed.size(),
                                 static_cast<int64_t>(pieces[i].offset + pieces[i].payload_offset)) == static_cast<int64_t>(packed.size()));
        CHECK(Inflate(packed.data(), packed.size(), scene));
        float scale_x, scale_y;
        std::memcpy(&scale_x, scene.data() + 0x170, sizeof(scale_x));
        std::memcpy(&scale_y, scene.data() + 0x184, sizeof(scale_y));
        CHECK(std::fabs(scale_x - 1.198143f) < 1e-5f && std::fabs(scale_y - 0.912871f) < 1e-5f);
    }
    runtime_file_close(static_cast<int>(fd));
}

// The engine's perspective builder has m11 = sqrt(1 + aspect) / tan(fov / 2).
double ProjectionM11(double aspect, double fov) {
    return std::sqrt(1 + aspect) / std::tan(fov / 2);
}

void NewCamera(const char *name, uintptr_t object) {
    alignas(16) unsigned char payload[0x20 + 64] = {};
    const uint32_t length = static_cast<uint32_t>(std::strlen(name));
    std::memcpy(payload + 0x10, &length, sizeof(length));
    std::memcpy(payload + 0x20, name, length);
    GuestRegs regs;
    std::memset(&regs, 0, sizeof(regs));
    regs.rbx = reinterpret_cast<uintptr_t>(payload);
    regs.r13 = object;
    ultrawide_camera_new_hook(&regs);
}

float StoreFov(uintptr_t camera, float fov) {
    GuestRegs regs;
    std::memset(&regs, 0, sizeof(regs));
    regs.r8 = camera;
    std::memcpy(regs.xmm[0], &fov, sizeof(fov));
    ultrawide_camera_fov_hook(&regs);
    float out;
    std::memcpy(&out, regs.xmm[0], sizeof(out));
    return out;
}

void TestCameraFovMath() {
    const double a0 = 16.0 / 9;
    CHECK(aln_ultrawide_fov_multiplier(1920, 1080) == 1.0 && aln_ultrawide_fov_multiplier(2560, 1440) == 1.0);
    for (const Shape &shape : {Shape{1920, 1200}, Shape{1440, 1080}, Shape{1350, 1080}, Shape{0, 0}})
        CHECK(aln_ultrawide_fov_multiplier(shape.width, shape.height) == 1.0);
    CHECK(std::fabs(aln_ultrawide_fov_multiplier(3360, 1440) - 1.095445) < 1e-6);
    CHECK(std::fabs(aln_ultrawide_fov_multiplier(5120, 1440) - 1.280625) < 1e-6);
    for (const Shape &shape : kWide) {
        const double aspect = aln_ultrawide_aspect(shape.width, shape.height);
        const double multiplier = aln_ultrawide_fov_multiplier(shape.width, shape.height);
        CHECK(std::fabs(multiplier - std::sqrt((1 + aspect) / (1 + a0))) < 1e-12 && multiplier > 1.0);
        double previous = 0.0;
        for (double degrees : {10.0, 26.9, 40.0, 50.0, 60.0, 75.0, 90.0, 100.0}) {
            const double fov = degrees * std::acos(-1.0) / 180;
            const float transformed = ultrawide_camera_fov(static_cast<float>(fov), multiplier);
            CHECK(std::fabs(ProjectionM11(aspect, transformed) - ProjectionM11(a0, fov)) < 1e-4 * ProjectionM11(a0, fov));
            CHECK(transformed > fov && transformed > previous);
            previous = transformed;
        }
    }
    CHECK(ultrawide_camera_fov(1.0f, 1.0) == 1.0f && ultrawide_camera_fov(1.0f, 0.5) == 1.0f);
    CHECK(ultrawide_camera_fov(0.0f, 1.2) == 0.0f && ultrawide_camera_fov(-1.0f, 1.2) == -1.0f && ultrawide_camera_fov(3.2f, 1.2) == 3.2f);
    CHECK(ultrawide_camera_fov(1.0f, std::nan("")) == 1.0f && ultrawide_camera_fov(std::nanf(""), 1.2) != ultrawide_camera_fov(std::nanf(""), 1.2));
}

// Only the camera created as menu_camera has its FOV transformed, whatever value it is given.
void TestCameraRegistry() {
    ultrawide_camera_reset();
    const double multiplier = aln_ultrawide_fov_multiplier(3360, 1440);
    ultrawide_camera_set_multiplier(multiplier);
    const uintptr_t menu = 0x10000, screen = 0x20000, hud = 0x30000, screen_hud = 0x40000, game = 0x50000, other = 0x60000;
    NewCamera("menu_camera", menu);
    NewCamera("menu_screen_camera", screen);
    NewCamera("menu_hud_camera", hud);
    NewCamera("menu_screen_hud_camera", screen_hud);
    NewCamera("game_camera", game);
    NewCamera("menu_camera_extra", other);
    CHECK(ultrawide_camera_is_menu(menu));
    for (uintptr_t camera : {screen, hud, screen_hud, game, other, uintptr_t(0)}) CHECK(!ultrawide_camera_is_menu(camera));
    float previous = 0.0f;
    for (float fov : {0.4f, 0.47f, 0.8f, 1.0f, 1.2f, 1.5707963f}) {
        const float out = StoreFov(menu, fov);
        CHECK(out == ultrawide_camera_fov(fov, multiplier) && out > fov && out > previous);
        previous = out;
        for (uintptr_t camera : {screen, hud, screen_hud, game, other}) CHECK(StoreFov(camera, fov) == fov);
    }
    ultrawide_camera_set_multiplier(1.0);
    CHECK(StoreFov(menu, 1.0f) == 1.0f);
    ultrawide_camera_set_multiplier(multiplier);
    NewCamera("game_camera", menu);
    CHECK(!ultrawide_camera_is_menu(menu) && StoreFov(menu, 1.0f) == 1.0f);
    for (uintptr_t i = 1; i <= 16; ++i) NewCamera("menu_camera", 0x100000 + i * 0x1000);
    CHECK(ultrawide_camera_is_menu(0x101000));
    ultrawide_camera_reset();
    CHECK(!ultrawide_camera_is_menu(0x101000));
}

std::vector<unsigned char> ReadImage(const char *build) {
    std::ifstream file(kRoot / "build" / "image" / build / "boot.bin", std::ios::binary);
    if (!file) return {};
    char header[16] = {};
    file.read(header, sizeof(header));
    uint64_t length = 0;
    std::memcpy(&length, header + 8, sizeof(length));
    file.seekg(0, std::ios::end);
    const std::streamoff total = file.tellg();
    if (!length || length > static_cast<uint64_t>(total)) return {};
    std::vector<unsigned char> image(length);
    file.seekg(total - static_cast<std::streamoff>(length));
    file.read(reinterpret_cast<char *>(image.data()), static_cast<std::streamsize>(length));
    return file ? image : std::vector<unsigned char>{};
}

void TestRealCameraSites() {
    CHECK(ultrawide_camera_site("CUSA99999-1.00") == nullptr && ultrawide_camera_site(nullptr) == nullptr);
    for (const char *build : kBuilds) {
        const UltrawideCameraSite *site = ultrawide_camera_site(build);
        CHECK(site != nullptr);
        std::vector<unsigned char> image = ReadImage(build);
        if (image.empty() || !site) {
            std::printf("skipped %s camera sites: no boot image\n", build);
            continue;
        }
        const char *why = "";
        CHECK(ultrawide_camera_verify(image.data(), image.size(), site, &why) == 1);
        CHECK(image[site->fov_float_store] == 0xc4 && image[site->fov_float_store + 9] == 0xc3 && image[site->fov_int_store + 9] == 0xc3);
        for (uint32_t offset : {site->camera_new, site->fov_float_store, site->fov_int_store}) {
            std::vector<unsigned char> broken = image;
            broken[offset] ^= 0x40;
            CHECK(ultrawide_camera_verify(broken.data(), broken.size(), site, &why) == 0);
        }
        UltrawideCameraSite moved = *site;
        moved.fov_int_store += 1;
        CHECK(ultrawide_camera_verify(image.data(), image.size(), &moved, &why) == 0 && ultrawide_camera_verify(image.data(), image.size(), nullptr, &why) == 0);
        std::vector<unsigned char> installed = image;
        const auto stub_size = ultrawide_camera_stub_bytes();
        installed.resize(image.size() + stub_size);
        auto* stubs = installed.data() + image.size();
        CHECK(ultrawide_camera_install(installed.data(), image.size(), build, 1.095445, stubs, stub_size) == 1);
        size_t changed = 0;
        for (size_t i = 0; i < image.size(); ++i) changed += image[i] != installed[i];
        CHECK(changed > 0 && changed <= 7 + 10 + 10);
        CHECK(installed[site->camera_new] == 0xe9 && installed[site->fov_float_store] == 0xe9 && installed[site->fov_int_store] == 0xe9);
        size_t slot = 0;
        for (const auto offset : {site->camera_new, site->fov_float_store, site->fov_int_store}) {
            int32_t displacement = 0;
            std::memcpy(&displacement, installed.data() + offset + 1, sizeof(displacement));
            const int64_t target = int64_t(offset) + 5 + displacement;
            CHECK(target == int64_t(image.size() + slot * (stub_size / 3)));
            ++slot;
        }
        std::vector<unsigned char> broken = image;
        broken[site->fov_int_store + 3] ^= 0x01;
        const std::vector<unsigned char> broken_original = broken;
        CHECK(ultrawide_camera_install(broken.data(), broken.size(), build, 1.095445, stubs, stub_size) == 0 && broken == broken_original);
        std::vector<unsigned char> retail = image;
        CHECK(ultrawide_camera_install(retail.data(), retail.size(), build, 1.0, stubs, stub_size) == 0 && retail == image);
        CHECK(ultrawide_camera_install(retail.data(), retail.size(), "CUSA99999-1.00", 1.1, stubs, stub_size) == 0 && retail == image);
        std::printf("%s camera: setter stores verified, hooks install\n", build);
    }
}

} // namespace

extern "C" int32_t *runtime_errno(void) {
    static int32_t error_slot;
    return &error_slot;
}
extern "C" int32_t runtime_guest_errno(int host_errno) {
    return host_errno;
}
extern "C" uintptr_t runtime_lookup(const RuntimeExport *, size_t, const char *) {
    return 0;
}

std::string ReadText(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

bool Contains(const std::string &text, const char *needle) {
    return text.find(needle) != std::string::npos;
}

// Only title.mp4 and intro.mp4 get the fill; splash and logo videos, loading, cutscenes and any other source keep their
// black bands. The policy comes from the source name alone, resolved when the source is added.
void TestVideoFillPolicy() {
    const char *with_fill[] = {"/app0/video/title.mp4", "video/title.mp4", "title.mp4", "/APP0/VIDEO/Title.MP4",
                               "/app0/video/intro.mp4", "intro.mp4", "VIDEO\\INTRO.mp4"};
    for (const char *source : with_fill) CHECK(video_side_fill_policy(source) != VIDEO_FILL_NONE);
    CHECK(video_side_fill_policy("/app0/video/title.mp4") == VIDEO_FILL_TITLE);
    CHECK(video_side_fill_policy("/app0/video/intro.mp4") == VIDEO_FILL_INTRO);
    const char *without[] = {"/app0/video/splash.mp4", "/app0/video/splash_SIE.mp4", "/app0/video/loading.mp4",
                             "/app0/video/sony.mp4", "/app0/video/xdev_logo.mp4", "/app0/video/cutscene.mp4", "arbitrary.mp4",
                             "/app0/video/title.mp4.bak", "/app0/video/mytitle.mp4", "/app0/video/title.mp4/x", "/app0/video/title.mov",
                             "/app0/video/intro.mp4 ", "/app0/video/", "title", "", ".mp4"};
    for (const char *source : without) CHECK(video_side_fill_policy(source) == VIDEO_FILL_NONE);
    CHECK(video_side_fill_policy(nullptr) == VIDEO_FILL_NONE);
    int a = 0;
    video_side_fill_enable(1);
    for (const char *source : without) {
        video_side_fill_added(&a, source);
        video_side_fill_frame(&a);
        CHECK(video_side_fill_showing() == VIDEO_FILL_NONE && video_side_fill_half_extent(3360, 1440) == 0.0f);
        video_side_fill_stopped(&a);
    }
    for (const char *source : with_fill) {
        video_side_fill_added(&a, source);
        video_side_fill_frame(&a);
        CHECK(video_side_fill_showing() != VIDEO_FILL_NONE && video_side_fill_half_extent(3360, 1440) > 0.0f);
        CHECK(video_side_fill_half_extent(1920, 1080) == 0.0f && video_side_fill_half_extent(1920, 1200) == 0.0f);
        video_side_fill_stopped(&a);
        CHECK(video_side_fill_showing() == VIDEO_FILL_NONE && video_side_fill_half_extent(3360, 1440) == 0.0f);
    }
    video_side_fill_added(&a, "/app0/video/title.mp4");
    video_side_fill_frame(&a);
    video_side_fill_added(&a, "/app0/video/splash.mp4");
    CHECK(video_side_fill_showing() == VIDEO_FILL_NONE);
    video_side_fill_stopped(&a);
}

// The title and intro videos sit centred in a wider frame; the post-process pass fills the black bands beside them from
// the video's own picture. The state follows the AvPlayer: from the first frame until it stops or closes.
void TestVideoSideFillState() {
    int a = 0, b = 0, c = 0;
    const void *title = &a, *loading = &b, *other = &c;
    video_side_fill_enable(1);
    CHECK(video_side_fill_half_extent(3360, 1440) == 0.0f);
    video_side_fill_added(title, "/app0/video/title.mp4");
    CHECK(video_side_fill_half_extent(3360, 1440) == 0.0f);
    video_side_fill_frame(other);
    CHECK(video_side_fill_half_extent(3360, 1440) == 0.0f);
    video_side_fill_frame(title);
    CHECK(std::fabs(video_side_fill_half_extent(3360, 1440) - 1.78f / (2.0f * 3360.0f / 1440.0f)) < 1e-6f);
    for (const Shape &shape : kWide) {
        const float half = video_side_fill_half_extent(shape.width, shape.height);
        CHECK(half > 0.0f && half < 0.5f);
        CHECK(std::fabs(2.0 * half * shape.width - ALN_ULTRAWIDE_RETAIL_HALF_WIDTH * shape.height) < 0.01);
    }
    CHECK(video_side_fill_half_extent(1920, 1080) == 0.0f && video_side_fill_half_extent(1920, 1200) == 0.0f);
    CHECK(video_side_fill_half_extent(1440, 1080) == 0.0f && video_side_fill_half_extent(0, 0) == 0.0f);
    CHECK(video_side_fill_half_extent(5120, 1440) < video_side_fill_half_extent(3360, 1440));
    video_side_fill_added(loading, "video/loading.mp4");
    video_side_fill_frame(loading);
    CHECK(video_side_fill_showing() == VIDEO_FILL_TITLE && video_side_fill_half_extent(3360, 1440) > 0.0f);
    video_side_fill_stopped(title);
    CHECK(video_side_fill_showing() == VIDEO_FILL_NONE && video_side_fill_half_extent(3360, 1440) == 0.0f);
    video_side_fill_stopped(loading);
    video_side_fill_frame(loading);
    CHECK(video_side_fill_half_extent(3360, 1440) == 0.0f);
    video_side_fill_added(loading, "video\\Intro.MP4");
    video_side_fill_frame(loading);
    CHECK(video_side_fill_showing() == VIDEO_FILL_INTRO && video_side_fill_half_extent(2560, 1080) > 0.0f);
    video_side_fill_added(loading, "/app0/Havok/level.hkt");
    video_side_fill_frame(loading);
    CHECK(video_side_fill_showing() == VIDEO_FILL_NONE && video_side_fill_half_extent(2560, 1080) == 0.0f);
    video_side_fill_added(title, "/app0/video/title.mp4");
    video_side_fill_frame(title);
    video_side_fill_enable(0);
    CHECK(video_side_fill_half_extent(3360, 1440) == 0.0f);
    video_side_fill_enable(1);
    video_side_fill_stopped(title);
    video_side_fill_added(nullptr, "/app0/video/title.mp4");
    video_side_fill_frame(nullptr);
    CHECK(video_side_fill_half_extent(3360, 1440) == 0.0f);
}

// The fill is one value on the existing post-process pass, set only while a video shows: no extra decoder, pass or pipeline.
void TestVideoSideFillWiring() {
    const std::string shader = ReadText(kRoot / "gpu/shadps4/video_core/host_shaders/post_process.frag");
    const std::string pass = ReadText(kRoot / "gpu/shadps4/video_core/renderer_vulkan/host_passes/pp_pass.h");
    const std::string presenter = ReadText(kRoot / "gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    const std::string avplayer = ReadText(kRoot / "gpu/shadps4/core/libraries/avplayer/avplayer.cpp");
    const std::string fill = ReadText(kRoot / "src/video_side_fill.c");
    CHECK(std::regex_search(shader, std::regex(R"re(float gamma;\s*bool hdr;\s*bool srgb_input;\s*float video_half;\s*\} pp;)re")));
    CHECK(std::regex_search(pass, std::regex(R"re(u32 srgb_input = 0;\s*float video_half = 0\.0f;)re")));
    CHECK(Contains(shader, "pp.video_half > 0.0 && abs(uv.x - 0.5) > pp.video_half"));
    CHECK(Contains(presenter, "video_side_fill_half_extent(int(image_size.width), int(image_size.height))"));
    CHECK(Contains(avplayer, "video_side_fill_added(handle, filename);") && Contains(avplayer, "video_side_fill_stopped(handle);"));
    CHECK(!Contains(fill, "AvPlayer") && !Contains(fill, "sceAv"));
}

// The pause covers ride one switch: only the explicit 21:9 and 32:9 aspect keys, on a frame wider than 16:9.
void TestPauseWiring() {
    const std::string loader = ReadText(kRoot / "src/loader.c");
    CHECK(Contains(loader, "if (ultrawide) wanted |= ALN_SCRIPT_ULTRAWIDE;"));
    CHECK(Contains(loader, "!strcmp(aspect_ratio->key, \"21:9\") || !strcmp(aspect_ratio->key, \"32:9\")"));
    CHECK(Contains(loader, "const int ultrawide = ultrawide_key && aln_ultrawide_active(render_target.width, render_target.height);"));
    CHECK(!Contains(loader, "ultrawide_script_patch"));
    for (const Shape &shape : {Shape{1920, 1080}, Shape{1920, 1200}, Shape{1440, 1080}, Shape{1350, 1080}, Shape{856, 480}})
        CHECK(!aln_ultrawide_active(shape.width, shape.height));
    const std::string stream = ReadText(kRoot / "launcher/exit_game_stream.cpp");
    CHECK(Contains(stream, "if (wanted & ALN_SCRIPT_ULTRAWIDE) {") &&
          Contains(stream, "ultrawide_script_patch(bytecode.data(), site->dsize, build_key, &why)"));
}

// OpenGL and Direct3D 11 are development backends, not a renderer a user can pick: a release runs Vulkan, which is the
// path that has the video side fill. The fill's state is renderer independent, so a supported second renderer would only
// need its own shader.
void TestRendererPolicy() {
    CHECK(AlnRenderer::Select("opengl", false) == AlnRenderer::Backend::Vulkan);
    CHECK(AlnRenderer::Select("d3d11", false) == AlnRenderer::Backend::Vulkan);
    CHECK(AlnRenderer::Select("", false) == AlnRenderer::Backend::Vulkan);
    CHECK(AlnRenderer::Select("opengl", true) == AlnRenderer::Backend::OpenGL);
    CHECK(!AlnRenderer::DevRenderersBuilt);
    CHECK(Contains(ReadText(kRoot / "gpu/CMakeLists.txt"), "option(ALN_DEV_RENDERERS \"Allow the ALN_DEV_RENDERER override of the OpenGL and Direct3D 11 backends\" OFF)"));
    for (const char *file : {"CMakeLists.txt", "tools/build.ps1", "tools/build.sh", "tools/_common.ps1", "tools/package.ps1", "tools/package-linux.sh",
                             "tools/package-release.ps1", "tools/package-release-linux.sh", "tools/setup.ps1", "tools/run.ps1"})
        CHECK(!Contains(ReadText(kRoot / file), "ALN_DEV_RENDERERS"));
    CHECK(!Contains(ReadText(kRoot / "gpu/shadps4/video_core/renderer_opengl/gl_presenter.cpp"), "video_side_fill"));
    const std::string fill = ReadText(kRoot / "src/video_side_fill.c");
    CHECK(!Contains(fill, "vulkan") && !Contains(fill, "Vulkan") && !Contains(fill, "opengl") && !Contains(fill, "GL"));
}

// The shader's fill on the CPU: the video's own edge pixel at the video's edge, fading to a dim ambient colour, replacing
// only black pixels. `edge_pixel` and `ambient` stand for the texture reads.
double FillAt(double distance_out, double edge, double edge_pixel, double ambient, double original) {
    const double t = std::min(std::max(distance_out / edge, 0.0), 1.0);
    const double x = std::min(std::max((original - 0.02) / 0.06, 0.0), 1.0);
    const double black = 1.0 - x * x * (3.0 - 2.0 * x);
    const double smooth = t * t * (3.0 - 2.0 * t);
    return original + (edge_pixel + (ambient * 0.5 - edge_pixel) * smooth - original) * black;
}

void TestVideoSideFillModel() {
    const std::string shader = ReadText(kRoot / "gpu/shadps4/video_core/host_shaders/post_process.frag");
    CHECK(Contains(shader, "const float fill_dim = 0.5;") && Contains(shader, "smoothstep(0.02, 0.08, max(pixel.r"));
    CHECK(Contains(shader, "mix(edge_color, ambient, smoothstep(0.0, 1.0, t))") && Contains(shader, "mix(pixel.rgb, fill, black)"));
    for (const Shape &shape : kWide) {
        const double half = aln_ultrawide_video_half_extent(shape.width, shape.height), edge = 0.5 - half;
        CHECK(std::fabs(2.0 * edge + 2.0 * half - 1.0) < 1e-12 && edge > 0.0);
        for (double edge_pixel : {0.0, 0.2, 0.9}) {
            for (double ambient : {0.0, 0.3, 1.0}) {
                CHECK(std::fabs(FillAt(0.0, edge, edge_pixel, ambient, 0.0) - edge_pixel) < 1e-12);
                double previous = edge_pixel;
                const double target = ambient * 0.5;
                for (int i = 1; i <= 1000; ++i) {
                    const double value = FillAt(edge * i / 1000.0, edge, edge_pixel, ambient, 0.0);
                    CHECK(std::isfinite(value) && value >= std::min(edge_pixel, target) - 1e-12 &&
                          value <= std::max(edge_pixel, target) + 1e-12);
                    CHECK(std::fabs(value - previous) <= std::fabs(target - edge_pixel) * 0.0016 + 1e-12);
                    previous = value;
                }
                CHECK(std::fabs(previous - target) < 1e-9);
                CHECK(FillAt(0.5 * edge, edge, edge_pixel, ambient, 0.5) == 0.5);
                CHECK(FillAt(0.5 * edge, edge, edge_pixel, ambient, 0.08) == 0.08);
            }
        }
    }
}

// Loading stays retail with black side bars: none of the ultrawide sources knows the loading screen.
void TestLoadingUntouched() {
    for (const char *file : {"launcher/ultrawide_layout.cpp", "launcher/ultrawide_screen.cpp", "launcher/ultrawide_script.c",
                             "src/aln_ultrawide.h", "src/video_side_fill.c", "launcher/ultrawide_screen.h", "src/ultrawide_camera.c",
                             "src/ultrawide_camera.h"}) {
        std::string text = ReadText(kRoot / file);
        CHECK(!text.empty());
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        CHECK(!Contains(text, "loading"));
    }
    const std::string loader = ReadText(kRoot / "src/loader.c");
    for (const char *banned : {"uw_loading_diag", "loading_art", "loading_camera", "loading_view", "Standard_View", "Node_Camera"})
        CHECK(!Contains(loader, banned));
    CHECK(!std::filesystem::exists(kRoot / "launcher/uw_loading_diag.cpp") && !std::filesystem::exists(kRoot / "launcher/uw_loading_diag.h"));
}

// Functional menu content runs retail: no menu camera, projection or fov patch exists anywhere in the sources.
// The recovered baseline: menu widening exists, and no camera, projection, viewport or backdrop-only experiment does.
void TestRecoveredBaseline() {
    const std::string loader = ReadText(kRoot / "src/loader.c");
    CHECK(Contains(loader, "install_ultrawide_layout") && Contains(loader, "aln_ultrawide_menu_screen_install") &&
          Contains(loader, "aln_menu_layout_install"));
    CHECK(!Contains(loader, "menu UI remains retail 16:9"));
    for (const char *file : {"launcher/ultrawide_layout.cpp", "launcher/ultrawide_screen.cpp", "launcher/ultrawide_script.c",
                             "src/loader.c", "CMakeLists.txt", "launcher/CMakeLists.txt", "src/aln_ultrawide.h"}) {
        const std::string text = ReadText(kRoot / file);
        CHECK(!text.empty());
        for (const char *banned : {"ultrawide_menu_viewport", "FX_Generic_Set_Viewport", "MENU_BACKDROP2", "backdrop_half_width", "bloom"})
            CHECK(!Contains(text, banned));
    }
    for (const char *removed : {"launcher/ultrawide_menu_viewport.cpp", "launcher/ultrawide_menu_viewport.h"})
        CHECK(!std::filesystem::exists(kRoot / removed));
    const std::string screen = ReadText(kRoot / "launcher/ultrawide_screen.cpp");
    CHECK(!Contains(screen, "0.95") && !Contains(screen, "ExtraVerticalZoom"));
    const std::string camera = ReadText(kRoot / "src/ultrawide_camera.c");
    CHECK(Contains(camera, "\"menu_camera\"") && !Contains(camera, "menu_screen") && !Contains(camera, "menu_hud") && !Contains(camera, "game_camera"));
    CHECK(Contains(loader, "!strcmp(aspect_ratio->key, \"21:9\") || !strcmp(aspect_ratio->key, \"32:9\")") && Contains(loader, "ultrawide_camera_install"));
    for (const Shape &shape : kWide) CHECK(aln_menu_screen_scale(shape.width, shape.height).x > 1.0);
}

int main() {
    TestRecoveredBaseline();
    TestCameraFovMath();
    TestCameraRegistry();
    TestRealCameraSites();
    TestSyntheticLayout();
    TestMenuScreenScale();
    TestLoadingUntouched();
    TestAspectMath();
    TestLauncherShapes();
    TestPauseCoverReach();
    TestPauseWiring();
    TestRendererPolicy();
    TestVideoFillPolicy();
    TestVideoSideFillState();
    TestVideoSideFillWiring();
    TestVideoSideFillModel();
    const char *overlay_build = nullptr;
    for (const char *build : kBuilds) {
        std::ifstream file(kRoot / "game" / "prepared" / build / "stream.dat", std::ios::binary);
        if (!file) {
            std::printf("skipped %s: not prepared\n", build);
            continue;
        }
        TestRealLayout(build, file);
        TestRealBytecode(build, file);
        TestRealMenuScreen(build, file);
        TestMenuScriptsRetail(build, file);
        // The other half is the executable, which TestRealCameraSites read.
        if (!ReadImage(build).empty()) GameBuildRead(build);
        if (!overlay_build) overlay_build = build;
    }
    if (overlay_build) TestOverlay(overlay_build, kRoot / "game" / "prepared" / overlay_build);
    std::printf("true ultrawide tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
