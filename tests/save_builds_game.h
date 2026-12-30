// A save folder as game builds use it: made-up games of 1.00, 1.06 and CUSA04430 that load and save through the port's own save
// library. For one source file of a test program.
#pragma once

#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "runtime.h"
#include "unx/save_heroes.h"

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

extern "C" {
void runtime_thread_note_wait(const char*, uintptr_t) {}
inline int32_t g_errno_slot;
int32_t* runtime_errno(void) { return &g_errno_slot; }
int32_t runtime_guest_errno(int host_errno) { return host_errno; }
uintptr_t runtime_lookup(const RuntimeExport* table, size_t count, const char* nid) {
  for (size_t i = 0; i < count; ++i)
    if (std::string(table[i].name) == nid) return uintptr_t(table[i].function);
  return 0;
}
void runtime_savedata_set_test_hooks(uint64_t (*clock)(void), void (*phase)(const char*));
void runtime_savedata_set_test_flush(int on);
}

namespace save_game {

inline constexpr char kEur100[] = "CUSA00062-1.00", kEur106[] = "CUSA00062-1.06", kKr[] = "CUSA04430-1.00";
inline constexpr uint32_t kSlots = 0x550f0246, kId = 0xecad18b7, kVersion = 0xe8211302, kMode = 0xd0eaf594, kStamp = 0x0802e5c0,
                   kLatest = 0x5f92f416, kInventory = 0xd8d3c623, kXp = 0x34c4d6ab, kGear = 0x11223344, kDlc = 0x55667788,
                   kLevelData = 0x65b8794b, kWorld = 0x372f710f, kMissions = 0x526f0512, kDone = 0xcbfe7a8f, kLevels = 0x597eacb1,
                   kAbove = 0xfa951185, kX = 0xb89b1202, kY = 0x13c4ce57, kSeed = 0x989d23c2;
inline constexpr uint32_t kInternal = 0x809F000B;

fs::path g_root;
int g_profiles = 0;
uint32_t g_clock = 1;

// ---- the save as the game writes it ----
void Add32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
void Add16(Bytes& b, uint16_t v) { b.push_back(uint8_t(v)), b.push_back(uint8_t(v >> 8)); }
void AddNumber(Bytes& b, uint32_t key, uint32_t v) { Add32(b, key), b.push_back(0x03), Add32(b, v); }
void AddText(Bytes& b, uint32_t key, const std::string& s) {
  Add32(b, key), b.push_back(0x0e), Add32(b, uint32_t(s.size())), b.insert(b.end(), s.begin(), s.end());
}

struct Mission {
  uint32_t id = 1, seed = 0;  // seed 0: a mission made anew each time, saved without its place
  bool done = false;
  std::string levels;  // one digit each; empty: not in the save
};

struct Hero {
  std::string id, mode = "normal", gear = "rifle";
  uint32_t version = 47, xp = 0, above = 0;  // above: the level past the 30th
  bool dlc = false;
  uint32_t world = 1;
  std::vector<Mission> missions;
};

Bytes MissionOf(const Mission& m) {
  Bytes b{0x12};
  Add16(b, uint16_t(2 + (m.seed ? 3 : 0) + (m.levels.empty() ? 0 : 1)));
  AddNumber(b, kId, m.id);
  if (!m.levels.empty()) {
    Add32(b, kLevels), b.push_back(0x10), Add16(b, uint16_t(m.levels.size()));
    for (const char level : m.levels) b.push_back(0x02), b.push_back(level == '1');
  }
  if (m.seed) AddNumber(b, kX, m.seed % 7), AddNumber(b, kY, m.seed % 5), AddNumber(b, kSeed, m.seed);
  Add32(b, kDone), b.push_back(m.done ? 0x02 : 0x01);
  if (m.done) b.push_back(1);
  return b;
}

Bytes SlotOf(const Hero& h) {
  Bytes b{0x12};
  Add16(b, uint16_t((h.dlc ? 6 : 5) + (h.missions.empty() ? 0 : 2)));
  AddText(b, kId, h.id), AddText(b, kMode, h.mode), AddNumber(b, kVersion, h.version), AddNumber(b, kStamp, ++g_clock);
  Add32(b, kInventory), b.push_back(0x12), Add16(b, 3), AddNumber(b, kXp, h.xp), AddNumber(b, kAbove, h.above), AddText(b, kGear, h.gear);
  if (h.dlc) AddText(b, kDlc, "set of an add-on");
  if (!h.missions.empty()) {
    Add32(b, kLevelData), b.push_back(0x12), Add16(b, 1), AddNumber(b, kWorld, h.world);
    Add32(b, kMissions), b.push_back(0x10), Add16(b, uint16_t(h.missions.size()));
    for (const Mission& m : h.missions) {
      const Bytes mission = MissionOf(m);
      b.insert(b.end(), mission.begin(), mission.end());
    }
  }
  return b;
}

Bytes FileOf(const std::vector<Bytes>& slots, uint32_t latest, uint32_t root_extra, size_t size = 1u << 16) {
  Bytes payload{0x12};
  Add16(payload, 3);
  AddNumber(payload, kLatest, latest);
  Add32(payload, kSlots), payload.push_back(0x10), Add16(payload, uint16_t(slots.size()));
  for (const Bytes& s : slots) payload.insert(payload.end(), s.begin(), s.end());
  AddNumber(payload, 0x0badcafe, root_extra);
  Bytes file{'A', 'Y', 'E', '!'};
  Add32(file, 0), Add32(file, 0x14), Add32(file, uint32_t(payload.size() + 1)), Add32(file, 0x401);
  file.push_back(0x01);
  file.insert(file.end(), payload.begin(), payload.end());
  const uint32_t crc = uint32_t(crc32(0, file.data() + 8, uInt(file.size() - 8)));
  for (int i = 0; i < 4; ++i) file[size_t(4 + i)] = uint8_t(crc >> (8 * i));
  if (file.size() < size) file.resize(size);
  return file;
}

uint32_t Get32(const Bytes& b, size_t at) { return b[at] | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24; }

// The game's own reading: a wrong checksum is a corrupt save. Only the layout FileOf writes.
struct Disk {
  std::vector<Bytes> slots;
  std::vector<std::optional<Hero>> heroes;
  uint32_t latest = 0, extra = 0;
};
std::optional<Disk> ReadFile(const Bytes& f) {
  if (f.size() < 22 || f[0] != 'A') return std::nullopt;
  const size_t end = 20 + size_t(Get32(f, 12));
  if (end > f.size() || uint32_t(crc32(0, f.data() + 8, uInt(end - 8))) != Get32(f, 4)) return std::nullopt;
  Disk d;
  size_t at = 24 + 4;
  d.latest = Get32(f, at + 1), at += 5 + 4 + 1;
  const int count = f[at] | f[at + 1] << 8;
  at += 2;
  const auto text = [&](size_t& p) {
    const uint32_t n = Get32(f, p + 5);
    std::string s(f.begin() + long(p + 9), f.begin() + long(p + 9 + n));
    p += 9 + n;
    return s;
  };
  const auto number = [&](size_t& p) { return p += 9, Get32(f, p - 4); };
  for (int i = 0; i < count; ++i) {
    const size_t from = at;
    if (f[at] == 0x01) {
      ++at, d.heroes.emplace_back();
    } else {
      Hero h;
      const int entries = f[at + 1];
      h.dlc = entries % 2 == 0, at += 3;
      h.id = text(at), h.mode = text(at), h.version = number(at), number(at);
      at += 4 + 3, h.xp = number(at), h.above = number(at), h.gear = text(at);
      if (h.dlc) text(at);
      if (entries > 6) {
        at += 4 + 3, h.world = number(at), at += 5;
        const int missions = f[at] | f[at + 1] << 8;
        at += 2;
        for (int n = 0; n < missions; ++n) {
          Mission m;
          const int fields = f[at + 1];
          at += 3;
          for (int k = 0; k < fields; ++k) {
            const uint32_t key = Get32(f, at);
            if (key == kLevels) {
              m.levels.clear();
              const int levels = f[at + 5];
              for (int l = 0; l < levels; ++l) m.levels += f[at + 8 + size_t(l) * 2] ? '1' : '0';
              at += 7 + size_t(levels) * 2;
            } else if (key == kDone) {
              m.done = f[at + 4] == 0x02, at += m.done ? 6 : 5;
            } else {
              const uint32_t value = number(at);
              if (key == kId) m.id = value;
              if (key == kSeed) m.seed = value;
            }
          }
          h.missions.push_back(m);
        }
      }
      d.heroes.push_back(h);
    }
    d.slots.emplace_back(f.begin() + long(from), f.begin() + long(at));
  }
  d.extra = number(at);
  return at == end ? std::optional<Disk>(d) : std::nullopt;
}

Bytes Contents(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
void Put(const fs::path& p, const Bytes& b) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}

// ---- the save library as the game calls it ----
struct Mount2 { int32_t user, pad; const char* dir; uint64_t blocks; uint32_t mode; uint8_t reserved[32]; int32_t pad2; };
struct MountResult { char point[16]; uint64_t required; uint32_t unused, status; uint8_t reserved[28]; int32_t pad; };
using MountFn = int32_t(ABI*)(const Mount2*, MountResult*);
using UmountFn = int32_t(ABI*)(const char*);
MountFn g_mount;
UmountFn g_umount;
inline constexpr uint32_t kRead = 1, kWrite = 2 | 32;

struct Profile {
  fs::path user, dir;
  explicit Profile(const char* title = "CUSA00062") {
    user = g_root / ("p" + std::to_string(++g_profiles));
    Use(user, title);
  }
  Profile(const fs::path& existing, const char* title) { Use(existing, title); }
  void Use(const fs::path& at, const char* title) {
    user = at;
    fs::create_directories(user);
    runtime_file_configure("app0", user.string().c_str());
    runtime_savedata_configure(title);
    dir = user / "savedata" / "1" / title / "savedata";
  }
  fs::path file() const { return dir / "savedata.dat"; }
};

int32_t Mount(uint32_t mode, MountResult& r) {
  char name[32] = "savedata";
  Mount2 m{1, 0, name, 64, mode, {}, 0};
  return g_mount(&m, &r);
}

// A game build on a profile. `bridged` off: version 0.3.0 of the port, which gives every build the file as it is.
struct Game {
  Profile& p;
  std::string build;
  uint32_t reads;
  Disk seen;
  std::string problem;
  bool knows_levels;  // version 0.3.0 plays the three original levels in the older builds and saves none

