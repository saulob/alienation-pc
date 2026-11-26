// ALN-YB9NZA: the launcher's own crash dump upload against the development lobby (tools/test.ps1 starts one and passes it as
// ALN_TEST_LOBBY): a report and its dump under one Report ID, a log-only report, a dump that cannot be sent, a retry that
// resumes the report it belongs to, and the receipt that guards it. Lote 11: a test request answered from the launcher, with
// the developer's side driven through the lobby's dashboard API (ALN_TEST_ADMIN_TOKEN). No window, no production service, a
// few kilobytes of fake dump.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "incident_report.h"
#include "legacy_report_history/legacy_report_history.h"
#include "net/identity.h"
#include "net/lobby_link.h"
#include "net/online_version.h"

namespace fs = std::filesystem;
using namespace aln;

namespace {

int g_checks = 0, g_failures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(cond)) {                                                    \
            ++g_failures;                                                 \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                 \
    } while (0)

bool Has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }

struct TempFolder {
    fs::path path;
    TempFolder() {
        const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("aln-incident-upload-" + std::to_string(tick));
        fs::create_directories(path);
    }
    ~TempFolder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

const std::string kGameplayLog = "[run] 2026-11-05T03:51:00\nLauncher: closed, starting the game\nALN: game build CUSA00062 1.06\n"
                                 "Runtime: guest thread 'guest' created (stack=1048576, prio=700)\nCRASH: access violation\n";

ReportFacts Facts() { return {"0.2.0", "CUSA00062 1.06", "1.06", "CUSA00062", "Windows 11 (build 26200)"}; }

// Three chunks and a part, with a pattern that shows a lost or reordered byte.
constexpr size_t kDumpSize = 3 * kDumpChunkBytes + 123;

void PutU32(std::string& bytes, size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i) bytes[at + i] = char((value >> (8 * i)) & 0xFF);
}

// dbghelp's layout (header, one directory entry, one stream to the end) with a patterned body.
void WriteDump(const fs::path& file, size_t size) {
    std::string bytes(size, '\0');
    for (size_t i = 0; i < size; ++i) bytes[i] = char((i * 31 + 7) & 0xff);
    bytes.replace(0, 4, "MDMP");
    PutU32(bytes, 4, 0xA793);
    PutU32(bytes, 8, 1);
    PutU32(bytes, 12, 32);
    PutU32(bytes, 32, 7);
    PutU32(bytes, 36, uint32_t(size - 44));
    PutU32(bytes, 40, 44);
    std::ofstream(file, std::ios::binary | std::ios::trunc) << bytes;
}

// A gameplay log and the dump of its crash, found the way the page finds them.
GameLog CrashedLog(const fs::path& folder, bool with_dump = true) {
    const fs::path log = folder / "alienation_042.log";
    std::ofstream(log, std::ios::binary) << kGameplayLog;
    if (with_dump) WriteDump(folder / "alienation_042.dmp", kDumpSize);
    const std::vector<GameLog> logs = FindGameLogs(folder, {});
    return logs.empty() ? GameLog{} : logs[0];
}

net::OnlineConfig ConfigFor(const std::string& url) {
    net::OnlineConfig config;
    config.lobby = url;
    return config;
}

// What the service holds for a report: the answer of "incident.dump", which names where the upload stands.
struct Probe {
    std::string code;
    net::Json answer;
};

Probe Ask(const std::string& url, const std::string& ticket, const std::string& receipt) {
    Probe probe;
    net::LobbySession session;
    std::string error;
    if (!session.connect(url, &error)) {
        probe.code = "no_connection";
        return probe;
    }
    net::Json claim = net::Json::Object();
    claim.set("ticket", ticket);
    claim.set("receipt", receipt);
    const std::optional<net::Json> answer = session.call(kIncidentDumpOperation, claim, &probe.code);
    if (answer) probe.answer = *answer;
    return probe;
}

