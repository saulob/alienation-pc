#include "build_diagnostics.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <system_error>

#include <zlib.h>

#include "boot_image.h"
#include "build_features.h"
#include "build_scan.h"
#include "crypto.h"
#include "game_files.h"
#include "game_profile.h"
#include "pkg_extract.h"
#include "utf8.h"

namespace aln {
namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using features::Feature;
using features::StreamBlock;
using scan::Hex;

constexpr uint64_t kMaxExecutable = 128ull << 20;
constexpr uint64_t kMaxModule = 32ull << 20;
constexpr uint64_t kMaxHashed = 8ull << 20;
constexpr uint64_t kMinImageLimit = 64ull << 20, kMaxImageLimit = 256ull << 20;
constexpr size_t kMaxSourceFiles = 20000;
constexpr int kMaxDepth = 16;
constexpr size_t kMaxBlocks = 250000;
constexpr uint64_t kMaxBytecodeCompressed = 32ull << 20, kMaxBytecode = 64ull << 20;
constexpr uint32_t kBlockUnit = 64, kBytecodeHeader = 0x28, kBytecodeMagic = 0x214e0403u;
constexpr uint32_t kDatsType = 0x53544144u;
constexpr size_t kWindow = 1u << 20;
constexpr size_t kMaxLine = 320;
constexpr size_t kListedHeaders = 16, kListedSegments = 24, kListedOtherFiles = 16, kListedEvidence = 8;
constexpr const char* kHashedFiles[] = {"sce_sys/param.sfo", "sce_discmap.plt", "sce_discmap_patch.plt",
                                        "sce_sys/about/right.sprx", "sce_sys/npbind.dat", "sce_sys/nptitle.dat"};
constexpr const char* kSizedFiles[] = {"stream.dat", "audio.pck", "video/intro.mp4", "video/loading.mp4", "video/splash.mp4",
                                       "video/splash_SIE.mp4", "video/title.mp4"};
constexpr const char* kPlayerRigs[] = {"Havok/Player_Biosuit/", "Havok/Player_Ninja/", "Havok/Player_Tank/"};
constexpr const char* kKnownTitles[] = {"CUSA04181"}; // the USA release: Alienation, never supported

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

std::string Sha256(std::span<const uint8_t> data) {
    uint8_t digest[32];
    if (!crypto::Sha256(data.data(), data.size(), digest)) {
        return {};
    }
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    for (const uint8_t byte : digest) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex;
}

bool IsLink(const fs::path& path) {
    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(path, ec))) {
        return true;
    }
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return false;
#endif
}

// A relative '/' path with no empty, "." or ".." component and nothing that could name another root.
bool SafeRelative(const std::string& path) {
    if (path.empty() || path.size() > 512 || path.front() == '/' || path.find('\\') != std::string::npos ||
        path.find(':') != std::string::npos) {
        return false;
    }
    size_t start = 0;
    while (start <= path.size()) {
        const size_t end = std::min(path.find('/', start), path.size());
        const std::string_view part(path.data() + start, end - start);
        if (part.empty() || part == "." || part == "..") {
            return false;
        }
        start = end + 1;
    }
    return std::none_of(path.begin(), path.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; });
}

class FolderFile final : public SourceReader {
public:
    FolderFile(std::ifstream in, uint64_t size) : in_(std::move(in)), size_(size) {}
    uint64_t Size() const override { return size_; }
    bool Read(uint64_t offset, size_t length, Bytes& out) override {
        out.clear();
        if (offset > size_ || size_ - offset < length) {
            return false;
        }
        out.resize(length);
        in_.clear();
        in_.seekg(std::streamoff(offset));
        if (!in_.read(reinterpret_cast<char*>(out.data()), std::streamsize(length)) || in_.gcount() != std::streamsize(length)) {
            out.clear();
            return false;
        }
        return true;
    }

private:
    std::ifstream in_;
    uint64_t size_;
};

class FolderSource final : public GameSource {
public:
    explicit FolderSource(fs::path root) : root_(std::move(root)) {}

    bool IsPackage() const override { return false; }

    SourceListing List() const override {
        SourceListing listing;
        std::error_code ec;
        fs::recursive_directory_iterator it(root_, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            const fs::path& path = it->path();
            if (IsLink(path)) {
                ++listing.skipped_links;
                it.disable_recursion_pending();
                continue;
            }
            std::error_code item;
            if (it->is_directory(item)) {
                if (it.depth() >= kMaxDepth) {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (!it->is_regular_file(item) || item) {
                continue;
            }
            if (listing.files.size() >= kMaxSourceFiles) {
                listing.truncated = true;
                break;
            }
            std::string relative = Utf8(path.lexically_relative(root_));
            std::replace(relative.begin(), relative.end(), '\\', '/');
            listing.files.push_back({std::move(relative), it->file_size(item)});
        }
        if (ec) {
            listing.error = ec.message();
        }
        return listing;
    }

    std::unique_ptr<SourceReader> Open(const std::string& path) const override {
        if (!SafeRelative(path) || IsLink(root_)) {
            return nullptr;
        }
        fs::path file = root_;
        size_t start = 0;
        while (start < path.size()) {
            const size_t end = std::min(path.find('/', start), path.size());
            file /= PathFromUtf8(path.substr(start, end - start));
            if (IsLink(file)) {
                return nullptr;
            }
            start = end + 1;
        }
        std::error_code ec;
        if (!fs::is_regular_file(fs::symlink_status(file, ec)) || ec) {
            return nullptr;
        }
        std::ifstream in(file, std::ios::binary);
        if (!in) {
            return nullptr;
        }
        in.seekg(0, std::ios::end);
        const std::streamoff size = in.tellg();
        if (size < 0 || uint64_t(size) != fs::file_size(file, ec) || ec) {
            return nullptr;
        }
        return std::make_unique<FolderFile>(std::move(in), uint64_t(size));
    }

private:
    fs::path root_;
};

// Small reads go through one cached window, so walking a file's block headers decrypts each part of it once.
class PackageRangeFile final : public SourceReader {
public:
    PackageRangeFile(Package& package, std::string path, uint64_t size) : package_(package), path_(std::move(path)), size_(size) {}
    uint64_t Size() const override { return size_; }
    bool Read(uint64_t offset, size_t length, Bytes& out) override {
        out.clear();
        if (offset > size_ || size_ - offset < length) {
            return false;
        }
        if (length > kWindow / 2) {
            return package_.ReadFileRange(path_, offset, length, out).ok();
        }
        if (window_.empty() || offset < window_at_ || offset + length > window_at_ + window_.size()) {
            const uint64_t at = offset - offset % (kWindow / 2);
            if (!package_.ReadFileRange(path_, at, size_t(std::min<uint64_t>(kWindow, size_ - at)), window_).ok()) {
                window_.clear();
                return false;
            }
            window_at_ = at;
        }
        out.assign(window_.begin() + std::ptrdiff_t(offset - window_at_),
                   window_.begin() + std::ptrdiff_t(offset - window_at_ + length));
        return true;
    }

private:
    Package& package_;
    std::string path_;
    uint64_t size_;
    Bytes window_;
    uint64_t window_at_ = 0;
};

class PackageSource final : public GameSource {
public:
    explicit PackageSource(Package& package) : package_(package), files_(package.Files()) {}

    bool IsPackage() const override { return true; }

    SourceListing List() const override {
        SourceListing listing;
        for (const PackageFile& file : files_) {
            if (listing.files.size() >= kMaxSourceFiles) {
                listing.truncated = true;
                break;
            }
            listing.files.push_back({file.path, file.size});
        }
        return listing;
    }

    std::unique_ptr<SourceReader> Open(const std::string& path) const override {
        if (!SafeRelative(path)) {
            return nullptr;
        }
        for (const PackageFile& file : files_) {
            if (file.path == path) {
                return std::make_unique<PackageRangeFile>(package_, path, file.size);
            }
        }
        return nullptr;
    }

private:
    Package& package_;
    std::vector<PackageFile> files_;
};

bool ReadAll(SourceReader& file, uint64_t most, Bytes& out) {
    out.clear();
    return file.Size() <= most && file.Read(0, size_t(file.Size()), out);
}

// ---- the report -----------------------------------------------------------------------------------------------------

enum Priority { kEssential = 0, kDetail = 1, kVerbose = 2 };

class Report {
public:
    void Section(const std::string& title) { sections_.push_back({title, {}}); }

    __attribute__((format(printf, 3, 4))) void Add(int priority, const char* format, ...) {
        va_list args;
        va_start(args, format);
        char text[kMaxLine + 64];
        std::vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        Put(priority, text);
    }

    // A list that never loses an item: its count, then the items on as many lines as they need.
    void PutList(int priority, const std::string& label, const std::vector<std::string>& items) {
        Put(priority, label + ": " + (items.empty() ? std::string("none") : std::to_string(items.size())));
        std::string line;
        for (const std::string& item : items) {
            if (!line.empty() && line.size() + item.size() + 2 > kMaxLine - 8) {
                Put(priority, "    " + line);
                line.clear();
            }
            line += (line.empty() ? "" : ", ") + item;
        }
        if (!line.empty()) {
            Put(priority, "    " + line);
        }
    }

    void Put(int priority, std::string text) {
        if (text.size() > kMaxLine) {
            text.resize(kMaxLine - 3);
            while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xc0) == 0x80) {
                text.pop_back();
            }
            if (!text.empty() && static_cast<unsigned char>(text.back()) >= 0xc0) {
                text.pop_back();
            }
            text += "...";
        }
        sections_.back().lines.push_back({priority, "  " + text});
    }

