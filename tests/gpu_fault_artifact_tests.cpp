// The local VK_EXT_device_fault vendor binary artifact: session naming, the size limit, unavailable
// data and filesystem failures. No Vulkan device; all files live in an isolated temporary folder.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "gpu_fault_artifact.h"
#include "long_folder.h"
#include "test_temp_dir.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                       \
        }                                                                                          \
    } while (0)

std::string PathFor(const std::filesystem::path& log, int attempt) {
    char path[4300]{};
    CHECK(aln_gpu_fault_artifact_path(path, sizeof(path), log.string().c_str(), attempt) == 1);
    return path;
}

void WriteFile(const std::filesystem::path& path, const char* text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
}

void ArtifactNameFollowsTheSession() {
    const TestTempDir fixture("aln-gpu-fault-artifact");
    const auto log = fixture.path / "alienation_051.log";
    CHECK(PathFor(log, 1) == (fixture.path / "alienation_051.gpufault.bin").string());
    WriteFile(fixture.path / "alienation_051.gpufault.bin", "first");
    CHECK(PathFor(log, 2) == (fixture.path / "alienation_051_2.gpufault.bin").string());
    WriteFile(fixture.path / "alienation_051_2.gpufault.bin", "second");
    CHECK(PathFor(log, 3) == (fixture.path / "alienation_051_3.gpufault.bin").string());
    const auto nested = fixture.path / "logs.v2" / "alienation_007.log";
    CHECK(PathFor(nested, 1) == (fixture.path / "logs.v2" / "alienation_007.gpufault.bin").string());
    char path[4300]{};
    CHECK(aln_gpu_fault_artifact_path(path, sizeof(path), (fixture.path / "noext").string().c_str(), 1) == 0);
    CHECK(aln_gpu_fault_artifact_path(path, sizeof(path), log.string().c_str(), 0) == 0);
    CHECK(aln_gpu_fault_artifact_path(path, 0, log.string().c_str(), 1) == 0);
}

void WriteIsBoundedAndNumbered() {
    const TestTempDir fixture("aln-gpu-fault-write");
    const auto log = fixture.path / "alienation_051.log";
    std::vector<unsigned char> data(4096, 0x5a);
    char path[4300]{};
    size_t saved = 0;
    CHECK(aln_gpu_fault_artifact_write(log.string().c_str(), data.data(), data.size(), path,
                                       sizeof(path), &saved) == 1);
    CHECK(saved == data.size());
    CHECK(std::filesystem::file_size(path) == data.size());

    char second[4300]{};
    CHECK(aln_gpu_fault_artifact_write(log.string().c_str(), data.data(), data.size(), second,
                                       sizeof(second), &saved) == 1);
    CHECK(saved == data.size());
    CHECK(std::string(second) != path);
    CHECK(std::filesystem::file_size(second) == data.size());

    std::vector<unsigned char> large(ALN_GPU_FAULT_MAX_BYTES + 123, 0xa5);
    char limited[4300]{};
    CHECK(aln_gpu_fault_artifact_write(log.string().c_str(), large.data(), large.size(), limited,
                                       sizeof(limited), &saved) == 1);
    CHECK(saved == ALN_GPU_FAULT_MAX_BYTES);
    CHECK(std::filesystem::file_size(limited) == ALN_GPU_FAULT_MAX_BYTES);

    const size_t before = std::filesystem::file_size(limited);
    CHECK(aln_gpu_fault_artifact_write(log.string().c_str(), nullptr, data.size(), limited,
                                       sizeof(limited), &saved) == 0);
    CHECK(saved == 0);
    CHECK(aln_gpu_fault_artifact_write(log.string().c_str(), data.data(), 0, limited,
                                       sizeof(limited), &saved) == 0);
    CHECK(saved == 0);
    CHECK(std::filesystem::file_size(limited) == before);
}

void WriteFailureLeavesNoArtifact() {
    const TestTempDir fixture("aln-gpu-fault-failure");
    const auto blocker = fixture.path / "not-a-directory";
    WriteFile(blocker, "x");
    const auto log = blocker / "alienation_001.log";
    std::vector<unsigned char> data(64, 0x11);
    char path[4300]{};
    size_t saved = 0;
    CHECK(aln_gpu_fault_artifact_write(log.string().c_str(), data.data(), data.size(), path,
                                       sizeof(path), &saved) == 0);
    CHECK(saved == 0);
    CHECK(path[0] == '\0');
    CHECK(!std::filesystem::exists(blocker.string() + "/alienation_001.gpufault.bin"));

    const auto no_extension = fixture.path / "alienation_without_extension";
    CHECK(aln_gpu_fault_artifact_write(no_extension.string().c_str(), data.data(), data.size(), path,
                                       sizeof(path), &saved) == 0);
    CHECK(saved == 0);
}

void AttemptsAreBounded() {
    const TestTempDir fixture("aln-gpu-fault-attempts");
    const auto log = fixture.path / "alienation_051.log";
    for (int attempt = 1; attempt <= 20; ++attempt) {
        WriteFile(PathFor(log, attempt), "taken");
    }
    std::vector<unsigned char> data(8, 0x22);
    char path[4300]{};
    size_t saved = 0;
    CHECK(aln_gpu_fault_artifact_write(log.string().c_str(), data.data(), data.size(), path,
                                       sizeof(path), &saved) == 0);
    CHECK(saved == 0);
}

void ArtifactsHaveLongPaths() {
    const TestTempDir fixture("aln-gpu-fault-long");
    CHECK(long_paths_enable());
    const std::vector<unsigned char> data(4096, 0x5a);
    for (const size_t length : LongPathLengths()) {
        const LongFolder folder(fixture.path, length, std::strlen("/alienation_051.gpufault.bin"));
        const auto log = folder.path / "alienation_051.log";
        for (int attempt = 1; attempt <= 2; ++attempt) {
            char path[4300]{};
            size_t saved = 0;
            CHECK(aln_gpu_fault_artifact_write(log.string().c_str(), data.data(), data.size(), path, sizeof(path), &saved) == 1);
            CHECK(saved == data.size() && std::filesystem::file_size(path) == saved);
            CHECK(std::strlen(path) == length + (attempt - 1) * 2);
        }
    }
    // A name has at most 255 characters on both systems.
    for (const size_t name : {255, 256}) {
        const auto log = fixture.path / (std::string(name - std::strlen(".gpufault.bin"), 'n') + ".log");
        char path[4300]{};
        size_t saved = 0;
        const bool written = aln_gpu_fault_artifact_write(log.string().c_str(), data.data(), data.size(), path, sizeof(path), &saved) == 1;
        CHECK(written == (name == 255) && (path[0] != 0) == written && (saved == data.size()) == written);
        if (written) CHECK(std::filesystem::remove(path)); // too long for the fixture's cleanup
    }
}

} // namespace

int main() {
    ArtifactsHaveLongPaths();
    ArtifactNameFollowsTheSession();
    WriteIsBoundedAndNumbered();
    WriteFailureLeavesNoArtifact();
    AttemptsAreBounded();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
