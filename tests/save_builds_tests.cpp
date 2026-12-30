// One save folder shared by game builds that cannot read each other's characters: made-up games of 1.00, 1.06 and CUSA04430
// load and save through the real save library, bridge and integrity reading, in a temporary folder. With counter-proofs.
#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "mutant_switch.h"
#include "save_builds_game.h"
#include "unx/whole_file.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace {

using namespace save_game;

// ---- the two builds of one folder ----
std::string OldThenNew() {
  Profile p;
  { Game g(p, kEur100); EXPECT(!g.Play("anna", 100) && !g.Play("ben", 50), "1.00 cannot save"); }
  EXPECT(!fs::exists(p.dir / aln::unx::kHeroesFile), "a file is made for 1.00 alone");
  Game g(p, kEur106);
  EXPECT(g.Xp("anna") == 100 && g.Xp("ben") == 50, "1.06 does not get the characters of 1.00");
  EXPECT(!g.Play("anna", 900, "laser", true), "1.06 cannot save");
  Game again(p, kEur106);
  EXPECT(again.Xp("anna") == 1000 && again.Xp("ben") == 50 && again.seen.heroes[0]->dlc, "1.06 lost its own save");
  return "";
}

std::string NewThenOld() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000, "laser", true); }
  const Bytes rest = Contents(p.file());
  Game g(p, kEur100);
  EXPECT(g.Count() == 0, Tell("characters 1.00 shows:", g.Count()));
  EXPECT(Contents(p.file()) == rest, "loading in 1.00 changed the save");
  EXPECT(!g.Play("carl", 10), "1.00 cannot make a character");
  EXPECT(Game(p, kEur106, false).Xp("anna") == 9000, "an older version of the port does not find the character of 1.06");
  Game back(p, kEur106);
  EXPECT(back.Xp("anna") == 9000, Tell("back in 1.06 the character has", back.Xp("anna")));
  EXPECT(back.seen.heroes[size_t(back.Find("anna"))]->gear == "laser" && back.seen.heroes[size_t(back.Find("anna"))]->dlc, "equipment is lost");
  EXPECT(back.Xp("carl") == 10, "the character made in 1.00 is not there");
  EXPECT(back.Count() == 2, Tell("characters:", back.Count()));
  return "";
}

std::string ThereAndBack() {
  Profile p;
  { Game g(p, kEur100); g.Play("anna", 100); }
  { Game g(p, kEur106); g.Play("anna", 5000, "laser"); }
  {
    Game g(p, kEur100);
    EXPECT(g.Xp("anna") == 100, Tell("in 1.00 the character has", g.Xp("anna")));
    g.Play("anna", 20);
  }
  Game g(p, kEur106);
  EXPECT(g.Xp("anna") == 5100, Tell("in 1.06 the character has", g.Xp("anna")));
  EXPECT(g.Count() == 1, Tell("characters:", g.Count()));
  Game old(p, kEur100);
  EXPECT(old.Xp("anna") == 120, Tell("later in 1.00 the character has", old.Xp("anna")));
  return "";
}

std::string OldProgressGoesOn() {
  Profile p;
  { Game g(p, kEur100); g.Play("anna", 100); }
  { Game g(p, kEur106); g.Play("anna", 0); }
  { Game g(p, kEur100); g.Play("anna", 400); }
  EXPECT(Game(p, kEur106).Xp("anna") == 500, "progress of 1.00 does not reach 1.06");
  { Game g(p, kEur106); g.Play("anna", 0), g.Play("anna", 0, "upgraded rifle"); }
  { Game g(p, kEur100); g.Play("anna", 1); }
  Game g(p, kEur106);
  EXPECT(g.seen.heroes[0]->gear == "upgraded rifle", "what was spent in 1.06 is lost");
  return "";
}

std::string HundredRounds() {
  Profile p;
  uint32_t older = 0, newer = 0;
  { Game g(p, kEur100); g.Play("anna", 1), older = newer = 1; }
  { Game g(p, kEur106); g.Play("anna", 1), ++newer; }
  { Game g(p, kEur106); g.Play("dora", 7); }
  for (int i = 0; i < 100; ++i) {
    const bool now_old = i % 2 == 0;
    Game g(p, now_old ? kEur100 : kEur106);
    EXPECT(g.Xp("anna") == (now_old ? older : newer), Tell("round", i) + Tell(": the character has", g.Xp("anna")));
    EXPECT(g.Xp("dora") == (now_old ? 0u : 7u) && g.Count() == (now_old ? 1 : 2), Tell("round", i) + Tell(": characters", g.Count()));
    g.Play("anna", uint32_t(i + 1));
    (now_old ? older : newer) += uint32_t(i + 1);
  }
  size_t kept = 0;
  for (const auto& e : fs::directory_iterator(p.dir.parent_path())) kept += e.path().filename() != "savedata";
  EXPECT(kept <= 6, Tell("files beside the save:", (long long)kept));
  return "";
}

std::string SecondBuildAlone() {
  Profile p("CUSA04430");
  for (int i = 0; i < 5; ++i) { Game g(p, kKr); EXPECT(!g.Play("kim", 10), "it cannot save"); }
  Game g(p, kKr);
  EXPECT(g.Xp("kim") == 50 && !fs::exists(p.dir / aln::unx::kHeroesFile), "CUSA04430 is not left alone");
  return "";
}

std::string FullSave() {
  Profile p;
  { Game g(p, kEur106); for (int i = 0; i < 10; ++i) g.Play("new" + std::to_string(i), uint32_t(1000 + i)); }
  { Game g(p, kEur100); for (int i = 0; i < 10; ++i) EXPECT(!g.Play("old" + std::to_string(i), uint32_t(10 + i)), "1.00 has no room"); }
  {
    Game g(p, kEur106);
    for (int i = 0; i < 10; ++i) EXPECT(g.Xp("new" + std::to_string(i)) == uint32_t(1000 + i), Tell("1.06 lost character", i));
    g.Delete("new3");
  }
  {
    Game g(p, kEur106);
    EXPECT(g.Count() == 10 && g.Find("new3") < 0, "a freed slot is not given to a waiting character");
  }
  Game g(p, kEur100);
  for (int i = 0; i < 10; ++i) EXPECT(g.Xp("old" + std::to_string(i)) == uint32_t(10 + i), Tell("1.00 lost character", i));
  return "";
}

std::string Deletions() {
  Profile p;
  { Game g(p, kEur100); g.Play("anna", 100), g.Play("ben", 5), g.Play("eva", 6); }
  { Game g(p, kEur106); g.Play("anna", 1); g.Delete("ben"); }
  EXPECT(Game(p, kEur106).Find("ben") < 0, "a deleted character is back in 1.06");
  { Game g(p, kEur100); EXPECT(g.Xp("ben") == 5, "a deletion in 1.06 took the state of 1.00"); g.Delete("anna"); g.Delete("eva"); }
  EXPECT(Game(p, kEur100).Find("anna") < 0, "a deleted character is back in 1.00");
  Game g(p, kEur106);
  EXPECT(g.Xp("anna") == 101, "a deletion in 1.00 took the state of 1.06");
  EXPECT(g.Find("ben") < 0, "a deleted character is back in 1.06");
  EXPECT(g.Find("eva") < 0, "a character only 1.00 had is back after its deletion");
  return "";
}

std::string HardcoreDeath() {
  Profile p;
  Hero h;
  h.id = "hardy", h.mode = "hardcore", h.xp = 40;
  { Game g(p, kEur100); g.Store(0, h); }
  { Game g(p, kEur106); g.Play("hardy", 10); g.Delete("hardy"); }
  EXPECT(Game(p, kEur100).Find("hardy") < 0, "a hardcore character lives on in the other build");
  return "";
}

