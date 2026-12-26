// ALN-Q9NHM3: the XP of a finished mission on its whole way. The game's own code in each prepared build adds it up, builds
// the request and sends it again while it is refused; the port's UNX connection takes it to a lobby running the Worker, and
// the league that comes back has to hold it. Players, characters and XP are synthetic.
//   aln-bugreports04-xp-tests      ALN_TEST_LOBBY=ws://127.0.0.1:<port>/ names the lobby (tools/test.ps1 starts one)
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <variant>

#include "bugreports04_runs.h"
#include "net/identity.h"
#include "net/lobby_link.h"
#include "net/online_version.h"
#include "runtime_online.h"
#include "runtime_unx.h"
#include "script_blocks.h"
#include "test_temp_dir.h"
#include "unx/unx_integrity.h"
#include "unx/unx_router.h"
#include "unx/unx_session.h"

using namespace aln;

namespace {

// ---- the lobby link of the port, on a session of the player whose turn it is ----

enum class Link { Good, AnswerLost, Silent, Down, OldWorker };

struct Submission {
    std::string run, status, reason, character;
    int64_t xp = 0, retry = 0;
};

online::Settings g_settings;
std::string g_build;
net::LobbySession* g_lobby = nullptr;
Link g_link = Link::Good;
bool g_client_030 = false; // names no character
int g_integrity = unx::kIntegrityClean;
std::vector<Submission> g_submissions;

} // namespace

namespace aln::online {
const Settings& settings() { return g_settings; }
std::string own_build() { return g_build; }
bool unx_service_ready() { return true; }
bool lobby_call(const std::string& op, net::Json body, net::Json* reply, std::string* code, int) {
    const bool mission = body["req"].as_string() == "submitMissionEndStats";
    if (g_client_030) {
        net::Json unnamed = net::Json::Object();
        for (const auto& [name, value] : body.members())
            if (name != "character") unnamed.set(name, value);
        body = std::move(unnamed);
    }
    Submission submission{body["run"].as_string(), "", "", body["character"].as_string(), body["data"]["score"].as_int(-1), body["data"]["retry_count"].as_int()};
    std::optional<net::Json> answer;
    if (mission && g_link == Link::Down) {
        *code = net::kUnreachable;
    } else if (mission && g_link == Link::OldWorker && submission.xp > 10'000'000) { // the limit of the Worker of 0.3.0
        *code = "ok";
        answer = BugReports04::Answer("bad_req", nullptr, "not counted: the mission data is malformed");
    } else {
        answer = g_lobby->call(op, std::move(body), code);
    }
    if (mission) {
        submission.status = answer ? (*answer)["status"].as_string() : *code;
        submission.reason = answer ? (*answer)["reason"].as_string() : "";
        g_submissions.push_back(submission);
        if (g_link == Link::AnswerLost) return *code = "internal", false;
        if (g_link == Link::Silent) return *code = "timeout", false;
    }
    if (!answer) return false;
    *reply = std::move(*answer);
    return true;
}
} // namespace aln::online

namespace {

// ---- the game's code ----

struct Site {
    const char* build;
    uint32_t kill, kill_full, kill_added;        // a kill's XP goes into the statistics; its two ends
    uint32_t result, sends, silent, unfinished;  // the result screen: a request, nothing to send, no valid statistics
    uint32_t below, above;                       // what lies on the stack around the statistics
    uint32_t answer, accepted, handled, between; // the answer to a request; what lies between the two
};
constexpr Site Sites[] = {
    {"CUSA00062-1.06", 0x1cdd68, 0x1cddbf, 0x1ce3f9, 0x25c756, 0x25e5d3, 0x262015, 0x25c7bd, 3, 1, 0x7829, 0x74f0, 0x7cac, 3},
    {"CUSA00062-1.00", 0x190151, 0x1901a8, 0x1906fa, 0x25a2ed, 0x25ae3c, 0x25c198, 0x25a354, 0, 0, 0x6660, 0x63da, 0x6a69, 4},
    {"CUSA04430-1.00", 0x19ad09, 0x19ad60, 0x19b2b2, 0x2618b8, 0x262407, 0x263763, 0x26191f, 0, 0, 0x6667, 0x63e1, 0x6a70, 4},
};

enum Name : uint32_t {
    PlayerData = 0xa894e9a4,
    Stats = 0xf5086742,
    Xp = 0x6edb579b,
    CumulativeXp = 0x1a1232b0,
    Valid = 0x38a6f1c9,
    AliensKilled = 0x31013b23,
    FirstComplete = 0x43ca612c,
    SelectedMission = 0x36f3d2a2,
    LeagueId = 0x7be7f53e,
    Request = 0x721a4ece,
    Data = 0x349e4fe4,
    UserIndex = 0x5b5eb3f3,
    Status = 0x8c1c245f,
    Delay = 0x9fc0bea9,
    SpawnData = 0x4a8cebc8,
    Id = 0xecad18b7,
};

struct Table;
using Cell = std::variant<std::monostate, bool, int32_t, float, std::string_view, Table*>;
struct Table {
    std::map<uint32_t, Cell> fields;
};

std::string Hex(uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%x", unsigned(value));
    return text;
}

struct Mission {
    int32_t xp;
    int32_t kills = 900;
    bool valid = true;
};

/// One running game: the code of its script block and the tables that live in it.
class Game {
public:
    Game(const Site& site_, std::vector<uint8_t> block_) : site{site_}, block{std::move(block_)} {}

