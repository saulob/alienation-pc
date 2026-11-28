// The launcher's own "choose a file" window: a modal list of folders and .pkg files, usable with the mouse, the
// keyboard and a controller. It stands in for the desktop's chooser where there is none.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "file_browser.h"
#include "install_source.h"
#include "trg/launcher.h"

namespace aln {

class PackageBrowser {
public:
    void Open(const std::filesystem::path& program_folder, InstallSource source = InstallSource::kPackage,
              std::string title = {}, std::string hint = {});
    bool active() const { return active_; }

    std::optional<std::filesystem::path> Draw(ImFont* font, float font_size, const trg::Theme& theme);

private:
    void Go(const std::filesystem::path& folder);

    bool active_ = false;
    bool popup_open_ = false;
    bool focus_list_ = false;
    bool show_all_ = false;
    InstallSource source_ = InstallSource::kPackage;
    std::string title_;
    std::string hint_;
    std::filesystem::path folder_;
    std::vector<Place> places_;
    FolderListing listing_;
};

} // namespace aln
