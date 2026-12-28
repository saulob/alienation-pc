// The original UNX Global Matrix connection (docs/UNX.md): the game's own Server_Connection threads dial the original host
// names over libSceNet TCP. With Online play on and a lobby that offers the service, those names resolve to a virtual
// endpoint inside this process and the connection is served by unx::Session, which sends each supported request to the
// lobby Worker. Nothing is ever sent to the original servers.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "aln_runtime_perf.h"
#include "net/lobby_link.h"
#include "runtime_invasion.h"
#include "runtime_online.h"
#include "runtime_unx.h"
#include "unx/league_score.h"
#include "unx/log_budget.h"
#include "unx/mission_runs.h"
#include "unx/unx_router.h"
#include "unx/unx_session.h"

#define ALN_SYSV __attribute__((sysv_abi))

namespace aln::online {
namespace {

constexpr int32_t kEIntr = int32_t(0x80410104);
constexpr int32_t kEBadF = int32_t(0x80410109);
constexpr int32_t kEInval = int32_t(0x80410116);
constexpr int32_t kEAgain = int32_t(0x80410123);
constexpr int32_t kENetUnreach = int32_t(0x80410133);
constexpr int32_t kENotConn = int32_t(0x80410039);                    // ENOTCONN 57
constexpr int32_t kEConnRefused = int32_t(0x8041003d);                // ECONNREFUSED 61
constexpr int32_t kEPipe = int32_t(0x80410020);                       // EPIPE 32
constexpr int32_t kFirstFd = 0x4000;
constexpr size_t kMaxQueued = 1 << 20;
constexpr int kBackendTimeoutMs = 8000;

using Clock = std::chrono::steady_clock;

struct QueuedEvent {
    std::string name;
    net::Json data;
    Clock::time_point queued;
};

// An online-mission event written into the stream the game reads: logged when the game's own recv has taken its last byte.
struct SentEvent {
    uint64_t end = 0;
    std::string label;
    Clock::time_point pushed;
};

struct Conn {
    std::mutex m;
    std::condition_variable cv;
    std::deque<uint8_t> rx;
    std::deque<std::vector<uint8_t>> work;
    std::deque<QueuedEvent> events; // online-mission events from the Worker, in arrival order
    std::deque<SentEvent> sent_events;
    uint64_t produced = 0;
    size_t queued = 0;
    bool connected = false, ended = false, aborted = false, nonblocking = false, closed = false;
    uint64_t number = 0, received = 0, sent = 0;
    int64_t logged_due = INT64_MIN;
    std::chrono::steady_clock::time_point last_in, last_out;
    std::chrono::steady_clock::time_point opened;
    std::unique_ptr<unx::Session> session;
    std::unique_ptr<unx::Router> router;
    std::thread worker;
};

std::mutex g_mutex;
std::map<int32_t, std::shared_ptr<Conn>> g_conns;
int32_t g_next = kFirstFd;
std::atomic<uint64_t> g_connections{0}, g_requests{0}, g_refused{0};
std::atomic<int (*)(const std::string&)> g_integrity{nullptr};
std::atomic<std::string (*)(const std::string&)> g_mark{nullptr};
std::atomic<void (*)(const std::string&, const net::Json&)> g_recovery{nullptr};

std::shared_ptr<Conn> Find(int32_t fd) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto it = g_conns.find(fd);
    return it == g_conns.end() ? nullptr : it->second;
}

void DescribeShape(const net::Json& json, std::string& out, int depth);

std::mutex g_mission_mutex;
std::string g_mission;

std::mutex g_character_mutex;
std::string g_character;

// The level and mission id the game announced last: the performance diagnostics name the mission with it.
void NoteMission(const std::string& level, const std::string& base_id) {
    std::lock_guard<std::mutex> lock(g_mission_mutex);
    g_mission = level.empty() ? std::string() : level + (base_id.empty() ? "" : " (" + base_id + ")");
}

// Game requests, Worker events and connections each get a bounded number of lines per minute.
bool LineAllowed(unx::LineBudget& budget) {
    unsigned skipped = 0;
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (!budget.Allow(now, &skipped)) return false;
    if (skipped) std::printf("UNX: %u lines of this kind were not written\n", skipped);
    return true;
}
unx::LineBudget g_request_lines(60, 60000), g_event_lines(60, 60000), g_connection_lines(30, 60000);

// The figures of a mission's end and which attempt this is, after the outcome in the log; nothing for other requests.
std::string DescribeMissionEnd(const net::Json& request, const std::string& reason) {
    if (request["req"].as_string() != "submitMissionEndStats") return {};
    const net::Json& data = request["data"];
    char text[160];
    std::snprintf(text, sizeof(text), " [XP %lld, %lld aliens killed, attempt %lld of %lld, %s]", (long long)data["score"].as_int(-1),
                  (long long)data["aliens_killed"].as_int(-1), (long long)data["retry_count"].as_int() + 1,
                  (long long)unx::kMissionAttempts, reason.c_str());
    return text;
}

// One Worker call for the router. A transport failure (no answer, the link lost) makes the connection end, so the game's
// own login retry starts over; an answer from the Worker, even a refusal, is the Worker's.
unx::BackendReply AskWorker(const net::Json& request) {
    unx::BackendReply reply;
    net::Json body = request;
    body.set("build", own_build());
    net::Json answer;
    std::string code;
    const std::string req = request["req"].as_string();
    if (req == "createOnlineMission") {
        NoteMission(request["data"]["current_level"].as_string(), request["data"]["base_id"].as_string());
        if (LineAllowed(g_request_lines)) {
            std::string shape;
            DescribeShape(request["data"], shape, 0);
            std::printf("UNX: createOnlineMission data from the game: %s\n", shape.substr(0, 900).c_str());
        }
    }
    const auto began = std::chrono::steady_clock::now();
    const bool ok = lobby_call("unx.request", std::move(body), &answer, &code, kBackendTimeoutMs);
    const long ms = long(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
    ++g_requests;
    if (ok) {
        reply.reachable = true;
        reply.body = std::move(answer);
        const std::string& note = reply.body["note"].as_string();
        const std::string league = unx::answers_with_league(req) ? unx::describe_league_scores(reply.body["result"]) : "";
        if (LineAllowed(g_request_lines))
            std::printf("UNX: %s -> %s (%ld ms)%s%.200s%s%s%s\n", req.c_str(), reply.body["status"].as_string().c_str(), ms,
                        note.empty() ? "" : "; ", note.c_str(), league.empty() ? "" : "; ", league.c_str(),
                        DescribeMissionEnd(request, unx::MissionReason(reply.body)).c_str());
        return reply;
    }
    if (code == "timeout" || code == net::kUnreachable || code == net::kLinkLost || code.empty()) {
        if (LineAllowed(g_request_lines))
            std::printf("UNX: %s failed, the lobby did not answer (%s, %ld ms)%s\n", req.c_str(), code.empty() ? "no code" : code.c_str(), ms,
                        DescribeMissionEnd(request, "no_answer").c_str());
        return reply;
    }
    if (LineAllowed(g_request_lines))
        std::printf("UNX: %s refused by the lobby (%s, %ld ms)%s\n", req.c_str(), code.c_str(), ms, DescribeMissionEnd(request, "lobby_refused").c_str());
    reply.reachable = true;
    reply.body = net::Json::Object();
    reply.body.set("status", "bad_req");
    reply.body.set("reason", "lobby_refused");
    return reply;
}

void Finish(const std::shared_ptr<Conn>& c, std::vector<uint8_t>& out) {
    c->rx.insert(c->rx.end(), out.begin(), out.end());
    c->produced += out.size();
    if (!out.empty()) c->last_out = std::chrono::steady_clock::now();
    if (!c->ended && (c->session->failed() || c->router->lost())) {
        c->ended = true;
        std::printf("UNX: connection %llu ended by the server side: %s\n", (unsigned long long)c->number,
                    c->session->failed() ? c->session->failure().c_str() : "the lobby did not answer");
    }
    c->cv.notify_all();
}

// The game's own getBounties gave it a list; once that list's rotation boundary has passed the Worker is asked again and
// a new list reaches the game as the original bountiesUpdated event. Called with the connection locked.
void RefreshAssignments(const std::shared_ptr<Conn>& c, std::unique_lock<std::mutex>& lock) {
    if (!c->router->wants_bounties()) return;
    if (!c->router->bounties_due()) {
        const int64_t due_at = c->router->bounties_due_at();
        if (c->router->bounties_attempts() == 0 && c->logged_due != due_at) {
            c->logged_due = due_at;
            std::printf("UNX: assignments refresh scheduled in %lld s (connection %llu)\n",
                        (long long)((due_at - c->router->now_ms() + 500) / 1000), (unsigned long long)c->number);
        }
        return;
    }
    const int attempt = c->router->bounties_attempts();
    if (attempt == 0) {
        std::printf("UNX: assignment rotation boundary reached (connection %llu)\n", (unsigned long long)c->number);
    }
    lock.unlock();
    unx::BountyRefresh::Outcome outcome = unx::BountyRefresh::Outcome::kFailed;
    const auto event = c->router->bounties_event(&outcome);
    std::vector<uint8_t> out;
    if (event) out = c->session->push(*event);
    lock.lock();
    if (c->closed) return;
    switch (outcome) {
    case unx::BountyRefresh::Outcome::kDelivered:
        std::printf("UNX: bountiesUpdated sent over connection %llu (%zu bytes): before %s; after %s\n", (unsigned long long)c->number,
                    out.size(), c->router->bounties_before().c_str(), c->router->bounties_after().c_str());
        break;
    case unx::BountyRefresh::Outcome::kDuplicate:
        std::printf("UNX: bountiesUpdated ignored, the Worker has the same assignments; %s\n",
                    c->router->wants_bounties() ? "asking again" : "no more attempts until the game asks itself");
        break;
    case unx::BountyRefresh::Outcome::kFailed:
        std::printf("UNX: assignments refresh failed (the Worker did not answer); %s\n",
                    c->router->wants_bounties() ? "retrying" : "no more attempts until the game asks itself");
        break;
    }
    Finish(c, out);
}

char TypeLetter(unx::Tag tag) {
    switch (tag) {
    case unx::Tag::kInt: return 'i';
    case unx::Tag::kFloat: return 'f';
    case unx::Tag::kBool: return 'b';
    case unx::Tag::kString: return 's';
    case unx::Tag::kTable: return 't';
    case unx::Tag::kList: return 'l';
    }
    return '?';
}

// Field names, wire types (i int, f float, b bool, s string, t table, l list) and the short scalar values of a record as
// the game reads it, for the log line; nothing but mission fields is ever in one.
void DescribeShape(const unx::Value& value, std::string& out, int depth) {
    if (value.tag != unx::Tag::kTable) {
        out += TypeLetter(value.tag);
        return;
    }
    out += '{';
    bool first = true;
    for (const auto& [hash, item] : value.table) {
        if (!first) out += ' ';
        first = false;
        const std::string_view name = unx::hash_name(hash);
        char hex[16];
        std::snprintf(hex, sizeof(hex), "0x%08x", hash);
        out += name.empty() ? std::string(hex) : std::string(name);
        out += ':';
        out += TypeLetter(item.tag);
        if (item.tag == unx::Tag::kInt || item.tag == unx::Tag::kBool) out += '=' + std::to_string(item.integer);
        else if (item.tag == unx::Tag::kString && item.text.size() <= 24) out += "='" + item.text + "'";
        else if (item.tag == unx::Tag::kList) out += '[' + std::to_string(item.list.size()) + ']';
        else if (item.tag == unx::Tag::kTable && depth < 2) DescribeShape(item, out, depth + 1);
    }
    out += '}';
}

void DescribeShape(const net::Json& json, std::string& out, int depth) {
    using T = net::Json::Type;
    if (json.type() != T::kObject) {
        out += json.type() == T::kInt ? 'i' : json.type() == T::kDouble ? 'f' : json.type() == T::kBool ? 'b'
             : json.type() == T::kString ? 's' : json.type() == T::kArray ? 'l' : 'n';
        return;
    }
    out += '{';
    bool first = true;
    for (const auto& [key, item] : json.members()) {
        if (!first) out += ' ';
        first = false;
        out += key + ':';
        DescribeShape(item, out, depth + 1);
        if (item.type() == T::kInt || item.type() == T::kBool) out += '=' + std::to_string(item.as_int());
        else if (item.is_string() && item.as_string().size() <= 24) out += "='" + item.as_string() + "'";
        else if (item.is_object() && depth >= 2) out += "...";
    }
    out += '}';
}

long MsSince(Clock::time_point at) {
    return long(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - at).count());
}

// The id an online-mission event names and its host's player name, for the log line.
std::string DescribeMission(const net::Json& data) {
    const net::Json& id = data["id"];
    std::string text = id.is_string() ? id.as_string() : std::to_string(id.as_int(-1));
    const std::string& host = data["host_user_id"].as_string();
    if (!host.empty()) text += " (host " + host + ")";
    return text;
}

// Pushes the queued online-mission events into the game's session. Called with the connection locked.
void DeliverMissionEvents(const std::shared_ptr<Conn>& c, std::unique_lock<std::mutex>& lock) {
    while (!c->events.empty() && !c->ended && !c->closed) {
        QueuedEvent item = std::move(c->events.front());
        c->events.pop_front();
        const std::string& name = item.name;
        const net::Json& data = item.data;
        const auto event = c->router->mission_event(name, data);
        if (!event) {
            if (LineAllowed(g_event_lines))
                std::printf("UNX: %s %s dropped (connection %llu %s)\n", name.c_str(), DescribeMission(data).c_str(),
                            (unsigned long long)c->number, c->router->viewing() ? "could not convert it" : "stopped viewing");
            continue;
        }
        lock.unlock();
        std::vector<uint8_t> out = c->session->push(*event);
        lock.lock();
        if (c->closed) return;
        if (LineAllowed(g_event_lines)) {
            std::string shape;
            if (const unx::Value* sent = event->find(*unx::name_hash("data"))) DescribeShape(*sent, shape, 0);
            std::printf("UNX: %s %s sent over connection %llu (%zu bytes, %ld ms after the Worker's event): %s\n", name.c_str(),
                        DescribeMission(data).c_str(), (unsigned long long)c->number, out.size(), MsSince(item.queued),
                        shape.substr(0, 900).c_str());
        }
        Finish(c, out);
        c->sent_events.push_back({c->produced, name + " " + DescribeMission(data), Clock::now()});
    }
}

// Who ended a connection and how long each side had been quiet: the game's own shutdown (its Janitor or script) is the only
// way a connection ends that nothing here reports.
void LogGameEnd(const Conn& c, const char* how) {
    if (!c.connected || c.ended) return;
    const auto now = std::chrono::steady_clock::now();
    const auto ms = [&](std::chrono::steady_clock::time_point at) {
        return at.time_since_epoch().count() ? long(std::chrono::duration_cast<std::chrono::milliseconds>(now - at).count()) : -1L;
    };
    if (!LineAllowed(g_connection_lines)) return;
    std::printf("UNX: the game %s connection %llu after %ld ms: %ld ms since it last wrote, %ld ms since the port last wrote, %d requests, %d pings\n",
                how, (unsigned long long)c.number, ms(c.opened), ms(c.last_in), ms(c.last_out), c.router ? c.router->requests() : 0,
                c.router ? c.router->pings() : 0);
}

bool OtherViewing(const Conn* self) {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (const auto& [fd, c] : g_conns)
        if (c.get() != self && c->router && c->router->viewing()) return true;
    return false;
}

void Work(std::shared_ptr<Conn> c) {
    constexpr auto kReportEvery = std::chrono::seconds(60);
    std::unique_lock<std::mutex> lock(c->m);
    auto next_report = Clock::time_point::max();
    // The game ended this connection while its Battles map was viewing: events in between would be lost, so the Worker
    // forgets the view unless another connection of this game still has it.
    const auto end_viewing = [&] {
        if (!c->router->viewing()) return;
        const uint64_t number = c->number;
        lock.unlock();
        const bool told = !OtherViewing(c.get());
        if (c->router->end_viewing(told))
            std::printf("UNX: connection %llu ended while viewing online missions%s\n", (unsigned long long)number,
                        told ? "; the next view starts from the whole list" : "");
        lock.lock();
    };
    for (;;) {
        auto wait = std::chrono::milliseconds(1000);
        if (!c->ended && c->router->wants_bounties()) {
            const int64_t left = c->router->bounties_due_at() - unx::Router::now_ms();
            wait = std::chrono::milliseconds(std::clamp<int64_t>(left, 20, 1000));
        }
        c->cv.wait_for(lock, wait, [&] { return c->closed || !c->work.empty() || !c->events.empty(); });
        if (c->closed) return end_viewing();
        if (!c->work.empty()) {
            std::vector<uint8_t> in = std::move(c->work.front());
            c->work.pop_front();
            c->queued -= in.size();
            lock.unlock();
            std::vector<uint8_t> out = c->session->feed(in.data(), in.size());
            lock.lock();
            if (c->closed) return end_viewing();
            Finish(c, out);
        }
        if (c->ended || c->aborted) end_viewing();
        if (c->closed) return;
        if (c->ended) {
            c->events.clear();
            next_report = Clock::time_point::max();
            continue;
        }
        DeliverMissionEvents(c, lock);
        if (c->closed) return;
        if (!c->router->wants_reports()) {
            next_report = Clock::time_point::max();
        } else if (const auto now = Clock::now(); c->router->report_due() || now >= next_report) {
            lock.unlock();
            std::vector<uint8_t> out;
            if (const auto event = c->router->country_report()) out = c->session->push(*event);
            lock.lock();
            if (c->closed) return;
            next_report = now + kReportEvery;
            Finish(c, out);
        }
        if (!c->ended) RefreshAssignments(c, lock);
    }
}

void Shutdown(const std::shared_ptr<Conn>& c) {
    {
        std::lock_guard<std::mutex> lock(c->m);
        c->closed = true;
        c->cv.notify_all();
    }
    if (c->worker.joinable()) c->worker.detach();
}

} // namespace

