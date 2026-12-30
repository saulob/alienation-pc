#include "test_temp_dir.h"
// Focused tests of the Bug Report page's logic: which logs it offers, what the privacy filter leaves, and that the preview
// and the request are the same report. Synthetic logs in a temporary folder; no window, no network.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "game_profile.h"
#include "aln_visual_timeline.h"
#include "incident_report.h"
#include "long_folder.h"
#include "legacy_report_history/legacy_report_history.h"
#include "net/crypto.h"
#include "localization/ui_text.h"
#include "log_scrubber.h"
#include "net/lobby_link.h"
#include "report_history.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#endif

namespace fs = std::filesystem;
using namespace aln;

namespace {

int g_checks = 0, g_failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failures;                                               \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

const std::string kGameSession = "[run] 2026-11-05T03:51:00\nLauncher: closed, starting the game\nALN: game build CUSA04430 1.00\n";
const std::string kGameplaySession = kGameSession + "Runtime: guest thread 'guest' created (stack=1048576, prio=700)\n";
const std::string kLauncherSession = "[run] 2026-11-05T03:51:00\nLauncher: shown\nLauncher: closed\n";
const std::string kLauncherCrash = "[run] 2026-11-05T03:51:00\nLauncher: shown\nLauncher: window 1689x840\n";

struct TempFolder : TestTempDir {
    TempFolder() : TestTempDir("aln-incident-tests") {}
};

std::string LogName(int number) {
    char name[64];
    std::snprintf(name, sizeof(name), "alienation_%03d.log", number);
    return name;
}

fs::path WriteLog(const fs::path& folder, const std::string& name, const std::string& text, int minutes_ago) {
    const fs::path file = folder / name;
    std::ofstream(file, std::ios::binary) << text;
    fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::minutes(minutes_ago));
    return file;
}

std::vector<std::string> Names(const std::vector<GameLog>& logs) {
    std::vector<std::string> names;
    for (const GameLog& log : logs) names.push_back(log.name);
    return names;
}

std::string ReadAll(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

const fs::path kSource(ALN_SOURCE_DIR);

PrivateFacts Facts() {
    PrivateFacts facts;
    facts.user_names = {"Zefa Tester", "zefa"};
    facts.machine_names = {"ZEFA-DESKTOP"};
    facts.profile_folders = {"C:\\Users\\Zefa Tester"};
    facts.install_folders = {"D:\\Jogos\\Zefa\\ALN"};
    facts.secrets = {std::string(64, 'a'), "7654321098765432"};
    return facts;
}

std::string Scrub(std::string_view text) { return ScrubText(text, Facts()); }

bool Has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

ReportFacts SampleFacts() { return {"0.9.3", "CUSA04430 1.00", "1.00", "CUSA04430", "Windows 11 (build 26200)"}; }

void TestNewestFiveFirst() {
    TempFolder temp;
    // Modification time decides, not the number in the name.
    const int ages[] = {50, 10, 40, 20, 60, 30, 70};
    for (int i = 0; i < 7; ++i) WriteLog(temp.path, LogName(i + 1), kGameSession, ages[i]);
    WriteLog(temp.path, "last_run.log", kGameSession, 1);
    WriteLog(temp.path, "alienation_abc.log", kGameSession, 1);
    WriteLog(temp.path, "alienation_012.log.bak", kGameSession, 1);
    WriteLog(temp.path, "alienation_7.log", kGameSession, 1);
    WriteLog(temp.path, "notes.txt", kGameSession, 1);
    fs::create_directories(temp.path / "alienation_099.log");
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    const std::vector<std::string> expected = {LogName(2), LogName(4), LogName(6), LogName(3), LogName(1)};
    CHECK(logs.size() == kMostGameLogs);
    CHECK(Names(logs) == expected);
    CHECK(logs[0].bytes == kGameSession.size() && logs[0].written > logs[1].written);
}

// tools\build.ps1 -Run puts its build section before the session in the same log; a long build must not hide the
// session, and a build that never ran the game is not a game log.
void TestBuildSectionBeforeTheSession() {
    TempFolder temp;
    std::string build = "[build]\nProject: alienation\nMode: incremental\n";
    while (build.size() < 300 * 1024) build += "[12/345] Building CXX object CMakeFiles/alienation.dir/src/loader.c.obj\n";
    build += "Result: SUCCESS\nExit code: 0\n";
    WriteLog(temp.path, LogName(1), build + kGameplaySession, 20);
    WriteLog(temp.path, LogName(2), "[build]\nProject: alienation\nResult: FAILED\nExit code: 1\n", 10);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    CHECK(Names(logs) == std::vector<std::string>{LogName(1)});
    CHECK(!logs.empty() && logs[0].activity == LogActivity::kGameplay);
}

void TestFewerThanFive() {
    TempFolder temp;
    CHECK(FindGameLogs(temp.path, {}).empty());
    CHECK(FindGameLogs(temp.path / "missing", {}).empty());
    WriteLog(temp.path, LogName(1), kGameSession, 30);
    WriteLog(temp.path, LogName(2), kGameSession, 20);
    const std::vector<std::string> expected = {LogName(2), LogName(1)};
    CHECK(Names(FindGameLogs(temp.path, {})) == expected);
}

void TestSessionsThatAreNotGameLogs() {
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameSession, 40);
    WriteLog(temp.path, LogName(2), kLauncherSession, 30);
    WriteLog(temp.path, LogName(3), kLauncherCrash, 20);
    WriteLog(temp.path, LogName(4), "", 15);
    const fs::path running = WriteLog(temp.path, LogName(5), kLauncherCrash, 0);
    const std::vector<std::string> expected = {LogName(5), LogName(3), LogName(1)};
    CHECK(Names(FindGameLogs(temp.path, running)) == expected);

    // Opening the launcher repeatedly must not push the game's logs off the list.
    TempFolder many;
    WriteLog(many.path, LogName(1), kGameSession, 100);
    for (int i = 2; i < 12; ++i) WriteLog(many.path, LogName(i), kLauncherSession, 100 - i);
    const std::vector<std::string> only_game = {LogName(1)};
    CHECK(Names(FindGameLogs(many.path, {})) == only_game);

    // The marks are what the launcher and the loader write.
    CHECK(Has(ReadAll(kSource / "src" / "loader.c"), "ALN: game build %s"));
    const std::string launcher = ReadAll(kSource / "launcher" / "launcher.cpp");
    CHECK(Has(launcher, "\"closed, starting the game\" : \"closed\""));
    CHECK(Has(launcher, "std::printf(\"Launcher: \");"));
    CHECK(Has(ReadAll(kSource / "src" / "runtime_thread.c"), "\"Runtime: guest thread '%s' created"));
}

std::vector<LogRole> Roles(const std::vector<GameLog>& logs) {
    std::vector<LogRole> roles;
    for (const GameLog& log : logs) roles.push_back(log.role);
    return roles;
}

void TestCurrentSessionAndLastGameplay() {
    using enum LogRole;
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameplaySession, 60);
    WriteLog(temp.path, LogName(2), kGameplaySession, 50);
    WriteLog(temp.path, LogName(3), kLauncherSession, 40);
    WriteLog(temp.path, LogName(4), kLauncherSession, 30);
    // First whatever its time says: the file is still open, so its time can lag.
    const fs::path running = WriteLog(temp.path, LogName(5), kLauncherCrash, 120);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, running);
    const std::vector<std::string> names = {LogName(5), LogName(2), LogName(1)};
    CHECK(Names(logs) == names);
    CHECK(Roles(logs) == (std::vector<LogRole>{kCurrentLauncher, kLastGameplay, kOtherGameplay}));
    CHECK(DefaultGameLog(logs) == 1);
    CHECK(logs[0].activity == LogActivity::kLauncher && logs[1].activity == LogActivity::kGameplay);
}

void TestLauncherSessionsAreNotGameplay() {
    using enum LogRole;
    // Sessions that never left the launcher earn no label, closed or crashed, however many there are.
    TempFolder closed;
    for (int i = 1; i < 8; ++i) WriteLog(closed.path, LogName(i), kLauncherSession, 100 - i);
    const fs::path running = WriteLog(closed.path, LogName(8), kLauncherCrash, 0);
    const std::vector<GameLog> alone = FindGameLogs(closed.path, running);
    CHECK(Roles(alone) == (std::vector<LogRole>{kCurrentLauncher}));
    CHECK(DefaultGameLog(alone) == 0);

    TempFolder crashed;
    WriteLog(crashed.path, LogName(1), kGameplaySession, 60);
    WriteLog(crashed.path, LogName(2), kLauncherCrash, 30);
    const fs::path open = WriteLog(crashed.path, LogName(3), kLauncherCrash, 0);
    const std::vector<GameLog> logs = FindGameLogs(crashed.path, open);
    CHECK(Roles(logs) == (std::vector<LogRole>{kCurrentLauncher, kOtherLauncher, kLastGameplay}));
    CHECK(DefaultGameLog(logs) == 2);

    // A crashed launcher is still worth reporting when no game has run.
    TempFolder only_crash;
    WriteLog(only_crash.path, LogName(1), kLauncherCrash, 30);
    const fs::path mine = WriteLog(only_crash.path, LogName(2), kLauncherCrash, 0);
    CHECK(DefaultGameLog(FindGameLogs(only_crash.path, mine)) == 1);
}

void TestDefaultLog() {
    using enum LogRole;
    // A game that failed before its own code ran did not play, but it is the session a report is about.
    TempFolder failed;
    WriteLog(failed.path, LogName(1), kGameplaySession, 60);
    WriteLog(failed.path, LogName(2), kGameSession, 30);
    const fs::path running = WriteLog(failed.path, LogName(3), kLauncherCrash, 0);
    const std::vector<GameLog> logs = FindGameLogs(failed.path, running);
    CHECK(Roles(logs) == (std::vector<LogRole>{kCurrentLauncher, kNone, kLastGameplay}));
    CHECK(DefaultGameLog(logs) == 1);

    // The running log with gameplay is the current session, and nothing else claims to be the last one played.
    TempFolder current;
    WriteLog(current.path, LogName(1), kGameplaySession, 60);
    const fs::path played = WriteLog(current.path, LogName(2), kGameplaySession, 0);
    const std::vector<GameLog> both = FindGameLogs(current.path, played);
    CHECK(Roles(both) == (std::vector<LogRole>{kCurrentGameplay, kOtherGameplay}));
    CHECK(DefaultGameLog(both) == 0);

    // Without the running log the newest game session is simply the last one played.
    TempFolder finished;
    WriteLog(finished.path, LogName(1), kGameplaySession, 60);
    WriteLog(finished.path, LogName(2), kGameplaySession, 30);
    const std::vector<GameLog> closed = FindGameLogs(finished.path, {});
    CHECK(Roles(closed) == (std::vector<LogRole>{kLastGameplay, kOtherGameplay}));
    CHECK(DefaultGameLog(closed) == 0);

    // The running log may still be empty; it is offered, and a list of nothing has no selection to break.
    TempFolder empty;
    const fs::path fresh = WriteLog(empty.path, LogName(1), "", 0);
    CHECK(Roles(FindGameLogs(empty.path, fresh)) == (std::vector<LogRole>{kCurrentLauncher}));
    CHECK(DefaultGameLog({}) == 0);

    CHECK(LogRoleText(kNone) == nullptr);
    CHECK(std::string(LogRoleText(kCurrentLauncher)) == "Current launcher session");
    CHECK(std::string(LogRoleText(kCurrentGameplay)) == "Current session \xC2\xB7 Launcher + gameplay");
    CHECK(std::string(LogRoleText(kLastGameplay)) == "Last gameplay");
}

void TestOneChosenLogIsSent() {
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameSession + "Runtime: first\n", 30);
    WriteLog(temp.path, LogName(2), kGameSession + "Runtime: second\n", 20);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    CHECK(logs.size() == 2);
    const auto package = BuildIncidentPackage("It froze", logs[1], SampleFacts(), {});
    CHECK(package.has_value());
    if (!package) return;
    CHECK(package->Value("log_file") == LogName(1));
    CHECK(Has(package->Value("log_text"), "Runtime: first") && !Has(package->Value("log_text"), "Runtime: second"));
    int log_fields = 0;
    for (const IncidentField& field : package->fields) log_fields += field.key == "log_text";
    CHECK(log_fields == 1);
}

void TestAddresses() {
    CHECK(Scrub("Connection test: lobby answered; it sees 177.18.65.14") == "Connection test: lobby answered; it sees <ipv4>");
    CHECK(Scrub("member 0x20 is at 203.0.113.7:3658 now") == "member 0x20 is at <ipv4>:3658 now");
    CHECK(Scrub("UPnP router http://192.168.0.1:5000/x") == "UPnP router http://<ipv4>:5000/x");
    CHECK(Scrub("addr:10.1.2.3, peer=172.16.0.9.") == "addr:<ipv4>, peer=<ipv4>.");
    CHECK(Scrub("bind 0.0.0.0:3658 and 127.0.0.1") == "bind 0.0.0.0:3658 and 127.0.0.1");

    CHECK(Scrub("it sees 2001:db8:85a3::8a2e:370:7334") == "it sees <ipv6>");
    CHECK(Scrub("relay addr:2001:db8::1") == "relay addr:<ipv6>");
    CHECK(Scrub("peer [2001:db8::1]:3658") == "peer [<ipv6>]:3658");
    CHECK(Scrub("lobby has 2804:14c:65:8ba2:1111:2222:3333:1122:3658)") == "lobby has <ipv6>:3658)");
    CHECK(Scrub("link fe80::1c2d:3eff:fe4a:5b6c%eth0 up") == "link <ipv6> up");
    CHECK(Scrub("full 2001:0db8:0000:0000:0000:ff00:0042:8329.") == "full <ipv6>.");
    CHECK(Scrub("mapped ::ffff:203.0.113.7 here") == "mapped <ipv6> here");
    CHECK(Scrub("loopback ::1 and any ::") == "loopback ::1 and any ::");
}

void TestDiagnosticsStay() {
    for (const char* line : {
             "Launcher: eboot.bin SHA-256 f9bff150c4c28507096e7e143a07492063ed89bf05ac6cb995a55a0946e3508a",
             "GPU: Vulkan device NVIDIA GeForce RTX 4070 (NVIDIA 621.1.0.0, Vulkan 1.4.357)",
             "GPU: Vulkan device NVIDIA GeForce (NVIDIA 96.1.0.0, Vulkan 1.1.0.0)",
             "Runtime: guest thread 'guest' created (stack=1048576, prio=700)",
             "[run] 2026-11-03T01:42:52",
             "Window: display 1 of 1 (Generic PnP Monitor), requested 1436x808",
             "GPU: experimental AMD water workaround off (vendor 0x10de, feedback loop layout)",
             "Trophies: NPWR03852_00 loaded, 49 trophies, 48 count toward Platinum",
             "Runtime: std::vector::at 00007FF6:0012:AB34 at 12:34:56",
             "Lobby: connected to wss://lobby.example.org",
             "Vulkan layers: path C:\\Program Files\\NVIDIA Corporation\\layer.json",
             "Vulkan layers: path C:\\ProgramData\\obs-studio-hook\\graphics-hook64.json",
             "Vulkan layers: path C:\\WINDOWS\\System32\\DriverStore\\nvoglv64.dll",
             "Matching2: join room 4096 as member 0x20 (error code 123456)",
             "Runtime: joystick without a gamepad mapping: Generic USB Joystick (guid 03000000790000000600000000000000, "
             "0079:0006); add a line for this GUID to gamecontrollerdb.txt in the user folder",
             "Runtime: joystick without a gamepad mapping: (guid 00000000000000000000000000000000); add a line for this GUID to "
             "gamecontrollerdb.txt in the user folder",
             "PadDiag: player 2 connected: name=Steam Virtual Gamepad, type=xbox360, vid=0x28de, pid=0x11ff, virtual=yes, "
             "steam_input=yes",
         }) {
        CHECK(Scrub(line) == line);
    }
}

// The gamepad mapping lines name the file by its full path, and a device can carry its owner's name: neither reaches a report.
void TestGamepadLinesKeepNothingPrivate() {
    CHECK(Scrub("Runtime: 3 gamepad mappings read from D:\\Jogos\\Zefa\\ALN\\user\\gamecontrollerdb.txt") ==
          "Runtime: 3 gamepad mappings read from <install>\\user\\gamecontrollerdb.txt");
    CHECK(Scrub("Runtime: 0 gamepad mappings read from C:\\Users\\Zefa Tester\\Games\\ALN\\user\\gamecontrollerdb.txt") ==
          "Runtime: 0 gamepad mappings read from <home>\\Games\\ALN\\user\\gamecontrollerdb.txt");
    CHECK(Scrub("Runtime: gamepad mappings not read from /home/ana/ALN/user/gamecontrollerdb.txt: Couldn't open "
                "/home/ana/ALN/user/gamecontrollerdb.txt: Permission denied") ==
          "Runtime: gamepad mappings not read from <home>/ALN/user/gamecontrollerdb.txt: Couldn't open "
          "<home>/ALN/user/gamecontrollerdb.txt: Permission denied");
    const std::string owned = Scrub("Runtime: joystick without a gamepad mapping: Zefa Tester's Pad (guid "
                                    "05000000c82d00000161000000010000, 2dc8:6101); add a line for this GUID to gamecontrollerdb.txt "
                                    "in the user folder");
    CHECK(!Has(owned, "Zefa") && Has(owned, "(guid 05000000c82d00000161000000010000, 2dc8:6101); add a line"));
}

void TestLocalPaths() {
    CHECK(Scrub("Settings: C:\\Users\\Zefa Tester\\AppData\\alienation.ini") == "Settings: <home>\\AppData\\alienation.ini");
    CHECK(Scrub("Settings: c:/users/zefa tester/AppData/alienation.ini") == "Settings: <home>/AppData/alienation.ini");
    CHECK(Scrub("{\"path\":\"C:\\\\Users\\\\Zefa Tester\\\\x.ini\"}") == "{\"path\":\"<home>\\\\x.ini\"}");
    CHECK(Scrub("{\"path\":\"D:\\\\Jogos\\\\Zefa\\\\ALN\\\\x.ini\"}") == "{\"path\":\"<install>\\\\x.ini\"}");
    CHECK(Scrub("{\"path\":\"\\\\\\\\FILESERVER\\\\ana\\\\a.log\"}") == "{\"path\":\"<network-path>\\\\a.log\"}");
    CHECK(Scrub("x>\\\\FILESERVER\\ana\\a.log") == "x><network-path>\\a.log");
    CHECK(Scrub("path:\\\\FILESERVER\\ana\\a.log") == "path:<network-path>\\a.log");
    CHECK(Scrub("other C:\\Users\\Someone Else\\Documents\\a.txt") == "other <home>\\Documents\\a.txt");
    CHECK(Scrub("[run] \"D:\\Jogos\\Zefa\\ALN\\alienation.exe\"") == "[run] \"<install>\\alienation.exe\"");
    CHECK(Scrub("Launcher: game files in D:\\Jogos\\Zefa\\ALN\\game\\prepared\\v1.03: valid") ==
          "Launcher: game files in <install>\\game\\prepared\\v1.03: valid");
    CHECK(Scrub("package E:\\torrent_complete\\Zefas Stuff\\game.pkg") == "package <folder>\\game.pkg");
    CHECK(Scrub("Linux /home/ana/.local/share/aln/x.log") == "Linux <home>/.local/share/aln/x.log");
    CHECK(Scrub("Linux /run/media/ana/Games/aln") == "Linux <home>/aln");
    CHECK(Scrub("Linux /media/ana/Games/aln") == "Linux <home>/aln");
    CHECK(Scrub("Linux /run/media/ana") == "Linux <home>");
    CHECK(Scrub("Linux /var/home/ana/Downloads/a.pkg") == "Linux <home>/Downloads/a.pkg");
    CHECK(Scrub("package /var/mnt/Jane Roe/x.pkg") == "package <folder>/x.pkg");
    CHECK(Scrub("package \"/var/srv/Jane Roe/x.pkg\"") == "package \"<folder>/x.pkg\"");
    CHECK(Scrub("share \\\\FILESERVER\\ana\\logs\\a.log") == "share <network-path>\\a.log");
    CHECK(Scrub("share \\\\NAS\\Games\\Jane Roe\\x.pkg: refused") == "share <network-path>\\x.pkg: refused");

    // Folders are named after people outside the profile too, with any punctuation.
    CHECK(Scrub("package /mnt/nas/Jane Roe/x.pkg") == "package <folder>/x.pkg");
    CHECK(Scrub("package \"/srv/Jane Roe/x.pkg\"") == "package \"<folder>/x.pkg\"");
    CHECK(Scrub("package D:\\Jane Roe (Backup)\\x.pkg") == "package <folder>\\x.pkg");
    CHECK(Scrub("package D:\\Roe, Jane\\x.pkg: refused") == "package <folder>\\x.pkg: refused");
    CHECK(Scrub("loaded C:\\Windows\\a.dll, D:\\Jane Roe\\x.pkg") == "loaded C:\\Windows\\a.dll, <folder>\\x.pkg");
    CHECK(Scrub("loaded /usr/lib/libvulkan.so.1 (found)") == "loaded /usr/lib/libvulkan.so.1 (found)");
    CHECK(Scrub("guest open /app0/data/stream.dat") == "guest open /app0/data/stream.dat");
    CHECK(Scrub("Render 1920/1080 and/or 21:9") == "Render 1920/1080 and/or 21:9");

    // An encoded name that is not UTF-8 goes with its path, and the rest of the text stays valid.
    CHECK(Scrub("Settings: C:\\Users\\Jo\xE3o\\alienation.ini") == "Settings: <home>\\alienation.ini");
    CHECK(Scrub("bad byte \xE3 here") == "bad byte ? here");
}

void TestNames() {
    CHECK(Scrub("Signed in on ZEFA-DESKTOP as zefa") == "Signed in on <computer> as <user>");
    CHECK(Scrub("zefa-desktop answered") == "<computer> answered");
    CHECK(Scrub("zefaland stays, azefa stays") == "zefaland stays, azefa stays");
    PrivateFacts generic;
    generic.user_names = {"deck"};
    generic.machine_names = {"steamdeck"};
    CHECK(ScrubText("Settings: Windows, Steam Deck deck", generic) == "Settings: Windows, Steam Deck deck");
    PrivateFacts collision;
    collision.user_names = {"home"};
    CHECK(ScrubText("/home/ana/x", collision) == "<home>/x");
}

