// Issue #27: a player's packages, folders, links and permissions in a temporary folder, and the installer behind one
// interface, so the same checks run on the source and on its changed copies (issue27_mutants.cmake). Nothing included
// here may declare the installer's functions: a copy would find those instead of its own.
#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "dlc_catalog.h"
#include "install_fixtures.h"
#include "issue26_check.h"
#include "paths.h"
#include "self_fixtures.h"

#ifdef _WIN32
#include <aclapi.h>
#else
#include <cerrno>
#include <grp.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace issue27 {

using namespace aln;
using namespace install_fixtures;
namespace fs = std::filesystem;

#ifdef _WIN32
inline constexpr bool kWindows = true;
inline constexpr char kPlatform[] = "Windows";
#else
inline constexpr bool kWindows = false;
inline constexpr char kPlatform[] = "Linux";
#endif

[[noreturn]] inline void Broken(const std::string& what, const fs::path& path) {
    throw std::runtime_error("fixture: " + what + " " + Utf8(path.filename()));
}

// ---- who runs the installer ------------------------------------------------------------------------------------------

#ifndef _WIN32
// Root passes every permission check, so the tests are an ordinary user and root only to mount.
inline constexpr uid_t kPlayer = 65534;
inline bool g_private_mounts = false;

inline void Become(uid_t user) {
    if (setresuid(user, user, 0) != 0) {
        std::perror("setresuid");
        std::_Exit(2);
    }
    prctl(PR_SET_DUMPABLE, 1);
}

// The mounts of these tests are seen by this process only. False when the account cannot do that.
inline bool StartAsPlayer(const fs::path& scratch) {
    if (geteuid() != 0) {
        return false;
    }
    g_private_mounts = unshare(CLONE_NEWNS) == 0 && mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) == 0;
    if (chown(scratch.c_str(), kPlayer, kPlayer) != 0 || setgroups(0, nullptr) != 0 || setresgid(kPlayer, kPlayer, 0) != 0) {
        return false;
    }
    Become(kPlayer);
    return g_private_mounts;
}

class AsRoot {
public:
    AsRoot() { Become(0); }
    ~AsRoot() { Become(kPlayer); }
    AsRoot(const AsRoot&) = delete;
    AsRoot& operator=(const AsRoot&) = delete;
};

class Mount {
public:
    // The same folder under a second name, which no path tells.
    Mount(const fs::path& from, const fs::path& at) : at_(at) { Do(from.c_str(), nullptr, MS_BIND, nullptr); }
    // A disk of its own.
    Mount(const fs::path& at, int megabytes) : at_(at) {
        Do("aln-test-disk", "tmpfs", 0, ("mode=755,uid=65534,gid=65534,size=" + std::to_string(megabytes) + "m").c_str());
    }
    ~Mount() {
        const AsRoot root;
        umount2(at_.c_str(), MNT_DETACH);
    }
    Mount(const Mount&) = delete;
    Mount& operator=(const Mount&) = delete;

    // A folder above it was renamed.
    void MovedTo(const fs::path& at) { at_ = at; }

    void MakeReadOnly() const {
        const AsRoot root;
        if (mount(nullptr, at_.c_str(), nullptr, MS_REMOUNT | MS_RDONLY, nullptr) != 0) {
            Broken("cannot make read-only:", at_);
        }
    }

private:
    void Do(const char* from, const char* type, unsigned long flags, const char* options) const {
        AssertIsolatedTestPath(at_);
        fs::create_directories(at_);
        const AsRoot root;
        if (!g_private_mounts || mount(from, at_.c_str(), type, flags, options) != 0) {
            Broken("cannot mount", at_);
        }
    }
    fs::path at_;
};
#endif

// ---- links -----------------------------------------------------------------------------------------------------------

inline bool IsLink(const fs::path& path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    struct stat info;
    return lstat(path.c_str(), &info) == 0 && S_ISLNK(info.st_mode);
#endif
}

// A junction on Windows, which needs no privilege; relative on Linux, as Fedora's /home is.
inline void LinkFolder(const fs::path& link, const fs::path& target) {
    AssertIsolatedTestPath(link.parent_path());
    fs::create_directories(link.parent_path());
#ifdef _WIN32
    if (!CreateJunction(link, target)) {
        Broken("cannot link", link);
    }
#else
    fs::create_directory_symlink(target.lexically_relative(link.parent_path()), link);
#endif
}

// False when Windows does not let this account create links to files.
inline bool LinkFile(const fs::path& link, const fs::path& target) {
    AssertIsolatedTestPath(link.parent_path());
#ifdef _WIN32
    return CreateSymbolicLinkW(link.c_str(), target.c_str(), SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE);
#else
    fs::create_symlink(target, link);
    return true;
#endif
}