std::string LatestSlot() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 1000); }
  { Game g(p, kEur100); g.Play("carl", 10); g.Play("carl", 10); }
  Game g(p, kEur106);
  const int slot = g.Find("carl");
  EXPECT(slot > 0 && g.Find("anna") == 0, Tell("the character made in 1.00 is in slot", slot));
  EXPECT(int(g.seen.latest) == slot, Tell("Continue points at slot", g.seen.latest));
  return "";
}

std::string OtherDataStays() {
  Profile p;
  std::vector<Bytes> slots(10, Bytes{0x01});
  Hero h;
  h.id = "anna", h.version = 51;
  slots[4] = SlotOf(h);
  slots[7] = Bytes{0x0e, 3, 0, 0, 0, 'a', 'b', 'c'};
  Put(p.file(), FileOf(slots, 4, 0xfeedf00d));
  const Bytes before = Contents(p.file());
  runtime_savedata_set_build(kEur106);
  runtime_save_builds_configure(kEur106);
  MountResult r{};
  EXPECT(!Mount(kWrite, r) && !g_umount(r.point), "it cannot be written");
  EXPECT(Contents(p.file()) == before, "a save 1.06 did not change was changed");
  runtime_save_builds_configure(kEur100);
  EXPECT(!Mount(kWrite, r) && !g_umount(r.point), "it cannot be written");
  EXPECT(Contents(p.file()) == before, "a save 1.00 did not change was changed");
  return "";
}

Bytes Unknown() { return Bytes{0x0e, 3, 0, 0, 0, 'a', 'b', 'c'}; }

// Characters of the other build look for a place in a save with a slot only the game understands.
std::string UnknownSlotStays() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000), g.Play("dora", 7); }
  Disk disk = *ReadFile(Contents(p.file()));
  disk.slots[0] = Unknown(), disk.slots[2] = Unknown();
  Put(p.file(), FileOf(disk.slots, 0, disk.extra));
  runtime_savedata_set_build(kEur106);
  runtime_save_builds_configure(kEur106);
  MountResult r{};
  EXPECT(!Mount(kWrite, r) && !g_umount(r.point), "it cannot be written");
  const Bytes now = Contents(p.file()), unknown = Unknown();
  size_t found = 0;
  for (auto at = now.begin(); (at = std::search(at, now.end(), unknown.begin(), unknown.end())) != now.end(); ++at) ++found;
  EXPECT(found == 2, Tell("slots of the game left:", (long long)found));
  const auto stored = aln::unx::stored_characters(now, Contents(p.dir / aln::unx::kHeroesFile), nullptr);
  EXPECT(stored && stored->size() == 2, "a character without its place is lost");
  return "";
}

// One character too big for the save stays beside it; the others are shown.
std::string BigCharacterAlone() {
  constexpr size_t kGameFile = (1u << 20) + 20;
  Profile p;
  {
    Game g(p, kEur106);
    Hero big;
    big.id = "a-big", big.version = 51, big.xp = 1, big.gear = std::string(kGameFile / 2, 'x');
    g.Store(0, big), g.Play("ben", 5), g.Play("carl", 6);
  }
  {
    Game g(p, kEur100);
    Hero other;
    other.id = "b-big", other.version = 47, other.xp = 2, other.gear = std::string(kGameFile / 2, 'y');
    g.Store(0, other), g.Play("nick", 8);
  }
  const Bytes save = Contents(p.file());
  EXPECT(save.size() <= kGameFile, "the save is bigger than the game's own limit");
  const Game g(p, kEur106);
  EXPECT(g.Xp("ben") == 5 && g.Xp("carl") == 6 && g.Xp("nick") == 8, Tell("a character that does not fit hides others; characters:", g.Count()));
  EXPECT(Game(p, kEur100).Xp("b-big") == 2, "the character that does not fit is lost");
  return "";
}

Bytes Sealed(Bytes b) {
  if (b.size() <= 12) return b;
  const uint32_t crc = uint32_t(crc32(0, b.data() + 12, uInt(b.size() - 12)));
  for (int i = 0; i < 4; ++i) b[size_t(8 + i)] = uint8_t(crc >> (8 * i));
  return b;
}

// Every length, more data than there should be, and numbers that cannot be, all with the right checksum.
std::string MalformedCharacters() {
  Profile p;
  { Game g(p, kEur100); g.Begin("carl"), g.Win("carl", 1, 2); }
  { Game g(p, kEur106); g.Play("anna", 9000); }
  const Bytes save = Contents(p.file()), good = Contents(p.dir / aln::unx::kHeroesFile);
  const auto usable = aln::unx::settle_heroes(save, good, 51, 51);
  EXPECT(usable.error == aln::unx::HeroesError::None && !usable.heroes_damaged, "the file itself is refused");
  const auto shows_anna = [](const Bytes& file) {
    const auto disk = ReadFile(file);
    return disk && std::any_of(disk->heroes.begin(), disk->heroes.end(), [](const auto& h) { return h && h->id == "anna" && h->xp == 9000; });
  };
  for (size_t length = 1; length < good.size(); ++length) {
    const auto made = aln::unx::settle_heroes(save, Sealed(Bytes(good.begin(), good.begin() + long(length))), 51, 51);
    EXPECT(made.heroes_damaged && shows_anna(made.save), Tell("a file cut was used, at byte", (long long)length));
  }
  Bytes more = good;
  more.push_back(0);
  EXPECT(aln::unx::settle_heroes(save, Sealed(more), 51, 51).heroes_damaged, "a file with extra data was used");
  const auto has_anna = [](const std::vector<aln::unx::SaveCharacter>& all) {
    return std::any_of(all.begin(), all.end(), [](const auto& c) { return c.id == "anna"; });
  };
  for (const uint32_t value : {1u, 0x7fffffffu, 0xffffffffu})
    for (size_t at = 16; at + 4 <= good.size(); ++at) {
      Bytes bad = good;
      for (int i = 0; i < 4; ++i) bad[at + size_t(i)] = uint8_t(value >> (8 * i));
      const auto made = aln::unx::settle_heroes(save, Sealed(bad), 51, at % 2 ? 51 : 47);
      const auto characters = aln::unx::parse_save(made.save.data(), made.save.size());
      EXPECT(characters.has_value(), Tell("the save is not whole after a wrong number at byte", (long long)at));
      EXPECT(!made.heroes_damaged || at % 2 == 0 || has_anna(*characters), Tell("the character is lost after a wrong number at byte", (long long)at));
    }
  const auto disk = ReadFile(save);
  EXPECT(disk.has_value(), "the save is damaged");
  int places = 0;
  for (const Bytes& slot : disk->slots) {
    const auto found = std::search(good.begin(), good.end(), slot.begin(), slot.end());
    if (slot.size() < 8 || found == good.end()) continue;
    ++places;
    for (const uint32_t place : {65536u, 0x80f0f0f0u}) {
      Bytes bad = good;
      for (int i = 0; i < 4; ++i) bad[size_t(found - good.begin()) - 8 + size_t(i)] = uint8_t(place >> (8 * i));
      EXPECT(aln::unx::settle_heroes(save, Sealed(bad), 51, 51).heroes_damaged, Tell("a character has the place", place));
    }
  }
  EXPECT(places > 0, "no character was found in the file");
  const Bytes levels{0x10, 6, 0, 2, 0, 2, 0, 2, 1};
  const auto kept = std::find_end(good.begin(), good.end(), levels.begin(), levels.end());
  EXPECT(kept != good.end(), "no levels were found in the file");
  Bytes bad = good;
  bad[size_t(kept - good.begin()) + 1] = 7;
  EXPECT(aln::unx::settle_heroes(save, Sealed(bad), 51, 51).heroes_damaged, "levels of the wrong length were used");
  return "";
}

