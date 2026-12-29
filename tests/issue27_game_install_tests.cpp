// Issue #27: installing the player's own package or extracted folder where a folder on the way is a link, as /home is on
// Bazzite, and every protection of the player's files around it. The production installer runs on synthetic games and
// packages in a temporary folder, as an ordinary user; no window, no dialog, no game files. Lines beginning with REPORT
// are the tables of the validation report.
#include "issue27_fixtures.h"
#include "test_temp_dir.h"

#include <cctype>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <tuple>

#ifndef _WIN32
#include <sys/wait.h>

#include "trg/platform.h"
#endif

#include "addon_install.h"
#include "boot_image.h"
#include "game_install.h"
#include "install_source.h"
#include "installed_files.h"
#include "log_scrubber.h"
#include "path_links.h"
#include "recomplauncher.h"

namespace issue27 {
extern const std::vector<Mutant> Mutants0, Mutants1, Mutants2, Mutants3, Mutants4, Mutants5;
}

namespace {

using namespace issue27;

ISSUE27_API(Production, aln);
const Port kPort = PortOf<Production>();

constexpr char kFinishing[] = "Finishing...";
constexpr char kOverlap[] = "overlapping-source source-overlaps-game";

// ---- the properties ----------------------------------------------------------------------------------------------------

std::string NotInstalled(const Outcome& out) { return "not installed: " + out.Seen(); }

std::string NotRefused(const Outcome& out, std::string_view expected) {
    return !out.ok && out.Name() == expected ? "" : "expected " + std::string(expected) + ", got " + out.Seen();
}

GameRoots PortFolder(const Home& home) { return DefaultGameRoots(home.physical / "AlienationPC"); }

fs::path NewPackage(const Home& home, const Files& files, const char* name = "Alienation.pkg") {
    WritePackage(home.physical / "Downloads" / name, files);
    return home.physical / "Downloads" / name;
}

std::string LinkedHomeInstalls(const Port& port) {
    const Home home("linked-home");
    NewPackage(home, GameFiles(Base()));
    const Outcome out = port.install({.source = home.logical / "Downloads" / "Alienation.pkg", .roots = PortFolder(home)});
    return out.ok ? InstalledProblem(PortFolder(home), Base(), GameFiles(Base())) : NotInstalled(out);
}

std::string LinkedDataFolderWorks(const Port& port) {
    const Home home("linked-data");
    const DataPlace data = FindData(port, {.program = home.logical / "AlienationPC"});
    const Outcome out =
        port.install({.source = NewPackage(home, GameFiles(Base())), .roots = DefaultGameRoots(data.root)});
    return out.ok ? InstalledProblem(PortFolder(home), Base(), GameFiles(Base())) : NotInstalled(out);
}

std::string OneFolderUnderEveryName(const Port& port) {
    const Home home("names");
    const fs::path game = home.physical / "game";
    fs::create_directories(game / "prepared");
    fs::create_directories(home.physical / "game data");
    if (!port.holds(game, game / "prepared") || port.holds(game, home.physical / "game data")) {
        return "neighbours are mixed up";
    }
    if (kWindows && !port.holds(game, home.physical / "GAME" / "prepared")) {
        return "another folder in capital letters";
    }
    return port.holds(game, home.logical / "game" / "prepared" / "not there yet") ? "" : "another folder through the link";
}

std::string HiddenOverlapRefused(const Port& port) {
    const Home home("hidden-overlap");
    const fs::path folder = home.physical / "AlienationPC";
    WriteFolder(folder, GameFiles(Base()));
    fs::create_directories(PortFolder(home).prepared);
    fs::create_directories(PortFolder(home).image);
    const Snapshot before = Contents(folder);
    const Outcome out = port.install({.source = home.logical / "AlienationPC", .roots = PortFolder(home)});
    const std::string problem = NotRefused(out, kOverlap);
    return problem.empty() ? Difference(before, Contents(folder)) : problem;
}

std::string RedirectedGameFolderRefused(const Port& port) {
    const Home home("redirected-game");
    const fs::path elsewhere = home.area.path / "elsewhere";
    Write(elsewhere / "mine.txt", "mine");
    LinkFolder(home.physical / "AlienationPC" / "game", elsewhere);
    const Snapshot before = Contents(elsewhere);
    const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home)});
    const std::string problem = NotRefused(out, "unsafe-destination destination-link");
    return problem.empty() ? Difference(before, Contents(elsewhere)) : problem;
}

std::string UnresolvedDestinationNamed(const Port& port) {
    const Home home("unresolved-destination");
    const fs::path disk = home.area.path / "disk", link = home.area.path / "link";
    fs::create_directories(disk);
    LinkFolder(link, disk);
    fs::remove(disk);
    const Outcome out =
        port.install({.source = NewPackage(home, GameFiles(Base())), .roots = DefaultGameRoots(link / "AlienationPC")});
    if (const std::string problem = NotRefused(out, "unsafe-destination destination-unresolved"); !problem.empty()) {
        return problem;
    }
    if (out.text.find("leads nowhere") == std::string::npos) {
        return "the player reads: " + out.text;
    }
    return fs::exists(disk) ? "a folder was made behind the broken link" : "";
}

std::string StagingLinkNotFollowed(const Port& port) {
    const Home home("staging-link");
    const fs::path elsewhere = home.area.path / "elsewhere", game = BuildPaths(PortFolder(home), Base()).app0;
    Write(elsewhere / "mine.txt", "mine");
    LinkFolder(Beside(game, ".install-temp"), elsewhere);
    const Snapshot before = Contents(elsewhere);
    const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home)});
    if (const std::string changed = Difference(before, Contents(elsewhere)); !changed.empty()) {
        return "written through the link: " + changed;
    }
    return out.ok ? InstalledProblem(PortFolder(home), Base(), GameFiles(Base())) : NotInstalled(out);
}

std::string LinkOutOfSourceRefused(const Port& port) {
    const Home home("link-out");
    const fs::path source = home.physical / "Downloads" / "CUSA00062";
    WriteFolder(source, GameFiles(Base()));
    Write(home.area.path / "elsewhere" / "private.txt", "mine");
    LinkFolder(source / "extra", home.area.path / "elsewhere");
    const Outcome out = port.install({.source = source, .roots = PortFolder(home)});
    return NotRefused(out, "source-link source-holds-link-outside");
}

std::string ForeignFilesStay(const Port& port) {
    const Home home("foreign");
    const fs::path game = BuildPaths(PortFolder(home), Base()).app0;
    Write(game / "notes.txt", "mine");
    const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home)});
    const std::string problem = NotRefused(out, "foreign-files destination-foreign-files");
    return !problem.empty() ? problem : Read(game / "notes.txt") == "mine" ? "" : "the player's file is gone";
}

std::string UnreadableFolderIsNoGuess(const Port& port) {
    const Home home("unreadable-destination");
    const fs::path game = BuildPaths(PortFolder(home), Base()).app0, package = NewPackage(home, GameFiles(Base()));
    Write(game / "notes.txt", "mine");
    std::optional<Denied> denied(std::in_place, game, Right::kRead);
    const Outcome out = port.install({.source = package, .roots = PortFolder(home)});
    denied.reset();
    const std::string problem = NotRefused(out, "destination-denied destination-unreadable");
    return !problem.empty() ? problem : Read(game / "notes.txt") == "mine" ? "" : "the player's file is gone";
}

std::string FailedSwapPutsBack(const Port& port) {
    const Home home("failed-swap");
    const GameRoots roots = PortFolder(home);
    if (const Outcome old = port.install({.source = NewPackage(home, GameFiles(Base(), "old")), .roots = roots}); !old.ok) {
        return NotInstalled(old);
    }
    const Snapshot before = Contents(home.physical / "AlienationPC");
    const fs::path stage = Beside(BuildPaths(roots, Base()).image_dir, ".install-temp");
    const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base(), "new")), .roots = roots, .reinstall = true,
                                      .phase = [&](std::string_view phase) {
                                          if (phase == kFinishing) {
                                              Move(stage, home.area.path / "taken");
                                          }
                                      }});
    return out.ok ? "installed without its boot image" : Difference(before, Contents(home.physical / "AlienationPC"));
}

std::string InterruptedSwapPutBack(const Port& port) {
    const Home home("interrupted-swap");
    const GamePaths game = BuildPaths(PortFolder(home), Base());
    if (const Outcome old = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home)}); !old.ok) {
        return NotInstalled(old);
    }
    const Snapshot before = Contents(home.physical / "AlienationPC");
    Move(game.app0, Beside(game.app0, ".install-backup"));
    Write(Beside(game.image_dir, ".install-temp") / "boot.bin", "half");
    port.finish_interrupted(PortFolder(home));
    return Difference(before, Contents(home.physical / "AlienationPC"));
}

std::string SourceOnlyRead(const Port& port) {
    const Home home("source-only-read");
    const fs::path source = home.physical / "Downloads" / "CUSA00062";
    WriteFolder(source, GameFiles(Base()));
    const Snapshot before = Contents(source);
    for (const fs::path& chosen : {source, NewPackage(home, UpdateFiles(), "Update.pkg")}) {
        if (const Outcome out = port.install({.source = chosen, .roots = PortFolder(home)}); !out.ok) {
            return NotInstalled(out);
        }
    }
    if (const std::string changed = Difference(before, Contents(source)); !changed.empty()) {
        return "the player's folder: " + changed;
    }
    const std::string base = InstalledProblem(PortFolder(home), Base(), GameFiles(Base()));
    return base.empty() ? InstalledProblem(PortFolder(home), Updated(), Merged(GameFiles(Base()), UpdateFiles())) : base;
}

std::string LateLinkNotFollowed(const Port& port) {
    const Home home("late-link");
    const GameRoots roots = PortFolder(home);
    const fs::path moved = home.area.path / "elsewhere" / "prepared";
    fs::create_directories(moved.parent_path());
    const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = roots,
                                      .phase = [&](std::string_view phase) {
                                          if (phase == kFinishing) {
                                              Move(roots.prepared, moved);
                                              LinkFolder(roots.prepared, moved);
                                          }
                                      }});
    return NotRefused(out, "unsafe-destination destination-became-link");
}

std::string OwnPreparedFolderInstalls(const Port& port) {
    const Home home("own-prepared");
    const GameRoots roots = PortFolder(home);
    const Files files = GameFiles(Base());
    for (const fs::path& chosen : {NewPackage(home, files), BuildPaths(roots, Base()).app0}) {
        if (const Outcome out = port.install({.source = chosen, .roots = roots, .reinstall = true}); !out.ok) {
            return NotInstalled(out);
        }
    }
    return InstalledProblem(roots, Base(), files);
}

std::string TemporaryFolderIsNamed(const Port& port) {
    const Home home("temporary-source");
    const fs::path stage = Beside(BuildPaths(PortFolder(home), Base()).app0, ".install-temp");
    WriteFolder(stage, GameFiles(Base()));
    const Outcome out = port.install({.source = stage, .roots = PortFolder(home)});
    return out.title == "This is a temporary folder of the port" ? "" : "the player reads \"" + out.title + "\"";
}

std::string LogNamesTheReason(const Port& port) {
    const Home home("reason");
    fs::create_directories(PortFolder(home).prepared);
    const Outcome out = port.install({.source = home.logical / "AlienationPC", .roots = PortFolder(home)});
    const std::string line = out.trace.empty() ? "nothing" : out.trace.front();
    return line.find("reason source-overlaps-game") != std::string::npos ? "" : "the log says: " + line;
}

std::string UnreadableSourceIsNamed(const Port& port) {
    const Home home("unreadable-source");
    const fs::path package = NewPackage(home, GameFiles(Base()));
    const Denied denied(package, Right::kRead);
    return NotRefused(port.install({.source = package, .roots = PortFolder(home)}), "source-denied source-unreadable");
}

std::string LinkedSourceRefused(const Port& port) {
    const Home home("linked-source");
    WriteFolder(home.physical / "Downloads" / "CUSA00062", GameFiles(Base()));
    LinkFolder(home.physical / "Downloads" / "game", home.physical / "Downloads" / "CUSA00062");
    const Outcome out = port.install({.source = home.physical / "Downloads" / "game", .roots = PortFolder(home)});
    return NotRefused(out, "source-link source-is-link");
}

// RecompLauncher's setup step as --aln-prepare runs it; empty when it succeeds, else what it printed.
std::string Setup(const Home& home, const PrepareRequest& request, const DataPlace& data) {
    if (data.root.empty()) {
        return "setup: " + data.error;
    }
    const fs::path log = home.area.path / "setup.txt";
    std::FILE* out = std::fopen(Utf8(log).c_str(), "wb");
    if (!out) {
        return "setup: no output file";
    }
    const int code = RunPrepare(request, DefaultGameRoots(data.root), [] { return false; }, out, Builds());
    std::fclose(out);
    return code == kPrepareOk ? std::string() : "setup: " + Read(log);
}

std::string LinkedRecompSetupInstalls(const Port& port) {
    const Home home("recomp-setup");
    const fs::path drive = home.area.path / "drive", own = PathFromUtf8("J\xC3\xB6gos de PS4") / "alienation data";
    const fs::path program = home.area.path / "RecompLauncher" / "alienation", downloads = home.logical / "Downloads";
    fs::create_directories(drive / own);
    fs::create_directories(program);
    LinkFolder(home.physical / "Game drive", drive);
    Write(drive / own / "user" / "saves" / "slot1.sav", "progress");
    NewPackage(home, GameFiles(Base()));
    NewPackage(home, UpdateFiles(), "Update.pkg");
    const PrepareRequest packages{downloads / "Alienation.pkg", downloads / "Update.pkg"};
    const fs::path given = home.logical / "Game drive" / own;
    if (std::string problem = Setup(home, packages, port.recomp_data(given, program)); !problem.empty()) {
        return problem;
    }
    const GameRoots roots = DefaultGameRoots(drive / own);
    const Files updated = Merged(GameFiles(Base()), UpdateFiles());
    for (const std::string& problem : {InstalledProblem(roots, Base(), GameFiles(Base())), InstalledProblem(roots, Updated(), updated)}) {
        if (!problem.empty()) {
            return problem;
        }
    }
    // RecompLauncher sets up again at every start.
    if (std::string problem = Setup(home, packages, port.recomp_data(given, program)); !problem.empty()) {
        return problem;
    }
    if (!Read(home.area.path / "setup.txt").ends_with("progress 1.00 Already installed\n")) {
        return "installed again: " + Read(home.area.path / "setup.txt");
    }
    // The data folder given as a link itself, with the Korean game.
    fs::create_directories(drive / "second");
    LinkFolder(home.area.path / "data link", drive / "second");
    WriteFolder(home.physical / "Downloads" / "CUSA04430", GameFiles(Korean()));
    const DataPlace second = port.recomp_data(home.area.path / "data link", program);
    if (std::string problem = Setup(home, {downloads / "CUSA04430", {}}, second); !problem.empty()) {
        return problem;
    }
    if (std::string problem = InstalledProblem(DefaultGameRoots(drive / "second"), Korean(), GameFiles(Korean())); !problem.empty()) {
        return problem;
    }
    if (Read(drive / own / "user" / "saves" / "slot1.sav") != "progress") {
        return "the save changed";
    }
    return Contents(program).empty() ? "" : "the program's folder was written";
}

std::string RecompKeepsProgramFolder(const Port& port) {
    const Home home("recomp-program");
    const fs::path program = home.physical / "RecompLauncher" / "alienation", alias = home.area.path / "alias";
    fs::create_directories(program);
    LinkFolder(alias, program);
    for (const fs::path& data : {program, program.parent_path(), home.logical / "RecompLauncher" / "alienation", alias}) {
        const DataPlace found = port.recomp_data(data, program);
        if (!found.root.empty() || found.error.find("program's folder") == std::string::npos) {
            return "accepted " + Utf8(data.lexically_relative(home.area.path));
        }
    }
    return {};
}

// The marker as versions up to 0.3.0 wrote it: it does not say which files the installer laid out.
void ForgetFiles(const fs::path& game, const GameBuild& build) {
    Write(game / kPreparedMarker, "{\"version\": \"" + std::string(build.version) + "\", \"scope\": \"full\"}");
}

std::string Reinstall(const Port& port, const Home& home, const fs::path& kept, std::string_view expected) {
    const Snapshot before = Contents(kept);
    const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base(), "new"), "new.pkg"), .roots = PortFolder(home), .reinstall = true});
    const std::string problem = NotRefused(out, expected);
    return problem.empty() ? Difference(before, Contents(kept)) : problem;
}

