// Characters version 0.3.0 marked, with and without a cheat: nothing lifts such a mark, for nothing tells them apart
// (integrity_released_tests.cpp), and every mark made since keeps what caused it. With counter-proofs.

#include <thread>

#include "integrity_computer.h"
#include "net/online_version.h"

namespace {

std::string Expect(Computer& pc, int flags, const std::string& id = kHero) {
  const int seen = pc.LoginSays(id);
  return seen == flags ? std::string{} : Tell("the character", seen);
}

void PutRecord(const Computer& pc, const std::string& text) {
  fs::create_directories(RecordOf(pc).parent_path());
  std::ofstream(RecordOf(pc), std::ios::binary | std::ios::trunc) << text;
}

net::Json CauseOf(const Computer& pc, const std::string& id = kHero) {
  const auto json = net::Json::parse(Contents(RecordOf(pc)));
  return json ? (*json)["marks"][id] : net::Json();
}

std::string ExpectCause(const Computer& pc, const std::string& cause, const std::string& was, const std::string& id = kHero) {
  const net::Json record = CauseOf(pc, id);
  if (!record.is_object()) return "no cause is kept";
  const std::string seen = record["cause"].as_string() + ", was " + record["was"].as_string();
  if (seen != cause + ", was " + was) return "the cause kept is " + seen;
  if (record["by"].as_int() != aln::unx::kMarkRevision || record["version"].as_string() != net::port_version()) return "not its version: " + record.dump();
  return record.size() == 4 ? std::string{} : "more is kept: " + record.dump();
}

// A computer updated from version 0.3.0, whose character has a mark of it.
struct Updated : Computer {
  explicit Updated(const char* name) : Computer(name) {
    Get(kHero);
    WriteSave();
    PutRecord(*this, kReleasedMark);
    Start();
  }
};

const Used kHealthCheat{"Infinite Health", Cheat::InfiniteHealth, {}};

void CheatIn(Computer& pc, const Used& used = kHealthCheat, const std::string& id = kHero) {
  if (!UseOnce(used)) throw std::runtime_error(std::string(used.name) + " did not change the game");
  ++pc.Get(id).level;
  pc.Commit();
}

// ---- marks of version 0.3.0 ----
std::string ReleasedMarkStays() {
  Updated pc("released");
  if (const std::string seen = Expect(pc, 1); !seen.empty()) return "after the update: " + seen;
  for (const bool online : {false, true, false}) {
    pc.Start(online);
    pc.Play(kHero);
    if (const std::string seen = Expect(pc, 1); !seen.empty()) return "after a mission without cheats: " + seen;
  }
  if (Contents(RecordOf(pc)) != kReleasedMark) return "the record changed: " + Contents(RecordOf(pc));
  return pc.LeagueAndInvasion(kHero) ? "the character may invade" : "";
}

std::string LaterCheatIsTold() {
  Updated pc("later");
  pc.Play(kHero);
  if (CauseOf(pc).is_object()) return "a mission without cheats gave the mark a cause";
  CheatIn(pc);
  if (const std::string seen = ExpectCause(pc, "cheat_infinite_health", "modified"); !seen.empty()) return seen;
  return Expect(pc, 1);
}

std::string UnknownStaysUnknown() {
  Computer pc("unknown");
  pc.Get(kOld).level = 20;
  pc.WriteSave();
  for (int start = 0; start < 3; ++start) {
    pc.Start();
    pc.Play(kOld);
    if (const std::string seen = Expect(pc, -1, kOld); !seen.empty()) return seen;
  }
  pc.Create(kHero);
  return Expect(pc, 0);
}

// ---- marks of this version ----
std::string CauseIsKept(const Used& used) {
  Computer pc("cause");
  pc.Start();
  pc.Create(kHero);
  pc.Create(kOther);
  CheatIn(pc, used);
  std::string cause = "menu_action";
  for (const auto& info : aln::cheats::kCheats)
    if (used.cheat == info.cheat) cause = info.key;
  if (const std::string seen = ExpectCause(pc, cause, "verified"); !seen.empty()) return seen;
  if (CauseOf(pc, kOther).is_object()) return "another character got the cause";
  pc.Start();
  pc.Play(kHero);
  pc.Create(kOld);  // the record is written again
  if (const std::string seen = ExpectCause(pc, cause, "verified"); !seen.empty()) return "after a restart " + seen;
  if (const std::string seen = Expect(pc, 0, kOther); !seen.empty()) return "another character: " + seen;
  return Expect(pc, 1);
}
std::string EveryCauseIsKept() {
  for (const Used& used : EveryCheat())
    if (const std::string seen = CauseIsKept(used); !seen.empty()) return std::string(used.name) + ": " + seen;
  return {};
}

std::string FirstCauseStays() {
  Computer pc("first");
  pc.Start();
  pc.Create(kHero);
  CheatIn(pc);
  const std::string first = Contents(RecordOf(pc));
  if (first != MarkWithCause("cheat_infinite_health", "verified", net::port_version())) return "the record is " + first;
  for (const Used& used : EveryCheat()) {
    pc.Start();
    CheatIn(pc, used);
    if (Contents(RecordOf(pc)) != first) return std::string("changed by a later cheat: ") + used.name;
  }
  return {};
}

std::string NoCheatNoRecord() {
  Computer pc("clean");
  aln::aim::SetObserved(true);
  g_mouse = true;
  pc.Start();
  pc.Create(kHero);
  pc.Play(kHero);
  g_mouse = false;
  aln::aim::SetObserved(false);
  pc.Start(true);
  pc.Play(kHero);
  const std::string record = Contents(RecordOf(pc));
  if (record != "{\"version\":1,\"characters\":{\"" + kHero + "\":0}}") return "the record is " + record;
  return pc.LeagueAndInvasion(kHero) ? "" : "the character may not invade";
}

std::string UnreadableSave() {
  Computer pc("unreadable");
  pc.Get(kOld);
  pc.WriteSave();
  pc.Start();
  pc.Create(kHero);
  pc.Create(kOther);
  UseOnce(kHealthCheat);
  std::ofstream(pc.dir / "save" / "savedata.dat", std::ios::binary | std::ios::trunc) << "AYE! damaged";
  g_committed((pc.dir / "save").string().c_str());
  for (const std::string& id : {kHero, kOther})
    if (const std::string seen = ExpectCause(pc, aln::unx::kUnreadableSave, "verified", id); !seen.empty()) return seen;
  if (const std::string seen = Expect(pc, -1, kOld); !seen.empty()) return "a character nobody vouched for: " + seen;
  pc.WriteSave();
  pc.Start();
  CheatIn(pc);
  if (const std::string seen = ExpectCause(pc, "cheat_infinite_health", "modified"); !seen.empty()) return "after a cheat: " + seen;
  return ExpectCause(pc, aln::unx::kUnreadableSave, "verified", kOther);
}

// ---- the record itself ----
std::string DamagedCauses() {
  const std::string marks[] = {"7", "[]", "{\"" + kHero + "\":5}", "{\"" + kHero + "\":{}}", "{\"" + kHero + "\":{\"cause\":3}}",
                               "{\"" + kOther + "\":{\"cause\":\"cheat_no_clip\"}}", "{\"nobody\":{\"cause\":\"cheat_no_clip\"}}"};
  for (const std::string& text : marks) {
    Computer pc("damaged");
    pc.Get(kHero), pc.Get(kOther);
    pc.WriteSave();
    PutRecord(pc, "{\"version\":1,\"characters\":{\"" + kHero + "\":1,\"" + kOther + "\":0},\"marks\":" + text + "}");
    pc.Start();
    if (const std::string seen = Expect(pc, 1); !seen.empty()) return text + ": " + seen;
    if (const std::string seen = Expect(pc, 0, kOther); !seen.empty()) return text + ": the verified one: " + seen;
    CheatIn(pc, kHealthCheat, kOther);
    if (const std::string seen = ExpectCause(pc, "cheat_infinite_health", "verified", kOther); !seen.empty()) return text + ": " + seen;
  }
  return {};
}

std::string UnreadableRecord() {
  const std::string whole = MarkWithCause("cheat_infinite_health", "verified", net::port_version());
  const std::string texts[] = {"", "{ not json", whole.substr(0, whole.size() / 2), "{\"version\":2,\"characters\":{}}",
                               "{\"version\":1,\"characters\":{\"" + kHero + "\":12}}"};
  for (const std::string& text : texts) {
    Computer pc("record");
    pc.Get(kHero);
    pc.WriteSave();
    PutRecord(pc, text);
    pc.Start();
    pc.Play(kHero);
    pc.Create(kOther);
    for (const std::string& id : {kHero, kOther})
      if (const std::string seen = Expect(pc, -1, id); !seen.empty()) return "\"" + text + "\": " + seen;
    CheatIn(pc);
    if (const std::string seen = Expect(pc, 1); !seen.empty()) return "\"" + text + "\", after a cheat: " + seen;
    if (Contents(RecordOf(pc)) != text) return "a record nobody could read was written over";
  }
  return {};
}

std::string InterruptedWrite() {
  Computer pc("interrupted");
  pc.Start();
  pc.Create(kHero);
  const std::string before = Contents(RecordOf(pc));
  const fs::path temp = RecordOf(pc).string() + ".tmp", history = HistoryOf(pc).string() + ".tmp";
  for (const fs::path& file : {temp, history}) fs::create_directories(file / "in the way");  // nothing can be written
  CheatIn(pc);
  if (Contents(RecordOf(pc)) != before) return "a write that failed changed the record";
  if (const std::string seen = Expect(pc, 1); !seen.empty()) return "in the same session: " + seen;
  fs::remove_all(temp), fs::remove_all(history);
  std::ofstream(temp) << before.substr(0, 20);  // the rest of a write that was cut off
  pc.Commit();
  pc.Start();
  if (const std::string seen = Expect(pc, 1); !seen.empty()) return "after a restart: " + seen;
  if (fs::exists(temp)) return "the cut off write is still there";
  return ExpectCause(pc, "cheat_infinite_health", "verified");
}

std::string OtherComputersAndCopies() {
  Computer first("first"), second("second");
  first.Start();
  first.Create(kHero);
  first.Create(kOther);
  CheatIn(first);
  second.characters = first.characters;  // the save alone, on another computer
  second.WriteSave();
  second.Start();
  second.Play(kHero);
  if (const std::string seen = Expect(second, -1); !seen.empty()) return "the save on another computer: " + seen;
  if (fs::exists(RecordOf(second)) && CauseOf(second).is_object()) return "the other computer knows a cause";
  first.characters[0].level = 1;  // an older copy of the save put back
  first.WriteSave();
  first.Start();
  first.Play(kHero);
  if (const std::string seen = Expect(first, 1); !seen.empty()) return "an older save put back: " + seen;
  if (const std::string seen = Expect(first, 0, kOther); !seen.empty()) return "the other character: " + seen;
  fs::remove(RecordOf(first));
  first.Start();
  first.Play(kHero);
  if (const std::string seen = Expect(first, 1); !seen.empty()) return "a lost record, its history kept: " + seen;
  if (const std::string seen = Expect(first, -1, kOther); !seen.empty()) return "the other character of a lost record: " + seen;
  fs::remove(RecordOf(first));
  fs::remove(HistoryOf(first));
  first.Start();
  first.Play(kHero);
  return Expect(first, -1);  // nothing left vouches for nobody
}

std::string ManyThreads() {
  Computer pc("threads");
  pc.Start();
  const fs::path file = pc.dir / "threads.json";
  {
    aln::unx::IntegrityStore store(file);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&store, t] {
        for (int i = 0; i < 24; ++i) {
          const std::string id = std::to_string(i);
          if (i % 2) store.mark_cheat(id, "cheat_" + std::to_string(t));
          else store.observe_new(id);
          (void)store.flags(id), (void)store.origin(id);
        }
      });
    }
    for (std::thread& thread : threads) thread.join();
  }
  aln::unx::IntegrityStore again(file);
  if (!again.writable() || again.size() != 24) return "the record holds " + std::to_string(again.size()) + " characters";
  for (int i = 0; i < 24; ++i)
    if (again.flags(std::to_string(i)) != i % 2 || again.origin(std::to_string(i)).empty() != (i % 2 == 0)) return "character " + std::to_string(i) + " is wrong";
  return {};
}

