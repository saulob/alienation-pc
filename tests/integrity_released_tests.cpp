// What version 0.3.0 did to a character that never used a cheat, and what it left to tell such a character from one that
// did: its own sources, read from the history of this repository (integrity_released.cmake), on synthetic saves.

#include "integrity_computer.h"

namespace {

const std::string kSaveFile = "save/savedata.dat", kRecordFile = "user/unx_integrity.json";

std::map<std::string, std::string> Persisted(const Computer& pc) {
  std::map<std::string, std::string> files;
  for (const auto& entry : fs::recursive_directory_iterator(pc.dir))
    if (entry.is_regular_file()) files[entry.path().lexically_relative(pc.dir).generic_string()] = Contents(entry.path());
  return files;
}

std::string Expect(Computer& pc, int flags, const std::string& id = kHero) {
  const int seen = pc.LoginSays(id);
  return seen == flags ? std::string{} : Tell("the character", seen);
}

void NewHero(Computer& pc, bool online = false) {
  pc.Start(online);
  pc.Create(kHero);
}

// ---- who was marked without a cheat, and when ----
struct Scenario {
  const char* name;
  std::string (*run)();
};

std::string OfflineMission() {
  Computer pc("mission");
  NewHero(pc);
  if (pc.Play(kHero)) return "a cheat changed the game";
  return Expect(pc, 1);
}

std::string EnteredOnly() {
  Computer pc("entered");
  NewHero(pc);
  HealthChanged(LocalSeat(0));  // one passage of one hook
  ++pc.Get(kHero).level;
  pc.Commit();
  return Expect(pc, 1);
}

std::string MenuOnly() {
  Computer pc("menu");
  NewHero(pc);
  Vm vm;
  vm.Push({I(5), kFalse, I(99), I(0), I(1), I(0)});
  vm.Run(kMenuPointsSite);
  ++pc.Get(kHero).level;
  pc.Commit();
  return Expect(pc, 1);
}

std::string NothingSaved() {
  Computer pc("unsaved");
  NewHero(pc);
  for (int i = 0; i < 3; ++i) RunSites(LocalSeat(0));  // the log already says that a cheat took effect
  if (const std::string seen = Expect(pc, 0); !seen.empty()) return seen;
  pc.Start();
  return Expect(pc, 0);
}

std::string OldCharacter() {
  Computer pc("old");
  pc.Get(kOld).level = 20;
  pc.WriteSave();  // by a version without marks
  pc.Start();
  if (const std::string seen = Expect(pc, -1, kOld); !seen.empty()) return seen;
  pc.Play(kOld);
  return Expect(pc, 1, kOld);
}

std::string EveryCharacterPlayed() {
  Computer pc("several");
  NewHero(pc);
  pc.Create(kOther);
  pc.Play(kHero);
  if (const std::string seen = Expect(pc, 0, kOther); !seen.empty()) return "not played yet: " + seen;
  pc.Play(kOther);
  return Expect(pc, 1, kOther);
}

std::string LocalPlayers() {
  for (int seat = 1; seat < 4; ++seat) {
    Computer pc("local");
    NewHero(pc);
    pc.Play(kHero, 1, LocalSeat(seat));
    if (const std::string seen = Expect(pc, 1); !seen.empty()) return "player " + std::to_string(seat + 1) + ": " + seen;
  }
  return {};
}

std::string OnlinePlay() {
  Computer pc("online");
  NewHero(pc, true);
  for (int seat = 0; seat < 4; ++seat) RunSites(NonLocalSeat(seat), true);
  pc.Play(kHero);
  return Expect(pc, 0);
}

std::string HooksRefused() {
  Computer pc("refused");
  NewHero(pc);
  script_traps_reset();  // an unknown game script: no hook goes in
  ++pc.Get(kHero).level;
  pc.Commit();
  return Expect(pc, 0);
}

std::string KeptAcrossStarts() {
  Computer pc("kept");
  NewHero(pc);
  pc.Play(kHero);
  pc.Start();  // another start, an update or a reinstallation that keeps the player's folder
  if (const std::string seen = Expect(pc, 1); !seen.empty()) return seen;
  pc.Start(true);
  pc.Play(kHero);
  if (const std::string seen = Expect(pc, 1); !seen.empty()) return "online: " + seen;
  fs::remove(RecordOf(pc));
  pc.Start();
  return Expect(pc, -1);  // without its record the character is unknown, never verified again
}

constexpr Scenario kAffected[] = {
    {"0.3.0: any offline mission marked the character that played it", OfflineMission},
    {"0.3.0: entering was enough, one hook and the next save", EnteredOnly},
    {"0.3.0: so was a menu of the game that counts ability points", MenuOnly},
    {"0.3.0: without a save nothing was marked, whatever the log said", NothingSaved},
    {"0.3.0: a character of an older version was marked too", OldCharacter},
    {"0.3.0: each character of the save once it was played", EveryCharacterPlayed},
    {"0.3.0: two to four players on one computer", LocalPlayers},
    {"0.3.0: never with Online play on", OnlinePlay},
    {"0.3.0: never where the game's scripts were not recognised", HooksRefused},
    {"0.3.0: the mark outlived the process, not its file", KeptAcrossStarts},
};

// Each cheat hook of each build alone, passed once with every cheat off.
void TestEveryHook() {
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
      Vm player;
      CHECK(script_sites_apply(code.data(), code.size(), build, kEveryCheat) == kEveryCheat);
      static int notes;
      aln::unx::set_cheat_listener([] { ++notes; });
      std::vector<uint64_t> constants(600, 0);
      constants[build->player_const] = S(kPlayerHash);
      const uint64_t table = reinterpret_cast<uint64_t>(constants.data()), block = reinterpret_cast<uint64_t>(code.data());
      std::memcpy(player.frame.data() + player.frame.size() - 0x3d0, &table, 8);
      std::memcpy(player.frame.data() + player.frame.size() - 0x3c8, &block, 8);
      int hooks = 0, noted = 0, changed = 0;
      for (size_t i = 0; i < build->site_count; ++i) {
        const ScriptSite& site = build->sites[i];
        if (!(script_site_cheat_bit(site.action) & kEveryCheat)) continue;
        player.Push({I(0), I(1), I(2), I(3), I(4), I(5), I(6), kFalse, I(0)});
        const auto before = player.stack;
        player.regs.r11 = block + build->code_base + site.offset;
        player.regs.rbx = SCRIPT_TRAP_OPCODE;
        notes = 0;
        script_trap_handler(&player.regs);
        ++hooks, noted += notes, changed += player.stack != before;
      }
      const std::string seen = std::to_string(noted) + " of " + std::to_string(hooks) + " hooks noted a cheat, " + std::to_string(changed) + " changed the game";
      std::printf("0.3.0, %s, Online play %s, every cheat off: %s\n", key, online ? "on" : "off", seen.c_str());
      CHECK_SEEN(hooks >= int(aln::cheats::kCheatCount) && noted == (online ? 0 : hooks) && changed == 0, seen);
      aln::unx::set_cheat_listener(nullptr);
      script_traps_reset();
    }
  }
}

