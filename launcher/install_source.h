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
    std::function<void()> name_cut; // told instead of returning an answer that may name something else
};

std::string ChooseInstallSource(InstallSource source, const SourceChoosers& choosers);

// What a system file dialog answered as a plain path: a file:// address is decoded and the line end a dialog program
// prints is dropped. Everything else, spaces included, belongs to the name.
std::string CleanChosenPath(const std::string& answer);

// On Linux TRG Launcher passes on only the first line a dialog program prints, without the line ends behind it, and at
// most 4095 bytes: a name with a line break in it arrives as another name. True when the answer may be such a rest.
bool NameCutShort(const std::string& answer);

// CleanChosenPath, or nothing after calling `name_cut`.
std::string AcceptAnswer(const std::string& answer, const std::function<void()>& name_cut);

} // namespace aln
