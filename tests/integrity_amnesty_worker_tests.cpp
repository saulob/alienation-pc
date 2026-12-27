// The recovery of characters version 0.3.0 marked, on its whole way: the integrity record of the game, its UNX connection
// and a lobby running the Worker, with the missions, the league and the countries that follow. Players are synthetic.
//   aln-integrity-amnesty-worker-tests      ALN_TEST_LOBBY=ws://127.0.0.1:<port>/ names the lobby (tools/test.ps1 starts one)

#include <cstdlib>
#include <memory>
#include <thread>

#include "integrity_computer.h"
#include "net/identity.h"
#include "net/lobby_link.h"
#include "net/online_version.h"
#include "runtime_online.h"
#include "score/np_score.h"
#include "unx/cheat_listener.h"
#include "unx/unx_session.h"

namespace unx = aln::unx;
namespace online = aln::online;

namespace {

enum class Client { Now, Version030 };
enum class Link { Good, AnswerLost, Down };

online::Settings g_settings;
std::string g_build, g_url;
net::LobbySession* g_lobby = nullptr;
Client g_client = Client::Now;
Link g_link = Link::Good;
std::function<void()> g_while_answering;
net::Json g_sent, g_answer;  // of the last request
const NpScoreHooks* g_score = nullptr;

}  // namespace

extern "C" void runtime_services_set_score_hooks(const NpScoreHooks* hooks) { g_score = hooks; }
extern "C" int runtime_np_is_local_online_id(const char*) { return 0; }

namespace aln::online {
const Settings& settings() { return g_settings; }
std::string own_build() { return g_build; }
bool unx_service_ready() { return true; }
bool lobby_call(const std::string& op, net::Json body, net::Json* reply, std::string* code, int) {
  if (g_client == Client::Version030 && body["req"].as_string() == "login") {
    net::Json client = net::Json::Object();  // that version says nothing of its marks
    for (const auto& [name, value] : body["client"].members())
      if (name == "country" || name == "statistics" || name == "integrity") client.set(name, value);
    body.set("client", std::move(client));
  }
  if (g_client == Client::Version030) {
    net::Json released = net::Json::Object();
    for (const auto& [name, value] : body.members())
      if (name != "began" && name != "age" && name != "character") released.set(name, value);
    body = std::move(released);
  }
  g_sent = body;
  g_answer = net::Json();
  if (g_link == Link::Down) return *code = net::kUnreachable, false;
  std::optional<net::Json> answer = g_lobby->call(op, std::move(body), code);
  if (g_while_answering) g_while_answering();
  if (!answer) return false;
  g_answer = *answer;
  if (g_link == Link::AnswerLost) return *code = "timeout", false;
  *reply = std::move(*answer);
  return true;
}
}  // namespace aln::online