// The first eight bytes and the checksum are right, the place of a character is not a place.
std::string ImpossiblePlaces() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  const Bytes save = Contents(p.file()), good = Contents(p.dir / aln::unx::kHeroesFile);
  int refused = 0;
  for (size_t at = 20; at + 4 <= good.size(); ++at) {
    if (Get32(good, at) != 0) continue;
    Bytes bad = good;
    for (int i = 0; i < 4; ++i) bad[at + size_t(i)] = i == 3 ? 0x80 : 0xf0;
    const uint32_t crc = uint32_t(crc32(0, bad.data() + 12, uInt(bad.size() - 12)));
    for (int i = 0; i < 4; ++i) bad[size_t(8 + i)] = uint8_t(crc >> (8 * i));
    const auto made = aln::unx::settle_heroes(save, bad, 51, 51);
    EXPECT(made.save == save, Tell("the save was changed by a wrong value at", (long long)at));
    refused += made.heroes_damaged;
  }
  EXPECT(refused > 0, "no wrong place was refused");
  return "";
}

// ---- other versions of the port ----
std::string OlderPortWritesOver() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000), g.Play("dora", 7); }
  { Game g(p, kEur100, false); EXPECT(g.Count() == 0, "the older port shows 1.06's"); g.Play("nick", 3); }
  Game g(p, kEur106);
  EXPECT(g.Xp("anna") == 9000, "a character written over by an older version of the port is lost");
  EXPECT(g.Xp("nick") == 3 && g.Xp("dora") == 7 && g.Count() == 3, Tell("characters:", g.Count()));
  EXPECT(!g.Play("dora", 0), "1.06 cannot save");
  { Game old(p, kEur106, false); EXPECT(old.Count() == 3, "an older version of the port does not see them"); old.Play("anna", 1); }
  EXPECT(Game(p, kEur106).Xp("anna") == 9001, "progress made in an older version of the port is lost");
  return "";
}

std::string EarlierSavesOpen() {
  Profile p;
  { Game g(p, kEur100, false); g.Play("anna", 10); }
  { Game g(p, kEur106, false); g.Play("anna", 10), g.Play("dora", 5); }
  const Bytes before = Contents(p.file());
  Game old(p, kEur100);
  EXPECT(old.Count() == 0 && Contents(p.file()) == before, "opening it changed it");
  EXPECT(!old.Play("carl", 1), "1.00 cannot save");
  Game g(p, kEur106);
  EXPECT(g.Xp("anna") == 20 && g.Xp("dora") == 5 && g.Xp("carl") == 1, "characters of an earlier version of the port are lost");
  return "";
}

std::string NewerPort() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 1); }
  Bytes later = Contents(p.dir / aln::unx::kHeroesFile);
  later[12] = 9;
  const uint32_t crc = uint32_t(crc32(0, later.data() + 12, uInt(later.size() - 12)));
  for (int i = 0; i < 4; ++i) later[size_t(8 + i)] = uint8_t(crc >> (8 * i));
  Put(p.dir / aln::unx::kHeroesFile, later);
  Game g(p, kEur100);
  EXPECT(uint32_t(g.Play("carl", 1)) == kInternal, "a file of a newer port did not stop the write");
  EXPECT(Contents(p.dir / aln::unx::kHeroesFile) == later, "the file of a newer port was changed");
  return "";
}

// ---- damage and failures ----
std::string DamagedSave() {
  for (const bool cut : {false, true}) {
    Profile p;
    { Game g(p, kEur106); g.Play("anna", 9000); }
    { Game g(p, kEur100); g.Play("carl", 10); }
    Bytes bad = Contents(p.file());
    if (cut) bad.resize(60);
    else bad[40] ^= 0x55;
    Put(p.file(), bad);
    Game g(p, kEur106);
    EXPECT(g.problem == "corrupt" && g.Count() == 0, "a damaged save was read");
    g.Play("fresh", 1);
    EXPECT(Contents(p.dir.parent_path() / "savedata.not-readable-when-opened.aln-kept" / "savedata.dat") == bad, "no copy of the damaged save is kept");
    Game after(p, kEur106);
    EXPECT(after.Xp("anna") == 9000 && after.Xp("carl") == 10 && after.Xp("fresh") == 1, "the characters did not come back after a damaged save");
  }
  return "";
}

fs::path CopyOfDamage(const Profile& p, int number, const char* reason = ".not-readable-when-opened") {
  return p.dir.string() + reason + (number > 1 ? "-" + std::to_string(number) : "") + ".aln-kept";
}
int CopiesBeside(const Profile& p) {
  int copies = 0;
  for (const auto& e : fs::directory_iterator(p.dir.parent_path())) copies += e.path().filename().string().find("not-readable") != std::string::npos;
  return copies;
}

// Ten different damages. An empty folder of the first copy's name and one the player put a file in are nobody's to count or remove.
std::string DamagedAgain() {
  Profile p;
  fs::create_directories(CopyOfDamage(p, 1));
  { Game g(p, kEur106); g.Play("anna", 9000); }
  Bytes bad;
  for (int time = 2; time <= 11; ++time) {
    bad = Contents(p.file());
    bad[size_t(40 + time)] ^= 0x55;
    Put(p.file(), bad);
    if (time == 5) Put(CopyOfDamage(p, 4) / "my notes.txt", Bytes{'x'});
    { Game g(p, kEur106); EXPECT(g.problem == "corrupt", "a damaged save was read"); EXPECT(!g.Play("fresh", 1), Tell("the game cannot save after damage", time)); }
    EXPECT(Contents(CopyOfDamage(p, time) / "savedata.dat") == bad, Tell("no copy is kept of damage", time));
    EXPECT(Game(p, kEur106).Xp("anna") == 9000, "the character did not come back");
  }
  EXPECT(fs::exists(CopyOfDamage(p, 4) / "my notes.txt") && fs::exists(CopyOfDamage(p, 1)), "a folder of the player is gone");
  EXPECT(fs::exists(CopyOfDamage(p, 2)), "the first copy is gone");
  EXPECT(fs::exists(CopyOfDamage(p, 9)) && fs::exists(CopyOfDamage(p, 10)), "a late copy is gone");
  EXPECT(CopiesBeside(p) == 6, Tell("copies kept:", CopiesBeside(p)));
  Put(p.file(), bad);
  EXPECT(!Game(p, kEur106).Play("fresh", 1) && !fs::exists(CopyOfDamage(p, 12)), "the same damage is kept twice");
  return "";
}

struct FailingStep {
  FailingStep(const char* step, const std::string& in_path) {
    aln::unx::g_file_step = [=](const char* now, const fs::path& file) { return std::string(now) != step || file.string().find(in_path) == std::string::npos; };
  }
  ~FailingStep() { aln::unx::g_file_step = nullptr; }
};

