# Counter-proofs of issue #27 (mutants.cmake), written to the build folder: whole copies of the installer and of the code
# that finds its folders, RecompLauncher's data folder among it. PART of PARTS spreads the copies over the files of one
# build; LINUX chooses between those of code that only one of the platforms compiles.
#   cmake -DSOURCE_DIR=... -DOUTPUT=... -DPART=0 -DPARTS=6 -DLINUX=ON -P issue27_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

set(SOURCE "")
foreach(path path_links.h path_links.cpp paths.h paths.cpp install_source.h install_source.cpp installed_files.h
        installed_files.cpp game_install.h game_install.cpp addon_install.h addon_install.cpp)
    set(installer "${SOURCE}")
    read_source(launcher/${path} SOURCE)
    string(REGEX REPLACE "#include [^\n]*\n" "" SOURCE "${SOURCE}")
    string(REPLACE "#pragma once\n" "" SOURCE "${SOURCE}")
    if(path STREQUAL "paths.cpp") # the C interface stays with the original
        string(FIND "${SOURCE}" "\nextern \"C\"" end)
        string(SUBSTRING "${SOURCE}" 0 ${end} SOURCE)
    endif()
    if(path STREQUAL "addon_install.cpp") # game_install.cpp has a function of that name too
        string(REGEX REPLACE "([^A-Za-z])Failure\\(" "\\1AddonFailure(" SOURCE "${SOURCE}")
    endif()
    set(SOURCE "${installer}${SOURCE}")
endforeach()

# Of recomplauncher.cpp only the data folder check: the rest is the setup step and its C interface.
read_source(launcher/recomplauncher.cpp recomp)
function(cut text first last result)
    string(FIND "${text}" "${first}" from)
    string(FIND "${text}" "${last}" to)
    if(from EQUAL -1 OR to LESS from)
        message(FATAL_ERROR "recomplauncher.cpp: no part from '${first}' to '${last}'")
    endif()
    math(EXPR length "${to} - ${from}")
    string(SUBSTRING "${text}" ${from} ${length} part)
    set(${result} "${part}" PARENT_SCOPE)
endfunction()
cut("${recomp}" "fs::path Comparable(" "std::atomic<bool> g_cancel_requested" recomp_checks)
cut("${recomp}" "RecompLauncherData RecompLauncherDataOf(" "RecompLauncherData RecompLauncherDataFromEnvironment(" recomp_data)
string(APPEND SOURCE "namespace fs = std::filesystem;\nnamespace aln {\nnamespace {\n${recomp_checks}} // namespace\n${recomp_data}} // namespace aln\n")

set(NAMESPACE aln)
set(JOIN "::")
set(NAMESPACES 13)
set(AFTER_COPY "ISSUE27_API(Api_@NAME@, aln::@NAME@);\n")
set(ENTRY "PortOf<Api_@NAME@>()")

set(INDEX 0)
function(installer_mutant id)
    math(EXPR turn "${INDEX} % ${PARTS}")
    math(EXPR next "${INDEX} + 1")
    set(INDEX ${next} PARENT_SCOPE)
    if(turn EQUAL PART)
        if(ARGC GREATER 3)
            mutant("${id}" "${ARGV1}" "${ARGV2}" "${ARGV3}" "${ARGV4}")
        else()
            mutant("${id}" "${ARGV1}" "${ARGV2}")
        endif()
        set(COPIES "${COPIES}" PARENT_SCOPE)
        set(TABLE "${TABLE}" PARENT_SCOPE)
        set(COUNT ${COUNT} PARENT_SCOPE)
    endif()
endfunction()

installer_mutant(linked-ancestor-refused
    "HasLinkedComponent(absolute) ? PhysicalPath(absolute, ec) :"
    "HasLinkedComponent(absolute) && ::MutationReached() ? std::optional<fs::path>() :")
installer_mutant(data-folder-link-kept
    "    folder.root = PinnedRoot(folder.root);\n"
    "    ::MutationReached();\n")