// ---- permissions -----------------------------------------------------------------------------------------------------

#ifdef _WIN32
inline void SetEveryone(const fs::path& path, ACCESS_MODE mode, DWORD rights, PACL base) {
    BYTE everyone[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(everyone);
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = rights;
    entry.grfAccessMode = mode;
    entry.grfInheritance = NO_INHERITANCE;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.ptstrName = reinterpret_cast<LPWSTR>(everyone);
    PACL changed = nullptr;
    std::wstring name = path.native();
    const bool done = CreateWellKnownSid(WinWorldSid, nullptr, everyone, &size) &&
                      SetEntriesInAclW(1, &entry, base, &changed) == ERROR_SUCCESS &&
                      SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, changed,
                                            nullptr) == ERROR_SUCCESS;
    LocalFree(changed);
    if (!done) {
        Broken("cannot change the permissions of", path);
    }
}
#endif

enum class Right { kRead, kWrite };

// Takes a right from everyone, the player included, until the end of the scope.
class Denied {
public:
    Denied(const fs::path& path, Right right) : path_(path) {
        AssertIsolatedTestPath(path);
#ifdef _WIN32
        std::wstring name = path.native();
        if (GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &before_, nullptr,
                                  &descriptor_) != ERROR_SUCCESS) {
            Broken("cannot read the permissions of", path);
        }
        SetEveryone(path, DENY_ACCESS, right == Right::kRead ? FILE_READ_DATA : FILE_WRITE_DATA | FILE_APPEND_DATA, before_);
#else
        before_ = fs::status(path).permissions();
        fs::permissions(path, right == Right::kRead ? fs::perms::none : before_ & ~fs::perms(0222));
#endif
    }
    ~Denied() {
#ifdef _WIN32
        std::wstring name = path_.native();
        SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, before_, nullptr);
        LocalFree(descriptor_);
#else
        std::error_code ec;
        fs::permissions(path_, before_, ec);
#endif
    }
    Denied(const Denied&) = delete;
    Denied& operator=(const Denied&) = delete;

private:
    fs::path path_;
#ifdef _WIN32
    PACL before_ = nullptr;
    PSECURITY_DESCRIPTOR descriptor_ = nullptr;
#else
    fs::perms before_{};
#endif
};

// ---- a temporary folder ----------------------------------------------------------------------------------------------

// Never follows a link, and first gives back what a test denied.
inline void RemoveTree(const fs::path& path) {
    std::error_code ec;
    if (IsLink(path)) {
#ifdef _WIN32
        if (!RemoveDirectoryW(path.c_str()) && !DeleteFileW(path.c_str())) {
            Broken("cannot unlink", path);
        }
#else
        fs::remove(path);
#endif
        return;
    }
    if (!fs::is_directory(path, ec)) {
        fs::remove(path, ec);
        return;
    }
#ifndef _WIN32
    fs::permissions(path, fs::perms::owner_all, ec);
#endif
    std::vector<fs::path> entries;
    fs::directory_iterator list(path, ec);
#ifdef _WIN32
    if (ec) {
        SetEveryone(path, GRANT_ACCESS, GENERIC_ALL, nullptr);
        list = fs::directory_iterator(path);
    }
#endif
    for (const fs::directory_entry& entry : list) {
        entries.push_back(entry.path());
    }
    for (const fs::path& entry : entries) {
        RemoveTree(entry);
    }
    fs::remove(path, ec);
}

class Area {
public:
    explicit Area(const std::string& name) : path(IsolatedScratchRoot() / (std::to_string(++count_) + "-" + name)) {
        AssertIsolatedTestPath(path);
        fs::create_directories(path);
    }
    ~Area() {
        AssertIsolatedTestPath(path);
        try {
            RemoveTree(path);
        } catch (const std::exception& error) {
            std::printf("FAIL %s\n", error.what());
            ++g_failures;
        }
    }
    Area(const Area&) = delete;
    Area& operator=(const Area&) = delete;

    const fs::path path;

private:
    static inline int count_ = 0;
};

// A player whose home folder is a link, as on Bazzite: home -> var/home.
struct Home {
    explicit Home(const std::string& name)
        : area(name), physical(area.path / "var" / "home" / "player"), logical(area.path / "home" / "player") {
        fs::create_directories(physical / "Downloads");
        LinkFolder(area.path / "home", area.path / "var" / "home");
    }
    const Area area;
    const fs::path physical, logical; // one folder
};

