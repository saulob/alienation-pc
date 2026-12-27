// A computer with the game on it for the character integrity suites: the real trap handler, cheat settings, integrity
// bookkeeping and UNX router on synthetic players and saves in a temporary folder. The machines are those of
// script_hook_tests.cpp. ALN_RELEASED_SOURCES: built with the sources of version 0.3.0, which has no mouse aiming.
// ALN_UNX_CONNECTION: built with runtime_unx.cpp, which then asks the integrity bookkeeping itself.
#pragma once

#define g_checks vm_checks
#define g_failures vm_failures
#define main script_hook_tests_main
#ifdef ALN_RELEASED_SOURCES
#include <script_hook_tests.cpp>  // of that version, not the one beside this file
#else
#include "script_hook_tests.cpp"
#endif
#undef g_checks
#undef g_failures
#undef main
#undef CHECK

#include <chrono>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>

#include "mutant_switch.h"
#include "net/json.h"
#include "runtime.h"
#include "runtime_unx.h"
#ifndef ALN_RELEASED_SOURCES
#include "unx/mission_clock.h"
#endif
#include "unx/unx_integrity.h"
#include "unx/unx_router.h"

namespace fs = std::filesystem;
namespace net = aln::net;
using aln::cheats::Action;

// What runtime_integrity.cpp asks of the save library and of the UNX connection.
namespace {
void (*g_mounted)(const char*) = nullptr;
void (*g_committed)(const char*) = nullptr;
[[maybe_unused]] int (*g_integrity_source)(const std::string&) = nullptr;
[[maybe_unused]] std::string (*g_mark_source)(const std::string&) = nullptr;
[[maybe_unused]] void (*g_recovery_decided)(const std::string&, const aln::net::Json&) = nullptr;
}  // namespace
extern "C" void runtime_savedata_set_listener(void (*mounted)(const char* host), void (*committed)(const char* host)) {
  g_mounted = mounted;
  g_committed = committed;
}
extern "C" void runtime_savedata_set_normalizer(int (*)(const char* dir)) {}
#ifndef ALN_UNX_CONNECTION
namespace aln::online {
void unx_set_integrity_source(int (*flags)(const std::string& character)) { g_integrity_source = flags; }
#ifndef ALN_RELEASED_SOURCES
void unx_set_integrity_recovery(std::string (*mark)(const std::string&), void (*decided)(const std::string&, const net::Json&)) {
  g_mark_source = mark;
  g_recovery_decided = decided;
}
#endif
}  // namespace aln::online
#endif

namespace {

constexpr unsigned kEveryCheat = kRealCheats;

// ---- a save as the game writes it ----
using Bytes = std::vector<uint8_t>;
void Add32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
void Add16(Bytes& b, uint16_t v) { b.push_back(uint8_t(v)), b.push_back(uint8_t(v >> 8)); }
void AddText(Bytes& b, const std::string& s) { b.push_back(0x0e), Add32(b, uint32_t(s.size())), b.insert(b.end(), s.begin(), s.end()); }

struct Character {
  std::string id;
  int level = 1;
};

Bytes SaveOf(const std::vector<Character>& characters) {
  Bytes payload{0x12};
  Add16(payload, 1);
  Add32(payload, 0x550f0246), payload.push_back(0x10), Add16(payload, uint16_t(characters.size()));
  for (const Character& c : characters) {
    payload.push_back(0x12), Add16(payload, 2);
    Add32(payload, 0xecad18b7), AddText(payload, c.id);
    Add32(payload, 0xd8d3c623), payload.push_back(0x03), Add32(payload, uint32_t(c.level));
  }
  Bytes file{'A', 'Y', 'E', '!'};
  Add32(file, 0), Add32(file, 0x14), Add32(file, uint32_t(payload.size() + 1)), Add32(file, 0x401);
  file.push_back(0x01);
  file.insert(file.end(), payload.begin(), payload.end());
  const uint32_t crc = uint32_t(crc32(0, file.data() + 8, uInt(file.size() - 8)));
  std::memcpy(file.data() + 4, &crc, 4);
  return file;
}

// ---- the script, frame by frame ----
[[maybe_unused]] bool g_mouse = false;

// The stealth store of the player update, on the health site's setf.
bool StealthChanged(const Seat& seat) {
  Vm vm;
  vm.bytecode = MakeBytecode(kCode);
  vm.sites.rows[1].action = SCRIPT_ACTION_STEALTH;
  const uint64_t block = reinterpret_cast<uint64_t>(vm.bytecode.data.data());
  std::memcpy(vm.frame.data() + vm.frame.size() - 0x3c8, &block, 8);
  if (script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.sites.build, kStealth) != kStealth) return false;
  ApplySeat(vm.self, seat);
  Table stealth;
  stealth.Set({{kInvisible, 0, kFalse}});
  vm.Push({kFalse, stealth.Value()});
  vm.Run(kHealthSite);
  return vm.stack[0] == kTrue;
}