    /// The mission's XP after one kill after another.
    int32_t AddUp(std::initializer_list<int32_t> kills) {
        Table& stats = New({{Xp, int32_t{0}}, {CumulativeXp, int32_t{0}}});
        Table& player = New({{PlayerData, &New({{Stats, &stats}})}});
        for (const int32_t xp : kills) {
            stack = {xp};
            Run(player, site.kill, {site.kill_full, site.kill_added});
        }
        return std::get<int32_t>(stats.fields.at(CumulativeXp));
    }

    /// The request the result screen makes of a mission, or none.
    Table* Finish(const Mission& mission) {
        Table& statistics = New({{CumulativeXp, mission.xp}, {AliensKilled, mission.kills}, {FirstComplete, false}});
        if (mission.valid) statistics.fields[Valid] = true;
        Table& screen = New({{SelectedMission, &selected}});
        selected.fields = {{LeagueId, int32_t{154}}};
        stack.assign(site.below, int32_t{0});
        stack.push_back(&statistics);
        stack.resize(stack.size() + site.above);
        if (Run(screen, site.result, {site.sends, site.silent, site.unfinished}) != site.sends) return nullptr;
        return std::get<Table*>(stack.back());
    }

    struct Answered {
        bool accepted = false;
        Table* resend = nullptr;
        float delay = 0;
        std::vector<std::string_view> events;
    };
    /// What the game does with the answer to a request.
    Answered Answer(Table& request, bool ok) {
        spawned.clear();
        Table& connection = New({{UserIndex, int32_t{0}}});
        stack = {&New({{Status, std::string_view{ok ? "ok" : "bad_req"}}})};
        stack.resize(stack.size() + site.between);
        stack.push_back(&request);
        stack.push_back(request.fields.at(Request));
        Answered answered;
        answered.accepted = Run(connection, site.answer, {site.accepted, site.handled}) == site.accepted;
        for (const auto& [machine, data] : spawned) {
            if (machine == "Delayed_Spawner") {
                answered.resend = std::get<Table*>(data->fields.at(SpawnData));
                answered.delay = std::get<float>(data->fields.at(Delay));
            } else {
                answered.events.push_back(std::get<std::string_view>(data->fields.at(Id)));
            }
        }
        return answered;
    }

    std::set<uint32_t> mission_fields_read; // of the mission that was selected, not of its statistics

private:
    Table& New(std::map<uint32_t, Cell> fields) { return tables.emplace_back(Table{std::move(fields)}); }

    [[nodiscard]] uint8_t Byte(uint32_t at) const {
        if (at >= Get32(&block.at(0x18))) throw std::runtime_error("left the code");
        return block.at(Get32(&block.at(0x14)) + at);
    }
    [[nodiscard]] uint32_t Half(uint32_t at) const { return Byte(at) | uint32_t(Byte(at + 1)) << 8; }
    [[nodiscard]] uint32_t Word(uint32_t at) const { return Half(at) | Half(at + 2) << 16; }
    [[nodiscard]] std::string_view Text(uint32_t index) const {
        if (index >= Get32(&block.at(0x24))) throw std::runtime_error("no such name");
        return reinterpret_cast<const char*>(&block.at(Get32(&block.at(Get32(&block.at(0x20)) + 8u * index + 4u))));
    }
    [[nodiscard]] std::string_view Native(uint32_t index) const {
        const uint32_t at = Get32(&block.at(0x0c)) + 4u * index;
        return Text(block.at(at) | uint32_t(block.at(at + 1)) << 8);
    }

    uint32_t Run(Table& self, uint32_t pc, std::initializer_list<uint32_t> ends) {
        for (int steps = 0; steps < 1000; ++steps) {
            if (std::find(ends.begin(), ends.end(), pc) != ends.end()) return pc;
            const uint8_t op = Byte(pc);
            try {
                pc = Step(self, op, pc);
            } catch (const std::exception& error) {
                throw std::runtime_error(std::string{error.what()} + ", instruction " + Hex(op) + " at " + Hex(pc));
            }
        }
        throw std::runtime_error("the script does not end");
    }

