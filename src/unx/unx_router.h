// Which original UNX requests this port answers, and from where (docs/UNX.md). The load balancer's first request is
// answered here; the supported requests go to the lobby Worker; every other request the game's scripts know is refused
// as the server refused a bad request, so no feature is ever reported as working that is not.
#pragma once

#include <functional>
#include <optional>
#include <string>

#include "net/json.h"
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

// The identity of a finished mission, made when the game first reports it and reused for every resend of that report (the
// script resends a failed submission with `retry_count` raised), also over a new connection. Another mission, even with
// the same statistics, gets another identity. 32 lowercase hex digits.
std::string mission_run_id(int64_t score, int64_t kills, int64_t retry_count);

// True for a host name the original game connects to (prod, prod-qa, qa, show, beta, nonprod).
bool is_original_host(const std::string& host);

// What the port knows about the player and tells the Worker beside the game's own request: never read from the game's
// request, never guessed (docs/UNX.md).
struct ClientFacts {
    std::string country;        // two letters the player chose, or "" for none
    bool statistics = true;     // the player lets other players see their statistics
    // The integrity flags (unx_integrity.h) of a character id as this PC knows them; -1 unknown.
    std::function<int(const std::string& character)> integrity;
};

class Router {
public:
    explicit Router(Backend backend, ClientFacts facts = ClientFacts{})
        : backend_(std::move(backend)), facts_(std::move(facts)) {}
    std::optional<Value> handle(const Value& request);
    // The backend was unreachable: the owner closes the connection so the game's own reconnect logic starts over.
    bool lost() const { return lost_; }
    // The game asked for country statistics reports: the owner pushes one right after the answer and then every minute.
    bool wants_reports() const { return subscribed_; }
    bool report_due() const { return report_due_; }
    // One `countryStatsReport` event from the Worker; nothing while the game is not subscribed or the Worker cannot answer.
    std::optional<Value> country_report();

private:
    Backend backend_;
    ClientFacts facts_;
    bool lost_ = false;
    bool subscribed_ = false;
    bool report_due_ = false;
};

// Requests the Worker implements and requests the game knows but this port does not.
bool is_supported_request(const std::string& req);
bool is_known_unsupported_request(const std::string& req);

} // namespace aln::unx