bool PointsCounted(const Seat& seat) {
  Vm vm;
  ApplySeat(vm.self, seat);
  vm.Push({I(5), I(1), kTrue, I(99), I(0)});
  vm.Run(kPointsSite);
  const bool player = vm.stack[4] != I(0);
  vm.Push({I(5), kFalse, I(99), I(0), I(1), I(0)});
  vm.Run(kMenuPointsSite);
  return player || vm.stack[5] != I(0);
}

bool TickChanged(const Seat& seat) {
  Vm vm;
  ApplySeat(vm.self, seat);
  const float multiplier = AsFloat(vm.money.Field(kPocketMultiplier));
  vm.Push({I(0)});
  vm.Run(kTickSite);
  const bool changed = vm.stack[0] != I(0) || AsFloat(vm.money.Field(kPocketMultiplier)) != multiplier ||
                       vm.armor.Field(kActivePoints) != I(1);
  PushLevelCheck(vm, {I(300), I(1000), I(29)}, vm.armor.Value());
  vm.Run(kLevelSite);
  return changed || vm.stack[8] != I(300);
}

// Walks the No Clip game; with the mouse aiming on, the aim reads the place the script reported, as the window does.
bool Walked(const Seat& seat, bool online, int frames = 4) {
  NoClipGame game;
  game.locomotion = true;
  game.seat = seat;
#ifdef ALN_RELEASED_SOURCES
  (void)online;
#else
  game.controller = online ? 0 : int(uint32_t(seat.index));
  aln::aim::ForgetPlayers();
#endif
  game.pos = {3.0f, 0.0f, 0.0f};
  bool changed = false;
  for (int i = 0; i < frames; ++i) {
    changed |= game.Frame(0.05f) == kTrue;
    changed |= game.wallhack;
    game.Sync();
    game.Run(kResumeSite, 0);
#ifndef ALN_RELEASED_SOURCES
    game.Run(kControlsSite, 0);
    float at[3];
    if (g_mouse && aln::aim::ReadPlayer(at) != (seat.local == kTrue && game.controller == 0))
      std::printf("  the aim did not get the player's place\n"), ++vm_failures;
#endif
  }
  return changed;
}

// One pass over every cheat site for a player; true when the game was changed.
bool RunSites(const Seat& seat, bool online = false) {
  bool changed = false;
  for (const Probe& probe : kProbes) changed |= probe.changed(seat);
  changed |= StealthChanged(seat);
  changed |= TickChanged(seat);
  changed |= PointsCounted(seat);
  changed |= Walked(seat, online);
  return changed;
}

#ifndef ALN_RELEASED_SOURCES
// Another process knows neither a mission nor the Worker's clock.
inline void RestartMissionClock() {
  std::destroy_at(&aln::unx::GameMission());
  std::construct_at(&aln::unx::GameMission());
}
#endif

// ---- a computer with the game on it ----
struct Computer {
  fs::path dir;
  std::vector<Character> characters;
  bool online = false;
  net::Json sent;
  std::string answer = "{\"status\":\"ok\",\"result\":{\"id\":1}}";  // the Worker's, to a login
  std::function<void()> while_answering;