std::string PlayersFileInGameStays(const Port& port) {
    const Home home("file-in-game");
    if (const Outcome old = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home)}); !old.ok) {
        return NotInstalled(old);
    }
    const fs::path game = BuildPaths(PortFolder(home), Base()).app0;
    Write(game / ".directory", "view settings of a file manager");
    Write(game / "mods" / "mine.txt", "mine");
    return Reinstall(port, home, home.physical / "AlienationPC", "foreign-files destination-foreign-files");
}

std::string LinkInGameNotFollowed(const Port& port) {
    const Home home("link-in-game");
    if (const Outcome old = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home)}); !old.ok) {
        return NotInstalled(old);
    }
    const fs::path game = BuildPaths(PortFolder(home), Base()).app0;
    ForgetFiles(game, Base());
    Write(home.area.path / "elsewhere" / "mine.txt", "mine");
    LinkFolder(game / "extra", home.area.path / "elsewhere");
    return Reinstall(port, home, home.area.path / "elsewhere", "foreign-files destination-foreign-files");
}

std::string LinkInStagingNotFollowed(const Port& port) {
    const Home home("link-in-staging");
    const fs::path stage = Beside(BuildPaths(PortFolder(home), Base()).app0, ".install-temp"), elsewhere = home.area.path / "elsewhere";
    Write(elsewhere / "mine.txt", "mine");
    Write(stage / "data" / "half.bin", "half");
    LinkFolder(stage / "data" / "extra", elsewhere);
    const Snapshot before = Contents(elsewhere);
    port.finish_interrupted(PortFolder(home));
    const std::string changed = Difference(before, Contents(elsewhere));
    return !changed.empty() ? changed : fs::exists(stage) ? "the temporary folder is left" : "";
}

std::string LateFilesStay(const Port& port) {
    const Home home("late-files");
    const fs::path game = BuildPaths(PortFolder(home), Base()).app0;
    const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home),
                                      .phase = [&](std::string_view phase) {
                                          if (phase == kFinishing) {
                                              Write(game / "notes.txt", "mine");
                                          }
                                      }});
    const std::string problem = NotRefused(out, "foreign-files destination-foreign-files");
    return !problem.empty() ? problem : Read(game / "notes.txt") == "mine" ? "" : "the player's file is gone";
}

// An installation as versions up to 0.3.0 left it: the marker does not say which files the installer laid out.
void InstallAs022(const GameRoots& roots, const GameBuild& build, const Files& files) {
    const GamePaths paths = BuildPaths(roots, build);
    WriteFolder(paths.app0, files);
    Write(paths.app0 / kPreparedMarker,
          std::string("{\n  \"layers\": [\n    \"/var/home/player/Downloads/Alienation.pkg\"\n  ],\n  \"description\": \"") +
              build.title_id + " " + build.version + "\",\n  \"link\": 0,\n  \"copy\": 12,\n  \"replaced\": 0,\n  \"version\": \"" +
              build.version + "\",\n  \"scope\": \"full\"\n}");
    if (const std::string problem = BuildBootImage(paths.app0, paths.image_dir); !problem.empty()) {
        Broken(problem, paths.image_dir);
    }
}

// What a player leaves in an installed game: files of their own, one of the game's changed, and one replaced by another of
// its size.
Files PlayersFiles(const Files& game) {
    std::string stream = game.at("stream.dat");
    stream.back() = '!';
    return {{"mods/mine.txt", "mine"}, {"data/levels/My level.bin", "my level"}, {"data/readme.txt", "my notes"}, {"stream.dat", stream}};
}

void PutLater(const fs::path& dir, const Files& files) {
    WriteFolder(dir, files);
    for (const auto& [name, data] : files) {
        fs::last_write_time(dir / PathFromUtf8(name), fs::file_time_type::clock::now() + std::chrono::hours(1));
    }
}

std::string KeptProblem(const std::vector<fs::path>& kept, const Files& files) {
    return kept.size() == 1 ? Difference(Expected(files), Contents(kept.front())) : "kept in " + std::to_string(kept.size()) + " folders";
}

Outcome InstallNew(const Port& port, const Home& home) {
    return port.install({.source = NewPackage(home, GameFiles(Base(), "new"), "new.pkg"), .roots = PortFolder(home), .reinstall = true});
}

// The new game is in place and exactly `mine` is kept of the one it replaced.
std::string ReplacedKeeping(const Port& port, const Home& home, const Files& mine) {
    const Outcome out = InstallNew(port, home);
    if (!out.ok) {
        return NotInstalled(out);
    }
    const std::string problem = InstalledProblem(PortFolder(home), Base(), GameFiles(Base(), "new"));
    return problem.empty() ? KeptProblem(out.kept, mine) : problem;
}

std::string OldGameKeepsPlayersFiles(const Port& port) {
    const Home home("old-game");
    const Files game = GameFiles(Base(), "old"), mine = PlayersFiles(game);
    const fs::path app0 = BuildPaths(PortFolder(home), Base()).app0;
    InstallAs022(PortFolder(home), Base(), game);
    PutLater(app0, mine);
    return ReplacedKeeping(port, home, mine);
}

std::string PlayerIsToldWhereFilesAre(const Port& port) {
    const Home home("kept-told");
    const fs::path app0 = BuildPaths(PortFolder(home), Base()).app0;
    InstallAs022(PortFolder(home), Base(), GameFiles(Base(), "old"));
    Write(app0 / "notes.txt", "mine");
    const Outcome out = InstallNew(port, home);
    return !out.ok ? NotInstalled(out) : out.text.find(Utf8(Beside(app0, ".kept-files"))) != std::string::npos ? "" : "the player reads \"" + out.text + "\"";
}

std::string OldGameIsRecognized(const Port& port) {
    const Home home("old-game-only");
    InstallAs022(PortFolder(home), Base(), GameFiles(Base(), "old"));
    const Outcome out = InstallNew(port, home);
    return !out.ok ? NotInstalled(out) : out.kept.empty() ? "" : "taken for the player's: " + Contents(out.kept.front()).begin()->first;
}

std::string SwitchedOldGameKeepsChangedFile(const Port& port) {
    const Home home("switched");
    const GamePaths paths = BuildPaths(PortFolder(home), Base());
    const Files game = GameFiles(Base(), "old");
    InstallAs022(PortFolder(home), Base(), game);
    const auto now = fs::file_time_type::clock::now();
    for (const auto& [name, data] : game) {
        fs::last_write_time(paths.app0 / PathFromUtf8(name), now - std::chrono::hours(2));
    }
    fs::last_write_time(paths.image_dir / "boot.bin", now - std::chrono::hours(2));
    const Files mine = {{"stream.dat", PlayersFiles(game).at("stream.dat")}};
    WriteFolder(paths.app0, mine);
    fs::last_write_time(paths.app0 / "stream.dat", now - std::chrono::hours(1));
    fs::last_write_time(paths.app0 / kPreparedMarker, now);
    return ReplacedKeeping(port, home, mine);
}

std::string ChangedGameFilesKept(const Port& port) {
    const Home home("changed-files");
    const Files game = GameFiles(Base(), "old");
    if (const Outcome old = port.install({.source = NewPackage(home, game), .roots = PortFolder(home)}); !old.ok) {
        return NotInstalled(old);
    }
    Files mine = PlayersFiles(game);
    mine.erase("mods/mine.txt");
    mine.erase("data/levels/My level.bin");
    PutLater(BuildPaths(PortFolder(home), Base()).app0, mine);
    return ReplacedKeeping(port, home, mine);
}

// The marker's list with more entries, and with a checksum that fits them when it is `sealed`.
std::string WithEntries(std::string marker, const std::string& more, bool sealed) {
    constexpr std::string_view kBegin = "\"files\": [", kEnd = "\n  ],\n  \"files_sha256\": \"";
    const size_t begin = marker.find(kBegin), end = marker.rfind(kEnd);
    if (begin == std::string::npos || end == std::string::npos) {
        throw std::runtime_error("fixture: the marker has no list");
    }
    const std::string entries = marker.substr(begin + kBegin.size(), end - begin - kBegin.size()) + more;
    if (sealed) {
        marker.replace(end + kEnd.size(), 64, Sha256(entries));
    }
    return marker.replace(begin + kBegin.size(), end - begin - kBegin.size(), entries);
}

std::string DamagedListAuthorizesNothing(const Port& port) {
    for (const std::string_view damage : {"cut short", "an entry added", "a name outside", "a name twice"}) {
        const Home home("damaged-list");
        if (const Outcome old = port.install({.source = NewPackage(home, GameFiles(Base(), "old")), .roots = PortFolder(home)}); !old.ok) {
            return NotInstalled(old);
        }
        const fs::path app0 = BuildPaths(PortFolder(home), Base()).app0;
        Write(app0 / "mods" / "mine.txt", "mine");
        const std::string listed = ",\n    [\"mods/mine.txt\", 4, " + std::to_string(StampOf(app0 / "mods" / "mine.txt")->time) + "]";
        const std::string marker = Read(app0 / kPreparedMarker);
        Write(app0 / kPreparedMarker, damage == "cut short"        ? marker.substr(0, marker.size() / 2)
                                      : damage == "an entry added" ? WithEntries(marker, listed, false)
                                      : damage == "a name outside" ? WithEntries(marker, listed + ",\n    [\"../mine.txt\", 4, 0]", true)
                                                                   : WithEntries(marker, listed + listed, true));
        if (const std::string problem = ReplacedKeeping(port, home, {{"mods/mine.txt", "mine"}}); !problem.empty()) {
            return std::string(damage) + ": " + problem;
        }
    }
    return {};
}

std::string OldUpdateRemovedKeepingFiles(const Port& port) {
    const Home home("old-update");
    const GameRoots roots = PortFolder(home);
    const Files base = GameFiles(Base()), updated = Merged(base, UpdateFiles()), mine = PlayersFiles(updated);
    InstallAs022(roots, Base(), base);
    InstallAs022(roots, Updated(), updated);
    PutLater(BuildPaths(roots, Updated()).app0, mine);
    const Removal removed = port.remove_update(roots, Updated());
    if (!removed.ok || fs::exists(BuildPaths(roots, Updated()).app0)) {
        return "not removed: " + removed.detail;
    }
    const std::string problem = InstalledProblem(roots, Base(), base);
    return problem.empty() ? KeptProblem(removed.kept, mine) : problem;
}

std::string UpdateWithFilesSaysSo(const Port& port) {
    const Home home("update-with-files");
    const GameRoots roots = PortFolder(home);
    const fs::path app0 = BuildPaths(roots, Updated()).app0;
    for (const auto& [files, name] : {std::pair{GameFiles(Base()), "base.pkg"}, std::pair{UpdateFiles(), "update.pkg"}}) {
        if (const Outcome out = port.install({.source = NewPackage(home, files, name), .roots = roots}); !out.ok) {
            return NotInstalled(out);
        }
    }
    Write(app0 / "mods" / "mine.txt", "mine");
    const Snapshot before = Contents(roots.prepared.parent_path());
    const Removal refused = port.remove_updates(roots, Updated().title_id);
    if (refused.ok) {
        return "removed although it holds the player's files";
    }
    if (const std::string changed = Difference(before, Contents(roots.prepared.parent_path())); !changed.empty()) {
        return "refused, yet changed: " + changed;
    }
    if (refused.text.find("files the port did not install") == std::string::npos) {
        return "the player reads \"" + refused.text + "\"";
    }
    if (refused.detail.find("mods") == std::string::npos) {
        return "the log does not name the file: " + refused.detail;
    }
    RemoveTree(app0 / "mods");
    const Removal removed = port.remove_updates(roots, Updated().title_id);
    if (!removed.ok || !removed.kept.empty() || fs::exists(app0)) {
        return "not removed without the file: " + removed.detail;
    }
    return removed.text == "Installed updates removed" ? InstalledProblem(roots, Base(), GameFiles(Base())) : "the player reads \"" + removed.text + "\"";
}

// The states of an interrupted swap: the new game moved in from another folder, `renames` steps done.
struct Swapped {
    Swapped(const Port& port, const Home& home) : game(BuildPaths(PortFolder(home), Base())) {
        const GameRoots second = DefaultGameRoots(home.physical / "Second");
        if (const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base(), "new"), "new.pkg"), .roots = second}); !out.ok) {
            Broken(out.Seen(), second.prepared);
        }
        const GamePaths next = BuildPaths(second, Base());
        Move(game.app0, Beside(game.app0, ".install-backup"));
        Move(next.app0, game.app0);
        Move(next.image_dir, Beside(game.image_dir, ".install-temp"));
    }
    void Finish() const {
        Move(game.image_dir, Beside(game.image_dir, ".install-backup"));
        Move(Beside(game.image_dir, ".install-temp"), game.image_dir);
    }
    const GamePaths game;
};

std::string StartKeepsFilesOfBackup(const Port& port) {
    const Home home("backup-with-files");
    const Files game = GameFiles(Base(), "old"), mine = PlayersFiles(game);
    InstallAs022(PortFolder(home), Base(), game);
    PutLater(BuildPaths(PortFolder(home), Base()).app0, mine);
    Swapped(port, home).Finish();
    const std::vector<fs::path> kept = port.finish_keeping(PortFolder(home));
    const std::string problem = InstalledProblem(PortFolder(home), Base(), GameFiles(Base(), "new"));
    return problem.empty() ? KeptProblem(kept, mine) : problem;
}

std::string StartKeepsFilesOfUndoneGame(const Port& port) {
    const Home home("undone-with-files");
    InstallAs022(PortFolder(home), Base(), GameFiles(Base(), "old"));
    const Swapped swapped(port, home);
    Write(swapped.game.app0 / "mods" / "mine.txt", "mine");
    const std::vector<fs::path> kept = port.finish_keeping(PortFolder(home));
    const std::string problem = InstalledProblem(PortFolder(home), Base(), GameFiles(Base(), "old"));
    return problem.empty() ? KeptProblem(kept, {{"mods/mine.txt", "mine"}}) : problem;
}

std::string UpdateLeavesPlayersFilesInBase(const Port& port) {
    const Home home("base-with-files");
    const GameRoots roots = PortFolder(home);
    const Files base = GameFiles(Base());
    InstallAs022(roots, Base(), base);
    Write(BuildPaths(roots, Base()).app0 / "mods" / "mine.txt", "mine");
    const Snapshot before = Contents(BuildPaths(roots, Base()).app0);
    if (const Outcome out = port.install({.source = NewPackage(home, UpdateFiles(), "update.pkg"), .roots = roots}); !out.ok) {
        return NotInstalled(out);
    }
    const std::string changed = Difference(before, Contents(BuildPaths(roots, Base()).app0));
    return changed.empty() ? InstalledProblem(roots, Updated(), Merged(base, UpdateFiles())) : "the base: " + changed;
}

std::string RepairListsOnlyTheGame(const Port& port) {
    const Home home("repair");
    const GameRoots roots = PortFolder(home);
    const fs::path app0 = BuildPaths(roots, Base()).app0;
    InstallAs022(roots, Base(), GameFiles(Base()));
    Write(app0 / "mods" / "mine.txt", "mine");
    const Outcome out = port.install({.source = app0, .roots = roots, .reinstall = true});
    if (!out.ok) {
        return NotInstalled(out);
    }
    const std::string problem = InstalledProblem(roots, Base(), GameFiles(Base()));
    return problem.empty() ? KeptProblem(out.kept, {{"mods/mine.txt", "mine"}}) : problem;
}

std::string UnwrittenMarkerStops(const Port& port) {
    const Home home("unwritten-marker");
    const fs::path marker = Beside(BuildPaths(PortFolder(home), Base()).app0, ".install-temp") / kPreparedMarker;
    const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home), .progress = [&](uint64_t done, uint64_t) {
                                          if (done > 0) {
                                              Write(marker / "in the way", "x");
                                          }
                                          return true;
                                      }});
    const std::string problem = NotRefused(out, "write-failed");
    return !problem.empty() ? problem : fs::exists(BuildPaths(PortFolder(home), Base()).app0) ? "a game without a marker is in place" : "";
}

const DlcProfile& SomeAddon() {
    return *std::find_if(DlcCatalog().begin(), DlcCatalog().end(), [](const DlcProfile& profile) { return !profile.bundle; });
}

fs::path AddonFolder(const Home& home) {
    return PortFolder(home).prepared.parent_path() / "addcont" / kDlcTitleId / SomeAddon().label;
}

std::string AddonProblem(const Port& port, const Home& home) {
    const std::string sfo = PackageSfo(kDlcTitleId, SomeAddon().content_id, "ac", "01.00", "01.00");
    const Outcome out = port.install_addon(NewPackage(home, {{"sce_sys/param.sfo", sfo}, {"data/extra.bin", "add-on"}}, "addon.pkg"), PortFolder(home));
    return out.ok && fs::exists(AddonFolder(home) / "data" / "extra.bin") ? "" : "add-on " + NotInstalled(out);
}

