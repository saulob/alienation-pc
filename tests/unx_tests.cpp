// The original UNX protocol without a game: AES-256-CTR, the typed values, the framed session, the request router, the
// virtual endpoint on a fake lobby, and the per-character integrity marks on synthetic and real saves.
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

#include "net/countries.h"
#include "net/json.h"
#include "runtime_online.h"
#include "runtime_unx.h"
#include "unx/aes256.h"
#include "unx/bounty_refresh.h"
#include "unx/log_budget.h"
#include "unx/save_preview.h"
#include "unx/unx_integrity.h"
#include "unx/unx_router.h"
#include "unx/unx_session.h"

using namespace aln;
using namespace aln::unx;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                             \
    do {                                                        \
        ++g_checks;                                             \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

// ---- the fake lobby the virtual endpoint talks to ----
std::atomic<bool> g_ready{false};
std::atomic<int> g_worker_delay_ms{0};
std::atomic<bool> g_worker_reachable{true};
std::mutex g_seen_mutex;
std::vector<net::Json> g_seen;
std::string g_bounties_json; // when set, the fake Worker answers getBounties with it

online::Settings g_settings;

} // namespace

namespace aln::online {
const Settings& settings() { return g_settings; }
std::string own_build() { return "CUSA00062-1.06"; }
bool unx_service_ready() { return g_ready.load(); }
bool lobby_call(const std::string& op, net::Json body, net::Json* reply, std::string* code, int) {
    if (g_worker_delay_ms) std::this_thread::sleep_for(std::chrono::milliseconds(g_worker_delay_ms.load()));
    if (op != "unx.request") return *code = "bad_request", false;
    {
        std::lock_guard<std::mutex> lock(g_seen_mutex);
        g_seen.push_back(body);
    }
    if (!g_worker_reachable) return *code = "timeout", false;
    if (body["req"].as_string() == "getBounties") {
        std::lock_guard<std::mutex> lock(g_seen_mutex);
        if (!g_bounties_json.empty()) {
            *reply = *net::Json::parse(g_bounties_json);
            return *code = "ok", true;
        }
    }
    net::Json answer = net::Json::Object();
    answer.set("status", "ok");
    net::Json result = net::Json::Object();
    result.set("id", 7);
    answer.set("result", std::move(result));
    *reply = std::move(answer);
    *code = "ok";
    return true;
}
} // namespace aln::online

