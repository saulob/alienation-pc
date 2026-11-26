// Unsupported-build diagnostics without a window: identification, SELF and ELF layout, modules and the in-memory image,
// the production locators and verifiers on synthetic images, stream.dat blocks and Stated bytecode, the report and its
// path through Bug Report, and the install flow refusing without writing. The prepared builds in game\prepared, when
// present, are positive controls: every production locator accepts its own build, and the in-memory image equals the
// boot image the installer writes. Game files are only read.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <zlib.h>

#include "boot_image.h"
#include "build_diagnostics.h"
#include "crypto.h"
#include "game_files.h"
#include "game_install.h"
#include "game_profile.h"
#include "incident_report.h"
#include "log_scrubber.h"
#include "pkg_extract.h"
#include "stepper_diag.h"
#include "utf8.h"

using namespace aln;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

namespace {

int failures = 0, checks = 0;

#define CHECK(condition) \
    do { \
        ++checks; \
        if (!(condition)) { \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
            ++failures; \
        } \
    } while (0)

void Put16(Bytes& out, size_t at, uint16_t value) { std::memcpy(out.data() + at, &value, 2); }
void Put32(Bytes& out, size_t at, uint32_t value) { std::memcpy(out.data() + at, &value, 4); }
void Put64(Bytes& out, size_t at, uint64_t value) { std::memcpy(out.data() + at, &value, 8); }
void Append32(std::string& out, uint32_t value) { out.append(reinterpret_cast<const char*>(&value), 4); }
void Append16(std::string& out, uint16_t value) { out.append(reinterpret_cast<const char*>(&value), 2); }

std::string Hex(uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

std::string Sha256(const Bytes& data) {
    uint8_t digest[32];
    crypto::Sha256(data.data(), data.size(), digest);
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    for (const uint8_t byte : digest) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex;
}

Bytes ReadBytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

void Write(const fs::path& path, const Bytes& data) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

void Write(const fs::path& path, const std::string& text) { Write(path, Bytes(text.begin(), text.end())); }

std::string Sfo(const std::vector<std::pair<std::string, std::string>>& fields) {
    std::string keys, values, index;
    for (const auto& [key, value] : fields) {
        Append16(index, uint16_t(keys.size()));
        Append16(index, 0x0204);
        Append32(index, uint32_t(value.size() + 1));
        Append32(index, uint32_t(value.size() + 1));
        Append32(index, uint32_t(values.size()));
        keys += key + '\0';
        values += value + '\0';
    }
    const uint32_t key_table = uint32_t(20 + index.size());
    std::string out("\0PSF", 4);
    Append32(out, 0x101);
    Append32(out, key_table);
    Append32(out, uint32_t(key_table + keys.size()));
    Append32(out, uint32_t(fields.size()));
    return out + index + keys + values;
}

std::string GameSfo(const char* title_id, const char* content_id, const char* category, const char* app_ver,
                    const char* version, const char* title = "ALIENATION") {
    return Sfo({{"TITLE", title}, {"TITLE_ID", title_id}, {"CONTENT_ID", content_id}, {"CATEGORY", category},
                {"APP_VER", app_ver}, {"VERSION", version}});
}

// ---- a synthetic PS4 SELF --------------------------------------------------------------------------------------------

struct Segment {
    uint32_t type = 1, flags = 5;
    uint64_t vaddr = 0, memsz = 0;
    Bytes data;
};

struct Relative {
    uint64_t target;
    int64_t addend;
};

struct SelfSpec {
    uint16_t elf_type = 0xfe10, machine = 62;
    uint64_t entry = 0;
    std::vector<Segment> loads;
    std::vector<Relative> relocations;
    std::vector<std::string> needed;
    uint64_t sdk = 0x3008041;
    uint16_t phnum_override = 0;
};

constexpr uint32_t kPtDynamic = 2, kPtDynlib = 0x61000000, kPtProcparam = 0x61000001;

Bytes MakeSelf(const SelfSpec& spec) {
    std::vector<Segment> segments = spec.loads;
    std::string strings(1, '\0');
    std::vector<uint64_t> needed_offsets;
    for (const std::string& name : spec.needed) {
        needed_offsets.push_back(strings.size());
        strings += name + '\0';
    }
    Bytes blob(strings.begin(), strings.end());
    blob.resize((blob.size() + 7) & ~size_t(7), 0);
    const uint64_t symtab = blob.size();
    blob.resize(blob.size() + 24, 0);
    const uint64_t rela = blob.size();
    for (const Relative& r : spec.relocations) {
        const size_t at = blob.size();
        blob.resize(at + 24, 0);
        Put64(blob, at, r.target);
        Put64(blob, at + 8, 8);
        Put64(blob, at + 16, uint64_t(r.addend));
    }
    const uint64_t rela_size = blob.size() - rela;
    std::vector<std::pair<uint64_t, uint64_t>> tags = {
        {0x61000035, 0}, {0x61000037, strings.size()}, {0x61000039, symtab}, {0x6100003f, 24},
        {0x61000029, rela}, {0x6100002d, rela_size}, {0x6100002f, blob.size()}, {0x61000031, 0}};
    for (const uint64_t offset : needed_offsets) {
        tags.emplace_back(1, offset);
    }
    tags.emplace_back(0, 0);
    Bytes dynamic(tags.size() * 16, 0);
    for (size_t i = 0; i < tags.size(); ++i) {
        Put64(dynamic, i * 16, tags[i].first);
        Put64(dynamic, i * 16 + 8, tags[i].second);
    }
    Bytes procparam(32, 0);
    Put64(procparam, 0, 32);
    Put64(procparam, 16, spec.sdk);
    segments.push_back({kPtDynamic, 4, 0, dynamic.size(), dynamic});
    segments.push_back({kPtDynlib, 4, 0, blob.size(), blob});
    segments.push_back({kPtProcparam, 4, 0, procparam.size(), procparam});

    const size_t count = segments.size();
    const uint64_t header_end = 64 + count * 56;
    std::vector<uint64_t> elf_offsets;
    uint64_t elf_at = (header_end + 0xfff) & ~uint64_t(0xfff);
    for (const Segment& s : segments) {
        elf_offsets.push_back(elf_at);
        elf_at = (elf_at + s.data.size() + 15) & ~uint64_t(15);
    }
    const size_t self_segments = count;
    const uint64_t base = 32 + self_segments * 32;
    Bytes file(base + header_end, 0);
    const uint8_t magic[] = {0x4f, 0x15, 0x3d, 0x1d, 0, 1, 1, 0x12, 1, 1};
    std::memcpy(file.data(), magic, sizeof(magic));
    Put16(file, 12, uint16_t(base));
    Put16(file, 24, uint16_t(self_segments));
    Put16(file, 26, 0x22);
    const uint8_t ident[] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    std::memcpy(file.data() + base, ident, sizeof(ident));
    Put16(file, base + 16, spec.elf_type);
    Put16(file, base + 18, spec.machine);
    Put32(file, base + 20, 1);
    Put64(file, base + 24, spec.entry);
    Put64(file, base + 32, 64);
    Put16(file, base + 52, 64);
    Put16(file, base + 54, 56);
    Put16(file, base + 56, spec.phnum_override ? spec.phnum_override : uint16_t(count));
    for (size_t i = 0; i < count; ++i) {
        const Segment& s = segments[i];
        const size_t at = base + 64 + i * 56;
        Put32(file, at, s.type);
        Put32(file, at + 4, s.flags);
        Put64(file, at + 8, elf_offsets[i]);
        Put64(file, at + 16, s.vaddr);
        Put64(file, at + 24, s.vaddr);
        Put64(file, at + 32, s.data.size());
        Put64(file, at + 40, std::max<uint64_t>(s.memsz, s.data.size()));
        Put64(file, at + 48, s.type == 1 ? 0x4000 : 8);
    }
    for (size_t i = 0; i < count; ++i) {
        const Segment& s = segments[i];
        const uint64_t self_offset = file.size();
        file.insert(file.end(), s.data.begin(), s.data.end());
        const size_t at = 32 + i * 32;
        Put64(file, at, 0x800 | (uint64_t(i) << 20));
        Put64(file, at + 8, self_offset);
        Put64(file, at + 16, s.data.size());
        Put64(file, at + 24, s.data.size());
    }
    Put32(file, 16, uint32_t(file.size()));
    return file;
}

Bytes Module(size_t code_bytes = 0x400) {
    SelfSpec spec;
    spec.elf_type = 0xfe18;
    spec.loads.push_back({1, 5, 0, code_bytes, Bytes(code_bytes, 0xc3)});
    spec.loads.push_back({1, 6, 0x4000, 0x100, Bytes(0x100, 0)});
    return MakeSelf(spec);
}

// ---- the synthetic eboot: its code holds sites of the port's real tables -----------------------------------------------

constexpr uint64_t kCodeSize = 0x20000, kDataAt = 0x20000, kDataSize = 0x2000;
constexpr uint64_t kHeight = 0x1800, kRegistration = 0x3000, kFrameRate = 0x2000, kGetterConfirm = 0x4000,
                   kGetterCancel = 0x4100, kFrameUpdate = 0x10000, kState = 0x21800;

struct Eboot {
    Bytes code = Bytes(kCodeSize, 0xcc);
    Bytes data = Bytes(kDataSize, 0);
    uint64_t name_at = 0;

    uint64_t Text(const std::string& text) {
        const uint64_t at = kDataAt + 0x100 + name_at;
        std::memcpy(data.data() + (at - kDataAt), text.c_str(), text.size() + 1);
        name_at += (text.size() + 16) & ~size_t(15);
        return at;
    }
    void Code(uint64_t at, std::initializer_list<uint8_t> bytes) { std::copy(bytes.begin(), bytes.end(), code.begin() + std::ptrdiff_t(at)); }
    void Lea(uint64_t at, uint8_t reg, uint64_t target) {
        code[at] = 0x48;
        code[at + 1] = 0x8d;
        code[at + 2] = reg;
        Put32(code, at + 3, uint32_t(int32_t(int64_t(target) - int64_t(at + 7))));
    }
    void Register(uint64_t at, uint64_t function, const std::string& name) {
        const uint64_t text = Text(name);
        Lea(at, 0x35, function);
        Lea(at + 7, 0x0d, text);
    }
    void Pattern(uint64_t at, const char* hex) {
        for (size_t i = 0; hex[2 * i]; ++i) {
            const char pair[3] = {hex[2 * i], hex[2 * i + 1], 0};
            code[at + i] = pair[0] == '?' ? 0 : uint8_t(std::strtoul(pair, nullptr, 16));
        }
    }
    int64_t CallTarget(uint64_t at) const {
        int32_t rel;
        std::memcpy(&rel, code.data() + at + 1, 4);
        return int64_t(at) + 5 + rel;
    }
};

struct EbootOptions {
    bool resolution = true, width = true, frame_rate = true, frame_bytes = true, buttons = true, stepper = true;
    bool second_pair = false, same_button_names = false, stepper_prefix = false;
};

Bytes MakeEboot(const EbootOptions& options = {}) {
    Eboot e;
    const uint8_t heap[] = {0x48, 0xc7, 0x45, 0x88, 0x00, 0x00, 0x00, 0x40};
    if (options.resolution) {
        std::copy(std::begin(heap), std::end(heap), e.code.begin() + 0x3bb);
        std::copy(std::begin(heap), std::end(heap), e.code.begin() + 0x47b);
        e.Code(kHeight, {0xc7, 0x47, 0x34, 0x38, 0x04, 0x00, 0x00});
        if (options.width) e.Code(kHeight + 7, {0xc7, 0x47, 0x30, 0x80, 0x07, 0x00, 0x00});
        if (options.second_pair) {
            e.Code(kHeight + 0x100, {0xc7, 0x47, 0x34, 0x38, 0x04, 0x00, 0x00, 0xc7, 0x47, 0x30, 0x80, 0x07, 0x00, 0x00});
        }
    }
    if (options.frame_rate) {
        if (options.frame_bytes) e.Code(kFrameRate, {0x48, 0x8b, 0x47, 0x28, 0xc3});
        e.Register(kRegistration, kFrameRate, "engine_set_fps");
    }
    if (options.buttons) {
        const uint64_t cross = e.Text("cross"), circle = e.Text("circle");
        e.Lea(kGetterConfirm, 0x35, cross);
        e.Lea(kGetterCancel, 0x35, options.same_button_names ? cross : circle);
        e.Register(kRegistration + 0x100, kGetterConfirm, "engine_get_confirm_button");
        e.Register(kRegistration + 0x200, kGetterCancel, "engine_get_cancel_button");
    }
    if (options.stepper_prefix) e.Pattern(kFrameUpdate, std::string(stepper_diag_frame_update_pattern).substr(0, 32).c_str());
    if (options.stepper) {
        e.Pattern(kFrameUpdate, stepper_diag_frame_update_pattern);
        const int64_t stepper = e.CallTarget(kFrameUpdate + 0x9b);
        e.Pattern(uint64_t(stepper), stepper_diag_stepper_pattern);
        const int64_t accessor = e.CallTarget(uint64_t(stepper) + 0x243);
        e.Pattern(uint64_t(accessor), stepper_diag_state_accessor_pattern);
        Put32(e.code, uint64_t(accessor) + 0x40 + 3, uint32_t(int32_t(int64_t(kState) - (accessor + 0x40 + 7))));
        e.Code(uint64_t(e.CallTarget(uint64_t(stepper) + 0x24e)), {0x89, 0x77, STEPPER_DIAG_STEPS, 0xc3});
        e.Code(uint64_t(e.CallTarget(uint64_t(stepper) + 0x25e)), {0x89, 0x77, STEPPER_DIAG_SKIPPED, 0xc3});
    }
    SelfSpec spec;
    spec.entry = 0x100;
    spec.loads.push_back({1, 5, 0, kCodeSize, e.code});
    spec.loads.push_back({1, 6, kDataAt, kDataSize, e.data});
    spec.relocations.push_back({kDataAt + 0x10, int64_t(kFrameRate)});
    spec.needed = {"libkernel.prx", "libSceFios2.prx"};
    return MakeSelf(spec);
}

// ---- stream.dat and the Stated bytecode -------------------------------------------------------------------------------

Bytes Bytecode(const std::vector<std::string>& strings, const std::vector<std::string>& imports) {
    Bytes b(0x40, 0);
    Put32(b, 0, 0x214e0403);
    Put32(b, 0x20, 0x3c);
    Put32(b, 0x24, uint32_t(strings.size()));
    b.resize(0x40 + strings.size() * 8, 0);
    for (size_t i = 0; i < strings.size(); ++i) {
        Put32(b, 0x40 + i * 8, uint32_t(b.size()));
        b.insert(b.end(), strings[i].begin(), strings[i].end());
        b.push_back(0);
    }
    b.resize((b.size() + 3) & ~size_t(3), 0);
    Put32(b, 0x0c, uint32_t(b.size()));
    Put32(b, 0x10, uint32_t(imports.size()));
    for (const std::string& name : imports) {
        const auto at = std::find(strings.begin(), strings.end(), name);
        const size_t entry = b.size();
        b.resize(entry + 4, 0);
        Put16(b, entry, uint16_t(at - strings.begin()));
    }
    Put32(b, 0x14, uint32_t(b.size()));
    Put32(b, 0x18, 16);
    b.resize(b.size() + 16, 0);
    return b;
}

void AppendBlock(Bytes& stream, uint32_t type, const Bytes& payload, bool compress) {
    Bytes stored = payload;
    if (compress) {
        uLongf length = compressBound(uLong(payload.size()));
        stored.resize(length);
        compress2(stored.data(), &length, payload.data(), uLong(payload.size()), 9);
        stored.resize(length);
    }
    const uint64_t offset = stream.size();
    const uint32_t units = uint32_t((0x28 + stored.size() + 63) / 64);
    stream.resize(offset + uint64_t(units) * 64, 0);
    const uint32_t id = uint32_t(offset / 64);
    Put32(stream, offset, id);
    Put32(stream, offset + 4, uint32_t(stored.size()));
    Put32(stream, offset + 8, uint32_t(payload.size()));
    Put32(stream, offset + 12, units);
    Put32(stream, offset + 16, id);
    Put32(stream, offset + 20, type);
    std::copy(stored.begin(), stored.end(), stream.begin() + std::ptrdiff_t(offset + 0x28));
}

Bytes MakeStream(bool with_bytecode = true) {
    Bytes stream;
    for (int i = 0; i < 20; ++i) {
        AppendBlock(stream, 0x4d455348, Bytes(100 + size_t(i) * 7, uint8_t(i)), false);
    }
    if (with_bytecode) {
        AppendBlock(stream, 0x53544144,
                    Bytecode({"credits", "exit_game_application", "load", "LOAD", "list_add", "list_insert", "Menu_Main",
                              "menu__missions__squad_join_local", "local_user_join", "AN.Player.Player_Character"},
                             {"list_add", "list_insert", "exit_game_application"}),
                    true);
    }
    return stream;
}

// ---- in-memory sources: a package's inner file system or a folder, through the same analysis --------------------------

class MemoryReader final : public SourceReader {
public:
    MemoryReader(const Bytes& bytes, uint64_t size) : bytes_(bytes), size_(size) {}
    uint64_t Size() const override { return size_; }
    bool Read(uint64_t offset, size_t length, Bytes& out) override {
        out.clear();
        if (offset > bytes_.size() || bytes_.size() - offset < length) return false;
        out.assign(bytes_.begin() + std::ptrdiff_t(offset), bytes_.begin() + std::ptrdiff_t(offset + length));
        return true;
    }

private:
    const Bytes& bytes_;
    uint64_t size_;
};

class MemorySource final : public GameSource {
public:
    explicit MemorySource(bool package) : package_(package) {}
    bool IsPackage() const override { return package_; }
    SourceListing List() const override {
        SourceListing listing;
        for (const auto& [path, bytes] : files_) listing.files.push_back({path, Declared(path)});
        return listing;
    }
    std::unique_ptr<SourceReader> Open(const std::string& path) const override {
        const auto it = files_.find(path);
        return it == files_.end() ? nullptr : std::make_unique<MemoryReader>(it->second, Declared(path));
    }
    void Add(const std::string& path, Bytes bytes) { files_[path] = std::move(bytes); }
    void Add(const std::string& path, const std::string& text) { files_[path] = Bytes(text.begin(), text.end()); }
    void Declare(const std::string& path, uint64_t size) { declared_[path] = size; }
    void Remove(const std::string& path) { files_.erase(path); }
    std::map<std::string, Bytes>& files() { return files_; }

private:
    uint64_t Declared(const std::string& path) const {
        const auto it = declared_.find(path);
        return it == declared_.end() ? files_.at(path).size() : it->second;
    }
    bool package_;
    std::map<std::string, Bytes> files_;
    std::map<std::string, uint64_t> declared_;
};

constexpr char kEurope[] = "CUSA00062";
constexpr char kEuropeContent[] = "EP9000-CUSA00062_00-ALIENATIONGAMEEU";

// A complete unknown Alienation game: metadata of a later version, a mappable eboot, both modules and the data layout.
void FillGame(MemorySource& source, const std::string& sfo, const EbootOptions& eboot = {}) {
    source.Add("sce_sys/param.sfo", sfo);
    source.Add("eboot.bin", MakeEboot(eboot));
    source.Add("sce_module/libc.prx", Module());
    source.Add("sce_module/libSceFios2.prx", Module(0x800));
    source.Add("sce_discmap.plt", std::string(64, 'd'));
    source.Add("stream.dat", MakeStream());
    source.Add("audio.pck", std::string("AKPK"));
    for (const char* video : {"video/intro.mp4", "video/loading.mp4", "video/splash.mp4", "video/title.mp4"}) {
        source.Add(video, std::string("mp4"));
    }
    for (const char* rig : {"Havok/Player_Biosuit/a.hkx", "Havok/Player_Ninja/a.hkx", "Havok/Player_Tank/a.hkx"}) {
        source.Add(rig, std::string("hkx"));
    }
    for (int i = 1; i <= 3; ++i) {
        source.Add("Navmeshes/an.levels.barrow_m0" + std::to_string(i) + ".startup.navmesh", std::string("nav"));
    }
}

BuildDiagnosis Diagnose(const GameSource* source, const std::string& sfo, std::optional<PackageFacts> package = {},
                        std::function<bool()> cancelled = {}) {
    DiagnosisRequest request;
    request.source = source;
    request.sfo = sfo;
    request.package = std::move(package);
    request.refusal = "param.sfo APP_VER 01.07 / VERSION 01.00 is not part of a supported build";
    request.builds = SupportedBuilds();
    request.cancelled = std::move(cancelled);
    return DiagnoseUnsupportedBuild(request);
}

bool Has(const BuildDiagnosis& d, std::string_view text) {
    return std::any_of(d.lines.begin(), d.lines.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; });
}

std::string Line(const BuildDiagnosis& d, std::string_view start) {
    for (const std::string& line : d.lines) {
        const size_t at = line.find_first_not_of(' ');
        if (at != std::string::npos && std::string_view(line).substr(at).starts_with(start)) return line;
    }
    return {};
}

size_t BlockBytes(const BuildDiagnosis& d) {
    size_t total = 0;
    for (const std::string& line : d.lines) total += line.size() + 1;
    return total;
}

std::vector<std::string> Section(const BuildDiagnosis& d, std::string_view title) {
    std::vector<std::string> lines;
    bool inside = false;
    for (const std::string& line : d.lines) {
        if (!line.starts_with("  ")) inside = line.starts_with(title);
        else if (inside) lines.push_back(line);
    }
    return lines;
}

// ---- identity -------------------------------------------------------------------------------------------------------

void TestIdentity() {
    {
        MemorySource source(false);
        FillGame(source, GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00"));
        const BuildDiagnosis d = Diagnose(&source, GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00"));
        CHECK(d.classification == SourceClass::kAlienation);
        CHECK(!d.lines.empty() && d.lines.front() == kBuildDiagnosticsBegin && d.lines.back() == kBuildDiagnosticsEnd);
        CHECK(Has(d, "classification: Alienation identified"));
        CHECK(Has(d, "evidence: TITLE_ID and CONTENT_ID are a supported build's"));
        CHECK(Has(d, "Housemarque blocks with 1 Stated bytecode (DATS) block"));
        CHECK(Has(d, "Havok holds 3 of 3 player rigs"));
        CHECK(Has(d, "region from CONTENT_ID: Europe (prefix EP, label suffix EU)"));
        CHECK(Has(d, "APP_VER: 01.07 | VERSION: 01.00 | CATEGORY: gd (base or complete game)"));
        CHECK(Has(d, "metadata matches none of its packages (APP_VER 01.07"));
        CHECK(Has(d, "verdict: a version no supported build has"));
        CHECK(Has(d, "confidence: high"));
    }
    {
        // A new title id: the metadata names Alienation, the files are its own.
        MemorySource source(false);
        const std::string sfo = GameSfo("CUSA77777", "UP9000-CUSA77777_00-ALIENATIONGAMEUS", "gd", "01.00", "01.00");
        FillGame(source, sfo);
        const BuildDiagnosis d = Diagnose(&source, sfo);
        CHECK(d.classification == SourceClass::kAlienation);
        CHECK(Has(d, "region from CONTENT_ID: USA (prefix UP, label suffix US)"));
        CHECK(Has(d, "CUSA00062 1.00 \xC2\xB7 EUR: another TITLE_ID (CUSA00062)"));
        CHECK(Has(d, "evidence: CONTENT_ID label ALIENATIONGAMEUS names Alienation"));
    }
    {
        // The USA release's title id is a reference for classification, never a supported build.
        const std::string sfo = GameSfo("CUSA04181", "UP9000-CUSA04181_00-ALIENATIONGAMEUS", "gd", "01.00", "01.00");
        MemorySource source(false);
        FillGame(source, sfo);
        const BuildDiagnosis d = Diagnose(&source, sfo);
        CHECK(d.classification == SourceClass::kAlienation && Has(d, "is the USA Alienation release (never supported)"));
    }
    {
        // A known title id with another CONTENT_ID and nothing else: probably Alienation, never analyzed in full.
        MemorySource source(false);
        const std::string sfo = GameSfo(kEurope, "EP9000-CUSA00062_00-SOMETHINGELSE000", "gd", "01.07", "01.00", "Some game");
        source.Add("sce_sys/param.sfo", sfo);
        source.Add("eboot.bin", MakeEboot());
        const BuildDiagnosis d = Diagnose(&source, sfo);
        CHECK(d.classification == SourceClass::kProbableAlienation);
        CHECK(Has(d, "classification: probably Alienation, incomplete evidence"));
        CHECK(!Has(d, "6. Executable") && Has(d, "features examined: 0 (compatibility analysis skipped)"));
        CHECK(Has(d, "evidence that this is Alienation"));
    }
    {
        // A different region: the label and the prefix disagree.
        MemorySource source(false);
        const std::string sfo = GameSfo("CUSA04430", "HP9000-CUSA04430_00-ALIENATIONGAMEEU", "gd", "01.01", "01.00");
        FillGame(source, sfo);
        const BuildDiagnosis d = Diagnose(&source, sfo);
        CHECK(Has(d, "contradictions: Asian prefix with an EU label"));
    }
    {
        // Another game: no block at all, whatever its files are called.
        MemorySource source(false);
        const std::string sfo = GameSfo("CUSA00001", "UP0000-CUSA00001_00-OTHERGAME0000000", "gd", "01.00", "01.00", "Other");
        source.Add("sce_sys/param.sfo", sfo);
        source.Add("eboot.bin", MakeEboot());
        source.Add("sce_module/libc.prx", Module());
        source.Add("sce_module/libSceFios2.prx", Module());
        const BuildDiagnosis d = Diagnose(&source, sfo);
        CHECK(d.classification == SourceClass::kOtherGame && d.lines.empty());
        CHECK(!d.evidence.empty() && d.evidence[0].find("nothing names Alienation") != std::string::npos);
    }
    {
        // A file that only says "Alienation" in its title is not enough.
        MemorySource source(false);
        const std::string sfo = GameSfo("CUSA00001", "UP0000-CUSA00001_00-OTHERGAME0000000", "gd", "01.00", "01.00",
                                        "My Alienation Tribute");
        source.Add("sce_sys/param.sfo", sfo);
        const BuildDiagnosis d = Diagnose(&source, sfo);
        CHECK(d.classification == SourceClass::kProbableAlienation && !Has(d, "6. Executable"));
    }
    {
        // Incomplete and contradictory metadata, a malformed param.sfo.
        MemorySource source(false);
        const std::string sfo = Sfo({{"TITLE", "ALIENATION"}, {"TITLE_ID", kEurope}, {"CONTENT_ID", "EP9000-CUSA99999_00-ALIENATIONGAMEEU"},
                                     {"CATEGORY", "zz"}, {"VERSION", "1.0"}});
        FillGame(source, sfo);
        const BuildDiagnosis d = Diagnose(&source, sfo);
        CHECK(d.classification == SourceClass::kAlienation);
        CHECK(Has(d, "missing fields: APP_VER"));
        CHECK(Has(d, "invalid fields: VERSION, CATEGORY"));
        CHECK(Has(d, "contradictions: CONTENT_ID names another title id than TITLE_ID"));
        MemorySource empty(false);
        const BuildDiagnosis invalid = Diagnose(&empty, "not a param.sfo");
        CHECK(invalid.classification == SourceClass::kInvalid && invalid.lines.empty());
    }
}

// ---- the executable -------------------------------------------------------------------------------------------------

void TestExecutable() {
    const Bytes eboot = MakeEboot();
    const ExecutableLayout layout = InspectExecutable(eboot, 64ull << 20);
    CHECK(layout.self_valid && layout.elf_valid && layout.dynamic_valid && layout.mappable);
    CHECK(layout.error.empty() && layout.entry == 0x100 && layout.elf_type == 0xfe10 && layout.machine == 62);
    CHECK(layout.headers.size() == 5 && layout.segments.size() == 5 && layout.segment_count == 5);
    CHECK(layout.mapped_size == kDataAt + kDataSize && layout.relocations == 1 && layout.sdk_version == 0x3008041);
    CHECK(layout.needed.size() == 2 && layout.needed[1] == "libSceFios2.prx");
    uint64_t file = 0;
    CHECK(SelfFileOffset(layout, kHeight, file) && file == layout.segments[0].offset + kHeight);
    CHECK(eboot[file] == 0xc7 && eboot[file + 2] == 0x34);
    CHECK(!SelfFileOffset(layout, kDataAt + kDataSize + 8, file));

    Bytes bad = eboot;
    bad[0] = 0;
    CHECK(!InspectExecutable(bad, 64ull << 20).self_valid && InspectExecutable(bad, 64ull << 20).error == "expected PS4 SELF");
    bad = eboot;
    Put16(bad, 32 + 5 * 32 + 18, 3);
    ExecutableLayout elf = InspectExecutable(bad, 64ull << 20);
    CHECK(elf.self_valid && !elf.elf_valid && elf.error == "expected little-endian x86-64 ELF");

    SelfSpec outside;
    outside.entry = 0x900000;
    outside.loads.push_back({1, 5, 0, 0x100, Bytes(0x100, 0xc3)});
    const ExecutableLayout entry = InspectExecutable(MakeSelf(outside), 64ull << 20);
    CHECK(entry.dynamic_valid && !entry.mappable && entry.error == "entry outside the load segments");

    SelfSpec many = outside;
    many.entry = 0;
    many.phnum_override = 300;
    CHECK(InspectExecutable(MakeSelf(many), 64ull << 20).error == "unsupported program headers");

    Bytes truncated = eboot;
    truncated.resize(32 + 5 * 32 + 64 + 56);
    CHECK(!InspectExecutable(truncated, 64ull << 20).elf_valid);

    bad = eboot;
    Put64(bad, 32 + 8, bad.size() + 0x1000); // the code segment's data past the end of the file
    const ExecutableLayout offset = InspectExecutable(bad, 64ull << 20);
    CHECK(!offset.dynamic_valid && offset.error.starts_with("out of bounds"));

    bad = eboot;
    Put64(bad, 32 + 5 * 32 + 64 + 8, ~uint64_t(0) - 4); // ph[0] offset + filesz wraps
    CHECK(InspectExecutable(bad, 64ull << 20).error == "program header range overflows");

    SelfSpec big = outside;
    big.entry = 0;
    big.loads[0].memsz = 300ull << 20;
    const ExecutableLayout huge = InspectExecutable(MakeSelf(big), 64ull << 20);
    CHECK(!huge.mappable && huge.error == "image exceeds 64 MiB limit");

    SelfSpec overlap = outside;
    overlap.entry = 0;
    overlap.loads.push_back({1, 6, 0x80, 0x100, Bytes(0x100, 0)});
    CHECK(InspectExecutable(MakeSelf(overlap), 64ull << 20).overlaps.size() == 1);

    Bytes segments = eboot;
    Put16(segments, 24, 0xffff); // a segment table far larger than the file
    CHECK(!InspectExecutable(segments, 64ull << 20).self_valid);
}

void TestModules() {
    const Bytes eboot = MakeEboot(), libc = Module(), fios = Module(0x800);
    const BootModuleFile both[] = {{"libc.prx", libc}, {"libSceFios2.prx", fios}};
    LinkedBootImage linked;
    CHECK(LinkBootImage(eboot, both, 64ull << 20, linked).empty());
    const uint64_t eboot_end = kDataAt + kDataSize;
    CHECK(linked.eboot_size == eboot_end && linked.modules.size() == 2);
    CHECK(linked.modules[0].base == ((eboot_end + 0xffff) & ~uint64_t(0xffff)));
    CHECK(linked.modules[1].base == ((linked.modules[0].base + linked.modules[0].size + 0xffff) & ~uint64_t(0xffff)));
    CHECK(linked.image.size() == linked.modules[1].base + linked.modules[1].size);
    CHECK(linked.relocations.size() == 1 && linked.relocations[0].kind == 0 && linked.relocations[0].value == int64_t(kFrameRate));
    CHECK(linked.modules[0].sha256 == Sha256(libc) && !linked.init_env_is_ret);

    const Bytes broken(64, 0x41);
    const BootModuleFile bad[] = {{"libc.prx", broken}, {"libSceFios2.prx", fios}};
    LinkedBootImage refused;
    CHECK(LinkBootImage(eboot, bad, 64ull << 20, refused) == "expected PS4 SELF" && refused.image.empty());
    Bytes short_module = libc;
    short_module.resize(short_module.size() - 64);
    const BootModuleFile cut[] = {{"libc.prx", short_module}, {"libSceFios2.prx", fios}};
    CHECK(!LinkBootImage(eboot, cut, 64ull << 20, refused).empty());

    MemorySource game(false);
    const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00");
    FillGame(game, sfo);
    BuildDiagnosis d = Diagnose(&game, sfo);
    CHECK(Has(d, "sce_module/libc.prx: valid, ") && Has(d, "sce_module/libSceFios2.prx: valid, "));
    CHECK(Has(d, "status: mapped (the boot image's linker, in memory)"));
    CHECK(Has(d, "libc.prx at " + Hex(linked.modules[0].base)) && Has(d, "module alignment 0x10000"));
    CHECK(Has(d, "modules valid: libc.prx, libSceFios2.prx | absent: none"));
    CHECK(Has(d, "1 image-relative relocations applied to this in-memory copy only"));

    game.Remove("sce_module/libSceFios2.prx");
    d = Diagnose(&game, sfo);
    CHECK(Has(d, "sce_module/libSceFios2.prx: absent (a complete base package has it)"));
    CHECK(Has(d, "status: eboot mapped alone (modules absent)") && Has(d, "| absent: libSceFios2.prx"));

    game.Add("sce_module/libSceFios2.prx", broken);
    d = Diagnose(&game, sfo);
    CHECK(Has(d, "sce_module/libSceFios2.prx: not analyzable,") && Has(d, "with the modules: expected PS4 SELF"));
    CHECK(Has(d, "Skip Intro [EXECUTABLE SITE]"));
}

// ---- packages and folders -------------------------------------------------------------------------------------------

PackageFacts Facts(const char* name, bool readable = true) {
    PackageFacts facts;
    facts.file_name = name;
    facts.file_size = 4096;
    facts.content_id = kEuropeContent;
    facts.entries = 12;
    facts.files = 40;
    facts.declared_bytes = 1 << 20;
    facts.inner_readable = readable;
    facts.inner_problem = readable ? "" : "the package is encrypted for a console";
    return facts;
}

void TestPackages(const fs::path& scratch) {
    {
        MemorySource base(true);
        const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00");
        FillGame(base, sfo);
        const BuildDiagnosis d = Diagnose(&base, sfo, Facts("Alienation-1.07-base.pkg"));
        CHECK(Has(d, "kind: base package") && Has(d, "package file: Alienation-1.07-base.pkg, 4096 bytes"));
        CHECK(Has(d, "inner file system: readable, read in place (nothing unpacked)"));
    }
    {
        // An update with a new executable and none of the base's files.
        MemorySource update(true);
        const std::string sfo = GameSfo(kEurope, kEuropeContent, "gp", "01.07", "01.00");
        update.Add("sce_sys/param.sfo", sfo);
        update.Add("eboot.bin", MakeEboot());
        const BuildDiagnosis d = Diagnose(&update, sfo, Facts("update.pkg"));
        CHECK(d.classification == SourceClass::kAlienation);
        CHECK(Has(d, "kind: update package") && Has(d, "CATEGORY gp: an update, laid over its base package"));
        CHECK(Has(d, "evidence: an update (CATEGORY gp) carrying eboot.bin"));
        CHECK(Has(d, "sce_module/libc.prx: absent from this update: expected in the base package"));
        CHECK(Has(d, "not in this update (expected in its base): sce_discmap.plt"));
        CHECK(Has(d, "status: eboot mapped alone (modules absent)"));
        CHECK(Has(d, "eboot.bin SHA-256: " + Sha256(MakeEboot())));
        CHECK(Has(d, "stream.dat: not in the selection"));
        CHECK(Has(d, "Exit Game: Options and Select Campaign rows [SCRIPT SITE]: not analyzed"));
    }
    {
        // An update without an executable: no hash is made up.
        MemorySource update(true);
        const std::string sfo = GameSfo(kEurope, kEuropeContent, "gp", "01.07", "01.00");
        update.Add("sce_sys/param.sfo", sfo);
        update.Add("stream.dat", MakeStream());
        const BuildDiagnosis d = Diagnose(&update, sfo, Facts("update.pkg"));
        CHECK(d.classification == SourceClass::kAlienation);
        CHECK(Has(d, "eboot.bin SHA-256: none: this update carries no eboot.bin"));
        CHECK(Has(d, "received eboot.bin: none (") && !Has(d, "received eboot.bin SHA-256"));
        CHECK(Has(d, "Skip Intro [EXECUTABLE SITE]: not analyzed"));
    }
    {
        // A complete package of a known version with another executable: a different revision candidate.
        MemorySource complete(true);
        const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.00", "01.06");
        FillGame(complete, sfo);
        const BuildDiagnosis d = Diagnose(&complete, sfo, Facts("complete.pkg"));
        CHECK(Has(d, "kind: complete package (base and update in one)"));
        CHECK(Has(d, "equals its complete package"));
        CHECK(Has(d, "verdict: same metadata as CUSA00062 1.06 \xC2\xB7 EUR (its complete package) with another executable: a "
                     "different revision candidate"));
    }
    {
        // Same metadata as a supported update, different executable.
        MemorySource update(true);
        const std::string sfo = GameSfo(kEurope, kEuropeContent, "gp", "01.06", "01.00");
        update.Add("sce_sys/param.sfo", sfo);
        update.Add("eboot.bin", MakeEboot());
        const BuildDiagnosis d = Diagnose(&update, sfo, Facts("update.pkg"));
        CHECK(Has(d, "equals its update package") && Has(d, "a different revision candidate"));
        CHECK(Has(d, "(no supported build's)"));
    }
    {
        // A package whose files cannot be read: its metadata, and why nothing more.
        const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00");
        const BuildDiagnosis d = Diagnose(nullptr, sfo, Facts("encrypted.pkg", false));
        CHECK(d.classification == SourceClass::kNotAnalyzable);
        CHECK(Has(d, "inner file system: not readable: the package is encrypted for a console"));
        CHECK(Has(d, "classification: source not analyzable"));
    }
    {
        // The same game as an extracted folder and as a package: the same analysis.
        MemorySource package(true);
        const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00");
        FillGame(package, sfo);
        const fs::path folder = scratch / "folder-equivalent";
        for (const auto& [path, bytes] : package.files()) Write(folder / PathFromUtf8(path), bytes);
        const std::unique_ptr<GameSource> extracted = OpenFolderSource(folder);
        const BuildDiagnosis from_folder = Diagnose(extracted.get(), sfo), from_package = Diagnose(&package, sfo, Facts("x.pkg"));
        for (const char* title : {"6. Executable", "7. ELF", "8. Modules", "9. Combined", "10. Archive", "11. Build", "12. Production"}) {
            CHECK(Section(from_folder, title) == Section(from_package, title));
            CHECK(!Section(from_folder, title).empty());
        }
        CHECK(Has(from_folder, "kind: extracted game folder"));
    }
}

// ---- the locators: the production checks decide -----------------------------------------------------------------------

BuildDiagnosis DiagnoseEboot(const EbootOptions& options) {
    MemorySource game(false);
    const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00");
    FillGame(game, sfo, options);
    return Diagnose(&game, sfo);
}

void TestLocators() {
    const BuildDiagnosis d = DiagnoseEboot({});
    const ExecutableLayout layout = InspectExecutable(MakeEboot(), 64ull << 20);
    uint64_t file = 0;
    SelfFileOffset(layout, kHeight, file);
    // Unique sites, the relation between them, and the production patch function accepting them.
    CHECK(Has(d, "display height store `c7 47 34 38 04 00 00`: 1 (expected 1) " + Hex(kHeight) + " (file " + Hex(file) + ")"));
    CHECK(Has(d, "GPU heap literal `48 c7 45 88 00 00 00 40`: 2 (expected 2) 0x3bb"));
    CHECK(Has(d, "relation: width store at height store +0x7 (every supported build): holds"));
    CHECK(Line(d, "Render Resolution [EXECUTABLE SITE]").find(": unique;") != std::string::npos);
    CHECK(Has(d, "Render Resolution: accepted (4 of 4 sites hold the original instructions)"));
    CHECK(Has(d, "CUSA00062 1.00 table: rejected (render resolution patch: site outside the image at image offset 0x1fa8da)"));
    CHECK(Has(d, "native \"engine_set_fps\": name x1") && Has(d, "registered function " + Hex(kFrameRate)));
    CHECK(Has(d, "Frame rate (engine_set_fps): accepted (the registered function starts with `48 8b 47 28`)"));
    CHECK(Has(d, "Asian Menu Buttons: accepted (this build confirms with Cross)"));
    CHECK(Has(d, "CUSA00062 1.00 table: not applicable (no getters in its table: Cross is fixed by its scripts)"));
    CHECK(Has(d, "Stepper diagnostics (Issue5Diag): accepted (frame update " + Hex(kFrameUpdate)));
    CHECK(Has(d, "frame update: unique at " + Hex(kFrameUpdate)));
    // No match: the production table of every supported build is rejected by its own check, with its reason.
    CHECK(Line(d, "Skip Intro [EXECUTABLE SITE]").find(": missing;") != std::string::npos);
    CHECK(Has(d, "Skip Intro: not analyzable (wasPressed not found)"));
    CHECK(Has(d, "CUSA00062 1.00 table: rejected (wasPressed differs)"));
    CHECK(Has(d, "Exit Game: native hooks: not analyzable (the registered native differs)") ||
          Has(d, "Exit Game: native hooks: not analyzable (exit_game_application not found)"));
    CHECK(Has(d, "Online status: native hooks: not analyzable (server_request_auth_code not found)"));
    CHECK(Has(d, "CUSA00062 1.06 table: rejected (server_request_auth_code differs)"));
    CHECK(Has(d, "Cheats: interpreter hooks: not analyzable (the interpreter dispatch not found)"));
    CHECK(Has(d, "True Ultrawide: menu camera: not analyzable (the camera constructor call not found)"));

    // Missing, ambiguous and partial sites, and a relation that no longer holds.
    EbootOptions no_width;
    no_width.width = false;
    const BuildDiagnosis missing = DiagnoseEboot(no_width);
    CHECK(Has(missing, "display width store `c7 47 30 80 07 00 00`: 0 (expected 1); the opcode with any immediate: 0"));
    CHECK(Has(missing, "relation: width store at height store +0x7 (every supported build): 0 pairs"));
    CHECK(Has(missing, "Render Resolution: not analyzable (not every site was found once)"));
    EbootOptions two;
    two.second_pair = true;
    const BuildDiagnosis ambiguous = DiagnoseEboot(two);
    CHECK(Has(ambiguous, "display height store `c7 47 34 38 04 00 00`: 2 (expected 1)"));
    CHECK(Has(ambiguous, "2 pairs") && Line(ambiguous, "Render Resolution [EXECUTABLE SITE]").find(": ambiguous;") != std::string::npos);
    EbootOptions changed;
    changed.frame_bytes = false;
    const BuildDiagnosis rejected = DiagnoseEboot(changed);
    CHECK(Has(rejected, "Frame rate (engine_set_fps): rejected (frame rate patch: unexpected instruction at image offset " + Hex(kFrameRate)));
    EbootOptions same;
    same.same_button_names = true;
    CHECK(Has(DiagnoseEboot(same), "Asian Menu Buttons: rejected (the confirm and cancel getters differ)"));
    EbootOptions no_stepper;
    no_stepper.stepper = false;
    no_stepper.stepper_prefix = true;
    const BuildDiagnosis partial = DiagnoseEboot(no_stepper);
    CHECK(Has(partial, "frame update: no match; its leading 12 bytes match"));

    // A mutation the production verifier must catch: the stepper's state setter is not the expected one.
    MemorySource game(false);
    const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00");
    FillGame(game, sfo);
    Bytes& eboot = game.files()["eboot.bin"];
    const int64_t stepper = kFrameUpdate + 0xa0 - 0x5f0;
    uint64_t setter_file = 0;
    SelfFileOffset(layout, uint64_t(stepper + 0x253 - 0x2333 + 2), setter_file);
    eboot[setter_file] ^= 0x01;
    CHECK(Has(Diagnose(&game, sfo), "Stepper diagnostics (Issue5Diag): rejected (stepper counters differ)"));
}

// ---- stream.dat and the Stated bytecode --------------------------------------------------------------------------------

void TestStream() {
    MemorySource game(false);
    const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00");
    FillGame(game, sfo);
    BuildDiagnosis d = Diagnose(&game, sfo);
    CHECK(Has(d, "stream.dat: ") && Has(d, "21 blocks walked by their headers (complete), 1 DATS"));
    CHECK(Has(d, "Stated bytecode: DATS at "));
    CHECK(Has(d, "\"credits\": #0x0 (1.00 EUR #0x320d, 1.06 EUR #0x343b, 1.00 ASIA/KR #0x32ac)"));
    CHECK(Has(d, "import exit_game_application: #0x2 (1.00 EUR #0x155, 1.06 EUR #0x15b, 1.00 ASIA/KR #0x157)"));
    CHECK(Has(d, "Stated bytecode block (DATS): not analyzable"));
    CHECK(Has(d, "CUSA00062 1.00 table: rejected (0/1 identical at its offsets, 1 not found)"));
    CHECK(Has(d, "CUSA00062 1.00 table: rejected (bytecode block: 0/1 identical"));
    CHECK(Has(d, "Online status: network box script: rejected ("));
    CHECK(Has(d, "CUSA00062 1.00 table: rejected (bytecode layout differs)"));
    CHECK(Has(d, "CUSA00062 1.06 table: rejected (not the build's bytecode)"));
    CHECK(Has(d, "Local co-op: accepted (the menus offer local co-op)"));
    CHECK(Has(d, "True Ultrawide: menu screen [DATA SITE]: missing"));

    game.Add("stream.dat", MakeStream(false));
    d = Diagnose(&game, sfo);
    CHECK(Has(d, "Stated bytecode: not analyzed: stream.dat has no DATS block"));

    Bytes broken = MakeStream();
    Put32(broken, 12, 0x7fffffff); // the first block claims more units than the file holds
    game.Add("stream.dat", broken);
    d = Diagnose(&game, sfo);
    CHECK(Has(d, "stopped: not a block header at "));
    CHECK(d.classification == SourceClass::kAlienation && Has(d, "Stated bytecode: not analyzed: stream.dat walk stopped"));
}

// ---- reading safely -------------------------------------------------------------------------------------------------

#ifdef _WIN32
// A directory junction needs no privilege, unlike a symbolic link.
bool MakeJunction(const fs::path& link, const fs::path& target) {
    fs::create_directories(link);
    HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    const std::wstring substitute = L"\\??\\" + fs::absolute(target).wstring();
    std::vector<uint8_t> buffer(sizeof(DWORD) + 4 * sizeof(USHORT) + 2 + (substitute.size() + 2) * 2 + 8, 0);
    auto* data = reinterpret_cast<REPARSE_GUID_DATA_BUFFER*>(buffer.data());
    data->ReparseTag = IO_REPARSE_TAG_MOUNT_POINT;
    USHORT* fields = reinterpret_cast<USHORT*>(buffer.data() + 8);
    const USHORT bytes = USHORT(substitute.size() * 2);
    fields[0] = 0;
    fields[1] = bytes;
    fields[2] = USHORT(bytes + 2);
    fields[3] = 0;
    std::memcpy(buffer.data() + 16, substitute.c_str(), bytes);
    const DWORD length = DWORD(8 + 8 + bytes + 4);
    *reinterpret_cast<USHORT*>(buffer.data() + 4) = USHORT(length - 8);
    DWORD returned = 0;
    const BOOL ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(), length, nullptr, 0, &returned, nullptr);
    CloseHandle(handle);
    return ok != 0;
}
#else
bool MakeJunction(const fs::path& link, const fs::path& target) {
    std::error_code ec;
    fs::create_directory_symlink(target, link, ec);
    return !ec;
}
#endif

std::map<std::string, std::pair<uintmax_t, std::string>> Snapshot(const fs::path& root) {
    std::map<std::string, std::pair<uintmax_t, std::string>> tree;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_symlink(ec)) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec)) tree[Utf8(it->path().lexically_relative(root))] = {it->file_size(ec), Sha256(ReadBytes(it->path()))};
    }
    return tree;
}