    uint32_t Step(Table& self, uint8_t op, uint32_t pc) {
        const uint32_t arg = pc + 1;
        switch (op) {
        case 0x00: // room on the stack
            return pc + 2;
        case 0x01:
            stack.emplace_back();
            return pc + 1;
        case 0x04:
            stack.emplace_back(true);
            return pc + 1;
        case 0x05: {
            const uint32_t bits = Word(arg);
            float value;
            std::memcpy(&value, &bits, sizeof(value));
            stack.emplace_back(value);
            return pc + 5;
        }
        case 0x06:
            stack.emplace_back(int32_t(int8_t(Byte(arg))));
            return pc + 2;
        case 0x07:
            stack.emplace_back(int32_t(Word(arg)));
            return pc + 5;
        case 0x08:
            stack.emplace_back(Text(Half(arg)));
            return pc + 3;
        case 0x0b:
            stack.push_back(Cell{At(Byte(arg))});
            return pc + 2;
        case 0x0c:
            Drop(Byte(arg), Byte(arg + 1));
            return pc + 3;
        case 0x0d:
            std::swap(At(0), At(Byte(arg)));
            return pc + 2;
        case 0x0e:
            Drop(Byte(arg), 1);
            return pc + 2;
        case 0x0f:
            Drop(Byte(arg), 0);
            return pc + 2;
        case 0x10: {
            const Table& table = Reading(PopTable(), Word(arg));
            stack.emplace_back(table.fields.contains(Word(arg)));
            return pc + 5;
        }
        case 0x11:
        case 0x12:
        case 0x17:
        case 0x18: {
            const Table& table = Reading(op < 0x17 ? PopTable() : self, Word(arg));
            const auto field = table.fields.find(Word(arg));
            const bool may_miss = op == 0x12 || op == 0x18;
            if (field == table.fields.end() && !may_miss) throw std::runtime_error("no field " + Hex(Word(arg)));
            stack.push_back(field == table.fields.end() ? Cell{} : field->second);
            return pc + 5;
        }
        case 0x13:
            stack.emplace_back(&New({}));
            return pc + 1;
        case 0x14: {
            Table& table = PopTable();
            table.fields[Word(arg)] = Pop();
            return pc + 5;
        }
        case 0x1b:
            return Word(arg);
        case 0x1c:
            return PopTruth() ? Word(arg) : pc + 5;
        case 0x1d:
            return PopTruth() ? pc + 5 : Word(arg);
        case 0x1f:
            Call(Native(Half(arg)));
            return pc + 3;
        case 0x22:
        case 0x23:
        case 0x2a:
        case 0x2f:
        case 0x31: {
            const int32_t right = std::get<int32_t>(Pop()), left = std::get<int32_t>(Pop());
            if (op == 0x2f || op == 0x31) {
                stack.emplace_back(op == 0x2f ? left > right : left < right);
            } else {
                stack.emplace_back(int32_t(op == 0x2a ? uint32_t(left) - uint32_t(right) : uint32_t(left) + uint32_t(right)));
            }
            return pc + 1;
        }
        case 0x2c: {
            const Cell right = Pop();
            stack.emplace_back(Pop() == right);
            return pc + 1;
        }
        case 0x42:
            stack.emplace_back(&self);
            return pc + 1;
        default:
            throw std::runtime_error("unknown here");
        }
    }

    void Call(std::string_view native) {
        if (native == "to_int") {
            const Cell value = Pop();
            const float* number = std::get_if<float>(&value);
            stack.emplace_back(number != nullptr ? int32_t(*number) : std::get<int32_t>(value));
        } else if (native == "property_set_get_value") { // whether an active XP multiplier counts for a mission's reward
            Drop(2, 0);
            stack.emplace_back(false);
        } else if (native == "is_list") {
            Drop(1, 0);
            stack.emplace_back(false);
        } else if (native == "str_format") {
            Drop(1, 0);
        } else if (native == "print") {
            Drop(1, 0);
        } else if (native == "copy") {
            stack.emplace_back(&New(PopTable().fields));
        } else if (native == "spawn") {
            Table& data = PopTable();
            spawned.emplace_back(std::get<std::string_view>(Pop()), &data);
        } else {
            throw std::runtime_error("native " + std::string{native});
        }
    }

    Cell& At(uint32_t below) {
        if (below >= stack.size()) throw std::runtime_error("nothing on the stack");
        return stack[stack.size() - 1 - below];
    }
    Cell Pop() {
        const Cell value = At(0);
        stack.pop_back();
        return value;
    }
    void Drop(uint32_t count, uint32_t kept) {
        if (count + kept > stack.size()) throw std::runtime_error("nothing on the stack");
        stack.erase(stack.end() - long(count + kept), stack.end() - long(kept));
    }
    Table& PopTable() { return *std::get<Table*>(Pop()); }
    bool PopTruth() {
        const Cell value = Pop();
        const bool* truth = std::get_if<bool>(&value);
        return truth != nullptr ? *truth : !std::holds_alternative<std::monostate>(value);
    }
    const Table& Reading(const Table& table, uint32_t field) {
        if (&table == &selected) mission_fields_read.insert(field);
        return table;
    }