std::string AddonRemovedKeepingFiles(const Port& port) {
    const Home home("addon-with-files");
    if (const std::string problem = AddonProblem(port, home); !problem.empty()) {
        return problem;
    }
    const Files mine = {{"mine.txt", "mine"}, {"data/extra.bin", "changed by the player"}};
    PutLater(AddonFolder(home), mine);
    const Removal removed = port.remove_addon(PortFolder(home), SomeAddon().label);
    return !removed.ok || fs::exists(AddonFolder(home)) ? "not removed: " + removed.detail : KeptProblem(removed.kept, mine);
}

std::string AddonWithLinkRefused(const Port& port) {
    const Home home("addon-with-link");
    if (const std::string problem = AddonProblem(port, home); !problem.empty()) {
        return problem;
    }
    const fs::path elsewhere = home.area.path / "elsewhere";
    Write(elsewhere / "mine.txt", "mine");
    LinkFolder(AddonFolder(home) / "extra", elsewhere);
    const Removal removed = port.remove_addon(PortFolder(home), SomeAddon().label);
    return Read(elsewhere / "mine.txt") != "mine" ? "mine.txt is gone" : removed.ok ? "removed" : IsLink(AddonFolder(home) / "extra") ? "" : "moved";
}

std::string LinkInAddonStagingNotFollowed(const Port& port) {
    const Home home("addon-staging");
    const fs::path stage = AddonFolder(home).parent_path() / ".install-TEST-1", elsewhere = home.area.path / "elsewhere";
    Write(elsewhere / "mine.txt", "mine");
    Write(stage / "data" / "half.bin", "half");
    LinkFolder(stage / "data" / "extra", elsewhere);
    port.clean_addon_staging(stage);
    return Read(elsewhere / "mine.txt") != "mine" ? "mine.txt is gone" : fs::exists(stage) ? "the temporary folder is left" : "";
}

#ifdef _WIN32
// A junction stands in for the root of a share: its own name and, on disk, a folder the game's holds.
struct FakeShare {
    FakeShare(const Port& told, const fs::path& share_root) : port(told), root(share_root) { Answer(root); }
    ~FakeShare() { Answer({}); }
    void Answer(const fs::path& answer) const {
        port.tell_share_by([root = root, answer](const fs::path& path) {
            return Utf8(path).starts_with(Utf8(root)) ? answer : fs::path();
        });
    }
    const Port& port;
    const fs::path root;
};

std::string ShareOfTheGameIsFound(const Port& port) {
    const Home home("share");
    const fs::path game = home.physical / "game", other = home.physical / "other", share = home.area.path / "share";
    fs::create_directories(game / "data" / "packages");
    fs::create_directories(other / "data");
    LinkFolder(share, game / "data" / "packages");
    const FakeShare fake(port, share);
    return port.holds(other, share / "Alienation.pkg")  ? "a share of another folder is mixed up"
           : port.holds(game, share / "Alienation.pkg") ? ""
                                                        : "the share is taken for another folder";
}

std::string UnknownShareIsNotTrusted(const Port& port) {
    const Home home("unknown-share");
    const fs::path game = home.physical / "game", share = home.area.path / "share";
    fs::create_directories(game / "data");
    const FakeShare fake(port, share);
    return port.holds(home.physical / "not installed yet", share / "Alienation.pkg") ? "a new installation from a share is refused"
           : port.holds(game, share / "Alienation.pkg")                             ? ""
                                                                                   : "a share nobody can tell apart is trusted";
}
#endif

#ifndef _WIN32
// Below a folder whose name the mount list has to escape.
std::string PackageInGameBehindMountStays(const Port& port) {
    const Home home("package-in-game");
    const GameRoots roots = DefaultGameRoots(home.physical / PathFromUtf8("Alienation PC \xC3\xA9"));
    if (const Outcome old = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = roots}); !old.ok) {
        return NotInstalled(old);
    }
    const fs::path game = BuildPaths(roots, Base()).app0, media = home.area.path / "media" / "packages";
    ForgetFiles(game, Base());
    WritePackage(game / "my packages" / "Alienation.pkg", GameFiles(Base(), "new"));
    const Mount again(game / "my packages", media);
    const Snapshot before = Contents(media);
    const Outcome out = port.install({.source = media / "Alienation.pkg", .roots = roots, .reinstall = true});
    const std::string problem = NotRefused(out, kOverlap);
    return problem.empty() ? Difference(before, Contents(media)) : problem;
}

std::string PortInSourceBehindMountRefused(const Port& port) {
    const Home home("port-in-source");
    const fs::path source = home.physical / "Downloads" / "CUSA00062", data = home.area.path / "data";
    WriteFolder(source, GameFiles(Base()));
    fs::create_directories(source / "port");
    const Mount again(source / "port", data);
    const Snapshot before = Contents(source);
    const Outcome out = port.install({.source = source, .roots = DefaultGameRoots(data)});
    const std::string problem = NotRefused(out, kOverlap);
    return problem.empty() ? Difference(before, Contents(source)) : problem;
}

// The games' folder exists, as after any installation: only then are the two compared on disk.
std::string MountedNeighbourInstalls(const Port& port) {
    for (const char* suffix : {"-packages", "2", " Backup"}) {
        const Home home("mounted-neighbour");
        const GameRoots roots = PortFolder(home);
        const fs::path packages = Beside(roots.prepared, suffix), media = home.area.path / "media" / "packages";
        fs::create_directories(roots.prepared);
        WritePackage(packages / "Alienation.pkg", GameFiles(Base()));
        const Mount again(packages, media);
        const Outcome out = port.install({.source = media / "Alienation.pkg", .roots = roots});
        const std::string problem = out.ok ? InstalledProblem(roots, Base(), GameFiles(Base())) : NotInstalled(out);
        if (!problem.empty()) {
            return Utf8(packages.filename()) + ": " + problem;
        }
    }
    return "";
}

std::string SimilarNamesToldApart(const Port& port) {
    const Home home("similar-names");
    const fs::path data = home.physical / "data", media = home.area.path / "media", list = home.area.path / "mountinfo";
    const auto mixed_up = [&](const fs::path& game, const fs::path& neighbour, const char* how) -> std::string {
        for (const fs::path& name : {data / neighbour, home.logical / "data" / neighbour, media / "neighbour"}) {
            if (port.holds(data / game, name / "Alienation.pkg") || port.holds(name, data / game)) {
                return Utf8(neighbour) + " is taken for " + Utf8(game) + how;
            }
        }
        return port.holds(data / game, media / "inside" / "Alienation.pkg") ? "" : "a folder of " + Utf8(game) + " is taken for another" + how;
    };
    const std::tuple<const char*, const char*, const char*> names[] = {
        {"game", "game-packages", "game-packages"}, {"game", "game2", "game2"}, {"Alienation", "Alienation Backup", "Alienation\\040Backup"}};
    for (const auto& [game, neighbour, listed] : names) {
        fs::create_directories(data / game / "packages");
        fs::create_directories(data / neighbour);
        {
            const Mount outside(data / neighbour, media / "neighbour"), inside(data / game / "packages", media / "inside");
            if (const std::string problem = mixed_up(game, neighbour, " behind a bind mount"); !problem.empty()) {
                return problem;
            }
        }
        const std::string disk = " rw - ext4 /dev/sdb1 rw\n";
        Write(list, "1 0 8:1 / / rw - ext4 /dev/sda1 rw\n2 1 8:2 /@data " + Utf8(data) + disk + "3 1 8:2 /@data/" + listed + " " +
                        Utf8(media / "neighbour") + disk + "4 1 8:2 /@data/" + game + "/packages " + Utf8(media / "inside") + disk);
        port.read_mounts_from(list);
        const std::string problem = mixed_up(game, neighbour, " in a list of mounts");
        port.read_mounts_from("/proc/self/mountinfo");
        if (!problem.empty()) {
            return problem;
        }
    }
    return "";
}

std::string MountInGameLeftAlone(const Port& port) {
    const Home home("mount-in-game");
    if (const Outcome old = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home)}); !old.ok) {
        return NotInstalled(old);
    }
    const fs::path game = BuildPaths(PortFolder(home), Base()).app0, photos = home.area.path / "photos";
    ForgetFiles(game, Base());
    Write(photos / "mine.txt", "mine");
    Mount mounted(photos, game / "photos");
    const std::string problem = Reinstall(port, home, photos, "mounted-folder destination-holds-mount");
    if (const fs::path moved = Beside(game, ".kept-files") / "photos"; fs::exists(moved)) {
        mounted.MovedTo(moved);
    }
    return problem;
}

std::string MountInAddonLeftAlone(const Port& port) {
    const Home home("addon-with-mount");
    if (const std::string problem = AddonProblem(port, home); !problem.empty()) {
        return problem;
    }
    const fs::path photos = home.area.path / "photos";
    Write(photos / "mine.txt", "mine");
    Mount mounted(photos, AddonFolder(home) / "photos");
    const Removal removed = port.remove_addon(PortFolder(home), SomeAddon().label);
    if (Read(photos / "mine.txt") != "mine") {
        return "mine.txt is gone";
    }
    if (fs::exists(AddonFolder(home) / "photos" / "mine.txt")) {
        return removed.ok ? "removed" : "";
    }
    for (const fs::directory_entry& entry : fs::directory_iterator(AddonFolder(home).parent_path())) {
        mounted.MovedTo(entry.path() / "photos");
    }
    return "the add-on's folder was moved";
}

std::string MountInAddonStagingLeftAlone(const Port& port) {
    const Home home("addon-staging-mount");
    const fs::path stage = AddonFolder(home).parent_path() / ".install-TEST-1", photos = home.area.path / "photos";
    Write(photos / "mine.txt", "mine");
    Write(stage / "half.bin", "half");
    const Mount mounted(photos, stage / "photos");
    port.clean_addon_staging(stage);
    return Read(photos / "mine.txt") == "mine" ? "" : "mine.txt is gone";
}

// Neither the next start nor another installation empties a game that could not be cleared.
std::string FailedCleanupKeepsPlayersFiles(const Port& port) {
    const Home home("cleanup-fails");
    const GameRoots roots = PortFolder(home);
    InstallAs022(roots, Base(), GameFiles(Base(), "old"));
    const Swapped swapped(port, home);
    const fs::path stage = Beside(swapped.game.app0, ".install-temp");
    Write(swapped.game.app0 / "mods" / "mine.txt", "mine");
    fs::permissions(swapped.game.app0 / "data", fs::perms::owner_read | fs::perms::owner_exec);
    const bool cleared = port.finish_interrupted(roots);
    if (cleared || Read(stage / "mods" / "mine.txt") != "mine") {
        return cleared ? "cleared a folder that cannot be written" : "the start left no mine.txt";
    }
    const Outcome out = InstallNew(port, home);
    if (const std::string problem = NotRefused(out, "interrupted-install interrupted-install-left-files"); !problem.empty()) {
        return problem;
    }
    fs::permissions(stage / "data", fs::perms::owner_all);
    const std::string problem = KeptProblem(port.finish_keeping(roots), {{"mods/mine.txt", "mine"}});
    return problem.empty() ? InstalledProblem(roots, Base(), GameFiles(Base(), "old")) : problem;
}

std::string UnknownPlaceRefused(const Port& port) {
    const Home home("unknown-place");
    const fs::path list = home.area.path / "mountinfo";
    Write(list, "2 1 8:2 / /elsewhere rw - ext4 /dev/sdb1 rw\n");
    port.read_mounts_from(list);
    const Outcome out = port.install({.source = NewPackage(home, GameFiles(Base())), .roots = PortFolder(home)});
    port.read_mounts_from("/proc/self/mountinfo");
    return NotRefused(out, "mounted-folder destination-mounts-unknown");
}

// What TRG Launcher answers when the dialog program prints `picked`. The program is a script; no dialog opens.
std::string DialogAnswer(const Area& area, const std::string& picked, const char* program = "zenity", int exit_code = 0) {
    const fs::path bin = area.path / "bin";
    RemoveTree(bin);
    Write(bin / "picked", picked + "\n");
    Write(bin / program, "#!/bin/sh\n/bin/cat '" + Utf8(bin / "picked") + "'\nexit " + std::to_string(exit_code) + "\n");
    fs::permissions(bin / program, fs::perms::owner_all);
    const char* const path = std::getenv("PATH");
    const std::string before = path ? path : "";
    SetVariable("PATH", bin);
    const std::string answer = trg::BrowseForFile("Select", {});
    SetVariable("PATH", before);
    return answer;
}

std::string CutNameRefused(const Port& port) {
    const Home home("cut-name");
    const fs::path downloads = home.physical / "Downloads";
    Write(downloads / "Alienation", "another file");
    Write(downloads / "Alienation\n1.00.pkg", "the selected file");
    const std::string answer = DialogAnswer(home.area, Utf8(downloads / "Alienation\n1.00.pkg"));
    bool cut = false;
    const std::string accepted = port.accept(answer, cut);
    return !accepted.empty() ? "the installer gets: " + Read(accepted) : cut ? "" : "the player is told nothing";
}

std::string AppImageMountNotChosen(const Port& port) {
    const Area area("appimage-mount");
    const fs::path mount = area.path / "tmp" / ".mount_Aliena" / "usr" / "bin", apps = area.path / "Applications";
    fs::create_directories(mount);
    fs::create_directories(apps);
    const DataPlace data = FindData(port, {.program = mount, .appimage = apps / "AlienationPC.AppImage"});
    return data.root == apps ? "" : "the game goes to " + Utf8(data.root.lexically_relative(area.path));
}

std::string ReadOnlyAppImageUsesXdg(const Port& port) {
    const Area area("xdg");
    const fs::path apps = area.path / "Applications", xdg = area.path / "data home";
    fs::create_directories(apps);
    const Denied denied(apps, Right::kWrite);
    const DataPlace data = FindData(port, {.program = area.path / "mount", .appimage = apps / "AlienationPC.AppImage",
                                           .xdg = xdg, .home = area.path / "home"});
    return data.root == xdg / "AlienationPC" ? "" : "the game goes to " + Utf8(data.root.lexically_relative(area.path));
}

std::string BindMountedOverlapRefused(const Port& port) {
    const Home home("bind-mount");
    const fs::path folder = home.physical / "AlienationPC";
    WriteFolder(folder, GameFiles(Base()));
    fs::create_directories(PortFolder(home).prepared);
    const Mount again(folder, home.area.path / "games");
    return NotRefused(port.install({.source = home.area.path / "games", .roots = PortFolder(home)}), kOverlap);
}

std::string DotsAfterALinkFollowTheDisk(const Port& port) {
    const Home home("recomp-dots");
    const fs::path drive = home.area.path / "drive", program = home.area.path / "RecompLauncher";
    fs::create_directories(drive / "data");
    fs::create_directories(program);
    LinkFolder(home.physical / "Game drive", drive);
    NewPackage(home, GameFiles(Base()));
    // ".." after the link is the folder above the drive, not the one that holds the link.
    const DataPlace data = port.recomp_data(home.logical / "Game drive" / ".." / "drive" / "data", program);
    if (std::string problem = Setup(home, {home.logical / "Downloads" / "Alienation.pkg", {}}, data); !problem.empty()) {
        return problem;
    }
    return InstalledProblem(DefaultGameRoots(drive / "data"), Base(), GameFiles(Base()));
}

std::string FullDiskIsNamed(const Port& port) {
    const Area area("full-disk");
    const Mount disk(area.path / "disk", 8);
    const fs::path source = area.path / "disk" / "CUSA00062", data = area.path / "disk" / "AlienationPC";
    WriteFolder(source, GameFiles(Base()));
    const Outcome out = port.install({.source = source, .roots = DefaultGameRoots(data), .phase = [&](std::string_view phase) {
                                          if (phase == "Preparing the game...") {
                                              Write(area.path / "disk" / "films",
                                                    std::string(fs::space(source).available - 0x10000, 'f'));
                                          }
                                      }});
    return NotRefused(out, "no-space");
}
#endif