    // Detail lines go first, the lowest sections' verbose ones before anything else, until the block fits `budget`.
    std::vector<std::string> Finish(size_t budget) {
        for (int priority = kVerbose; priority >= kDetail && Bytes() > budget; --priority) {
            for (size_t s = sections_.size(); s-- > 0 && Bytes() > budget;) {
                auto& lines = sections_[s].lines;
                for (size_t i = lines.size(); i-- > 0 && Bytes() > budget;) {
                    if (lines[i].priority == priority) {
                        lines.erase(lines.begin() + std::ptrdiff_t(i));
                        ++sections_[s].omitted;
                    }
                }
            }
        }
        std::vector<std::string> out;
        out.push_back(kBuildDiagnosticsBegin);
        for (const Block& section : sections_) {
            out.push_back(section.title);
            for (const Line& line : section.lines) {
                out.push_back(line.text);
            }
            if (section.omitted) {
                out.push_back("  (" + std::to_string(section.omitted) + " detail lines omitted to fit the Bug Report log)");
            }
        }
        out.push_back(kBuildDiagnosticsEnd);
        return out;
    }

private:
    struct Line {
        int priority;
        std::string text;
    };
    struct Block {
        std::string title;
        std::vector<Line> lines;
        size_t omitted = 0;
    };

    size_t Bytes() const {
        size_t total = std::strlen(kBuildDiagnosticsBegin) + std::strlen(kBuildDiagnosticsEnd) + 2;
        for (const Block& section : sections_) {
            total += section.title.size() + 1 + (section.omitted ? 64 : 0);
            for (const Line& line : section.lines) {
                total += line.text.size() + 1;
            }
        }
        return total;
    }

    std::vector<Block> sections_;
};

// ---- what the selection is ------------------------------------------------------------------------------------------

struct Metadata {
    std::string title, title_id, content_id, app_ver, version, category;
    bool parsed = false;
};

Metadata ReadMetadata(const std::string& sfo) {
    Metadata m;
    m.parsed = sfo.size() >= 20 && std::memcmp(sfo.data(), "\0PSF", 4) == 0;
    m.title = SfoString(sfo, "TITLE");
    m.title_id = SfoString(sfo, "TITLE_ID");
    m.content_id = SfoString(sfo, "CONTENT_ID");
    m.app_ver = SfoString(sfo, "APP_VER");
    m.version = SfoString(sfo, "VERSION");
    m.category = SfoString(sfo, "CATEGORY");
    return m;
}

std::string ContentLabel(const std::string& content_id) {
    const size_t dash = content_id.rfind('-');
    return dash == std::string::npos ? std::string{} : content_id.substr(dash + 1);
}

std::string RegionOf(const std::string& content_id) {
    static const std::pair<const char*, const char*> kPrefixes[] = {
        {"EP", "Europe"}, {"UP", "USA"}, {"JP", "Japan"}, {"HP", "Asia"}, {"KP", "Korea"}, {"IP", "internal"}};
    std::string region = "unknown";
    for (const auto& [prefix, name] : kPrefixes) {
        if (content_id.starts_with(prefix)) {
            region = name;
        }
    }
    const std::string label = ContentLabel(content_id);
    if (label.size() >= 2) {
        region += " (prefix " + content_id.substr(0, std::min<size_t>(2, content_id.size())) + ", label suffix " +
                  label.substr(label.size() - 2) + ")";
    }
    return region;
}

bool VersionShape(const std::string& version) {
    return version.size() == 5 && std::isdigit(static_cast<unsigned char>(version[0])) &&
           std::isdigit(static_cast<unsigned char>(version[1])) && version[2] == '.' &&
           std::isdigit(static_cast<unsigned char>(version[3])) && std::isdigit(static_cast<unsigned char>(version[4]));
}

struct Walk {
    bool present = false;
    uint64_t size = 0;
    std::vector<StreamBlock> blocks;
    bool complete = false;
    std::string stop;
    size_t dats = 0;
};

struct Evidence {
    bool title_names = false, content_names = false, known_title = false, exact_known = false;
    bool stream_chain = false, player_rigs = false, navmeshes = false, data_layout = false, executable = false;
    bool update = false;
    std::vector<std::string> lines;

    int Metadata() const { return int(title_names) + int(content_names) + int(known_title); }
    bool Strong() const { return stream_chain && (player_rigs || navmeshes); }
    bool Structure() const { return stream_chain || player_rigs || navmeshes || data_layout; }
    bool Identified() const {
        return Strong() || (exact_known && (Structure() || executable)) || (Metadata() >= 2 && (Structure() || (update && executable)));
    }
    bool Probable() const { return Metadata() >= 1 || stream_chain || player_rigs || navmeshes; }
};

Walk WalkStream(const GameSource* source, const std::function<bool()>& cancelled) {
    Walk walk;
    std::unique_ptr<SourceReader> file = source ? source->Open("stream.dat") : nullptr;
    if (!file) {
        return walk;
    }
    walk.present = true;
    walk.size = file->Size();
    uint64_t offset = 0;
    Bytes header;
    while (offset < walk.size) {
        if (walk.blocks.size() >= kMaxBlocks) {
            walk.stop = "block limit " + std::to_string(kMaxBlocks);
            return walk;
        }
        if ((walk.blocks.size() & 4095) == 0 && cancelled && cancelled()) {
            walk.stop = "cancelled";
            return walk;
        }
        if (walk.size - offset < 24 || !file->Read(offset, 24, header)) {
            walk.stop = "unreadable header at " + Hex(offset);
            return walk;
        }
        uint32_t words[6];
        std::memcpy(words, header.data(), sizeof(words));
        const uint32_t id = uint32_t(offset / kBlockUnit);
        if (words[0] != id || words[4] != id || words[3] == 0 || uint64_t(words[3]) * kBlockUnit > walk.size - offset ||
            uint64_t(words[1]) + kBytecodeHeader > uint64_t(words[3]) * kBlockUnit + kBlockUnit) {
            walk.stop = "not a block header at " + Hex(offset);
            return walk;
        }
        walk.blocks.push_back({offset, words[1], words[2], words[3], words[5]});
        walk.dats += words[5] == kDatsType;
        offset += uint64_t(words[3]) * kBlockUnit;
    }
    walk.complete = true;
    return walk;
}

std::string TypeName(uint32_t type) {
    std::string name;
    for (int i = 0; i < 4; ++i) {
        const char c = char(type >> (8 * i));
        name += std::isprint(static_cast<unsigned char>(c)) ? c : '?';
    }
    return name;
}