void TestReportAndDumpAreOneReport(const std::string& url) {
    TempFolder temp;
    const GameLog log = CrashedLog(temp.path);
    CHECK(log.CanAttachCrash());
    const auto package = BuildIncidentPackage("It crashed after joining a friend", log, Facts(), {}, true);
    CHECK(package && package->crash_dump);
    if (!package) return;
    const IncidentReceipt receipt = FileIncident(ConfigFor(url), temp.path / "user", net::kOnlineGame, *package);
    CHECK(receipt.outcome == IncidentOutcome::kSent && receipt.crash == CrashUpload::kUploaded);
    CHECK(receipt.ticket.rfind("ALN-", 0) == 0 && receipt.credential.size() == 64);
    const Probe held = Ask(url, receipt.ticket, receipt.credential);
    CHECK(held.code == "ok" && held.answer["complete"].as_bool() && held.answer["bytes"].as_u64() == kDumpSize &&
          held.answer["stored"].as_u64() == kDumpSize);
    // The same report is what a player reads back; the dump was never a second report.
    TrackedReport tracked = TrackedReportOf(*package, receipt);
    const std::optional<IncidentPackage> read = FetchSentReport(ConfigFor(url), tracked);
    CHECK(read && read->Value("log_file") == "alienation_042.log");

    // Sending the dump again, as a retry does, finds it there and changes nothing.
    CHECK(UploadCrashDump(ConfigFor(url), receipt.ticket, receipt.credential, *package->crash_dump) == CrashUpload::kUploaded);
}

void TestLogOnlyReportsWorkAsBefore(const std::string& url) {
    TempFolder temp;
    const GameLog log = CrashedLog(temp.path);
    const auto package = BuildIncidentPackage("It crashed after joining a friend", log, Facts(), {}, false);
    CHECK(package && !package->crash_dump);
    if (!package) return;
    const IncidentReceipt receipt = FileIncident(ConfigFor(url), temp.path / "user", net::kOnlineGame, *package);
    CHECK(receipt.outcome == IncidentOutcome::kSent && receipt.crash == CrashUpload::kNotRequested && !receipt.ticket.empty());
    CHECK(Ask(url, receipt.ticket, receipt.credential).code == "bad_request");
}

void TestDumpThatCannotBeSentIsReportedNotHidden(const std::string& url) {
    TempFolder temp;
    const GameLog log = CrashedLog(temp.path, false);
    const auto package = BuildIncidentPackage("It froze", log, Facts(), {}, true);
    CHECK(package && !package->crash_dump && package->crash_dump_requested);
    if (!package) return;
    const IncidentReceipt receipt = FileIncident(ConfigFor(url), temp.path / "user", net::kOnlineGame, *package);
    CHECK(receipt.outcome == IncidentOutcome::kSent && receipt.crash == CrashUpload::kFailed);
}

void TestRetryResumesTheSameReport(const std::string& url) {
    TempFolder temp;
    const GameLog log = CrashedLog(temp.path);
    const auto package = BuildIncidentPackage("It crashed after joining a friend", log, Facts(), {}, true);
    CHECK(package && package->crash_dump);
    if (!package || !package->crash_dump) return;

    // A first try that stops after two chunks: the connection drops.
    const net::Identity identity = net::load_identity(temp.path / "user");
    CHECK(identity.ok());
    net::LobbySession first;
    std::string error, code;
    CHECK(first.open(url, net::hello_body(identity, net::online_id("Player", identity.account), net::kOnlineGame, false), nullptr, &error));
    const std::optional<net::Json> filed = first.call(kIncidentOperation, IncidentRequestBody(*package), &code);
    CHECK(filed && (*filed)["dump"].as_string() == "expected");
    if (!filed) return;
    const std::string ticket = (*filed)["ticket"].as_string(), receipt = (*filed)["receipt"].as_string();
    net::Json claim = net::Json::Object();
    claim.set("ticket", ticket);
    claim.set("receipt", receipt);
    CHECK(first.call(kIncidentDumpOperation, claim, &code).has_value());
    std::vector<uint8_t> bytes(4 + kDumpChunkBytes);
    bytes[0] = 0x44, bytes[1] = 0x49, bytes[2] = 1, bytes[3] = 1;
    std::ifstream in(package->crash_dump->path, std::ios::binary);
    for (int chunk = 0; chunk < 2; ++chunk) {
        in.read(reinterpret_cast<char*>(bytes.data() + 4), std::streamsize(kDumpChunkBytes));
        CHECK(first.send_binary(bytes.data(), bytes.size()));
    }
    // The connection drops with the upload unfinished; how much arrived first is up to the network.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    first.close();

    // The service keeps what arrived; the retry sends the rest under the same Report ID. The service limits how often one
    // address asks, so the wait is a pause, not a poll.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const Probe waiting = Ask(url, ticket, receipt);
    const uint64_t stored = waiting.answer["stored"].as_u64();
    CHECK(waiting.code == "ok" && !waiting.answer["complete"].as_bool() && stored > 0 && stored < kDumpSize && stored % kDumpChunkBytes == 0);
    CHECK(UploadCrashDump(ConfigFor(url), ticket, receipt, *package->crash_dump) == CrashUpload::kUploaded);
}