namespace {

using Bytes = std::vector<uint8_t>;

Bytes FromHex(const char* hex) {
    Bytes out;
    for (const char* p = hex; p[0] && p[1]; p += 2) out.push_back(uint8_t(std::strtoul(std::string(p, 2).c_str(), nullptr, 16)));
    return out;
}

uint32_t H(const char* name) {
    if (const auto hash = name_hash(name)) return *hash;
    std::printf("unlisted UNX field name: %s\n", name);
    std::exit(1);
}

Value Request(const char* req, uint32_t seq, Value data = Value()) {
    Value v = Value::Table();
    v.set(H("req"), Value::String(req));
    v.set(H("seq"), Value::Int(seq));
    if (data.tag == Tag::kTable) v.set(H("data"), std::move(data));
    return v;
}

// ---- AES ----
void TestAes() {
    const Bytes fips_key = FromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    const Bytes plain = FromHex("00112233445566778899aabbccddeeff");
    uint8_t out[16];
    aes256_encrypt_block(fips_key.data(), plain.data(), out);
    CHECK(Bytes(out, out + 16) == FromHex("8ea2b7ca516745bfeafc49904b496089")); // FIPS-197 C.3

    const Bytes key = FromHex("78b7e430519a89517b8dbe78270b5ccb2848f6fd991f2f3bb2e13576423a34ce");
    Bytes iv(16), data(50);
    for (int i = 0; i < 16; ++i) iv[i] = uint8_t(0x10 + i);
    for (int i = 0; i < 50; ++i) data[i] = uint8_t(i);
    AesCtr ctr(key.data(), iv.data());
    Bytes enc = data;
    ctr.apply(enc.data(), 7); // the stream continues across calls
    ctr.apply(enc.data() + 7, 43);
    CHECK(enc == FromHex("8c8c65a913a3c72453cdbbc9228a48e879935b31e1d579fae188e6af2b7a59f56273ba7c19c7cd6c234bf223e38ec351ac5f"));
    AesCtr back(key.data(), iv.data());
    back.apply(enc.data(), enc.size());
    CHECK(enc == data);

    Bytes wrap(16, 0);
    std::memset(wrap.data() + 8, 0xff, 8); // the counter carries into the high half
    Bytes zeros(40, 0);
    AesCtr carry(key.data(), wrap.data());
    carry.apply(zeros.data(), zeros.size());
    CHECK(zeros == FromHex("f7c5349b8c167b9afae0b02fff3d44640ff3ff61f8793b79d3e6d4cc0153876af3d2494791087e43"));
}

// ---- values ----
void TestValues() {
    Bytes bytes;
    CHECK(marshal(ping_message(), bytes));
    // the body of the 33-byte ping frame the game's Pinger thread queues (the executable holds it, unx_static_tests.py)
    CHECK(bytes == FromHex("0400027" "21a4ece030000000470696e6799d226580000000000"));

    Value v = Value::Table();
    v.set(0x30, Value::Int(-5));
    v.set(0x10, Value::Float(1.5f));
    v.set(0x20, Value::Bool(true));
    Value list = Value::List();
    list.list.push_back(Value::String("a"));
    list.list.push_back(Value::Table());
    v.set(0x40, std::move(list));
    CHECK(marshal(v, bytes));
    const auto back = unmarshal(bytes.data(), bytes.size());
    CHECK(back && back->table.size() == 4 && back->find(0x30)->integer == 0xfffffffbll);
    CHECK(back->find(0x10)->number == 1.5f && back->find(0x20)->integer == 1 && back->find(0x40)->list.size() == 2);
    CHECK(bytes[0] == 4 && bytes[1] == 0 && bytes[2] == 4 && bytes[3] == 0 && bytes[4] == 0 && bytes[5] == 0 && bytes[6] == 0x10); // by key

    CHECK(!unmarshal(FromHex("06").data(), 1));                 // a type above 5 reads as void
    CHECK(!unmarshal(FromHex("0000").data(), 2));               // truncated
    CHECK(!unmarshal(FromHex("0000000001ff").data(), 6));       // trailing bytes
    CHECK(!unmarshal(FromHex("030000000a61").data(), 6));       // string longer than the buffer
    CHECK(!unmarshal(nullptr, 0));
    const Bytes zero_key = FromHex("04000100000000" "0000000001");
    const auto skipped = unmarshal(zero_key.data(), zero_key.size());
    CHECK(skipped && skipped->table.empty()); // the game skips an entry with key 0

    Value deep = Value::Int(1);
    for (int i = 0; i < 20; ++i) {
        Value outer = Value::List();
        outer.list.push_back(std::move(deep));
        deep = std::move(outer);
    }
    CHECK(!marshal(deep, bytes)); // nesting beyond the game's limit
    Value huge = Value::String(std::string(0x10000, 'x'));
    CHECK(!marshal(huge, bytes));

    CHECK(name_hash("req") == 0x721a4ece && !name_hash("nonsense") && hash_name(0x99d22658) == "seq" && hash_name(1).empty());
    Value round;
    CHECK(from_json(to_json(*back), round) && round.table.size() == back->table.size());
    CHECK(!from_json(*net::Json::parse("{\"bogus_name\":1}"), round));
    CHECK(!from_json(*net::Json::parse("{\"id\":null}"), round));
    CHECK(from_json(*net::Json::parse("{\"id\":1.5}"), round) && round.find(H("id"))->tag == Tag::kFloat && round.find(H("id"))->number == 1.5f);
    CHECK(from_json(*net::Json::parse("{\"id\":\"x\",\"0x00000030\":[1,true]}"), round) && round.table.size() == 2);
}

// ---- the session ----
Bytes DrainOne(ClientCodec& client, Session& server, const Value& message, std::vector<Value>& replies) {
    const Bytes frame = client.frame(message);
    const Bytes out = server.feed(frame.data(), frame.size());
    for (Value& v : client.read(out.data(), out.size())) replies.push_back(std::move(v));
    return out;
}

void TestSession() {
    const uint8_t client_nonce[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    int handled = 0;
    Session server(
        [&](const Value& request) -> std::optional<Value> {
            ++handled;
            const Value* req = request.find(H("req"));
            if (req->text == "ping") return std::nullopt;
            Value reply = Value::Table();
            reply.set(H("status"), Value::String("ok"));
            if (req->text == "big") {
                Value list = Value::List();
                for (int i = 0; i < 200; ++i) list.list.push_back(Value::String("player number " + std::to_string(i)));
                reply.set(H("result"), std::move(list));
            }
            return reply;
        },
        std::string("SERVERNO"));
    ClientCodec client(client_nonce);

    const Bytes hello = client.hello();
    CHECK(hello == FromHex("000000080102030405060708"));
    Bytes answer = server.feed(hello.data(), 5); // the handshake arrives in pieces
    CHECK(answer.empty());
    answer = server.feed(hello.data() + 5, hello.size() - 5);
    CHECK(answer.size() == 12 && Bytes(answer.begin(), answer.begin() + 4) == FromHex("00000008") &&
          std::memcmp(answer.data() + 4, "SERVERNO", 8) == 0);
    CHECK(client.accept_reply(answer.data(), answer.size()));

    std::vector<Value> replies;
    DrainOne(client, server, Request("login", 0), replies);
    CHECK(replies.size() == 1 && replies[0].find(H("seq"))->integer == 0 && replies[0].find(H("status"))->text == "ok");
    DrainOne(client, server, Request("x", 41), replies);
    CHECK(replies.size() == 2 && replies[1].find(H("seq"))->integer == 41); // the request's seq is echoed
    const size_t before = replies.size();
    DrainOne(client, server, ping_message(), replies);
    CHECK(replies.size() == before && handled == 3); // the client's own pings are never answered
    const Bytes big = DrainOne(client, server, Request("big", 5), replies);
    CHECK(replies.size() == before + 1 && replies.back().find(H("result"))->list.size() == 200);
    CHECK(big.size() < 4 + 4 + 200 * 20); // larger than 0x400 bytes: sent deflated
    // two requests in one write, answered in order, with the keystream continuing
    Bytes both = client.frame(Request("a", 100));
    const Bytes second = client.frame(Request("b", 101));
    both.insert(both.end(), second.begin(), second.end());
    const Bytes out = server.feed(both.data(), both.size());
    const auto pair = client.read(out.data(), out.size());
    CHECK(pair.size() == 2 && pair[0].find(H("seq"))->integer == 100 && pair[1].find(H("seq"))->integer == 101);
    // one byte at a time
    ClientCodec slow(client_nonce);
    Session byte_server([](const Value&) -> std::optional<Value> { return Value::Table(); }, std::string("SERVERNO"));
    const Bytes h2 = slow.hello();
    Bytes ans;
    for (uint8_t b : h2) { const Bytes o = byte_server.feed(&b, 1); ans.insert(ans.end(), o.begin(), o.end()); }
    CHECK(ans.size() == 12 && slow.accept_reply(ans.data(), 12));
    const Bytes f2 = slow.frame(Request("x", 3));
    Bytes got;
    for (uint8_t b : f2) { const Bytes o = byte_server.feed(&b, 1); got.insert(got.end(), o.begin(), o.end()); }
    CHECK(slow.read(got.data(), got.size()).size() == 1 && !byte_server.failed());

    // streams the game would not produce end the session
    struct Bad { const char* name; Bytes tail; };
    const Bad bads[] = {
        {"a frame shorter than its inflate size field", FromHex("00000003aabbcc")},
        {"a frame of 0x10000 bytes", FromHex("00010000")},
        {"a length of zero", FromHex("00000000")},
    };
    for (const Bad& bad : bads) {
        Session s([](const Value&) -> std::optional<Value> { return Value::Table(); }, std::string("SERVERNO"));
        s.feed(hello.data(), hello.size());
        s.feed(bad.tail.data(), bad.tail.size());
        CHECK(s.failed());
        CHECK(s.feed(hello.data(), hello.size()).empty()); // nothing more is read or answered
    }
    Session wrong_hello([](const Value&) -> std::optional<Value> { return Value::Table(); });
    const Bytes not_eight = FromHex("000000090102030405060708");
    wrong_hello.feed(not_eight.data(), not_eight.size());
    CHECK(wrong_hello.failed());
    Session flood([](const Value&) -> std::optional<Value> { return Value::Table(); });
    flood.feed(hello.data(), hello.size());
    const Bytes junk(0x30000, 0x41);
    flood.feed(junk.data(), junk.size());
    CHECK(flood.failed());
    // a garbled body (decrypts to nonsense) ends the session rather than answering
    Session garbled([](const Value&) -> std::optional<Value> { return Value::Table(); }, std::string("SERVERNO"));
    garbled.feed(hello.data(), hello.size());
    const Bytes frame = FromHex("00000009" "000000000001020304");
    garbled.feed(frame.data(), frame.size());
    CHECK(garbled.failed());
}

// ---- the router ----
struct FakeBackend {
    int calls = 0;
    net::Json last;
    BackendReply reply;
    Backend fn() {
        return [this](const net::Json& request) {
            ++calls;
            last = request;
            return reply;
        };
    }
};

void TestRouter() {
    CHECK(is_original_host("prod.alienation.online.scee.com") && is_original_host("prod.show.alienation.online.scee.com") &&
          is_original_host("prod.beta.alienation.online.scee.com") && is_original_host("prod-qa.nonprod.alienation.online.scee.com") &&
          is_original_host("qa.show.alienation.online.scee.com"));
    CHECK(!is_original_host("alienation.online.scee.com") && !is_original_host("prod.alienation.online.scee.com.evil.example") &&
          !is_original_host("example.com") && !is_original_host("") && !is_original_host("PROD.alienation.online.scee.com"));

    FakeBackend backend;
    backend.reply.reachable = true;
    backend.reply.body = *net::Json::parse("{\"status\":\"ok\",\"result\":{\"id\":42}}");
    ClientFacts facts;
    facts.country = "br";
    facts.statistics = false;
    facts.integrity = [](const std::string& id) { return id == "known" ? 1 : -1; };
    Router router(backend.fn(), facts);

    const auto lb = router.handle(Request("getServerIP", 0));
    CHECK(lb && lb->find(H("status"))->text == "ok" && backend.calls == 0);
    const Value* ip = lb->find(H("result"))->find(H("ip"));
    CHECK(ip && ip->list.size() == 4 && ip->list[0].integer == 127 && ip->list[1].integer == 65 && ip->list[2].integer == 76 &&
          ip->list[3].integer == 79);
    CHECK(!router.handle(Request("ping", 0)) && !router.lost() && backend.calls == 0);
    for (const char* req : {"submitFriends", "submitBlockedUsers"}) {
        Value list = Value::List();
        for (int i = 0; i < 4000; ++i) list.list.push_back(Value::String("a long friend name number " + std::to_string(i)));
        Value friends = Value::Table();
        friends.set(H("ids"), std::move(list));
        const auto accepted = router.handle(Request(req, 9, std::move(friends)));
        CHECK(accepted && accepted->find(H("status"))->text == "ok" && backend.calls == 0); // dropped, never forwarded
    }
    Value oversized = Value::Table();
    oversized.set(H("ids"), Value::String(std::string(20000, 'x')));
    const auto too_big = router.handle(Request("login", 0, std::move(oversized)));
    CHECK(too_big && too_big->find(H("status"))->text == "bad_req" && backend.calls == 0);

    Value data = Value::Table();
    Value character = Value::Table();
    character.set(H("id"), Value::String("known"));
    character.set(H("level"), Value::Int(14));
    data.set(H("character"), std::move(character));
    data.set(H("country"), Value::String("zz")); // what the game says about the country is never trusted
    data.set(H("auth_code"), Value::String("ALIENATIONPC"));
    data.set(H("issuer_id"), Value::Int(256));
    data.set(H("session_id"), Value::String("s"));
    data.set(H("account_id"), Value::String("123456789"));
    const auto login = router.handle(Request("login", 0, data));
    CHECK(login && backend.calls == 1 && login->find(H("status"))->text == "ok");
    CHECK(login->find(H("result"))->find(H("id"))->integer == 42);
    CHECK(backend.last["req"].as_string() == "login" && backend.last["data"]["character"]["id"].as_string() == "known" &&
          backend.last["data"]["character"]["level"].as_int() == 14);
    for (const char* secret : {"auth_code", "issuer_id", "session_id", "account_id"}) CHECK(!backend.last["data"].has(secret));
    CHECK(backend.last["client"]["country"].as_string() == "br" && !backend.last["client"]["statistics"].as_bool(true) &&
          backend.last["client"]["integrity"].as_int(99) == 1);
    CHECK(backend.last.dump().find("ALIENATIONPC") == std::string::npos);
    CHECK(router.handle(Request("login", 0, data)) && backend.last["client"]["integrity"].as_int() == 1);
    Value other = Value::Table();
    Value other_character = Value::Table();
    other_character.set(H("id"), Value::String("never seen"));
    other.set(H("character"), std::move(other_character));
    router.handle(Request("login", 0, other));
    CHECK(backend.last["client"]["integrity"].as_int(99) == -1);

    // the game's requests this port does not serve are refused as a bad request, without asking the Worker
    const int calls = backend.calls;
    for (const char* req : {"getServerInfo", "getGlobalMissions", "startGlobalMission", "completeGlobalMission",
                            "getOnlineMissions", "getOnlineMissionStats", "incrementOnlineMissionStats", "unknown", ""}) {
        const auto refused = router.handle(Request(req, 3));
        CHECK(refused && refused->find(H("status"))->text == "bad_req" && !refused->find(H("result")));
    }
    CHECK(backend.calls == calls);
    CHECK(is_known_unsupported_request("getServerInfo") && is_supported_request("getBounties") && !is_known_unsupported_request("login") && is_supported_request("getGlobalStats") &&
          is_supported_request("joinLeague") && is_supported_request("submitMissionEndStats") && !is_supported_request("getServerInfo"));
    for (const char* req : {"createOnlineMission", "updateOnlineMission", "joinOnlineMission", "leaveOnlineMission",
                            "startViewingOnlineMissions", "stopViewingOnlineMissions"})
        CHECK(is_supported_request(req) && !is_known_unsupported_request(req));
    CHECK(is_mission_event("onlineMissionCreated") && is_mission_event("onlineMissionAvailable") &&
          is_mission_event("onlineMissionUpdated") && is_mission_event("onlineMissionDeleted") &&
          !is_mission_event("onlineMissionStatsUpdated") && !is_mission_event("countryStatsReport"));
    CHECK(router.handle(Value::Table())->find(H("status"))->text == "bad_req"); // no req at all

    // INV-N6F842: the Battles map's start and stop of its online missions are reported with the game's world level and
    // go to the Worker; the connection is viewing from the moment the start is sent until it is refused or stopped.
    {
        std::vector<std::pair<bool, int64_t>> seen;
        ClientFacts viewing = facts;
        viewing.viewing = [&](bool on, int64_t level) { seen.emplace_back(on, level); };
        FakeBackend worker;
        worker.reply.reachable = true;
        worker.reply.body = *net::Json::parse("{\"status\":\"ok\"}");
        Router map(worker.fn(), viewing);
        const auto with_level = [](Value level) {
            Value data = Value::Table();
            data.set(H("matchmaking_value"), Value::Int(0));
            data.set(H("world_level"), std::move(level));
            return data;
        };
        const net::Json record = *net::Json::parse(
            R"({"id":12,"base_type":"story_mission","base_id":"7","host_player_id":"3","host_user_id":"Host",)"
            R"("members":[{"player_id":"3","user_id":"Host"},{"player_id":"4","user_id":"Inv","is_invader":true}],)"
            R"("metadata":{"server_id":1,"test_mode":false,"0x7765a245":4097},"invasion_allowed":true})");
        CHECK(!map.viewing() && !map.mission_event("onlineMissionCreated", record));
        CHECK(map.handle(Request("startViewingOnlineMissions", 11, with_level(Value::Int(4))))->find(H("status"))->text == "ok");
        CHECK(worker.calls == 1 && worker.last["req"].as_string() == "startViewingOnlineMissions" &&
              worker.last["data"]["world_level"].as_int() == 4 && map.viewing());
        const auto created = map.mission_event("onlineMissionCreated", record);
        CHECK(created && created->find(H("event"))->text == "onlineMissionCreated");
        const Value* data = created ? created->find(H("data")) : nullptr;
        // Player ids stay strings: the game's player cache (player_info_get/add) takes no other key (INV-F8C293).
        CHECK(data && data->find(H("id"))->integer == 12 && data->find(H("host_player_id"))->tag == Tag::kString &&
              data->find(H("host_player_id"))->text == "3" && data->find(H("members"))->list[0].find(H("player_id"))->text == "3" &&
              data->find(H("host_user_id"))->text == "Host" && data->find(H("members"))->list.size() == 2 &&
              data->find(H("members"))->list[1].find(H("is_invader"))->integer == 1 &&
              data->find(H("metadata"))->find(0x7765a245u)->integer == 4097);
        CHECK(map.mission_event("onlineMissionDeleted", *net::Json::parse(R"({"id":12})")));
        CHECK(!map.mission_event("onlineMissionStatsUpdated", record) && !map.mission_event("onlineMissionCreated", net::Json::Array()) &&
              !map.mission_event("onlineMissionCreated", *net::Json::parse(R"({"id":12,"no_such_field":1})")));
        map.handle(Request("startViewingOnlineMissions", 12, with_level(Value::Float(2.0f))));
        map.handle(Request("startViewingOnlineMissions", 13, with_level(Value::Float(2.5f))));
        map.handle(Request("startViewingOnlineMissions", 14, with_level(Value::String("3"))));
        map.handle(Request("startViewingOnlineMissions", 15));
        map.handle(Request("stopViewingOnlineMissions", 16));
        CHECK(!map.viewing() && !map.mission_event("onlineMissionCreated", record));
        Value game = Value::Table();
        game.set(0xcdcd51cfu, Value::Int(7)); // matchmaking_value, as the game's scripts key it
        game.set(0x372f710fu, Value::Int(0)); // world_level
        worker.reply.body = *net::Json::parse("{\"status\":\"bad_req\"}");
        CHECK(map.handle(Request("startViewingOnlineMissions", 17, std::move(game)))->find(H("status"))->text == "bad_req");
        CHECK(!map.viewing() && worker.calls == 7);
        CHECK((seen == std::vector<std::pair<bool, int64_t>>{{true, 4}, {true, 2}, {true, -1}, {true, -1}, {true, -1}, {false, -1}, {true, 0}}));

        // A connection that ends while viewing ends its view: the Worker forgets it when no other connection views.
        worker.reply.body = *net::Json::parse("{\"status\":\"ok\"}");
        CHECK(!map.end_viewing(true) && worker.calls == 7);
        map.handle(Request("startViewingOnlineMissions", 18, with_level(Value::Int(1))));
        CHECK(map.viewing() && worker.calls == 8);
        CHECK(map.end_viewing(true) && !map.viewing() && worker.calls == 9 &&
              worker.last["req"].as_string() == "stopViewingOnlineMissions" && worker.last["client"].is_object());
        CHECK(!map.end_viewing(true) && worker.calls == 9);
        map.handle(Request("startViewingOnlineMissions", 19, with_level(Value::Int(1))));
        CHECK(map.end_viewing(false) && !map.viewing() && worker.calls == 10 && !map.mission_event("onlineMissionCreated", record));
        CHECK(seen.size() == 11 && seen[8] == std::make_pair(false, int64_t(-1)) && seen[10] == std::make_pair(false, int64_t(-1)));

        // The host's help_call reaches the Worker by name, the room description it carries (metadata) included.
        worker.reply.body = *net::Json::parse("{\"status\":\"ok\",\"result\":{\"id\":12}}");
        Value help = Value::Table();
        help.set(H("base_type"), Value::String("story_mission"));
        help.set(H("base_id"), Value::String("7"));
        help.set(H("is_private"), Value::Bool(false));
        Value metadata = Value::Table();
        metadata.set(H("server_id"), Value::Int(1));
        metadata.set(0xe5368957u, Value::Int(2));
        help.set(H("metadata"), std::move(metadata));
        const auto made = map.handle(Request("createOnlineMission", 18, std::move(help)));
        CHECK(made && made->find(H("status"))->text == "ok" && made->find(H("result"))->find(H("id"))->integer == 12);
        CHECK(worker.last["req"].as_string() == "createOnlineMission" && worker.last["data"]["base_type"].as_string() == "story_mission" &&
              worker.last["data"]["metadata"]["server_id"].as_int() == 1 && worker.last["data"]["metadata"]["0xe5368957"].as_int() == 2 &&
              !worker.last["data"]["is_private"].as_bool(true));
    }

    backend.reply.body = *net::Json::parse("{\"status\":\"bad_req\"}");
    const auto no = router.handle(Request("getGlobalStats", 1));
    CHECK(no && no->find(H("status"))->text == "bad_req" && !no->find(H("result")));
    backend.reply.body = *net::Json::parse("{\"status\":\"ok\",\"result\":[{\"id\":1,\"character\":{\"level\":3}}]}");
    const auto list = router.handle(Request("getOtherPlayerData", 2));
    CHECK(list && list->find(H("result"))->list.size() == 1 && list->find(H("result"))->list[0].find(H("character"))->find(H("level"))->integer == 3);
    backend.reply.body = *net::Json::parse("{\"status\":\"ok\",\"result\":{\"not_a_known_field\":1}}");
    CHECK(router.handle(Request("getGlobalStats", 4))->find(H("status"))->text == "bad_req"); // a name the game cannot hold

    backend.reply.reachable = false;
    CHECK(!router.lost());
    CHECK(!router.handle(Request("getGlobalStats", 5)) && router.lost());
}

void TestRankingRequests() {
    FakeBackend backend;
    backend.reply.reachable = true;
    Router router(backend.fn());

    backend.reply.body = *net::Json::parse(
        "{\"status\":\"ok\",\"result\":{\"current\":{\"id\":3,\"tier_index\":1,\"starts_at\":\"2026-12-01T00:00:00Z\","
        "\"end_time\":\"2026-12-08T00:00:00Z\",\"members_promote\":[{\"id\":9,\"score\":500}],\"members_remain\":[],"
        "\"members_demote\":[]},\"concluded\":[]}}");
    Value data = Value::Table();
    data.set(H("score"), Value::Int(1200));
    data.set(H("aliens_killed"), Value::Int(14));
    data.set(H("league_group_id"), Value::Int(3));
    const auto league = router.handle(Request("submitMissionEndStats", 7, data));
    CHECK(league && league->find(H("status"))->text == "ok");
    CHECK(backend.last["req"].as_string() == "submitMissionEndStats" && backend.last["data"]["score"].as_int() == 1200 &&
          backend.last["data"]["aliens_killed"].as_int() == 14 && backend.last["data"]["league_group_id"].as_int() == 3);
    const Value* current = league->find(H("result"))->find(H("current"));
    CHECK(current && current->find(H("id"))->integer == 3 && current->find(H("tier_index"))->integer == 1 &&
          current->find(H("end_time"))->text == "2026-12-08T00:00:00Z" &&
          current->find(H("members_promote"))->list[0].find(H("score"))->integer == 500);

    // a mission keeps one identity over its resends and over a new connection; the next mission has its own
    CHECK(backend.last["run"].as_string().size() == 32);
    const std::string first_run = backend.last["run"].as_string();
    Value retry = data;
    retry.set(H("retry_count"), Value::Int(1));
    router.handle(Request("submitMissionEndStats", 7, retry));
    CHECK(backend.last["run"].as_string() == first_run);
    Router reconnected(backend.fn());
    reconnected.handle(Request("submitMissionEndStats", 7, retry));
    CHECK(backend.last["run"].as_string() == first_run);
    router.handle(Request("submitMissionEndStats", 7, data));
    CHECK(backend.last["run"].as_string() != first_run && backend.last["run"].as_string().size() == 32);
    const std::string second_run = backend.last["run"].as_string();
    // with equal figures a resend continues the mission whose last attempt it follows, whatever was sent in between
    Value other_data = data;
    other_data.set(H("score"), Value::Int(5));
    router.handle(Request("submitMissionEndStats", 7, other_data));
    retry.set(H("retry_count"), Value::Int(2));
    router.handle(Request("submitMissionEndStats", 7, retry));
    CHECK(backend.last["run"].as_string() == first_run);
    retry.set(H("retry_count"), Value::Int(1));
    router.handle(Request("submitMissionEndStats", 7, retry));
    CHECK(backend.last["run"].as_string() == second_run);

    // subscribing starts country reports: the first is due at once, then the owner paces them
    CHECK(!router.wants_reports() && !router.country_report());
    backend.reply.body = *net::Json::parse("{\"status\":\"ok\"}");
    CHECK(router.handle(Request("subscribeToCountryStatsReports", 8))->find(H("status"))->text == "ok");
    CHECK(router.wants_reports() && router.report_due());
    backend.reply.body = *net::Json::parse(
        "{\"status\":\"ok\",\"result\":{\"current_stats\":{\"created_at\":\"2026-12-02T10:00:00Z\",\"stats\":["
        "{\"country\":\"br\",\"score_high_bits\":1,\"score_low_bits\":7,\"score_ratio\":2.5,"
        "\"total_aliens_killed_high_bits\":0,\"total_aliens_killed_low_bits\":9}]}}}");
    const auto event = router.country_report();
    CHECK(event && event->find(H("event"))->text == "countryStatsReport" && !router.report_due());
    const Value* stats = event ? event->find(H("data"))->find(H("current_stats")) : nullptr;
    CHECK(stats && stats->find(H("created_at"))->text == "2026-12-02T10:00:00Z" && stats->find(H("stats"))->list.size() == 1);
    CHECK(stats && stats->find(H("stats"))->list[0].find(H("country"))->text == "br" &&
          stats->find(H("stats"))->list[0].find(H("score_high_bits"))->integer == 1 &&
          stats->find(H("stats"))->list[0].find(H("score_ratio"))->number == 2.5f);
    CHECK(backend.last["req"].as_string() == "countryStatsReport");
    backend.reply.body = *net::Json::parse("{\"status\":\"ok\"}");
    CHECK(router.handle(Request("unsubscribeFromCountryStatsReports", 9))->find(H("status"))->text == "ok");
    CHECK(!router.wants_reports() && !router.country_report());

    // a refused subscription never starts reports; a lost Worker ends the connection
    backend.reply.body = *net::Json::parse("{\"status\":\"bad_req\"}");
    CHECK(router.handle(Request("subscribeToCountryStatsReports", 10))->find(H("status"))->text == "bad_req" && !router.wants_reports());
    backend.reply.body = *net::Json::parse("{\"status\":\"ok\"}");
    router.handle(Request("subscribeToCountryStatsReports", 11));
    backend.reply.reachable = false;
    CHECK(!router.country_report() && router.lost());
}

// ---- the virtual endpoint ----
Bytes SockAddr(uint32_t ip, uint16_t port) {
    Bytes a(16, 0);
    a[0] = 16, a[1] = 2;
    a[2] = uint8_t(port >> 8), a[3] = uint8_t(port);
    for (int i = 0; i < 4; ++i) a[4 + i] = uint8_t(ip >> (24 - 8 * i));
    return a;
}

constexpr int32_t kRefused = int32_t(0x8041003d);

Bytes ReadExactly(int32_t fd, size_t n) {
    Bytes out;
    Bytes buffer(4096);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (out.size() < n && std::chrono::steady_clock::now() < deadline) {
        const int64_t got = online::unx_recv(fd, buffer.data(), std::min(buffer.size(), n - out.size()));
        if (got <= 0) break;
        out.insert(out.end(), buffer.begin(), buffer.begin() + got);
    }
    return out;
}

// One request over a virtual connection; returns the reply table (or nothing when the connection ended).
std::optional<Value> Exchange(int32_t fd, ClientCodec& client, const Value& request) {
    const Bytes frame = client.frame(request);
    if (online::unx_send(fd, frame.data(), frame.size()) != int64_t(frame.size())) return std::nullopt;
    const Bytes head = ReadExactly(fd, 4);
    if (head.size() != 4) return std::nullopt;
    const size_t length = size_t(head[0]) << 24 | size_t(head[1]) << 16 | size_t(head[2]) << 8 | head[3];
    Bytes all = head;
    const Bytes body = ReadExactly(fd, length);
    all.insert(all.end(), body.begin(), body.end());
    auto messages = client.read(all.data(), all.size());
    if (messages.size() != 1) return std::nullopt;
    return std::move(messages[0]);
}

int32_t Connected(const uint8_t nonce[8], ClientCodec*& client_out, std::unique_ptr<ClientCodec>& holder) {
    const int32_t fd = online::unx_socket();
    const Bytes address = SockAddr(unx::kEndpointAddress, unx::kEndpointPort);
    if (online::unx_connect(fd, address.data(), uint32_t(address.size())) != 0) return -1;
    holder = std::make_unique<ClientCodec>(nonce);
    const Bytes hello = holder->hello();
    online::unx_send(fd, hello.data(), hello.size());
    const Bytes reply = ReadExactly(fd, 12);
    if (reply.size() != 12 || !holder->accept_reply(reply.data(), 12)) return -1;
    client_out = holder.get();
    return fd;
}

void TestEndpoint() {
    uint8_t resolved[4] = {0};
    g_ready = false;
    CHECK(online::unx_resolve_ntoa(1, "prod.alienation.online.scee.com", resolved, 0, 0, 0) != 0);
    int32_t fd = online::unx_socket();
    CHECK(online::unx_owns(fd) && !online::unx_owns(fd + 100));
    const Bytes good = SockAddr(unx::kEndpointAddress, unx::kEndpointPort);
    CHECK(online::unx_connect(fd, good.data(), 16) == kRefused); // Online play off, or no lobby offering the service
    CHECK(online::unx_send(fd, "x", 1) < 0 && online::unx_recv(fd, resolved, 4) < 0);
    CHECK(online::unx_close(fd) == 0 && !online::unx_owns(fd) && online::unx_close(fd) < 0);

    g_ready = true;
    std::memset(resolved, 0, 4);
    CHECK(online::unx_resolve_ntoa(1, "prod.alienation.online.scee.com", resolved, 0, 0, 0) == 0 &&
          resolved[0] == 127 && resolved[1] == 65 && resolved[2] == 76 && resolved[3] == 79);
    CHECK(online::unx_resolve_ntoa(1, "example.com", resolved, 0, 0, 0) != 0); // no other name is ever resolved here
    CHECK(online::unx_resolve_ntoa(1, nullptr, resolved, 0, 0, 0) != 0);
    fd = online::unx_socket();
    const Bytes elsewhere = SockAddr(0x08080808, unx::kEndpointPort), wrong_port = SockAddr(unx::kEndpointAddress, 80);
    CHECK(online::unx_connect(fd, elsewhere.data(), 16) == kRefused && online::unx_connect(fd, wrong_port.data(), 16) == kRefused);
    CHECK(online::unx_connect(fd, nullptr, 0) < 0);
    online::unx_close(fd);

    const uint8_t nonce[8] = {9, 8, 7, 6, 5, 4, 3, 2};
    ClientCodec* client = nullptr;
    std::unique_ptr<ClientCodec> holder;
    fd = Connected(nonce, client, holder);
    CHECK(fd > 0);
    if (fd < 0) return;
    const auto lb = Exchange(fd, *client, Request("getServerIP", 0));
    CHECK(lb && lb->find(H("status"))->text == "ok");

    {
        std::lock_guard<std::mutex> lock(g_seen_mutex);
        g_seen.clear();
    }
    Value data = Value::Table();
    Value character = Value::Table();
    character.set(H("id"), Value::String("224630861-2026-11-20T06:21:32.94Z-Player"));
    data.set(H("character"), std::move(character));
    data.set(H("auth_code"), Value::String("ALIENATIONPC"));
    const auto login = Exchange(fd, *client, Request("login", 0, data));
    CHECK(login && login->find(H("result"))->find(H("id"))->integer == 7);
    {
        std::lock_guard<std::mutex> lock(g_seen_mutex);
        CHECK(g_seen.size() == 1 && g_seen[0]["req"].as_string() == "login" && !g_seen[0]["data"].has("auth_code") &&
              g_seen[0]["build"].as_string() == "CUSA00062-1.06");
    }
    const auto refused = Exchange(fd, *client, Request("getServerInfo", 2));
    CHECK(refused && refused->find(H("status"))->text == "bad_req");

    // a send never waits for the Worker: a slow answer does not hold the game's thread
    g_worker_delay_ms = 400;
    const Bytes frame = client->frame(Request("getGlobalStats", 3));
    const auto start = std::chrono::steady_clock::now();
    CHECK(online::unx_send(fd, frame.data(), frame.size()) == int64_t(frame.size()));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(150));
    const Bytes late = ReadExactly(fd, 4);
    CHECK(late.size() == 4); // the answer arrives
    g_worker_delay_ms = 0;
    ReadExactly(fd, (size_t(late[2]) << 8) | late[3]);

    // abort wakes a reader blocked on an empty connection
    std::atomic<int64_t> woke{1};
    uint8_t scratch[16];
    std::thread reader([&] { woke = online::unx_recv(fd, scratch, sizeof(scratch)); });
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    CHECK(woke == 1); // still waiting
    online::unx_abort(fd);
    reader.join();
    CHECK(woke == int32_t(0x80410104));
    online::unx_close(fd);

    // a Worker that cannot be reached ends the connection: the game sees it closed and logs in again later
    fd = Connected(nonce, client, holder);
    CHECK(fd > 0);
    g_worker_reachable = false;
    const Bytes down = client->frame(Request("getGlobalStats", 1));
    online::unx_send(fd, down.data(), down.size());
    uint8_t end[8];
    CHECK(online::unx_recv(fd, end, sizeof(end)) == 0);
    CHECK(online::unx_send(fd, down.data(), down.size()) < 0);
    g_worker_reachable = true;
    online::unx_close(fd);

    // the client shutting its side ends reads too, and closing a connection that is mid-request is safe
    fd = Connected(nonce, client, holder);
    g_worker_delay_ms = 250;
    const Bytes busy = client->frame(Request("getGlobalStats", 1));
    online::unx_send(fd, busy.data(), busy.size());
    online::unx_shutdown(fd);
    CHECK(online::unx_recv(fd, end, sizeof(end)) == 0);
    online::unx_close(fd);
    std::this_thread::sleep_for(std::chrono::milliseconds(400)); // the detached worker finishes on its own
    g_worker_delay_ms = 0;

    // the lobby going away between the connection and a request: the next connect is refused
    g_ready = false;
    fd = online::unx_socket();
    CHECK(online::unx_connect(fd, good.data(), 16) == kRefused);
    online::unx_close(fd);
}

std::optional<Value> ReadMessage(int32_t fd, ClientCodec& client) {
    const Bytes head = ReadExactly(fd, 4);
    if (head.size() != 4) return std::nullopt;
    const size_t length = size_t(head[0]) << 24 | size_t(head[1]) << 16 | size_t(head[2]) << 8 | head[3];
    Bytes all = head;
    const Bytes body = ReadExactly(fd, length);
    all.insert(all.end(), body.begin(), body.end());
    auto messages = client.read(all.data(), all.size());
    if (messages.size() != 1) return std::nullopt;
    return std::move(messages[0]);
}

size_t Pending(int32_t fd) {
    uint8_t info[0xa8] = {};
    online::unx_getsockinfo(fd, info);
    int32_t queued = 0;
    std::memcpy(&queued, info + 0x2c, 4);
    return size_t(queued);
}

// INV-N6F842: the Worker's online-mission events reach the game over the connection whose Battles map is viewing, after
// the answer to its startViewingOnlineMissions, and never once it stopped.
void TestMissionEventEndpoint() {
    g_ready = true;
    const uint8_t nonce[8] = {1, 3, 5, 7, 9, 11, 13, 15};
    ClientCodec* client = nullptr;
    std::unique_ptr<ClientCodec> holder;
    const int32_t fd = Connected(nonce, client, holder);
    CHECK(fd > 0);
    if (fd < 0) return;
    const net::Json record = *net::Json::parse(
        R"({"id":21,"base_type":"story_mission","base_id":"7","host_player_id":"3","host_user_id":"Host",)"
        R"("members":[{"player_id":"3","user_id":"Host"}],"metadata":{"server_id":1}})");
    online::unx_mission_event("onlineMissionCreated", record);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK(Pending(fd) == 0); // not viewing: nothing is sent

    // the event arrives while the start is still with the Worker: the game reads the answer first, then the event
    g_worker_delay_ms = 250;
    const Bytes start = client->frame(Request("startViewingOnlineMissions", 5));
    CHECK(online::unx_send(fd, start.data(), start.size()) == int64_t(start.size()));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    online::unx_mission_event("onlineMissionAvailable", record);
    const auto answer = ReadMessage(fd, *client);
    g_worker_delay_ms = 0;
    CHECK(answer && answer->find(H("seq")) && answer->find(H("seq"))->integer == 5 && answer->find(H("status"))->text == "ok");
    const auto available = ReadMessage(fd, *client);
    CHECK(available && available->find(H("event"))->text == "onlineMissionAvailable" &&
          available->find(H("data"))->find(H("id"))->integer == 21 &&
          available->find(H("data"))->find(H("host_user_id"))->text == "Host");

    online::unx_mission_event("onlineMissionUpdated", record);
    online::unx_mission_event("onlineMissionDeleted", *net::Json::parse(R"({"id":21})"));
    const auto updated = ReadMessage(fd, *client);
    const auto deleted = ReadMessage(fd, *client);
    CHECK(updated && updated->find(H("event"))->text == "onlineMissionUpdated");
    CHECK(deleted && deleted->find(H("event"))->text == "onlineMissionDeleted" && deleted->find(H("data"))->find(H("id"))->integer == 21);

    const auto stopped = Exchange(fd, *client, Request("stopViewingOnlineMissions", 6));
    CHECK(stopped && stopped->find(H("status"))->text == "ok");
    online::unx_mission_event("onlineMissionCreated", record);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK(Pending(fd) == 0);
    online::unx_close(fd);

    // The game ends a connection while its map is viewing (alpha 021: aborted, shut down, closed): the Worker is told the
    // view ended, so the next connection's startViewingOnlineMissions gets the whole list again.
    const uint8_t again[8] = {2, 4, 6, 8, 10, 12, 14, 16};
    ClientCodec* second = nullptr;
    std::unique_ptr<ClientCodec> second_holder;
    const int32_t viewer = Connected(again, second, second_holder);
    CHECK(viewer > 0);
    if (viewer < 0) return;
    const auto viewing = Exchange(viewer, *second, Request("startViewingOnlineMissions", 7));
    CHECK(viewing && viewing->find(H("status"))->text == "ok");
    const auto stops = [] {
        std::lock_guard<std::mutex> lock(g_seen_mutex);
        return std::count_if(g_seen.begin(), g_seen.end(),
                             [](const net::Json& b) { return b["req"].as_string() == "stopViewingOnlineMissions"; });
    };
    const auto before = stops();
    online::unx_abort(viewer);
    online::unx_shutdown(viewer);
    online::unx_close(viewer);
    for (int i = 0; i < 100 && stops() == before; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(stops() == before + 1);
}

// ---- assignments: the rotation boundary refresh (docs/UNX.md, Assignments) ----
// The Worker's getBounties answer: six entries named `<prefix>-<slot>` that expire at `expires`, and its own clock `now`.
std::string BountyAnswer(const char* prefix, const char* expires, int64_t now) {
    std::string entries;
    for (int slot = 0; slot < 6; ++slot) {
        if (slot) entries += ",";
        entries += std::string(R"({"id":")") + prefix + "-" + std::to_string(slot) + R"(","slot":)" + std::to_string(slot) +
                   R"(,"difficulty":3,"difficulty_cap_max":10,"expires_at":")" + expires +
                   R"(","spec":{"command":"defeat","objective":"any","weapon":"primary","location":"any","amount":20,"extra":"none"}})";
    }
    return R"({"status":"ok","now":)" + std::to_string(now) + R"(,"result":[)" + entries + "]}";
}

