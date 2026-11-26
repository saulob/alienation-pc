#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "incident_report.h"
#include "report_history.h"
#include "trg/launcher.h"

namespace aln {

// The Bug Report page's My reports section. Status checks and answers run off the UI thread and never hold the launcher up.
class MyReports {
public:
    explicit MyReports(std::filesystem::path history_file);

    // `facts` go with an answer to a test request.
    void Draw(trg::Ui& ui, const ReportFacts& facts);
    // Asks for the newest statuses unless a check is running. A failed check keeps the last known statuses. A report already
    // found deleted online is asked about again only when the player asks.
    void Refresh(const net::OnlineConfig& config, bool asked_by_player = false);
    // The same, unless a check ran moments ago.
    void RefreshIfStale(const net::OnlineConfig& config);
    // False when the report could not be added to the saved history; the report itself was sent.
    bool Remember(const IncidentPackage& package, const IncidentReceipt& receipt);
    bool HasUpdates();
    // An unseen developer message, which the page names before a status change.
    bool HasNewReply();
    // Opens the report the page's notice is about: a reply first, then the most recently updated.
    void ShowUpdate();
    // "Send a new report" was pressed since the last call.
    bool TakeNewReportRequest() { return std::exchange(new_report_requested_, false); }

private:
    // Shared with threads that may outlive the launcher window.
    struct StatusCheck {
        std::atomic<bool> done{false};
        std::optional<std::vector<ReportStatus>> statuses;
        std::vector<std::string> asked;
    };
    struct SentReportRead {
        std::atomic<bool> done{false};
        std::string ticket;
        std::optional<IncidentPackage> package;
    };
    struct FeedbackSend {
        std::atomic<bool> done{false};
        std::string ticket;
        int64_t revision = 0;
        std::string result;
        FeedbackAnswer answer;
    };

    void Collect();
    void CollectFeedback();
    void SaveHistory();
    void Open(const std::string& ticket);
    void Collapse();
    void ForgetSentReport();
    void ReadSentReport(const TrackedReport& report, const net::OnlineConfig& config);
    void SendFeedback(const TrackedReport& report, std::string_view result, const net::OnlineConfig& config);
    void DrawHeader(trg::Ui& ui);
    void DrawReports(trg::Ui& ui);
    void DrawRow(trg::Ui& ui, const TrackedReport& report, size_t index, std::string& toggled);
    void DrawExpanded(trg::Ui& ui, const TrackedReport& report, size_t index, std::string& toggled, std::string& removed);
    void DrawPlayerTest(trg::Ui& ui, const TrackedReport& report);
    void DrawActions(trg::Ui& ui, const TrackedReport& report, std::string& removed);
    void DrawSentReport(trg::Ui& ui);
    bool ConfirmRemoval(trg::Ui& ui);

    ReportHistory history_;
    std::shared_ptr<StatusCheck> check_;
    std::optional<std::chrono::steady_clock::time_point> last_check_;
    bool asked_by_player_ = false;
    bool check_failed_ = false;
    bool refresh_wanted_ = false;
    bool bring_detail_into_view_ = false;
    std::string open_ticket_;
    // The open report whose developer message was unseen when it opened; it reads "New reply" until it closes.
    std::string fresh_reply_;
    std::shared_ptr<SentReportRead> reading_;
    std::string sent_ticket_;
    std::string sent_text_;
    bool sent_unavailable_ = false;
    ReportFacts facts_;
    std::shared_ptr<FeedbackSend> feedback_;
    // What the last answer to this report came to, when the player should know; cleared by the next answer.
    std::string feedback_note_ticket_;
    FeedbackNote feedback_note_ = FeedbackNote::kNone;
    bool new_report_requested_ = false;
};

} // namespace aln
