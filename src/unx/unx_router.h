// Which original UNX requests this port answers, and from where (docs/UNX.md). The load balancer's first request is
// answered here; the supported requests go to the lobby Worker; every other request the game's scripts know is refused
// as the server refused a bad request, so no feature is ever reported as working that is not.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "net/json.h"
#include "unx/bounty_refresh.h"
#include "unx/unx_value.h"

namespace aln::unx {

// The virtual endpoint the game's connections reach: every original UNX host name resolves to it, and the load balancer
// sends the game to it as the "game server".
inline constexpr uint32_t kEndpointAddress = 0x7F414C4F; // 127.65.76.79 (127.65.76.78 is the peer-to-peer one)
inline constexpr uint16_t kEndpointPort = 5555;

struct BackendReply {
    bool reachable = false; // the Worker could not be asked: the connection ends and the game logs in again later
    net::Json body;         // {"status", "result"} as the Worker answered
};
using Backend = std::function<BackendReply(const net::Json& request)>;

// True for a host name the original game connects to (prod, prod-qa, qa, show, beta, nonprod).
bool is_original_host(const std::string& host);

// What the port knows about the player and tells the Worker beside the game's own request: never read from the game's
// request, never guessed (docs/UNX.md).
struct ClientFacts {
    std::string country;        // two letters the player chose, or "" for none
    bool statistics = true;     // the player lets other players see their statistics
    // The integrity flags (unx_integrity.h) of a character id as this PC knows them; -1 unknown.
    std::function<int(const std::string& character)> integrity;
    // What its mark is (IntegrityStore::mark_kind), and what the Worker decided about it with an accepted login: "state"
    // and "verified". Nothing from a Worker that recovers nobody.
    std::function<std::string(const std::string& character)> mark;
    std::function<void(const std::string& character, const net::Json& recovery)> recovery;
    // The game's Battles map started (true, with the world level it sent; -1 when it sent none) or stopped showing
    // online missions: startViewingOnlineMissions and stopViewingOnlineMissions, before they go to the Worker.
    std::function<void(bool viewing, int64_t world_level)> viewing;
    // What became of the missions this session finished (mission_runs.h), one line whenever that changes.
    std::function<void(const std::string& totals)> missions;
    // The character the Worker accepted a login of.
    std::function<void(const std::string& character)> signed_in;
};

class Router {
public:
    explicit Router(Backend backend, ClientFacts facts = ClientFacts{})
        : backend_(std::move(backend)), facts_(std::move(facts)) {}
    std::optional<Value> handle(const Value& request);
    // The backend was unreachable: the owner closes the connection so the game's own reconnect logic starts over.
    bool lost() const { return lost_; }
    int pings() const { return pings_; }
    int requests() const { return requests_; }
    // The game asked for country statistics reports: the owner pushes one right after the answer and then every minute.
    bool wants_reports() const { return subscribed_; }
    bool report_due() const { return report_due_; }
    // One `countryStatsReport` event from the Worker; nothing while the game is not subscribed or the Worker cannot answer.
    std::optional<Value> country_report();

    // The game's Battles map asked for online missions over this connection (startViewingOnlineMissions sent and not
    // refused) and has not stopped since: the Worker's online-mission events go to it. Read from the lobby's thread.
    bool viewing() const { return viewing_; }
    // The connection ended while viewing: its view ends with it, as on the original server, where a view belonged to one
    // connection. `tell_backend` asks the Worker to forget it too, so the next startViewingOnlineMissions gets the whole
    // list rather than the differences to one the game never received. False when nothing was viewing.
    bool end_viewing(bool tell_backend);
    // One online-mission event the Worker pushed, as the game reads it ({event, data}); nothing when this connection is not
    // viewing, the name is not one of the service's events or the data does not convert.
    std::optional<Value> mission_event(const std::string& event, const net::Json& data) const;

    // The game has a list of assignments: the owner asks the Worker again once its rotation boundary has passed and
    // pushes the answer as the original `bountiesUpdated` event (bounty_refresh.h). Nothing while the game never asked.
    bool wants_bounties() const { return bounties_.waiting(); }
    bool bounties_due() const { return bounties_.due(now_ms()); }
    int64_t bounties_due_at() const { return bounties_.due_at(); }
    int bounties_attempts() const { return bounties_.attempts(); }
    void ask_bounties_now() { bounties_.AskNow(now_ms()); }
    // The event, or nothing for a list the game already has or a Worker that did not answer; `outcome` says which.
    std::optional<Value> bounties_event(BountyRefresh::Outcome* outcome);
    // The ids in list order and the earliest deadline of the list the game had and of the one the last event sent.
    const std::string& bounties_before() const { return before_; }
    const std::string& bounties_after() const { return after_; }
    static int64_t now_ms();

private:
    Backend backend_;
    ClientFacts facts_;
    bool lost_ = false;
    int pings_ = 0, requests_ = 0;
    bool subscribed_ = false;
    bool report_due_ = false;
    std::atomic<bool> viewing_{false};
    BountyRefresh bounties_;
    std::string summary_, before_, after_;
    std::string character_; // of this connection's login
};

// Requests the Worker implements and requests the game knows but this port does not.
bool is_supported_request(const std::string& req);
bool is_known_unsupported_request(const std::string& req);
bool is_mission_event(const std::string& event);

} // namespace aln::unx