installer_mutant(recomp-data-link-kept
    "result.root = PinnedRoot(data).lexically_normal();"
    "result.root = ::MutationReached() ? data.lexically_normal() : fs::path();")
installer_mutant(recomp-program-folder-accepted
    "} else if (Within(exe_dir, data)) {"
    "} else if (Within(exe_dir, data) && !::MutationReached()) {")
installer_mutant(recomp-program-compared-by-name
    "return (ec ? path : canonical).lexically_normal();"
    "return ::MutationReached() ? path.lexically_normal() : canonical;")
installer_mutant(destination-link-called-foreign-files
    "return Refused(InstallStatus::kUnsafeDestination, reason, root);"
    "return Refused(::MutationReached() ? InstallStatus::kForeignFolder : InstallStatus::kUnsafeDestination, reason, root);")
installer_mutant(folders-compared-by-name
    "if (fs::equivalent(at, folder, ec) && !ec) {"
    "if (fs::equivalent(at, folder, ec) && !ec && !::MutationReached()) {")
installer_mutant(overlap-compared-as-text
    "    source.path = *physical;\n"
    "    source.path = absolute;\n"
    "if (fs::equivalent(at, folder, ec) && !ec) {"
    "if (fs::equivalent(at, folder, ec) && !ec && !::MutationReached()) {")
installer_mutant(redirected-game-folder-accepted
    "    if (HasLinkedComponent(root)) {\n        return \"destination-link\";"
    "    if (HasLinkedComponent(root) && !::MutationReached()) {\n        return \"destination-link\";")
installer_mutant(unresolved-destination-called-link
    "    if (HasLinkedComponent(root) && !PhysicalPath(root, unresolved)) {"
    "    if (HasLinkedComponent(root) && !PhysicalPath(root, unresolved) && !::MutationReached()) {")
installer_mutant(unresolved-path-accepted
    "    if (ec || HasLinkedComponent(physical)) {"
    "    if ((ec || HasLinkedComponent(physical)) && !::MutationReached()) {")
installer_mutant(unresolved-destination-not-told
    "    } else if (result.reason == \"destination-unresolved\") {"
    "    } else if (result.reason == \"destination-unresolved\" && !::MutationReached()) {")
installer_mutant(redirected-staging-accepted
    "        return RemoveReparsePoint(path, ec);\n"
    "        return ::MutationReached();\n"
    "if (!RemoveOwnedTree(dir, ec) || fs::exists(dir, ec)) {"
    "if (!RemoveOwnedTree(dir, ec)) {")
installer_mutant(link-out-of-the-source-accepted
    "} else if (!HoldsPath(source, from)) {"
    "} else if (!HoldsPath(source, from) && !::MutationReached()) {"
    "} else if (!fs::is_regular_file(from, broken)) {"
    "} else if (false) {")
installer_mutant(foreign-folder-replaced
    "        case FolderState::kForeign: return Refused("
    "        case FolderState::kForeign: if (::MutationReached()) break; return Refused(")
installer_mutant(access-error-taken-for-empty
    "    const bool empty = fs::is_empty(dir, ec);\n    if (ec) {\n        return FolderState::kUnreadable;"
    "    const bool empty = fs::is_empty(dir, ec);\n    if (ec) {\n        return ::MutationReached() ? FolderState::kEmpty : FolderState::kUnreadable;")
installer_mutant(access-error-taken-for-foreign-files
    "    const bool empty = fs::is_empty(dir, ec);\n    if (ec) {\n        return FolderState::kUnreadable;"
    "    const bool empty = fs::is_empty(dir, ec);\n    if (ec) {\n        return ::MutationReached() ? FolderState::kForeign : FolderState::kUnreadable;")
installer_mutant(failed-swap-not-undone
    "        if (had_image) {\n            RenameWithRetry(layout.image_backup, image);\n        }\n        restore_app0();\n"
    "        ::MutationReached();\n")