void unx_set_integrity_source(int (*flags)(const std::string& character)) { g_integrity.store(flags); }

void unx_set_integrity_recovery(std::string (*mark)(const std::string& character),
                                void (*decided)(const std::string& character, const net::Json& recovery)) {
    g_mark.store(mark);
    g_recovery.store(decided);
}

void unx_mission_event(const std::string& event, const net::Json& data) {
    std::vector<std::shared_ptr<Conn>> conns;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        for (const auto& [fd, c] : g_conns) conns.push_back(c);
    }
    bool queued = false;
    for (const auto& c : conns) {
        std::lock_guard<std::mutex> lock(c->m);
        if (!c->router || !c->router->viewing() || c->ended || c->closed) continue;
        c->events.push_back({event, data, Clock::now()});
        c->cv.notify_all();
        queued = true;
    }
    if (!queued && LineAllowed(g_event_lines))
        std::printf("UNX: %s %s not delivered, no connection is viewing online missions\n", event.c_str(), DescribeMission(data).c_str());
}

std::string unx_character() {
    std::lock_guard<std::mutex> lock(g_character_mutex);
    return g_character;
}

bool unx_owns(int32_t fd) { return fd >= kFirstFd && Find(fd) != nullptr; }

int32_t unx_socket() {
    std::lock_guard<std::mutex> lock(g_mutex);
    const int32_t fd = g_next++;
    g_conns[fd] = std::make_shared<Conn>();
    return fd;
}