  explicit Computer(const char* name) {
    static int number = 0;
    dir = fs::temp_directory_path() / ("aln_integrity_" + std::to_string(uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())) +
                                       "_" + std::to_string(++number)) / name;
    fs::create_directories(dir / "save");
  }
  ~Computer() {
    std::error_code ec;
    fs::remove_all(dir.parent_path(), ec);
  }
  Computer(const Computer&) = delete;
  Computer& operator=(const Computer&) = delete;

  // A start of the game: the cheats as `alienation.ini` has them, everything the process knew is gone.
  void Start(bool play_online = false, Cheat cheat = Cheat::InfiniteHealth, int value = 0) {
    script_traps_reset();
    script_resolver_set_verified(1);
    aln::unx::set_cheat_listener(nullptr);
    online = play_online;
    StartOnly(cheat, value);
    runtime_cheats_set_supported(kEveryCheat);
    runtime_cheats_set_clock(FakeNow);
    runtime_cheats_set_online(online ? 1 : 0);
#ifndef ALN_RELEASED_SOURCES
    aln::aim::ForgetPlayers();
    RestartMissionClock();
#endif
    runtime_integrity_configure((dir / "user").string().c_str());
    g_mounted((dir / "save").string().c_str());
  }
  Character& Get(const std::string& id) {
    for (Character& c : characters)
      if (c.id == id) return c;
    return characters.emplace_back(Character{id});
  }
  void WriteSave() const {
    const Bytes bytes = SaveOf(characters);
    std::ofstream(dir / "save" / "savedata.dat", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
  }
  void Commit() {
    WriteSave();
    g_committed((dir / "save").string().c_str());
  }
  void Create(const std::string& id) {
    Get(id);
    Commit();
  }
  // A mission of `id`: its script runs, the character advances and the game saves.
  bool Play(const std::string& id, int passes = 3, const Seat& seat = LocalSeat(0)) {
    bool changed = false;
    for (int i = 0; i < passes; ++i) changed |= RunSites(seat, online);
    ++Get(id).level;
    Commit();
    return changed;
  }
  // The integrity the UNX login of `id` carries to the Worker, through the real router.
  int LoginSays(const std::string& id) {
    aln::unx::ClientFacts facts;
    facts.integrity = g_integrity_source;
#ifndef ALN_RELEASED_SOURCES
    facts.mark = g_mark_source;
    facts.recovery = g_recovery_decided;
#endif
    aln::unx::Router router(
        [this](const net::Json& request) {
          sent = request;
          aln::unx::BackendReply reply;
          if (while_answering) while_answering();
          reply.reachable = !answer.empty();
          if (reply.reachable) reply.body = *net::Json::parse(answer);
          return reply;
        },
        facts);
    using aln::unx::Value;
    const auto hash = [](const char* name) { return *aln::unx::name_hash(name); };
    Value character = Value::Table();
    character.set(hash("id"), Value::String(id));
    Value data = Value::Table();
    data.set(hash("character"), std::move(character));
    Value request = Value::Table();
    request.set(hash("req"), Value::String("login"));
    request.set(hash("seq"), Value::Int(0));
    request.set(hash("data"), std::move(data));
    router.handle(request);
    return int(sent["client"]["integrity"].as_int(-99));
  }
  // The Worker counts a character's missions only with flags 0 (server/lobby/src/unx.js, competitive), and an invasion
  // is refused on this computer while its reason stands.
  bool LeagueAndInvasion(const std::string& id) {
    if (LoginSays(id) != 0) return false;
    runtime_invasion_set_available(1);
    runtime_invasion_set_intent("squad-1");
    const bool pending = runtime_invasion_pending() != 0;
    runtime_invasion_session_room("squad-1", 7);
    const bool joins = runtime_invasion_session_join("squad-1") != 0;
    const int role = runtime_invasion_take_role(7);
    runtime_invasion_cancel("test");
    return pending && joins && role == INVASION_ROLE_INVADER;
  }
};

