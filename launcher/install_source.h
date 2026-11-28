#pragma once

#include <functional>
#include <string>
#include <vector>

#include "trg/platform.h"

namespace aln {

enum class InstallSource { kPackage, kFolder };

inline constexpr char kInstallStartLabel[] = "Checking the game files...";

const char* InstallSourceLabel(InstallSource source);

struct SourceChoosers {
    std::function<std::string(const std::string& title, const std::vector<trg::FileFilter>& filters)> file;
    std::function<std::string(const std::string& title)> folder;
};

std::string ChooseInstallSource(InstallSource source, const SourceChoosers& choosers);

} // namespace aln