void TestReceiptGuardsTheUpload(const std::string& url) {
    TempFolder temp;
    const GameLog log = CrashedLog(temp.path);
    const auto package = BuildIncidentPackage("It crashed after joining a friend", log, Facts(), {}, true);
    if (!package || !package->crash_dump) {
        CHECK(false);
        return;
    }
    // A report that announced no dump takes none, and a wrong receipt is not an owner.
    TempFolder other;
    const GameLog plain_log = CrashedLog(other.path, false);
    const auto plain = BuildIncidentPackage("It froze", plain_log, Facts(), {}, false);
    CHECK(plain.has_value());
    if (!plain) return;
    const IncidentReceipt filed = FileIncident(ConfigFor(url), other.path / "user", net::kOnlineGame, *plain);
    CHECK(filed.outcome == IncidentOutcome::kSent);
    CHECK(UploadCrashDump(ConfigFor(url), filed.ticket, filed.credential, *package->crash_dump) == CrashUpload::kFailed);
    CHECK(UploadCrashDump(ConfigFor(url), filed.ticket, std::string(64, 'f'), *package->crash_dump) == CrashUpload::kFailed);
    // A dump whose size is not the one announced is stopped, not sent.
    TempFolder third;
    const GameLog log3 = CrashedLog(third.path);
    const auto announced = BuildIncidentPackage("It crashed after joining a friend", log3, Facts(), {}, true);
    CHECK(announced && announced->crash_dump);
    if (!announced || !announced->crash_dump) return;
    const IncidentReceipt real = FileIncident(ConfigFor(url), third.path / "user", net::kOnlineGame, *announced);
    CHECK(real.crash == CrashUpload::kUploaded);
    CrashDump grown = *announced->crash_dump;
    grown.bytes += 10;
    CHECK(UploadCrashDump(ConfigFor(url), real.ticket, real.credential, grown) == CrashUpload::kFailed);
}

// A dump that changed after the player chose it is never announced or read; the report itself still goes.
void TestChangedDumpIsNotSent(const std::string& url) {
    TempFolder temp;
    const GameLog log = CrashedLog(temp.path);
    const auto package = BuildIncidentPackage("It crashed after joining a friend", log, Facts(), {}, true);
    if (!package || !package->crash_dump) {
        CHECK(false);
        return;
    }
    WriteDump(package->crash_dump->path, kDumpSize + 7);
    const IncidentReceipt filed = FileIncident(ConfigFor(url), temp.path / "user", net::kOnlineGame, *package);
    CHECK(filed.outcome == IncidentOutcome::kSent && filed.crash == CrashUpload::kFailed && !filed.ticket.empty());
    CHECK(Ask(url, filed.ticket, filed.credential).code == "bad_request");

    // Changed between the report and its retry: the retry stops before it asks the service anything. The service allows one
    // address 12 upload starts in a burst (server/lobby/src/abuse.js), so this suite spends them with care.
    TempFolder second;
    const GameLog log2 = CrashedLog(second.path);
    const auto announced = BuildIncidentPackage("It crashed after joining a friend", log2, Facts(), {}, true);
    if (!announced || !announced->crash_dump) {
        CHECK(false);
        return;
    }
    const net::Identity identity = net::load_identity(second.path / "user");
    net::LobbySession session;
    std::string error, code;
    CHECK(session.open(url, net::hello_body(identity, net::online_id("Player", identity.account), net::kOnlineGame, false), nullptr, &error));
    const std::optional<net::Json> answer = session.call(kIncidentOperation, IncidentRequestBody(*announced), &code);
    session.close();
    CHECK(answer && (*answer)["dump"].as_string() == "expected");
    if (!answer) return;
    const std::string ticket = (*answer)["ticket"].as_string(), receipt = (*answer)["receipt"].as_string();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    fs::last_write_time(announced->crash_dump->path, announced->crash_dump->written + std::chrono::seconds(3));
    const auto started = std::chrono::steady_clock::now();
    CHECK(UploadCrashDump(ConfigFor(url), ticket, receipt, *announced->crash_dump) == CrashUpload::kFailed);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(200));
    // Put back as it was checked, the same retry completes the same report.
    fs::last_write_time(announced->crash_dump->path, announced->crash_dump->written);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(UploadCrashDump(ConfigFor(url), ticket, receipt, *announced->crash_dump) == CrashUpload::kUploaded);
}