int32_t unx_connect(int32_t fd, const uint8_t* address, uint32_t size) {
    const auto c = Find(fd);
    if (!c) return kEBadF;
    if (!address || size < 8) return kEInval;
    uint16_t port;
    uint32_t ip;
    std::memcpy(&port, address + 2, 2);
    std::memcpy(&ip, address + 4, 4);
    port = uint16_t(port >> 8 | port << 8);
    ip = __builtin_bswap32(ip);
    if (ip != unx::kEndpointAddress || port != unx::kEndpointPort || !unx_service_ready()) {
        ++g_refused;
        return kEConnRefused;
    }
    std::lock_guard<std::mutex> lock(c->m);
    if (c->connected) return kEInval;
    unx::ClientFacts facts;
    facts.country = settings().config.unx_country;
    static std::string announced = "?";
    if (announced != facts.country) {
        announced = facts.country;
        std::printf("UNX: country %s is sent to the Worker with the login\n", facts.country.empty() ? "(none)" : facts.country.c_str());
    }
    facts.statistics = settings().config.unx_statistics;
    if (const auto source = g_integrity.load()) facts.integrity = source;
    if (const auto source = g_mark.load()) facts.mark = source;
    if (const auto decided = g_recovery.load()) facts.recovery = decided;
    facts.viewing = [](bool viewing, int64_t world_level) { runtime_invasion_map_viewing(viewing ? 1 : 0, world_level); };
    facts.missions = [](const std::string& totals) { std::printf("%s\n", totals.c_str()); };
    facts.signed_in = [](const std::string& character) {
        std::lock_guard<std::mutex> own(g_character_mutex);
        g_character = character;
    };
    c->router = std::make_unique<unx::Router>(AskWorker, std::move(facts));
    c->session = std::make_unique<unx::Session>([r = c->router.get()](const unx::Value& v) { return r->handle(v); });
    c->connected = true;
    c->opened = std::chrono::steady_clock::now();
    c->worker = std::thread(Work, c);
    const uint64_t n = ++g_connections;
    c->number = n;
    if (LineAllowed(g_connection_lines)) std::printf("UNX: connection %llu to the virtual endpoint\n", (unsigned long long)n);
    return 0;
}