Evidence Classify(const Metadata& meta, const SourceListing& listing, const Walk& walk, std::span<const GameBuild> builds) {
    Evidence e;
    e.update = meta.category == "gp";
    const std::string title = Lower(meta.title);
    e.title_names = title.find("alienation") != std::string::npos;
    e.content_names = Lower(ContentLabel(meta.content_id)).starts_with("alienation");
    for (const GameBuild& build : builds) {
        e.known_title = e.known_title || meta.title_id == build.title_id;
        e.exact_known = e.exact_known || (meta.title_id == build.title_id && meta.content_id == build.content_id);
    }
    const bool reference_title =
        std::any_of(std::begin(kKnownTitles), std::end(kKnownTitles), [&](const char* id) { return meta.title_id == id; });
    e.known_title = e.known_title || reference_title;
    if (e.title_names) {
        e.lines.push_back("TITLE names Alienation");
    }
    if (e.content_names) {
        e.lines.push_back("CONTENT_ID label " + LogSafe(ContentLabel(meta.content_id), 20) + " names Alienation");
    }
    if (e.exact_known) {
        e.lines.push_back("TITLE_ID and CONTENT_ID are a supported build's");
    } else if (e.known_title) {
        e.lines.push_back("TITLE_ID " + LogSafe(meta.title_id, 12) +
                          (reference_title ? " is the USA Alienation release (never supported)" : " is a supported Alienation title"));
    }
    std::set<std::string> present;
    size_t navmeshes = 0;
    for (const SourceEntry& file : listing.files) {
        present.insert(file.path);
        navmeshes += file.path.starts_with("Navmeshes/an.levels.") && file.path.ends_with(".navmesh");
    }
    size_t rig_folders = 0;
    for (const char* rig : kPlayerRigs) {
        rig_folders += std::any_of(listing.files.begin(), listing.files.end(),
                                   [&](const SourceEntry& f) { return f.path.starts_with(rig); });
    }
    e.player_rigs = rig_folders >= 2;
    e.navmeshes = navmeshes >= 3;
    e.stream_chain = walk.complete && walk.dats >= 1 && walk.blocks.size() >= 16;
    e.data_layout = present.contains("stream.dat") && present.contains("audio.pck") && present.contains("video/title.mp4");
    e.executable = present.contains("eboot.bin");
    if (e.stream_chain) {
        e.lines.push_back("stream.dat is a chain of " + std::to_string(walk.blocks.size()) + " Housemarque blocks with " +
                          std::to_string(walk.dats) + " Stated bytecode (DATS) block");
    }
    if (e.player_rigs) {
        e.lines.push_back("Havok holds " + std::to_string(rig_folders) + " of 3 player rigs (Biosuit, Ninja, Tank)");
    }
    if (e.navmeshes) {
        e.lines.push_back(std::to_string(navmeshes) + " Navmeshes/an.levels.*.navmesh files");
    }
    if (e.data_layout && !e.stream_chain) {
        e.lines.push_back("stream.dat, audio.pck and video/title.mp4 are present (by name)");
    }
    if (e.update && e.executable) {
        e.lines.push_back("an update (CATEGORY gp) carrying eboot.bin");
    }
    if (e.lines.empty()) {
        e.lines.push_back("nothing names Alienation: neither param.sfo nor the files");
    }
    return e;
}

// ---- the executable -------------------------------------------------------------------------------------------------

struct Module {
    std::string name;
    bool present = false;
    std::string why_absent;
    Bytes bytes;
    std::string sha256;
    ExecutableLayout layout;
};

struct Mapping {
    bool eboot_present = false;
    std::string eboot_absent;
    Bytes eboot;
    std::string eboot_sha256;
    ExecutableLayout eboot_layout;
    std::vector<Module> modules;
    LinkedBootImage linked;
    std::string link_error;
    bool linked_ok = false, eboot_only = false;
    uint64_t limit = 0;
    Bytes image; // the linked image with relocations applied in memory, and a zeroed guard band
    size_t relocated = 0;
    features::ImageInput input;
};

std::string SegmentText(const ElfProgramHeader& p) {
    switch (p.type) {
    case 1: return "LOAD";
    case 2: return "DYNAMIC";
    case 3: return "INTERP";
    case 4: return "NOTE";
    case 7: return "TLS";
    case 0x61000000: return "SCE_DYNLIBDATA";
    case 0x61000001: return "SCE_PROCPARAM";
    case 0x61000002: return "SCE_MODULE_PARAM";
    case 0x61000010: return "SCE_RELRO";
    case 0x6fffff00: return "SCE_COMMENT";
    case 0x6fffff01: return "SCE_VERSION";
    case 0x6474e550: return "GNU_EH_FRAME";
    }
    return Hex(p.type);
}

std::string ElfTypeText(uint16_t type) {
    switch (type) {
    case 0xfe00: return "0xfe00 SCE executable";
    case 0xfe10: return "0xfe10 SCE dynamic executable";
    case 0xfe18: return "0xfe18 SCE dynamic library";
    case 0xfe0c: return "0xfe0c SCE stub library";
    case 2: return "2 executable";
    case 3: return "3 shared object";
    }
    return Hex(type) + " unknown";
}

const char* Permissions(uint32_t flags) {
    static const char* const names[] = {"---", "--x", "-w-", "-wx", "r--", "r-x", "rw-", "rwx"};
    return names[flags & 7];
}

uint64_t ImageLimit(uint64_t input) {
    return std::clamp(input > kMaxImageLimit ? kMaxImageLimit : input * 4, kMinImageLimit, kMaxImageLimit);
}

Mapping MapExecutable(const GameSource* source, bool update) {
    Mapping m;
    std::unique_ptr<SourceReader> eboot = source ? source->Open("eboot.bin") : nullptr;
    if (!eboot) {
        m.eboot_absent = !source ? "the package's files cannot be read"
                         : update ? "this update carries no eboot.bin: the finished executable is the base's or an earlier update's"
                                  : "eboot.bin is absent or cannot be opened safely";
    } else if (eboot->Size() > kMaxExecutable) {
        m.eboot_absent = "eboot.bin is " + std::to_string(eboot->Size()) + " bytes, above the " +
                         std::to_string(kMaxExecutable >> 20) + " MiB limit";
    } else if (!ReadAll(*eboot, kMaxExecutable, m.eboot)) {
        m.eboot_absent = "eboot.bin cannot be read";
    } else {
        m.eboot_present = true;
        m.eboot_sha256 = Sha256(m.eboot);
    }
    uint64_t total = m.eboot.size();
    for (const char* name : kBundledModules) {
        Module module;
        module.name = name;
        std::unique_ptr<SourceReader> file = source ? source->Open(std::string("sce_module/") + name) : nullptr;
        if (!file) {
            module.why_absent = update ? "absent from this update: expected in the base package" : "absent";
        } else if (file->Size() > kMaxModule || !ReadAll(*file, kMaxModule, module.bytes)) {
            module.why_absent = "larger than " + std::to_string(kMaxModule >> 20) + " MiB or unreadable";
        } else {
            module.present = true;
            module.sha256 = Sha256(module.bytes);
            total += module.bytes.size();
        }
        m.modules.push_back(std::move(module));
    }
    m.limit = ImageLimit(total);
    if (m.eboot_present) {
        m.eboot_layout = InspectExecutable(m.eboot, m.limit);
    }
    std::vector<BootModuleFile> linked;
    for (Module& module : m.modules) {
        if (module.present) {
            module.layout = InspectExecutable(module.bytes, m.limit);
            linked.push_back({module.name, module.bytes});
        }
    }
    if (!m.eboot_present || !m.eboot_layout.mappable) {
        return m;
    }
    m.eboot_only = linked.size() != m.modules.size();
    if (m.eboot_only) {
        linked.clear();
    }
    m.link_error = LinkBootImage(m.eboot, linked, m.limit, m.linked);
    m.linked_ok = m.link_error.empty();
    if (!m.linked_ok && !m.eboot_only) {
        LinkedBootImage alone;
        if (LinkBootImage(m.eboot, {}, m.limit, alone).empty()) {
            m.linked = std::move(alone);
            m.eboot_only = true;
        }
    }
    if (m.linked.image.empty()) {
        return m;
    }
    m.image.assign(m.linked.image.size() + features::kImageGuard, 0);
    std::memcpy(m.image.data(), m.linked.image.data(), m.linked.image.size());
    const uint64_t base = uint64_t(reinterpret_cast<uintptr_t>(m.image.data()));
    for (const LinkedRelocation& r : m.linked.relocations) {
        if (r.kind == 0 && r.target <= m.linked.image.size() && m.linked.image.size() - r.target >= 8) {
            const uint64_t value = base + uint64_t(r.value);
            std::memcpy(m.image.data() + r.target, &value, sizeof(value));
            ++m.relocated;
        }
    }
    m.input.image = m.image.data();
    m.input.size = m.linked.image.size();
    for (const LinkedSegment& segment : m.linked.segments) {
        if ((segment.flags & 1) && segment.address < m.linked.eboot_size) {
            m.input.code.push_back({segment.address, std::min(segment.address + segment.size, m.linked.eboot_size)});
        }
    }
    m.linked.image.clear();
    m.linked.image.shrink_to_fit();
    m.eboot.clear();
    m.eboot.shrink_to_fit();
    for (Module& module : m.modules) {
        module.bytes.clear();
        module.bytes.shrink_to_fit();
    }
    return m;
}