std::string DamagedWithoutRoom() {
  for (const char* step : {"write", "replace"})
    for (const bool beside : {false, true}) {
      Profile p;
      { Game g(p, kEur100); g.Play("carl", 10); }
      { Game g(p, kEur106); g.Play("anna", 9000); }
      const fs::path file = beside ? p.dir / aln::unx::kHeroesFile : p.file(), other = beside ? p.file() : p.dir / aln::unx::kHeroesFile;
      const fs::path kept = CopyOfDamage(p, 1, beside ? ".characters-not-readable" : ".not-readable-when-opened");
      const Bytes untouched = Contents(other);
      Bytes bad = Contents(file);
      bad[beside ? bad.size() / 2 : 40] ^= 0x55;
      Put(file, bad);
      uint32_t error = 0;
      {
        const FailingStep full(step, ".aln-kept");
        error = uint32_t(Game(p, kEur106).Play("late", 1));
      }
      EXPECT(error == kInternal && Contents(file) == bad && Contents(other) == untouched, "a damaged file was replaced without a copy of it");
      EXPECT(!fs::exists(kept) && !fs::exists(kept.string() + ".aln-tmp"), "half a copy is left");
      Put(kept.string() + ".aln-tmp/savedata.dat", Bytes{'h', 'a', 'l', 'f'});
      EXPECT(!Game(p, kEur106).Play("late", 1), "it cannot be saved once there is room again");
      EXPECT(Contents(kept / file.filename()) == bad, "no copy is kept once there is room again");
      EXPECT(Game(p, kEur106).Xp("anna") == 9000, "the character is lost");
    }
  return "";
}

// There, but not to be read now: no save may begin as if the file were not there.
std::string FilesThatCannotBeRead() {
  for (const char* name : {aln::unx::kHeroesFile, "savedata.dat"})
    for (const char* build : {kEur106, kEur100}) {
      Profile p;
      { Game g(p, kEur100); g.Play("carl", 10); }
      { Game g(p, kEur106); g.Play("anna", 9000); }
      const Bytes save = Contents(p.file()), beside = Contents(p.dir / aln::unx::kHeroesFile);
      runtime_savedata_set_build(build);
      runtime_save_builds_configure(build);
      MountResult r{};
      uint32_t error = 0;
      {
        const FailingStep busy("read", name);
        error = uint32_t(Mount(kWrite, r));
      }
      if (!error) g_umount(r.point);
      EXPECT(error == kInternal, std::string("the save was opened although this cannot be read: ") + name);
      EXPECT(Contents(p.file()) == save && Contents(p.dir / aln::unx::kHeroesFile) == beside, "a file that cannot be read was replaced");
      EXPECT(CopiesBeside(p) == 0, "a file that cannot be read now counts as damaged");
      const Game g(p, kEur106);
      EXPECT(g.Xp("anna") == 9000 && g.Xp("carl") == 10, "a character is lost");
    }
  return "";
}

std::string FilesInUseOrNoFiles() {
  Profile p;
  { Game g(p, kEur100); g.Play("carl", 10); }
  { Game g(p, kEur106); g.Play("anna", 9000); }
  const fs::path beside = p.dir / aln::unx::kHeroesFile;
  const Bytes save = Contents(p.file()), heroes = Contents(beside);
#ifdef _WIN32
  const HANDLE held = CreateFileW(beside.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  EXPECT(held != INVALID_HANDLE_VALUE, "the test cannot hold the file");
  const bool refused = Game(p, kEur100).Play("carl", 1) != 0;
  CloseHandle(held);
  EXPECT(refused, "a save with a file in use was written");
#else
  fs::permissions(beside, fs::perms::none);
  const bool refused = Game(p, kEur100).Play("carl", 1) != 0;  // the superuser reads it all the same
  if (refused) fs::permissions(beside, fs::perms::owner_read | fs::perms::owner_write);
#endif
  if (refused) EXPECT(Contents(p.file()) == save && Contents(beside) == heroes, "a save with a file in use was changed");
  { const Game g(p, kEur106); EXPECT(g.Xp("anna") == 9000 && g.Xp("carl") >= 10, "a character is lost"); }
  Profile q;
  { Game g(q, kEur106); g.Play("anna", 9000); }
  const Bytes before = Contents(q.file());
  fs::remove(q.dir / aln::unx::kHeroesFile);
  fs::create_directories(q.dir / aln::unx::kHeroesFile / "in the way");
  EXPECT(uint32_t(Game(q, kEur106).Play("anna", 1)) == kInternal && Contents(q.file()) == before, "a folder in the place of the file did not stop the write");
  return "";
}

std::string DamagedBeside() {
  Profile p;
  { Game g(p, kEur100); g.Play("carl", 10); }
  { Game g(p, kEur106); g.Play("anna", 9000); }
  Bytes bad = Contents(p.dir / aln::unx::kHeroesFile);
  bad[bad.size() / 2] ^= 0x20;
  Put(p.dir / aln::unx::kHeroesFile, bad);
  { Game g(p, kEur106); EXPECT(g.Xp("anna") == 9000 && g.Xp("carl") == 10, "a damaged file beside the save hides characters"); g.Play("anna", 1); }
  const auto made = aln::unx::settle_heroes(Contents(p.file()), Contents(p.dir / aln::unx::kHeroesFile), 51, 51);
  EXPECT(made.error == aln::unx::HeroesError::None && !made.heroes_damaged, "the damaged file was not made again");
  const auto trusted = aln::unx::settle_heroes(Contents(p.file()), bad, 51, 51);
  EXPECT(trusted.heroes_damaged, "a damaged file was trusted");
  const fs::path kept = p.dir.parent_path() / "savedata.characters-not-readable.aln-kept";
  EXPECT(Contents(kept / aln::unx::kHeroesFile) == bad, "no copy of the damaged characters is kept");
  return "";
}

std::string FailedWrites() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  const Bytes save = Contents(p.file()), beside = Contents(p.dir / aln::unx::kHeroesFile);
  // A folder in the place of the temporary file: the write fails as on a full disk.
  Game g(p, kEur100);
  const fs::path work = p.dir.string() + ".in-use.aln-work";
  g.before_commit = [&] { fs::create_directories(work / (std::string(aln::unx::kHeroesFile) + ".aln-tmp") / "full"); };
  EXPECT(uint32_t(g.Play("carl", 1)) == kInternal, "a failed write was reported as saved");
  EXPECT(Contents(p.file()) == save && Contents(p.dir / aln::unx::kHeroesFile) == beside, "a failed write changed the save");
  EXPECT(!fs::exists(work), "a failed write left its copy");
  g.before_commit = nullptr;
  g.Load();
  EXPECT(!g.Play("carl", 1), "it cannot be saved once there is room again");
  Game back(p, kEur106);
  EXPECT(back.Xp("anna") == 9000 && back.Xp("carl") == 1, "characters are lost after a failed write");
  return "";
}

std::string ReadOnlyFile() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  fs::permissions(p.file(), fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
  { Game g(p, kEur100); g.Play("carl", 1); }
  const Bytes now = Contents(p.file());
  EXPECT(ReadFile(now).has_value(), "the save is damaged");
  Game g(p, kEur106);
  EXPECT(g.Xp("anna") == 9000, "a read-only file loses the character");
  return "";
}

