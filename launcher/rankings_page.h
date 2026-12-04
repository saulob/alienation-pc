// The launcher's Rankings page: the original Country, Ark Ship, Invasion and League rankings and the player's own records.
// Everything is read over the Online page's lobby link from the same Worker services the game uses, one request at a time,
// only while the page is shown and Online play is on. Nothing here can submit a score.
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "online_client.h"
#include "rankings_model.h"
#include "trg/launcher.h"

namespace aln {

struct RankingsHooks {
    std::function<OnlineClient*()> client;
    // The flag texture of a country code at a pixel height; an empty id when there is none (the code is shown instead).
    std::function<ImTextureID(const std::string&, int)> flag;
    // The game build the launcher is set to (its league names come from that build).
    std::function<std::string()> build;
    std::function<void()> open_online_page;
    // The link state to read; the client's own when unset.
    std::function<const OnlineClient::State*()> state;
};

class RankingsPage {
public:
    explicit RankingsPage(RankingsHooks hooks);
    ~RankingsPage();
    void Draw(trg::Ui& ui);
    rankings::Tab tab() const { return tab_; }
    rankings::AnswerCache& cache() { return *cache_; }

private:
    enum class Access { kOnlineOff, kConnecting, kUnreachable, kUnsupported, kReady };
    struct Wanted {
        std::string key;
        std::string op;
        net::Json body;
    };

    struct LeagueView {
        const rankings::League* league = nullptr;
        const rankings::LeagueMember* own = nullptr;
        rankings::ServerClock clock;
        int64_t remaining_ms = 0;
    };

    const OnlineClient::State* LinkState() const;
    Access AccessNow(bool online_on) const;
    void Want(const std::string& key, const char* op, net::Json body);
    void SendWanted(double now);
    const net::Json* Answer(trg::Ui& ui, const std::string& key, double now);
    bool Failed(const std::string& key) const;
    void DrawInvalid(trg::Ui& ui);
    void ReadAnswers(double now);

    void DrawBanner(trg::Ui& ui, bool online_on);
    void DrawTop(trg::Ui& ui, Access access);
    void DrawTabs(trg::Ui& ui, Access access, double now);
    bool DrawGate(trg::Ui& ui, Access access);
    void DrawCountry(trg::Ui& ui, double now);
    void DrawBoardTab(trg::Ui& ui, bool invasion, double now);
    void DrawBoardFilters(trg::Ui& ui, bool invasion);
    void DrawBoard(trg::Ui& ui, int board, bool invasion, double now);
    bool DrawShowMe(trg::Ui& ui);
    void DrawPager(trg::Ui& ui, int64_t total, int pages, int& page);
    void DrawLeagues(trg::Ui& ui, double now);
    void DrawLeagueTable(trg::Ui& ui);
    void DrawLeagueLadder(trg::Ui& ui, int current_tier, float width, bool vertical);
    void DrawMyRecords(trg::Ui& ui, double now);
    std::string Build() const;

    const rankings::Standing* OwnStanding() const;
    std::string CountryName(const std::string& code) const;
    std::string OwnCountry() const;

    RankingsHooks hooks_;
    std::shared_ptr<rankings::AnswerCache> cache_ = std::make_shared<rankings::AnswerCache>();
    std::vector<Wanted> wanted_;
    rankings::Tab tab_ = rankings::Tab::kCountry;
    int ark_type_ = 0;
    bool ark_hardcore_ = false;
    bool ark_friends_ = false;
    int ark_page_ = 0;
    int invasion_type_ = 0;
    bool invasion_friends_ = false;
    int invasion_page_ = 0;
    int last_frame_ = -10;
    std::optional<bool> sharing_seen_;
    double league_refreshed_at_ = -1e9;
    double not_ranked_until_ = -1.0;
    bool scroll_to_own_ = false;
    std::optional<rankings::Standing> standing_;
    std::optional<rankings::CountryReport> country_;
    std::optional<rankings::LeagueState> league_state_;
    LeagueView league_view_;
};

} // namespace aln