// ---- the characters, and a cheat that takes effect ----
const std::string kHero = "1-2026-01-01T00:00:00-Hero", kOther = "2-2026-01-02T00:00:00-Other", kOld = "3-2025-01-01T00:00:00-Old";

inline std::string Tell(const char* what, int flags) { return std::string(what) + " is sent as " + std::to_string(flags); }

struct Used {
  const char* name;
  std::optional<Cheat> cheat;
  std::optional<Action> action;
};

inline std::vector<Used> EveryCheat() {
  std::vector<Used> all;
  for (const auto& info : aln::cheats::kCheats) all.push_back({info.label, info.cheat, {}});
  for (const auto& info : aln::cheats::kActions) all.push_back({info.label, {}, info.action});
  return all;
}

// The one place in the game this cheat works at, so that no other site can answer for it.
inline bool RunOnly(const Used& used) {
  const Seat seat = LocalSeat(0);
  if (used.action) return TickChanged(seat);
  switch (*used.cheat) {
    case Cheat::InfiniteHealth: return HealthChanged(seat);
    case Cheat::InfiniteAmmo: return AmmoChanged(seat);
    case Cheat::InfiniteRush: return RushChanged(seat);
    case Cheat::FastCooldowns: return GrenadeChanged(seat) && AbilityChanged(seat);
    case Cheat::MovementSpeed: return MovementChanged(seat);
    case Cheat::DamageMultiplier: {
      DamageScene scene;
      return scene.Hit(100.0f, DamageScene::Ref(2)) < 900.0f;
    }
    case Cheat::NoClip: return Walked(seat, false);
    case Cheat::Stealth: return StealthChanged(seat);
  }
  return false;
}

// Switches the cheat on, lets it change the game once and switches it off again before the game saves.
inline bool UseOnce(const Used& used) {
  if (used.cheat) runtime_cheat_change(int(*used.cheat), 1);
  if (used.action) {
    runtime_cheat_observe_slot(0);
    runtime_cheat_action(int(*used.action));
  }
  const bool changed = RunOnly(used);
  if (used.cheat)
    while (runtime_cheat_value(int(*used.cheat)) != aln::cheats::OffValue(*used.cheat)) runtime_cheat_change(int(*used.cheat), 0);
  return changed;
}

inline std::string Contents(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
inline fs::path RecordOf(const Computer& pc) { return pc.dir / "user" / "unx_integrity.json"; }
inline fs::path HistoryOf(const Computer& pc) { return pc.dir / "user" / "unx_integrity_history.json"; }
inline void Put(const fs::path& file, const std::string& text) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}
// The record as version 0.3.0 writes it.
inline std::string MarksOf(std::initializer_list<std::pair<std::string, int>> characters) {
  net::Json list = net::Json::Object(), root = net::Json::Object();
  for (const auto& [id, flags] : characters) list.set(id, flags);
  root.set("version", 1);
  root.set("characters", std::move(list));
  return root.dump();
}

// The record of a computer that knows of the recovery of a character, as this version writes it, and once version 0.3.0
// marked the character again.
inline std::string RecoveredRecord(int flags, const std::string& id = kHero) { return MarksOf({{id, flags}, {"recovered " + id, 0}}); }

// unx_integrity.json as version 0.3.0 leaves it after one mission of a character it had seen created: the same bytes whether
// a cheat was used or not. Its own suite checks that it writes this and reads the record this version adds.
const std::string kReleasedMark = "{\"version\":1,\"characters\":{\"" + kHero + "\":1}}";
inline std::string MarkWithCause(const std::string& cause, const std::string& was, const std::string& version) {
  return "{\"version\":1,\"characters\":{\"" + kHero + "\":1},\"marks\":{\"" + kHero + "\":{\"by\":2,\"version\":\"" + version +
         "\",\"cause\":\"" + cause + "\",\"was\":\"" + was + "\"}}}";
}

}  // namespace