  Game(Profile& profile, const char* which, bool bridged = true) : p(profile), build(which), reads(build == kEur106 ? 51 : 47), knows_levels(bridged || build == kEur106) {
    runtime_savedata_set_build(which);
    runtime_save_builds_configure(bridged ? which : nullptr);
    Load();
  }
  void Load() {
    MountResult r{};
    seen = Disk{};
    const int32_t failed = Mount(kRead, r);
    if (!failed) {
      char host[1100];
      runtime_file_translate((std::string(r.point) + "/savedata.dat").c_str(), host, sizeof(host));
      if (auto d = ReadFile(Contents(host))) seen = *d;
      else if (fs::exists(host)) problem = "corrupt";
      g_umount(r.point);
    }
    if (seen.slots.size() < 10) seen.slots.resize(10, Bytes{0x01}), seen.heroes.resize(10);
  }
  bool Playable(size_t i) const { return seen.heroes[i] && seen.heroes[i]->version <= reads && seen.heroes[i]->version >= 47; }
  int Find(const std::string& id) const {
    for (size_t i = 0; i < seen.heroes.size(); ++i)
      if (Playable(i) && seen.heroes[i]->id == id) return int(i);
    return -1;
  }
  int Count() const {
    int n = 0;
    for (size_t i = 0; i < seen.heroes.size(); ++i) n += Playable(i);
    return n;
  }
  uint32_t Xp(const std::string& id) const { const int i = Find(id); return i < 0 ? 0 : seen.heroes[size_t(i)]->xp; }