// The antivirus scanner can hold a freshly written folder for a moment.
inline void Move(const fs::path& from, const fs::path& to) {
    AssertIsolatedTestPath(from);
    AssertIsolatedTestPath(to);
    std::error_code ec;
    for (int attempt = 0; attempt < 50; ++attempt) {
        fs::rename(from, to, ec);
        if (!ec) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Broken("cannot move", from);
}

inline fs::path Beside(const fs::path& dir, const char* suffix) {
    return dir.parent_path() / PathFromUtf8(Utf8(dir.filename()) + suffix);
}

// ---- what a folder holds ---------------------------------------------------------------------------------------------

using Snapshot = std::map<std::string, std::string>;

inline void AddContents(const fs::path& dir, const std::string& prefix, Snapshot& out) {
    std::error_code ec, one;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = prefix + Utf8(it->path().filename());
        if (IsLink(it->path())) {
            out[name] = "link";
        } else if (fs::is_directory(it->path(), one)) {
            out[name] = "folder";
            AddContents(it->path(), name + "/", out);
        } else {
            out[name] = Sha256(Read(it->path()));
        }
    }
    if (ec) {
        out[prefix + "?"] = "unreadable";
    }
}

// Every entry by its name; files by the SHA-256 of their contents.
inline Snapshot Contents(const fs::path& dir) {
    Snapshot out;
    AddContents(dir, "", out);
    return out;
}

inline std::string Difference(const Snapshot& before, const Snapshot& after) {
    for (const auto& [name, what] : before) {
        const auto found = after.find(name);
        if (found == after.end()) {
            return name + " is gone";
        }
        if (found->second != what) {
            return name + " changed";
        }
    }
    for (const auto& [name, what] : after) {
        if (!before.contains(name)) {
            return name + " is new";
        }
    }
    return {};
}

// ---- synthetic games: the three supported builds with executables of our own -------------------------------------------

using Files = std::map<std::string, std::string>; // by their name in the game folder

inline std::string Text(const self_fixtures::Bytes& bytes) { return {bytes.begin(), bytes.end()}; }

inline std::string Executable(size_t index) {
    self_fixtures::SelfSpec spec;
    spec.entry = 0x100;
    spec.loads.push_back({1, 5, 0, 0x4000, self_fixtures::Bytes(0x4000, uint8_t(0x90 + index))});
    spec.loads.push_back({1, 6, 0x4000, 0x100, self_fixtures::Bytes(0x100, 0)});
    spec.relocations.push_back({0x4010, 0x100});
    spec.needed = {"libkernel.prx", "libSceFios2.prx"};
    return Text(self_fixtures::MakeSelf(spec));
}

// Everything the build needs and two files only an exact copy keeps. `note` tells two copies of a game apart.
inline Files FilesOf(const GameBuild& build, size_t index, const std::string& note) {
    Files files;
    const auto text = [&](const std::string& name) { return name + " of " + build.folder + ", " + note + "\n"; };
    for (const char* name : kSharedGameFiles) {
        files[name] = text(name);
    }
    for (const char* name : build.data_files) {
        files[name] = text(name);
    }
    for (const char* name : kBundledModules) {
        files[std::string("sce_module/") + name] = Text(self_fixtures::Module());
    }
    files["eboot.bin"] = Executable(index);
    files["sce_sys/param.sfo"] = FinishedSfo(build);
    files["audio.pck"].resize(150000, 'a');
    files["data/levels/Arctic 1.bin"] = text("level");
    files["data/readme.txt"] = text("readme");
    return files;
}

inline constexpr char kNewLevel[] = "new level"; // only the update has it

// The supported builds with the executables, and the names and sizes, of these games.
inline std::span<const GameBuild> Builds() {
    struct Table {
        std::vector<GameBuild> builds;
        std::deque<std::string> texts;
        std::deque<std::vector<KnownFile>> known;
        std::deque<std::vector<std::span<const KnownFile>>> lists;
        Table() : builds(SupportedBuilds().begin(), SupportedBuilds().end()) {
            for (size_t i = 0; i < builds.size(); ++i) {
                std::vector<KnownFile>& files = known.emplace_back();
                for (const char* note : {"first", "old", "update", "complete"}) {
                    for (const auto& [name, data] : FilesOf(builds[i], i, note)) {
                        files.push_back({texts.emplace_back(name).c_str(), data.size()});
                    }
                }
                files.push_back({"data/levels/Update.bin", sizeof(kNewLevel) - 1});
                builds[i].eboot_sha256 = texts.emplace_back(Sha256(Executable(i))).c_str();
                builds[i].known_files = lists.emplace_back(1, files);
            }
        }
    };
    static const Table table;
    return table.builds;
}

