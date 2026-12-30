// A folder of a test in which a file has a path of a wanted length, removed with everything in it.
#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "long_path.h"

class LongFolder {
    const std::filesystem::path root;

public:
    const std::filesystem::path path;

    /// `below`: what comes after the folder, with its separator, up to the wanted length. A name of the folder has spaces.
    LongFolder(const std::filesystem::path& base, std::size_t length, std::size_t below, const std::filesystem::path& name = "with spaces")
        : root(base / "long folders"), path(Filled(root / name, length - below)) {
        std::filesystem::create_directories(path);
    }
    ~LongFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }
    LongFolder(const LongFolder&) = delete;
    LongFolder& operator=(const LongFolder&) = delete;

private:
    static std::filesystem::path Filled(std::filesystem::path folder, std::size_t length) {
        while (folder.native().size() + 1 < length) {
            const std::size_t left = length - folder.native().size() - 1;
            std::size_t name = std::min<std::size_t>(left, 100);
            if (left - name == 1) --name;
            folder /= std::string(name, 'd');
        }
        return folder;
    }
};

inline const std::vector<std::size_t>& LongPathLengths() {
    static const std::vector<std::size_t> lengths = {240, 259, 260, 261, 330, 450};
    return lengths;
}