std::optional<features::BytecodeInput> InflateBytecode(const GameSource* source, const Walk& walk, std::string& why) {
    const auto dats = std::find_if(walk.blocks.begin(), walk.blocks.end(), [](const StreamBlock& b) { return b.type == kDatsType; });
    if (!walk.present) {
        why = "stream.dat is not in the selection";
        return std::nullopt;
    }
    if (dats == walk.blocks.end()) {
        why = walk.complete ? "stream.dat has no DATS block" : "stream.dat walk stopped: " + walk.stop;
        return std::nullopt;
    }
    if (walk.dats > 1) {
        why = std::to_string(walk.dats) + " DATS blocks: the bytecode block is ambiguous";
        return std::nullopt;
    }
    if (dats->zsize > kMaxBytecodeCompressed || dats->dsize > kMaxBytecode || dats->dsize < kBytecodeHeader) {
        why = "the DATS block is outside the size limits";
        return std::nullopt;
    }
    std::unique_ptr<SourceReader> file = source->Open("stream.dat");
    Bytes compressed;
    if (!file || !file->Read(dats->offset + kBytecodeHeader, dats->zsize, compressed)) {
        why = "the DATS payload cannot be read";
        return std::nullopt;
    }
    features::BytecodeInput bytecode;
    bytecode.block = *dats;
    bytecode.size = dats->dsize;
    bytecode.sdat.assign(size_t(dats->dsize) + features::kImageGuard, 0);
    if (dats->zsize == dats->dsize) {
        std::memcpy(bytecode.sdat.data(), compressed.data(), compressed.size());
    } else {
        uLongf length = dats->dsize;
        if (uncompress(bytecode.sdat.data(), &length, compressed.data(), uLong(compressed.size())) != Z_OK || length != dats->dsize) {
            why = "the DATS payload does not inflate to its size";
            return std::nullopt;
        }
    }
    uint32_t magic;
    std::memcpy(&magic, bytecode.sdat.data(), sizeof(magic));
    if (magic != kBytecodeMagic) {
        why = "the DATS block is not Stated bytecode (magic " + Hex(magic) + ")";
        return std::nullopt;
    }
    return bytecode;
}

// ---- the sections ---------------------------------------------------------------------------------------------------

std::string JoinOrNone(const std::vector<std::string>& items, const char* separator) {
    std::string text;
    for (const std::string& item : items) {
        text += (text.empty() ? "" : separator) + item;
    }
    return items.empty() ? std::string("none") : text;
}

std::string Shown(const std::string& value, size_t most = 64) {
    return value.empty() ? "(missing)" : LogSafe(value, most);
}

std::string Label(const GameBuild& build) {
    return BuildDisplayName(build);
}

std::string LayerText(const PackageLayer& layer) {
    return std::string(layer.update ? "gp" : "gd") + " " + layer.app_ver + "/" + layer.sfo_version;
}

const char* SourceKind(const DiagnosisRequest& request, const Metadata& meta, const SourceListing& listing) {
    const bool has_eboot = std::any_of(listing.files.begin(), listing.files.end(), [](const SourceEntry& f) { return f.path == "eboot.bin"; });
    if (request.package) {
        if (meta.category == "gp") return "update package";
        if (meta.category == "gd" && meta.version > meta.app_ver) return "complete package (base and update in one)";
        if (meta.category == "gd") return "base package";
        return "package of an unknown category";
    }
    if (!has_eboot) return meta.category == "gp" ? "extracted update folder without eboot.bin" : "incomplete extracted folder";
    if (meta.category == "gp") return "extracted update folder";
    return "extracted game folder";
}

void DescribeSource(Report& r, const DiagnosisRequest& request, const Metadata& meta, const SourceListing& listing) {
    r.Section("1. Source");
    r.Put(kEssential, std::string("kind: ") + SourceKind(request, meta, listing));
    if (request.package) {
        const PackageFacts& p = *request.package;
        r.Put(kEssential, "package file: " + LogSafe(p.file_name, 80) + ", " + std::to_string(p.file_size) + " bytes");
        r.Put(kDetail, "package header: content id " + Shown(p.content_id) + ", " + std::to_string(p.entries) + " entries, " +
                           std::to_string(p.files) + " files, " + std::to_string(p.declared_bytes) + " bytes declared");
        r.Put(kEssential, p.inner_readable ? "inner file system: readable, read in place (nothing unpacked)"
                                           : "inner file system: not readable: " + LogSafe(p.inner_problem, 120));
        if (!p.content_id.empty() && !meta.content_id.empty() && p.content_id != meta.content_id) {
            r.Put(kEssential, "contradiction: the package header's content id differs from param.sfo's CONTENT_ID");
        }
    }
    if (request.source) {
        r.Put(kDetail, "files listed: " + std::to_string(listing.files.size()) + (listing.truncated ? " (limit reached)" : "") +
                           (listing.skipped_links ? ", " + std::to_string(listing.skipped_links) + " links not followed" : "") +
                           (listing.error.empty() ? "" : ", listing stopped: " + LogSafe(listing.error, 80)));
    }
    r.Put(kEssential, request.context.empty() ? "installed game used as context: none; every fact below comes from the selection"
                                              : "installed game context (not from the selection): " + LogSafe(request.context, 220));
}