    const Site& site;
    std::vector<uint8_t> block;
    std::deque<Table> tables;
    Table selected;
    std::vector<Cell> stack;
    std::vector<std::pair<std::string_view, Table*>> spawned;
};

// ---- the player ----

uint32_t H(const char* name) {
    return unx::name_hash(name).value();
}

/// As the game writes a script value on the wire, which has no form for nil.
unx::Value Wire(const Cell& cell) {
    if (const auto* whole = std::get_if<int32_t>(&cell)) return unx::Value::Int(*whole);
    if (const auto* number = std::get_if<float>(&cell)) return unx::Value::Float(*number);
    if (const auto* truth = std::get_if<bool>(&cell)) return unx::Value::Bool(*truth);
    if (const auto* text = std::get_if<std::string_view>(&cell)) return unx::Value::String(std::string{*text});
    unx::Value table = unx::Value::Table();
    for (const auto& [name, field] : std::get<Table*>(cell)->fields) {
        if (!std::holds_alternative<std::monostate>(field)) table.set(name, Wire(field));
    }
    return table;
}

class Player {
public:
    Player(const std::string& url, const std::filesystem::path& folder, const char* build_, int integrity_ = unx::kIntegrityClean)
        : build{build_}, integrity{integrity_} {
        static int number = 0;
        character = std::to_string(++number) + "-synthetic-character";
        const std::filesystem::path own = folder / std::to_string(number);
        std::filesystem::create_directories(own);
        identity = net::load_identity(own);
        Relink(url);
        SignIn();
    }
    /// Another character of the same account, on a second computer.
    Player(const std::string& url, const Player& same, const char* suffix, int integrity_)
        : build{same.build}, character{same.character + suffix}, integrity{integrity_}, identity{same.identity} {
        Relink(url);
        SignIn();
    }
    ~Player() { online::unx_close(fd); }
    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    /// A new socket to the lobby, of which the game's UNX connection notices nothing.
    void Relink(const std::string& url) {
        lobby.close();
        std::string error;
        const net::Json hello = net::hello_body(identity, net::online_id("Player", identity.account), net::kOnlineGame, true, true, false, build);
        if (!lobby.open(url, hello, nullptr, &error)) throw std::runtime_error("the lobby refused the player: " + error);
    }
    void ChangeCharacter(const Player& to) {
        character = to.character;
        integrity = to.integrity;
        SignIn();
    }
    /// A level gained in play; false when the game's connection ended over it.
    bool LevelUp() {
        unx::Value own = unx::Value::Table(), data = unx::Value::Table();
        own.set(H("level"), unx::Value::Int(30));
        own.set(H("paragon_level"), unx::Value::Int(96));
        data.set(H("character"), std::move(own));
        try {
            return Accepted(Ask("updateOwnPlayerData", std::move(data)));
        } catch (const std::runtime_error&) {
            return false;
        }
    }

    /// A new connection of the game to the UNX server, and its login.
    void SignIn() {
        if (fd >= 0) online::unx_close(fd);
        fd = online::unx_socket();
        uint8_t address[16] = {16, 2, uint8_t(unx::kEndpointPort >> 8), uint8_t(unx::kEndpointPort & 255)};
        for (int i = 0; i < 4; ++i) address[4 + i] = uint8_t(unx::kEndpointAddress >> (24 - 8 * i));
        if (online::unx_connect(fd, address, sizeof(address)) != 0) throw std::runtime_error("no UNX connection");
        const uint8_t nonce[8] = {1, 3, 3, 7, 4, 2, 4, 2};
        codec = std::make_unique<unx::ClientCodec>(nonce);
        Send(codec->hello());
        const std::vector<uint8_t> reply = Receive(12);
        if (!codec->accept_reply(reply.data(), reply.size())) throw std::runtime_error("no UNX handshake");

        unx::Value own = unx::Value::Table();
        own.set(H("id"), unx::Value::String(character));
        own.set(H("armor"), unx::Value::String("health_regen"));
        own.set(H("level"), unx::Value::Int(30));
        own.set(H("paragon_level"), unx::Value::Int(95));
        own.set(H("game_mode"), unx::Value::String("normal"));
        unx::Value login = unx::Value::Table();
        login.set(H("character"), std::move(own));
        const unx::Value answer = Ask("login", std::move(login));
        const unx::Value* me = Accepted(answer) && answer.find(H("result")) ? answer.find(H("result"))->find(H("id")) : nullptr;
        if (me == nullptr) throw std::runtime_error("the login was refused");
        id = me->integer;
    }

    unx::Value Ask(const std::string& request, std::optional<unx::Value> data = std::nullopt) {
        g_lobby = &lobby;
        g_build = build;
        g_integrity = integrity;
        unx::Value message = unx::Value::Table();
        message.set(H("req"), unx::Value::String(request));
        message.set(H("seq"), unx::Value::Int(++sequence));
        if (data) message.set(H("data"), std::move(*data));
        Send(codec->frame(message));
        std::vector<uint8_t> bytes = Receive(4);
        const std::vector<uint8_t> body = Receive(size_t(bytes[0]) << 24 | size_t(bytes[1]) << 16 | size_t(bytes[2]) << 8 | bytes[3]);
        bytes.insert(bytes.end(), body.begin(), body.end());
        std::vector<unx::Value> messages = codec->read(bytes.data(), bytes.size());
        if (messages.size() != 1) throw std::runtime_error("no answer to " + request);
        return std::move(messages[0]);
    }

    static bool Accepted(const unx::Value& answer) {
        const unx::Value* status = answer.find(H("status"));
        return status != nullptr && status->text == "ok";
    }