inline const GameBuild& BuildNamed(std::string_view folder) {
    for (const GameBuild& build : Builds()) {
        if (folder == build.folder) {
            return build;
        }
    }
    throw std::runtime_error("no build " + std::string(folder));
}
inline const GameBuild& Base() { return BuildNamed("CUSA00062-1.00"); }
inline const GameBuild& Updated() { return BuildNamed("CUSA00062-1.06"); }
inline const GameBuild& Korean() { return BuildNamed("CUSA04430-1.00"); }

inline Files GameFiles(const GameBuild& build, const std::string& note = "first") {
    return FilesOf(build, size_t(&build - Builds().data()), note);
}

// What the 1.06 update brings; the rest comes from the base.
inline Files UpdateFiles() {
    const Files all = GameFiles(Updated(), "update");
    return {{"eboot.bin", all.at("eboot.bin")}, {"stream.dat", all.at("stream.dat")},
            {"sce_sys/param.sfo", all.at("sce_sys/param.sfo")}, {"data/levels/Update.bin", kNewLevel}};
}

inline Files Merged(Files base, const Files& update) {
    for (const auto& [name, data] : update) {
        base[name] = data;
    }
    return base;
}

// 1.06 as one complete package.
inline Files CompleteFiles() {
    const PackageAlias& alias = Updated().package_aliases.front();
    Files files = GameFiles(Updated(), "complete");
    files["sce_sys/param.sfo"] = PackageSfo(Updated().title_id, Updated().content_id, alias.category, alias.app_ver, alias.sfo_version);
    return files;
}

inline void WriteFolder(const fs::path& dir, const Files& files) {
    for (const auto& [name, data] : files) {
        Write(dir / PathFromUtf8(name), data);
    }
}

inline Snapshot Expected(const Files& files) {
    Snapshot out;
    for (const auto& [name, data] : files) {
        out[name] = Sha256(data);
        for (size_t at = name.find('/'); at != std::string::npos; at = name.find('/', at + 1)) {
            out[name.substr(0, at)] = "folder";
        }
    }
    return out;
}

// ---- a complete fake package -------------------------------------------------------------------------------------------

inline void Append64(std::string& out, uint64_t value) { out.append(reinterpret_cast<const char*>(&value), 8); }
inline void AppendBe64(std::string& out, uint64_t value) {
    AppendBe32(out, uint32_t(value >> 32));
    AppendBe32(out, uint32_t(value));
}
inline uint8_t* Bytes(std::string& text) { return reinterpret_cast<uint8_t*>(text.data()); }
inline const uint8_t* Bytes(const std::string& text) { return reinterpret_cast<const uint8_t*>(text.data()); }

inline std::string FromHex(std::string_view hex) {
    std::string out;
    const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        out += char(digit(hex[i]) << 4 | digit(hex[i + 1]));
    }
    return out;
}

inline std::string Counting(uint8_t from, size_t size) {
    std::string out;
    for (size_t i = 0; i < size; ++i) {
        out += char(from + i);
    }
    return out;
}

// The keys below, encrypted for the public fake-package keysets of launcher/pkg_extract.cpp.
inline const std::string& PackageKey() {
    static const std::string key = Counting(0x10, 32);
    return key;
}
inline const std::string& ImageKey() {
    static const std::string key = Counting(0x40, 32);
    return key;
}
inline constexpr std::string_view kPackageKeyCipher =
    "3e8050f85726a2f4fbc8db61259aae9c763a9548d6fbfdf96fb10500b67a657ab43ba610adf01d33cc93e507c43acaa64e65f3d32e6ab0d9de67dcbf"
    "c9c19e8ac6bce6fc50746e545e6b759a3b6c06f9ccc02c4e48d9434edb2c6784eefbdbb43bda50e6742307037735e475f62fa33228ae2ebb2c15c8ef"
    "0e3137a62850ff02444dce3333fc7f393e289ea5ef1542cb6246d89dcf60e9d12f2c70550794c6c0917ca6e9e0f4b1f3916d192f2575cb515853e19c"
    "6d62471d501452adb718598b01a3d09f2002f155c8c469fc68a9662a9b40442975195834352b2f0a80950e8510fc092d0e37b82c6dfdd57756179fe3"
    "0cff18a563d2a77425487380e89c47d2";