void TestSecrets() {
    const std::string secret(64, 'a');
    CHECK(Scrub("online secret " + secret + " here") == "online secret <secret> here");
    CHECK(Scrub("Online: on as Ana (account 7654321098765432), build") == "Online: on as Ana (account <secret>), build");
    CHECK(Scrub("secret=abc123") == "secret=<secret>");
    CHECK(Scrub("password: hunter2 next") == "password: <secret> next");
    CHECK(Scrub("{\"token\":\"tok-1\",\"x\":1}") == "{\"token\":\"<secret>\",\"x\":1}");
    CHECK(Scrub("url?api_key=k1&page=2") == "url?api_key=<secret>&page=2");
    CHECK(Scrub("Authorization: Bearer abc def") == "Authorization: <secret>");
    CHECK(Scrub("header Bearer abc.def") == "header Bearer <secret>");
    CHECK(Scrub("Friend code: ABCD-EF23") == "Friend code: <secret>");
    CHECK(Scrub("friend_code=ABCD-EF23") == "friend_code=<secret>");
    CHECK(Scrub("jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.abcdefgh end") == "jwt <secret> end");
}

void TestOtherPlayers() {
    CHECK(Scrub("Chat: Bob: meet me at 203.0.113.7") == "Chat: <message removed>");
    CHECK(Scrub("P2P: peer 1234567890123 at 203.0.113.7:3658") == "P2P: peer <player> at <ipv4>:3658");
    CHECK(Scrub("P2P: link 2 to peer 1234567890123 connected") == "P2P: link 2 to peer <player> connected");
    CHECK(Scrub("Rudp: context 1 -> peer 987654321, link 2") == "Rudp: context 1 -> peer <player>, link 2");
    CHECK(Scrub("Online: player account 5550001112 joined") == "Online: player account <player> joined");
    CHECK(Scrub("Matching2: search for the room with code ABC234") == "Matching2: search for the room with code <room>");
    CHECK(Scrub("Matching2: created room 4096 as member 0x10 (owner 0x10, 1 member(s), code ZX9K2M)") ==
          "Matching2: created room 4096 as member 0x10 (owner 0x10, 1 member(s), code <room>)");
    CHECK(Scrub("Matching2: peer 12 left") == "Matching2: peer 12 left");
}

void TestTextIsClean() {
    CHECK(Scrub("one\r\ntwo\r\n") == "one\ntwo\n");
    CHECK(Scrub(std::string_view("a\0b\x01" "c\td\x7F", 8)) == "abc\td");
    CHECK(Scrub("caf\xC3\xA9 \xF0\x9F\x90\x89") == "caf\xC3\xA9 \xF0\x9F\x90\x89");
    CHECK(Scrub("c1 \xC2\x85 gone") == "c1  gone");
    CHECK(Scrub("").empty());
}