    /// What the league the game shows has for this player; nothing when the player is in none.
    std::optional<int64_t> LeagueXp() {
        const unx::Value answer = Ask("getCurrentLeagueGroupData");
        const unx::Value* result = answer.find(H("result"));
        const unx::Value* current = result != nullptr ? result->find(H("current")) : nullptr;
        for (const char* zone : {"members_promote", "members_remain", "members_demote"}) {
            const unx::Value* members = current != nullptr ? current->find(H(zone)) : nullptr;
            if (members == nullptr) continue;
            for (const unx::Value& member : members->list) {
                if (member.find(H("id"))->integer == id) return member.find(H("score"))->integer;
            }
        }
        return std::nullopt;
    }

private:
    void Send(const std::vector<uint8_t>& bytes) {
        if (online::unx_send(fd, bytes.data(), bytes.size()) != int64_t(bytes.size())) throw std::runtime_error("the UNX connection is closed");
    }
    std::vector<uint8_t> Receive(size_t size) {
        std::vector<uint8_t> bytes(size);
        for (size_t got = 0; got < size;) {
            const int64_t more = online::unx_recv(fd, bytes.data() + got, size - got);
            if (more <= 0) throw std::runtime_error("the UNX connection ended");
            got += size_t(more);
        }
        return bytes;
    }