int64_t unx_send(int32_t fd, const void* data, uint64_t size) {
    const auto c = Find(fd);
    if (!c) return kEBadF;
    std::lock_guard<std::mutex> lock(c->m);
    if (c->aborted) return kEIntr;
    if (!c->connected) return kENotConn;
    if (c->ended || c->closed) return kEPipe;
    if (c->queued + size > kMaxQueued) return kEAgain;
    if (size) {
        c->received += size;
        c->last_in = std::chrono::steady_clock::now();
        const auto* bytes = static_cast<const uint8_t*>(data);
        c->work.emplace_back(bytes, bytes + size);
        c->queued += size_t(size);
        c->cv.notify_all();
    }
    return int64_t(size);
}

int64_t unx_recv(int32_t fd, void* buffer, uint64_t size) {
    const auto c = Find(fd);
    if (!c) return kEBadF;
    std::unique_lock<std::mutex> lock(c->m);
    for (;;) {
        if (c->aborted) return kEIntr;
        if (!c->connected) return kENotConn;
        if (!c->rx.empty()) {
            const size_t n = std::min<size_t>(c->rx.size(), size_t(size));
            auto* out = static_cast<uint8_t*>(buffer);
            for (size_t i = 0; i < n; ++i) {
                out[i] = c->rx.front();
                c->rx.pop_front();
            }
            c->sent += n;
            while (!c->sent_events.empty() && c->sent_events.front().end <= c->sent) {
                if (LineAllowed(g_event_lines))
                    std::printf("UNX: %s read by the game's recv on connection %llu, %ld ms after it was written\n",
                                c->sent_events.front().label.c_str(), (unsigned long long)c->number, MsSince(c->sent_events.front().pushed));
                c->sent_events.pop_front();
            }
            return int64_t(n);
        }
        if (c->ended || c->closed) return 0; // the server closed the connection
        if (c->nonblocking) return kEAgain;
        c->cv.wait_for(lock, std::chrono::milliseconds(20));
    }
}