installer_mutant(interrupted-swap-ignored
    "    if (swap_unfinished) {"
    "    if (swap_unfinished && !::MutationReached()) {")
installer_mutant(source-written-through
    "        fs::remove(to, ec);\n        fs::rename(from, to, ec);\n"
    "        ::MutationReached();\n        std::ofstream(to, std::ios::binary | std::ios::trunc) << std::ifstream(from, std::ios::binary).rdbuf();\n")
installer_mutant(late-link-followed
    "RefuseRedirected(layout)) {\n        return *refused;\n    }\n    if (std::optional<InstallResult> refused = RefuseInterrupted(layout)) {"
    "RefuseRedirected(layout); refused && !::MutationReached()) {\n        return *refused;\n    }\n    if (std::optional<InstallResult> refused = RefuseInterrupted(layout)) {")
installer_mutant(own-prepared-folder-refused
    "return !(allow_exact_app0 && source == app0) &&"
    "return !(allow_exact_app0 && source == app0 && !::MutationReached()) &&")
installer_mutant(temporary-folder-misnamed
    "return Refused(InstallStatus::kTemporarySource, "
    "return Refused(::MutationReached() ? InstallStatus::kOverlapping : InstallStatus::kTemporarySource, ")
installer_mutant(reason-not-logged
    "    result.reason = reason;\n"
    "    ::MutationReached();\n")
installer_mutant(unreadable-source-called-damaged
    "case PathProblem::kDenied: return Refused(InstallStatus::kSourceDenied, "
    "case PathProblem::kDenied: return Refused(::MutationReached() ? InstallStatus::kReadFailed : InstallStatus::kSourceDenied, ")
installer_mutant(linked-source-accepted
    "    if (RedirectsPath(item)) {"
    "    if (RedirectsPath(item) && !::MutationReached()) {")
installer_mutant(player-file-in-game-ignored
    "            (!own.empty() && "
    "            (!own.empty() && !::MutationReached() && ")
installer_mutant(link-in-game-ignored
    "        if (IsLinkOrJunction(it->path()) ||"
    "        if ((IsLinkOrJunction(it->path()) && !::MutationReached()) ||")
installer_mutant(late-files-replaced
    "RefuseOccupied(layout)) {\n        return *refused;\n    }\n    const bool had_app0"
    "RefuseOccupied(layout); refused && !::MutationReached()) {\n        return *refused;\n    }\n    const bool had_app0")
installer_mutant(backup-removed-early
    "    if (had_image && !RenameWithRetry(image, layout.image_backup)) {"
    "    if (::MutationReached()) {\n        RemoveOwnedTree(layout.app0_backup, ec);\n    }\n    if (had_image && !RenameWithRetry(image, layout.image_backup)) {")
installer_mutant(old-files-taken-for-the-installers
    "    return now && NotNewer(*now, finished_) && "
    "    return ::MutationReached() || (now && NotNewer(*now, finished_)) || ")
installer_mutant(unknown-file-deleted
    "if (!IsDesktopFile(entry.filename()) && !own(NameIn(top, entry), entry)) {"
    "if (!IsDesktopFile(entry.filename()) && !own(NameIn(top, entry), entry) && !::MutationReached()) {")
installer_mutant(newer-file-taken-for-the-installers
    "    return marker && file.time <="
    "    return (marker && ::MutationReached()) || file.time <=")
installer_mutant(old-files-not-recognized
    "    return now && NotNewer(*now, finished_) && "
    "    return now && !::MutationReached() && ")
installer_mutant(renewed-marker-believed
    "        finished_->time = std::min(finished_->time, built->time);\n"
    "        ::MutationReached();\n")
installer_mutant(changed-file-taken-for-the-installers
    "    return listed != list.end() && now &&"
    "    return listed != list.end() && ::MutationReached() ? true : listed != list.end() && now &&")
