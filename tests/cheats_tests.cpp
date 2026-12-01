#include "test_temp_dir.h"
// Cheats: the one list the launcher page, the F10 menu, the Options menu's Cheats page, the saved settings and the
// runtime share; saved and session-only values; the Online Play lock from the settings file and ALN_ONLINE; the F10
// menu model (scale, scrolling, keys, row state); the F10 hotkey; the arithmetic a game hook applies. No window, no game.
// Run: aln-cheats-tests

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <system_error>

#include <SDL3/SDL_scancode.h>

#include "aln_cheat_menu.h"
#include "aln_cheats.h"
#include "aln_keys.h"
#include "aln_launcher.h"
#include "aln_options_menu.h"
#include "net/online_config.h"
#include "options.h"
#include "runtime_cheats.h"
#include "game_process.h"
#include "settings.h"

namespace fs = std::filesystem;
using namespace aln::cheats;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
  _putenv_s(name, value ? value : "");
#else
  if (value) {
    setenv(name, value, 1);
  } else {
    unsetenv(name);
  }
#endif
}

constexpr unsigned kAllCheats = (1u << kCheatCount) - 1;
constexpr unsigned kAllActions = Bit(Action::AddAbilityPoints) | Bit(Action::LevelUp) | Bit(Action::AddXpMultiplier);
constexpr unsigned kAll = kAllCheats | kAllActions;
constexpr const char* kBuilds[] = {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"};

std::string ReadFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

void WriteFile(const fs::path& path, const std::string& text) {
  std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

std::string AllOnFile(bool online) {
  std::string text = std::string("online_enabled = ") + (online ? "1" : "0") + "\n";
  for (const CheatInfo& info : kCheats) {
    text += std::string(info.key) + " = " + info.choices.back().saved + "\n";
  }
  return text;
}

std::array<int, ALN_CHEAT_COUNT> SavedOf(const fs::path& file) {
  std::array<int, ALN_CHEAT_COUNT> values{};
  values.fill(-7);
  aln_saved_cheats(file.string().c_str(), values.data(), values.size());
  return values;
}

std::string ReadSource(const char* relative) {
  return ReadFile(fs::path(ALN_SOURCE_DIR) / relative);
}

void TestCanonicalList() {
  constexpr Cheat order[] = {Cheat::InfiniteHealth, Cheat::InfiniteAmmo,  Cheat::InfiniteRush,     Cheat::FastCooldowns,
                             Cheat::MovementSpeed,  Cheat::DamageMultiplier, Cheat::NoClip, Cheat::Stealth};
  constexpr const char* labels[] = {"Infinite Health", "Infinite Ammo",     "Infinite Rush", "Fast Cooldowns",
                                    "Movement Speed",  "Damage Multiplier", "No Clip", "Stealth Mode"};
  CHECK(std::size(kCheats) == kCheatCount && kCheatCount == 8 && ALN_CHEAT_COUNT == 8);
  for (const CheatInfo& info : kCheats) {
    CHECK(std::string(info.key) != "cheat_experience_multiplier" && std::string(info.label).find("Experience") == std::string::npos);
  }
  std::set<std::string> keys, names;
  for (size_t i = 0; i < kCheatCount; ++i) {
    CHECK(kCheats[i].cheat == order[i]);
    CHECK(std::string(kCheats[i].label) == labels[i]);
    CHECK(std::string(kCheats[i].key).rfind("cheat_", 0) == 0);
    CHECK(kCheats[i].help && *kCheats[i].help);
    keys.insert(kCheats[i].key);
    names.insert(kCheats[i].label);
  }
  CHECK(keys.size() == kCheatCount && names.size() == kCheatCount);
  for (size_t i = 0; i < 4; ++i) {
    CHECK(kCheats[i].toggle());
  }
  CHECK(!kCheats[4].toggle() && !kCheats[5].toggle() && kCheats[6].toggle() && kCheats[7].toggle());
  // ALN-NOCLIP: No Clip is the one session-only cheat; every other cheat keeps its launcher setting.
  for (const CheatInfo& info : kCheats) {
    CHECK(Persisted(info.cheat) == (info.cheat != Cheat::NoClip));
  }
  CHECK(std::string(Info(Cheat::NoClip).help) == "Walk through walls and obstacles without falling. Press LB + RB on your controller or Home on your keyboard to return to ground level. Only active for this session.");
}

bool ChoicesAre(Cheat cheat, std::initializer_list<std::pair<int, const char*>> expected) {
  const std::span<const Choice> choices = Info(cheat).choices;
  if (choices.size() != expected.size()) {
    return false;
  }
  size_t i = 0;
  for (const auto& [value, label] : expected) {
    if (choices[i].value != value || std::string(choices[i].label) != label ||
        std::string(choices[i].saved) != std::to_string(value)) {
      return false;
    }
    ++i;
  }
  return true;
}

void TestChoicesAndDefaults() {
  for (const CheatInfo& info : kCheats) {
    CHECK(std::string(info.choices[0].label) == "Off");
    CHECK(OffValue(info.cheat) == (info.toggle() ? 0 : 1));
    CHECK(IsOff(info.cheat, OffValue(info.cheat)));
  }
  for (size_t i = 0; i < 4; ++i) {
    CHECK(ChoicesAre(kCheats[i].cheat, {{0, "Off"}, {1, "On"}}));
  }
  CHECK(ChoicesAre(Cheat::NoClip, {{0, "Off"}, {1, "On"}}) && OffValue(Cheat::NoClip) == 0);
  CHECK(ChoicesAre(Cheat::Stealth, {{0, "Off"}, {1, "On"}}) && OffValue(Cheat::Stealth) == 0);
  for (const char* saved : {"1", "on", "true", "yes", "0", ""}) {
    CHECK(ValueFromSaved(Cheat::NoClip, saved) == 0);
  }
  CHECK(ChoicesAre(Cheat::MovementSpeed, {{1, "Off"}, {2, "2x"}, {4, "4x"}}));
  CHECK(ChoicesAre(Cheat::DamageMultiplier, {{1, "Off"}, {2, "2x"}, {4, "4x"}, {6, "6x"}, {10, "10x"}, {100, "100x"}}));
  CHECK(std::string(Info(Cheat::DamageMultiplier).key) == "cheat_damage_multiplier");
  CHECK(ValueFromSaved(Cheat::DamageMultiplier, "100") == 100 && ValueFromSaved(Cheat::DamageMultiplier, "3") == 1);
  CHECK(aln::IsValidSetting("cheat_damage_multiplier", "6") && !aln::IsValidSetting("cheat_damage_multiplier", "5"));

  for (const aln::ManagedSetting& setting : aln::ManagedSettings()) {
    for (const CheatInfo& info : kCheats) {
      if (setting.key == info.key) {
        CHECK(setting.default_value == OffSaved(info.cheat));
      }
    }
  }
  size_t managed = 0;
  for (const CheatInfo& info : kCheats) {
    for (const aln::ManagedSetting& setting : aln::ManagedSettings()) {
      managed += setting.key == info.key;
      CHECK(Persisted(info.cheat) || setting.key != info.key);
    }
  }
  CHECK(managed == kCheatCount - 1);
}

void TestSavedParsing() {
  CHECK(ValueFromSaved(Cheat::InfiniteHealth, "1") == 1);
  CHECK(ValueFromSaved(Cheat::InfiniteHealth, "true") == 1);
  CHECK(ValueFromSaved(Cheat::InfiniteHealth, "on") == 1);
  CHECK(ValueFromSaved(Cheat::InfiniteHealth, "0") == 0);
  CHECK(ValueFromSaved(Cheat::InfiniteHealth, "2") == 0);
  CHECK(ValueFromSaved(Cheat::InfiniteHealth, "") == 0);
  CHECK(ValueFromSaved(Cheat::MovementSpeed, "4") == 4);
  CHECK(ValueFromSaved(Cheat::MovementSpeed, "6") == 1);
  CHECK(ValueFromSaved(Cheat::MovementSpeed, "10") == 1);
  CHECK(ValueFromSaved(Cheat::MovementSpeed, "100") == 1);
  CHECK(ValueFromSaved(Cheat::MovementSpeed, "true") == 1);
  CHECK(ValueFromSaved(Cheat::DamageMultiplier, "-5") == 1);
  CHECK(ValueFromSaved(Cheat::DamageMultiplier, " 2") == 1);
  CHECK(Listed(Cheat::MovementSpeed, 3) == 1 && Listed(Cheat::MovementSpeed, 4) == 4);
  CHECK(std::string(Label(Cheat::DamageMultiplier, 7)) == "Off");
  CHECK(std::string(SavedText(Cheat::MovementSpeed, 6)) == "1");

  CHECK(aln::IsValidSetting("cheat_movement_speed", "4"));
  CHECK(!aln::IsValidSetting("cheat_movement_speed", "6"));
  CHECK(!aln::IsValidSetting("cheat_movement_speed", "10"));
  CHECK(aln::IsValidSetting("cheat_no_reload", "1") && aln::IsValidSetting("cheat_infinite_grenades", "1"));
  CHECK(!aln::IsValidSetting("cheat_movement_speed", "100"));
  CHECK(aln::IsValidSetting("cheat_infinite_ammo", "1"));
  CHECK(!aln::IsValidSetting("cheat_infinite_ammo", "yes please"));
  CHECK(!aln::IsValidSetting("cheat_damage_multiplier", "1000"));
  for (const aln::ManagedSetting& setting : aln::ManagedSettings()) {
    CHECK(std::string(setting.key) != "cheat_experience_multiplier");
  }
}

void TestChangeOrder() {
  CHECK(ChangedValue(Cheat::InfiniteAmmo, 0, 0) == 1);
  CHECK(ChangedValue(Cheat::InfiniteAmmo, 1, 0) == 0);
  CHECK(ChangedValue(Cheat::InfiniteAmmo, 0, 1) == 1 && ChangedValue(Cheat::InfiniteAmmo, 1, 1) == 1);
  CHECK(ChangedValue(Cheat::InfiniteAmmo, 1, -1) == 0 && ChangedValue(Cheat::InfiniteAmmo, 0, -1) == 0);
  int value = 1;
  const int cycle[] = {2, 4, 6, 10, 100, 1};
  for (const int expected : cycle) {
    value = ChangedValue(Cheat::DamageMultiplier, value, 0);
    CHECK(value == expected);
  }
  CHECK(ChangedValue(Cheat::MovementSpeed, 4, 1) == 4);
  CHECK(ChangedValue(Cheat::MovementSpeed, 4, 0) == 1);
  CHECK(ChangedValue(Cheat::MovementSpeed, 1, -1) == 1);
  CHECK(ChangedValue(Cheat::MovementSpeed, 4, -1) == 2);
  CHECK(ChangedValue(Cheat::MovementSpeed, 99, 0) == 2);
}

void TestSession() {
  Session session;
  CHECK(session.Effective(Cheat::InfiniteHealth, 0) == 0);
  CHECK(session.Effective(Cheat::InfiniteHealth, 1) == 1);
  CHECK(session.Change(Cheat::InfiniteHealth, 0, 0) == 1);
  CHECK(session.Overridden(Cheat::InfiniteHealth));
  CHECK(session.Change(Cheat::InfiniteHealth, 0, 0) == 0);
  CHECK(!session.Overridden(Cheat::InfiniteHealth));
  CHECK(session.Effective(Cheat::InfiniteHealth, 1) == 1);

  CHECK(session.Change(Cheat::MovementSpeed, 4, 0) == 1);
  CHECK(session.Change(Cheat::MovementSpeed, 4, 0) == 2);
  CHECK(session.Overridden(Cheat::MovementSpeed));
  CHECK(session.Change(Cheat::MovementSpeed, 4, 0) == 4);
  CHECK(!session.Overridden(Cheat::MovementSpeed));

  session.Change(Cheat::DamageMultiplier, 1, 1);
  session.Change(Cheat::FastCooldowns, 0, 0);
  session.Reset();
  for (const CheatInfo& info : kCheats) {
    CHECK(!session.Overridden(info.cheat));
    CHECK(session.Effective(info.cheat, OffValue(info.cheat)) == OffValue(info.cheat));
  }
  CHECK(session.Effective(Cheat::MovementSpeed, 3) == 1);
}

std::array<int, kCheatCount> AllOnValues() {
  std::array<int, kCheatCount> values{};
  for (const CheatInfo& info : kCheats) {
    values[Index(info.cheat)] = info.choices.back().value;
  }
  return values;
}

void TestRuntimeSession() {
  runtime_cheats_set_online(0);
  std::array<int, kCheatCount> saved{};
  for (const CheatInfo& info : kCheats) {
    saved[Index(info.cheat)] = OffValue(info.cheat);
  }
  saved[Index(Cheat::InfiniteAmmo)] = 1;
  saved[Index(Cheat::DamageMultiplier)] = 4;
  saved[Index(Cheat::MovementSpeed)] = 7;
  runtime_cheats_start(saved.data(), saved.size(), kAll);
  CHECK(runtime_cheats_supported() == kAll);
  CHECK(runtime_cheat_value(int(Cheat::InfiniteAmmo)) == 1);
  CHECK(runtime_cheat_value(int(Cheat::FastCooldowns)) == 0);
  CHECK(runtime_cheat_value(int(Cheat::DamageMultiplier)) == 4);
  CHECK(runtime_cheat_value(int(Cheat::MovementSpeed)) == 1);
  CHECK(runtime_cheat_value(-1) == 0 && runtime_cheat_value(int(kCheatCount)) == 0);
  CHECK(runtime_cheat_change(int(kCheatCount), 0) == 0);

  CHECK(runtime_cheat_change(int(Cheat::InfiniteAmmo), 0) == 0);
  CHECK(runtime_cheat_overridden(int(Cheat::InfiniteAmmo)));
  CHECK(runtime_cheat_change(int(Cheat::InfiniteAmmo), 0) == 1);
  CHECK(!runtime_cheat_overridden(int(Cheat::InfiniteAmmo)));
  CHECK(runtime_cheat_change(int(Cheat::MovementSpeed), 1) == 2);
  CHECK(runtime_cheat_change(int(Cheat::FastCooldowns), 1) == 1);
  CHECK(runtime_cheats_log_state() == 4);

  runtime_cheats_start(saved.data(), saved.size(), kAll);
  CHECK(runtime_cheat_value(int(Cheat::MovementSpeed)) == 1);
  CHECK(runtime_cheat_value(int(Cheat::FastCooldowns)) == 0);
  CHECK(!runtime_cheat_overridden(int(Cheat::MovementSpeed)));
  CHECK(runtime_cheat_value(int(Cheat::DamageMultiplier)) == 4);

  runtime_cheats_start(saved.data(), 1, kAll);
  CHECK(runtime_cheat_value(int(Cheat::DamageMultiplier)) == 1);
  runtime_cheats_start(nullptr, 0, kAll);
  CHECK(runtime_cheat_value(int(Cheat::InfiniteAmmo)) == 0);

  const unsigned partial = Bit(Cheat::InfiniteHealth);
  const std::array<int, kCheatCount> on = AllOnValues();
  runtime_cheats_start(on.data(), on.size(), partial);
  CHECK(runtime_cheat_value(int(Cheat::InfiniteHealth)) == 1);
  for (const CheatInfo& info : kCheats) {
    if (info.cheat != Cheat::InfiniteHealth) {
      CHECK(runtime_cheat_value(int(info.cheat)) == OffValue(info.cheat));
      CHECK(runtime_cheat_change(int(info.cheat), 0) == OffValue(info.cheat));
      CHECK(!runtime_cheat_overridden(int(info.cheat)));
    }
  }
}

void TestOnlineLock() {
  const std::array<int, kCheatCount> on = AllOnValues();
  runtime_cheats_set_online(0);
  runtime_cheats_start(on.data(), on.size(), kAll);
  runtime_cheat_change(int(Cheat::MovementSpeed), -1);
  CHECK(runtime_cheat_value(int(Cheat::InfiniteHealth)) == 1);

  runtime_cheats_set_online(1);
  CHECK(runtime_cheats_online_locked() == 1);
  for (const CheatInfo& info : kCheats) {
    CHECK(runtime_cheat_value(int(info.cheat)) == OffValue(info.cheat));
  }
  runtime_cheats_start(on.data(), on.size(), kAll);
  for (const CheatInfo& info : kCheats) {
    for (const int direction : {0, 1, -1}) {
      CHECK(runtime_cheat_change(int(info.cheat), direction) == OffValue(info.cheat));
    }
    CHECK(runtime_cheat_value(int(info.cheat)) == OffValue(info.cheat));
    CHECK(!runtime_cheat_overridden(int(info.cheat)));
  }
  CHECK(runtime_cheats_log_state() == 0);

  for (unsigned supported : {0u, kAll, Bit(Cheat::DamageMultiplier)}) {
    for (const CheatInfo& info : kCheats) {
      for (const Choice& choice : info.choices) {
        CHECK(GatedValue(info.cheat, choice.value, true, supported) == OffValue(info.cheat));
      }
    }
  }
  runtime_cheats_set_online(0);
  runtime_cheats_start(on.data(), on.size(), kAll);
  CHECK(runtime_cheat_value(int(Cheat::DamageMultiplier)) == 100);
}

// Only a local human with a slot of the four local seats changes gameplay; anything unproven fails closed.
void TestLocalPlayerModel() {
  CHECK(kLocalPlayerSlots == 4 && kActionSlot == 0);
  for (int slot = -2; slot < 8; ++slot) {
    CHECK(ValidSlot(slot) == (slot >= 0 && slot < 4));
    CHECK(ClassifyPlayer(Ownership::Local, slot) == (ValidSlot(slot) ? UnitKind::LocalHuman : UnitKind::Unknown));
    CHECK(ClassifyPlayer(Ownership::NonLocal, slot) == UnitKind::NonLocalPlayer);
    CHECK(ClassifyPlayer(Ownership::Unknown, slot) == UnitKind::Unknown);
    CHECK(IsActionTarget(UnitKind::LocalHuman, slot) == (slot == 0));
    for (const UnitKind kind : {UnitKind::Unknown, UnitKind::Other, UnitKind::Enemy, UnitKind::NonLocalPlayer}) {
      CHECK(!IsLocalHuman(kind) && !IsActionTarget(kind, slot));
    }
  }
  CHECK(IsLocalHuman(UnitKind::LocalHuman));
  CHECK(!IsLocalHuman(static_cast<UnitKind>(200)));
}

// The effective Online Play setting (the saved switch with ALN_ONLINE applied) is what locks the runtime.
void TestEffectiveOnlineLocksRuntime() {
  const std::array<int, kCheatCount> on = AllOnValues();
  const int add = int(Action::AddAbilityPoints);
  for (const bool saved : {false, true}) {
    for (const char* env : {static_cast<const char*>(nullptr), "0", "1"}) {
      SetEnv("ALN_ONLINE", env);
      aln::net::OnlineConfig config;
      config.enabled = saved;
      aln::net::apply_environment(config);
      const bool effective = env ? std::string(env) == "1" : saved;
      CHECK(config.enabled == effective);
      runtime_cheats_set_online(config.enabled ? 1 : 0);
      runtime_cheats_start(on.data(), on.size(), kAll);
      runtime_cheat_action(add);
      CHECK(runtime_cheats_online_locked() == (effective ? 1 : 0));
      CHECK(runtime_cheats_hooks_wanted("CUSA00062-1.06") == (effective ? 0 : 1));
      CHECK(runtime_cheat_action_pending(add) == (effective ? 0 : 1));
      CHECK(runtime_cheat_unit_applies(int(UnitKind::LocalHuman)) == (effective ? 0 : 1));
      CHECK(runtime_cheat_action_target(int(UnitKind::LocalHuman), 0) == (effective ? 0 : 1));
      for (const CheatInfo& info : kCheats) {
        CHECK((runtime_cheat_value(int(info.cheat)) == OffValue(info.cheat)) == effective);
      }
    }
  }
  SetEnv("ALN_ONLINE", nullptr);
  runtime_cheats_set_online(0);
}

int64_t g_clock_ms = 5000;
int64_t FakeClock() { return g_clock_ms; }

// Level Up and Add XP Multiplier: one press is one application for each local slot, in any order.
void TestActionRoundModel() {
  CHECK(DeliversPerSlot(Action::LevelUp) && DeliversPerSlot(Action::AddXpMultiplier));
  CHECK(!DeliversPerSlot(Action::AddAbilityPoints));

  ObservedSlots seen;
  CHECK(seen.Active(0) == 0 && seen.Stale(0) == 0);
  seen.Seen(0, 100);
  seen.Seen(2, 100);
  seen.Seen(4, 100);
  seen.Seen(-1, 100);
  CHECK(seen.Active(100 + kSlotStaleMs) == 0x5u && seen.Stale(100 + kSlotStaleMs) == 0);
  CHECK(seen.Active(101 + kSlotStaleMs) == 0 && seen.Stale(101 + kSlotStaleMs) == 0x5u);
  seen.Clear();
  CHECK(seen.Active(100) == 0);

  ActionRound round;
  CHECK(round.Pending() == 0 && !round.Take(0));
  CHECK(round.Request(0x3u) == 0x3u);
  CHECK(round.Take(1) && !round.Take(1) && round.Pending() == 0x1u);
  round.Learn(1);
  CHECK(round.Pending() == 0x1u);
  round.Learn(3);
  round.Learn(4);
  CHECK(round.Pending() == 0x9u);
  CHECK(round.Take(3) && round.Take(0) && round.Pending() == 0);
  round.Learn(2);
  CHECK(round.Pending() == 0);
  CHECK(round.Request(0x2u) == 0x2u && round.Pending(1) && !round.Pending(0));
  CHECK(round.Request(0x2u) == 0x2u);
  CHECK(round.Take(1) && round.Take(1) && !round.Take(1));
  CHECK(!round.Take(-1) && !round.Take(4));
  round.Request(0xfu);
  round.Drop(0x6u);
  CHECK(round.Pending() == 0x9u);
  round.Clear();
  CHECK(round.Pending() == 0 && !round.Take(0));
}

void TestRuntimeRounds() {
  runtime_cheats_set_online(0);
  runtime_cheats_set_clock(FakeClock);
  runtime_cheats_start(nullptr, 0, kAll);
  const int level = int(Action::LevelUp), xp = int(Action::AddXpMultiplier), add = int(Action::AddAbilityPoints);
  runtime_cheat_action(level);
  CHECK(runtime_cheat_action_slots(level) == 0 && !runtime_cheat_action_pending(level));
  runtime_cheat_observe_slot(0);
  runtime_cheat_observe_slot(1);
  runtime_cheat_observe_slot(9);
  runtime_cheat_action(level);
  CHECK(runtime_cheat_action_slots(level) == 0x3u && runtime_cheat_action_slots(xp) == 0);
  CHECK(runtime_cheat_action_pending(level) && !runtime_cheat_action_pending(xp));
  CHECK(!runtime_cheat_take_action(level));
  CHECK(runtime_cheat_action_pending_slot(level, 1) && !runtime_cheat_action_pending_slot(level, 2));
  CHECK(runtime_cheat_take_action_slot(level, 1) && !runtime_cheat_take_action_slot(level, 1));
  CHECK(!runtime_cheat_take_action_slot(xp, 0) && !runtime_cheat_take_action_slot(add, 0));
  CHECK(runtime_cheat_action_slots(level) == 0x1u);
  runtime_cheat_clear_actions();
  CHECK(runtime_cheat_action_slots(level) == 0);

  runtime_cheat_action(xp);
  g_clock_ms += 2 * kSlotStaleMs;
  runtime_cheat_observe_slot(0);
  CHECK(runtime_cheat_action_slots(xp) == 0x1u);

  runtime_cheats_start(nullptr, 0, kAll);
  runtime_cheat_observe_slot(2);
  runtime_cheat_action(level);
  runtime_cheat_action(xp);
  runtime_cheats_set_online(1);
  CHECK(runtime_cheat_action_slots(level) == 0 && runtime_cheat_action_slots(xp) == 0);
  CHECK(!runtime_cheat_action_pending(level) && !runtime_cheat_take_action_slot(level, 2));
  runtime_cheat_observe_slot(2);
  runtime_cheat_action(level);
  runtime_cheats_set_online(0);
  CHECK(runtime_cheat_action_slots(level) == 0 && runtime_cheat_action_slots(xp) == 0);

  runtime_cheats_start(nullptr, 0, kAllCheats);
  runtime_cheat_observe_slot(0);
  runtime_cheat_action(level);
  CHECK(runtime_cheat_action_slots(level) == 0 && !runtime_cheat_take_action_slot(level, 0));
  runtime_cheats_set_clock(nullptr);
}

// The local co-op group of tools\test.ps1: the slot model, the effective Online setting and the action rounds.
void RunCoop() {
  TestLocalPlayerModel();
  TestEffectiveOnlineLocksRuntime();
  TestActionRoundModel();
  TestRuntimeRounds();
}

void TestSavedSettingsAndOnline(const fs::path& temp) {
  const fs::path file = temp / "alienation.ini";
  SetEnv("ALN_ONLINE", nullptr);

  WriteFile(file, AllOnFile(false));
  std::array<int, ALN_CHEAT_COUNT> values = SavedOf(file);
  for (const CheatInfo& info : kCheats) {
    CHECK(values[Index(info.cheat)] == (Persisted(info.cheat) ? info.choices.back().value : OffValue(info.cheat)));
  }

  WriteFile(file, AllOnFile(true));
  values = SavedOf(file);
  for (const CheatInfo& info : kCheats) {
    CHECK(values[Index(info.cheat)] == OffValue(info.cheat));
  }

  WriteFile(file, AllOnFile(false));
  SetEnv("ALN_ONLINE", "1");
  values = SavedOf(file);
  for (const CheatInfo& info : kCheats) {
    CHECK(values[Index(info.cheat)] == OffValue(info.cheat));
  }
  {
    const aln::LauncherSettings settings(file);
    CHECK(aln::OnlinePlayRequested(settings));
  }

  WriteFile(file, AllOnFile(true));
  SetEnv("ALN_ONLINE", "0");
  values = SavedOf(file);
  CHECK(values[Index(Cheat::DamageMultiplier)] == 100);
  SetEnv("ALN_ONLINE", nullptr);

  WriteFile(file, "cheat_infinite_health = maybe\ncheat_experience_multiplier = 3\ncheat_movement_speed = 10\n"
                  "cheat_no_reload = 1\ncheat_infinite_grenades = 1\ncheat_fire_rate = 6\n");
  values = SavedOf(file);
  CHECK(values[Index(Cheat::InfiniteHealth)] == 0);
  CHECK(values[Index(Cheat::DamageMultiplier)] == 1);
  CHECK(values[Index(Cheat::MovementSpeed)] == 1);
  // The removed saved Experience Multiplier line is ignored, whatever its value.
  WriteFile(file, "cheat_experience_multiplier = 100\ncheat_damage_multiplier = 4\n");
  values = SavedOf(file);
  CHECK(values[Index(Cheat::DamageMultiplier)] == 4);
  for (const CheatInfo& info : kCheats) {
    if (info.cheat != Cheat::DamageMultiplier) CHECK(values[Index(info.cheat)] == OffValue(info.cheat));
  }
  {
    aln::LauncherSettings legacy(file);
    CHECK(legacy.Get("cheat_damage_multiplier", "1") == "4");
  }
  CHECK(values[Index(Cheat::InfiniteAmmo)] == 0);
  WriteFile(file, "cheat_movement_speed = 6\n");
  CHECK(SavedOf(file)[Index(Cheat::MovementSpeed)] == 1);

  WriteFile(file, "");
  values = SavedOf(file);
  for (const CheatInfo& info : kCheats) {
    CHECK(values[Index(info.cheat)] == OffValue(info.cheat));
  }
  aln_saved_cheats(file.string().c_str(), nullptr, 0);
}

// ALN-NOCLIP: the launcher's No Clip choice reaches the game started by Play (same process, or the separate game
// process through its arguments), is never written, and is Off again in a new program start.
void TestSessionCheatHandoff(const fs::path& temp) {
  using aln::ApplySessionCheatArgument, aln::ClearSessionCheats, aln::SessionCheatArguments, aln::SessionCheatValue,
      aln::SetSessionCheatValue;
  const fs::path file = temp / "handoff.ini";
  SetEnv("ALN_ONLINE", nullptr);
  WriteFile(file, "cheat_movement_speed = 2\n");
  const std::string before = ReadFile(file);
  ClearSessionCheats();
  CHECK(SessionCheatValue(Cheat::NoClip) == 0 && SavedOf(file)[Index(Cheat::NoClip)] == 0);
  {
    const aln::LauncherSettings settings(file);
    CHECK(SessionCheatArguments(settings).empty());
  }
  SetSessionCheatValue(Cheat::NoClip, 1);
  SetSessionCheatValue(Cheat::InfiniteHealth, 1);
  CHECK(SessionCheatValue(Cheat::NoClip) == 1 && SessionCheatValue(Cheat::InfiniteHealth) == 0);
  std::array<int, ALN_CHEAT_COUNT> values = SavedOf(file);
  CHECK(values[Index(Cheat::NoClip)] == 1 && values[Index(Cheat::MovementSpeed)] == 2);
  {
    aln::LauncherSettings settings(file);
    const std::vector<std::string> arguments = SessionCheatArguments(settings);
    CHECK(arguments.size() == 1 && arguments[0] == std::string(kSessionCheatArgument) + Info(Cheat::NoClip).key);
    CHECK(settings.Save());
  }
  CHECK(ReadFile(file).find(Info(Cheat::NoClip).key) == std::string::npos);
  runtime_cheats_set_online(0);
  runtime_cheats_start(values.data(), values.size(), kAll);
  CHECK(runtime_cheat_value(int(Cheat::NoClip)) == 1);

  // Online Play from the settings or ALN_ONLINE: nothing reaches the game.
  WriteFile(file, "online_enabled = 1\n");
  {
    const aln::LauncherSettings settings(file);
    CHECK(SessionCheatArguments(settings).empty() && SavedOf(file)[Index(Cheat::NoClip)] == 0);
  }
  WriteFile(file, before);
  SetEnv("ALN_ONLINE", "1");
  CHECK(SavedOf(file)[Index(Cheat::NoClip)] == 0);
  {
    const aln::LauncherSettings settings(file);
    CHECK(SessionCheatArguments(settings).empty());
  }
  SetEnv("ALN_ONLINE", nullptr);

  // A new program start: nothing chosen, Off; the game process takes the launcher's argument only.
  ClearSessionCheats();
  CHECK(SavedOf(file)[Index(Cheat::NoClip)] == 0);
  CHECK(!ApplySessionCheatArgument("--aln-session-cheat=cheat_movement_speed"));
  CHECK(!ApplySessionCheatArgument("--aln-session-cheat="));
  CHECK(!ApplySessionCheatArgument("--aln-session-cheats=cheat_no_clip"));
  CHECK(SessionCheatValue(Cheat::NoClip) == 0);
  aln_session_cheat_argument(nullptr);
  aln_session_cheat_argument((std::string(kSessionCheatArgument) + Info(Cheat::NoClip).key).c_str());
  CHECK(SessionCheatValue(Cheat::NoClip) == 1 && SavedOf(file)[Index(Cheat::NoClip)] == 1);
  CHECK(std::string(kSessionCheatArgument) == ALN_SESSION_CHEAT_ARGUMENT);

  // A stale argument of this process is never forwarded; the launcher adds the current choice itself.
  const std::vector<std::string> forwarded = aln::GameProcessArguments(
      {"--app0", "x", std::string(kSessionCheatArgument) + Info(Cheat::NoClip).key}, "");
  for (const std::string& argument : forwarded) CHECK(argument.rfind(kSessionCheatArgument, 0) != 0);
  CHECK(std::find(forwarded.begin(), forwarded.end(), "--app0") != forwarded.end());
  ClearSessionCheats();
  CHECK(ReadFile(file) == before);
}

void TestSessionNeverWrites(const fs::path& temp) {
  const fs::path file = temp / "session.ini";
  SetEnv("ALN_ONLINE", nullptr);
  WriteFile(file, "cheat_movement_speed = 2\n");
  const std::string before = ReadFile(file);
  std::array<int, ALN_CHEAT_COUNT> values = SavedOf(file);
  runtime_cheats_set_online(0);
  runtime_cheats_start(values.data(), values.size(), kAll);
  for (const CheatInfo& info : kCheats) {
    runtime_cheat_change(int(info.cheat), 0);
    runtime_cheat_change(int(info.cheat), 1);
  }
  CHECK(ReadFile(file) == before);
  values = SavedOf(file);
  CHECK(values[Index(Cheat::MovementSpeed)] == 2);
  runtime_cheats_start(values.data(), values.size(), kAll);
  CHECK(runtime_cheat_value(int(Cheat::MovementSpeed)) == 2);
  CHECK(runtime_cheat_value(int(Cheat::FastCooldowns)) == 0);

  // ALN-NOCLIP: turned On for the session, never written, Off again after a restart even with a hand-edited line.
  CHECK(runtime_cheat_change(int(Cheat::NoClip), 0) == 1 && runtime_cheat_value(int(Cheat::NoClip)) == 1);
  CHECK(ReadFile(file) == before);
  WriteFile(file, "cheat_no_clip = 1\ncheat_movement_speed = 2\n");
  values = SavedOf(file);
  CHECK(values[Index(Cheat::NoClip)] == 0);
  runtime_cheats_start(values.data(), values.size(), kAll);
  CHECK(runtime_cheat_value(int(Cheat::NoClip)) == 0 && runtime_cheat_value(int(Cheat::MovementSpeed)) == 2);
}

void TestLauncherOnlineClearsSaved(const fs::path& temp) {
  const fs::path file = temp / "launcher.ini";
  SetEnv("ALN_ONLINE", nullptr);
  WriteFile(file, AllOnFile(true));
  aln::LauncherSettings settings(file);
  CHECK(aln::OnlinePlayRequested(settings));
  CHECK(aln::TurnCheatsOff(settings));
  for (const CheatInfo& info : kCheats) {
    if (Persisted(info.cheat)) CHECK(settings.Get(info.key, "?") == OffSaved(info.cheat));
  }
  CHECK(!aln::TurnCheatsOff(settings));
  CHECK(settings.Save());
  const aln::LauncherSettings reread(file);
  for (const CheatInfo& info : kCheats) {
    if (Persisted(info.cheat)) CHECK(reread.Get(info.key, "?") == OffSaved(info.cheat));
  }
  CHECK(SavedOf(file)[Index(Cheat::NoClip)] == 0);

  WriteFile(file, AllOnFile(false));
  SetEnv("ALN_ONLINE", "yes");
  aln::LauncherSettings by_environment(file);
  CHECK(aln::OnlinePlayRequested(by_environment));
  CHECK(aln::TurnCheatsOff(by_environment));
  SetEnv("ALN_ONLINE", nullptr);

  aln::LauncherSettings reset(file);
  reset.ResetToDefaults();
  for (const CheatInfo& info : kCheats) {
    if (Persisted(info.cheat)) CHECK(reset.Get(info.key, "?") == OffSaved(info.cheat));
  }

  aln::net::OnlineConfig config;
  SetEnv("ALN_ONLINE", "1");
  aln::net::apply_environment(config);
  CHECK(config.enabled);
  SetEnv("ALN_ONLINE", nullptr);
}

void TestHotkey() {
  const AlnKeyInfo& key = aln_key_actions[ALN_KEY_HOTKEY_CHEATS];
  CHECK(std::string(key.ini_key) == "hotkey_cheats_menu");
  CHECK(std::string(key.label) == "Cheats menu");
  CHECK(key.default_scancode == SDL_SCANCODE_F10);
  CHECK(ALN_KEY_FIRST_HOTKEY == ALN_KEY_HOTKEY_CHEATS && ALN_KEY_HOTKEY_CHEATS < ALN_KEY_HOTKEY_WINDOW_MODE);
  CHECK(aln_key_actions[ALN_KEY_HOTKEY_WINDOW_MODE].default_scancode == SDL_SCANCODE_F11);
  AlnKeyMap map;
  aln_keys_defaults(&map);
  CHECK(map.scancode[ALN_KEY_HOTKEY_CHEATS] == SDL_SCANCODE_F10);
  CHECK(aln_keys_apply(&map, "hotkey_cheats_menu", "f9"));
  CHECK(map.scancode[ALN_KEY_HOTKEY_CHEATS] == SDL_SCANCODE_F9);
  CHECK(!aln_keys_apply(&map, "hotkey_cheats_menu", "escape"));
  CHECK(map.scancode[ALN_KEY_HOTKEY_CHEATS] == SDL_SCANCODE_F9);
  bool managed = false;
  for (const aln::ManagedSetting& setting : aln::ManagedSettings()) {
    managed = managed || (setting.key == "hotkey_cheats_menu" && setting.default_value == "f10");
  }
  CHECK(managed);
}

// The F10 list's scrolling with uniform rows, as the overlay lays them out: content space, the view [scroll, scroll+view].
struct ListGeometry {
  int rows;
  float row_height, spacing, view;
  float Body() const { return MenuBodyHeight(size_t(rows), row_height, spacing); }
  float MaxScroll() const { return Body() > view ? Body() - view : 0.0f; }
  float Top(int row) const { return float(row) * (row_height + spacing); }
  float Bottom(int row) const { return Top(row) + row_height; }
  bool Shown(int row, float scroll) const { return Top(row) >= scroll && Bottom(row) <= scroll + view; }
  // One overlay frame: the rows are drawn at the current scroll, then the list says which scroll to keep.
  float Frame(MenuList& list, float scroll) const {
    const int row = list.selected;
    return list.Resolve(scroll, MaxScroll(), Top(row) - scroll, Bottom(row) - scroll, 0.0f, view);
  }
};

void TestMenuScrolling() {
  // A short window: the rows do not fit and the list scrolls.
  const int last = int(kMenuRowCount) - 1;
  const ListGeometry short_view{int(kMenuRowCount), 30.0f, 4.0f, 100.0f};
  CHECK(MenuNeedsScrollbar(short_view.Body(), short_view.view));
  CHECK(short_view.MaxScroll() == short_view.Body() - 100.0f);

  MenuList list;
  list.selected = 5;
  list.Open();
  float scroll = short_view.Frame(list, 60.0f);
  CHECK(list.selected == 0 && scroll == 0.0f && !list.reveal);

  bool always_shown = true;
  for (int step = 1; step < short_view.rows; ++step) {
    list.Step(1, short_view.rows);
    scroll = short_view.Frame(list, scroll);
    always_shown = always_shown && list.selected == step && short_view.Shown(step, scroll);
  }
  CHECK(always_shown && list.selected == last && scroll == short_view.MaxScroll());
  list.Step(1, short_view.rows); // no wrap past the last row
  CHECK(list.selected == last && short_view.Frame(list, scroll) == short_view.MaxScroll());
  for (int step = last - 1; step >= 0; --step) {
    list.Step(-1, short_view.rows);
    scroll = short_view.Frame(list, scroll);
    always_shown = always_shown && list.selected == step && short_view.Shown(step, scroll);
  }
  CHECK(always_shown && list.selected == 0 && scroll == 0.0f);
  list.Step(-1, short_view.rows);
  CHECK(list.selected == 0 && short_view.Frame(list, scroll) == 0.0f);

  // The mouse wheel and the scrollbar keep their scroll; a click selects without moving the view.
  CHECK(short_view.Frame(list, 80.0f) == 80.0f && short_view.Frame(list, 80.0f) == 80.0f);
  CHECK(short_view.Frame(list, -5.0f) == 0.0f && short_view.Frame(list, 999.0f) == short_view.MaxScroll());
  list.Click(4, short_view.rows);
  CHECK(list.selected == 4 && short_view.Frame(list, 80.0f) == 80.0f);
  list.Click(99, short_view.rows);
  CHECK(list.selected == last);
  list.Clamp(3);
  CHECK(list.selected == 2);

  // A 1080p window shows every row without a scrollbar.
  const ListGeometry tall{int(kMenuRowCount), 30.0f, 4.0f, 900.0f};
  CHECK(!MenuNeedsScrollbar(tall.Body(), tall.view) && tall.MaxScroll() == 0.0f);
}

void TestMenuModel() {
  CHECK(MenuKeyPress(false, false, false, false) == MenuKeyAction::Open);
  CHECK(MenuKeyPress(false, false, true, false) == MenuKeyAction::Close);
  CHECK(MenuKeyPress(false, false, true, true) == MenuKeyAction::Close);
  CHECK(MenuKeyPress(true, false, false, false) == MenuKeyAction::None);
  CHECK(MenuKeyPress(true, true, false, false) == MenuKeyAction::None);
  CHECK(MenuKeyPress(false, false, false, true) == MenuKeyAction::None);
  CHECK(MenuKeyPress(false, true, false, false) == MenuKeyAction::OnlineHint);
  CHECK(MenuKeyPress(false, true, false, true) == MenuKeyAction::OnlineHint);

  // The Options key's own rule, with the open Cheats menu as `busy`.
  CHECK(aln::menu::TogglePress(false, false, true) == aln::menu::ToggleAction::None);
  CHECK(aln::menu::TogglePress(false, true, true) == aln::menu::ToggleAction::Close);

  CloseGate gate;
  CHECK(!gate.Step(false, 0.0));
  gate.Request();
  CHECK(!gate.Step(true, 1.0));
  CHECK(!gate.Step(true, 1.5));
  CHECK(gate.Step(false, 1.6));
  CloseGate stuck;
  stuck.Request();
  CHECK(!stuck.Step(true, 5.0));
  CHECK(stuck.Step(true, 5.0 + kReleaseTimeoutSeconds));

  CHECK(std::string(kMenuTitle) == "CHEATS");
  CHECK(CloseHint("F10") == "F10 Close");
  CHECK(std::string(kMenuNote) == "Not saved to the launcher");
  CHECK(kMenuRowCount == kCheatCount + kActionCount);
  constexpr const char* row_labels[] = {"Infinite Health", "Infinite Ammo", "Infinite Rush", "Fast Cooldowns",
                                        "Add 10 Ability Points", "Level Up (+1 Level)", "Add XP Multiplier (+1x)",
                                        "Damage Multiplier", "Movement Speed", "No Clip", "Stealth Mode"};
  CHECK(std::size(row_labels) == kMenuRowCount);
  for (size_t i = 0; i < kMenuRowCount; ++i) {
    CHECK(std::string(kMenuRows[i].label) == row_labels[i]);
    CHECK((kMenuRows[i].kind == RowKind::Action) == (i >= 4 && i <= 6));
  }
  CHECK(kMenuRows[4].action == Action::AddAbilityPoints && kMenuRows[5].action == Action::LevelUp &&
        kMenuRows[6].action == Action::AddXpMultiplier);
  // Each cheat row keeps its own cheat; only the in-game order differs from kCheats, which the launcher keeps.
  constexpr Cheat row_cheats[] = {Cheat::InfiniteHealth, Cheat::InfiniteAmmo, Cheat::InfiniteRush, Cheat::FastCooldowns,
                                  Cheat::DamageMultiplier, Cheat::MovementSpeed, Cheat::NoClip, Cheat::Stealth};
  for (size_t i = 0, c = 0; i < kMenuRowCount; ++i) {
    if (kMenuRows[i].kind != RowKind::Cheat) continue;
    CHECK(kMenuRows[i].cheat == row_cheats[c] && std::string(kMenuRows[i].label) == Info(row_cheats[c]).label);
    ++c;
  }
  CHECK(kCheats[4].cheat == Cheat::MovementSpeed && kCheats[5].cheat == Cheat::DamageMultiplier);
  CHECK(std::string(ActionView(Action::AddXpMultiplier, false, kAll).state) == "Add");
  CHECK(ActionView(Action::AddXpMultiplier, true, kAll).state == nullptr);
  CHECK(std::string(ActionView(Action::AddXpMultiplier, false, kAllCheats).state) == "Unavailable");
  CHECK(kMenuRows[6].kind == RowKind::Action && std::string(kMenuRows[6].label) == "Add XP Multiplier (+1x)");
  const RowText add = ActionView(Action::AddAbilityPoints, false, kAll);
  CHECK(std::string(add.state) == "Add" && add.lit);
  CHECK(std::string(ActionView(Action::LevelUp, false, kAllCheats).state) == "Unavailable");
  CHECK(ActionView(Action::LevelUp, true, kAll).state == nullptr);
  CHECK(!ActionUsable(Action::LevelUp, true, kAll) && ActionUsable(Action::LevelUp, false, kAll));

  CHECK(RowUsable(Cheat::MovementSpeed, false, kAll));
  CHECK(!RowUsable(Cheat::MovementSpeed, true, kAll));
  CHECK(!RowUsable(Cheat::MovementSpeed, false, Bit(Cheat::InfiniteAmmo)));
  CHECK(std::string(UnusableRowState(false)) == "Unavailable" && UnusableRowState(true) == nullptr);
  const RowText on = RowView(Cheat::InfiniteAmmo, 1, false, kAll);
  CHECK(std::string(on.state) == "On" && on.lit);
  const RowText off = RowView(Cheat::InfiniteAmmo, 0, false, kAll);
  CHECK(std::string(off.state) == "Off" && !off.lit);
  const RowText multiplied = RowView(Cheat::MovementSpeed, 4, false, kAll);
  CHECK(std::string(multiplied.state) == "4x" && multiplied.lit);
  const RowText normal = RowView(Cheat::DamageMultiplier, 1, false, kAll);
  CHECK(std::string(normal.state) == "Off" && !normal.lit);
  const RowText unavailable = RowView(Cheat::MovementSpeed, 6, false, 0);
  CHECK(std::string(unavailable.state) == "Unavailable" && !unavailable.lit);
  const RowText locked = RowView(Cheat::MovementSpeed, 6, true, kAll);
  CHECK(locked.state == nullptr && !locked.lit);
  const RowText no_clip = RowView(Cheat::NoClip, 1, false, kAll);
  CHECK(std::string(no_clip.state) == "On" && no_clip.lit);
  CHECK(std::string(RowView(Cheat::NoClip, 1, false, kAll & ~Bit(Cheat::NoClip)).state) == "Unavailable");
  CHECK(RowView(Cheat::NoClip, 1, true, kAll).state == nullptr);

  // The panel follows the display's content scale a step down (0.75x), never under 1.25x, and shrinks to 45% of the
  // screen's width but not below 1x.
  CHECK(MenuScale(1.0f, 1920, 18) == kMenuMinScale);
  CHECK(MenuScale(0.5f, 1920, 18) == kMenuMinScale);
  CHECK(MenuScale(2.0f, 1920, 18) == 1.5f);
  CHECK(MenuScale(3.0f, 3840, 18) == 2.25f);
  CHECK(MenuScale(5.0f, 3840, 18) == kMenuMaxScale * kMenuScaleStep);
  CHECK(MenuScale(2.25f, 800, 18) == 1.0f);
  CHECK(MenuScale(2.25f, 1000, 18) < 2.25f * kMenuScaleStep && MenuScale(2.25f, 1000, 18) > 1.0f);
  for (const float display : {1.0f, 1.5f, 2.25f, 3.0f}) {
    for (const float width : {1280.0f, 1920.0f, 2560.0f, 3840.0f}) {
      const float em = 18.0f * width / 1920.0f;
      CHECK(kMenuWidthEm * em * MenuScale(display, width, em) <= kMenuMaxWidthShare * width + 0.01f);
    }
  }
  CHECK(MenuBodyHeight(8, 20.0f, 4.0f) == 8.0f * 20.0f + 7.0f * 4.0f);
  CHECK(MenuBodyHeight(0, 20.0f, 4.0f) == 0.0f);
  CHECK(!MenuNeedsScrollbar(51.0f, 50.0f) && MenuNeedsScrollbar(51.5f, 50.0f));
  CHECK(MenuScrollToShowRow(100.0f, 120.0f, 80.0f, 200.0f) == 0.0f);
  CHECK(MenuScrollToShowRow(60.0f, 90.0f, 80.0f, 200.0f) == -20.0f);
  CHECK(MenuScrollToShowRow(190.0f, 220.0f, 80.0f, 200.0f) == 20.0f);
  TestMenuScrolling();

  // The overlay draws the F10 panel from this model.
  const std::string overlay = ReadSource("gpu/shim/aln_overlay.cpp");
  CHECK(overlay.find("aln::cheats::MenuScale(") != std::string::npos);
  CHECK(overlay.find("cheat_list.Resolve(") != std::string::npos);
  CHECK(overlay.find("aln::cheats::CloseHint(") != std::string::npos);
  // No Clip shows only as its F10 row: no marker while playing; the FPS counter stays.
  CHECK(overlay.find("NoClipIndicator") == std::string::npos && overlay.find("NO CLIP ON") == std::string::npos);
  CHECK(ReadSource("src/aln_cheat_menu.h").find("NO CLIP ON") == std::string::npos);
  CHECK(overlay.find("        FpsCounter();") != std::string::npos);
  // The launcher's Cheats page draws every cheat, No Clip included, through DrawCheatRows (aln-launcher-ui-tests
  // draws that function); the loader takes a session-only cheat only in the launcher's game process.
  const std::string launcher = ReadSource("launcher/launcher.cpp");
  CHECK(launcher.find("DrawCheatRows(ui, supported);") != std::string::npos);
  CHECK(launcher.find("SessionCheatArguments(settings)") != std::string::npos);
  const std::string loader = ReadSource("src/loader.c");
  CHECK(loader.find("for (int i = 0; game_child && i < session_cheat_count; ++i) aln_session_cheat_argument(") !=
        std::string::npos);
}

void TestOptionsPage() {
  using AlnOptions::Page;
  const AlnOptions::PageList offline = AlnOptions::VisiblePages(false);
  const AlnOptions::PageList online = AlnOptions::VisiblePages(true);
  CHECK(AlnOptions::PageIndex(offline, Page::Cheats) >= 0);
  CHECK(AlnOptions::PageIndex(online, Page::Cheats) < 0);
  CHECK(online.count + 1 == offline.count);
  CHECK(AlnOptions::RecoverPage(online, Page::Cheats) == AlnOptions::PageIndex(online, Page::Controls));
  CHECK(std::string(AlnOptions::PageName(Page::Cheats)) == "Cheats");
  CHECK(std::string(AlnOptions::PageNote(Page::Cheats)) == "Session only: nothing here is saved to the launcher.");

  CHECK(std::size(aln::kPageOrder) == 11);
  bool cheats_page = false;
  for (const aln::PageId page : aln::kPageOrder) {
    cheats_page = cheats_page || page == aln::PageId::kCheats;
  }
  CHECK(cheats_page && std::string(aln::PageName(aln::PageId::kCheats)) == "Cheats");
}

void TestVerifiedHooks() {
  for (const char* build : kBuilds) {
    CHECK(SupportedCheats(build) == kAll);
    CHECK(runtime_cheats_supported_for(build) == kAll);
    CHECK(RowUsable(Cheat::Stealth, false, SupportedCheats(build)));
  }
  CHECK(runtime_cheats_supported_for(nullptr) == 0);
  CHECK(runtime_cheats_supported_for("") == 0);
  CHECK(runtime_cheats_supported_for("CUSA99999-9.99") == 0);
  CHECK(std::size(kSupportedBuilds) == std::size(kBuilds));
  // Declared support is not enough: until the hooks go in, the runtime keeps every cheat Off.
  const std::array<int, kCheatCount> on = AllOnValues();
  runtime_cheats_set_online(0);
  runtime_cheats_start(on.data(), on.size(), 0);
  for (const CheatInfo& info : kCheats) {
    CHECK(runtime_cheat_value(int(info.cheat)) == OffValue(info.cheat));
    CHECK(std::string(RowView(info.cheat, runtime_cheat_value(int(info.cheat)), false, runtime_cheats_supported())
                          .state) == "Unavailable");
  }
  const unsigned partial = Bit(Cheat::InfiniteHealth) | Bit(Cheat::MovementSpeed);
  runtime_cheats_set_supported(partial);
  for (const CheatInfo& info : kCheats) {
    const bool hooked = (partial & Bit(info.cheat)) != 0;
    const RowText row = RowView(info.cheat, runtime_cheat_value(int(info.cheat)), false, runtime_cheats_supported());
    CHECK(runtime_cheat_value(int(info.cheat)) == (hooked ? info.choices.back().value : OffValue(info.cheat)));
    CHECK((std::string(row.state) == "Unavailable") == !hooked && row.lit == hooked);
  }
  runtime_cheats_set_online(1);
  for (const CheatInfo& info : kCheats) {
    CHECK(runtime_cheat_value(int(info.cheat)) == OffValue(info.cheat));
  }
  runtime_cheats_set_online(0);
}

// One press is one request the game hook takes once; nothing stays pending across a start, a menu close or Online Play.
void TestActions() {
  constexpr const char* labels[] = {"Add 10 Ability Points", "Level Up (+1 Level)", "Add XP Multiplier (+1x)"};
  for (size_t i = 0; i < kActionCount; ++i) {
    CHECK(Index(kActions[i].action) == i && std::string(kActions[i].label) == labels[i]);
    CHECK(std::string(kActions[i].verb) == "Add" && kActions[i].after == Cheat::FastCooldowns);
    CHECK((Bit(kActions[i].action) & kAllCheats) == 0);
  }
  CHECK(kAbilityPointsAdded == 10);
  CHECK(std::string(kActions[2].label) == "Add XP Multiplier (+1x)" && kActions[2].action == Action::AddXpMultiplier);

  ActionRequests requests;
  CHECK(!requests.Take(Action::LevelUp));
  requests.Request(Action::LevelUp);
  requests.Request(Action::LevelUp);
  CHECK(requests.Pending(Action::LevelUp) && !requests.Pending(Action::AddAbilityPoints));
  CHECK(requests.Take(Action::LevelUp) && requests.Take(Action::LevelUp) && !requests.Take(Action::LevelUp));
  requests.Request(Action::AddAbilityPoints);
  requests.Clear();
  CHECK(!requests.Take(Action::AddAbilityPoints));

  const int add = int(Action::AddAbilityPoints), level = int(Action::LevelUp);
  runtime_cheats_set_online(0);
  runtime_cheats_start(nullptr, 0, kAll);
  CHECK(runtime_cheat_action_usable(add) && runtime_cheat_action_usable(level));
  CHECK(!runtime_cheat_take_action(add));
  runtime_cheat_action(add);
  CHECK(runtime_cheat_action_pending(add) && !runtime_cheat_action_pending(level));
  runtime_cheat_action(add);
  CHECK(runtime_cheat_take_action(add) && runtime_cheat_take_action(add) && !runtime_cheat_take_action(add));
  runtime_cheat_action(level);
  runtime_cheat_clear_actions();
  CHECK(!runtime_cheat_take_action(level));
  runtime_cheat_action(level);
  runtime_cheats_start(nullptr, 0, kAll);
  CHECK(!runtime_cheat_take_action(level));
  CHECK(!runtime_cheat_action_usable(-1) && !runtime_cheat_action_usable(int(kActionCount)));
  runtime_cheat_action(int(kActionCount));

  runtime_cheats_start(nullptr, 0, kAllCheats);
  runtime_cheat_action(add);
  CHECK(!runtime_cheat_action_usable(add) && !runtime_cheat_take_action(add));

  runtime_cheats_start(nullptr, 0, kAll);
  runtime_cheat_action(add);
  runtime_cheats_set_online(1);
  CHECK(!runtime_cheat_action_usable(add) && !runtime_cheat_take_action(add));
  runtime_cheat_action(level);
  runtime_cheats_set_online(0);
  CHECK(!runtime_cheat_take_action(level) && !runtime_cheat_take_action(add));

  // The launcher never saves an action.
  for (const aln::ManagedSetting& setting : aln::ManagedSettings()) {
    CHECK(std::string(setting.key).find("ability_points") == std::string::npos);
    CHECK(std::string(setting.key).find("level_up") == std::string::npos);
  }
}

// The cheat keys are spelled only in aln_cheats.h: the launcher, the menus and the runtime use that list.
void TestSingleDefinition() {
  const fs::path root = ALN_SOURCE_DIR;
  std::error_code ec;
  for (const char* folder : {"src", "launcher", "gpu/shim"}) {
    for (fs::recursive_directory_iterator it(root / folder, ec), end; it != end; it.increment(ec)) {
      const fs::path& path = it->path();
      const std::string ext = path.extension().string();
      if (ext != ".c" && ext != ".cpp" && ext != ".h" && ext != ".inc") {
        continue;
      }
      if (path.filename() == "aln_cheats.h") {
        continue;
      }
      const std::string text = ReadFile(path);
      for (const CheatInfo& info : kCheats) {
        if (text.find(std::string("\"") + info.key + "\"") != std::string::npos) {
          std::printf("  %s spells %s\n", path.string().c_str(), info.key);
          CHECK(false);
        }
      }
    }
  }
}

} // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc > 1 && std::string(argv[1]) == "--coop") {
    RunCoop();
    std::printf("local co-op: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
  }
  const TestTempDir fixture("aln-cheats");
  const auto& temp = fixture.path;
  TestCanonicalList();
  TestChoicesAndDefaults();
  TestSavedParsing();
  TestChangeOrder();
  TestSession();
  TestRuntimeSession();
  TestOnlineLock();
  RunCoop();
  TestSavedSettingsAndOnline(temp);
  TestSessionNeverWrites(temp);
  TestSessionCheatHandoff(temp);
  TestLauncherOnlineClearsSaved(temp);
  TestHotkey();
  TestMenuModel();
  TestOptionsPage();
  TestVerifiedHooks();
  TestActions();
  TestSingleDefinition();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