int32_t unx_setsockopt(int32_t fd, int32_t level, int32_t option, const void* value, uint32_t size) {
    const auto c = Find(fd);
    if (!c) return kEBadF;
    constexpr int32_t kSolSocket = 0xffff, kSoNbio = 0x1200;
    if (level == kSolSocket && option == kSoNbio && value && size >= 4) {
        int32_t on;
        std::memcpy(&on, value, 4);
        std::lock_guard<std::mutex> lock(c->m);
        c->nonblocking = on != 0;
    }
    return 0;
}

int32_t unx_getsockinfo(int32_t fd, uint8_t* info) {
    const auto c = Find(fd);
    if (!c) return kEBadF;
    if (!info) return kEInval;
    std::lock_guard<std::mutex> lock(c->m);
    const int32_t queued = int32_t(c->rx.size());
    std::memset(info, 0, 0xa8);
    std::memcpy(info + 0x2c, &queued, 4);
    return 0;
}

int32_t unx_abort(int32_t fd) {
    const auto c = Find(fd);
    if (!c) return kEBadF;
    std::lock_guard<std::mutex> lock(c->m);
    LogGameEnd(*c, "aborted");
    c->aborted = true;
    c->cv.notify_all();
    return 0;
}

int32_t unx_shutdown(int32_t fd) {
    const auto c = Find(fd);
    if (!c) return kEBadF;
    std::lock_guard<std::mutex> lock(c->m);
    LogGameEnd(*c, "shut down");
    c->ended = true;
    c->cv.notify_all();
    return 0;
}