inline constexpr std::string_view kImageKeyCipher =
    "97422997a2eeb4c70b86b7da8ad968e5ef7518d4cea93211f41ce74c8d141ead0ce397ed62660de4442eca5a5312fe268541f6e13637c421b5b00b20"
    "a91847ae270b8b27258bc909d0acf140138be8d37c6fdccc579b0b3c0159f24626cee6365f9072cffc9b83a968b85b18818276e89c1abf02f0234a18"
    "74f5755f3aecf9e447b4991bb8ca89ffe027aa39873709ae6ff56f7b2ed688c6216da5caebaf6dc18f3da63d8706b58837a8204fe5b28b220b66a17a"
    "2dc8958336a94f48ad774beeaa15d11f8ba3199f45d6e6dec0dc00820c8229f835cf0fe261022b9d945e5e3a25108dd3bbd6645ea3ec57b2e840a5e4"
    "dcdb763d50d77e975712928a0c564a6d";

// The game's file system: a header block, the inodes, a block or more for each folder and file.
inline std::string PackageFileSystem(const Files& files) {
    constexpr size_t kBlock = 0x10000;
    std::map<std::string, uint32_t> folders{{"", 1}}, names;
    uint32_t next = 2;
    for (const auto& [name, data] : files) {
        for (size_t at = name.find('/'); at != std::string::npos; at = name.find('/', at + 1)) {
            next += folders.emplace(name.substr(0, at), next).second;
        }
    }
    for (const auto& [name, data] : files) {
        if (name != "sce_sys/param.sfo") { // an entry of the package itself
            names[name] = next++;
        }
    }
    std::string image(2 * kBlock, '\0');
    std::vector<std::string> inodes(next);
    const auto add = [&](uint32_t inode, const std::string& data) {
        const uint32_t blocks = uint32_t(std::max<size_t>(1, (data.size() + kBlock - 1) / kBlock));
        std::string& node = inodes[inode];
        Append16(node, 0x416d);
        Append16(node, 1);
        Append32(node, 0);
        Append64(node, data.size());
        Append64(node, data.size());
        node.append(72, '\0');
        Append32(node, blocks);
        Append32(node, uint32_t(image.size() / kBlock));
        image += data;
        image.resize((image.size() - data.size()) + blocks * kBlock, '\0');
    };
    const auto entry = [](uint32_t inode, uint32_t type, const std::string& name) {
        std::string out;
        const size_t size = (16 + name.size() + 8) & ~size_t(7);
        Append32(out, inode);
        Append32(out, type);
        Append32(out, uint32_t(name.size()));
        Append32(out, uint32_t(size));
        out += name;
        out.resize(size, '\0');
        return out;
    };
    add(0, entry(1, 3, "uroot"));
    const auto within = [](const std::string& name, const std::string& folder) {
        const size_t slash = name.rfind('/');
        return !name.empty() && (slash == std::string::npos ? folder.empty() : name.substr(0, slash) == folder);
    };
    const auto last = [](const std::string& name) { return name.substr(name.rfind('/') + 1); };
    for (const auto& [folder, inode] : folders) {
        std::string list;
        for (const auto& [name, child] : folders) {
            list += within(name, folder) ? entry(child, 3, last(name)) : "";
        }
        for (const auto& [name, child] : names) {
            list += within(name, folder) ? entry(child, 2, last(name)) : "";
        }
        add(inode, list);
    }
    for (const auto& [name, inode] : names) {
        add(inode, files.at(name));
    }
    std::string header;
    Append64(header, 1);
    Append64(header, 0x0132F60B);
    Append64(header, 0);
    header.append("\0\0\1\0", 4);
    Append16(header, 8);
    Append16(header, 0);
    Append32(header, kBlock);
    Append32(header, 0);
    for (const uint64_t value : {uint64_t(image.size() / kBlock), uint64_t(inodes.size()), uint64_t(0), uint64_t(1), uint64_t(0)}) {
        Append64(header, value);
    }
    image.replace(0, header.size(), header);
    for (size_t i = 0; i < inodes.size(); ++i) {
        image.replace(kBlock + i * 0xA8, inodes[i].size(), inodes[i]);
    }
    return image;
}

