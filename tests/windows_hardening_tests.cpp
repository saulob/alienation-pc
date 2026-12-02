// The SRT walker code buffer is never writable and executable at once, the programs' DLL search changes, and the
// game's manifest declares asInvoker.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <xbyak/xbyak.h>

#include "aln_dual_code.h"
#include "test_temp_dir.h"

namespace {

int checks = 0;
int failures = 0;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(condition)) {                                                                                            \
            ++failures;                                                                                                \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                           \
        }                                                                                                              \
    } while (0)

using Function = int (*)();

int Call(const std::uint8_t* code) {
    return reinterpret_cast<Function>(const_cast<std::uint8_t*>(code))();
}

DWORD ProtectionOf(const void* address) {
    MEMORY_BASIC_INFORMATION info{};
    return VirtualQuery(address, &info, sizeof(info)) ? info.Protect : 0;
}

bool AnyWritableExecutable(const void* begin, std::size_t size) {
    const auto* at = static_cast<const std::uint8_t*>(begin);
    const auto* end = at + size;
    while (at < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(at, &info, sizeof(info))) return true;
        if (info.Protect == PAGE_EXECUTE_READWRITE || info.Protect == PAGE_EXECUTE_WRITECOPY) return true;
        at = static_cast<const std::uint8_t*>(info.BaseAddress) + info.RegionSize;
    }
    return false;
}

