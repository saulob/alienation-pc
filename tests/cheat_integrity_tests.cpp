// Whether a character is marked as modified (docs/UNX.md, Character integrity), from the trap in the script to the login
// the Worker reads: the real trap handler, cheat settings, integrity bookkeeping and UNX router on synthetic players and
// saves in a temporary folder. The machines are those of script_hook_tests.cpp.

#define g_checks vm_checks
#define g_failures vm_failures
#define main script_hook_tests_main
#include "script_hook_tests.cpp"
#undef g_checks
#undef g_failures
#undef main
#undef CHECK

#include <chrono>
#include <functional>
#include <optional>
#include <set>

#include "mutant_switch.h"
#include "net/json.h"
#include "runtime.h"
#include "runtime_unx.h"
#include "unx/unx_integrity.h"
#include "unx/unx_router.h"

namespace fs = std::filesystem;
namespace net = aln::net;
using aln::cheats::Action;

// What runtime_integrity.cpp asks of the save library and of the UNX connection.
namespace {
void (*g_mounted)(const char*) = nullptr;
void (*g_committed)(const char*) = nullptr;
int (*g_integrity_source)(const std::string&) = nullptr;
}  // namespace
extern "C" void runtime_savedata_set_listener(void (*mounted)(const char* host), void (*committed)(const char* host)) {
  g_mounted = mounted;
  g_committed = committed;
}
extern "C" void runtime_savedata_set_normalizer(int (*)(const char* dir)) {}
namespace aln::online {
void unx_set_integrity_source(int (*flags)(const std::string& character)) { g_integrity_source = flags; }
}  // namespace aln::online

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
bool g_mouse = false;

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
  game.controller = online ? 0 : int(uint32_t(seat.index));
  game.pos = {3.0f, 0.0f, 0.0f};
  aln::aim::ForgetPlayers();
  bool changed = false;
  for (int i = 0; i < frames; ++i) {
    changed |= game.Frame(0.05f) == kTrue;
    changed |= game.wallhack;
    game.Sync();
    game.Run(kResumeSite, 0);
    game.Run(kControlsSite, 0);
    float at[3];
    if (g_mouse && aln::aim::ReadPlayer(at) != (seat.local == kTrue && game.controller == 0))
      std::printf("  the aim did not get the player's place\n"), ++vm_failures;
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

// ---- a computer with the game on it ----
struct Computer {
  fs::path dir;
  std::vector<Character> characters;
  bool online = false;
  net::Json sent;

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
    aln::aim::ForgetPlayers();
    runtime_integrity_configure((dir / "user").string().c_str());
    g_mounted((dir / "save").string().c_str());
  }
  Character& Get(const std::string& id) {
    for (Character& c : characters)
      if (c.id == id) return c;
    return characters.emplace_back(Character{id});
  }
  void Commit() {
    const Bytes bytes = SaveOf(characters);
    std::ofstream(dir / "save" / "savedata.dat", std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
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
    aln::unx::Router router(
        [this](const net::Json& request) {
          sent = request;
          aln::unx::BackendReply reply;
          reply.reachable = true;
          reply.body = *net::Json::parse("{\"status\":\"ok\",\"result\":{\"id\":1}}");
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

const std::string kHero = "1-2026-01-01T00:00:00-Hero", kOther = "2-2026-01-02T00:00:00-Other", kOld = "3-2025-01-01T00:00:00-Old";

std::string Tell(const char* what, int flags) { return std::string(what) + " is sent as " + std::to_string(flags); }

// ---- no cheat took effect ----
struct Scenario {
  const char* name;
  std::string (*run)();
};

std::string Verified(Computer& pc, const std::string& id = kHero) {
  const int flags = pc.LoginSays(id);
  if (flags != 0) return Tell("the legitimate character", flags);
  if (!pc.LeagueAndInvasion(id)) return "the legitimate character may not invade";
  return {};
}

std::string NewCharacter() {
  Computer pc("new");
  pc.Start();
  pc.Create(kHero);
  pc.Play(kHero);
  return Verified(pc);
}

std::string VerifiedCharacter() {
  Computer pc("verified");
  pc.Start();
  pc.Create(kHero);
  pc.Start();
  pc.Play(kHero);
  return Verified(pc);
}

std::string OldCharacter() {
  Computer pc("old");
  pc.Get(kOld).level = 20;
  pc.Commit();  // written before this feature
  pc.Start();
  pc.Play(kOld);
  pc.Start();
  pc.Play(kOld);
  const int flags = pc.LoginSays(kOld);
  return flags == -1 ? std::string{} : Tell("the old character (unknown, never modified)", flags);
}

std::string HooksOnly() {
  Computer pc("hooks");
  pc.Start();
  pc.Create(kHero);
  { Vm installed; }  // the traps are in place and none runs
  { NoClipGame installed; }
  ++pc.Get(kHero).level;
  pc.Commit();
  return Verified(pc);
}

std::string MenuVisited() {
  // Cheats turned on and off again in F1 before the game ran a frame of a player.
  Computer pc("menu");
  pc.Start();
  pc.Create(kHero);
  for (const auto& info : aln::cheats::kCheats) {
    runtime_cheat_change(int(info.cheat), 1);
    while (runtime_cheat_value(int(info.cheat)) != info.choices[0].value) runtime_cheat_change(int(info.cheat), 0);
  }
  runtime_cheat_action(int(Action::LevelUp));
  runtime_cheat_clear_actions();
  pc.Play(kHero);
  return Verified(pc);
}

std::string WithMouse(bool from_start, bool turned_off, bool play_online) {
  Computer pc("mouse");
  aln::aim::SetObserved(from_start);
  g_mouse = from_start;
  pc.Start();
  pc.Create(kHero);
  if (play_online) pc.Start(true);
  pc.Play(kHero);
  aln::aim::SetObserved(true);
  g_mouse = true;
  pc.Play(kHero);
  if (turned_off) {
    aln::aim::SetObserved(false);
    g_mouse = false;
    pc.Play(kHero);
  }
  aln::aim::SetObserved(false);
  g_mouse = false;
  return Verified(pc);
}

std::string OnlineMission() {
  Computer pc("online");
  pc.Start(true);
  pc.Create(kHero);
  // The host's machine: this computer's player and the others' copies.
  for (int seat = 0; seat < 4; ++seat) {
    RunSites(LocalSeat(seat), true);
    RunSites(NonLocalSeat(seat), true);
  }
  pc.Play(kHero);
  return Verified(pc);
}

std::string OnlineWithSavedCheats() {
  // Cheats saved on in alienation.ini are locked off by Online play.
  Computer pc("locked");
  pc.Start(true, Cheat::DamageMultiplier, 100);
  pc.Create(kHero);
  if (pc.Play(kHero)) return "a cheat changed an online game";
  return Verified(pc);
}

std::string SwitchedCharacter() {
  Computer pc("switch");
  pc.Start();
  pc.Create(kHero);
  pc.Create(kOther);
  pc.Play(kHero);
  pc.Play(kOther);
  pc.Play(kHero);
  const std::string other = Verified(pc, kOther);
  return other.empty() ? Verified(pc) : other;
}

std::string MenusAndRestart() {
  Computer pc("restart");
  pc.Start();
  pc.Create(kHero);
  pc.Play(kHero);
  g_mounted((pc.dir / "save").string().c_str());  // back at the menu, which reads the save again
  pc.Commit();
  pc.Start(false);
  pc.Play(kHero);
  pc.Start(true);
  pc.Play(kHero);
  return Verified(pc);
}

std::string Reconnected() {
  Computer pc("reconnect");
  pc.Start(true);
  pc.Create(kHero);
  for (int i = 0; i < 3; ++i) {
    pc.Play(kHero, 1);
    if (const int flags = pc.LoginSays(kHero); flags != 0) return Tell("after a reconnection the character", flags);
  }
  return Verified(pc);
}

std::string LongSession() {
  Computer pc("long");
  g_mouse = true;
  aln::aim::SetObserved(true);
  pc.Start();
  pc.Create(kHero);
  NoClipGame game;
  game.locomotion = true;
  for (int i = 0; i < 36000; ++i) {  // ten minutes at 60 frames
    game.vecs.clear();
    game.Frame(i % 400 < 200 ? 0.05f : -0.05f);
    game.Sync();
    game.Run(kResumeSite, 0);
    game.Run(kControlsSite, 0);
  }
  pc.Play(kHero, 50);
  g_mouse = false;
  aln::aim::SetObserved(false);
  return Verified(pc);
}

std::string LocalPlayers() {
  Computer pc("local");
  pc.Start();
  pc.Create(kHero);
  pc.Create(kOther);
  for (int seat = 0; seat < 4; ++seat) RunSites(LocalSeat(seat));
  ++pc.Get(kOther).level;
  pc.Play(kHero);
  const std::string other = Verified(pc, kOther);
  return other.empty() ? Verified(pc) : other;
}

std::string ModifiedBesideLegitimate() {
  Computer pc("both");
  pc.Start();
  pc.Create(kHero);
  pc.Create(kOther);
  pc.Start(false, Cheat::InfiniteHealth, 1);
  pc.Play(kOther);
  if (pc.LoginSays(kOther) != aln::unx::kIntegrityCheat) return Tell("the modified character", pc.LoginSays(kOther));
  if (pc.LoginSays(kHero) != 0) return Tell("the legitimate character beside a modified one", pc.LoginSays(kHero));
  pc.Start();  // the next session, without cheats
  pc.Play(kHero);
  if (pc.LoginSays(kOther) != aln::unx::kIntegrityCheat) return Tell("the modified character after a restart", pc.LoginSays(kOther));
  return Verified(pc);
}

constexpr Scenario kLegitimate[] = {
    {"a new character, no cheat", NewCharacter},
    {"a verified character, no cheat", VerifiedCharacter},
    {"an old character, no cheat", OldCharacter},
    {"the hooks installed, none run", HooksOnly},
    {"cheats turned on and off in the menu before a mission", MenuVisited},
    {"mouse aiming on from the start", [] { return WithMouse(true, false, false); }},
    {"mouse aiming turned on in F1", [] { return WithMouse(false, false, false); }},
    {"mouse aiming turned off in F1", [] { return WithMouse(true, true, false); }},
    {"mouse aiming in an online mission", [] { return WithMouse(true, false, true); }},
    {"an online mission", OnlineMission},
    {"an online mission with cheats saved on", OnlineWithSavedCheats},
    {"a change of the character", SwitchedCharacter},
    {"back to the menu, saves, restarts", MenusAndRestart},
    {"reconnections", Reconnected},
    {"four local players", LocalPlayers},
    {"a long session", LongSession},
    {"a modified character on the same account", ModifiedBesideLegitimate},
};

// ---- a cheat took effect ----
struct Used {
  const char* name;
  std::optional<Cheat> cheat;
  std::optional<Action> action;
};

std::vector<Used> EveryCheat() {
  std::vector<Used> all;
  for (const auto& info : aln::cheats::kCheats) all.push_back({info.label, info.cheat, {}});
  for (const auto& info : aln::cheats::kActions) all.push_back({info.label, {}, info.action});
  return all;
}

// The one place in the game this cheat works at, so that no other site can answer for it.
bool RunOnly(const Used& used) {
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

std::string CheatIsRecorded(const Used& used) {
  Computer pc("cheat");
  pc.Start();
  pc.Create(kHero);
  pc.Create(kOther);
  if (used.cheat) runtime_cheat_change(int(*used.cheat), 1);
  RunSites(NonLocalSeat(1));  // never for a player of another computer
  if (used.action) {
    runtime_cheat_observe_slot(0);
    runtime_cheat_action(int(*used.action));
  }
  if (!RunOnly(used)) return std::string(used.name) + " did not change the game";
  if (used.cheat)
    while (runtime_cheat_value(int(*used.cheat)) != aln::cheats::OffValue(*used.cheat)) runtime_cheat_change(int(*used.cheat), 0);
  ++pc.Get(kHero).level;  // turned off again before the game saves
  pc.Commit();
  if (const int flags = pc.LoginSays(kHero); flags != aln::unx::kIntegrityCheat)
    return std::string(used.name) + " left no mark: " + Tell("the character", flags);
  if (pc.LeagueAndInvasion(kHero)) return std::string(used.name) + ": the character may still compete";
  if (const int flags = pc.LoginSays(kOther); flags != 0) return Tell("another character of the save", flags);
  pc.Start();
  pc.Play(kHero);
  if (const int flags = pc.LoginSays(kHero); flags != aln::unx::kIntegrityCheat)
    return std::string(used.name) + ": after a restart " + Tell("the character", flags);
  if (const int flags = pc.LoginSays(kOther); flags != 0) return "after a restart " + Tell("another character", flags);
  return {};
}

// Every trap of each prepared build's own bytecode, passed by a player with every cheat off.
void TestRealTraps() {
  for (const char* key : {"CUSA00062-1.06", "CUSA00062-1.00", "CUSA04430-1.00"}) {
    CheckedInput input{std::string("build ") + key};
    std::vector<uint8_t> data;
    if (!LoadRealBlock(key, data)) {
      CHECK_SEEN(false, "the build is not prepared");
      continue;
    }
    const ScriptBuild* build = script_hook_build(key);
    for (const bool online : {false, true}) {
      StartOnly(Cheat::InfiniteHealth, 0);
      runtime_cheats_set_supported(kEveryCheat);
      runtime_cheats_set_online(online);
      std::vector<uint8_t> code = data;
      const unsigned bits = kEveryCheat | SCRIPT_AIM_BIT;
      Vm player;  // its own traps give way to the build's
      CHECK(script_sites_apply(code.data(), code.size(), build, bits) == bits);
      static int notes;
      notes = 0;
      aln::unx::set_cheat_listener([] { ++notes; });
      std::vector<uint64_t> constants(600, 0);
      constants[build->player_const] = S(kPlayerHash);
      const uint64_t table = reinterpret_cast<uint64_t>(constants.data()), block = reinterpret_cast<uint64_t>(code.data());
      std::memcpy(player.frame.data() + player.frame.size() - 0x3d0, &table, 8);
      std::memcpy(player.frame.data() + player.frame.size() - 0x3c8, &block, 8);
      size_t passed = 0;
      for (size_t i = 0; i < build->site_count; ++i) {
        const ScriptSite& site = build->sites[i];
        if (!(script_site_cheat_bit(site.action) & kEveryCheat) && site.action != SCRIPT_ACTION_AIM_PLAYER) continue;
        player.Push({I(0), I(1), I(2), I(3), I(4), I(5), I(6), kFalse, I(0)});
        const auto before = player.stack;
        player.regs.r11 = block + build->code_base + site.offset;
        player.regs.rbx = SCRIPT_TRAP_OPCODE;
        script_trap_handler(&player.regs);
        CHECK(player.regs.rbx == site.opcode && player.stack == before);
        ++passed;
      }
      CHECK_SEEN(passed >= aln::cheats::kCheatCount, std::to_string(passed) + " sites");
      CHECK_SEEN(notes == 0, std::to_string(notes) + " cheats noted with every cheat off");
      aln::unx::set_cheat_listener(nullptr);
      script_traps_reset();
    }
  }
}

std::string AllLegitimate() {
  for (const Scenario& s : kLegitimate)
    if (const std::string seen = s.run(); !seen.empty()) return std::string(s.name) + ": " + seen;
  return {};
}
std::string AllRecorded() {
  for (const Used& used : EveryCheat())
    if (const std::string seen = CheatIsRecorded(used); !seen.empty()) return seen;
  return {};
}

[[maybe_unused]] void TestCounterProofs() {
  const std::string legitimate = AllLegitimate(), recorded = AllRecorded(), both = ModifiedBesideLegitimate();
  const auto proof = [](const char* mutant, const char* property, const char* symptom, const std::string& baseline,
                        const std::function<std::string()>& check) {
    CheckMutant({mutant, property, symptom}, baseline, [&] {
      ActiveMutant active(mutant);
      return check();
    });
  };
  proof("trap-passed-marks", "a trap passed with every cheat off marks nobody", "the legitimate character is sent as 1", legitimate, AllLegitimate);
  proof("observation-marks", "observing the game marks nobody", "the legitimate character is sent as 1", legitimate, AllLegitimate);
  proof("position-read-marks", "mouse aiming marks nobody", "mouse aiming on from the start: the legitimate character is sent as 1", legitimate, AllLegitimate);
  proof("cheat-not-recorded", "a cheat that changed the game is recorded", "left no mark", recorded, AllRecorded);
  proof("multiplier-step-not-recorded", "a cheat that changed the game is recorded", "Add XP Multiplier (+1x) left no mark", recorded, AllRecorded);
  proof("mark-reaches-other-character", "a mark stays with its character", "is sent as 1", both, ModifiedBesideLegitimate);
  proof("mark-lost-after-restart", "a mark outlives the process", "after a restart", both, ModifiedBesideLegitimate);
  proof("mark-dropped-when-read", "a mark outlives the process", "after a restart", both, ModifiedBesideLegitimate);
  proof("modified-sent-as-verified", "the Worker learns of the mark", "is sent as 0", both, ModifiedBesideLegitimate);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  CHECK(VerifyBody());
  for (const Scenario& s : kLegitimate) CheckProperty(s.name, s.run);
  for (const Used& used : EveryCheat()) CheckProperty(used.name, [&] { return CheatIsRecorded(used); });
  TestRealTraps();
#ifdef ALN_SWITCHED_COPIES
  TestCounterProofs();
#endif
  CHECK_SEEN(vm_failures == 0, std::to_string(vm_failures) + " of " + std::to_string(vm_checks) + " checks of the script machines");
  std::printf("cheat integrity: %d checks, %d failures\n", g_checks + vm_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