void TestUnreachableServiceIsAFailure() {
    TempFolder temp;
    const GameLog log = CrashedLog(temp.path);
    const auto package = BuildIncidentPackage("It crashed", log, Facts(), {}, true);
    if (!package || !package->crash_dump) {
        CHECK(false);
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    CHECK(UploadCrashDump(ConfigFor("ws://127.0.0.1:1/"), "ALN-AAAAAA", std::string(64, 'a'), *package->crash_dump) == CrashUpload::kFailed);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(30));
}


// ---- Lote 11: the developer's side through the development lobby's /admin API ----

struct HttpAnswer {
    int status = 0;
    std::string body;
};

// One HTTP/1.1 request to the loopback lobby that `url` (ws://127.0.0.1:PORT/) names, with the test token.
HttpAnswer AdminCall(const std::string& url, const std::string& method, const std::string& path, const std::string& body = {}) {
    HttpAnswer answer;
    const char* token = std::getenv("ALN_TEST_ADMIN_TOKEN");
    const size_t colon = url.rfind(':');
    if (!token || !*token || colon == std::string::npos) return answer;
    const int port = std::atoi(url.c_str() + colon + 1);
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return answer;
    const SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) return answer;
#else
    const int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return answer;
#endif
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(static_cast<uint16_t>(port));
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::string text;
    if (connect(sock, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == 0) {
        const std::string request = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + token +
                                    "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
                                    "\r\nConnection: close\r\n\r\n" + body;
        send(sock, request.data(), int(request.size()), 0);
        char buffer[4096];
        for (int got; (got = int(recv(sock, buffer, sizeof(buffer), 0))) > 0;) text.append(buffer, size_t(got));
    }
#ifdef _WIN32
    closesocket(sock);
    WSACleanup();
#else
    close(sock);
#endif
    const size_t space = text.find(' '), head_end = text.find("\r\n\r\n");
    if (space == std::string::npos || head_end == std::string::npos) return answer;
    answer.status = std::atoi(text.c_str() + space + 1);
    answer.body = text.substr(head_end + 4);
    return answer;
}

// The developer saves a status and message; the answer is the saved status.
std::optional<net::Json> SaveStatus(const std::string& url, const std::string& ticket, const std::string& status,
                                    const std::string& message) {
    net::Json change = net::Json::Object();
    change.set("status", status);
    change.set("player_message", message);
    const HttpAnswer answer = AdminCall(url, "POST", "/admin/api/incidents/" + ticket + "/status", change.dump());
    return answer.status == 200 ? net::Json::parse(answer.body) : std::nullopt;
}

std::optional<net::Json> AdminReport(const std::string& url, const std::string& ticket) {
    const HttpAnswer answer = AdminCall(url, "GET", "/admin/api/incidents/" + ticket);
    return answer.status == 200 ? net::Json::parse(answer.body) : std::nullopt;
}

// My reports' own steps: ask for the statuses, take them in, as the page does off and on the UI thread.
bool CheckReports(const std::string& url, ReportHistory& history) {
    std::vector<std::string> asked;
    for (const TrackedReport& report : history.reports()) asked.push_back(report.ticket);
    const auto statuses = FetchReportStatuses(ConfigFor(url), history.reports());
    if (!statuses) return false;
    history.Apply(*statuses, asked);
    return true;
}