constexpr int64_t kDay3 = 1796256000000; // 2026-12-03T00:00:00Z

void TestLineBudget() {
    LineBudget budget(3, 1000);
    unsigned skipped = 99;
    CHECK(budget.Allow(10, &skipped) && skipped == 0);
    CHECK(budget.Allow(20, &skipped) && budget.Allow(30, &skipped));
    CHECK(!budget.Allow(40, &skipped) && !budget.Allow(900, &skipped));
    CHECK(!budget.Allow(1009, &skipped));
    CHECK(budget.Allow(1010, &skipped) && skipped == 3);
    CHECK(budget.Allow(1011, &skipped) && skipped == 0);
    CHECK(budget.Allow(5000, &skipped) && skipped == 0);
    unsigned written = 0;
    LineBudget busy(60, 60000);
    for (int i = 0; i < 100000; ++i) written += busy.Allow(i, &skipped) ? 1u : 0u;
    CHECK(written == 60 * 2);
}

void TestBountyClockAndSchedule() {
    CHECK(parse_utc_ms("1970-01-01T00:00:00.000Z") == 0);
    CHECK(parse_utc_ms("2026-12-03T00:00:00.000Z") == kDay3);
    CHECK(parse_utc_ms("2027-03-01T12:34:56.789Z") == 1803904496789);
    CHECK(parse_utc_ms("2024-02-29T23:59:59.000Z") == 1709251199000);
    CHECK(parse_utc_ms("2026-12-03T00:00:00Z") == kDay3 && parse_utc_ms("2026-12-03T00:00:00.5Z") == kDay3 + 500);
    CHECK(parse_utc_ms("") == -1 && parse_utc_ms("2026-12-03") == -1 && parse_utc_ms("2026-12-03T00:00:00.000+01:00") == -1 &&
          parse_utc_ms("2026-13-03T00:00:00.000Z") == -1);

    BountyRefresh refresh;
    CHECK(!refresh.known() && !refresh.due(1'000'000) && !refresh.waiting());
    refresh.AskNow(5);
    CHECK(!refresh.known()); // nothing to ask for before the game has a list
    refresh.Learn("a", 1000, 5000);
    CHECK(refresh.known() && refresh.waiting() && refresh.due_at() == 1000 + 5000 + BountyRefresh::kBoundarySlackMs);
    CHECK(!refresh.due(6000) && refresh.due(6300));

    // a list the game has is no news: asked again after 1, 2, 4, 8, 16, 32 seconds, then never until the game's own request
    int64_t now = 6300;
    for (int attempt = 1; attempt <= BountyRefresh::kMaxAttempts; ++attempt) {
        CHECK(refresh.Offer(true, "a", now, 5000) == BountyRefresh::Outcome::kDuplicate && refresh.attempts() == attempt);
        const int64_t delay = int64_t(1000) << (attempt - 1);
        CHECK(refresh.due_at() == now + delay && !refresh.due(now) && refresh.due(now + delay));
        now += delay;
    }
    CHECK(refresh.Offer(false, "", now, 0) == BountyRefresh::Outcome::kFailed && !refresh.waiting() && !refresh.due(now + 1'000'000));
    refresh.Learn("a", now, 100);
    CHECK(refresh.waiting() && refresh.attempts() == 0);

    // a new list is delivered once and schedules the next boundary
    CHECK(refresh.Offer(true, "b", now + 500, 86'400'000) == BountyRefresh::Outcome::kDelivered && refresh.signature() == "b");
    CHECK(refresh.due_at() == now + 500 + 86'400'000 + BountyRefresh::kBoundarySlackMs && refresh.attempts() == 0);
    CHECK(refresh.Offer(true, "b", now + 600, 86'400'000) == BountyRefresh::Outcome::kDuplicate);
    refresh.AskNow(now + 700);
    CHECK(refresh.due(now + 700) && refresh.attempts() == 0);
}