    std::string build, character;
    int integrity;
    net::Identity identity;
    net::LobbySession lobby;
    int32_t fd = -1;
    std::unique_ptr<unx::ClientCodec> codec;
    int64_t id = 0;
    int64_t sequence = 0;
};

/// A mission between its result screen and the game's last word about it.
struct Sending {
    Table* request = nullptr;
    int attempts = 0;
    std::vector<float> delays = {};
    std::string end = {};
};

void SendOnce(Game& game, Player& player, Sending& mission) {
    const unx::Value answer = player.Ask(std::string{std::get<std::string_view>(mission.request->fields.at(Request))},
                                         Wire(mission.request->fields.at(Data)));
    const Game::Answered then = game.Answer(*mission.request, Player::Accepted(answer));
    ++mission.attempts;
    mission.request = then.resend;
    if (then.resend != nullptr) mission.delays.push_back(then.delay);
    if (then.resend == nullptr) mission.end = then.accepted ? "accepted" : then.events.empty() ? "nothing said" : std::string{then.events.back()};
}

Sending Play(Game& game, Player& player, const Mission& played) {
    Sending mission{.request = game.Finish(played)};
    while (mission.request != nullptr && mission.attempts < 10) SendOnce(game, player, mission);
    return mission;
}

std::string Say(const std::optional<int64_t>& xp) {
    return xp ? std::to_string(*xp) + " XP" : "in no league";
}
std::string Say(const Sending& mission) {
    return std::to_string(mission.attempts) + " attempts, " + (mission.end.empty() ? "nothing sent" : mission.end) +
           (g_submissions.empty() ? "" : ", last answer " + g_submissions.back().status + " " + g_submissions.back().reason);
}

struct World {
    Game& game;
    const std::string& url;
    const std::filesystem::path& folder;
    const char* build;
};

// ---- the checks ----

constexpr int32_t kMostXp = 2'147'483'647;

// The five finished missions of the report in the order of its 17 submissions. The XP of the last is in the report's dump, that
// of the third is the least that explains its seven levels, the others are chosen.
constexpr int32_t kReportXp[] = {38'000'000, 96'000'000, 118'951'216, 210'000, 11'253'582};
constexpr int kReportOrder[] = {0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 3, 2, 4, 4, 4, 4};

struct Reported {
    std::vector<Sending> missions;
    std::optional<int64_t> league;
};
Reported PlayReportedSession(const World& world, Link link) {
    Player player(world.url, world.folder, world.build);
    g_submissions.clear();
    g_link = link;
    Reported reported;
    for (const int32_t xp : kReportXp) reported.missions.push_back({.request = world.game.Finish({xp})});
    for (const int mission : kReportOrder) {
        if (reported.missions[size_t(mission)].request != nullptr) SendOnce(world.game, player, reported.missions[size_t(mission)]);
    }
    g_link = Link::Good;
    reported.league = player.LeagueXp();
    return reported;
}

void TestReportedSession(const World& world) {
    int64_t all = 0;
    for (const int32_t xp : kReportXp) all += xp;
    const Reported now = PlayReportedSession(world, Link::Good);
    for (const Sending& mission : now.missions) CHECK_SEEN(mission.attempts == 1 && mission.end == "accepted", Say(mission));
    CHECK_SEEN(now.league == all, Say(now.league));

    // the Worker of 0.3.0: the 17 calls of the log, one accepted, four missions dropped by the game
    const Reported then = PlayReportedSession(world, Link::OldWorker);
    const auto refused = std::count_if(g_submissions.begin(), g_submissions.end(), [](const Submission& s) { return s.status == "bad_req"; });
    CHECK_SEEN(g_submissions.size() == 17 && refused == 16, std::to_string(refused) + " of " + std::to_string(g_submissions.size()) + " refused");
    CHECK_SEEN(g_submissions.size() > 11 && g_submissions[11].reason == "counted", "submission 12 is " + g_submissions.at(11).reason);
    std::map<std::string, std::set<int64_t>> runs;
    for (const Submission& s : g_submissions) runs[s.run].insert(s.xp);
    CHECK_SEEN(runs.size() == 5 && std::all_of(runs.begin(), runs.end(), [](const auto& run) { return run.second.size() == 1; }),
               std::to_string(runs.size()) + " mission ids");
    for (size_t i = 0; i < then.missions.size(); ++i) {
        const Sending& mission = then.missions[i];
        CHECK_SEEN(i == 3 ? mission.end == "accepted" : mission.attempts == 4 && mission.end == "league_submit_failed", Say(mission));
    }
    CHECK_SEEN(then.league == kReportXp[3], Say(then.league));
}

void TestEveryXpArrives(const World& world) {
    Game& game = world.game;
    CHECK(game.AddUp({100, 250, 7}) == 357);
    CHECK(game.AddUp({kMostXp - 1, 1}) == kMostXp);
    CHECK(game.AddUp({kMostXp - 1, 1, 5}) == kMostXp);
    CHECK(game.AddUp({1'000'000'000, 1'000'000'000, 1'000'000'000}) == kMostXp);
    CHECK(game.AddUp({50'000'000, 60'000'000, 8'951'216}) == 118'951'216);

    for (const int32_t xp : {1, 9'999'999, 10'000'000, 10'000'001, 400'000'000, game.AddUp({2'000'000'000, 2'000'000'000})}) {
        const CheckedInput input(std::to_string(xp) + " XP");
        Player player(world.url, world.folder, world.build);
        g_submissions.clear();
        const Sending mission = Play(game, player, {xp});
        CHECK_SEEN(mission.attempts == 1 && mission.end == "accepted", Say(mission));
        CHECK(g_submissions.size() == 1 && g_submissions[0].xp == xp && g_submissions[0].reason == "counted");
        const auto league = player.LeagueXp();
        CHECK_SEEN(league == xp, Say(league));
    }

    // the league shows signed 32-bit numbers, so two such missions stay at the largest one
    Player player(world.url, world.folder, world.build);
    Play(game, player, {kMostXp});
    Play(game, player, {kMostXp});
    const auto league = player.LeagueXp();
    CHECK_SEEN(league == kMostXp, Say(league));
}

void TestWhatIsSent(const World& world) {
    Game& game = world.game;
    CHECK(game.Finish({0, 0}) == nullptr);
    CHECK(game.Finish({500'000, 40, false}) == nullptr);
    CHECK(game.Finish({0, 1}) != nullptr && game.Finish({1, 0}) != nullptr);
    const Table* request = game.Finish({1'500'000, 40});
    const unx::Value data = Wire(request->fields.at(Data));
    CHECK(data.table.size() == 3 && data.find(H("score"))->integer == 1'500'000 && data.find(H("aliens_killed"))->integer == 40 &&
          data.find(H("league_group_id"))->integer == 154);
    // difficulty, World Level, game mode and completion are the mission's: nothing of it but its league is even read
    CHECK(game.mission_fields_read == std::set<uint32_t>{LeagueId});

    Player player(world.url, world.folder, world.build);
    g_submissions.clear();
    const Sending without_xp = Play(game, player, {0, 25});
    CHECK_SEEN(without_xp.end == "accepted" && g_submissions.back().reason == "counted_without_xp", Say(without_xp));
}

void TestRefusedForGood(const World& world) {
    Player player(world.url, world.folder, world.build);
    Play(world.game, player, {1000});
    g_submissions.clear();
    const Sending mission = Play(world.game, player, {5000, -1});
    CHECK_SEEN(mission.attempts == 4 && mission.end == "league_submit_failed", Say(mission));
    CHECK(mission.delays == std::vector<float>({5.0f, 5.0f, 5.0f}));
    CHECK(g_submissions.size() == 4);
    for (size_t i = 0; i < g_submissions.size(); ++i) {
        const Submission& s = g_submissions[i];
        CHECK_SEEN(s.retry == int64_t(i) && s.run == g_submissions[0].run && s.status == "bad_req" && s.reason == "invalid_kills",
                   "attempt " + std::to_string(s.retry + 1) + ": " + s.status + " " + s.reason);
    }
    const auto league = player.LeagueXp();
    CHECK_SEEN(league == 1000, Say(league));
}

// The Worker counted both missions, the game heard of neither: their resends cross, the second time over a new connection.
void TestLostAnswers(const World& world) {
    for (const int32_t second_xp : {30'000'000, 20'000'000}) {
        const CheckedInput input(second_xp == 20'000'000 ? "two missions with equal figures" : "two missions");
        Player player(world.url, world.folder, world.build);
        g_submissions.clear();
        Sending first{.request = world.game.Finish({20'000'000})}, second{.request = world.game.Finish({second_xp})};
        g_link = Link::AnswerLost;
        SendOnce(world.game, player, first);
        SendOnce(world.game, player, second);
        SendOnce(world.game, player, first);
        g_link = Link::Good;
        player.SignIn();
        SendOnce(world.game, player, second);
        SendOnce(world.game, player, first);
        CHECK_SEEN(first.end == "accepted" && first.attempts == 3, Say(first));
        CHECK_SEEN(second.end == "accepted" && second.attempts == 2, Say(second));
        std::string reasons;
        for (const Submission& s : g_submissions) reasons += s.reason + " ";
        CHECK_SEEN(reasons == "counted counted duplicate_submission duplicate_submission duplicate_submission ", reasons);
        const auto league = player.LeagueXp();
        CHECK_SEEN(league == int64_t{20'000'000} + second_xp, Say(league));
    }
}

std::string Say(const Submission& s) {
    return s.status + " " + s.reason + " for '" + s.character + "'";
}

// The lobby's socket is replaced in the middle of a session, while another computer plays a second character of the account.
// That one is marked as modified, so a mission given to the wrong character shows in its reason and in the league.
void TestReplacedSocket(const World& world) {
    for (const bool old_client : {false, true}) {
        const CheckedInput input(old_client ? "the client of 0.3.0" : "this client");
        Player first(world.url, world.folder, world.build);
        Player second(world.url, first, "-second", unx::kIntegrityCheat);
        g_client_030 = old_client;
        g_submissions.clear();
        first.Relink(world.url);
        const Sending mission = Play(world.game, first, {7'000'000 + old_client});
        const Submission& answer = g_submissions.back();
        if (old_client) {
            CHECK_SEEN(mission.attempts == 4 && answer.reason == "login_required", Say(mission));
            CHECK(!first.LevelUp()); // the connection ends, so the game signs in again
            first.SignIn();
            const Sending next = Play(world.game, first, {7'000'000});
            CHECK_SEEN(next.attempts == 1 && g_submissions.back().reason == "counted", Say(next));
        } else {
            CHECK_SEEN(mission.attempts == 1 && answer.reason == "counted", Say(answer));
            CHECK(first.LevelUp());
        }
        const Sending apart = Play(world.game, second, {9'000'000 + old_client});
        CHECK_SEEN(apart.attempts == 1 && g_submissions.back().reason == "character_modified", Say(g_submissions.back()));
        const auto league = second.LeagueXp();
        CHECK_SEEN(league == 7'000'000, Say(league));
        g_client_030 = false;
    }
}

void TestChangedCharacter(const World& world) {
    Player player(world.url, world.folder, world.build);
    const Player other(world.url, player, "-other", unx::kIntegrityCheat);
    g_submissions.clear();
    Sending mission{.request = world.game.Finish({6'000'000})};
    g_link = Link::Down;
    SendOnce(world.game, player, mission);
    g_link = Link::Good;
    player.ChangeCharacter(other);
    SendOnce(world.game, player, mission);
    CHECK_SEEN(mission.end == "accepted" && mission.attempts == 2 && g_submissions.back().reason == "counted", Say(g_submissions.back()));
    const Sending next = Play(world.game, player, {5'000'000});
    CHECK_SEEN(next.end == "accepted" && g_submissions.back().reason == "character_modified", Say(g_submissions.back()));
    const auto league = player.LeagueXp();
    CHECK_SEEN(league == 6'000'000, Say(league));
}

// Nothing came back from the lobby: the game keeps its connection and sends the mission again, counted before or not.
void TestSilentLobby(const World& world) {
    for (const Link link : {Link::Silent, Link::Down}) {
        const CheckedInput input(link == Link::Silent ? "the answer was lost" : "the mission was lost");
        Player player(world.url, world.folder, world.build);
        g_submissions.clear();
        g_link = link;
        Sending mission{.request = world.game.Finish({link == Link::Silent ? 4'000'001 : 4'000'002})};
        for (int i = 0; i < 3; ++i) SendOnce(world.game, player, mission);
        g_link = Link::Good;
        SendOnce(world.game, player, mission);
        CHECK_SEEN(mission.end == "accepted" && mission.attempts == 4, Say(mission));
        CHECK_SEEN(g_submissions.back().reason == (link == Link::Silent ? "duplicate_submission" : "counted"), Say(g_submissions.back()));
        const auto league = player.LeagueXp();
        CHECK_SEEN(league == (link == Link::Silent ? 4'000'001 : 4'000'002), Say(league));
    }
}

void TestWhoTakesNoPart(const World& world) {
    Player unverified(world.url, world.folder, world.build, unx::kIntegrityUnknown);
    Player modified(world.url, world.folder, world.build, unx::kIntegrityCheat);
    for (Player* player : {&unverified, &modified}) {
        g_submissions.clear();
        const Sending mission = Play(world.game, *player, {25'000'000});
        const char* reason = player == &unverified ? "character_not_verified" : "character_modified";
        CHECK_SEEN(mission.attempts == 1 && mission.end == "accepted" && g_submissions[0].reason == reason, Say(mission));
        const auto league = player->LeagueXp();
        CHECK_SEEN(!league, Say(league));
    }
}

void TestSquad(const World& world) {
    std::vector<std::unique_ptr<Player>> squad;
    for (int members = 1; members <= 4; ++members) {
        squad.push_back(std::make_unique<Player>(world.url, world.folder, world.build));
        for (int i = 0; i < members; ++i) {
            const Sending mission = Play(world.game, *squad[size_t(i)], {(i + 1) * 12'000'000});
            CHECK_SEEN(mission.attempts == 1 && mission.end == "accepted", Say(mission));
        }
    }
    for (int i = 0; i < 4; ++i) {
        const auto league = squad[size_t(i)]->LeagueXp();
        CHECK_SEEN(league == int64_t{4 - i} * (i + 1) * 12'000'000, "player " + std::to_string(i + 1) + ": " + Say(league));
    }
}

struct Part {
    const char* name;
    void (*run)(const World&);
};
constexpr Part Parts[] = {
    {"the session of the report", TestReportedSession},
    {"every XP a mission can have", TestEveryXpArrives},
    {"what the result screen sends", TestWhatIsSent},
    {"a mission refused for good", TestRefusedForGood},
    {"answers that never came", TestLostAnswers},
    {"a replaced lobby socket", TestReplacedSocket},
    {"a change of the character before a resend", TestChangedCharacter},
    {"a lobby that says nothing", TestSilentLobby},
    {"who takes no part in a league", TestWhoTakesNoPart},
    {"squads of one to four", TestSquad},
};

void TestBuild(const Site& site, bool patched, const std::string& url, const std::filesystem::path& folder) {
    const CheckedInput input(std::string{site.build} + (patched ? " as the port starts it" : " as the game has it"));
    std::vector<uint8_t> block;
    const bool loaded = LoadBlock(site.build, block) && (!patched || PatchAll(site.build, block, true));
    CHECK_SEEN(loaded, "no script block of this build in game/prepared, or a patch does not apply");
    if (!loaded) return;
    Game game(site, std::move(block));
    for (const Part& part : Parts) {
        const int before = g_failures;
        std::string broken;
        try {
            part.run({game, url, folder, site.build});
        } catch (const std::exception& error) {
            broken = error.what();
        }
        g_link = Link::Good;
        g_client_030 = false;
        CHECK_SEEN(broken.empty(), std::string{part.name} + ": " + broken);
        if (g_failures != before) std::printf("  in: %s\n", part.name);
    }
    std::printf("%s: the XP of its own scripts reaches the league\n", g_inputs.back().c_str());
}

constexpr CounterProof Proofs[] = {
    {"resend-is-a-new-mission", "a mission keeps its id over its resends", "attempt 2 of mission 1 has another id"},
    {"equal-missions-share-an-id", "missions whose resends cross keep their ids", "two missions share an id"},
    {"only-the-last-mission-remembered", "missions whose resends cross keep their ids", "resend 1 of mission 1 has a new id"},
    {"order-of-attempts-ignored", "missions whose resends cross keep their ids", "resend 1 of mission 2 has the id of the other one"},
    {"counted-mission-sent-again", "a resend belongs to the mission that was refused", "has the id of the counted one"},
    {"chain-never-ends", "a resend belongs to the mission that was refused", "an hour later has the id of an old one"},
    {"one-refusal-loses-the-mission", "the totals tell what became of every mission once", "lost 3, open 0"},
    {"lost-mission-stays-open", "the totals tell what became of every mission once", "lost 0, open 2"},
    {"uncounted-xp-called-counted", "the totals tell what became of every mission once", "XP counted 43210, not counted 0"},
    {"duplicate-called-uncounted", "the totals tell what became of every mission once", "counted 2, accepted without counting 2"},
    {"any-number-of-reasons", "the totals stay one short line whatever the answers are", "a line of "},
    {"text-of-an-answer-in-the-log", "the reason in the log is one of the Worker's names", "is 'PrivateText', not 'refused'"},
    {"older-worker-unexplained", "the reason in the log is one of the Worker's names", "is 'accepted', not 'counted'"},
    {"resend-changes-its-character", "a mission keeps its character over its resends", "belongs to 'character-b'"},
    {"unanswered-mission-forgotten", "a mission without an answer is sent again", "attempt 1 without an answer: the game reads nothing"},
    {"connection-outlives-the-last-attempt", "a mission without an answer is sent again", "attempt 4 without an answer: the game reads bad_req"},
    {"character-not-named", "a request names the character it is about", "a mission names ''"},
    {"resend-named-by-the-login", "a request names the character it is about", "a resend after a change of the character names 'character-b'"},
    {"refused-login-names-missions", "a request names the character it is about", "a mission after a refused login names 'character-c'"},
};

void TestMissionRuns() {
    std::map<std::string_view, std::string> seen;
    for (const auto& properties : {BugReports04::Properties<BugReports04::Current>(), BugReports04::RouterProperties<BugReports04::Current>()}) {
        for (const auto& property : properties) seen[property.name] = CheckProperty(property.name, property.check);
    }
    CHECK(BugReports04Mutants.size() == std::size(Proofs));
    for (const CounterProof& proof : Proofs) {
        CheckMutant(proof, seen.contains(proof.property) ? seen[proof.property] : "no such property", [&]() -> std::string {
            for (const BugReports04::Mutant& mutant : BugReports04Mutants) {
                if (std::string_view{mutant.id} != proof.mutant) continue;
                for (const auto& property : mutant.properties) {
                    if (std::string_view{property.name} == proof.property) return property.check();
                }
            }
            throw std::runtime_error("no such copy");
        });
    }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
    const char* url = std::getenv("ALN_TEST_LOBBY");
    if (url == nullptr || *url == '\0') {
        std::printf("set ALN_TEST_LOBBY to a running development lobby (tools/test.ps1 does)\n");
        return 1;
    }
    TestMissionRuns();
    online::unx_set_integrity_source([](const std::string&) { return g_integrity; });
    {
        const TestTempDir folder("aln-bugreports04");
        for (const Site& site : Sites) {
            for (const bool patched : {false, true}) TestBuild(site, patched, url, folder.path);
        }
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