void TestSizeLimit() {
    TempFolder temp;
    std::string big = kGameSession;
    for (int i = 0; big.size() < 512 * 1024; ++i) big += "Runtime: line " + std::to_string(i) + " at 0x10000\n";
    big += "Error: the last line\n";
    WriteLog(temp.path, LogName(1), big, 5);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    CHECK(logs.size() == 1);
    const auto package = BuildIncidentPackage("It froze", logs[0], SampleFacts(), {});
    CHECK(package.has_value());
    if (!package) return;
    const std::string& text = package->Value("log_text");
    CHECK(text.size() <= kMostLogBytes && text.size() > kMostLogBytes - 256);
    // The log's start (hardware, driver, settings) stays in front of its end.
    CHECK(text.starts_with(std::string(kGameSession).substr(0, 40)) && text.ends_with("Error: the last line\n"));
    CHECK(Has(text, "--- end of the log's start;") && Has(text, "\nRuntime: line "));
    CHECK(package->legacy_log_text.size() <= kLegacyLogBytes && package->legacy_log_text.ends_with("Error: the last line\n"));
    CHECK(package->Value("log_clipped") == "yes");

    WriteLog(temp.path, LogName(2), kGameSession, 1);
    const auto small = BuildIncidentPackage("It froze", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
    CHECK(small && small->Value("log_clipped") == "no" && small->Value("log_text") == kGameSession);

    CHECK(LastBytes("abc", 10) == "abc");
    CHECK(LastBytes("one\ntwo\nthree\n", 9) == "three\n");

    // The whole limit of line breaks, the worst case for JSON escaping, fits the lobby's frame.
    IncidentPackage worst = *small;
    for (IncidentField& field : worst.fields) {
        if (field.key == "log_text") field.value.assign(kMostLogBytes, '\n');
        if (field.key == "description") field.value.assign(kMostDescriptionCharacters, '"');
    }
    CHECK(IncidentRequestBody(worst).dump().size() < 288 * 1024 - 64);
    // UTF-8 text is sent as it is: 128 KiB of three-byte characters is 128 KiB, not more.
    for (IncidentField& field : worst.fields) {
        if (field.key == "log_text") {
            field.value.clear();
            while (field.value.size() + 3 <= kMostLogBytes) field.value += "\xE2\x82\xAC";
        }
    }
    CHECK(IncidentRequestBody(worst).dump().size() < kMostLogBytes + 8 * 1024);
}

size_t CountOf(const std::string& text, std::string_view part) {
    size_t count = 0;
    for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++count;
    return count;
}

std::string CaptureBlock(const std::string& tag, size_t lines = 40) {
    std::string block = std::string(kVisualDiagnosticsBegin) + "\n";
    for (size_t i = 0; i < lines; ++i) block += "Visual diagnostics: " + tag + " line " + std::to_string(i) + "\n";
    return block + kVisualDiagnosticsEnd + "\n";
}

std::string Filler(size_t bytes, const std::string& word = "Runtime") {
    std::string text;
    for (int i = 0; text.size() < bytes; ++i) text += word + ": line " + std::to_string(i) + " at 0x10000\n";
    return text;
}

// ALN-GNXP8B: the capture the player took from the F1 menu reaches the report even when the log's end no longer holds it.
void TestVisualDiagnosticsKeptInClippedReport() {
    TempFolder temp;
    const std::string block = CaptureBlock("second");
    std::string log = kGameplaySession + CaptureBlock("first") + Filler(40 * 1024) + block + Filler(512 * 1024) +
                      std::string(kVisualDiagnosticsBegin) + "\nVisual diagnostics: unfinished\n" +
                      "Error: the last line\n";
    WriteLog(temp.path, LogName(1), log, 5);
    const auto package = BuildIncidentPackage("Flashing leftovers", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
    CHECK(package.has_value());
    if (!package) return;
    const std::string& text = package->Value("log_text");
    CHECK(text.starts_with(kGameplaySession) && Has(text, block) && text.find(block) < text.find("Error: the last line"));
    CHECK(text.ends_with("Error: the last line\n"));
    CHECK(text.size() <= kMostLogBytes && text.size() > kMostLogBytes - 256);
    CHECK(CountOf(text, kVisualDiagnosticsEnd) == 1 && !Has(text, "first line"));
    CHECK(package->Value("log_clipped") == "yes");

    // A capture still in the end of the log is sent once, where it is.
    TempFolder recent;
    const std::string short_log = kGameplaySession + Filler(8 * 1024) + block + "Error: the last line\n";
    WriteLog(recent.path, LogName(1), short_log, 5);
    const auto whole = BuildIncidentPackage("Flashing leftovers", FindGameLogs(recent.path, {})[0], SampleFacts(), {});
    CHECK(whole && whole->Value("log_text") == short_log && whole->Value("log_clipped") == "no");
}

void TestVisualDiagnosticsAcrossChunksAndScrubbed() {
    TempFolder temp;
    // The block starts just before the scan's 1 MiB chunk boundary and names the player's folder.
    std::string log = kGameplaySession + Filler(1024 * 1024 - 800);
    const std::string block = std::string(kVisualDiagnosticsBegin) +
                              "\nVisual diagnostics: settings C:\\Users\\Zefa Tester\\alienation.ini\n" +
                              CaptureBlock("crossing").substr(sizeof(kVisualDiagnosticsBegin));
    log += block + Filler(300 * 1024) + "Error: the last line\n";
    const fs::path file = WriteLog(temp.path, LogName(1), log, 5);
    CHECK(LastVisualDiagnosticsOf(file) == block);
    PrivateFacts facts;
    facts.user_names = {"Zefa Tester"};
    const auto package = BuildIncidentPackage("Flashing leftovers", FindGameLogs(temp.path, {})[0], SampleFacts(), facts);
    CHECK(package.has_value());
    if (!package) return;
    const std::string& text = package->Value("log_text");
    CHECK(Has(text, block.substr(0, sizeof(kVisualDiagnosticsBegin))) && Has(text, "crossing line 39"));
    CHECK(!Has(text, "Zefa Tester"));
}

std::string SummaryBlock(const std::string& tag, size_t lines = 40) {
    std::string block = std::string(kVisualSummaryBegin) + "\n";
    for (size_t i = 0; i < lines; ++i) block += "Visual diagnostics: " + tag + " summary line " + std::to_string(i) + "\n";
    return block + kVisualSummaryEnd + "\n";
}

// ALN-E4B791: the last capture and the last session summary both reach a clipped report, once each, the newest of each.
void TestVisualCaptureAndSummaryKept() {
    TempFolder temp;
    const std::string capture = CaptureBlock("session-2-capture", 300);
    const std::string summary = SummaryBlock("session-2", 300);
    std::string log = kGameplaySession + CaptureBlock("session-1-capture") + SummaryBlock("session-1") + Filler(20 * 1024) +
                      capture + Filler(10 * 1024) + summary + Filler(400 * 1024) + "Error: the last line\n";
    WriteLog(temp.path, LogName(1), log, 5);
    const auto package = BuildIncidentPackage("Flashing leftovers", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
    CHECK(package.has_value());
    if (!package) return;
    const std::string& text = package->Value("log_text");
    CHECK(Has(text, capture + summary));
    CHECK(text.ends_with("Error: the last line\n") && text.size() <= kMostLogBytes);
    CHECK(CountOf(text, kVisualDiagnosticsBegin) == 1 && CountOf(text, kVisualSummaryBegin) == 1);
    CHECK(!Has(text, "session-1"));
    CHECK(LastVisualSummary(summary) == summary && LastVisualDiagnostics(summary).empty());
    CHECK(LastVisualDiagnostics(capture) == capture && LastVisualSummary(capture).empty());

    // A summary still in the log's end is not repeated; the capture before it is put in front.
    TempFolder recent;
    const std::string short_log = kGameplaySession + capture + Filler(150 * 1024) + summary + "Error: the last line\n";
    WriteLog(recent.path, LogName(1), short_log, 5);
    const auto kept = BuildIncidentPackage("Flashing leftovers", FindGameLogs(recent.path, {})[0], SampleFacts(), {});
    CHECK(kept && Has(kept->Value("log_text"), capture) &&
          kept->Value("log_text").find(capture) < kept->Value("log_text").find(kVisualSummaryBegin));
    CHECK(kept && CountOf(kept->Value("log_text"), kVisualSummaryBegin) == 1 &&
          kept->Value("log_text").ends_with(summary + "Error: the last line\n"));
}

// ALN-E6B429, ALN-4D9E72: the timeline of a 2 h session (the first anomaly halfway through) and the performance incidents,
// all written into the log itself, reach a 128 KiB report beside the newest capture, summary and log end; scrubbed,
// nothing repeated, whole records only.
std::string TwoHourTimelineLines(bool ended) {
    namespace TL = AlnVisualTimeline;
    TL::Model m;
    for (std::uint64_t id = 1; id <= 2; ++id) {
        TL::SessionModel& s = m.Session(id);
        s.has_start = true;
        s.start = "t=0.0 wall=2026-11-29T10:00:00Z f=100 sub=300 every=10s v=2";
        for (std::uint64_t i = 0; i < 720; ++i) {
            TL::Checkpoint cp;
            cp[TL::T0] = i * 10000;
            cp[TL::T1] = (i + 1) * 10000;
            cp[TL::F0] = 100 + i * 600;
            cp[TL::F1] = 699 + i * 600;
            cp[TL::Done] = 600;
            cp[TL::Submissions] = 1800;
            cp[TL::Passes] = 121800;
            cp[TL::GdsDispatches] = 79200;
            cp[TL::Missed] = 120;
            cp[TL::Merged] = 1;
            cp[TL::ReadbackWaits] = cp[TL::ReadbackWaitMs] = cp[TL::PresentWaits] = cp[TL::PresentWaitMs] = TL::Unknown;
            s.checkpoints.push_back(cp);
        }
        TL::Anomaly a;
        a.kind = "stale-texture";
        a.key = "0x110a5e1400/41";
        a.confidence = TL::Confidence::Confirmed;
        a.first_ms = a.last_ms = 3600000;
        a.f0 = a.f1 = 216100;
        a.count = 1;
        a.detail = "uid=41 fmt=109 size=8x16 bytes=2048 check=rewritten-table shaders=0xeac28fcc (bound when found) "
                   "C:\\Users\\Zefa Tester\\x";
        s.anomalies.push_back(a);
        if (ended || id == 1) s.end = "t=7200.0 f=432100 reason=off captures=1";
    }
    return TL::Render(m);
}

std::string IncidentBlock(int id, bool severe, double seconds, size_t rows = 6) {
    const std::string p = "P" + std::to_string(id);
    std::string block = "PERFORMANCE INCIDENT BEGIN " + p + "\n";
    block += p + ": " + (severe ? "severe FPS drop" : "FPS drop") + " at " + std::to_string(id * 60) +
             ".0 s of play, guest frames 1-2; target 60.00 FPS\n";
    char result[200];
    std::snprintf(result, sizeof(result), "%s result: %.2f s degraded, recovered at %d.0 s; min 31.0 FPS (1 s)\n", p.c_str(),
                  seconds, id * 60 + 5);
    block += result;
    for (size_t i = 0; i < rows; ++i) block += p + " during +" + std::to_string(i) + ".0 s: 1.0 s: 45.0 FPS, " + std::string(220, 'x') + "\n";
    block += p + " likely cause: GPU buffer readback waits (measured: +2.15 ms a frame)\n";
    return block + "PERFORMANCE INCIDENT END " + p + "\n";
}

void TestTimelineInReport() {
    TempFolder temp;
    const std::string capture = CaptureBlock("session-2-capture", 300);
    const std::string summary = SummaryBlock("session-2", 300);
    const std::string start = "[run] 2026-11-29T10:00:00\n[run] log C:\\Users\\Zefa Tester\\logs\\alienation_001.log\n"
                              "Vulkan: NVIDIA GeForce RTX 4070, driver 566.36\n";
    std::string records = TwoHourTimelineLines(false);
    // Records interleaved with ordinary lines, as the game writes them; one severe incident early in the run.
    std::string body;
    size_t at = 0, n = 0;
    while (at < records.size()) {
        const size_t nl = records.find('\n', at);
        body += records.substr(at, nl + 1 - at);
        at = nl + 1;
        if (++n % 40 == 0) body += Filler(2 * 1024);
        if (n == 100) body += IncidentBlock(1, true, 3.2);
    }
    for (int i = 2; i <= 30; ++i) body += IncidentBlock(i, i % 7 == 0, 1.0 + i % 4) + Filler(1024);
    body += "PERFORMANCE STUTTERS last 60 s: 3 single frames\nPERFORMANCE TRANSITION 2.1 s without a guest frame\n";
    std::string log = start + kGameplaySession + "Visual diagnostics: session 1 started at guest frame 100\n" + body +
                      capture + Filler(20 * 1024) + summary +
                      "Visual diagnostics session, last 60 s: 12 render passes recorded\n" + Filler(100 * 1024) +
                      "Performance incidents this run: 30 (5 severe, 25 warnings, 0 stalls)\n" +
                      "VISUAL DIAGNOSTICS CHECKPOINT S2 t=7200.0-72";
    const fs::path file = WriteLog(temp.path, LogName(1), log, 5);
    PrivateFacts facts;
    facts.user_names = {"Zefa Tester"};
    const auto package = BuildIncidentPackage("Corruption mid-session", FindGameLogs(temp.path, {})[0], SampleFacts(), facts);
    CHECK(package.has_value());
    if (!package) return;
    const std::string& text = package->Value("log_text");
    CHECK(log.size() > 400 * 1024 && text.size() <= kMostLogBytes && text.size() > kMostLogBytes - 2048);
    CHECK(text.starts_with("[run] 2026-11-29T10:00:00\n") && Has(text, "Vulkan: NVIDIA GeForce RTX 4070"));
    CHECK(CountOf(text, AlnVisualTimeline::ReportBegin) == 1 && CountOf(text, kPerformanceReportBegin) == 1);
    CHECK(Has(text, "kind=stale-texture key=0x110a5e1400/41 conf=confirmed n=1") && Has(text, "S1 t=3600.0"));
    CHECK(Has(text, "timeline: session 1 completed (turned off)") && Has(text, "timeline: session 2 interrupted") &&
          Has(text, "the last record was cut off"));
    // The early severe incident survives whole; later ones whole or as one line; the run's totals stay.
    CHECK(Has(text, "PERFORMANCE INCIDENT BEGIN P1\n") && Has(text, "P1: severe FPS drop at 60.0 s") &&
          Has(text, "Performance incidents this run: 30") && Has(text, "PERFORMANCE STUTTERS last 60 s"));
    CHECK(Has(text, "P30: FPS drop") && Has(text, "performance: 30 incident blocks in the log"));
    CHECK(Has(text, capture + summary) && CountOf(text, kVisualDiagnosticsBegin) == 1);
    CHECK(!text.ends_with("VISUAL DIAGNOSTICS CHECKPOINT S2 t=7200.0-72") && !Has(text, "Zefa Tester"));
    // No record twice: the tail no longer holds what the sections hold.
    CHECK(CountOf(text, "PERFORMANCE INCIDENT BEGIN P30\n") <= 1 && CountOf(text, "CHECKPOINT S1 t=7190.0") <= 1);
    CHECK(!Has(text, "Visual diagnostics session, last 60 s"));
    const size_t b = text.find(AlnVisualTimeline::ReportBegin), e = text.find(AlnVisualTimeline::ReportEnd);
    CHECK(b != std::string::npos && e != std::string::npos && b < e);
    if (b != std::string::npos && e != std::string::npos) {
        const std::string inner = text.substr(text.find('\n', b) + 1, e - text.find('\n', b) - 1);
        const AlnVisualTimeline::Model m = AlnVisualTimeline::Parse(inner);
        CHECK(m.sessions.size() == 2 && m.partial_lines == 0 && m.unknown_lines == 0);
        const size_t pb = text.find(kPerformanceReportBegin), pe = text.find(kPerformanceReportEnd);
        std::printf("report from a %zu-byte log with a 2 h timeline and 30 incidents: %zu bytes; timeline %zu bytes, "
                    "performance %zu bytes\n",
                    log.size(), text.size(), e - b, pe - pb);
    }
    CHECK(!package->legacy_log_text.empty() && package->legacy_log_text.size() <= kLegacyLogBytes);
    // Nothing is looked for beside the log.
    CHECK(!fs::exists(temp.path / "alienation_001_visual.txt"));
}

// ALN-5SDHA5: 48 incidents, and the frame of five seconds in one that is short, not severe and in the middle.
void TestWorstFrameInReport() {
    TempFolder temp;
    std::string log = "[run] 2026-11-29T10:00:00\n" + kGameplaySession;
    for (int i = 1; i <= 48; ++i) {
        std::string block = IncidentBlock(i, i % 5 == 0, i == 23 ? 0.2 : 2.0 + i % 4, 18);
        const std::string min_fps = "; min 31.0 FPS (1 s)";
        const size_t at = block.find(min_fps);
        CHECK(at != std::string::npos);
        if (at == std::string::npos) return;
        block.insert(at + min_fps.size(), ", worst frame " + std::string(i == 23 ? "5045.1" : "88.0") + " ms at guest frame 9");
        log += block + Filler(4 * 1024);
    }
    log += "Performance incidents this run: 48 (9 severe, 39 warnings, 0 stalls)\n" + Filler(150 * 1024);
    WriteLog(temp.path, LogName(6), log, 5);
    const auto package = BuildIncidentPackage("Stutter", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
    CHECK(package.has_value());
    if (!package) return;
    const std::string& text = package->Value("log_text");
    CHECK(text.size() <= kMostLogBytes);
    CHECK(Has(text, "PERFORMANCE INCIDENT BEGIN P23\n") && Has(text, "P23 during +17.0 s"));
    CHECK(Has(text, "performance: 48 incident blocks in the log, 2 shown whole, 46 as one line, 0 not listed; "));
    CHECK(Has(text, "P7: FPS drop at 420.0 s of play, guest frames 1-2; 5.0 s degraded, worst frame 88.0 ms; "
                    "likely cause: GPU buffer readback waits\n"));
    const size_t begin = text.find(kPerformanceReportBegin), end = text.find(kPerformanceReportEnd);
    CHECK(begin < end && end != std::string::npos && end - begin <= kPerformanceReportBytes);
}

void TestTimelineMissingAndAbsent() {
    {
        // A session started but the log has no timeline records (a build that wrote them elsewhere): said, not guessed.
        TempFolder temp;
        WriteLog(temp.path, LogName(3), kGameplaySession + "Visual diagnostics: session 1 started at guest frame 9\nError: x\n", 5);
        const auto package = BuildIncidentPackage("Missing timeline", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
        CHECK(package && Has(package->Value("log_text"), "timeline: unavailable: Visual Diagnostics ran but the log holds no"));
    }
    {
        // No Visual Diagnostics, no incident: the whole small log as before, nothing added.
        TempFolder temp;
        WriteLog(temp.path, LogName(4), kGameSession, 5);
        const auto package = BuildIncidentPackage("Plain", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
        CHECK(package && package->Value("log_text") == kGameSession && package->Value("log_clipped") == "no");
    }
    {
        // Without Visual Diagnostics a performance incident still goes in front, once.
        TempFolder temp;
        WriteLog(temp.path, LogName(5), kGameplaySession + IncidentBlock(1, true, 2.5) + Filler(200 * 1024) + "Error: y\n", 5);
        const auto package = BuildIncidentPackage("Slow", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
        CHECK(package && CountOf(package->Value("log_text"), "PERFORMANCE INCIDENT BEGIN P1\n") == 1 &&
              Has(package->Value("log_text"), kPerformanceReportBegin) &&
              !Has(package->Value("log_text"), AlnVisualTimeline::ReportBegin) &&
              package->Value("log_text").ends_with("Error: y\n"));
    }
    {
        // A crash during a long stall: the ongoing lines, the aggregated incidents and the last periodic totals survive.
        const LogDiagnostics d = DiagnosticsOfText(
            "PERFORMANCE INCIDENTS AGGREGATED 600.0-660.0 s: 37 incidents (37 stutter), 0.6 s affected, worst frame 52.1 ms\n"
            "Performance incidents so far: 80 (2 severe, 3 warnings, 75 stutters)\n"
            "PERFORMANCE STALL ONGOING P81: 5.0 s without a guest frame since 700.0 s of play; cause unknown so far\n");
        CHECK(Has(d.performance, "AGGREGATED 600.0-660.0 s: 37 incidents") && Has(d.performance, "80 (2 severe") &&
              Has(d.performance, "P81: 5.0 s without a guest frame"));
        const std::string_view no_blocks[] = {std::string_view(), std::string_view()};
        const std::string tail = "PERFORMANCE STALL ONGOING P81: 5.0 s\nPerformance incidents so far: 80\nError: z\n";
        const std::string text = ComposeReportLog(tail, "", "", d.performance, no_blocks, kMostLogBytes);
        CHECK(CountOf(text, "P81: 5.0 s") == 1 && text.ends_with("Error: z\n"));
    }
    {
        // An incident block cut off by a crash is kept with what it has, and said.
        const LogDiagnostics d = DiagnosticsOfText("PERFORMANCE INCIDENT BEGIN P1\nP1: severe stall at 1.0 s\nP1 before 5.0 s");
        CHECK(Has(d.performance, "P1: severe stall") && Has(d.performance, "was cut off"));
        const std::string tail = "PERFORMANCE INCIDENT BEGIN P1\nP1: severe stall at 1.0 s\nError: crash\n";
        const LogDiagnostics crash = DiagnosticsOfText(tail);
        const std::string_view no_blocks[] = {std::string_view(), std::string_view()};
        const std::string text = ComposeReportLog(tail, "", "", crash.performance, no_blocks, kMostLogBytes);
        CHECK(text.ends_with("Error: crash\n"));
    }
}

// ALN-Q9NHM3: what became of the session's finished missions reaches the report when its lines are long out of the log's end.
void TestMissionTotalsInReport() {
    const std::string old_totals = "UNX missions so far: finished 1 (counted 1, accepted without counting 0, lost 0, open 0)\n";
    const std::string totals = "UNX missions so far: finished 5 (counted 1, accepted without counting 0, lost 4, open 0); submissions 17 "
                               "(accepted 1, refused 16, unanswered 0); XP counted 210000, not counted 293951216; reasons: counted 1, "
                               "invalid_xp 16\n";
    const auto report = [](const std::string& log) {
        TempFolder temp;
        WriteLog(temp.path, LogName(6), log, 5);
        const auto package = BuildIncidentPackage("League", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
        return package ? package->Value("log_text") : std::string();
    };
    const std::string filler = Filler(200 * 1024);
    const std::string whole = report(kGameplaySession + filler + old_totals + filler + totals + IncidentBlock(1, true, 2.5) + filler + "Error: z\n");
    CHECK(whole.size() <= kMostLogBytes && whole.ends_with("Error: z\n") && CountOf(whole, totals) == 1);
    CHECK(whole.find(totals) < whole.find(kPerformanceReportBegin) && !Has(whole, old_totals));
    const std::string near_end = report(kGameplaySession + filler + old_totals + filler + totals + "Error: z\n");
    CHECK(CountOf(near_end, totals) == 1 && near_end.ends_with(totals + "Error: z\n") && !Has(near_end, old_totals));
    CHECK(!Has(report(kGameplaySession + filler + "Error: z\n"), "UNX missions"));
    const std::string endless = "UNX missions so far: " + std::string(5000, 'x') + "\n";
    const std::string bounded = report(kGameplaySession + filler + endless + filler + "Error: z\n");
    CHECK(Has(bounded, "UNX missions so far: xxx") && !Has(bounded, std::string(1100, 'x')) && bounded.size() <= kMostLogBytes);
}

void TestComposeOrderAndBudget() {
    // Everything at its largest: sections in the log's order, the end of the log kept, what does not fit named.
    const std::string start = "[run] start\n" + Filler(20 * 1024, "Start");
    const std::string performance = std::string(kPerformanceReportBegin) + "\n" + Filler(15 * 1024, "Perf") + kPerformanceReportEnd + "\n";
    const std::string timeline = std::string(AlnVisualTimeline::ReportBegin) + "\n" + Filler(19 * 1024, "Tl") + AlnVisualTimeline::ReportEnd + "\n";
    const std::string capture = CaptureBlock("big", 600), summary = SummaryBlock("big", 600);
    const std::string_view blocks[] = {capture, summary};
    const std::string tail = Filler(300 * 1024, "Tail") + "Error: end\n";
    const std::string text = ComposeReportLog(tail, start, timeline, performance, blocks, kMostLogBytes);
    CHECK(text.size() <= kMostLogBytes && text.starts_with("[run] start\n") && text.ends_with("Error: end\n"));
    const size_t p = text.find(kPerformanceReportBegin), t = text.find(AlnVisualTimeline::ReportBegin);
    CHECK(p != std::string::npos && t != std::string::npos && p < t);
    CHECK(text.size() - text.find("Tail: line ") >= kMostLogBytes / 5 - 1024);
    std::printf("compose at the limits: %zu bytes; %s\n", text.size(),
                Has(text, "Bug Report: left out") ? text.substr(text.find("Bug Report: left out"), 120).c_str() : "nothing left out");
}

// A log of exactly `bytes` bytes of whole lines; the last line may be long.
std::string SizedLog(size_t bytes) {
    std::string log = kGameplaySession;
    const std::string line = "Runtime: line with startup, hardware and driver details\n";
    while (log.size() + line.size() <= bytes) log += line;
    const size_t remain = bytes - log.size();
    if (remain == 1) {
        log += '\n';
    } else if (remain >= 2) {
        log += 'Z';
        log.append(remain - 2, 'x');
        log += '\n';
    }
    return log;
}

// The same with three-byte characters in most lines, so truncation can split one.
std::string Utf8SizedLog(size_t bytes) {
    std::string log = kGameplaySession;
    const std::string line = "\xE2\x82\xAC\xE2\x82\xAC\xE2\x82\xAC\xE2\x82\xAC\xE2\x82\xAC\xE2\x82\xAC\n";
    while (log.size() + line.size() + 2 <= bytes) log += line;
    size_t remain = bytes - log.size();
    while (remain >= 4) {
        log += "\xE2\x82\xAC";
        remain -= 3;
    }
    if (remain > 1) log.append(remain - 1, 'x');
    log += '\n';
    return log;
}

bool ValidUtf8(std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        size_t length = 0;
        if (lead < 0x80) {
            length = 1;
        } else if ((lead & 0xE0) == 0xC0) {
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
        } else {
            return false;
        }
        if (i + length > text.size()) return false;
        for (size_t j = 1; j < length; ++j) {
            if ((static_cast<unsigned char>(text[i + j]) & 0xC0) != 0x80) return false;
        }
        i += length;
    }
    return true;
}

void TestPadTraceBoundedInReport() {
    std::string log = "Error: before the traces\n";
    for (int i = 0; i < 2000; ++i) log += "PadTrace: t=" + std::to_string(100000 + i) + " ms, pid 1, player 1, window focused: +0 down r1\n";
    log += "Error: after the traces\n";
    const std::string_view no_blocks[] = {std::string_view(), std::string_view()};
    const std::string text = ComposeReportLog(log, "", "", "", no_blocks, kMostLogBytes);
    CHECK(Has(text, "Error: before the traces") && text.ends_with("Error: after the traces\n"));
    CHECK(Has(text, "t=101999 ms") && !Has(text, "t=100000 ms") && text.size() < 9 * 1024);
}

// Exactly below, at and above both report sizes. The production builder and its 64 KiB fallback
// must keep whole lines and valid UTF-8, never more than their limits.
void TestReportExactByteBoundaries() {
    const size_t sizes[] = {kLegacyLogBytes - 1, kLegacyLogBytes, kLegacyLogBytes + 1, kMostLogBytes - 1,
                            kMostLogBytes, kMostLogBytes + 1};
    for (const size_t size : sizes) {
        TempFolder temp;
        const std::string log = SizedLog(size);
        CHECK(log.size() == size);
        WriteLog(temp.path, LogName(1), log, 5);
        const auto package = BuildIncidentPackage("Boundary check", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
        CHECK(package.has_value());
        if (!package) continue;
        const std::string& text = package->Value("log_text");
        CHECK(text.size() <= kMostLogBytes);
        CHECK(text.ends_with("\n"));
        if (size <= kMostLogBytes) {
            CHECK(text == log);
            CHECK(package->Value("log_clipped") == "no");
        } else {
            CHECK(text.size() > kMostLogBytes - 256);
            CHECK(text.ends_with(log.substr(log.rfind('\n', log.size() - 2) + 1)));
            CHECK(package->Value("log_clipped") == "yes");
        }
        CHECK(ValidUtf8(text));
        if (text.size() > kLegacyLogBytes) {
            CHECK(!package->legacy_log_text.empty());
            CHECK(package->legacy_log_text.size() <= kLegacyLogBytes);
            CHECK(package->legacy_log_text.size() > kLegacyLogBytes - 128);
            CHECK(package->legacy_log_text.ends_with("\n") && ValidUtf8(package->legacy_log_text));
        } else {
            CHECK(package->legacy_log_text.empty());
        }
        const net::Json body = IncidentRequestBody(*package);
        const std::string serialized = body.dump();
        CHECK(body["log_text"].as_string() == text);
        CHECK(serialized.size() > text.size() && serialized.size() < 288 * 1024);
    }
}

// Three-byte characters at the same limits: truncation starts on a line boundary and never
// leaves half a character in the log text or in the legacy fallback.
void TestReportUtf8Boundaries() {
    const std::string dense = [] {
        std::string text;
        while (text.size() < 300) text += "\xE2\x82\xAC";
        return text;
    }();
    CHECK(ValidUtf8(LastBytes(dense, 10)));
    const size_t sizes[] = {kMostLogBytes - 1, kMostLogBytes, kMostLogBytes + 1};
    for (const size_t size : sizes) {
        TempFolder temp;
        const std::string log = Utf8SizedLog(size);
        CHECK(log.size() == size && ValidUtf8(log));
        WriteLog(temp.path, LogName(1), log, 5);
        const auto package = BuildIncidentPackage("UTF-8 boundary", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
        CHECK(package.has_value());
        if (!package) continue;
        const std::string& text = package->Value("log_text");
        CHECK(text.size() <= kMostLogBytes && ValidUtf8(text) && text.ends_with("\n"));
        if (size <= kMostLogBytes) CHECK(text == log);
        CHECK(!package->legacy_log_text.empty() && package->legacy_log_text.size() <= kLegacyLogBytes &&
              ValidUtf8(package->legacy_log_text) && package->legacy_log_text.ends_with("\n"));
        const net::Json body = IncidentRequestBody(*package);
        CHECK(body["log_text"].as_string() == text);
        CHECK(body.dump().find("\xE2\x82\xAC") != std::string::npos);
    }
    {
        TempFolder temp;
        WriteLog(temp.path, LogName(1), kGameSession, 5);
        ReportFacts facts = SampleFacts();
        facts.operating_system = std::string(100, 'L') + " ";
        const auto package = BuildIncidentPackage("Long OS", FindGameLogs(temp.path, {})[0], facts, {});
        CHECK(package && package->Value("operating_system").size() == 64);
    }
}

// Startup and hardware lines, a performance incident, the last capture and summary, the F3
// problem marker, automatic resource and indirect samples, the session markers and a device
// loss all reach a 128 KiB report from a long session; the legacy 64 KiB text keeps the recent
// evidence and nothing is repeated.
void TestReportRetainsDiagnosticEvidence() {
    TempFolder temp;
    const std::string start = "[run] 2026-11-29T18:00:00\nLauncher: build 0.2.2\n"
                              "GPU: Vulkan device NVIDIA GeForce RTX 4070 (NVIDIA 621.1.0.0, Vulkan 1.4.357)\n"
                              "Settings: 2560x1080, 60 FPS\n";
    const std::string capture = CaptureBlock("report-capture", 12);
    const std::string summary = SummaryBlock("report-session", 12);
    const std::string marker = "VISUAL DIAGNOSTICS PROBLEM MARKER S2 linked=S1 gap=1.2 s\n";
    const std::string resource = "VISUAL DIAGNOSTICS RESOURCE SAMPLE S1 uid 2605 0x110a56f100 8x16 "
                                 "R32G32B32A32Sfloat 2048 bytes: uploads 115\n";
    const std::string indirect = "VISUAL DIAGNOSTICS INDIRECT SAMPLE S1 f23557-23560 dispatch cs 0x934e0832 "
                                 "args 0x1074b8a900 <- writer binding cs 0x934e0832: groups 1x1x1\n";
    std::string log = start + kGameplaySession + IncidentBlock(1, true, 2.5) + capture + summary +
                      Filler(600 * 1024) + "VISUAL DIAGNOSTICS SESSION END S1 t=332.6 f=21214 reason=off captures=34\n" +
                      "VISUAL DIAGNOSTICS SESSION BEGIN S2 t=0.0 wall=2026-11-29T18:17:46Z f=21283 sub=21282 every=10s v=2\n" +
                      marker + resource + indirect +
                      "GPU device lost: first detected in vkWaitSemaphores (semwait), result -4, draw tick 211382\n" +
                      "Error: the last line\n";
    WriteLog(temp.path, LogName(1), log, 5);
    const auto package = BuildIncidentPackage("Long session evidence", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
    CHECK(package.has_value());
    if (!package) return;
    const std::string& text = package->Value("log_text");
    CHECK(text.size() <= kMostLogBytes && text.size() > kMostLogBytes - 2048);
    CHECK(text.starts_with("[run] 2026-11-29T18:00:00\n") && Has(text, "GPU: Vulkan device NVIDIA GeForce RTX 4070"));
    CHECK(Has(text, "PERFORMANCE INCIDENT BEGIN P1\n") && CountOf(text, "PERFORMANCE INCIDENT BEGIN P1\n") == 1);
    CHECK(Has(text, capture) && Has(text, summary));
    CHECK(CountOf(text, kVisualDiagnosticsBegin) == 1 && CountOf(text, kVisualSummaryBegin) == 1);
    CHECK(Has(text, marker) && Has(text, resource) && Has(text, indirect));
    CHECK(CountOf(text, marker) == 1 && Has(text, "VISUAL DIAGNOSTICS SESSION END S1") &&
          Has(text, "VISUAL DIAGNOSTICS SESSION BEGIN S2"));
    CHECK(text.find(capture) < text.find(marker) && text.find(marker) < text.find("GPU device lost"));
    CHECK(text.ends_with("Error: the last line\n"));
    CHECK(!Has(text, "\r") && ValidUtf8(text));

    const std::string& legacy = package->legacy_log_text;
    CHECK(!legacy.empty() && legacy.size() <= kLegacyLogBytes && legacy.ends_with("Error: the last line\n"));
    CHECK(Has(legacy, marker) && Has(legacy, resource) && Has(legacy, indirect) && Has(legacy, "GPU device lost"));
    CHECK(Has(legacy, "VISUAL DIAGNOSTICS SESSION BEGIN S2") && Has(legacy, "VISUAL DIAGNOSTICS SESSION END S1"));
    CHECK(ValidUtf8(legacy));

    const std::string body = IncidentRequestBody(*package).dump();
    CHECK(Has(body, "PERFORMANCE INCIDENT BEGIN P1") && Has(body, "GPU device lost"));
    CHECK(body.size() < 288 * 1024);
}

void TestReportFromLongGameplayLog() {
    TempFolder temp;
    const std::string capture = CaptureBlock("late-capture", 8);
    const std::string summary = SummaryBlock("late-session", 8);
    std::string log = kGameplaySession + Filler(2 * 1024 * 1024) + capture + Filler(20 * 1024) + summary +
                      Filler(300 * 1024) + "GPU device lost: first detected in vkWaitSemaphores (semwait)\n" +
                      "Error: tail\n";
    WriteLog(temp.path, LogName(1), log, 5);
    const auto package = BuildIncidentPackage("Two hours of play", FindGameLogs(temp.path, {})[0], SampleFacts(), {});
    CHECK(package.has_value());
    if (!package) return;
    const std::string& text = package->Value("log_text");
    CHECK(text.size() <= kMostLogBytes && text.ends_with("Error: tail\n"));
    CHECK(Has(text, capture) && Has(text, summary) && Has(text, "GPU device lost"));
    CHECK(CountOf(text, kVisualDiagnosticsBegin) == 1 && CountOf(text, kVisualSummaryBegin) == 1);
    CHECK(package->Value("log_clipped") == "yes");
    CHECK(!package->legacy_log_text.empty() && package->legacy_log_text.size() <= kLegacyLogBytes);
}

void TestVisualDiagnosticsLimits() {
    CHECK(LastVisualDiagnostics("nothing here\n").empty());
    CHECK(LastVisualDiagnostics(std::string(kVisualDiagnosticsBegin) + "\nno end\n").empty());
    // Text between markers larger than a capture can be is not a capture.
    const std::string oversized = std::string(kVisualDiagnosticsBegin) + "\n" +
                                  std::string(kMostVisualDiagnosticsBytes, 'x') + "\n" + kVisualDiagnosticsEnd + "\n";
    CHECK(LastVisualDiagnostics(oversized).empty());
    const std::string block = CaptureBlock("only", 3);
    CHECK(LastVisualDiagnostics("before\n" + block + "after\n") == block);
    // Nothing to add, or a block that would not leave room for the log's end, leaves the tail as it was.
    const std::string scrubbed = Filler(100 * 1024);
    CHECK(WithVisualDiagnostics(scrubbed, "", kMostLogBytes) == LastBytes(scrubbed, kMostLogBytes));
    CHECK(WithVisualDiagnostics(scrubbed, std::string(kMostLogBytes, 'b'), kMostLogBytes) ==
          LastBytes(scrubbed, kMostLogBytes));
    const std::string with = WithVisualDiagnostics(scrubbed, block, kMostLogBytes);
    CHECK(with.starts_with(block) && with.size() <= kMostLogBytes && scrubbed.ends_with(with.substr(block.size())));
}

void TestPreviewIsTheRequest() {
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameSession + "Lobby sees 203.0.113.7\n", 5);
    const auto logs = FindGameLogs(temp.path, {});
    const auto package = BuildIncidentPackage("  It froze at 203.0.113.9\nTwice.  ", logs[0], SampleFacts(), Facts());
    CHECK(package.has_value());
    if (!package) return;
    // Sending without a preview builds the same report the preview would have shown.
    const auto direct = BuildIncidentPackage("  It froze at 203.0.113.9\nTwice.  ", logs[0], SampleFacts(), Facts());
    CHECK(direct && IncidentRequestBody(*direct).dump() == IncidentRequestBody(*package).dump());
    const net::Json body = IncidentRequestBody(*package);
    const std::string preview = IncidentPreviewText(*package);
    CHECK(body.members().size() == package->fields.size());
    for (const IncidentField& field : package->fields) {
        CHECK(body[field.key].as_string() == field.value);
        CHECK(field.value.empty() || Has(preview, field.value));
        CHECK(Has(preview, field.label));
    }
    CHECK(package->Value("description") == "It froze at <ipv4>\nTwice.");
    CHECK(Has(package->Value("log_text"), "Lobby sees <ipv4>"));
    CHECK(!Has(preview, "203.0.113"));
    CHECK(!Has(body.dump(), "203.0.113"));
    const char* const wanted[] = {"description", "launcher_version", "game_build", "game_version", "cusa", "operating_system", "log_file", "log_clipped", "log_text"};
    CHECK(body.members().size() == std::size(wanted));
    for (const char* key : wanted) CHECK(body.has(key));

    // One way to build a report: an open preview is sent as shown, and otherwise Send builds it the same way.
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    const size_t build = page.find("BuildIncidentPackage(");
    CHECK(build != std::string::npos && page.find("BuildIncidentPackage(", build + 1) == std::string::npos);
    CHECK(Has(page, "previewed_ = BuildPackage(facts);"));
    CHECK(Has(page, "preview_text_ = IncidentPreviewText(*previewed_);"));
    CHECK(Has(page, "package = previewed_ ? previewed_ : BuildPackage(facts);"));
    CHECK(Has(page, "FileIncident(config, user_dir, net::kOnlineGame, *package)"));
    CHECK(page.find("IncidentRequestBody") == std::string::npos);
    // Only a running delivery holds Send back; a bad draft is answered when it is pressed.
    CHECK(CountOf(page, "ImGui::BeginDisabled(sending);") == 4 && !Has(page, "BeginDisabled(!previewed_"));
    CHECK(!Has(page, "problem != DraftProblem::kNone ||"));
    CHECK(CountOf(page, "if (!AcceptDraft()) return;") == 2);
}

void TestPreviewButton() {
    CHECK(std::string(PreviewButtonText(false)) == "Open preview");
    CHECK(std::string(PreviewButtonText(true)) == "Close preview");
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    CHECK(Has(page, "PreviewButtonText(previewed_ != nullptr)"));
    CHECK(Has(page, "if (previewed_) {\n        ForgetPreview();\n        return;\n    }"));
}

void TestPageStackPairs() {
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    for (const auto& [open, close] : {std::pair{"ImGui::PushID(", "ImGui::PopID()"}, std::pair{"ImGui::PushFont(", "ImGui::PopFont()"},
                                      std::pair{"ImGui::PushStyleColor(", "ImGui::PopStyleColor()"},
                                      std::pair{"ImGui::BeginDisabled(", "ImGui::EndDisabled()"}}) {
        CHECK(CountOf(page, open) == CountOf(page, close));
    }
    // A table opens inside the first ui.Row and closes in ui.EndRows, and it must find its own ID on top of the stack then, so a
    // row's control pushes its ID only after ui.Row has run.
    const size_t logs = page.find("void IncidentPage::DrawLogs(");
    const size_t loop = page.find("for (size_t i = 0; i < logs_.size(); ++i) {", logs);
    const size_t row = page.find("ui.RowLeft(", loop), control = page.find("ui.RowControl();", loop);
    const size_t push = page.find("ImGui::PushID(", loop), pop = page.find("ImGui::PopID();", loop);
    const size_t end_rows = page.find("ui.EndRows();", loop);
    CHECK(logs != std::string::npos && loop != std::string::npos);
    CHECK(row < control && control < push && push < pop && pop < end_rows);
    CHECK(page.find("return;", loop) == std::string::npos || page.find("return;", loop) > end_rows);
}

void TestDraftChecks() {
    CHECK(kFewestDescriptionCharacters == 10);
    CHECK(CheckDraft("", true) == DraftProblem::kDescriptionTooShort);
    CHECK(CheckDraft("  \n\t ", true) == DraftProblem::kDescriptionTooShort);
    CHECK(CheckDraft(std::string(40, ' '), true) == DraftProblem::kDescriptionTooShort);
    CHECK(CheckDraft("123456789", true) == DraftProblem::kDescriptionTooShort);
    CHECK(CheckDraft(" \n 123456789 \t\n ", true) == DraftProblem::kDescriptionTooShort);
    CHECK(CheckDraft("1234567890", true) == DraftProblem::kNone);
    CHECK(CheckDraft("  1234567890  ", true) == DraftProblem::kNone);
    CHECK(CheckDraft("It froze, twice", false) == DraftProblem::kNoLog);
    CHECK(CheckDraft("123456789", false) == DraftProblem::kDescriptionTooShort);
    std::string accents;
    for (int i = 0; i < 9; ++i) accents += "\xC3\xA9";
    CHECK(CheckDraft(accents, true) == DraftProblem::kDescriptionTooShort);
    CHECK(CheckDraft(accents + "\xC3\xA9", true) == DraftProblem::kNone);
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    CHECK(kFewestDescriptionCharacters == 10);
    CHECK(Has(page, "\"Please describe the problem, minimum 10 characters\""));
    CHECK(!Has(page, "Describe the problem") && !Has(page, "Preview the report"));
    CHECK(Has(page, "\"1. Report the problem\""));
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameSession, 5);
    const GameLog log = FindGameLogs(temp.path, {})[0];
    CHECK(!BuildIncidentPackage(" \n", log, SampleFacts(), {}).has_value());
    GameLog gone = log;
    gone.path = temp.path / "removed.log";
    CHECK(!BuildIncidentPackage("It froze", gone, SampleFacts(), {}).has_value());
}

void TestDescriptionLimit() {
    CHECK(BytesOfCharacters("abc", 2) == 2 && BytesOfCharacters("abc", 5) == 3 && BytesOfCharacters("", 5) == 0);
    CHECK(BytesOfCharacters("\xC3\xA9\xC3\xA9", 1) == 2);
    CHECK(BytesOfCharacters("\xF0\x9F\x90\x89x", 1) == 4);
    CHECK(CountCharacters("\xC3\xA9\xF0\x9F\x90\x89x") == 3);
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameSession, 5);
    const GameLog log = FindGameLogs(temp.path, {})[0];
    std::string text;
    for (size_t i = 0; i < kMostDescriptionCharacters + 20; ++i) text += "\xC3\xA9";
    const auto package = BuildIncidentPackage(text, log, SampleFacts(), {});
    CHECK(package && CountCharacters(package->Value("description")) == kMostDescriptionCharacters);
}

void TestLogListText() {
    std::tm date{};
    date.tm_year = 2026 - 1900;
    date.tm_mon = 10;
    date.tm_mday = 5;
    date.tm_hour = 3;
    date.tm_min = 51;
    date.tm_isdst = -1;
    const std::time_t written = std::mktime(&date);
    CHECK(LogDateText(written) == "Nov 5, 2026 03:51");
    CHECK(LogSizeText(184 * 1024) == "184 KB");
    CHECK(LogSizeText(10) == "1 KB");
    CHECK(LogSizeText(1536 * 1024) == "1.5 MB");
}

void TestOutcomes() {
    CHECK(IncidentOutcomeOf("ok") == IncidentOutcome::kSent);
    CHECK(IncidentOutcomeOf("incident_hourly_limit") == IncidentOutcome::kRecentLimit);
    CHECK(IncidentOutcomeOf("incident_daily_limit") == IncidentOutcome::kDailyLimit);
    CHECK(IncidentOutcomeOf("limit") == IncidentOutcome::kRecentLimit);
    CHECK(std::string(IncidentLimitTitle(IncidentOutcome::kRecentLimit)) == "Too many reports were sent recently");
    CHECK(std::string(IncidentLimitTitle(IncidentOutcome::kDailyLimit)) == "Daily report limit reached");
    CHECK(IncidentLimitTitle(IncidentOutcome::kSent) == nullptr);
    CHECK(IncidentOutcomeOf("bad_request") == IncidentOutcome::kRefused);
    CHECK(IncidentOutcomeOf("too_large") == IncidentOutcome::kRefused);
    CHECK(IncidentOutcomeOf(net::kUnreachable) == IncidentOutcome::kUnreachable);
    CHECK(IncidentOutcomeOf(net::kLinkLost) == IncidentOutcome::kUnreachable);
    CHECK(IncidentOutcomeOf("timeout") == IncidentOutcome::kUnreachable);
    CHECK(IncidentOutcomeOf("internal") == IncidentOutcome::kServiceError);
    CHECK(IncidentOutcomeOf("unauthorized") == IncidentOutcome::kServiceError);
}

void TestLimitsKeepTheDraft() {
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    const size_t collect = page.find("void IncidentPage::CollectDelivery()");
    const size_t forget = page.find("void IncidentPage::ForgetPreview()");
    CHECK(collect != std::string::npos && collect < forget);
    const std::string collected = page.substr(collect, forget - collect);
    const size_t sent = collected.find("if (result_->outcome == IncidentOutcome::kSent) {");
    const size_t cleared = collected.find("description_[0] = ");
    CHECK(sent != std::string::npos && sent < cleared && cleared != std::string::npos);
    CHECK(CountOf(page, "description_[0] = ") == 1);
    CHECK(!Has(collected, "selected_") && !Has(collected, "FindLogs"));
    CHECK(Has(page, "IncidentLimitTitle(result_->outcome), \"Please try again later\""));
}

void TestResultComesIntoView() {
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    CHECK(CountOf(page, "bring_result_into_view_ = true;") == 4);
    const size_t collect = page.find("void IncidentPage::CollectDelivery()");
    const size_t send = page.find("void IncidentPage::Send(");
    const size_t draw = page.find("void IncidentPage::DrawSend(");
    CHECK(page.find("bring_result_into_view_ = true;", collect) < page.find("void IncidentPage::ForgetPreview()"));
    CHECK(page.find("bring_result_into_view_ = true;", send) < draw);
    const size_t result = page.find("DrawResult(ui);", draw);
    const size_t scroll = page.find("if (std::exchange(bring_result_into_view_, false)) ImGui::SetScrollHereY(1.0f);", draw);
    CHECK(result != std::string::npos && scroll != std::string::npos && result < scroll);
}

void TestNoQuotaOnThePage() {
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    for (const char* text : {"daily", "online account", "your address", "Online Play", "remaining", "per day", "per hour"}) {
        CHECK(!Has(page, text));
    }
}

const std::string kReceipt(64, 'a');

IncidentPackage SamplePackage() {
    IncidentPackage package;
    package.fields = {{"description", "Description", "It froze"}, {"launcher_version", "Launcher version", "0.9.3"},
                      {"game_build", "Game build", "CUSA04430 1.00"}, {"game_version", "Game version", "1.00"},
                      {"cusa", "CUSA", "CUSA04430"}, {"operating_system", "Operating system", "Windows 11 (build 26200)"},
                      {"log_file", "Selected log", "alienation_186.log"}, {"log_clipped", "Log shortened to its end", "no"},
                      {"log_text", "Log after privacy filtering", "Launcher: shown\n"}};
    return package;
}

TrackedReport Tracked(const std::string& ticket, int64_t submitted_at) {
    return TrackedReportOf(SamplePackage(), {IncidentOutcome::kSent, ticket, kReceipt, submitted_at});
}

ReportStatus StatusOf(const std::string& ticket, const std::string& status, int64_t updated_at, const std::string& version = {},
                      const std::string& message = {}) {
    return {ticket, status, updated_at, version, message, {}};
}

void TestSentReportIsRemembered() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    {
        ReportHistory history(file);
        history.Load();
        CHECK(history.reports().empty());
        CHECK(history.Add(Tracked("ALN-AAAAAA", 1000)));
        CHECK(history.Add(Tracked("ALN-BBBBBB", 3000)));
        CHECK(history.Add(Tracked("ALN-CCCCCC", 2000)));
    }
    ReportHistory restarted(file);
    restarted.Load();
    CHECK(restarted.reports().size() == 3);
    if (restarted.reports().size() != 3) return;
    CHECK(restarted.reports()[0].ticket == "ALN-BBBBBB" && restarted.reports()[1].ticket == "ALN-CCCCCC");
    const TrackedReport& report = restarted.reports()[2];
    CHECK(report.ticket == "ALN-AAAAAA" && report.receipt == kReceipt && report.submitted_at == 1000);
    CHECK(report.description == "It froze" && report.log_file == "alienation_186.log");
    CHECK(report.launcher_version == "0.9.3" && report.game_build == "CUSA04430 1.00" && report.cusa == "CUSA04430");
    CHECK(report.operating_system == "Windows 11 (build 26200)");
    CHECK(report.status == "new" && report.status_updated_at == 1000 && !report.unseen);

    const std::string saved = ReadAll(file);
    CHECK(Has(saved, kReceipt) && !Has(saved, "Launcher: shown") && !Has(saved, "account") && !Has(saved, "secret"));
    CHECK(!fs::exists(fs::path(file).concat(".new")));
}

void TestReportsWithLongPaths() {
    TempFolder temp;
    CHECK(long_paths_enable());
    for (const size_t length : LongPathLengths()) {
        const LongFolder folder(temp.path, length, std::string("/alienation_001.log").size(), fs::path(u8"com espa\u00e7os"));
        const fs::path log = WriteLog(folder.path, LogName(1), kGameSession, 1);
        CHECK(log.native().size() == length);
        const std::vector<GameLog> logs = FindGameLogs(folder.path, {});
        CHECK(Names(logs) == std::vector<std::string>{LogName(1)});
        const auto package = logs.empty() ? std::nullopt : BuildIncidentPackage("Long path", logs[0], SampleFacts(), {});
        CHECK(package && package->Value("log_text") == kGameSession);
        const fs::path file = folder.path / kReportHistoryFile;
        {
            ReportHistory history(file);
            history.Load();
            CHECK(history.Add(Tracked("ALN-AAAAAA", 1000)));
        }
        ReportHistory restarted(file);
        restarted.Load();
        CHECK(restarted.reports().size() == 1 && !fs::exists(fs::path(file).concat(".new")));
    }
}

void TestHistoryIsBounded() {
    TempFolder temp;
    ReportHistory history(temp.path / kReportHistoryFile);
    for (int i = 0; i < int(kMostTrackedReports) + 5; ++i) history.Add(Tracked("ALN-" + std::to_string(100000 + i), i));
    CHECK(history.reports().size() == kMostTrackedReports);
    CHECK(history.reports().front().submitted_at == int64_t(kMostTrackedReports) + 4 && history.reports().back().submitted_at == 5);
    const net::Json request = IncidentStatusRequest(history.reports());
    CHECK(request["reports"].size() == kMostTrackedReports);
    CHECK(Has(ReadAll(kSource / "server" / "lobby" / "src" / "incidents.js"), "statusBatch: " + std::to_string(kMostTrackedReports) + ","));
}

void TestHistorySaveFailureKeepsThePrevious() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    ReportHistory history(file);
    CHECK(history.Add(Tracked("ALN-AAAAAA", 1000)));
    const std::string before = ReadAll(file);
    fs::create_directory(fs::path(file).concat(".new"));
    CHECK(!history.Add(Tracked("ALN-BBBBBB", 2000)));
    CHECK(history.reports().size() == 2);
    CHECK(ReadAll(file) == before);

    ReportHistory unwritable(temp.path / kReportHistoryFile / "nested" / kReportHistoryFile);
    CHECK(!unwritable.Add(Tracked("ALN-CCCCCC", 3000)));
    CHECK(unwritable.reports().size() == 1);
}

void TestDamagedHistoryIsSetAside() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    for (const char* text : {"{\"reports\": [{\"ticket\"", "not json", "[]", "{}"}) {
        std::ofstream(file, std::ios::binary) << text;
        ReportHistory history(file);
        history.Load();
        CHECK(history.reports().empty());
        CHECK(!fs::exists(file));
        CHECK(ReadAll(fs::path(file).concat(".damaged")) == text);
        CHECK(history.Add(Tracked("ALN-AAAAAA", 1000)));
        fs::remove(file);
    }
    std::ofstream(file, std::ios::binary) << "{\"reports\": [{\"ticket\": \"ALN-AAAAAA\"}, {\"receipt\": \"x\"}]}";
    ReportHistory partial(file);
    partial.Load();
    CHECK(partial.reports().empty());
}

void TestStatusChangesMarkAReportUpdated() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    ReportHistory history(file);
    history.Add(Tracked("ALN-AAAAAA", 1000));

    CHECK(!history.Apply({StatusOf("ALN-AAAAAA", "new", 1000)}));
    CHECK(!history.HasUnseen());

    CHECK(history.Apply({StatusOf("ALN-AAAAAA", "investigating", 2000, "", "Looking at it")}));
    CHECK(history.HasUnseen());
    CHECK(history.reports()[0].status == "investigating" && history.reports()[0].player_message == "Looking at it");
    CHECK(history.reports()[0].status_updated_at == 2000);
    CHECK(history.MarkSeen("ALN-AAAAAA"));
    CHECK(!history.HasUnseen() && !history.MarkSeen("ALN-AAAAAA"));
    CHECK(!history.Apply({StatusOf("ALN-AAAAAA", "investigating", 2000, "", "Looking at it")}));

    CHECK(history.Apply({StatusOf("ALN-AAAAAA", "fixed", 3000, "0.9.3")}));
    CHECK(history.HasUnseen() && history.reports()[0].fixed_version == "0.9.3" && history.reports()[0].player_message.empty());
    CHECK(history.Save());

    ReportHistory restarted(file);
    restarted.Load();
    CHECK(restarted.HasUnseen());
    restarted.MarkSeen("ALN-AAAAAA");
    CHECK(restarted.Save());
    ReportHistory again(file);
    again.Load();
    CHECK(!again.HasUnseen() && again.reports()[0].status == "fixed");

    CHECK(!history.Apply({}));
    CHECK(!history.Apply({StatusOf("ALN-ZZZZZZ", "fixed", 9000)}));
    CHECK(!history.Apply({StatusOf("ALN-AAAAAA", "something_new", 9000)}));
    CHECK(history.reports()[0].status == "fixed" && history.reports()[0].status_updated_at == 3000);
}

void TestDeveloperReplyIsKeptApartFromAStatusChange() {
    TempFolder temp;
    ReportHistory history(temp.path / kReportHistoryFile);
    history.Add(Tracked("ALN-AAAAAA", 1000));
    history.Add(Tracked("ALN-BBBBBB", 2000));
    CHECK(!history.HasUnseen() && !history.HasUnseenMessage() && history.NextUnseen().empty());

    // A status without a message is an update, never a reply.
    CHECK(history.Apply({StatusOf("ALN-AAAAAA", "investigating", 3000)}));
    CHECK(history.HasUnseen() && !history.HasUnseenMessage());

    // reports() is newest first: [0] is ALN-BBBBBB.
    CHECK(history.Apply({StatusOf("ALN-BBBBBB", "investigating", 3500, "", "Please send a newer log")}));
    CHECK(history.HasUnseenMessage() && history.reports()[0].message_unseen && !history.reports()[1].message_unseen);

    // The reply leads even though the other report changed later.
    CHECK(history.Apply({StatusOf("ALN-AAAAAA", "fixed", 9000, "0.2.0")}));
    CHECK(history.NextUnseen() == "ALN-BBBBBB");
    CHECK(history.MarkSeen("ALN-BBBBBB"));
    CHECK(!history.HasUnseenMessage() && history.HasUnseen() && history.NextUnseen() == "ALN-AAAAAA");
    CHECK(!history.MarkSeen("ALN-BBBBBB"));

    // The same message under a new status is not new again; a changed message is, and a removed one ends the reply.
    CHECK(history.Apply({StatusOf("ALN-BBBBBB", "fixed", 9500, "0.2.0", "Please send a newer log")}));
    CHECK(history.reports()[0].unseen && !history.reports()[0].message_unseen);
    CHECK(history.MarkSeen("ALN-BBBBBB"));
    CHECK(history.Apply({StatusOf("ALN-BBBBBB", "fixed", 9600, "0.2.0", "Thanks, it is fixed")}));
    CHECK(history.reports()[0].message_unseen);
    CHECK(history.Apply({StatusOf("ALN-BBBBBB", "fixed", 9700, "0.2.0", "")}));
    CHECK(!history.reports()[0].message_unseen && history.reports()[0].unseen);

    // Two plain updates: the most recently updated leads.
    ReportHistory two(temp.path / "two.json");
    two.Add(Tracked("ALN-AAAAAA", 1000));
    two.Add(Tracked("ALN-BBBBBB", 2000));
    two.Apply({StatusOf("ALN-AAAAAA", "investigating", 5000), StatusOf("ALN-BBBBBB", "investigating", 4000)});
    CHECK(two.NextUnseen() == "ALN-AAAAAA");
    two.MarkSeen("ALN-AAAAAA");
    CHECK(two.NextUnseen() == "ALN-BBBBBB");
    two.MarkSeen("ALN-BBBBBB");
    CHECK(!two.HasUnseen() && two.NextUnseen().empty());
}

void TestReplyStateSurvivesARestart() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    {
        ReportHistory history(file);
        history.Add(Tracked("ALN-AAAAAA", 1000));
        history.Add(Tracked("ALN-BBBBBB", 2000));
        history.Apply({StatusOf("ALN-AAAAAA", "investigating", 3000, "", "We are looking"), StatusOf("ALN-BBBBBB", "closed", 3100)});
        CHECK(history.Save());
    }
    ReportHistory restarted(file);
    restarted.Load();
    CHECK(restarted.reports().size() == 2);
    if (restarted.reports().size() != 2) return;
    CHECK(restarted.reports()[1].message_unseen && restarted.reports()[1].player_message == "We are looking");
    CHECK(restarted.reports()[0].unseen && !restarted.reports()[0].message_unseen);
    CHECK(restarted.NextUnseen() == "ALN-AAAAAA");
    CHECK(restarted.MarkSeen("ALN-AAAAAA") && restarted.Save());

    // Seen stays seen: no repeated notice after another restart, and the message itself is kept.
    ReportHistory again(file);
    again.Load();
    CHECK(!again.HasUnseenMessage() && again.HasUnseen() && again.NextUnseen() == "ALN-BBBBBB");
    CHECK(again.reports()[1].player_message == "We are looking" && again.reports()[1].status == "investigating");
}

void TestOlderHistoryFilesLoadSafely() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    const auto entry = [](const std::string& ticket, int64_t submitted, const std::string& extra) {
        return "{\"ticket\":\"" + ticket + "\",\"receipt\":\"" + kReceipt + "\",\"submitted_at\":" + std::to_string(submitted) +
               ",\"description\":\"It froze\",\"log_file\":\"alienation_012.log\",\"status\":\"investigating\"," +
               "\"status_updated_at\":2000,\"fixed_version\":\"\"," + extra + "}";
    };
    std::ofstream(file, std::ios::binary) << "{\"version\":1,\"reports\":[" +
        entry("ALN-AAAAAA", 4000, "\"player_message\":\"Old reply\",\"unseen\":true") + "," +
        entry("ALN-BBBBBB", 3000, "\"player_message\":\"\",\"unseen\":true") + "," +
        entry("ALN-CCCCCC", 2000, "\"player_message\":\"Read reply\",\"unseen\":false") + "," +
        entry("ALN-DDDDDD", 1000, "\"player_message\":\"\",\"unseen\":false,\"message_unseen\":true") + "]}";
    ReportHistory history(file);
    history.Load();
    CHECK(history.reports().size() == 4);
    if (history.reports().size() != 4) return;
    // An unseen report with a message from before replies were tracked counts as a reply; no message, no reply.
    CHECK(history.reports()[0].ticket == "ALN-AAAAAA" && history.reports()[0].message_unseen);
    CHECK(history.reports()[1].unseen && !history.reports()[1].message_unseen);
    CHECK(!history.reports()[2].unseen && !history.reports()[2].message_unseen);
    CHECK(!history.reports()[3].message_unseen);
    CHECK(fs::exists(file) && !fs::exists(fs::path(file).concat(".damaged")));
}

// A send or crash report retry that ends while another page is shown, or as the launcher closes, still reaches My reports.
void TestFinishedSendIsCollectedOffThePage() {
    const std::string header = ReadAll(kSource / "launcher" / "incident_page.h");
    const size_t poll = header.find("void Poll() {");
    CHECK(poll != std::string::npos && header.find("CollectDelivery();", poll) < header.find("CollectDumpRetry();", poll));
    const std::string app = ReadAll(kSource / "launcher" / "launcher.cpp");
    const size_t frame = app.find("Outcome Frame() {");
    CHECK(frame != std::string::npos && app.find("incident_page_->Poll();", frame) < app.find("launcher_->Frame()", frame));
    const size_t ended = app.find("aln_startup_phase(\"launcher loop ended\");");
    CHECK(ended != std::string::npos && app.find("incident_page_->Poll();", ended) < app.find("host_.Close();", ended));
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    CHECK(Has(page, "if (!delivery_ || !delivery_->done) return;") && Has(page, "if (!dump_retry_ || !dump_retry_->done) return;"));
}

std::string Body(const std::string& text, std::string_view signature) {
    const size_t start = text.find(signature);
    if (start == std::string::npos) return {};
    const size_t end = text.find("\n}\n", start);
    return text.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

void TestRemoveIsLocal() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    ReportHistory history(file);
    history.Add(Tracked("ALN-AAAAAA", 1000));
    history.Add(Tracked("ALN-BBBBBB", 2000));
    CHECK(history.Remove("ALN-AAAAAA") && !history.Remove("ALN-AAAAAA"));
    CHECK(history.Save());
    CHECK(!Has(ReadAll(file), "ALN-AAAAAA") && Has(ReadAll(file), "ALN-BBBBBB"));
    const std::string page = ReadAll(kSource / "launcher" / "my_reports.cpp");
    const std::string reports = Body(page, "void MyReports::DrawReports(");
    CHECK(!reports.empty());
    CHECK(Has(reports, "if (removed == open_ticket_) Collapse();") && Has(reports, "history_.Remove(removed);") && Has(reports, "SaveHistory();"));
    CHECK(reports.find("for (size_t i = 0;") < reports.find("history_.Remove(removed);"));
    CHECK(!Has(reports, "Fetch") && !Has(reports, "Refresh"));
    CHECK(!Has(ReadAll(kSource / "launcher" / "incident_report.cpp"), "incident.delete"));
}

void TestStatusProtocol() {
    TempFolder temp;
    ReportHistory history(temp.path / kReportHistoryFile);
    history.Add(Tracked("ALN-AAAAAA", 1000));
    const net::Json request = IncidentStatusRequest(history.reports());
    CHECK(request.size() == 1 && request["reports"].size() == 1);
    CHECK(request["reports"].items()[0]["ticket"].as_string() == "ALN-AAAAAA");
    CHECK(request["reports"].items()[0]["receipt"].as_string() == kReceipt);
    CHECK(request["reports"].items()[0].size() == 2);

    const auto answer = net::Json::parse(R"({"reports":[{"ticket":"ALN-AAAAAA","status":"fixed","status_updated_at":1793891198608,
        "fixed_version":"0.9.3","player_message":"Done"},{"ticket":"ALN-BBBBBB","status":"closed","status_updated_at":5}]})");
    CHECK(answer.has_value());
    if (!answer) return;
    const std::vector<ReportStatus> statuses = ReadReportStatuses(*answer);
    CHECK(statuses.size() == 2);
    if (statuses.size() != 2) return;
    CHECK(statuses[0].updated_at == 1793891198608 && statuses[0].fixed_version == "0.9.3" && statuses[0].player_message == "Done");
    CHECK(statuses[1].status == "closed" && statuses[1].fixed_version.empty());
    CHECK(ReadReportStatuses(net::Json::Object()).empty());

    const IncidentPackage package = SamplePackage();
    CHECK(IncidentPreviewText(SentReportOf(IncidentRequestBody(package))) == IncidentPreviewText(package));

    const std::string desk = ReadAll(kSource / "server" / "lobby" / "src" / "lobby.js");
    CHECK(Has(desk, std::string("'") + kIncidentStatusOperation + "'(att, msg)") && Has(desk, std::string("'") + kIncidentReadOperation + "'(att, msg)"));
}