// The computer stops at every step of a save of 1.00: what is on the disk then opens in both builds.
fs::path g_snapshots, g_watched;
int g_snapshot = 0;
void Snapshot(const char*) {
  if (g_watched.empty()) return;
  std::error_code ec;
  fs::copy(g_watched, g_snapshots / std::to_string(++g_snapshot), fs::copy_options::recursive, ec);
}
std::string StoppedAnywhere() {
  Profile p;
  { Game g(p, kEur100); g.Play("anna", 100); }
  { Game g(p, kEur106); g.Play("anna", 900); }
  Game g(p, kEur100);
  g_snapshots = g_root / ("stops" + std::to_string(++g_profiles)), g_snapshot = 0, g_watched = p.user;
  fs::create_directories(g_snapshots);
  runtime_savedata_set_test_hooks(nullptr, Snapshot);
  g.Play("anna", 11);
  runtime_savedata_set_test_hooks(nullptr, nullptr);
  g_watched.clear();
  EXPECT(g_snapshot >= 6, Tell("stops tried:", g_snapshot));
  for (int i = 1; i <= g_snapshot; ++i) {
    Profile stopped(g_snapshots / std::to_string(i), "CUSA00062");
    const uint32_t older = Game(stopped, kEur100).Xp("anna"), newer = Game(stopped, kEur106).Xp("anna");
    EXPECT(newer == 1000, Tell("after stop", i) + Tell(" 1.06 has", newer));
    EXPECT(older == 100 || older == 111, Tell("after stop", i) + Tell(" 1.00 has", older));
  }
  return "";
}

std::string TwoGamesAtOnce() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  const std::string path = p.dir.string() + ".one-game-at-a-time-writes.aln-lock";
  Game g(p, kEur100);
  std::thread other;
#ifdef _WIN32
  HANDLE held = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
  const auto release = [&] { CloseHandle(held); };
#else
  const int held = open(path.c_str(), O_RDWR | O_CREAT, 0644);
  flock(held, LOCK_EX);
  const auto release = [&] { close(held); };
#endif
  other = std::thread([&] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); release(); });
  const auto start = std::chrono::steady_clock::now();
  const int32_t saved = g.Play("carl", 1);
  const auto waited = std::chrono::steady_clock::now() - start;
  other.join();
  EXPECT(!saved && waited >= std::chrono::milliseconds(250), "a second game wrote while the first one did");
  Game back(p, kEur106);
  EXPECT(back.Xp("anna") == 9000 && back.Xp("carl") == 1, "two games lost a character");
  return "";
}

bool LockIsFree(const Profile& p) {
  const std::string path = p.dir.string() + ".one-game-at-a-time-writes.aln-lock";
#ifdef _WIN32
  HANDLE held = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (held == INVALID_HANDLE_VALUE) return false;
  CloseHandle(held);
  return true;
#else
  const int held = open(path.c_str(), O_RDWR | O_CREAT, 0644);
  const bool free = held >= 0 && flock(held, LOCK_EX | LOCK_NB) == 0;
  if (held >= 0) close(held);
  return free;
#endif
}

// 1.00 reads its view of the save in the folder another game would write in; 1.06 reads the save itself.
std::string ReadingHoldsTheSave() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  runtime_savedata_set_build(kEur100);
  runtime_save_builds_configure(kEur100);
  MountResult r{};
  EXPECT(!Mount(kRead, r), "1.00 cannot read the save");
  EXPECT(!LockIsFree(p), "another game can write in the folder 1.00 reads from");
  EXPECT(!g_umount(r.point) && LockIsFree(p), "the save stays held after it was read");
  runtime_save_builds_configure(kEur106);
  EXPECT(!Mount(kRead, r) && !LockIsFree(p), "another game can replace the save 1.06 reads");
  EXPECT(!g_umount(r.point) && LockIsFree(p), "the save stays held after it was read");
  EXPECT(Game(p, kEur106).Xp("anna") == 9000, "the character is lost");
  return "";
}

// ---- integrity ----
std::vector<aln::unx::SaveCharacter> Opened(const Profile& p) {
  auto c = aln::unx::stored_characters(Contents(p.file()), Contents(p.dir / aln::unx::kHeroesFile), nullptr, aln::unx::g_save_reader);
  return c ? *c : std::vector<aln::unx::SaveCharacter>{};
}
std::vector<aln::unx::SaveCharacter> Stored(const Profile& p) {
  auto c = aln::unx::stored_characters(Contents(p.file()), Contents(p.dir / aln::unx::kHeroesFile), nullptr);
  return c ? *c : std::vector<aln::unx::SaveCharacter>{};
}
std::string FingerprintOf(const Profile& p, const std::string& id) {
  for (const auto& c : Stored(p)) if (c.id == id) return c.fingerprint;
  return "";
}
std::string IntegrityFollows() {
  Profile p;
  { Game g(p, kEur100); g.Play("anna", 100), g.Play("ben", 5); }
  const std::string ben = FingerprintOf(p, "ben");
  { Game g(p, kEur106); g.Play("anna", 900); }
  EXPECT(FingerprintOf(p, "ben") == ben, "a character nobody played looks changed");
  const std::string both = FingerprintOf(p, "anna");
  { Game g(p, kEur100); g.Play("anna", 1); }
  EXPECT(FingerprintOf(p, "anna") != both, "a character played in 1.00 looks unchanged, so a cheat would not mark it");
  EXPECT(FingerprintOf(p, "ben") == ben && Stored(p).size() == 2, "the list of characters is wrong");
  return "";
}

/// The profile's integrity record over changes of build: a cheat's mark, a mark of version 0.3.0 the Worker took back, and a
/// character this computer never saw being made.
std::string MarksStay() {
  Profile p;
  const fs::path record = p.dir.parent_path() / "unx_integrity.json";
  Put(record, Bytes{});
  { std::ofstream(record, std::ios::binary | std::ios::trunc) << R"({"version":1,"characters":{"ben":1}})"; }
  aln::unx::IntegrityStore store(record);
  { Game g(p, kEur100); g.Play("anna", 100), g.Play("ben", 5), g.Play("carl", 7); }
  store.observe_new("anna");
  EXPECT(store.mark_kind("ben") == aln::unx::kMarkLegacy && store.recover("ben", true), "the mark of 0.3.0 is not taken back");
  aln::unx::SessionTracker cheating(store);
  cheating.mounted("savedata", Stored(p));
  cheating.cheat_used("god mode");
  { Game g(p, kEur106); g.Play("anna", 900); }
  cheating.saved("savedata", Stored(p));
  for (int round = 0; round < 4; ++round) {
    aln::unx::SessionTracker honest(store);
    honest.mounted("savedata", Stored(p));
    { Game g(p, round % 2 ? kEur106 : kEur100); g.Play("anna", 1), g.Play("ben", 1), g.Play("carl", 1); }
    honest.saved("savedata", Stored(p));
    const aln::unx::IntegrityStore read(record);
    EXPECT(read.flags("anna") == aln::unx::kIntegrityCheat, Tell("the character of a cheat has the flags", read.flags("anna")));
    EXPECT(read.flags("ben") == aln::unx::kIntegrityClean && read.mark_kind("ben").empty(), Tell("the recovered character has the flags", read.flags("ben")));
    EXPECT(read.flags("carl") == -1, Tell("the unknown character has the flags", read.flags("carl")));
    EXPECT(Stored(p).size() == 3, Tell("characters:", (long long)Stored(p).size()));
  }
  return "";
}

/// A session with a cheat, in which the port itself changes a character nobody plays: levels it gives back after version
/// 0.3.0, or a character that goes on from its state of 1.00.
std::string OpeningIsNoChange() {
  for (const bool levels : {true, false}) {
    Profile p;
    const char* build = levels ? kEur100 : kEur106;
    if (levels) {
      { Game g(p, kEur100); g.Begin("ben"), g.Win("ben", 1, 2), g.Begin("anna", 90); }
      { Game old(p, kEur100, false); old.Play("ben", 1); }
    } else {
      { Game g(p, kEur100); g.Play("ben", 100), g.Play("anna", 1); }
      { Game g(p, kEur106); g.Play("ben", 0); }
      { Game g(p, kEur100); g.Play("ben", 400); }
    }
    runtime_save_builds_configure(build);
    aln::unx::IntegrityStore store(p.user / "unx_integrity.json");
    aln::unx::SessionTracker cheating(store);
    cheating.mounted("savedata", Opened(p));
    cheating.cheat_used("god mode");
    { Game g(p, build); g.Play("anna", 5); }
    cheating.saved("savedata", Opened(p));
    EXPECT(store.flags("anna") == aln::unx::kIntegrityCheat, "the character of a cheat is not marked");
    EXPECT(store.flags("ben") == -1, Tell(levels ? "levels given back" : "going on from 1.00", store.flags("ben")) + " marks a character nobody played");
    { Game g(p, build); g.Play("ben", 5); }
    cheating.saved("savedata", Opened(p));
    EXPECT(store.flags("ben") == aln::unx::kIntegrityCheat, "a character played with a cheat is not marked");
  }
  runtime_save_builds_configure(nullptr);
  return "";
}

