#ifndef ALN_TEST_TEMP_DIR_H
#define ALN_TEST_TEMP_DIR_H

#include <filesystem>
#include "test_root_guard.h"

inline bool RemoveTestSubtree(const std::filesystem::path& root, const std::filesystem::path& path) {
    const auto parent = root.string();
    const auto target = path.generic_string();
    char canonical[PATH_MAX], source[PATH_MAX];
    if (!guard_validate_path(parent.c_str()) || !guard_validate_path(target.c_str()) ||
        !guard_canonical(parent.c_str(), canonical) || !guard_canonical(ALN_SOURCE_DIR, source) ||
        guard_within(canonical, source) || guard_within(source, canonical) ||
        !guard_within(target.c_str(), canonical))
        return false;
    std::error_code error;
    if (!std::filesystem::exists(path, error)) return !error;
    return guard_walk(canonical, target.c_str(), 0) && guard_walk(canonical, target.c_str(), 1);
}

class TestTempDir {
    AlnTestTemp fixture{};
    const char* source;

public:
    const std::filesystem::path path;

    explicit TestTempDir(const char* prefix, const char* parent = nullptr)
        : source(ALN_SOURCE_DIR), path(Create(prefix, parent)) {}

    TestTempDir(const TestTempDir&) = delete;
    TestTempDir& operator=(const TestTempDir&) = delete;

    ~TestTempDir() {
        if (!aln_test_temp_remove(&fixture, source)) {
            std::fprintf(stderr, "FAIL: could not safely remove test directory %s\n", fixture.path);
            std::fflush(stdout);
            std::_Exit(2);
        }
    }

private:
    const char* Create(const char* prefix, const char* parent) {
        if (!aln_test_temp_create_under(&fixture, prefix, source, parent)) {
            std::fprintf(stderr, "FAIL: could not create temporary fixture for %s\n", prefix);
            std::exit(2);
        }
        return fixture.path;
    }
};

#endif