struct Property {
  const char* name;
  std::string (*check)();
};
constexpr Property kProperties[] = {
    {"a mark of version 0.3.0 stays, whatever is played since", ReleasedMarkStays},
    {"a cheat after such a mark is told from it", LaterCheatIsTold},
    {"an unknown character is never verified by playing it", UnknownStaysUnknown},
    {"every cheat is kept as the cause, for its own character", EveryCauseIsKept},
    {"the first cause stays and the record does not grow", FirstCauseStays},
    {"without a cheat the record is what it was", NoCheatNoRecord},
    {"a save nobody can read is a cause of its own", UnreadableSave},
    {"a damaged cause decides nothing", DamagedCauses},
    {"a record nobody can read vouches for nobody and is left alone", UnreadableRecord},
    {"an interrupted write loses no mark", InterruptedWrite},
    {"another computer, an older save, a lost record", OtherComputersAndCopies},
    {"four threads", ManyThreads},
};

struct Proof {
  const char* mutant;
  std::string (*check)();
  const char* symptom;
};
constexpr Proof kProofs[] = {
    {"released-mark-lifted", ReleasedMarkStays, "after the update: the character is sent as 0"},
    {"released-mark-given-a-cause", LaterCheatIsTold, "a mission without cheats gave the mark a cause"},
    {"later-cheat-not-told", LaterCheatIsTold, "no cause is kept"},
    {"unknown-verified-by-playing", UnknownStaysUnknown, "is sent as 0"},
    {"cheat-without-its-name", EveryCauseIsKept, "the cause kept is menu_action"},
    {"cause-lost-after-restart", EveryCauseIsKept, "after a restart no cause is kept"},
    {"cause-of-another-character", EveryCauseIsKept, "another character got the cause"},
    {"last-cause-kept", FirstCauseStays, "changed by a later cheat"},
    {"trap-passed-marks", NoCheatNoRecord, "\":1}"},
    {"unreadable-save-ignored", UnreadableSave, "no cause is kept"},
    {"guess-kept-over-a-cheat", UnreadableSave, "after a cheat: the cause kept is unreadable_save"},
    {"damaged-cause-spoils-the-record", DamagedCauses, "is sent as -1"},
    {"unreadable-record-written-over", UnreadableRecord, "was written over"},
    {"unreadable-record-vouches", UnreadableRecord, "is sent as 0"},
    {"record-written-in-place", InterruptedWrite, "a write that failed changed the record"},
    {"failed-write-forgotten", InterruptedWrite, "after a restart: the character is sent as 0"},
};

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  CHECK(VerifyBody());
  std::map<std::string (*)(), std::string> baselines;
  std::map<std::string (*)(), const char*> names;
  for (const Property& p : kProperties) {
    baselines[p.check] = CheckProperty(p.name, p.check);
    names[p.check] = p.name;
  }
  for (const Proof& proof : kProofs) {
    CheckMutant({proof.mutant, names[proof.check], proof.symptom}, baselines[proof.check], [&] {
      ActiveMutant active(proof.mutant);
      return proof.check();
    });
  }
  CHECK_SEEN(vm_failures == 0, std::to_string(vm_failures) + " of " + std::to_string(vm_checks) + " checks of the script machines");
  std::printf("integrity recovery: %d checks, %d failures\n", g_checks + vm_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