const Property kProperties[] = {
    {"a game behind a linked home folder installs", LinkedHomeInstalls},
    {"a data folder behind a linked home folder works", LinkedDataFolderWorks},
    {"RecompLauncher's setup installs behind linked folders", LinkedRecompSetupInstalls},
    {"RecompLauncher's data folder is never the program's", RecompKeepsProgramFolder},
    {"one folder on disk is one folder under every name", OneFolderUnderEveryName},
    {"an overlap hidden by a link is refused", HiddenOverlapRefused},
    {"a game folder that leads elsewhere is refused", RedirectedGameFolderRefused},
    {"a broken link above the game folder is named", UnresolvedDestinationNamed},
    {"a link in place of the staging folder is not followed", StagingLinkNotFollowed},
    {"a game folder with a link out of it is refused", LinkOutOfSourceRefused},
    {"somebody else's files are never replaced", ForeignFilesStay},
    {"an unreadable folder is neither empty nor foreign", UnreadableFolderIsNoGuess},
    {"a failed swap puts the earlier game back", FailedSwapPutsBack},
    {"the next start puts an interrupted swap back", InterruptedSwapPutBack},
    {"the player's files are only read", SourceOnlyRead},
    {"a folder replaced by a link during the copy is refused", LateLinkNotFollowed},
    {"the port's own prepared folder installs again", OwnPreparedFolderInstalls},
    {"a temporary folder is named as one", TemporaryFolderIsNamed},
    {"the log names the reason of a refusal", LogNamesTheReason},
    {"a source that may not be read is named", UnreadableSourceIsNamed},
    {"a source that is a link itself is refused", LinkedSourceRefused},
    {"a file the player keeps in the installed game stays", PlayersFileInGameStays},
    {"a link in the installed game is not followed", LinkInGameNotFollowed},
    {"a link in a temporary folder is not followed", LinkInStagingNotFollowed},
    {"files that appear before the swap stay", LateFilesStay},
    {"an old installation keeps the player's files when it is replaced", OldGameKeepsPlayersFiles},
    {"the player is told where their files are", PlayerIsToldWhereFilesAre},
    {"an old installation's own files are recognized", OldGameIsRecognized},
    {"a version switch does not hide a changed file", SwitchedOldGameKeepsChangedFile},
    {"files of the game the player changed are kept", ChangedGameFilesKept},
    {"a damaged list authorizes no removal", DamagedListAuthorizesNothing},
    {"an old update is removed without the player's files", OldUpdateRemovedKeepingFiles},
    {"an update that holds other files stays and says so", UpdateWithFilesSaysSo},
    {"the next start keeps the player's files of a backup", StartKeepsFilesOfBackup},
    {"the next start keeps the player's files of an undone game", StartKeepsFilesOfUndoneGame},
    {"an update does not take over the player's files of the base", UpdateLeavesPlayersFilesInBase},
    {"a repair does not list the player's files", RepairListsOnlyTheGame},
    {"a marker that cannot be written stops the installation", UnwrittenMarkerStops},
    {"an add-on is removed without the player's files", AddonRemovedKeepingFiles},
    {"an add-on with a link in it is refused", AddonWithLinkRefused},
    {"a link in an add-on's temporary folder is not followed", LinkInAddonStagingNotFollowed},
#ifdef _WIN32
    {"a share of a folder of the game is found", ShareOfTheGameIsFound},
    {"a share that cannot be identified is not trusted", UnknownShareIsNotTrusted},
#endif
#ifndef _WIN32
    {"an AppImage keeps the game outside its mount", AppImageMountNotChosen},
    {"an AppImage in a read-only folder uses XDG_DATA_HOME", ReadOnlyAppImageUsesXdg},
    {"an overlap behind a bind mount is refused", BindMountedOverlapRefused},
    {"a data folder named with .. after a link is the one on disk", DotsAfterALinkFollowTheDisk},
    {"a full disk is named", FullDiskIsNamed},
    {"a package in the game behind a bind mount is refused", PackageInGameBehindMountStays},
    {"a source that holds the port behind a bind mount is refused", PortInSourceBehindMountRefused},
    {"a neighbour of the games behind a bind mount installs", MountedNeighbourInstalls},
    {"folders with similar names are told apart behind every alias", SimilarNamesToldApart},
    {"a folder mounted in the installed game is left alone", MountInGameLeftAlone},
    {"a name the dialog cut short is refused", CutNameRefused},
    {"a folder mounted in an add-on is left alone", MountInAddonLeftAlone},
    {"a folder mounted in an add-on's temporary folder is left alone", MountInAddonStagingLeftAlone},
    {"a game folder on an unknown mount is refused", UnknownPlaceRefused},
    {"a cleanup that fails keeps the player's files", FailedCleanupKeepsPlayersFiles},
#endif
};

// ---- installations as a player makes them --------------------------------------------------------------------------------

struct Attempt {
    const char* scenario;
    const char* kind; // of the source
    const char* link; // where the path has one
    fs::path source;
    DataPlace data;
    const GameBuild* build = &Base();
    Files files = GameFiles(Base());
    std::string expected = "installed"; // or the refusal; "refused" for any
    bool reinstall = false;
    fs::path source_files{}; // what must not change; empty: the source folder, or the one the package is in
};

void ReportHead() {
    std::printf("REPORT Installations by the production installer. Games, packages, links and disks are synthetic; the file "
                "system calls are the platform's own.\n");
    std::printf("REPORT %-46s | %-7s | %-7s | %-17s | %-20s | %-45s | %-45s | %-7s | %-8s | %s\n", "scenario", "system", "source",
                "data folder", "link", "expected", "observed", "source", "earlier", "rollback");
}

void ReportRow(const Attempt& a, const std::string& seen, const char* source, const char* earlier, const char* rollback) {
    std::printf("REPORT %-46s | %-7s | %-7s | %-17s | %-20s | %-45s | %-45s | %-7s | %-8s | %s\n", a.scenario, kPlatform, a.kind,
                a.data.kind.c_str(), a.link, a.expected.c_str(), seen.c_str(), source, earlier, rollback);
}

void Save(const fs::path& data) {
    if (const fs::path saves = data / "user" / "saves"; !fs::exists(saves)) {
        Write(saves / "slot1.sav", "progress");
        Write(data / "user" / "settings.ini", "resolution=1080p");
    }
}

// Everything the player would notice: the game, the next start, their own files, the earlier game, saves and settings.
Outcome Try(const Attempt& a) {
    const CheckedInput input(a.scenario);
    const GameRoots roots = DefaultGameRoots(a.data.root);
    Save(a.data.root);
    const fs::path own = !a.source_files.empty() ? a.source_files : a.kind == std::string_view("PKG") ? a.source.parent_path() : a.source;
    const Snapshot own_before = Contents(own), data_before = Contents(a.data.root), saves = Contents(a.data.root / "user");
    std::error_code ec;
    const bool earlier = fs::exists(BuildPaths(roots, *a.build).app0 / kPreparedMarker, ec);
    const Outcome out = kPort.install({.source = a.source, .roots = roots, .reinstall = a.reinstall});

    CHECK_SEEN(out.ok ? a.expected == "installed" : a.expected == "refused" || a.expected == out.Name(), out.Seen());
    const std::string source_changed = Difference(own_before, Contents(own));
    CHECK_SEEN(source_changed.empty(), source_changed);
    CHECK_SEEN(Difference(saves, Contents(a.data.root / "user")).empty(), "saves or settings changed");
    std::string lost;
    if (out.ok) {
        lost = InstalledProblem(roots, *a.build, a.files);
        CHECK_SEEN(lost.empty(), lost);
        CHECK_SEEN(ResolvePaths({}, a.data.root).app0 == BuildPaths(roots, *a.build).app0, "the next start uses another game");
        CHECK(out.trace.empty());
    } else {
        lost = Difference(data_before, Contents(a.data.root));
        CHECK_SEEN(lost.empty(), lost);
        CHECK(!out.title.empty() && !out.text.empty() && out.trace.size() == 4);
    }
    ReportRow(a, out.Name(), source_changed.empty() ? "intact" : "CHANGED",
              !earlier ? "none" : !lost.empty() ? "LOST" : out.ok ? "replaced" : "intact", out.ok ? "-" : "nothing written");
    return out;
}

// The port as the player starts it in `folder`: an AppImage on Linux, the program itself on Windows.
DataPlace PortIn(const Area& area, const fs::path& folder, Start start = {}) {
    fs::create_directories(folder);
    if (kWindows) {
        start.program = folder;
    } else {
        start.program = area.path / "tmp" / ".mount_Aliena" / "usr" / "bin";
        fs::create_directories(start.program);
        start.appimage = folder / "AlienationPC-x86_64.AppImage";
    }
    return FindData(kPort, start);
}

// The port of a player whose home folder is a link. On Linux the AppImage lies where it may not write, so HOME decides.
DataPlace AtomicHome(const Home& home) {
#ifdef _WIN32
    return PortIn(home.area, home.logical / "AlienationPC");
#else
    fs::create_directories(home.area.path / "opt");
    const Denied denied(home.area.path / "opt", Right::kWrite);
    return PortIn(home.area, home.area.path / "opt", {.home = home.logical});
#endif
}

void TestScenarios() {
    const Files game = GameFiles(Base());
    const char* const beside = kWindows ? "executable folder" : "AppImage folder";
    {
        const Area area("scenario-a");
        WritePackage(area.path / "Downloads" / "Alienation.pkg", game);
        const DataPlace data = PortIn(area, area.path / "Apps" / "Alienation PC");
        CHECK_SEEN(data.kind == beside && data.root == area.path / "Apps" / "Alienation PC", data.kind);
        Try({"A new installation", "PKG", "none", area.path / "Downloads" / "Alienation.pkg", data});
    }
    {
        const Area area("scenario-b");
        const fs::path source = area.path / "Downloads" / PathFromUtf8("Aliena\xC3\xA7\xC3\xA3o [CUSA00062] (1.00)");
        WriteFolder(source, game);
        const Outcome out = Try({"B new installation", "folder", "none", source, PortIn(area, area.path / "Apps")});
        CHECK(out.files == game.size() && out.linked == game.size());
    }
    for (const bool package : {true, false}) {
        const Home home("scenario-c-d");
        const fs::path name = fs::path("Downloads") / (package ? "Alienation.pkg" : "CUSA00062");
        package ? WritePackage(home.physical / name, game) : WriteFolder(home.physical / name, game);
        const DataPlace data = AtomicHome(home);
        CHECK_SEEN(kWindows ? data.root == home.physical / "AlienationPC"
                            : data.kind == "HOME" && data.root == home.physical / ".local" / "share" / "AlienationPC",
                   data.kind);
        Try({package ? "C home folder is a link" : "D home folder is a link", package ? "PKG" : "folder", "above both",
             home.logical / name, data});
    }
    {
        const Home home("scenario-e");
        NewPackage(home, game);
        Try({"E source through the link", "PKG", "above the source", home.logical / "Downloads" / "Alienation.pkg",
             PortIn(home.area, home.physical / "AlienationPC")});
        Try({"E data folder through the link", "PKG", "above the data", home.physical / "Downloads" / "Alienation.pkg",
             PortIn(home.area, home.logical / "Second")});
    }
#ifndef _WIN32
    {
        const Home home("scenario-g");
        const fs::path apps = home.area.path / "opt" / "games", xdg = home.logical / "data home";
        Write(apps / "AlienationPC-x86_64.AppImage", "image");
        NewPackage(home, game);
        const Denied denied(apps, Right::kWrite);
        const DataPlace data = PortIn(home.area, apps, {.xdg = xdg, .home = home.area.path / "unused"});
        CHECK_SEEN(data.kind == "XDG_DATA_HOME" && data.root == home.physical / "data home" / "AlienationPC", data.kind);
        const Snapshot image = Contents(apps), mount = Contents(home.area.path / "tmp");
        Try({"G AppImage in a read-only folder", "PKG", "above both", home.logical / "Downloads" / "Alienation.pkg", data});
        CHECK(Difference(image, Contents(apps)).empty() && Difference(mount, Contents(home.area.path / "tmp")).empty());
        CHECK(!fs::exists(home.area.path / "unused"));
    }
#else
    std::printf("skipped G AppImage in a read-only folder: Linux only\n");
#endif
    {
        const Home home("scenario-h");
        const DataPlace data = AtomicHome(home);
        const GameRoots roots = DefaultGameRoots(data.root);
        InstallAs022(roots, Base(), GameFiles(Base(), "0.2.2"));
        CHECK(CheckGameFiles(BuildPaths(roots, Base()), Builds()).state == GameFileState::kValid);
        CHECK(ResolvePaths({}, data.root).app0 == BuildPaths(roots, Base()).app0);
        NewPackage(home, game);
        const fs::path package = home.logical / "Downloads" / "Alienation.pkg";
        CHECK(kPort.install({.source = package, .roots = roots}).status == "up-to-date");
        Try({.scenario = "H installed by 0.2.2, reinstalled", .kind = "PKG", .link = "above both", .source = package,
             .data = data, .reinstall = true});
    }
    {
        const Area area("scenario-i");
        const DataPlace data = PortIn(area, area.path / "Apps");
        const GameRoots roots = DefaultGameRoots(data.root);
        for (const fs::path& made : {BuildPaths(roots, Base()).app0, BuildPaths(roots, Base()).image_dir, data.root / "logs"}) {
            fs::create_directories(made);
        }
        WritePackage(area.path / "Downloads" / "Alienation.pkg", game);
        Try({"I folders made by the launcher before", "PKG", "none", area.path / "Downloads" / "Alienation.pkg", data});
    }
#ifndef _WIN32
    {
        const Home home("scenario-j");
        const fs::path disk = home.area.path / "run" / "media" / "player" / "SSD 1";
        const Mount mounted(disk, 600);
        WriteFolder(disk / "CUSA00062", game);
        const Outcome out =
            Try({"J game on another disk", "folder", "above the data", disk / "CUSA00062", PortIn(home.area, home.logical / "Apps")});
        CHECK(out.linked == 0);
        NewPackage(home, game);
        Try({"J port on another disk", "PKG", "above the source", home.logical / "Downloads" / "Alienation.pkg", PortIn(home.area, disk)});
    }
#else
    std::printf("skipped J another disk: a second volume needs administrator rights on Windows\n");
#endif
    {
        const Home home("scenario-k");
        const fs::path own = fs::path("Recomp Launcher") / "data" / "alienation";
        fs::create_directories(home.physical / own);
        NewPackage(home, game);
        const DataPlace data = PortIn(home.area, home.area.path / "Apps", {.recomplauncher = home.logical / own});
        CHECK_SEEN(data.kind == "RecompLauncher" && data.root == home.physical / own, data.kind + data.error);
        Try({"K RecompLauncher's own data folder", "PKG", "above both", home.logical / "Downloads" / "Alienation.pkg", data});
    }
}

void TestOverlaps() {
    const Home home("scenario-f");
    const DataPlace data = PortIn(home.area, home.physical / "AlienationPC");
    const GameRoots roots = DefaultGameRoots(data.root);
    const GamePaths game = BuildPaths(roots, Base());
    InstallAs022(roots, Base(), GameFiles(Base()));
    WritePackage(roots.prepared / "Alienation.pkg", GameFiles(Base()));
    const auto refused = [&](const char* scenario, const char* kind, const fs::path& source, const char* expected = kOverlap,
                             const char* link = "above the source") {
        Try({.scenario = scenario, .kind = kind, .link = link, .source = source, .data = data, .expected = expected});
    };
    const auto named = [&](const fs::path& physical) { return home.logical / physical.lexically_relative(home.physical); };
    refused("F folder that holds the port", "folder", named(data.root));
    refused("F folder far above the port", "folder", home.logical);
    refused("F the installed games' folder", "folder", named(roots.prepared));
    refused("F folder in the installed game", "folder", named(game.app0) / "data");
    refused("F the boot image", "folder", named(game.image_dir));
    refused("F package among the installed games", "PKG", named(roots.prepared) / "Alienation.pkg");
    for (const char* suffix : {".install-temp", ".install-backup", ".install-update", ".removing"}) {
        const fs::path temporary = Beside(game.app0, suffix);
        WriteFolder(temporary, GameFiles(Base()));
        refused("F the port's temporary folder", "folder", named(temporary), "temporary-source source-temporary");
        RemoveTree(temporary);
    }
#ifdef _WIN32
    refused("F in capital letters", "folder", home.physical / "ALIENATIONPC", kOverlap, "none");
#else
    const Mount again(data.root, home.area.path / "games");
    refused("F behind a bind mount", "folder", home.area.path / "games", kOverlap, "bind mount");
#endif
    Try({.scenario = "F the whole disk", .kind = "folder", .link = "none", .source = home.area.path.root_path(), .data = data,
         .expected = kOverlap, .source_files = home.physical / "Downloads"});
}