namespace {

uint32_t H(const char* name) { return unx::name_hash(name).value(); }

constexpr int MostXp = 2'147'483'647;

std::string NewCharacter(const char* day = "2026-12-20") {
  static int number = 0;
  return std::to_string(++number) + "-" + day + "T10:00:00.00Z-Synthetic";
}

// A computer whose game is signed in to the lobby.
class Player {
 public:
  explicit Player(std::string character_, const Player* same_account = nullptr) : character{std::move(character_)}, pc{"player"} {
    identity = same_account ? same_account->identity : net::load_identity(pc.dir / "identity");
    pc.Get(character);
    pc.WriteSave();
  }
  ~Player() { Disconnect(); }
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  // Another start of the game. Only one computer of the test runs at a time.
  void Start(bool play_online = true) {
    Disconnect();
    pc.Start(play_online);
    std::string error;
    const net::Json hello = net::hello_body(identity, net::online_id("Player", identity.account), net::kOnlineGame, true, true, false, g_build);
    if (!lobby.open(g_url, hello, nullptr, &error)) throw std::runtime_error("the lobby refused the player: " + error);
    g_lobby = &lobby;
  }
  // A mission that runs for `ms` already.
  void Playing(int64_t ms) {
    unx::GameMission().Ended();
    unx::GameMission().Began(unx::elapsed_ms() - ms);
  }
  // The login of the game over a new UNX connection; what the Worker decided of the mark.
  std::string SignIn() {
    if (fd >= 0) online::unx_close(fd);
    g_lobby = &lobby;
    fd = online::unx_socket();
    uint8_t address[16] = {16, 2, uint8_t(unx::kEndpointPort >> 8), uint8_t(unx::kEndpointPort & 255)};
    for (int i = 0; i < 4; ++i) address[4 + i] = uint8_t(unx::kEndpointAddress >> (24 - 8 * i));
    if (online::unx_connect(fd, address, sizeof(address)) != 0) throw std::runtime_error("no UNX connection");
    const uint8_t nonce[8] = {1, 3, 3, 7, 4, 2, 4, 2};
    codec = std::make_unique<unx::ClientCodec>(nonce);
    Send(codec->hello());
    const std::vector<uint8_t> reply = Receive(12);
    if (!codec->accept_reply(reply.data(), reply.size())) throw std::runtime_error("no UNX handshake");
    unx::Value own = unx::Value::Table(), login = unx::Value::Table();
    own.set(H("id"), unx::Value::String(character));
    own.set(H("armor"), unx::Value::String("health_regen"));
    own.set(H("level"), unx::Value::Int(30));
    own.set(H("paragon_level"), unx::Value::Int(95));
    own.set(H("game_mode"), unx::Value::String("normal"));
    login.set(H("character"), std::move(own));
    const std::optional<unx::Value> answer = Ask("login", std::move(login));
    if (!answer) return "no answer";
    const unx::Value* result = answer->find(H("result"));
    if (!result) return "refused";
    id = result->find(H("id"))->integer;
    return g_answer["recovery"].is_object() ? g_answer["recovery"]["state"].as_string() : "nothing decided";
  }
  // The end of the running mission, else a whole one, with that XP: it is played, saved and sent. Why it counted or not.
  std::string Mission(int xp, bool save = true) {
    unx::GameMission().Began();
    if (save) pc.Play(character, 1);
    unx::Value data = unx::Value::Table();
    data.set(H("score"), unx::Value::Int(xp));
    data.set(H("aliens_killed"), unx::Value::Int(40));
    data.set(H("league_group_id"), unx::Value::Int(1));
    const bool answered = Ask("submitMissionEndStats", std::move(data)).has_value();
    unx::GameMission().Ended();
    return answered ? g_answer["reason"].as_string() : "no answer";
  }
  // A score of the running mission, through the game's NpScore calls: "recorded" or why not.
  std::string Score(int64_t score) {
    g_lobby = &lobby;
    const int32_t request = g_score->create_request();
    g_score->record_score(request, 3, score, nullptr, nullptr);
    int32_t result = 0;
    for (int i = 0; g_score->poll(request, &result) == 1 && i < 2000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    g_score->delete_request(request);
    if (std::string(aln::score::RecordOutcome(g_answer)).empty()) return "no answer";
    return g_answer["result"]["recorded"].as_bool() ? "recorded" : g_answer["result"]["reason"].as_string();
  }
  int64_t LeagueXp() {
    const std::optional<unx::Value> answer = Ask("getCurrentLeagueGroupData");
    const unx::Value* result = answer ? answer->find(H("result")) : nullptr;
    const unx::Value* current = result ? result->find(H("current")) : nullptr;
    for (const char* zone : {"members_promote", "members_remain", "members_demote"}) {
      const unx::Value* members = current ? current->find(H(zone)) : nullptr;
      if (!members) continue;
      for (const unx::Value& member : members->list)
        if (member.find(H("id"))->integer == id) return member.find(H("score"))->integer;
    }
    return 0;
  }
  // Of this computer with version 0.3.0, after another one of the test signed in.
  std::string MissionOf(int xp) {
    g_lobby = &lobby;
    g_client = Client::Version030;
    const std::string reason = Mission(xp, false);
    g_client = Client::Now;
    return reason;
  }
  void Leave() { Disconnect(); }
  void Cheat() {
    if (!UseOnce({"Infinite Health", aln::cheats::Cheat::InfiniteHealth, {}})) throw std::runtime_error("the cheat did not work");
    ++pc.Get(character).level;
    pc.Commit();
  }
  void Record(int flags) { Put(RecordOf(pc), MarksOf({{character, flags}})); }
  // Marked by version 0.3.0, which also told the Worker.
  void MarkedBy030(int xp_before = 0) {
    g_client = Client::Version030;
    if (xp_before) {
      Record(0);
      Start();
      SignIn();
      if (Mission(xp_before) != "counted") throw std::runtime_error("a mission before the mark did not count");
    }
    Record(1);
    Start();
    SignIn();
    g_client = Client::Now;
  }

  // Version 0.3.0 once more on a computer that knows of the recovery: it keeps that entry (integrity_released_tests.cpp).
  void MarkedAgainBy030() {
    g_client = Client::Version030;
    Put(RecordOf(pc), RecoveredRecord(1, character));
    Start();
    SignIn();
    g_client = Client::Now;
  }

  std::string character;
  Computer pc;

 private:
  std::optional<unx::Value> Ask(const std::string& request, std::optional<unx::Value> data = std::nullopt) {
    unx::Value message = unx::Value::Table();
    message.set(H("req"), unx::Value::String(request));
    message.set(H("seq"), unx::Value::Int(++sequence));
    if (data) message.set(H("data"), std::move(*data));
    Send(codec->frame(message));
    std::vector<uint8_t> bytes = Receive(4);
    if (bytes.empty()) return std::nullopt;
    const std::vector<uint8_t> body = Receive(size_t(bytes[0]) << 24 | size_t(bytes[1]) << 16 | size_t(bytes[2]) << 8 | bytes[3]);
    bytes.insert(bytes.end(), body.begin(), body.end());
    std::vector<unx::Value> messages = codec->read(bytes.data(), bytes.size());
    if (messages.size() != 1) throw std::runtime_error("no answer to " + request);
    return std::move(messages[0]);
  }
  void Send(const std::vector<uint8_t>& bytes) {
    if (online::unx_send(fd, bytes.data(), bytes.size()) != int64_t(bytes.size())) throw std::runtime_error("the UNX connection is closed");
  }
  // Nothing when the connection ended, as it does without an answer of the Worker.
  std::vector<uint8_t> Receive(size_t size) {
    std::vector<uint8_t> bytes(size);
    for (size_t got = 0; got < size;) {
      const int64_t more = online::unx_recv(fd, bytes.data() + got, size - got);
      if (more <= 0) return {};
      got += size_t(more);
    }
    return bytes;
  }
  void Disconnect() {
    if (fd >= 0) online::unx_close(fd);
    fd = -1;
    lobby.close();
  }

  net::Identity identity;
  net::LobbySession lobby;
  int32_t fd = -1;
  std::unique_ptr<unx::ClientCodec> codec;
  int64_t id = 0, sequence = 0;
};

#define SEE(what, got, wanted)                                                                                   \
  do {                                                                                                           \
    const auto seen_ = (got);                                                                                    \
    CHECK_SEEN(seen_ == (wanted), std::string(what) + ": " + net::Json(seen_).dump());                           \
  } while (0)
using Text = std::string;

int64_t Flags(const Player& p) {
  const auto json = net::Json::parse(Contents(RecordOf(p.pc)));
  return json ? (*json)["characters"][p.character].as_int(-1) : -2;
}

// The harm of version 0.3.0, the update, and everything after it on one computer.
void TestUpdate() {
  CheckedInput input{"the update"};
  Player p(NewCharacter());
  p.MarkedBy030(700);
  SEE("a mission with the mark", p.Mission(900), Text("character_modified"));
  SEE("the league with the mark", p.LeagueXp(), int64_t(0));
  const std::string save = Contents(p.pc.dir / "save" / "savedata.dat");
  p.Start();
  SEE("the first login of the update", p.SignIn(), Text("recovered"));
  SEE("what the login said", g_sent["client"]["mark"].as_string(), Text("legacy"));
  SEE("the record", Flags(p), int64_t(0));
  SEE("the save is as it was", Contents(p.pc.dir / "save" / "savedata.dat") == save, true);
  SEE("the league right after it", p.LeagueXp(), int64_t(0));
  SEE("a mission of more than 10 million XP", p.Mission(11253582), Text("counted"));
  SEE("the league", p.LeagueXp(), int64_t(11253582));
  for (int start = 0; start < 3; ++start) {
    p.Start(start != 1);
    SEE("a later login", p.SignIn(), Text("recovered"));
    SEE("its mark", g_sent["client"].has("mark"), false);
    SEE("its flags", g_sent["client"]["integrity"].as_int(-9), int64_t(0));
  }
  SEE("a mission after restarts", p.Mission(18), Text("counted"));
  SEE("the league after it", p.LeagueXp(), int64_t(11253600));
}

void TestCheat() {
  CheckedInput input{"a cheat after the recovery"};
  Player p(NewCharacter());
  p.MarkedBy030(10);
  p.Start();
  SEE("the recovery", p.SignIn(), Text("recovered"));
  SEE("a mission", p.Mission(500), Text("counted"));
  const std::string clean = Contents(RecordOf(p.pc));
  p.Start(false);
  p.Cheat();
  p.Start();
  SEE("the login after the cheat", p.SignIn(), Text("marked"));
  SEE("what it said", g_sent["client"]["mark"].as_string(), Text("cheat"));
  SEE("a mission after the cheat", p.Mission(500), Text("character_modified"));
  SEE("the league after the cheat", p.LeagueXp(), int64_t(0));
  const std::pair<const char*, std::string> copies[] = {{"the clean record put back", clean}, {"the record of 0.3.0 put back", MarksOf({{p.character, 1}})},
                                                        {"a record that vouches", MarksOf({{p.character, 0}})}, {"a new installation", ""}};
  for (const bool with_history : {true, false}) {
    for (const auto& [what, record] : copies) {
      CheckedInput copy{std::string(what) + (with_history ? "" : ", without its history")};
      if (!with_history) fs::remove(HistoryOf(p.pc));
      if (record.empty()) fs::remove(RecordOf(p.pc));
      else Put(RecordOf(p.pc), record);
      p.Start();
      SEE("the login", p.SignIn() == "recovered", false);
      SEE("a mission", p.Mission(500, false), Text("character_modified"));
    }
  }
  Player second(p.character, &p);
  second.Record(1);
  second.Start();
  SEE("a second computer with its own old mark", second.SignIn(), Text("marked"));
  SEE("its mission", second.Mission(500), Text("character_modified"));
}

void TestComputers() {
  CheckedInput input{"two computers and version 0.3.0"};
  Player first(NewCharacter());
  first.MarkedBy030(10);
  first.Start();
  SEE("the first computer", first.SignIn(), Text("recovered"));
  SEE("its mission", first.Mission(300), Text("counted"));
  Player second(first.character, &first);
  second.MarkedBy030();
  SEE("the second one, not updated", second.Mission(50), Text("mark_unsettled"));
  second.Start();
  SEE("the second one, updated", second.SignIn(), Text("recovered"));
  SEE("its record", Flags(second), int64_t(0));
  SEE("its mission", second.Mission(40), Text("counted"));
  SEE("the league, whole", second.LeagueXp(), int64_t(340));
  // The first one gets its record from before the recovery back, by itself, with its history, and after a new installation.
  for (const char* copy : {"the old record", "the old record again", "the old folder"}) {
    first.Record(1);
    if (copy == Text("the old folder")) fs::remove(HistoryOf(first.pc));
    first.Start();
    SEE(copy, first.SignIn(), Text("recovered"));
    SEE("its mark", g_sent["client"]["mark"].as_string(), Text("legacy"));
    SEE("its record", Contents(RecordOf(first.pc)), RecoveredRecord(0, first.character));
    SEE("its mission", first.Mission(1), Text("counted"));
  }
  // Version 0.3.0 once more on the first computer: it marks again.
  first.MarkedAgainBy030();
  SEE("a mission of it", first.MissionOf(5), Text("mark_unsettled"));
  first.Start();
  SEE("the first one after another run of 0.3.0", first.SignIn(), Text("unsettled"));
  SEE("what it said", g_sent["client"]["mark"].as_string(), Text("late"));
  SEE("its mission", first.Mission(5), Text("mark_unsettled"));
  second.Start();
  second.SignIn();
  SEE("the second one still counts", second.Mission(60), Text("counted"));
  SEE("the league at the end", second.LeagueXp(), int64_t(403));
}

void TestLostAnswers() {
  CheckedInput input{"lost answers"};
  Player p(NewCharacter());
  p.MarkedBy030(100);
  p.Start();
  for (const Link link : {Link::Down, Link::AnswerLost}) {
    g_link = link;
    SEE("a login without an answer", p.SignIn(), Text("no answer"));
    SEE("the record", Flags(p), int64_t(1));
  }
  g_link = Link::Good;
  SEE("the next login", p.SignIn(), Text("recovered"));
  SEE("the record", Flags(p), int64_t(0));
  SEE("a mission", p.Mission(20), Text("counted"));
  SEE("the league", p.LeagueXp(), int64_t(20));

  Player cheater(NewCharacter());
  cheater.MarkedBy030();
  cheater.Start(false);
  g_while_answering = [&] { g_while_answering = nullptr; cheater.Cheat(); };
  SEE("a cheat while the Worker answers", cheater.SignIn(), Text("recovered"));
  SEE("its record", Flags(cheater), int64_t(1));
  SEE("the next login", cheater.SignIn(), Text("marked"));
  SEE("a mission", cheater.Mission(20), Text("character_modified"));
}

// The recovery comes during a mission that was paused for so long: with its first login, and from another computer.
void TestRunningMissions() {
  CheckedInput input{"a mission during the recovery"};
  constexpr int64_t kSecond = 1000, kHour = 3600 * kSecond;
  for (const int64_t pause : {kSecond, 6 * kSecond, 300 * kSecond, 12 * kHour}) {
    CheckedInput paused{std::to_string(pause / kSecond) + " s"};
    Player p(NewCharacter());
    p.MarkedBy030(100);
    p.Start();
    g_link = Link::Down;
    p.Playing(pause);
    SEE("a login without the lobby", p.SignIn(), Text("no answer"));
    g_link = Link::Good;
    SEE("the login during the mission", p.SignIn(), Text("recovered"));
    SEE("a login more, its connection lost once again", p.SignIn(), Text("recovered"));
    SEE("a score of that mission", p.Score(900), Text("before_recovery"));
    SEE("that mission", p.Mission(5000), Text("before_recovery"));
    SEE("the next one, at once", p.Mission(MostXp - 1), Text("counted"));
    unx::GameMission().Began();
    SEE("a login in a new mission", p.SignIn(), Text("recovered"));
    SEE("a score of the new mission", p.Score(70), Text("recorded"));
    SEE("the new mission", p.Mission(1), Text("counted"));
    SEE("the league", p.LeagueXp(), int64_t(MostXp));
  }
  // On the first computer a mission of version 0.3.0 runs while the second one brings the recovery, then one from after it.
  Player first(NewCharacter());
  first.MarkedBy030(100);
  first.Record(0);
  g_client = Client::Version030;
  first.Start();
  first.SignIn();
  g_client = Client::Now;
  Player second(first.character, &first);
  second.Record(1);
  second.Start();
  SEE("the other computer", second.SignIn(), Text("recovered"));
  second.Leave();
  SEE("a mission of 0.3.0 from before it", first.MissionOf(4000), Text("start_unknown"));
  const net::Json sent = g_sent;
  SEE("one from after it", first.MissionOf(4000), Text("start_unknown"));
  for (const char* name : {"began", "age", "character"}) SEE(name, sent.has(name) || g_sent.has(name), false);
  first.Record(0);
  first.Start();
  SEE("the update of the first one", first.SignIn(), Text("recovered"));
  SEE("its record", Contents(RecordOf(first.pc)), RecoveredRecord(0, first.character));
  SEE("its mission", first.Mission(30), Text("counted"));
  SEE("its league", first.LeagueXp(), int64_t(30));
}

void TestOthers() {
  CheckedInput input{"other characters"};
  Player old(NewCharacter("2026-05-01"));
  old.MarkedBy030();
  old.Start();
  SEE("a character from before version 0.3.0", old.SignIn(), Text("recovered"));
  SEE("its record", Flags(old), int64_t(aln::unx::kIntegrityUnknown));
  SEE("its mission", old.Mission(20), Text("character_not_verified"));
  Player young(NewCharacter());
  young.MarkedBy030();
  young.Start();
  SEE("one without a mission", young.SignIn(), Text("recovered"));
  SEE("its record", Flags(young), int64_t(aln::unx::kIntegrityUnknown));
  Player cheater(NewCharacter());
  cheater.Record(0);
  cheater.Start(false);
  cheater.Cheat();
  cheater.Start();
  SEE("a character with a cheat", cheater.SignIn(), Text("marked"));
  SEE("its mission", cheater.Mission(20), Text("character_modified"));
  Player clean(NewCharacter());
  clean.Record(0);
  clean.Start();
  SEE("a character without a mark", clean.SignIn(), Text("nothing decided"));
  SEE("its mission", clean.Mission(20), Text("counted"));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
  const char* url = std::getenv("ALN_TEST_LOBBY");
  if (!url || !*url) {
    std::printf("set ALN_TEST_LOBBY to a running development lobby (tools/test.ps1 does)\n");
    return 1;
  }
  g_url = url;
  g_settings.config.unx_country = "br";
  online::score_install();
  for (const char* build : {"CUSA00062-1.06", "CUSA00062-1.00", "CUSA04430-1.00"}) {
    CheckedInput input{build};
    g_build = build;
    for (void (*test)() : {TestUpdate, TestCheat, TestComputers, TestLostAnswers, TestRunningMissions, TestOthers}) {
      try {
        test();
      } catch (const std::exception& error) {
        CHECK_SEEN(false, std::string("the check broke: ") + error.what());
      }
      g_client = Client::Now, g_link = Link::Good, g_while_answering = nullptr;
    }
  }
  CHECK_SEEN(vm_failures == 0, std::to_string(vm_failures) + " of " + std::to_string(vm_checks) + " checks of the script machines");
  std::printf("integrity amnesty with the Worker: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