int32_t unx_close(int32_t fd) {
    std::shared_ptr<Conn> c;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        const auto it = g_conns.find(fd);
        if (it == g_conns.end()) return kEBadF;
        c = std::move(it->second);
        g_conns.erase(it);
    }
    {
        std::lock_guard<std::mutex> lock(c->m);
        for (const SentEvent& unread : c->sent_events)
            if (LineAllowed(g_event_lines))
                std::printf("UNX: %s was never read by the game before connection %llu closed\n", unread.label.c_str(),
                            (unsigned long long)c->number);
        if (c->connected) {
            const long ms = long(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - c->opened).count());
            if (LineAllowed(g_connection_lines))
                std::printf("UNX: connection %llu closed by the game after %ld ms (%llu bytes in, %llu out%s)\n", (unsigned long long)c->number, ms,
                            (unsigned long long)c->received, (unsigned long long)c->sent, c->ended ? ", the server side had ended it" : "");
        }
    }
    Shutdown(c);
    return 0;
}


ALN_SYSV int32_t unx_resolve_ntoa(int32_t resolver, const char* host, uint8_t* address, int32_t timeout, int32_t retry,
                                  int32_t flags) {
    (void)resolver, (void)timeout, (void)retry, (void)flags;
    if (!host || !address || !unx::is_original_host(host) || !unx_service_ready()) return kENetUnreach;
    const uint32_t ip = __builtin_bswap32(unx::kEndpointAddress);
    std::memcpy(address, &ip, 4);
    return 0;
}

} // namespace aln::online

extern "C" size_t runtime_mission_name(char* out, size_t capacity) {
    std::lock_guard<std::mutex> lock(aln::online::g_mission_mutex);
    if (!out || capacity == 0) return 0;
    const size_t length = std::min(aln::online::g_mission.size(), capacity - 1);
    std::memcpy(out, aln::online::g_mission.data(), length);
    out[length] = '\0';
    return length;
}