void TestBountyRouter() {
    FakeBackend backend;
    backend.reply.reachable = true;
    Router router(backend.fn());
    CHECK(!router.wants_bounties() && !router.bounties_due());

    backend.reply.body = *net::Json::parse(BountyAnswer("a", "2026-12-03T00:00:01.700Z", kDay3 + 1000));
    CHECK(router.handle(Request("getBounties", 1))->find(H("status"))->text == "ok");
    const int64_t until = router.bounties_due_at() - Router::now_ms();
    CHECK(router.wants_bounties() && !router.bounties_due() && until > 700 && until <= 1000);

    // the Worker has not moved on: nothing is delivered and it is asked again soon
    BountyRefresh::Outcome outcome = BountyRefresh::Outcome::kDelivered;
    router.ask_bounties_now();
    CHECK(router.bounties_due() && !router.bounties_event(&outcome) && outcome == BountyRefresh::Outcome::kDuplicate);
    CHECK(backend.last["req"].as_string() == "getBounties" && router.bounties_attempts() == 1 && !router.bounties_due());

    // the next rotation: the original event, its list is the Worker's list, the next boundary a day away
    backend.reply.body = *net::Json::parse(BountyAnswer("b", "2026-12-04T00:00:00.000Z", kDay3 + 2000));
    router.ask_bounties_now();
    const auto event = router.bounties_event(&outcome);
    CHECK(event && outcome == BountyRefresh::Outcome::kDelivered && event->find(H("event"))->text == "bountiesUpdated");
    const Value* list = event ? event->find(H("data")) : nullptr;
    CHECK(list && list->tag == Tag::kList && list->list.size() == 6 && list->list[0].find(H("id"))->text == "b-0" &&
          list->list[5].find(H("slot"))->integer == 5 && list->list[0].find(H("spec"))->find(H("extra"))->text == "none");
    CHECK(list && list->list[0].find(H("expires_at"))->text == "2026-12-04T00:00:00.000Z");
    const int64_t day = router.bounties_due_at() - Router::now_ms();
    CHECK(!router.bounties_due() && router.bounties_attempts() == 0 && day > 86'390'000 && day < 86'401'000);

    // a replacement connection starts with nothing pending: its refresh is scheduled by its own getBounties only
    Router replacement(backend.fn());
    CHECK(!replacement.wants_bounties() && !replacement.bounties_due());
    backend.reply.body = *net::Json::parse(BountyAnswer("c", "2026-12-05T00:00:00.000Z", kDay3 + 60000));
    replacement.handle(Request("getBounties", 1));
    CHECK(replacement.wants_bounties() && replacement.bounties_due_at() - Router::now_ms() > 86'000'000);
    // a boundary already passed when a connection learns its list is asked again at once
    backend.reply.body = *net::Json::parse(BountyAnswer("c", "2026-12-03T00:00:00.000Z", kDay3 + 60000));
    Router late(backend.fn());
    late.handle(Request("getBounties", 1));
    CHECK(late.wants_bounties() && late.bounties_due_at() - Router::now_ms() <= BountyRefresh::kBoundarySlackMs);
    CHECK(router.pings() == 0 && router.requests() >= 1);
    router.handle(Request("ping", 0));
    CHECK(router.pings() == 1);

    // the game asking itself (a reconnect, the end of a mission) moves the schedule to the list it got
    backend.reply.body = *net::Json::parse(BountyAnswer("c", "2026-12-05T00:00:00.000Z", kDay3 + 3000));
    router.handle(Request("getBounties", 2));
    CHECK(router.bounties_due_at() - Router::now_ms() > 2 * 86'390'000 - 3000);
    router.ask_bounties_now();
    CHECK(!router.bounties_event(&outcome) && outcome == BountyRefresh::Outcome::kDuplicate);

    // a Worker that does not answer costs the connection nothing; an answer without its clock never schedules anything
    backend.reply.reachable = false;
    router.ask_bounties_now();
    CHECK(!router.bounties_event(&outcome) && outcome == BountyRefresh::Outcome::kFailed && !router.lost());
    backend.reply.reachable = true;
    backend.reply.body = *net::Json::parse(R"({"status":"ok","result":[{"id":"x","expires_at":"2026-12-04T00:00:00.000Z"}]})");
    Router old_worker(backend.fn());
    old_worker.handle(Request("getBounties", 1));
    CHECK(!old_worker.wants_bounties());
    backend.reply.body = *net::Json::parse(R"({"status":"bad_req"})");
    router.ask_bounties_now();
    CHECK(!router.bounties_event(&outcome) && outcome == BountyRefresh::Outcome::kFailed);
}