void TestPlayerAnswersATestRequest(const std::string& url) {
    if (!std::getenv("ALN_TEST_ADMIN_TOKEN")) {
        std::printf("incident-upload: ALN_TEST_ADMIN_TOKEN is not set (tools/test.ps1 sets it); the test request cases cannot run\n");
        CHECK(false);
        return;
    }
    TempFolder temp;
    const GameLog log = CrashedLog(temp.path, false);
    const auto package = BuildIncidentPackage("It froze when the boss appeared", log, Facts(), {}, false);
    CHECK(package.has_value());
    if (!package) return;
    const IncidentReceipt receipt = FileIncident(ConfigFor(url), temp.path / "user", net::kOnlineGame, *package);
    CHECK(receipt.outcome == IncidentOutcome::kSent);
    if (receipt.outcome != IncidentOutcome::kSent) return;
    ReportHistory history(temp.path / "user" / kReportHistoryFile);
    CHECK(history.Add(TrackedReportOf(*package, receipt)));
    const ReportFacts facts = Facts();

    // Nothing is being asked yet: an answer is refused and stores nothing.
    CHECK(SendTestFeedback(ConfigFor(url), history.reports()[0], kTestFixed, facts).outcome == FeedbackOutcome::kStale);

    // The developer asks for a test; the launcher sees the request and its instructions as a new reply.
    const auto asked = SaveStatus(url, receipt.ticket, kAwaitingPlayerTest, "Please try 0.2.1 and tell me if it still freezes");
    CHECK(asked && (*asked)["player_feedback"].as_string() == "pending");
    CHECK(CheckReports(url, history));
    const TrackedReport request = history.reports()[0];
    CHECK(request.status == kAwaitingPlayerTest && request.message_unseen && PlayerTestOf(request) == PlayerTest::kAwaitingAnswer);
    CHECK(asked && request.status_updated_at == (*asked)["status_updated_at"].as_int());

    // Someone with only the Report ID cannot answer.
    TrackedReport stranger = request;
    stranger.receipt = std::string(64, 'f');
    CHECK(SendTestFeedback(ConfigFor(url), stranger, kTestFixed, facts).outcome == FeedbackOutcome::kGone);

    // The player answers; the first answer is final, a retry of it is safe, the other answer is refused.
    const FeedbackAnswer saved = SendTestFeedback(ConfigFor(url), request, kTestNotFixed, facts);
    CHECK(saved.outcome == FeedbackOutcome::kSaved);
    CHECK(history.RecordTestFeedback(request.ticket, request.status_updated_at, kTestNotFixed));
    CHECK(SendTestFeedback(ConfigFor(url), request, kTestNotFixed, facts).outcome == FeedbackOutcome::kSaved);
    CHECK(SendTestFeedback(ConfigFor(url), request, kTestFixed, facts).outcome == FeedbackOutcome::kAlreadyAnswered);

    // The dashboard shows exactly that answer, and the status is still the developer's.
    const auto admin = AdminReport(url, receipt.ticket);
    CHECK(admin && (*admin)["status"].as_string() == kAwaitingPlayerTest && (*admin)["player_feedback"].as_string() == "not_fixed");
    if (admin) {
        const net::Json& last = (*admin)["player_feedback_last"];
        CHECK(last["result"].as_string() == "not_fixed" && last["revision"].as_int() == request.status_updated_at);
        CHECK(last["launcher_version"].as_string() == facts.launcher_version && last["game_build"].as_string() == facts.game_build);
        CHECK(!Has((*admin).dump(), receipt.credential));
    }

    // A launcher that lost the reply learns the answer from the next check, for the request it was given to.
    ReportHistory other_pc_copy(temp.path / "copy.json");
    TrackedReport unanswered = request;
    other_pc_copy.Add(unanswered);
    CHECK(CheckReports(url, other_pc_copy));
    CHECK(PlayerTestOf(other_pc_copy.reports()[0]) == PlayerTest::kStillHappening);

    // A new request: the old answer no longer counts, and an answer to the old request is stale.
    const auto again = SaveStatus(url, receipt.ticket, kAwaitingPlayerTest, "Please try 0.2.2 instead");
    CHECK(again && (*again)["player_feedback"].as_string() == "pending");
    CHECK(SendTestFeedback(ConfigFor(url), request, kTestFixed, facts).outcome == FeedbackOutcome::kStale);
    CHECK(CheckReports(url, history));
    const TrackedReport second = history.reports()[0];
    CHECK(second.status_updated_at > request.status_updated_at && PlayerTestOf(second) == PlayerTest::kAwaitingAnswer);
    CHECK(second.message_unseen && second.player_message == "Please try 0.2.2 instead");
    CHECK(SendTestFeedback(ConfigFor(url), second, kTestFixed, facts).outcome == FeedbackOutcome::kSaved);
    const auto confirmed = AdminReport(url, receipt.ticket);
    CHECK(confirmed && (*confirmed)["player_feedback"].as_string() == "fixed" && (*confirmed)["status"].as_string() == kAwaitingPlayerTest);

    // Deleted by the developer: the launcher keeps what it knew and marks the report as no longer available.
    CHECK(AdminCall(url, "DELETE", "/admin/api/incidents/" + receipt.ticket).status == 200);
    CHECK(CheckReports(url, history));
    CHECK(history.reports()[0].unavailable && history.reports()[0].status == kAwaitingPlayerTest);
    CHECK(SendTestFeedback(ConfigFor(url), second, kTestNotFixed, facts).outcome == FeedbackOutcome::kGone);
}