void TestStatusTexts() {
    for (const char* status : {"new", "investigating", "awaiting_player_test", "fixed", "cannot_reproduce", "duplicate", "not_a_bug", "closed"}) {
        CHECK(ReportStatusText(status) != nullptr);
        CHECK(Has(ReadAll(kSource / "server" / "lobby" / "src" / "incidents.js"), std::string("'") + status + "'"));
    }
    CHECK(ReportStatusText("something_new") == nullptr);
    CHECK(std::string(ReportStatusText("cannot_reproduce")) == "Cannot reproduce");
    CHECK(std::string(ReportStatusText(kAwaitingPlayerTest)) == "Awaiting player test");
    TrackedReport report = Tracked("ALN-AAAAAA", 1000);
    report.status = "closed";
    report.fixed_version = "0.9.3";
    CHECK(ReportStatusLine(report) == "Closed");
    report.status = "fixed";
    CHECK(ReportStatusLine(report) == "Fixed in version 0.9.3");
    report.fixed_version.clear();
    CHECK(ReportStatusLine(report) == "Fixed");
    CHECK(ReportPreview("Short") == "Short");
    CHECK(ReportPreview("two\nlines") == "two lines");
    CHECK(ReportPreview(std::string(80, 'x')) == std::string(60, 'x') + "...");
}