// The same over the virtual endpoint: the game never asks again, and the new rotation reaches it as the original event.
void TestBountyEndpoint() {
    g_ready = true;
    const uint8_t nonce[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    ClientCodec* client = nullptr;
    std::unique_ptr<ClientCodec> holder;
    {
        std::lock_guard<std::mutex> lock(g_seen_mutex);
        g_bounties_json = BountyAnswer("a", "2026-12-03T00:00:01.300Z", kDay3 + 1000);
    }
    const int32_t fd = Connected(nonce, client, holder);
    CHECK(fd > 0);
    if (fd < 0) return;
    const auto first = Exchange(fd, *client, Request("getBounties", 1));
    CHECK(first && first->find(H("result")) && first->find(H("result"))->list.size() == 6 &&
          first->find(H("result"))->list[0].find(H("id"))->text == "a-0");
    {
        std::lock_guard<std::mutex> lock(g_seen_mutex);
        g_bounties_json = BountyAnswer("b", "2026-12-04T00:00:00.000Z", kDay3 + 2000);
    }

    const int32_t on = 1;
    online::unx_setsockopt(fd, 0xffff, 0x1200, &on, 4);
    Bytes frame;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    uint8_t byte;
    while (std::chrono::steady_clock::now() < deadline) {
        const int64_t got = online::unx_recv(fd, &byte, 1);
        if (got == 1) frame.push_back(byte);
        else std::this_thread::sleep_for(std::chrono::milliseconds(20));
        if (frame.size() >= 4 && frame.size() == 4 + (size_t(frame[0]) << 24 | size_t(frame[1]) << 16 | size_t(frame[2]) << 8 | frame[3])) break;
    }
    auto messages = client->read(frame.data(), frame.size());
    CHECK(messages.size() == 1 && messages[0].find(H("event")) && messages[0].find(H("event"))->text == "bountiesUpdated");
    const Value* list = messages.empty() ? nullptr : messages[0].find(H("data"));
    CHECK(list && list->list.size() == 6 && list->list[0].find(H("id"))->text == "b-0");

    // no second event for a list the game has, and the connection is still the game's
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(online::unx_recv(fd, &byte, 1) < 0);
    online::unx_close(fd);
    std::lock_guard<std::mutex> lock(g_seen_mutex);
    g_bounties_json.clear();
}

// ---- saves and integrity ----
void Put32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
void Put16(Bytes& b, uint16_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); }
void PutString(Bytes& b, const std::string& s) { b.push_back(0x0e); Put32(b, uint32_t(s.size())); b.insert(b.end(), s.begin(), s.end()); }

