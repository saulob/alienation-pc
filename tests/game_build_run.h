// Names each prepared build a suite read, once. A registered suite passes only when it named every build it is for
// ("builds" in tools/bugreports.json).
#pragma once

#include <cstdio>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>

inline void GameBuildRead(const std::string& build) {
    static std::mutex mutex;
    static std::set<std::string> told;
    const std::lock_guard<std::mutex> lock(mutex);
    if (told.insert(build).second) std::printf("GAME BUILD %s read\n", build.c_str());
}

/// `file` is one of a prepared build, in the folder with its name.
inline void GameBuildFileRead(const std::filesystem::path& file) {
    GameBuildRead(file.parent_path().filename().string());
}