/// As in the game, where each write of the record is flushed before it takes the place of the last one.
std::string FlushedRecord() {
  const fs::path folder = g_root / "flushed", file = folder / "unx_integrity.json";
  aln::unx::g_flush_records = true;
  {
    aln::unx::IntegrityStore store(file);
    store.observe_new("ben");
    store.mark_cheat("anna", "god mode");
  }
  aln::unx::g_flush_records = false;
  const aln::unx::IntegrityStore again(file);
  EXPECT(again.writable() && again.flags("anna") == aln::unx::kIntegrityCheat && again.flags("ben") == aln::unx::kIntegrityClean, "the flushed record is not whole");
  for (const auto& e : fs::directory_iterator(folder)) EXPECT(e.path().extension() != ".tmp", "a temporary file is left");
  return "";
}

/// The player puts an old copy of the save back, or an old copy of the file beside it.
std::string OldCopiesPutBack() {
  Profile p;
  { Game g(p, kEur100); g.Play("anna", 100); }
  { Game g(p, kEur106); g.Play("anna", 900); }
  const fs::path beside = p.dir / aln::unx::kHeroesFile;
  const Bytes save = Contents(p.file()), heroes = Contents(beside);
  { Game g(p, kEur106); g.Play("anna", 4000), g.Play("dora", 50); }
  const Bytes later = Contents(p.file());
  Put(p.file(), save);
  {
    Game g(p, kEur106);
    EXPECT(g.Xp("anna") >= 1000 && g.Count() >= 1 && g.problem.empty(), Tell("with an old save the character has", g.Xp("anna")));
    EXPECT(Game(p, kEur100).Xp("anna") == 100, "with an old save 1.00 lost its state");
  }
  Put(p.file(), later), Put(beside, heroes);
  Game g(p, kEur106);
  EXPECT(g.Xp("anna") == 5000 && g.Xp("dora") == 50, Tell("with an old file beside the save the character has", g.Xp("anna")));
  return "";
}

// ---- the completed difficulty levels, which version 0.3.0 of the port leaves out ----
constexpr char kWon[] = "001100 000000 10", kNone[] = "000000 000000 00";
bool Beside(const Profile& p, const std::string& text) {
  const Bytes b = Contents(p.dir / aln::unx::kHeroesFile);
  return std::string(b.begin(), b.end()).find(text) != std::string::npos;
}
void WinSome(Profile& p, const char* build = kEur100) {
  Game g(p, build);
  g.Begin("anna"), g.Win("anna", 1, 2), g.Win("anna", 1, 3), g.Win("anna", 1601, 0);
}

std::string LevelsSurviveAnOlderPort() {
  for (const char* build : {kEur100, kKr}) {
    Profile p(build == kKr ? "CUSA04430" : "CUSA00062");
    WinSome(p, build);
    EXPECT(Game(p, build).Levels("anna") == kWon, "the levels are not in the save");
    { Game old(p, build, false); EXPECT(old.Find("anna") >= 0, "an older version of the port does not see the character"); }
    EXPECT(Game(p, build).Levels("anna") == kWon, "levels are lost although nothing was saved");
    for (int round = 0; round < 3; ++round) {
      { Game old(p, build, false); old.Play("anna", 50), old.Win("anna", 2, 1); }
      EXPECT(ReadFile(Contents(p.file()))->heroes[0]->missions[0].levels.empty(), "the older version of the port saved levels");
      Game g(p, build);
      EXPECT(g.Levels("anna") == kWon, "after an older version of the port the levels are " + g.Levels("anna"));
      EXPECT(g.seen.heroes[0]->missions[1].done, "a mission won in the older version of the port is lost");
      EXPECT(!g.Play("anna", 1) && Game(p, build).Levels("anna") == kWon, "the levels are not saved again");
    }
    { Game g(p, build); g.Win("anna", 2, 0); }
    { Game old(p, build, false); old.Play("anna", 1); }
    EXPECT(Game(p, build).Levels("anna") == "001100 100000 10", "a level won later is not kept");
    EXPECT(Game(p, build).Count() == 1, "there are two characters");
  }
  Profile p;
  WinSome(p);
  { Game old(p, kEur100, false); old.Play("anna", 1); }
  { Game g(p, kEur106); EXPECT(g.Levels("anna") == kWon, "1.06 gets the levels " + g.Levels("anna")); g.Win("anna", 1, 4); }
  EXPECT(Game(p, kEur100).Levels("anna") == kWon, "1.00 has another state after 1.06");
  EXPECT(Game(p, kEur106).Levels("anna") == "001110 000000 10", "1.06 lost what was won in it");
  return "";
}

std::string LevelsStayWithTheirCharacter() {
  Profile p;
  WinSome(p);
  EXPECT(Beside(p, "anna"), "no copy of the levels is kept");
  { Game old(p, kEur100, false); old.Delete("anna"); old.Begin("nick", 77, 0); }
  {
    Game g(p, kEur100);
    EXPECT(g.Find("anna") < 0 && g.Count() == 1, "a character deleted in an older version of the port is back");
    EXPECT(g.Levels("nick") == kNone, "a new character has the levels " + g.Levels("nick"));
    g.Play("nick", 1);
  }
  EXPECT(!Beside(p, "anna"), "the levels of a deleted character are kept");
  { Game g(p, kEur100); g.Win("nick", 1, 5); g.Begin("ben", 78); g.Win("ben", 1, 0); }
  { Game old(p, kEur100, false); old.Play("nick", 1), old.Play("ben", 1); }
  Game g(p, kEur100);
  EXPECT(g.Levels("nick") == "000001 000000 00", "one character has the levels " + g.Levels("nick"));
  EXPECT(g.Levels("ben").substr(0, 6) == "100000", "the other character has the levels " + g.Levels("ben"));
  Profile other;
  { Game mine(other, kEur100); mine.Begin("carl"); }
  Put(other.file(), Contents(p.file()));
  { Game old(other, kEur100, false); old.Play("nick", 1); }
  EXPECT(Game(other, kEur100).Levels("nick") == kNone, "an imported save got levels nobody kept here");
  return "";
}

/// The older version of the port saves the character, changed by `change`; the levels it then has.
std::string LevelsAfter(const std::function<void(Hero&)>& change) {
  Profile p;
  WinSome(p);
  {
    Game old(p, kEur100, false);
    Hero h = old.Written(*old.seen.heroes[0]);
    change(h);
    old.Store(0, h);
  }
  return Game(p, kEur100).Levels("anna");
}
std::string LevelsStayInTheirCampaign() {
  EXPECT(LevelsAfter([](Hero& h) { h.xp += 1; }) == kWon, "the same campaign loses its levels");
  std::string got = LevelsAfter([](Hero& h) { h.world = 2; });
  EXPECT(got == kNone, "a new world has the levels " + got);
  got = LevelsAfter([](Hero& h) { h.missions[0].seed += 1000; });
  EXPECT(got.substr(0, 6) == "000000", "another campaign has the levels " + got);
  got = LevelsAfter([](Hero& h) { h.missions[0].done = false; });
  EXPECT(got.substr(0, 6) == "000000", "a mission that is not won has the levels " + got);
  got = LevelsAfter([](Hero& h) { h.xp = 5; });
  EXPECT(got == kNone, "an earlier state of the character has the levels " + got);
  return "";
}