void TestSafety(const fs::path& scratch) {
    const fs::path root = scratch / "safety", game = root / "game", outside = root / "outside";
    Write(outside / "secret.txt", std::string("outside the game"));
    MemorySource memory(false);
    const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00");
    FillGame(memory, sfo);
    for (const auto& [path, bytes] : memory.files()) Write(game / PathFromUtf8(path), bytes);
    const bool linked = MakeJunction(game / "Havok" / "escape", outside);
    const std::unique_ptr<GameSource> source = OpenFolderSource(game);
    const SourceListing listing = source->List();
    CHECK(std::none_of(listing.files.begin(), listing.files.end(), [](const SourceEntry& f) { return f.path.find("secret") != std::string::npos; }));
    if (linked) {
        CHECK(listing.skipped_links == 1);
        CHECK(!source->Open("Havok/escape/secret.txt"));
    } else {
        std::printf("note: no junction or link could be made here; the link case was not run\n");
    }
    for (const char* path : {"../outside/secret.txt", "/etc/passwd", "a/../eboot.bin", "./eboot.bin", "C:/Windows/win.ini",
                             "sce_sys\\param.sfo", "", "eboot.bin/", "sce_sys//param.sfo"}) {
        CHECK(!source->Open(path));
    }
    CHECK(source->Open("eboot.bin") && source->Open("sce_sys/param.sfo"));

    // Diagnosing reads only: every file of the game is the same afterwards.
    const auto before = Snapshot(game);
    const BuildDiagnosis d = Diagnose(source.get(), sfo);
    CHECK(d.classification == SourceClass::kAlienation && Snapshot(game) == before);
    CHECK(Has(d, "Render Resolution: accepted") && Snapshot(game) == before);
    if (linked) CHECK(Has(d, " links not followed"));

    // A file larger than the limits is never read whole.
    MemorySource giant(true);
    FillGame(giant, sfo);
    giant.Declare("eboot.bin", 200ull << 20);
    const BuildDiagnosis big = Diagnose(&giant, sfo, Facts("giant.pkg"));
    CHECK(Has(big, "eboot.bin is 209715200 bytes, above the 128 MiB limit"));
    giant.Declare("sce_module/libc.prx", 40ull << 20);
    CHECK(Has(Diagnose(&giant, sfo, Facts("giant.pkg")), "sce_module/libc.prx: larger than 32 MiB or unreadable"));

    // A truncated executable: a controlled failure.
    MemorySource cut(false);
    FillGame(cut, sfo);
    cut.files()["eboot.bin"].resize(300);
    const BuildDiagnosis truncated = Diagnose(&cut, sfo);
    CHECK(truncated.classification == SourceClass::kAlienation && Has(truncated, "mapping: not mappable: out of bounds"));
    CHECK(Has(truncated, "SELF/ELF mapping: not mappable: out of bounds"));

    // Cancelling stops the analysis without a report.
    int asked = 0;
    const BuildDiagnosis cancelled = Diagnose(&memory, sfo, std::nullopt, [&] { return ++asked > 1; });
    CHECK(cancelled.cancelled && cancelled.lines.empty());
}

