// The Bug Report page's work without a window: the logs it offers, the report it builds and the sending of it.
//
// A report is built into an IncidentPackage, whether or not the player previews it. The preview and the request both read
// that package's fields, so what the player can read is what goes out.
#pragma once

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "log_scrubber.h"
#include "net/json.h"
#include "net/online_config.h"
#include "performance_report.h"
#include "report_history.h"

namespace aln {

struct GameBuild;

inline constexpr size_t kMostGameLogs = 5;
inline constexpr size_t kFewestDescriptionCharacters = 10;
inline constexpr size_t kMostDescriptionCharacters = 500;
// UTF-8 bytes of log text a report sends; server/lobby/src/incidents.js takes as much (logBytes) and a frame that holds it
// with every byte escaped. A lobby from before 0.2.2 takes kLegacyLogBytes: a report it refuses as too large is sent
// once more with the shorter text.
inline constexpr size_t kMostLogBytes = 128 * 1024;
inline constexpr size_t kLegacyLogBytes = 64 * 1024;
// The start of a long log (hardware, Vulkan driver, settings, modules), kept in front of its end.
inline constexpr size_t kLogStartBytes = 12 * 1024;
// The largest crash dump this project wrote in 79 sessions is 2.9 MB (thread stacks and module lists, no heap); this leaves
// room for more threads. server/lobby/src/incidents.js refuses more.
inline constexpr size_t kMostDumpBytes = 8 * 1024 * 1024;
inline constexpr size_t kFewestDumpBytes = 32;
inline constexpr size_t kDumpChunkBytes = 64 * 1024;
// The runtime writes the dump, then the last lines of its log: the two files end within this of each other. A dump of another
// session that reused the log's number is older than that.
inline constexpr int kDumpPairingSeconds = 120;
inline constexpr int kDumpUploadAttempts = 3;
// src/crash_guard.c writes alienation_NNN_K.dmp, K = 2..19, when alienation_NNN.dmp is taken.
inline constexpr int kMostDumpAttempts = 19;

// How far a session got: kGameStarted left the launcher for the game, kGameplay reached the game's own code.
enum class LogActivity { kLauncher, kGameStarted, kGameplay };

// kNone is a session that started the game without reaching its own code.
enum class LogRole { kNone, kCurrentLauncher, kCurrentGameplay, kLastGameplay, kOtherGameplay, kOtherLauncher };

// kNone: the dump can be sent. The others say why not: kMissing and kNotThisLog mean no dump belongs to the log at all.
// kIncomplete: a minidump whose streams end past the file, as when it is cut short or still being written. kChanged: the
// file is no longer the one that was checked.
enum class DumpProblem { kNone, kMissing, kNotThisLog, kNotAFile, kEmpty, kTooLarge, kNotADump, kIncomplete, kChanged };

// How a session's log ends, read from its text alone: a session can end in a device loss without leaving a dump.
enum class LogEnding { kNone, kDeviceLost, kSimulatedDeviceLost };

struct CrashDump {
    std::filesystem::path path;
    // The log's own dump name, the one the report announces, whichever alienation_NNN[_K].dmp holds the bytes.
    std::string name;
    uintmax_t bytes = 0;
    std::filesystem::file_time_type written{};
};

struct GameLog {
    std::filesystem::path path;
    std::string name;
    std::time_t written = 0;
    uintmax_t bytes = 0;
    LogActivity activity = LogActivity::kLauncher;
    LogRole role = LogRole::kNone;
    // The session ended in a crash: its own dump exists beside it. `crash_problem` is whether that dump can be sent.
    std::optional<CrashDump> crash;
    DumpProblem crash_problem = DumpProblem::kMissing;
    LogEnding ending = LogEnding::kNone;
    // The end a report sends holds an unsupported-build diagnostic block (build_diagnostics.h).
    bool build_diagnostics = false;

