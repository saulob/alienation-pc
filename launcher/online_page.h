#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "net/connection_test.h"
#include "online_client.h"
#include "online_view.h"
#include "trg/launcher.h"
#include "trg/settings.h"

namespace aln {

class LauncherSettings;

// The measured columns of the Lobby list, so every entry's buttons line up.
struct LobbyLayout {
    float flag_width = 0, join_width = 0, invade_width = 0, friend_width = 0, actions_width = 0, gap = 0, pad = 0;
};

// The launcher's Online page: online play, then with it on the Settings, Friends and Lobby tabs. Its lobby link
// (OnlineClient) runs on every launcher frame, not only while the page is shown.
class OnlinePage {
public:
    explicit OnlinePage(std::filesystem::path user_dir) : user_dir_(user_dir), client_(std::move(user_dir)) {}
    ~OnlinePage();

    // `build` is the installed game build ("CUSA00062-1.00"), empty when none is.
    void Tick(LauncherSettings& settings, const std::string& build, double now);
    // Friend requests and squad invitations waiting for an answer.
    size_t PendingRequests() const { return client_.state().incoming.size() + client_.state().invitations.size(); }
    // An accepted invitation or a Join left the pending join for the game: start it. The name is whose squad it is.
    std::optional<std::string> TakePlayRequest() { return std::exchange(play_request_, std::nullopt); }
    // Online play is on and no Connection test has finished on the game's UDP port, or one is running.
    bool PlayNeedsTest(const trg::SettingsStore& settings) const;
    // PLAY was pressed while it waits for the test: the next Draw opens its tab, scrolls to the section, brightens it for
    // a moment and focuses Run test.
    void PointToConnectionTest() {
        tab_ = OnlineTab::kSettings;
        pointed_ = true;
    }
    void Draw(trg::Ui& ui);
    // The lobby link, which the Rankings page reads through.
    OnlineClient& Client() { return client_; }
    const std::string& Build() const { return build_; }
    // The flag texture of a country code at a pixel height; an empty id shows the code instead.
    void SetFlagSource(std::function<ImTextureID(const std::string&, int)> flag) { flag_ = std::move(flag); }

private:
    struct TestResult {
        bool done = false;
        net::ConnectionReport report;
        uint16_t port = 0;
        bool recorded = false;
    };

    void RunTest(trg::Ui& ui);
    void ClearTest();
    void RecordFinishedTest(LauncherSettings& settings, bool online_on);
    void DrawOnlinePlay(trg::Ui& ui, const OnlinePlaySwitch& online);
    void DrawTabs(trg::Ui& ui, size_t friend_requests);
    void DrawFriendRequests(trg::Ui& ui);
    void DrawInvitations(trg::Ui& ui);
    void StartJoin(const OnlineClient::PendingJoin& join);
    void DrawFriendCode(trg::Ui& ui);
    void DrawConnectionTest(trg::Ui& ui);
    ConnectionStatus Status() const;
    void DrawStatusLine(trg::Ui& ui);
    void DrawStatusRows(trg::Ui& ui, const ConnectionStatus& status);
    bool DrawRequiredTestRow(trg::Ui& ui, const ConnectionTestLook& look, const char* button, bool focus);
    void DrawFriends(trg::Ui& ui);
    void DrawLobbyVisibility(trg::Ui& ui);
    void DrawCountry(trg::Ui& ui);
    void DrawLobby(trg::Ui& ui);
    void DrawLobbyHeader(trg::Ui& ui, const OnlineClient::State& state, size_t count);
    void DrawLobbyList(trg::Ui& ui, const OnlineClient::State& state, const std::vector<LobbyEntry>& entries, bool visible);
    void DrawLobbyEntry(trg::Ui& ui, const LobbyEntry& entry, const OnlineClient::State& state, const LobbyLayout& layout);
    void DrawLobbyFlag(trg::Ui& ui, const std::string& country, float line);
    void DrawHostingPreferences(trg::Ui& ui);
    void DrawLobbyStatus(trg::Ui& ui, const LobbyEntryLines& lines, float left, float right);

    std::filesystem::path user_dir_;
    std::string build_;
    bool online_on_ = false;
    std::string last_test_text_;
    bool has_last_test_ = false;
    net::ConnectionFacts last_test_;
    int64_t last_test_at_ = 0;
    OnlineClient client_;
    int country_epoch_ = -1;
    std::string country_seen_;
    OnlineTab tab_ = OnlineTab::kSettings;
    bool was_on_ = false;
    bool pointed_ = false;
    double pointed_at_ = -1e9;
    std::mutex mutex_;
    std::thread worker_;
    std::atomic<bool> testing_{false};
    TestResult test_;
    char add_code_[16] = {};
    int updated_minutes_ = -1;
    std::string updated_text_;
    std::optional<std::string> play_request_;
    std::function<ImTextureID(const std::string&, int)> flag_;
};

} // namespace aln
