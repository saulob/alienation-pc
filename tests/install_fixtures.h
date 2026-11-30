// Synthetic game folders, packages and build tables for the installer tests: no game files are read or written.
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#endif

#include "aln_image_format.h"
#include "crypto.h"
#include "game_files.h"
#include "utf8.h"

namespace install_fixtures {

using namespace aln;
namespace fs = std::filesystem;

#ifdef _WIN32
inline bool CreateJunction(const fs::path& link, const fs::path& target) {
    fs::create_directory(link);
    HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    struct {
        DWORD tag;
        WORD length, reserved, sub_offset, sub_length, print_offset, print_length;
        wchar_t text[2048];
    } data{};
    const std::wstring print = fs::absolute(target).make_preferred().wstring();
    const std::wstring sub = std::wstring(L"\\??\\") + print;
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    data.sub_length = WORD(sub.size() * 2);
    data.print_offset = WORD((sub.size() + 1) * 2);
    data.print_length = WORD(print.size() * 2);
    std::memcpy(data.text, sub.c_str(), (sub.size() + 1) * 2);
    std::memcpy(reinterpret_cast<char*>(data.text) + data.print_offset, print.c_str(), (print.size() + 1) * 2);
    data.length = WORD(8 + data.print_offset + data.print_length + 2);
    DWORD done = 0;
    const bool ok =
        DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, DWORD(8 + data.length), nullptr, 0, &done, nullptr);
    CloseHandle(handle);
    return ok;
}
#endif

inline void Append32(std::string& out, uint32_t value) { out.append(reinterpret_cast<const char*>(&value), 4); }
inline void Append16(std::string& out, uint16_t value) { out.append(reinterpret_cast<const char*>(&value), 2); }
inline void AppendBe32(std::string& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(char(value >> shift));
}

inline std::string Sfo(const std::vector<std::pair<std::string, std::string>>& fields) {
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

inline constexpr char kEurope[] = "CUSA00062";
inline constexpr char kEuropeContent[] = "EP9000-CUSA00062_00-ALIENATIONGAMEEU";

inline std::string PackageSfo(const char* title, const char* content, const char* category, const char* app_ver,
                       const char* version) {
    return Sfo({{"TITLE", "ALIENATION"},
                {"TITLE_ID", title},
                {"CONTENT_ID", content},
                {"CATEGORY", category},
                {"APP_VER", app_ver},
                {"VERSION", version}});
}

inline std::string FinishedSfo(const GameBuild& build) {
    const PackageLayer& layer = build.layers.back();
    return PackageSfo(build.title_id, build.content_id, layer.update ? "gp" : "gd", layer.app_ver, layer.sfo_version);
}

inline fs::path& IsolatedScratchRoot() {
    static fs::path root;
    return root;
}

inline fs::path NormalizeTestPath(const fs::path& path) {
    return fs::weakly_canonical(path);
}

inline bool HasForbiddenTestSegment(const fs::path& path) {
    for (const fs::path& part : path) {
        std::string name = Utf8(part);
        for (char& ch : name) {
            if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
        }
        if (name == "." || name == ".." || name == ".git" || name == ".claude") return true;
    }
    return false;
}

inline void AssertIsolatedTestPath(const fs::path& path) {
    const fs::path& scratch = IsolatedScratchRoot();
    if (path.empty() || !path.is_absolute() || HasForbiddenTestSegment(path)) {
        std::fprintf(stderr, "FATAL: unsafe test path rejected: %s\n", Utf8(path).c_str());
        std::exit(2);
    }
    if (!scratch.empty()) {
        const fs::path norm_path = NormalizeTestPath(path);
        const fs::path norm_scratch = NormalizeTestPath(scratch);
        const fs::path rel = norm_path.lexically_relative(norm_scratch);
        if (rel.empty() || *rel.begin() == ".." || HasForbiddenTestSegment(norm_path)) {
            std::fprintf(stderr, "FATAL: test path escapes scratch root: %s\n", Utf8(path).c_str());
            std::exit(2);
        }
    }
}

inline void SetIsolatedScratchRoot(const fs::path& scratch) {
    if (scratch.empty() || !scratch.is_absolute() || HasForbiddenTestSegment(scratch)) {
        std::fprintf(stderr, "FATAL: invalid scratch root: %s\n", Utf8(scratch).c_str());
        std::exit(2);
    }
    IsolatedScratchRoot() = NormalizeTestPath(scratch);
}

inline void Write(const fs::path& file, const std::string& text) {
    AssertIsolatedTestPath(file);
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

inline std::string Read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

inline std::string Sha256(const std::string& data) {
    uint8_t digest[32];
    crypto::Sha256(reinterpret_cast<const uint8_t*>(data.data()), data.size(), digest);
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    for (const uint8_t byte : digest) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    return hex;
}

// Every file and folder with its own time: equal trees mean nothing was written.
inline std::map<std::string, fs::file_time_type> Tree(const fs::path& dir) {
    std::map<std::string, fs::file_time_type> entries;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        entries[it->path().lexically_relative(dir).generic_string()] = fs::last_write_time(it->path(), ec);
    }
    return entries;
}

inline bool AnyStaging(const fs::path& dir) {
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = Utf8(it->path().filename());
        if (name.find(".install-") != std::string::npos || name.ends_with(".removing")) return true;
    }
    return false;
}