// ---- telling the two apart ----

// Everything version 0.3.0 kept and sent for a character: with `used`, one that did use that cheat.
struct Left {
  std::map<std::string, std::string> files;
  std::string login;
  bool changed = false;
};
Left WhatIsLeft(const Used* used, bool old_character, bool restarted) {
  Computer pc("left");
  if (old_character) {
    pc.Get(kHero);
    pc.WriteSave();
  }
  pc.Start();
  if (!old_character) pc.Create(kHero);
  Left left;
  left.changed = used ? UseOnce(*used) : RunSites(LocalSeat(0));
  ++pc.Get(kHero).level;
  pc.Commit();
  if (restarted) {
    pc.Start();
    pc.Play(kHero);
  }
  pc.LoginSays(kHero);
  left.login = pc.sent.dump();
  left.files = Persisted(pc);
  return left;
}

void TestNothingTellsThemApart() {
  for (const bool old_character : {false, true}) {
    for (const bool restarted : {false, true}) {
      const Left legitimate = WhatIsLeft(nullptr, old_character, restarted);
      const std::string where = std::string(old_character ? "an older character" : "a new character") + (restarted ? ", after a restart" : "");
      CHECK_SEEN(!legitimate.changed, where + ": a cheat changed the game");
      CHECK_SEEN(legitimate.files.size() == 2 && legitimate.files.count(kSaveFile) && legitimate.files.count(kRecordFile), where + ": other files were left");
      CHECK_SEEN(legitimate.files.at(kRecordFile) == kReleasedMark, where + ": " + legitimate.files.at(kRecordFile));
      for (const Used& used : EveryCheat()) {
        const Left cheater = WhatIsLeft(&used, old_character, restarted);
        const std::string what = where + ", " + used.name;
        CHECK_SEEN(cheater.changed, what + ": did not change the game");
        CHECK_SEEN(cheater.files == legitimate.files, what + ": the files differ: " + cheater.files.at(kRecordFile));
        CHECK_SEEN(cheater.login == legitimate.login, what + ": the logins differ: " + cheater.login);
      }
    }
  }
  std::printf("0.3.0: the same integrity record and login for a character without a cheat and one with any of %d\n", int(EveryCheat().size()));
}