void TestReceiptsStayOutOfLogsAndSettings() {
    for (const char* name : {"incident_report.cpp", "my_reports.cpp", "report_history.cpp", "incident_page.cpp"}) {
        const std::string text = ReadAll(kSource / "launcher" / name);
        CHECK(!text.empty());
        for (size_t at = text.find("printf("); at != std::string::npos; at = text.find("printf(", at + 1)) {
            const std::string line = text.substr(at, text.find('\n', at) - at);
            CHECK(!Has(line, "receipt") && !Has(line, "credential"));
        }
    }
    CHECK(!Has(ReadAll(kSource / "launcher" / "settings.cpp"), "receipt"));
    CHECK(!Has(ReadAll(kSource / "launcher" / "online_settings.cpp"), "receipt"));
    CHECK(std::string_view(kReportHistoryFile) != "alienation.ini");
    const std::string online = ReadAll(kSource / "docs" / "ONLINE.md");
    CHECK(Has(online, "incident.status") && Has(online, "receipt"));
}

void TestLookupsTakeNoAccountAndNeverBlock() {
    const std::string report = ReadAll(kSource / "launcher" / "incident_report.cpp");
    const size_t fetch = report.find("FetchReportStatuses(const");
    CHECK(fetch != std::string::npos);
    const std::string lookups = report.substr(fetch);
    CHECK(CountOf(lookups, "session.connect(config.lobby, &error)") == 3);
    CHECK(!Has(lookups, "load_identity") && !Has(lookups, "hello_body") && !Has(lookups, "session.open"));
    CHECK(!Has(lookups, "printf"));

    const std::string page = ReadAll(kSource / "launcher" / "my_reports.cpp");
    CHECK(CountOf(page, "std::thread(") == 3 && CountOf(page, ".detach();") == 3);
    CHECK(CountOf(page, "FetchReportStatuses(") == 1 && CountOf(page, "FetchSentReport(") == 1 && CountOf(page, "SendTestFeedback(") == 1);
    const std::string launcher = ReadAll(kSource / "launcher" / "launcher.cpp");
    CHECK(Has(launcher, "incident_page_->CheckReports(online);"));
    CHECK(Has(launcher, "[this] { return incident_page_->HasReportUpdates(); }, nullptr};"));
    CHECK(!Has(launcher, "OpenPopup(\"Report"));
}

void TestNewStatusesCollectOnTheUiThread() {
    const std::string page = ReadAll(kSource / "launcher" / "my_reports.cpp");
    const size_t collect = page.find("void MyReports::Collect()");
    const size_t save = page.find("void MyReports::SaveHistory()");
    CHECK(collect != std::string::npos && collect < save);
    const std::string collected = page.substr(collect, save - collect);
    CHECK(Has(collected, "check_->statuses && history_.Apply(*check_->statuses, check_->asked)"));
    CHECK(Has(collected, "CollectFeedback();"));
    CHECK(Has(collected, "check_failed_ = asked_by_player_ && !check_->statuses;"));
    const std::string thread = page.substr(page.find("check->statuses = FetchReportStatuses"), 90);
    CHECK(Has(thread, "check->done = true;") && !Has(thread, "history_"));
}

void TestMyReportsPageStack() {
    const std::string page = ReadAll(kSource / "launcher" / "my_reports.cpp");
    for (const auto& [open, close] : {std::pair{"ImGui::PushID(", "ImGui::PopID()"}, std::pair{"ImGui::PushFont(", "ImGui::PopFont()"},
                                      std::pair{"ImGui::PushStyleColor(", "ImGui::PopStyleColor()"},
                                      std::pair{"ImGui::PushStyleVar(", "ImGui::PopStyleVar()"},
                                      std::pair{"ImGui::BeginDisabled(", "ImGui::EndDisabled()"},
                                      std::pair{"ImGui::PushTextWrapPos(", "ImGui::PopTextWrapPos()"},
                                      std::pair{"ImGui::BeginTable(", "ImGui::EndTable()"}, std::pair{"ImGui::Indent(", "ImGui::Unindent("},
                                      std::pair{"ImGui::BeginPopupModal(", "ImGui::EndPopup()"}, std::pair{"layers.Split(", "layers.Merge("}}) {
        CHECK(CountOf(page, open) == CountOf(page, close));
        CHECK(CountOf(page, open) > 0);
    }
    CHECK(!Has(page, "BeginChild"));

    // A collapsed row opens its table with RowLeft before it pushes its ID, which is popped before the next row.
    const std::string row = Body(page, "void MyReports::DrawRow(");
    const size_t left = row.find("ui.RowLeft("), control = row.find("ui.RowControl();");
    const size_t push = row.find("ImGui::PushID("), pop = row.find("ImGui::PopID();");
    CHECK(!row.empty() && left < control && control < push && push < pop);
    CHECK(!Has(row, "return;") && !Has(row, "Dummy"));

    // An expanded report closes the rows before it, and its tables open and close between its own PushID and PopID.
    const std::string expanded = Body(page, "void MyReports::DrawExpanded(");
    const size_t close_rows = expanded.find("ui.EndRows();"), push_id = expanded.find("ImGui::PushID(");
    const size_t summary = expanded.find("DrawSummary("), facts = expanded.find("DrawFacts("), actions = expanded.find("DrawActions(");
    const size_t merged = expanded.find("layers.Merge(draw);"), pop_id = expanded.find("ImGui::PopID();");
    CHECK(!expanded.empty() && close_rows < push_id && push_id < summary && summary < facts && facts < actions && actions < merged &&
          merged < pop_id);
    CHECK(!Has(expanded, "return;") && CountOf(expanded, "ImGui::PushID(") == 1 && CountOf(expanded, "ImGui::PopID();") == 1);
    for (const char* table : {"void MyReports::DrawSummary(", "void DrawSummary(", "void DrawFacts("}) {
        const std::string body = Body(page, table);
        if (body.empty()) continue;
        CHECK(Has(body, "if (!ImGui::BeginTable(") && Has(body, "ImGui::EndTable();"));
        CHECK(!Has(body, "ImGui::PushID(") && !Has(body, "ImGui::PopID("));
    }
    const std::string confirm = Body(page, "bool MyReports::ConfirmRemoval(");
    CHECK(confirm.find("ImGui::EndPopup();") != std::string::npos && confirm.find("if (!open) return false;") < confirm.find("ImGui::EndPopup();"));
    CHECK(confirm.find("ImGui::PopStyleVar();") < confirm.find("if (!open) return false;"));
}

void TestRefreshLivesInTheHeader() {
    const std::string page = ReadAll(kSource / "launcher" / "my_reports.cpp");
    const std::string draw = Body(page, "void MyReports::Draw(");
    const std::string header = Body(page, "void MyReports::DrawHeader(");
    CHECK(!draw.empty() && draw.find("DrawHeader(ui);") < draw.find("DrawReports(ui);"));
    CHECK(header.find("ImGui::TextUnformatted(title);") < header.find("ImGui::Button(Tr(check_ ? \"Checking...\" : \"Refresh\")"));
    CHECK(Has(header, "ImGui::SameLine(ImGui::GetCursorPosX() + room - width)") && Has(header, "if (room >= title_width"));
    CHECK(header.find("ImGui::Button(") < header.find("ui.Help(\"Only reports sent from this PC are listed here.\");"));
    CHECK(Has(header, "ImGui::BeginDisabled(check_ != nullptr);") && Has(header, "check_failed_"));

    CHECK(!Has(page, "ButtonRow(\"Refresh\"") && !Has(page, "Checks these reports"));
    CHECK(CountOf(page, "Refresh(LobbyConfig(ui), true)") == 1 && CountOf(page, "void MyReports::Refresh(") == 1);
    CHECK(CountOf(page, "std::make_shared<StatusCheck>()") == 1 && CountOf(page, "FetchReportStatuses(") == 1);
    CHECK(Has(ReadAll(kSource / "launcher" / "incident_page.h"), "my_reports_.Refresh(config);"));
    CHECK(Has(ReadAll(kSource / "launcher" / "incident_page.cpp"), "my_reports_.RefreshIfStale(config);"));
    CHECK(Has(ReadAll(kSource / "launcher" / "launcher.cpp"), "incident_page_->CheckReports(online);"));
}

void TestDetailsExpandInPlace() {
    const std::string page = ReadAll(kSource / "launcher" / "my_reports.cpp");
    const std::string header = ReadAll(kSource / "launcher" / "my_reports.h");
    const std::string reports = Body(page, "void MyReports::DrawReports(");
    const size_t expanded = reports.find("DrawExpanded(ui, reports[i], i, toggled, removed)");
    const size_t collapsed = reports.find("DrawRow(ui, reports[i], i, toggled)");
    CHECK(reports.find("for (size_t i = 0; i < reports.size(); ++i) {") < expanded && expanded < collapsed);
    CHECK(Has(reports, "if (reports[i].ticket == open_ticket_) DrawExpanded"));
    CHECK(collapsed < reports.find("if (!toggled.empty()) Open(toggled);"));
    CHECK(!Has(page, "DrawDetail") && !Has(page, "DrawRows") && CountOf(page, "DrawExpanded(ui") == 1);
    const std::string draw = Body(page, "void MyReports::Draw(");
    CHECK(draw.rfind("DrawReports(ui);") != std::string::npos && draw.find("DrawReports(ui);") > draw.find("DrawHeader(ui);"));

    // One open report: a second View details replaces it, and the same one closes it.
    CHECK(Has(header, "std::string open_ticket_;") && !Has(header, "open_tickets") && !Has(header, "std::set<std::string>"));
    const std::string open = Body(page, "void MyReports::Open(");
    CHECK(Has(open, "if (open_ticket_ == ticket) {") && Has(open, "Collapse();") && Has(open, "open_ticket_ = ticket;"));
    CHECK(open.find("Collapse();") < open.find("open_ticket_ = ticket;"));
    const std::string collapse = Body(page, "void MyReports::Collapse(");
    CHECK(Has(collapse, "open_ticket_.clear();") && Has(collapse, "ForgetSentReport();"));
    const std::string summary = Body(page, "void DrawSummary(");
    CHECK(Has(summary, "ImGui::Button(Tr(\"Hide details\")") && Has(summary, "toggled = report.ticket;"));
    const std::string row = Body(page, "void MyReports::DrawRow(");
    CHECK(Has(row, "ImGui::Button(Tr(\"View details\")") && Has(row, "toggled = report.ticket;"));
    CHECK(Has(row, "ReportPreview(report.description)") && Has(row, "StatusText(report)") && Has(row, "DateText(report.submitted_at)"));
    const std::string status = Body(page, "std::string StatusText(");
    CHECK(Has(status, "report.unavailable ? \"No longer available\" : report.unseen && !report.message_unseen ? \"Updated\"") &&
          Has(status, "Tr(note)"));
    CHECK(Has(row, "if (report.message_unseen) NewReplyMarker(ui);"));
}

void TestExpandedReportIsOneFramedItem() {
    const std::string page = ReadAll(kSource / "launcher" / "my_reports.cpp");
    const std::string expanded = Body(page, "void MyReports::DrawExpanded(");
    const char* order[] = {"history_.MarkSeen(report.ticket)", "layers.Split(draw, 2);", "layers.SetCurrentChannel(draw, 1);", "DrawSummary(",
                           "DrawDeveloperMessage(", "DrawPlayerTest(", "DrawFacts(", "DrawActions(", "DrawSentReport(ui);", "layers.SetCurrentChannel(draw, 0);", "DrawFrame(",
                           "layers.Merge(draw);"};
    size_t at = 0;
    for (const char* part : order) {
        const size_t found = expanded.find(part);
        CHECK(found != std::string::npos && found >= at);
        at = found == std::string::npos ? at : found;
    }
    CHECK(Has(expanded, "if (sent_ticket_ == report.ticket) DrawSentReport(ui);"));

    // Summary and details share one frame, with no row line between them.
    for (const char* name : {"void DrawSummary(", "void DrawFacts(", "void MyReports::DrawActions(", "void MyReports::DrawSentReport(",
                             "void MyReports::DrawExpanded("}) {
        const std::string body = Body(page, name);
        CHECK(!body.empty());
        for (const char* row : {"ui.Row(", "ui.RowLeft(", "ui.RowControl(", "ButtonRow(", "ConfirmRow(", "InfoGrid(", "Separator"}) {
            CHECK(!Has(body, row));
        }
    }
    const std::string frame = Body(page, "void DrawFrame(");
    CHECK(Has(frame, "border_panel") && Has(frame, "theme.panel") && Has(frame, "theme.frame") && !Has(frame, "AddRect("));
    CHECK(CountOf(frame, "AddRectFilled(") == 3 && Has(frame, "PanelBorderWidth(scale)"));
    CHECK(Has(Body(page, "void DrawFacts("), "ImGui::BeginTable(\"##facts\"") && Has(Body(page, "void DrawSummary("), "ImGui::BeginTable(\"##summary\""));

    const std::string facts = Body(page, "void DrawFacts(");
    for (const char* label : {"Report ID", "Submitted", "Description", "Selected log", "Game build", "Launcher version", "Status",
                              "Status updated", "Fixed in version"}) {
        CHECK(Has(facts, std::string("\"") + label + "\""));
    }
    CHECK(Has(facts, "report.status == \"fixed\" && !report.fixed_version.empty()") && !Has(facts, "player_message"));
    // The developer message has its own panel, apart from the status facts.
    const std::string message = Body(page, "void DrawDeveloperMessage(");
    CHECK(Has(message, "\"Message from developer\"") && Has(message, "\"New reply\"") && Has(message, "AddRect("));
    CHECK(Has(expanded, "DrawDeveloperMessage(ui, report.player_message, fresh_reply_ == report.ticket);"));
    CHECK(!Has(page, "BeginChild") && !Has(page, "SetScrollHereY(1.0f)"));
    CHECK(Has(Body(page, "void KeepInView("), "top < window->InnerRect.Min.y"));
}

void TestWhatWasSentStaysInTheReport() {
    const std::string page = ReadAll(kSource / "launcher" / "my_reports.cpp");
    CHECK(CountOf(page, "\"##sent\"") == 1 && CountOf(page, "DrawSentReport(ui)") == 1);
    const std::string sent = Body(page, "void MyReports::DrawSentReport(");
    CHECK(Has(sent, "\"##sent\"") && Has(sent, "sent_unavailable_") && Has(sent, "ImGuiInputTextFlags_ReadOnly"));
    const std::string actions = Body(page, "void MyReports::DrawActions(");
    CHECK(Has(actions, "\"What was sent\"") && Has(actions, "\"Hide report\"") && Has(actions, "ReadSentReport(report, LobbyConfig(ui));"));
    CHECK(Has(actions, "ConfirmRemoval(ui)") && Has(actions, "removed = report.ticket;"));
    const std::string confirm = Body(page, "bool MyReports::ConfirmRemoval(");
    CHECK(Has(confirm, "Remove this report from this PC?") && Has(confirm, "ui.AccentButton(\"Remove\"") && Has(confirm, "Cancel"));
    CHECK(!Has(confirm, "Fetch") && !Has(actions, "incident.delete"));
    const std::string forget = Body(page, "void MyReports::ForgetSentReport(");
    CHECK(Has(forget, "sent_ticket_.clear();") && Has(forget, "sent_text_.clear();") && Has(forget, "sent_unavailable_ = false;"));
    const std::string collect = Body(page, "void MyReports::Collect(");
    CHECK(Has(collect, "reading_->ticket == sent_ticket_"));
}

void TestSelectedLogButtonSitsInItsFacts() {
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    const std::string facts = Body(page, "bool DrawLogFacts(");
    CHECK(!facts.empty());
    CHECK(CountOf(page, "\"View selected log\"") == 1 && CountOf(facts, "ImGui::Button(Tr(\"View selected log\")") == 1);
    CHECK(CountOf(page, "trg::OpenUrl(") == 1 && Has(page, "if (DrawLogFacts(ui, log)) trg::OpenUrl(Utf8(log.path));"));
    CHECK(!Has(page, "ButtonRow(\"Selected log\"") && !Has(page, "Opens the selected log") && !Has(page, "InfoGrid("));
    CHECK(!Has(facts, "BeginDisabled") && !Has(facts, "OpenUrl") && !Has(facts, "ui.Row") && !Has(facts, "ButtonRow"));

    // The button is the last cell of the grid's second row, as wide as the page's other buttons and flush with their right edge.
    const size_t last_written = facts.find("FactLabel(ui, \"Last written\");"), size = facts.find("FactLabel(ui, \"Size\");");
    const size_t place = facts.find("ImGui::SetCursorScreenPos(ImVec2(left + room - width, cell.y));");
    const size_t button = facts.find("ImGui::Button(Tr(\"View selected log\")"), end_table = facts.find("ImGui::EndTable();");
    CHECK(last_written < size && size < place && place < button && button < end_table);
    CHECK(Has(facts, "ControlColumnWidth(room, scale), left + room - cell.x)") && Has(facts, "ImVec2(width, 0)"));
    CHECK(CountOf(facts, "ImGui::SetCursorScreenPos(") == 1);
    CHECK(Has(facts, "ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoClip") && CountOf(facts, "ImGui::BeginTable(") == 1);

    // Nothing follows the grid: the next section starts right after it.
    const std::string logs = Body(page, "void IncidentPage::DrawLogs(");
    const size_t grid = logs.find("DrawLogFacts(ui, log)");
    CHECK(grid != std::string::npos);
    const std::string after = logs.substr(grid);
    for (const char* extra : {"ui.Row", "Spacer", "Dummy", "ButtonRow", "Separator", "EndRows", "Paragraph", "Help("}) CHECK(!Has(after, extra));
    CHECK(Has(page, "DrawLogs(ui, sending);\n    ui.Heading(\"3. Preview what will be sent\");"));

    // Stack: the cell padding and the table close together, and nothing returns between them.
    CHECK(CountOf(facts, "ImGui::PushStyleVar(") == 1 && CountOf(facts, "ImGui::PopStyleVar();") == 2);
    CHECK(facts.find("ImGui::PopStyleVar();") < facts.find("return false;") && facts.find("ImGui::EndTable();") < facts.rfind("ImGui::PopStyleVar();"));
    CHECK(CountOf(facts, "return ") == 2 && !Has(facts, "ImGui::PushID(") && !Has(facts, "ImGui::PopID("));
    for (const char* helper : {"void FactLabel(", "void FactValue(", "float SemiboldWidth("}) {
        const std::string body = Body(page, helper);
        CHECK(CountOf(body, "ImGui::PushFont(") == CountOf(body, "ImGui::PopFont()"));
        CHECK(CountOf(body, "ImGui::PushStyleColor(") == CountOf(body, "ImGui::PopStyleColor()"));
        CHECK(CountOf(body, "ImGui::PushTextWrapPos(") == CountOf(body, "ImGui::PopTextWrapPos()"));
    }
}

// ---- ALN-YB9NZA: the crash dump of a gameplay session travels with its report ----

void PutU32(std::string& bytes, size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i) bytes[at + i] = char((value >> (8 * i)) & 0xFF);
}

