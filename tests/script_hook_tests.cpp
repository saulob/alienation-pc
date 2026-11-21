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

#include "aln_cheats.h"
#include "exit_game_script.h"
#include "guest_hook.h"
#include "runtime_cheats.h"
#include "script_hook.h"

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
constexpr uint32_t kTag = 0x39f744e4u, kFrom = 0xba6db29cu, kMinHitpoints = 0xfae020e2u, kAlienHash = 0xa1e40001u;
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
                         "min_hitpoints"};
  const uint32_t hashes[] = {0x11111111u, kPlayerHash, 0x101u,  0x102u,          0x103u,
                             0x104u,      0x105u,      kStateMachine, kHealthComponent, kHitpoints,
                             kRushTimer,  kName,       kCurrentCharges, kOwner, kCharges, kCurrentAmmo,
                             kAbilityState, kChargePhase, kBulletsPerCharge, kReplenishRate, kReloadPhase,
                             kLocalPlayer, kPlayerIdx, kArmor, kUpgradeLevel, kActivePoints, kPassivePoints,
                             kPlayerData, kStats, kCumulativeXp, kChargingHash, kMoney, kPocketMultiplier, kPocketMax, kPocketIsMax,
                             kUsePocket, kTag, kFrom,
                             kMinHitpoints};
  constexpr size_t kNames = std::size(names);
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
    build = {"TEST", 0, 0, 0, f.code_base, f.code_size, 1, rows.data(), rows.size(), 0, 0, 0, 0};
  }
};

void TestBuildTables() {
  for (const char* key : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) {
    const ScriptBuild* build = script_hook_build(key);
    CHECK(build != nullptr);
    if (!build) continue;
    CHECK(script_build_cheats(build) == kScriptCheats);
    CHECK(aln::cheats::SupportedCheats(key) == kScriptCheats);
    size_t health = 0, rush = 0, magazine = 0, move = 0, grenade = 0, ability = 0, tick = 0, level = 0,
           points = 0, menu_points = 0, damage = 0;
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
      CHECK(site.offset < build->code_size);
      CHECK(std::strlen(site.window) / 2 > site.before);
      for (size_t j = 0; j < i; ++j) CHECK(build->sites[j].offset != site.offset);
    }
    CHECK(health == 4 && rush == 4 && magazine == 4 && move == 1 && grenade == 1 && ability == 1 &&
          tick == 1 && level == 1 && points == 1 && menu_points == 1 &&
          damage == 27);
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
    CHECK(AsFloat(vm.stack[2]) == 0.25f);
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
    while (AsFloat(status.Field(kChargePhase)) < 1.0f && steps < 100) {
      vm.Push({I(0), status.Value()});
      CHECK(vm.Run(kAbilitySite) == 0x14);
      ++steps;
    }
    CHECK(status.Field(kChargePhase) == F(1.0f) && steps >= 29 && steps <= 31);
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

// The prepared builds' own bytecode, when game\prepared holds them: every site verifies, and the traps go in.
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
    const unsigned verified = script_sites_verify(data.data(), data.size(), build, kScriptCheats, &why);
    if (verified != kScriptCheats) std::printf("  %s: %s\n", key, why);
    CHECK(verified == kScriptCheats);
    CHECK(script_sites_apply(data.data(), data.size(), build, verified) == kScriptCheats);
    for (size_t i = 0; i < build->site_count; ++i) CHECK(data[build->code_base + build->sites[i].offset] == SCRIPT_TRAP_OPCODE);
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
      regs.r11 += 1;
      script_trap_handler(&regs);
      CHECK(regs.rbx == SCRIPT_TRAP_OPCODE);
    }
    std::printf("  %s: %zu script sites verified and trapped\n", key, build->site_count);
    script_traps_reset();
  }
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

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  script_resolver_set_verified(1);
  if (argc > 1 && std::strcmp(argv[1], "--coop") == 0) {
    RunCoop();
    std::printf("local co-op: %d checks, %d failures\n", g_checks, g_failures);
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
  TestHandlerLevelUp();
  TestHandlerAbilityPoints();
  TestHandlerDamage();
  RunCoop();
  TestTableStub();
  TestRealBytecode();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