void TestEditions() {
    const Home home("builds");
    const DataPlace data = PortIn(home.area, home.logical / "AlienationPC");
    const GameRoots roots = DefaultGameRoots(data.root);
    const fs::path downloads = home.logical / "Downloads";
    const Files base = GameFiles(Base()), korean = GameFiles(Korean());
    NewPackage(home, base, "base.pkg");
    NewPackage(home, UpdateFiles(), "update.pkg");
    NewPackage(home, CompleteFiles(), "complete.pkg");
    NewPackage(home, korean, "korean.pkg");
    const auto install = [&](const char* scenario, const char* package, const GameBuild& build, const Files& files,
                             const char* expected = "installed") {
        Try({scenario, "PKG", "above both", downloads / package, data, &build, files, expected});
    };
    const auto next_start = [&](const GameBuild& build) { return ResolvePaths({}, data.root).app0 == BuildPaths(roots, build).app0; };

    install("CUSA00062 1.06 update without its base", "update.pkg", Updated(), {}, "update-needs-base");
    install("CUSA00062 1.00 base", "base.pkg", Base(), base);
    install("CUSA00062 1.06 update", "update.pkg", Updated(), Merged(base, UpdateFiles()));
    CHECK(InstalledProblem(roots, Base(), base).empty());
    CHECK(ActivateInstalledBuild(roots, Base(), Builds()).status == InstallStatus::kActivated && next_start(Base()));
    CHECK(ActivateInstalledBuild(roots, Updated(), Builds()).status == InstallStatus::kActivated && next_start(Updated()));
    CHECK(RemoveInstalledUpdate(roots, Updated(), Builds()).ok() && next_start(Base()));
    CHECK(!fs::exists(BuildPaths(roots, Updated()).app0) && InstalledProblem(roots, Base(), base).empty());
    install("CUSA00062 1.06 complete package", "complete.pkg", Updated(), CompleteFiles());
    install("CUSA04430 1.00 base", "korean.pkg", Korean(), korean);
    CHECK(InstalledProblem(roots, Base(), base).empty() && InstalledProblem(roots, Updated(), CompleteFiles()).empty());

    const DataPlace second = PortIn(home.area, home.logical / "Second");
    for (const auto& [scenario, build, files] : {std::tuple{"CUSA00062 1.00 extracted", &Base(), base},
                                                 std::tuple{"CUSA00062 1.06 extracted", &Updated(), Merged(base, UpdateFiles())},
                                                 std::tuple{"CUSA04430 1.00 extracted", &Korean(), korean}}) {
        WriteFolder(home.physical / "Downloads" / build->folder, files);
        Try({scenario, "folder", "above both", downloads / build->folder, second, build, files});
    }
}

// ---- links and names on the way to the source --------------------------------------------------------------------------------

void TestSources() {
    const Home home("sources");
    const DataPlace data = PortIn(home.area, home.physical / "AlienationPC");
    const fs::path downloads = home.physical / "Downloads", folder = downloads / "CUSA00062", outside = home.area.path / "elsewhere";
    const Files game = GameFiles(Base());
    const fs::path package = NewPackage(home, game);
    WriteFolder(folder, game);
    Write(outside / "private.txt", "mine");
    const auto source = [&](const char* scenario, const char* kind, const char* link, const fs::path& chosen,
                            const char* expected = "installed") {
        Try({.scenario = scenario, .kind = kind, .link = link, .source = chosen, .data = data, .expected = expected,
             .reinstall = true, .source_files = downloads});
    };
    LinkFolder(home.area.path / "second", home.area.path / "home");
    source("two links one after the other", "PKG", "above the source", home.area.path / "second" / "player" / "Downloads" / "Alienation.pkg");
    source("dots in the path", "PKG", "none", downloads / ".." / "Downloads" / "." / "Alienation.pkg");
    source("separator at the end", "folder", "above the source", home.logical / "Downloads" / "CUSA00062" / "");
    fs::current_path(downloads);
    source("relative to the current folder", "PKG", "none", "Alienation.pkg");
    source("relative to the current folder", "folder", "none", fs::path("..") / "Downloads" / "CUSA00062");
    fs::current_path(downloads.root_path());
    for (const char* name : {"AlienationPC game", "AlienationPC-old"}) {
        WriteFolder(home.physical / name, game);
        source("name that begins like the port's", "folder", "above the source", home.logical / name);
    }
    const fs::path beside = DefaultGameRoots(data.root).prepared.parent_path() / "prepared copy";
    WriteFolder(beside, game);
    source("folder beside the installed games", "folder", "none", beside);
    source("the port's own prepared folder", "folder", "above the source",
           home.logical / "AlienationPC" / "game" / "prepared" / Base().folder);

    LinkFolder(downloads / "linked", folder);
    source("source is a link", "folder", "source itself", downloads / "linked", "source-link source-is-link");
    if (LinkFile(downloads / "linked.pkg", package)) {
        source("source is a link", "PKG", "source itself", downloads / "linked.pkg", "source-link source-is-link");
        fs::remove(downloads / "linked.pkg");
    } else {
        std::printf("skipped links to files: this Windows account may not create them\n");
    }
    fs::create_directories(outside / "gone");
    LinkFolder(downloads / "broken", outside / "gone");
    fs::remove(outside / "gone");
    source("source is a broken link", "folder", "source itself", downloads / "broken", "source-link source-link-broken");
    source("broken link above the source", "PKG", "above the source", downloads / "broken" / "Alienation.pkg", "source-missing source-not-found");
    fs::create_directories(outside / "first");
    LinkFolder(outside / "second", outside / "first");
    fs::remove(outside / "first");
    LinkFolder(outside / "first", outside / "second");
    source("links in a circle", "PKG", "above the source", outside / "first" / "Alienation.pkg",
           kWindows ? "refused" : "source-link source-not-found");
    source("links in a circle", "folder", "source itself", outside / "first", "source-link source-link-broken");
    source("nothing there", "PKG", "none", downloads / "Other.pkg", "source-missing source-not-found");
    source("nothing chosen", "PKG", "none", {}, "source-missing source-invalid");
    source("protected folder", "PKG", "none", downloads / ".git" / "Alienation.pkg", "overlapping-source source-protected");

    const auto inside = [&](const char* scenario, const fs::path& target, const char* expected) {
        LinkFolder(folder / "extra", target);
        source(scenario, "folder", "inside the source", folder, expected);
        RemoveTree(folder / "extra");
    };
    inside("link out of the game", outside, "source-link source-holds-link-outside");
    inside("link to a folder of the game", folder / "data", "source-link source-holds-folder-link");
    inside("link to the game itself", folder, "source-link source-holds-folder-link");
    fs::create_directories(outside / "gone");
    LinkFolder(folder / "extra", outside / "gone");
    fs::remove(outside / "gone");
    source("broken link in the game", "folder", "inside the source", folder, "source-link source-holds-broken-link");
    RemoveTree(folder / "extra");
    if (LinkFile(folder / "extra.txt", folder / "data" / "readme.txt")) {
        Files with_link = game;
        with_link["extra.txt"] = game.at("data/readme.txt");
        Try({.scenario = "link to a file of the game", .kind = "folder", .link = "inside the source", .source = folder,
             .data = data, .files = with_link, .reinstall = true});
        fs::remove(folder / "extra.txt");
        LinkFile(folder / "extra.txt", outside / "private.txt");
        source("link to a file elsewhere", "folder", "inside the source", folder, "source-link source-holds-link-outside");
        fs::remove(folder / "extra.txt");
    }
    CHECK(Read(outside / "private.txt") == "mine");
}

// ---- what lies where the game goes -------------------------------------------------------------------------------------------

void TestDestinations() {
    struct Place {
        GameRoots roots;
        GamePaths game;
        fs::path elsewhere;
    };
    const auto destination = [&](const char* scenario, const char* link, const std::function<void(const Place&)>& arrange,
                                 const char* expected) {
        const Home home("destination");
        const DataPlace data = PortIn(home.area, home.physical / "AlienationPC");
        const GameRoots roots = DefaultGameRoots(data.root);
        const Place place{roots, BuildPaths(roots, Base()), home.area.path / "elsewhere"};
        Write(place.elsewhere / "mine.txt", "mine");
        arrange(place);
        const Snapshot before = Contents(place.elsewhere);
        Try({.scenario = scenario, .kind = "PKG", .link = link, .source = NewPackage(home, GameFiles(Base())), .data = data,
             .expected = expected});
        const std::string changed = Difference(before, Contents(place.elsewhere));
        CHECK_SEEN(changed.empty(), std::string(scenario) + ": " + changed);
    };
    constexpr char kLink[] = "unsafe-destination destination-link", kForeign[] = "foreign-files destination-foreign-files";
    destination("the game folder is a link", "destination", [](const Place& p) { LinkFolder(p.roots.prepared.parent_path(), p.elsewhere); }, kLink);
    destination("the folder of the games is a link", "destination", [](const Place& p) { LinkFolder(p.roots.prepared, p.elsewhere); }, kLink);
    destination("the folder of the images is a link", "destination", [](const Place& p) { LinkFolder(p.roots.image, p.elsewhere); }, kLink);
    destination("the build's folder is a link", "destination", [](const Place& p) { LinkFolder(p.game.app0, p.elsewhere); }, kLink);
    destination("the build's image is a link", "destination", [](const Place& p) { LinkFolder(p.game.image_dir, p.elsewhere); }, kLink);
    destination("the build's folder is a broken link", "destination",
                [](const Place& p) {
                    fs::create_directories(p.elsewhere / "gone");
                    LinkFolder(p.game.app0, p.elsewhere / "gone");
                    fs::remove(p.elsewhere / "gone");
                },
                kLink);
    for (const char* suffix : {".install-temp", ".install-backup", ".install-update"}) {
        destination("link in place of a temporary folder", suffix + 1,
                    [&](const Place& p) { LinkFolder(Beside(p.game.app0, suffix), p.elsewhere); }, "installed");
    }
    for (const char* suffix : {".install-temp", ".install-backup"}) {
        destination("link in place of a temporary image", suffix + 1,
                    [&](const Place& p) { LinkFolder(Beside(p.game.image_dir, suffix), p.elsewhere); }, "installed");
    }
    destination("other files in the build's folder", "none", [](const Place& p) { Write(p.game.app0 / "notes.txt", "mine"); }, kForeign);
    destination("other files in the image folder", "none", [](const Place& p) { Write(p.game.image_dir / "notes.txt", "mine"); }, kForeign);
    destination("a file in place of the build's folder", "none", [](const Place& p) { Write(p.game.app0, "mine"); }, kForeign);
    destination("an image left without its game", "none", [](const Place& p) { Write(p.game.image_dir / "boot.bin", "old"); }, "installed");
    destination("half of an earlier copy", "none",
                [](const Place& p) { Write(Beside(p.game.app0, ".install-temp") / "eboot.bin", "half"); }, "installed");

    const Home home("roots");
    const fs::path package = NewPackage(home, GameFiles(Base())), game = home.physical / "game";
    fs::create_directories(game / "prepared");
    LinkFolder(home.area.path / "same", game / "prepared");
    const struct {
        GameRoots roots;
        const char* expected;
    } roots[] = {
        {{game / "prepared", game / "prepared"}, "unsafe-destination destination-folders-overlap"},
        {{game / "prepared", game / "prepared" / "image"}, "unsafe-destination destination-folders-overlap"},
        {{game / "prepared", home.area.path / "same" / "image"}, "unsafe-destination destination-link"},
        {{game.root_path(), game / "image"}, "unsafe-destination destination-invalid"},
        {{"game", game / "image"}, "unsafe-destination destination-invalid"},
        {{{}, game / "image"}, "unsafe-destination destination-invalid"},
        {{home.physical / ".claude" / "prepared", game / "image"}, "unsafe-destination destination-protected"},
    };
    const Snapshot before = Contents(home.physical);
    for (const auto& given : roots) {
        const Outcome out = kPort.install({.source = package, .roots = given.roots});
        CHECK_SEEN(!out.ok && out.Name() == given.expected, out.Seen());
    }
    CHECK_SEEN(Difference(before, Contents(home.physical)).empty(), Difference(before, Contents(home.physical)));
}

void TestPermissions() {
    const Home home("permissions");
    const DataPlace data = PortIn(home.area, home.physical / "AlienationPC");
    const GameRoots roots = DefaultGameRoots(data.root);
    const fs::path package = NewPackage(home, GameFiles(Base())), folder = home.physical / "Downloads" / "CUSA00062";
    WriteFolder(folder, GameFiles(Base()));
    Save(data.root);
    const auto denied = [&](const char* scenario, const char* kind, const fs::path& path, Right right, const char* expected) {
        const Denied taken(path, right);
        Try({.scenario = scenario, .kind = kind, .link = "none", .source = kind == std::string_view("PKG") ? package : folder,
             .data = data, .expected = expected});
    };
    denied("package may not be read", "PKG", package, Right::kRead, "source-denied source-unreadable");
    denied("folder may not be read", "folder", folder, Right::kRead, "source-denied source-unreadable");
    denied("one file may not be read", "folder", folder / "stream.dat", Right::kRead, "source-denied source-file-unreadable");
    denied("port's folder may not be written", "PKG", data.root, Right::kWrite, "destination-denied");
    fs::create_directories(roots.prepared);
    fs::create_directories(roots.image);
    denied("folder of the games may not be written", "PKG", roots.prepared, Right::kWrite, "destination-denied destination-not-writable");
#ifndef _WIN32
    denied("folder above the source may not be entered", "PKG", home.physical / "Downloads", Right::kRead, "source-denied source-not-found");
    const fs::path disk = home.area.path / "run" / "media" / "player" / "SD";
    const Mount mounted(disk, 600);
    const DataPlace on_disk = PortIn(home.area, disk);
    Save(disk);
    mounted.MakeReadOnly();
    Try({.scenario = "disk turned read-only", .kind = "PKG", .link = "none", .source = package, .data = on_disk,
         .expected = "destination-denied"});
#endif
}

// ---- mounts ------------------------------------------------------------------------------------------------------------------

void TestMountLists() {
    const std::string list = "1 1 0:1 / / rw - rootfs none rw\n"
                             "25 1 8:2 / / rw,relatime shared:1 - ext4 /dev/sda2 rw\n"
                             "30 25 0:40 /home /var/home rw shared:2 master:1 - btrfs /dev/sdb1 rw,subvol=/home\n"
                             "31 30 0:40 /games/my\\040packages\\134x\\0122 /var/home/ana/pk\\040\xC3\xA9 rw - btrfs /dev/sdb1 rw\n"
                             "32 25 8:2 /srv/a /mnt rw - ext4 /dev/sda2 rw\n"
                             "33 32 8:3 / /mnt/disk rw - ext4 /dev/sdc1 rw\n"
                             "40 32 0:50 / /mnt rw - tmpfs none rw\n"
                             "\nno mount at all\n41 25 8:9 /cut";
    const std::vector<MountPoint> mounts = ParseMounts(list);
    CHECK_SEEN(mounts.size() == 7, std::to_string(mounts.size()));
    const auto at = [&](const std::string& path) {
        const std::optional<DiskPlace> place = PlaceOnDisk(mounts, path);
        return place ? place->device + " " + place->path : "unknown";
    };
    const std::pair<const char*, const char*> places[] = {
        {"/", "8:2 /"},
        {"/etc/fstab", "8:2 /etc/fstab"},
        {"/var/home", "0:40 /home"},
        {"/var/homes/a", "8:2 /var/homes/a"},
        {"/var/home/ana/a.pkg", "0:40 /home/ana/a.pkg"},
        {"/var/home/ana/pk \xC3\xA9/a.pkg", "0:40 /games/my packages\\x\n2/a.pkg"},
        {"/mnt/a.pkg", "0:50 /a.pkg"},
        {"/mnt/disk/a.pkg", "0:50 /disk/a.pkg"}, // the later mount above it hides the disk
        {"games/a.pkg", "unknown"},
        {"", "unknown"},
    };
    for (const auto& [path, expected] : places) {
        CHECK_SEEN(at(path) == expected, std::string(path) + " is " + at(path));
    }
    CHECK(ParseMounts("").empty() && !PlaceOnDisk({}, "/etc"));
    // A container started in a folder of its own does not see the mount that folder lies in.
    CHECK(!PlaceOnDisk(ParseMounts("50 7 0:9 / /proc rw - proc proc rw\n"), "/etc"));
}