    bool Crashed() const { return crash.has_value(); }
    bool CanAttachCrash() const { return crash.has_value() && crash_problem == DumpProblem::kNone; }
};

// The logs in `folder`: `running_log` (this launcher's own session) first, then newest first. Left out: other files and
// sessions that closed in the launcher without starting the game.
std::vector<GameLog> FindGameLogs(const std::filesystem::path& folder, const std::filesystem::path& running_log,
                                  size_t most = kMostGameLogs);

// "alienation_003.dmp" for "alienation_003.log"; empty for any other name.
std::string DumpNameOf(std::string_view log_name);
// Every name the crash guard can give the log's dumps: alienation_003.dmp, then alienation_003_2.dmp to _19.
std::vector<std::string> DumpNamesOf(std::string_view log_name);

// Whether `dump` may go with `log`: one of the log's own dump names, beside it, a regular file written in the log's session,
// of a size and layout a whole minidump has. A dump of another run, a path with folders in it and a link are never sent.
DumpProblem CheckCrashDump(const GameLog& log, const std::filesystem::path& dump);

// kNone while the checked dump is still the same whole file; run again just before its bytes are announced or read.
DumpProblem RecheckCrashDump(const CrashDump& dump);

LogEnding ReadLogEnding(std::string_view log_text);
// English, for Tr; nullptr for kNone.
const char* LogEndingText(LogEnding ending);

// The default of the "Attach crash report" box for a selected log.
bool DefaultAttachCrashReport(const GameLog& log);

// The log a report is most likely about: the newest that started the game, not this launcher's own session, unless a
// newer one holds an unsupported-build diagnostic block.
size_t DefaultGameLog(const std::vector<GameLog>& logs);

// English, for Tr; nullptr for kNone.
const char* LogRoleText(LogRole role);
const char* PreviewButtonText(bool preview_open);

// "Nov 5, 2026 03:51", local time.
std::string LogDateText(std::time_t written);
// "184 KB", "1.2 MB".
std::string LogSizeText(uintmax_t bytes);

// The bytes of `text` that hold its first `most` UTF-8 characters.
size_t BytesOfCharacters(std::string_view text, size_t most);
size_t CountCharacters(std::string_view text);

enum class DraftProblem { kNone, kDescriptionTooShort, kNoLog };
// Spaces around the description do not count toward its length.
DraftProblem CheckDraft(std::string_view description, bool has_log);

// The fields of the installed game and this PC that go with every report.
struct ReportFacts {
    std::string launcher_version;
    std::string game_build;
    std::string game_version;
    std::string cusa;
    std::string operating_system;
};

// The supported build the session in `log_head` ran: the game process's own line, else the launcher's last one.
const GameBuild* SessionBuild(std::string_view log_head);

// `facts` with the game build of the log's own session when it names another supported build than the launcher's.
ReportFacts SessionReportFacts(const ReportFacts& facts, const GameLog& log);

// "Windows 11 (build 26200)", "Steam Deck: SteamOS 3.6".
std::string OperatingSystemText();

struct IncidentField {
    std::string_view key;   // the request's member
    std::string_view label; // English; the preview translates it
    std::string value;
};

struct IncidentPackage {
    std::vector<IncidentField> fields;
    // Announced in the request and sent as a file after it, when the player asked for it and it still passed the check.
    std::optional<CrashDump> crash_dump;
    bool crash_dump_requested = false;
    // The log text as a lobby from before 0.2.2 takes it; empty when the full text already fits.
    std::string legacy_log_text;
    const std::string& Value(std::string_view key) const;
};

// The end of `text`, at most `most` bytes, starting on a whole line.
std::string LastBytes(std::string_view text, size_t most);

// The game writes these around a capture the player asked for in the F1 menu (Capture Visual Diagnostics).
inline constexpr char kVisualDiagnosticsBegin[] = "VISUAL DIAGNOSTICS BEGIN";
inline constexpr char kVisualDiagnosticsEnd[] = "VISUAL DIAGNOSTICS END";
inline constexpr char kVisualSummaryBegin[] = "VISUAL DIAGNOSTICS SUMMARY BEGIN";
inline constexpr char kVisualSummaryEnd[] = "VISUAL DIAGNOSTICS SUMMARY END";
inline constexpr size_t kMostVisualDiagnosticsBytes = 32 * 1024;

// The last whole block between `begin` and `end` lines of `text` (marker lines included), or empty.
std::string_view LastBlock(std::string_view text, std::string_view begin, std::string_view end);
// The last whole capture block of `text`, or empty.
std::string_view LastVisualDiagnostics(std::string_view text);
// The last whole session summary of `text`, or empty.
std::string_view LastVisualSummary(std::string_view text);

// The last whole block of the log file, read in bounded chunks from its start; empty when there is none.
std::string LastBlockOf(const std::filesystem::path& file, std::string_view begin, std::string_view end);
std::string LastVisualDiagnosticsOf(const std::filesystem::path& file);

// The log text a report sends: the end of `scrubbed`, at most `most` bytes, with each of `blocks` the end lost in front,
// in order, while they fit.
std::string WithVisualDiagnostics(std::string_view scrubbed, std::span<const std::string_view> blocks, size_t most);
std::string WithVisualDiagnostics(std::string_view scrubbed, std::string_view block, size_t most);

// The game writes the Visual Diagnostics timeline (src/aln_visual_timeline.h) and its performance incidents
// (gpu/shim/aln_perf_monitor.h) into the log itself; these are their report sections, read from the whole log. `missions` is
// the newest line on what became of the session's finished missions (src/unx/mission_runs.h).
struct LogDiagnostics {
    std::string timeline, performance, missions;
};
LogDiagnostics DiagnosticsOf(const std::filesystem::path& log);
LogDiagnostics DiagnosticsOfText(std::string_view text);

// The log text a report sends, at most `most` bytes of whole lines: the log's start when its end does not reach it,
// the missions line, the performance incidents, the timeline, the capture and summary blocks, then as much of the log's end
// as is left without the records those sections already hold. Sections that do not fit are named in a line of their own.
std::string ComposeReportLog(std::string_view scrubbed, std::string_view log_start, std::string_view timeline,
                             std::string_view performance, std::span<const std::string_view> blocks, size_t most,
                             std::string_view missions = {});

// Scrubs the log's text and bounds it. nullopt when the log cannot be read or holds nothing. With `attach_crash_dump` the log's
// own dump goes along when it can; the dump is read from the file again when it is sent, never kept in memory.
std::optional<IncidentPackage> BuildIncidentPackage(std::string_view description, const GameLog& log, const ReportFacts& facts,
                                                    const PrivateFacts& private_facts, bool attach_crash_dump = false);

std::string IncidentPreviewText(const IncidentPackage& package);
net::Json IncidentRequestBody(const IncidentPackage& package);

enum class IncidentOutcome { kSent, kRecentLimit, kDailyLimit, kUnreachable, kRefused, kServiceError };

// What a lobby answer means for the page.
IncidentOutcome IncidentOutcomeOf(const std::string& code);

// English, for Tr; nullptr unless `outcome` is one of the two limits.
const char* IncidentLimitTitle(IncidentOutcome outcome);

// kFailed: the report was filed, its crash dump did not arrive; the player can try again with the same Report ID.
enum class CrashUpload { kNotRequested, kUploaded, kFailed };

struct IncidentReceipt {
    IncidentOutcome outcome = IncidentOutcome::kServiceError;
    std::string ticket;
    // Proves ownership of this one report. Empty from a service without receipts. Never logged.
    std::string credential;
    int64_t submitted_at = 0;
    CrashUpload crash = CrashUpload::kNotRequested;
};

// What My reports keeps of a sent report.
TrackedReport TrackedReportOf(const IncidentPackage& package, const IncidentReceipt& receipt);

// The newest reports in `reports`, as the lookup operation takes them.
net::Json IncidentStatusRequest(const std::vector<TrackedReport>& reports);
std::vector<ReportStatus> ReadReportStatuses(const net::Json& answer);
// The stored report as the same fields a preview shows.
IncidentPackage SentReportOf(const net::Json& report);

inline constexpr char kIncidentOperation[] = "incident.file";
inline constexpr char kIncidentStatusOperation[] = "incident.status";
inline constexpr char kIncidentReadOperation[] = "incident.read";
inline constexpr char kIncidentDumpOperation[] = "incident.dump";
inline constexpr char kIncidentDumpEndOperation[] = "incident.dump_end";
inline constexpr char kIncidentFeedbackOperation[] = "incident.feedback";

// kStale: the test request changed or closed, so the answer was not taken. kAlreadyAnswered: this request already has the
// other answer. kGone: the service no longer has the report. kUnsupported: a service from before test requests.
enum class FeedbackOutcome { kSaved, kStale, kAlreadyAnswered, kGone, kUnsupported, kUnreachable, kFailed };

// What happened to one answer, for the log and the page: `stage` is "connect" or "call", `code` the lobby's or the
// transport's, `detail` the field the lobby named. Never a receipt.
struct FeedbackAnswer {
    FeedbackOutcome outcome = FeedbackOutcome::kFailed;
    std::string stage;
    std::string code;
    std::string detail;
};

// `reply` is the lobby's answer, null when none arrived. An accepted answer must confirm `requested`.
FeedbackAnswer FeedbackAnswerOf(const std::string& code, const net::Json& reply, std::string_view requested);

enum class FeedbackNote { kNone, kChanged, kAlreadyAnswered, kUnsupported, kUnreachable, kFailed };

// What My reports does after an answer: keep it, check the report again (the service's record decides what is shown, as
// after a reply that was lost on the way), and what to tell the player.
struct FeedbackFollowUp {
    bool record = false;
    bool refresh = false;
    FeedbackNote note = FeedbackNote::kNone;
};
FeedbackFollowUp FeedbackFollowUpOf(FeedbackOutcome outcome);
// English, for Tr; nullptr for kNone.
const char* FeedbackNoteText(FeedbackNote note);
net::Json IncidentFeedbackRequest(const TrackedReport& report, std::string_view result, const ReportFacts& facts);

// Signs in without showing the player online, sends the package and closes. Blocks: run it off the UI thread. Online Play
// does not have to be on, and the online identity is made if this PC has none.
IncidentReceipt FileIncident(const net::OnlineConfig& config, const std::filesystem::path& user_dir, const std::string& game,
                             const IncidentPackage& package);

// Sends the dump of an already filed report, in chunks read from the file, resuming from what the service already holds. Blocks.
// Uses the receipt as proof, so it needs no account and never files a second report.
CrashUpload UploadCrashDump(const net::OnlineConfig& config, const std::string& ticket, const std::string& receipt,
                            const CrashDump& dump);

// Both block, take no account and need no Online Play: the receipts are the only proof sent. nullopt when the service could
// not answer, or for FetchSentReport when it no longer has the report.
std::optional<std::vector<ReportStatus>> FetchReportStatuses(const net::OnlineConfig& config, const std::vector<TrackedReport>& reports);
std::optional<IncidentPackage> FetchSentReport(const net::OnlineConfig& config, const TrackedReport& report);
// The answer to the report's open test request (its status_updated_at). Blocks, takes no account: run it off the UI thread.
FeedbackAnswer SendTestFeedback(const net::OnlineConfig& config, const TrackedReport& report, std::string_view result,
                                const ReportFacts& facts);

} // namespace aln
