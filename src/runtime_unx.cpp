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

#include "net/lobby_link.h"
#include "runtime_online.h"
#include "runtime_unx.h"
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

struct Conn {
    std::mutex m;
    std::condition_variable cv;
    std::deque<uint8_t> rx;
    std::deque<std::vector<uint8_t>> work;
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

std::shared_ptr<Conn> Find(int32_t fd) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto it = g_conns.find(fd);
    return it == g_conns.end() ? nullptr : it->second;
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
    const auto began = std::chrono::steady_clock::now();
    const bool ok = lobby_call("unx.request", std::move(body), &answer, &code, kBackendTimeoutMs);
    const long ms = long(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
    ++g_requests;
    if (ok) {
        reply.reachable = true;
        reply.body = std::move(answer);
        const std::string& note = reply.body["note"].as_string();
        std::printf("UNX: %s -> %s (%ld ms)%s%s\n", req.c_str(), reply.body["status"].as_string().c_str(), ms,
                    note.empty() ? "" : "; ", note.c_str());
        return reply;
    }
    if (code == "timeout" || code == net::kUnreachable || code == net::kLinkLost || code.empty()) {
        std::printf("UNX: %s failed, the lobby did not answer (%s, %ld ms)\n", req.c_str(), code.empty() ? "no code" : code.c_str(), ms);
        return reply;
    }
    std::printf("UNX: %s refused by the lobby (%s, %ld ms)\n", req.c_str(), code.c_str(), ms);
    reply.reachable = true;
    reply.body = net::Json::Object();
    reply.body.set("status", "bad_req");
    return reply;
}

void Finish(const std::shared_ptr<Conn>& c, std::vector<uint8_t>& out) {
    c->rx.insert(c->rx.end(), out.begin(), out.end());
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

// Who ended a connection and how long each side had been quiet: the game's own shutdown (its Janitor or script) is the only
// way a connection ends that nothing here reports.
void LogGameEnd(const Conn& c, const char* how) {
    if (!c.connected || c.ended) return;
    const auto now = std::chrono::steady_clock::now();
    const auto ms = [&](std::chrono::steady_clock::time_point at) {
        return at.time_since_epoch().count() ? long(std::chrono::duration_cast<std::chrono::milliseconds>(now - at).count()) : -1L;
    };
    std::printf("UNX: the game %s connection %llu after %ld ms: %ld ms since it last wrote, %ld ms since the port last wrote, %d requests, %d pings\n",
                how, (unsigned long long)c.number, ms(c.opened), ms(c.last_in), ms(c.last_out), c.router ? c.router->requests() : 0,
                c.router ? c.router->pings() : 0);
}

void Work(std::shared_ptr<Conn> c) {
    using Clock = std::chrono::steady_clock;
    constexpr auto kReportEvery = std::chrono::seconds(60);
    std::unique_lock<std::mutex> lock(c->m);
    auto next_report = Clock::time_point::max();
    for (;;) {
        auto wait = std::chrono::milliseconds(1000);
        if (!c->ended && c->router->wants_bounties()) {
            const int64_t left = c->router->bounties_due_at() - unx::Router::now_ms();
            wait = std::chrono::milliseconds(std::clamp<int64_t>(left, 20, 1000));
        }
        c->cv.wait_for(lock, wait, [&] { return c->closed || !c->work.empty(); });
        if (c->closed) return;
        if (!c->work.empty()) {
            std::vector<uint8_t> in = std::move(c->work.front());
            c->work.pop_front();
            c->queued -= in.size();
            lock.unlock();
            std::vector<uint8_t> out = c->session->feed(in.data(), in.size());
            lock.lock();
            if (c->closed) return;
            Finish(c, out);
        }
        if (c->ended) {
            next_report = Clock::time_point::max();
            continue;
        }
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
    c->router = std::make_unique<unx::Router>(AskWorker, std::move(facts));
    c->session = std::make_unique<unx::Session>([r = c->router.get()](const unx::Value& v) { return r->handle(v); });
    c->connected = true;
    c->opened = std::chrono::steady_clock::now();
    c->worker = std::thread(Work, c);
    const uint64_t n = ++g_connections;
    c->number = n;
    std::printf("UNX: connection %llu to the virtual endpoint\n", (unsigned long long)n);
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
        if (c->connected) {
            const long ms = long(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - c->opened).count());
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