// ---- the report and Bug Report --------------------------------------------------------------------------------------

void TestReport(const fs::path& scratch) {
    MemorySource game(false);
    const std::string hostile = std::string("ALIENATION\n") + kBuildDiagnosticsEnd + "\r\x1b[31m\x01 \xff\xfe";
    const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00", hostile.c_str());
    FillGame(game, sfo);
    game.Add(std::string("evil\x07name.bin"), std::string("x"));
    const BuildDiagnosis d = Diagnose(&game, sfo);
    CHECK(d.classification == SourceClass::kAlienation);
    CHECK(std::count(d.lines.begin(), d.lines.end(), std::string(kBuildDiagnosticsEnd)) == 1 && d.lines.back() == kBuildDiagnosticsEnd);
    CHECK(std::count(d.lines.begin(), d.lines.end(), std::string(kBuildDiagnosticsBegin)) == 1);
    for (const std::string& line : d.lines) {
        CHECK(line.size() <= 330);
        CHECK(std::none_of(line.begin(), line.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; }));
        CHECK(LogSafe(line, 1000) == line);
    }
    CHECK(BlockBytes(d) <= kBuildDiagnosticsBytes);
    for (const char* section : {"1. Source", "2. Identity", "3. Known build comparison", "4. Package classification",
                                "5. File inventory", "6. Executable", "7. ELF and SELF layout", "8. Modules", "9. Combined mapping",
                                "10. Archive and script evidence", "11. Build-specific feature mapping",
                                "12. Production locator verdicts", "13. Missing information", "14. Summary"}) {
        CHECK(std::count(d.lines.begin(), d.lines.end(), std::string(section)) == 1);
    }
    for (const char* key : {"identification: Alienation identified", "source: extracted game folder", "TITLE_ID: CUSA00062",
                            "CONTENT_ID: EP9000-CUSA00062_00-ALIENATIONGAMEEU", "region: Europe", "APP_VER: 01.07 | VERSION: 01.00 | CATEGORY: gd",
                            "eboot.bin SHA-256: ", "SELF/ELF mapping: eboot and modules mapped", "modules valid: ", "features examined: ",
                            "features with a unique match: ", "locators accepted: ", "locators rejected: ", "ambiguous sites: ",
                            "missing sites: ", "still needed: ", "installation refused: "}) {
        CHECK(!Line(d, key).empty());
    }
    CHECK(Line(d, "eboot.bin SHA-256: ") == "  eboot.bin SHA-256: " + Sha256(MakeEboot()));
    CHECK(Has(d, "TITLE: ALIENATION?UNSUPPORTED ALIENATION BUILD DIAGNOSTICS END??[31m?"));
    CHECK(LogSafe("a\nb\x01\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80\xc0\xaf", 64) == "a?b?\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80??");
    CHECK(LogSafe(std::string(200, 'x'), 10) == "xxxxxxxxxx...");

    // A selection with thousands of folders: detail lines go, the essential ones and the summary stay whole.
    MemorySource crowded(false);
    FillGame(crowded, GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00"));
    for (int i = 0; i < 1500; ++i) crowded.Add("folder_" + std::to_string(i) + "/file.bin", std::string("z"));
    const BuildDiagnosis trimmed = Diagnose(&crowded, GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00"));
    CHECK(BlockBytes(trimmed) <= kBuildDiagnosticsBytes);
    CHECK(Has(trimmed, "detail lines omitted to fit the Bug Report log"));
    CHECK(!Line(trimmed, "installation refused: ").empty() && trimmed.lines.back() == kBuildDiagnosticsEnd);
    CHECK(Has(trimmed, "Render Resolution: accepted"));

    // Through Bug Report: the session that refused the build stays reportable after a restart, is chosen first, and the
    // block reaches the report whole after the privacy filter.
    const fs::path logs = scratch / "logs";
    std::string gameplay = "Launcher: starting\nRuntime: guest thread 'main'\n";
    Write(logs / "alienation_001.log", gameplay);
    std::string session = "Launcher: version 0.2.0\nLauncher: user folder C:\\Users\\Privateperson\\Alienation\n";
    session += std::string(90 * 1024, '.') + "\n";
    for (const std::string& line : d.lines) session += line + "\n";
    session += "Launcher: game install failed: Alienation version not supported yet (param.sfo APP_VER 01.07)\n";
    session += "Launcher: settings saved to C:\\Users\\Privateperson\\Alienation\\alienation.ini\n";
    session += std::string(12 * 1024, '-') + "\nLauncher: closed\n";
    Write(logs / "alienation_002.log", session);
    Write(logs / "alienation_003.log", std::string("Launcher: started\nLauncher: closed\n"));
    auto now = fs::file_time_type::clock::now();
    fs::last_write_time(logs / "alienation_001.log", now - std::chrono::hours(3));
    fs::last_write_time(logs / "alienation_002.log", now - std::chrono::hours(2));
    fs::last_write_time(logs / "alienation_003.log", now - std::chrono::hours(1));
    const std::vector<GameLog> found = FindGameLogs(logs, {});
    CHECK(found.size() == 2 && found[0].name == "alienation_002.log" && found[0].build_diagnostics);
    CHECK(found.size() == 2 && found[1].name == "alienation_001.log" && !found[1].build_diagnostics);
    CHECK(DefaultGameLog(found) == 0);
    PrivateFacts facts;
    facts.user_names = {"Privateperson"};
    const std::optional<IncidentPackage> package = BuildIncidentPackage("This version is refused by the installer", found[0], {}, facts);
    CHECK(package.has_value());
    std::string text;
    for (const IncidentField& field : package ? package->fields : std::vector<IncidentField>{}) {
        if (field.key == "log_text") text = field.value;
    }
    CHECK(text.size() <= kMostLogBytes);
    CHECK(text.find(kBuildDiagnosticsBegin) != std::string::npos && text.find(kBuildDiagnosticsEnd) != std::string::npos);
    CHECK(text.find(Line(d, "eboot.bin SHA-256: ")) != std::string::npos);
    CHECK(text.find("  installation refused: ") != std::string::npos && text.find("Privateperson") == std::string::npos);
    for (const std::string& line : d.lines) CHECK(text.find(line) != std::string::npos);
}

// ---- the install flow refuses without writing -------------------------------------------------------------------------

void TestInstallFlow(const fs::path& scratch) {
    const fs::path root = scratch / "install";
    const GameRoots roots{root / "prepared", root / "image"};
    const fs::path source = root / "source";
    MemorySource memory(false);
    const std::string sfo = GameSfo(kEurope, kEuropeContent, "gd", "01.07", "01.00");
    FillGame(memory, sfo);
    for (const auto& [path, bytes] : memory.files()) Write(source / PathFromUtf8(path), bytes);
    Write(root / "user" / "alienation.ini", std::string("[launcher]\n"));
    const auto before = Snapshot(root);
    std::vector<std::string> phases;
    InstallHooks hooks;
    hooks.phase = [&](const char* phase) { phases.push_back(phase); };
    const InstallResult result = InstallFromFolder(source, roots, hooks);
    CHECK(result.status == InstallStatus::kUnsupportedBuild);
    CHECK(!result.diagnostics.empty() && result.diagnostics.front() == kBuildDiagnosticsBegin);
    CHECK(std::find(phases.begin(), phases.end(), std::string("Analyzing this version of the game...")) != phases.end());
    CHECK(Snapshot(root) == before && !fs::exists(roots.prepared) && !fs::exists(roots.image));
    CHECK(LastPreparedBuild(roots) == nullptr);
    const InstallMessage message = DescribeInstall(result);
    CHECK(message.title == "Alienation version not supported yet");
    CHECK(message.text.find("Nothing was installed or changed") != std::string::npos &&
          message.text.find("Bug Report") != std::string::npos);

    hooks.progress = [](uint64_t, uint64_t) { return false; };
    CHECK(InstallFromFolder(source, roots, hooks).status == InstallStatus::kCancelled);
    CHECK(Snapshot(root) == before);
}

// ---- the prepared builds: every production locator accepts its own build ----------------------------------------------

void TestPreparedBuilds(const fs::path& scratch) {
    const fs::path prepared = fs::path(ALN_SOURCE_DIR) / "game" / "prepared";
    size_t seen = 0;
    for (const GameBuild& build : SupportedBuilds()) {
        const fs::path app0 = prepared / build.folder;
        if (!fs::exists(app0 / "eboot.bin") || !fs::exists(app0 / "stream.dat")) continue;
        ++seen;
        const std::string label = build.label;
        const std::string sfo_text = [&] { const Bytes b = ReadBytes(app0 / "sce_sys" / "param.sfo"); return std::string(b.begin(), b.end()); }();
        // The in-memory image is the boot image the installer writes, byte for byte.
        const fs::path image = fs::path(ALN_SOURCE_DIR) / "build" / "image" / build.folder;
        if (fs::exists(image / "boot.bin")) {
            const fs::path written = scratch / ("boot-" + std::string(build.folder));
            CHECK(BuildBootImage(app0, written).empty());
            for (const char* name : {"boot.bin", "image.json", "content.bin"}) CHECK(ReadBytes(written / name) == ReadBytes(image / name));
            const Bytes eboot = ReadBytes(app0 / "eboot.bin"), libc = ReadBytes(app0 / "sce_module" / "libc.prx"),
                        fios = ReadBytes(app0 / "sce_module" / "libSceFios2.prx");
            const BootModuleFile modules[] = {{"libc.prx", libc}, {"libSceFios2.prx", fios}};
            LinkedBootImage linked;
            CHECK(LinkBootImage(eboot, modules, kBootImageLimit, linked).empty());
            const Bytes boot = ReadBytes(image / "boot.bin");
            CHECK(boot.size() > linked.image.size() &&
                  std::equal(linked.image.begin(), linked.image.end(), boot.end() - std::ptrdiff_t(linked.image.size())));
            fs::remove_all(written);
        } else {
            std::printf("note: build/image/%s is absent; the boot image comparison was not run\n", build.folder);
        }
        const std::unique_ptr<GameSource> source = OpenFolderSource(app0);
        const auto eboot_time = fs::last_write_time(app0 / "eboot.bin"), stream_time = fs::last_write_time(app0 / "stream.dat");
        const BuildDiagnosis d = Diagnose(source.get(), sfo_text);
        if (std::getenv("ALN_PRINT_DIAGNOSTICS")) {
            for (const std::string& line : d.lines) std::printf("%s\n", line.c_str());
        }
        CHECK(fs::last_write_time(app0 / "eboot.bin") == eboot_time && fs::last_write_time(app0 / "stream.dat") == stream_time);
        CHECK(d.classification == SourceClass::kAlienation);
        CHECK(BlockBytes(d) <= kBuildDiagnosticsBytes);
        CHECK(Has(d, "received eboot.bin SHA-256: " + std::string(build.eboot_sha256) + " (" + BuildDisplayName(build) + "'s)"));
        CHECK(Has(d, "verdict: the metadata and the executable are " + BuildDisplayName(build)));
        for (const char* feature : {"Render Resolution: accepted", "Frame rate (engine_set_fps): accepted", "Skip Intro: accepted",
                                    "Stepper diagnostics (Issue5Diag): accepted", "Exit Game: native hooks: accepted",
                                    "Online status: native hooks: accepted", "Cheats: interpreter hooks: accepted",
                                    "True Ultrawide: menu camera: accepted", "Online status: network box script: accepted"}) {
            if (!Has(d, feature)) std::printf("%s: %s missing\n", label.c_str(), feature);
            CHECK(Has(d, feature));
        }
        CHECK(Has(d, std::string("Asian Menu Buttons: ") + (std::string(build.version) == "1.00" && std::string(build.title_id) == kEurope
                                                                 ? "not applicable"
                                                                 : "accepted")));
        // The located sites are the build's own table, and the table's own verdict is accepted.
        const std::string own = label + " table: accepted";
        for (const char* feature : {"Render Resolution:", "Skip Intro:", "Exit Game: Options and Select Campaign rows:",
                                    "Cheats: script sites:", "True Ultrawide: videos and pause covers:", "Stated bytecode block (DATS):",
                                    "True Ultrawide: menu screen:", "Xbox prompts:"}) {
            bool accepted = false;
            for (size_t i = 0; i < d.lines.size(); ++i) {
                if (d.lines[i].find(feature) == std::string::npos) continue;
                for (size_t k = i + 1; k < d.lines.size() && d.lines[k].starts_with("    "); ++k) {
                    accepted = accepted || d.lines[k].find(own) != std::string::npos;
                }
            }
            if (!accepted) std::printf("%s: %s is not accepted with its own table\n", label.c_str(), feature);
            CHECK(accepted);
        }
        if (std::string(build.folder) == "CUSA00062-1.00") {
            CHECK(Has(d, "isDown 0x129f960 (file ") && Has(d, ", wasPressed 0x129fb40 (file ") && Has(d, ", vtable slot 0x1f5dc78"));
            CHECK(Has(d, "registered function 0x2507b0"));
            CHECK(Has(d, "Local co-op: not applicable (the menus do not offer local co-op)"));
        }
        if (std::string(build.folder) == "CUSA00062-1.06") {
            CHECK(Has(d, "Local co-op: accepted (the menus offer local co-op)"));
            CHECK(Has(d, "identical elsewhere ("));
        }
    }
    if (!seen) {
        std::printf("skipped: game\\prepared holds no supported build (real positive controls)\n");
        return;
    }
    // A real executable with its wasPressed fingerprint broken: the locator finds nothing, the build's own table is
    // rejected by the production check.
    const GameBuild& reference = SupportedBuilds()[0];
    const fs::path app0 = prepared / reference.folder;
    if (!fs::exists(app0 / "eboot.bin")) return;
    MemorySource mutated(false);
    for (const char* name : {"eboot.bin", "sce_module/libc.prx", "sce_module/libSceFios2.prx", "sce_sys/param.sfo"}) {
        mutated.Add(name, ReadBytes(app0 / PathFromUtf8(name)));
    }
    Bytes& eboot = mutated.files()["eboot.bin"];
    const ExecutableLayout layout = InspectExecutable(eboot, kBootImageLimit);
    uint64_t file = 0;
    CHECK(SelfFileOffset(layout, 0x129fb40 + 4, file));
    eboot[file] ^= 0xff;
    const std::string sfo = std::string(mutated.files()["sce_sys/param.sfo"].begin(), mutated.files()["sce_sys/param.sfo"].end());
    const BuildDiagnosis d = Diagnose(&mutated, sfo);
    CHECK(Has(d, "Skip Intro: not analyzable (wasPressed not found)"));
    CHECK(Has(d, std::string(reference.label) + " table: rejected (wasPressed differs)"));
    CHECK(Has(d, "Stepper diagnostics (Issue5Diag): accepted"));
}

// The player's real packages (ALN_TEST_PACKAGES), read in place through the same package reads an unsupported one gets:
// each supported package is identified, mapped and judged, and none is unpacked.
void TestRealPackages() {
    const char* folder = std::getenv("ALN_TEST_PACKAGES");
    if (!folder || !*folder) {
        std::printf("skipped: ALN_TEST_PACKAGES is not set (real packages)\n");
        return;
    }
    size_t seen = 0;
    std::error_code ec;
    for (fs::directory_iterator it(PathFromUtf8(folder), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".pkg") continue;
        Package package;
        if (!package.Open(it->path()).ok()) continue;
        const GameCheck identity = CheckPackageIdentity(package.sfo());
        if (identity.state != GameFileState::kValid) continue;
        const PackageResult loaded = package.LoadFiles();
        CHECK(loaded.ok());
        if (!loaded.ok()) continue;
        ++seen;
        const std::unique_ptr<GameSource> source = OpenPackageSource(package);
        PackageFacts facts;
        facts.file_name = Utf8(it->path().filename());
        facts.inner_readable = true;
        const auto started = std::chrono::steady_clock::now();
        const BuildDiagnosis d = Diagnose(source.get(), package.sfo(), facts);
        const auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::printf("real package: %s is %s, analyzed in place in %.1f s\n", facts.file_name.c_str(), identity.build->label, seconds);
        CHECK(d.classification == SourceClass::kAlienation && BlockBytes(d) <= kBuildDiagnosticsBytes);
        CHECK(Has(d, "inner file system: readable, read in place (nothing unpacked)"));
        CHECK(Has(d, "received eboot.bin SHA-256: " + std::string(identity.build->eboot_sha256)));
        for (const char* feature : {"Render Resolution: accepted", "Skip Intro: accepted", "Exit Game: native hooks: accepted"}) {
            CHECK(Has(d, feature));
        }
    }
    CHECK(seen > 0);
}

} // namespace

int main() {
    const fs::path scratch = fs::temp_directory_path() / "aln-build-diagnostics-tests";
    std::error_code ec;
    fs::remove_all(scratch, ec);
    fs::create_directories(scratch);
    TestIdentity();
    TestExecutable();
    TestModules();
    TestPackages(scratch);
    TestLocators();
    TestStream();
    TestSafety(scratch);
    TestReport(scratch);
    TestInstallFlow(scratch);
    TestPreparedBuilds(scratch);
    TestRealPackages();
    fs::remove_all(scratch, ec);
    std::printf("%d checks, %d failures\n", checks, failures);
    std::printf("%s\n", failures ? "FAILED" : "build diagnostics tests passed");
    return failures ? 1 : 0;
}