void DescribeIdentity(Report& r, const std::string& sfo, const Metadata& meta, SourceClass classification, const Evidence& e) {
    r.Section("2. Identity");
    r.Put(kEssential, std::string("classification: ") + SourceClassName(classification));
    for (const std::string& line : e.lines) {
        r.Put(kEssential, "evidence: " + line);
    }
    if (!meta.parsed) {
        r.Put(kEssential, "param.sfo: absent or not a PSF file");
    }
    r.Put(kEssential, "TITLE: " + Shown(meta.title));
    r.Put(kEssential, "TITLE_ID: " + Shown(meta.title_id, 16) + " | CONTENT_ID: " + Shown(meta.content_id, 40));
    r.Put(kEssential, "region from CONTENT_ID: " + (meta.content_id.empty() ? std::string("unknown") : RegionOf(meta.content_id)));
    r.Put(kEssential, "APP_VER: " + Shown(meta.app_ver, 12) + " | VERSION: " + Shown(meta.version, 12) + " | CATEGORY: " +
                          Shown(meta.category, 8) +
                          (meta.category == "gp" ? " (update)" : meta.category == "gd" ? " (base or complete game)" : ""));
    std::vector<std::string> missing, invalid, contradictions;
    for (const auto& [key, value] : {std::pair{"TITLE", meta.title}, {"TITLE_ID", meta.title_id}, {"CONTENT_ID", meta.content_id},
                                     {"APP_VER", meta.app_ver}, {"VERSION", meta.version}, {"CATEGORY", meta.category}}) {
        if (value.empty()) {
            missing.push_back(key);
        }
    }
    if (!meta.app_ver.empty() && !VersionShape(meta.app_ver)) invalid.push_back("APP_VER");
    if (!meta.version.empty() && !VersionShape(meta.version)) invalid.push_back("VERSION");
    if (!meta.category.empty() && meta.category != "gd" && meta.category != "gp") invalid.push_back("CATEGORY");
    if (meta.content_id.size() >= 16 && !meta.title_id.empty() && meta.content_id.compare(7, 9, meta.title_id) != 0) {
        contradictions.push_back("CONTENT_ID names another title id than TITLE_ID");
    }
    const std::string label = ContentLabel(meta.content_id);
    if (meta.content_id.starts_with("EP") && label.ends_with("KR")) contradictions.push_back("European prefix with a KR label");
    if (meta.content_id.starts_with("HP") && label.ends_with("EU")) contradictions.push_back("Asian prefix with an EU label");
    std::string other;
    size_t listed = 0;
    for (const SfoField& field : SfoFields(sfo)) {
        if (field.key == "TITLE" || field.key == "TITLE_ID" || field.key == "CONTENT_ID" || field.key == "APP_VER" ||
            field.key == "VERSION" || field.key == "CATEGORY" || (field.key.starts_with("TITLE_") && field.key.size() == 8)) {
            continue;
        }
        if (listed++ < 24) {
            other += (other.empty() ? "" : ", ") + LogSafe(field.key, 32) + "=" + LogSafe(field.value, 40);
        }
    }
    r.Put(kDetail, "other param.sfo fields: " + (other.empty() ? std::string("none") : other));
    const std::optional<uint32_t> system = SfoInteger(sfo, "SYSTEM_VER", 0), pubtoolver = SfoInteger(sfo, "PUBTOOLVER", 0);
    r.Put(kEssential, "SYSTEM_VER: " + (system ? Hex(*system) : std::string("not an integer")) + " | PUBTOOLVER: " +
                          (pubtoolver ? Hex(*pubtoolver) : std::string("not an integer")));
    r.Put(kEssential, "missing fields: " + JoinOrNone(missing, ", "));
    r.Put(kEssential, "invalid fields: " + JoinOrNone(invalid, ", "));
    r.Put(kEssential, "contradictions: " + JoinOrNone(contradictions, "; "));
    const int score = e.Metadata() + int(e.Strong()) * 2 + int(e.Structure());
    r.Put(kEssential, std::string("confidence: ") + (score >= 4 ? "high" : score >= 2 ? "medium" : "low"));
}

void DescribeKnownBuilds(Report& r, const Metadata& meta, const Mapping& m, std::span<const GameBuild> builds) {
    r.Section("3. Known build comparison");
    std::string same_metadata;
    bool same_executable = false;
    for (const GameBuild& build : builds) {
        if (!meta.title_id.empty() && meta.title_id != build.title_id) {
            r.Put(kDetail, Label(build) + ": another TITLE_ID (" + build.title_id + ")");
            continue;
        }
        std::string layers;
        std::string match;
        for (size_t i = 0; i < build.layers.size(); ++i) {
            const PackageLayer& layer = build.layers[i];
            layers += (layers.empty() ? "" : " + ") + LayerText(layer);
            if (meta.app_ver == layer.app_ver && meta.version == layer.sfo_version && (meta.category == "gp") == layer.update) {
                match = i == build.layers.size() - 1 ? (layer.update ? "its update package" : "its base package")
                                                      : "its base layer, which an update finishes";
            }
        }
        for (const PackageAlias& alias : build.package_aliases) {
            layers += std::string(", ") + alias.name + " " + alias.category + " " + alias.app_ver + "/" + alias.sfo_version;
            if (meta.category == alias.category && meta.app_ver == alias.app_ver && meta.version == alias.sfo_version) {
                match = std::string("its ") + alias.name;
            }
        }
        const bool same_content = meta.content_id == build.content_id;
        r.Put(kEssential, Label(build) + ": packages " + layers + "; eboot " + build.eboot_sha256);
        r.Put(kEssential, std::string("  CONTENT_ID ") + (same_content ? "same" : "differs") + "; metadata " +
                              (match.empty() ? "matches none of its packages (APP_VER " + Shown(meta.app_ver, 12) + ", VERSION " +
                                                   Shown(meta.version, 12) + ", CATEGORY " + Shown(meta.category, 8) + ")"
                                             : "equals " + match));
        if (!match.empty() && same_content && same_metadata.empty()) {
            same_metadata = Label(build) + " (" + match + ")";
            same_executable = m.eboot_present && m.eboot_sha256 == build.eboot_sha256;
        }
    }
    if (!m.eboot_present) {
        r.Put(kEssential, "received eboot.bin: none (" + m.eboot_absent + "); no hash is inferred");
    } else {
        std::string equals;
        for (const GameBuild& build : builds) {
            if (m.eboot_sha256 == build.eboot_sha256) {
                equals = Label(build);
            }
        }
        r.Put(kEssential, "received eboot.bin SHA-256: " + m.eboot_sha256 + (equals.empty() ? " (no supported build's)" : " (" + equals + "'s)"));
    }
    if (same_executable) {
        r.Put(kEssential, "verdict: the metadata and the executable are " + same_metadata + "'s");
    } else if (!same_metadata.empty() && m.eboot_present) {
        r.Put(kEssential, "verdict: same metadata as " + same_metadata + " with another executable: a different revision candidate");
    } else if (!same_metadata.empty()) {
        r.Put(kEssential, "verdict: same metadata as " + same_metadata + "; without an executable it cannot be compared");
    } else {
        r.Put(kEssential, "verdict: a version no supported build has; metadata alone never makes it compatible");
    }
}

void DescribePackageKind(Report& r, const DiagnosisRequest& request, const Metadata& meta, const SourceListing& listing) {
    r.Section("4. Package classification");
    if (meta.category == "gp") {
        r.Put(kEssential, "CATEGORY gp: an update, laid over its base package; files it does not carry are the base's");
    } else if (meta.category == "gd") {
        r.Put(kEssential, meta.version > meta.app_ver
                              ? "CATEGORY gd with VERSION " + Shown(meta.version, 12) + " above APP_VER " + Shown(meta.app_ver, 12) +
                                    ": a complete package, base and update in one, never a build of its own"
                              : std::string("CATEGORY gd: a base package, a complete game by itself"));
    } else {
        r.Put(kEssential, "CATEGORY " + Shown(meta.category, 8) + ": not a game package category this port knows");
    }
    r.Put(kEssential, std::string("selection: ") + SourceKind(request, meta, listing) +
                          "; nothing of it is combined with an installed game");
}