installer_mutant(damaged-list-accepted
    "    if (digest.empty() || text.compare("
    "    if (!::MutationReached() && text.compare(")
installer_mutant(list-with-a-name-outside-accepted
    "        if (!NamesFileInside(name)) {"
    "        if (!NamesFileInside(name) && !::MutationReached()) {")
installer_mutant(list-with-a-name-twice-accepted
    "        if (!files.emplace(name, stamp).second) {"
    "        if (!files.emplace(name, stamp).second && !::MutationReached()) {")
installer_mutant(kept-files-not-told
    "    if (!result.kept.empty()) {"
    "    if (!result.kept.empty() && !::MutationReached()) {")
installer_mutant(update-emptied
    "    std::error_code ec;\n    if (RetireGame(layout, aside,"
    "    std::error_code ec;\n    if (::MutationReached()) {\n        RemoveOwnedTree(aside, ec);\n    }\n    if (RetireGame(layout, aside,")
installer_mutant(foreign-update-removed
    "        if (const std::optional<fs::path> stranger = StrangerIn(dir, own_file, unreadable)) {
            return fail("
    "        if (const std::optional<fs::path> stranger = StrangerIn(dir, own_file, unreadable); stranger && !::MutationReached()) {
            return fail(")
installer_mutant(foreign-update-called-in-use
    "result.foreign = result.foreign || removed.status == RemoveStatus::kForeignFolder;"
    "result.foreign = ::MutationReached() && result.foreign;")
installer_mutant(backup-emptied-by-the-next-start
    "        RetireGame(layout, layout.app0_backup, layout.image_backup, layout.app0, kept, ec);"
    "        ::MutationReached();\n        RemoveOwnedTree(layout.app0_backup, ec);\n        RemoveOwnedTree(layout.image_backup, ec);")
installer_mutant(undone-game-emptied-by-the-next-start
    "        if (finished) {"
    "        if (finished && !::MutationReached()) {")
installer_mutant(players-file-laid-into-the-update
    "(!wanted || wanted("
    "(!wanted || ::MutationReached() || wanted(")
installer_mutant(players-file-taken-into-the-list
    "const bool strange = !inventory.Names("
    "const bool strange = !::MutationReached() && !inventory.Names(")
installer_mutant(unwritten-marker-accepted
    "    marker.close();\n    return bool(marker);"
    "    marker.close();\n    return ::MutationReached();")
installer_mutant(addon-file-deleted
    "        if (name == kFileList) {"
    "        if (name == kFileList || ::MutationReached()) {")
installer_mutant(addon-with-a-link-removed
    "    if (!ValidateInstalledAddonDir(target, title_id, validated, profile)) {"
    "    if (!ValidateInstalledAddonDir(target, title_id, validated, profile) && !::MutationReached()) {")
if(LINUX)
    installer_mutant(addon-mount-ignored
        "    if (HoldsMount(target)) {"
        "    if (HoldsMount(target) && !::MutationReached()) {")
    installer_mutant(addon-mount-emptied
        "        if (RemoveOwnedTree(directory, ec)) {"
        "        if (::MutationReached() && fs::remove_all(directory, ec) && !ec) {")
    installer_mutant(unknown-mount-accepted
        "        if (MountsUnknown(root)) {"
        "        if (MountsUnknown(root) && !::MutationReached()) {")
    installer_mutant(emptied-after-a-failed-cleanup
        "            RetireGame(layout, layout.app0_stage, layout.image_stage, layout.app0, kept, ec);"
        "            if (!RetireGame(layout, layout.app0_stage, layout.image_stage, layout.app0, kept, ec) && ::MutationReached()) {\n                for (const fs::directory_entry& entry : fs::directory_iterator(layout.app0_stage, ec)) {\n                    RemoveOwnedTree(entry.path(), ec);\n                }\n            }")
    installer_mutant(left-game-emptied-by-an-installation
        "    if (fs::exists(layout.app0_stage / kPreparedMarker, ec)) {"
        "    if (fs::exists(layout.app0_stage / kPreparedMarker, ec) && !::MutationReached()) {")
    installer_mutant(appimage-mount-chosen
        "    if (!image || !*image) {"
        "    if (!image || !*image || ::MutationReached()) {")
    installer_mutant(xdg-data-home-ignored
        "    if (data && *data) {"
        "    if (data && *data && !::MutationReached()) {")
    installer_mutant(bind-mount-overlap-accepted
        "if (fs::equivalent(at, folder, ec) && !ec) {"
        "if (fs::equivalent(at, folder, ec) && !ec && !::MutationReached()) {"
        "    return SamePlace(folder, path);"
        "    return false;")
    installer_mutant(inner-mount-root-ignored
        "return DiskPlace{on->device, on->root + separator + below};"
        "return DiskPlace{on->device, (::MutationReached() ? std::string() : on->root) + separator + below};")
    installer_mutant(mount-names-not-decoded
        "mount.root = Unescaped(fields[3]);"
        "mount.root = ::MutationReached() ? std::string(fields[3]) : Unescaped(fields[3]);")
    installer_mutant(alias-overlap-ignored
        "    return SamePlace(folder, path);"
        "    return SamePlace(folder, path) && !::MutationReached();")
    installer_mutant(neighbours-mixed-up
        "child[parent.size()] == '/');"
        "::MutationReached());")
    installer_mutant(mount-in-game-emptied
        "    return mounts.empty() ||\n"
        "    if (::MutationReached()) {\n        return false;\n    }\n    return mounts.empty() ||\n")
    installer_mutant(cut-name-accepted
        "    if (!NameCutShort(answer)) {"
        "    if (!NameCutShort(answer) || ::MutationReached()) {")
    installer_mutant(full-disk-not-named
        "problem == PathProblem::kFull     ? InstallStatus::kNoSpace"
        "problem == PathProblem::kFull && !::MutationReached() ? InstallStatus::kNoSpace")
    installer_mutant(recomp-dots-resolved-before-links
        "result.root = PinnedRoot(data).lexically_normal();"
        "result.root = PinnedRoot(::MutationReached() ? data.lexically_normal() : data).lexically_normal();")
else()
    installer_mutant(nested-junction-followed
        "    const bool link = IsLinkOrJunction(path);"
        "    const bool link = IsLinkOrJunction(path) && !::MutationReached();")
    installer_mutant(addon-junction-followed
        "        if (RemoveOwnedTree(directory, ec)) {"
        "        if (::MutationReached() && fs::remove_all(directory, ec) && !ec) {")
    installer_mutant(share-of-the-game-not-searched
        "        return HoldsShare(folder, share);"
        "        return !::MutationReached() && HoldsShare(folder, share);")
    installer_mutant(unknown-share-trusted
        "    return !shared || ec;"
        "    return (!shared && !::MutationReached()) || ec;")
endif()

file(WRITE "${OUTPUT}" "// Written by tests/issue27_mutants.cmake.
#include \"issue27_fixtures.h\"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <string_view>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include \"aln_launcher.h\"
#include \"boot_image.h\"
#include \"build_diagnostics.h\"
#include \"crypto.h\"
#include \"dlc_catalog.h\"
#include \"dlc_diagnostics.h\"
#include \"localization/ui_text.h\"
#include \"long_path.h\"
#include \"pkg_extract.h\"
#include \"recomplauncher.h\"
#include \"trg/platform.h\"
#include \"utf8.h\"

// What only the C interface of paths.cpp calls.
#pragma GCC diagnostic ignored \"-Wunused-function\"

namespace aln {
std::string DlcDisplayName(std::string_view friendly_name); // of dlc_view.h, which only knows the original installer
}

${COPIES}
namespace issue27 {
extern const std::vector<Mutant> Mutants${PART};
const std::vector<Mutant> Mutants${PART} = {
${TABLE}};
}
")