// ---- version 0.3.0 again after this one ----
std::string ReadsTheNewRecord() {
  Computer pc("rollback");
  fs::create_directories(RecordOf(pc).parent_path());
  std::ofstream(RecordOf(pc), std::ios::binary) << MarkWithCause("cheat_infinite_health", "verified", "0.3.1");
  pc.Get(kHero);
  pc.WriteSave();
  pc.Start();
  if (const std::string seen = Expect(pc, 1); !seen.empty()) return seen;
  pc.Create(kOther);  // it writes the file again
  if (const std::string seen = Expect(pc, 1); !seen.empty()) return "after a save: " + seen;
  if (const std::string seen = Expect(pc, 0, kOther); !seen.empty()) return "the new character: " + seen;
  const std::string left = Contents(RecordOf(pc));
  return left.find("marks") == std::string::npos ? std::string{} : "the file keeps what 0.3.0 does not know: " + left;
}

// A character recovered since keeps the entry that says so, whether it is played or not. What it cannot keep is whether a
// cheat was used: that mark, and what is sent of it, are the same bytes as without one.
std::string AfterARecovery(const Used* used, std::string* login) {
  Computer pc("recovered");
  Put(RecordOf(pc), RecoveredRecord(0));
  pc.Get(kHero);
  pc.WriteSave();
  pc.Start();
  if (!used) {
    if (const std::string seen = Expect(pc, 0); !seen.empty()) return "before a mission: " + seen;
    pc.Create(kOther);  // it writes the file again
    const std::string kept = MarksOf({{kHero, 0}, {kOther, 0}, {"recovered " + kHero, 0}});
    if (Contents(RecordOf(pc)) != kept) return "without a mission the record is " + Contents(RecordOf(pc));
    Put(RecordOf(pc), RecoveredRecord(0));
    pc.characters.pop_back();
    pc.WriteSave();
    pc.Start();
  }
  if ((used ? UseOnce(*used) : RunSites(LocalSeat(0))) != (used != nullptr)) return "the cheat is not what was asked for";
  ++pc.Get(kHero).level;
  pc.Commit();
  if (const std::string seen = Expect(pc, 1); !seen.empty()) return seen;
  *login = pc.sent.dump();
  return Contents(RecordOf(pc)) == RecoveredRecord(1) ? std::string{} : "the record is " + Contents(RecordOf(pc));
}
std::string KeepsTheRecovery() {
  std::string without;
  if (const std::string seen = AfterARecovery(nullptr, &without); !seen.empty()) return seen;
  for (const Used& used : EveryCheat()) {
    std::string with;
    if (const std::string seen = AfterARecovery(&used, &with); !seen.empty()) return std::string(used.name) + ": " + seen;
    if (with != without) return std::string(used.name) + ": the logins differ: " + with;
  }
  return {};
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  CHECK(VerifyBody());
  for (const Scenario& s : kAffected) CheckProperty(s.name, s.run);
  TestEveryHook();
  TestNothingTellsThemApart();
  CheckProperty("0.3.0 reads the marks of this version, and drops only their causes", ReadsTheNewRecord);
  CheckProperty("0.3.0 keeps that a character was recovered, and marks it again with the same bytes with a cheat and without", KeepsTheRecovery);
  CHECK_SEEN(vm_failures == 0, std::to_string(vm_failures) + " of " + std::to_string(vm_checks) + " checks of the script machines");
  std::printf("version 0.3.0: %d checks, %d failures\n", g_checks + vm_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