void DescribeFiles(Report& r, const GameSource* source, const SourceListing& listing, const Metadata& meta,
                   std::span<const GameBuild> builds) {
    r.Section("5. File inventory");
    if (!source) {
        r.Put(kEssential, "not available: the package's inner file system cannot be read");
        return;
    }
    std::map<std::string, uint64_t> sizes;
    uint64_t total = 0;
    for (const SourceEntry& file : listing.files) {
        sizes[file.path] = file.size;
        total += file.size;
    }
    r.Put(kEssential, std::to_string(listing.files.size()) + " files, " + std::to_string(total) + " bytes");
    uint64_t hashed = 0;
    for (const char* name : kHashedFiles) {
        const auto found = sizes.find(name);
        if (found == sizes.end()) {
            r.Put(kDetail, std::string(name) + ": absent");
            continue;
        }
        std::string line = std::string(name) + ": " + std::to_string(found->second) + " bytes";
        Bytes data;
        std::unique_ptr<SourceReader> file = found->second <= kMaxHashed && hashed + found->second <= 4 * kMaxHashed ? source->Open(name) : nullptr;
        if (file && ReadAll(*file, kMaxHashed, data)) {
            hashed += data.size();
            line += ", SHA-256 " + Sha256(data);
        } else {
            line += ", not hashed (size limit or unreadable)";
        }
        r.Put(kDetail, line);
    }
    for (const char* name : kSizedFiles) {
        const auto found = sizes.find(name);
        r.Put(kDetail, std::string(name) + ": " + (found == sizes.end() ? std::string("absent") : std::to_string(found->second) + " bytes, not read"));
    }
    std::map<std::string, std::pair<size_t, uint64_t>> folders;
    size_t navmeshes = 0;
    std::vector<std::string> others;
    std::set<std::string> listed(std::begin(kHashedFiles), std::end(kHashedFiles));
    listed.insert(std::begin(kSizedFiles), std::end(kSizedFiles));
    listed.insert("eboot.bin");
    for (const SourceEntry& file : listing.files) {
        const size_t slash = file.path.find('/');
        if (slash == std::string::npos) {
            if (!listed.contains(file.path)) {
                others.push_back(LogSafe(file.path, 48) + " " + std::to_string(file.size));
            }
            continue;
        }
        auto& folder = folders[file.path.substr(0, slash)];
        ++folder.first;
        folder.second += file.size;
        navmeshes += file.path.starts_with("Navmeshes/an.levels.") ? 1 : 0;
    }
    for (const auto& [folder, stats] : folders) {
        std::string line = LogSafe(folder, 48) + "/: " + std::to_string(stats.first) + " files, " + std::to_string(stats.second) + " bytes";
        if (folder == "Havok") {
            std::string rigs;
            for (const char* rig : kPlayerRigs) {
                if (std::any_of(listing.files.begin(), listing.files.end(), [&](const SourceEntry& f) { return f.path.starts_with(rig); })) {
                    rigs += (rigs.empty() ? "" : " ") + std::string(rig).substr(6, std::strlen(rig) - 7);
                }
            }
            line += ", player rigs: " + (rigs.empty() ? std::string("none") : rigs);
        } else if (folder == "Navmeshes") {
            line += ", " + std::to_string(navmeshes) + " an.levels navmeshes";
        }
        r.Put(kVerbose, line);
    }
    for (size_t i = 0; i < others.size() && i < kListedOtherFiles; ++i) {
        r.Put(kVerbose, "other root file: " + others[i]);
    }
    const bool update = meta.category == "gp";
    for (const GameBuild& build : builds) {
        if (!meta.title_id.empty() && meta.title_id != build.title_id) {
            continue;
        }
        std::vector<std::string> wanted(std::begin(kSharedGameFiles), std::end(kSharedGameFiles));
        wanted.insert(wanted.end(), build.data_files.begin(), build.data_files.end());
        std::string missing;
        for (const std::string& name : wanted) {
            if (name != "sce_sys/param.sfo" && !sizes.contains(name)) {
                missing += (missing.empty() ? "" : ", ") + name;
            }
        }
        r.Put(kDetail, "against " + Label(build) + "'s file set: " +
                           (missing.empty() ? std::string("complete")
                                            : (update ? "not in this update (expected in its base): " : "missing: ") + missing));
    }
}

void DescribeExecutable(Report& r, const Mapping& m) {
    r.Section("6. Executable");
    if (!m.eboot_present) {
        r.Put(kEssential, "eboot.bin: not analyzed: " + m.eboot_absent);
        return;
    }
    const ExecutableLayout& e = m.eboot_layout;
    r.Put(kEssential, "eboot.bin: " + std::to_string(e.file_size) + " bytes, SHA-256 " + m.eboot_sha256);
    r.Add(kEssential, "SELF: %s (version %u, mode %u, endian %u, attributes 0x%x, category %u, program type %u, header 0x%x, "
                      "meta 0x%x, declared size %u, %u segments)",
          e.self_valid ? "valid" : "invalid", e.self_version, e.mode, e.endian, e.attributes, e.category, e.program_type,
          e.header_size, e.meta_size, e.declared_size, e.segment_count);
    r.Put(kEssential, std::string("ELF: ") + (e.elf_valid ? "valid" : "invalid") + " (class " + std::to_string(e.elf_class) +
                          ", data " + std::to_string(e.elf_data) + ", type " + ElfTypeText(e.elf_type) + ", machine " +
                          std::to_string(e.machine) + ", entry " + Hex(e.entry) + ", " + std::to_string(e.phnum) +
                          " program headers at " + Hex(e.phoff) + ")");
    if (e.dynamic_valid) {
        std::string needed;
        for (size_t i = 0; i < e.needed.size() && i < 6; ++i) {
            needed += (needed.empty() ? "" : " ") + LogSafe(e.needed[i], 32);
        }
        r.Put(kDetail, "dynamic: " + std::to_string(e.relocations) + " relocations, " + std::to_string(e.symbols) + " symbols, " +
                           std::to_string(e.imports) + " imports, " + std::to_string(e.exports) + " exports, " +
                           std::to_string(e.needed.size()) + " NEEDED (" + needed + (e.needed.size() > 6 ? " ..." : "") +
                           "), SDK " + Hex(e.sdk_version));
    }
    r.Put(kEssential, e.mappable ? "mapping: mappable, " + Hex(e.mapped_size) + " bytes of image (limit " +
                                       std::to_string(m.limit >> 20) + " MiB)"
                                 : "mapping: not mappable: " + LogSafe(e.error, 160));
    for (size_t i = 0; i < e.overlaps.size() && i < 4; ++i) {
        r.Put(kDetail, "overlapping load segments (mapped anyway, as the boot image does): " + e.overlaps[i]);
    }
}

void DescribeLayout(Report& r, const Mapping& m) {
    r.Section("7. ELF and SELF layout");
    if (!m.eboot_present || !m.eboot_layout.elf_valid) {
        r.Put(kEssential, "not available: " + (m.eboot_present ? LogSafe(m.eboot_layout.error, 160) : m.eboot_absent));
        return;
    }
    const ExecutableLayout& e = m.eboot_layout;
    r.Put(kDetail, "an image offset (RVA) is the segment vaddr: the eboot maps at 0; file offset = SELF segment offset + "
                   "(RVA - vaddr)");
    for (size_t i = 0; i < e.headers.size() && i < kListedHeaders; ++i) {
        const ElfProgramHeader& p = e.headers[i];
        uint64_t file = 0;
        const bool located = p.filesz && SelfFileOffset(e, p.vaddr, file);
        r.Put(kDetail, "ph[" + std::to_string(i) + "] " + SegmentText(p) + " " + Permissions(p.flags) + " vaddr " + Hex(p.vaddr) +
                           " paddr " + Hex(p.paddr) + " memsz " + Hex(p.memsz) + " filesz " + Hex(p.filesz) + " elf-off " +
                           Hex(p.offset) + " align " + Hex(p.align) +
                           (located ? " self-off " + Hex(file) : p.filesz ? std::string(" no SELF data") : std::string()));
    }
    size_t with_data = 0, protected_segments = 0;
    for (size_t i = 0; i < e.segments.size(); ++i) {
        const SelfSegmentEntry& s = e.segments[i];
        with_data += (s.flags & 0x800) ? 1 : 0;
        protected_segments += (s.flags & 0x800) && (s.flags & 10) ? 1 : 0;
        if (i < kListedSegments) {
            r.Put(kVerbose, "self segment[" + std::to_string(i) + "] flags " + Hex(s.flags) + " offset " + Hex(s.offset) + " size " +
                                Hex(s.size) + " memory " + Hex(s.memory) +
                                ((s.flags & 0x800) ? " -> ph[" + std::to_string((s.flags >> 20) & 4095) + "]" : ""));
        }
    }
    r.Put(kDetail, std::to_string(e.segments.size()) + " SELF segments, " + std::to_string(with_data) + " with data, " +
                       std::to_string(protected_segments) + " encrypted or compressed");
    std::string code;
    for (const scan::Range& range : m.input.code) {
        code += (code.empty() ? "" : ", ") + Hex(range.begin) + "-" + Hex(range.end);
    }
    r.Put(kDetail, "code ranges: " + (code.empty() ? std::string("none mapped") : code));
}

void DescribeModules(Report& r, const Mapping& m, bool update) {
    r.Section("8. Modules");
    for (const Module& module : m.modules) {
        const std::string path = "sce_module/" + module.name;
        if (!module.present) {
            r.Put(kEssential, path + ": " + module.why_absent + (update ? "" : " (a complete base package has it)"));
            continue;
        }
        const ExecutableLayout& e = module.layout;
        const char* state = e.dynamic_valid && e.mappable ? "valid" : e.self_valid ? "invalid" : "not analyzable";
        r.Put(kEssential, path + ": " + state + ", " + std::to_string(e.file_size) +
                              " bytes, SHA-256 " + module.sha256);
        std::string code;
        size_t executable = 0;
        for (const ElfProgramHeader& p : e.headers) {
            if (p.type == 1 && (p.flags & 1)) {
                ++executable;
                code += (code.empty() ? "" : ", ") + Hex(p.vaddr) + "-" + Hex(p.vaddr + p.memsz);
            }
        }
        std::string link = "not linked";
        for (const LinkedModule& linked : m.linked.modules) {
            if (linked.file == module.name) {
                link = "linked at base " + Hex(linked.base) + ", size " + Hex(linked.size) + ", init " + Hex(linked.init) + ", " +
                       std::to_string(linked.exports) + " exports";
            }
        }
        r.Put(kDetail, "  SELF " + std::string(e.self_valid ? "valid" : "invalid") + ", ELF " + ElfTypeText(e.elf_type) + ", " +
                           std::to_string(e.headers.size()) + " program headers, " + std::to_string(executable) +
                           " executable (" + code + "), mapped size " + Hex(e.mapped_size) + "; " + link +
                           (e.error.empty() ? "" : "; problem: " + LogSafe(e.error, 120)));
    }
}