// A minidump as dbghelp lays one out: header, a one-entry stream directory, and one stream filling the rest. `stream_bytes`
// overrides the stream's recorded size, to describe a file cut short.
std::string MinidumpBytes(size_t size, bool signature = true, uint32_t stream_bytes = UINT32_MAX) {
    std::string bytes(size, 'x');
    if (!signature || size < 4) return bytes;
    bytes.replace(0, 4, "MDMP");
    if (size < 44) return bytes;
    PutU32(bytes, 4, 0xA793);
    PutU32(bytes, 8, 1);
    PutU32(bytes, 12, 32);
    for (size_t i = 16; i < 32; ++i) bytes[i] = 0;
    PutU32(bytes, 32, 7);
    PutU32(bytes, 36, stream_bytes == UINT32_MAX ? uint32_t(size - 44) : stream_bytes);
    PutU32(bytes, 40, 44);
    return bytes;
}

fs::path WriteDump(const fs::path& folder, const std::string& name, size_t size, int minutes_ago, bool signature = true) {
    const fs::path file = folder / name;
    std::ofstream(file, std::ios::binary) << MinidumpBytes(size, signature);
    fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::minutes(minutes_ago));
    return file;
}

fs::path WriteBytes(const fs::path& file, const std::string& bytes, fs::file_time_type written) {
    std::ofstream(file, std::ios::binary | std::ios::trunc) << bytes;
    fs::last_write_time(file, written);
    return file;
}

const GameLog* LogNamed(const std::vector<GameLog>& logs, const std::string& name) {
    for (const GameLog& log : logs) {
        if (log.name == name) return &log;
    }
    return nullptr;
}

void TestCrashNeedsItsOwnDump() {
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameplaySession, 30);
    WriteLog(temp.path, LogName(2), kGameplaySession, 20);
    WriteLog(temp.path, LogName(3), kGameplaySession, 10);
    WriteDump(temp.path, "alienation_002.dmp", 5000, 20);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    CHECK(logs.size() == 3);
    const GameLog* first = LogNamed(logs, LogName(1));
    const GameLog* second = LogNamed(logs, LogName(2));
    const GameLog* third = LogNamed(logs, LogName(3));
    CHECK(first && second && third);
    if (!first || !second || !third) return;
    // A log without a dump is not a crash, however its text reads.
    CHECK(!first->Crashed() && !first->CanAttachCrash());
    CHECK(second->Crashed() && second->CanAttachCrash() && second->crash->name == "alienation_002.dmp");
    CHECK(second->crash->path == temp.path / "alienation_002.dmp" && second->crash->bytes == 5000);
    // alienation_003.log is not helped by alienation_002.dmp.
    CHECK(!third->Crashed() && !third->CanAttachCrash() && !third->crash.has_value());
    CHECK(CheckCrashDump(*third, temp.path / "alienation_002.dmp") == DumpProblem::kNotThisLog);
    CHECK(DumpNameOf(LogName(3)) == "alienation_003.dmp" && DumpNameOf("alienation_003.dmp").empty() && DumpNameOf("notes.log").empty());

    WriteDump(temp.path, "alienation_003.dmp", 5000, 10);
    const std::vector<GameLog> again = FindGameLogs(temp.path, {});
    CHECK(LogNamed(again, LogName(3)) && LogNamed(again, LogName(3))->Crashed());
    CHECK(LogNamed(again, LogName(1)) && !LogNamed(again, LogName(1))->Crashed());
}

void TestLogWordsDoNotMakeACrash() {
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameplaySession + "CRASH: access violation (0xc0000005)\n  minidump: alienation_001.dmp (next to this log)\n", 5);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    CHECK(logs.size() == 1 && !logs[0].Crashed() && !DefaultAttachCrashReport(logs[0]));
}

void TestDumpOfAnotherRunIsNotPaired() {
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 5);
    // Left behind by an earlier session that had this number.
    WriteDump(temp.path, "alienation_003.dmp", 5000, 90);
    CHECK(!FindGameLogs(temp.path, {})[0].Crashed());
    // Written at the end of the log's own session, seconds from its last line, it is paired.
    const fs::path dump = WriteDump(temp.path, "alienation_003.dmp", 5000, 5);
    fs::last_write_time(dump, fs::last_write_time(temp.path / LogName(3)) - std::chrono::seconds(kDumpPairingSeconds - 20));
    CHECK(FindGameLogs(temp.path, {})[0].Crashed());
    fs::last_write_time(dump, fs::last_write_time(temp.path / LogName(3)) - std::chrono::seconds(kDumpPairingSeconds + 30));
    CHECK(!FindGameLogs(temp.path, {})[0].Crashed());
    fs::last_write_time(dump, fs::last_write_time(temp.path / LogName(3)) + std::chrono::seconds(kDumpPairingSeconds + 30));
    CHECK(!FindGameLogs(temp.path, {})[0].Crashed());
}

void TestSelectedCrashLogAttachesByDefault() {
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameplaySession, 20);
    WriteLog(temp.path, LogName(2), kGameplaySession, 10);
    WriteDump(temp.path, "alienation_002.dmp", 5000, 10);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    CHECK(logs.size() == 2);
    CHECK(DefaultAttachCrashReport(*LogNamed(logs, LogName(2))));
    CHECK(!DefaultAttachCrashReport(*LogNamed(logs, LogName(1))));
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    // Choosing a log, and finding the logs again, sets the box from the log; the page keeps no other default.
    CHECK(Has(page, "attach_crash_report_ = !logs_.empty() && DefaultAttachCrashReport(logs_[selected_]);"));
    CHECK(Has(page, "SelectLog(DefaultGameLog(logs_));") && Has(page, "SelectLog(i);"));
    CHECK(CountOf(page, "attach_crash_report_ =") == 1);
}

void TestUncheckedSendsOnlyTheLog() {
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 10);
    WriteDump(temp.path, "alienation_003.dmp", 5000, 10);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    CHECK(logs.size() == 1 && logs[0].CanAttachCrash());
    const auto package = BuildIncidentPackage("It crashed after joining", logs[0], SampleFacts(), {}, false);
    CHECK(package.has_value());
    if (!package) return;
    CHECK(!package->crash_dump.has_value() && !package->crash_dump_requested);
    const net::Json body = IncidentRequestBody(*package);
    CHECK(!body.has("dump_file") && !body.has("dump_bytes") && body.members().size() == 9);
    CHECK(!Has(IncidentPreviewText(*package), ".dmp"));
    // The default, without the argument, is the log alone: nothing is attached by accident.
    const auto plain = BuildIncidentPackage("It crashed after joining", logs[0], SampleFacts(), {});
    CHECK(plain && !plain->crash_dump.has_value() && IncidentRequestBody(*plain).dump() == body.dump());
}

void TestCheckedSendsTheLogAndItsDump() {
    TempFolder temp;
    WriteLog(temp.path, LogName(2), kGameplaySession, 20);
    WriteLog(temp.path, LogName(3), kGameplaySession + "Runtime: third\n", 10);
    WriteDump(temp.path, "alienation_002.dmp", 7000, 20);
    WriteDump(temp.path, "alienation_003.dmp", 5000, 10);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    const GameLog& third = *LogNamed(logs, LogName(3));
    const auto package = BuildIncidentPackage("It crashed after joining", third, SampleFacts(), {}, true);
    CHECK(package.has_value());
    if (!package) return;
    CHECK(Has(package->Value("log_text"), "Runtime: third") && package->Value("log_file") == LogName(3));
    CHECK(package->crash_dump_requested && package->crash_dump.has_value());
    if (!package->crash_dump) return;
    CHECK(package->crash_dump->name == "alienation_003.dmp" && package->crash_dump->bytes == 5000);
    CHECK(package->crash_dump->path == temp.path / "alienation_003.dmp");
    const net::Json body = IncidentRequestBody(*package);
    CHECK(body["dump_file"].as_string() == "alienation_003.dmp" && body["dump_bytes"].as_int() == 5000 && body.members().size() == 11);
    CHECK(body["log_file"].as_string() == LogName(3));
    // The dump's bytes are never part of the request or the preview; only its name and size.
    CHECK(Has(IncidentPreviewText(*package), "alienation_003.dmp") && !Has(body.dump(), "MDMP") && !Has(IncidentPreviewText(*package), "MDMP"));
    // A box checked on a log that has no dump attaches nothing.
    const auto without = BuildIncidentPackage("It crashed after joining", *LogNamed(logs, LogName(2)), SampleFacts(), {}, true);
    CHECK(without && without->crash_dump && without->crash_dump->name == "alienation_002.dmp");
    TempFolder bare;
    WriteLog(bare.path, LogName(4), kGameplaySession, 10);
    const auto none = BuildIncidentPackage("It froze", FindGameLogs(bare.path, {})[0], SampleFacts(), {}, true);
    CHECK(none && !none->crash_dump && none->crash_dump_requested);
}

void TestUnexpectedDumpNamesAreRefused() {
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 10);
    WriteDump(temp.path, "alienation_003.dmp", 5000, 10);
    const GameLog log = FindGameLogs(temp.path, {})[0];
    CHECK(CheckCrashDump(log, temp.path / "alienation_003.dmp") == DumpProblem::kNone);
    for (const char* name : {"alienation_003.dmp.exe", "alienation_003.dmp.txt", "alienation_003_1.dmp", "alienation_003_20.dmp", "alienation_003_02.dmp",
                             "alienation_003__2.dmp", "alienation_003_2.log", "alienation_0030.dmp", "alienation_03.dmp", "crash.dmp",
                             "alienation_003.log", "alienation_003", ".dmp", "alienation_003.dmpx", "xalienation_003.dmp", "alienation_002.dmp",
                             "alienation_002_2.dmp"}) {
        WriteDump(temp.path, name, 5000, 10);
        CHECK(CheckCrashDump(log, temp.path / name) == DumpProblem::kNotThisLog);
    }
    // A package built from a log whose dump was swapped for another file keeps the log and drops the dump.
    GameLog swapped = log;
    swapped.crash = CrashDump{temp.path / "alienation_002.dmp", "alienation_003.dmp", 5000};
    const auto package = BuildIncidentPackage("It crashed", swapped, SampleFacts(), {}, true);
    CHECK(package && !package->crash_dump && package->crash_dump_requested);
}

void TestDumpPathTraversalIsRefused() {
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 10);
    WriteDump(temp.path, "alienation_003.dmp", 5000, 10);
    fs::create_directories(temp.path / "inner");
    WriteDump(temp.path / "inner", "alienation_003.dmp", 5000, 10);
    const GameLog log = FindGameLogs(temp.path, {})[0];
    CHECK(CheckCrashDump(log, temp.path / "inner" / "alienation_003.dmp") == DumpProblem::kNotThisLog);
    CHECK(CheckCrashDump(log, temp.path / ".." / "alienation_003.dmp") == DumpProblem::kNotThisLog);
    CHECK(CheckCrashDump(log, temp.path / ".." / temp.path.filename() / "inner" / ".." / "inner" / "alienation_003.dmp") == DumpProblem::kNotThisLog);
    CHECK(CheckCrashDump(log, fs::path("alienation_003.dmp")) == DumpProblem::kNotThisLog);
    CHECK(CheckCrashDump(log, fs::path("..\\alienation_003.dmp")) == DumpProblem::kNotThisLog);
    CHECK(CheckCrashDump(log, fs::path("../alienation_003.dmp")) == DumpProblem::kNotThisLog);
    CHECK(CheckCrashDump(log, temp.path / "alienation_003.dmp\\..\\alienation_002.dmp") == DumpProblem::kNotThisLog);
    GameLog elsewhere = log;
    elsewhere.crash = CrashDump{temp.path / "inner" / "alienation_003.dmp", "alienation_003.dmp", 5000};
    const auto package = BuildIncidentPackage("It crashed", elsewhere, SampleFacts(), {}, true);
    CHECK(package && !package->crash_dump);
    CHECK(CheckCrashDump(log, temp.path / "alienation_003.dmp") == DumpProblem::kNone);
}

void TestOversizedDumpIsRefusedCleanly() {
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 10);
    WriteDump(temp.path, "alienation_003.dmp", kMostDumpBytes, 10);
    GameLog log = FindGameLogs(temp.path, {})[0];
    CHECK(log.Crashed() && log.CanAttachCrash() && log.crash->bytes == kMostDumpBytes);
    WriteDump(temp.path, "alienation_003.dmp", kMostDumpBytes + 1, 10);
    log = FindGameLogs(temp.path, {})[0];
    // The crash is still reported, the dump is not offered, and a package asked for it sends the log alone.
    CHECK(log.Crashed() && !log.CanAttachCrash() && log.crash_problem == DumpProblem::kTooLarge && !DefaultAttachCrashReport(log));
    const auto package = BuildIncidentPackage("It crashed", log, SampleFacts(), {}, true);
    CHECK(package && !package->crash_dump && package->crash_dump_requested);
    CHECK(package && !IncidentRequestBody(*package).has("dump_file"));
}

void TestEmptyAndForeignDumpFiles() {
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 10);
    WriteDump(temp.path, "alienation_003.dmp", 0, 10);
    CHECK(!FindGameLogs(temp.path, {})[0].Crashed());
    WriteDump(temp.path, "alienation_003.dmp", 5000, 10, false);
    const GameLog log = FindGameLogs(temp.path, {})[0];
    CHECK(log.Crashed() && !log.CanAttachCrash() && log.crash_problem == DumpProblem::kNotADump);
    WriteDump(temp.path, "alienation_003.dmp", kFewestDumpBytes - 1, 10);
    CHECK(FindGameLogs(temp.path, {})[0].crash_problem == DumpProblem::kNotADump);
    fs::remove(temp.path / "alienation_003.dmp");
    fs::create_directories(temp.path / "alienation_003.dmp");
    CHECK(!FindGameLogs(temp.path, {})[0].Crashed());
}

void TestCrashPageKeepsItsLabels() {
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    // The crash label is added to the session's own label; the checkbox exists only for a crashed log and is off when the dump
    // cannot be sent.
    CHECK(Has(page, "const char* role = LogRoleText(log.role);") && Has(page, "if (role) AccentText(ui, role);"));
    // A device loss named by the log outranks the generic label; without one, the label still needs the session's own dump.
    CHECK(Has(page, "const char* ending = LogEndingText(log.ending);") && Has(page, "if (!ending && log.Crashed()) ending = \"Crash detected\";"));
    CHECK(Has(page, "ImGui::TextUnformatted(Tr(ending));"));
    CHECK(Has(page, "if (!log.Crashed()) return;") && Has(page, "ImGui::BeginDisabled(sending || !attachable);"));
    CHECK(Has(page, "ImGui::Checkbox(Tr(\"Attach crash report\"), &attach_crash_report_)"));
    // The player is told what a dump is; nothing claims the privacy filter cleaned it.
    CHECK(Has(page, "A crash dump holds parts of the game's memory, which may include \"") &&
          Has(page, "\"personal information; the privacy filter applies to the log, not to the crash dump.\""));
    CHECK(!Has(page, "anonymi") && !Has(page, "dump is filtered") && !Has(page, "dump is sanitized"));
    CHECK(Has(page, "attach_crash_report_ && logs_[selected_].CanAttachCrash()"));
    CHECK(std::string_view(LogRoleText(LogRole::kCurrentLauncher)) == "Current launcher session" &&
          std::string_view(LogRoleText(LogRole::kLastGameplay)) == "Last gameplay");
    // No control picks a dump: the page has no file chooser for one, only the log's own.
    CHECK(!Has(page, "FileBrowser") && !Has(page, "OpenFileDialog") && !Has(page, ".dmp"));
    // Turning the box on or off changes what goes out, so a preview is shown again; sending stays held while anything runs.
    CHECK(Has(page, "if (ImGui::Checkbox(Tr(\"Attach crash report\"), &attach_crash_report_)) ForgetPreview();"));
    CHECK(Has(page, "const bool sending = delivery_ != nullptr || dump_retry_ != nullptr;"));
    CHECK(Has(page, "The report was sent, but its crash report could not be uploaded."));
    CHECK(Has(page, "UploadCrashDump(config, ticket, receipt, dump)"));
}

void TestRetryNeverFilesAgain() {
    const std::string report = ReadAll(kSource / "launcher" / "incident_report.cpp");
    const size_t once = report.find("DumpStep SendDumpOnce(");
    const size_t file = report.find("IncidentReceipt FileIncident(");
    CHECK(once != std::string::npos && file != std::string::npos && once < file);
    const std::string upload = report.substr(once, file - once);
    CHECK(!Has(upload, "kIncidentOperation") && !Has(upload, "IncidentRequestBody") && !Has(upload, "hello_body"));
    CHECK(Has(upload, "kIncidentDumpOperation") && Has(upload, "kIncidentDumpEndOperation") && Has(upload, "ReceiptClaim(ticket, receipt)"));
    // One filing per Send: the dump is sent after the report was accepted, on its answer, and never refiles the report.
    // The one exception: a lobby from before 0.2.2 refused the longer log, so nothing was filed; the shorter goes once.
    CHECK(CountOf(report, "session.call(kIncidentOperation") == 2);
    CHECK(Has(report, "if (!answer && code == \"too_large\" && !package.legacy_log_text.empty()) {"));
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    CHECK(CountOf(page, "FileIncident(") == 1 && CountOf(page, "UploadCrashDump(") == 1);
    CHECK(Has(report, "(*answer)[\"dump\"].as_string() != \"expected\""));
}

void TestDumpWireMatchesTheWorker() {
    const std::string desk = ReadAll(kSource / "server" / "lobby" / "src" / "incidents.js");
    CHECK(Has(desk, "dumpBytes: " + std::to_string(kMostDumpBytes / 1024 / 1024) + " * 1024 * 1024,"));
    CHECK(Has(desk, "dumpChunkBytes: " + std::to_string(kDumpChunkBytes / 1024) + " * 1024,"));
    CHECK(Has(desk, "dumpMinBytes: " + std::to_string(kFewestDumpBytes) + ","));
    CHECK(Has(desk, "DUMP_FRAME = { magic: [0x44, 0x49], version: 1, chunk: 1, headerBytes: 4 }"));
    const std::string lobby = ReadAll(kSource / "server" / "lobby" / "src" / "lobby.js");
    CHECK(Has(lobby, std::string("'") + kIncidentDumpOperation + "'(att, msg)") && Has(lobby, std::string("'") + kIncidentDumpEndOperation + "'(att, msg)"));
    CHECK(kMostDumpBytes > 2876968 * 2 && kMostDumpBytes <= 16 * 1024 * 1024);
}

void TestLobbyAgrees() {
    const std::string desk = ReadAll(kSource / "server" / "lobby" / "src" / "incidents.js");
    const std::string lobby = ReadAll(kSource / "server" / "lobby" / "src" / "lobby.js");
    CHECK(Has(lobby, std::string("'") + kIncidentOperation + "'(att, msg)"));
    CHECK(Has(desk, "incident_hourly_limit:") && Has(desk, "incident_daily_limit:") && Has(lobby, "fail(refusal, 'report limit');"));
    CHECK(Has(desk, "descriptionChars: " + std::to_string(kMostDescriptionCharacters) + ","));
    CHECK(Has(desk, "logBytes: " + std::to_string(kMostLogBytes / 1024) + " * 1024,"));
    CHECK(Has(desk, "alienation_[0-9]{3,10}"));
    CHECK(Has(desk, "frameChars: 288 * 1024,"));
    CHECK(kLegacyLogBytes == 64 * 1024 && kMostLogBytes == 2 * kLegacyLogBytes);
    // A report is stored as received or refused: the Worker has no second filter that could change what the player saw.
    CHECK(!Has(desk, ".replace(") && Has(desk, "value !== value.trim()"));
}

void TestProductionLobbyOnly() {
    // The page reaches a report service only the way the Online page does; by default it is the production lobby.
    for (const char* file : {"incident_page.cpp", "incident_page.h", "incident_report.cpp", "incident_report.h"}) {
        const std::string text = ReadAll(kSource / "launcher" / file);
        CHECK(!text.empty() && !Has(text, "workers.dev") && !Has(text, "wss://") && !Has(text, "ws://") && !Has(text, "localhost") &&
              !Has(text, "127.0.0.1"));
    }
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    CHECK(Has(page, "net::OnlineConfig config = OnlineConfigOf(ui.settings());") && Has(page, "net::apply_environment(config);"));
    const std::string settings = ReadAll(kSource / "src" / "net" / "online_config.h");
    CHECK(Has(settings, "kDefaultLobbyUrl[] = \"wss://alienation-lobby.saulobenigno.workers.dev\";"));
    CHECK(!Has(settings, "dcp") && !Has(settings, "dragon") && !Has(settings, "DCP_"));
    CHECK(Has(settings, "std::string lobby = kDefaultLobbyUrl;"));
}

// ---- Lote 4: second dumps, whole minidumps, files that change, and device losses named by the log ----

void TestSecondDumpOfASessionIsPaired() {
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 5);
    const auto log_time = fs::last_write_time(temp.path / LogName(3));
    // alienation_003.dmp of an older run sits there; this session's crash went to _2, as src/crash_guard.c names it.
    WriteDump(temp.path, "alienation_003.dmp", 5000, 90);
    const fs::path second = WriteDump(temp.path, "alienation_003_2.dmp", 6000, 5);
    fs::last_write_time(second, log_time - std::chrono::seconds(5));
    GameLog log = FindGameLogs(temp.path, {})[0];
    CHECK(log.Crashed() && log.CanAttachCrash() && log.crash->path == second && log.crash->bytes == 6000);
    CHECK(CheckCrashDump(log, temp.path / "alienation_003.dmp") == DumpProblem::kNotThisLog);
    // Whichever file holds the bytes, the report announces the log's own dump name, the one the Worker accepts.
    const auto package = BuildIncidentPackage("It crashed twice", log, SampleFacts(), {}, true);
    CHECK(package && package->crash_dump && package->crash_dump->path == second);
    if (package && package->crash_dump) {
        CHECK(package->crash_dump->name == "alienation_003.dmp");
        CHECK(IncidentRequestBody(*package)["dump_file"].as_string() == "alienation_003.dmp");
        CHECK(Has(IncidentPreviewText(*package), "alienation_003.dmp") && !Has(IncidentPreviewText(*package), "_2.dmp"));
    }
    CHECK(DumpNamesOf(LogName(3)).size() == size_t(kMostDumpAttempts) && DumpNamesOf(LogName(3)).back() == "alienation_003_19.dmp");
    CHECK(DumpNamesOf("notes.log").empty());
    const std::string guard = ReadAll(kSource / "src" / "crash_guard.c");
    CHECK(Has(guard, "attempt < " + std::to_string(kMostDumpAttempts + 1) + " &&") && Has(guard, "\"%.*s_%d.dmp\""));

    // Two dumps of the session: the newest that can be sent wins, never an unsendable one over a sendable one.
    const fs::path first = WriteDump(temp.path, "alienation_003.dmp", 5000, 5);
    fs::last_write_time(first, log_time - std::chrono::seconds(20));
    log = FindGameLogs(temp.path, {})[0];
    CHECK(log.crash && log.crash->path == second);
    WriteBytes(second, MinidumpBytes(6000, false), log_time - std::chrono::seconds(5));
    log = FindGameLogs(temp.path, {})[0];
    CHECK(log.CanAttachCrash() && log.crash->path == first);
}