// The launcher before Awaiting player test, checking its reports: its own lookup is ReadReportStatuses without the new
// field, so the lobby answer reaches it the same way.
bool CheckReportsAsOldLauncher(const std::string& url, aln_legacy::ReportHistory& history) {
    std::vector<TrackedReport> claims;
    for (const aln_legacy::TrackedReport& report : history.reports()) {
        TrackedReport claim;
        claim.ticket = report.ticket;
        claim.receipt = report.receipt;
        claims.push_back(claim);
    }
    const auto statuses = FetchReportStatuses(ConfigFor(url), claims);
    if (!statuses) return false;
    std::vector<aln_legacy::ReportStatus> old;
    for (const ReportStatus& status : *statuses) {
        old.push_back({status.ticket, status.status, status.updated_at, status.fixed_version, status.player_message});
    }
    history.Apply(old);
    return true;
}

// A downgrade and an upgrade between this launcher and the one before Awaiting player test, on one bug_reports.json, with
// the developer's side on the lobby: no report and no receipt is lost, and the real state comes back from the service.
void TestDowngradeKeepsReportsAndReceipts(const std::string& url) {
    if (!std::getenv("ALN_TEST_ADMIN_TOKEN")) {
        CHECK(false);
        return;
    }
    TempFolder temp;
    const GameLog log = CrashedLog(temp.path, false);
    const auto package = BuildIncidentPackage("It froze in the second mission", log, Facts(), {}, false);
    CHECK(package.has_value());
    if (!package) return;
    const IncidentReceipt receipt = FileIncident(ConfigFor(url), temp.path / "user", net::kOnlineGame, *package);
    CHECK(receipt.outcome == IncidentOutcome::kSent);
    if (receipt.outcome != IncidentOutcome::kSent) return;
    const fs::path file = temp.path / "user" / kReportHistoryFile;
    const ReportFacts facts = Facts();
    const auto open_here = [&] {
        ReportHistory history(file);
        history.Load();
        return history;
    };
    const auto round_trip_through_old = [&](const char* expected_status) {
        aln_legacy::ReportHistory old(file);
        old.Load();
        CHECK(old.reports().size() == 1 && old.reports()[0].receipt == receipt.credential);
        CHECK(CheckReportsAsOldLauncher(url, old));
        CHECK(old.reports().size() == 1 && old.reports()[0].status == expected_status);
        CHECK(old.Save());
    };
    {
        ReportHistory history(file);
        CHECK(history.Add(TrackedReportOf(*package, receipt)));
    }

    // Asked to test, answered Yes on this launcher.
    CHECK(SaveStatus(url, receipt.ticket, kAwaitingPlayerTest, "Please try 0.2.1").has_value());
    {
        ReportHistory history = open_here();
        CHECK(CheckReports(url, history));
        CHECK(SendTestFeedback(ConfigFor(url), history.reports()[0], kTestFixed, facts).outcome == FeedbackOutcome::kSaved);
        CHECK(history.RecordTestFeedback(receipt.ticket, history.reports()[0].status_updated_at, kTestFixed));
        CHECK(history.MarkSeen(receipt.ticket) && history.Save());
    }
    // Opened and saved by the old launcher, which knows no Awaiting player test.
    round_trip_through_old("investigating");
    {
        ReportHistory history = open_here();
        CHECK(history.reports().size() == 1 && history.reports()[0].receipt == receipt.credential);
        CHECK(CheckReports(url, history));
        const TrackedReport& back = history.reports()[0];
        CHECK(back.status == kAwaitingPlayerTest && PlayerTestOf(back) == PlayerTest::kConfirmedFixed);
        CHECK(!back.unseen && !back.message_unseen && back.player_message == "Please try 0.2.1");
        // The receipt still proves the report: the stored report reads back with it.
        const std::optional<IncidentPackage> read = FetchSentReport(ConfigFor(url), back);
        CHECK(read && read->Value("description") == "It froze in the second mission");
        CHECK(history.Save());
    }

    // A new request while the old launcher is in use: it keeps the report; this launcher asks again afterwards.
    CHECK(SaveStatus(url, receipt.ticket, kAwaitingPlayerTest, "Please try 0.2.2 instead").has_value());
    round_trip_through_old("investigating");
    {
        ReportHistory history = open_here();
        CHECK(CheckReports(url, history));
        const TrackedReport& back = history.reports()[0];
        CHECK(back.status == kAwaitingPlayerTest && PlayerTestOf(back) == PlayerTest::kAwaitingAnswer);
        CHECK(back.player_message == "Please try 0.2.2 instead" && back.receipt == receipt.credential);
        CHECK(history.Save());
    }

    // Fixed: the old launcher shows it as this one does.
    CHECK(SaveStatus(url, receipt.ticket, "fixed", "Fixed in 0.2.2").has_value());
    round_trip_through_old("fixed");
    {
        ReportHistory history = open_here();
        CHECK(history.reports()[0].status == "fixed" && history.reports()[0].receipt == receipt.credential);
        CHECK(CheckReports(url, history));
        CHECK(PlayerTestOf(history.reports()[0]) == PlayerTest::kNone);
    }
}

