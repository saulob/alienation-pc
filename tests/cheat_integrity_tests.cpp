// Whether a character is marked as modified (docs/UNX.md, Character integrity), from the trap in the script to the login
// the Worker reads: the real trap handler, cheat settings, integrity bookkeeping and UNX router on synthetic players and
// saves in a temporary folder. The machines are those of script_hook_tests.cpp.

#include "integrity_computer.h"
#include "step_recovery.h"

namespace {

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

// Slow frames of 25 a second at both simulation rates: every step passes the traps, as the extra ones do.
std::string SeveralSteps() {
  Computer pc("steps");
  pc.Start();
  pc.Create(kHero);
  for (const float step : {1.0f / 59.94f, 1.0f / 29.97f}) {
    constexpr uint64_t kFrame = 40'000'000;
    const auto length = uint64_t(double(step) * 1e9);
    StepRecovery recovery{};
    uint64_t now = kFrame, clock = now;
    int all = 0;
    for (int frame = 0; frame < 200; ++frame, now += kFrame) {
      const int extra = step_recovery_begin(&recovery, now, &clock, 0.04f, step);
      int steps = 0;
      do {
        if (RunSites(LocalSeat(0))) return "a cheat changed the game";
        clock += length;
      } while (++steps <= extra && clock + length <= now);
      step_recovery_end(&recovery, steps, 0, 4.0f * float(steps), step);
      all += steps;
    }
    if (all < 230) return "no frame ran several steps";
  }
  pc.Play(kHero);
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
    {"several steps in one frame", SeveralSteps},
    {"four local players", LocalPlayers},
    {"a long session", LongSession},
    {"a modified character on the same account", ModifiedBesideLegitimate},
};

// ---- a cheat took effect ----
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

// The game saves after a cheat, but the save cannot take its place before the game ends.
std::string WaitingSaveIsRecorded() {
  Computer pc("waiting");
  pc.Start();
  pc.Create(kHero);
  if (!UseOnce({"Infinite Health", Cheat::InfiniteHealth, {}})) return "the cheat did not change the game";
  const std::string save = (pc.dir / "save").string();
  const std::string last = Contents(save + "/savedata.dat");
  ++pc.Get(kHero).level;
  pc.WriteSave();
  fs::create_directory(save + ".aln-work");
  fs::rename(save + "/savedata.dat", save + ".aln-work/savedata.dat");
  Put(save + "/savedata.dat", last);
  Put(save + ".aln-commit", "");
  g_committed(save.c_str());
  fs::remove(save + ".aln-commit");
  fs::remove_all(save);
  fs::rename(save + ".aln-work", save);  // the next start finishes it
  pc.Start();
  const int flags = pc.LoginSays(kHero);
  return flags == aln::unx::kIntegrityCheat ? "" : Tell("the character of a save that waited", flags);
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
      aln::unx::set_cheat_listener([](uint32_t) { ++notes; });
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

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef ALN_SWITCHED_COPIES
  if (argc > 1 && std::string_view(argv[1]) == "--bugreports06") {
    const char* const property = "several steps in one frame mark nobody";
    const std::string seen = CheckProperty(property, SeveralSteps);
    CheckMutant({"trap-passed-marks", property, "the legitimate character is sent as 1"}, seen, [] {
      ActiveMutant active("trap-passed-marks");
      return SeveralSteps();
    });
    std::printf("cheat integrity: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
  }
#else
  (void)argv;
  if (argc > 1) return 2;
#endif
  CHECK(VerifyBody());
  for (const Scenario& s : kLegitimate) CheckProperty(s.name, s.run);
  for (const Used& used : EveryCheat()) CheckProperty(used.name, [&] { return CheatIsRecorded(used); });
  CheckProperty("a save that waits for its place", WaitingSaveIsRecorded);
  TestRealTraps();
#ifdef ALN_SWITCHED_COPIES
  TestCounterProofs();
#endif
  CHECK_SEEN(vm_failures == 0, std::to_string(vm_failures) + " of " + std::to_string(vm_checks) + " checks of the script machines");
  std::printf("cheat integrity: %d checks, %d failures\n", g_checks + vm_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