// A package that carries only its param.sfo: enough for everything Install does before it unpacks.
inline void WriteSfoOnlyPackage(const fs::path& file, const std::string& sfo, uint32_t declared_extra = 0) {
    std::string pkg(0x1000, '\0');
    const auto put32 = [&](size_t at, uint32_t value) {
        std::string be;
        AppendBe32(be, value);
        pkg.replace(at, 4, be);
    };
    const uint32_t sfo_offset = 0x1020, total = uint32_t(sfo_offset + sfo.size());
    put32(0x00, 0x7F434E54);
    put32(0x10, 1);
    put32(0x18, 0x1000);
    put32(0x434, total + declared_extra);
    std::string entry;
    AppendBe32(entry, 0x1000);
    entry.append(12, '\0');
    AppendBe32(entry, sfo_offset);
    AppendBe32(entry, uint32_t(sfo.size()));
    entry.append(8, '\0');
    Write(file, pkg + entry + sfo);
}

// A stand-in installation: only what the active-build and title checks read.
inline void InstallStandIn(const GameRoots& roots, const GameBuild& build) {
    const GamePaths paths = BuildPaths(roots, build);
    Write(paths.app0 / "sce_sys" / "param.sfo", FinishedSfo(build));
    Write(paths.app0 / kPreparedMarker, "{\"version\": \"" + std::string(build.version) + "\", \"scope\": \"full\"}");
    Write(paths.image_dir / "boot.bin", "image");
}

inline void MakeActive(const GameRoots& roots, const GameBuild& build, int step) {
    const auto when = fs::file_time_type::clock::now() - std::chrono::hours(1) + std::chrono::minutes(step);
    fs::last_write_time(BuildPaths(roots, build).app0 / kPreparedMarker, when);
}

inline constexpr char kTestTitle[] = "CUSA99999";
inline constexpr char kTestContent[] = "EP9000-CUSA99999_00-ALIENATIONTEST00";
inline constexpr PackageLayer kTestBase[] = {{"01.00", "01.00", false}};
inline constexpr PackageLayer kTest106[] = {{"01.00", "01.00", false}, {"01.06", "01.00", true}};
inline constexpr PackageLayer kTest108[] = {{"01.00", "01.00", false}, {"01.08", "01.00", true}};
inline constexpr PackageAlias kTestCompletePackage[] = {{"complete package", "gd", "01.00", "01.06"}};

// A build table of synthetic executables, so complete folders and boot images can be laid out without game files.
struct TestBuilds {
    std::string sha[3];
    GameBuild builds[3];
    TestBuilds() {
        sha[0] = Sha256(Eboot("1.00"));
        sha[1] = Sha256(Eboot("1.06"));
        sha[2] = Sha256(Eboot("1.08"));
        builds[0] = {kTestTitle, kTestContent, "1.00", "CUSA99999-1.00", sha[0].c_str(), {}, "CUSA99999 1.00", "Test",
                     kTestBase, {}, nullptr};
        builds[1] = {kTestTitle, kTestContent, "1.06", "CUSA99999-1.06", sha[1].c_str(), {}, "CUSA99999 1.06", "Test",
                     kTest106, {}, nullptr, kTestCompletePackage};
        builds[2] = {kTestTitle, kTestContent, "1.08", "CUSA99999-1.08", sha[2].c_str(), {}, "CUSA99999 1.08", "Test",
                     kTest108, {}, nullptr};
    }
    static std::string Eboot(const char* version) { return std::string("synthetic eboot ") + version; }
    std::span<const GameBuild> span() const { return builds; }
};

// A complete game folder of a synthetic build: every required file and its own executable.
inline void WriteGameFolder(const fs::path& app0, const GameBuild& build) {
    for (const char* name : kSharedGameFiles) {
        Write(app0 / name, std::string("file ") + name);
    }
    Write(app0 / "eboot.bin", TestBuilds::Eboot(build.version));
    Write(app0 / "sce_sys" / "param.sfo", FinishedSfo(build));
}

// A prepared, valid installation: the folder, its marker and a boot image that names it.
inline void WritePrepared(const GameRoots& roots, const GameBuild& build) {
    const GamePaths paths = BuildPaths(roots, build);
    WriteGameFolder(paths.app0, build);
    Write(paths.app0 / kPreparedMarker, "{\"version\": \"" + std::string(build.version) + "\", \"scope\": \"full\"}");
    unsigned char content[ALN_CONTENT_PROFILE_SIZE];
    const uint32_t values[ALN_CONTENT_VALUES] = {ALN_CONTENT_SKU_FULL, 0, 0, 0, 0};
    aln_content_profile_encode(content, values);
    Write(paths.image_dir / "boot.bin", "boot");
    Write(paths.image_dir / "content.bin", std::string(reinterpret_cast<const char*>(content), sizeof(content)));
    Write(paths.image_dir / "image.json", std::string("{\"title_id\": \"") + build.title_id + "\", \"app_ver\": \"" +
                                              FinishedLayer(build).app_ver + "\", \"eboot_sha256\": \"" +
                                              build.eboot_sha256 + "\"}");
}

} // namespace install_fixtures