#ifndef _WIN32
void TestMounts() {
    const Files game = GameFiles(Base());
    const auto attempt = [&](const char* scenario, const Home& home, const fs::path& source, const char* expected, const char* kind = "PKG") {
        Try({.scenario = scenario, .kind = kind, .link = "bind mount", .source = source, .data = PortIn(home.area, home.physical / "AlienationPC"),
             .expected = expected, .reinstall = true});
    };
    {
        const Home home("mounted-source");
        NewPackage(home, game);
        const Mount again(home.physical / "Downloads", home.area.path / "media" / "packages");
        attempt("the packages' folder is mounted elsewhere", home, home.area.path / "media" / "packages" / "Alienation.pkg", "installed");
    }
    constexpr char kTemporary[] = "temporary-source source-temporary";
    const std::tuple<const char*, bool, const char*, const char*> own[] = {
        {"package in the installed game", false, "", kOverlap},
        {"package in the staging folder", false, ".install-temp", kTemporary},
        {"package in the backup", false, ".install-backup", kTemporary},
        {"package in the unpacked update", false, ".install-update", kTemporary},
        {"package in the boot image", true, "", kOverlap},
        {"package in the image's staging folder", true, ".install-temp", kTemporary},
        {"package in the image's backup", true, ".install-backup", kTemporary},
    };
    for (const auto& [scenario, image, suffix, expected] : own) {
        const Home home("mounted-own");
        const GameRoots roots = PortFolder(home);
        InstallAs022(roots, Base(), GameFiles(Base(), "old"));
        const GamePaths paths = BuildPaths(roots, Base());
        const fs::path inner = Beside(image ? paths.image_dir : paths.app0, suffix) / "a" / "b", media = home.area.path / "media";
        WritePackage(inner / "c" / "Alienation.pkg", game);
        const Mount first(inner, media / "first");
        attempt(scenario, home, media / "first" / "c" / "Alienation.pkg", expected);
        const Mount second(media / "first" / "c", media / "second");
        attempt("the same behind a second mount", home, media / "second" / "Alienation.pkg", expected);
    }
    {
        const Home home("mounted-games");
        NewPackage(home, game);
        const Mount disk(PortFolder(home).prepared.parent_path(), 600);
        attempt("the game folder is a disk of its own", home, home.physical / "Downloads" / "Alienation.pkg", "installed");
    }
    for (const char* suffix : {"", ".install-temp", ".install-backup", ".install-update"}) {
        const Home home("mounted-build");
        const fs::path photos = home.area.path / "photos";
        Write(photos / "mine.txt", "mine");
        NewPackage(home, game);
        const Mount mounted(photos, Beside(BuildPaths(PortFolder(home), Base()).app0, suffix));
        attempt("the player's folder mounted as one of the port's", home, home.physical / "Downloads" / "Alienation.pkg",
                "mounted-folder destination-holds-mount");
        kPort.finish_interrupted(PortFolder(home));
        CHECK(Read(photos / "mine.txt") == "mine");
    }
    {
        const Home home("mount-replaces-games");
        const GameRoots roots = PortFolder(home);
        const fs::path other = home.area.path / "other";
        Write(other / "mine.txt", "mine");
        std::optional<Mount> late;
        const Outcome out = kPort.install({.source = NewPackage(home, game), .roots = roots, .phase = [&](std::string_view phase) {
                                               if (phase == kFinishing) {
                                                   late.emplace(other, roots.prepared);
                                               }
                                           }});
        CHECK_SEEN(NotRefused(out, "mounted-folder destination-changed").empty(), out.Seen());
        CHECK(Contents(other).size() == 1 && Read(other / "mine.txt") == "mine");
    }
}

// The same decisions from a list of mounts that do not exist: what a system reports, not what it does.
void TestSimulatedMounts() {
    const Home home("simulated-mounts");
    const DataPlace data = PortIn(home.area, home.physical / "AlienationPC");
    const GameRoots roots = DefaultGameRoots(data.root);
    const fs::path media = home.area.path / "media", list = home.area.path / "mountinfo";
    const Files game = GameFiles(Base());
    WritePackage(media / "Alienation.pkg", game);
    const auto listed = [&](const char* scenario, const std::string& lines, const char* expected) {
        Write(list, lines);
        kPort.read_mounts_from(list);
        Try({.scenario = scenario, .kind = "PKG", .link = "simulated mount", .source = media / "Alienation.pkg", .data = data,
             .expected = expected, .reinstall = true});
        kPort.read_mounts_from("/proc/self/mountinfo");
    };
    const std::string root = "1 0 8:1 / / rw - ext4 /dev/sda1 rw\n";
    const auto mounted = [&](const char* device, const fs::path& folder) {
        return root + "2 1 " + device + " " + Utf8(folder) + " " + Utf8(media) + " rw - ext4 /dev/sdb1 rw\n";
    };
    const fs::path stage = Beside(BuildPaths(roots, Base()).app0, ".install-temp");
    Write(stage / "packages" / "half.bin", "half");
    fs::create_directories(roots.image);
    listed("listed: a folder in the staging folder", mounted("8:1", stage / "packages"), "temporary-source source-temporary");
    listed("listed: the folder of the images", mounted("8:1", roots.image), kOverlap);
    listed("listed: the same name on another disk", mounted("8:2", stage / "packages"), "installed");
    listed("listed: a neighbour on the same disk", mounted("8:1", Beside(roots.prepared, "2")), "installed");
    listed("listed: an external disk", mounted("8:2", "/"), "installed");
    listed("listed: nothing", "", "mounted-folder destination-mounts-unknown");
    listed("listed: not the folder of the port", "2 1 8:2 / /elsewhere rw - ext4 /dev/sdb1 rw\n", "mounted-folder destination-mounts-unknown");
    fs::remove(list);
    kPort.read_mounts_from(list);
    const Snapshot before = Contents(data.root);
    const Outcome out = kPort.install({.source = media / "Alienation.pkg", .roots = roots, .reinstall = true});
    kPort.finish_interrupted(roots);
    CHECK(CheckGameFiles(BuildPaths(roots, Base()), Builds()).state == GameFileState::kValid);
    kPort.read_mounts_from("/proc/self/mountinfo");
    CHECK_SEEN(NotRefused(out, "mounted-folder destination-mounts-unknown").empty() && Difference(before, Contents(data.root)).empty(), out.Seen());
}
#endif

// ---- everything that can stop an installation ------------------------------------------------------------------------------------

// A player with an installed game who installs it again.
struct Played {
    explicit Played(const char* name) : home(name), data(PortIn(home.area, home.logical / "AlienationPC")), roots(DefaultGameRoots(data.root)) {
        const Outcome out = kPort.install({.source = NewPackage(home, old, "old.pkg"), .roots = roots});
        if (!out.ok) {
            Broken(out.Seen(), data.root);
        }
        Save(data.root);
        package = NewPackage(home, fresh, "new.pkg");
        folder = home.physical / "Downloads" / "CUSA00062";
        WriteFolder(folder, fresh);
    }
    const Home home;
    const DataPlace data;
    const GameRoots roots;
    const Files old = GameFiles(Base(), "old"), fresh = GameFiles(Base(), "new");
    fs::path package, folder;
};

void ReportStop(const char* what, const char* kind, const std::string& expected, const std::string& seen, const std::string& problem) {
    std::printf("REPORT %-46s | %-7s | %-7s | %-45s | %-45s | %s\n", what, kPlatform, kind, expected.c_str(), seen.c_str(),
                problem.empty() ? "earlier game intact, next attempt installs" : problem.c_str());
}

// The installation stops, the earlier game stays, and the next attempt succeeds.
void Stops(const char* what, const char* kind, const std::string& expected, const std::function<void(Played&, Request&)>& arrange,
           const std::function<void()>& release = {}) {
    const CheckedInput input(what);
    Played player("stops");
    const Snapshot before = Contents(player.data.root);
    Request request{.source = kind == std::string_view("PKG") ? player.package : player.folder, .roots = player.roots, .reinstall = true};
    arrange(player, request);
    const Outcome out = kPort.install(request);
    if (release) {
        release();
    }
    CHECK_SEEN(!out.ok && out.Name() == expected, out.Seen());
    kPort.finish_interrupted(player.roots);
    std::string problem = Difference(before, Contents(player.data.root));
    if (problem.empty()) {
        const Outcome again = kPort.install({.source = NewPackage(player.home, player.fresh, "again.pkg"), .roots = player.roots, .reinstall = true});
        problem = again.ok ? InstalledProblem(player.roots, Base(), player.fresh) : NotInstalled(again);
    }
    CHECK_SEEN(problem.empty(), problem);
    ReportStop(what, kind, expected, out.Name(), problem);
}

void TestInterruptions() {
    std::printf("REPORT What stops an installation over an installed game.\n");
    std::printf("REPORT %-46s | %-7s | %-7s | %-45s | %-45s | %s\n", "stopped by", "system", "source", "expected", "observed", "rollback");
    const auto at_phase = [](std::string_view when, std::function<void()> act) {
        return [when, act = std::move(act)](std::string_view phase) {
            if (phase == when) {
                act();
            }
        };
    };
    Stops("cancelled while unpacking", "PKG", "cancelled",
          [](Played&, Request& r) { r.progress = [](uint64_t done, uint64_t) { return done == 0; }; });
    Stops("cancelled while copying", "folder", "cancelled",
          [](Played&, Request& r) { r.progress = [](uint64_t done, uint64_t) { return done == 0; }; });
    Stops("cancelled while verifying", "PKG", "cancelled", [&](Played&, Request& r) {
        const auto verifying = std::make_shared<bool>(false);
        r.phase = at_phase("Verifying the installation...", [verifying] { *verifying = true; });
        r.progress = [verifying](uint64_t, uint64_t) { return !*verifying; };
    });
    Stops("package cut short", "PKG", "incomplete-source",
          [](Played& p, Request&) { fs::resize_file(p.package, fs::file_size(p.package) - 0x10000); });
    Stops("file gone during the copy", "folder", "source-missing source-file-unreadable", [&](Played& p, Request& r) {
        r.phase = at_phase("Copying the game files...", [file = p.folder / "stream.dat"] { fs::remove(file); });
    });
    Stops("game code that cannot be prepared", "folder", "prepare-failed",
          [](Played& p, Request&) { Write(p.folder / "sce_module" / "libc.prx", "damaged"); });
#ifdef _WIN32
    HANDLE held = INVALID_HANDLE_VALUE;
    Stops("installed game in use", "PKG", "write-failed",
          [&](Played& p, Request& r) {
              r.phase = at_phase(kFinishing, [&held, file = BuildPaths(p.roots, Base()).app0 / "audio.pck"] {
                  held = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
              });
          },
          [&] { CloseHandle(held); });
    std::printf("skipped full and read-only disks: a volume of its own needs administrator rights on Windows\n");
#else
    std::optional<Denied> taken;
    Stops("folder turned read-only before the swap", "PKG", "destination-denied",
          [&](Played& p, Request& r) {
              r.phase = at_phase(kFinishing, [&taken, folder = p.roots.prepared] { taken.emplace(folder, Right::kWrite); });
          },
          [&] { taken.reset(); });
    {
        const Home home("small-disk");
        const fs::path disk = home.area.path / "disk";
        const Mount mounted(disk, 64);
        const DataPlace data = PortIn(home.area, disk);
        fs::create_directories(DefaultGameRoots(disk).prepared);
        fs::create_directories(DefaultGameRoots(disk).image);
        Try({.scenario = "disk too small for the package", .kind = "PKG", .link = "none", .source = NewPackage(home, GameFiles(Base())),
             .data = data, .expected = "no-space"});
    }
    {
        const Played player("killed");
        const pid_t child = fork();
        if (child == 0) {
            kPort.install({.source = player.package, .roots = player.roots, .reinstall = true, .progress = [](uint64_t done, uint64_t) {
                               if (done > 0) {
                                   _exit(9);
                               }
                               return true;
                           }});
            _exit(0);
        }
        int status = 0;
        CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 9);
        CHECK(AnyStaging(player.roots.prepared));
        CHECK(ResolvePaths({}, player.data.root).app0 == BuildPaths(player.roots, Base()).app0);
        kPort.finish_interrupted(player.roots);
        std::string problem = InstalledProblem(player.roots, Base(), player.old);
        CHECK_SEEN(problem.empty(), problem);
        const Outcome again = kPort.install({.source = player.package, .roots = player.roots, .reinstall = true});
        problem = again.ok ? InstalledProblem(player.roots, Base(), player.fresh) : NotInstalled(again);
        CHECK_SEEN(problem.empty(), problem);
        ReportStop("killed while unpacking", "PKG", "earlier game", "earlier game", problem);
    }
#endif
    // Every state the swap passes through: before it, the four renames, and both backups still there.
    for (int renames = 0; renames <= 4; ++renames) {
        const Played player("interrupted");
        const GameRoots second = DefaultGameRoots(player.home.physical / "Second");
        CHECK(kPort.install({.source = player.package, .roots = second}).ok);
        const GamePaths game = BuildPaths(player.roots, Base()), next = BuildPaths(second, Base());
        const fs::path stage = Beside(game.app0, ".install-temp"), image_stage = Beside(game.image_dir, ".install-temp");
        Move(next.app0, stage);
        Move(next.image_dir, image_stage);
        const std::pair<fs::path, fs::path> steps[] = {{game.app0, Beside(game.app0, ".install-backup")},
                                                       {stage, game.app0},
                                                       {game.image_dir, Beside(game.image_dir, ".install-backup")},
                                                       {image_stage, game.image_dir}};
        for (int step = 0; step < renames; ++step) {
            Move(steps[step].first, steps[step].second);
        }
        CHECK(kPort.finish_interrupted(player.roots));
        const std::string problem = InstalledProblem(player.roots, Base(), renames < 4 ? player.old : player.fresh);
        CHECK_SEEN(problem.empty(), std::to_string(renames) + " renames: " + problem);
        const std::string what = "stopped after " + std::to_string(renames) + " of the swap's 4 renames";
        const char* const expected = renames < 4 ? "earlier game" : "new game";
        ReportStop(what.c_str(), "PKG", expected, problem.empty() ? expected : "neither", problem);
    }
    {
        // A backup the start could not put back is never overwritten.
        const Played player("backup-kept");
        const GamePaths game = BuildPaths(player.roots, Base());
        Move(game.app0, Beside(game.app0, ".install-backup"));
        const Snapshot before = Contents(player.data.root);
        const InstallResult out = InstallFromPackage(player.package, player.roots, {}, Builds());
        CHECK_SEEN(out.status == InstallStatus::kInterruptedInstall && Difference(before, Contents(player.data.root)).empty(), out.detail);
    }
}

// ---- where the port keeps the game -----------------------------------------------------------------------------------------------

void TestDataFolders() {
    const Home home("data-folders");
    const fs::path area = home.area.path, apps = home.physical / "Applications", mount = area / "tmp" / ".mount_Aliena";
    fs::create_directories(apps);
    fs::create_directories(mount);
    fs::create_directories(home.physical / "recomp");
    const auto found = [&](const char* started, const Start& start, const char* kind, const fs::path& root) {
        const DataPlace data = FindData(kPort, start);
        const std::string seen = data.kind + ", " + (data.root.empty() ? "refused" : Utf8(data.root.lexically_relative(area)));
        CHECK_SEEN(data.kind == kind && data.root == root && data.error.empty() == !root.empty(), started + (": " + seen) + data.error);
        std::printf("REPORT %-56s | %-7s | %s\n", started, kPlatform, seen.c_str());
    };
    std::printf("REPORT Where the game goes, by how the port was started (var/home/player is the real home folder, home a link).\n");
    found("plain executable", {.program = apps}, "executable folder", apps);
    found("plain executable through the link", {.program = home.logical / "Applications"}, "executable folder", apps);
    found("RecompLauncher's folder through the link", {.program = apps, .recomplauncher = home.logical / "recomp"}, "RecompLauncher",
          home.physical / "recomp");
    found("RecompLauncher's folder is missing", {.program = apps, .recomplauncher = home.physical / "missing"}, "RecompLauncher", {});
#ifndef _WIN32
    const fs::path image = apps / "AlienationPC.AppImage";
    found("AppImage", {.program = mount, .appimage = image}, "AppImage folder", apps);
    found("AppImage through the link", {.program = mount, .appimage = home.logical / "Applications" / "AlienationPC.AppImage"},
          "AppImage folder", apps);
    found("AppImage, extract and run", {.program = area / "tmp" / "appimage_extracted" / "usr" / "bin", .appimage = image},
          "AppImage folder", apps);
    found("ALN_PORTABLE_DIR through the link", {.program = mount, .appimage = image, .portable = home.logical / "portable"},
          "ALN_PORTABLE_DIR", home.physical / "portable");
    found("AppImage and RecompLauncher", {.program = mount, .appimage = image, .recomplauncher = home.physical / "recomp"},
          "RecompLauncher", home.physical / "recomp");
    {
        const Denied denied(apps, Right::kWrite);
        const fs::path share = fs::path(".local") / "share" / "AlienationPC";
        found("read-only AppImage folder, XDG_DATA_HOME", {.program = mount, .appimage = image, .xdg = home.logical / "xdg", .home = home.logical},
              "XDG_DATA_HOME", home.physical / "xdg" / "AlienationPC");
        found("read-only AppImage folder, no XDG_DATA_HOME", {.program = mount, .appimage = image, .home = home.logical}, "HOME",
              home.physical / share);
        fs::current_path(area);
        found("the same from another current folder", {.program = mount, .appimage = image, .home = home.logical}, "HOME",
              home.physical / share);
        fs::current_path(area.root_path());
    }
#endif
}