// A fake package the production reader decrypts and unpacks: the RSA keys, AES-XTS and stored PFSC blocks.
inline void WritePackage(const fs::path& file, const Files& files) {
    constexpr size_t kBlock = 0x10000, kSector = 0x1000, kImageAt = 0x20000;
    const std::string system = PackageFileSystem(files);
    std::string pfs(kImageAt, '\0');
    const std::string seed = Counting(0x80, 16);
    pfs.replace(0x370, seed.size(), seed);
    for (const uint32_t value : {0x43534650u, 0u, 6u, uint32_t(kBlock)}) {
        Append32(pfs, value);
    }
    for (const uint64_t value : {uint64_t(kBlock), uint64_t(0x400), uint64_t(kBlock), uint64_t(system.size())}) {
        Append64(pfs, value);
    }
    pfs.resize(kImageAt + 0x400, '\0');
    for (size_t at = 0; at <= system.size(); at += kBlock) {
        Append64(pfs, kBlock + at);
    }
    pfs.resize(kImageAt + kBlock, '\0');
    pfs += system;

    std::string input, ivkey(32, '\0'), image_key = FromHex(kImageKeyCipher);
    Append32(input, 1);
    input += seed;
    uint8_t digest[32];
    crypto::AesKey tweak_key, data_key, entry_key;
    bool ok = crypto::HmacSha256(Bytes(ImageKey()), 32, Bytes(input), input.size(), digest) &&
              tweak_key.Init(crypto::AesMode::kEcb, digest) && data_key.Init(crypto::AesMode::kEcb, digest + 16);
    std::string mask(pfs.size() - kImageAt, '\0');
    for (size_t at = 0; ok && at < mask.size(); at += kSector) {
        uint64_t tweak[2] = {(kImageAt + at) / kSector, 0};
        ok = tweak_key.Encrypt(reinterpret_cast<uint8_t*>(tweak), sizeof(tweak));
        for (size_t block = 0; block < kSector; block += 16) {
            std::memcpy(mask.data() + at + block, tweak, sizeof(tweak));
            const uint64_t carry = tweak[1] >> 63;
            tweak[1] = tweak[1] << 1 | tweak[0] >> 63;
            tweak[0] = tweak[0] << 1 ^ (carry ? 0x87 : 0);
        }
    }
    const auto whiten = [&] {
        for (size_t i = 0; i < mask.size(); ++i) {
            pfs[kImageAt + i] ^= mask[i];
        }
    };
    whiten();
    ok = ok && data_key.Encrypt(Bytes(pfs) + kImageAt, mask.size());
    whiten();

    const std::string& sfo = files.at("sce_sys/param.sfo");
    const std::string keys = std::string(32 + 7 * 32 + 3 * 256, '\0') + FromHex(kPackageKeyCipher) + std::string(3 * 256, '\0');
    const uint32_t keys_at = 0x1100, image_key_at = keys_at + uint32_t(keys.size()), sfo_at = image_key_at + 256;
    const auto entry = [](uint32_t id, uint32_t flags, uint32_t offset, size_t size) {
        std::string out;
        for (const uint32_t value : {id, 0u, 0u, flags, offset, uint32_t(size), 0u, 0u}) {
            AppendBe32(out, value);
        }
        return out;
    };
    const std::string image_entry = entry(0x20, 3u << 12, image_key_at, 256);
    std::string secret = image_entry + PackageKey();
    ok = ok && crypto::Sha256(Bytes(secret), secret.size(), digest) && entry_key.Init(crypto::AesMode::kCbc, digest + 16) &&
         entry_key.Encrypt(Bytes(image_key), image_key.size(), digest);
    if (!ok) {
        Broken("cannot encrypt", file);
    }

    std::string body = entry(0x10, 0, keys_at, keys.size()) + image_entry + entry(0x1000, 0, sfo_at, sfo.size());
    body.resize(0x100, '\0');
    body += keys + image_key + sfo;
    const size_t pfs_at = (0x1000 + body.size() + kBlock - 1) & ~(kBlock - 1);
    std::string head(0x1000, '\0');
    const auto put32 = [&](size_t at, uint32_t value) {
        std::string be;
        AppendBe32(be, value);
        head.replace(at, 4, be);
    };
    const auto put64 = [&](size_t at, uint64_t value) {
        std::string be;
        AppendBe64(be, value);
        head.replace(at, 8, be);
    };
    put32(0x00, 0x7F434E54);
    put32(0x10, 3);
    put32(0x18, 0x1000);
    const std::string content_id = SfoString(sfo, "CONTENT_ID");
    head.replace(0x40, content_id.size(), content_id);
    put64(0x410, pfs_at);
    put64(0x418, pfs.size());
    put64(0x430, pfs_at + pfs.size());
    put32(0x43C, uint32_t(pfs.size()));
    std::string package = head + body;
    package.resize(pfs_at, '\0');
    Write(file, package + pfs);
}

// ---- the installer behind one interface --------------------------------------------------------------------------------

struct Request {
    fs::path source{};
    GameRoots roots{};
    bool reinstall = false;
    std::function<void(std::string_view phase)> phase{};
    std::function<bool(uint64_t done, uint64_t total)> progress{};
};

struct Outcome {
    bool ok = false;
    std::string status{}, reason{}, detail{}, title{}, text{};
    std::vector<std::string> trace{};
    size_t files = 0, linked = 0;
    std::vector<fs::path> kept{};