Bytes Slot(const std::string& id, int level) {
    Bytes b;
    b.push_back(0x12);
    Put16(b, 3);
    Put32(b, 0xecad18b7), PutString(b, id);
    Put32(b, 0xd0eaf594), PutString(b, "normal");
    Put32(b, 0xd8d3c623), b.push_back(0x03), Put32(b, uint32_t(level));
    return b;
}

// A slot whose table also holds the mixed list the game writes with tag 0x11 (a string and a number).
Bytes MixedSlot(const std::string& id, int level) {
    Bytes b = Slot(id, level);
    b[1] = 4; // one more entry
    Put32(b, 0x97dfd5c5), b.push_back(0x11), Put16(b, 2), PutString(b, "core2"), b.push_back(0x03), Put32(b, 0);
    return b;
}

Bytes Save(const std::vector<Bytes>& slots, bool with_nil = true, uint8_t extra_tag = 0) {
    Bytes payload;
    payload.push_back(0x12);
    Put16(payload, 2);
    Put32(payload, 0x12345678), payload.push_back(0x05), Put32(payload, 0x3f800000); // another root value
    Put32(payload, 0x550f0246), payload.push_back(0x10);
    Put16(payload, uint16_t(slots.size() + (with_nil ? 1 : 0) + (extra_tag ? 1 : 0)));
    for (const Bytes& s : slots) payload.insert(payload.end(), s.begin(), s.end());
    if (with_nil) payload.push_back(0x01);
    if (extra_tag) payload.push_back(extra_tag);
    Bytes file = {'A', 'Y', 'E', '!'};
    Put32(file, 0), Put32(file, 0x14), Put32(file, uint32_t(payload.size() + 1)), Put32(file, 0x401);
    file.push_back(0x01);
    file.insert(file.end(), payload.begin(), payload.end());
    const uint32_t crc = uint32_t(crc32(0, file.data() + 8, uInt(file.size() - 8)));
    std::memcpy(file.data() + 4, &crc, 4);
    return file;
}

std::vector<SaveCharacter> Parse(const Bytes& file) {
    const auto parsed = parse_save(file.data(), file.size());
    return parsed ? *parsed : std::vector<SaveCharacter>();
}

void TestSave(const fs::path& scratch) {
    const Bytes ok = Save({Slot("a-1", 10), Slot("b-2", 20)});
    const auto parsed = parse_save(ok.data(), ok.size());
    CHECK(parsed && parsed->size() == 2 && (*parsed)[0].id == "a-1" && (*parsed)[1].id == "b-2" &&
          (*parsed)[0].fingerprint != (*parsed)[1].fingerprint && (*parsed)[0].fingerprint.size() == 64);
    CHECK(Parse(Save({Slot("a-1", 10)}))[0].fingerprint == (*parsed)[0].fingerprint);                     // stable
    CHECK(Parse(Save({Slot("a-1", 11)}))[0].fingerprint != (*parsed)[0].fingerprint);                     // any change differs
    Bytes bad_crc = ok;
    bad_crc[4] ^= 1;
    CHECK(!parse_save(bad_crc.data(), bad_crc.size()));
    Bytes bad_magic = ok;
    bad_magic[0] = 'X';
    CHECK(!parse_save(bad_magic.data(), bad_magic.size()));
    for (size_t cut : {size_t(10), size_t(20), ok.size() - 3}) CHECK(!parse_save(ok.data(), cut));
    const Bytes unknown = Save({Slot("a-1", 1)}, true, 0x77);
    CHECK(!parse_save(unknown.data(), unknown.size())); // a tag this port does not know fails closed
    CHECK(!parse_save(nullptr, 0));
    Bytes oversized = ok;
    const uint32_t huge = 0x7fffffff;
    std::memcpy(oversized.data() + 12, &huge, 4);
    CHECK(!parse_save(oversized.data(), oversized.size()));

    // the real saves of this checkout, when there are any: every one is understood
    const fs::path saves = fs::path(ALN_SOURCE_DIR) / "user" / "savedata";
    std::error_code ec;
    int real = 0;
    if (fs::is_directory(saves, ec)) {
        for (const auto& entry : fs::recursive_directory_iterator(saves, ec)) {
            if (entry.path().filename() != "savedata.dat" || entry.path().string().find("test-client") != std::string::npos) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            const Bytes bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const auto characters = parse_save(bytes.data(), bytes.size());
            CHECK(characters.has_value());
            if (characters) {
                for (const SaveCharacter& c : *characters) CHECK(c.id.size() > 10 && c.fingerprint.size() == 64);
                ++real;
            }
        }
    }
    std::printf("real saves parsed: %d\n", real);
    (void)scratch;
}