std::string LevelsAndPutBackSaves() {
  Profile p;
  { Game g(p, kEur100); g.Begin("anna"), g.Win("anna", 1, 0); }
  const fs::path beside = p.dir / aln::unx::kHeroesFile;
  const Bytes save = Contents(p.file()), kept = Contents(beside);
  { Game g(p, kEur100); g.Win("anna", 1, 3), g.Win("anna", 1, 4); }
  const Bytes later = Contents(p.file()), kept_later = Contents(beside);
  Put(p.file(), save);
  std::string got = Game(p, kEur100).Levels("anna");
  EXPECT(got == "100000 000000 00", "an old save put back has the levels " + got);
  Put(beside, kept);
  EXPECT(Game(p, kEur100).Levels("anna") == "100000 000000 00", "an old folder put back is not read as it was");
  { Game old(p, kEur100, false); old.Play("anna", 1); }
  EXPECT(Game(p, kEur100).Levels("anna").substr(0, 6) == "100000", "an old folder put back does not keep its levels");
  Put(p.file(), later), Put(beside, kept);
  got = Game(p, kEur100).Levels("anna");
  EXPECT(got == "100110 000000 00", "a newer save beside an older copy has the levels " + got);
  Put(beside, kept_later);
  { Game g(p, kEur100); Game old(p, kEur100, false); old.Play("anna", 1), runtime_save_builds_configure(kEur100), g.Play("anna", 2); }
  EXPECT(Game(p, kEur100).Levels("anna") == "100110 000000 00", "two games at once lost the levels");
  return "";
}