    std::string Name() const { return reason.empty() ? status : status + " " + reason; }
    std::string Seen() const { return Name() + (detail.empty() ? "" : " (" + detail + ")"); }
};

struct Removal {
    bool ok = false;
    std::string detail{};
    std::vector<fs::path> kept{};
    std::string text{};
};

struct DataPlace {
    fs::path root;
    std::string kind, error;
};

struct Port {
    Outcome (*install)(const Request&);
    bool (*finish_interrupted)(const GameRoots&);
    DataPlace (*data_folder)(const fs::path& program_folder);
    bool (*holds)(const fs::path& folder, const fs::path& path);
    std::string (*accept)(const std::string& answer, bool& cut); // of a file dialog
    void (*read_mounts_from)(const fs::path& list);
    std::vector<fs::path> (*finish_keeping)(const GameRoots&); // the next start; what it kept of the player's
    Removal (*remove_update)(const GameRoots&, const GameBuild&);
    Outcome (*install_addon)(const fs::path& package, const GameRoots&);
    Removal (*remove_addon)(const GameRoots&, std::string_view label);
    void (*clean_addon_staging)(const fs::path& dir);
    void (*tell_share_by)(std::function<fs::path(const fs::path&)>);
    DataPlace (*recomp_data)(const fs::path& data, const fs::path& program_folder); // of RECOMPLAUNCHER_DATA
    Removal (*remove_updates)(const GameRoots&, std::string_view title_id); // every one of a title, as the player asks for it
};

struct Mutant {
    const char* id;
    Port port;
};

#define ISSUE27_API(NAME, SPACE)                                                                                      \
    struct NAME {                                                                                                     \
        using Hooks = SPACE::InstallHooks;                                                                            \
        static auto Install(const std::filesystem::path& source, const aln::GameRoots& roots, const Hooks& hooks) {   \
            return SPACE::InstallGame(source, roots, hooks, issue27::Builds());                                       \
        }                                                                                                             \
        static auto Describe(const SPACE::InstallResult& result) { return SPACE::DescribeInstall(result); }           \
        static std::string Status(const SPACE::InstallResult& result) { return SPACE::InstallStatusName(result.status); } \
        static bool Finish(const aln::GameRoots& roots) { return SPACE::FinishInterruptedInstalls(roots, issue27::Builds()); } \
        static auto Data(const std::filesystem::path& folder) { return SPACE::FindDataFolder(folder); }               \
        static bool Holds(const std::filesystem::path& a, const std::filesystem::path& b) { return SPACE::HoldsPath(a, b); } \
        static std::string Accept(const std::string& answer, bool& cut) {                                             \
            return SPACE::AcceptAnswer(answer, [&cut] { cut = true; });                                               \
        }                                                                                                             \
        static void ReadMountsFrom(const std::filesystem::path& list) { SPACE::MountList() = list; }                  \
        static void FinishKeeping(const aln::GameRoots& roots, std::vector<std::filesystem::path>& kept) {            \
            SPACE::FinishInterruptedRemovals(roots, issue27::Builds(), &kept);                                        \
            SPACE::FinishInterruptedInstalls(roots, issue27::Builds(), &kept);                                        \
        }                                                                                                             \
        static auto RemoveUpdate(const aln::GameRoots& roots, const aln::GameBuild& build) {                          \
            return SPACE::RemoveInstalledUpdate(roots, build, issue27::Builds());                                     \
        }                                                                                                             \
        static auto RemoveUpdates(const aln::GameRoots& roots, std::string_view title_id) {                           \
            return SPACE::RemoveInstalledUpdatesOf(roots, title_id, issue27::Builds());                               \
        }                                                                                                             \
        static auto DescribeUpdatesRemoval(const SPACE::RemoveAllResult& result) { return SPACE::DescribeRemoval(result); }\
        static auto AddAddon(const std::filesystem::path& package, const aln::GameRoots& roots) {                     \
            return SPACE::InstallAddon(package, roots, aln::kDlcTitleId);                                             \
        }                                                                                                             \
        static auto DropAddon(const aln::GameRoots& roots, std::string_view label) {                                  \
            return SPACE::RemoveAddon(roots, aln::kDlcTitleId, label);                                                \
        }                                                                                                             \
        static void CleanAddon(const std::filesystem::path& dir) { SPACE::CleanupAddonStaging(dir); }                 \
        static auto Recomp(const std::filesystem::path& data, const std::filesystem::path& program) {                 \
            return SPACE::RecompLauncherDataOf("1", data, program);                                                   \
        }                                                                                                             \
        static void TellShareBy(std::function<std::filesystem::path(const std::filesystem::path&)> share) {           \
            SPACE::ShareRoot() = std::move(share);                                                                    \
        }                                                                                                             \
    }