  // As the game does: read the container again, set one slot, write everything.
  int32_t Store(int slot, const std::optional<Hero>& hero) {
    MountResult r{};
    if (const int32_t e = Mount(kWrite, r)) return e;
    char host[1100];
    runtime_file_translate((std::string(r.point) + "/savedata.dat").c_str(), host, sizeof(host));
    seen.slots[size_t(slot)] = hero ? SlotOf(*hero) : Bytes{0x01};
    seen.heroes[size_t(slot)] = hero;
    if (hero) seen.latest = uint32_t(slot);
    Put(host, FileOf(seen.slots, seen.latest, seen.extra));
    if (before_commit) before_commit();
    return g_umount(r.point);
  }
  std::function<void()> before_commit;

  int32_t Play(const std::string& id, uint32_t xp, const std::string& gear = "", bool dlc = false) {
    int slot = Find(id);
    Hero h;
    if (slot >= 0) h = *seen.heroes[size_t(slot)];
    else for (slot = 0; slot < 10 && Playable(size_t(slot)); ++slot) {}
    if (slot == 10) return -1;
    h.id = id, h.xp += xp, h.version = reads, h.dlc |= dlc;
    if (!gear.empty()) h.gear = gear;
    return Store(slot, Written(h));
  }
  Hero Written(Hero h) const {
    for (Mission& m : h.missions) {
      if (!knows_levels) m.levels.clear();
      else if (m.levels.empty()) m.levels = m.id == 1601 ? "00" : "000000";
    }
    return h;
  }
  int32_t Win(const std::string& id, uint32_t mission, size_t level) {
    const int slot = Find(id);
    if (slot < 0) return -1;
    Hero h = Written(*seen.heroes[size_t(slot)]);
    h.xp += 10, h.version = reads;
    for (Mission& m : h.missions)
      if (m.id == mission && (m.done = true, knows_levels)) m.levels.at(level) = '1';
    return Store(slot, h);
  }
  int32_t Begin(const std::string& id, uint32_t seed = 77, int slot = -1) {
    Hero h;
    h.id = id, h.xp = 100, h.version = reads, h.missions = {{1, seed, false, ""}, {2, seed + 1, false, ""}, {1601, 0, false, ""}};
    for (int i = 0; slot < 0 && i < 10; ++i)
      if (!Playable(size_t(i))) slot = i;
    return Store(slot, Written(h));
  }
  std::string Levels(const std::string& id) const {
    const int slot = Find(id);
    if (slot < 0) return "no character";
    std::string all;
    for (const Mission& m : seen.heroes[size_t(slot)]->missions) all += (all.empty() ? "" : " ") + (!m.levels.empty() ? m.levels : m.id == 1601 ? "00" : "000000");
    return all;
  }
  int32_t Delete(const std::string& id) { return Store(Find(id), std::nullopt); }
};

std::string Tell(const std::string& what, long long seen) { return what + " " + std::to_string(seen); }

#define EXPECT(condition, text) do { if (!(condition)) return std::string(text); } while (0)

}  // namespace save_game
