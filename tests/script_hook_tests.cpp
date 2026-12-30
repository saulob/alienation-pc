// Cheat hooks in the Stated bytecode: site verification on synthetic and (when prepared) real bytecode, trap
// placement, the trap handler on a synthetic interpreter state, the interpreter table stub. No game is run.
// Run: aln-script-hook-tests

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <zlib.h>

#ifdef _WIN32
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#endif

#include "aln_cheats.h"
#include "aln_move_speed.h"
#include "aln_noclip.h"
#include "exit_game_script.h"
#include "game_build_run.h"
#include "guest_hook.h"
#include "runtime_cheats.h"
#include "runtime_hosting.h"
#include "runtime_invasion.h"
#include "script_hook.h"
#include "aim_player.h"
#include "unx/cheat_listener.h"

using aln::cheats::Cheat;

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

constexpr unsigned kHealth = aln::cheats::Bit(Cheat::InfiniteHealth);
constexpr unsigned kXp = aln::cheats::Bit(aln::cheats::Action::AddXpMultiplier);
constexpr unsigned kRush = aln::cheats::Bit(Cheat::InfiniteRush);
constexpr unsigned kAmmo = aln::cheats::Bit(Cheat::InfiniteAmmo);
constexpr unsigned kMove = aln::cheats::Bit(Cheat::MovementSpeed);
constexpr unsigned kCooldowns = aln::cheats::Bit(Cheat::FastCooldowns);
constexpr unsigned kAddPoints = aln::cheats::Bit(aln::cheats::Action::AddAbilityPoints);
constexpr unsigned kLevelUp = aln::cheats::Bit(aln::cheats::Action::LevelUp);
constexpr unsigned kDamage = aln::cheats::Bit(Cheat::DamageMultiplier);
constexpr unsigned kScriptCheats = kHealth | kXp | kRush | kAmmo | kMove | kCooldowns | kAddPoints | kLevelUp | kDamage;
constexpr unsigned kNoClip = aln::cheats::Bit(Cheat::NoClip);
constexpr unsigned kStealth = aln::cheats::Bit(Cheat::Stealth);
// The real build tables also carry No Clip, whose synthetic sites live in their own fixture.
constexpr unsigned kRealCheats = kScriptCheats | kNoClip | kStealth;

constexpr uint32_t kStateMachine = 0x4d8a5b4cu, kHealthComponent = 0x6314b388u, kHitpoints = 0x8f3258f9u,
                   kRushTimer = 0x1e310d11u, kPlayerHash = 0x9126a399u, kName = 0x04e632adu,
                   kCurrentCharges = 0xd52def91u, kOwner = 0x00d206deu, kCharges = 0x15e7b4e5u,
                   kCurrentAmmo = 0x79802f52u, kAbilityState = 0x8c8a842bu, kChargePhase = 0x0c0b6f50u,
                   kChargingHash = 0xc4a20001u, kBulletsPerCharge = 0x91656802u, kReplenishRate = 0xb47374c2u,
                   kReloadPhase = 0xc5ed1f72u, kLocalPlayer = 0x66a45c0fu, kArmor = 0xbe6dbdf4u,
                   kUpgradeLevel = 0xe0b744b0u, kActivePoints = 0x822f07ecu, kPassivePoints = 0x65127afbu,
                   kPlayerData = 0xa894e9a4u, kStats = 0xf5086742u, kCumulativeXp = 0x1a1232b0u;
constexpr uint32_t kPlayerIdx = 0x3e8d78ddu;
constexpr uint32_t kMoney = 0xd80e3428u, kPocketMultiplier = 0x2cdfb381u, kPocketMax = 0xdcd16402u,
                   kPocketIsMax = 0xbcab3081u, kUsePocket = 0x8ec68b15u;
constexpr uint64_t kTrue = 0x0400000000000001ull, kFalse = 0x0400000000000000ull;
constexpr uint32_t kTag = 0x39f744e4u, kFrom = 0xba6db29cu, kMinHitpoints = 0xfae020e2u, kAlienHash = 0xa1e40001u,
                   kInvisible = 0x5651b35fu;
constexpr uint64_t kTable = 0x2400000000000000ull, kString = 0x1c00000000000000ull, kInt = 0x0600000000000000ull,
                   kFloat = 0x0a00000000000000ull;

uint64_t F(float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, 4);
  return kFloat | bits;
}

uint64_t I(int32_t value) { return kInt | uint32_t(value); }

// A VM heap string as the game's loader builds one (type 0x1c): the name hash at +0x14, the text at +0x20.
uint64_t HeapString(const std::string& text, uint32_t hash) {
  static std::deque<std::vector<uint8_t>> strings;
  std::vector<uint8_t>& bytes = strings.emplace_back(0x20 + text.size() + 1, 0);
  std::memcpy(bytes.data() + 0x14, &hash, 4);
  std::memcpy(bytes.data() + 0x20, text.c_str(), text.size() + 1);
  return kString | reinterpret_cast<uint64_t>(bytes.data());
}

// The constant or machine name `id`; one object per id, as the VM's constant table holds.
uint64_t S(uint32_t id) {
  static std::map<uint32_t, uint64_t> names;
  const auto [it, added] = names.try_emplace(id, 0);
  if (added) it->second = HeapString("name_" + std::to_string(id), id);
  return it->second;
}

float AsFloat(uint64_t value) {
  float f;
  const uint32_t bits = uint32_t(value);
  std::memcpy(&f, &bits, 4);
  return f;
}

// One instruction per site kind, each inside a window that occurs once; the handler does not read the code.
const std::vector<uint8_t> kCode = {0x07, 0x01, 0x00, 0x00, 0x00, 0x19, 0x11, 0x0d, 0x31, 0x1e, 0x08, 0x01, 0x00, 0x14,
                                    0xf9, 0x58, 0x32, 0x8f, 0x00, 0x02, 0x08, 0x02, 0x00, 0x14, 0x91, 0xef, 0x2d, 0xd5,
                                    0x08, 0x03, 0x00, 0x14, 0x52, 0x2f, 0x80, 0x79, 0x1e, 0x0f, 0x01, 0x14, 0x91, 0xef,
                                    0x2d, 0xd5, 0x28, 0x0b, 0x03, 0x0d, 0x01, 0x14, 0x50, 0x6f, 0x0b, 0x0c, 0x0d, 0x03,
                                    0x0b, 0x05, 0x0f, 0x02, 0x00, 0x07, 0x0d, 0x04, 0x06, 0x09, 0x0f, 0x03,
                                    0x17, 0xea, 0xe2, 0xcf, 0xca, 0x0f, 0x04, 0x14, 0xf9, 0x58, 0x32, 0x8f, 0x1e};
constexpr uint32_t kRushSite = 5, kHealthSite = 13, kAbilitySite = 23, kMagazineSite = 31,
                   kLevelSite = 39, kMoveSite = 45, kPointsSite = 49, kGrenadeSite = 56, kTickSite = 60,
                   kMenuPointsSite = 64, kDamageSite = 75;

// The game's script loader walk over `code` with the production length table: where it meets native calls.
std::vector<uint32_t> LoaderCalls(const uint8_t* code, size_t size) {
  const uint8_t* lengths = script_loader_lengths();
  std::vector<uint32_t> calls;
  for (size_t pc = 0; pc < size; pc += code[pc] < 0x40 ? lengths[code[pc]] : 1)
    if (code[pc] == SCRIPT_LOADER_NATIVE_CALL) calls.push_back(uint32_t(pc));
  return calls;
}

// The loader's rewrite as the game does it: each call it meets becomes an intrinsic's opcode and two filler bytes.
void LoaderRewrite(uint8_t* code, size_t size, uint8_t intrinsic) {
  for (const uint32_t at : LoaderCalls(code, size)) {
    code[at] = intrinsic;
    code[at + 1] = code[at + 2] = 0x47;
  }
}

struct Fixture {
  std::vector<uint8_t> data;
  uint32_t code_base = 0;
  uint32_t code_size = 0;
};

void Put32(std::vector<uint8_t>& data, size_t at, uint32_t value) { std::memcpy(data.data() + at, &value, 4); }

Fixture MakeBytecode(std::vector<uint8_t> code, const char* player = "AN.Player.Player_Character") {
  const char* names[] = {"x",          player,          "bullets",   "fuel cells", "plasma",
                         "rockets",    "items",         "state_machine", "_health",  "hitpoints",
                         "rush_cooldown_timer", "name", "current_charges", "owner", "_charges", "current_ammo",
                         "state",      "charge_phase", "bullets_per_charge", "ammo_replenish_rate", "reload_phase",
                         "is_local_player", "player_idx", "_armor", "upgrade_level", "active_points", "passive_points",
                         "player_data", "stats", "cumulative_xp", "charging", "_money", "pocket_multiplier", "pocket_multiplier_max", "pocket_multiplier_is_max",
                         "use_pocket", "tag", "from",
                         "min_hitpoints", "wallhack", "wallhack_marker_pos", "player_toggle_wallhack", "pos",
                         "move_speed", "alive", "is_rushing", "in_vehicle", "is_climbing", "is_vaulting", "is_grabbed",
                         "is_ragdolling", "drop_pod_respawning", "teleporting_in", "hit", "hit_pos", "rigidbody", "transform"};
  const uint32_t hashes[] = {0x11111111u, kPlayerHash, 0x101u,  0x102u,          0x103u,
                             0x104u,      0x105u,      kStateMachine, kHealthComponent, kHitpoints,
                             kRushTimer,  kName,       kCurrentCharges, kOwner, kCharges, kCurrentAmmo,
                             kAbilityState, kChargePhase, kBulletsPerCharge, kReplenishRate, kReloadPhase,
                             kLocalPlayer, kPlayerIdx, kArmor, kUpgradeLevel, kActivePoints, kPassivePoints,
                             kPlayerData, kStats, kCumulativeXp, kChargingHash, kMoney, kPocketMultiplier, kPocketMax, kPocketIsMax,
                             kUsePocket, kTag, kFrom,
                             kMinHitpoints, 0xebbe661fu, 0x9c194c7du, 0x68711060u, 0x4cf50319u,
                             0x1e81309cu, 0xed0efa3bu, 0xcfca0096u, 0xcea366b1u, 0xfd0b21c8u, 0x4d7d5e2au, 0xc3b99de5u,
                             0xcadd8266u, 0x209af17du, 0x1fb5927au, 0x42355e4eu, 0x5caa101au, 0xe969be1eu, 0x40e9eadcu};
  constexpr size_t kNames = std::size(names);
  static_assert(std::size(hashes) == kNames);
  Fixture f;
  f.data.assign(0x80, 0);
  std::vector<uint32_t> offsets;
  for (const char* name : names) {
    offsets.push_back(uint32_t(f.data.size()));
    f.data.insert(f.data.end(), name, name + std::strlen(name) + 1);
  }
  const uint32_t table = uint32_t(f.data.size());
  f.data.resize(table + 8 * kNames);
  for (size_t i = 0; i < kNames; ++i) {
    Put32(f.data, table + 8 * i, hashes[i]);
    Put32(f.data, table + 8 * i + 4, offsets[i]);
  }
  f.code_base = uint32_t(f.data.size());
  for (int i = 0; i < 64; ++i) code.push_back(0x01);
  f.code_size = uint32_t(code.size());
  f.data.insert(f.data.end(), code.begin(), code.end());
  const uint32_t header[10] = {0x214e0403u, 0, 0, 0, 0, f.code_base, f.code_size, 7, table, uint32_t(kNames)};
  std::memcpy(f.data.data(), header, sizeof(header));
  return f;
}

std::string Hex(const std::vector<uint8_t>& code, size_t from, size_t to) {
  std::string out;
  char pair[3];
  for (size_t i = from; i < to; ++i) {
    std::snprintf(pair, sizeof(pair), "%02x", code[i]);
    out += pair;
  }
  return out;
}

struct Sites {
  std::string rush = Hex(kCode, 0, 10), health = Hex(kCode, 10, 18),               ability = Hex(kCode, 20, 28), magazine = Hex(kCode, 28, 37), level = Hex(kCode, 37, 44),
              move = Hex(kCode, 44, 47), points = Hex(kCode, 47, 54), grenade = Hex(kCode, 54, 58),
              tick = Hex(kCode, 58, 62), menu_points = Hex(kCode, 62, 66), damage = Hex(kCode, 73, 80);
  std::array<ScriptSite, 11> rows{};
  ScriptBuild build{};

  explicit Sites(const Fixture& f) {
    rows = {{{SCRIPT_ACTION_RUSH_KEEP, kRushSite, 0x19, 5, rush.c_str()},
             {SCRIPT_ACTION_HEALTH_FLOOR, kHealthSite, 0x14, 3, health.c_str()},
             {SCRIPT_ACTION_COOLDOWN_ABILITY, kAbilitySite, 0x14, 3, ability.c_str()},
             {SCRIPT_ACTION_MAGAZINE_KEEP, kMagazineSite, 0x14, 3, magazine.c_str()},
             {SCRIPT_ACTION_LEVEL_CHECK, kLevelSite, 0x14, 2, level.c_str()},
             {SCRIPT_ACTION_MOVE_SPEED, kMoveSite, 0x0b, 1, move.c_str()},
             {SCRIPT_ACTION_POINTS_PLAYER, kPointsSite, 0x14, 2, points.c_str()},
             {SCRIPT_ACTION_COOLDOWN_GRENADE, kGrenadeSite, 0x0b, 2, grenade.c_str()},
             {SCRIPT_ACTION_XP_TICK, kTickSite, 0x00, 2, tick.c_str()},
             {SCRIPT_ACTION_POINTS_MENU, kMenuPointsSite, 0x06, 2, menu_points.c_str()},
             {SCRIPT_ACTION_DAMAGE_SCALE, kDamageSite, 0x14, 2, damage.c_str()}}};
    build = {"TEST", 0, 0, 0, f.code_base, f.code_size, 1, rows.data(), rows.size(), 0, 0, 0, 0, 0};
  }
};

// The inventory is the source of truth: a newly registered cheat or action must already have a site that maps to its
// bit in every supported build. The older kRealCheats constant is not consulted here.
void TestRegisteredCheatHooks() {
  unsigned expected = 0;
  for (const aln::cheats::CheatInfo& info : aln::cheats::kCheats) expected |= aln::cheats::Bit(info.cheat);
  for (const aln::cheats::ActionInfo& info : aln::cheats::kActions) expected |= aln::cheats::Bit(info.action);
  CHECK(expected == aln::cheats::kHookedEverywhere);
  for (const char* key : aln::cheats::kSupportedBuilds) {
    const ScriptBuild* build = script_hook_build(key);
    CHECK(build != nullptr);
    if (!build) continue;
    CHECK(script_build_cheats(build) == expected);
    CHECK(aln::cheats::SupportedCheats(key) == expected);
    for (size_t i = 0; i < build->site_count; ++i) {
      const unsigned bit = script_site_cheat_bit(build->sites[i].action);
      CHECK((bit != 0) == (build->sites[i].action != SCRIPT_ACTION_AIM_PLAYER));
      CHECK((bit & expected) == bit);
    }
  }
}

void TestBuildTables() {
  TestRegisteredCheatHooks();
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    const ScriptBuild* build = script_hook_build(key);
    CHECK(build != nullptr);
    if (!build) continue;
    CHECK(script_build_cheats(build) == kRealCheats);
    CHECK(aln::cheats::SupportedCheats(key) == kRealCheats);
    size_t health = 0, rush = 0, magazine = 0, move = 0, grenade = 0, ability = 0, tick = 0, level = 0,
           points = 0, menu_points = 0, damage = 0, noclip_toggle = 0, noclip_place = 0, stealth = 0;
    for (size_t i = 0; i < build->site_count; ++i) {
      const ScriptSite& site = build->sites[i];
      health += site.action == SCRIPT_ACTION_HEALTH_FLOOR;
      rush += site.action == SCRIPT_ACTION_RUSH_KEEP;
      magazine += site.action == SCRIPT_ACTION_MAGAZINE_KEEP;
      move += site.action == SCRIPT_ACTION_MOVE_SPEED;
      grenade += site.action == SCRIPT_ACTION_COOLDOWN_GRENADE;
      ability += site.action == SCRIPT_ACTION_COOLDOWN_ABILITY;
      tick += site.action == SCRIPT_ACTION_XP_TICK;
      level += site.action == SCRIPT_ACTION_LEVEL_CHECK;
      points += site.action == SCRIPT_ACTION_POINTS_PLAYER;
      menu_points += site.action == SCRIPT_ACTION_POINTS_MENU;
      damage += site.action == SCRIPT_ACTION_DAMAGE_SCALE;
      noclip_toggle += site.action == SCRIPT_ACTION_NOCLIP_TOGGLE;
      noclip_place += site.action == SCRIPT_ACTION_NOCLIP_PLACE;
      stealth += site.action == SCRIPT_ACTION_STEALTH;
      CHECK(site.offset < build->code_size);
      CHECK(std::strlen(site.window) / 2 > site.before);
      for (size_t j = 0; j < i; ++j) CHECK(build->sites[j].offset != site.offset);
    }
    CHECK(health == 4 && rush == 4 && magazine == 4 && move == 1 && grenade == 1 && ability == 1 &&
          tick == 1 && level == 1 && points == 1 && menu_points == 1 &&
          damage == 27 && noclip_toggle == 2 && noclip_place == 1 && stealth == 1);
    CHECK(build->enemy_tag_const != 0);
    CHECK(build->charging_const != 0);
    CHECK(build->interpreter + 0x140 == build->dispatch && build->resolver != 0);
  }
  CHECK(script_hook_build("CUSA99999-9.99") == nullptr);
  CHECK(script_hook_build(nullptr) == nullptr);
  CHECK(script_build_cheats(nullptr) == 0);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_HEALTH_FLOOR) == kHealth);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_RUSH_KEEP) == kRush);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_MAGAZINE_KEEP) == kAmmo);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_DAMAGE_SCALE) == kDamage);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_MOVE_SPEED) == kMove);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_COOLDOWN_GRENADE) == kCooldowns);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_COOLDOWN_ABILITY) == kCooldowns);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_XP_TICK) == (kLevelUp | kAddPoints | kXp));
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_LEVEL_CHECK) == kLevelUp);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_POINTS_PLAYER) == kAddPoints);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_POINTS_MENU) == kAddPoints);
}

void TestVerify() {
  const char* why = "";
  {
    Fixture f = MakeBytecode(kCode);
    Sites s(f);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == kScriptCheats);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kHealth, &why) == kHealth);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), nullptr, kScriptCheats, &why) == 0);
    CHECK(script_sites_verify(nullptr, 0, &s.build, kScriptCheats, &why) == 0);
  }
  {
    std::vector<uint8_t> code = kCode;
    code[16] ^= 0xff;
    Fixture f = MakeBytecode(code);
    Sites s(f);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == (kScriptCheats & ~kHealth));
    CHECK(std::string(why) == "a site differs");
  }
  {
    std::vector<uint8_t> code = kCode;
    code.insert(code.end(), kCode.begin(), kCode.begin() + 10);
    Fixture f = MakeBytecode(code);
    Sites s(f);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == (kScriptCheats & ~kRush));
    CHECK(std::string(why) == "a site is ambiguous");
  }
  {
    std::vector<uint8_t> code = kCode;
    code.push_back(SCRIPT_TRAP_OPCODE);
    Fixture f = MakeBytecode(code);
    Sites s(f);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == 0);
  }
  {
    std::vector<uint8_t> code = kCode;
    code.push_back(0x7f);
    Fixture f = MakeBytecode(code);
    Sites s(f);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == 0);
  }
  {
    // Header word 9 is the total name count (constants included); a table running past the block fails.
    Fixture f = MakeBytecode(kCode);
    Sites s(f);
    uint32_t total;
    std::memcpy(&total, f.data.data() + 36, 4);
    Put32(f.data, 36, total + 1000000);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == 0);
  }
  {
    Fixture f = MakeBytecode(kCode, "AN.Characters.Brute");
    Sites s(f);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == 0);
    CHECK(std::string(why) == "player machine names differ");
  }
  {
    Fixture f = MakeBytecode(kCode);
    Sites s(f);
    s.build.code_size += 1;
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == 0);
  }
  {
    Fixture f = MakeBytecode(kCode);
    Sites s(f);
    s.rows[0].offset = 6;
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) ==
          (kScriptCheats & ~kRush));
  }
  {
    Fixture f = MakeBytecode(kCode);
    Sites s(f);
    std::array<ScriptSite, 12> rows{};
    std::copy(s.rows.begin(), s.rows.end(), rows.begin());
    rows[11] = s.rows[1];
    s.build.sites = rows.data();
    s.build.site_count = rows.size();
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) ==
          (kScriptCheats & ~kHealth));
    CHECK(std::string(why) == "two sites share an instruction");
  }
  {
    Fixture f = MakeBytecode(kCode);
    Sites s(f);
    std::array<ScriptSite, 12> rows{};
    std::copy(s.rows.begin(), s.rows.end(), rows.begin());
    rows[11] = {SCRIPT_ACTION_HEALTH_FLOOR, 0, 0x07, 0, "0700"};
    s.build.sites = rows.data();
    s.build.site_count = rows.size();
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) ==
          (kScriptCheats & ~kHealth));
  }
  {
    Fixture f = MakeBytecode(kCode);
    Sites s(f);
    s.build.charging_const = 5;
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == 0);
  }
  {
    std::vector<uint8_t> code = kCode;
    code[25] ^= 0xff;
    Fixture f = MakeBytecode(code);
    Sites s(f);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) ==
          (kScriptCheats & ~kCooldowns));
  }
  {
    std::vector<uint8_t> code = kCode;
    code[33] ^= 0xff;
    Fixture f = MakeBytecode(code);
    Sites s(f);
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why) == (kScriptCheats & ~kAmmo));
  }
}

const char*& why_sink() {
  static const char* why = "";
  return why;
}

void TestApply() {
  Fixture f = MakeBytecode(kCode);
  Sites s(f);
  uint8_t* code = f.data.data() + f.code_base;
  CHECK(script_sites_apply(f.data.data(), f.data.size(), &s.build, kHealth | kRush) == (kHealth | kRush));
  CHECK(script_traps_active() == (kHealth | kRush));
  CHECK(code[kRushSite] == SCRIPT_TRAP_OPCODE && code[kHealthSite] == SCRIPT_TRAP_OPCODE);
  CHECK(code[kAbilitySite] == 0x14);
  CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, kScriptCheats, &why_sink()) == 0);
  script_traps_reset();
  CHECK(script_traps_active() == 0);

  Fixture changed = MakeBytecode(kCode);
  changed.data[changed.code_base + 15] ^= 0xff;
  Sites c(changed);
  CHECK(script_sites_apply(changed.data.data(), changed.data.size(), &c.build, kScriptCheats) ==
        (kScriptCheats & ~kHealth));
  CHECK(changed.data[changed.code_base + kHealthSite] == 0x14);
  script_traps_reset();
}

// A synthetic interpreter: the machine, its self table, the health component, the VM stack, the constants and the
// interpreter frame the handler reads, laid out as the game's are.
struct Entry {
  uint32_t hash;
  uint32_t pad;
  uint64_t value;
};

struct Table {
  uint8_t header[0x10]{};
  uint64_t end = 0;
  uint64_t begin = 0;
  std::vector<Entry> entries;

  void Set(std::vector<Entry> sorted) {
    entries = std::move(sorted);
    begin = reinterpret_cast<uint64_t>(entries.data());
    end = begin + entries.size() * sizeof(Entry);
  }
  uint64_t Value() const { return kTable | reinterpret_cast<uint64_t>(this); }
  uint64_t& Field(uint32_t hash) {
    for (Entry& e : entries)
      if (e.hash == hash) return e.value;
    static uint64_t none = 0;
    return none;
  }
};

struct Vm {
  Fixture bytecode = MakeBytecode(kCode);
  Sites sites{bytecode};
  Table self, health, shield, armor, player_data, stats, money;
  std::array<uint8_t, 0x100> machine{};
  std::array<uint64_t, 16> stack{};
  std::array<uint64_t, 8> constants{};
  std::array<uint8_t, 0x400> frame{};
  GuestRegs regs{};

  explicit Vm(uint32_t machine_name = kPlayerHash) {
    constants[1] = S(kPlayerHash);
    for (uint32_t i = 2; i <= 6; ++i) constants[i] = S(0x100u + i);
    constants[7] = S(kChargingHash);
    sites.build.charging_const = 7;
    constants[6] = S(kAlienHash);
    sites.build.enemy_tag_const = 6;
    health.Set({{kHitpoints, 0, F(100.0f)}});
    shield.Set({{kHitpoints, 0, F(30.0f)}});
    armor.Set({{kPassivePoints, 0, I(1)}, {kActivePoints, 0, I(1)}, {kUpgradeLevel, 0, I(1)}});
    stats.Set({{kCumulativeXp, 0, I(8960)}});
    player_data.Set({{kStats, 0, stats.Value()}});
    money.Set({{kPocketMultiplier, 0, F(3.0f)}, {kUsePocket, 0, kFalse}, {kPocketIsMax, 0, kFalse}, {kPocketMax, 0, F(5.0f)}});
    std::vector<Entry> fields{{kRushTimer, 0, F(0.0f)},
                              {kStateMachine, 0, S(machine_name)},
                              {kHealthComponent, 0, health.Value()},
                              {kLocalPlayer, 0, kTrue},
                              {kPlayerIdx, 0, I(0)},
                              {kPlayerData, 0, player_data.Value()},
                              {kMoney, 0, money.Value()},
                              {kArmor, 0, armor.Value()}};
    std::sort(fields.begin(), fields.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
    self.Set(fields);
    const int32_t slot = 0;
    std::memcpy(machine.data() + 0x90, &slot, 4);
    const uint64_t self_value = self.Value();
    std::memcpy(machine.data() + 0x80, &self_value, 8);
    const uint64_t base = reinterpret_cast<uint64_t>(stack.data());
    std::memcpy(machine.data() + 0xa0, &base, 8);
    const uint64_t rbp = reinterpret_cast<uint64_t>(frame.data() + frame.size());
    const uint64_t constants_address = reinterpret_cast<uint64_t>(constants.data());
    const uint64_t block = reinterpret_cast<uint64_t>(bytecode.data.data());
    std::memcpy(frame.data() + frame.size() - 0x3d0, &constants_address, 8);
    std::memcpy(frame.data() + frame.size() - 0x3c8, &block, 8);
    regs.rbp = rbp;
    regs.r10 = reinterpret_cast<uint64_t>(machine.data());
    script_sites_apply(bytecode.data.data(), bytecode.data.size(), &sites.build, kScriptCheats);
  }

  void Push(std::initializer_list<uint64_t> values) {
    size_t n = 0;
    for (uint64_t v : values) stack[n++] = v;
    const uint64_t top = reinterpret_cast<uint64_t>(stack.data() + n);
    std::memcpy(machine.data() + 0x98, &top, 8);
  }

  uint64_t Run(uint32_t site) {
    regs.r11 = reinterpret_cast<uint64_t>(bytecode.data.data() + bytecode.code_base + site);
    regs.rbx = SCRIPT_TRAP_OPCODE;
    script_trap_handler(&regs);
    return regs.rbx;
  }
};

void StartCheats(unsigned supported, int health, int rush, bool online = false) {
  runtime_cheats_set_online(online ? 1 : 0);
  std::array<int, aln::cheats::kCheatCount> saved{};
  for (const auto& info : aln::cheats::kCheats) saved[aln::cheats::Index(info.cheat)] = aln::cheats::OffValue(info.cheat);
  saved[aln::cheats::Index(Cheat::InfiniteHealth)] = health;
  saved[aln::cheats::Index(Cheat::InfiniteRush)] = rush;
  runtime_cheats_start(saved.data(), saved.size(), supported);
}

void TestHandlerHealth() {
  StartCheats(kScriptCheats, 1, 0);
  {
    Vm vm;
    vm.Push({F(60.0f), vm.health.Value()});
    CHECK(vm.Run(kHealthSite) == 0x14);
    CHECK(AsFloat(vm.stack[0]) == 100.0f);
    vm.Push({F(140.0f), vm.health.Value()});
    vm.Run(kHealthSite);
    CHECK(AsFloat(vm.stack[0]) == 140.0f);
    vm.Push({F(10.0f), vm.shield.Value()});
    vm.Run(kHealthSite);
    CHECK(AsFloat(vm.stack[0]) == 10.0f);
    vm.Push({I(5), vm.health.Value()});
    vm.Run(kHealthSite);
    CHECK(vm.stack[0] == F(100.0f));
  }
  {
    Vm enemy(0x22222222u);
    enemy.Push({F(60.0f), enemy.health.Value()});
    CHECK(enemy.Run(kHealthSite) == 0x14);
    CHECK(AsFloat(enemy.stack[0]) == 60.0f);
  }
  {
    // The VM's equality: a separate string object with the same text and no hash is still the player name.
    Vm vm;
    vm.constants[1] = HeapString("name_" + std::to_string(kPlayerHash), 0);
    vm.Push({F(60.0f), vm.health.Value()});
    vm.Run(kHealthSite);
    CHECK(AsFloat(vm.stack[0]) == 100.0f);
  }
  {
    // Regression (alienation_150): names are heap strings, not machine handles; a handle whose payload equals the
    // player string's low 32 bits is not the player, and the player string must match although it is no handle.
    Vm vm;
    vm.self.Field(kStateMachine) = 0x0e00000000000000ull | uint32_t(vm.constants[1]);
    vm.Push({F(60.0f), vm.health.Value()});
    vm.Run(kHealthSite);
    CHECK(AsFloat(vm.stack[0]) == 60.0f);
    Vm player;
    CHECK((player.constants[1] & 0xfe00000000000000ull) == 0x1c00000000000000ull);
    player.Push({F(60.0f), player.health.Value()});
    player.Run(kHealthSite);
    CHECK(AsFloat(player.stack[0]) == 100.0f);
  }
  {
    Vm vm;
    vm.self.Field(kStateMachine) = HeapString("name_" + std::to_string(kPlayerHash), 0x5a5a5a5au);
    vm.Push({F(60.0f), vm.health.Value()});
    vm.Run(kHealthSite);
    CHECK(AsFloat(vm.stack[0]) == 60.0f);
  }
  StartCheats(kScriptCheats, 0, 0);
  {
    Vm vm;
    vm.Push({F(60.0f), vm.health.Value()});
    CHECK(vm.Run(kHealthSite) == 0x14);
    CHECK(AsFloat(vm.stack[0]) == 60.0f);
    runtime_cheat_change(int(Cheat::InfiniteHealth), 0);
    vm.Push({F(60.0f), vm.health.Value()});
    vm.Run(kHealthSite);
    CHECK(AsFloat(vm.stack[0]) == 100.0f);
  }
  StartCheats(kXp | kRush, 1, 0);
  {
    Vm vm;
    vm.Push({F(60.0f), vm.health.Value()});
    vm.Run(kHealthSite);
    CHECK(AsFloat(vm.stack[0]) == 60.0f);
  }
}

// The game's own reading of the multiplier: the HUD shows the integer part of `_money.pocket_multiplier` (no armor terms
// in these fixtures) and the XP award is scaled by that same integer.
int HudMultiplier(const Vm& vm) { return int(AsFloat(vm.money.entries[0].value)); }
int AwardFactor(const Vm& vm) { return int(AsFloat(vm.money.entries[0].value)); }

void PressXp(Vm& vm, int ticks = 1) {
  vm.Push({I(0)});
  vm.Run(kTickSite);
  runtime_cheat_action(int(aln::cheats::Action::AddXpMultiplier));
  for (int i = 0; i < ticks; ++i) {
    vm.Push({I(0)});
    vm.Run(kTickSite);
  }
}

void TestHandlerNativeXp() {
  const int xp = int(aln::cheats::Action::AddXpMultiplier);
  StartCheats(kScriptCheats, 0, 0);
  {
    Vm vm;
    CHECK(HudMultiplier(vm) == 3 && AwardFactor(vm) == 3);
    vm.Push({I(0)});
    vm.Run(kTickSite);
    CHECK(HudMultiplier(vm) == 3);
    PressXp(vm, 3);
    CHECK(HudMultiplier(vm) == 4 && AwardFactor(vm) == 4);
    CHECK(AsFloat(vm.money.Field(kPocketMultiplier)) == 4.0f);
    CHECK(!runtime_cheat_action_pending(xp));
    PressXp(vm);
    CHECK(HudMultiplier(vm) == 5 && vm.money.Field(kPocketIsMax) == kTrue);
    // Past the game's cap the cap moves with it, or the next XP award would clamp the value back.
    PressXp(vm);
    CHECK(HudMultiplier(vm) == 6 && AsFloat(vm.money.Field(kPocketMax)) == 6.0f);
    // The game's own growth is continuous: a fraction goes to the next whole number.
    vm.money.Field(kPocketMultiplier) = F(2.4f);
    vm.money.Field(kPocketMax) = F(5.0f);
    vm.money.Field(kPocketIsMax) = kFalse;
    PressXp(vm);
    CHECK(AsFloat(vm.money.Field(kPocketMultiplier)) == 3.0f && vm.money.Field(kPocketIsMax) == kFalse);
    // The credit on top is the game's, and no host-side multiplication is left.
    vm.Push({I(7)});
    vm.Run(kTickSite);
    CHECK(vm.stack[0] == I(7));
  }
  {
    // Level Up and the multiplier together: one step each, neither repeated.
    Vm vm;
    runtime_cheat_action(int(aln::cheats::Action::LevelUp));
    runtime_cheat_action(xp);
    vm.Push({I(0)});
    vm.Run(kTickSite);
    CHECK(HudMultiplier(vm) == 4 && vm.stack[0] == I(1));
    vm.Push({I(0)});
    vm.Run(kTickSite);
    CHECK(HudMultiplier(vm) == 4);
    runtime_cheat_clear_actions();
  }
  {
    // Another player's machine, a remote copy: the press is kept for the local player and nothing changes.
    Vm local;
    local.Push({I(0)});
    local.Run(kTickSite);
    Vm remote;
    remote.self.Field(kLocalPlayer) = kFalse;
    PressXp(remote);
    CHECK(HudMultiplier(remote) == 3 && runtime_cheat_action_pending(xp));
    local.Push({I(0)});
    local.Run(kTickSite);
    CHECK(HudMultiplier(local) == 4 && !runtime_cheat_action_pending(xp));
    // An enemy machine and a machine without the money table.
    Vm enemy(0x33333333u);
    PressXp(enemy);
    CHECK(HudMultiplier(enemy) == 3);
    runtime_cheat_clear_actions();
    Vm bare;
    std::vector<Entry> fields = bare.self.entries;
    fields.erase(std::remove_if(fields.begin(), fields.end(), [](const Entry& e) { return e.hash == kMoney; }), fields.end());
    bare.self.Set(fields);
    PressXp(bare);
    CHECK(runtime_cheat_action_pending(xp));
    runtime_cheat_clear_actions();
    // Pocket mode is not the default path: refused.
    Vm pocket;
    pocket.money.Field(kUsePocket) = kTrue;
    PressXp(pocket);
    CHECK(HudMultiplier(pocket) == 3);
    // A stale table (not a number) is refused.
    Vm stale;
    stale.money.Field(kPocketMultiplier) = S(9u);
    PressXp(stale);
    CHECK(stale.money.Field(kPocketMultiplier) == S(9u));
  }
  {
    Vm vm;
    runtime_cheats_set_online(1);
    PressXp(vm);
    CHECK(HudMultiplier(vm) == 3 && !runtime_cheat_action_pending(xp));
    runtime_cheats_set_online(0);
    vm.Push({I(0)});
    vm.Run(kTickSite);
    CHECK(HudMultiplier(vm) == 3);
    runtime_cheats_start(nullptr, 0, kScriptCheats & ~kXp);
    PressXp(vm);
    CHECK(HudMultiplier(vm) == 3);
    runtime_cheats_start(nullptr, 0, kScriptCheats);
    PressXp(vm);
    CHECK(HudMultiplier(vm) == 4);
    // A new session starts with nothing pending.
    runtime_cheat_action(xp);
    runtime_cheats_start(nullptr, 0, kScriptCheats);
    vm.Push({I(0)});
    vm.Run(kTickSite);
    CHECK(HudMultiplier(vm) == 4);
  }
  StartCheats(kScriptCheats, 0, 0);
}

void TestHandlerRush() {
  StartCheats(kScriptCheats, 0, 1);
  Vm vm;
  vm.Push({F(8.0f)});
  CHECK(vm.Run(kRushSite) == 0x19);
  CHECK(AsFloat(vm.stack[0]) == 0.0f);
  vm.self.Field(kRushTimer) = F(4.0f);
  vm.Push({F(2.5f)});
  vm.Run(kRushSite);
  CHECK(AsFloat(vm.stack[0]) == 2.5f);
  Vm enemy(0x44444444u);
  enemy.Push({F(8.0f)});
  enemy.Run(kRushSite);
  CHECK(AsFloat(enemy.stack[0]) == 8.0f);
  StartCheats(kScriptCheats, 0, 0);
  vm.self.Field(kRushTimer) = F(0.0f);
  vm.Push({F(8.0f)});
  vm.Run(kRushSite);
  CHECK(AsFloat(vm.stack[0]) == 8.0f);
}

void TestHandlerOnlineAndUnknown() {
  StartCheats(kScriptCheats, 1, 1);
  runtime_cheats_set_online(1);
  Vm vm;
  vm.Push({F(60.0f), vm.health.Value()});
  CHECK(vm.Run(kHealthSite) == 0x14);
  CHECK(AsFloat(vm.stack[0]) == 60.0f);
  vm.Push({F(8.0f)});
  vm.Run(kRushSite);
  CHECK(AsFloat(vm.stack[0]) == 8.0f);
  runtime_cheats_set_online(0);

  StartCheats(kScriptCheats, 1, 1);
  Vm other;
  other.Push({F(1.0f)});
  CHECK(other.Run(30) == SCRIPT_TRAP_OPCODE);
  CHECK(other.Run(kHealthSite + 1) == SCRIPT_TRAP_OPCODE);
  script_traps_reset();
  other.Push({F(60.0f), other.health.Value()});
  CHECK(other.Run(kHealthSite) == SCRIPT_TRAP_OPCODE);
  CHECK(AsFloat(other.stack[0]) == 60.0f);
}

// The engine's machine slots as the game's resolver reads them: game -> scenes -> scene -> container -> 0xc8-byte slots,
// each with a handle, a live flag, a mode and two state tables.
struct Engine {
  static constexpr uint32_t kScene = 2, kOtherScene = 5;
  std::array<uint8_t, 0x60> game{}, scenes_holder{}, scene{}, other_scene{}, context{};
  std::array<uint64_t, 8> scenes{};
  std::array<uint8_t, 0x40> container{}, other_container{};
  std::vector<uint8_t> slots = std::vector<uint8_t>(8 * 0xc8), other_slots = std::vector<uint8_t>(8 * 0xc8);
  Table tables[8][2], other_tables[2];

  static uint32_t Handle(uint32_t slot, uint32_t scene, uint32_t generation) {
    return slot << 8 | scene << 5 | generation;
  }
  template <typename T>
  static void Put(uint8_t* at, T value) { std::memcpy(at, &value, sizeof(value)); }

  Engine() {
    Put(game.data() + 0x50, reinterpret_cast<uint64_t>(scenes_holder.data()));
    Put(scenes_holder.data() + 0x08, reinterpret_cast<uint64_t>(scenes.data()));
    scenes[kScene] = reinterpret_cast<uint64_t>(scene.data());
    scenes[kOtherScene] = reinterpret_cast<uint64_t>(other_scene.data());
    Put(scene.data() + 0x20, reinterpret_cast<uint64_t>(container.data()));
    Put(other_scene.data() + 0x20, reinterpret_cast<uint64_t>(other_container.data()));
    Put(container.data() + 0x30, reinterpret_cast<uint64_t>(slots.data()));
    Put(other_container.data() + 0x30, reinterpret_cast<uint64_t>(other_slots.data()));
    Put(context.data() + 0x00, reinterpret_cast<uint64_t>(game.data()));
    Put(context.data() + 0x08, reinterpret_cast<uint64_t>(container.data()));
    for (uint32_t i = 0; i < 8; ++i) {
      tables[i][0].Set({{kStateMachine, 0, S(0x9000u + i)}});
      tables[i][1].Set({{kStateMachine, 0, S(0x9000u + i)}});
      Spawn(slots.data(), i, Handle(i, kScene, 3), tables[i]);
    }
    other_tables[0].Set({{kStateMachine, 0, S(kPlayerHash)}});
    other_tables[1].Set({{kStateMachine, 0, S(kPlayerHash)}});
    Spawn(other_slots.data(), 1, Handle(1, kOtherScene, 7), other_tables);
    RunAs(0);
  }

  static void Spawn(uint8_t* slots, uint32_t slot, uint32_t handle, Table* state) {
    uint8_t* m = slots + slot * 0xc8;
    Put(m, handle);
    Put(m + 4, uint32_t(1));
    Put(m + 0x80, state[0].Value());
    Put(m + 0x88, state[1].Value());
    Put(m + 0x90, int32_t(0));
  }

  uint8_t* Machine(uint32_t slot) { return slots.data() + slot * 0xc8; }
  uint64_t Context() { return reinterpret_cast<uint64_t>(context.data()); }
  uint64_t Ref(uint32_t slot, uint64_t type = 0x1000000000000000ull) { return type | Handle(slot, kScene, 3); }
  uint64_t TableAt(uint32_t slot, int buffer) { return reinterpret_cast<uint64_t>(&tables[slot][buffer]); }

  void RunAs(uint32_t slot) {
    Put(context.data() + 0x20, reinterpret_cast<uint64_t>(Machine(slot)));
    Put(context.data() + 0x50, Handle(slot, kScene, 3));
  }
  void SetOwner(uint32_t slot, uint64_t owner) {
    for (int buffer = 0; buffer < 2; ++buffer) {
      std::vector<Entry> entries = tables[slot][buffer].entries;
      entries.push_back({0x00d206deu, 0, owner});
      std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
      tables[slot][buffer].Set(entries);
    }
  }
};

uint64_t Pointer(uint64_t value) { return value & 0x00ffffffffffffffull; }

void TestResolver() {
  Engine e;
  constexpr uint64_t kLocal = 0x0e00000000000000ull, kRegistry = 0x1200000000000000ull;
  CHECK(Pointer(script_resolve(e.Context(), e.Ref(4))) == e.TableAt(4, 0));
  CHECK(Pointer(script_resolve(e.Context(), e.Ref(4, kLocal))) == e.TableAt(4, 1));
  Engine::Put(e.Machine(0) + 0x40, int32_t(2));
  CHECK(Pointer(script_resolve(e.Context(), e.Ref(4, kLocal))) == e.TableAt(4, 0));
  Engine::Put(e.Machine(0) + 0x40, int32_t(0));
  Engine::Put(e.Machine(4) + 0x90, int32_t(1));
  CHECK(Pointer(script_resolve(e.Context(), e.Ref(4))) == e.TableAt(4, 1));
  CHECK(Pointer(script_resolve(e.Context(), e.Ref(4, kLocal))) == e.TableAt(4, 0));
  Engine::Put(e.Machine(4) + 0x90, int32_t(5));
  CHECK(script_resolve(e.Context(), e.Ref(4)) == 0);
  Engine::Put(e.Machine(4) + 0x90, int32_t(0));
  CHECK(Pointer(script_resolve(e.Context(), e.Ref(0))) == e.TableAt(0, 0));
  CHECK(Pointer(script_resolve(e.Context(), e.Ref(0, kLocal))) == e.TableAt(0, 1));
  CHECK(script_resolve(e.Context(), kTable | e.TableAt(6, 1)) == (kTable | e.TableAt(6, 1)));
  CHECK(script_resolve(e.Context(), kRegistry | Engine::Handle(4, Engine::kScene, 3)) == 0);
  CHECK(script_resolve(e.Context(), 0x0200000000000000ull) == 0);
  CHECK(script_resolve(e.Context(), I(4)) == 0);
  CHECK(script_resolve(0, e.Ref(4)) == 0);
  CHECK(script_resolve(e.Context(), 0x1000000000000000ull | Engine::Handle(4, Engine::kScene, 4)) == 0);
  Engine::Put(e.Machine(5) + 4, uint32_t(0));
  CHECK(script_resolve(e.Context(), e.Ref(5)) == 0);
  CHECK(script_resolve(e.Context(), 0x1000000000000000ull | Engine::Handle(1, 6, 7)) == 0);
  CHECK(Pointer(script_resolve(e.Context(), 0x1000000000000000ull | Engine::Handle(1, Engine::kOtherScene, 7))) ==
        reinterpret_cast<uint64_t>(&e.other_tables[0]));
  CHECK(script_resolve(e.Context(), kLocal | Engine::Handle(1, Engine::kOtherScene, 7)) == 0);
  CHECK(script_resolve(e.Context(), 0x1000000000000000ull | Engine::Handle(1, Engine::kOtherScene, 6)) == 0);
}

void TestOwnership() {
  Engine e;
  const uint64_t player = S(0x9001u);
  const auto classify = [&](uint32_t slot) { return script_classify_owner(e.Context(), e.TableAt(slot, 0), player); };
  CHECK(classify(1) == SCRIPT_OWNER_PLAYER);
  e.SetOwner(2, e.Ref(1));
  CHECK(classify(2) == SCRIPT_OWNER_PLAYER_OWNED);
  e.SetOwner(3, e.Ref(2));
  CHECK(classify(3) == SCRIPT_OWNER_PLAYER_OWNED);
  e.SetOwner(4, e.Ref(7));
  CHECK(classify(4) == SCRIPT_OWNER_OTHER);
  CHECK(classify(5) == SCRIPT_OWNER_OTHER);
  e.SetOwner(5, 0x0200000000000000ull);
  CHECK(classify(5) == SCRIPT_OWNER_UNKNOWN);
  e.SetOwner(6, e.Ref(4) + 1);
  CHECK(classify(6) == SCRIPT_OWNER_UNKNOWN);
  e.SetOwner(7, e.Ref(6));
  CHECK(classify(7) == SCRIPT_OWNER_UNKNOWN);
  Engine cycle;
  cycle.SetOwner(2, cycle.Ref(3));
  cycle.SetOwner(3, cycle.Ref(2));
  CHECK(script_classify_owner(cycle.Context(), cycle.TableAt(2, 0), player) == SCRIPT_OWNER_UNKNOWN);
  Engine deep;
  for (uint32_t slot = 2; slot < 7; ++slot) deep.SetOwner(slot, deep.Ref(slot + 1));
  deep.SetOwner(7, deep.Ref(1));
  CHECK(script_classify_owner(deep.Context(), deep.TableAt(4, 0), player) == SCRIPT_OWNER_PLAYER_OWNED);
  CHECK(script_classify_owner(deep.Context(), deep.TableAt(2, 0), player) == SCRIPT_OWNER_UNKNOWN);
  CHECK(script_classify_owner(e.Context(), 0, player) == SCRIPT_OWNER_UNKNOWN);
  CHECK(script_classify_owner(e.Context(), e.TableAt(1, 0), S(0x1234u)) == SCRIPT_OWNER_OTHER);
}

// A weapon machine whose `owner` resolves through the engine to a player (or not), firing from its own magazine.
struct Weapon {
  Engine engine;
  Vm vm;
  Table charges;

  explicit Weapon(uint64_t owner, int slot = 0, uint64_t local = kTrue) {
    for (int buffer = 0; buffer < 2; ++buffer) {
      std::vector<Entry> player{{kStateMachine, 0, S(kPlayerHash)}, {kLocalPlayer, 0, local}, {kPlayerIdx, 0, I(slot)}};
      std::sort(player.begin(), player.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
      engine.tables[1][buffer].Set(player);
    }
    engine.tables[6][0].Set({{kStateMachine, 0, S(0x6666u)}});
    engine.tables[6][1].Set({{kStateMachine, 0, S(0x6666u)}});
    std::memcpy(vm.frame.data() + vm.frame.size() - 0xf0, engine.context.data(), engine.context.size());
    charges.Set({{kCurrentAmmo, 0, I(12)}});
    std::vector<Entry> self{{kOwner, 0, owner}, {kCharges, 0, charges.Value()}, {kStateMachine, 0, S(0x5550u)}};
    std::sort(self.begin(), self.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
    vm.self.Set(self);
  }

  uint64_t Fire(uint64_t remaining, uint64_t target = 0) {
    vm.Push({remaining, target ? target : charges.Value()});
    CHECK(vm.Run(kMagazineSite) == 0x14);
    return vm.stack[0];
  }
};

void TestHandlerMagazine() {
  constexpr uint64_t kHandle = 0x1000000000000000ull;
  const auto start = [](int no_reload, int ammo) {
    runtime_cheats_set_online(0);
    std::array<int, aln::cheats::kCheatCount> saved{};
    for (const auto& info : aln::cheats::kCheats) saved[aln::cheats::Index(info.cheat)] = aln::cheats::OffValue(info.cheat);
    saved[aln::cheats::Index(Cheat::InfiniteAmmo)] = no_reload;
    saved[aln::cheats::Index(Cheat::InfiniteRush)] = ammo;
    runtime_cheats_start(saved.data(), saved.size(), kScriptCheats);
  };
  for (int ammo = 0; ammo <= 1; ++ammo) {
    start(1, ammo);
    Weapon player(kHandle | Engine::Handle(1, Engine::kScene, 3));
    CHECK(player.Fire(I(11)) == I(12));
    CHECK(player.Fire(I(0)) == I(12));
    CHECK(player.Fire(I(13)) == I(13));
    CHECK(player.Fire(I(11), player.vm.health.Value()) == I(11));
    Weapon enemy(kHandle | Engine::Handle(6, Engine::kScene, 3));
    CHECK(enemy.Fire(I(11)) == I(11));
    Weapon unowned(0x0200000000000000ull);
    CHECK(unowned.Fire(I(11)) == I(11));
    Weapon stale(kHandle | Engine::Handle(1, Engine::kScene, 4));
    CHECK(stale.Fire(I(11)) == I(11));
    Weapon registry(0x1200000000000000ull | Engine::Handle(1, Engine::kScene, 3));
    CHECK(registry.Fire(I(11)) == I(11));
    start(0, ammo);
    Weapon off(kHandle | Engine::Handle(1, Engine::kScene, 3));
    CHECK(off.Fire(I(11)) == I(11));
    runtime_cheat_change(int(Cheat::InfiniteAmmo), 0);
    CHECK(off.Fire(I(11)) == I(12));
  }
  start(1, 1);
  {
    Weapon player(kHandle | Engine::Handle(1, Engine::kScene, 3));
    runtime_cheats_set_online(1);
    CHECK(player.Fire(I(11)) == I(11));
    runtime_cheats_set_online(0);
  }
  start(1, 0);
  runtime_cheats_set_supported(kScriptCheats & ~kAmmo);
  {
    Weapon player(kHandle | Engine::Handle(1, Engine::kScene, 3));
    CHECK(player.Fire(I(11)) == I(11));
  }
  start(1, 0);
  script_resolver_set_verified(0);
  {
    Weapon player(kHandle | Engine::Handle(1, Engine::kScene, 3));
    CHECK(player.Fire(I(11)) == I(11));
  }
  script_resolver_set_verified(1);
}


void StartOnly(Cheat cheat, int value) {
  runtime_cheats_set_online(0);
  std::array<int, aln::cheats::kCheatCount> saved{};
  for (const auto& info : aln::cheats::kCheats) saved[aln::cheats::Index(info.cheat)] = aln::cheats::OffValue(info.cheat);
  saved[aln::cheats::Index(cheat)] = value;
  runtime_cheats_start(saved.data(), saved.size(), kScriptCheats);
}

void TestHandlerMoveSpeed() {
  for (int multiplier : {2, 4}) {
    StartOnly(Cheat::MovementSpeed, multiplier);
    Vm vm;
    vm.Push({F(1.25f)});
    CHECK(vm.Run(kMoveSite) == 0x0b);
    CHECK(AsFloat(vm.stack[0]) == 1.25f * float(multiplier));
    vm.Push({F(0.0f)});
    vm.Run(kMoveSite);
    CHECK(AsFloat(vm.stack[0]) == 0.0f);
    vm.Push({S(5u)});
    vm.Run(kMoveSite);
    CHECK(vm.stack[0] == S(5u));
    Vm enemy(0x77777777u);
    enemy.Push({F(1.0f)});
    enemy.Run(kMoveSite);
    CHECK(AsFloat(enemy.stack[0]) == 1.0f);
  }
  StartOnly(Cheat::MovementSpeed, 1);
  Vm vm;
  vm.Push({F(1.0f)});
  vm.Run(kMoveSite);
  CHECK(AsFloat(vm.stack[0]) == 1.0f);
}


void TestHandlerCooldowns() {
  StartOnly(Cheat::FastCooldowns, 1);
  {
    // Equipment refill: progress on top, the item slot two below; faster, but never a whole charge in one frame.
    Vm vm;
    Table slot;
    slot.Set({{kReplenishRate, 0, F(4.0f)}, {kReloadPhase, 0, F(0.2f)}});
    vm.Push({slot.Value(), 0x0200000000000000ull, F(0.0006f)});
    CHECK(vm.Run(kGrenadeSite) == 0x0b);
    CHECK(AsFloat(vm.stack[2]) > 0.0119f && AsFloat(vm.stack[2]) < 0.0121f);
    vm.Push({slot.Value(), 0x0200000000000000ull, F(0.05f)});
    vm.Run(kGrenadeSite);
    CHECK(AsFloat(vm.stack[2]) == 0.5f);
    vm.Push({vm.health.Value(), 0x0200000000000000ull, F(0.0006f)});
    vm.Run(kGrenadeSite);
    CHECK(AsFloat(vm.stack[2]) == 0.0006f);
    Vm enemy(0x99999999u);
    enemy.Push({slot.Value(), 0x0200000000000000ull, F(0.0006f)});
    enemy.Run(kGrenadeSite);
    CHECK(AsFloat(enemy.stack[2]) == 0.0006f);
  }
  {
    // Ability charge: the "charging" status on top fills a step per check and reaches exactly 1.0, which the game's
    // own `charge_phase == 1.0` test turns into "ready".
    Vm vm;
    Table status, active, rush;
    status.Set({{kChargePhase, 0, F(0.0f)}, {kAbilityState, 0, vm.constants[7]}, {kBulletsPerCharge, 0, I(3)}});
    active.Set({{kChargePhase, 0, F(0.0f)}, {kAbilityState, 0, S(0xac7e0001u)}, {kBulletsPerCharge, 0, I(3)}});
    rush.Set({{kChargePhase, 0, F(0.0f)}, {kAbilityState, 0, vm.constants[7]}});
    int steps = 0;
    runtime_cheats_set_gameplay_fps(60);
    while (AsFloat(status.Field(kChargePhase)) < 1.0f && steps < 100) {
      vm.Push({I(0), status.Value()});
      CHECK(vm.Run(kAbilitySite) == 0x14);
      ++steps;
    }
    CHECK(status.Field(kChargePhase) == F(1.0f) && steps == 30);
    runtime_cheats_set_gameplay_fps(30);
    vm.Push({I(0), active.Value()});
    vm.Run(kAbilitySite);
    vm.Push({I(0), rush.Value()});
    vm.Run(kAbilitySite);
    CHECK(active.Field(kChargePhase) == F(0.0f) && rush.Field(kChargePhase) == F(0.0f));
    Vm enemy(0x99999999u);
    Table other;
    other.Set({{kChargePhase, 0, F(0.0f)}, {kAbilityState, 0, enemy.constants[7]}, {kBulletsPerCharge, 0, I(3)}});
    enemy.Push({I(0), other.Value()});
    enemy.Run(kAbilitySite);
    CHECK(other.Field(kChargePhase) == F(0.0f));
    runtime_cheats_set_online(1);
    status.Field(kChargePhase) = F(0.0f);
    vm.Push({I(0), status.Value()});
    vm.Run(kAbilitySite);
    CHECK(status.Field(kChargePhase) == F(0.0f));
    runtime_cheats_set_online(0);
  }
  {
    // Rush keeps its own cheat.
    Vm vm;
    vm.Push({F(8.0f)});
    vm.Run(kRushSite);
    CHECK(AsFloat(vm.stack[0]) == 8.0f);
  }
}

// Fast Cooldowns over one second of game time at 30 and at 60 FPS gameplay: the same refill and the same ability fill
// time, whether the grenade cap applies or not (the earlier per-frame cap and per-check step doubled them at 60).
void TestCooldownsFrameRateIndependent() {
  StartOnly(Cheat::FastCooldowns, 1);
  for (float rate : {4.0f, 20.0f, 100.0f, 400.0f}) {
    double totals[2] = {};
    for (int i = 0; i < 2; ++i) {
      const int fps = i ? 60 : 30;
      runtime_cheats_set_gameplay_fps(fps);
      Vm vm;
      Table slot;
      slot.Set({{kReplenishRate, 0, F(rate)}, {kReloadPhase, 0, F(0.2f)}});
      for (int frame = 0; frame < fps; ++frame) {
        vm.Push({slot.Value(), 0x0200000000000000ull, F(float(rate / 100.0 / fps))});
        vm.Run(kGrenadeSite);
        const double step = AsFloat(vm.stack[2]);
        CHECK(step > 0.0 && step <= 0.5);
        totals[i] += step;
      }
    }
    const bool same = std::abs(totals[0] - totals[1]) < 1e-3 * std::max(1.0, totals[0]);
    if (!same) std::printf("grenade refill over 1 s, rate %g: 30 FPS %g, 60 FPS %g\n", rate, totals[0], totals[1]);
    CHECK(same);
  }
  for (int fps : {30, 60}) {
    runtime_cheats_set_gameplay_fps(fps);
    Vm vm;
    Table status;
    status.Set({{kChargePhase, 0, F(0.0f)}, {kAbilityState, 0, vm.constants[7]}, {kBulletsPerCharge, 0, I(3)}});
    int steps = 0;
    while (AsFloat(status.Field(kChargePhase)) < 1.0f && steps < 200) {
      vm.Push({I(0), status.Value()});
      vm.Run(kAbilitySite);
      ++steps;
    }
    if (steps != fps / 2) std::printf("ability fill at %d FPS took %d steps\n", fps, steps);
    CHECK(status.Field(kChargePhase) == F(1.0f) && steps == fps / 2);
  }
  runtime_cheats_set_gameplay_fps(30);
  CHECK(runtime_cheats_gameplay_fps() == 30);
  runtime_cheats_set_gameplay_fps(144);
  CHECK(runtime_cheats_gameplay_fps() == 30);
}

// The level check's stack: armor, amount, level cap, amount (int), remainder base, leveled, XP copy, threshold, XP.
struct LevelStack {
  uint64_t xp, threshold, cap;
};

void PushLevelCheck(Vm& vm, const LevelStack& v, uint64_t armor) {
  vm.Push({armor, I(10), v.cap, I(10), I(0), kFalse, v.xp, v.threshold, v.xp});
}

void TestHandlerLevelUp() {
  const int level = int(aln::cheats::Action::LevelUp);
  StartOnly(Cheat::InfiniteHealth, 0);
  {
    Vm vm;
    PushLevelCheck(vm, {I(300), I(1000), I(29)}, vm.armor.Value());
    CHECK(vm.Run(kLevelSite) == 0x14);
    CHECK(vm.stack[8] == I(300));
    vm.Push({I(0)});
    vm.Run(kTickSite);
    CHECK(vm.stack[0] == I(0));

    runtime_cheat_action(level);
    vm.Push({I(0)});
    vm.Run(kTickSite);
    CHECK(vm.stack[0] == I(1));
    vm.Push({I(7)});
    vm.Run(kTickSite);
    CHECK(vm.stack[0] == I(7));
    // A natural level-up in the same pass does not use the request; the next check does.
    PushLevelCheck(vm, {I(1200), I(1000), I(29)}, vm.armor.Value());
    vm.Run(kLevelSite);
    CHECK(vm.stack[8] == I(1200) && runtime_cheat_action_pending(level));
    PushLevelCheck(vm, {I(300), I(1000), I(29)}, vm.armor.Value());
    vm.Run(kLevelSite);
    CHECK(vm.stack[8] == I(1000) && !runtime_cheat_action_pending(level));
    PushLevelCheck(vm, {I(0), I(2000), I(29)}, vm.armor.Value());
    vm.Run(kLevelSite);
    CHECK(vm.stack[8] == I(0));

    runtime_cheat_action(level);
    runtime_cheat_action(level);
    for (int i = 0; i < 2; ++i) {
      PushLevelCheck(vm, {I(0), I(2000), I(29)}, vm.armor.Value());
      vm.Run(kLevelSite);
      CHECK(vm.stack[8] == I(2000));
    }
    CHECK(!runtime_cheat_action_pending(level));

    // At the cap the request is used up and nothing changes.
    vm.armor.Field(kUpgradeLevel) = I(29);
    runtime_cheat_action(level);
    PushLevelCheck(vm, {I(0), I(2000), I(29)}, vm.armor.Value());
    vm.Run(kLevelSite);
    CHECK(vm.stack[8] == I(0) && !runtime_cheat_action_pending(level));
    vm.armor.Field(kUpgradeLevel) = I(1);

    // Another armor table, another player, a remote copy of the player, Online Play: nothing.
    runtime_cheat_action(level);
    PushLevelCheck(vm, {I(0), I(2000), I(29)}, vm.health.Value());
    vm.Run(kLevelSite);
    CHECK(vm.stack[8] == I(0) && runtime_cheat_action_pending(level));
    vm.self.Field(kLocalPlayer) = kFalse;
    PushLevelCheck(vm, {I(0), I(2000), I(29)}, vm.armor.Value());
    vm.Run(kLevelSite);
    CHECK(vm.stack[8] == I(0) && runtime_cheat_action_pending(level));
    vm.self.Field(kLocalPlayer) = kTrue;
    runtime_cheats_set_online(1);
    runtime_cheat_action(level);
    PushLevelCheck(vm, {I(0), I(2000), I(29)}, vm.armor.Value());
    vm.Run(kLevelSite);
    CHECK(vm.stack[8] == I(0));
    runtime_cheats_set_online(0);
  }
}

void TestHandlerAbilityPoints() {
  const int add = int(aln::cheats::Action::AddAbilityPoints);
  StartOnly(Cheat::InfiniteHealth, 0);
  Vm vm;
  // Nothing requested: the count starts at 0 as the game's own.
  vm.Push({I(5), I(1), kTrue, I(99), I(0)});
  vm.Run(kPointsSite);
  CHECK(vm.stack[4] == I(0));
  vm.Push({I(0)});
  vm.Run(kTickSite);
  CHECK(vm.armor.Field(kActivePoints) == I(1) && vm.armor.Field(kPassivePoints) == I(1));

  // One press: +10 shown at once (5 per tree), and every later count of either tree starts 5 higher.
  runtime_cheat_action(add);
  vm.Push({I(0)});
  vm.Run(kTickSite);
  CHECK(vm.armor.Field(kActivePoints) == I(6) && vm.armor.Field(kPassivePoints) == I(6));
  CHECK(!runtime_cheat_action_pending(add));
  vm.Push({I(0)});
  vm.Run(kTickSite);
  CHECK(vm.armor.Field(kActivePoints) == I(6));
  vm.Push({I(5), I(1), kTrue, I(99), I(0)});
  vm.Run(kPointsSite);
  CHECK(vm.stack[4] == I(5));
  vm.Push({I(5), kFalse, I(99), I(0), I(1), I(0)});
  CHECK(vm.Run(kMenuPointsSite) == 0x06);
  CHECK(vm.stack[5] == I(5));

  // A second press adds another 10.
  runtime_cheat_action(add);
  vm.Push({I(0)});
  vm.Run(kTickSite);
  CHECK(vm.armor.Field(kActivePoints) == I(11) && vm.armor.Field(kPassivePoints) == I(11));
  vm.Push({I(5), I(1), kFalse, I(99), I(0)});
  vm.Run(kPointsSite);
  CHECK(vm.stack[4] == I(10));

  // Not the count's start, not a tree flag, not the local player, Online Play: untouched.
  vm.Push({I(5), I(1), kTrue, I(99), I(3)});
  vm.Run(kPointsSite);
  CHECK(vm.stack[4] == I(3));
  vm.Push({I(5), I(1), I(1), I(99), I(0)});
  vm.Run(kPointsSite);
  CHECK(vm.stack[4] == I(0));
  Vm guest(0x77777777u);
  guest.Push({I(5), I(1), kTrue, I(99), I(0)});
  guest.Run(kPointsSite);
  CHECK(guest.stack[4] == I(0));
  runtime_cheats_set_online(1);
  runtime_cheat_action(add);
  vm.Push({I(0)});
  vm.Run(kTickSite);
  CHECK(vm.armor.Field(kActivePoints) == I(11));
  vm.Push({I(5), I(1), kTrue, I(99), I(0)});
  vm.Run(kPointsSite);
  CHECK(vm.stack[4] == I(0));
  runtime_cheats_set_online(0);

  // An unverified build offers no action.
  runtime_cheats_start(nullptr, 0, kScriptCheats & ~kAddPoints);
  runtime_cheat_action(add);
  vm.Push({I(0)});
  vm.Run(kTickSite);
  CHECK(vm.armor.Field(kActivePoints) == I(11));
}


// An enemy machine taking a frame's damage in its health step, with the attacker resolved through the engine:
// slot 1 the local player, 2 its gun, 3 a grenade explosion of that gun, 4 an ability effect of the player, 5 another
// player, 6 an enemy, 7 a hazard with no owner.
struct DamageScene {
  Engine engine;
  Vm vm{0x7777aaaau};
  Table health, hit;

  static constexpr uint64_t kHandle = 0x1000000000000000ull;
  static uint64_t Ref(uint32_t slot) { return kHandle | Engine::Handle(slot, Engine::kScene, 3); }

  explicit DamageScene(uint64_t tag = 0, int attacker_slot = 0, uint64_t attacker_local = kTrue) {
    for (int buffer = 0; buffer < 2; ++buffer) {
      std::vector<Entry> player{{kStateMachine, 0, S(kPlayerHash)}, {kLocalPlayer, 0, attacker_local},
                                {kPlayerIdx, 0, I(attacker_slot)}};
      std::sort(player.begin(), player.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
      engine.tables[1][buffer].Set(player);
      std::vector<Entry> remote{{kStateMachine, 0, S(kPlayerHash)}, {kLocalPlayer, 0, kFalse}, {kPlayerIdx, 0, I(1)}};
      std::sort(remote.begin(), remote.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
      engine.tables[5][buffer].Set(remote);
      engine.tables[6][buffer].Set({{kStateMachine, 0, S(0x6666u)}});
      engine.tables[7][buffer].Set({{kStateMachine, 0, S(0x7777u)}});
    }
    engine.SetOwner(2, Ref(1));
    engine.SetOwner(3, Ref(2));
    engine.SetOwner(4, Ref(1));
    std::memcpy(vm.frame.data() + vm.frame.size() - 0xf0, engine.context.data(), engine.context.size());
    health.Set({{kHitpoints, 0, F(1000.0f)}, {kMinHitpoints, 0, F(0.0f)}});
    std::vector<Entry> self{{kStateMachine, 0, S(0x7777aaaau)},
                            {kTag, 0, tag ? tag : vm.constants[6]},
                            {kHealthComponent, 0, health.Value()},
                            {kLocalPlayer, 0, kFalse}};
    std::sort(self.begin(), self.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
    vm.self.Set(self);
  }

  // The game's own HP step for `damage` this frame from the attacker `from`; returns the HP it writes.
  float Hit(float damage, uint64_t from) {
    hit.Set({{kFrom, 0, from}});
    const float hp = AsFloat(health.Field(kHitpoints)), min = AsFloat(health.Field(kMinHitpoints));
    const float next = std::max(min, hp - std::max(0.0f, damage));
    vm.Push({F(damage), I(0), I(0), hit.Value(), S(0x77u), I(0), F(next), health.Value()});
    CHECK(vm.Run(kDamageSite) == 0x14);
    health.Field(kHitpoints) = vm.stack[6];
    return AsFloat(vm.stack[6]);
  }
};

void TestHandlerDamage() {
  for (const int multiplier : {2, 4, 6, 10, 100}) {
    StartOnly(Cheat::DamageMultiplier, multiplier);
    DamageScene gun;
    CHECK(gun.Hit(1.0f, DamageScene::Ref(2)) == std::max(0.0f, 1000.0f - float(multiplier)));
  }
  StartOnly(Cheat::DamageMultiplier, 4);
  {
    // A player's gun, a revolver or shotgun (the same weapon machine), a grenade of that gun, an ability effect.
    DamageScene scene;
    CHECK(scene.Hit(100.0f, DamageScene::Ref(2)) == 600.0f);
    CHECK(scene.Hit(50.0f, DamageScene::Ref(3)) == 400.0f);
    CHECK(scene.Hit(25.0f, DamageScene::Ref(4)) == 300.0f);
    CHECK(scene.Hit(10.0f, DamageScene::Ref(1)) == 260.0f);
    // Lethal: 300 HP, a 100 hit at 4x leaves 0, as one hit; never below the component's minimum.
    scene.health.Field(kHitpoints) = F(300.0f);
    CHECK(scene.Hit(100.0f, DamageScene::Ref(2)) == 0.0f);
    scene.health.Field(kHitpoints) = F(300.0f);
    scene.health.Field(kMinHitpoints) = F(50.0f);
    CHECK(scene.Hit(100.0f, DamageScene::Ref(2)) == 50.0f);
    scene.health.Field(kMinHitpoints) = F(0.0f);
    scene.health.Field(kHitpoints) = F(1000.0f);
    // Other attackers keep the game's own loss.
    CHECK(scene.Hit(100.0f, DamageScene::Ref(6)) == 900.0f);
    CHECK(scene.Hit(100.0f, DamageScene::Ref(7)) == 800.0f);
    CHECK(scene.Hit(100.0f, DamageScene::Ref(5)) == 700.0f);
    CHECK(scene.Hit(100.0f, 0x0200000000000000ull) == 600.0f);
    CHECK(scene.Hit(100.0f, DamageScene::kHandle | Engine::Handle(1, Engine::kScene, 4)) == 500.0f);
    CHECK(scene.Hit(0.0f, DamageScene::Ref(2)) == 500.0f);
  }
  {
    // A target that is no enemy: a minion or a dead alien; and a player taking damage keeps the game's loss.
    DamageScene minion(S(0x51110u));
    CHECK(minion.Hit(100.0f, DamageScene::Ref(2)) == 900.0f);
    Vm player;
    Table h;
    h.Set({{kHitpoints, 0, F(100.0f)}, {kMinHitpoints, 0, F(0.0f)}});
    player.self.Field(kHealthComponent) = h.Value();
    Table hit;
    hit.Set({{kFrom, 0, DamageScene::Ref(1)}});
    player.Push({F(10.0f), I(0), I(0), hit.Value(), S(0x77u), I(0), F(90.0f), h.Value()});
    player.Run(kDamageSite);
    CHECK(AsFloat(player.stack[6]) == 90.0f);
  }
  {
    // A stack that is not the health step's is left alone.
    DamageScene scene;
    Table other;
    other.Set({{kHitpoints, 0, F(1000.0f)}, {kMinHitpoints, 0, F(0.0f)}});
    scene.hit.Set({{kFrom, 0, DamageScene::Ref(2)}});
    scene.vm.Push({F(100.0f), I(0), I(0), scene.hit.Value(), S(0x77u), I(0), F(900.0f), other.Value()});
    scene.vm.Run(kDamageSite);
    CHECK(AsFloat(scene.vm.stack[6]) == 900.0f);
    scene.vm.Push({F(100.0f), I(0), I(0), scene.hit.Value(), S(0x77u), I(0), F(950.0f), scene.health.Value()});
    scene.vm.Run(kDamageSite);
    CHECK(AsFloat(scene.vm.stack[6]) == 950.0f);
  }
  {
    DamageScene scene;
    script_resolver_set_verified(0);
    CHECK(scene.Hit(100.0f, DamageScene::Ref(2)) == 900.0f);
    script_resolver_set_verified(1);
    runtime_cheats_set_online(1);
    CHECK(scene.Hit(100.0f, DamageScene::Ref(2)) == 800.0f);
    StartOnly(Cheat::DamageMultiplier, 4);
    runtime_cheats_set_supported(kScriptCheats & ~kDamage);
    CHECK(scene.Hit(100.0f, DamageScene::Ref(2)) == 700.0f);
    StartOnly(Cheat::DamageMultiplier, 1);
    CHECK(scene.Hit(100.0f, DamageScene::Ref(2)) == 600.0f);
  }
}

// Four local players. A seat is the raw `player_idx` and `is_local_player` values of a player machine; 0 removes the field.
struct Seat {
  uint64_t index, local;
};
Seat LocalSeat(int slot) { return {I(slot), kTrue}; }
Seat NonLocalSeat(int slot) { return {I(slot), kFalse}; }

void ApplySeat(Table& table, const Seat& seat) {
  std::vector<Entry> entries;
  for (const Entry& e : table.entries) {
    if (e.hash != kPlayerIdx && e.hash != kLocalPlayer) entries.push_back(e);
  }
  if (seat.index) entries.push_back({kPlayerIdx, 0, seat.index});
  if (seat.local) entries.push_back({kLocalPlayer, 0, seat.local});
  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
  table.Set(entries);
}

void ApplySeat(Engine& engine, const Seat& seat) {
  ApplySeat(engine.tables[1][0], seat);
  ApplySeat(engine.tables[1][1], seat);
}

void StartAllOn() {
  runtime_cheats_set_online(0);
  std::array<int, aln::cheats::kCheatCount> saved{};
  for (const auto& info : aln::cheats::kCheats) saved[aln::cheats::Index(info.cheat)] = info.choices.back().value;
  saved[aln::cheats::Index(Cheat::MovementSpeed)] = 2;
  saved[aln::cheats::Index(Cheat::DamageMultiplier)] = 4;
  runtime_cheats_start(saved.data(), saved.size(), kScriptCheats);
}

const uint64_t kWeaponOwner = 0x1000000000000000ull | Engine::Handle(1, Engine::kScene, 3);

// Whether each cheat changed the game's value for a player machine (or a weapon, or an attacker) with this seat.
bool HealthChanged(const Seat& seat) {
  Vm vm;
  ApplySeat(vm.self, seat);
  vm.Push({F(60.0f), vm.health.Value()});
  vm.Run(kHealthSite);
  return AsFloat(vm.stack[0]) == 100.0f;
}

bool RushChanged(const Seat& seat) {
  Vm vm;
  ApplySeat(vm.self, seat);
  vm.Push({F(8.0f)});
  vm.Run(kRushSite);
  return AsFloat(vm.stack[0]) == 0.0f;
}

bool MovementChanged(const Seat& seat) {
  Vm vm;
  ApplySeat(vm.self, seat);
  vm.Push({F(1.25f)});
  vm.Run(kMoveSite);
  return AsFloat(vm.stack[0]) == 2.5f;
}

bool GrenadeChanged(const Seat& seat) {
  Vm vm;
  ApplySeat(vm.self, seat);
  Table slot;
  slot.Set({{kReplenishRate, 0, F(4.0f)}, {kReloadPhase, 0, F(0.2f)}});
  vm.Push({slot.Value(), 0x0200000000000000ull, F(0.0006f)});
  vm.Run(kGrenadeSite);
  return AsFloat(vm.stack[2]) > 0.0119f;
}

bool AbilityChanged(const Seat& seat) {
  Vm vm;
  ApplySeat(vm.self, seat);
  Table status;
  status.Set({{kChargePhase, 0, F(0.0f)}, {kAbilityState, 0, vm.constants[7]}, {kBulletsPerCharge, 0, I(3)}});
  vm.Push({I(0), status.Value()});
  vm.Run(kAbilitySite);
  return AsFloat(status.Field(kChargePhase)) > 0.0f;
}

bool AmmoChanged(const Seat& seat) {
  Weapon weapon(kWeaponOwner);
  ApplySeat(weapon.engine, seat);
  return weapon.Fire(I(11)) == I(12);
}

bool DamageChanged(const Seat& seat) {
  DamageScene scene;
  ApplySeat(scene.engine, seat);
  return scene.Hit(100.0f, DamageScene::Ref(2)) == 600.0f;
}

struct Probe {
  const char* name;
  bool (*changed)(const Seat&);
};
constexpr Probe kProbes[] = {{"health", HealthChanged},   {"rush", RushChanged},       {"movement", MovementChanged},
                             {"grenade", GrenadeChanged}, {"ability", AbilityChanged}, {"ammo", AmmoChanged},
                             {"damage", DamageChanged}};

void TestClassification() {
  using aln::cheats::UnitKind;
  Vm vm;
  const uint64_t self = reinterpret_cast<uint64_t>(&vm.self);
  const uint64_t player = vm.constants[1];
  const auto kind = [&](const Seat& seat, int* slot = nullptr) {
    ApplySeat(vm.self, seat);
    return script_classify_player(self, player, slot);
  };
  for (int slot = 0; slot < 4; ++slot) {
    int found = -2;
    CHECK(kind(LocalSeat(slot), &found) == int(UnitKind::LocalHuman) && found == slot);
    CHECK(kind(NonLocalSeat(slot), &found) == int(UnitKind::NonLocalPlayer) && found == slot);
  }
  // An empty or unreadable seat, an invalid slot and an unknown owner are never local.
  CHECK(kind({0, kTrue}) == int(UnitKind::Unknown));
  CHECK(kind({I(4), kTrue}) == int(UnitKind::Unknown));
  CHECK(kind({I(-1), kTrue}) == int(UnitKind::Unknown));
  CHECK(kind({I(100), kTrue}) == int(UnitKind::Unknown));
  CHECK(kind({F(1.0f), kTrue}) == int(UnitKind::Unknown));
  CHECK(kind({S(7u), kTrue}) == int(UnitKind::Unknown));
  CHECK(kind({I(0), 0}) == int(UnitKind::Unknown));
  CHECK(kind({I(0), I(1)}) == int(UnitKind::Unknown));
  CHECK(kind({I(0), 0x0200000000000000ull}) == int(UnitKind::Unknown));
  CHECK(kind({0, 0}) == int(UnitKind::Unknown));
  // A machine that is not the player, a stale or missing table.
  ApplySeat(vm.self, LocalSeat(1));
  CHECK(script_classify_player(self, S(0x1234u), nullptr) == int(UnitKind::Other));
  CHECK(script_classify_player(0, player, nullptr) == int(UnitKind::Other));
  Vm stale;
  stale.self.Field(kStateMachine) = 0x0200000000000000ull;
  CHECK(script_classify_player(reinterpret_cast<uint64_t>(&stale.self), player, nullptr) == int(UnitKind::Other));
}

void TestFourLocalPlayersGlobalCheats() {
  StartAllOn();
  for (const Probe& probe : kProbes) {
    for (int slot = 0; slot < 4; ++slot) {
      if (!probe.changed(LocalSeat(slot))) std::printf("  %s: local slot %d\n", probe.name, slot);
      CHECK(probe.changed(LocalSeat(slot)));
      if (probe.changed(NonLocalSeat(slot))) std::printf("  %s: non-local slot %d\n", probe.name, slot);
      CHECK(!probe.changed(NonLocalSeat(slot)));
    }
    for (const Seat& seat : {Seat{0, kTrue}, Seat{I(4), kTrue}, Seat{I(-1), kTrue}, Seat{I(0), 0}, Seat{I(0), I(1)}, Seat{0, 0}}) {
      CHECK(!probe.changed(seat));
    }
  }
  // Enemies and other machines that share the code stay as the game made them.
  Vm enemy(0x22222222u);
  enemy.Push({F(60.0f), enemy.health.Value()});
  enemy.Run(kHealthSite);
  CHECK(AsFloat(enemy.stack[0]) == 60.0f);
  Vm enemy_move(0x77777777u);
  enemy_move.Push({F(1.0f)});
  enemy_move.Run(kMoveSite);
  CHECK(AsFloat(enemy_move.stack[0]) == 1.0f);
}

void TestMixedSeats() {
  StartAllOn();
  // P1 and P2 local, P3 AI, P4 remote (neither has the local flag).
  const std::array<Seat, 4> seats = {LocalSeat(0), LocalSeat(1), NonLocalSeat(2), NonLocalSeat(3)};
  for (const Probe& probe : kProbes) {
    for (size_t i = 0; i < seats.size(); ++i) {
      CHECK(probe.changed(seats[i]) == (i < 2));
    }
  }
  runtime_cheats_set_online(1);
  for (const Probe& probe : kProbes) {
    for (const Seat& seat : seats) CHECK(!probe.changed(seat));
    for (int slot = 0; slot < 4; ++slot) CHECK(!probe.changed(LocalSeat(slot)));
  }
  runtime_cheats_set_online(0);
  for (const Probe& probe : kProbes) {
    for (int slot = 0; slot < 4; ++slot) CHECK(!probe.changed(LocalSeat(slot)));
  }
}

void TestDamageSources() {
  StartAllOn();
  for (int slot = 0; slot < 4; ++slot) {
    DamageScene scene(0, slot, kTrue);
    CHECK(scene.Hit(100.0f, DamageScene::Ref(2)) == 600.0f);
    CHECK(scene.Hit(50.0f, DamageScene::Ref(3)) == 400.0f);
    CHECK(scene.Hit(25.0f, DamageScene::Ref(1)) == 300.0f);
    DamageScene remote(0, slot, kFalse);
    CHECK(remote.Hit(100.0f, DamageScene::Ref(2)) == 900.0f);
    CHECK(remote.Hit(100.0f, DamageScene::Ref(1)) == 800.0f);
  }
  DamageScene scene;
  CHECK(scene.Hit(100.0f, DamageScene::Ref(6)) == 900.0f);
  CHECK(scene.Hit(100.0f, DamageScene::Ref(5)) == 800.0f);
  CHECK(scene.Hit(100.0f, DamageScene::Ref(7)) == 700.0f);
}

void TestWeaponOwners() {
  StartAllOn();
  for (int slot = 0; slot < 4; ++slot) {
    Weapon local(kWeaponOwner, slot, kTrue);
    CHECK(local.Fire(I(11)) == I(12));
    Weapon remote(kWeaponOwner, slot, kFalse);
    CHECK(remote.Fire(I(11)) == I(11));
  }
  Weapon enemy(0x1000000000000000ull | Engine::Handle(6, Engine::kScene, 3));
  CHECK(enemy.Fire(I(11)) == I(11));
  Weapon unowned(0x0200000000000000ull);
  CHECK(unowned.Fire(I(11)) == I(11));
  Weapon stale(0x1000000000000000ull | Engine::Handle(1, Engine::kScene, 4));
  CHECK(stale.Fire(I(11)) == I(11));
  Weapon unknown(kWeaponOwner);
  ApplySeat(unknown.engine, {0, 0});
  CHECK(unknown.Fire(I(11)) == I(11));
}

// Level Up and Add XP Multiplier reach every local human once. A party is four machines; a slot is either a local human,
// a non-local player (remote or AI), unreadable, or absent (never runs).
enum class Member { Local, NonLocal, Unreadable, Absent };

struct Party {
  std::array<Vm, 4> p;
  std::array<Member, 4> member;

  explicit Party(std::array<Member, 4> kinds) : member(kinds) {
    for (int slot = 0; slot < 4; ++slot) {
      Seat seat = LocalSeat(slot);
      if (kinds[size_t(slot)] == Member::NonLocal) seat = NonLocalSeat(slot);
      if (kinds[size_t(slot)] == Member::Unreadable) seat = {0, 0};
      ApplySeat(p[size_t(slot)].self, seat);
    }
  }

  bool Runs(int slot) const { return member[size_t(slot)] != Member::Absent; }
  void Tick(int slot) {
    if (!Runs(slot)) return;
    p[size_t(slot)].Push({I(0)});
    p[size_t(slot)].Run(kTickSite);
  }
  void TickAll() {
    for (int slot = 0; slot < 4; ++slot) Tick(slot);
  }
  // One game frame of a player: the XP tick, then the level check. True when the check raised the XP to the threshold.
  bool LevelFrame(int slot) {
    if (!Runs(slot)) return false;
    Tick(slot);
    Vm& vm = p[size_t(slot)];
    PushLevelCheck(vm, {I(0), I(2000), I(29)}, vm.armor.Value());
    vm.Run(kLevelSite);
    return vm.stack[8] == I(2000);
  }
  int Multiplier(int slot) { return int(AsFloat(p[size_t(slot)].money.Field(kPocketMultiplier))); }
  void SetMultiplier(int slot, float value) { p[size_t(slot)].money.Field(kPocketMultiplier) = F(value); }
};

const int kLevelAction = int(aln::cheats::Action::LevelUp);
const int kXpAction = int(aln::cheats::Action::AddXpMultiplier);
int64_t g_now_ms = 1000;
int64_t FakeNow() { return g_now_ms; }

constexpr std::array<Member, 4> kAllLocal = {Member::Local, Member::Local, Member::Local, Member::Local};

// Each slot of `order` runs `frames` frames; returns how many times each slot's level check applied the action.
std::array<int, 4> RunLevelFrames(Party& party, std::initializer_list<int> order, int frames = 3) {
  std::array<int, 4> applied{};
  for (int frame = 0; frame < frames; ++frame) {
    for (const int slot : order) applied[size_t(slot)] += party.LevelFrame(slot) ? 1 : 0;
  }
  return applied;
}

void StartRounds() {
  StartOnly(Cheat::InfiniteHealth, 0);
  runtime_cheats_set_clock(FakeNow);
  g_now_ms = 1000;
}

void TestLevelUpRounds() {
  using Counts = std::array<int, 4>;
  StartRounds();
  {
    Party party({Member::Local, Member::Absent, Member::Absent, Member::Absent});
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0x1u);
    CHECK((RunLevelFrames(party, {0}) == Counts{1, 0, 0, 0}));
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0 && !runtime_cheat_action_pending(kLevelAction));
  }
  StartRounds();
  {
    Party party({Member::Local, Member::Local, Member::Absent, Member::Absent});
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0x3u);
    CHECK((RunLevelFrames(party, {0, 1}) == Counts{1, 1, 0, 0}));
    CHECK(!runtime_cheat_action_pending(kLevelAction));
  }
  StartRounds();
  {
    Party party(kAllLocal);
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0xfu);
    CHECK((RunLevelFrames(party, {3, 1, 0, 2}) == Counts{1, 1, 1, 1}));
    CHECK(!runtime_cheat_action_pending(kLevelAction));
    // A second press is a second level, once more for each.
    runtime_cheat_action(kLevelAction);
    CHECK((RunLevelFrames(party, {1, 0, 3, 2}) == Counts{1, 1, 1, 1}));
  }
  StartRounds();
  {
    // P1 runs many frames before anyone else: one level for P1, the others stay pending.
    Party party(kAllLocal);
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    CHECK((RunLevelFrames(party, {0}, 100) == Counts{1, 0, 0, 0}));
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0xeu);
    CHECK((RunLevelFrames(party, {2, 3, 1}) == Counts{0, 1, 1, 1}));
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0);
  }
  StartRounds();
  {
    // P3 is at the level cap: it is handled without a level, the others level normally.
    Party party(kAllLocal);
    party.p[2].armor.Field(kUpgradeLevel) = I(29);
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    CHECK((RunLevelFrames(party, {0, 1, 2, 3}) == Counts{1, 1, 0, 1}));
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0 && party.p[2].armor.Field(kUpgradeLevel) == I(29));
  }
  StartRounds();
  {
    // Remote or AI, unreadable and absent slots never take part.
    Party party({Member::Local, Member::NonLocal, Member::Unreadable, Member::Absent});
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0x1u);
    CHECK((RunLevelFrames(party, {3, 2, 1, 0}) == Counts{1, 0, 0, 0}));
    CHECK(!runtime_cheat_action_pending(kLevelAction));
  }
  StartRounds();
  {
    // A slot that stops running is dropped from the round; the others still finish it.
    Party party(kAllLocal);
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    g_now_ms += 300;
    party.Tick(0);
    party.Tick(1);
    g_now_ms += 300;
    CHECK((RunLevelFrames(party, {0, 1}) == Counts{1, 1, 0, 0}));
    CHECK(!runtime_cheat_action_pending(kLevelAction));
    // Only slots seen recently join the next press.
    runtime_cheat_action(kLevelAction);
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0x3u);
    runtime_cheat_clear_actions();
  }
  StartRounds();
  {
    // Online Play: a press is refused, and a round in progress is dropped for the slots still pending.
    Party party(kAllLocal);
    party.TickAll();
    runtime_cheats_set_online(1);
    runtime_cheat_action(kLevelAction);
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0);
    CHECK((RunLevelFrames(party, {0, 1, 2, 3}) == Counts{0, 0, 0, 0}));
    runtime_cheats_set_online(0);
    StartRounds();
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    CHECK(party.LevelFrame(0) && runtime_cheat_action_slots(kLevelAction) == 0xeu);
    runtime_cheats_set_online(1);
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0 && !runtime_cheat_action_pending(kLevelAction));
    runtime_cheats_set_online(0);
    CHECK((RunLevelFrames(party, {1, 2, 3, 0}) == Counts{0, 0, 0, 0}));
  }
  StartRounds();
  {
    // A new session clears the round.
    Party party(kAllLocal);
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    CHECK(party.LevelFrame(0));
    runtime_cheats_start(nullptr, 0, kScriptCheats);
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0);
    CHECK((RunLevelFrames(party, {1, 2, 3}) == Counts{0, 0, 0, 0}));
  }
}

void TestXpMultiplierRounds() {
  StartRounds();
  {
    Party party({Member::Local, Member::Absent, Member::Absent, Member::Absent});
    party.TickAll();
    runtime_cheat_action(kXpAction);
    CHECK(runtime_cheat_action_slots(kXpAction) == 0x1u);
    party.TickAll();
    CHECK(party.Multiplier(0) == 4 && !runtime_cheat_action_pending(kXpAction));
    for (int i = 0; i < 20; ++i) party.TickAll();
    CHECK(party.Multiplier(0) == 4);
  }
  StartRounds();
  {
    Party party({Member::Local, Member::Local, Member::Absent, Member::Absent});
    party.SetMultiplier(0, 3.0f);
    party.SetMultiplier(1, 5.0f);
    party.TickAll();
    runtime_cheat_action(kXpAction);
    CHECK(runtime_cheat_action_slots(kXpAction) == 0x3u);
    party.Tick(1);
    CHECK(party.Multiplier(1) == 6 && party.Multiplier(0) == 3 && runtime_cheat_action_slots(kXpAction) == 0x1u);
    party.Tick(0);
    CHECK(party.Multiplier(0) == 4 && party.Multiplier(1) == 6 && !runtime_cheat_action_pending(kXpAction));
  }
  StartRounds();
  {
    // Four players keep their own multipliers and their own cap: only a value past the cap raises it.
    Party party(kAllLocal);
    const float start[4] = {3.0f, 5.0f, 2.0f, 10.0f};
    for (int slot = 0; slot < 4; ++slot) party.SetMultiplier(slot, start[slot]);
    party.TickAll();
    runtime_cheat_action(kXpAction);
    CHECK(runtime_cheat_action_slots(kXpAction) == 0xfu);
    for (const int slot : {2, 0, 3, 1}) {
      for (int i = 0; i < 50; ++i) party.Tick(slot);
    }
    CHECK(party.Multiplier(0) == 4 && party.Multiplier(1) == 6 && party.Multiplier(2) == 3 && party.Multiplier(3) == 11);
    CHECK(AsFloat(party.p[0].money.Field(kPocketMax)) == 5.0f && party.p[0].money.Field(kPocketIsMax) == kFalse);
    CHECK(AsFloat(party.p[2].money.Field(kPocketMax)) == 5.0f && party.p[2].money.Field(kPocketIsMax) == kFalse);
    CHECK(AsFloat(party.p[1].money.Field(kPocketMax)) == 6.0f && party.p[1].money.Field(kPocketIsMax) == kTrue);
    CHECK(AsFloat(party.p[3].money.Field(kPocketMax)) == 11.0f && party.p[3].money.Field(kPocketIsMax) == kTrue);
    CHECK(!runtime_cheat_action_pending(kXpAction));
  }
  StartRounds();
  {
    Party party({Member::Local, Member::NonLocal, Member::Unreadable, Member::Absent});
    party.TickAll();
    runtime_cheat_action(kXpAction);
    CHECK(runtime_cheat_action_slots(kXpAction) == 0x1u);
    for (int i = 0; i < 3; ++i) {
      for (const int slot : {3, 2, 1, 0}) party.Tick(slot);
    }
    CHECK(party.Multiplier(0) == 4 && party.Multiplier(1) == 3 && party.Multiplier(2) == 3 && party.Multiplier(3) == 3);
  }
  StartRounds();
  {
    // A slot is served only once its own multiplier was raised: a slot that cannot take it stays pending.
    Party party(kAllLocal);
    party.p[2].money.Field(kUsePocket) = kTrue;
    party.TickAll();
    runtime_cheat_action(kXpAction);
    party.TickAll();
    CHECK(party.Multiplier(0) == 4 && party.Multiplier(1) == 4 && party.Multiplier(2) == 3 && party.Multiplier(3) == 4);
    CHECK(runtime_cheat_action_slots(kXpAction) == 0x4u);
    runtime_cheat_clear_actions();
    CHECK(runtime_cheat_action_slots(kXpAction) == 0);
  }
  StartRounds();
  {
    // One press of each action: neither touches the other's round.
    Party party(kAllLocal);
    party.TickAll();
    runtime_cheat_action(kLevelAction);
    CHECK(runtime_cheat_action_slots(kXpAction) == 0 && runtime_cheat_action_slots(kLevelAction) == 0xfu);
    party.TickAll();
    CHECK(party.Multiplier(0) == 3 && party.Multiplier(3) == 3 && runtime_cheat_action_slots(kLevelAction) == 0xfu);
    runtime_cheat_action(kXpAction);
    CHECK(runtime_cheat_action_slots(kXpAction) == 0xfu && runtime_cheat_action_slots(kLevelAction) == 0xfu);
    CHECK(party.LevelFrame(0) && party.Multiplier(0) == 4);
    CHECK(runtime_cheat_action_slots(kLevelAction) == 0xeu && runtime_cheat_action_slots(kXpAction) == 0xeu);
    runtime_cheat_clear_actions();
  }
  StartRounds();
  {
    // Online Play refuses a press, and drops the slots still pending of a round in progress.
    Party party(kAllLocal);
    party.TickAll();
    runtime_cheats_set_online(1);
    runtime_cheat_action(kXpAction);
    party.TickAll();
    CHECK(party.Multiplier(0) == 3 && party.Multiplier(3) == 3 && runtime_cheat_action_slots(kXpAction) == 0);
    runtime_cheats_set_online(0);
    StartRounds();
    party.TickAll();
    runtime_cheat_action(kXpAction);
    party.Tick(0);
    CHECK(party.Multiplier(0) == 4 && runtime_cheat_action_slots(kXpAction) == 0xeu);
    runtime_cheats_set_online(1);
    CHECK(runtime_cheat_action_slots(kXpAction) == 0);
    runtime_cheats_set_online(0);
    party.TickAll();
    CHECK(party.Multiplier(0) == 4 && party.Multiplier(1) == 3 && party.Multiplier(2) == 3 && party.Multiplier(3) == 3);
  }
  StartRounds();
  {
    Party party(kAllLocal);
    party.TickAll();
    runtime_cheat_action(kXpAction);
    party.Tick(1);
    runtime_cheats_start(nullptr, 0, kScriptCheats);
    CHECK(runtime_cheat_action_slots(kXpAction) == 0);
    party.TickAll();
    CHECK(party.Multiplier(0) == 3 && party.Multiplier(1) == 4 && party.Multiplier(2) == 3);
  }
}

// Add 10 Ability Points stays a Player 1 action; a change to that is deliberate.
void TestAbilityPointsPlayerOne() {
  const int add = int(aln::cheats::Action::AddAbilityPoints);
  StartRounds();
  Party party(kAllLocal);
  party.TickAll();
  runtime_cheat_action(add);
  for (const int slot : {3, 2, 1}) {
    party.Tick(slot);
    CHECK(party.p[size_t(slot)].armor.Field(kActivePoints) == I(1) && runtime_cheat_action_pending(add));
  }
  party.Tick(0);
  CHECK(party.p[0].armor.Field(kActivePoints) == I(6) && party.p[0].armor.Field(kPassivePoints) == I(6));
  CHECK(!runtime_cheat_action_pending(add) && runtime_cheat_points_bonus() == 5);
  for (int slot = 0; slot < 4; ++slot) {
    party.p[size_t(slot)].Push({I(5), I(1), kTrue, I(99), I(0)});
    party.p[size_t(slot)].Run(kPointsSite);
    CHECK(party.p[size_t(slot)].stack[4] == I(slot == 0 ? 5 : 0));
  }
  runtime_cheats_start(nullptr, 0, kScriptCheats);
  runtime_cheat_action(add);
  ApplySeat(party.p[0].self, NonLocalSeat(0));
  party.TickAll();
  CHECK(runtime_cheat_action_pending(add) && party.p[1].armor.Field(kActivePoints) == I(1));
  runtime_cheat_clear_actions();
}

// Four local humans with Online Play on: every cheat Off, every action refused.
void TestFourPlayersOnline() {
  const int add = int(aln::cheats::Action::AddAbilityPoints);
  StartAllOn();
  runtime_cheats_set_online(1);
  Party party(kAllLocal);
  party.TickAll();
  for (const int action : {kLevelAction, kXpAction, add}) {
    runtime_cheat_action(action);
    CHECK(!runtime_cheat_action_pending(action));
  }
  for (int frame = 0; frame < 3; ++frame) {
    for (int slot = 0; slot < 4; ++slot) {
      CHECK(!party.LevelFrame(slot));
      CHECK(party.Multiplier(slot) == 3 && party.p[size_t(slot)].armor.Field(kActivePoints) == I(1));
    }
  }
  for (const auto& info : aln::cheats::kCheats) CHECK(runtime_cheat_value(int(info.cheat)) == aln::cheats::OffValue(info.cheat));
  for (const Probe& probe : kProbes) {
    for (int slot = 0; slot < 4; ++slot) CHECK(!probe.changed(LocalSeat(slot)));
  }
  runtime_cheats_set_online(0);
}

void TestConfiguredMultipliers() {
  for (const int multiplier : {2, 4}) {
    StartOnly(Cheat::MovementSpeed, multiplier);
    for (int slot = 0; slot < 4; ++slot) {
      Vm local;
      ApplySeat(local.self, LocalSeat(slot));
      local.Push({F(1.25f)});
      local.Run(kMoveSite);
      CHECK(AsFloat(local.stack[0]) == 1.25f * float(multiplier));
      Vm remote;
      ApplySeat(remote.self, NonLocalSeat(slot));
      remote.Push({F(1.25f)});
      remote.Run(kMoveSite);
      CHECK(AsFloat(remote.stack[0]) == 1.25f);
    }
  }
  StartOnly(Cheat::MovementSpeed, 1);
  for (int slot = 0; slot < 4; ++slot) CHECK(!MovementChanged(LocalSeat(slot)));
  for (const int multiplier : {2, 4, 6, 10, 100}) {
    StartOnly(Cheat::DamageMultiplier, multiplier);
    for (int slot = 0; slot < 4; ++slot) {
      DamageScene local(0, slot, kTrue);
      CHECK(local.Hit(1.0f, DamageScene::Ref(2)) == std::max(0.0f, 1000.0f - float(multiplier)));
      DamageScene remote(0, slot, kFalse);
      CHECK(remote.Hit(1.0f, DamageScene::Ref(2)) == 999.0f);
    }
  }
}

void TestActionsUnderOnline() {
  const int add = int(aln::cheats::Action::AddAbilityPoints), level = int(aln::cheats::Action::LevelUp),
            xp = int(aln::cheats::Action::AddXpMultiplier);
  StartOnly(Cheat::InfiniteHealth, 0);
  Vm p1;
  runtime_cheat_action(add);
  p1.Push({I(0)});
  p1.Run(kTickSite);
  CHECK(!runtime_cheat_action_pending(add));
  CHECK(runtime_cheat_points_bonus() == 5);

  // Online Play drops what was pending and the granted bonus, and refuses new requests.
  runtime_cheat_action(xp);
  runtime_cheat_action(level);
  runtime_cheats_set_online(1);
  CHECK(runtime_cheat_points_bonus() == 0);
  runtime_cheat_action(add);
  CHECK(!runtime_cheat_action_pending(xp) && !runtime_cheat_action_pending(level) && !runtime_cheat_action_pending(add));
  runtime_cheats_set_online(0);
  CHECK(!runtime_cheat_action_pending(xp) && !runtime_cheat_action_pending(level) && runtime_cheat_points_bonus() == 0);
  Vm after;
  after.Push({I(0)});
  after.Run(kTickSite);
  CHECK(after.stack[0] == I(0) && int(AsFloat(after.money.Field(kPocketMultiplier))) == 3);
  after.Push({I(5), I(1), kTrue, I(99), I(0)});
  after.Run(kPointsSite);
  CHECK(after.stack[4] == I(0));

  // A press made while Online Play is on never executes later.
  runtime_cheats_set_online(1);
  runtime_cheat_action(xp);
  runtime_cheat_action(level);
  runtime_cheat_action(add);
  runtime_cheats_set_online(0);
  after.Push({I(0)});
  after.Run(kTickSite);
  CHECK(after.stack[0] == I(0) && int(AsFloat(after.money.Field(kPocketMultiplier))) == 3);

  // A new session starts with no bonus.
  runtime_cheat_action(add);
  after.Push({I(0)});
  after.Run(kTickSite);
  CHECK(runtime_cheat_points_bonus() == 5);
  runtime_cheats_start(nullptr, 0, kScriptCheats);
  CHECK(runtime_cheat_points_bonus() == 0);
}

void TestOnlineLockout() {
  std::array<int, aln::cheats::kCheatCount> on{};
  for (const auto& info : aln::cheats::kCheats) on[aln::cheats::Index(info.cheat)] = info.choices.back().value;
  // Saved values cannot bypass it.
  runtime_cheats_set_online(1);
  runtime_cheats_start(on.data(), on.size(), kScriptCheats);
  for (const auto& info : aln::cheats::kCheats) CHECK(runtime_cheat_value(int(info.cheat)) == aln::cheats::OffValue(info.cheat));
  // Neither can session changes, in any direction.
  for (const auto& info : aln::cheats::kCheats) {
    for (const int direction : {0, 1, -1}) CHECK(runtime_cheat_change(int(info.cheat), direction) == aln::cheats::OffValue(info.cheat));
  }
  for (const Probe& probe : kProbes) {
    for (int slot = 0; slot < 4; ++slot) CHECK(!probe.changed(LocalSeat(slot)));
  }
  // Turning it on drops a session that was already running.
  runtime_cheats_set_online(0);
  runtime_cheats_start(nullptr, 0, kScriptCheats);
  runtime_cheat_change(int(Cheat::InfiniteHealth), 0);
  runtime_cheat_change(int(Cheat::DamageMultiplier), 0);
  CHECK(runtime_cheat_value(int(Cheat::InfiniteHealth)) == 1 && runtime_cheat_value(int(Cheat::DamageMultiplier)) == 2);
  runtime_cheats_set_online(1);
  CHECK(runtime_cheat_value(int(Cheat::InfiniteHealth)) == 0 && runtime_cheat_value(int(Cheat::DamageMultiplier)) == 1);
  runtime_cheats_set_online(0);
  CHECK(runtime_cheat_value(int(Cheat::InfiniteHealth)) == 0 && !runtime_cheat_overridden(int(Cheat::InfiniteHealth)));

  // Hooks are not installed under Online Play, and only for a build with verified sites.
  for (const char* build : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    runtime_cheats_set_online(0);
    CHECK(runtime_cheats_hooks_wanted(build) == 1);
    runtime_cheats_set_online(1);
    CHECK(runtime_cheats_hooks_wanted(build) == 0);
  }
  runtime_cheats_set_online(0);
  CHECK(runtime_cheats_hooks_wanted(nullptr) == 0 && runtime_cheats_hooks_wanted("") == 0 &&
        runtime_cheats_hooks_wanted("CUSA99999-9.99") == 0);

  // The runtime's own answer to "may a cheat change this unit" is the same under Online Play.
  using aln::cheats::UnitKind;
  for (const UnitKind kind : {UnitKind::Unknown, UnitKind::Other, UnitKind::Enemy, UnitKind::NonLocalPlayer, UnitKind::LocalHuman}) {
    CHECK(runtime_cheat_unit_applies(int(kind)) == (kind == UnitKind::LocalHuman ? 1 : 0));
    runtime_cheats_set_online(1);
    CHECK(runtime_cheat_unit_applies(int(kind)) == 0 && runtime_cheat_action_target(int(kind), 0) == 0);
    runtime_cheats_set_online(0);
  }
  CHECK(runtime_cheat_unit_applies(99) == 0 && runtime_cheat_unit_applies(-1) == 0);
  CHECK(runtime_cheat_action_target(int(UnitKind::LocalHuman), 0) == 1);
  for (const int slot : {1, 2, 3, 4, -1}) CHECK(runtime_cheat_action_target(int(UnitKind::LocalHuman), slot) == 0);
  CHECK(runtime_cheat_action_target(int(UnitKind::NonLocalPlayer), 0) == 0);
}

void TestTableStub() {
  std::vector<uint8_t> image(0x400, 0x90);
  const uint32_t table = 0x100, target = 0x80;
  for (uint32_t op = 0; op < SCRIPT_OPCODE_COUNT; ++op) {
    const int32_t rel = int32_t(target) - int32_t(table);
    std::memcpy(image.data() + table + 4 * op, &rel, 4);
  }
  std::vector<uint8_t> stub(guest_hook_stub_size(), 0);
  CHECK(guest_hook_install_table_entry(image.data(), image.size(), table, SCRIPT_OPCODE_COUNT, SCRIPT_TRAP_OPCODE, 0x81,
                                       script_trap_handler, stub.data(), stub.size()) == GUEST_HOOK_MISMATCH);
  CHECK(guest_hook_install_table_entry(image.data(), image.size(), 0x3f0, SCRIPT_OPCODE_COUNT, SCRIPT_TRAP_OPCODE, target,
                                       script_trap_handler, stub.data(), stub.size()) == GUEST_HOOK_OUT_OF_RANGE);
  CHECK(guest_hook_install_table_entry(image.data(), image.size(), table, SCRIPT_OPCODE_COUNT, SCRIPT_OPCODE_COUNT, target,
                                       script_trap_handler, stub.data(), stub.size()) == GUEST_HOOK_BAD_HOOK);
  CHECK(guest_hook_install_table_entry(image.data(), image.size(), table, SCRIPT_OPCODE_COUNT, SCRIPT_TRAP_OPCODE, target,
                                       script_trap_handler, stub.data(), 16) == GUEST_HOOK_NO_ROOM);
  CHECK(guest_hook_install_table_entry(image.data(), image.size(), table, SCRIPT_OPCODE_COUNT, SCRIPT_TRAP_OPCODE, target,
                                       nullptr, stub.data(), stub.size()) == GUEST_HOOK_BAD_HOOK);
  const std::vector<uint8_t> before = image;
  CHECK(guest_hook_install_table_entry(image.data(), image.size(), table, SCRIPT_OPCODE_COUNT, SCRIPT_TRAP_OPCODE, target,
                                       script_trap_handler, stub.data(), stub.size()) == GUEST_HOOK_OK);
  int32_t entry;
  std::memcpy(&entry, image.data() + table + 4 * SCRIPT_TRAP_OPCODE, 4);
  CHECK(image.data() + table + entry == stub.data());
  for (uint32_t op = 0; op < SCRIPT_OPCODE_COUNT; ++op) {
    if (op != SCRIPT_TRAP_OPCODE) CHECK(!std::memcmp(image.data() + table + 4 * op, before.data() + table + 4 * op, 4));
  }
  const uint8_t jump[] = {0x48, 0x63, 0x04, 0x99, 0x48, 0x01, 0xc8, 0xff, 0xe0};
  const uint64_t table_address = reinterpret_cast<uint64_t>(image.data() + table);
  bool found_jump = false, found_table = false;
  for (size_t i = 0; i + sizeof(jump) <= stub.size(); ++i) found_jump |= !std::memcmp(stub.data() + i, jump, sizeof(jump));
  for (size_t i = 0; i + 8 <= stub.size(); ++i) found_table |= !std::memcmp(stub.data() + i, &table_address, 8);
  CHECK(found_jump && found_table);
  // The trap opcode left in rbx goes to the entry's original handler, never back into the stub through the table.
  std::vector<uint8_t> route = {0x48, 0x81, 0xfb, SCRIPT_TRAP_OPCODE, 0, 0, 0, 0x75, 0x0c, 0x48, 0xb8};
  const uint64_t original = reinterpret_cast<uint64_t>(image.data() + target);
  route.insert(route.end(), reinterpret_cast<const uint8_t*>(&original), reinterpret_cast<const uint8_t*>(&original) + 8);
  route.insert(route.end(), {0xff, 0xe0});
  bool found_route = false;
  for (size_t i = 0; i + route.size() <= stub.size(); ++i) found_route |= !std::memcmp(stub.data() + i, route.data(), route.size());
  CHECK(found_route);
  CHECK(guest_hook_table_stub_size() <= guest_hook_stub_size());
}

void TestStealth() {
  struct BuildSite { const char* key; uint32_t site; };
  constexpr BuildSite builds[] = {{"CUSA00062-1.00", 0x18c1e2}, {"CUSA00062-1.06", 0x1c9ce7},
                                  {"CUSA04430-1.00", 0x196d3f}};
  for (const BuildSite& entry : builds) {
    const auto* build = script_hook_build(entry.key);
    const auto* block = exit_game_script_site(entry.key);
    const auto path = std::filesystem::path(ALN_SOURCE_DIR) / "game" / "prepared" / entry.key / "stream.dat";
    CHECK(build && block && std::filesystem::exists(path));
    if (!build || !block || !std::filesystem::exists(path)) continue;
    std::ifstream in(path, std::ios::binary);
    in.seekg(std::streamoff(block->block + EXIT_GAME_BLOCK_HEADER));
    std::vector<uint8_t> compressed(block->zsize), data(block->dsize);
    in.read(reinterpret_cast<char*>(compressed.data()), std::streamsize(compressed.size()));
    uLongf size = block->dsize;
    CHECK(uncompress(data.data(), &size, compressed.data(), uLong(compressed.size())) == Z_OK && size == block->dsize);
    const auto original = data;
    const char* why = "";
    CHECK(script_sites_verify(data.data(), data.size(), build, kStealth, &why) == kStealth);
    CHECK(script_sites_apply(data.data(), data.size(), build, kStealth) == kStealth);
    CHECK(script_traps_active() == kStealth && script_traps_deferred() == 0);
    CHECK(data[build->code_base + entry.site] == SCRIPT_TRAP_OPCODE);
    CHECK(script_build_cheats(build) == kRealCheats);
    CHECK(aln::cheats::SupportedCheats(entry.key) == kRealCheats);

    auto with_exit = original;
    with_exit.resize(original.size() + exit_game_script_extra(block));
    const size_t patched_size = exit_game_script_patch(with_exit.data(), with_exit.size(), block, &why);
    CHECK(patched_size != 0);
    CHECK(script_sites_apply(with_exit.data(), patched_size, build, kStealth) == kStealth);
    CHECK(script_traps_active() == kStealth && script_traps_deferred() == 0);
    CHECK(with_exit[build->code_base + entry.site] == SCRIPT_TRAP_OPCODE);

    Table stealth, other, self;
    stealth.Set({{kInvisible, 0, kFalse}});
    other.Set({{0x11111111u, 0, kFalse}});
    std::vector<Entry> fields{{kStateMachine, 0, S(kPlayerHash)},
                              {kLocalPlayer, 0, kTrue},
                              {kPlayerIdx, 0, I(0)}};
    std::sort(fields.begin(), fields.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
    self.Set(fields);
    std::array<uint8_t, 0x100> machine{};
    std::array<uint8_t, 0x400> frame{};
    std::array<uint64_t, 600> constants{};
    constants[build->player_const] = S(kPlayerHash);
    std::array<uint64_t, 4> stack{kFalse, stealth.Value(), 0, 0};
    const uint64_t base = reinterpret_cast<uint64_t>(stack.data()), top = base + 16;
    const uint64_t self_value = self.Value();
    const int32_t self_slot = 0;
    std::memcpy(machine.data() + 0x80, &self_value, 8);
    std::memcpy(machine.data() + 0x90, &self_slot, 4);
    std::memcpy(machine.data() + 0x98, &top, 8);
    std::memcpy(machine.data() + 0xa0, &base, 8);
    const uint64_t address = reinterpret_cast<uint64_t>(with_exit.data());
    const uint64_t constants_address = reinterpret_cast<uint64_t>(constants.data());
    std::memcpy(frame.data() + frame.size() - 0x3d0, &constants_address, 8);
    std::memcpy(frame.data() + frame.size() - 0x3c8, &address, 8);
    GuestRegs regs{};
    regs.rbp = reinterpret_cast<uint64_t>(frame.data() + frame.size());
    regs.r10 = reinterpret_cast<uint64_t>(machine.data());
    regs.r11 = address + build->code_base + entry.site;

    const auto start = [&](int on, bool online = false) {
      runtime_cheats_set_online(online ? 1 : 0);
      std::array<int, aln::cheats::kCheatCount> saved{};
      for (const auto& info : aln::cheats::kCheats) saved[aln::cheats::Index(info.cheat)] = aln::cheats::OffValue(info.cheat);
      saved[aln::cheats::Index(Cheat::Stealth)] = on;
      runtime_cheats_start(saved.data(), saved.size(), kStealth);
    };
    const auto run = [&]() {
      stack[0] = kFalse;
      regs.rbx = SCRIPT_TRAP_OPCODE;
      script_trap_handler(&regs);
      return regs.rbx == 0x14 && stack[0] == kTrue;
    };

    start(1);
    CHECK(run());
    self.Field(kPlayerIdx) = I(3);
    CHECK(run());
    self.Field(kLocalPlayer) = kFalse;
    CHECK(!run());
    self.Field(kLocalPlayer) = kTrue;
    self.Field(kStateMachine) = S(0x22222222u);
    CHECK(!run());
    self.Field(kStateMachine) = S(kPlayerHash);
    start(1, true);
    CHECK(!run());
    start(0);
    CHECK(!run());
    start(1);
    stack[1] = other.Value();
    CHECK(!run());
    stack[1] = stealth.Value();
    stack[0] = I(0);
    regs.rbx = SCRIPT_TRAP_OPCODE;
    script_trap_handler(&regs);
    CHECK(regs.rbx == 0x14 && stack[0] == I(0));
    script_traps_reset();
  }
}

// The prepared builds' own bytecode, when game\prepared holds them: every site verifies, and the traps go in.
// The real windows at the real 1.06 offsets in a synthetic block named as that build. The Network_Manager's store of
// join_game_invader (the stop_scan handler) is in the block and is not a site.
constexpr uint32_t kStopScanStore = 0x192b8bu, kChoiceSite = 0x253700u;
constexpr uint32_t kJoinGame = 0xa6b71798u;
const char kStopScanWindow[] = "01129817b7a61f0000199817b7a60b0112d6bd5ed31f000019d6bd5ed30b011264c5b6db1987575656";
constexpr uint32_t kRequestSite = 0x53a590u, kParagonLevel = 0xfa951185u;
const char kRequestWindow[] = "0001010c020100010b0114723255a0030b01144d1ba48f099fa553001b1e9a5300";

// INV-J8E563: Network_Manager's push of "add_online_mission" for a room its search found.
constexpr uint32_t kMissionAddedSite = 0x194b69u;

// INV-P8D641: every 1.06 Invasion site, in offset order, at its real offset.
constexpr uint32_t kMissionSite = 0x2566feu, kGameInitSite = 0x2560f7u, kKilledDefenderSite = 0x264197u;
constexpr uint32_t kInvadeField = 0x43691d17u, kIsInvited = 0x6ad096d4u;
constexpr uint32_t kInviteTimeoutSite = 0x53a368u, kSessionId = 0x5238f743u;
struct InvasionWindow {
  uint32_t site, before;
  const char* hex;
};
// INV-N6F842: the UNX event helper's broken-record prints, then Data's add_online_mission refusals and "new_mission" sites.
constexpr uint32_t kBrokenSite = 0x568du, kTooManySite = 0x156455u, kPsnSite = 0x156463u, kListedSite = 0x156a31u;
const InvasionWindow kInvasionWindows[] = {
    {kBrokenSite, 7, "1ce1580000000308ea00"},
    {0x56bcu, 7, "1b33560000000308ea00"},
    {kTooManySite, 7, "1b056415000001087311"},
    {kPsnSite, 7, "1b0e5f15000001087411"},
    {0x1567c8u, 5, "130b040b0114730950ad090e5f15000c04041bccda12000003"},
    {0x15683bu, 5, "130b040b0114730950ad090e5f15000c04041bccda120000020b"},
    {kListedSite, 5, "130b040b0114730950ad090e5f15000c04041bccda12000001"},
    {0x156a6cu, 5, "130b040b0114730950ad090e5f15000c04041bccda1200000208"},
    {kMissionAddedSite, 5, "0a041f7b0008e8001308e500"},
    {0x1961bcu, 5, "0003084b12089712"},
    {0x1961d9u, 5, "0003084b12089812"},
    {0x19626bu, 5, "114d1ba48f1d9f611900"},
    {0x1962f9u, 7, "12928d65c3042c1c61631900"},
    {kGameInitSite, 5, "10171d69431d023f2500"},
    {kMissionSite, 10, "19a2d2f33618a2d2f3360b00"},
    {0x253700u, 9, "12171d6943042c0b011464c5b6db09"},
    {0x2572a0u, 12, "1ceb72250000010300010b01144d1ba48f"},
    {0x258007u, 9, "12171d6943042c0b011464c5b6db1b"},
    {0x264105u, 7, "1b82402600000204"},
    {0x264128u, 5, "17e44f9e34086511"},
    {kKilledDefenderSite, 5, "17e44f9e34086611"},
    {0x2641f2u, 7, "1bc7412600000208eb31"},
    {0x268987u, 12, "1cd289260000010300010b01144d1ba48f"},
    {kInviteTimeoutSite, 14, "179effe82c1f380022062d0b01311c"},
    {kRequestSite, 18, kRequestWindow},
    {0x15685du, 7, "1b4f6a150000030876110b01"},
    {0x55bdu, 10, "1dce3300001b0955000000010e01"},
    {0x55efu, 7, "1ce8590000000408e30017f3b35e5b"},
    {0x565du, 5, "000508e60008e80013"},
    {0x5849u, 10, "1b155800000002040b021410c4a3040b01"},
    {0x586fu, 10, "128a9c081812149a70851d2d5800001b44580000"},
    {0x5895u, 10, "128a9c081812149a70851d445800001b79580000"},
    {0x58a3u, 4, "00010b001d795800001b87580000"},
    {0x58b2u, 10, "1b875800000002040b021410c4a3040b01"},
    {0x58d6u, 8, "1131b8f8e11f7a002c1dad580000"},
    {0x5988u, 3, "040b011410c4a3040b001010c4a3041d19560000"},
    {0x59b9u, 7, "0b0310aee57caa1d9e5900001b74560000"},
    {0x59ccu, 7, "0b031099e9cd811d9e5900001bb0590000"},
    {0x6620u, 7, "0b0010030d962d1c686b00000001"},
    {0x6693u, 7, "17f3b35e5b06002c1d826600001b69660000"},
    {0x6aebu, 8, "11030d962d0822012c1db26a0000"},
    {0x6b30u, 8, "11030d962d0823012c1ddf6a0000"},
    {0x6b47u, 8, "12e44f9e341f72001d246b00001b8a660000"},
    {0x6b5du, 8, "11030d962d0824012c1d246b0000"},
    {0x6b74u, 8, "11030d962d0825012c1d516b0000"},
    {0x156bc9u, 7, "0f011b566b1500000101"},
    {0x156bd1u, 6, "011b0e5f150000033608fe10"},
    {0x563f7au, 9, "12171d6943042c0b011464c5b6db08"},
    {0x564656u, 10, "1d2a4656001bfe45560000020b00"},
    {0x564670u, 7, "1cdb4756000002088c420b01"},
};

std::vector<uint8_t> Unhex(const char* hex) {
  std::vector<uint8_t> bytes;
  for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) bytes.push_back(uint8_t(std::strtoul(std::string(hex + i, 2).c_str(), nullptr, 16)));
  return bytes;
}

int g_cheat_notes = 0;

struct InvasionVm {
  Fixture bytecode;
  ScriptBuild build{};
  std::array<uint8_t, 0x100> machine{};
  std::array<uint64_t, 8> stack{};
  std::array<uint8_t, 0x400> frame{};
  GuestRegs regs{};

  InvasionVm() {
    std::vector<uint8_t> code;
    for (const InvasionWindow& w : kInvasionWindows) {
      const std::vector<uint8_t> bytes = Unhex(w.hex);
      const size_t start = w.site - w.before;
      if (code.size() < start + bytes.size()) code.resize(start + bytes.size(), 0x01);
      std::copy(bytes.begin(), bytes.end(), code.begin() + start);
    }
    const std::vector<uint8_t> stop_scan_bytes = Unhex(kStopScanWindow);
    std::copy(stop_scan_bytes.begin(), stop_scan_bytes.end(), code.begin() + kStopScanStore - 36);
    bytecode = MakeBytecode(code);
    build = {"CUSA00062-1.06", 0, 0, 0, bytecode.code_base, bytecode.code_size, 1, nullptr, 0, 0, 0, 0, 0, 0};
    const uint64_t base = reinterpret_cast<uint64_t>(stack.data());
    std::memcpy(machine.data() + 0xa0, &base, 8);
    const uint64_t block = reinterpret_cast<uint64_t>(bytecode.data.data());
    std::memcpy(frame.data() + frame.size() - 0x3c8, &block, 8);
    regs.rbp = reinterpret_cast<uint64_t>(frame.data() + frame.size());
    regs.r10 = reinterpret_cast<uint64_t>(machine.data());
  }

  // A mission screen's join as the game leaves it at the join_invader store: the comparison's result, then the
  // stop_scan table naming the squad's room record.
  uint64_t Choose(uint64_t flag) {
    entry.Set({});
    stop_scan.Set({{kJoinGame, 0, entry.Value()}});
    return At(kChoiceSite, {flag, stop_scan.Value()});
  }
  Table entry, stop_scan;

  // The running machine's self table, as the Join_Invite screen's: its session_id.
  void Self(const std::string& session) {
    self.Set({{kSessionId, 0, HeapString(session, 0)}});
    const uint64_t value = self.Value();
    std::memcpy(machine.data() + 0x80, &value, 8);
  }
  Table self;

  // The Join_Invite request as the game leaves it at the is_invader store: the pushed value, then the request table.
  uint64_t Request(uint64_t value, bool paragon = true) {
    request.Set(paragon ? std::vector<Entry>{{kParagonLevel, 0, I(0)}} : std::vector<Entry>{});
    stack = {value, request.Value(), 0, 0};
    const uint64_t top = reinterpret_cast<uint64_t>(stack.data() + 2);
    std::memcpy(machine.data() + 0x98, &top, 8);
    regs.r11 = reinterpret_cast<uint64_t>(bytecode.data.data() + bytecode.code_base + kRequestSite);
    regs.rbx = SCRIPT_TRAP_OPCODE;
    script_trap_handler(&regs);
    return regs.rbx;
  }
  Table request;

  // Any site with `values` on the stack, bottom first.
  uint64_t At(uint32_t site, std::initializer_list<uint64_t> values) { return AtValues(site, values); }
  uint64_t AtValues(uint32_t site, const std::vector<uint64_t>& values) {
    stack = {};
    std::copy(values.begin(), values.end(), stack.begin());
    const uint64_t top = reinterpret_cast<uint64_t>(stack.data() + values.size());
    std::memcpy(machine.data() + 0x98, &top, 8);
    regs.r11 = SiteAddress(site);
    regs.r14 = regs.r11 + 1;
    regs.rbx = SCRIPT_TRAP_OPCODE;
    script_trap_handler(&regs);
    return regs.rbx;
  }
  uint64_t SiteAddress(uint32_t site) { return reinterpret_cast<uint64_t>(bytecode.data.data() + bytecode.code_base + site); }
  Table mission;
};

void TestInvasionSiteTables() {
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_INVADER_REQUEST) == SCRIPT_INVASION_BIT);
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_INVADER_CHOICE) == SCRIPT_INVASION_BIT);
  for (int a = SCRIPT_ACTION_INVADER_MISSION; a <= SCRIPT_ACTION_ONLINE_MISSION_BROKEN; ++a)
    CHECK(script_site_cheat_bit(ScriptAction(a)) == SCRIPT_INVASION_BIT);
  for (int a = SCRIPT_ACTION_UNX_RECV_MESSAGE; a <= SCRIPT_ACTION_UNX_DATA_NO_BASE; ++a)
    CHECK(script_site_cheat_bit(ScriptAction(a)) == SCRIPT_UNX_DIAG_BIT);
  CHECK((SCRIPT_INVASION_BIT & aln::cheats::kHookedEverywhere) == 0);
  CHECK((SCRIPT_UNX_DIAG_BIT & (aln::cheats::kHookedEverywhere | SCRIPT_INVASION_BIT | SCRIPT_HOSTING_BIT)) == 0);
  for (const char* key : aln::cheats::kSupportedBuilds) {
    const ScriptBuild* build = script_hook_build(key);
    CHECK(build && script_build_invasion(build) == SCRIPT_INVASION_BIT);
    CHECK(build && script_build_unx_diag(build) == SCRIPT_UNX_DIAG_BIT);
    CHECK(build && (script_build_cheats(build) & (SCRIPT_INVASION_BIT | SCRIPT_UNX_DIAG_BIT)) == 0);
  }
  CHECK(script_build_invasion(nullptr) == 0);
  CHECK(script_build_unx_diag(nullptr) == 0);
  Fixture f = MakeBytecode(kCode);
  Sites s(f);
  CHECK(script_build_invasion(&s.build) == 0);
  CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, SCRIPT_INVASION_BIT, &why_sink()) == 0);
}

void TestInvasionSiteApply() {
  InvasionVm vm;
  const char* why = "";
  CHECK(script_sites_verify(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT, &why) ==
        SCRIPT_INVASION_BIT);
  CHECK(script_sites_verify(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, kScriptCheats, &why) == 0);
  CHECK(script_sites_verify(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_UNX_DIAG_BIT, &why) ==
        SCRIPT_UNX_DIAG_BIT);
  constexpr unsigned kBoth = SCRIPT_INVASION_BIT | SCRIPT_UNX_DIAG_BIT;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, kBoth) == kBoth);
  CHECK(script_traps_active() == kBoth);
  CHECK(vm.bytecode.data[vm.bytecode.code_base + kChoiceSite] == SCRIPT_TRAP_OPCODE);
  CHECK(vm.bytecode.data[vm.bytecode.code_base + kStopScanStore] == 0x19);
  unsigned late = 99;
  const unsigned invasion_traps = script_traps_of(SCRIPT_INVASION_BIT, &late);
  const unsigned observer_traps = script_traps_of(SCRIPT_UNX_DIAG_BIT, nullptr);
  CHECK(invasion_traps > 0 && observer_traps > 0 && invasion_traps + observer_traps == std::size(kInvasionWindows));
  CHECK(late <= invasion_traps);
  CHECK(script_traps_of(SCRIPT_HOSTING_BIT, nullptr) == 0);
  script_traps_reset();
  CHECK(script_traps_of(SCRIPT_INVASION_BIT, nullptr) == 0);

  // Any one site changing makes its own group unavailable: an Invasion site the invasion, a UNX observer only the
  // observers, which never withhold the invasion (INV-F8C293). The byte before the site changes, not its opcode: a new
  // opcode length would move every later instruction of this packed fixture, and some windows end at the opcode.
  size_t observer_only = 0;
  for (const InvasionWindow& w : kInvasionWindows) {
    InvasionVm one;
    one.bytecode.data[one.bytecode.code_base + w.site - 1] ^= 0x01;
    const unsigned left = script_sites_verify(one.bytecode.data.data(), one.bytecode.data.size(), &one.build, kBoth, &why);
    CHECK(left != kBoth);
    if (left == SCRIPT_INVASION_BIT) {
      ++observer_only;
      CHECK(script_sites_apply(one.bytecode.data.data(), one.bytecode.data.size(), &one.build, left) == SCRIPT_INVASION_BIT);
      CHECK(one.bytecode.data[one.bytecode.code_base + kChoiceSite] == SCRIPT_TRAP_OPCODE);
      CHECK(script_traps_of(SCRIPT_UNX_DIAG_BIT, nullptr) == 0);
      script_traps_reset();
    }
  }
  CHECK(observer_only > 0 && observer_only <= observer_traps);

  InvasionVm changed;
  changed.bytecode.data[changed.bytecode.code_base + kChoiceSite - 2] ^= 0xff;
  CHECK(script_sites_verify(changed.bytecode.data.data(), changed.bytecode.data.size(), &changed.build, SCRIPT_INVASION_BIT,
                            &why) == 0);

  // Either site changing makes the whole invasion unavailable: a request that cannot be trapped never starts one.
  InvasionVm no_request;
  no_request.bytecode.data[no_request.bytecode.code_base + kRequestSite - 3] ^= 0xff;
  CHECK(script_sites_verify(no_request.bytecode.data.data(), no_request.bytecode.data.size(), &no_request.build,
                            SCRIPT_INVASION_BIT, &why) == 0);
  CHECK(script_sites_apply(no_request.bytecode.data.data(), no_request.bytecode.data.size(), &no_request.build,
                           SCRIPT_INVASION_BIT) == 0);
  CHECK(no_request.bytecode.data[no_request.bytecode.code_base + kChoiceSite] != SCRIPT_TRAP_OPCODE);
  script_traps_reset();
}

const char* g_blocked = nullptr;
uint64_t g_now = 0;

// What `fn` prints.
template <class Fn>
std::string Printed(Fn&& fn) {
#ifdef _WIN32
  const auto dup_fd = _dup;
  const auto dup2_fd = _dup2;
  const auto close_fd = _close;
  const auto fd_of = _fileno;
  const int process = _getpid();
#else
  const auto dup_fd = dup;
  const auto dup2_fd = dup2;
  const auto close_fd = close;
  const auto fd_of = fileno;
  const int process = getpid();
#endif
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / ("aln-script-hook-" + std::to_string(process) + ".txt");
  std::fflush(stdout);
  const int saved = dup_fd(fd_of(stdout));
  FILE* capture = std::fopen(path.string().c_str(), "wb");
  const bool redirected = saved >= 0 && capture && dup2_fd(fd_of(capture), fd_of(stdout)) >= 0;
  fn();
  std::fflush(stdout);
  if (redirected) dup2_fd(saved, fd_of(stdout));
  if (saved >= 0) close_fd(saved);
  if (capture) std::fclose(capture);
  std::ifstream in(path, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  in.close();
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
  CHECK(redirected);
  std::fputs(text.c_str(), stdout);
  return text;
}

bool Says(const std::string& text, const char* line) {
  return text.find(line) != std::string::npos;
}

std::string TakeNotice() {
  char text[512] = {};
  return runtime_invasion_take_notice(text, sizeof(text)) ? text : "";
}

void TestInvasionHandler() {
  // Online Play is on: the cheat traps are locked, the invasion trap is not, and it never counts as a cheat.
  runtime_cheats_set_online(1);
  aln::unx::set_cheat_listener([](uint32_t) { ++g_cheat_notes; });
  g_cheat_notes = 0;
  runtime_invasion_reset();
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);
  auto joins = [](const char* session, uint64_t room) {
    CHECK(runtime_invasion_session_join(session) == 1);
    runtime_invasion_session_room(session, room);
    return runtime_invasion_take_role(room);
  };

  CHECK(vm.Choose(kFalse) == 0x14 && vm.stack[0] == kFalse);
  CHECK(runtime_invasion_take_role(7) == INVASION_ROLE_COOPERATIVE);

  // The launcher's Invade passes no mission screen: the room.join decides it, and a successful admission says so without
  // a word of an unreadable join.
  const std::string launcher = Printed([&] {
    runtime_invasion_set_intent("squad-A");
    runtime_invasion_dispatched();
    CHECK(joins("squad-A", 7) == INVASION_ROLE_INVADER);
    runtime_invasion_room_result(7, 1, nullptr);
  });
  CHECK(Says(launcher, "the launcher's Invade decides it") && Says(launcher, "admitted to the squad as the invader"));
  CHECK(!Says(launcher, "could not") && !Says(launcher, "join trap"));
  CHECK(runtime_invasion_take_role(7) == INVASION_ROLE_COOPERATIVE);
  runtime_invasion_room_left(7);

  // The game's own Invade reaches the lobby as the invader role, with the same silence.
  const std::string native = Printed([&] {
    CHECK(vm.Choose(kTrue) == 0x14 && vm.stack[0] == kTrue);
    CHECK(runtime_invasion_take_role(9) == INVASION_ROLE_INVADER);
    runtime_invasion_room_result(9, 1, nullptr);
  });
  CHECK(Says(native, "Invade Mission, the room it names is joined next") && Says(native, "admitted to the squad"));
  CHECK(!Says(native, "could not"));
  runtime_invasion_reset();

  // A blocked character is not turned into a cooperative join, the failure is reported, and the retries stay refused.
  runtime_invasion_set_blocker([]() -> const char* { return g_blocked; });
  g_blocked = "the selected character is not verified";
  const std::string refused = Printed([&] {
    runtime_invasion_set_intent("squad-A");
    CHECK(joins("squad-A", 7) == INVASION_ROLE_REFUSED && runtime_invasion_take_role(7) == INVASION_ROLE_REFUSED);
  });
  CHECK(Says(refused, "refused here: the selected character is not verified"));
  CHECK(runtime_invasion_session_join("squad-A") == 0);
  CHECK(TakeNotice().find("Use a verified character") != std::string::npos && TakeNotice().empty());
  // An explicit cooperative join works normally.
  vm.Choose(kFalse);
  CHECK(joins("squad-A", 7) == INVASION_ROLE_COOPERATIVE);
  g_blocked = nullptr;
  runtime_invasion_reset();

  // A lobby refusal of a real invader join is still reported.
  const std::string lobby = Printed([&] {
    vm.Choose(kTrue);
    CHECK(runtime_invasion_take_role(8) == INVASION_ROLE_INVADER);
    runtime_invasion_room_result(8, 0, "not_eligible");
  });
  CHECK(Says(lobby, "the lobby refused the invader join"));
  runtime_invasion_reset();

  // A choice that cannot be read changes nothing, keeps the launcher's Invade, and is reported once.
  runtime_invasion_set_intent("squad-A");
  Table other;
  other.Set({});
  const std::string unreadable = Printed([&] {
    CHECK(vm.At(kChoiceSite, {kTrue, other.Value()}) == 0x14 && vm.stack[0] == kTrue);
    CHECK(vm.At(kChoiceSite, {I(1), vm.stop_scan.Value()}) == 0x14 && vm.stack[0] == I(1));
  });
  const size_t first = unreadable.find("join choice could not be read");
  CHECK(first != std::string::npos && unreadable.find("join choice could not be read", first + 1) == std::string::npos);
  CHECK(runtime_invasion_pending() == 1);

  CHECK(g_cheat_notes == 0);
  aln::unx::set_cheat_listener(nullptr);
  runtime_invasion_reset();
  script_traps_reset();
  runtime_cheats_set_online(0);
}

void AdmitInvader(const char* session, uint64_t room) {
  runtime_invasion_set_intent(session);
  runtime_invasion_dispatched();
  CHECK(runtime_invasion_session_join(session) == 1);
  runtime_invasion_session_room(session, room);
  CHECK(runtime_invasion_take_role(room) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(room, 1, nullptr);
}

// INV-P8D641: the invitation into a running mission builds a mission without `invade`; once this process is the admitted
// invader, run_game's copy runs the game's own Invade store and then the replaced `pick 0`, and jumps back after it.
void TestInvaderMission() {
  runtime_cheats_set_online(1);
  runtime_invasion_reset();
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);
  const uint64_t site = vm.SiteAddress(kMissionSite);
  auto unchanged = [&] { return vm.regs.rbx == 0x0b && vm.regs.r11 == site && vm.regs.r14 == site + 1; };

  vm.mission.Set({{kIsInvited, 0, kTrue}});
  vm.At(kMissionSite, {vm.mission.Value()});
  CHECK(unchanged());  // no admitted invader room: every ordinary co-op mission is left alone

  AdmitInvader("squad-A", 4468);
  vm.At(kMissionSite, {vm.mission.Value()});
  CHECK(vm.regs.rbx == 0x04 && vm.regs.r14 == vm.regs.r11 + 1 && vm.regs.r11 != site);
  const uint8_t* snippet = reinterpret_cast<const uint8_t*>(vm.regs.r11);
  const uint8_t store[] = {0x04, 0x0b, 0x01, 0x14, 0x17, 0x1d, 0x69, 0x43, 0x0b, 0x00, 0x1b};
  CHECK(std::memcmp(snippet, store, sizeof(store)) == 0);
  int32_t back = 0;
  std::memcpy(&back, snippet + sizeof(store), 4);
  CHECK(uint64_t(vm.bytecode.code_base) + uint32_t(back) == vm.bytecode.code_base + kMissionSite + 2);
  CHECK(vm.stack[0] == vm.mission.Value() && vm.stack[1] == 0);  // the stack is the game's to change

  // Not the invitation's mission, or one that already carries invade: left as the game made it.
  vm.mission.Set({{kIsInvited, 0, kFalse}});
  vm.At(kMissionSite, {vm.mission.Value()});
  CHECK(unchanged());
  vm.mission.Set({});
  vm.At(kMissionSite, {vm.mission.Value()});
  CHECK(unchanged());
  vm.mission.Set({{kIsInvited, 0, kTrue}, {kInvadeField, 0, kTrue}});
  vm.At(kMissionSite, {vm.mission.Value()});
  CHECK(unchanged());
  vm.mission.Set({{kIsInvited, 0, kTrue}, {kInvadeField, 0, kFalse}});
  vm.At(kMissionSite, {vm.mission.Value()});
  CHECK(unchanged());
  // A value that is not a table, and an empty stack.
  vm.At(kMissionSite, {I(3)});
  CHECK(unchanged());
  vm.At(kMissionSite, {});
  CHECK(unchanged());

  // The room left: the next invitation is cooperative again.
  runtime_invasion_room_left(4468);
  vm.mission.Set({{kIsInvited, 0, kTrue}});
  vm.At(kMissionSite, {vm.mission.Value()});
  CHECK(unchanged());

  runtime_invasion_reset();
  script_traps_reset();
  vm.At(kMissionSite, {vm.mission.Value()});
  CHECK(vm.regs.rbx == SCRIPT_TRAP_OPCODE);  // no trap: the game's own handler
  runtime_cheats_set_online(0);
}

// The observed steps never change the stack or the instruction, and they count with Online play's cheat lock on.
void TestInvasionObserved() {
  runtime_cheats_set_online(1);
  aln::unx::set_cheat_listener([](uint32_t) { ++g_cheat_notes; });
  g_cheat_notes = 0;
  runtime_invasion_reset();
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);
  CHECK(vm.At(kGameInitSite, {kTrue}) == 0x1d && vm.stack[0] == kTrue);
  CHECK(runtime_invasion_native_count(INVASION_NATIVE_GAME_INIT) == 1);
  vm.At(kGameInitSite, {});
  CHECK(runtime_invasion_native_count(INVASION_NATIVE_GAME_INIT) == 1);
  CHECK(vm.At(0x2572a0u, {kFalse, I(0)}) == 0x14 && vm.stack[0] == kFalse);
  CHECK(runtime_invasion_native_count(INVASION_NATIVE_REQUEST) == 1);
  CHECK(vm.At(0x19626bu, {kTrue}) == 0x1d && runtime_invasion_native_count(INVASION_NATIVE_HOST_ADMISSION) == 1);
  CHECK(vm.At(0x1961bcu, {I(0)}) == 0x08 && runtime_invasion_native_count(INVASION_NATIVE_HOST_PRESENT) == 1);
  CHECK(vm.At(0x1961d9u, {I(0)}) == 0x08 && runtime_invasion_native_count(INVASION_NATIVE_HOST_DISABLED) == 1);
  CHECK(vm.At(0x1962f9u, {kTrue}) == 0x1c && runtime_invasion_native_count(INVASION_NATIVE_PERMISSION) == 1);
  CHECK(vm.At(0x264105u, {}) == 0x04 && runtime_invasion_native_count(INVASION_NATIVE_INVADER_DIED) == 1);
  CHECK(vm.At(0x264128u, {I(0)}) == 0x08 && runtime_invasion_native_count(INVASION_NATIVE_KILLED_INVADER) == 1);
  for (int i = 0; i < 20; ++i) vm.At(kKilledDefenderSite, {I(0)});
  CHECK(runtime_invasion_native_count(INVASION_NATIVE_KILLED_DEFENDER) == 20);
  CHECK(vm.At(0x2641f2u, {}) == 0x08 && runtime_invasion_native_count(INVASION_NATIVE_DEFENDER_DIED) == 1);
  CHECK(g_cheat_notes == 0);
  runtime_invasion_native(INVASION_NATIVE_COUNT, INVASION_FLAG_TRUE);
  runtime_invasion_native(-1, INVASION_FLAG_TRUE);
  CHECK(runtime_invasion_native_count(INVASION_NATIVE_COUNT) == 0);
  runtime_invasion_reset();
  CHECK(runtime_invasion_native_count(INVASION_NATIVE_KILLED_DEFENDER) == 0);
  aln::unx::set_cheat_listener(nullptr);
  script_traps_reset();
  runtime_cheats_set_online(0);
}

// The session id ties the launcher's Invade to the room the game joins (src/runtime_invasion.cpp).
void TestInvasionLifecycle() {
  auto fresh = [] {
    runtime_invasion_reset();
    runtime_invasion_set_clock([] { return g_now; });
    runtime_invasion_set_blocker([]() -> const char* { return g_blocked; });
  };
  auto join = [](const char* session, uint64_t room) {
    CHECK(runtime_invasion_session_join(session) == 1);
    runtime_invasion_session_room(session, room);
    return runtime_invasion_take_role(room);
  };
  fresh();
  g_now = 1000;
  g_blocked = nullptr;

  // As the real game orders them: the event's own session join comes first, then the script's, the data and the room.
  runtime_invasion_set_intent("squad-A");
  runtime_invasion_dispatched();
  CHECK(runtime_invasion_session_join("squad-A") == 1 && runtime_invasion_pending() == 1);
  CHECK(join("squad-A", 4455) == INVASION_ROLE_INVADER && runtime_invasion_pending() == 0);
  runtime_invasion_room_result(4455, 1, nullptr);
  runtime_invasion_room_left(4455);

  // An unverified character: no cooperative membership is created and the failure outlasts the game's retries.
  fresh();
  g_blocked = "the selected character is not verified";
  runtime_invasion_set_intent("squad-A");
  runtime_invasion_dispatched();
  CHECK(join("squad-A", 4455) == INVASION_ROLE_REFUSED);
  CHECK(runtime_invasion_session_join("squad-A") == 0);
  g_now += 5000;
  CHECK(runtime_invasion_session_join("squad-A") == 0);
  runtime_invasion_session_room("squad-A", 4455);
  CHECK(runtime_invasion_take_role(4455) == INVASION_ROLE_REFUSED);
  CHECK(runtime_invasion_take_role(4455) == INVASION_ROLE_REFUSED);
  CHECK(runtime_invasion_take_role(4456) == INVASION_ROLE_COOPERATIVE);
  CHECK(!TakeNotice().empty());
  // The failure is scoped: another squad joins normally, and it ends with time.
  CHECK(runtime_invasion_session_join("squad-B") == 1);
  g_now += 121000;
  CHECK(join("squad-A", 4455) == INVASION_ROLE_COOPERATIVE);
  g_blocked = nullptr;

  // A new Invade of the squad starts afresh.
  runtime_invasion_set_intent("squad-A");
  CHECK(join("squad-A", 4455) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(4455, 0, "invader_present");
  // The squad stopped being invadable: the game's own failed-join screen says so, no second notice.
  CHECK(TakeNotice().empty());
  CHECK(runtime_invasion_session_join("squad-A") == 0);

  // The room.join decides the launcher's Invade: the invader, once, never a cooperative join.
  fresh();
  runtime_invasion_set_intent("squad-A");
  CHECK(join("squad-A", 42) == INVASION_ROLE_INVADER && runtime_invasion_pending() == 0);
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(42, 1, nullptr);
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_COOPERATIVE);
  runtime_invasion_room_left(42);

  // Unrelated callbacks keep the intent: a cooperative choice, another squad's session and room.
  fresh();
  runtime_invasion_set_intent("squad-A");
  runtime_invasion_choose(0);
  CHECK(runtime_invasion_pending() == 1);
  CHECK(join("squad-B", 5) == INVASION_ROLE_COOPERATIVE && runtime_invasion_pending() == 1);

  // A mismatched room cancels the invasion and keeps it cancelled.
  CHECK(join("squad-A", 42) == INVASION_ROLE_INVADER);
  CHECK(runtime_invasion_take_role(43) == INVASION_ROLE_REFUSED);
  CHECK(runtime_invasion_session_join("squad-A") == 0);
  fresh();
  runtime_invasion_choose(1);
  CHECK(runtime_invasion_session_join("squad-A") == 1);
  runtime_invasion_session_room("squad-A", 42);
  CHECK(runtime_invasion_take_role(43) == INVASION_ROLE_REFUSED);

  // Repeated callbacks: a retried session join and room.join are still the one invader join.
  fresh();
  runtime_invasion_set_intent("squad-A");
  CHECK(runtime_invasion_session_join("squad-A") == 1 && runtime_invasion_session_join("squad-A") == 1);
  runtime_invasion_session_room("squad-A", 42);
  runtime_invasion_session_room("squad-A", 42);
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_INVADER && runtime_invasion_take_role(42) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(42, 1, nullptr);
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_COOPERATIVE);

  // An intent that was never started expires; its own squad's join is then refused, not joined cooperatively.
  fresh();
  runtime_invasion_set_intent("squad-A");
  g_now += 600001;
  CHECK(runtime_invasion_session_join("squad-A") == 0 && runtime_invasion_pending() == 0);

  // Dispatched: 60 s from the hand-over, and the sent room.join 60 s more; a join never answered fails the invasion.
  fresh();
  runtime_invasion_set_intent("squad-A");
  g_now += 590000;
  runtime_invasion_dispatched();
  g_now += 59000;
  CHECK(join("squad-A", 42) == INVASION_ROLE_INVADER);
  g_now += 61000;
  CHECK(runtime_invasion_session_join("squad-A") == 0);

  // Explicit cancellation clears the intent; the squad's join is the game's own.
  fresh();
  runtime_invasion_set_intent("squad-A");
  runtime_invasion_cancel("test");
  CHECK(runtime_invasion_pending() == 0 && runtime_invasion_session_join("squad-A") == 1);
  runtime_invasion_cancel("nothing pending");

  // A cooperative choice drops a pending native invader join; a new intent replaces the old one.
  runtime_invasion_choose(1);
  runtime_invasion_choose(0);
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_COOPERATIVE);
  runtime_invasion_set_intent("squad-A");
  runtime_invasion_set_intent("squad-C");
  CHECK(join("squad-A", 42) == INVASION_ROLE_COOPERATIVE && runtime_invasion_pending() == 1);
  runtime_invasion_set_intent(nullptr);
  CHECK(runtime_invasion_pending() == 0);

  // Session ids are compared as the game stores them: up to 0x2f characters.
  const std::string long_id(0x40, 'x');
  runtime_invasion_set_intent(long_id.c_str());
  CHECK(join(std::string(0x2f, 'x').c_str(), 42) == INVASION_ROLE_INVADER);
  runtime_invasion_reset();
}

// FIX-E4B729: an accepted invitation or a Join is a new request of the player, unlike the retries of a failed Invade.
void TestCooperativeRequestAfterFailure() {
  auto fresh = [] {
    runtime_invasion_reset();
    runtime_invasion_set_clock([] { return g_now; });
    runtime_invasion_set_blocker([]() -> const char* { return g_blocked; });
    g_blocked = nullptr;
  };
  auto join = [](const char* session, uint64_t room) {
    if (!runtime_invasion_session_join(session)) return int(INVASION_ROLE_REFUSED);
    runtime_invasion_session_room(session, room);
    return runtime_invasion_take_role(room);
  };
  auto fail_invade = [&](const char* code) {
    runtime_invasion_set_intent("squad-A");
    runtime_invasion_dispatched();
    CHECK(join("squad-A", 42) == INVASION_ROLE_INVADER);
    runtime_invasion_room_result(42, 0, code);
  };
  g_now = 1000;

  for (const char* code : {"invasion_disabled", "invader_present", "not_eligible", "internal"}) {
    fresh();
    fail_invade(code);
    // The game's own retries stay refused.
    CHECK(join("squad-A", 42) == INVASION_ROLE_REFUSED);
    CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_REFUSED && runtime_invasion_invite_failed("squad-A") == 1);
    const std::string printed = Printed([] { runtime_invasion_cooperative_request("squad-A"); });
    CHECK(Says(printed, "cooperative join of the squad ends its failed invasion"));
    CHECK(runtime_invasion_invite_failed("squad-A") == 0);
    CHECK(join("squad-A", 42) == INVASION_ROLE_COOPERATIVE && runtime_invasion_take_role(42) == INVASION_ROLE_COOPERATIVE);
    CHECK(runtime_invasion_request(0) == 0 && runtime_invasion_mission(1, INVASION_FLAG_ABSENT, "normal") == 0);
  }

  // The character is still refused for a new Invade, and judged again once it may invade.
  fresh();
  g_blocked = "the selected character is not verified";
  runtime_invasion_set_intent("squad-A");
  CHECK(join("squad-A", 42) == INVASION_ROLE_REFUSED);
  runtime_invasion_cooperative_request("squad-A");
  CHECK(join("squad-A", 42) == INVASION_ROLE_COOPERATIVE);
  runtime_invasion_set_intent("squad-A");
  CHECK(join("squad-A", 42) == INVASION_ROLE_REFUSED);
  g_blocked = nullptr;
  runtime_invasion_set_intent("squad-A");
  CHECK(join("squad-A", 42) == INVASION_ROLE_INVADER);

  // Another squad is joined; the failed squad's retries stay refused.
  fresh();
  fail_invade("internal");
  runtime_invasion_cooperative_request("squad-B");
  CHECK(join("squad-B", 43) == INVASION_ROLE_COOPERATIVE);
  CHECK(runtime_invasion_session_join("squad-A") == 0 && runtime_invasion_take_role(42) == INVASION_ROLE_REFUSED);

  // The invader join is unanswered when the player asks again: its late answer changes nothing.
  for (int admitted : {0, 1}) {
    fresh();
    runtime_invasion_set_intent("squad-A");
    CHECK(join("squad-A", 42) == INVASION_ROLE_INVADER);
    runtime_invasion_cooperative_request("squad-A");
    runtime_invasion_room_result(42, admitted, admitted ? nullptr : "not_eligible");
    CHECK(TakeNotice().empty() && runtime_invasion_request(0) == 0);
    CHECK(join("squad-A", 42) == INVASION_ROLE_COOPERATIVE);
  }

  // A launcher Invade that has not joined yet does not turn the new request into an invasion.
  fresh();
  runtime_invasion_set_intent("squad-A");
  runtime_invasion_cooperative_request("squad-A");
  CHECK(runtime_invasion_pending() == 0 && join("squad-A", 42) == INVASION_ROLE_COOPERATIVE);

  // Asking for another squad abandons it: no cooperative fallback for its retries, no late notice.
  fresh();
  runtime_invasion_set_intent("squad-A");
  runtime_invasion_session_room("squad-A", 42);
  runtime_invasion_cooperative_request("squad-B");
  CHECK(runtime_invasion_pending() == 0 && join("squad-B", 43) == INVASION_ROLE_COOPERATIVE);
  CHECK(runtime_invasion_session_join("squad-A") == 0 && runtime_invasion_take_role(42) == INVASION_ROLE_REFUSED);
  g_now += 61000;
  CHECK(TakeNotice().empty());

  // An unanswered invader join of another squad does not capture the new one.
  fresh();
  runtime_invasion_set_intent("squad-A");
  CHECK(join("squad-A", 42) == INVASION_ROLE_INVADER);
  runtime_invasion_cooperative_request("squad-B");
  CHECK(join("squad-B", 43) == INVASION_ROLE_COOPERATIVE);
  runtime_invasion_room_result(42, 0, "internal");
  CHECK(TakeNotice().empty() && runtime_invasion_session_join("squad-A") == 0);

  // Invade Mission chosen but no room joined yet, then an invitation.
  fresh();
  runtime_invasion_choose(1);
  runtime_invasion_cooperative_request("squad-B");
  CHECK(join("squad-B", 43) == INVASION_ROLE_COOPERATIVE);
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_REFUSED);

  // A failed Invade Mission names a room and no session: an invitation to that squad still joins it.
  fresh();
  runtime_invasion_choose(1);
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(42, 0, "invasion_disabled");
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_REFUSED);
  runtime_invasion_cooperative_request("squad-A");
  CHECK(join("squad-A", 42) == INVASION_ROLE_COOPERATIVE);

  // Refused here before any room: the invitation's room is not taken for the failed Invade Mission's.
  fresh();
  g_blocked = "the selected character is not verified";
  runtime_invasion_choose(1);
  runtime_invasion_cooperative_request("squad-B");
  CHECK(join("squad-B", 43) == INVASION_ROLE_COOPERATIVE && runtime_invasion_take_role(43) == INVASION_ROLE_COOPERATIVE);
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_REFUSED);

  // A later Invade of the squad supersedes the request.
  fresh();
  runtime_invasion_cooperative_request("squad-A");
  runtime_invasion_session_room("squad-A", 42);
  runtime_invasion_choose(1);
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(42, 0, "invader_present");
  CHECK(runtime_invasion_take_role(42) == INVASION_ROLE_REFUSED);

  // Played, left, then invited back.
  fresh();
  runtime_invasion_set_intent("squad-A");
  CHECK(join("squad-A", 42) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(42, 1, nullptr);
  CHECK(runtime_invasion_request(0) == 1);
  runtime_invasion_room_left(42);
  runtime_invasion_cooperative_request("squad-A");
  CHECK(join("squad-A", 42) == INVASION_ROLE_COOPERATIVE && runtime_invasion_request(0) == 0);

  // The request is bounded, and an empty one is none.
  fresh();
  g_blocked = "the selected character is not verified";
  runtime_invasion_choose(1);
  runtime_invasion_cooperative_request("squad-B");
  runtime_invasion_session_room("squad-B", 43);
  g_now += 61000;
  CHECK(runtime_invasion_take_role(43) == INVASION_ROLE_REFUSED);
  fresh();
  fail_invade("internal");
  runtime_invasion_cooperative_request(nullptr);
  runtime_invasion_cooperative_request("");
  CHECK(runtime_invasion_session_join("squad-A") == 0);

  g_blocked = nullptr;
  runtime_invasion_reset();
}

// INV-H8D462: early session join, the room from the session, the invader room.join. The decision lives until the request
// to the host is built, through the lobby's admission, and a refusal never leaves the request flagged or the room
// joinable cooperatively.
void TestInvaderRequestLifecycle() {
  runtime_invasion_reset();
  runtime_invasion_set_clock([] { return g_now; });
  g_now = 5000;
  const char *session = "1c4ab152-7c98-e07f-b5fb-8970a30c2a5a";
  runtime_invasion_set_intent(session);
  runtime_invasion_dispatched();
  CHECK(runtime_invasion_session_join(session) == 1);
  runtime_invasion_session_room(session, 4461);
  CHECK(runtime_invasion_request(0) == 0);
  CHECK(runtime_invasion_take_role(4461) == INVASION_ROLE_INVADER);
  // Sent, not answered yet: the request built meanwhile already carries the flag.
  CHECK(runtime_invasion_request(0) == 1);
  runtime_invasion_room_result(4461, 1, nullptr);
  CHECK(runtime_invasion_request(0) == 1 && runtime_invasion_request(1) == 1);
  CHECK(TakeNotice().empty());
  CHECK(runtime_invasion_after_failure("the game stops its Matching2 context") == 0);
  runtime_invasion_room_left(4461);
  CHECK(runtime_invasion_request(0) == 0);

  // The same sequence refused by the lobby: no flag, no cooperative room.join, the session join of the retries refused,
  // one notice, and an explicit new Invade starts over.
  runtime_invasion_reset();
  runtime_invasion_set_clock([] { return g_now; });
  runtime_invasion_set_intent(session);
  runtime_invasion_dispatched();
  CHECK(runtime_invasion_session_join(session) == 1);
  runtime_invasion_session_room(session, 4461);
  CHECK(runtime_invasion_take_role(4461) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(4461, 0, "internal");
  CHECK(runtime_invasion_request(0) == 0);
  CHECK(runtime_invasion_take_role(4461) == INVASION_ROLE_REFUSED);
  CHECK(runtime_invasion_session_join(session) == 0 && runtime_invasion_session_join(session) == 0);
  CHECK(TakeNotice().find("the online service refused it (internal)") != std::string::npos && TakeNotice().empty());
  // The game's next steps are logged with their time while the failure is refused; a new Invade ends that.
  g_now += 9000;
  CHECK(runtime_invasion_after_failure("the game stops its Matching2 context") == 1);
  runtime_invasion_set_intent(session);
  CHECK(runtime_invasion_after_failure("the game joins a room") == 0);
  CHECK(runtime_invasion_session_join(session) == 1);
  runtime_invasion_reset();
}

// INV-C9F274: the invitation reaches the room.join without passing a mission screen, so the decision falls to the
// room.join, and the request to the host then carries it.
void TestInvasionInvitationSequence() {
  runtime_cheats_set_online(1);
  runtime_invasion_reset();
  runtime_invasion_set_clock([] { return g_now; });
  g_now = 1000;
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);
  CHECK(vm.bytecode.data[vm.bytecode.code_base + kRequestSite] == SCRIPT_TRAP_OPCODE);

  // Not an invasion: the request keeps the game's false.
  CHECK(vm.Request(kFalse) == 0x14 && vm.stack[0] == kFalse);

  runtime_invasion_set_intent("squad-A");
  runtime_invasion_dispatched();
  CHECK(runtime_invasion_session_join("squad-A") == 1);
  runtime_invasion_session_room("squad-A", 4460);
  CHECK(vm.Request(kFalse) == 0x14 && vm.stack[0] == kFalse);
  CHECK(runtime_invasion_pending() == 1);
  CHECK(runtime_invasion_take_role(4460) == INVASION_ROLE_INVADER);
  CHECK(runtime_invasion_pending() == 0);

  // Admitted or not yet answered, every request to the host of that room is an invader request, repeated ones too.
  CHECK(vm.Request(kFalse) == 0x14 && vm.stack[0] == kTrue);
  runtime_invasion_room_result(4460, 1, nullptr);
  CHECK(vm.Request(kFalse) == 0x14 && vm.stack[0] == kTrue);
  CHECK(vm.Request(kTrue) == 0x14 && vm.stack[0] == kTrue);

  // A stack that is not the request's is never written.
  CHECK(vm.Request(kFalse, false) == 0x14 && vm.stack[0] == kFalse);
  CHECK(vm.Request(I(1)) == 0x14 && vm.stack[0] == I(1));

  // Leaving the room ends it: a cooperative join afterwards sends the plain request.
  runtime_invasion_room_left(4460);
  CHECK(vm.Request(kFalse) == 0x14 && vm.stack[0] == kFalse);

  // A blocked character: no invader role, no flag, the retries refused, an explicit cooperative join still works.
  runtime_invasion_set_blocker([]() -> const char* { return g_blocked; });
  g_blocked = "the selected character is not verified";
  runtime_invasion_set_intent("squad-A");
  CHECK(runtime_invasion_session_join("squad-A") == 1);
  runtime_invasion_session_room("squad-A", 4460);
  CHECK(runtime_invasion_take_role(4460) == INVASION_ROLE_REFUSED);
  CHECK(runtime_invasion_take_role(4460) == INVASION_ROLE_REFUSED);
  CHECK(runtime_invasion_session_join("squad-A") == 0);
  CHECK(vm.Request(kFalse) == 0x14 && vm.stack[0] == kFalse);
  CHECK(TakeNotice().find("Use a verified character") != std::string::npos);
  g_blocked = nullptr;

  // A room that is not the Invade squad's is not turned into an invader join.
  runtime_invasion_reset();
  runtime_invasion_set_clock([] { return g_now; });
  runtime_invasion_set_intent("squad-A");
  runtime_invasion_session_room("squad-A", 4460);
  CHECK(runtime_invasion_take_role(9999) == INVASION_ROLE_COOPERATIVE);
  CHECK(vm.Request(kFalse) == 0x14 && vm.stack[0] == kFalse);

  // The lobby refusing the invader join leaves no flag behind.
  runtime_invasion_reset();
  runtime_invasion_set_clock([] { return g_now; });
  runtime_invasion_set_intent("squad-A");
  runtime_invasion_session_room("squad-A", 4460);
  CHECK(runtime_invasion_take_role(4460) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(4460, 0, "invasion_disabled");
  CHECK(vm.Request(kFalse) == 0x14 && vm.stack[0] == kFalse);
  CHECK(TakeNotice().empty());

  runtime_invasion_reset();
  script_traps_reset();
  runtime_cheats_set_online(0);
}

// INV-M4C872: the game's own Invade Mission (Square on a squad of the mission's list) joins the room-list entry directly:
// no launcher intent, no session. Its decision binds the next room.join, and a failure is never turned cooperative.
void TestNativeInvadeMission() {
  runtime_cheats_set_online(1);
  runtime_invasion_reset();
  runtime_invasion_set_clock([] { return g_now; });
  g_now = 1000;
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);

  CHECK(vm.Choose(kTrue) == 0x14 && vm.stack[0] == kTrue && runtime_invasion_pending() == 0);
  CHECK(runtime_invasion_take_role(4470) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(4470, 1, nullptr);
  CHECK(runtime_invasion_take_role(4470) == INVASION_ROLE_COOPERATIVE);
  runtime_invasion_room_left(4470);

  // Refused by the lobby: the game's own retries of that room stay refused; other squads and sessions are untouched.
  vm.Choose(kTrue);
  CHECK(runtime_invasion_take_role(4471) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(4471, 0, "not_normal");
  CHECK(TakeNotice().find("Normal mode") != std::string::npos);
  CHECK(runtime_invasion_take_role(4471) == INVASION_ROLE_REFUSED && runtime_invasion_take_role(4471) == INVASION_ROLE_REFUSED);
  CHECK(runtime_invasion_take_role(4472) == INVASION_ROLE_COOPERATIVE);
  CHECK(runtime_invasion_session_join("squad-B") == 1);
  CHECK(runtime_invasion_invite_failed("squad-B") == 0);

  // Square again is a new Invade Mission; Enter Mission (join_invader false) is the player's cooperative choice and ends
  // the failure.
  vm.Choose(kTrue);
  CHECK(vm.stack[0] == kTrue && runtime_invasion_take_role(4471) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(4471, 0, "invader_present");
  CHECK(vm.Choose(kFalse) == 0x14 && vm.stack[0] == kFalse);
  CHECK(runtime_invasion_take_role(4471) == INVASION_ROLE_COOPERATIVE);

  // A cooperative choice before the room join drops the pending invader decision.
  vm.Choose(kTrue);
  vm.Choose(kFalse);
  CHECK(vm.stack[0] == kFalse && runtime_invasion_take_role(4473) == INVASION_ROLE_COOPERATIVE);

  // Blocked before any room: the room the game joins next is refused, never joined cooperatively.
  runtime_invasion_set_blocker([]() -> const char* { return g_blocked; });
  g_blocked = "the selected character is not verified";
  vm.Choose(kTrue);
  CHECK(vm.stack[0] == kTrue);
  CHECK(runtime_invasion_take_role(4474) == INVASION_ROLE_REFUSED && runtime_invasion_take_role(4474) == INVASION_ROLE_REFUSED);
  CHECK(runtime_invasion_take_role(4475) == INVASION_ROLE_COOPERATIVE);
  CHECK(TakeNotice().find("Use a verified character") != std::string::npos);
  g_blocked = nullptr;
  g_now += 121000;
  CHECK(runtime_invasion_take_role(4474) == INVASION_ROLE_COOPERATIVE);

  runtime_invasion_reset();
  script_traps_reset();
  runtime_cheats_set_online(0);
}

// FIX-D9C471: the Network_Manager's copy of the message's join_invader is not trapped: it changes no pending Invade and
// writes no stack, whatever the message holds.
void TestStopScanStoreNotTrapped() {
  runtime_cheats_set_online(1);
  runtime_invasion_reset();
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);
  CHECK(vm.bytecode.data[vm.bytecode.code_base + kStopScanStore] == 0x19);
  runtime_invasion_set_intent("squad-I");
  constexpr uint64_t kForeignTrue = kTrue | 0x0100000000000000ull;
  const std::string printed = Printed([&] {
    CHECK(vm.At(kStopScanStore, {I(0), I(0), kForeignTrue}) == SCRIPT_TRAP_OPCODE);
  });
  CHECK(printed.empty() && vm.stack[2] == kForeignTrue && runtime_invasion_pending() == 1);

  runtime_invasion_reset();
  script_traps_reset();
  runtime_cheats_set_online(0);
}

// The mission screen's own join_invader store decides, before the squad's session and room are known.
void TestInvaderChoice() {
  runtime_cheats_set_online(1);
  runtime_invasion_reset();
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);
  Table room, stop_scan, other;
  room.Set({});
  stop_scan.Set({{kJoinGame, 0, room.Value()}});
  other.Set({});
  auto session_to = [](uint64_t id) {
    CHECK(runtime_invasion_session_join("squad-U") == 1);
    runtime_invasion_session_room("squad-U", id);
    return runtime_invasion_take_role(id);
  };

  for (uint32_t site : {0x253700u, 0x258007u, 0x563f7au}) {
    CHECK(vm.At(site, {kTrue, stop_scan.Value()}) == 0x14);
    CHECK(session_to(4526) == INVASION_ROLE_INVADER);
    runtime_invasion_room_result(4526, 1, nullptr);
    runtime_invasion_room_left(4526);
    CHECK(vm.At(site, {kFalse, stop_scan.Value()}) == 0x14);
    CHECK(session_to(4526) == INVASION_ROLE_COOPERATIVE);
  }

  CHECK(vm.At(0x253700u, {kTrue, other.Value()}) == 0x14);
  CHECK(vm.At(0x253700u, {I(1), stop_scan.Value()}) == 0x14);
  CHECK(session_to(4527) == INVASION_ROLE_COOPERATIVE);

  CHECK(vm.At(0x253700u, {kTrue, stop_scan.Value()}) == 0x14);
  CHECK(session_to(4528) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(4528, 0, "invasion_disabled");
  CHECK(session_to(4528) == INVASION_ROLE_REFUSED);
  CHECK(vm.At(0x253700u, {kFalse, stop_scan.Value()}) == 0x14);
  CHECK(session_to(4528) == INVASION_ROLE_COOPERATIVE);

  runtime_invasion_reset();
  script_traps_reset();
  runtime_cheats_set_online(0);
}

// INV-M4C872: Join_Invite's `45 < join_wait` is taken at once, through the game's own timeout branch, for the session whose
// invader join failed; any other wait keeps the game's comparison.
void TestInviteTimeout() {
  runtime_cheats_set_online(1);
  runtime_invasion_reset();
  runtime_invasion_set_clock([] { return g_now; });
  g_now = 1000;
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);
  CHECK(vm.bytecode.data[vm.bytecode.code_base + kInviteTimeoutSite] == SCRIPT_TRAP_OPCODE);

  // No self table, no failure: unchanged, and the replaced jt runs.
  CHECK(vm.At(kInviteTimeoutSite, {kFalse}) == 0x1c && vm.stack[0] == kFalse);
  vm.Self("squad-A");
  CHECK(vm.At(kInviteTimeoutSite, {kFalse}) == 0x1c && vm.stack[0] == kFalse);

  runtime_invasion_set_intent("squad-A");
  runtime_invasion_session_room("squad-A", 4480);
  CHECK(runtime_invasion_take_role(4480) == INVASION_ROLE_INVADER);
  runtime_invasion_room_result(4480, 0, "invasion_disabled");
  CHECK(vm.At(kInviteTimeoutSite, {kFalse}) == 0x1c && vm.stack[0] == kTrue);
  CHECK(vm.At(kInviteTimeoutSite, {kTrue}) == 0x1c && vm.stack[0] == kTrue);
  CHECK(vm.At(kInviteTimeoutSite, {I(0)}) == 0x1c && vm.stack[0] == I(0));
  CHECK(vm.At(kInviteTimeoutSite, {}) == 0x1c);
  vm.Self("squad-B");
  CHECK(vm.At(kInviteTimeoutSite, {kFalse}) == 0x1c && vm.stack[0] == kFalse);

  // The failure ends with time, and so does the early exit.
  vm.Self("squad-A");
  g_now += 121000;
  CHECK(vm.At(kInviteTimeoutSite, {kFalse}) == 0x1c && vm.stack[0] == kFalse);

  runtime_invasion_reset();
  script_traps_reset();
  runtime_cheats_set_online(0);
}

void TestInvasionRefusals() {
  for (const char* code : {"invasion_unknown", "invasion_disabled", "invader_present", "mode_mismatch", "not_public",
                           "not_eligible", "not_normal", "squad_size", "host_unknown", "level_gap"})
    CHECK(runtime_invasion_refusal(code) != nullptr);
  CHECK(runtime_invasion_refusal("full") == nullptr && runtime_invasion_refusal("not_found") == nullptr);
  CHECK(runtime_invasion_refusal(nullptr) == nullptr);
  runtime_invasion_reset();
  CHECK(runtime_invasion_available() == 0);
  runtime_invasion_set_available(1);
  CHECK(runtime_invasion_available() == 1);
  runtime_invasion_reset();
}

// One failed invader room.join per code: what the player is told, and how the attempt reads afterwards.
void TestInvasionFailureNotices() {
  struct Case {
    const char* code;
    bool notice;
  };
  for (const Case& c : {Case{"invasion_disabled", false}, Case{"invader_present", false}, Case{"full", false},
                        Case{"mode_mismatch", false}, Case{"not_public", false}, Case{"invasion_unknown", false},
                        Case{"not_found", false}, Case{"closed", false}, Case{"incompatible", true}, Case{"internal", true},
                        Case{"not_eligible", true}, Case{"not_normal", true}, Case{"squad_size", true},
                        Case{"host_unknown", true}, Case{"level_gap", true}}) {
    runtime_invasion_reset();
    runtime_invasion_set_clock([] { return g_now; });
    g_now = 5000;
    runtime_invasion_set_intent("squad-F");
    CHECK(runtime_invasion_session_join("squad-F") == 1);
    runtime_invasion_session_room("squad-F", 77);
    CHECK(runtime_invasion_take_role(77) == INVASION_ROLE_INVADER);
    runtime_invasion_room_result(77, 0, c.code);
    const std::string notice = TakeNotice();
    CHECK(notice.empty() != c.notice);
    CHECK(TakeNotice().empty());
    // Never joined cooperatively by the game's retry; the Join_Invite screen takes its failed branch at once.
    CHECK(runtime_invasion_session_join("squad-F") == 0);
    CHECK(runtime_invasion_invite_failed("squad-F") == 1);
    // Another squad's cooperative join is untouched.
    CHECK(runtime_invasion_session_join("squad-G") == 1);
  }
  runtime_invasion_reset();
  runtime_invasion_set_clock([] { return g_now; });
  runtime_invasion_set_intent("squad-F");
  runtime_invasion_session_room("squad-F", 78);
  runtime_invasion_take_role(78);
  runtime_invasion_room_result(78, 1, nullptr);
  runtime_invasion_room_left(78);
  runtime_invasion_reset();
  runtime_invasion_set_clock(nullptr);
}

// INV-J8E563: Network_Manager lists a room its search found (the room is pick 4 at the push, its mission pick 1). The trap
// only reads: the game's own push runs on an unchanged stack, whatever the values are.
void TestOnlineMissionListed() {
  runtime_cheats_set_online(1);
  runtime_invasion_reset();
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);
  script_resolver_set_verified(1);
  Table room, mission;
  room.Set({{0xa53d8d05u, 0, HeapString("Alpha", 0)}});
  mission.Set({{0x32988ef9u, 0, kTrue}, {0xfdec93adu, 0, HeapString("lvl_tutorial", 0)}});
  runtime_invasion_map_viewing(1, 0);
  for (const std::vector<uint64_t>& values : {std::vector<uint64_t>{room.Value(), I(1), I(2), mission.Value(), I(3)},
                                              std::vector<uint64_t>{I(5), I(1), I(2), I(6), I(3)},
                                              std::vector<uint64_t>{mission.Value()}}) {
    std::vector<uint64_t> before = values;
    uint64_t opcode = 0;
    switch (values.size()) {
    case 5: opcode = vm.At(kMissionAddedSite, {values[0], values[1], values[2], values[3], values[4]}); break;
    default: opcode = vm.At(kMissionAddedSite, {values[0]}); break;
    }
    CHECK(opcode == 0x08);
    CHECK(std::equal(before.begin(), before.end(), vm.stack.begin()));
  }
  runtime_invasion_map_viewing(0, -1);
  script_traps_reset();
  runtime_invasion_reset();
  runtime_cheats_set_online(0);
}

// INV-N6F842: Data lists a UNX record (the mission pick 1 at the `setf target`: top - 16) and refuses others; the traps only
// read, so the game's own instructions run on an unchanged stack whatever the values are.
void TestOnlineMissionDataSites() {
  runtime_cheats_set_online(1);
  runtime_invasion_reset();
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_INVASION_BIT) ==
        SCRIPT_INVASION_BIT);
  script_resolver_set_verified(1);
  Table host, mission, target;
  host.Set({{0xcad77649u, 0, HeapString("Host", 0)}});
  mission.Set({{0x5c68a405u, 0, host.Value()}, {0xecad18b7u, 0, I(21)}, {0xfdec93adu, 0, HeapString("lvl_a", 0)}});
  target.Set({});
  runtime_invasion_map_viewing(1, 2);
  for (const std::vector<uint64_t>& values : {std::vector<uint64_t>{mission.Value(), target.Value()},
                                              std::vector<uint64_t>{I(5), I(6)}, std::vector<uint64_t>{mission.Value()}}) {
    const std::vector<uint64_t> before = values;
    const uint64_t opcode = values.size() == 2 ? vm.At(kListedSite, {values[0], values[1]}) : vm.At(kListedSite, {values[0]});
    CHECK(opcode == 0x14);
    CHECK(std::equal(before.begin(), before.end(), vm.stack.begin()));
  }
  for (const uint32_t site : {kTooManySite, kPsnSite, kBrokenSite}) {
    CHECK(vm.At(site, {I(1)}) == 0x08 && vm.stack[0] == I(1));
    CHECK(vm.At(site, {I(1)}) == 0x08);
  }
  runtime_invasion_map_viewing(0, -1);
  script_traps_reset();
  runtime_invasion_reset();
  runtime_cheats_set_online(0);
}

// INV-D8F316: every observer of the UNX online-mission event path at its real 1.06 site, on stacks laid out as the game's
// own interpreter leaves them there (probed with real VM execution). They only read: the stack and the opcode are unchanged
// whatever the values, and each stage is counted for the log.
void TestUnxEventPathStages() {
  constexpr uint32_t kEvent = 0x2d960d03u, kData = 0x349e4fe4u, kId = 0xecad18b7u, kHostPlatform = 0xe1f8b831u,
                     kMetadata = 0x18089c8au, kTestMode = 0x85709a14u, kBaseId = 0xaa7ce5aeu, kBaseType = 0x81cde999u,
                     kTarget = 0xad500973u;
  runtime_cheats_set_online(1);
  runtime_invasion_reset();
  InvasionVm vm;
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_UNX_DIAG_BIT) ==
        SCRIPT_UNX_DIAG_BIT);
  script_resolver_set_verified(1);
  Table meta, data, message, target, entry;
  meta.Set({{kTestMode, 0, kFalse}});
  // The game's tables are sorted by name hash.
  data.Set({{kMetadata, 0, meta.Value()}, {kBaseType, 0, HeapString("story_mission", 0)},
            {kBaseId, 0, HeapString("1201", 0)}, {kHostPlatform, 0, HeapString("orbis", 0)}, {kId, 0, I(1201)}});
  message.Set({{kEvent, 0, HeapString("onlineMissionCreated", 0)}, {kData, 0, data.Value()}});
  target.Set({{kId, 0, I(1201)}});
  entry.Set({{kTarget, 0, target.Value()}});
  const uint64_t created = HeapString("onlineMissionCreated", 0), updated = HeapString("onlineMissionUpdated", 0);

  struct Case {
    uint32_t site;
    uint64_t opcode;
    int stage;
    std::vector<uint64_t> stack;
  };
  const Case cases[] = {
      {0x6620u, 0x1c, INVASION_UNX_RECV_EVENT, {message.Value(), kTrue}},
      {0x6620u, 0x1c, INVASION_UNX_RECV_RESPONSE, {message.Value(), kFalse}},
      {0x6b74u, 0x2c, INVASION_UNX_DISPATCH, {message.Value(), created, created}},
      {0x6b47u, 0x1d, INVASION_UNX_DATA_TABLE, {message.Value(), kTrue}},
      {0x6693u, 0x2c, INVASION_UNX_USER, {message.Value(), I(0), I(0)}},
      {0x55bdu, 0x00, INVASION_UNX_HELPER, {HeapString("online_mission", 0), data.Value(), HeapString("event", 0), I(7)}},
      {0x58d6u, 0x2c, INVASION_UNX_PLATFORM, {data.Value(), kFalse, HeapString("orbis", 0), HeapString("orbis", 0)}},
      {0x58a3u, 0x1d, INVASION_UNX_TEST_PROP, {data.Value(), kFalse, kFalse}},
      {0x586fu, 0x1d, INVASION_UNX_TEST_META, {data.Value(), kFalse, kFalse}},
      {0x59b9u, 0x1d, INVASION_UNX_BASE_ID, {data.Value(), kTrue}},
      {0x59ccu, 0x1d, INVASION_UNX_BASE_TYPE, {data.Value(), kFalse}},
      {0x55efu, 0x08, INVASION_UNX_DROP_RECORD, {}},
      {0x5849u, 0x14, INVASION_UNX_DROP_TEST, {}},
      {0x58b2u, 0x14, INVASION_UNX_DROP_PLATFORM, {}},
      {0x5988u, 0x14, INVASION_UNX_DROP_BASE, {}},
      {0x565du, 0x08, INVASION_UNX_TO_DATA, {data.Value(), HeapString("Data", 0)}},
      {0x156bd1u, 0x00, INVASION_UNX_DATA_ENTRY, {entry.Value()}},
      {0x156bc9u, 0x00, INVASION_UNX_DATA_DUPLICATE, {entry.Value()}},
      {0x15685du, 0x08, INVASION_UNX_DATA_NO_BASE, {data.Value()}},
      {0x564656u, 0x00, INVASION_UNX_MAP_NEW, {entry.Value()}},
      {0x564670u, 0x08, INVASION_UNX_MAP_NO_TYPE, {target.Value()}},
  };
  for (const Case& c : cases) {
    const unsigned before = runtime_invasion_unx_stage_count(c.stage);
    CHECK(vm.AtValues(c.site, c.stack) == c.opcode);
    CHECK(std::equal(c.stack.begin(), c.stack.end(), vm.stack.begin()));
    CHECK(runtime_invasion_unx_stage_count(c.stage) == before + 1);
    // A stack shallower than the site's operands, or values of any type, are read as what they are and change nothing.
    CHECK(vm.At(c.site, {}) == c.opcode);
    CHECK(vm.At(c.site, {I(1), I(2), I(3), I(4), I(5)}) == c.opcode && vm.stack[4] == I(5));
  }
  // A comparison that does not match is no dispatch; only the call of an event record enters the helper.
  const unsigned dispatched = runtime_invasion_unx_stage_count(INVASION_UNX_DISPATCH);
  CHECK(vm.At(0x6aebu, {message.Value(), created, updated}) == 0x2c);
  CHECK(runtime_invasion_unx_stage_count(INVASION_UNX_DISPATCH) == dispatched);
  const unsigned helper = runtime_invasion_unx_stage_count(INVASION_UNX_HELPER);
  CHECK(vm.At(0x55bdu, {HeapString("online_mission", 0), data.Value(), HeapString("get", 0), I(7)}) == 0x00);
  CHECK(runtime_invasion_unx_stage_count(INVASION_UNX_HELPER) == helper);
  CHECK(runtime_invasion_unx_stage_count(INVASION_UNX_COUNT) == 0 && runtime_invasion_unx_stage_count(-1) == 0);
  runtime_invasion_map_viewing(1, 0);
  runtime_invasion_map_viewing(0, 0);
  script_traps_reset();
  runtime_invasion_reset();
  CHECK(runtime_invasion_unx_stage_count(INVASION_UNX_RECV_EVENT) == 0);
  runtime_cheats_set_online(0);
}

void TestRealInvasionSite() {
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    const std::filesystem::path stream = std::filesystem::path(ALN_SOURCE_DIR) / "game" / "prepared" / key / "stream.dat";
    const ExitGameScriptSite* block = exit_game_script_site(key);
    const ScriptBuild* build = script_hook_build(key);
    if (!block || !build || !std::filesystem::exists(stream)) {
      std::printf("  skipped the real invader join of %s: not prepared\n", key);
      continue;
    }
    std::ifstream in(stream, std::ios::binary);
    in.seekg(std::streamoff(block->block + EXIT_GAME_BLOCK_HEADER));
    std::vector<uint8_t> compressed(block->zsize);
    in.read(reinterpret_cast<char*>(compressed.data()), std::streamsize(compressed.size()));
    std::vector<uint8_t> data(block->dsize);
    uLongf size = block->dsize;
    CHECK(uncompress(data.data(), &size, compressed.data(), uLong(compressed.size())) == Z_OK && size == block->dsize);
    const char* why = "";
    const unsigned verified = script_sites_verify(data.data(), data.size(), build, SCRIPT_INVASION_BIT, &why);
    if (verified != SCRIPT_INVASION_BIT) std::printf("  %s invader join: %s\n", key, why);
    CHECK(verified == SCRIPT_INVASION_BIT);
    const unsigned observed = script_sites_verify(data.data(), data.size(), build, SCRIPT_UNX_DIAG_BIT, &why);
    if (observed != SCRIPT_UNX_DIAG_BIT) std::printf("  %s UNX mission observers: %s\n", key, why);
    CHECK(observed == SCRIPT_UNX_DIAG_BIT);
    const std::vector<uint8_t> original(data.begin() + build->code_base, data.begin() + build->code_base + build->code_size);
    constexpr unsigned kAll = kRealCheats | SCRIPT_INVASION_BIT | SCRIPT_UNX_DIAG_BIT;
    CHECK(script_sites_apply(data.data(), data.size(), build, kAll) == kAll);
    CHECK(LoaderCalls(data.data() + build->code_base, build->code_size) == LoaderCalls(original.data(), original.size()));
    script_traps_reset();
  }
}

void TestRealBytecode() {
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    const std::filesystem::path stream = std::filesystem::path(ALN_SOURCE_DIR) / "game" / "prepared" / key / "stream.dat";
    const ExitGameScriptSite* block = exit_game_script_site(key);
    const ScriptBuild* build = script_hook_build(key);
    if (!block || !build || !std::filesystem::exists(stream)) {
      std::printf("  skipped real bytecode of %s: not prepared\n", key);
      continue;
    }
    std::ifstream in(stream, std::ios::binary);
    in.seekg(std::streamoff(block->block + EXIT_GAME_BLOCK_HEADER));
    std::vector<uint8_t> compressed(block->zsize);
    in.read(reinterpret_cast<char*>(compressed.data()), std::streamsize(compressed.size()));
    std::vector<uint8_t> data(block->dsize);
    uLongf size = block->dsize;
    CHECK(uncompress(data.data(), &size, compressed.data(), uLong(compressed.size())) == Z_OK && size == block->dsize);
    const char* why = "";
    const unsigned expected = kRealCheats | SCRIPT_AIM_BIT;
    const unsigned verified = script_sites_verify(data.data(), data.size(), build, expected, &why);
    if (verified != expected) std::printf("  %s: %s\n", key, why);
    CHECK(verified == expected);
    const std::vector<uint8_t> original(data.begin() + build->code_base, data.begin() + build->code_base + build->code_size);
    CHECK(script_sites_apply(data.data(), data.size(), build, verified) == expected);
    // The block the game loads: its loader meets exactly the original native calls; what would move that walk is
    // trapped once the game runs its first trap (after loading), on the live code.
    const uint8_t* loaded = data.data() + build->code_base;
    CHECK(LoaderCalls(loaded, build->code_size) == LoaderCalls(original.data(), original.size()));
    unsigned deferred = 0;
    for (size_t i = 0; i < build->site_count; ++i) {
      const uint8_t byte = loaded[build->sites[i].offset];
      CHECK(byte == SCRIPT_TRAP_OPCODE || byte == build->sites[i].opcode);
      deferred += byte != SCRIPT_TRAP_OPCODE;
    }
    CHECK(deferred == script_traps_deferred() && deferred > 0 && !script_traps_deferred_live());
    // The interpreter's addressing on the real block: code = block + [block + 0x14], r11 = the instruction. Every
    // trap resolves to its own site and resumes the replaced opcode; a byte inside it is no trap.
    std::array<uint8_t, 0x100> machine{};
    std::array<uint8_t, 0x400> frame{};
    const uint64_t block_address = reinterpret_cast<uint64_t>(data.data());
    std::memcpy(frame.data() + frame.size() - 0x3c8, &block_address, 8);
    GuestRegs regs{};
    regs.rbp = reinterpret_cast<uint64_t>(frame.data() + frame.size());
    regs.r10 = reinterpret_cast<uint64_t>(machine.data());
    for (size_t i = 0; i < build->site_count; ++i) {
      const ScriptSite& site = build->sites[i];
      regs.r11 = block_address + build->code_base + site.offset;
      regs.rbx = SCRIPT_TRAP_OPCODE;
      script_trap_handler(&regs);
      CHECK(regs.rbx == site.opcode);
      // After a one-byte instruction the next byte is the next instruction, which may be a site of its own.
      bool next_is_site = false;
      for (size_t j = 0; j < build->site_count; ++j) next_is_site = next_is_site || build->sites[j].offset == site.offset + 1;
      regs.r11 += 1;
      script_trap_handler(&regs);
      CHECK(next_is_site || regs.rbx == SCRIPT_TRAP_OPCODE);
    }
    CHECK(script_traps_deferred_live());
    for (size_t i = 0; i < build->site_count; ++i) CHECK(data[build->code_base + build->sites[i].offset] == SCRIPT_TRAP_OPCODE);
    std::printf("  %s: %zu script sites verified and trapped, %u after the loader\n", key, build->site_count, deferred);
    script_traps_reset();
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// ALN-NOCLIP: No Clip switches the player machine's own free-movement handler (`wallhack`) and screens its ground probe.

using aln::noclip::Vec3;

constexpr uint32_t kWallhack = 0xebbe661fu, kWallhackMarker = 0x9c194c7du, kPos = 0x4cf50319u, kMoveSpeed = 0x1e81309cu,
                   kAlive = 0xed0efa3bu, kIsRushing = 0xcfca0096u, kTransform = 0x40e9eadcu, kRigidbody = 0xe969be1eu,
                   kHit = 0x42355e4eu, kHitPos = 0x5caa101au, kFreeMoveRamp = 0x97ac9451u;
constexpr uint32_t kNoClipFlags[] = {0xcea366b1u, 0xfd0b21c8u, 0x4d7d5e2au, 0xc3b99de5u,
                                     0xcadd8266u, 0x209af17du, 0x1fb5927au};
constexpr uint64_t kVec3 = 0x1600000000000000ull;
constexpr int64_t kFrameMs = 16;

bool Near(const Vec3& a, const Vec3& b, float within = 0.01f) {
  return std::fabs(a.x - b.x) <= within && std::fabs(a.y - b.y) <= within && std::fabs(a.z - b.z) <= within;
}

aln::noclip::Frame Standing(int64_t ms, Vec3 pos) {
  aln::noclip::Frame f;
  f.now_ms = ms;
  f.machine = 7;
  f.has_pos = true;
  f.pos = pos;
  return f;
}

aln::noclip::Probe GroundAt(Vec3 marker, Vec3 at, bool hit = true) {
  aln::noclip::Probe p;
  p.machine = 7;
  p.hit = hit;
  p.has_at = true;
  p.at = at;
  p.has_marker = true;
  p.marker = marker;
  return p;
}

// Off stays Off and silent; On toggles once and keeps the enable spot as the safe position. The marker is never pulled
// back to the character: a body held up by a wall must not hold the marker with it.
void TestNoClipControlBasics() {
  using namespace aln::noclip;
  Control c;
  CHECK(c.idle() && c.phase() == Phase::Off && !c.has_safe() && !c.held());
  Frame f = Standing(0, {1.0f, 0.0f, 1.0f});
  bool quiet = true;
  for (int i = 0; i < 200; ++i) {
    f.now_ms += kFrameMs;
    f.move_speed = float(i % 2);
    const Decision d = c.Step(f);
    quiet = quiet && !d.toggle && !d.place && !d.ignored && d.event == Event::None;
  }
  CHECK(quiet && c.idle());
  f.wanted = true;
  Decision d = c.Step(f);
  CHECK(d.toggle && !d.place && d.event == Event::Enabled && c.phase() == Phase::Free);
  CHECK(c.has_safe() && Near(c.safe(), {1.0f, 0.0f, 1.0f}) && c.height() == 0.0f);
  f.free_mode = true;
  f.has_marker = true;
  f.marker = f.pos;
  d = c.Step(f);
  CHECK(!d.toggle && !d.place && d.event == Event::None);
  f.marker = {13.0f, 0.0f, 1.0f};
  d = c.Step(f);
  CHECK(!d.place && !d.toggle);
  f.has_marker = false;
  d = c.Step(f);
  CHECK(d.place && Near(d.at, {1.0f, 0.0f, 1.0f}));
  f.has_marker = true;
  f.marker = {std::nanf(""), 0.0f, 0.0f};
  CHECK(c.Step(f).place);
  f.marker = f.pos;

  // Off again in open space: the character walks a step and the spot holds, with no placement.
  f.wanted = false;
  d = c.Step(f);
  CHECK(d.toggle && d.event == Event::Disabled && c.phase() == Phase::Settling);
  f.free_mode = false;
  f.move_speed = 1.0f;
  bool placed = false;
  int confirmed = 0;
  for (int i = 1; i <= 8; ++i) {
    f.now_ms += kFrameMs;
    f.pos.x = 1.0f + 0.2f * float(i);
    d = c.Step(f);
    placed = placed || d.place || d.toggle;
    confirmed += d.event == Event::Confirmed;
  }
  CHECK(!placed && confirmed == 1 && c.idle());
  CHECK(std::string(EventText(Event::Enabled)) == "No Clip enabled" &&
        std::string(EventText(Event::Disabled)) == "No Clip disabled" &&
        std::string(EventText(Event::Rejected)) == "No Clip rejected" &&
        std::string(EventText(Event::Restored)) == "No Clip safe position restored" &&
        std::string(EventText(Event::RecoveryFailed)).find("No Clip safe-position recovery failed") == 0 &&
        std::string(EventText(Event::GroundRejected)).find("No Clip movement held: the ground probe found nothing") == 0 &&
        std::string(EventText(Event::BelowGround)).find("No Clip height not held") == 0 &&
        std::string(EventText(Event::Crossing)).find("keeps its height") != std::string::npos &&
        std::string(EventText(Event::Returning)).find("No Clip off: returning") == 0 &&
        std::string(EventText(Event::Confirmed)).find("normal movement confirmed") != std::string::npos &&
        EventText(Event::None) == nullptr);
  for (const Event event : {Event::MovementActive, Event::MovementBlocked}) CHECK(EventText(event) != nullptr);
}

// The ground probe's answer gives the placement its height. The game's ray reports the highest ground-layer surface from
// 100 above the marker: a train's roof, a crate stack or a wall's top never lift the character (alienation_233), a pit
// never drops it, and stairs and slopes are followed a little per unit of movement. Only nothing at all holds the marker.
void TestNoClipControlGround() {
  using namespace aln::noclip;
  Control c;
  Frame f = Standing(0, {1.0f, 2.0f, 1.0f});
  f.wanted = true;
  c.Step(f);
  const auto ground = [&](float x, float surface) { return c.Ground(GroundAt({x, 2.0f, 1.0f}, {x, surface, 1.0f})); };
  GroundDecision g = ground(1.1f, 2.0f);
  CHECK(g.accept && g.set_height && g.height == 2.0f && !g.place && g.event == Event::None);
  // A stair step up: followed by at most kFollowMin + kMaxSlope * the step's length per frame.
  g = ground(1.2f, 2.25f);
  CHECK(g.accept && std::fabs(g.height - (2.0f + kFollowMin + 0.1f * kMaxSlope)) < 1e-4f);
  for (int i = 0; i < 4; ++i) g = ground(1.3f + 0.1f * float(i), 2.25f);
  CHECK(g.height == 2.25f && c.height() == 2.25f);
  // A train's roof, a crate stack and a wall's top above the marker: the character keeps its height under them.
  bool kept = true;
  int crossing = 0;
  for (const float top : {2.25f + kStepUp + 0.05f, 3.4f, 5.25f, 22.0f}) {
    g = ground(2.0f, top);
    kept = kept && g.accept && g.set_height && g.height == 2.25f && !g.place;
    crossing += g.event == Event::Crossing;
  }
  CHECK(kept && crossing == 1 && c.height() == 2.25f);
  // A pit under the marker: the height is kept over it too.
  g = ground(2.5f, -60.0f);
  CHECK(g.accept && g.height == 2.25f && c.height() == 2.25f && g.event == Event::None);
  // A slope down, gradually.
  for (int i = 0; i < 20; ++i) g = ground(3.0f + 0.1f * float(i), 2.25f - 0.05f * float(i + 1));
  CHECK(std::fabs(c.height() - 1.25f) < 1e-3f);
  // Nothing at all under the marker (the edge of the level): the marker goes back to the last good spot.
  g = c.Ground(GroundAt({9.0f, 1.25f, 1.0f}, {}, false));
  CHECK(!g.accept && !g.set_height && g.place && Near(g.at, {4.9f, 1.25f, 1.0f}) && g.event == Event::GroundRejected);
  CHECK(c.Ground(GroundAt({9.0f, 1.25f, 1.0f}, {}, false)).event == Event::None);
  aln::noclip::Probe bad = GroundAt({4.0f, 2.0f, 1.0f}, {4.0f, 2.0f, 1.0f});
  bad.has_at = false;
  CHECK(!c.Ground(bad).accept);
  bad = GroundAt({4.0f, 2.0f, 1.0f}, {std::nanf(""), 2.0f, 1.0f});
  CHECK(!c.Ground(bad).accept);
  // A probe without a readable marker still gets the held height, never a jump.
  bad = GroundAt({4.0f, 2.0f, 1.0f}, {4.0f, 1.5f, 1.0f});
  bad.has_marker = false;
  g = c.Ground(bad);
  CHECK(g.accept && std::fabs(g.height - (1.25f + kFollowMin)) < 1e-4f);
  // Another machine of the slot, or No Clip not moving the character: the game's own answer stands.
  aln::noclip::Probe other = GroundAt({5.0f, 2.0f, 1.0f}, {5.0f, -100.0f, 1.0f});
  other.machine = 9;
  g = c.Ground(other);
  CHECK(g.accept && !g.set_height && !g.place && g.event == Event::None);
  Control off;
  g = off.Ground(GroundAt({5.0f, 2.0f, 1.0f}, {5.0f, -100.0f, 1.0f}));
  CHECK(g.accept && !g.set_height);
  // Turned On again: the held height is the character's own there, and crossing is reported again.
  c.Reset();
  f.pos = {1.0f, 30.0f, 1.0f};
  c.Step(f);
  CHECK(c.height() == 30.0f);
  g = c.Ground(GroundAt({2.0f, 30.0f, 1.0f}, {2.0f, 2.0f, 1.0f}));
  CHECK(g.event == Event::Crossing && g.height == 30.0f);
}

// The manual ground reset: the next free frame probes at the character's own horizontal position, and the hit is taken
// whatever its height (a stair-step limit would keep the held one), keeping the horizontal position. No hit leaves
// everything as it was and never queues the last good spot.
void TestNoClipControlGroundReset() {
  using namespace aln::noclip;
  Control c;
  Frame f = Standing(0, {1.0f, 2.0f, 1.0f});
  f.wanted = true;
  c.Step(f);
  f.free_mode = true;
  f.has_marker = true;
  f.marker = f.pos;
  CHECK(c.phase() == Phase::Free && c.height() == 2.0f);
  // The character under ground above its held height: the probe's hit is accepted.
  f.pos = {2.0f, -3.0f, 1.0f};
  c.RequestGroundReset();
  Decision d = c.Step(f);
  CHECK(d.place && Near(d.at, {2.0f, 2.0f, 1.0f}));
  GroundDecision g = c.Ground(GroundAt({2.0f, 2.0f, 1.0f}, {2.0f, 5.0f, 1.0f}));
  CHECK(g.accept && g.set_height && g.height == 5.0f && g.place && Near(g.at, {2.0f, 5.0f, 1.0f}) &&
        g.event == Event::GroundReset && c.height() == 5.0f);
  // Above the ground: the drop is accepted too, and the horizontal position is the character's.
  f.pos = {3.0f, 20.0f, 1.0f};
  c.RequestGroundReset();
  d = c.Step(f);
  CHECK(d.place && Near(d.at, {3.0f, 5.0f, 1.0f}));
  g = c.Ground(GroundAt({3.0f, 5.0f, 1.0f}, {3.0f, 0.0f, 1.0f}));
  CHECK(g.accept && g.height == 0.0f && g.place && Near(g.at, {3.0f, 0.0f, 1.0f}) && c.height() == 0.0f);
  // No ground: the character stays where it is, and the last good spot is never queued.
  f.pos = {9.0f, 0.0f, 1.0f};
  c.RequestGroundReset();
  d = c.Step(f);
  CHECK(d.place && Near(d.at, {9.0f, 0.0f, 1.0f}));
  g = c.Ground(GroundAt({9.0f, 0.0f, 1.0f}, {}, false));
  CHECK(!g.accept && !g.set_height && !g.place && g.event == Event::GroundResetFailed && c.height() == 0.0f);
  // The probe did not run at the character's position: refused rather than placing it on another spot's ground.
  c.RequestGroundReset();
  d = c.Step(f);
  CHECK(d.place);
  g = c.Ground(GroundAt({20.0f, 0.0f, 1.0f}, {20.0f, 5.0f, 1.0f}));
  CHECK(!g.accept && !g.place && g.event == Event::GroundResetFailed && c.height() == 0.0f);
  // A request made while No Clip is off is dropped by the frame that turns it on.
  Control off;
  off.RequestGroundReset();
  f.wanted = true;
  f.free_mode = false;
  d = off.Step(f);
  CHECK(d.toggle && d.event == Event::Enabled && !d.place && off.phase() == Phase::Free);
  // And a request made as No Clip goes off does not place anything.
  c.RequestGroundReset();
  f.wanted = false;
  f.free_mode = true;
  d = c.Step(f);
  CHECK(!d.place && d.event == Event::Disabled);
  CHECK(std::string(EventText(Event::GroundReset)).find("placed on the ground") != std::string::npos &&
        std::string(EventText(Event::GroundResetFailed)).find("no ground under the character") != std::string::npos);
}

// The marker store: the game's step without its ramp, at the walking speed per unit of move_speed, at the held height.
// The game's own step is 10 * delta_t * move_speed * ramp: alienation_233's speed.
void TestNoClipControlSteer() {
  using namespace aln::noclip;
  Control c;
  Frame f = Standing(0, {1.0f, 2.0f, 1.0f});
  f.wanted = true;
  f.walk_rate = 4.5f;
  c.Step(f);
  CHECK(c.rate() == 4.5f && c.measured());
  const Vec3 stored{1.0f, 2.0f, 1.0f};
  for (const float ramp : {1.0f, 1.7f, 3.3f}) {
    for (const float stick : {0.5f, 1.0f, 2.0f}) {
      const float dt = 1.0f / 60.0f;
      const float game = 10.0f * dt * stick * ramp;
      const Vec3 next = c.Steer(7, stored, {stored.x + 0.6f * game, 9.0f, stored.z + 0.8f * game}, ramp);
      const float expected = 4.5f * stick * dt;
      CHECK(std::fabs(Horizontal(next, stored) - expected) < 1e-5f && next.y == 2.0f);
      CHECK(std::fabs((next.x - stored.x) * 0.8f - (next.z - stored.z) * 0.6f) < 1e-6f);
    }
  }
  // Movement Speed's multiplier scales the distance itself, once, from the same base, at once in both directions.
  for (const int multiplier : {1, 2, 4, 2, 1}) {
    const float dt = 1.0f / 60.0f, game = 10.0f * dt * 1.0f * 2.0f;
    const Vec3 next = c.Steer(7, stored, {stored.x + game, 2.0f, stored.z}, 2.0f, multiplier);
    CHECK(std::fabs(Horizontal(next, stored) - 4.5f * dt * float(multiplier)) < 1e-5f);
  }
  CHECK(std::fabs(Horizontal(c.Steer(7, stored, {stored.x + 1.0f, 2.0f, stored.z}, 1.0f, 0), stored) - 0.45f) < 1e-5f);
  const Vec3 fast = c.Steer(7, stored, {stored.x + 300.0f, 2.0f, stored.z}, 1.0f, 4);
  CHECK(std::fabs(Horizontal(fast, stored) - 4.0f * 4.5f * kMaxMoveSpeed * kMaxStepSeconds) < 1e-3f);
  // An unreadable ramp counts as the game's floor of 1; a hitch never steps further than kMaxStepSeconds of walking.
  const Vec3 unread = c.Steer(7, stored, {stored.x + 10.0f / 60.0f, 2.0f, stored.z}, std::nanf(""));
  CHECK(std::fabs(Horizontal(unread, stored) - 4.5f / 60.0f) < 1e-5f);
  const Vec3 hitch = c.Steer(7, stored, {stored.x + 300.0f, 2.0f, stored.z}, 1.0f);
  CHECK(std::fabs(Horizontal(hitch, stored) - 4.5f * kMaxMoveSpeed * kMaxStepSeconds) < 1e-4f);
  // Another machine, or not moving freely: the game's marker as it is.
  const Vec3 next{5.0f, 2.0f, 1.0f};
  CHECK(Near(c.Steer(9, stored, next, 2.0f), next));
  Control off;
  CHECK(Near(off.Steer(7, stored, next, 2.0f), next));
  // Nothing measured: the game's base without its ramp.
  Control unmeasured;
  f.walk_rate = 0.0f;
  unmeasured.Step(f);
  CHECK(!unmeasured.measured() && unmeasured.rate() == kFreeMoveBaseRate);
  const Vec3 base = unmeasured.Steer(7, stored, {stored.x + 10.0f * 2.0f / 60.0f * 2.5f, 2.0f, stored.z}, 2.5f);
  CHECK(std::fabs(Horizontal(base, stored) - 10.0f * 2.0f / 60.0f) < 1e-4f);
  f.walk_rate = 2.0f * kFreeMoveBaseRate;
  Control implausible;
  implausible.Step(f);
  CHECK(!implausible.measured() && implausible.rate() == kFreeMoveBaseRate);
}

// The walking speed: the fastest steady window of normal movement per unit of move_speed, at any frame rate; free
// movement, rushing, a dead or scripted character, a light stick, hitches and teleports never count.
void TestNoClipWalkRate() {
  using namespace aln::noclip;
  for (const float fps : {30.0f, 60.0f, 120.0f, 144.0f}) {
    WalkRate w;
    double now = 1000.0;
    Vec3 pos{0.0f, 0.0f, 0.0f};
    for (int i = 0; i < int(fps * 2.0f); ++i) {
      now += 1000.0 / fps;
      pos.x += 5.0f * 1.5f / fps;
      w.Observe(int64_t(now), true, pos, 1.5f);
    }
    CHECK(std::fabs(w.rate() - 5.0f) < 0.15f);
  }
  WalkRate w;
  Vec3 pos{};
  int64_t now = 0;
  const auto run = [&](int frames, float speed, float stick, bool normal, float jump = 0.0f) {
    for (int i = 0; i < frames; ++i) {
      now += 16;
      pos.x += speed * stick * 0.016f + (i == frames / 2 ? jump : 0.0f);
      w.Observe(now, normal, pos, stick);
    }
  };
  run(60, 30.0f, 1.0f, false);
  run(60, 4.0f, 0.3f, true);
  CHECK(w.rate() == 0.0f);
  run(60, 3.0f, 1.0f, true);
  CHECK(std::fabs(w.rate() - 3.0f) < 0.1f);
  run(60, 1.0f, 1.0f, true);
  CHECK(std::fabs(w.rate() - 3.0f) < 0.1f);
  run(25, 3.0f, 1.0f, true, 6.0f);
  CHECK(std::fabs(w.rate() - 3.0f) < 0.1f);
  run(60, 40.0f, 1.0f, true);
  CHECK(std::fabs(w.rate() - 3.0f) < 0.1f);
  now += 500;
  run(60, 3.5f, 1.0f, true);
  CHECK(std::fabs(w.rate() - 3.5f) < 0.1f);
}

// Off where no ground holds the character at its height (inside a train, a crate stack or a wall, over a pit): free
// movement first carries it back to the last spot the body was found holding on ground, then lets go there.
void TestNoClipControlLeaveUnsupported() {
  using namespace aln::noclip;
  Control c;
  Frame f = Standing(0, {0.0f, 2.0f, 1.0f});
  f.wanted = true;
  c.Step(f);
  f.free_mode = f.has_marker = true;
  for (int i = 1; i <= 10; ++i) {
    f.now_ms += kFrameMs;
    f.marker = {0.2f * float(i), 2.0f, 1.0f};
    c.Ground(GroundAt(f.marker, {f.marker.x, 2.0f, 1.0f}));
    f.pos = f.marker;
    c.Step(f);
  }
  CHECK(Near(c.safe(), {2.0f, 2.0f, 1.0f}));
  // Inside a train: placed under its roof.
  for (int i = 11; i <= 20; ++i) {
    f.now_ms += kFrameMs;
    f.marker = {0.2f * float(i), 2.0f, 1.0f};
    c.Ground(GroundAt(f.marker, {f.marker.x, 5.0f, 1.0f}));
    f.pos = f.marker;
    c.Step(f);
  }
  CHECK(Near(c.safe(), {2.0f, 2.0f, 1.0f}));
  f.wanted = false;
  Decision d = c.Step(f);
  CHECK(!d.toggle && d.place && Near(d.at, {2.0f, 2.0f, 1.0f}) && d.event == Event::Returning &&
        c.phase() == Phase::Recovering);
  // The placement there gets the spot's own height, whatever the probe finds above it.
  GroundDecision g = c.Ground(GroundAt({2.0f, 2.0f, 1.0f}, {2.0f, 5.0f, 1.0f}));
  CHECK(g.accept && g.set_height && g.height == 2.0f);
  f.now_ms += kFrameMs;
  f.pos = {2.0f, 2.0f, 1.0f};
  d = c.Step(f);
  CHECK(d.toggle && d.event == Event::Disabled && c.phase() == Phase::Settling);
  // Off on ground at the height: straight away, as before.
  Control open;
  Frame o = Standing(0, {0.0f, 0.0f, 0.0f});
  o.wanted = true;
  open.Step(o);
  o.free_mode = o.has_marker = true;
  o.marker = {0.3f, 0.0f, 0.0f};
  open.Ground(GroundAt(o.marker, {0.3f, 0.0f, 0.0f}));
  o.wanted = false;
  d = open.Step(o);
  CHECK(d.toggle && d.event == Event::Disabled && open.phase() == Phase::Settling);
  // A placement the body was not found at (pushed out of a wall) never becomes the spot to return to.
  Control pushed;
  Frame q = Standing(0, {0.0f, 0.0f, 0.0f});
  q.wanted = true;
  pushed.Step(q);
  q.free_mode = q.has_marker = true;
  q.marker = {6.0f, 0.0f, 0.0f};
  pushed.Ground(GroundAt(q.marker, {6.0f, 0.0f, 0.0f}));
  q.pos = {4.0f, 0.0f, 0.0f};
  pushed.Step(q);
  CHECK(Near(pushed.safe(), {0.0f, 0.0f, 0.0f}));
  // alienation_235: with nothing under it, the body is read a physics step after each placement a steady 0.50 to 0.58
  // under the held height, for seconds, while the marker moves on. The next placement undoes it: the crossing goes on, the
  // marker is never put back, and it is reported once per enable.
  q.marker = {0.4f, 0.0f, 0.0f};
  pushed.Ground(GroundAt(q.marker, {0.4f, 0.0f, 0.0f}));
  q.pos = q.marker;
  pushed.Step(q);
  int reports = 0;
  Correction steady;
  for (int i = 0; i < 190; ++i) {
    q.now_ms += kFrameMs;
    q.marker.x += 0.09f;
    pushed.Ground(GroundAt(q.marker, {q.marker.x, 5.0f, 0.0f}));
    q.pos = {q.marker.x - 0.09f, -std::min(0.50f + 0.004f * float(i), 0.58f), 0.0f};
    d = pushed.Step(q);
    CHECK(!d.place && d.event != Event::BelowGround);
    if (d.correction.report) {
      ++reports;
      steady = d.correction;
    }
  }
  CHECK(reports == 1 && steady.kept && !steady.supported && std::fabs(steady.first - 0.504f) < 0.01f &&
        steady.last <= 0.58f + 1e-4f && steady.ms >= kSagPersistMs && pushed.height() == 0.0f);
  CHECK(Near(pushed.safe(), {0.4f, 0.0f, 0.0f}) && q.marker.x > 17.0f);
  char line[384];
  DescribeCorrection(steady, line, sizeof(line));
  CHECK(std::string(line).find("No Clip body offset steady: held height 0.00, body -0.") == 0 &&
        std::string(line).find("ground at that height no") != std::string::npos);
  // A long frame (a save, a hitch) never counts.
  q.now_ms += 400;
  q.pos = {q.marker.x, -3.0f, 0.0f};
  d = pushed.Step(q);
  CHECK(!d.place && !d.correction.report);
  // Further under from one frame to the next while placed every frame: a fall, back on the last safe ground.
  int frames = 0;
  d = {};
  while (!d.place && frames < 100) {
    q.now_ms += kFrameMs;
    q.pos = {q.marker.x, -0.6f - 0.05f * float(frames), 0.0f};
    d = pushed.Step(q);
    ++frames;
  }
  CHECK(d.place && Near(d.at, {0.4f, 0.0f, 0.0f}) && d.event == Event::BelowGround && pushed.height() == 0.0f);
  CHECK(frames * kFrameMs <= kSagPersistMs + 2 * kFrameMs);
  CHECK(d.correction.report && !d.correction.kept && d.correction.last - d.correction.first > kSagGrowth &&
        Near(d.correction.to, {0.4f, 0.0f, 0.0f}));
  DescribeCorrection(d.correction, line, sizeof(line));
  CHECK(std::string(line).find("No Clip falling: held height 0.00") == 0 &&
        std::string(line).find("back to the last safe ground (0.40, 0.00, 0.00)") != std::string::npos);
}

// The game's own fall_through drop in free movement: skipped only for the slot's machine while No Clip moves it, and
// reported once per enable.
void TestNoClipControlFall() {
  using namespace aln::noclip;
  Control c;
  CHECK(!c.SkipsFall(7));
  Frame f = Standing(0, {1.0f, 0.0f, 1.0f});
  f.wanted = true;
  c.Step(f);
  CHECK(c.SkipsFall(7) && !c.SkipsFall(9));
  CHECK(c.FallSkipped() == Event::FallSkipped && c.FallSkipped() == Event::None);
  f.free_mode = f.has_marker = true;
  f.marker = f.pos;
  f.wanted = false;
  c.Step(f);
  CHECK(c.phase() == Phase::Settling && !c.SkipsFall(7));
  f.wanted = true;
  f.free_mode = false;
  c.Step(f);
  CHECK(c.SkipsFall(7) && c.FallSkipped() == Event::FallSkipped);
  CHECK(std::string(EventText(Event::FallSkipped)).find("fall-through drop was skipped") != std::string::npos);
}

// Leaves free movement at `left`, then runs `frames` frames of `motion`; returns the decisions' placements.
struct Leave {
  aln::noclip::Control c;
  aln::noclip::Frame f;
  Vec3 safe{1.0f, 0.0f, 1.0f};

  explicit Leave(Vec3 left) {
    f = Standing(1000, safe);
    f.wanted = true;
    c.Step(f);
    f.free_mode = true;
    f.has_marker = true;
    f.pos = f.marker = left;
    c.Step(f);
    f.wanted = false;
    c.Step(f);
    f.free_mode = false;
  }

  aln::noclip::Decision Until(aln::noclip::Phase phase, int limit, int* frames = nullptr) {
    aln::noclip::Decision d;
    int n = 0;
    while (c.phase() != phase && n < limit) {
      f.now_ms += kFrameMs;
      d = c.Step(f);
      ++n;
    }
    if (frames) *frames = n;
    return d;
  }
};

// Each way out of a wall is caught while leaving; the recovery is the game's own placement at the safe spot, it counts
// only with the character at the safe spot's height, and the restored spot is watched again before No Clip lets go.
void TestNoClipControlRecovery() {
  using namespace aln::noclip;
  {
    Leave l({5.0f, 0.0f, 1.0f});
    CHECK(l.c.phase() == Phase::Settling);
    l.f.move_speed = 1.0f;
    int frames = 0;
    Decision d = l.Until(Phase::Recovering, 200, &frames);
    CHECK(l.c.phase() == Phase::Recovering && d.toggle && d.place && Near(d.at, l.safe));
    CHECK(frames * kFrameMs >= kStuckMs && frames * kFrameMs <= kStuckMs + 3 * kFrameMs);
    l.f.free_mode = true;
    l.f.pos = l.safe;
    d = l.c.Step(l.f);
    CHECK(d.toggle && !d.place && d.event == Event::Restored && l.c.phase() == Phase::Settling);
    l.f.free_mode = false;
    int confirmed = 0;
    for (int i = 1; i <= 8; ++i) {
      l.f.now_ms += kFrameMs;
      l.f.pos.x = l.safe.x + 0.2f * float(i);
      confirmed += l.c.Step(l.f).event == Event::Confirmed;
    }
    CHECK(confirmed == 1 && l.c.idle());
  }
  {
    // The alienation_223 shape: at the safe spot's x and z but far under its floor is not restored.
    Leave l({5.0f, 0.0f, 1.0f});
    l.f.pos = {5.0f, -2.0f - kFallDrop, 1.0f};
    l.f.now_ms += kFrameMs;
    l.c.Step(l.f);
    CHECK(l.c.phase() == Phase::Recovering);
    l.f.free_mode = true;
    l.f.pos = {l.safe.x, l.safe.y - 40.0f, l.safe.z};
    bool restored = false;
    Decision d;
    for (int i = 0; i < 10 && l.c.phase() == Phase::Recovering; ++i) {
      l.f.now_ms += kFrameMs;
      d = l.c.Step(l.f);
      restored = restored || d.event == Event::Restored;
    }
    CHECK(!restored && d.event == Event::RecoveryFailed && d.place && Near(d.at, l.safe) && l.c.held());
    CHECK(l.c.phase() == Phase::Free && l.c.height() == l.safe.y);
  }
  {
    Leave l({5.0f, 0.0f, 1.0f});
    l.f.now_ms += kFrameMs;
    l.f.pos = {5.0f + kEjectStep + 0.5f, 0.0f, 1.0f};
    const Decision d = l.c.Step(l.f);
    CHECK(l.c.phase() == Phase::Recovering && d.place && Near(d.at, l.safe));
  }
  {
    Leave l({5.0f, 0.0f, 1.0f});
    l.f.now_ms += kFrameMs;
    l.f.rushing = true;
    l.f.pos = {5.0f + kEjectStep + 0.5f, 0.0f, 1.0f};
    l.c.Step(l.f);
    CHECK(l.c.phase() != Phase::Recovering);
  }
  {
    // A dropped controller: no stick, no verdict; the spot is judged once the player moves again.
    Leave l({5.0f, 0.0f, 1.0f});
    bool acted = false;
    for (int i = 0; i < 600; ++i) {
      l.f.now_ms += kFrameMs;
      const Decision d = l.c.Step(l.f);
      acted = acted || d.toggle || d.place;
    }
    CHECK(!acted && l.c.phase() == Phase::Settling);
    l.f.move_speed = 1.0f;
    l.Until(Phase::Recovering, 60);
    CHECK(l.c.phase() == Phase::Recovering);
  }
  {
    Leave l({5.0f, 0.0f, 1.0f});
    l.f.now_ms += kSettleLimitMs + 1;
    l.c.Step(l.f);
    CHECK(l.c.idle());
  }
  {
    // Back On while leaving: free movement at once, and the spot reached through the wall never becomes the safe one.
    Leave l({5.0f, 0.0f, 1.0f});
    l.f.wanted = true;
    const Decision d = l.c.Step(l.f);
    CHECK(d.toggle && d.event == Event::Enabled && l.c.phase() == Phase::Free && Near(l.c.safe(), l.safe));
  }
  {
    // A restored spot that fails again is recovered kRecoveries times; then free movement stays on there.
    Leave l({5.0f, 0.0f, 1.0f});
    l.f.move_speed = 1.0f;
    int restored = 0;
    Decision d;
    for (int round = 0; round < 6 && !l.c.held(); ++round) {
      for (int i = 0; i < 200 && l.c.phase() == Phase::Settling; ++i) {
        l.f.now_ms += kFrameMs;
        d = l.c.Step(l.f);
      }
      if (l.c.held()) break;
      l.f.free_mode = true;
      l.f.pos = l.safe;
      d = l.c.Step(l.f);
      restored += d.event == Event::Restored;
      l.f.free_mode = false;
    }
    CHECK(restored == kRecoveries && l.c.held() && l.c.phase() == Phase::Free && d.event == Event::RecoveryFailed);
  }
}

// The safe spot no longer holds the character: free movement stays on there and the cheat must show On again.
void TestNoClipControlFailure() {
  using namespace aln::noclip;
  Leave l({5.0f, 0.0f, 1.0f});
  l.f.move_speed = 1.0f;
  l.Until(Phase::Recovering, 200);
  l.f.free_mode = true;
  Decision d;
  int frames = 0;
  while (l.c.phase() == Phase::Recovering && frames < 10) {
    l.f.now_ms += kFrameMs;
    d = l.c.Step(l.f);
    ++frames;
  }
  CHECK(frames == kPlaceAttempts && d.event == Event::RecoveryFailed && !d.toggle && d.place && Near(d.at, l.safe));
  CHECK(l.c.phase() == Phase::Free && l.c.held());
  for (int i = 0; i < 30; ++i) {
    l.f.now_ms += kFrameMs;
    d = l.c.Step(l.f);
    CHECK(!d.toggle && l.c.phase() == Phase::Free);
  }
  l.f.wanted = true;
  l.c.Step(l.f);
  CHECK(!l.c.held());
  l.f.wanted = false;
  d = l.c.Step(l.f);
  CHECK(d.toggle && d.event == Event::Disabled);
}

// Dead or scripted: never enabled (one Rejected per request), left without recovery; back when control returns.
void TestNoClipControlScripted() {
  using namespace aln::noclip;
  Control c;
  Frame f = Standing(0, {2.0f, 0.0f, 2.0f});
  f.wanted = true;
  f.scripted = true;
  int rejected = 0;
  for (int i = 0; i < 50; ++i) {
    f.now_ms += kFrameMs;
    const Decision d = c.Step(f);
    rejected += d.event == Event::Rejected;
    CHECK(!d.toggle);
  }
  CHECK(rejected == 1 && c.idle());
  f.scripted = false;
  Decision d = c.Step(f);
  CHECK(d.toggle && d.event == Event::Enabled);
  f.free_mode = true;
  f.has_marker = true;
  f.marker = f.pos;
  f.scripted = true;
  d = c.Step(f);
  CHECK(d.toggle && d.event == Event::None && c.idle() && !d.place);
  f.free_mode = false;
  f.pos = {40.0f, 0.0f, 40.0f};
  d = c.Step(f);
  CHECK(!d.toggle);
  f.scripted = false;
  d = c.Step(f);
  CHECK(d.toggle && d.event == Event::Enabled && Near(c.safe(), {40.0f, 0.0f, 40.0f}));
  f.wanted = false;
  c.Step(f);
  f.wanted = true;
  f.scripted = true;
  f.free_mode = false;
  c.Reset();
  CHECK(c.Step(f).event == Event::Rejected);
}

// One machine owns the slot; another (a second instance, or the next level's player) only after kOwnerStaleMs.
void TestNoClipControlOwners() {
  using namespace aln::noclip;
  Control c;
  Frame f = Standing(0, {3.0f, 0.0f, 3.0f});
  f.wanted = true;
  CHECK(c.Step(f).toggle);
  Frame other = f;
  other.machine = 9;
  other.now_ms += kOwnerStaleMs;
  const Decision ignored = c.Step(other);
  CHECK(ignored.ignored && !ignored.toggle && c.phase() == Phase::Free);
  other.now_ms = f.now_ms + kOwnerStaleMs + 1;
  other.pos = {90.0f, 0.0f, 90.0f};
  const Decision adopted = c.Step(other);
  CHECK(!adopted.ignored && adopted.toggle && adopted.event == Event::Enabled && Near(c.safe(), {90.0f, 0.0f, 90.0f}));
}

// Coordinates the game could not have produced are never kept or used.
void TestNoClipControlInvalid() {
  using namespace aln::noclip;
  for (const Vec3 bad : {Vec3{std::nanf(""), 0.0f, 0.0f}, Vec3{0.0f, INFINITY, 0.0f}, Vec3{2.0e6f, 0.0f, 0.0f}}) {
    Control c;
    Frame f = Standing(0, bad);
    f.wanted = true;
    const Decision d = c.Step(f);
    CHECK(!d.toggle && d.event == Event::Rejected && !c.has_safe());
  }
  Control c;
  Frame f = Standing(0, {});
  f.has_pos = false;
  f.wanted = true;
  CHECK(c.Step(f).event == Event::Rejected);
  Leave l({5.0f, 0.0f, 1.0f});
  l.f.move_speed = 1.0f;
  l.f.pos = {std::nanf(""), 0.0f, 0.0f};
  for (int i = 0; i < 200; ++i) {
    l.f.now_ms += kFrameMs;
    l.c.Step(l.f);
  }
  CHECK(l.c.phase() == Phase::Settling);
  CHECK(!Usable({std::nanf(""), 0, 0}) && !Usable({0, 0, -kWorldLimit}) && Usable({-100.0f, 3.0f, 900.0f}));
}

// One report that the character follows the marker on the ground, one that it stays behind (no action: the marker is
// never pulled back), and one that it is below the ground, which also puts the marker back on the last good spot.
void TestNoClipControlMovementReport() {
  using namespace aln::noclip;
  const auto enabled = [](Control& c) {
    Frame f = Standing(0, {1.0f, 0.0f, 1.0f});
    f.wanted = true;
    c.Step(f);
    f.free_mode = true;
    f.has_marker = true;
    f.marker = f.pos;
    return f;
  };
  {
    Control c;
    Frame f = enabled(c);
    int active = 0, other = 0;
    for (int i = 1; i <= 40; ++i) {
      f.now_ms += kFrameMs;
      f.pos.x = f.marker.x = 1.0f + 0.25f * float(i);
      const Decision d = c.Step(f);
      active += d.event == Event::MovementActive;
      other += d.event != Event::MovementActive && d.event != Event::None;
    }
    CHECK(active == 1 && other == 0);
  }
  {
    Control c;
    Frame f = enabled(c);
    int blocked = 0, placed = 0, active = 0;
    for (int i = 0; i < 400; ++i) {
      f.now_ms += kFrameMs;
      f.marker.x += 0.25f;
      const Decision d = c.Step(f);
      placed += d.place;
      blocked += d.event == Event::MovementBlocked;
      active += d.event == Event::MovementActive;
    }
    CHECK(blocked == 1 && placed == 0 && active == 0);
  }
  {
    Control c;
    Frame f = enabled(c);
    int active = 0, below = 0;
    Decision last;
    for (int i = 1; i <= 40; ++i) {
      f.now_ms += kFrameMs;
      f.pos.x = f.marker.x = 1.0f + 0.25f * float(i);
      f.pos.y = -0.5f * float(i);
      const Decision d = c.Step(f);
      active += d.event == Event::MovementActive;
      below += d.event == Event::BelowGround;
      if (d.event == Event::BelowGround) last = d;
    }
    CHECK(active == 0 && below == 1 && last.place && Near(last.at, {1.0f, 0.0f, 1.0f}));
  }
}

void TestNoClipControlRepeated() {
  using namespace aln::noclip;
  Control c;
  Frame f = Standing(0, {1.0f, 0.0f, 1.0f});
  int toggles = 0, enabled = 0, disabled = 0;
  for (int cycle = 0; cycle < 100; ++cycle) {
    f.wanted = true;
    Decision d = c.Step(f);
    toggles += d.toggle;
    enabled += d.event == Event::Enabled;
    f.free_mode = true;
    f.has_marker = true;
    f.marker = f.pos;
    c.Step(f);
    f.wanted = false;
    d = c.Step(f);
    toggles += d.toggle;
    disabled += d.event == Event::Disabled;
    f.free_mode = false;
    f.now_ms += kFrameMs;
  }
  CHECK(toggles == 200 && enabled == 100 && disabled == 100 && c.phase() == Phase::Settling && !c.held());
  CHECK(Near(c.safe(), {1.0f, 0.0f, 1.0f}));
}

// The player's free-movement handler as the bytecode runs it in all three builds, a world, and the character's rigid
// body. A model of what the game shows, not Havok:
// - toggle branch: a true flips `wallhack` (on: the marker starts at the character);
// - every frame the speed ramp becomes max(1, ramp * 0.995), or 1 with the stick at rest; with `wallhack` on it grows by
//   move_speed * delta_t * 0.5 and the marker moves by to_3d_dir(move_dir) * 10 * delta_t * move_speed * ramp; the
//   trapped `setv wallhack_marker_pos` stores it, the layer-20 ray from 100 above to 100 below finds the top ground-layer
//   surface under it, and the trapped `jt` on `hit` picks the hit path (the body is placed at the result's hit_pos as
//   the trap left it, keeping its velocity) or the game's own no-ground path (nothing placed);
// - the body walks with the stick at kModelWalk per unit of move_speed (the game's animation-driven speed); floors hold
//   it, walls and blocks stop it and push out what is inside them, nothing holds it in the air; a fall faster than a
//   floor is thick goes through the floor;
// - a body left KEYFRAMED (the request rigidbody_set_motion_type stores: wrapper + 0x12c, dirty bit 0x10 at + 0xc8)
//   gets no contacts at all and keeps falling: alienation_223's character under the map.
// The world along x: floor 0, a ramp to 5 (20-30), stairs of 0.25 to 8 (30-36), floor 8; a thick wall (4-16) on a layer
// the ray does not see, the floor running under it; a ground-layer crate stack 1.2 high (38-40); a pit floor at -60
// (44-46); a ground-layer train 3 high (50-52) and a wall 20 high (56-58); a hole (62-64); nothing from void_x on.
const std::vector<uint8_t> kNoClipCode = {0x18, 0xd6, 0xa5, 0xfe, 0xdd, 0x10, 0x60, 0x10, 0x71, 0x68, 0x1c, 0x00, 0x00, 0x00,
                                          0x00, 0x18, 0xd6, 0xa5, 0xfe, 0xdd, 0x10, 0x60, 0x10, 0x71, 0x68, 0x1d, 0x00, 0x00,
                                          0x00, 0x00, 0x28, 0x22, 0x19, 0x7d, 0x4c, 0x19, 0x9c, 0x17, 0x72, 0xa9, 0x3a, 0xa5,
                                          0x0b, 0x00, 0x11, 0x4e, 0x5e, 0x35, 0x42, 0x1c, 0x10, 0x00, 0x00, 0x00,
                                          0x00, 0x02, 0x17, 0x1f, 0x66, 0xbe, 0xeb, 0x04, 0x2c, 0x1c, 0x20, 0x00, 0x00, 0x00,
                                          0x08, 0x16, 0x14, 0x09, 0xa2, 0xad, 0x1d, 0x00, 0x1b, 0xc6, 0xc7, 0x1a, 0x00, 0x0e,
                                          0x01, 0x1d, 0x25, 0xbf, 0x1d, 0x00};
constexpr uint32_t kToggleMoving = 10, kToggleIdle = 25, kPlaceSite = 32, kGroundSite = 49, kResumeSite = 54,
                   kGetvSite = 56, kTrueSite = 61, kEqSite = 62, kEntrySite = 63, kFallSite = 83;
constexpr int32_t kKeyframed = 1, kDynamic = 2;
constexpr uint32_t kBodyType = 0x2b;
constexpr float kWallLo = 4.0f, kWallHi = 16.0f, kPitLo = 44.0f, kPitHi = 46.0f, kPitY = -60.0f;
constexpr float kLowLo = 50.0f, kLowHi = 52.0f, kLowTop = 11.0f, kCliffLo = 56.0f, kCliffHi = 58.0f, kCliffTop = 28.0f;
constexpr float kCrateLo = 38.0f, kCrateHi = 40.0f, kCrateTop = 9.2f;
constexpr float kHoleLo = 62.0f, kHoleHi = 64.0f;
constexpr float kModelWalk = 6.0f;
// Gravity per frame at 60 Hz (9.8 m/s^2), in metres per frame.
constexpr float kFloorThickness = 1.0f, kFallStep = 9.8f / 3600.0f, kBodyRadius = 0.5f;

bool Within(float x, float lo, float hi) { return x > lo && x < hi; }

float FloorY(float x) {
  if (Within(x, kPitLo, kPitHi)) return kPitY;
  if (x < 20.0f) return 0.0f;
  if (x < 30.0f) return (x - 20.0f) * 0.5f;
  if (x < 36.0f) return 5.0f + 0.25f * std::floor((x - 30.0f) * 2.0f);
  return 8.0f;
}

// A ground-layer block at x: its top.
bool Block(float x, float* top) {
  if (Within(x, kCrateLo, kCrateHi)) return *top = kCrateTop, true;
  if (Within(x, kLowLo, kLowHi)) return *top = kLowTop, true;
  if (Within(x, kCliffLo, kCliffHi)) return *top = kCliffTop, true;
  return false;
}

// The production Movement Speed function tail (getf; sub; clamp01; mul; pick 3; return), after the free-movement code.
const std::vector<uint8_t> kLegsCode = {0x11, 0x21, 0x9a, 0x0f, 0x52, 0x2a, 0x1f, 0x0e, 0x00,
                                        0x28, 0x0b, 0x03, 0x0c, 0x03, 0x02, 0x1e, 0x00, 0x01};
// ... and the player taking the frame's controls: ctrl = copy_as_table(message.controller_msg); getv player_idx.
const std::vector<uint8_t> kControlsCode = {0x00, 0x02, 0x0b, 0x00, 0x11, 0x7b, 0xb2, 0xed, 0xc7, 0x1f, 0xc1,
                                            0x00, 0x19, 0x32, 0xf7, 0xee, 0xe2, 0x17, 0xdd, 0x78, 0x8d, 0x3e};
std::vector<uint8_t> NoClipWithLegs() {
  std::vector<uint8_t> code = kNoClipCode;
  code.insert(code.end(), kLegsCode.begin(), kLegsCode.end());
  code.insert(code.end(), kControlsCode.begin(), kControlsCode.end());
  return code;
}
const uint32_t kLegsSite = uint32_t(kNoClipCode.size()) + 10;
const uint32_t kControlsSite = uint32_t(kNoClipCode.size() + kLegsCode.size());
constexpr uint32_t kControllerIdx = 0x0bc797e8u;

struct NoClipGame {
  Fixture bytecode = MakeBytecode(NoClipWithLegs());
  std::string moving = Hex(kNoClipCode, 0, 15), idle = Hex(kNoClipCode, 15, 30), place = Hex(kNoClipCode, 30, 42),
              ground = Hex(kNoClipCode, 42, 54), entry = Hex(kNoClipCode, 54, 68), fall_window = Hex(kNoClipCode, 68, 88),
              legs = Hex(kLegsCode, 0, kLegsCode.size()), controls = Hex(kControlsCode, 0, kControlsCode.size());
  std::array<ScriptSite, 12> rows{};
  ScriptBuild build{};
  Table self, result;
  std::array<uint8_t, 0x100> machine{};
  std::array<uint64_t, 16> stack{};
  std::array<uint64_t, 8> constants{};
  std::array<uint8_t, 0x400> frame{};
  std::array<uint8_t, 0x140> wrapper{};
  GuestRegs regs{};
  std::deque<std::array<float, 8>> vecs;
  uint32_t handle = 0x101;
  bool wallhack = false, alive = true, rushing = false, has_marker = false, valid_self = true, depenetrates = true;
  bool sync_runs = true, has_view = false;
  bool entry_passes = true, stops_before_store = false;  ///< the free-movement block's own test, and an abort in it
  bool reaches_resume = true, reaches_test = true;        ///< execution goes on after the toggle branch, to the test
  int stops_before_step = 0;                              ///< 1-3: execution ends before getv, true or eq
  // Normal walking through the game's locomotion: the Movement Speed site runs every step with `game_factor` (the armor
  // multiplier and boosts) and the body moves by what it leaves, as beh_vel does.
  bool locomotion = false;
  float game_factor = 1.0f;
  float walk_scale = 1.0f, wall_hi = kWallHi;  ///< walking against the marker's speed; how far the thick wall reaches
  int motion_requests = 0;
  std::array<float, 20> view_object{};
  int32_t motion = kDynamic;
  Vec3 pos{0.0f, 0.0f, 0.0f}, marker{};
  float fall = 0.0f;  ///< the body's vertical speed, per frame
  uint64_t pos_override = 0;
  float move_speed = 0.0f, void_x = 70.0f;
  float ramp = 1.0f, dt = 1.0f / 60.0f;
  double elapsed_ms = 0.0;
  uint64_t hit_pos = 0;  ///< the probe result's hit_pos, as the hit path reads it after the trap
  // 1.06 and KR: after placing, free movement asks for a fall_through message (pit triggers) and on true teleports the body
  // 10 units down.
  bool fall_triggers = false, teleport = false;
  int fall_asks = 0, drops = 0;
  float kick = 0.0f;  ///< a solver correction pushing the body down once, after the next physics step
  float terminal = 0.0f;  ///< > 0: with nothing holding it, the body moves this far down each step at once (a steady speed)
  Seat seat = LocalSeat(0);
  int controller = -1;  ///< the number of the player's controller; negative: the build has none
  uint32_t machine_name = kPlayerHash;
  std::vector<uint32_t> flags;
  uint8_t last_opcode = 0;
  int placements = 0, refused = 0;
  bool unusable_marker = false;  ///< a placement ever stored a coordinate the game could not have produced
  bool below_ground = false;     ///< the character was ever under the surface that holds it
  bool above_ground = false;     ///< ... or higher than it while free movement placed it
  float lowest = 0.0f;

  explicit NoClipGame(bool apply = true) {
    rows = {{{SCRIPT_ACTION_NOCLIP_TOGGLE, kToggleMoving, 0x1c, 10, moving.c_str()},
             {SCRIPT_ACTION_NOCLIP_TOGGLE, kToggleIdle, 0x1d, 10, idle.c_str()},
             {SCRIPT_ACTION_NOCLIP_PLACE, kPlaceSite, 0x19, 2, place.c_str()},
             {SCRIPT_ACTION_NOCLIP_GROUND, kGroundSite, 0x1c, 7, ground.c_str()},
             {SCRIPT_ACTION_NOCLIP_ENTRY, kEntrySite, 0x1c, 9, entry.c_str()},
             {SCRIPT_ACTION_NOCLIP_RESUME, kResumeSite, 0x00, 0, entry.c_str()},
             {SCRIPT_ACTION_NOCLIP_STEP, kGetvSite, 0x17, 2, entry.c_str()},
             {SCRIPT_ACTION_NOCLIP_STEP, kTrueSite, 0x04, 7, entry.c_str()},
             {SCRIPT_ACTION_NOCLIP_STEP, kEqSite, 0x2c, 8, entry.c_str()},
             {SCRIPT_ACTION_NOCLIP_FALL, kFallSite, 0x1d, 15, fall_window.c_str()},
             {SCRIPT_ACTION_MOVE_SPEED, kLegsSite, 0x0b, 10, legs.c_str()},
             {SCRIPT_ACTION_AIM_PLAYER, kControlsSite, 0x00, 0, controls.c_str()}}};
    build = {"TEST", 0, 0, 0, bytecode.code_base, bytecode.code_size, 1, rows.data(), rows.size(), 0, 0, 0, 0, 0};
    constants[1] = S(kPlayerHash);
    const int32_t slot = 0;
    std::memcpy(machine.data() + 0x90, &slot, 4);
    const uint64_t base = reinterpret_cast<uint64_t>(stack.data());
    std::memcpy(machine.data() + 0xa0, &base, 8);
    const uint64_t constants_address = reinterpret_cast<uint64_t>(constants.data());
    const uint64_t block = reinterpret_cast<uint64_t>(bytecode.data.data());
    std::memcpy(frame.data() + frame.size() - 0x3d0, &constants_address, 8);
    std::memcpy(frame.data() + frame.size() - 0x3c8, &block, 8);
    regs.rbp = reinterpret_cast<uint64_t>(frame.data() + frame.size());
    regs.r10 = reinterpret_cast<uint64_t>(machine.data());
    constexpr unsigned bits = kNoClip | kMove | SCRIPT_AIM_BIT;
    if (apply) CHECK(script_sites_apply(bytecode.data.data(), bytecode.data.size(), &build, bits) == bits);
  }

  uint64_t Vec(const Vec3& v) {
    std::array<float, 8>& object = vecs.emplace_back();
    object[4] = v.x;
    object[5] = v.y;
    object[6] = v.z;
    return kVec3 | reinterpret_cast<uint64_t>(object.data());
  }

  static Vec3 Read(uint64_t value) {
    const float* object = reinterpret_cast<const float*>(value & 0x00ffffffffffffffull);
    return {object[4], object[5], object[6]};
  }

  // The body is in the player's table: No Clip only reads it. Nothing but the game's own placement may ask anything of
  // it (no motion type, no layer).
  uint64_t Body() const { return (uint64_t(kBodyType) << 57) | (reinterpret_cast<uint64_t>(wrapper.data()) + 8); }
  bool BodyUntouched() const {
    return motion_requests == 0 && std::all_of(wrapper.begin() + 0x12c, wrapper.begin() + 0x130, [](uint8_t b) { return b == 0; }) &&
           std::all_of(wrapper.begin() + 0xcc, wrapper.begin() + 0xd0, [](uint8_t b) { return b == 0; }) && !(wrapper[0xc8] & 0x11);
  }
  bool Pending() const { return (wrapper[0xc8] & 0x10) != 0; }

  // rigidbody_set_transform as the native stores it: the matrix at +0xe0 (translation in its fourth row), bit 0x04.
  void RequestPlacement(const Vec3& at) {
    const float t[3] = {at.x, at.y, at.z};
    std::memcpy(wrapper.data() + 0x110, t, sizeof(t));
    wrapper[0xc8] = uint8_t(wrapper[0xc8] | 0x04);
    wrapper[0x1b] = 1;
    view_object[16] = at.x, view_object[17] = at.y, view_object[18] = at.z;
    has_view = true;
  }
  uint64_t View() const { return (uint64_t(0xd) << 57) | reinterpret_cast<uint64_t>(view_object.data()); }

  bool Ground(float x) const { return x < void_x && !Within(x, kHoleLo, kHoleHi); }

  // What the layer-20 ray from 100 above to 100 below the marker hits first: ground-layer surfaces only.
  bool ProbeTop(const Vec3& at, float* top) const {
    if (!Ground(at.x)) return false;
    if (!Block(at.x, top)) *top = FloorY(at.x);
    return *top <= at.y + 100.0f && *top >= at.y - 100.0f;
  }

  // The top of what holds the body at x, or no support: a block it stands on, else the highest floor under its
  // footprint.
  bool Support(float x, float* top) const {
    if (Block(x, top)) return true;
    bool any = false;
    for (const float at : {x - kBodyRadius, x, x + kBodyRadius}) {
      if (!Ground(at)) continue;
      *top = any ? std::max(*top, FloorY(at)) : FloorY(at);
      any = true;
    }
    return any;
  }

  bool InSolid(const Vec3& p) const {
    float top = 0.0f;
    return (Within(p.x, kWallLo, wall_hi) && p.y < FloorY(p.x) + 10.0f) || (Block(p.x, &top) && p.y < top);
  }

  float NearerFace(float x) const {
    for (const auto& [lo, hi] : {std::pair{kWallLo, wall_hi}, std::pair{kCrateLo, kCrateHi}, std::pair{kLowLo, kLowHi},
                                 std::pair{kCliffLo, kCliffHi}})
      if (Within(x, lo, hi)) return x - lo < hi - x ? lo : hi;
    return x;
  }

  void Sync() {
    std::vector<Entry> fields{{kStateMachine, 0, S(machine_name)},
                              {kAlive, 0, alive ? kTrue : kFalse},
                              {kWallhack, 0, wallhack ? kTrue : kFalse},
                              {kPos, 0, pos_override ? pos_override : Vec(pos)},
                              {kMoveSpeed, 0, F(move_speed)},
                              {kFreeMoveRamp, 0, F(ramp)},
                              {kIsRushing, 0, rushing ? kTrue : kFalse},
                              {kRigidbody, 0, Body()}};
    if (has_view) fields.push_back({kTransform, 0, View()});
    if (seat.index) fields.push_back({kPlayerIdx, 0, seat.index});
    if (seat.local) fields.push_back({kLocalPlayer, 0, seat.local});
    if (controller >= 0) fields.push_back({kControllerIdx, 0, I(controller)});
    if (has_marker) fields.push_back({kWallhackMarker, 0, Vec(marker)});
    for (const uint32_t flag : flags) fields.push_back({flag, 0, kTrue});
    std::sort(fields.begin(), fields.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
    self.Set(fields);
    const uint64_t self_value = valid_self ? self.Value() : 0;
    std::memcpy(machine.data() + 0x80, &self_value, 8);
    std::memcpy(machine.data(), &handle, 4);
  }

  void Run(uint32_t site, size_t depth) {
    const uint64_t top = reinterpret_cast<uint64_t>(stack.data() + depth);
    std::memcpy(machine.data() + 0x98, &top, 8);
    regs.r11 = reinterpret_cast<uint64_t>(bytecode.data.data() + bytecode.code_base + site);
    regs.rbx = SCRIPT_TRAP_OPCODE;
    script_trap_handler(&regs);
    last_opcode = uint8_t(regs.rbx);
  }

  // The probe's branch with the raycast result below the `hit` bool; returns whether the game takes the hit path.
  bool ProbeBranch(bool hit, const Vec3& at) {
    Sync();
    hit_pos = Vec(at);
    result.Set({{kHit, 0, hit ? kTrue : kFalse}, {kHitPos, 0, hit_pos}});
    stack[0] = result.Value();
    stack[1] = hit ? kTrue : kFalse;
    Run(kGroundSite, 2);
    CHECK(last_opcode == 0x1c);
    return stack[1] == kTrue;
  }

  void PhysicsStep(float dx, float dz) {
    if ((wrapper[0xc8] & 0x04) && sync_runs) {
      float t[3];
      std::memcpy(t, wrapper.data() + 0x110, sizeof(t));
      pos = {t[0], t[1], t[2]};
      wrapper[0xc8] = uint8_t(wrapper[0xc8] & ~0x04);
    }
    if (Pending()) {
      ++motion_requests;
      std::memcpy(&motion, wrapper.data() + 0x12c, 4);
      wrapper[0xc8] = uint8_t(wrapper[0xc8] & ~0x10);
    }
    dx *= walk_scale;
    dz *= walk_scale;
    if (motion == kKeyframed) {
      fall -= kFallStep;
      pos = {pos.x + dx, pos.y + fall, pos.z + dz};
      return;
    }
    if (InSolid(pos)) {
      if (depenetrates) pos.x = NearerFace(pos.x);
    } else {
      const Vec3 next{pos.x + dx, pos.y, pos.z + dz};
      if (!InSolid(next)) pos = next;
    }
    float top = 0.0f;
    const bool held = Support(pos.x, &top);
    if (held && pos.y <= top && pos.y >= top - kFloorThickness) {
      pos.y = top;
      fall = 0.0f;
      return;
    }
    fall = terminal > 0.0f ? -terminal : fall - kFallStep;
    const float next = pos.y + fall;
    if (held && pos.y > top && next <= top && next >= top - kFloorThickness) {
      pos.y = top;
      fall = 0.0f;
      return;
    }
    pos.y = next;
  }

  // One frame of dt with the stick where normal walking moves the body by (dx, dz); returns the toggle branch's value
  // after the trap.
  uint64_t Frame(float dx = 0.0f, float dz = 0.0f, size_t depth = 1) {
    const int64_t before = int64_t(elapsed_ms);
    elapsed_ms += double(dt) * 1000.0;
    g_now_ms += int64_t(elapsed_ms) - before;
    const float stick = std::hypot(dx, dz);
    move_speed = stick / (kModelWalk * dt);
    ramp = move_speed <= 0.1f ? 1.0f : std::max(1.0f, ramp * 0.995f);
    Sync();
    stack[0] = kFalse;
    const uint32_t site = move_speed > 0.1f ? kToggleMoving : kToggleIdle;
    Run(site, depth);
    CHECK(last_opcode == (site == kToggleMoving ? 0x1c : 0x1d));
    const uint64_t branch = stack[0];
    if (branch == kTrue) {
      if (wallhack) {
        wallhack = false;
      } else {
        marker = pos;
        has_marker = true;
        wallhack = true;
      }
    }
    const bool tested = wallhack && reaches_resume && reaches_test && !stops_before_step;
    if (wallhack && reaches_resume) {
      Sync();
      Run(kResumeSite, 0);
      CHECK(last_opcode == 0x00);
      const std::pair<uint32_t, uint8_t> steps[] = {{kGetvSite, 0x17}, {kTrueSite, 0x04}, {kEqSite, 0x2c}};
      for (int i = 0; i < 3 && (!stops_before_step || i + 1 < stops_before_step); ++i) {
        stack[i] = wallhack ? kTrue : kFalse;
        Run(steps[i].first, size_t(i));
        CHECK(last_opcode == steps[i].second);
      }
    }
    if (tested) {
      stack[0] = entry_passes ? kTrue : kFalse;
      Run(kEntrySite, 1);
      CHECK(last_opcode == 0x1c && stack[0] == (entry_passes ? kTrue : kFalse));
    }
    if (tested && entry_passes && !stops_before_store) {
      ramp += move_speed * dt * 0.5f;
      Sync();
      const float step = stick > 0.0f ? 10.0f * dt * move_speed * ramp / stick : 0.0f;
      const uint64_t next = Vec({marker.x + dx * step, marker.y, marker.z + dz * step});
      stack[0] = next;
      Run(kPlaceSite, 1);
      CHECK(last_opcode == 0x19);
      marker = Read(next);
      unusable_marker = unusable_marker || !aln::noclip::Usable(marker);
      float top = 0.0f;
      const bool hit = ProbeTop(marker, &top);
      const Vec3 at{marker.x, top, marker.z};
      if (ProbeBranch(hit, hit ? at : marker)) {
        RequestPlacement(Read(hit_pos));
        ++placements;
      } else {
        refused += hit;
      }
      if (fall_triggers) {
        const bool asked = Within(marker.x, kPitLo, kPitHi);
        fall_asks += asked;
        Sync();
        stack[0] = asked ? kTrue : kFalse;
        Run(kFallSite, 1);
        CHECK(last_opcode == 0x1d);
        teleport = stack[0] == kTrue;
        drops += teleport;
      }
    }
    if (locomotion && !wallhack) {
      stack[0] = F(game_factor);
      Run(kLegsSite, 1);
      CHECK(last_opcode == 0x0b);
      const float applied = AsFloat(stack[0]);
      dx *= applied;
      dz *= applied;
    }
    PhysicsStep(dx, dz);
    if (teleport) {
      pos.y -= 10.0f;
      fall = 0.0f;
      teleport = false;
    }
    if (kick != 0.0f) {
      pos.y -= kick;
      kick = 0.0f;
    }
    float top = 0.0f;
    if (Support(pos.x, &top)) {
      below_ground = below_ground || pos.y < top - 0.01f;
      above_ground = above_ground || (wallhack && pos.y > top + 0.01f);
    }
    lowest = std::min(lowest, pos.y);
    return branch;
  }

  void Walk(float dx, int frames) {
    for (int i = 0; i < frames; ++i) Frame(dx);
  }

  bool OnGround() const {
    float top = 0.0f;
    return const_cast<NoClipGame*>(this)->Support(pos.x, &top) && std::fabs(pos.y - top) < 0.01f;
  }
};

// rigidbody_set_transform as each build has it, its type-global displacement open: from the production source, so the
// synthetic image below is what script_body_verify checks in the real eboots.
std::string TransformNativePattern() {
  std::ifstream in(std::filesystem::path(ALN_SOURCE_DIR) / "src" / "script_hook.cpp", std::ios::binary);
  const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const size_t start = source.find("kTransformNativePattern[] =");
  std::string pattern;
  for (size_t at = source.find('"', start); at != std::string::npos && at < source.find(';', start); at = source.find('"', at + 1)) {
    const size_t end = source.find('"', at + 1);
    pattern += source.substr(at + 1, end - at - 1);
    at = end;
  }
  return pattern;
}

constexpr uint32_t kTransformNative = 0x100, kBodyTypeGlobal = 0x600;

std::vector<uint8_t>& TransformImage() {
  static std::vector<uint8_t> image = [] {
    std::vector<uint8_t> bytes(0x800, 0x90);
    const std::string pattern = TransformNativePattern();
    for (size_t i = 0; i + 1 < pattern.size(); i += 2)
      bytes[kTransformNative + i / 2] = pattern[i] == '?' ? 0 : uint8_t(std::stoi(pattern.substr(i, 2), nullptr, 16));
    const int32_t displacement = int32_t(kBodyTypeGlobal) - int32_t(kTransformNative + 0xd + 7);
    std::memcpy(bytes.data() + kTransformNative + 0xd + 3, &displacement, 4);
    std::memcpy(bytes.data() + kBodyTypeGlobal, &kBodyType, 4);
    return bytes;
  }();
  return image;
}

bool VerifyBody() {
  ScriptBuild build{};
  build.transform_native = kTransformNative;
  const char* why = "";
  return script_body_verify(TransformImage().data(), TransformImage().size(), &build, &why) != 0;
}

aln::noclip::Flow NoClipFlow() {
  int c[23] = {};
  CHECK(script_noclip_flow(c, 23) == 23);
  aln::noclip::Flow f;
  f.frames = c[0], f.wallhack_on = c[1], f.after_toggle = c[2], f.any_after_toggle = c[3], f.entered = c[4];
  f.skipped = c[5], f.any_tests = c[6], f.stores = c[7], f.moved = c[8], f.replaced = c[9], f.probes = c[10];
  f.unreadable = c[11], f.hits = c[12], f.accepted = c[13];
  for (int i = 0; i < aln::noclip::kSteps; ++i) f.steps[i] = c[14 + i];
  f.test_unreadable = c[19], f.has_live = c[20] != 0, f.live_matches = c[21] != 0, f.trace_len = c[22];
  return f;
}

void StartNoClip() {
  script_traps_reset();
  StartOnly(Cheat::InfiniteHealth, 0);
  CHECK(VerifyBody());
  runtime_cheats_set_supported(kRealCheats & script_owner_cheats());
  runtime_cheats_set_clock(FakeNow);
  g_now_ms = 100000;
}

void SetNoClip(bool on) {
  if ((runtime_cheat_value(int(Cheat::NoClip)) != 0) != on) runtime_cheat_change(int(Cheat::NoClip), 0);
  CHECK((runtime_cheat_value(int(Cheat::NoClip)) != 0) == on);
}

// The model itself: the game's own free movement (cheat Off, nothing of No Clip involved) with the body made KEYFRAMED,
// which is what the previous No Clip requested. The body gets no floor and sinks under the map while free movement still
// carries it sideways, and dynamic again it keeps falling: alienation_223. The tests below would catch that.
void TestNoClipModelKeyframedSinks() {
  StartNoClip();
  NoClipGame game;
  game.pos = {-10.0f, 0.0f, 0.0f};
  game.wallhack = game.has_marker = true;
  game.marker = game.pos;
  const auto request = [&](int32_t motion) {
    std::memcpy(game.wrapper.data() + 0x12c, &motion, 4);
    game.wrapper[0xc8] = 0x10;
  };
  request(kKeyframed);
  for (int i = 0; i < 1200; ++i) game.Frame(i % 400 < 200 ? 0.1f : -0.1f);
  CHECK(game.motion == kKeyframed && game.below_ground && game.pos.y < -3.0f && game.placements == 1200);
  CHECK(game.motion_requests == 1 && !game.BodyUntouched());
  CHECK(script_noclip_phase() == 0);
  game.wallhack = false;
  request(kDynamic);
  game.Walk(0.0f, 60);
  CHECK(game.motion == kDynamic && game.pos.y < -100.0f);
}

// Without No Clip the wall holds and the floor holds; with it, the character crosses the wall both ways on the floor
// under it, the stick moves the character itself, and the body is never touched.
void TestNoClipHandlerThroughWall() {
  StartNoClip();
  NoClipGame game;
  for (int i = 0; i < 100; ++i) CHECK(game.Frame(0.1f) == kFalse);
  CHECK(!game.wallhack && game.pos.x <= kWallLo && game.pos.x > kWallLo - 0.2f && script_noclip_phase() == 0);
  CHECK(game.OnGround() && !game.below_ground && game.BodyUntouched());
  game.Walk(-0.1f, 25);
  SetNoClip(true);
  CHECK(game.Frame() == kTrue && game.wallhack);
  float previous = game.pos.x;
  int moved = 0;
  for (int i = 0; i < 8; ++i) {
    game.Frame(0.25f);
    moved += game.pos.x > previous + 0.2f;
    previous = game.pos.x;
  }
  CHECK(moved == 8);
  game.Walk(0.25f, 80);
  CHECK(game.wallhack && game.pos.x > kWallHi + 1.0f && game.OnGround());
  game.Walk(-0.25f, 100);
  CHECK(game.pos.x < kWallLo - 1.0f && game.OnGround());
  game.Walk(0.25f, 100);
  CHECK(game.pos.x > kWallHi + 1.0f && game.OnGround());
  CHECK(!game.below_ground && !game.above_ground && game.lowest == 0.0f && game.refused == 0);
  const aln::noclip::Flow flow = NoClipFlow();
  // Every frame after the enabling one runs the whole block: entry, a moving marker, the probe and the placement.
  CHECK(flow.wallhack_on + 1 == flow.frames && flow.after_toggle == flow.entered && flow.any_tests == flow.entered);
  CHECK(flow.steps[0] == flow.after_toggle && flow.steps[1] == flow.steps[0] && flow.steps[2] == flow.steps[0] &&
        flow.steps[3] == flow.steps[0] && flow.steps[4] == flow.steps[0] && flow.has_live && flow.live_matches &&
        flow.trace_len == 6 && flow.test_unreadable == 0);
  CHECK(flow.frames >= 280 && flow.entered + 1 >= flow.frames && flow.skipped == 0 && flow.stores == flow.entered &&
        flow.moved + 2 >= flow.stores && flow.probes == flow.stores && flow.hits == flow.probes &&
        flow.accepted == flow.hits && flow.unreadable == 0 && game.placements == flow.accepted);
  SetNoClip(false);
  CHECK(game.Frame() == kTrue && !game.wallhack);
  const float left_at = game.pos.x;
  game.Walk(0.2f, 10);
  CHECK(game.pos.x > left_at + 1.5f && game.OnGround() && script_noclip_phase() == 0);
  game.Walk(-0.2f, 60);
  CHECK(game.pos.x >= kWallHi && !game.unusable_marker && !game.below_ground && game.BodyUntouched());
}

// The ground: up a ramp and stairs the character stands on the ground under it, never above (no flight) or below (no
// fall). Then a crate stack 1.2 high, a pit, a train 3 high and a wall 20 high, all on the ray's ground layers: crossed
// at the character's own height, never climbed (alienation_233: on the train, the crates and the walls) and never
// dropped into. A hole and the edge of the level, where the ray finds nothing, hold the character on the last ground with
// the marker kept there, so walking back works at once.
void TestNoClipHandlerGround() {
  StartNoClip();
  NoClipGame game;
  game.pos = {17.0f, 0.0f, 0.0f};
  SetNoClip(true);
  game.Frame();
  bool on_ground = true;
  for (int i = 0; i < 200 && game.pos.x < 37.0f; ++i) {
    game.Frame(0.25f);
    on_ground = on_ground && game.OnGround();
  }
  CHECK(on_ground && game.pos.x >= 37.0f && game.pos.y == 8.0f && !game.above_ground && !game.below_ground);
  float highest = game.pos.y, lowest = game.pos.y;
  int crossing_frames = 0;
  for (int i = 0; i < 200 && game.pos.x < kHoleLo - 1.0f; ++i) {
    game.Frame(0.25f);
    highest = std::max(highest, game.pos.y);
    lowest = std::min(lowest, game.pos.y);
    float top = 0.0f;
    crossing_frames += Block(game.marker.x, &top) || Within(game.marker.x, kPitLo, kPitHi);
  }
  CHECK(game.wallhack && game.pos.x >= kHoleLo - 1.0f && crossing_frames > 10);
  CHECK(highest <= 8.0f + 0.01f && lowest > 8.0f - aln::noclip::kSagLimit && game.refused == 0);
  const auto hold = [&](float lo, int frames) {
    bool held = true;
    for (int i = 0; i < frames; ++i) {
      game.Frame(0.15f);
      held = held && game.pos.x <= lo + kBodyRadius && game.pos.y > 8.0f - 0.01f;
    }
    return held && aln::noclip::Horizontal(game.marker, game.pos) < 0.7f;
  };
  CHECK(hold(kHoleLo, 40));
  game.Walk(-0.25f, 4);
  CHECK(game.pos.x < kHoleLo - 0.9f && game.pos.y == 8.0f);
  SetNoClip(false);
  game.Frame();
  CHECK(!game.unusable_marker && game.lowest > -1.0f && game.BodyUntouched());
  {
    NoClipGame edge;
    edge.pos = {66.0f, 8.0f, 0.0f};
    SetNoClip(true);
    edge.Frame();
    bool held = true;
    for (int i = 0; i < 200; ++i) {
      edge.Frame(0.3f);
      // At most two steps past the last accepted ground: the one taken on the no-ground frame and the next.
      held = held && edge.pos.x <= edge.void_x + 2 * 0.5f + 0.01f && edge.pos.y > 8.0f - 0.01f;
    }
    CHECK(held && edge.pos.x > edge.void_x - 1.0f && !edge.below_ground);
    CHECK(aln::noclip::Horizontal(edge.marker, edge.pos) < 0.9f);
    SetNoClip(false);
    edge.Frame();
  }
}

// The manual ground reset through the real handler: under a crate's top or high above the floor, the next frame probes
// under the character and places it on that ground, keeping its horizontal position; the probe works below the surface.
// Nothing under it leaves the character alone. The marker and held height follow, and a stale fall does not pull it down.
void TestNoClipHandlerGroundReset() {
  StartNoClip();
  {
    NoClipGame game;
    game.pos = {36.5f, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    CHECK(game.wallhack && script_noclip_phase() == int(aln::noclip::Phase::Free));
    // Under the crate stack (top 9.2) at the held height 8: the ground above is not followed normally.
    game.pos = {39.0f, 8.0f, 0.0f};
    const float x = game.pos.x, z = game.pos.z;
    game.fall = -2.0f;
    CHECK(script_noclip_request_ground_reset() == 1);
    game.Frame();
    CHECK(game.wallhack && std::fabs(game.pos.y - kCrateTop) < 0.01f && std::fabs(game.pos.x - x) < 1e-5f &&
          std::fabs(game.pos.z - z) < 1e-5f);
    CHECK(game.fall == 0.0f && game.OnGround());
    game.Frame();
    CHECK(std::fabs(game.marker.y - kCrateTop) < 0.01f && std::fabs(game.pos.y - kCrateTop) < 0.01f);
    game.Walk(0.05f, 5);
    CHECK(std::fabs(game.pos.y - kCrateTop) < 0.01f && game.OnGround());
  }
  {
    NoClipGame game;
    game.pos = {56.5f, kCliffTop, 0.0f};
    SetNoClip(true);
    game.Frame();
    game.pos = {60.0f, kCliffTop, 0.0f};
    CHECK(script_noclip_request_ground_reset() == 1);
    game.Frame();
    CHECK(game.wallhack && std::fabs(game.pos.y - 8.0f) < 0.01f && std::fabs(game.pos.x - 60.0f) < 1e-5f &&
          game.OnGround());
  }
  {
    NoClipGame game;
    game.pos = {66.0f, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    game.pos = {game.void_x + 2.0f, 8.0f, 0.0f};
    const int placements = game.placements;
    CHECK(script_noclip_request_ground_reset() == 1);
    game.Frame();
    CHECK(game.wallhack && game.pos.x == game.void_x + 2.0f && game.placements == placements);
    CHECK(game.pos.y <= 8.0f && game.pos.y > 7.99f);
    CHECK(script_noclip_phase() == int(aln::noclip::Phase::Free));
  }
  {
    NoClipGame game;
    game.pos = {20.0f, 0.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    SetNoClip(false);
    game.Frame();
    CHECK(script_noclip_request_ground_reset() == 0);
  }
}

// No Clip keeps its own state while the other rows change: the ground reset still works at Movement Speed 4x, and
// Stealth Mode can be on or off without stopping free movement or changing the No Clip row.
void TestNoClipInteractions() {
  {
    NoClipGame game;
    game.pos = {36.5f, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    runtime_cheat_change(int(Cheat::MovementSpeed), 0);
    runtime_cheat_change(int(Cheat::MovementSpeed), 0);
    CHECK(runtime_cheat_value(int(Cheat::MovementSpeed)) == 4);
    game.pos = {39.0f, 8.0f, 0.0f};
    CHECK(script_noclip_request_ground_reset() == 1);
    game.Frame();
    CHECK(game.wallhack && std::fabs(game.pos.y - kCrateTop) < 0.01f && game.OnGround());
    const float x = game.pos.x;
    game.Frame(0.2f);
    CHECK(game.wallhack && game.pos.x > x && runtime_cheat_value(int(Cheat::NoClip)) == 1);
  }
  {
    NoClipGame game;
    game.pos = {36.5f, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    runtime_cheat_change(int(Cheat::Stealth), 0);
    CHECK(runtime_cheat_value(int(Cheat::Stealth)) == 1 && runtime_cheat_value(int(Cheat::NoClip)) == 1);
    float x = game.pos.x;
    for (int i = 0; i < 10; ++i) game.Frame(0.1f);
    CHECK(game.wallhack && game.pos.x > x);
    runtime_cheat_change(int(Cheat::Stealth), 0);
    CHECK(runtime_cheat_value(int(Cheat::Stealth)) == 0 && runtime_cheat_value(int(Cheat::NoClip)) == 1);
    x = game.pos.x;
    for (int i = 0; i < 10; ++i) game.Frame(0.1f);
    CHECK(game.wallhack && game.pos.x > x);
    SetNoClip(false);
    game.Frame();
    CHECK(runtime_cheat_value(int(Cheat::NoClip)) == 0);
    runtime_cheat_change(int(Cheat::Stealth), 0);
    CHECK(runtime_cheat_value(int(Cheat::Stealth)) == 1 && runtime_cheat_value(int(Cheat::NoClip)) == 0);
  }
  StartNoClip();
}

// alienation_233: free movement ran at the handler's own 10 * move_speed per second times a ramp that keeps growing
// while the stick is held. No Clip moves at the speed the character walks, measured from its normal walking, at every
// stick strength and frame rate; with nothing measured, at the handler's base without the ramp, steady.
void TestNoClipHandlerSpeed() {
  for (const float fps : {30.0f, 60.0f, 120.0f}) {
    for (const float move_speed : {0.5f, 1.0f, 2.0f}) {
      StartNoClip();
      NoClipGame game;
      game.dt = 1.0f / fps;
      game.pos = {-60.0f, 0.0f, 0.0f};
      const float walking = move_speed * kModelWalk, step = walking * game.dt;
      game.Walk(step, int(fps));
      CHECK(std::fabs(game.pos.x - (-60.0f + walking)) < 0.05f);
      SetNoClip(true);
      game.Frame();
      const float start = game.pos.x;
      game.Walk(step, int(fps) * 2);
      const float speed = (game.pos.x - start) / 2.0f;
      CHECK(game.wallhack && std::fabs(speed - walking) < 0.03f * walking && game.OnGround());
      SetNoClip(false);
      game.Frame();
    }
  }
  StartNoClip();
  NoClipGame fresh;
  fresh.pos = {-60.0f, 0.0f, 0.0f};
  SetNoClip(true);
  fresh.Frame();
  const float step = kModelWalk / 60.0f;
  const float start = fresh.pos.x;
  fresh.Walk(step, 60);
  const float first = fresh.pos.x - start;
  fresh.Walk(step, 60);
  const float second = fresh.pos.x - start - first;
  CHECK(std::fabs(first - aln::noclip::kFreeMoveBaseRate) < 0.3f && std::fabs(second - first) < 0.02f * first);
  SetNoClip(false);
  fresh.Frame();
}

// Off inside a crate stack, over a pit, inside a train or inside a wall: free movement first goes back to the last spot
// the body held on ground at its height, and lets go there; normal walking works at once and nothing ends under the map.
void TestNoClipHandlerOffInsideObstacle() {
  StartNoClip();
  for (const auto& [lo, hi] : {std::pair{kCrateLo, kCrateHi}, std::pair{kPitLo, kPitHi}, std::pair{kLowLo, kLowHi},
                               std::pair{kCliffLo, kCliffHi}}) {
    NoClipGame game;
    game.pos = {36.5f, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    for (int i = 0; i < 600 && game.marker.x < (lo + hi) / 2.0f; ++i) game.Frame(0.1f);
    CHECK(game.wallhack && game.marker.x > lo && game.marker.x < hi);
    SetNoClip(false);
    for (int i = 0; i < 10 && game.wallhack; ++i) game.Frame();
    CHECK(!game.wallhack && game.pos.x < lo && game.pos.x > lo - 1.0f && game.pos.y == 8.0f && game.OnGround());
    CHECK(!game.InSolid(game.pos) && runtime_cheat_value(int(Cheat::NoClip)) == 0);
    game.Walk(-0.1f, 15);
    CHECK(script_noclip_phase() == 0 && game.OnGround() && game.lowest > -1.0f && game.BodyUntouched());
  }
}

// alienation_234 (1.06): crossing a pit trigger in free movement, the game's own fall_through branch teleported the body
// 10 units under the height No Clip had just placed it at, and No Clip took that for a fall and threw the character back
// to the last ground. Its drop is skipped while No Clip moves the character; a solver push down while crossing a train is
// undone by the next placement. The marker never goes back, the crossing goes on, nothing ends under the map.
void TestNoClipHandlerReturns234() {
  StartNoClip();
  {
    NoClipGame game;
    game.fall_triggers = true;
    game.pos = {40.5f, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    float previous = game.marker.x, lowest = game.pos.y;
    bool backwards = false;
    for (int i = 0; i < 80 && game.pos.x < kPitHi + 2.0f; ++i) {
      game.Frame(0.15f);
      backwards = backwards || game.marker.x < previous - 0.3f;
      previous = game.marker.x;
      lowest = std::min(lowest, game.pos.y);
    }
    CHECK(!backwards && game.pos.x >= kPitHi + 2.0f && game.pos.y == 8.0f && lowest > 7.0f);
    CHECK(game.fall_asks > 0 && game.drops == 0 && script_noclip_phase() == int(aln::noclip::Phase::Free));
    // Off on the floor past the pit: straight away, where the character is.
    const float left = game.pos.x;
    SetNoClip(false);
    game.Frame();
    CHECK(!game.wallhack && std::fabs(game.pos.x - left) < 0.5f && game.BodyUntouched());
  }
  {
    NoClipGame game;
    game.pos = {47.5f, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    float previous = game.marker.x;
    bool backwards = false, kicked = false;
    for (int i = 0; i < 120 && game.pos.x < kLowHi + 2.0f; ++i) {
      if (!kicked && game.marker.x > (kLowLo + kLowHi) / 2.0f) kicked = true, game.kick = 0.8f;
      game.Frame(0.15f);
      backwards = backwards || game.marker.x < previous - 0.3f;
      previous = game.marker.x;
    }
    CHECK(kicked && !backwards && game.pos.x >= kLowHi + 2.0f && game.pos.y == 8.0f && game.OnGround());
    SetNoClip(false);
    game.Frame();
    CHECK(!game.wallhack && game.BodyUntouched());
  }
  {
    // A drop that goes on (the game's placement no longer applied) is a real fall: back on the last ground in time.
    NoClipGame game;
    game.pos = {40.5f, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    game.Walk(0.15f, 10);
    const Vec3 before = game.pos;
    game.sync_runs = false;
    game.pos.y = 8.0f - 3.0f;
    float lowest = game.pos.y;
    for (int i = 0; i < 45; ++i) {
      game.Frame();
      lowest = std::min(lowest, game.pos.y);
    }
    CHECK(game.pos.y < 5.0f);
    game.sync_runs = true;
    game.Walk(0.0f, 3);
    CHECK(game.OnGround() && game.pos.y == 8.0f && game.pos.x <= before.x + 0.5f && lowest > 0.0f);
    SetNoClip(false);
    game.Frame();
  }
}

// alienation_234: Movement Speed 2x and 4x sped up the legs (the locomotion's behaviour velocity) while No Clip's marker
// kept the walking speed. No Clip's distance per second follows the multiplier from the walking speed measured at 1x, at
// once in both directions, steady (no ramp), at any frame rate and stick strength; walking at 2x or 4x is never measured.
void SetMoveSpeed(int multiplier) {
  for (int i = 0; i < 8 && std::max(runtime_cheat_value(int(Cheat::MovementSpeed)), 1) != multiplier; ++i)
    runtime_cheat_change(int(Cheat::MovementSpeed), 0);
  CHECK(std::max(runtime_cheat_value(int(Cheat::MovementSpeed)), 1) == multiplier);
}

void TestNoClipMovementSpeed() {
  for (const float fps : {30.0f, 60.0f, 120.0f}) {
    for (const float move_speed : {0.5f, 2.0f}) {
      StartNoClip();
      SetMoveSpeed(1);
      NoClipGame game;
      game.dt = 1.0f / fps;
      game.pos = {-80.0f, 0.0f, 0.0f};
      const float walking = move_speed * kModelWalk, step = walking * game.dt;
      game.Walk(step, int(fps));
      SetNoClip(true);
      game.Frame();
      game.Frame(step);
      for (const int multiplier : {1, 2, 4, 2, 1, 4}) {
        SetMoveSpeed(multiplier);
        const float start = game.pos.x;
        const int frames = int(fps / 4.0f);
        game.Walk(step, frames);
        const float speed = (game.pos.x - start) / (float(frames) * game.dt);
        CHECK(std::fabs(speed - walking * float(multiplier)) < 0.04f * walking * float(multiplier));
      }
      SetNoClip(false);
      game.Frame();
      SetMoveSpeed(1);
    }
  }
  {
    // Steady at 4x for 3 s: no growth; then Off at 4x and On again: the same speed, nothing kept from before.
    StartNoClip();
    SetMoveSpeed(1);
    NoClipGame game;
    game.pos = {-200.0f, 0.0f, 0.0f};
    game.Walk(0.1f, 60);
    SetMoveSpeed(4);
    SetNoClip(true);
    game.Frame();
    std::vector<float> seconds;
    for (int s = 0; s < 3; ++s) {
      const float start = game.pos.x;
      game.Walk(0.1f, 60);
      seconds.push_back(game.pos.x - start);
    }
    CHECK(std::fabs(seconds[0] - 24.0f) < 0.5f && std::fabs(seconds[2] - seconds[0]) < 0.01f * seconds[0]);
    SetNoClip(false);
    game.Frame();
    game.Walk(0.0f, 5);
    SetNoClip(true);
    game.Frame();
    const float start = game.pos.x;
    game.Walk(0.1f, 60);
    CHECK(std::fabs(game.pos.x - start - 24.0f) < 0.5f);
    SetMoveSpeed(1);
    const float slow = game.pos.x;
    game.Walk(0.1f, 60);
    CHECK(std::fabs(game.pos.x - slow - 6.0f) < 0.2f);
    SetNoClip(false);
    game.Frame();
  }
  {
    // Walking measured at 1x stays the base: walking four times as fast with 4x on is not taken for it.
    StartNoClip();
    SetMoveSpeed(1);
    NoClipGame game;
    game.pos = {-80.0f, 0.0f, 0.0f};
    game.Walk(0.1f, 60);
    SetMoveSpeed(4);
    game.walk_scale = 1.5f;
    game.Walk(0.1f, 60);
    game.walk_scale = 1.0f;
    SetNoClip(true);
    game.Frame();
    const float start = game.pos.x;
    game.Walk(0.1f, 60);
    CHECK(std::fabs(game.pos.x - start - 24.0f) < 0.5f);
    SetNoClip(false);
    game.Frame();
    SetMoveSpeed(1);
  }
}

// alienation_262: Movement Speed Off had to give the game's own speed back at once, in any order with No Clip.
void TestMoveSpeedSequences() {
  StartOnly(Cheat::MovementSpeed, 1);
  const std::vector<std::vector<int>> sequences = {{1, 2, 1}, {1, 4, 1}, {2, 4, 2, 1}, {4, 2, 4, 1, 2, 4, 4, 1}};
  for (const auto& sequence : sequences) {
    for (const float factor : {1.0f, 0.8f, 1.6f}) {
      Vm vm;
      for (const int multiplier : sequence) {
        SetMoveSpeed(multiplier);
        // Many steps at each setting, a change in the middle of continuous movement: never compounded.
        for (int step = 0; step < 30; ++step) {
          vm.Push({F(factor)});
          CHECK(vm.Run(kMoveSite) == 0x0b);
          CHECK(AsFloat(vm.stack[0]) == factor * float(multiplier));
        }
      }
    }
  }
  SetMoveSpeed(1);
  // Respawn or a new mission: a new machine reads its own factor and gets it unscaled at Off.
  Vm fresh;
  fresh.Push({F(1.25f)});
  fresh.Run(kMoveSite);
  CHECK(AsFloat(fresh.stack[0]) == 1.25f);
}

void TestMoveSpeedPlayersAndOnline() {
  StartOnly(Cheat::MovementSpeed, 4);
  const float factors[4] = {1.0f, 0.75f, 1.5f, 1.2f};
  for (int slot = 0; slot < 4; ++slot) {
    Vm local;
    ApplySeat(local.self, LocalSeat(slot));
    local.Push({F(factors[slot])});
    local.Run(kMoveSite);
    CHECK(AsFloat(local.stack[0]) == factors[slot] * 4.0f);
    Vm remote;
    ApplySeat(remote.self, NonLocalSeat(slot));
    remote.Push({F(factors[slot])});
    remote.Run(kMoveSite);
    CHECK(AsFloat(remote.stack[0]) == factors[slot]);
  }
  runtime_cheats_set_online(1);
  for (int slot = 0; slot < 4; ++slot) {
    Vm local;
    ApplySeat(local.self, LocalSeat(slot));
    local.Push({F(factors[slot])});
    local.Run(kMoveSite);
    CHECK(AsFloat(local.stack[0]) == factors[slot]);
  }
  runtime_cheats_set_online(0);
  StartOnly(Cheat::MovementSpeed, 1);
}

void TestMoveSpeedTransitionLines() {
  namespace ms = aln::move_speed;
  ms::Seen seen;
  CHECK(ms::Observe(seen, 0, 1, 1.0f, false).empty());
  CHECK(ms::Observe(seen, 0, 1, 1.0f, false).empty());
  std::string line = ms::Observe(seen, 0, 2, 1.0f, false);
  CHECK(line == "Cheats: Movement Speed Off -> 2x for Player 1: game speed factor 1.000, applied 2.000; No Clip off");
  CHECK(ms::Observe(seen, 0, 2, 1.0f, false).empty());
  line = ms::Observe(seen, 0, 4, 1.0f, true);
  CHECK(line == "Cheats: Movement Speed 2x -> 4x for Player 1: game speed factor 1.000, applied 4.000; No Clip on");
  line = ms::Observe(seen, 0, 1, 1.0f, true);
  CHECK(line == "Cheats: Movement Speed 4x -> Off for Player 1: game speed factor 1.000, applied 1.000 (the game's own "
                "speed restored); No Clip on");
  // A first step already above Off is a change; another slot keeps its own state.
  ms::Seen guest;
  CHECK(ms::Observe(guest, 2, 4, 0.75f, false) ==
        "Cheats: Movement Speed Off -> 4x for Player 3: game speed factor 0.750, applied 3.000; No Clip off");
  // The game's factor equal to the previous applied speed is named, never corrected.
  ms::Seen kept{4, 1.0f};
  CHECK(ms::Observe(kept, 0, 1, 4.0f, false).find("a modified baseline") != std::string::npos);
  ms::Seen buff{4, 1.0f};
  CHECK(ms::Observe(buff, 0, 1, 1.6f, false).find("a modified baseline") == std::string::npos);
}

void TestMoveSpeedSiteAllBuilds() {
  for (const char* name : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    const ScriptBuild* build = script_hook_build(name);
    CHECK(build != nullptr);
    if (!build) continue;
    int sites = 0;
    for (size_t i = 0; i < build->site_count; ++i) {
      const ScriptSite& site = build->sites[i];
      if (site.action != SCRIPT_ACTION_MOVE_SPEED) continue;
      ++sites;
      // getf current_move_speed_reduce; sub; clamp01; mul; [pick 3]; return: the trap scales the value the function
      // returns, computed afresh at each call.
      CHECK(std::string(site.window) == "11219a0f522a1f0e00280b030c03021e0001" && site.before == 10 &&
            site.opcode == 0x0b);
    }
    CHECK(sites == 1);
  }
}

// alienation_262: with Movement Speed at 2x through all the normal walking, No Clip never measured the walking speed and
// moved at the free-movement base (10 per unit of stick), far above walking, also at Off.
float FreeSpeed(NoClipGame& game, float step, int frames) {
  const float start = game.pos.x;
  game.Walk(step, frames);
  return (game.pos.x - start) / (float(frames) * game.dt);
}

void TestNoClipBaselineFromAnyMultiplier() {
  const float step = 0.1f, walking = step / (1.0f / 60.0f);  // the model's walking at factor 1, per second
  for (const int learned_at : {1, 2, 4}) {
    StartNoClip();
    SetMoveSpeed(learned_at);
    NoClipGame game;
    game.locomotion = true;
    game.pos = {-300.0f, 0.0f, 0.0f};
    const float before = game.pos.x;
    game.Walk(step, 60);
    // Normal walking follows the multiplier.
    CHECK(std::fabs((game.pos.x - before) - walking * float(learned_at)) < 0.02f * walking * float(learned_at));
    SetNoClip(true);
    game.Frame();
    for (const int multiplier : {learned_at, 1, 2, 4, 1}) {
      SetMoveSpeed(multiplier);
      game.Walk(step, 2);
      const float speed = FreeSpeed(game, step, 60);
      CHECK(std::fabs(speed - walking * float(multiplier)) < 0.04f * walking * float(multiplier));
    }
    // No Clip off with 4x on, then Movement Speed off: normal walking at 4x, then at the game's own speed.
    SetMoveSpeed(4);
    SetNoClip(false);
    game.Frame();
    game.Walk(0.0f, 30);
    float start = game.pos.x;
    game.Walk(step, 60);
    CHECK(std::fabs((game.pos.x - start) - walking * 4.0f) < 0.02f * walking * 4.0f);
    SetMoveSpeed(1);
    start = game.pos.x;
    game.Walk(step, 60);
    CHECK(std::fabs((game.pos.x - start) - walking) < 0.02f * walking);
  }
}

void TestNoClipAndMoveSpeedOffInEitherOrder() {
  const float step = 0.1f, walking = step * 60.0f;
  for (const bool noclip_first : {true, false}) {
    StartNoClip();
    SetMoveSpeed(1);
    NoClipGame game;
    game.locomotion = true;
    game.pos = {-300.0f, 0.0f, 0.0f};
    game.Walk(step, 60);
    SetMoveSpeed(4);
    SetNoClip(true);
    game.Frame();
    game.Walk(step, 30);
    if (noclip_first) {
      SetNoClip(false);
      game.Frame();
      SetMoveSpeed(1);
    } else {
      SetMoveSpeed(1);
      CHECK(std::fabs(FreeSpeed(game, step, 60) - walking) < 0.04f * walking);
      SetNoClip(false);
      game.Frame();
    }
    game.Walk(0.0f, 30);
    const float start = game.pos.x;
    game.Walk(step, 60);
    CHECK(std::fabs((game.pos.x - start) - walking) < 0.02f * walking);
  }
}

// A boost measured while walking does not stay in No Clip's base after it ends; armor that slows the character is kept.
void TestNoClipBaselineFollowsGameFactor() {
  const float step = 0.1f, walking = step * 60.0f;
  StartNoClip();
  SetMoveSpeed(1);
  NoClipGame game;
  game.locomotion = true;
  game.pos = {-300.0f, 0.0f, 0.0f};
  game.game_factor = 1.6f;
  game.Walk(step, 60);
  game.game_factor = 1.0f;
  game.Walk(step, 60);
  SetNoClip(true);
  game.Frame();
  CHECK(std::fabs(FreeSpeed(game, step, 60) - walking) < 0.04f * walking);
  SetNoClip(false);
  game.Frame();
  game.game_factor = 0.75f;
  game.Walk(step, 30);
  SetNoClip(true);
  game.Frame();
  SetMoveSpeed(2);
  game.Walk(step, 2);
  CHECK(std::fabs(FreeSpeed(game, step, 60) - walking * 0.75f * 2.0f) < 0.04f * walking * 1.5f);
  SetNoClip(false);
  game.Frame();
  SetMoveSpeed(1);
}

// alienation_235: crossing with nothing under the body, the body moved 0.50 to 0.58 down in each physics step after the
// placement, read that far under the held height frame after frame for seconds while the crossing went on. No Clip took
// 500 ms of it for a fall and threw the character back to the last safe ground, again and again. A steady distance is
// one step of a steady speed that the next placement undoes; only a body getting further under is a fall.
void TestNoClipHandlerSteadyOffset235() {
  StartNoClip();
  for (const int multiplier : {1, 2, 4}) {
    SetMoveSpeed(multiplier);
    NoClipGame game;
    game.terminal = 0.58f;
    game.pos = {kPitLo, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    // A slow walk keeps the body over the middle of the pit, where nothing holds it, for about 3 s; then past it.
    const float stick = 0.0035f / float(multiplier);
    float previous = game.marker.x, lowest = game.pos.y;
    bool backwards = false;
    int under = 0;
    for (int i = 0; i < 800 && game.pos.x < kPitHi + 1.0f; ++i) {
      game.Frame(game.marker.x < kPitHi ? stick : 0.15f);
      backwards = backwards || game.marker.x < previous - 0.3f;
      previous = game.marker.x;
      lowest = std::min(lowest, game.pos.y);
      under += game.pos.y < 8.0f - aln::noclip::kSagLimit;
    }
    CHECK(under * 1000 / 60 >= 2500 && !backwards && game.pos.x >= kPitHi + 1.0f && game.pos.y == 8.0f);
    CHECK(lowest > 8.0f - 0.6f && game.wallhack && script_noclip_phase() == int(aln::noclip::Phase::Free));
    SetNoClip(false);
    game.Frame();
    CHECK(!game.wallhack && game.OnGround() && game.BodyUntouched());
  }
  SetMoveSpeed(1);
  {
    // Off over the pit with the body at that steady offset: back first to the last ground that held it, then let go.
    NoClipGame game;
    game.terminal = 0.58f;
    game.pos = {42.5f, 8.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    for (int i = 0; i < 200 && game.marker.x < (kPitLo + kPitHi) / 2.0f; ++i) game.Frame(0.01f);
    CHECK(game.pos.y < 8.0f - aln::noclip::kSagLimit);
    SetNoClip(false);
    for (int i = 0; i < 10 && game.wallhack; ++i) game.Frame();
    CHECK(!game.wallhack && game.pos.x < kPitLo && game.pos.y == 8.0f && game.OnGround());
    game.Walk(-0.1f, 15);
    CHECK(script_noclip_phase() == 0 && game.OnGround());
  }
}

// Off inside a wall the ray does not see (its floor runs under it, so the spots in it look like ground): the solver throws
// the character out, or it cannot move. It is placed back on the last spot that held it, and when that spot is in the
// wall too, on the one No Clip was turned on at, at that floor's height, then watched again. If even that spot does not
// hold, No Clip stays on.
void TestNoClipHandlerRecovery() {
  StartNoClip();
  for (const bool depenetrates : {true, false}) {
    NoClipGame game;
    game.pos = {1.0f, 0.0f, 3.0f};
    game.depenetrates = false;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.15f, 40);
    CHECK(game.InSolid(game.pos) && game.pos.x > 10.0f);
    game.depenetrates = depenetrates;
    SetNoClip(false);
    game.Frame();
    CHECK(!game.wallhack);
    bool at_origin = false;
    for (int i = 0; i < 300 && script_noclip_phase() != 0; ++i) {
      game.Frame(0.2f);
      at_origin = at_origin || (game.wallhack && Near(game.pos, {1.0f, 0.0f, 3.0f}, 0.25f));
    }
    CHECK(at_origin && !game.wallhack && script_noclip_phase() == 0 && runtime_cheat_value(int(Cheat::NoClip)) == 0);
    CHECK(game.pos.x > 1.5f && game.pos.x < kWallLo && !game.InSolid(game.pos) && game.OnGround());
    CHECK(!game.below_ground && game.lowest == 0.0f && game.BodyUntouched());
  }
  {
    // The safe spot's ground is gone (the probe finds none there): the character is never let go in the wall.
    NoClipGame game;
    game.depenetrates = false;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.15f, 30);
    SetNoClip(false);
    game.Frame();
    game.void_x = -100.0f;
    for (int i = 0; i < 120 && runtime_cheat_value(int(Cheat::NoClip)) == 0; ++i) game.Frame(0.2f);
    CHECK(runtime_cheat_value(int(Cheat::NoClip)) == 1 && game.wallhack);
    CHECK(script_noclip_phase() == int(aln::noclip::Phase::Free));
    game.void_x = 70.0f;
    game.Walk(0.15f, 120);
    CHECK(game.pos.x > kWallHi && game.wallhack && game.OnGround());
    SetNoClip(false);
    game.Frame();
    CHECK(!game.wallhack && game.BodyUntouched());
  }
  {
    // Stopping on purpose is not being stuck: no stick, no verdict, no placement.
    NoClipGame game;
    game.depenetrates = false;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.15f, 30);
    SetNoClip(false);
    game.Frame();
    const Vec3 left = game.pos;
    for (int i = 0; i < 600; ++i) game.Frame();
    CHECK(!game.wallhack && Near(game.pos, left) && script_noclip_phase() == int(aln::noclip::Phase::Settling));
  }
}

// alienation_223 step by step: On, walking, Off, walking. The character stays on the ground the whole time, the body is
// never switched (so it cannot come back keyframed during a recovery), and nothing is "restored" under the floor.
void TestNoClipHandlerAlienation223() {
  StartNoClip();
  NoClipGame game;
  game.pos = {-20.0f, 0.0f, 0.0f};
  SetNoClip(true);
  game.Frame();
  for (int i = 0; i < 180; ++i) game.Frame(i % 60 < 40 ? 0.2f : -0.1f, 0.05f);
  CHECK(game.OnGround() && game.lowest == 0.0f && game.BodyUntouched() && game.placements > 150);
  SetNoClip(false);
  game.Frame();
  std::vector<int> phases;
  for (int i = 0; i < 120; ++i) {
    game.Frame(0.1f, 0.05f);
    if (phases.empty() || phases.back() != script_noclip_phase()) phases.push_back(script_noclip_phase());
  }
  CHECK((phases == std::vector<int>{int(aln::noclip::Phase::Settling), 0}));
  CHECK(game.OnGround() && !game.below_ground && game.lowest == 0.0f && game.BodyUntouched() && !game.wallhack);
}

// A character pushed under the ground while free movement runs (by anything the game does) is put back on the last
// accepted ground at once.
void TestNoClipHandlerBelowGround() {
  StartNoClip();
  NoClipGame game;
  game.pos = {-20.0f, 0.0f, 0.0f};
  SetNoClip(true);
  game.Frame();
  game.Walk(0.25f, 8);
  game.pos.y = -12.0f;
  game.Frame(0.25f);
  game.Frame(0.25f);
  CHECK(game.OnGround() && game.pos.y == 0.0f && game.wallhack);
  SetNoClip(false);
  game.Frame();
}

void TestNoClipHandlerRepeated() {
  StartNoClip();
  NoClipGame game;
  game.pos = {2.0f, 0.0f, 2.0f};
  bool follows = true;
  for (int cycle = 0; cycle < 50; ++cycle) {
    SetNoClip(true);
    game.Frame(cycle % 3 ? 0.0f : 0.03f);
    follows = follows && game.wallhack;
    SetNoClip(false);
    game.Frame();
    follows = follows && !game.wallhack;
  }
  CHECK(follows && game.OnGround() && game.BodyUntouched() && !game.below_ground && game.pos.x < kWallLo);
  game.Walk(0.0f, 5);
  // Each moving enable frame: the marker's base step 10 * 0.3 / 60, then the walk of 0.03.
  CHECK(Near(game.pos, {2.0f + 17 * 0.08f, 0.0f, 2.0f}, 0.15f));
}

// Death and every scripted state hand control back to the game; free movement comes back where the game put the
// player. The body stays the game's throughout.
void TestNoClipHandlerLifetime() {
  StartNoClip();
  {
    NoClipGame game;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.25f, 10);
    game.alive = false;
    game.Frame();
    CHECK(!game.wallhack && script_noclip_phase() == 0);
    for (int i = 0; i < 20; ++i) CHECK(game.Frame() == kFalse);
    game.pos = {50.0f, 11.0f, 50.0f};
    game.alive = true;
    game.Frame();
    CHECK(game.wallhack && Near(game.marker, {50.0f, 11.0f, 50.0f}) && game.BodyUntouched());
    SetNoClip(false);
    game.Frame();
  }
  for (const uint32_t flag : kNoClipFlags) {
    NoClipGame game;
    SetNoClip(true);
    game.Frame();
    game.flags = {flag};
    game.Frame();
    CHECK(!game.wallhack);
    game.Walk(0.1f, 5);
    CHECK(!game.wallhack);
    game.flags.clear();
    game.Frame();
    CHECK(game.wallhack && game.BodyUntouched());
    SetNoClip(false);
    game.Frame();
  }
  {
    // Level change: the next player machine takes No Clip over once the old one is gone; a second machine of the slot
    // while the first still runs is left alone, its ground probe included.
    NoClipGame game;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.25f, 4);
    NoClipGame twin(false);
    twin.handle = 0x303;
    CHECK(twin.Frame() == kFalse && !twin.wallhack);
    twin.wallhack = twin.has_marker = true;
    twin.marker = {1.0f, 0.0f, 0.0f};
    CHECK(twin.ProbeBranch(true, {1.0f, -80.0f, 0.0f}));
    NoClipGame next(false);
    next.handle = 0x202;
    next.pos = {-30.0f, 0.0f, 12.0f};
    g_now_ms += aln::noclip::kOwnerStaleMs;
    CHECK(next.Frame() == kTrue && next.wallhack && Near(next.marker, {-30.0f, 0.0f, 12.0f}));
    CHECK(game.Frame() == kFalse);
    SetNoClip(false);
    next.Frame();
    CHECK(!next.wallhack && game.BodyUntouched() && next.BodyUntouched() && twin.BodyUntouched());
  }
}

// Only Player 1's own machine: never a co-op guest, a remote or unknown player, another machine, a broken self or a
// short stack.
void TestNoClipHandlerOwnership() {
  StartNoClip();
  SetNoClip(true);
  const Seat seats[] = {LocalSeat(1), LocalSeat(3), NonLocalSeat(0), {0, kTrue}, {I(0), 0}, {I(9), kTrue}};
  for (const Seat& seat : seats) {
    NoClipGame game;
    game.seat = seat;
    bool untouched = true;
    for (int i = 0; i < 5; ++i) untouched = untouched && game.Frame(0.25f) == kFalse;
    CHECK(untouched && !game.wallhack && game.pos.x <= kWallLo && game.BodyUntouched());
  }
  {
    NoClipGame enemy;
    enemy.machine_name = 0x22222222u;
    CHECK(enemy.Frame() == kFalse && !enemy.wallhack);
  }
  {
    NoClipGame broken;
    broken.valid_self = false;
    CHECK(broken.Frame() == kFalse && !broken.wallhack);
  }
  {
    NoClipGame shallow;
    CHECK(shallow.Frame(0.0f, 0.0f, 0) == kFalse && !shallow.wallhack);
  }
  SetNoClip(false);
}

// Positions the game could not have stored are refused; the marker trap only moves a vec3 of the slot's machine; the
// probe trap only reads a bool on top and refuses a hit whose point it cannot read.
void TestNoClipHandlerInvalid() {
  StartNoClip();
  SetNoClip(true);
  for (const uint64_t bad : {I(3), F(1.0f), kTrue, kVec3}) {
    NoClipGame game;
    game.pos_override = bad;
    for (int i = 0; i < 3; ++i) CHECK(game.Frame() == kFalse);
    CHECK(!game.wallhack && game.BodyUntouched());
  }
  {
    NoClipGame game;
    game.pos = {std::nanf(""), 0.0f, 0.0f};
    CHECK(game.Frame() == kFalse && !game.wallhack);
    game.pos = {1.0f, 0.0f, 1.0f};
    CHECK(game.Frame() == kTrue && game.wallhack);
    game.stack[0] = F(2.0f);
    game.Run(kPlaceSite, 1);
    CHECK(game.stack[0] == F(2.0f) && game.last_opcode == 0x19);
    game.stack[0] = game.result.Value();
    game.stack[1] = F(1.0f);
    game.Run(kGroundSite, 2);
    CHECK(game.stack[1] == F(1.0f) && game.last_opcode == 0x1c);
    game.stack[1] = kTrue;
    game.Run(kGroundSite, 1);
    CHECK(game.stack[1] == kTrue);
    game.stack[0] = F(3.0f);
    game.stack[1] = kTrue;
    game.Run(kGroundSite, 2);
    CHECK(game.stack[1] == kFalse);
    CHECK(!game.ProbeBranch(true, {std::nanf(""), 0.0f, 1.0f}));
    CHECK(game.ProbeBranch(true, {1.0f, 0.5f, 1.0f}));
  }
  SetNoClip(false);
  {
    NoClipGame game;
    const uint64_t marker = game.Vec({7.0f, 1.0f, 7.0f});
    game.Sync();
    game.stack[0] = marker;
    game.Run(kPlaceSite, 1);
    CHECK(Near(NoClipGame::Read(marker), {7.0f, 1.0f, 7.0f}));
    CHECK(game.ProbeBranch(true, {7.0f, -90.0f, 7.0f}));
  }
}

// Online Play: no hook runs and No Clip cannot be turned on; turning Online on drops it.
void TestNoClipOnline() {
  StartNoClip();
  SetNoClip(true);
  runtime_cheats_set_online(1);
  CHECK(runtime_cheat_value(int(Cheat::NoClip)) == 0 && runtime_cheat_change(int(Cheat::NoClip), 0) == 0);
  CHECK(!runtime_cheats_hooks_wanted("CUSA00062-1.06"));
  NoClipGame game;
  for (int i = 0; i < 5; ++i) CHECK(game.Frame(0.25f) == kFalse);
  CHECK(!game.wallhack && game.BodyUntouched() && game.pos.x <= kWallLo);
  runtime_cheats_set_online(0);
  CHECK(runtime_cheat_value(int(Cheat::NoClip)) == 0 && runtime_cheats_hooks_wanted("CUSA00062-1.06"));
}

// The build tables: two toggle branches, one marker store and one ground probe branch per build; a build without them
// keeps No Clip Off.
void TestNoClipTables() {
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    const ScriptBuild* build = script_hook_build(key);
    CHECK(build && (script_build_cheats(build) & kNoClip) && (aln::cheats::SupportedCheats(key) & kNoClip));
    if (!build) continue;
    int toggles = 0, places = 0, grounds = 0, entries = 0;
    for (size_t i = 0; i < build->site_count; ++i) {
      toggles += build->sites[i].action == SCRIPT_ACTION_NOCLIP_TOGGLE;
      places += build->sites[i].action == SCRIPT_ACTION_NOCLIP_PLACE;
      grounds += build->sites[i].action == SCRIPT_ACTION_NOCLIP_GROUND;
      entries += build->sites[i].action == SCRIPT_ACTION_NOCLIP_ENTRY;
    }
    CHECK(toggles == 2 && places == 1 && grounds == 1 && entries == 1);
    int resumes = 0;
    for (size_t i = 0; i < build->site_count; ++i) resumes += build->sites[i].action == SCRIPT_ACTION_NOCLIP_RESUME;
    int controls = 0;
    for (size_t i = 0; i < build->site_count; ++i) controls += build->sites[i].action == SCRIPT_ACTION_AIM_PLAYER;
    CHECK(controls == 1 && script_site_cheat_bit(SCRIPT_ACTION_AIM_PLAYER) == 0);
    CHECK(resumes == 1 && script_site_cheat_bit(SCRIPT_ACTION_NOCLIP_RESUME) == kNoClip &&
          script_site_cheat_bit(SCRIPT_ACTION_NOCLIP_STEP) == kNoClip);
  }
  CHECK(script_site_cheat_bit(SCRIPT_ACTION_NOCLIP_TOGGLE) == kNoClip &&
        script_site_cheat_bit(SCRIPT_ACTION_NOCLIP_PLACE) == kNoClip &&
        script_site_cheat_bit(SCRIPT_ACTION_NOCLIP_GROUND) == kNoClip &&
        script_site_cheat_bit(SCRIPT_ACTION_NOCLIP_ENTRY) == kNoClip);
  CHECK((script_owner_cheats() & kNoClip) != 0);
  CHECK(aln::cheats::SupportedCheats("CUSA99999-9.99") == 0 && script_hook_build("CUSA99999-9.99") == nullptr);
  {
    Fixture f = MakeBytecode(NoClipWithLegs());
    NoClipGame game;
    CHECK(script_sites_verify(f.data.data(), f.data.size(), &game.build, kNoClip, &why_sink()) == kNoClip);
    for (const size_t at : {size_t(7), size_t(45)}) {
      std::vector<uint8_t> changed = NoClipWithLegs();
      changed[at] ^= 0xff;
      Fixture g = MakeBytecode(changed);
      CHECK(script_sites_verify(g.data.data(), g.data.size(), &game.build, kNoClip, &why_sink()) == 0);
      CHECK(script_sites_apply(g.data.data(), g.data.size(), &game.build, kNoClip) == 0);
      CHECK(g.data[g.code_base + kToggleMoving] == 0x1c && g.data[g.code_base + kGroundSite] == 0x1c);
    }
  }
  StartNoClip();
  runtime_cheats_set_supported(kRealCheats & ~kNoClip);
  CHECK(runtime_cheat_change(int(Cheat::NoClip), 0) == 0 && runtime_cheat_value(int(Cheat::NoClip)) == 0);
  script_traps_reset();
}

// The real handler of each prepared build: the traps sit on the debug toggle branches, the marker store and the ground
// probe's `hit` branch of the player's `wallhack` handler, whose toggle captures the marker at `transform`, whose probe
// is a layer-20 raycast_instant, whose hit path sets the behaviour character, the scene and the rigid body, and whose
// no-ground path (the one No Clip takes when it refuses the ground) sets none of them.
std::string ImportName(const std::vector<uint8_t>& data, uint16_t index) {
  uint32_t header[10];
  std::memcpy(header, data.data(), sizeof(header));
  if (index >= header[4]) return {};
  uint16_t name;
  std::memcpy(&name, data.data() + header[3] + 4u * index, 2);
  uint32_t offset;
  std::memcpy(&offset, data.data() + header[8] + 8u * name + 4, 4);
  return reinterpret_cast<const char*>(data.data() + offset);
}

size_t InstructionLength(uint8_t op) {
  if (op >= 0x75) return 0;
  for (int two : {0x00, 0x06, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x3c, 0x3d, 0x3e, 0x3f})
    if (op == two) return 2;
  if (op == 0x08 || op == 0x0c || op == 0x1f || op >= 0x48) return 3;
  for (int five : {0x05, 0x07, 0x09, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x34,
                   0x35})
    if (op == five) return 5;
  return 1;
}

uint32_t U32(const uint8_t* at) {
  uint32_t value;
  std::memcpy(&value, at, 4);
  return value;
}

int32_t S32(const uint8_t* at) { return int32_t(U32(at)); }

bool LoadRealBlock(const char* key, std::vector<uint8_t>& data) {
  const std::filesystem::path stream = std::filesystem::path(ALN_SOURCE_DIR) / "game" / "prepared" / key / "stream.dat";
  const ExitGameScriptSite* block = exit_game_script_site(key);
  if (!block || !std::filesystem::exists(stream)) return false;
  std::ifstream in(stream, std::ios::binary);
  in.seekg(std::streamoff(block->block + EXIT_GAME_BLOCK_HEADER));
  std::vector<uint8_t> compressed(block->zsize);
  in.read(reinterpret_cast<char*>(compressed.data()), std::streamsize(compressed.size()));
  data.assign(block->dsize, 0);
  uLongf size = block->dsize;
  if (uncompress(data.data(), &size, compressed.data(), uLong(compressed.size())) != Z_OK || size != block->dsize) return false;
  GameBuildRead(key);
  return true;
}

std::vector<const ScriptSite*> NoClipSites(const ScriptBuild& build) {
  std::vector<const ScriptSite*> mine;
  for (size_t i = 0; i < build.site_count; ++i)
    if (script_site_cheat_bit(build.sites[i].action) == kNoClip) mine.push_back(&build.sites[i]);
  return mine;
}

void TestNoClipRealHandler() {
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    std::vector<uint8_t> data;
    const ScriptBuild* build = script_hook_build(key);
    if (!build || !LoadRealBlock(key, data)) {
      std::printf("  skipped the real No Clip handler of %s: not prepared\n", key);
      continue;
    }
    CHECK(script_sites_verify(data.data(), data.size(), build, kNoClip, &why_sink()) == kNoClip);
    const uint8_t* code = data.data() + build->code_base;
    std::vector<const ScriptSite*> toggles, places, grounds, entries, resumes;
    for (size_t i = 0; i < build->site_count; ++i) {
      if (build->sites[i].action == SCRIPT_ACTION_NOCLIP_RESUME) resumes.push_back(&build->sites[i]);
      if (build->sites[i].action == SCRIPT_ACTION_NOCLIP_ENTRY) entries.push_back(&build->sites[i]);
      if (build->sites[i].action == SCRIPT_ACTION_NOCLIP_TOGGLE) toggles.push_back(&build->sites[i]);
      if (build->sites[i].action == SCRIPT_ACTION_NOCLIP_PLACE) places.push_back(&build->sites[i]);
      if (build->sites[i].action == SCRIPT_ACTION_NOCLIP_GROUND) grounds.push_back(&build->sites[i]);
    }
    CHECK(toggles.size() == 2 && places.size() == 1 && grounds.size() == 1);
    if (toggles.size() != 2 || places.size() != 1 || grounds.size() != 1) continue;
    const ScriptSite* moving = toggles[0]->opcode == 0x1c ? toggles[0] : toggles[1];
    const ScriptSite* idle = toggles[0]->opcode == 0x1d ? toggles[0] : toggles[1];
    CHECK(moving->opcode == 0x1c && idle->opcode == 0x1d);
    for (const ScriptSite* site : toggles) {
      const uint8_t* at = code + site->offset;
      CHECK(at[-10] == 0x18 && U32(at - 9) == 0xddfea5d6u && at[-5] == 0x10 && U32(at - 4) == 0x68711060u);
    }
    // Both branches reach the one toggle: `wallhack == true` ? clear it : marker = mtx_offset(transform), set it.
    const uint32_t toggle = uint32_t(S32(code + moving->offset + 1));
    const uint8_t* after_idle = code + idle->offset + 5;
    CHECK(after_idle[0] == 0x1b && uint32_t(S32(after_idle + 1)) == toggle);
    const uint8_t* t = code + toggle;
    CHECK(t[0] == 0x00 && t[2] == 0x17 && U32(t + 3) == kWallhack && t[7] == 0x04 && t[8] == 0x2c && t[9] == 0x1d &&
          t[14] == 0x1b);
    const uint8_t* on = code + S32(t + 10);
    const uint8_t* off = code + S32(t + 15);
    CHECK(on[2] == 0x17 && U32(on + 3) == kTransform && on[7] == 0x1f);
    uint16_t import;
    std::memcpy(&import, on + 8, 2);
    CHECK(ImportName(data, import) == "mtx_offset");
    CHECK(on[10] == 0x19 && U32(on + 11) == kWallhackMarker && on[15] == 0x04 && on[16] == 0x19 && U32(on + 17) == kWallhack);
    CHECK(off[2] == 0x03 && off[3] == 0x19 && U32(off + 4) == kWallhack);
    // The toggle's way on ends at the free-movement block's own test, `wallhack == true`, which jumps into the block.
    CHECK(entries.size() == 1 && resumes.size() == 1);
    if (entries.size() != 1 || resumes.size() != 1) continue;
    CHECK(resumes[0]->offset == moving->offset + 5 && resumes[0]->offset + 9 == entries[0]->offset &&
          code[resumes[0]->offset] == 0x00);
    std::vector<std::pair<uint32_t, uint8_t>> steps;
    for (size_t i = 0; i < build->site_count; ++i)
      if (build->sites[i].action == SCRIPT_ACTION_NOCLIP_STEP) steps.push_back({build->sites[i].offset, build->sites[i].opcode});
    std::sort(steps.begin(), steps.end());
    const uint32_t r = resumes[0]->offset;
    CHECK((steps == std::vector<std::pair<uint32_t, uint8_t>>{{r + 2, 0x17}, {r + 7, 0x04}, {r + 8, 0x2c}}));
    for (const auto& [offset, opcode] : steps) CHECK(code[offset] == opcode);
    const uint32_t entry_site = entries[0]->offset;
    const uint8_t* e = code + entry_site;
    CHECK(e[0] == 0x1c && e[-7] == 0x17 && U32(e - 6) == kWallhack && e[-2] == 0x04 && e[-1] == 0x2c);
    CHECK(uint32_t(S32(on + 22)) == entry_site - 9 && uint32_t(S32(e + 1)) > entry_site &&
          uint32_t(S32(e + 1)) < places[0]->offset);
    // The marker store follows the stick's step and leads to the ground probe and its `jt` on `hit`.
    const uint32_t place = places[0]->offset;
    CHECK(code[place] == 0x19 && U32(code + place + 1) == kWallhackMarker && code[place - 1] == 0x22);
    // The step No Clip rescales: marker + to_3d_dir(move_dir) * 10 * delta_t * move_speed * ramp, the ramp grown by
    // move_speed * delta_t * 0.5 just before; then the ray from marker + up * 100 to marker - up * 100.
    const auto call = [&](uint32_t at, const char* name) {
      uint16_t index;
      std::memcpy(&index, code + at + 1, 2);
      return code[at] == 0x1f && ImportName(data, index) == name;
    };
    const uint32_t step = place - 59;
    CHECK(code[step] == 0x17 && U32(code + step + 1) == kFreeMoveRamp && code[step + 5] == 0x17 &&
          U32(code + step + 6) == kMoveSpeed && call(step + 10, "delta_t") && code[step + 13] == 0x28 &&
          code[step + 14] == 0x05 && U32(code + step + 15) == 0x3f000000u && code[step + 19] == 0x28 &&
          code[step + 20] == 0x22 && code[step + 21] == 0x19 && U32(code + step + 22) == kFreeMoveRamp);
    const uint32_t marker = step + 26;
    CHECK(code[marker] == 0x17 && U32(code + marker + 1) == kWallhackMarker && code[marker + 5] == 0x17 &&
          call(marker + 10, "to_3d_dir") && code[marker + 13] == 0x06 &&
          code[marker + 14] == uint8_t(aln::noclip::kFreeMoveBaseRate) && code[marker + 15] == 0x28 &&
          call(marker + 16, "delta_t") && code[marker + 19] == 0x28 && code[marker + 20] == 0x17 &&
          U32(code + marker + 21) == kMoveSpeed && code[marker + 25] == 0x28 && code[marker + 26] == 0x17 &&
          U32(code + marker + 27) == kFreeMoveRamp && code[marker + 31] == 0x28 && marker + 32 == place - 1);
    const uint32_t ray = place + 15;
    CHECK(code[ray] == 0x17 && U32(code + ray + 1) == kWallhackMarker && call(ray + 5, "vec3_up") &&
          code[ray + 8] == 0x06 && code[ray + 9] == 100 && code[ray + 11] == 0x22 && call(ray + 17, "vec3_up") &&
          code[ray + 20] == 0x06 && code[ray + 21] == 100 && code[ray + 23] == 0x2a);
    // Linear code from `pc` to the next jump, return or call-return push: its native calls, and whether the probe's
    // layer is 20.
    const auto scan = [&](uint32_t pc, std::vector<std::string>& calls, bool& layer20, uint32_t& branch) {
      for (uint32_t n = 0; n < 60; ++n) {
        const uint8_t op = code[pc];
        if (op == 0x1f) {
          uint16_t index;
          std::memcpy(&index, code + pc + 1, 2);
          calls.push_back(ImportName(data, index));
        }
        layer20 = layer20 || (op == 0x06 && code[pc + 1] == 20 && code[pc + 2] == 0x0b && code[pc + 4] == 0x14 &&
                              U32(code + pc + 5) == 0x2fe1a0d2u);
        if (op == 0x11 && U32(code + pc + 1) == kHit && code[pc + 5] == 0x1c) {
          branch = pc + 5;
          return;
        }
        if (op == 0x38 || op == 0x1b || op == 0x09 || !InstructionLength(op)) return;
        pc += uint32_t(InstructionLength(op));
      }
    };
    std::vector<std::string> probe, hit, miss;
    bool layer20 = false, unused = false;
    uint32_t branch = UINT32_MAX, none = UINT32_MAX;
    scan(place, probe, layer20, branch);
    CHECK(branch == grounds[0]->offset && layer20 && std::count(probe.begin(), probe.end(), "raycast_instant") == 1);
    if (branch != grounds[0]->offset) continue;
    CHECK(code[branch - 7] == 0x0b && code[branch - 6] == 0x00);
    scan(uint32_t(S32(code + branch + 1)), hit, unused, none);
    scan(branch + 5, miss, unused, none);
    const std::vector<std::string> setters = {"havok_behavior_character_set_mtx", "scene_set_transform",
                                              "rigidbody_set_transform"};
    std::vector<std::string> found;
    for (const std::string& call : hit)
      if (std::find(setters.begin(), setters.end(), call) != setters.end()) found.push_back(call);
    CHECK(found == setters);
    for (const std::string& call : miss)
      CHECK(std::find(setters.begin(), setters.end(), call) == setters.end() && call != "rigidbody_set_transform_teleport");
    // 1.06 and KR: both free-movement paths return to the handler's own fall_through branch, whose true teleports the
    // body 10 units down (alienation_234); EU 1.00 has no such branch.
    std::vector<const ScriptSite*> falls;
    for (size_t i = 0; i < build->site_count; ++i)
      if (build->sites[i].action == SCRIPT_ACTION_NOCLIP_FALL) falls.push_back(&build->sites[i]);
    CHECK(falls.size() == (std::string(key) == "CUSA00062-1.00" ? 0u : 1u));
    for (const ScriptSite* fall : falls) {
      const uint32_t f = fall->offset;
      int returns = 0;
      for (uint32_t pc = 0; pc + 5 <= build->code_size; ++pc) returns += code[pc] == 0x09 && U32(code + pc + 1) == f - 2;
      CHECK(code[f] == 0x1d && code[f - 2] == 0x0e && code[f - 12] == 0x09 && returns == 2 && code[f + 5] == 0x1b);
      const uint8_t* drop = code + S32(code + f + 6);
      uint16_t teleport;
      std::memcpy(&teleport, drop + 23, 2);
      CHECK(drop[2] == 0x17 && U32(drop + 3) == kRigidbody && drop[7] == 0x17 && U32(drop + 8) == kTransform &&
            drop[12] == 0x06 && drop[13] == 0 && drop[14] == 0x06 && int8_t(drop[15]) == -10 && drop[16] == 0x06 &&
            drop[21] == 0x28 && drop[22] == 0x1f && ImportName(data, teleport) == "rigidbody_set_transform_teleport");
    }
    // The handler (`reserve 1; testv wallhack`) is a registered entry of the player machine.
    const uint8_t entry_bytes[] = {0x00, 0x01, 0x16, 0x1f, 0x66, 0xbe, 0xeb};
    uint32_t entry = UINT32_MAX;
    for (uint32_t pc = moving->offset; pc > moving->offset - 0x80 && entry == UINT32_MAX; --pc)
      if (!std::memcmp(code + pc, entry_bytes, sizeof(entry_bytes))) entry = pc;
    CHECK(entry != UINT32_MAX);
    int records = 0;
    for (size_t at = 0; at + 24 <= data.size(); at += 4)
      records += U32(data.data() + at) == entry && U32(data.data() + at + 20) == 0xffffu;
    CHECK(records >= 1);
    // No other site shares a byte with the No Clip traps or their windows.
    for (size_t i = 0; i < build->site_count; ++i) {
      const ScriptSite& other = build->sites[i];
      if (script_site_cheat_bit(other.action) == kNoClip) continue;
      const uint32_t begin = other.offset - other.before, end = begin + uint32_t(std::strlen(other.window) / 2);
      for (const ScriptSite* mine : NoClipSites(*build)) {
        const uint32_t mine_begin = mine->offset - mine->before, mine_end = mine_begin + uint32_t(std::strlen(mine->window) / 2);
        CHECK(other.offset != mine->offset && (mine->offset < begin || mine->offset >= end) &&
              (other.offset < mine_begin || other.offset >= mine_end));
      }
    }
    // alienation_229: in the loaded block the loader's walk stays on the real instructions, so the free-movement test's
    // `getv wallhack` keeps its operand; the getv, true, eq and jt sequence is intact; then every site is trapped live.
    const std::vector<uint8_t> original(code, code + build->code_size);
    CHECK(script_sites_apply(data.data(), data.size(), build, kNoClip) == kNoClip);
    CHECK(LoaderCalls(code, build->code_size) == LoaderCalls(original.data(), original.size()));
    std::vector<uint8_t> loaded(code, code + build->code_size);
    LoaderRewrite(loaded.data(), loaded.size(), 0x09);
    std::vector<uint8_t> expected = original;
    LoaderRewrite(expected.data(), expected.size(), 0x09);
    const uint32_t test = resumes[0]->offset;
    for (uint32_t at = test; at < test + 14; ++at)
      CHECK(loaded[at] == expected[at] || (loaded[at] == SCRIPT_TRAP_OPCODE && original[at] == expected[at]));
    CHECK(loaded[test + 2] != 0x17 || U32(loaded.data() + test + 3) == kWallhack);
    CHECK(U32(expected.data() + test + 3) == kWallhack && expected[test + 7] == 0x04 && expected[test + 8] == 0x2c &&
          expected[test + 9] == 0x1c);
    GuestRegs regs{};
    std::array<uint8_t, 0x400> frame{};
    std::array<uint8_t, 0x100> machine{};
    const uint64_t block_address = reinterpret_cast<uint64_t>(data.data());
    std::memcpy(frame.data() + frame.size() - 0x3c8, &block_address, 8);
    regs.rbp = reinterpret_cast<uint64_t>(frame.data() + frame.size());
    regs.r10 = reinterpret_cast<uint64_t>(machine.data());
    regs.r11 = reinterpret_cast<uint64_t>(code + test);
    script_trap_handler(&regs);
    CHECK(regs.rbx == 0x00 && script_traps_deferred_live());
    CHECK(code[moving->offset] == SCRIPT_TRAP_OPCODE && code[idle->offset] == SCRIPT_TRAP_OPCODE &&
          code[place] == SCRIPT_TRAP_OPCODE && code[branch] == SCRIPT_TRAP_OPCODE &&
          code[entry_site] == SCRIPT_TRAP_OPCODE && code[resumes[0]->offset] == SCRIPT_TRAP_OPCODE);
    for (const ScriptSite* fall : falls) CHECK(code[fall->offset] == SCRIPT_TRAP_OPCODE);
    std::printf("  %s: No Clip toggle %#x/%#x, marker %#x, ground %#x, handler %#x\n", key, moving->offset, idle->offset,
                place, branch, entry);
    script_traps_reset();
  }
}

// Movement Speed with No Clip Off, in each prepared build: the trapped speed multiplier is returned to the locomotion,
// which writes beh_vel = map_range(move_speed, 0, 2, 0, multiplier product), and the player's target velocity is
// to_3d_dir(move_dir) * beh_vel, handed to the routine that calls rigidbody_set_vel. The multiplier therefore scales the
// body's velocity, not only the animation; how far the body then goes is the game's physics (tested by hand).
void TestMoveSpeedReachesVelocity() {
  constexpr uint32_t kBehVel = 0x50f14888u, kMoveDir = 0xa5689c34u;
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    std::vector<uint8_t> data;
    const ScriptBuild* build = script_hook_build(key);
    if (!build || !LoadRealBlock(key, data)) {
      std::printf("  skipped the real Movement Speed path of %s: not prepared\n", key);
      continue;
    }
    const uint8_t* code = data.data() + build->code_base;
    const auto call = [&](uint32_t at, const char* name) {
      uint16_t index;
      std::memcpy(&index, code + at + 1, 2);
      return code[at] == 0x1f && ImportName(data, index) == name;
    };
    uint32_t site = UINT32_MAX;
    for (size_t i = 0; i < build->site_count; ++i)
      if (build->sites[i].action == SCRIPT_ACTION_MOVE_SPEED) site = build->sites[i].offset;
    CHECK(site != UINT32_MAX);
    if (site == UINT32_MAX) continue;
    uint32_t function = site;
    while (function > site - 0x80 && !(code[function] == 0x00 && code[function + 2] == 0x0d && code[function + 4] == 0x11 &&
                                       U32(code + function + 5) == kArmor))
      --function;
    int speeds = 0, velocities = 0;
    for (uint32_t pc = 0; pc + 40 < build->code_size; ++pc) {
      if (code[pc] == 0x1b && U32(code + pc + 1) == function) {
        for (uint32_t at = pc + 5; at < pc + 0x60; ++at)
          speeds += call(at, "map_range") && code[at + 3] == 0x19 && U32(code + at + 4) == kBehVel;
      }
      if (call(pc, "to_3d_dir") && code[pc - 5] == 0x17 && U32(code + pc - 4) == kMoveDir && code[pc + 3] == 0x17 &&
          U32(code + pc + 4) == kBehVel && code[pc + 8] == 0x28 && code[pc + 9] == 0x23 && code[pc + 10] == 0x1b) {
        const uint8_t* to = code + U32(code + pc + 11);
        for (int i = 0; i < 0x20; ++i)
          if (to[i] == 0x1b) {
            const uint8_t* routine = code + U32(to + i + 1);
            for (int j = 0; j < 0x180; ++j) velocities += call(uint32_t(routine - code) + j, "rigidbody_set_vel") ? 1 : 0;
            break;
          }
      }
    }
    CHECK(code[function + 4] == 0x11 && speeds >= 1 && velocities >= 1);
    std::printf("  %s: Movement Speed %#x in the speed function %#x: beh_vel from it %d, velocity uses %d\n", key, site,
                function, speeds, velocities);
  }
}

// The snapshot's verdict for each place the character can stop following the marker, and its one log line: only what
// the counts show (no count at a checkpoint is never a condition).
void TestNoClipSnapshotStages() {
  using namespace aln::noclip;
  Sample s;
  s.stick = 1.0f;
  s.marker = {9.0f, 0.0f, 1.0f};
  s.flow.frames = s.flow.wallhack_on = 10;
  CHECK(Classify(s) == Stage::HookUnverified);
  s.flow.hooks = true;
  CHECK(Classify(s) == Stage::NotObserved);
  s.flow.any_after_toggle = 10;
  CHECK(Classify(s) == Stage::OtherInstance);
  s.flow.after_toggle = 10;
  CHECK(Classify(s) == Stage::TestNotReached);
  s.flow.skipped = 10;
  CHECK(Classify(s) == Stage::ConditionFalse);
  s.flow.skipped = 0;
  s.flow.entered = 10;
  CHECK(Classify(s) == Stage::BlockAborted);
  s.flow.stores = 10;
  CHECK(Classify(s) == Stage::MarkerNotUpdated);
  s.flow.moved = 10;
  CHECK(Classify(s) == Stage::ProbeNotReached);
  s.flow.probes = 10;
  s.flow.unreadable = 10;
  CHECK(Classify(s) == Stage::ProbeUnreadable);
  s.flow.unreadable = 0;
  CHECK(Classify(s) == Stage::NoProbe);
  s.probed = true;
  CHECK(Classify(s) == Stage::NoGround);
  s.hit = true;
  s.ground = {9.0f, 0.0f, 1.0f};
  CHECK(Classify(s) == Stage::Refused);
  s.accepted = true;
  CHECK(Classify(s) == Stage::Unreadable);
  s.body_read = true;
  s.request = {2.0f, 0.0f, 1.0f};
  CHECK(Classify(s) == Stage::NotRequested);
  s.request = s.ground;
  s.pending = true;
  CHECK(Classify(s) == Stage::NotApplied);
  s.pending = false;
  CHECK(Classify(s) == Stage::MovedBack);
  s.has_body = true;
  s.body = {9.5f, 0.0f, 1.0f};
  CHECK(Classify(s) == Stage::Following);
  s.body = {4.0f, 0.0f, 1.0f};
  s.has_view = true;
  s.view = s.ground;
  s.flow.owner = 0x101;
  s.flow.any_tests = 10;
  s.flow.hits = s.flow.accepted = 10;
  char line[1024];
  CHECK(Describe(s, line, sizeof(line)) > 0);
  const std::string text(line);
  CHECK(text.find("No Clip snapshot: checkpoints trapped, machine 0x101 (other 0); frames 10 with wallhack set 10, after "
                  "the toggle branch 10 (any machine 10), block test true 10 false 0 (any machine 10), marker stores 10 "
                  "moved 10 by No Clip 0, probes 10 unreadable 0 hits 10 accepted 10; stick 1.00, marker (9.00, 0.00, "
                  "1.00), last probe ground (9.00, 0.00, 1.00) accepted, body request (9.00, 0.00, 1.00) applied") == 0);
  CHECK(text.find("; steps: reserve 2 0 (depth 0), getv wallhack 0 (depth 0), true 0 (depth 0), eq 0 (depth 0), jt (the "
                  "block's test) 0 (depth 0); first missed none; frame 2 trace []; live bytes unread (-); stops at: the "
                  "request was applied, then the physics step moved the body away from it") != std::string::npos);
  // The first instruction never reached is named; executed bytes that are not the patched script come first.
  Sample steps;
  steps.flow.hooks = true;
  steps.flow.frames = steps.flow.wallhack_on = steps.flow.after_toggle = 10;
  steps.flow.steps[0] = steps.flow.steps[1] = 10;
  CHECK(FirstMissedStep(steps.flow) == 2 && Classify(steps) == Stage::StepNotReached);
  CHECK(Describe(steps, line, sizeof(line)) > 0 && std::string(line).find("first missed true;") != std::string::npos);
  steps.flow.has_live = true;
  CHECK(Classify(steps) == Stage::LiveBytesDiffer);
  steps.flow.live_matches = true;
  steps.flow.live[0] = 0x44;
  CHECK(Classify(steps) == Stage::StepNotReached);
  CHECK(Describe(steps, line, sizeof(line)) > 0 &&
        std::string(line).find("live bytes 4400000000000000000000000000 (as patched)") != std::string::npos);
  for (int stage = 0; stage <= int(Stage::ProbeUnreadable); ++stage) CHECK(*StageText(Stage(stage)) != '\0');
  for (const Stage stage : {Stage::NotObserved, Stage::OtherInstance, Stage::TestNotReached})
    CHECK(std::string(StageText(stage)).find("ENTRY_NOT_OBSERVED") == 0);

  // One sample, right after "movement blocked", once per enable.
  Control c;
  Frame f = Standing(0, {1.0f, 0.0f, 1.0f});
  f.wanted = true;
  c.Step(f);
  f.free_mode = f.has_marker = true;
  f.marker = f.pos;
  int samples = 0, blocked = 0;
  for (int i = 0; i < 400; ++i) {
    f.now_ms += kFrameMs;
    f.marker.x += 0.25f;
    blocked += c.Step(f).event == Event::MovementBlocked;
    if (c.sampling()) samples += c.TakeSample() > 0;
  }
  CHECK(blocked == 1 && samples == 1 && !c.sampling() && c.TakeSample() == 0);
}

// alienation_225: No Clip on, the stick held, the marker never moves and nothing is probed or placed. The snapshot names
// the free-movement block's own test, or the block stopping before its marker store; a working block counts every step.
void TestNoClipHandlerSnapshot225() {
  StartNoClip();
  {
    NoClipGame game;
    game.pos = {-60.0f, 0.0f, 0.0f};
    game.entry_passes = false;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.25f, 300);
    const aln::noclip::Flow flow = NoClipFlow();
    CHECK(game.wallhack && game.placements == 0 && flow.entered == 0 && flow.skipped > 250 && flow.stores == 0 &&
          flow.probes == 0 && game.pos.x > -60.0f + 50.0f);
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::ConditionFalse));
    SetNoClip(false);
    game.Frame();
  }
  {
    NoClipGame game;
    game.pos = {-60.0f, 0.0f, 0.0f};
    game.stops_before_store = true;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.25f, 300);
    const aln::noclip::Flow flow = NoClipFlow();
    CHECK(game.placements == 0 && flow.entered > 250 && flow.stores == 0 && flow.probes == 0);
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::BlockAborted));
    SetNoClip(false);
    game.Frame();
  }
  {
    // Another machine of the slot never counts.
    NoClipGame game;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.25f, 3);
    const aln::noclip::Flow before = NoClipFlow();
    NoClipGame twin(false);
    twin.handle = 0x303;
    twin.wallhack = twin.has_marker = true;
    twin.Frame(0.25f);
    const aln::noclip::Flow after = NoClipFlow();
    CHECK(after.entered == before.entered && after.stores == before.stores && after.probes == before.probes);
    SetNoClip(false);
    game.Frame();
  }
}

// alienation_224: free movement on, the marker runs ahead and the character does not follow. The snapshot names where
// it stops: a solid that keeps pushing the placed body back (its near face stays the nearest), or a placement request
// the physics sync never applies. Open ground with a working placement takes no snapshot.
void TestNoClipHandlerSnapshot224() {
  StartNoClip();
  {
    NoClipGame game;
    game.pos = {-30.0f, 0.0f, 0.0f};
    game.walk_scale = 0.5f;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.15f, 290);
    CHECK(script_noclip_snapshot_stage() == -1 && game.OnGround() && game.pos.x > -30.0f + 70.0f);
    SetNoClip(false);
    game.Frame();
  }
  {
    NoClipGame game;
    game.pos = {1.0f, 0.0f, 0.0f};
    game.wall_hi = 200.0f;
    game.walk_scale = 0.5f;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.15f, 300);
    CHECK(game.pos.x <= kWallLo && game.BodyUntouched());
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::MovedBack));
    SetNoClip(false);
    game.Frame();
  }
  {
    NoClipGame game;
    game.pos = {-60.0f, 0.0f, 0.0f};
    game.sync_runs = false;
    game.walk_scale = 0.5f;
    SetNoClip(true);
    game.Frame();
    game.Walk(0.15f, 300);
    CHECK(game.pos.x < -60.0f + 0.5f * 0.15f * 301 + 0.1f && game.OnGround());
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::NotApplied));
    SetNoClip(false);
    game.Frame();
  }
  {
    // Without the verified native the snapshot still names everything up to the body.
    NoClipGame game;
    game.pos = {1.0f, 0.0f, 0.0f};
    game.wall_hi = 200.0f;
    game.walk_scale = 0.5f;
    script_body_reset();
    SetNoClip(true);
    game.Frame();
    game.Walk(0.15f, 300);
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::Unreadable));
    SetNoClip(false);
    game.Frame();
    CHECK(VerifyBody());
  }
}

// The snapshot's native: exact, at the build's offset, its type global inside the image; anything else leaves the
// snapshot without the body (No Clip itself stays available).
void TestNoClipBodyNative() {
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    const ScriptBuild* build = script_hook_build(key);
    CHECK(build && build->transform_native != 0);
  }
  ScriptBuild build{};
  const char* why = "";
  CHECK(script_body_verify(TransformImage().data(), TransformImage().size(), &build, &why) == 0);
  build.transform_native = kTransformNative + 1;
  CHECK(script_body_verify(TransformImage().data(), TransformImage().size(), &build, &why) == 0);
  CHECK(std::string(why) == "rigidbody_set_transform differs");
  std::vector<uint8_t> image = TransformImage();
  image[kTransformNative + 0xc4] ^= 0xff;
  build.transform_native = kTransformNative;
  CHECK(script_body_verify(image.data(), image.size(), &build, &why) == 0);
  image = TransformImage();
  const int32_t outside = 0x7fff0000;
  std::memcpy(image.data() + kTransformNative + 0xd + 3, &outside, 4);
  CHECK(script_body_verify(image.data(), image.size(), &build, &why) == 0);
  CHECK(script_body_verify(nullptr, 0, nullptr, &why) == 0);
  CHECK((script_owner_cheats() & kNoClip) != 0);
  CHECK(VerifyBody());
}

// alienation_226: frames counted, the block's test counted neither true nor false. That is an unobserved checkpoint,
// never a false condition: the snapshot says where execution was last seen, which machine ran the checkpoints, and
// whether they are trapped at all.
void TestNoClipHandlerSnapshot226() {
  StartNoClip();
  const auto run = [](NoClipGame& game) {
    game.pos = {-60.0f, 0.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    game.Walk(0.25f, 300);
    return NoClipFlow();
  };
  {
    NoClipGame game;
    game.reaches_resume = false;
    const aln::noclip::Flow flow = run(game);
    CHECK(flow.frames > 250 && flow.wallhack_on + 1 == flow.frames && flow.after_toggle == 0 && flow.entered == 0 &&
          flow.skipped == 0 && flow.any_after_toggle == 0 && flow.any_tests == 0);
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::NotObserved));
    CHECK(script_noclip_snapshot_stage() != int(aln::noclip::Stage::ConditionFalse));
    SetNoClip(false);
    game.Frame();
  }
  {
    NoClipGame game;
    game.reaches_test = false;
    const aln::noclip::Flow flow = run(game);
    CHECK(flow.after_toggle > 250 && flow.entered == 0 && flow.skipped == 0);
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::StepNotReached) && flow.after_toggle > 250);
    SetNoClip(false);
    game.Frame();
  }
  {
    // A false test that really ran counts it.
    NoClipGame game;
    game.entry_passes = false;
    const aln::noclip::Flow flow = run(game);
    CHECK(flow.skipped > 250 && flow.entered == 0 && flow.after_toggle == flow.skipped);
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::ConditionFalse));
    SetNoClip(false);
    game.Frame();
  }
  {
    // The checkpoints run on another machine of the slot only: reported as such, with that machine.
    NoClipGame game;
    game.reaches_resume = false;
    NoClipGame twin(false);
    twin.handle = 0x303;
    twin.wallhack = twin.has_marker = true;
    game.pos = {-60.0f, 0.0f, 0.0f};
    SetNoClip(true);
    game.Frame();
    for (int i = 0; i < 300; ++i) {
      game.Frame(0.25f);
      twin.Frame(0.25f);
    }
    const aln::noclip::Flow flow = NoClipFlow();
    CHECK(flow.after_toggle == 0 && flow.entered == 0 && flow.any_after_toggle > 250);
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::OtherInstance));
    SetNoClip(false);
    game.Frame();
  }
  {
    // Without the checkpoints in the trapped script nothing about the block is claimed.
    NoClipGame game(false);
    game.rows[4] = game.rows[0];
    game.rows[5] = game.rows[1];
    CHECK(script_sites_apply(game.bytecode.data.data(), game.bytecode.data.size(), &game.build, kNoClip) == kNoClip);
    game.reaches_resume = false;
    run(game);
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::HookUnverified));
    SetNoClip(false);
    game.Frame();
  }
}

// alienation_227: the checkpoints only watch. At each one the trap hands the interpreter its original opcode with every
// register and the VM stack untouched, so the instruction runs and advances the PC itself; and a checkpoint counts its
// own arrival before reading anything, so a short stack can never hide that it ran.
void TestNoClipCheckpointsOnlyWatch() {
  StartNoClip();
  NoClipGame game;
  SetNoClip(true);
  game.Frame();
  game.Walk(0.25f, 3);
  const std::pair<uint32_t, uint8_t> sites[] = {{kResumeSite, 0x00}, {kGetvSite, 0x17}, {kTrueSite, 0x04},
                                                {kEqSite, 0x2c},      {kEntrySite, 0x1c}};
  for (const bool on : {true, false}) {
    SetNoClip(on);
    for (const auto& [site, opcode] : sites) {
      game.Sync();
      for (size_t i = 0; i < game.stack.size(); ++i) game.stack[i] = 0x5a5a000000000000ull + i;
      const auto stack = game.stack;
      const auto machine = game.machine;
      game.regs.rax = 0x1111, game.regs.rcx = 0x2222, game.regs.rdx = 0x3333, game.regs.rsi = 0x4444;
      game.regs.rdi = 0x5555, game.regs.r8 = 0x6666, game.regs.r9 = 0x7777, game.regs.r12 = 0xffffffffull;
      game.regs.r13 = 0x8888, game.regs.r14 = reinterpret_cast<uint64_t>(game.bytecode.data.data() + game.bytecode.code_base + site + 1);
      game.regs.r15 = 0x9999;
      const GuestRegs before = game.regs;
      game.Run(site, 2);
      const GuestRegs after = game.regs;
      CHECK(after.rbx == opcode && after.skip == before.skip && after.rflags == before.rflags &&
            std::memcmp(after.xmm, before.xmm, sizeof(after.xmm)) == 0);
      CHECK(after.r10 == before.r10 && after.r11 == reinterpret_cast<uint64_t>(game.bytecode.data.data() + game.bytecode.code_base + site) &&
            after.r14 == before.r14 && after.rbp == before.rbp && after.rax == before.rax && after.rcx == before.rcx &&
            after.rdx == before.rdx && after.rsi == before.rsi && after.rdi == before.rdi && after.r8 == before.r8 &&
            after.r9 == before.r9 && after.r12 == before.r12 && after.r13 == before.r13 && after.r15 == before.r15);
      CHECK(game.stack == stack && game.machine == machine);
    }
  }
  SetNoClip(true);
  game.Frame();
  // Execution that ends inside the test's instructions names the first one it never reached.
  for (int stop = 1; stop <= 3; ++stop) {
    NoClipGame stopped;
    stopped.pos = {-60.0f, 0.0f, 0.0f};
    stopped.stops_before_step = stop;
    SetNoClip(false);
    stopped.Frame();
    SetNoClip(true);
    stopped.Frame();
    stopped.Walk(0.25f, 300);
    const aln::noclip::Flow flow = NoClipFlow();
    CHECK(aln::noclip::FirstMissedStep(flow) == stop && flow.steps[stop - 1] > 250 && flow.steps[stop] == 0 &&
          flow.entered == 0 && flow.skipped == 0 && flow.has_live && flow.live_matches);
    CHECK(script_noclip_snapshot_stage() == int(aln::noclip::Stage::StepNotReached));
    SetNoClip(false);
    stopped.Frame();
  }
  game.Sync();
  SetNoClip(true);
  game.Frame();
  {
    // The block's test with nothing on the stack still counts as reached.
    const aln::noclip::Flow before = NoClipFlow();
    game.Sync();
    game.Run(kEntrySite, 0);
    const aln::noclip::Flow after = NoClipFlow();
    CHECK(after.steps[4] == before.steps[4] + 1 && after.any_tests == before.any_tests + 1 &&
          after.test_unreadable == before.test_unreadable + 1 && after.entered == before.entered &&
          after.skipped == before.skipped);
  }
  SetNoClip(false);
  game.Frame();
}

void RunNoClip() {
  TestNoClipControlBasics();
  TestNoClipControlGround();
  TestNoClipControlGroundReset();
  TestNoClipControlSteer();
  TestNoClipWalkRate();
  TestNoClipControlLeaveUnsupported();
  TestNoClipControlFall();
  TestNoClipControlRecovery();
  TestNoClipControlFailure();
  TestNoClipControlScripted();
  TestNoClipControlOwners();
  TestNoClipControlInvalid();
  TestNoClipControlRepeated();
  TestNoClipControlMovementReport();
  TestNoClipModelKeyframedSinks();
  TestNoClipHandlerThroughWall();
  TestNoClipHandlerGround();
  TestNoClipHandlerGroundReset();
  TestNoClipInteractions();
  TestNoClipHandlerSpeed();
  TestNoClipHandlerOffInsideObstacle();
  TestNoClipHandlerReturns234();
  TestNoClipHandlerSteadyOffset235();
  TestNoClipMovementSpeed();
  TestMoveSpeedSequences();
  TestMoveSpeedPlayersAndOnline();
  TestMoveSpeedTransitionLines();
  TestMoveSpeedSiteAllBuilds();
  TestNoClipBaselineFromAnyMultiplier();
  TestNoClipAndMoveSpeedOffInEitherOrder();
  TestNoClipBaselineFollowsGameFactor();
  TestNoClipHandlerRecovery();
  TestNoClipHandlerAlienation223();
  TestNoClipHandlerBelowGround();
  TestNoClipHandlerRepeated();
  TestNoClipHandlerLifetime();
  TestNoClipHandlerOwnership();
  TestNoClipHandlerInvalid();
  TestNoClipOnline();
  TestNoClipSnapshotStages();
  TestNoClipHandlerSnapshot224();
  TestNoClipHandlerSnapshot225();
  TestNoClipHandlerSnapshot226();
  TestNoClipCheckpointsOnlyWatch();
  TestNoClipBodyNative();
  TestNoClipTables();
  TestNoClipRealHandler();
  TestMoveSpeedReachesVelocity();
  runtime_cheats_set_clock(nullptr);
  runtime_cheats_set_online(0);
}

} // namespace

// The local co-op group: four local humans, ownership, the actions' per-slot delivery and the Online lockout.
void RunCoop() {
  TestClassification();
  TestFourLocalPlayersGlobalCheats();
  TestMixedSeats();
  TestDamageSources();
  TestWeaponOwners();
  TestConfiguredMultipliers();
  TestLevelUpRounds();
  TestXpMultiplierRounds();
  TestAbilityPointsPlayerOne();
  TestFourPlayersOnline();
  TestActionsUnderOnline();
  TestOnlineLockout();
}

// INV-F6A283: Hosting Preferences on the production trap handlers. The synthetic 1.06 block holds the real windows of the
// mission screen's restore, the squad message and the player's own changes (the stack as the game leaves it at each store:
// the value to store at top - 16, the table it goes to at top - 8).
struct HostingRow {
  ScriptAction action;
  uint32_t offset;
  uint8_t before;
  const char* window;
};
constexpr HostingRow kHostingRows[] = {
    {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x560a83u, 9, "3800020317a2d2f33614a33c7ec9"},
    {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x560aa4u, 39, "0317a2d2f33614a33c7ec917a2d2f3361562ac392e091b0a56001bb593550000020317a2d2f33614a33c7ec9"},
    {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x560ad1u, 8, "00020417a2d2f33614a33c7ec9"},
    {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x560af2u, 39, "0417a2d2f33614a33c7ec917a2d2f3361562ac392e091b0a56001bb593550000020317a2d2f33614a33c7ec9"},
    {SCRIPT_ACTION_HOSTING_TOUCH_INVASION, 0x560b9du, 12, "1c150c560000010400010b0114f98e9832"},
    {SCRIPT_ACTION_HOSTING_RESTORE_INVASION, 0x56335bu, 12, "1c0a34560000010300010b0114f98e9832"},
    {SCRIPT_ACTION_HOSTING_RESTORE_PRIVATE, 0x563373u, 12, "1237edf4711262ac392e0d011462ac392e"},
    {SCRIPT_ACTION_HOSTING_RESTORE_FRIENDS, 0x56338bu, 12, "1237edf47112a33c7ec90d0114a33c7ec9"},
    {SCRIPT_ACTION_HOSTING_SQUAD_PRIVATE, 0x56ce3du, 12, "1237edf4711262ac392e0b011462ac392e"},
    {SCRIPT_ACTION_HOSTING_SQUAD_FRIENDS, 0x56ce50u, 12, "1237edf47112a33c7ec90b0114a33c7ec9"},
    {SCRIPT_ACTION_HOSTING_SQUAD_INVASION, 0x56ce63u, 12, "1237edf47112f98e98320b0314f98e9832"},
};
constexpr uint32_t kDataName = 0x349e4fe4u, kGameModeName = 0xd0eaf594u, kIsPrivateName = 0x2e39ac62u;

uint32_t HostingOffset(ScriptAction action, int nth = 0) {
  for (const HostingRow& row : kHostingRows)
    if (row.action == action && nth-- == 0) return row.offset;
  return 0;
}

struct HostingVm {
  Fixture bytecode;
  ScriptBuild build{};
  Table self, data, target;
  std::array<uint8_t, 0x100> machine{};
  std::array<uint64_t, 8> stack{};
  std::array<uint8_t, 0x400> frame{};
  GuestRegs regs{};

  // `mode`: the Data.game_mode text; nullptr leaves the screen without a Data table.
  explicit HostingVm(const char* mode, bool apply = true) {
    uint32_t last = 0;
    for (const HostingRow& row : kHostingRows) last = std::max(last, row.offset);
    std::vector<uint8_t> code(last + 32, 0x01);
    for (const HostingRow& row : kHostingRows) {
      const std::vector<uint8_t> window = Unhex(row.window);
      std::copy(window.begin(), window.end(), code.begin() + row.offset - row.before);
    }
    bytecode = MakeBytecode(code);
    build = {"CUSA00062-1.06", 0, 0, 0, bytecode.code_base, bytecode.code_size, 1, nullptr, 0, 0, 0, 0, 0, 0};
    if (mode) {
      data.Set({{kGameModeName, 0, HeapString(mode, 0)}});
      self.Set({{kDataName, 0, data.Value()}});
    } else {
      self.Set({});
    }
    const int32_t slot = 0;
    std::memcpy(machine.data() + 0x90, &slot, 4);
    const uint64_t self_value = self.Value();
    std::memcpy(machine.data() + 0x80, &self_value, 8);
    const uint64_t base = reinterpret_cast<uint64_t>(stack.data());
    std::memcpy(machine.data() + 0xa0, &base, 8);
    const uint64_t block = reinterpret_cast<uint64_t>(bytecode.data.data());
    std::memcpy(frame.data() + frame.size() - 0x3c8, &block, 8);
    regs.rbp = reinterpret_cast<uint64_t>(frame.data() + frame.size());
    regs.r10 = reinterpret_cast<uint64_t>(machine.data());
    if (apply) script_sites_apply(bytecode.data.data(), bytecode.data.size(), &build, SCRIPT_HOSTING_BIT);
  }
  ~HostingVm() { script_traps_reset(); }

  // The store at `action`'s site of `value` into a table holding `fields`; returns the value the game then stores.
  uint64_t Store(ScriptAction action, uint64_t value, std::vector<Entry> fields = {}, size_t pushed = 2, int nth = 0) {
    return StoreAt(HostingOffset(action, nth), value, std::move(fields), pushed);
  }
  uint64_t StoreAt(uint32_t offset, uint64_t value, std::vector<Entry> fields = {}, size_t pushed = 2) {
    std::sort(fields.begin(), fields.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
    target.Set(fields);
    stack = {value, target.Value(), 0, 0};
    const uint64_t top = reinterpret_cast<uint64_t>(stack.data() + pushed);
    std::memcpy(machine.data() + 0x98, &top, 8);
    regs.r11 = reinterpret_cast<uint64_t>(bytecode.data.data() + bytecode.code_base + offset);
    regs.rbx = SCRIPT_TRAP_OPCODE;
    script_trap_handler(&regs);
    CHECK(regs.rbx == 0x14);
    return stack[0];
  }
};

constexpr ScriptAction kRestoreInvasion = SCRIPT_ACTION_HOSTING_RESTORE_INVASION,
                       kRestorePrivate = SCRIPT_ACTION_HOSTING_RESTORE_PRIVATE,
                       kRestoreFriends = SCRIPT_ACTION_HOSTING_RESTORE_FRIENDS,
                       kSquadPrivate = SCRIPT_ACTION_HOSTING_SQUAD_PRIVATE,
                       kSquadFriends = SCRIPT_ACTION_HOSTING_SQUAD_FRIENDS,
                       kSquadInvasion = SCRIPT_ACTION_HOSTING_SQUAD_INVASION;

void TestHostingSiteTables() {
  for (ScriptAction action : {kRestoreInvasion, kRestorePrivate, kRestoreFriends, kSquadPrivate, kSquadFriends, kSquadInvasion,
                              SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, SCRIPT_ACTION_HOSTING_TOUCH_INVASION})
    CHECK(script_site_cheat_bit(action) == SCRIPT_HOSTING_BIT);
  CHECK((SCRIPT_HOSTING_BIT & aln::cheats::kHookedEverywhere) == 0 && SCRIPT_HOSTING_BIT != SCRIPT_INVASION_BIT);
  for (const char* key : aln::cheats::kSupportedBuilds) {
    const ScriptBuild* build = script_hook_build(key);
    CHECK(build && script_build_hosting(build) == SCRIPT_HOSTING_BIT);
    CHECK(build && (script_build_cheats(build) & SCRIPT_HOSTING_BIT) == 0);
  }
  CHECK(script_build_hosting(nullptr) == 0);
  Fixture f = MakeBytecode(kCode);
  Sites s(f);
  CHECK(script_build_hosting(&s.build) == 0);
  CHECK(script_sites_verify(f.data.data(), f.data.size(), &s.build, SCRIPT_HOSTING_BIT, &why_sink()) == 0);

  HostingVm vm("normal", false);
  const char* why = "";
  CHECK(script_sites_verify(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_HOSTING_BIT, &why) ==
        SCRIPT_HOSTING_BIT);
  CHECK(script_sites_apply(vm.bytecode.data.data(), vm.bytecode.data.size(), &vm.build, SCRIPT_HOSTING_BIT) == SCRIPT_HOSTING_BIT);
  CHECK(script_traps_active() == SCRIPT_HOSTING_BIT);
  for (const HostingRow& row : kHostingRows)
    CHECK(vm.bytecode.data[vm.bytecode.code_base + row.offset] == SCRIPT_TRAP_OPCODE);

  // One changed site makes the whole group unavailable: a half-trapped mission screen would drift apart.
  for (const HostingRow& row : kHostingRows) {
    HostingVm changed("normal", false);
    changed.bytecode.data[changed.bytecode.code_base + row.offset - 1] ^= 0xff;
    CHECK(script_sites_verify(changed.bytecode.data.data(), changed.bytecode.data.size(), &changed.build, SCRIPT_HOSTING_BIT,
                              &why) == 0);
  }
}

void TestHostingUseGameSetting() {
  runtime_hosting_reset();
  CHECK(!runtime_hosting_wanted());
  runtime_hosting_configure("everyone", "maybe");
  CHECK(!runtime_hosting_wanted());
  for (const char* mode : {"normal", "hardcore", "menu"}) {
    HostingVm vm(mode);
    for (uint64_t value : {kTrue, kFalse}) {
      for (ScriptAction action : {kRestoreInvasion, kRestorePrivate, kRestoreFriends, kSquadPrivate, kSquadFriends, kSquadInvasion})
        CHECK(vm.Store(action, value) == value);
      CHECK(vm.Store(kSquadInvasion, kTrue, {{kIsPrivateName, 0, kTrue}}) == kTrue);
    }
  }
  HostingVm none(nullptr);
  CHECK(none.Store(kRestorePrivate, kTrue) == kTrue && none.Store(kRestoreInvasion, kFalse) == kFalse);
  runtime_hosting_reset();
}

void TestHostingVisibilityChoices() {
  struct Case {
    const char* choice;
    uint64_t is_private, friends_only;
  };
  for (const Case& c : {Case{"public", kFalse, kFalse}, Case{"friends", kFalse, kTrue}, Case{"invite", kTrue, kFalse}}) {
    for (const char* mode : {"normal", "hardcore"}) {
      runtime_hosting_configure(c.choice, "game");
      CHECK(runtime_hosting_wanted());
      HostingVm vm(mode);
      for (uint64_t saved : {kTrue, kFalse}) {
        CHECK(vm.Store(kRestorePrivate, saved) == c.is_private);
        CHECK(vm.Store(kRestoreFriends, saved) == c.friends_only);
        CHECK(vm.Store(kSquadPrivate, saved) == c.is_private);
        CHECK(vm.Store(kSquadFriends, saved) == c.friends_only);
      }
      // The invasion switch is another option, left to the game; Invite Only clears it in Normal missions as the game does.
      const bool cleared = std::strcmp(c.choice, "invite") == 0 && std::strcmp(mode, "normal") == 0;
      CHECK(vm.Store(kRestoreInvasion, kTrue) == (cleared ? kFalse : kTrue) && vm.Store(kRestoreInvasion, kFalse) == kFalse);
    }
  }
  runtime_hosting_reset();
}

void TestHostingInvasionChoices() {
  const auto stored = [](const char* visibility, const char* invasion, const char* mode, uint64_t saved, bool squad = false,
                         uint64_t message_private = kFalse) {
    runtime_hosting_configure(visibility, invasion);
    HostingVm vm(mode);
    return vm.Store(squad ? kSquadInvasion : kRestoreInvasion, saved,
                    squad ? std::vector<Entry>{{kIsPrivateName, 0, message_private}} : std::vector<Entry>{});
  };
  for (bool squad : {false, true}) {
    CHECK(stored("game", "on", "normal", kFalse, squad) == kTrue && stored("game", "on", "normal", kTrue, squad) == kTrue);
    CHECK(stored("game", "off", "normal", kTrue, squad) == kFalse && stored("game", "off", "normal", kFalse, squad) == kFalse);
    // Hardcore invasion cannot be turned off: an explicit choice starts it allowed.
    CHECK(stored("game", "off", "hardcore", kFalse, squad) == kTrue && stored("game", "on", "hardcore", kFalse, squad) == kTrue);
    // A mode that is not known never starts invasion off, and On never needs the mode.
    CHECK(stored("game", "off", "menu", kTrue, squad) == kTrue && stored("game", "on", "menu", kFalse, squad) == kTrue);
    CHECK(stored("game", "on", nullptr, kFalse, squad) == kTrue && stored("game", "off", nullptr, kTrue, squad) == kTrue);
    // The game's Invite Only option clears invasion; the choice Invite Only starts with it off.
    CHECK(stored("invite", "on", "normal", kTrue, squad) == kFalse && stored("invite", "game", "normal", kTrue, squad) == kFalse);
    CHECK(stored("friends", "on", "normal", kFalse, squad) == kTrue && stored("public", "off", "normal", kTrue, squad) == kFalse);
  }
  // The squad message the game builds from saved options never combines a private squad with invasion, outside Hardcore.
  CHECK(stored("game", "on", "normal", kFalse, true, kTrue) == kFalse);
  CHECK(stored("game", "on", "hardcore", kFalse, true, kTrue) == kTrue);
  CHECK(stored("game", "on", "normal", kFalse, true, kFalse) == kTrue);
  CHECK(stored("game", "on", "normal", kFalse, true, 0) == kTrue);
  runtime_hosting_reset();
}

// The squad message the port adds to 1.00 (build_parity_script.h) is outside the code the sites are listed for.
void TestHostingSquadOfThePort() {
  const char* windows[] = {"0b001262ac392e0b021462ac392e", "0b0012a33c7ec90b0214a33c7ec9", "0b0012f98e98320b0214f98e9832"};
  runtime_hosting_configure("invite", "on");
  HostingVm vm("normal");
  std::vector<uint8_t>& block = vm.bytecode.data;
  const size_t from = block.size();
  std::vector<uint32_t> stores;
  for (const char* window : windows) {
    CHECK(!script_squad_sites_add(block.data(), block.size(), &vm.build, from));
    const std::vector<uint8_t> code = Unhex(window);
    stores.push_back(uint32_t(block.size() + 9 - vm.bytecode.code_base));
    block.insert(block.end(), code.begin(), code.end());
  }
  const std::vector<uint8_t> before = block;
  CHECK(!script_squad_sites_add(block.data(), block.size() - 1, &vm.build, from) && block == before);
  CHECK(!script_squad_sites_add(block.data(), block.size(), &vm.build, vm.bytecode.code_base) && block == before);
  const unsigned listed = script_traps_of(SCRIPT_HOSTING_BIT, nullptr);
  CHECK(script_squad_sites_add(block.data(), block.size(), &vm.build, from) && script_traps_of(SCRIPT_HOSTING_BIT, nullptr) == listed + 3);
  for (uint32_t store : stores) CHECK(block[vm.bytecode.code_base + store] == SCRIPT_TRAP_OPCODE);
  const uint64_t moved = reinterpret_cast<uint64_t>(block.data());
  std::memcpy(vm.frame.data() + vm.frame.size() - 0x3c8, &moved, 8);
  CHECK(vm.StoreAt(stores[0], kFalse) == kTrue && vm.StoreAt(stores[1], kTrue) == kFalse);
  CHECK(vm.StoreAt(stores[2], kTrue, {{kIsPrivateName, 0, kTrue}}) == kFalse);
  runtime_hosting_configure("game", "on");
  CHECK(vm.StoreAt(stores[0], kFalse) == kFalse && vm.StoreAt(stores[2], kFalse, {{kIsPrivateName, 0, kFalse}}) == kTrue);
  script_traps_reset();
  block = before;
  CHECK(!script_squad_sites_add(block.data(), block.size(), &vm.build, from) && block == before);
  runtime_hosting_reset();
}

void TestHostingInGameChanges() {
  runtime_hosting_configure("friends", "off");
  HostingVm vm("normal");
  CHECK(vm.Store(kRestoreFriends, kFalse) == kTrue && vm.Store(kRestoreInvasion, kTrue) == kFalse);
  // The player picks another visibility: the preference no longer replaces it, the invasion preference still does.
  vm.Store(SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, kFalse);
  CHECK(vm.Store(kRestorePrivate, kTrue) == kTrue && vm.Store(kRestoreFriends, kFalse) == kFalse);
  CHECK(vm.Store(kSquadPrivate, kTrue) == kTrue && vm.Store(kSquadFriends, kFalse) == kFalse);
  CHECK(vm.Store(kRestoreInvasion, kTrue) == kFalse);
  // Then the invasion switch: the game's value stays, whichever it is, every time the screen opens.
  vm.Store(SCRIPT_ACTION_HOSTING_TOUCH_INVASION, kTrue);
  for (int opened = 0; opened < 3; ++opened) {
    CHECK(vm.Store(kRestoreInvasion, kTrue) == kTrue && vm.Store(kRestoreInvasion, kFalse) == kFalse);
    CHECK(vm.Store(kSquadInvasion, kTrue) == kTrue && vm.Store(kSquadInvasion, kFalse) == kFalse);
  }
  // Every one of the touch sites counts, and a touch never changes the value.
  runtime_hosting_configure("public", "on");
  HostingVm other("normal");
  CHECK(other.Store(kRestorePrivate, kTrue) == kFalse);
  for (int nth = 0; nth < 4; ++nth) {
    runtime_hosting_configure("public", "on");
    CHECK(other.Store(SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, kTrue, {}, 2, nth) == kTrue);
    CHECK(other.Store(kRestorePrivate, kTrue) == kTrue);
  }
  CHECK(other.Store(kRestoreInvasion, kFalse) == kTrue);
  // A new configuration forgets the player's changes (a new session).
  runtime_hosting_configure("public", "on");
  CHECK(other.Store(kRestorePrivate, kTrue) == kFalse && other.Store(kRestoreInvasion, kFalse) == kTrue);
  runtime_hosting_reset();
}

void TestHostingStackGuards() {
  runtime_hosting_configure("invite", "on");
  HostingVm vm("normal");
  // Fewer than two values on the stack: nothing is read or written.
  CHECK(vm.Store(kRestorePrivate, kFalse, {}, 1) == kFalse && vm.Store(kRestoreInvasion, kTrue, {}, 0) == kTrue);
  // The target is not a table: the game's value stays.
  vm.stack = {kFalse, I(3), 0, 0};
  const uint64_t top = reinterpret_cast<uint64_t>(vm.stack.data() + 2);
  std::memcpy(vm.machine.data() + 0x98, &top, 8);
  vm.regs.r11 = reinterpret_cast<uint64_t>(vm.bytecode.data.data() + vm.bytecode.code_base + HostingOffset(kRestorePrivate));
  vm.regs.rbx = SCRIPT_TRAP_OPCODE;
  script_trap_handler(&vm.regs);
  CHECK(vm.regs.rbx == 0x14 && vm.stack[0] == kFalse);
  // Online Play locks the cheat traps, never this one.
  for (int online : {0, 1}) {
    runtime_cheats_set_online(online);
    CHECK(vm.Store(kRestorePrivate, kFalse) == kTrue);
  }
  runtime_cheats_set_online(0);
  runtime_hosting_reset();
}

void TestRealHostingSites() {
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    const std::filesystem::path stream = std::filesystem::path(ALN_SOURCE_DIR) / "game" / "prepared" / key / "stream.dat";
    const ExitGameScriptSite* block = exit_game_script_site(key);
    const ScriptBuild* build = script_hook_build(key);
    if (!block || !build || !std::filesystem::exists(stream)) {
      std::printf("  skipped the real hosting sites of %s: not prepared\n", key);
      continue;
    }
    std::ifstream in(stream, std::ios::binary);
    in.seekg(std::streamoff(block->block + EXIT_GAME_BLOCK_HEADER));
    std::vector<uint8_t> compressed(block->zsize);
    in.read(reinterpret_cast<char*>(compressed.data()), std::streamsize(compressed.size()));
    std::vector<uint8_t> data(block->dsize);
    uLongf size = block->dsize;
    CHECK(uncompress(data.data(), &size, compressed.data(), uLong(compressed.size())) == Z_OK && size == block->dsize);
    const char* why = "";
    const unsigned verified = script_sites_verify(data.data(), data.size(), build, SCRIPT_HOSTING_BIT, &why);
    if (verified != SCRIPT_HOSTING_BIT) std::printf("  %s hosting sites: %s\n", key, why);
    CHECK(verified == SCRIPT_HOSTING_BIT);
    const std::vector<uint8_t> original(data.begin() + build->code_base, data.begin() + build->code_base + build->code_size);
    CHECK(script_sites_apply(data.data(), data.size(), build, SCRIPT_HOSTING_BIT) == SCRIPT_HOSTING_BIT);
    const uint8_t* loaded = data.data() + build->code_base;
    CHECK(LoaderCalls(loaded, build->code_size) == LoaderCalls(original.data(), original.size()));
    CHECK(script_traps_deferred() == 0);
    // Every trap replaces a setf (0x14) and is a site of its own: the 1.00 block has no squad message (3 restore sites and
    // 5 changes), 1.06 and KR have both (11).
    size_t trapped = 0;
    std::vector<uint32_t> offsets;
    for (uint32_t at = 0; at < build->code_size; ++at) {
      if (loaded[at] == original[at]) continue;
      CHECK(loaded[at] == SCRIPT_TRAP_OPCODE && original[at] == 0x14);
      offsets.push_back(at);
      ++trapped;
    }
    CHECK(trapped == (std::strcmp(key, "CUSA00062-1.00") == 0 ? 8u : 11u));
    // The interpreter's addressing on the real block: each trap resumes the replaced opcode and reads nothing it should not.
    std::array<uint8_t, 0x100> machine{};
    std::array<uint8_t, 0x400> frame{};
    const uint64_t block_address = reinterpret_cast<uint64_t>(data.data());
    std::memcpy(frame.data() + frame.size() - 0x3c8, &block_address, 8);
    GuestRegs regs{};
    regs.rbp = reinterpret_cast<uint64_t>(frame.data() + frame.size());
    regs.r10 = reinterpret_cast<uint64_t>(machine.data());
    for (uint32_t at : offsets) {
      regs.r11 = block_address + build->code_base + at;
      regs.rbx = SCRIPT_TRAP_OPCODE;
      script_trap_handler(&regs);
      CHECK(regs.rbx == 0x14);
    }
    std::printf("  %s: %zu hosting sites verified and trapped\n", key, trapped);
    script_traps_reset();
  }
}

// Mouse aiming: the player's place is read where their script takes the frame's controls, offline and online, whatever the
// cheats are, and only for Player 1 of this computer.
void TestMouseAimPosition() {
  const auto seen = [](bool online, Seat seat, int controller, uint32_t machine_name, unsigned bits, uint32_t site, float* at) {
    StartCheats(kNoClip | kMove, 0, 0, online);
    aln::aim::ForgetPlayers();
    NoClipGame game(false);
    CHECK(script_sites_apply(game.bytecode.data.data(), game.bytecode.data.size(), &game.build, bits) == bits);
    game.seat = seat;
    game.controller = controller;
    game.machine_name = machine_name;
    game.pos = {3.0f, 4.0f, 5.0f};
    game.Sync();
    game.Run(site, 1);
    const bool found = aln::aim::ReadPlayer(at);
    script_traps_reset();
    return found;
  };
  float at[3] = {};
  constexpr unsigned aim = SCRIPT_AIM_BIT;
  for (const unsigned bits : {aim, aim | kNoClip}) {
    CHECK(seen(false, LocalSeat(0), -1, kPlayerHash, bits, kControlsSite, at) && at[0] == 3.0f && at[1] == 4.0f && at[2] == 5.0f);
    for (int slot = 0; slot < 4; ++slot) {
      for (const bool online : {false, true}) {
        for (const int controller : {-1, 0}) CHECK(seen(online, LocalSeat(slot), controller, kPlayerHash, bits, kControlsSite, at) && at[0] == 3.0f);
        for (const int controller : {1, 2, 3}) CHECK(!seen(online, LocalSeat(slot), controller, kPlayerHash, bits, kControlsSite, at));
        CHECK(!seen(online, NonLocalSeat(slot), 0, kPlayerHash, bits, kControlsSite, at));
        CHECK(!seen(online, {I(slot), 0}, 0, kPlayerHash, bits, kControlsSite, at)); // nobody knows whose it is
      }
    }
    CHECK(!seen(false, LocalSeat(0), 0, 0x22222222u, bits, kControlsSite, at)); // not a player
    CHECK(!seen(false, LocalSeat(0), 0, kPlayerHash, bits, kResumeSite, at));   // it moves, without the controls
  }
  StartCheats(kScriptCheats, 0, 0);
}

void TestMouseAimRealSite() {
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    const std::filesystem::path stream = std::filesystem::path(ALN_SOURCE_DIR) / "game" / "prepared" / key / "stream.dat";
    const ExitGameScriptSite* block = exit_game_script_site(key);
    const ScriptBuild* build = script_hook_build(key);
    CHECK(build && script_build_aim(build) == SCRIPT_AIM_BIT);
    if (!block || !build || !std::filesystem::exists(stream)) {
      std::printf("  skipped real bytecode of %s: not prepared\n", key);
      continue;
    }
    std::ifstream in(stream, std::ios::binary);
    in.seekg(std::streamoff(block->block + EXIT_GAME_BLOCK_HEADER));
    std::vector<uint8_t> compressed(block->zsize);
    in.read(reinterpret_cast<char*>(compressed.data()), std::streamsize(compressed.size()));
    std::vector<uint8_t> data(block->dsize);
    uLongf size = block->dsize;
    CHECK(uncompress(data.data(), &size, compressed.data(), uLong(compressed.size())) == Z_OK && size == block->dsize);
    const std::vector<uint8_t> original = data;
    const char* why = "";
    CHECK(script_sites_verify(data.data(), data.size(), build, SCRIPT_AIM_BIT, &why) == SCRIPT_AIM_BIT);
    CHECK(script_sites_apply(data.data(), data.size(), build, SCRIPT_AIM_BIT) == SCRIPT_AIM_BIT);
    // One byte, already in the block the game loads: nothing waits for another trap to run.
    size_t changed = 0;
    for (size_t i = 0; i < data.size(); ++i) changed += data[i] != original[i];
    CHECK(changed == 1 && script_traps_deferred() == 0);
    script_traps_reset();
  }
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  script_resolver_set_verified(1);
  if (argc > 1 && std::strcmp(argv[1], "--aim") == 0) {
    TestMouseAimPosition();
    TestMouseAimRealSite();
    std::printf("mouse aiming position: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
  }
  if (argc > 1 && std::strcmp(argv[1], "--stealth") == 0) {
    TestStealth();
    std::printf("stealth: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
  }
  if (argc > 1 && std::strcmp(argv[1], "--coop") == 0) {
    RunCoop();
    std::printf("local co-op: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
  }
  if (argc > 1 && std::strcmp(argv[1], "--noclip") == 0) {
    RunNoClip();
    std::printf("No Clip: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
  }
  TestBuildTables();
  TestVerify();
  TestApply();
  TestHandlerHealth();
  TestHandlerNativeXp();
  TestHandlerRush();
  TestHandlerOnlineAndUnknown();
  TestResolver();
  TestOwnership();
  TestHandlerMagazine();
  TestHandlerMoveSpeed();
  TestHandlerCooldowns();
  TestCooldownsFrameRateIndependent();
  TestHandlerLevelUp();
  TestHandlerAbilityPoints();
  TestHandlerDamage();
  RunCoop();
  RunNoClip();
  TestMouseAimPosition();
  TestMouseAimRealSite();
  TestTableStub();
  TestRealBytecode();
  TestInvasionSiteTables();
  TestInvasionSiteApply();
  TestInvasionHandler();
  TestInvaderMission();
  TestInvasionObserved();
  TestInvasionLifecycle();
  TestCooperativeRequestAfterFailure();
  TestInvaderRequestLifecycle();
  TestInvasionInvitationSequence();
  TestNativeInvadeMission();
  TestStopScanStoreNotTrapped();
  TestInvaderChoice();
  TestInviteTimeout();
  TestInvasionRefusals();
  TestInvasionFailureNotices();
  TestOnlineMissionListed();
  TestOnlineMissionDataSites();
  TestUnxEventPathStages();
  TestRealInvasionSite();
  TestHostingSiteTables();
  TestHostingUseGameSetting();
  TestHostingVisibilityChoices();
  TestHostingInvasionChoices();
  TestHostingInGameChanges();
  TestHostingSquadOfThePort();
  TestHostingStackGuards();
  TestRealHostingSites();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
