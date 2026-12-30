#include "unx/unx_router.h"
#include "unx/league_score.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "unx/mission_runs.h"
#include "unx/unx_integrity.h"

namespace aln::unx {
namespace {

constexpr const char* kSupported[] = {
    "login",
    "updateOwnPlayerData",
    "getOtherPlayerData",
    "getGlobalStats",
    "subscribeToCountryStatsReports",
    "unsubscribeFromCountryStatsReports",
    "getCurrentLeagueGroupData",
    "joinLeague",
    "submitMissionEndStats",
    "getBounties",
    "createOnlineMission",
    "updateOnlineMission",
    "joinOnlineMission",
    "leaveOnlineMission",
    "startViewingOnlineMissions",
    "stopViewingOnlineMissions",
};

// Every other request the game's scripts send, none of which this port serves yet.
constexpr const char* kUnsupported[] = {
    "getServerInfo",     "getGlobalMissions",     "startGlobalMission",         "completeGlobalMission",
    "getOnlineMissions", "getOnlineMissionStats", "incrementOnlineMissionStats",
};

// The events of the online-mission service the Worker pushes (docs/UNX.md, Online missions).
constexpr const char* kMissionEvents[] = {
    "onlineMissionAvailable", "onlineMissionCreated", "onlineMissionUpdated", "onlineMissionDeleted",
};

// Well inside the lobby's frame limit, whose overruns count against the socket that also carries the rooms.
constexpr size_t kMaxForwarded = 16 * 1024;

constexpr const char* kHostPrefixes[] = {"prod", "prod-qa", "qa"};
constexpr const char* kHostStages[] = {"", "show", "beta", "nonprod"};
constexpr char kHostSuffix[] = "alienation.online.scee.com";

bool In(const std::string& s, const char* const* list, size_t n) {
    for (size_t i = 0; i < n; ++i)
        if (s == list[i]) return true;
    return false;
}

Value Status(const char* status) {
    Value v = Value::Table();
    v.set(*name_hash("status"), Value::String(status));
    return v;
}

// Of the whole session: a resend can come over a new connection.
MissionRuns& Missions() {
    static MissionRuns missions;
    return missions;
}

// The scripts keep whole numbers in either number type.
std::optional<int64_t> WholeNumber(const Value* v) {
    if (v && v->tag == Tag::kInt) return v->integer;
    if (v && v->tag == Tag::kFloat && v->number >= 0 && v->number < 4294967296.0f && v->number == float(int64_t(v->number)))
        return int64_t(v->number);
    return std::nullopt;
}

} // namespace

bool is_supported_request(const std::string& req) { return In(req, kSupported, sizeof(kSupported) / sizeof(*kSupported)); }

bool is_known_unsupported_request(const std::string& req) {
    return In(req, kUnsupported, sizeof(kUnsupported) / sizeof(*kUnsupported));
}

bool is_original_host(const std::string& host) {
    for (const char* prefix : kHostPrefixes)
        for (const char* stage : kHostStages) {
            std::string name = prefix;
            if (*stage) name += std::string(".") + stage;
            if (host == name + "." + kHostSuffix) return true;
        }
    return false;
}

namespace {

struct BountyList {
    bool valid = false;
    std::string signature;
    int64_t until_ms = 0; // from the Worker's own "now" to the earliest expires_at
};

// The Worker's getBounties answer: what identifies the list, and how far its rotation boundary is.
std::string describe_bounties(const net::Json& result) {
    std::string text, earliest;
    for (const net::Json& entry : result.items()) {
        text += (text.empty() ? "" : ",") + entry["id"].as_string();
        const std::string& at = entry["expires_at"].as_string();
        if (earliest.empty() || at < earliest) earliest = at;
    }
    return text + " expiring " + earliest;
}

BountyList read_bounty_list(const net::Json& body) {
    BountyList list;
    const net::Json& result = body["result"];
    if (!result.is_array() || result.size() == 0) return list;
    int64_t earliest = INT64_MAX;
    for (const net::Json& entry : result.items()) {
        const int64_t at = parse_utc_ms(entry["expires_at"].as_string());
        if (at >= 0) earliest = std::min(earliest, at);
        list.signature += entry["id"].as_string() + "@" + entry["expires_at"].as_string() + ";";
    }
    const int64_t server_now = body["now"].as_int(-1);
    list.valid = earliest != INT64_MAX && server_now >= 0;
    if (list.valid) list.until_ms = earliest - server_now;
    return list;
}

} // namespace

int64_t Router::now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool Router::end_viewing(bool tell_backend) {
    if (!viewing_.exchange(false)) return false;
    if (facts_.viewing) facts_.viewing(false, -1);
    if (!tell_backend) return true;
    net::Json body = net::Json::Object();
    body.set("req", "stopViewingOnlineMissions");
    net::Json client = net::Json::Object();
    client.set("country", facts_.country);
    client.set("statistics", facts_.statistics);
    body.set("client", std::move(client));
    backend_(body);
    return true;
}

std::optional<Value> Router::handle(const Value& request) {
    const Value* req_value = request.find(*name_hash("req"));
    if (!req_value || req_value->tag != Tag::kString) return Status("bad_req");
    const std::string& req = req_value->text;
    ++requests_;
    if (req == "ping") return ++pings_, std::nullopt;
    // Friends and blocks stay with the lobby and nothing served uses the game's list, so it is read and dropped here: a
    // long list never travels to the Worker.
    if (req == "submitFriends" || req == "submitBlockedUsers") return Status("ok");
    if (req == "getServerIP") {
        Value ip = Value::List();
        for (int shift = 24; shift >= 0; shift -= 8) ip.list.push_back(Value::Int((kEndpointAddress >> shift) & 255));
        Value result = Value::Table();
        result.set(*name_hash("ip"), std::move(ip));
        Value reply = Status("ok");
        reply.set(*name_hash("result"), std::move(result));
        return reply;
    }
    if (facts_.viewing && (req == "startViewingOnlineMissions" || req == "stopViewingOnlineMissions")) {
        const Value* data = request.find(*name_hash("data"));
        const auto world = WholeNumber(data ? data->find(*name_hash("world_level")) : nullptr);
        facts_.viewing(req == "startViewingOnlineMissions", world.value_or(-1));
    }
    if (!is_supported_request(req)) return Status("bad_req");

    net::Json body = net::Json::Object();
    body.set("req", req);
    if (const Value* data = request.find(*name_hash("data"))) {
        // The authorization code, its issuer, the session and the account id the game puts into its login are never
        // passed on: the Worker knows the player from the lobby sign-in alone.
        Value clean = *data;
        for (const char* secret : {"auth_code", "issuer_id", "session_id", "account_id"}) clean.table.erase(*name_hash(secret));
        body.set("data", to_json(clean));
    }
    std::optional<MissionRuns::Attempt> mission;
    if (req == "submitMissionEndStats") {
        const Value* data = request.find(*name_hash("data"));
        const auto number = [&](const char* name) { return WholeNumber(data ? data->find(*name_hash(name)) : nullptr).value_or(0); };
        mission = Missions().Identify(number("score"), number("aliens_killed"), number("retry_count"), now_ms(), character_,
                                      GameMission().began());
        body.set("run", mission->run);
        GameMission().Tell(body, mission->began);
    }
    // The lobby's socket can be a new one that saw no login, so the character is named.
    if (const std::string& own = mission ? mission->character : character_; !own.empty() && (mission || req == "updateOwnPlayerData"))
        body.set("character", own);
    net::Json client = net::Json::Object();
    client.set("country", facts_.country);
    client.set("statistics", facts_.statistics);
    std::string signing_in;
    if (req == "login") {
        const Value* data = request.find(*name_hash("data"));
        const Value* character = data ? data->find(*name_hash("character")) : nullptr;
        const Value* id = character ? character->find(*name_hash("id")) : nullptr;
        if (id && id->tag == Tag::kString) signing_in = id->text;
        if (facts_.integrity) client.set("integrity", signing_in.empty() ? -1 : facts_.integrity(signing_in));
        if (facts_.mark) {
            client.set("integrity_rule", kMarkRevision);
            if (const std::string mark = facts_.mark(signing_in); !mark.empty()) client.set("mark", mark);
        }
    }
    body.set("client", std::move(client));
    if (body.dump().size() > kMaxForwarded) return Status("bad_req");
    // Set before the Worker is asked: its first events can arrive before this thread reads the answer.
    if (req == "startViewingOnlineMissions") viewing_ = true;
    if (req == "stopViewingOnlineMissions") viewing_ = false;
    const int64_t began = now_ms();
    const BackendReply answer = backend_(body);
    if (mission && Missions().Note(*mission, answer.reachable, answer.body) && facts_.missions) facts_.missions(Missions().Totals());
    if (!answer.reachable) {
        // The game forgets an unanswered mission with its connection, but sends a refused one again.
        if (mission && mission->number < kMissionAttempts) return Status("bad_req");
        lost_ = true;
        return std::nullopt;
    }
    const std::string status = answer.body["status"].as_string();
    if (req == "startViewingOnlineMissions" && status != "ok") viewing_ = false;
    if (status == "ok") {
        if (req == "login") {
            character_ = signing_in;
            if (const int64_t time = answer.body["time"].as_int(-1); time >= 0) GameMission().WorkerSaid(time);
            if (facts_.signed_in) facts_.signed_in(character_);
            if (facts_.recovery && answer.body["recovery"].is_object()) facts_.recovery(character_, answer.body["recovery"]);
        }
        if (req == "subscribeToCountryStatsReports") subscribed_ = true, report_due_ = true;
        if (req == "unsubscribeFromCountryStatsReports") subscribed_ = false;
        if (req == "getBounties") {
            const BountyList list = read_bounty_list(answer.body);
            if (list.valid) bounties_.Learn(list.signature, began, list.until_ms), summary_ = describe_bounties(answer.body["result"]);
        }
    }
    Value reply = Status(status == "ok" ? "ok" : "bad_req");
    if (status == "ok" && answer.body.has("result")) {
        Value result;
        const net::Json& body = answer.body["result"];
        if (!from_json(answers_with_league(req) ? league_for_scripts(body) : body, result)) return Status("bad_req");
        reply.set(*name_hash("result"), std::move(result));
    }
    return reply;
}

bool is_mission_event(const std::string& event) {
    return In(event, kMissionEvents, sizeof(kMissionEvents) / sizeof(*kMissionEvents));
}

std::optional<Value> Router::mission_event(const std::string& event, const net::Json& data) const {
    if (!viewing_ || !is_mission_event(event) || !data.is_object()) return std::nullopt;
    Value table;
    if (!from_json(data, table)) return std::nullopt;
    Value message = Value::Table();
    message.set(*name_hash("event"), Value::String(event));
    message.set(*name_hash("data"), std::move(table));
    return message;
}

std::optional<Value> Router::country_report() {
    if (!subscribed_) return std::nullopt;
    report_due_ = false;
    net::Json body = net::Json::Object();
    body.set("req", "countryStatsReport");
    const BackendReply answer = backend_(body);
    if (!answer.reachable) {
        lost_ = true;
        return std::nullopt;
    }
    Value data;
    if (answer.body["status"].as_string() != "ok" || !from_json(answer.body["result"], data)) return std::nullopt;
    Value event = Value::Table();
    event.set(*name_hash("event"), Value::String("countryStatsReport"));
    event.set(*name_hash("data"), std::move(data));
    return event;
}

std::optional<Value> Router::bounties_event(BountyRefresh::Outcome* outcome) {
    net::Json body = net::Json::Object();
    body.set("req", "getBounties");
    const int64_t began = now_ms();
    const BackendReply answer = backend_(body);
    BountyList list;
    Value data;
    const bool answered = answer.reachable && answer.body["status"].as_string() == "ok" &&
                          (list = read_bounty_list(answer.body)).valid && from_json(answer.body["result"], data);
    *outcome = bounties_.Offer(answered, list.signature, began, list.until_ms);
    if (*outcome != BountyRefresh::Outcome::kDelivered) return std::nullopt;
    before_ = summary_;
    after_ = summary_ = describe_bounties(answer.body["result"]);
    Value event = Value::Table();
    event.set(*name_hash("event"), Value::String("bountiesUpdated"));
    event.set(*name_hash("data"), std::move(data));
    return event;
}

} // namespace aln::unx