std::string LevelsWithoutTheirCopy() {
  for (const int kind : {0, 1, 2}) {
    Profile p;
    WinSome(p);
    const fs::path beside = p.dir / aln::unx::kHeroesFile;
    Bytes copy = Contents(beside);
    if (kind == 0) fs::remove(beside);
    if (kind == 1) copy[copy.size() / 2] ^= 0x20, Put(beside, copy);
    if (kind == 2) {
      Bytes first(copy.begin(), copy.begin() + 8), body{1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
      Add32(first, uint32_t(crc32(0, body.data(), uInt(body.size()))));
      first.insert(first.end(), body.begin(), body.end());
      Put(beside, first);
    }
    EXPECT(Game(p, kEur100).Levels("anna") == kWon, Tell("without a usable copy the save itself is not read, case", kind));
    { Game old(p, kEur100, false); old.Play("anna", 1); }
    {
      Game g(p, kEur100);
      EXPECT(g.Find("anna") >= 0 && g.problem.empty() && g.Levels("anna") == kNone, Tell("a copy that cannot be used was used, case", kind));
      EXPECT(!g.Win("anna", 1, 1), Tell("the game cannot save, case", kind));
    }
    { Game old(p, kEur100, false); old.Play("anna", 1); }
    EXPECT(Game(p, kEur100).Levels("anna") == "010000 000000 00", Tell("the copy is not made again, case", kind));
  }
  return "";
}

std::string LevelsWhenStoppedOrFull() {
  Profile p;
  WinSome(p);
  { Game old(p, kEur100, false); old.Play("anna", 1); }
  Game g(p, kEur100);
  g_snapshots = g_root / ("stops" + std::to_string(++g_profiles)), g_snapshot = 0, g_watched = p.user;
  fs::create_directories(g_snapshots);
  runtime_savedata_set_test_hooks(nullptr, Snapshot);
  g.Play("anna", 11);
  runtime_savedata_set_test_hooks(nullptr, nullptr);
  g_watched.clear();
  EXPECT(g_snapshot >= 6, Tell("stops tried:", g_snapshot));
  for (int i = 1; i <= g_snapshot; ++i) {
    Profile stopped(g_snapshots / std::to_string(i), "CUSA00062");
    EXPECT(Game(stopped, kEur100).Levels("anna") == kWon, Tell("the levels are lost after stop", i));
  }
  p.Use(p.user, "CUSA00062"); // each copy above took the save folder over
  constexpr size_t kGameFile = (1u << 20) + 20;
  Game old(p, kEur100, false);
  old.Play("anna", 1, "x");
  const size_t used = FileOf(old.seen.slots, 0, 0, 0).size();
  old.Play("anna", 1, std::string(kGameFile - used - 9, 'x'));
  EXPECT(Contents(p.file()).size() <= kGameFile, "the test's save is too big itself");
  {
    Game full(p, kEur100);
    MountResult r{};
    EXPECT(!Mount(kWrite, r) && !g_umount(r.point), "a full save cannot be written");
    EXPECT(Contents(p.file()).size() <= kGameFile, "the levels made the save bigger than the game's own limit");
    EXPECT(full.Find("anna") >= 0 && Beside(p, "anna"), "the levels that do not fit are not kept");
  }
  { Game shorter(p, kEur100, false); shorter.Play("anna", 1, "x"); }
  EXPECT(Game(p, kEur100).Levels("anna") == kWon, "the levels do not come back when they fit again");
  return "";
}

std::string LevelsAboveTheThirtieth() {
  for (const uint32_t level : {0u, 1u, 28u, 29u, 30u, 248u, 249u, 250u, 254u, 255u, 256u, 257u, 298u, 299u, 300u, 301u}) {
    Profile p;
    Hero h;
    h.id = "anna", h.xp = level + 1, h.above = level;
    { Game g(p, kEur100); EXPECT(!g.Store(0, h), "it cannot be saved"); }
    for (const char* build : {kEur106, kEur100, kEur106, kEur100}) {
      Game g(p, build);
      const int slot = g.Find("anna");
      EXPECT(slot >= 0, Tell("nobody has level", level));
      const uint32_t seen = g.seen.heroes[size_t(slot)]->above;
      EXPECT(seen == level, Tell("level", level) + Tell(" comes back as", seen));
      EXPECT(g.Xp("anna") > level, Tell("the XP within level", level) + Tell(" comes back as", g.Xp("anna")));
      EXPECT(!g.Play("anna", 1), "it cannot be saved");
    }
  }
  return "";
}

struct Property { const char* name; std::string (*check)(); };
constexpr Property kProperties[] = {
    {"1.00, then 1.06", OldThenNew},
    {"1.06, then 1.00", NewThenOld},
    {"1.00, 1.06, 1.00, 1.06 keep the state of each", ThereAndBack},
    {"progress made only in 1.00 goes on in 1.06", OldProgressGoesOn},
    {"a hundred changes of build", HundredRounds},
    {"CUSA04430 by itself", SecondBuildAlone},
    {"ten characters in each build", FullSave},
    {"deleted characters stay deleted where they were", Deletions},
    {"a hardcore death counts in both", HardcoreDeath},
    {"Continue keeps to the character last played", LatestSlot},
    {"what the game does not change stays byte for byte", OtherDataStays},
    {"an older version of the port writes over a character", OlderPortWritesOver},
    {"saves of earlier versions of the port", EarlierSavesOpen},
    {"a file of a newer version of the port", NewerPort},
    {"a damaged or cut save", DamagedSave},
    {"a damaged file beside the save", DamagedBeside},
    {"a save damaged again and again", DamagedAgain},
    {"a damaged file and no room for its copy", DamagedWithoutRoom},
    {"files that cannot be read now", FilesThatCannotBeRead},
    {"a file in use, a folder in its place", FilesInUseOrNoFiles},
    {"malformed characters beside the save", MalformedCharacters},
    {"a slot only the game understands", UnknownSlotStays},
    {"a character too big for the save", BigCharacterAlone},
    {"places outside the save", ImpossiblePlaces},
    {"no room to write", FailedWrites},
    {"a read-only save file", ReadOnlyFile},
    {"a stop at every step of a save", StoppedAnywhere},
    {"two games at once", TwoGamesAtOnce},
    {"reading a save", ReadingHoldsTheSave},
    {"integrity sees every state of a character", IntegrityFollows},
    {"what opening a save changes is no cheat", OpeningIsNoChange},
    {"marked, recovered and unknown characters", MarksStay},
    {"an integrity record flushed to the disk", FlushedRecord},
    {"an old copy of the save or of the file beside it", OldCopiesPutBack},
    {"difficulty levels survive an older version of the port", LevelsSurviveAnOlderPort},
    {"difficulty levels stay with their character", LevelsStayWithTheirCharacter},
    {"difficulty levels stay in their campaign", LevelsStayInTheirCampaign},
    {"difficulty levels in saves put back", LevelsAndPutBackSaves},
    {"difficulty levels without a usable copy", LevelsWithoutTheirCopy},
    {"difficulty levels after a stop and in a full save", LevelsWhenStoppedOrFull},
    {"hero levels above the 30th in both builds", LevelsAboveTheThirtieth},
};
struct Proof { const char* mutant; std::string (*check)(); const char* symptom; };
constexpr Proof kProofs[] = {
    {"older-state-not-kept", ThereAndBack, "in 1.00 the character has 0"},
    {"older-build-gets-newer-slots", ThereAndBack, "in 1.00 the character has 0"},
    {"written-over-is-a-deletion", OlderPortWritesOver, "written over by an older version"},
    {"deleted-comes-back", Deletions, "is back in 1.06"},
    {"hardcore-death-undone", HardcoreDeath, "lives on"},
    {"older-progress-hides-newer", ThereAndBack, "in 1.06 the character has 120"},
    {"spent-points-forgotten", OldProgressGoesOn, "what was spent in 1.06 is lost"},
    {"slots-shared-by-two", NewThenOld, "character"},
    {"played-slot-lost", LatestSlot, "Continue points at slot 0"},
    {"checksum-not-made-again", NewThenOld, "does not find the character"},
    {"damaged-file-trusted", DamagedBeside, "damaged file"},
    {"hidden-state-not-in-the-fingerprint", IntegrityFollows, "looks unchanged"},
    {"unreadable-save-not-kept", DamagedSave, "no copy of the damaged save"},
    {"damaged-characters-not-kept", DamagedBeside, "no copy of the damaged characters"},
    {"only-the-first-damage-kept", DamagedAgain, "no copy is kept of damage 3"},
    {"copies-without-end", DamagedAgain, "copies kept: 11"},
    {"first-copy-goes", DamagedAgain, "the first copy is gone"},
    {"folder-of-the-player-goes", DamagedAgain, "a folder of the player is gone"},
    {"same-damage-kept-twice", DamagedAgain, "the same damage is kept twice"},
    {"replaced-without-a-copy", DamagedWithoutRoom, "was replaced without a copy"},
    {"unreadable-is-absent", FilesThatCannotBeRead, "the save was opened although this cannot be read"},
    {"extra-data-accepted", MalformedCharacters, "a file with extra data was used"},
    {"any-place-accepted", MalformedCharacters, "a character has the place 65536"},
    {"levels-of-any-length", MalformedCharacters, "levels of the wrong length were used"},
    {"unknown-slot-written-over", UnknownSlotStays, "slots of the game left: 0"},
    {"unknown-slot-is-a-deletion", UnknownSlotStays, "a character without its place is lost"},
    {"big-character-hides-the-rest", BigCharacterAlone, "hides others"},
    {"opening-counts-as-a-change", OpeningIsNoChange, "marks a character nobody played"},
    {"characters-lost-with-the-save", DamagedSave, "did not come back"},
    {"newer-port-written-over", NewerPort, "did not stop the write"},
    {"rest-form-skipped", NewThenOld, "an older version of the port does not find"},
    {"failed-write-ignored", FailedWrites, "reported as saved"},
    {"levels-not-given-back", LevelsSurviveAnOlderPort, "after an older version of the port the levels are"},
    {"levels-start-the-bridge", LevelsStayWithTheirCharacter, "deleted in an older version of the port is back"},
    {"levels-of-the-deleted-kept", LevelsStayWithTheirCharacter, "the levels of a deleted character are kept"},
    {"levels-in-a-new-world", LevelsStayInTheirCampaign, "a new world has the levels"},
    {"levels-in-another-campaign", LevelsStayInTheirCampaign, "another campaign has the levels"},
    {"levels-of-a-mission-not-won", LevelsStayInTheirCampaign, "a mission that is not won has the levels"},
    {"levels-of-a-later-state", LevelsStayInTheirCampaign, "an earlier state of the character has the levels"},
    {"levels-written-over-the-save", LevelsAndPutBackSaves, "a newer save beside an older copy has the levels"},
    {"levels-over-the-limit", LevelsWhenStoppedOrFull, "bigger than the game's own limit"},
    {"hero-level-in-one-byte", LevelsAboveTheThirtieth, "level 256 comes back as 0"},
};

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  g_root = fs::temp_directory_path() / ("aln-save-builds-" + std::to_string(std::random_device{}()));
  if (g_root.string().find("aln-save-builds-") == std::string::npos || !fs::create_directory(g_root)) return std::puts("FAIL: no temporary folder"), 2;
  g_mount = MountFn(runtime_savedata_resolve("sceSaveDataMount2"));
  g_umount = UmountFn(runtime_savedata_resolve("sceSaveDataUmount"));
  const auto init = reinterpret_cast<int32_t(ABI*)(const void*)>(runtime_savedata_resolve("sceSaveDataInitialize3"));
  CHECK(g_mount && g_umount && init && init(nullptr) == 0);
  runtime_savedata_set_test_flush(0);
  std::map<std::string (*)(), std::string> baselines;
  std::map<std::string (*)(), const char*> names;
  using Clock = std::chrono::steady_clock;
  const auto seconds = [](Clock::time_point since) { return std::chrono::duration<double>(Clock::now() - since).count(); };
  const auto properties = Clock::now();
  for (const Property& p : kProperties) {
    const auto since = Clock::now();
    baselines[p.check] = CheckProperty(p.name, p.check), names[p.check] = p.name;
    if (seconds(since) >= 1) std::printf("%.1f s: %s\n", seconds(since), p.name);
  }
  const double checked = seconds(properties);
  const auto proofs = Clock::now();
  for (const Proof& proof : kProofs)
    CheckMutant({proof.mutant, names[proof.check], proof.symptom}, baselines[proof.check], [&] {
      ActiveMutant active(proof.mutant);
      return proof.check();
    });
  const double proved = seconds(proofs);
  const auto cleanup = Clock::now();
  std::error_code ec;
  fs::remove_all(g_root, ec);
  std::printf("time: %.1f s of properties, %.1f s of counter-proofs, %.1f s to remove %d profiles\n", checked, proved, seconds(cleanup), g_profiles);
  std::printf("save builds: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