void TestUnreachableFeedbackIsNotAnAnswer() {
    TrackedReport report;
    report.ticket = "ALN-AAAAAA";
    report.receipt = std::string(64, 'a');
    report.status = kAwaitingPlayerTest;
    report.status_updated_at = 1000;
    const FeedbackAnswer answer = SendTestFeedback(ConfigFor("ws://127.0.0.1:1/"), report, kTestFixed, Facts());
    CHECK(answer.outcome == FeedbackOutcome::kUnreachable && answer.stage == "connect");
    CHECK(SendTestFeedback(ConfigFor(""), report, kTestFixed, Facts()).outcome == FeedbackOutcome::kUnreachable);
    CHECK(!Has(answer.detail, report.receipt));
}

} // namespace

int main() {
    const char* url = std::getenv("ALN_TEST_LOBBY");
    if (!url || !*url) {
        std::printf("incident-upload: set ALN_TEST_LOBBY to a running development lobby (tools/test.ps1 does)\n");
        return 1;
    }
    TestReportAndDumpAreOneReport(url);
    TestLogOnlyReportsWorkAsBefore(url);
    TestDumpThatCannotBeSentIsReportedNotHidden(url);
    TestRetryResumesTheSameReport(url);
    TestReceiptGuardsTheUpload(url);
    TestChangedDumpIsNotSent(url);
    TestUnreachableServiceIsAFailure();
    TestPlayerAnswersATestRequest(url);
    TestDowngradeKeepsReportsAndReceipts(url);
    TestUnreachableFeedbackIsNotAnAnswer();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