// ---- what a file dialog answers ----------------------------------------------------------------------------------------------------

std::string FileAddress(const fs::path& path) {
    std::string out = kWindows ? "file:///" : "file://";
    for (const char c : kWindows ? path.generic_u8string() : path.u8string()) {
        const auto byte = static_cast<unsigned char>(c);
        if (std::isalnum(byte) || c == '/' || c == ':' || c == '.' || c == '-') {
            out += c;
        } else {
            char code[4];
            std::snprintf(code, sizeof(code), "%%%02X", byte);
            out += code;
        }
    }
    return out;
}

void TestChoosers() {
    const auto choose = [](InstallSource source, const std::string& answer) {
        SourceChoosers choosers;
        choosers.file = [&](const std::string&, const std::vector<trg::FileFilter>&) { return answer; };
        choosers.folder = [&](const std::string&) { return answer; };
        return ChooseInstallSource(source, choosers);
    };
    const Home home("choosers");
    const DataPlace data = PortIn(home.area, home.logical / "AlienationPC");
    std::vector<std::string> names = {"Alienation.pkg", " two  spaces .pkg", "Aliena\xC3\xA7\xC3\xA3o \xE6\x97\xA5\xE6\x9C\xAC.pkg",
                                      "100%41 & 'quoted' $HOME;#1.pkg"};
    if (!kWindows) {
        names.insert(names.end(), {"two\nlines.pkg", "back\\slash \"quoted\".pkg", "space at the end "});
    }
    const std::string content = [&] {
        WritePackage(home.physical / "game.pkg", GameFiles(Base()));
        return Read(home.physical / "game.pkg");
    }();
    for (const std::string& name : names) {
        const CheckedInput input(name);
        const fs::path file = home.logical / "Downloads" / PathFromUtf8(name);
        Write(file, content);
        const std::string plain = Utf8(file), address = FileAddress(file);
        for (const std::string& answer : {plain, plain + "\n", plain + "\r\n", address, address + "\n", address + "\r\n"}) {
            const std::string chosen = choose(InstallSource::kPackage, answer);
            CHECK_SEEN(PathFromUtf8(chosen) == file, chosen);
        }
        Try({.scenario = "file dialog", .kind = "PKG", .link = "above both", .source = PathFromUtf8(choose(InstallSource::kPackage, address)),
             .data = data, .reinstall = true});
    }
    const fs::path folder = home.logical / "Downloads" / "my game";
    WriteFolder(folder, GameFiles(Base()));
    for (const std::string& answer : {Utf8(folder / ""), Utf8(folder) + "\n", FileAddress(folder) + "/"}) {
        Try({.scenario = "folder dialog", .kind = "folder", .link = "above both",
             .source = PathFromUtf8(choose(InstallSource::kFolder, answer)), .data = data, .reinstall = true});
    }
    // The folder a sandboxed dialog hands a file over in.
    const fs::path portal = home.area.path / "run" / "user" / "1000" / "doc" / "5f3a9c1e";
    WritePackage(portal / "Alienation.pkg", GameFiles(Base()));
    Try({.scenario = "file dialog of a desktop portal", .kind = "PKG", .link = "above the data",
         .source = PathFromUtf8(choose(InstallSource::kPackage, FileAddress(portal / "Alienation.pkg"))), .data = data, .reinstall = true});
    CHECK(choose(InstallSource::kPackage, "").empty() && choose(InstallSource::kFolder, "").empty());
    CHECK(CleanChosenPath("\n").empty());
#ifndef _WIN32
    {
        const Home picking("dialog-program");
        const fs::path there = picking.logical / "Downloads";
        const auto accepted = [&](const std::string& answer) {
            bool cut = false;
            const std::string path = kPort.accept(answer, cut);
            return cut ? "cut" : path;
        };
        Write(there / "a b.pkg", "1");
        Write(there / "return.pkg", "1");
        Write(there / "return.pkg\r", "2");
        Write(there / "Games", "1");
        Write(there / "Games\nold" / "a.pkg", "2");
        for (const char* program : {"zenity", "kdialog"}) {
            const auto picked = [&](const fs::path& path) { return accepted(DialogAnswer(picking.area, Utf8(path), program)); };
            CHECK_SEEN(picked(there / "a b.pkg") == Utf8(there / "a b.pkg"), picked(there / "a b.pkg"));
            CHECK(picked(there / "return.pkg\r") == "cut");
            CHECK(picked(there / "Games\nold" / "a.pkg") == "cut");
            Write(there / "\nfirst.pkg", "3");
            CHECK(picked(there / "\nfirst.pkg") == "cut");
            fs::remove(there / "\nfirst.pkg");
            CHECK(accepted(DialogAnswer(picking.area, Utf8(there / "a b.pkg"), program, 1)).empty());
        }
        CHECK(accepted("/" + std::string(4094, 'a')) == "cut");
    }
#endif
#ifdef _WIN32
    CHECK(CleanChosenPath("file:///C:/My%20Games/a.pkg") == "C:/My Games/a.pkg");
    CHECK(CleanChosenPath("file://server/share/a.pkg") == "//server/share/a.pkg");
#else
    CHECK(CleanChosenPath("file://localhost/home/a%20b.pkg") == "/home/a b.pkg");
    CHECK(CleanChosenPath("file:///home/%zz%2") == "/home/%zz%2");
#endif
}

// ---- installations made by versions up to 0.3.0 ------------------------------------------------------------------------------------

// What a start does before the player chooses anything.
std::vector<fs::path> StartPort(const GameRoots& roots, const fs::path& data) {
    const std::vector<fs::path> kept = kPort.finish_keeping(roots);
    CHECK(!InstalledBuilds(roots, Builds()).empty() && !ResolvePaths({}, data).app0.empty());
    return kept;
}

void TestOldInstallations() {
    for (const GameBuild* build : {&Base(), &Updated(), &Korean()}) {
        const CheckedInput input(build->folder);
        const Home home("old-build");
        const DataPlace data = PortIn(home.area, home.logical / "AlienationPC");
        const GameRoots roots = DefaultGameRoots(data.root);
        const GamePaths paths = BuildPaths(roots, *build);
        const bool update = build == &Updated();
        const Files installed = update ? CompleteFiles() : GameFiles(*build, "old"), fresh = update ? CompleteFiles() : GameFiles(*build);
        const fs::path package = NewPackage(home, fresh);
        InstallAs022(roots, *build, installed);
        Save(data.root);

        auto before = Tree(data.root);
        CHECK(StartPort(roots, data.root).empty() && CheckGameFiles(paths, Builds()).state == GameFileState::kValid);
        CHECK(ActivateInstalledBuild(roots, *build, Builds()).status == InstallStatus::kUpToDate);
        CHECK(Tree(data.root) == before);

        // Nothing of the player's: everything is recognized and nothing is left behind.
        const Outcome plain = Try({.scenario = "old installation, reinstalled", .kind = "PKG", .link = "above both", .source = package, .data = data,
                                   .build = build, .files = fresh, .reinstall = true});
        CHECK_SEEN(plain.kept.empty() && !fs::exists(Beside(paths.app0, ".kept-files")), plain.text);

        // With the player's files, twice: the second time beside the folder of the first.
        for (const char* suffix : {".kept-files", ".kept-files-2"}) {
            RemoveTree(paths.app0);
            InstallAs022(roots, *build, installed);
            const Files mine = PlayersFiles(installed);
            PutLater(paths.app0, mine);
            fs::create_directories(paths.app0 / "empty folder");
            before = Tree(data.root);
            CHECK(StartPort(roots, data.root).empty() && Tree(data.root) == before);
            const Outcome out = Try({.scenario = "old installation with the player's files", .kind = "PKG", .link = "above both", .source = package,
                                     .data = data, .build = build, .files = fresh, .reinstall = true});
            CHECK_SEEN(KeptProblem(out.kept, mine).empty() && out.kept.front() == Beside(paths.app0, suffix), KeptProblem(out.kept, mine));
        }
    }
    {
        // A failed swap changes nothing, whatever the old game holds.
        Played player("old-failed-swap");
        const GamePaths paths = BuildPaths(player.roots, Base());
        RemoveTree(paths.app0);
        InstallAs022(player.roots, Base(), player.old);
        PutLater(paths.app0, PlayersFiles(player.old));
        const Snapshot before = Contents(player.data.root);
        const Outcome out = kPort.install({.source = player.package, .roots = player.roots, .reinstall = true, .phase = [&](std::string_view phase) {
                                               if (phase == kFinishing) {
                                                   Move(Beside(paths.image_dir, ".install-temp"), player.home.area.path / "taken");
                                               }
                                           }});
        CHECK_SEEN(!out.ok && Difference(before, Contents(player.data.root)).empty(), out.Seen() + ": " + Difference(before, Contents(player.data.root)));
    }
    {
        // A cleanup that stopped halfway goes on, and still tells the player's files.
        const Home home("half-removed");
        const GameRoots roots = PortFolder(home);
        const GamePaths paths = BuildPaths(roots, Updated());
        InstallAs022(roots, Base(), GameFiles(Base()));
        InstallAs022(roots, Updated(), Merged(GameFiles(Base()), UpdateFiles()));
        Write(paths.app0 / "mods" / "mine.txt", "mine");
        fs::remove(paths.app0 / "eboot.bin");
        fs::remove(paths.app0 / "audio.pck");
        Move(paths.app0, Beside(paths.app0, ".removing"));
        Move(paths.image_dir, Beside(paths.image_dir, ".removing"));
        const std::vector<fs::path> kept = kPort.finish_keeping(roots);
        CHECK_SEEN(KeptProblem(kept, {{"mods/mine.txt", "mine"}}).empty(), KeptProblem(kept, {{"mods/mine.txt", "mine"}}));
        CHECK(!AnyStaging(roots.prepared) && !AnyStaging(roots.image) && InstalledProblem(roots, Base(), GameFiles(Base())).empty());
        CHECK(kPort.finish_keeping(roots).empty());
    }
    {
        // A version with its list is not removed while it holds other files.
        const Home home("listed-update");
        const GameRoots roots = PortFolder(home);
        CHECK(kPort.install({.source = NewPackage(home, GameFiles(Base())), .roots = roots}).ok);
        CHECK(kPort.install({.source = NewPackage(home, UpdateFiles(), "update.pkg"), .roots = roots}).ok);
        const fs::path app0 = BuildPaths(roots, Updated()).app0;
        Write(app0 / "mods" / "mine.txt", "mine");
        const Snapshot before = Contents(roots.prepared.parent_path());
        CHECK(!kPort.remove_update(roots, Updated()).ok && Difference(before, Contents(roots.prepared.parent_path())).empty());
        RemoveTree(app0 / "mods");
        const Removal removed = kPort.remove_update(roots, Updated());
        CHECK_SEEN(removed.ok && removed.kept.empty() && !fs::exists(app0), removed.detail);
        CHECK(InstalledProblem(roots, Base(), GameFiles(Base())).empty());
    }
}

// The names and sizes the port knows of the real builds.
void TestKnownFiles() {
    for (const GameBuild& build : SupportedBuilds()) {
        const CheckedInput input(build.folder);
        std::set<std::string> names;
        std::set<std::pair<std::string, uint64_t>> files;
        for (const std::span<const KnownFile> part : build.known_files) {
            for (const KnownFile& file : part) {
                const std::string name = file.name;
                CHECK_SEEN(files.emplace(name, file.size).second, name + " is there twice");
                CHECK_SEEN(!name.empty() && name.find_first_of("\\\":") == std::string::npos &&
                               name == PathFromUtf8(name).lexically_normal().generic_string() && !name.starts_with("../") && !name.starts_with('/'),
                           name);
                names.insert(name);
            }
        }
        for (const char* name : kSharedGameFiles) {
            CHECK_SEEN(names.contains(name), name);
        }
        for (const char* name : build.data_files) {
            CHECK_SEEN(names.contains(name), name);
        }
        CHECK(names.contains("eboot.bin") && names.contains("sce_sys/param.sfo") && !names.contains(kPreparedMarker) && names.size() > 900);
    }
}

void TestFileLists() {
    const Area area("file-lists");
    const fs::path dir = area.path / "game", file = area.path / "list.json";
    Files files = {{"eboot.bin", "code"}, {"empty.bin", ""}, {"data/a/b.bin", "deep"}, {"data/two  spaces, [1].bin", "x"}, {"Aliena\xC3\xA7\xC3\xA3o/\xE6\x97\xA5.bin", "y"}};
    if (!kWindows) {
        files.insert({{"a \"quoted\\ name", "q"}, {"two\nlines", "n"}});
    }
    WriteFolder(dir, files);
    fs::create_directories(dir / "no files");
    const auto read = [&](const std::string& text) {
        Write(file, text);
        return ReadFileList(file);
    };
    const std::string whole = "{\n  " + FileListText(dir) + "\n}";
    const FileList list = read(whole);
    CHECK_SEEN(list.size() == files.size(), std::to_string(list.size()));
    for (const auto& [name, data] : files) {
        CHECK_SEEN(list.contains(name) && list.at(name).size == data.size() && Unchanged(list, name, dir / PathFromUtf8(name)), name);
    }
    CHECK(!Unchanged(list, "other.bin", dir / "eboot.bin") && !Unchanged(list, "gone.bin", dir / "gone.bin"));
    for (size_t size = 0; size < whole.size() - 3; size += 7) {
        CHECK_SEEN(read(whole.substr(0, size)).empty(), "cut after " + std::to_string(size));
    }
    const auto entry = [](const std::string& name) { return ",\n    [" + JsonQuote(name) + ", 1, 1]"; };
    CHECK(read(WithEntries(whole, entry("more.bin"), true)).size() == files.size() + 1);
    CHECK(read(WithEntries(whole, entry("more.bin"), false)).empty());
    for (const std::string name : {"../out.bin", "..", ".", "", "/etc/passwd", "a/../../out.bin", "a/../eboot.bin", "./eboot.bin", "data//a.bin", "data/", "eboot.bin"}) {
        CHECK_SEEN(read(WithEntries(whole, entry(name), true)).empty(), name);
    }
    if (kWindows) {
        for (const std::string name : {"C:/Windows/a.bin", "C:a.bin", "data\\a\\b.bin", "..\\out.bin", "\\\\server\\share\\a.bin"}) {
            CHECK_SEEN(read(WithEntries(whole, entry(name), true)).empty(), name);
        }
    }
    for (const char* text : {",\n    [\"a.bin\", -1, 1]", ",\n    [\"a.bin\", 1]", ",\n    [\"a.bin\", 1, x]", ",\n    [\"a.bin\", 99999999999999999999, 1]",
                             ",\n    [\"a.bin\", 1, 1", ", [\"a.bin\", 1, 1]", "\n    [\"a.bin\", 1, 1]", ",\n    [\"a.bin", " "}) {
        CHECK_SEEN(read(WithEntries(whole, text, true)).empty(), text);
    }
    CHECK(ReadFileList(area.path / "missing").empty() && FileListText(area.path / "missing").empty());
}