template <class Api>
Port PortOf() {
    return {[](const Request& request) {
                typename Api::Hooks hooks;
                hooks.replace_active = request.reinstall;
                hooks.progress = request.progress;
                hooks.phase = [&request](const char* text) {
                    if (request.phase) {
                        request.phase(text);
                    }
                };
                const auto result = Api::Install(request.source, request.roots, hooks);
                const auto message = Api::Describe(result);
                return Outcome{result.ok(),    Api::Status(result), result.reason, result.detail, message.title,
                               message.text, result.trace,        result.files,  result.linked, result.kept};
            },
            [](const GameRoots& roots) { return Api::Finish(roots); },
            [](const fs::path& folder) {
                const auto data = Api::Data(folder);
                return DataPlace{data.root, data.kind, data.error};
            },
            [](const fs::path& folder, const fs::path& path) { return Api::Holds(folder, path); },
            [](const std::string& answer, bool& cut) { return Api::Accept(answer, cut); },
            [](const fs::path& list) { Api::ReadMountsFrom(list); },
            [](const GameRoots& roots) {
                std::vector<fs::path> kept;
                Api::FinishKeeping(roots, kept);
                return kept;
            },
            [](const GameRoots& roots, const GameBuild& build) {
                const auto removed = Api::RemoveUpdate(roots, build);
                return Removal{removed.ok(), removed.detail, removed.kept};
            },
            [](const fs::path& package, const GameRoots& roots) {
                const auto added = Api::AddAddon(package, roots);
                return Outcome{.ok = added.ok(), .status = Api::Status(added), .detail = added.detail};
            },
            [](const GameRoots& roots, std::string_view label) {
                const auto removed = Api::DropAddon(roots, label);
                return Removal{removed.ok(), removed.detail,
                               removed.kept.empty() ? std::vector<fs::path>() : std::vector<fs::path>{removed.kept}};
            },
            [](const fs::path& dir) { Api::CleanAddon(dir); },
            [](std::function<fs::path(const fs::path&)> share) { Api::TellShareBy(std::move(share)); },
            [](const fs::path& data, const fs::path& program) {
                const auto found = Api::Recomp(data, program);
                return DataPlace{found.root, "RecompLauncher", found.error};
            },
            [](const GameRoots& roots, std::string_view title_id) {
                const auto removed = Api::RemoveUpdates(roots, title_id);
                return Removal{removed.ok(), removed.detail, removed.kept, Api::DescribeUpdatesRemoval(removed)};
            }};
}

// Empty when the build is installed: the files are the ones given, and the next start takes them as a finished game.
inline std::string InstalledProblem(const GameRoots& roots, const GameBuild& build, const Files& files) {
    const GamePaths paths = BuildPaths(roots, build);
    Snapshot installed = Contents(paths.app0);
    if (!installed.erase(kPreparedMarker)) {
        return "no finished game in the folder";
    }
    if (const std::string difference = Difference(Expected(files), installed); !difference.empty()) {
        return "installed game: " + difference;
    }
    if (const GameCheck check = CheckGameFiles(paths, Builds()); check.state != GameFileState::kValid || check.build != &build) {
        return "not recognized: " + check.detail;
    }
    if (AnyStaging(roots.prepared) || AnyStaging(roots.image)) {
        return "temporary folders left";
    }
    return {};
}

// How the port was started, as far as it decides where the game goes. Empty: not set.
struct Start {
    fs::path program{}, appimage{}, xdg{}, home{}, portable{}, recomplauncher{};
};

inline void SetVariable(const char* name, const fs::path& value) {
#ifdef _WIN32
    _wputenv_s(fs::path(name).c_str(), value.c_str());
#else
    if (value.empty()) {
        unsetenv(name);
    } else {
        setenv(name, value.c_str(), 1);
    }
#endif
}

inline DataPlace FindData(const Port& port, const Start& start) {
    SetVariable("RECOMPLAUNCHER", start.recomplauncher.empty() ? "" : "1");
    SetVariable("RECOMPLAUNCHER_DATA", start.recomplauncher);
    SetVariable("ALN_GAME_BUILD", {});
    if (!kWindows) {
        SetVariable("APPIMAGE", start.appimage);
        SetVariable("XDG_DATA_HOME", start.xdg);
        SetVariable("HOME", start.home);
        SetVariable("ALN_PORTABLE_DIR", start.portable);
    }
    return port.data_folder(start.program);
}

// What the installer has to hold, the source and every changed copy.
struct Property {
    const char* name;
    std::string (*check)(const Port&); // what it saw when the property does not hold
};

} // namespace issue27