void TestWholeMinidumpsOnly() {
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 5);
    const auto when = fs::last_write_time(temp.path / LogName(3));
    const fs::path dump = temp.path / "alienation_003.dmp";
    const auto problem = [&](const std::string& bytes) {
        WriteBytes(dump, bytes, when);
        return FindGameLogs(temp.path, {})[0].crash_problem;
    };
    CHECK(problem(MinidumpBytes(5000)) == DumpProblem::kNone);
    // Cut short, or still being written: the stream directory names bytes the file does not have yet.
    CHECK(problem(MinidumpBytes(5000).substr(0, 3000)) == DumpProblem::kIncomplete);
    CHECK(problem(MinidumpBytes(5000, true, 6000)) == DumpProblem::kIncomplete);
    CHECK(problem(MinidumpBytes(5000).substr(0, 40)) == DumpProblem::kIncomplete);
    std::string far_directory = MinidumpBytes(5000);
    PutU32(far_directory, 12, 4995);
    CHECK(problem(far_directory) == DumpProblem::kIncomplete);
    // A header that is not dbghelp's: another version, no streams, or more than any dump has.
    std::string version = MinidumpBytes(5000);
    PutU32(version, 4, 0x1234);
    CHECK(problem(version) == DumpProblem::kNotADump);
    std::string no_streams = MinidumpBytes(5000);
    PutU32(no_streams, 8, 0);
    CHECK(problem(no_streams) == DumpProblem::kNotADump);
    std::string many = MinidumpBytes(5000);
    PutU32(many, 8, 100000);
    CHECK(problem(many) == DumpProblem::kNotADump);
    // A dump that is not whole still marks the crash; it is not offered.
    WriteBytes(dump, MinidumpBytes(5000).substr(0, 3000), when);
    const GameLog log = FindGameLogs(temp.path, {})[0];
    CHECK(log.Crashed() && !log.CanAttachCrash() && !DefaultAttachCrashReport(log));
    const auto package = BuildIncidentPackage("It crashed", log, SampleFacts(), {}, true);
    CHECK(package && !package->crash_dump && package->crash_dump_requested);
}

#ifdef _WIN32
// The layout check against a real minidump of this process, written by dbghelp the way the crash guard writes one.
void TestRealMinidumpLayout() {
    using MiniDumpWrite = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                        PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
    const HMODULE dbghelp = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto write = dbghelp ? reinterpret_cast<MiniDumpWrite>(reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump"))) : nullptr;
    CHECK(write != nullptr);
    if (!write) return;
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 0);
    const fs::path dump = temp.path / "alienation_003.dmp";
    const HANDLE file = CreateFileW(dump.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    if (file == INVALID_HANDLE_VALUE) return;
    const auto type = MINIDUMP_TYPE(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules | MiniDumpWithProcessThreadData |
                                    MiniDumpWithFullMemoryInfo);
    const BOOL written = write(GetCurrentProcess(), GetCurrentProcessId(), file, type, nullptr, nullptr, nullptr);
    CloseHandle(file);
    CHECK(written);
    const GameLog log = FindGameLogs(temp.path, {})[0];
    CHECK(log.Crashed() && log.crash_problem == DumpProblem::kNone && log.CanAttachCrash());
    if (!log.crash) return;
    CHECK(RecheckCrashDump(*log.crash) == DumpProblem::kNone);
    const std::string bytes = ReadAll(dump);
    WriteBytes(dump, bytes.substr(0, bytes.size() / 2), fs::last_write_time(dump));
    CHECK(CheckCrashDump(log, dump) == DumpProblem::kIncomplete);
    CHECK(RecheckCrashDump(*log.crash) == DumpProblem::kIncomplete);
}
#endif

void TestDumpChangedAfterItWasChecked() {
    TempFolder temp;
    WriteLog(temp.path, LogName(3), kGameplaySession, 5);
    const fs::path dump = WriteDump(temp.path, "alienation_003.dmp", 5000, 5);
    const GameLog log = FindGameLogs(temp.path, {})[0];
    CHECK(log.crash && RecheckCrashDump(*log.crash) == DumpProblem::kNone);
    if (!log.crash) return;
    const auto checked = log.crash->written;

    // The same size with other bytes, written later: no longer the file the player chose.
    std::string other = MinidumpBytes(5000);
    other[100] = 'y';
    WriteBytes(dump, other, checked + std::chrono::seconds(2));
    CHECK(RecheckCrashDump(*log.crash) == DumpProblem::kChanged);
    auto package = BuildIncidentPackage("It crashed", log, SampleFacts(), {}, true);
    CHECK(package && !package->crash_dump && package->crash_dump_requested);
    // Grown, or replaced by something else, or gone.
    WriteBytes(dump, MinidumpBytes(6000), checked);
    CHECK(RecheckCrashDump(*log.crash) == DumpProblem::kChanged);
    WriteBytes(dump, MinidumpBytes(5000, false), checked);
    CHECK(RecheckCrashDump(*log.crash) == DumpProblem::kNotADump);
    fs::remove(dump);
    CHECK(RecheckCrashDump(*log.crash) == DumpProblem::kMissing);
    fs::create_directories(dump);
    CHECK(RecheckCrashDump(*log.crash) == DumpProblem::kNotAFile);
    fs::remove(dump);
    // A link in the dump's place is never followed, whether it is found or checked again.
    const fs::path target = WriteDump(temp.path, "elsewhere.bin", 5000, 5);
    std::error_code link_error;
    fs::create_symlink(target, dump, link_error);
    if (!link_error) {
        CHECK(RecheckCrashDump(*log.crash) == DumpProblem::kNotAFile);
        CHECK(CheckCrashDump(log, dump) == DumpProblem::kNotAFile);
        CHECK(!FindGameLogs(temp.path, {})[0].Crashed());
    } else {
        std::printf("note: no symbolic link could be made here (%s); link cases not run\n", link_error.message().c_str());
    }
    // Restored exactly as checked, it is the same file again.
    fs::remove(dump);
    WriteBytes(dump, MinidumpBytes(5000), checked);
    CHECK(RecheckCrashDump(*log.crash) == DumpProblem::kNone);
    package = BuildIncidentPackage("It crashed", log, SampleFacts(), {}, true);
    CHECK(package && package->crash_dump && package->crash_dump->written == checked);
    // Filing checks the dump once more before announcing it, and every upload pass does.
    const std::string report = ReadAll(kSource / "launcher" / "incident_report.cpp");
    CHECK(Has(report, "const bool dump_ready = package.crash_dump && RecheckCrashDump(*package.crash_dump) == DumpProblem::kNone;"));
    CHECK(Has(report, "RequestBodyOf(package, dump_ready)") && Has(report, "receipt.crash = !dump_ready ||"));
    CHECK(Has(report, "attempt < kDumpUploadAttempts && RecheckCrashDump(dump) == DumpProblem::kNone;"));
    CHECK(Has(report, "if (RecheckCrashDump(dump) != DumpProblem::kNone) return DumpStep::kStop;"));
}

const std::string kDeviceLostRoot =
    "GPU device lost: first detected in vkQueueSubmit (submit), result -4, thread 4242 (aln:VkRecorder), draw tick 34967";

void TestDeviceLostIsNamedByTheLog() {
    CHECK(ReadLogEnding("") == LogEnding::kNone);
    CHECK(ReadLogEnding(kGameplaySession + "CRASH: access violation (0xc0000005)\n") == LogEnding::kNone);
    CHECK(ReadLogEnding(kDeviceLostRoot + "\n") == LogEnding::kDeviceLost);
    // The crash report's line (Windows) and the fatal stop's line (Linux) carry the root cause as their reason.
    CHECK(ReadLogEnding("CRASH: fatal stop (0xe0000023) [" + kDeviceLostRoot + "; device Test GPU]\n") == LogEnding::kDeviceLost);
    CHECK(ReadLogEnding("Runtime: " + kDeviceLostRoot + "; the process ends with status 25") == LogEnding::kDeviceLost);
    CHECK(ReadLogEnding(kDeviceLostRoot + " [simulated by ALN_SIMULATE_DEVICE_LOST, diagnostic only]\n") == LogEnding::kSimulatedDeviceLost);
    // The marks are the ones the device-lost monitor prints.
    const std::string monitor = ReadAll(kSource / "gpu" / "shim" / "common" / "device_lost.cpp");
    CHECK(Has(monitor, "\"GPU device lost: first detected in %s (%s), result %d") &&
          Has(monitor, "\" [simulated by ALN_SIMULATE_DEVICE_LOST, diagnostic only]\""));
    CHECK(std::string_view(LogEndingText(LogEnding::kDeviceLost)) == "GPU device lost" && !LogEndingText(LogEnding::kNone));

    // Found without any dump (Linux writes none), and kept apart from the dump that may also exist.
    TempFolder temp;
    WriteLog(temp.path, LogName(1), kGameplaySession + kDeviceLostRoot + "\nRuntime: " + kDeviceLostRoot +
                                        "; device Test GPU; the process ends with status 25\n", 30);
    WriteLog(temp.path, LogName(2), kGameplaySession + kDeviceLostRoot + "\n", 20);
    WriteDump(temp.path, "alienation_002.dmp", 5000, 20);
    // A report about an earlier failure from a clean session names nothing.
    WriteLog(temp.path, LogName(3), kGameplaySession + "Window: closed, ending the process with exit code 0\n", 10);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    const GameLog* without_dump = LogNamed(logs, LogName(1));
    const GameLog* with_dump = LogNamed(logs, LogName(2));
    const GameLog* clean = LogNamed(logs, LogName(3));
    CHECK(without_dump && with_dump && clean);
    if (!without_dump || !with_dump || !clean) return;
    CHECK(without_dump->ending == LogEnding::kDeviceLost && !without_dump->Crashed() && !DefaultAttachCrashReport(*without_dump));
    CHECK(with_dump->ending == LogEnding::kDeviceLost && with_dump->Crashed() && with_dump->CanAttachCrash());
    CHECK(clean->ending == LogEnding::kNone && !clean->Crashed());
    // The log that names the loss is what the report sends; nothing is uploaded without the box.
    const auto package = BuildIncidentPackage("Black screen then closed", *without_dump, SampleFacts(), {}, false);
    CHECK(package && Has(package->Value("log_text"), kDeviceLostRoot) && !package->crash_dump);
    CHECK(package && !IncidentRequestBody(*package).has("dump_file"));
}

void TestStartupAndShutdownCrashesPair() {
    TempFolder temp;
    // A launcher that crashed before the game started, and a game that crashed while closing its window.
    WriteLog(temp.path, LogName(1), kLauncherCrash + "CRASH: access violation (0xc0000005) read at 0x10\n", 20);
    WriteDump(temp.path, "alienation_001.dmp", 4000, 20);
    WriteLog(temp.path, LogName(2), kGameplaySession + "Window: closed, ending the process with exit code 0 in phase 'runtime window closed'\n"
                                    "CRASH: access violation (0xc0000005)\n", 10);
    WriteDump(temp.path, "alienation_002.dmp", 4500, 10);
    const std::vector<GameLog> logs = FindGameLogs(temp.path, {});
    const GameLog* launcher = LogNamed(logs, LogName(1));
    const GameLog* closing = LogNamed(logs, LogName(2));
    CHECK(launcher && launcher->activity == LogActivity::kLauncher && launcher->CanAttachCrash() && launcher->crash->bytes == 4000);
    CHECK(closing && closing->activity == LogActivity::kGameplay && closing->CanAttachCrash() && closing->crash->bytes == 4500);
}

// ALN-U3T5UQ: the launcher had 1.06 active, the player removed the update and the session ran 1.00. The report
// describes the selected log's session, not whatever build the launcher has active when it is sent.
void TestReportNamesTheSessionBuild() {
    const std::string session =
        "[run] 2026-11-19T10:00:00\n"
        "Launcher: build CUSA00062 1.06 (EP9000-CUSA00062_00-ALIENATIONGAMEEU)\r\n"
        "Launcher: build CUSA00062 1.00 (EP9000-CUSA00062_00-ALIENATIONGAMEEU)\n"
        "Launcher: closed, starting the game\n"
        "Game: build CUSA00062 1.00, eboot sha256 f5f41f87\n"
        "ALN: game build CUSA00062 1.00\n"
        "Runtime: guest thread 'guest' created (stack=1048576, prio=700)\n";
    const GameBuild* build = SessionBuild(session);
    CHECK(build && std::string_view(build->title_id) == "CUSA00062" && std::string_view(build->version) == "1.00");
    const GameBuild* launcher_only = SessionBuild("Launcher: build CUSA00062 1.06 (EP9000-CUSA00062_00-X)\n");
    CHECK(launcher_only && std::string_view(launcher_only->version) == "1.06");
    CHECK(!SessionBuild("ALN: game build CUSA99999 9.99\n") && !SessionBuild(""));

    TempFolder temp;
    WriteLog(temp.path, LogName(1), session, 1);
    const auto logs = FindGameLogs(temp.path, {});
    CHECK(logs.size() == 1);
    if (logs.empty()) return;
    const ReportFacts active{"0.1.0", "CUSA00062 1.06 \xC2\xB7 EUR", "1.06", "CUSA00062", "SteamOS 3.7"};
    const auto package = BuildIncidentPackage("Very slow on the Deck", logs[0], active, {});
    CHECK(package.has_value());
    if (!package) return;
    CHECK(package->Value("game_build") == "CUSA00062 1.00 \xC2\xB7 EUR");
    CHECK(package->Value("game_version") == "1.00");
    CHECK(package->Value("cusa") == "CUSA00062");
    CHECK(package->Value("launcher_version") == "0.1.0");

    const ReportFacts same{"0.1.0", "CUSA00062 1.00 \xC2\xB7 EUR (complete package)", "1.00", "CUSA00062", "SteamOS 3.7"};
    CHECK(SessionReportFacts(same, logs[0]).game_build == same.game_build);
}

} // namespace

void TestReplyNotice() {
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    CHECK(Has(page, "reply ? \"A report has a new reply\" : \"A report has an update\""));
    CHECK(Has(page, "my_reports_.ShowUpdate();"));
    const std::string reports = ReadAll(kSource / "launcher" / "my_reports.cpp");
    const std::string show = Body(reports, "void MyReports::ShowUpdate(");
    CHECK(Has(show, "history_.NextUnseen()") && Has(show, "Open(ticket)") && Has(show, "bring_detail_into_view_ = true;"));
    CHECK(Has(Body(reports, "bool MyReports::HasUpdates("), "history_.HasUnseen() || history_.HasUnseenMessage()"));
}


// ---- Lote 11: test requests, the player's answer, reports deleted online ----

ReportStatus TestStatusOf(const std::string& ticket, int64_t revision, const std::string& feedback = {},
                          const std::string& message = "Please try 0.2.1") {
    return {ticket, kAwaitingPlayerTest, revision, {}, message, feedback};
}

void TestPlayerTestFollowsItsRequest() {
    TrackedReport report = Tracked("ALN-AAAAAA", 1000);
    CHECK(PlayerTestOf(report) == PlayerTest::kNone);
    report.status = kAwaitingPlayerTest;
    report.status_updated_at = 2000;
    CHECK(PlayerTestOf(report) == PlayerTest::kAwaitingAnswer);
    report.test_feedback = kTestFixed;
    report.test_feedback_revision = 2000;
    CHECK(PlayerTestOf(report) == PlayerTest::kConfirmedFixed);
    report.test_feedback = kTestNotFixed;
    CHECK(PlayerTestOf(report) == PlayerTest::kStillHappening);
    // A newer request: the earlier answer is not an answer to it.
    report.status_updated_at = 2001;
    CHECK(PlayerTestOf(report) == PlayerTest::kAwaitingAnswer);
    // Any other status asks nothing, Fixed included.
    for (const char* status : {"new", "investigating", "fixed", "cannot_reproduce", "duplicate", "not_a_bug", "closed"}) {
        report.status = status;
        report.test_feedback_revision = report.status_updated_at;
        CHECK(PlayerTestOf(report) == PlayerTest::kNone);
    }
}

void TestAnswersBelongToTheirRequest() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    ReportHistory history(file);
    history.Add(Tracked("ALN-AAAAAA", 1000));
    CHECK(!history.RecordTestFeedback("ALN-AAAAAA", 1000, kTestFixed));

    CHECK(history.Apply({TestStatusOf("ALN-AAAAAA", 2000)}));
    CHECK(PlayerTestOf(history.reports()[0]) == PlayerTest::kAwaitingAnswer && history.reports()[0].message_unseen);
    CHECK(!history.RecordTestFeedback("ALN-AAAAAA", 1999, kTestFixed));
    CHECK(!history.RecordTestFeedback("ALN-AAAAAA", 2000, "maybe"));
    CHECK(!history.RecordTestFeedback("ALN-ZZZZZZ", 2000, kTestFixed));
    CHECK(history.RecordTestFeedback("ALN-AAAAAA", 2000, kTestNotFixed));
    CHECK(PlayerTestOf(history.reports()[0]) == PlayerTest::kStillHappening);
    CHECK(history.Save());

    // After a restart the answer stays and nothing asks again; a status answer without the field erases nothing.
    ReportHistory restarted(file);
    restarted.Load();
    CHECK(PlayerTestOf(restarted.reports()[0]) == PlayerTest::kStillHappening);
    CHECK(!restarted.Apply({TestStatusOf("ALN-AAAAAA", 2000)}));
    CHECK(restarted.reports()[0].test_feedback == kTestNotFixed);

    // A new request (the message changed) asks again and keeps the old answer apart.
    CHECK(restarted.Apply({TestStatusOf("ALN-AAAAAA", 3000, "", "Please try 0.2.2")}));
    CHECK(PlayerTestOf(restarted.reports()[0]) == PlayerTest::kAwaitingAnswer && restarted.reports()[0].message_unseen);
    CHECK(restarted.reports()[0].test_feedback_revision == 2000);

    // The service's record of an answer this PC never heard back about is taken, for the request it names.
    CHECK(restarted.Apply({TestStatusOf("ALN-AAAAAA", 3000, kTestFixed, "Please try 0.2.2")}));
    CHECK(PlayerTestOf(restarted.reports()[0]) == PlayerTest::kConfirmedFixed && restarted.reports()[0].test_feedback_revision == 3000);
    CHECK(!restarted.Apply({TestStatusOf("ALN-AAAAAA", 3000, kTestFixed, "Please try 0.2.2")}));

    // Fixed by the developer: nothing to answer any more, and the same message under it is no new reply.
    CHECK(restarted.MarkSeen("ALN-AAAAAA"));
    CHECK(restarted.Apply({StatusOf("ALN-AAAAAA", "fixed", 4000, "0.2.2", "Please try 0.2.2")}));
    CHECK(PlayerTestOf(restarted.reports()[0]) == PlayerTest::kNone && !restarted.reports()[0].message_unseen);
    CHECK(!restarted.RecordTestFeedback("ALN-AAAAAA", 4000, kTestFixed));
}

void TestTwoRepliesShowOneAfterTheOther() {
    TempFolder temp;
    ReportHistory history(temp.path / kReportHistoryFile);
    history.Add(Tracked("ALN-AAAAAA", 1000));
    history.Add(Tracked("ALN-BBBBBB", 2000));
    history.Add(Tracked("ALN-CCCCCC", 3000));
    CHECK(history.Apply({TestStatusOf("ALN-AAAAAA", 5000), StatusOf("ALN-BBBBBB", "investigating", 6000, "", "Send a newer log"),
                         StatusOf("ALN-CCCCCC", "investigating", 7000)}));
    CHECK(history.NextUnseen() == "ALN-BBBBBB");
    CHECK(history.MarkSeen("ALN-BBBBBB"));
    // Opening one report leaves the others' notices alone.
    CHECK(history.NextUnseen() == "ALN-AAAAAA" && history.HasUnseenMessage());
    CHECK(history.MarkSeen("ALN-AAAAAA"));
    CHECK(!history.HasUnseenMessage() && history.NextUnseen() == "ALN-CCCCCC");
    CHECK(history.MarkSeen("ALN-CCCCCC"));
    CHECK(!history.HasUnseen() && history.NextUnseen().empty());
    // The same request again is no new notice.
    CHECK(!history.Apply({TestStatusOf("ALN-AAAAAA", 5000)}));
    CHECK(!history.HasUnseen());
}

void TestReportsDeletedOnlineKeepTheirLastState() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    ReportHistory history(file);
    history.Add(Tracked("ALN-AAAAAA", 1000));
    history.Add(Tracked("ALN-BBBBBB", 2000));
    history.Apply({StatusOf("ALN-AAAAAA", "investigating", 3000, "", "Looking")});
    // A failed check passes no answer at all and changes nothing.
    CHECK(!history.Apply({}, {}));
    // An answer that leaves an asked report out: deleted online. The other, not asked, stays as it was.
    CHECK(history.Apply({}, {"ALN-AAAAAA"}));
    const TrackedReport& gone = history.reports()[1];
    CHECK(gone.ticket == "ALN-AAAAAA" && gone.unavailable && gone.status == "investigating" && gone.player_message == "Looking");
    CHECK(!history.reports()[0].unavailable);
    CHECK(!history.Apply({}, {"ALN-AAAAAA"}));
    CHECK(history.Save());
    ReportHistory restarted(file);
    restarted.Load();
    CHECK(restarted.reports().size() == 2 && restarted.reports()[1].unavailable);
    // Back in an answer (a manual refresh after a restore): available again.
    CHECK(restarted.Apply({StatusOf("ALN-AAAAAA", "investigating", 3000, "", "Looking")}, {"ALN-AAAAAA"}));
    CHECK(!restarted.reports()[1].unavailable);
}