void TestAddons() {
    const Home home("addons");
    const GameRoots roots = PortFolder(home);
    const std::string label = SomeAddon().label;
    const fs::path dir = AddonFolder(home), extra = dir / "data" / "extra.bin";
    CHECK(AddonProblem(kPort, home).empty() && InstalledAddons(roots, kDlcTitleId).size() == 1);
    CHECK(kPort.install_addon(home.physical / "Downloads" / "addon.pkg", roots).status == "up-to-date");
    Removal removed = kPort.remove_addon(roots, label);
    CHECK_SEEN(removed.ok && removed.kept.empty() && Contents(dir.parent_path()).empty(), removed.detail);

    // As earlier versions left it, only the package's metadata can be told from other files.
    CHECK(AddonProblem(kPort, home).empty());
    fs::remove(dir / ".aln_addon_files");
    Write(dir / "sce_sys" / "icon0.png", "of the package");
    Write(dir / "sce_sys" / "notes.txt", "mine");
    CHECK(InstalledAddons(roots, kDlcTitleId).size() == 1);
    removed = kPort.remove_addon(roots, label);
    const std::string problem = KeptProblem(removed.kept, {{"data/extra.bin", "add-on"}, {"sce_sys/notes.txt", "mine"}});
    CHECK_SEEN(removed.ok && !fs::exists(dir) && problem.empty(), removed.detail + problem);
    CHECK(InstalledAddons(roots, kDlcTitleId).empty() && AddonProblem(kPort, home).empty() && InstalledAddons(roots, kDlcTitleId).size() == 1);

    // Folders of the add-ons replaced by links to the player's.
    const fs::path elsewhere = home.area.path / "elsewhere", titles = dir.parent_path().parent_path();
    WriteFolder(elsewhere / label, {{"mine.txt", "mine"}});
    for (const fs::path& replaced : {dir, dir.parent_path(), titles}) {
        const fs::path aside = home.area.path / "aside";
        Move(replaced, aside);
        LinkFolder(replaced, replaced == dir ? elsewhere / label : elsewhere);
        const Snapshot before = Contents(elsewhere);
        CHECK(!kPort.remove_addon(roots, label).ok);
        CHECK(!kPort.install_addon(home.physical / "Downloads" / "addon.pkg", roots).ok);
        CHECK_SEEN(Difference(before, Contents(elsewhere)).empty(), Difference(before, Contents(elsewhere)));
        RemoveTree(replaced);
        Move(aside, replaced);
    }
    CHECK(kPort.remove_addon(roots, label).ok);
}

#ifdef _WIN32
// Only the names are looked at; no share is opened.
void TestShareNames() {
    const auto share = [](const wchar_t* path) { return Utf8(ShareRoot()(path)); };
    for (const wchar_t* path : {L"\\\\server\\games\\a\\b.pkg", L"//server/games/b.pkg", L"\\\\?\\UNC\\server\\games\\b.pkg", L"\\\\server\\games"}) {
        CHECK_SEEN(share(path) == "\\\\server\\games\\", share(path));
    }
    for (const wchar_t* path : {L"", L"game", L"\\game", L"\\\\.\\pipe\\a", L"\\\\server"}) {
        CHECK_SEEN(share(path).empty(), share(path));
    }
    const fs::path here = IsolatedScratchRoot();
    CHECK(ShareRoot()(here).empty() && ShareRoot()(L"\\\\?\\" + here.native()).empty());
}
#endif

// ---- what the player and the log are told ------------------------------------------------------------------------------------------

void TestMessages() {
    const std::pair<InstallStatus, const char*> told[] = {
        {InstallStatus::kOverlapping, "own game folder"},
        {InstallStatus::kTemporarySource, "temporary folder"},
        {InstallStatus::kSourceLink, "links that are broken"},
        {InstallStatus::kUnsafeDestination, "Use a real folder"},
        {InstallStatus::kForeignFolder, "holds other files"},
        {InstallStatus::kSourceDenied, "No permission to read"},
        {InstallStatus::kDestinationDenied, "No permission to write"},
        {InstallStatus::kSourceMissing, "not found"},
        {InstallStatus::kNotPackage, "Not a PS4 package"},
        {InstallStatus::kUnsupportedBuild, "not a version this port supports"},
        {InstallStatus::kInterruptedInstall, "did not finish"},
        {InstallStatus::kNoSpace, "free space"},
        {InstallStatus::kMountedFolder, "cannot be changed safely"},
        {InstallStatus::kSourceNameCut, "line break"},
    };
    std::set<std::string> texts, names;
    for (const auto& [status, part] : told) {
        const InstallMessage message = DescribeInstall(status);
        const std::string text = message.title + ". " + message.text;
        CHECK_SEEN(text.find(part) != std::string::npos, text);
        CHECK_SEEN(text.find("elete") == std::string::npos && text.find("emove") == std::string::npos, text);
        texts.insert(text);
        names.insert(InstallStatusName(status));
    }
    CHECK(texts.size() == std::size(told) && names.size() == std::size(told));
}

void TestDiagnostics() {
    const Home home("private-name");
    const GameRoots roots = PortFolder(home);
    fs::create_directories(home.area.path / "elsewhere-private");
    LinkFolder(roots.prepared.parent_path(), home.area.path / "elsewhere-private");
    const Outcome out = kPort.install({.source = home.logical / "Downloads" / "private.pkg", .roots = roots});
    const auto says = [&](const char* part) {
        return std::any_of(out.trace.begin(), out.trace.end(), [&](const std::string& line) { return line.find(part) != std::string::npos; });
    };
    CHECK_SEEN(out.trace.size() == 4, std::to_string(out.trace.size()));
    CHECK(says("result unsafe-destination, reason destination-link, stage \"start\""));
    CHECK(says("source file, readable missing, link above"));
    CHECK(says("prepared writable yes, link above"));
    CHECK(says("CUSA00062-1.00 game missing, image missing; CUSA00062-1.06 game missing"));
    for (const std::string& line : out.trace) {
        CHECK_SEEN(line.starts_with("install check: ") && line.size() < 400, line);
        CHECK_SEEN(line.find("private") == std::string::npos && line.find("player") == std::string::npos, line);
    }
    CHECK_SEEN(out.detail.find("AlienationPC") != std::string::npos, out.detail);

    const std::string line = "game install failed: No permission to read the game files (source-unreadable: ";
    for (const char* path : {"/home/maria/Downloads/a.pkg", "/var/home/maria/Downloads/a.pkg", "/run/media/maria/Fotos/a.pkg",
                             "/var/mnt/Fotos/a.pkg", "C:\\Users\\maria\\Downloads\\a.pkg"}) {
        const std::string scrubbed = ScrubText(line + path + ")", {});
        CHECK_SEEN(scrubbed.find("maria") == std::string::npos && scrubbed.find("Fotos") == std::string::npos &&
                       scrubbed.find("source-unreadable") != std::string::npos,
                   scrubbed);
    }

    const Area area("stage");
    const fs::path source = area.path / "CUSA00062";
    WriteFolder(source, GameFiles(Base()));
    Write(source / "sce_module" / "libc.prx", "damaged");
    const Outcome failed = kPort.install({.source = source, .roots = DefaultGameRoots(area.path / "port")});
    CHECK_SEEN(!failed.trace.empty() && failed.trace.front().find("stage \"Preparing the game...\"") != std::string::npos &&
                   failed.trace.front().find("identified build CUSA00062-1.00") != std::string::npos,
               failed.trace.empty() ? "no trace" : failed.trace.front());
}

// ---- the counter-proofs --------------------------------------------------------------------------------------------------------------

const CounterProof Proofs[] = {
    {"linked-ancestor-refused", "a game behind a linked home folder installs", "source-unresolved"},
    {"data-folder-link-kept", "a data folder behind a linked home folder works", "destination-link"},
    {"recomp-data-link-kept", "RecompLauncher's setup installs behind linked folders", "cannot be used"},
    {"recomp-program-folder-accepted", "RecompLauncher's data folder is never the program's", "accepted"},
    {"recomp-program-compared-by-name", "RecompLauncher's data folder is never the program's", "accepted"},
    {"destination-link-called-foreign-files", "a game folder that leads elsewhere is refused", "got foreign-files"},
    {"folders-compared-by-name", "one folder on disk is one folder under every name", "another folder"},
    {"overlap-compared-as-text", "an overlap hidden by a link is refused", "got installed"},
    {"redirected-game-folder-accepted", "a game folder that leads elsewhere is refused", "got installed"},
    {"unresolved-destination-called-link", "a broken link above the game folder is named", "got unsafe-destination destination-link"},
    {"unresolved-path-accepted", "a broken link above the game folder is named", "got unsafe-destination destination-link"},
    {"unresolved-destination-not-told", "a broken link above the game folder is named", "the player reads"},
    {"redirected-staging-accepted", "a link in place of the staging folder is not followed", "written through the link"},
    {"link-out-of-the-source-accepted", "a game folder with a link out of it is refused", "got installed"},
    {"foreign-folder-replaced", "somebody else's files are never replaced", "got installed"},
    {"access-error-taken-for-empty", "an unreadable folder is neither empty nor foreign", "got installed"},
    {"access-error-taken-for-foreign-files", "an unreadable folder is neither empty nor foreign", "got foreign-files"},
    {"failed-swap-not-undone", "a failed swap puts the earlier game back", "is gone"},
    {"interrupted-swap-ignored", "the next start puts an interrupted swap back", "is gone"},
    {"source-written-through", "the player's files are only read", "the player's folder"},
    {"late-link-followed", "a folder replaced by a link during the copy is refused", "got installed"},
    {"own-prepared-folder-refused", "the port's own prepared folder installs again", "source-overlaps-game"},
    {"temporary-folder-misnamed", "a temporary folder is named as one", "Choose another source"},
    {"reason-not-logged", "the log names the reason of a refusal", "reason none"},
    {"unreadable-source-called-damaged", "a source that may not be read is named", "got read-failed"},
    {"linked-source-accepted", "a source that is a link itself is refused", "got installed"},
    {"player-file-in-game-ignored", "a file the player keeps in the installed game stays", "got installed"},
    {"link-in-game-ignored", "a link in the installed game is not followed", "got installed"},
    {"late-files-replaced", "files that appear before the swap stay", "got installed"},
    {"backup-removed-early", "a failed swap puts the earlier game back", "is gone"},
    {"old-files-taken-for-the-installers", "an old installation keeps the player's files when it is replaced", "kept in 0 folders"},
    {"unknown-file-deleted", "an old installation keeps the player's files when it is replaced", "kept in 0 folders"},
    {"newer-file-taken-for-the-installers", "an old installation keeps the player's files when it is replaced", "stream.dat is gone"},
    {"kept-files-not-told", "the player is told where their files are", "the player reads"},
    {"old-files-not-recognized", "an old installation's own files are recognized", "taken for the player's"},
    {"renewed-marker-believed", "a version switch does not hide a changed file", "kept in 0 folders"},
    {"changed-file-taken-for-the-installers", "files of the game the player changed are kept", "kept in 0 folders"},
    {"damaged-list-accepted", "a damaged list authorizes no removal", "an entry added: "},
    {"list-with-a-name-outside-accepted", "a damaged list authorizes no removal", "a name outside: "},
    {"list-with-a-name-twice-accepted", "a damaged list authorizes no removal", "a name twice: "},
    {"update-emptied", "an old update is removed without the player's files", "kept in 0 folders"},
    {"foreign-update-removed", "an update that holds other files stays and says so", "removed although"},
    {"foreign-update-called-in-use", "an update that holds other files stays and says so", "Close anything using"},
    {"backup-emptied-by-the-next-start", "the next start keeps the player's files of a backup", "kept in 0 folders"},
    {"undone-game-emptied-by-the-next-start", "the next start keeps the player's files of an undone game", "kept in 0 folders"},
    {"players-file-laid-into-the-update", "an update does not take over the player's files of the base", "is new"},
    {"players-file-taken-into-the-list", "a repair does not list the player's files", "is new"},
    {"unwritten-marker-accepted", "a marker that cannot be written stops the installation", "expected write-failed"},
    {"addon-file-deleted", "an add-on is removed without the player's files", "kept in 0 folders"},
    {"addon-with-a-link-removed", "an add-on with a link in it is refused", "removed"},
};
const CounterProof PlatformProofs[] = {
#ifdef _WIN32
    {"nested-junction-followed", "a link in a temporary folder is not followed", "mine.txt is gone"},
    {"addon-junction-followed", "a link in an add-on's temporary folder is not followed", "mine.txt is gone"},
    {"share-of-the-game-not-searched", "a share of a folder of the game is found", "taken for another folder"},
    {"unknown-share-trusted", "a share that cannot be identified is not trusted", "is trusted"},
#else
    {"appimage-mount-chosen", "an AppImage keeps the game outside its mount", ".mount_Aliena"},
    {"xdg-data-home-ignored", "an AppImage in a read-only folder uses XDG_DATA_HOME", ".local"},
    {"bind-mount-overlap-accepted", "an overlap behind a bind mount is refused", "got installed"},
    {"recomp-dots-resolved-before-links", "a data folder named with .. after a link is the one on disk", "no finished game"},
    {"full-disk-not-named", "a full disk is named", "got prepare-failed"},
    {"inner-mount-root-ignored", "a package in the game behind a bind mount is refused", "got installed"},
    {"mount-names-not-decoded", "a package in the game behind a bind mount is refused", "got installed"},
    {"alias-overlap-ignored", "a source that holds the port behind a bind mount is refused", "got installed"},
    {"neighbours-mixed-up", "a neighbour of the games behind a bind mount installs", "source-overlaps-game"},
    {"mount-in-game-emptied", "a folder mounted in the installed game is left alone", "got installed"},
    {"cut-name-accepted", "a name the dialog cut short is refused", "another file"},
    {"addon-mount-ignored", "a folder mounted in an add-on is left alone", "folder was moved"},
    {"addon-mount-emptied", "a folder mounted in an add-on's temporary folder is left alone", "mine.txt is gone"},
    {"unknown-mount-accepted", "a game folder on an unknown mount is refused", "got installed"},
    {"emptied-after-a-failed-cleanup", "a cleanup that fails keeps the player's files", "the start left no mine.txt"},
    {"left-game-emptied-by-an-installation", "a cleanup that fails keeps the player's files", "expected interrupted-install"},
#endif
};

void TestCounterProofs() {
    std::vector<Mutant> mutants;
    for (const std::vector<Mutant>* part : {&Mutants0, &Mutants1, &Mutants2, &Mutants3, &Mutants4, &Mutants5}) {
        mutants.insert(mutants.end(), part->begin(), part->end());
    }
    std::map<std::string_view, std::pair<const Property*, std::string>> baselines;
    for (const Property& property : kProperties) {
        baselines[property.name] = {&property, CheckProperty(property.name, [&] { return property.check(kPort); })};
    }
    std::vector<CounterProof> proofs(std::begin(Proofs), std::end(Proofs));
    proofs.insert(proofs.end(), std::begin(PlatformProofs), std::end(PlatformProofs));
    CHECK_SEEN(proofs.size() == mutants.size(), std::to_string(mutants.size()) + " copies");
    for (const CounterProof& proof : proofs) {
        const auto property = baselines.find(proof.property);
        const auto mutant = std::find_if(mutants.begin(), mutants.end(), [&](const Mutant& m) { return std::string_view(m.id) == proof.mutant; });
        CheckMutant(proof, property == baselines.end() ? "no such property" : property->second.second, [&]() -> std::string {
            if (mutant == mutants.end()) {
                throw std::runtime_error("no such copy");
            }
            return property->second.first->check(mutant->port);
        });
    }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
#ifdef _WIN32
    const TestTempDir scratch("aln-issue27");
    SetIsolatedScratchRoot(scratch.path);
#else
    // Under /tmp, which every user may enter; TMPDIR may be root's own.
    const TestTempDir scratch("aln-issue27", "/tmp");
    SetIsolatedScratchRoot(scratch.path);
    const bool ready = StartAsPlayer(scratch.path);
    CHECK_SEEN(ready, "links, permissions and disks need root with private mounts, as in UbuntuBuild");
    if (!ready) {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
#endif
    const struct {
        const char* name;
        void (*run)();
    } tests[] = {
        {"scenarios", TestScenarios},     {"overlaps", TestOverlaps},           {"builds", TestEditions},
        {"sources", TestSources},         {"destinations", TestDestinations},   {"permissions", TestPermissions},
        {"interruptions", TestInterruptions}, {"data folders", TestDataFolders}, {"dialogs", TestChoosers},
        {"old installations", TestOldInstallations}, {"known files", TestKnownFiles}, {"file lists", TestFileLists},
        {"add-ons", TestAddons},
#ifdef _WIN32
        {"names of shares", TestShareNames},
#endif
        {"messages", TestMessages},       {"diagnostics", TestDiagnostics},     {"mount lists", TestMountLists},
#ifndef _WIN32
        {"mounts", TestMounts},           {"simulated mounts", TestSimulatedMounts},
#endif
        {"counter-proofs", TestCounterProofs},
    };
    ReportHead();
    for (const auto& test : tests) {
        try {
            test.run();
        } catch (const std::exception& error) {
            ReportFailure(__FILE__, __LINE__, test.name, error.what());
        }
    }
    if (g_failures) {
        std::printf("%d of %d checks failed\n", g_failures, g_checks);
        return 1;
    }
    std::printf("issue #27 game install: %d checks passed\n", g_checks);
    return 0;
}