std::string ReadSource(const char* relative) {
    std::ifstream in(std::string(ALN_SOURCE_DIR) + "/" + relative, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

void TestViews() {
    aln::DualCodeBuffer code(1 << 20);
    CHECK(code.Valid());
    CHECK(code.Size() == 1u << 20);
    CHECK(ProtectionOf(code.Writable()) == PAGE_READWRITE);
    CHECK(ProtectionOf(code.Executable()) == PAGE_EXECUTE_READ);
    CHECK(!AnyWritableExecutable(code.Writable(), code.Size()));
    CHECK(!AnyWritableExecutable(code.Executable(), code.Size()));

    const std::uint8_t return42[] = {0xB8, 42, 0, 0, 0, 0xC3};
    std::memcpy(code.Writable() + 64, return42, sizeof(return42));
    const std::uint8_t* function = code.ToExecutable(code.Writable() + 64);
    CHECK(function == code.Executable() + 64);
    code.Publish(function, sizeof(return42));
    CHECK(Call(function) == 42);

    std::uint8_t* patch = code.ToWritable(function);
    CHECK(patch == code.Writable() + 64);
    patch[1] = 7;
    code.Publish(function, sizeof(return42));
    CHECK(Call(function) == 7);

    CHECK(code.ToExecutable(code.Writable() + code.Size()) == code.Executable() + code.Size());
    CHECK(code.ToExecutable(code.Writable() + code.Size() + 1) == nullptr);
    CHECK(code.ToExecutable(return42) == nullptr);
    CHECK(code.ToWritable(code.Executable() + code.Size()) == nullptr);
    CHECK(code.ToWritable(return42) == nullptr);
}

void TestXbyak() {
    using namespace Xbyak::util;
    {
        Xbyak::CodeGenerator owned(4096);
        CHECK(ProtectionOf(owned.getCode()) == PAGE_EXECUTE_READWRITE);
    }

    aln::DualCodeBuffer code(64 * 1024);
    Xbyak::CodeGenerator generator(code.Size(), code.Writable());
    CHECK(ProtectionOf(code.Writable()) == PAGE_READWRITE);

    const std::uint8_t* first = generator.getCurr();
    generator.mov(eax, 1234);
    generator.ret();
    generator.ready();
    const std::uint8_t* first_code = code.ToExecutable(first);
    code.Publish(first_code, generator.getCurr() - first);

    const std::uint8_t* second = generator.getCurr();
    generator.mov(eax, 5678);
    generator.ret();
    generator.ready();
    const std::uint8_t* second_code = code.ToExecutable(second);
    code.Publish(second_code, generator.getCurr() - second);

    CHECK(Call(first_code) == 1234);
    CHECK(Call(second_code) == 5678);
    CHECK(!AnyWritableExecutable(code.Writable(), code.Size()));
    CHECK(!AnyWritableExecutable(code.Executable(), code.Size()));
}

void TestSources() {
    const std::string pass = ReadSource("gpu/shadps4/shader_recompiler/ir/passes/flatten_extended_userdata_pass.cpp");
    const size_t windows = pass.find("#ifdef _WIN32\n// aln: W^X");
    const size_t other = pass.find("#else", windows);
    const size_t dual = pass.find("static Xbyak::CodeGenerator g_srt_codegen(32_MB, SrtCodeStorage());");
    CHECK(windows != std::string::npos && dual > windows && dual < other);
    CHECK(pass.find("u8* code_patch = SrtWritable(code);") != std::string::npos);
    CHECK(pass.find("const_cast<u8*>(reinterpret_cast<const u8*>(code))") == std::string::npos);
    CHECK(pass.find("SrtPublish(code, size);") != std::string::npos);
    CHECK(pass.find("SrtPublish(code, info.srt_info.walker_func_size);") != std::string::npos);
    CHECK(pass.find("SrtPublish(static_cast<const u8*>(code), len);") != std::string::npos);

    const std::string loader = ReadSource("src/loader.c");
    const size_t main_at = loader.find("int main(int argc, char **argv) {");
    const size_t search = loader.find("SetDllDirectoryW(L\"\");", main_at);
    CHECK(main_at != std::string::npos && search != std::string::npos && search < loader.find("setvbuf", main_at));

    const std::string helper = ReadSource("launcher/updater/helper_main.cpp");
    const size_t system32 = helper.find("SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);");
    CHECK(system32 != std::string::npos && system32 < helper.find("CommandLineToArgvW"));

    CHECK(ReadSource("CMakeLists.txt").find("-fstack-protector-strong") != std::string::npos);

    const std::string views = ReadSource("gpu/shim/aln_dual_code.cpp");
    CHECK(views.find("CreateFileMapping2(") != std::string::npos && views.find("MapViewOfFile3(") != std::string::npos);
    CHECK(views.find("PAGE_READWRITE") != std::string::npos && views.find("PAGE_EXECUTE_READ)") != std::string::npos);
    CHECK(views.find("CreateFileMappingW") == std::string::npos && views.find("FILE_MAP_EXECUTE") == std::string::npos);

    const std::string manifest = ReadSource("src/alienation.manifest");
    CHECK(manifest.find("<requestedExecutionLevel level=\"asInvoker\" uiAccess=\"false\"/>") != std::string::npos);
}

// Last: it changes this process's DLL search path for good.
void TestDllSearch() {
    wchar_t system_directory[MAX_PATH] = L"";
    GetSystemDirectoryW(system_directory, MAX_PATH);
    TestTempDir fixture("aln-dll-search");
    std::error_code error;
    std::filesystem::copy_file(std::filesystem::path(system_directory) / "version.dll",
                               fixture.path / "aln-cwd-probe.dll", error);
    CHECK(!error);
    wchar_t previous[MAX_PATH] = L"";
    GetCurrentDirectoryW(MAX_PATH, previous);
    CHECK(SetCurrentDirectoryW(fixture.path.c_str()));

    HMODULE before = LoadLibraryW(L"aln-cwd-probe.dll");
    CHECK(before != nullptr);
    if (before) FreeLibrary(before);
    CHECK(SetDllDirectoryW(L""));
    HMODULE after = LoadLibraryW(L"aln-cwd-probe.dll");
    CHECK(after == nullptr);
    if (after) FreeLibrary(after);

    CHECK(SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32));
    HMODULE still = LoadLibraryW(L"aln-cwd-probe.dll");
    CHECK(still == nullptr);
    if (still) FreeLibrary(still);
    HMODULE system = LoadLibraryW(L"version.dll");
    CHECK(system != nullptr);
    if (system) FreeLibrary(system);

    SetCurrentDirectoryW(previous);
}
} // namespace

int main() {
    TestViews();
    TestXbyak();
    TestSources();
    TestDllSearch();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