void DescribeMapping(Report& r, const Mapping& m) {
    r.Section("9. Combined mapping");
    if (!m.eboot_present || !m.eboot_layout.mappable) {
        r.Put(kEssential, "status: not mapped: " + (m.eboot_present ? LogSafe(m.eboot_layout.error, 160) : m.eboot_absent));
        return;
    }
    if (!m.input.image) {
        r.Put(kEssential, "status: not mapped: " + LogSafe(m.link_error, 200));
        return;
    }
    std::string modules;
    for (const LinkedModule& module : m.linked.modules) {
        modules += ", " + module.file + " at " + Hex(module.base);
    }
    r.Put(kEssential, std::string("status: ") + (m.eboot_only ? "eboot mapped alone (" : "mapped (") +
                          (m.eboot_only ? (m.link_error.empty() ? "modules absent" : "with the modules: " + LogSafe(m.link_error, 120))
                                        : std::string("the boot image's linker, in memory")) +
                          ")");
    r.Put(kEssential, "image " + Hex(m.input.size) + " bytes, eboot " + Hex(m.linked.eboot_size) + modules + ", entry " +
                          Hex(m.linked.entry) + ", module alignment " + Hex(kBootModuleAlignment));
    size_t relative = 0;
    for (const LinkedRelocation& rel : m.linked.relocations) {
        relative += rel.kind == 0;
    }
    r.Put(kDetail, std::to_string(m.linked.segments.size()) + " segments, " + std::to_string(m.linked.relocations.size()) +
                       " relocations (" + std::to_string(relative) + " image-relative), " + std::to_string(m.linked.imports) +
                       " imports (" + std::to_string(m.linked.native_bindings) + " bound to bundled modules, " +
                       std::to_string(m.linked.unresolved) + " for the runtime), " + std::to_string(m.linked.fs_loads_patched) +
                       " FS loads, _init_env " + (m.linked.init_env_is_ret ? "is RET" : "is not RET or not checked"));
    r.Put(kDetail, std::to_string(m.relocated) + " image-relative relocations applied to this in-memory copy only; no code ran");
}

void DescribeArchive(Report& r, const Walk& walk, const std::optional<features::BytecodeInput>& bytecode, const std::string& why) {
    r.Section("10. Archive and script evidence");
    if (!walk.present) {
        r.Put(kEssential, "stream.dat: not in the selection");
        return;
    }
    r.Put(kEssential, "stream.dat: " + std::to_string(walk.size) + " bytes, " + std::to_string(walk.blocks.size()) +
                          " blocks walked by their headers (" + (walk.complete ? "complete" : "stopped: " + walk.stop) + "), " +
                          std::to_string(walk.dats) + " DATS");
    std::map<uint32_t, size_t> types;
    for (const StreamBlock& block : walk.blocks) {
        ++types[block.type];
    }
    std::vector<std::pair<size_t, uint32_t>> ranked;
    for (const auto& [type, count] : types) {
        ranked.emplace_back(count, type);
    }
    std::sort(ranked.rbegin(), ranked.rend());
    std::string histogram;
    for (size_t i = 0; i < ranked.size() && i < 12; ++i) {
        histogram += (histogram.empty() ? "" : " ") + TypeName(ranked[i].second) + " " + std::to_string(ranked[i].first);
    }
    r.Put(kDetail, std::to_string(types.size()) + " block types: " + histogram);
    if (!bytecode) {
        r.Put(kEssential, "Stated bytecode: not analyzed: " + why);
        return;
    }
    const auto& b = *bytecode;
    uint32_t words[10];
    std::memcpy(words, b.sdat.data(), sizeof(words));
    r.Put(kEssential, "Stated bytecode: DATS at " + Hex(b.block.offset) + ", zsize " + Hex(b.block.zsize) + ", dsize " +
                          Hex(b.block.dsize) + ", units " + Hex(b.block.units) + "; inflated in memory only");
    r.Put(kDetail, "bytecode header: magic " + Hex(words[0]) + ", imports " + std::to_string(words[4]) + " at " + Hex(words[3]) +
                       ", code base " + Hex(words[5]) + ", code size " + Hex(words[6]) + ", strings " + std::to_string(words[9]) +
                       " at " + Hex(words[8]));
}

void DescribeFeatures(Report& r, const std::vector<Feature>& mapped) {
    r.Section("11. Build-specific feature mapping");
    r.Put(kDetail, "a located site is a candidate; only the production check in section 12 accepts or rejects it");
    for (const Feature& f : mapped) {
        r.Put(kEssential, f.name + " [" + features::TruthName(f.truth) + "]: " + features::DiscoveryName(f.discovery) +
                              "; supported today: " + f.supported);
        r.Put(kVerbose, "    source: " + f.source);
        for (size_t i = 0; i < f.evidence.size() && i < kListedEvidence; ++i) {
            r.Put(kDetail, "    " + f.evidence[i]);
        }
        if (!f.limitation.empty()) {
            r.Put(kDetail, "    limitation: " + f.limitation);
        }
    }
    std::string rest;
    for (const char* name : features::NotBuildSpecific()) {
        rest += (rest.empty() ? "" : ", ") + std::string(name);
    }
    r.Put(kEssential, "not build-specific (no site to map, not missing): " + rest);
}

void DescribeVerdicts(Report& r, const std::vector<Feature>& mapped) {
    r.Section("12. Production locator verdicts");
    for (const Feature& f : mapped) {
        if (f.production.empty()) {
            continue;
        }
        r.Put(kEssential, f.name + ": " + features::VerdictName(f.located) +
                              (f.located_detail.empty() ? "" : " (" + f.located_detail + ")"));
        r.Put(kVerbose, "    by " + f.production);
        for (const features::ProfileVerdict& p : f.profiles) {
            r.Put(kDetail, "    " + p.profile + " table: " + features::VerdictName(p.verdict) +
                               (p.detail.empty() ? "" : " (" + p.detail + ")"));
        }
    }
}

} // namespace

const char* SourceClassName(SourceClass classification) {
    switch (classification) {
    case SourceClass::kAlienation: return "Alienation identified";
    case SourceClass::kProbableAlienation: return "probably Alienation, incomplete evidence";
    case SourceClass::kOtherGame: return "another game";
    case SourceClass::kInvalid: return "invalid or damaged source";
    case SourceClass::kNotAnalyzable: return "source not analyzable";
    }
    return "?";
}

std::string LogSafe(std::string_view text, size_t most) {
    std::string out;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        size_t length = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
        bool valid = length > 0 && i + length <= text.size() && !(length > 1 && c < 0xc2) && !(c > 0xf4);
        for (size_t k = 1; valid && k < length; ++k) {
            valid = (static_cast<unsigned char>(text[i + k]) & 0xc0) == 0x80;
        }
        std::string_view piece = valid ? text.substr(i, length) : std::string_view("?");
        if (length == 1 && (c < 0x20 || c == 0x7f)) {
            piece = "?";
        }
        if (out.size() + piece.size() > most) {
            out += "...";
            return out;
        }
        out += piece;
        i += valid ? length : 1;
    }
    return out;
}

std::unique_ptr<GameSource> OpenFolderSource(const fs::path& folder) {
    return std::make_unique<FolderSource>(folder);
}

std::unique_ptr<GameSource> OpenPackageSource(Package& package) {
    return std::make_unique<PackageSource>(package);
}