void TestOlderHistoryHasNoAnswers() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    std::ofstream(file, std::ios::binary)
        << "{\"version\":1,\"reports\":[{\"ticket\":\"ALN-AAAAAA\",\"receipt\":\"" + kReceipt +
               "\",\"submitted_at\":1000,\"description\":\"It froze\",\"status\":\"awaiting_player_test\",\"status_updated_at\":2000,"
               "\"fixed_version\":\"\",\"player_message\":\"Try it\",\"unseen\":true},"
               "{\"ticket\":\"ALN-BBBBBB\",\"receipt\":\"" + kReceipt +
               "\",\"submitted_at\":900,\"description\":\"It crashed\",\"status\":\"awaiting_player_test\",\"status_updated_at\":2000,"
               "\"fixed_version\":\"\",\"player_message\":\"Try it\",\"test_feedback\":\"<b>maybe</b>\",\"test_feedback_revision\":2000}]}";
    ReportHistory history(file);
    history.Load();
    CHECK(history.reports().size() == 2);
    if (history.reports().size() != 2) return;
    CHECK(PlayerTestOf(history.reports()[0]) == PlayerTest::kAwaitingAnswer && !history.reports()[0].unavailable);
    CHECK(history.reports()[0].message_unseen);
    CHECK(history.reports()[1].test_feedback.empty() && history.reports()[1].test_feedback_revision == 0);
    CHECK(PlayerTestOf(history.reports()[1]) == PlayerTest::kAwaitingAnswer);
}

void TestFeedbackWire() {
    TrackedReport report = Tracked("ALN-AAAAAA", 1000);
    report.status = kAwaitingPlayerTest;
    report.status_updated_at = 1700000000123;
    const net::Json body = IncidentFeedbackRequest(report, kTestNotFixed, SampleFacts());
    std::vector<std::string> keys;
    for (const auto& [key, value] : body.members()) keys.push_back(key);
    CHECK((keys == std::vector<std::string>{"ticket", "receipt", "revision", "result", "launcher_version", "game_build"}));
    CHECK(body["revision"].as_int() == 1700000000123 && body["result"].as_string() == "not_fixed");
    CHECK(body["launcher_version"].as_string() == "0.9.3" && body["game_build"].as_string() == "CUSA04430 1.00");
    CHECK(!Has(body.dump(), report.description));

    const auto answer = [](const std::string& code, const std::string& reply_text, std::string_view requested = kTestFixed) {
        const std::optional<net::Json> reply = net::Json::parse(reply_text);
        return FeedbackAnswerOf(code, reply ? *reply : net::Json(), requested);
    };
    CHECK(answer("ok", "{\"code\":\"ok\",\"test_feedback\":\"fixed\"}").outcome == FeedbackOutcome::kSaved);
    const FeedbackAnswer other = answer("ok", "{\"code\":\"ok\",\"test_feedback\":\"not_fixed\"}");
    CHECK(other.outcome == FeedbackOutcome::kFailed && other.code == "malformed_reply");
    CHECK(answer("stale_request", "{}").outcome == FeedbackOutcome::kStale);
    CHECK(answer("already_answered", "{}").outcome == FeedbackOutcome::kAlreadyAnswered);
    CHECK(answer("not_found", "{}").outcome == FeedbackOutcome::kGone);
    // A Worker from before test requests does not know the operation: its exact reply (HEAD server/lobby, Lote 11 probe).
    CHECK(answer("bad_request", "{\"re\":1,\"code\":\"bad_request\"}").outcome == FeedbackOutcome::kUnsupported);
    CHECK(answer("bad_request", "{\"re\":1,\"code\":\"bad_request\",\"detail\":\"revision\"}").outcome == FeedbackOutcome::kFailed);
    const FeedbackAnswer refused = answer("bad_request", "{\"code\":\"bad_request\",\"detail\":\"" + std::string(200, 'x') + "\"}");
    CHECK(refused.outcome == FeedbackOutcome::kFailed && refused.detail.size() == 80);
    for (const char* code : {net::kLinkLost, net::kUnreachable, "timeout"}) CHECK(answer(code, "").outcome == FeedbackOutcome::kUnreachable);
    CHECK(answer("limit", "{}").outcome == FeedbackOutcome::kFailed);

    const net::Json statuses = *net::Json::parse(
        "{\"reports\":[{\"ticket\":\"ALN-AAAAAA\",\"status\":\"awaiting_player_test\",\"status_updated_at\":5,\"test_feedback\":\"pending\"},"
        "{\"ticket\":\"ALN-BBBBBB\",\"status\":\"awaiting_player_test\",\"status_updated_at\":6,\"test_feedback\":\"fixed\"},"
        "{\"ticket\":\"ALN-CCCCCC\",\"status\":\"awaiting_player_test\",\"status_updated_at\":7,\"test_feedback\":\"yes\"},"
        "{\"ticket\":\"ALN-DDDDDD\",\"status\":\"investigating\",\"status_updated_at\":8}]}");
    const std::vector<ReportStatus> read = ReadReportStatuses(statuses);
    CHECK(read.size() == 4 && read[0].test_feedback.empty() && read[1].test_feedback == kTestFixed && read[2].test_feedback.empty() &&
          read[3].test_feedback.empty());
}

void TestEveryAnswerHasAFollowUp() {
    const FeedbackFollowUp saved = FeedbackFollowUpOf(FeedbackOutcome::kSaved);
    CHECK(saved.record && !saved.refresh && saved.note == FeedbackNote::kNone);
    // The service's record decides after a refusal or a lost reply, so the page checks again; only a saved answer is kept here.
    for (const FeedbackOutcome outcome : {FeedbackOutcome::kStale, FeedbackOutcome::kAlreadyAnswered, FeedbackOutcome::kGone,
                                          FeedbackOutcome::kUnreachable}) {
        const FeedbackFollowUp follow = FeedbackFollowUpOf(outcome);
        CHECK(!follow.record && follow.refresh);
    }
    for (const FeedbackOutcome outcome : {FeedbackOutcome::kUnsupported, FeedbackOutcome::kFailed}) {
        const FeedbackFollowUp follow = FeedbackFollowUpOf(outcome);
        CHECK(!follow.record && !follow.refresh && FeedbackNoteText(follow.note) != nullptr);
    }
    CHECK(FeedbackNoteText(FeedbackNote::kNone) == nullptr);
    CHECK(FeedbackFollowUpOf(FeedbackOutcome::kGone).note == FeedbackNote::kNone);

    const std::string reports = ReadAll(kSource / "launcher" / "my_reports.cpp");
    const std::string test = Body(reports, "void MyReports::DrawPlayerTest(");
    CHECK(Has(test, "\"Did this fix the issue?\"") && Has(test, "\"Yes, fixed\"") && Has(test, "\"No, still happening\""));
    CHECK(Has(test, "\"You confirmed that this issue is fixed\"") && Has(test, "\"You reported that the issue is still happening\""));
    CHECK(Has(test, "\"Send a new report\"") && Has(test, "ImGui::BeginDisabled(sending);"));
    CHECK(Has(Body(reports, "void MyReports::Refresh("), "if (!report.unavailable || asked_by_player) reports.push_back(report);"));
    CHECK(!Has(Body(reports, "void MyReports::CollectFeedback("), "receipt"));
    // Telling an old Worker apart relies on this Worker naming the field of every refused answer.
    CHECK(Has(ReadAll(kSource / "server" / "lobby" / "src" / "lobby.js"), "if (!feedback) fail('bad_request', detail, { detail });"));
}

void TestNewReportStartsFromTheForm() {
    const std::string page = ReadAll(kSource / "launcher" / "incident_page.cpp");
    const std::string draw = Body(page, "void IncidentPage::Draw(");
    CHECK(Has(draw, "if (my_reports_.TakeNewReportRequest()) {") && Has(draw, "FindLogs(true);") && Has(draw, "bring_form_into_view_ = true;"));
    CHECK(Has(draw, "\"Loading Bug Report...\"") && Has(draw, "my_reports_.Draw(ui, facts);"));
    // The logs are listed off the UI thread; the page never empties the description for a new report.
    CHECK(Has(Body(page, "void IncidentPage::FindLogs("), "FindGameLogs(folder, running_log)") &&
          Has(Body(page, "void IncidentPage::FindLogs("), ".detach();"));
    CHECK(!Has(Body(page, "void IncidentPage::CollectLogScan("), "description_"));
}

// ---- Lote 11 (R11H8M): bug_reports.json between this launcher and the one before Awaiting player test ----

std::string Sha256Hex(std::string text) {
    std::erase(text, '\r');
    const net::Digest digest = net::sha256(text.data(), text.size());
    return net::hex_encode(digest.data(), digest.size());
}

void TestLegacyCopyIsTheOldLauncher() {
    const fs::path legacy = kSource / "tests" / "legacy_report_history";
    CHECK(Sha256Hex(ReadAll(legacy / "report_history.h")) == aln_legacy::kLegacyHeaderSha256);
    CHECK(Sha256Hex(ReadAll(legacy / "report_history.cpp")) == aln_legacy::kLegacySourceSha256);
    // The old launcher keeps a report only when it knows its status.
    CHECK(aln_legacy::ReportStatusText(kAwaitingPlayerTest) == nullptr && aln_legacy::ReportStatusText("investigating") != nullptr);
}

// A copy, empty when the history does not hold the report.
TrackedReport FindReport(const ReportHistory& history, const std::string& ticket) {
    for (const TrackedReport& report : history.reports()) {
        if (report.ticket == ticket) return report;
    }
    return {};
}

aln_legacy::TrackedReport FindLegacy(const aln_legacy::ReportHistory& history, const std::string& ticket) {
    for (const aln_legacy::TrackedReport& report : history.reports()) {
        if (report.ticket == ticket) return report;
    }
    return {};
}

std::string ReceiptOf(char c) { return std::string(64, c); }

// One report in each state My reports can hold, each with its own receipt.
ReportHistory EveryState(const fs::path& file) {
    ReportHistory history(file);
    const char* tickets[] = {"ALN-AAAAAA", "ALN-BBBBBB", "ALN-CCCCCC", "ALN-DDDDDD", "ALN-EEEEEE", "ALN-FFFFFF", "ALN-GGGGGG"};
    for (int i = 0; i < 7; ++i) {
        TrackedReport report = Tracked(tickets[i], 1000 + i);
        report.receipt = ReceiptOf(char('a' + i));
        history.Add(report);
    }
    history.Apply({StatusOf("ALN-BBBBBB", "investigating", 2000, "", "Looking at it"),
                   StatusOf("ALN-CCCCCC", "fixed", 2100, "0.2.1", "Thanks"),
                   TestStatusOf("ALN-DDDDDD", 2200),
                   TestStatusOf("ALN-EEEEEE", 2300, kTestFixed),
                   TestStatusOf("ALN-FFFFFF", 2400, kTestNotFixed),
                   TestStatusOf("ALN-GGGGGG", 2500)},
                  {});
    // Answered once, then asked again: the old answer belongs to the old request.
    history.Apply({TestStatusOf("ALN-FFFFFF", 2600, "", "Please try 0.2.2")});
    for (const char* ticket : tickets) history.MarkSeen(ticket);
    history.Apply({}, {"ALN-GGGGGG"});
    return history;
}

void TestOldLauncherKeepsEveryReportAndReceipt() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    ReportHistory current = EveryState(file);
    CHECK(current.Save());
    const std::string written = ReadAll(file);
    CHECK(!Has(written, "\"status\":\"awaiting_player_test\"") && Has(written, "\"current_status\":\"awaiting_player_test\""));

    // The launcher before Awaiting player test reads and saves the same file.
    aln_legacy::ReportHistory old(file);
    old.Load();
    CHECK(old.reports().size() == 7);
    for (const TrackedReport& report : current.reports()) {
        const aln_legacy::TrackedReport kept = FindLegacy(old, report.ticket);
        CHECK(kept.ticket == report.ticket && kept.receipt == report.receipt && kept.status_updated_at == report.status_updated_at);
        CHECK(kept.ticket == report.ticket && kept.player_message == report.player_message && kept.fixed_version == report.fixed_version);
        CHECK(kept.ticket == report.ticket && aln_legacy::ReportStatusText(kept.status) != nullptr);
    }
    // It shows what it can, never a fix that was not confirmed, and asks nothing it cannot.
    CHECK(FindLegacy(old, "ALN-DDDDDD").status == "investigating" && FindLegacy(old, "ALN-AAAAAA").status == "new");
    CHECK(FindLegacy(old, "ALN-CCCCCC").status == "fixed" && FindLegacy(old, "ALN-EEEEEE").status == "investigating");
    CHECK(old.Save());
    CHECK(!Has(ReadAll(file), "current_status") && !Has(ReadAll(file), "test_feedback"));

    // Back on this launcher: every report and receipt is there; the states the old file could not hold come back from the
    // service with its next answer, as for a fresh install of the history.
    ReportHistory back(file);
    back.Load();
    CHECK(back.reports().size() == 7);
    for (const TrackedReport& report : current.reports()) {
        const TrackedReport kept = FindReport(back, report.ticket);
        CHECK(kept.ticket == report.ticket && kept.receipt == report.receipt && kept.player_message == report.player_message);
    }
    CHECK(FindReport(back, "ALN-DDDDDD").status == "investigating" && PlayerTestOf(FindReport(back, "ALN-DDDDDD")) == PlayerTest::kNone);
    const std::vector<ReportStatus> service = {
        StatusOf("ALN-AAAAAA", "new", 1000), StatusOf("ALN-BBBBBB", "investigating", 2000, "", "Looking at it"),
        StatusOf("ALN-CCCCCC", "fixed", 2100, "0.2.1", "Thanks"), TestStatusOf("ALN-DDDDDD", 2200),
        TestStatusOf("ALN-EEEEEE", 2300, kTestFixed), TestStatusOf("ALN-FFFFFF", 2600, "", "Please try 0.2.2")};
    std::vector<std::string> asked;
    for (const TrackedReport& report : back.reports()) asked.push_back(report.ticket);
    CHECK(back.Apply(service, asked));
    CHECK(PlayerTestOf(FindReport(back, "ALN-DDDDDD")) == PlayerTest::kAwaitingAnswer);
    CHECK(PlayerTestOf(FindReport(back, "ALN-EEEEEE")) == PlayerTest::kConfirmedFixed);
    CHECK(PlayerTestOf(FindReport(back, "ALN-FFFFFF")) == PlayerTest::kAwaitingAnswer);
    CHECK(FindReport(back, "ALN-GGGGGG").unavailable && FindReport(back, "ALN-GGGGGG").receipt == ReceiptOf('g'));
    // Getting the real status back is not news; nothing was seen as new before the downgrade either.
    CHECK(!back.HasUnseen() && !back.HasUnseenMessage());
}

void TestThisLauncherKeepsItsOwnStates() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    ReportHistory current = EveryState(file);
    CHECK(current.Save());
    ReportHistory again(file);
    again.Load();
    CHECK(again.reports().size() == 7);
    for (const TrackedReport& report : current.reports()) {
        const TrackedReport kept = FindReport(again, report.ticket);
        CHECK(kept.ticket == report.ticket && kept.status == report.status && kept.test_feedback == report.test_feedback &&
              kept.test_feedback_revision == report.test_feedback_revision && kept.unavailable == report.unavailable);
        CHECK(kept.ticket == report.ticket && PlayerTestOf(kept) == PlayerTestOf(report));
    }
    // A status file someone changed by hand: the plain status wins when the two disagree.
    std::ofstream(file, std::ios::binary) << "{\"version\":1,\"reports\":[{\"ticket\":\"ALN-AAAAAA\",\"receipt\":\"" + kReceipt +
                                                 "\",\"submitted_at\":1,\"status\":\"fixed\",\"current_status\":\"awaiting_player_test\","
                                                 "\"status_updated_at\":2},{\"ticket\":\"ALN-BBBBBB\",\"receipt\":\"" + kReceipt +
                                                 "\",\"submitted_at\":0,\"status\":\"investigating\",\"current_status\":\"maybe\","
                                                 "\"status_updated_at\":2}]}";
    ReportHistory edited(file);
    edited.Load();
    CHECK(edited.reports().size() == 2 && edited.reports()[0].status == "fixed" && edited.reports()[1].status == "investigating");
}

void TestOldLauncherHistoryOpensHere() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    aln_legacy::ReportHistory old(file);
    aln_legacy::TrackedReport report;
    report.ticket = "ALN-AAAAAA";
    report.receipt = kReceipt;
    report.submitted_at = 1000;
    report.description = "It froze";
    old.Add(report);
    CHECK(old.Apply({{"ALN-AAAAAA", "investigating", 2000, "", "Send a newer log"}}));
    CHECK(old.Save());
    ReportHistory current(file);
    current.Load();
    CHECK(current.reports().size() == 1 && current.reports()[0].receipt == kReceipt);
    CHECK(current.reports()[0].message_unseen && current.reports()[0].status == "investigating");
    CHECK(current.reports()[0].test_feedback.empty() && !current.reports()[0].unavailable);
}

void TestDamagedHistoryIsKeptByBothLaunchers() {
    TempFolder temp;
    const fs::path file = temp.path / kReportHistoryFile;
    const std::string damaged = "{\"version\":1,\"reports\":[{\"ticket\":\"ALN-AAAAAA\",\"receipt\":\"" + kReceipt;
    std::ofstream(file, std::ios::binary) << damaged;
    aln_legacy::ReportHistory old(file);
    old.Load();
    fs::path aside = file;
    aside += ".damaged";
    CHECK(old.reports().empty() && fs::exists(aside) && ReadAll(aside) == damaged);
    std::ofstream(file, std::ios::binary) << damaged;
    ReportHistory current(file);
    current.Load();
    // Neither launcher deletes it: it is set aside with its receipts.
    CHECK(current.reports().empty() && ReadAll(aside) == damaged);
}

int main(int argc, char** argv) {
    const bool performance_report = argc == 2 && std::string_view(argv[1]) == "--performance-report";
    const bool mission_totals = argc == 2 && std::string_view(argv[1]) == "--mission-totals";
    const bool long_folders = argc == 2 && std::string_view(argv[1]) == "--long-paths";
    if (argc > 1 && !performance_report && !mission_totals && !long_folders) {
        std::printf("usage: %s [--performance-report|--mission-totals|--long-paths]\n", argv[0]);
        return 2;
    }
    if (long_folders) {
        TestReportsWithLongPaths();
        std::printf("%d checks, %d failures\n", g_checks, g_failures);
        return g_failures ? 1 : 0;
    }
    TestMissionTotalsInReport();
    if (mission_totals) {
        std::printf("%d checks, %d failures\n", g_checks, g_failures);
        return g_failures ? 1 : 0;
    }
    TestTimelineInReport();
    TestWorstFrameInReport();
    if (performance_report) {
        std::printf("%d checks, %d failures\n", g_checks, g_failures);
        return g_failures ? 1 : 0;
    }
    TestVisualDiagnosticsKeptInClippedReport();
    TestVisualDiagnosticsAcrossChunksAndScrubbed();
    TestVisualDiagnosticsLimits();
    TestVisualCaptureAndSummaryKept();
    TestTimelineMissingAndAbsent();
    TestComposeOrderAndBudget();
    TestPadTraceBoundedInReport();
    TestReportNamesTheSessionBuild();
    TestNewestFiveFirst();
    TestBuildSectionBeforeTheSession();
    TestFewerThanFive();
    TestSessionsThatAreNotGameLogs();
    TestCurrentSessionAndLastGameplay();
    TestLauncherSessionsAreNotGameplay();
    TestDefaultLog();
    TestOneChosenLogIsSent();
    TestAddresses();
    TestDiagnosticsStay();
    TestGamepadLinesKeepNothingPrivate();
    TestLocalPaths();
    TestNames();
    TestSecrets();
    TestOtherPlayers();
    TestTextIsClean();
    TestSizeLimit();
    TestReportExactByteBoundaries();
    TestReportUtf8Boundaries();
    TestReportRetainsDiagnosticEvidence();
    TestReportFromLongGameplayLog();
    TestPreviewIsTheRequest();
    TestPreviewButton();
    TestPageStackPairs();
    TestDraftChecks();
    TestDescriptionLimit();
    TestLogListText();
    TestOutcomes();
    TestLimitsKeepTheDraft();
    TestResultComesIntoView();
    TestNoQuotaOnThePage();
    TestSentReportIsRemembered();
    TestReportsWithLongPaths();
    TestHistoryIsBounded();
    TestHistorySaveFailureKeepsThePrevious();
    TestDamagedHistoryIsSetAside();
    TestStatusChangesMarkAReportUpdated();
    TestDeveloperReplyIsKeptApartFromAStatusChange();
    TestReplyStateSurvivesARestart();
    TestOlderHistoryFilesLoadSafely();
    TestFinishedSendIsCollectedOffThePage();
    TestReplyNotice();
    TestRemoveIsLocal();
    TestStatusProtocol();
    TestStatusTexts();
    TestReceiptsStayOutOfLogsAndSettings();
    TestLookupsTakeNoAccountAndNeverBlock();
    TestNewStatusesCollectOnTheUiThread();
    TestMyReportsPageStack();
    TestRefreshLivesInTheHeader();
    TestDetailsExpandInPlace();
    TestExpandedReportIsOneFramedItem();
    TestWhatWasSentStaysInTheReport();
    TestSelectedLogButtonSitsInItsFacts();
    TestCrashNeedsItsOwnDump();
    TestLogWordsDoNotMakeACrash();
    TestDumpOfAnotherRunIsNotPaired();
    TestSelectedCrashLogAttachesByDefault();
    TestUncheckedSendsOnlyTheLog();
    TestCheckedSendsTheLogAndItsDump();
    TestUnexpectedDumpNamesAreRefused();
    TestDumpPathTraversalIsRefused();
    TestOversizedDumpIsRefusedCleanly();
    TestEmptyAndForeignDumpFiles();
    TestCrashPageKeepsItsLabels();
    TestRetryNeverFilesAgain();
    TestDumpWireMatchesTheWorker();
    TestLobbyAgrees();
    TestProductionLobbyOnly();
    TestSecondDumpOfASessionIsPaired();
    TestWholeMinidumpsOnly();
#ifdef _WIN32
    TestRealMinidumpLayout();
#endif
    TestDumpChangedAfterItWasChecked();
    TestDeviceLostIsNamedByTheLog();
    TestStartupAndShutdownCrashesPair();
    TestPlayerTestFollowsItsRequest();
    TestAnswersBelongToTheirRequest();
    TestTwoRepliesShowOneAfterTheOther();
    TestReportsDeletedOnlineKeepTheirLastState();
    TestOlderHistoryHasNoAnswers();
    TestFeedbackWire();
    TestEveryAnswerHasAFollowUp();
    TestNewReportStartsFromTheForm();
    TestLegacyCopyIsTheOldLauncher();
    TestOldLauncherKeepsEveryReportAndReceipt();
    TestThisLauncherKeepsItsOwnStates();
    TestOldLauncherHistoryOpensHere();
    TestDamagedHistoryIsKeptByBothLaunchers();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