void TestMixedLists() {
    const Bytes file = Save({MixedSlot("a-1", 10), MixedSlot("b-2", 20)});
    std::string why;
    const auto parsed = parse_save(file.data(), file.size(), &why);
    CHECK(parsed && parsed->size() == 2 && (*parsed)[1].id == "b-2");
    const Bytes unknown = Save({Slot("a-1", 1)}, true, 0x77);
    parse_save(unknown.data(), unknown.size(), &why);
    CHECK(why.find("unknown value tag 0x77") == 0);
    Bytes bad_crc = file;
    bad_crc[4] ^= 1;
    parse_save(bad_crc.data(), bad_crc.size(), &why);
    CHECK(why == "checksum mismatch");
}

void TestShortId() {
    CHECK(short_id("") == "811c9dc5" && short_id("a") == "e40c292c" && short_id("a") != short_id("b"));
}

// What the tracker tells the log, and the lifecycle of a character made in a save this PC watched.
// ---- a development preview never stays in a save ----
Bytes Wrap(const Bytes& payload, size_t padding) {
    Bytes file = {'A', 'Y', 'E', '!'};
    Put32(file, 0), Put32(file, 0x14), Put32(file, uint32_t(payload.size() + 1)), Put32(file, 0x401);
    file.push_back(0x01);
    file.insert(file.end(), payload.begin(), payload.end());
    const uint32_t crc = uint32_t(crc32(0, file.data() + 8, uInt(file.size() - 8)));
    std::memcpy(file.data() + 4, &crc, 4);
    file.resize(file.size() + padding, 0);
    return file;
}

Bytes Assignment(const std::string& id, bool marked) {
    Bytes b;
    b.push_back(0x12);
    Put16(b, marked ? 3 : 2);
    Put32(b, 0xecad18b7), PutString(b, id);
    Put32(b, 0xa40511d0), b.push_back(0x03), Put32(b, 20);
    if (marked) Put32(b, 0x50524556), b.push_back(0x02), b.push_back(0xff);
    return b;
}

void TestPreviewStrip() {
    Bytes payload;
    payload.push_back(0x12);
    Put16(payload, 3);
    Put32(payload, 0x11111111), payload.push_back(0x10), Put16(payload, 4);
    for (const Bytes& e : {Assignment("20790-0", false), Assignment("t900001-3", false), Assignment("20790-1", false), Assignment("20790-2", true)})
        payload.insert(payload.end(), e.begin(), e.end());
    Put32(payload, 0x22222222), payload.push_back(0x11), Put16(payload, 4);
    for (const char* id : {"20790-0", "t900002-0", "20790-5", "t900002-5"}) PutString(payload, id);
    Put32(payload, 0x33333333), payload.push_back(0x03), Put32(payload, 7);

    const Bytes clean = Wrap(payload, 200);
    const auto stripped = strip_preview_assignments(clean.data(), clean.size());
    CHECK(stripped && stripped->removed == 4 && stripped->bytes.size() == clean.size());
    if (!stripped) return;
    const auto again = strip_preview_assignments(stripped->bytes.data(), stripped->bytes.size());
    CHECK(again && again->removed == 0 && again->bytes == stripped->bytes);
    const std::string text(stripped->bytes.begin(), stripped->bytes.end());
    CHECK(text.find("t9000") == std::string::npos && text.find("20790-0") != std::string::npos && text.find("20790-1") != std::string::npos &&
          text.find("20790-5") != std::string::npos && text.find("20790-2") == std::string::npos);
    CHECK(stripped->bytes[21 + 3 + 4 + 1] == 2);  // the list of four assignments is a list of two now
    CHECK(stripped->bytes.size() == clean.size() && std::all_of(stripped->bytes.end() - 100, stripped->bytes.end(), [](uint8_t v) { return v == 0; }));

    Bytes none = payload;
    none.clear();
    none.push_back(0x12);
    Put16(none, 1);
    Put32(none, 0x11111111), none.push_back(0x10), Put16(none, 1);
    const Bytes real = Assignment("20790-0", false);
    none.insert(none.end(), real.begin(), real.end());
    const Bytes genuine = Wrap(none, 50);
    const auto same = strip_preview_assignments(genuine.data(), genuine.size());
    CHECK(same && same->removed == 0 && same->bytes == genuine);

    Bytes broken = clean;
    broken[30] ^= 0x01;
    CHECK(!strip_preview_assignments(broken.data(), broken.size()));
    Bytes odd = Wrap([&] { Bytes b = payload; b[3 + 4] = 0x7e; return b; }(), 0);
    CHECK(!strip_preview_assignments(odd.data(), odd.size()));
    CHECK(!strip_preview_assignments(clean.data(), 10) && !strip_preview_assignments(nullptr, 0));

    const fs::path real_save = fs::path(ALN_SOURCE_DIR) / "user" / "savedata" / "1" / "CUSA00062" / "savedata" / "savedata.dat";
    std::error_code ec;
    if (fs::is_regular_file(real_save, ec)) {
        std::ifstream in(real_save, std::ios::binary);
        const Bytes file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto result = strip_preview_assignments(file.data(), file.size());
        CHECK(result && result->removed == 0 && result->bytes == file);
    }
}

void TestIntegrityLifecycle(const fs::path& scratch) {
    std::vector<std::string> lines;
    auto said = [&](const char* text) {
        for (const std::string& l : lines)
            if (l.find(text) != std::string::npos) return true;
        return false;
    };
    const std::vector<SaveCharacter> old_ones = {{"old-1", "f1"}, {"old-2", "f2"}};
    {
        // a new character in an empty save, and the save that did not exist when the game mounted it
        IntegrityStore store(scratch / "life_a.json");
        SessionTracker tracker(store, [&](const std::string& l) { lines.push_back(l); });
        tracker.mounted("s", std::vector<SaveCharacter>{});
        CHECK(said("baseline of this save: 0 characters"));
        tracker.saved("s", std::vector<SaveCharacter>{{"fresh", "n1"}});
        CHECK(store.flags("fresh") == kIntegrityClean && said(("character " + short_id("fresh") + " verified").c_str()));
    }
    lines.clear();
    {
        // a new character beside unknown ones; the unknown ones stay unknown, a later unchanged save changes nothing
        IntegrityStore store(scratch / "life_b.json");
        SessionTracker tracker(store, [&](const std::string& l) { lines.push_back(l); });
        tracker.mounted("s", old_ones);
        CHECK(said("2 characters (0 verified, 2 unknown, 0 modified)"));
        std::vector<SaveCharacter> now = old_ones;
        now.push_back({"fresh", "n1"});
        tracker.saved("s", now);
        CHECK(store.flags("fresh") == 0 && store.flags("old-1") == -1 && store.flags("old-2") == -1);
        const size_t before = lines.size();
        tracker.saved("s", now);
        tracker.saved("s", now);
        CHECK(lines.size() == before);
        // a second new character in the same save is told apart from the first
        now.push_back({"fresh-2", "m1"});
        tracker.saved("s", now);
        CHECK(store.flags("fresh-2") == 0 && store.flags("fresh") == 0);
    }
    lines.clear();
    {
        // an unreadable save is told once, keeps the earlier baseline, and a later readable commit still verifies a new character
        IntegrityStore store(scratch / "life_c.json");
        SessionTracker tracker(store, [&](const std::string& l) { lines.push_back(l); });
        tracker.mounted("s", old_ones);
        tracker.mounted("s", std::nullopt, "unknown value tag 0x7f at byte 9");
        tracker.mounted("s", std::nullopt, "unknown value tag 0x7f at byte 9");
        size_t told = 0;
        for (const std::string& l : lines) told += l.find("cannot be read (unknown value tag 0x7f") != std::string::npos;
        CHECK(told == 1);
        std::vector<SaveCharacter> now = old_ones;
        now.push_back({"fresh", "n1"});
        tracker.saved("s", now);
        CHECK(store.flags("fresh") == 0);
    }
    lines.clear();
    {
        // a character created in a session where a cheat took effect is not verified; a modified one never becomes verified
        IntegrityStore store(scratch / "life_d.json");
        SessionTracker tracker(store, [&](const std::string& l) { lines.push_back(l); });
        tracker.mounted("s", old_ones);
        tracker.cheat_used("cheat");
        std::vector<SaveCharacter> now = old_ones;
        now.push_back({"born-cheating", "b1"});
        tracker.saved("s", now);
        CHECK(store.flags("born-cheating") == kIntegrityCheat && said("created in a session where a cheat took effect"));
        CHECK(!store.observe_new("born-cheating") && store.flags("born-cheating") == kIntegrityCheat);
    }
    lines.clear();
    {
        // what a cheating session wrote and nobody could read then is marked by the next mount that reads it
        IntegrityStore store(scratch / "life_f.json");
        SessionTracker tracker(store, [&](const std::string& l) { lines.push_back(l); });
        tracker.mounted("s", std::vector<SaveCharacter>{});
        tracker.saved("s", std::vector<SaveCharacter>{{"hero", "h1"}});
        CHECK(store.flags("hero") == kIntegrityClean);
        tracker.cheat_used("cheat");
        tracker.saved("s", std::nullopt, "in use");
        CHECK(store.flags("hero") & kIntegrityCheat);
        const std::vector<SaveCharacter> written = {{"hero", "h2"}, {"late", "l1"}};
        tracker.mounted("s", written);
        CHECK((store.flags("late") & kIntegrityCheat) && said("created in a session where a cheat took effect"));
        const size_t before = lines.size();
        tracker.mounted("s", written);
        CHECK(lines.size() == before);
    }
    lines.clear();
    {
        // another game of the profile, without a cheat, saves between two mounts of this one: its characters are nobody's to mark
        IntegrityStore store(scratch / "life_g.json");
        SessionTracker tracker(store, [&](const std::string& l) { lines.push_back(l); });
        tracker.mounted("s", std::vector<SaveCharacter>{});
        tracker.saved("s", std::vector<SaveCharacter>{{"mine", "m1"}, {"theirs", "t1"}});
        tracker.cheat_used("cheat");
        tracker.saved("s", std::vector<SaveCharacter>{{"mine", "m2"}, {"theirs", "t1"}});
        tracker.mounted("s", std::vector<SaveCharacter>{{"mine", "m2"}, {"theirs", "t2"}, {"guest", "g1"}});
        CHECK((store.flags("mine") & kIntegrityCheat) && store.flags("theirs") == kIntegrityClean && store.flags("guest") == -1);
        tracker.saved("s", std::vector<SaveCharacter>{{"mine", "m2"}, {"theirs", "t3"}, {"guest", "g1"}});
        CHECK((store.flags("theirs") & kIntegrityCheat) && store.flags("guest") == -1);
    }
    lines.clear();
    {
        // without any baseline nothing is verified, and the line says why
        IntegrityStore store(scratch / "life_e.json");
        SessionTracker tracker(store, [&](const std::string& l) { lines.push_back(l); });
        tracker.saved("s", std::vector<SaveCharacter>{{"x", "1"}});
        CHECK(store.flags("x") == -1 && said("no baseline"));
    }
    lines.clear();
    {
        // restart and character switching: verified and modified states are independent and survive
        {
            IntegrityStore store(scratch / "life_f.json");
            SessionTracker tracker(store);
            tracker.mounted("s", old_ones);
            std::vector<SaveCharacter> now = old_ones;
            now.push_back({"good", "g1"});
            tracker.saved("s", now);
            tracker.cheat_used("cheat");
            now.push_back({"bad", "b1"});
            tracker.saved("s", now);
        }
        IntegrityStore again(scratch / "life_f.json");
        CHECK(again.flags("good") == 0 && again.flags("bad") == kIntegrityCheat && again.flags("old-1") == -1);
        SessionTracker next(again, [&](const std::string& l) { lines.push_back(l); });
        next.mounted("s", std::vector<SaveCharacter>{{"old-1", "f1"}, {"old-2", "f2"}, {"good", "g1"}, {"bad", "b1"}});
        CHECK(said("4 characters (1 verified, 2 unknown, 1 modified)"));
    }
}

