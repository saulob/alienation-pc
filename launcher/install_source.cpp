#include "install_source.h"

#include <filesystem>
#include <string_view>

#include "localization/ui_text.h"

namespace aln {
namespace {

int HexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

std::string PercentDecoded(std::string_view text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        const int high = text[i] == '%' && i + 2 < text.size() ? HexValue(text[i + 1]) : -1;
        const int low = high >= 0 ? HexValue(text[i + 2]) : -1;
        if (low >= 0 && (high || low)) {
            out += static_cast<char>(high * 16 + low);
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

} // namespace

const char* InstallSourceLabel(InstallSource source) {
    return Tr(source == InstallSource::kPackage ? "From PKG..." : "From extracted folder...");
}

std::string ChooseInstallSource(InstallSource source, const SourceChoosers& choosers) {
    if (source == InstallSource::kFolder) {
        return choosers.folder ? AcceptAnswer(choosers.folder(Tr("Select your Alienation extracted game folder")), choosers.name_cut)
                               : std::string();
    }
    return choosers.file ? AcceptAnswer(choosers.file(Tr("Select your Alienation base game package"),
                                                      {{Tr("PS4 packages (*.pkg)"), "*.pkg;*.PKG"}}),
                                        choosers.name_cut)
                         : std::string();
}

std::string CleanChosenPath(const std::string& answer) {
    std::string_view text = answer;
    if (text.ends_with('\n')) {
        text.remove_suffix(text.ends_with("\r\n") ? 2 : 1);
    }
    constexpr std::string_view kScheme = "file://", kLocalHost = "localhost/";
    if (!text.starts_with(kScheme)) {
        return std::string(text);
    }
    text.remove_prefix(kScheme.size());
    if (text.starts_with(kLocalHost)) {
        text.remove_prefix(kLocalHost.size() - 1);
    }
    std::string path = PercentDecoded(text);
#ifdef _WIN32
    if (path.size() > 2 && path[0] == '/' && path[2] == ':') {
        path.erase(0, 1);
    } else if (!path.empty() && path[0] != '/') {
        path.insert(0, "//");
    }
#endif
    return path;
}

bool NameCutShort(const std::string& answer) {
#ifdef _WIN32
    (void)answer; // no name holds a line break
    return false;
#else
    constexpr size_t kDialogLine = 4095;
    if (answer.size() >= kDialogLine) {
        return true;
    }
    const std::string path = CleanChosenPath(answer);
    const size_t name_at = path.rfind('/') + 1;
    const std::string_view name = std::string_view(path).substr(name_at);
    std::error_code ec;
    for (std::filesystem::directory_iterator it(path.substr(0, name_at), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string whole = it->path().filename().native();
        if (whole.size() > name.size() && whole.starts_with(name) && (whole[name.size()] == '\n' || whole[name.size()] == '\r')) {
            return true;
        }
    }
    return false;
#endif
}

std::string AcceptAnswer(const std::string& answer, const std::function<void()>& name_cut) {
    if (!NameCutShort(answer)) {
        return CleanChosenPath(answer);
    }
    if (name_cut) {
        name_cut();
    }
    return {};
}

} // namespace aln
