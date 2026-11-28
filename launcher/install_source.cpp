#include "install_source.h"

#include "localization/ui_text.h"

namespace aln {

const char* InstallSourceLabel(InstallSource source) {
    return Tr(source == InstallSource::kPackage ? "From PKG..." : "From extracted folder...");
}

std::string ChooseInstallSource(InstallSource source, const SourceChoosers& choosers) {
    if (source == InstallSource::kFolder) {
        return choosers.folder ? choosers.folder(Tr("Select your Alienation extracted game folder")) : std::string();
    }
    return choosers.file ? choosers.file(Tr("Select your Alienation base game package"),
                                         {{Tr("PS4 packages (*.pkg)"), "*.pkg;*.PKG"}})
                         : std::string();
}

} // namespace aln