void TestIntegrity(const fs::path& scratch) {
    const fs::path file = scratch / "unx_integrity.json";
    {
        IntegrityStore store(file);
        CHECK(store.writable() && store.size() == 0 && store.flags("x") == -1);
        SessionTracker tracker(store);
        const std::vector<SaveCharacter> first = {{"legacy", "f1"}, {"other", "o1"}};
        tracker.mounted("save", first);
        // no cheat: a character that appears is clean, one that was already there stays unknown (history is not proof)
        tracker.saved("save", std::vector<SaveCharacter>{{"legacy", "f2"}, {"other", "o1"}, {"fresh", "n1"}});
        CHECK(store.flags("fresh") == kIntegrityClean && store.flags("legacy") == -1 && store.flags("other") == -1);
        CHECK(!tracker.cheated());

        tracker.mounted("save", std::vector<SaveCharacter>{{"legacy", "f2"}, {"other", "o1"}, {"fresh", "n1"}});
        tracker.cheat_used("cheat");
        CHECK(tracker.cheated());
        tracker.saved("save", std::vector<SaveCharacter>{{"legacy", "f3"}, {"other", "o1"}, {"fresh", "n2"}, {"born", "b1"}});
        CHECK(store.flags("fresh") == kIntegrityCheat);      // changed in a cheating session
        CHECK(store.flags("legacy") == kIntegrityCheat);     // changed: marked, though it was unknown before
        CHECK(store.flags("other") == -1);                   // untouched: an unrelated character keeps its state
        CHECK(store.flags("born") == kIntegrityCheat);       // created in a cheating session
        // a later clean-looking save never clears a mark
        tracker.saved("save", std::vector<SaveCharacter>{{"fresh", "n2"}});
        store.observe_new("fresh");
        CHECK(store.flags("fresh") == kIntegrityCheat);
    }
    {
        IntegrityStore reloaded(file); // the marks survive a restart
        CHECK(reloaded.flags("fresh") == kIntegrityCheat && reloaded.flags("born") == kIntegrityCheat && reloaded.flags("other") == -1);
    }
    {
        // another character stays clean through a cheating session that did not touch it
        const fs::path second = scratch / "second.json";
        IntegrityStore store(second);
        SessionTracker tracker(store);
        tracker.mounted("s", std::vector<SaveCharacter>{});
        tracker.saved("s", std::vector<SaveCharacter>{{"clean", "c1"}, {"bystander", "b1"}});
        CHECK(store.flags("clean") == 0 && store.flags("bystander") == 0);
        tracker.cheat_used("cheat");
        tracker.saved("s", std::vector<SaveCharacter>{{"clean", "c2"}, {"bystander", "b1"}});
        CHECK(store.flags("clean") == kIntegrityCheat && store.flags("bystander") == 0);
        // a save that cannot be read in a cheating session leaves no character vouched for
        tracker.saved("s", std::nullopt);
        CHECK(store.flags("bystander") == kIntegrityCheat);
        // no baseline: a save first seen after a cheat marks everything in it
        IntegrityStore third(scratch / "third.json");
        SessionTracker blind(third);
        blind.cheat_used("cheat");
        blind.saved("t", std::vector<SaveCharacter>{{"x", "1"}});
        CHECK(third.flags("x") == kIntegrityCheat);
        // and without a cheat, with no baseline, nothing is observed as new
        IntegrityStore fourth(scratch / "fourth.json");
        SessionTracker plain(fourth);
        plain.saved("u", std::vector<SaveCharacter>{{"y", "1"}});
        CHECK(fourth.flags("y") == -1);
    }
    {
        // a store this version cannot read is left exactly as it is
        const fs::path broken = scratch / "broken.json";
        std::ofstream(broken) << "{ not json";
        IntegrityStore store(broken);
        CHECK(!store.writable() && store.flags("a") == -1);
        store.mark_cheat("a", "cheat");
        store.observe_new("b");
        std::ifstream in(broken);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(text == "{ not json" && store.flags("a") == kIntegrityCheat && store.flags("b") == -1);
        const fs::path newer = scratch / "newer.json";
        std::ofstream(newer) << "{\"version\":99,\"characters\":{\"a\":0}}";
        IntegrityStore future(newer);
        future.mark_cheat("a", "cheat");
        std::ifstream in2(newer);
        std::string text2((std::istreambuf_iterator<char>(in2)), std::istreambuf_iterator<char>());
        CHECK(!future.writable() && text2 == "{\"version\":99,\"characters\":{\"a\":0}}");
        const fs::path range = scratch / "range.json";
        std::ofstream(range) << "{\"version\":1,\"characters\":{\"a\":12}}";
        CHECK(!IntegrityStore(range).writable());
    }
}

bool InsideTemp(const fs::path& p) {
    std::error_code ec;
    const fs::path temp = fs::weakly_canonical(fs::temp_directory_path(), ec), canonical = fs::weakly_canonical(p, ec);
    const std::string a = canonical.string(), b = temp.string();
    return !ec && a.size() > b.size() + 1 && a.compare(0, b.size(), b) == 0 && !canonical.filename().empty();
}

} // namespace

void TestCountries() {
    const auto& countries = net::map_countries();
    CHECK(countries.size() == 60);
    for (const net::Country& country : countries) {
        const std::string code = country.code;
        CHECK(code.size() == 2 && code == net::normalize_country(code) && net::is_map_country(code) && *country.name);
    }
    CHECK(net::normalize_country("BR") == "br" && net::normalize_country("Br") == "br" && net::normalize_country("br") == "br");
    for (const char* bad : {"", "b", "bra", "b1", "1b", " b", "b ", "Ã©"}) CHECK(net::normalize_country(bad).empty());
    CHECK(net::is_map_country("br") && !net::is_map_country("xx") && !net::is_map_country("BR") && !net::is_map_country(""));
    // what the game makes of the profile region: its first two characters, as the int16 it later turns back into a string
    auto round_trip = [](const std::string& region) {
        const char a = region.size() >= 2 ? region[0] : 'x', b = region.size() >= 2 ? region[1] : 'x';
        const int value = uint8_t(a) | uint8_t(b) << 8;
        return std::string{char(value % 256), char(value / 256)};
    };
    CHECK(round_trip("br") == "br" && round_trip("") == "xx" && round_trip("b") == "xx");
}

int main() {
    g_settings.enabled = true;
    TestCountries();
    TestAes();
    TestValues();
    TestSession();
    TestRouter();
    TestRankingRequests();
    TestEndpoint();
    TestMissionEventEndpoint();
    TestLineBudget();
    TestBountyClockAndSchedule();
    TestBountyRouter();
    TestBountyEndpoint();

    std::error_code ec;
    const fs::path scratch = fs::temp_directory_path() / ("aln-unx-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(scratch, ec);
    if (ec || !InsideTemp(scratch)) {
        std::printf("FAIL: no isolated temporary folder\n");
        return 1;
    }
    TestSave(scratch);
    TestMixedLists();
    TestShortId();
    TestPreviewStrip();
    TestIntegrity(scratch);
    TestIntegrityLifecycle(scratch);
    if (InsideTemp(scratch)) fs::remove_all(scratch, ec);
    std::printf("%s (%d checks, %d failures)\n", g_failures ? "FAILED" : "unx tests OK", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