BuildDiagnosis DiagnoseUnsupportedBuild(const DiagnosisRequest& request) {
    BuildDiagnosis result;
    const Metadata meta = ReadMetadata(request.sfo);
    const SourceListing listing = request.source ? request.source->List() : SourceListing{};
    const bool anything_named = meta.parsed || std::any_of(listing.files.begin(), listing.files.end(), [](const SourceEntry& f) {
        return f.path == "stream.dat" || f.path.starts_with("Havok/") || f.path.starts_with("Navmeshes/");
    });
    const Walk walk = anything_named ? WalkStream(request.source, request.cancelled) : Walk{};
    if (request.cancelled && request.cancelled()) {
        result.cancelled = true;
        return result;
    }
    const Evidence evidence = Classify(meta, listing, walk, request.builds);
    result.evidence = evidence.lines;
    if (evidence.Identified()) {
        result.classification = SourceClass::kAlienation;
    } else if (!request.source && evidence.Metadata() >= 1) {
        result.classification = SourceClass::kNotAnalyzable;
    } else if (evidence.Probable()) {
        result.classification = SourceClass::kProbableAlienation;
    } else {
        result.classification = meta.parsed ? SourceClass::kOtherGame : SourceClass::kInvalid;
        return result;
    }

    Report r;
    DescribeSource(r, request, meta, listing);
    DescribeIdentity(r, request.sfo, meta, result.classification, evidence);
    const bool full = result.classification == SourceClass::kAlienation;
    Mapping mapping = full ? MapExecutable(request.source, meta.category == "gp") : Mapping{};
    mapping.input.layout = &mapping.eboot_layout;
    if (!full) {
        mapping.eboot_absent = "not analyzed: the selection is not identified as Alienation";
    }
    DescribeKnownBuilds(r, meta, mapping, request.builds);
    DescribePackageKind(r, request, meta, listing);
    std::vector<Feature> mapped;
    std::optional<features::BytecodeInput> bytecode;
    std::string bytecode_why = "not analyzed: the selection is not identified as Alienation";
    if (full) {
        DescribeFiles(r, request.source, listing, meta, request.builds);
        DescribeExecutable(r, mapping);
        DescribeLayout(r, mapping);
        DescribeModules(r, mapping, meta.category == "gp");
        DescribeMapping(r, mapping);
        bytecode = InflateBytecode(request.source, walk, bytecode_why);
        DescribeArchive(r, walk, bytecode, bytecode_why);

        std::unique_ptr<SourceReader> stream_file = walk.present ? request.source->Open("stream.dat") : nullptr;
        features::StreamInput stream;
        if (stream_file) {
            stream.size = stream_file->Size();
            stream.blocks = walk.blocks;
            stream.complete = walk.complete;
            stream.read = [&](uint64_t offset, size_t length, Bytes& out) { return stream_file->Read(offset, length, out); };
        }
        features::Inputs inputs;
        inputs.builds = request.builds;
        inputs.image = mapping.input.image ? &mapping.input : nullptr;
        inputs.image_absent = mapping.eboot_present ? "the executable did not map: " + (mapping.link_error.empty()
                                                                                            ? mapping.eboot_layout.error
                                                                                            : mapping.link_error)
                                                    : mapping.eboot_absent;
        inputs.stream = stream_file ? &stream : nullptr;
        inputs.stream_absent = "stream.dat is not in the selection";
        inputs.bytecode = bytecode ? &*bytecode : nullptr;
        inputs.bytecode_absent = bytecode_why;
        inputs.cancelled = request.cancelled;
        mapped = features::MapFeatures(inputs);
        if (request.cancelled && request.cancelled()) {
            result.cancelled = true;
            return result;
        }
        DescribeFeatures(r, mapped);
        DescribeVerdicts(r, mapped);
    }

    r.Section("13. Missing information");
    std::vector<std::string> needed;
    if (!full) {
        needed.push_back("evidence that this is Alienation: an extracted folder or a decrypted (fake) package with its "
                         "eboot.bin, stream.dat and game data");
    }
    if (full && !mapping.eboot_present) {
        needed.push_back("the finished game's eboot.bin (" + mapping.eboot_absent + ")");
    }
    for (const Module& module : mapping.modules) {
        if (!module.present) {
            needed.push_back("sce_module/" + module.name + " (" + module.why_absent + ")");
        }
    }
    if (full && !walk.present) {
        needed.push_back("the finished game's stream.dat, for the script and data sites");
    }
    for (const Feature& f : mapped) {
        if (f.discovery == features::Discovery::kNotAnalyzed) {
            needed.push_back(f.name + ": " + (f.limitation.empty() ? std::string("not analyzed") : f.limitation));
        }
    }
    needed.push_back("a run of the build: no feature is confirmed until it is tested in the game");
    for (const std::string& item : needed) {
        r.Put(kEssential, "- " + item);
    }

    r.Section("14. Summary");
    r.Put(kEssential, std::string("identification: ") + SourceClassName(result.classification));
    r.Put(kEssential, std::string("source: ") + SourceKind(request, meta, listing));
    r.Put(kEssential, "TITLE_ID: " + Shown(meta.title_id, 16));
    r.Put(kEssential, "CONTENT_ID: " + Shown(meta.content_id, 40));
    r.Put(kEssential, "region: " + (meta.content_id.empty() ? std::string("unknown") : RegionOf(meta.content_id)));
    r.Put(kEssential, "APP_VER: " + Shown(meta.app_ver, 12) + " | VERSION: " + Shown(meta.version, 12) + " | CATEGORY: " + Shown(meta.category, 8));
    r.Put(kEssential, "eboot.bin SHA-256: " + (mapping.eboot_present ? mapping.eboot_sha256 : "none: " + mapping.eboot_absent));
    r.Put(kEssential, "SELF/ELF mapping: " + std::string(!mapping.eboot_present ? "not analyzed"
                                                          : !mapping.eboot_layout.mappable ? "not mappable: " + LogSafe(mapping.eboot_layout.error, 120)
                                                          : !mapping.input.image ? "not linked: " + LogSafe(mapping.link_error, 120)
                                                          : mapping.eboot_only ? "eboot mapped alone"
                                                                               : "eboot and modules mapped"));
    std::string valid, absent;
    for (const Module& module : mapping.modules) {
        if (module.present && module.layout.dynamic_valid) {
            valid += (valid.empty() ? "" : ", ") + module.name;
        } else if (!module.present) {
            absent += (absent.empty() ? "" : ", ") + module.name;
        }
    }
    r.Put(kEssential, "modules valid: " + (valid.empty() ? std::string("none") : valid) + " | absent: " + (absent.empty() ? std::string("none") : absent));
    std::vector<std::string> unique, accepted, rejected, ambiguous, missing;
    size_t examined = 0;
    for (const Feature& f : mapped) {
        ++examined;
        if (f.discovery == features::Discovery::kUnique) unique.push_back(f.name);
        if (f.discovery == features::Discovery::kAmbiguous) ambiguous.push_back(f.name);
        if (f.discovery == features::Discovery::kMissing) missing.push_back(f.name);
        if (f.located == features::Verdict::kAccepted) accepted.push_back(f.name);
        if (f.located == features::Verdict::kRejected) rejected.push_back(f.name);
    }
    r.Put(kEssential, "features examined: " + std::to_string(examined) + (full ? "" : " (compatibility analysis skipped)"));
    r.PutList(kEssential, "features with a unique match", unique);
    r.PutList(kEssential, "locators accepted", accepted);
    r.PutList(kEssential, "locators rejected", rejected);
    r.PutList(kEssential, "ambiguous sites", ambiguous);
    r.PutList(kEssential, "missing sites", missing);
    r.Put(kEssential, "still needed: " + std::to_string(needed.size()) + " (section 13)");
    r.Put(kEssential, "installation refused: " + (request.refusal.empty() ? std::string("not a supported build") : LogSafe(request.refusal, 160)) +
                          "; nothing was installed, activated, unpacked, patched or run, and the installed game is unchanged");
    r.Put(kEssential, "a located or accepted site is not support: this build stays unsupported until it is added and tested");
    result.lines = r.Finish(kBuildDiagnosticsBytes);
    return result;
}

} // namespace aln
