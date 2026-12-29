// Several games of one profile at the same time, each a process of its own: they write, read, delete and stop on one save and
// one integrity record, through the real save library and record, in a temporary folder. With counter-proofs.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "helper_process.h"
#include "junction.h"
#include "mutant_switch.h"
#include "save_builds_game.h"
#include "unx/unx_integrity.h"
#include "unx/whole_file.h"

namespace { const char* g_failing_step = nullptr; }
extern "C" int mutant_on(const char* id) { return MutantOn(id) || (g_failing_step && std::strcmp(g_failing_step, id) == 0); }

namespace {

using namespace save_game;
using aln::unx::IntegrityStore;
using namespace std::chrono_literals;

#ifdef _WIN32
constexpr char kNowhere[] = "NUL";
#else
constexpr char kNowhere[] = "/dev/null";
#endif
std::string g_program;
int g_signals = 0;

// ---- one game, in this process or in another ----
struct DeleteRequest { int32_t user, pad; const char* title; const char* dir; uint32_t unused; uint8_t reserved[32]; int32_t pad2; };
using DeleteFn = int32_t(ABI*)(const DeleteRequest*);

bool StartLibrary() {
  g_mount = MountFn(runtime_savedata_resolve("sceSaveDataMount2"));
  g_umount = UmountFn(runtime_savedata_resolve("sceSaveDataUmount"));
  const auto init = reinterpret_cast<int32_t(ABI*)(const void*)>(runtime_savedata_resolve("sceSaveDataInitialize3"));
  runtime_savedata_set_test_flush(0);
  return g_mount && g_umount && init && init(nullptr) == 0;
}
void Run(const char* build) {
  runtime_savedata_set_build(build);
  runtime_save_builds_configure(build);
}
std::string HostOf(const MountResult& r) {
  char host[1100];
  runtime_file_translate((std::string(r.point) + "/savedata.dat").c_str(), host, sizeof(host));
  return host;
}

// One save as the game makes it: everything is read inside the mount, one character changes. `held` runs before the write.
uint32_t PlayInside(const char* build, const std::string& id, uint32_t xp, const std::function<void()>& held = {}) {
  Run(build);
  MountResult r{};
  if (const int32_t error = Mount(kWrite, r)) return uint32_t(error);
  const std::string host = HostOf(r);
  Disk disk;
  if (const auto seen = ReadFile(Contents(host))) disk = *seen;
  disk.slots.resize(10, Bytes{0x01}), disk.heroes.resize(10);
  size_t slot = 10;
  for (size_t i = 10; i-- > 0;)
    if (!disk.heroes[i]) slot = i;
  for (size_t i = 0; i < 10; ++i)
    if (disk.heroes[i] && disk.heroes[i]->id == id) slot = i;
  if (held) held();
  if (slot < 10) {
    Hero h = disk.heroes[slot].value_or(Hero{});
    h.id = id, h.xp += xp, h.version = std::strcmp(build, kEur106) == 0 ? 51 : 47;
    disk.slots[slot] = SlotOf(h);
    Put(host, FileOf(disk.slots, uint32_t(slot), disk.extra));
  }
  return uint32_t(g_umount(r.point));
}
bool PlayUntilSaved(const char* build, const std::string& id, uint32_t xp) {
  for (const auto end = std::chrono::steady_clock::now() + 40s; std::chrono::steady_clock::now() < end;)
    if (PlayInside(build, id, xp) == 0) return true;
  return false;
}

// ---- the other process ----
// <role> <mutant> <signal file> <folder> then what the role needs. It ends by itself, whatever the first process does.
int Child(const std::vector<std::string>& a) {
  if (a.size() < 7 || a[3].find("aln-shared-profile-") == std::string::npos || !StartLibrary()) return 90;
  if (!std::freopen(kNowhere, "w", stdout)) return 91;
  if (a[1] != "-") g_active_mutant = a[1].c_str();
  const std::string& role = a[0];
  const int number = std::stoi(a[6]);
  const auto hold = [&] {
    std::ofstream(a[2]) << "held";
    std::this_thread::sleep_for(std::chrono::milliseconds(number));
  };
  if (role == "verify" || role == "many" || role == "mark") {
    IntegrityStore store(a[3]);
    if (role == "mark") {
      store.mark_cheat(a[5], "cheat_" + a[4]);
      std::_Exit(0);
    }
    if (role == "verify") {
      std::atomic<bool> once{false};
      aln::unx::g_file_step = [&](const char* step, const fs::path& file) {
        if (std::strcmp(step, "replace") == 0 && file == fs::path(a[3]) && !once.exchange(true)) hold();
        return true;
      };
      store.observe_new(a[5]);
      aln::unx::g_file_step = nullptr;
      return 0;
    }
    for (int i = 0; i < number; ++i) {
      const std::string id = a[5] + "-" + std::to_string(i);
      if (i % 2) store.mark_cheat(id, "cheat_" + a[5]);
      else store.observe_new(id);
    }
    for (int i = 0; i < 20; ++i) store.retry(), std::this_thread::sleep_for(20ms);
    return 0;
  }
  Profile p(a[3], "CUSA00062");
  const char* build = a[4] == kEur106 ? kEur106 : kEur100;
  if (role == "write") return PlayInside(build, a[5], 1, hold) == 0 ? 0 : 2;
  if (role == "play") {
    for (int i = 0; i < number; ++i)
      if (!PlayUntilSaved(build, a[5], 1)) return 2;
    return 0;
  }
  if (role == "read") {
    Run(build);
    MountResult r{};
    if (Mount(kRead, r)) return 2;
    const std::string host = HostOf(r);
    const Bytes first = Contents(host);
    hold();
    const Bytes later = Contents(host);
    g_umount(r.point);
    return ReadFile(first) && later == first ? 0 : 3;
  }
  if (role == "look") {
    for (int i = 0; i < number; ++i) {
      Run(i % 2 ? kEur100 : kEur106);
      MountResult r{};
      if (Mount(kRead, r)) continue;  // still waiting for the writers
      const auto disk = ReadFile(Contents(HostOf(r)));
      g_umount(r.point);
      if (!disk) return 3;
      if (i % 2 == 0 && std::none_of(disk->heroes.begin(), disk->heroes.end(), [](const auto& h) { return h && h->id == "anna" && h->xp >= 9000; })) return 4;
    }
    return 0;
  }
  return 92;
}

struct Other {
  std::string signal;
  std::unique_ptr<HelperProcess> process;
  Other(const std::string& role, const fs::path& folder, const char* build, const std::string& id, int number) {
    signal = (g_root / ("signal" + std::to_string(++g_signals))).string();
    const char* mutant = g_active_mutant.load();
    process = std::make_unique<HelperProcess>(g_program, std::vector<std::string>{"--child", role, mutant ? mutant : "-", signal, folder.string(), build, id, std::to_string(number)});
  }
  bool Holds() const {
    for (const auto end = std::chrono::steady_clock::now() + 20s; std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(2ms))
      if (fs::exists(signal)) return true;
    return false;
  }
};

uint32_t XpIn(Profile& p, const char* build, const std::string& id) { return Game(p, build).Xp(id); }

// ---- saves ----
std::string WritersTakeTurns() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  Other other("write", p.user, kEur106, "anna", 400);
  EXPECT(other.Holds(), "the other game did not start");
  const uint32_t error = PlayInside(kEur106, "dora", 7);
  const int ended = other.process->Finished();
  const uint32_t anna = XpIn(p, kEur106, "anna"), dora = XpIn(p, kEur106, "dora");
  EXPECT(anna == 9001 && dora == 7, "two games lost progress: " + std::to_string(anna) + " and " + std::to_string(dora));
  EXPECT(error == 0 && ended == 0, Tell("a game could not save:", ended));
  return "";
}

std::string FirstSaveOfAProfile() {
  Profile p;
  Other other("write", p.user, kEur106, "anna", 400);
  EXPECT(other.Holds(), "the other game did not start");
  const uint32_t error = PlayInside(kEur106, "dora", 7);
  const int ended = other.process->Finished();
  const uint32_t anna = XpIn(p, kEur106, "anna"), dora = XpIn(p, kEur106, "dora");
  EXPECT(anna == 1 && dora == 7, "the first saves of two games lost progress: " + std::to_string(anna) + " and " + std::to_string(dora));
  EXPECT(error == 0 && ended == 0, Tell("a game could not save:", ended));
  return "";
}

std::string ReadersKeepTheirSave() {
  for (const char* build : {kEur106, kEur100}) {
    Profile p;
    { Game g(p, kEur100); g.Play("carl", 5); }
    { Game g(p, kEur106); g.Play("anna", 9000); }
    Other other("read", p.user, build, "-", 400);
    EXPECT(other.Holds(), "the other game did not start");
    const uint32_t error = PlayInside(kEur106, "dora", 7);
    const int ended = other.process->Finished();
    EXPECT(ended == 0, std::string("the save changed while a game read it: ") + build);
    EXPECT(error == 0 && XpIn(p, kEur106, "dora") == 7 && XpIn(p, kEur106, "anna") == 9000, "a reader stopped a save");
  }
  return "";
}

std::string DeletionTakesItsTurn() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  Other other("write", p.user, kEur106, "anna", 400);
  EXPECT(other.Holds(), "the other game did not start");
  const auto remove = reinterpret_cast<DeleteFn>(runtime_savedata_resolve("sceSaveDataDelete"));
  char name[32] = "savedata";
  const DeleteRequest request{1, 0, nullptr, name, 0, {}, 0};
  EXPECT(remove, "no deletion in the save library");
  const uint32_t error = uint32_t(remove(&request));
  const int ended = other.process->Finished();
  EXPECT(!fs::exists(p.dir), "a deleted save is back");
  EXPECT(error == 0 && ended == 0, Tell("the deletion failed:", error));
  return "";
}

std::string StoppedGame() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  Other other("write", p.user, kEur106, "anna", 20000);
  EXPECT(other.Holds(), "the other game did not start");
  other.process->Kill();
  const auto start = std::chrono::steady_clock::now();
  EXPECT(PlayInside(kEur106, "dora", 7) == 0, "a stopped game keeps the save");
  EXPECT(std::chrono::steady_clock::now() - start < 4s, "a stopped game is waited for");
  EXPECT(XpIn(p, kEur106, "anna") == 9000 && XpIn(p, kEur106, "dora") == 7, "a stopped game lost progress");
  EXPECT(!fs::exists(p.dir.string() + ".in-use.aln-work"), "the copy of a stopped game is left");
  return "";
}

std::string LongUseIsRefused() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  const Bytes before = Contents(p.file());
  Other other("write", p.user, kEur106, "anna", 20000);
  EXPECT(other.Holds(), "the other game did not start");
  const auto start = std::chrono::steady_clock::now();
  const uint32_t error = PlayInside(kEur106, "dora", 7);
  const auto waited = std::chrono::steady_clock::now() - start;
  EXPECT(error == kInternal && waited > 4s && waited < 15s, "a save in use was written, or waited for without an end");
  EXPECT(Contents(p.file()) == before, "a refused save changed the file");
  other.process->Kill();
  EXPECT(PlayInside(kEur106, "dora", 7) == 0, "the save stays refused");
  return "";
}

bool g_free_for_marks = false;
std::string MarksBeforeTheNextGame() {
  Profile p;
  runtime_savedata_set_listener(nullptr, [](const char* host) {
    FileLock lock = NO_FILE_LOCK;
    g_free_for_marks = file_lock_try((std::string(host) + ".one-game-at-a-time-writes.aln-lock").c_str(), &lock) == 0;
    file_lock_release(&lock);
  });
  g_free_for_marks = true;
  const uint32_t error = PlayInside(kEur106, "anna", 1);
  runtime_savedata_set_listener(nullptr, nullptr);
  EXPECT(error == 0, "it cannot be saved");
  EXPECT(!g_free_for_marks, "another game can write before the characters are marked");
  return "";
}

// Two versions of the game write three characters while a fourth process reads.
std::string ManyGames() {
  constexpr int kRounds = 12;
  Profile p;
  { Game g(p, kEur100); g.Play("carl", 5); }
  { Game g(p, kEur106); g.Play("anna", 9000), g.Play("dora", 1); }
  {
    Other anna("play", p.user, kEur106, "anna", kRounds), dora("play", p.user, kEur106, "dora", kRounds), carl("play", p.user, kEur100, "carl", kRounds),
        reader("look", p.user, kEur106, "-", 40);
    const int looked = reader.process->Finished(90s);
    EXPECT(anna.process->Finished(90s) == 0 && dora.process->Finished(90s) == 0 && carl.process->Finished(90s) == 0, "a game could not save");
    EXPECT(looked == 0, Tell("a reader saw a save that is not whole, case", looked));
  }
  const uint32_t anna = XpIn(p, kEur106, "anna"), dora = XpIn(p, kEur106, "dora"), carl = XpIn(p, kEur100, "carl");
  EXPECT(anna == 9000 + kRounds && dora == 1 + kRounds && carl == 5 + kRounds,
         "progress is lost: " + std::to_string(anna) + ", " + std::to_string(dora) + ", " + std::to_string(carl));
  int left = 0;
  for (const auto& e : fs::directory_iterator(p.dir.parent_path())) {
    const std::string name = e.path().filename().string();
    left += name.ends_with(".aln-work") || name.ends_with(".aln-old") || name.ends_with(".aln-commit") || name.ends_with(".aln-tmp");
  }
  EXPECT(left == 0, Tell("temporary folders left:", left));
  return "";
}

// ---- the integrity record ----
fs::path NewRecord() {
  const fs::path folder = g_root / ("record" + std::to_string(++g_profiles));
  fs::create_directories(folder);
  return folder / "unx_integrity.json";
}
fs::path HistoryOf(const fs::path& record) { return record.parent_path() / "unx_integrity_history.json"; }
void Write(const fs::path& file, const std::string& text) { std::ofstream(file, std::ios::binary | std::ios::trunc) << text; }
std::string Text(const fs::path& file) {
  const Bytes b = Contents(file);
  return std::string(b.begin(), b.end());
}

std::string RecordTakesTurns() {
  const fs::path record = NewRecord();
  IntegrityStore mine(record);
  mine.observe_new("ben");
  Other other("verify", record, "-", "carl", 400);
  EXPECT(other.Holds(), "the other game did not start");
  mine.observe_new("dora");
  EXPECT(other.process->Finished() == 0, "the other game failed");
  mine.retry();
  const IntegrityStore now(record);
  for (const char* id : {"ben", "carl", "dora"}) EXPECT(now.flags(id) == aln::unx::kIntegrityClean, std::string("a change of the record is lost: ") + id);
  return "";
}

std::string ManyGamesOneRecord() {
  constexpr int kEach = 24;
  const fs::path record = NewRecord();
  {
    std::vector<std::unique_ptr<Other>> games;
    for (int i = 0; i < 4; ++i) games.push_back(std::make_unique<Other>("many", record, "-", "game" + std::to_string(i), kEach));
    for (const auto& game : games) EXPECT(game->process->Finished(90s) == 0, "a game failed");
  }
  const IntegrityStore now(record);
  EXPECT(now.writable() && now.size() == 4 * kEach, Tell("characters in the record:", (long long)now.size()));
  for (int game = 0; game < 4; ++game)
    for (int i = 0; i < kEach; ++i) {
      const std::string id = "game" + std::to_string(game) + "-" + std::to_string(i);
      EXPECT(now.flags(id) == i % 2 && now.origin(id).starts_with(i % 2 ? "cheat_game" + std::to_string(game) + "," : ""), "a character is wrong: " + id);
    }
  EXPECT(Text(HistoryOf(record)).find("game3-23") != std::string::npos, "a cause is not in the history");
  return "";
}

// Both have the record open; what one writes, the other neither undoes nor misses.
std::string OtherGameKeepsUp() {
  const fs::path record = NewRecord();
  IntegrityStore first(record), second(record);
  first.mark_cheat("anna", "god mode");
  second.observe_new("ben");
  {
    const IntegrityStore now(record);
    EXPECT(now.mark_kind("anna") == aln::unx::kMarkCheat && now.flags("ben") == 0, "the other game's mark is written over");
  }
  EXPECT(second.flags("anna") == aln::unx::kIntegrityCheat, "the other game's mark is not seen");
  second.mark_cheat("anna", "no clip");
  EXPECT(IntegrityStore(record).origin("anna").starts_with("god mode,"), "the first cause is lost");
  IntegrityStore elsewhere(NewRecord());
  elsewhere.retry();
  EXPECT(elsewhere.flags("anna") == -1, "another profile has the mark");
  return "";
}

constexpr char kOldMark[] = R"({"version":1,"characters":{"anna":1,"ben":0}})";
std::string RecoveryAndOtherGames() {
  const fs::path record = NewRecord();
  Write(record, kOldMark);
  IntegrityStore first(record), second(record);
  EXPECT(first.recover("anna", true), "the old mark is not taken back");
  second.observe_new("carl");
  EXPECT(IntegrityStore(record).flags("anna") == 0 && second.flags("anna") == 0, "another game brings the recovered mark back");
  EXPECT(!second.recover("anna", true) && !IntegrityStore(record).recover("anna", true), "a character is recovered twice");
  Write(record, kOldMark);
  first.observe_new("dora");
  EXPECT(IntegrityStore(record).flags("anna") == 0, "an old copy of the record brings the mark back");
  Write(record, R"({"version":1,"characters":{"anna":1,"ben":0,"recovered anna":0}})");
  second.retry();
  EXPECT(second.mark_kind("anna") == aln::unx::kMarkLate, "a mark made after the recovery is not seen");
  const fs::path other = NewRecord();
  Write(other, kOldMark);
  IntegrityStore third(other), fourth(other);
  third.recover("anna", true);
  fourth.mark_cheat("anna", "god mode");
  third.observe_new("carl");
  const IntegrityStore now(other);
  EXPECT(now.mark_kind("anna") == aln::unx::kMarkCheat && now.origin("anna").starts_with("god mode,"), "a cheat after the recovery is lost");
  EXPECT(!third.recover("anna", true), "a cheat after the recovery was taken back");
  return "";
}

std::string RecordOfANewerVersion() {
  for (const char* newer : {R"({"version":2,"characters":{"ben":0}})", R"({"version":1,"characters":{"ben":8}})"}) {
    const fs::path record = NewRecord();
    IntegrityStore open(record);
    open.observe_new("ben");
    Write(record, newer);
    open.mark_cheat("anna", "god mode");
    open.observe_new("carl");
    EXPECT(Text(record) == newer, "the record of a newer version was written over");
    EXPECT(open.flags("anna") == aln::unx::kIntegrityCheat && open.flags("carl") == -1, "the marks are wrong beside a newer record");
    EXPECT(IntegrityStore(record).flags("anna") == aln::unx::kIntegrityCheat, "a cheat beside a newer record is forgotten");
  }
  return "";
}

std::string DamagedHistory() {
  const fs::path record = NewRecord(), history = HistoryOf(record);
  std::string last;
  for (int time = 1; time <= 6; ++time) {
    last = "{ damage " + std::to_string(time);
    Write(history, last);
    IntegrityStore(record).mark_cheat("cheater" + std::to_string(time), "god mode");
    const fs::path kept = history.string() + ".not-readable" + (time > 1 ? "-" + std::to_string(time) : "") + ".aln-kept";
    EXPECT(Text(kept) == last, Tell("no copy is kept of the damaged history", time));
    for (int i = 1; i <= time; ++i) EXPECT(Text(history).find("\"cheater" + std::to_string(i) + "\"") != std::string::npos, "a cause is not in the new history");
  }
  int copies = 0;
  for (const auto& e : fs::directory_iterator(record.parent_path())) copies += e.path().filename().string().ends_with(".aln-kept");
  EXPECT(copies == 4 && fs::exists(history.string() + ".not-readable.aln-kept"), Tell("copies of the history kept:", copies));
  const fs::path beside = NewRecord();
  const std::string newer = R"({"version":2,"marks":{"ben":{"cause":"later"}}})";
  Write(HistoryOf(beside), newer);
  IntegrityStore(beside).mark_cheat("anna", "god mode");
  EXPECT(Text(HistoryOf(beside)) == newer, "the history of a newer version was written over");
  EXPECT(IntegrityStore(beside).flags("ben") == aln::unx::kIntegrityCheat && IntegrityStore(beside).mark_kind("anna") == aln::unx::kMarkCheat, "marks are lost beside a newer history");
  return "";
}

// What a full disk, a stopped flush or a file in use does to the record: the last one stays, the mark is written later.
std::string FailedSteps() {
  aln::unx::g_flush_records = true;
  std::string seen;
  for (const char* step : {"write", "flush", "close", "replace"}) {
    const fs::path record = NewRecord();
    IntegrityStore store(record);
    store.observe_new("ben");
    const std::string before = Text(record);
    aln::unx::g_file_step = [&](const char* now, const fs::path&) { return std::strcmp(now, step) != 0; };
    store.mark_cheat("anna", "god mode");
    aln::unx::g_file_step = nullptr;
    if (Text(record) != before) seen = "the record changed although a step failed: ";
    else if (fs::exists(record.string() + ".tmp") || fs::exists(HistoryOf(record))) seen = "something is left after a step failed: ";
    else if (store.flags("anna") != aln::unx::kIntegrityCheat) seen = "the mark is forgotten after a step failed: ";
    else {
      store.retry();
      // The record itself first: opening it again would write the mark there from the history.
      if (Text(record).find("\"anna\"") == std::string::npos || IntegrityStore(record).mark_kind("anna") != aln::unx::kMarkCheat)
        seen = "the mark is never written after a step failed: ";
    }
    if (!seen.empty()) {
      seen += step;
      break;
    }
  }
  aln::unx::g_flush_records = false;
  return seen;
}

std::string LostTurn() {
  const fs::path record = NewRecord();
  IntegrityStore store(record);
  store.observe_new("ben");
  const std::string before = Text(record);
  FileLock held = NO_FILE_LOCK;
  EXPECT(file_lock_take((record.string() + ".aln-lock").c_str(), 1000, &held) == 0 && held != NO_FILE_LOCK, "the test cannot hold the record");
  const auto start = std::chrono::steady_clock::now();
  store.mark_cheat("anna", "god mode");
  const auto waited = std::chrono::steady_clock::now() - start;
  const std::string during = Text(record);
  file_lock_release(&held);
  EXPECT(during == before, "the record was written while another game has it");
  EXPECT(waited < 5s && store.flags("anna") == aln::unx::kIntegrityCheat, "the game waits too long, or forgets the mark");
  store.retry();
  EXPECT(IntegrityStore(record).mark_kind("anna") == aln::unx::kMarkCheat, "the mark is never written");
  return "";
}

// ---- a game that ends, folders without a lock, and programs that take none ----
struct Held {
  FileLock lock = NO_FILE_LOCK;
  explicit Held(const fs::path& record) { file_lock_take((record.string() + ".aln-lock").c_str(), 1000, &lock); }
  ~Held() { file_lock_release(&lock); }
  Held(const Held&) = delete;
  Held& operator=(const Held&) = delete;
};
int PendingOf(const fs::path& record) {
  int files = 0;
  for (const auto& e : fs::directory_iterator(record.parent_path())) {
    const std::string name = e.path().filename().string();
    files += name.starts_with("unx_integrity_pending-") && name.ends_with(".json");
  }
  return files;
}
bool Cheater(const IntegrityStore& store, const std::string& id) { return store.mark_kind(id) == aln::unx::kMarkCheat; }

// Three games mark a character while a fourth has the record, and are gone at once: no other save, no login.
std::string EndedWithoutATurn() {
  const fs::path record = NewRecord();
  IntegrityStore open(record);
  open.observe_new("anna");
  int seen = -1, ended = 0;
  {
    const Held held(record);
    EXPECT(held.lock != NO_FILE_LOCK, "the test cannot hold the record");
    Other first("mark", record, "no_clip", "anna", 0), again("mark", record, "stealth", "anna", 0), other("mark", record, "no_clip", "ben", 0);
    for (Other* game : {&first, &again, &other}) ended += game->process->Finished() == 0;
    open.retry();
    seen = open.flags("anna");
    open.mark_cheat("mine", "god mode");
  }
  EXPECT(ended == 3, Tell("games that ended as they should:", ended));
  const IntegrityStore next(record);
  EXPECT(Cheater(next, "anna") && Cheater(next, "ben") && Cheater(next, "mine"), "a mark is gone with the game that made it");
  EXPECT(next.origin("anna").starts_with("cheat_"), "the cause is gone with the game that made it");
  EXPECT(seen == aln::unx::kIntegrityCheat, "a marked character is called verified while the record is in use");
  EXPECT(PendingOf(record) == 0, Tell("pending files left:", PendingOf(record)));
  for (const char* id : {"\"anna\"", "\"ben\"", "\"mine\""}) EXPECT(Text(HistoryOf(record)).find(id) != std::string::npos, "a pending mark is not in the history");
  return "";
}

std::string PendingMarks() {
  const fs::path record = NewRecord(), history = HistoryOf(record);
  {
    IntegrityStore store(record);
    const Held held(record);
    store.mark_cheat("anna", "god mode");
  }
  EXPECT(PendingOf(record) == 1, Tell("pending files:", PendingOf(record)));
  aln::unx::g_file_step = [&](const char* step, const fs::path& file) { return std::strcmp(step, "replace") != 0 || file != history; };
  const bool marked = Cheater(IntegrityStore(record), "anna");
  aln::unx::g_file_step = nullptr;
  EXPECT(marked && PendingOf(record) == 1, "a pending mark is removed before it is written");

  // What a disk makes of such a file, or a write that was cut off.
  const fs::path folder = record.parent_path(), cut = folder / "unx_integrity_pending-0000000000000001.json", odd = folder / "unx_integrity_pending-0000000000000002.json";
  Write(cut, R"({"version":1,"marks":{"ben":{"cause":"god)");
  Write(odd, "[]");
  Write(folder / "unx_integrity_pending-0000000000000003.json.tmp", R"({"version":1,"mar)");
  {
    const IntegrityStore next(record);
    EXPECT(Cheater(next, "anna") && next.flags("ben") == -1, "a damaged pending file spoils the others");
  }
  EXPECT(fs::exists(cut) && fs::exists(odd), "a pending file nobody can read is removed");
  EXPECT(PendingOf(record) == 2 && Text(history).find("\"anna\"") != std::string::npos, "a pending mark is not taken in");

  // Only a cheat waits in a file: an old mark that was taken back does not return, and a cheat is not taken back with one.
  const fs::path other = NewRecord();
  Write(other, kOldMark);
  IntegrityStore late(other);
  {
    const Held held(other);
    late.retry();
  }
  EXPECT(PendingOf(other) == 0 && IntegrityStore(other).recover("anna", true), "an old mark waits like a cheat");
  late.retry();
  EXPECT(late.flags("anna") == 0 && IntegrityStore(other).flags("anna") == 0, "a game that waited brings the recovered mark back");
  {
    const Held held(other);
    late.mark_cheat("anna", "god mode");
  }
  IntegrityStore told(other);
  EXPECT(!told.recover("anna", true) && Cheater(told, "anna") && Cheater(IntegrityStore(other), "anna"), "a cheat that waited is taken back with the old mark");
  EXPECT(IntegrityStore(NewRecord()).flags("anna") == -1, "another profile has the mark");
  return "";
}

std::string LastTry() {
  const fs::path record = NewRecord();
  IntegrityStore store(record);
  {
    const Held held(record);
    store.observe_new("ben");
    const auto start = std::chrono::steady_clock::now();
    store.finish();
    EXPECT(std::chrono::steady_clock::now() - start < 5s, "the end waits too long for another game");
  }
  store.finish();
  EXPECT(IntegrityStore(record).flags("ben") == aln::unx::kIntegrityClean, "the last try at the end is not made");
  return "";
}

// A folder in the place of the lock file: what a read-only folder, a refusal or a file system without locks does.
std::string RecordWithoutALock() {
  const fs::path record = NewRecord(), lock = record.string() + ".aln-lock";
  IntegrityStore store(record);
  store.observe_new("ben");
  const std::string before = Text(record);
  fs::remove(lock);
  fs::create_directory(lock);
  store.mark_cheat("anna", "god mode");
  store.observe_new("carl");
  EXPECT(Text(record) == before && !fs::exists(HistoryOf(record)), "the record is written although its folder takes no lock");
  EXPECT(PendingOf(record) == 1 && Cheater(IntegrityStore(record), "anna"), "a mark is lost where there is no lock");
  fs::remove(lock);
  EXPECT(Cheater(IntegrityStore(record), "anna") && PendingOf(record) == 0, "the mark is not taken in once there is a lock");
  EXPECT(IntegrityStore(record).flags("ben") == aln::unx::kIntegrityClean, "a verified character is lost");
  return "";
}

std::string SaveWithoutALock() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  const Bytes before = Contents(p.file());
  const fs::path lock = p.dir.string() + ".one-game-at-a-time-writes.aln-lock", foreign = p.dir.string() + ".aln-work", marker = p.dir.string() + ".aln-commit";
  fs::remove(lock);
  fs::create_directory(lock);
  Put(foreign / "savedata.dat", Bytes{1, 2, 3});
  EXPECT(PlayInside(kEur106, "dora", 7) == kInternal && Contents(p.file()) == before, "a save is written although its folder takes no lock");
  EXPECT(XpIn(p, kEur106, "anna") == 9000, "a save whose folder takes no lock cannot be read");
  EXPECT(fs::exists(foreign / "savedata.dat"), "the copy of another game is removed without a lock");
  Put(marker, Bytes{});
  MountResult r{};
  Run(kEur106);
  EXPECT(uint32_t(Mount(kRead, r)) == kInternal && Contents(p.file()) == before, "a save between two states is read");
  fs::remove(marker);
  const auto remove = reinterpret_cast<DeleteFn>(runtime_savedata_resolve("sceSaveDataDelete"));
  char name[32] = "savedata";
  const DeleteRequest request{1, 0, nullptr, name, 0, {}, 0};
  EXPECT(remove && uint32_t(remove(&request)) == kInternal && fs::exists(p.file()), "a save is deleted although its folder takes no lock");
  fs::remove(lock);
  EXPECT(PlayInside(kEur106, "dora", 7) == 0 && XpIn(p, kEur106, "dora") == 7 && XpIn(p, kEur106, "anna") == 9000, "the save stays refused");
  return "";
}

// The save folder of one profile is a link to the one of another.
std::string TwoWaysToOneSave() {
  Profile a;
  { Game g(a, kEur106); g.Play("anna", 9000); }
  Profile b;
  fs::create_directories(b.dir.parent_path());
#ifdef _WIN32
  EXPECT(install_fixtures::CreateJunction(b.dir, a.dir), "the test cannot make a link");
#else
  fs::create_directory_symlink(a.dir, b.dir);
#endif
  a.Use(a.user, "CUSA00062");
  Other other("write", b.user, kEur106, "anna", 400);
  EXPECT(other.Holds(), "the other game did not start");
  const uint32_t error = PlayInside(kEur106, "dora", 7);
  const int ended = other.process->Finished();
  const uint32_t anna = XpIn(a, kEur106, "anna"), dora = XpIn(a, kEur106, "dora");
  EXPECT(anna == 9001 && dora == 7, "two ways to one save lost progress: " + std::to_string(anna) + " and " + std::to_string(dora));
  EXPECT(error == 0 && ended == 0, Tell("a game could not save:", ended));
  std::error_code ec;
  EXPECT(fs::equivalent(a.dir, b.dir, ec), "the link became a save of its own");
  b.Use(b.user, "CUSA00062");
  const auto remove = reinterpret_cast<DeleteFn>(runtime_savedata_resolve("sceSaveDataDelete"));
  char name[32] = "savedata";
  const DeleteRequest request{1, 0, nullptr, name, 0, {}, 0};
  EXPECT(remove && remove(&request) == 0 && !fs::exists(a.dir), "the save is not deleted through its link");
  EXPECT(PlayInside(kEur106, "eve", 3) == 0 && XpIn(b, kEur106, "eve") == 3, "no save can be made where the link was");
  return "";
}

// Version 0.3.0, which takes no lock and works in <save>.aln-work, saves while this game has the save.
std::string AnotherProgramWrites() {
  const auto theirs = [](uint32_t xp) {
    Hero h;
    h.id = "zoe", h.xp = xp, h.version = 51;
    std::vector<Bytes> slots(10, Bytes{0x01});
    slots[0] = SlotOf(h);
    return FileOf(slots, 0, 0);
  };
  const auto kept = [](const Profile& p, int number) { return fs::path(p.dir.string() + ".other-game-" + std::to_string(number) + ".aln-kept") / "savedata.dat"; };
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  std::vector<Bytes> written;
  const auto save_theirs = [&](Profile& to) {
    const fs::path work = to.dir.string() + ".aln-work";
    fs::remove_all(work);
    written.push_back(theirs(uint32_t(written.size()) + 1));
    Put(work / "savedata.dat", written.back());
    fs::remove_all(work);
    Put(to.file(), written.back());
  };
  for (int time = 1; time <= 6; ++time) {
    EXPECT(PlayInside(kEur106, "dora", 1, [&] { save_theirs(p); }) == 0, Tell("it cannot be saved, time", time));
    EXPECT(Contents(kept(p, std::min(time, 4))) == written.back(), Tell("what the other program wrote is gone, time", time));
    EXPECT(XpIn(p, kEur106, "anna") == 9000 && XpIn(p, kEur106, "dora") == uint32_t(time), "the progress of this game is lost");
  }
  EXPECT(Contents(kept(p, 1)) == written[0] && Contents(kept(p, 2)) == written[3] && Contents(kept(p, 3)) == written[4], "the wrong copies are kept");
  Profile full;
  { Game g(full, kEur106); g.Play("anna", 9000); }
  Put(kept(full, 1).parent_path(), Bytes{1});
  const uint32_t error = PlayInside(kEur106, "dora", 1, [&] { save_theirs(full); });
  EXPECT(Contents(full.file()) == written.back(), "what the other program wrote is written over without a copy");
  EXPECT(error == kInternal, "a save that was not written is reported as written");
  fs::remove(kept(full, 1).parent_path());
  EXPECT(PlayInside(kEur106, "dora", 1) == 0 && XpIn(full, kEur106, "zoe") > 0, "it cannot be saved later");
  return "";
}

int g_told = 0;
std::string WaitingSave() {
  Profile p;
  { Game g(p, kEur106); g.Play("anna", 9000); }
  const fs::path old = p.dir.string() + ".aln-old";
  Put(old, Bytes{1});  // the last save cannot move there
  g_told = 0;
  runtime_savedata_set_listener(nullptr, [](const char*) { ++g_told; });
  const uint32_t error = PlayInside(kEur106, "dora", 7);
  runtime_savedata_set_listener(nullptr, nullptr);
  EXPECT(error == 0 && fs::exists(p.dir.string() + ".aln-commit"), "the save does not wait");
  EXPECT(g_told == 1, "nobody is told of the characters of a save that waits");
  fs::remove(old);
  EXPECT(XpIn(p, kEur106, "dora") == 7 && XpIn(p, kEur106, "anna") == 9000, "the save that waited is lost");
  return "";
}

std::atomic<int> g_marking{0};
std::string EndDuringASave() {
  Profile p;
  g_marking = 0;
  runtime_savedata_set_listener(nullptr, [](const char*) {
    g_marking = 1;
    std::this_thread::sleep_for(500ms);
    g_marking = 2;
  });
  std::atomic<uint32_t> error{1};
  std::thread game([&] { error = PlayInside(kEur106, "anna", 1); });
  for (const auto end = std::chrono::steady_clock::now() + 20s; g_marking == 0 && std::chrono::steady_clock::now() < end;) std::this_thread::sleep_for(2ms);
  runtime_savedata_finish(1);
  const int still = g_marking;
  runtime_savedata_finish(10000);
  const int marked = g_marking;
  game.join();
  runtime_savedata_set_listener(nullptr, nullptr);
  EXPECT(error == 0 && still == 1, "the save was not being written, or its end is waited for without a limit");
  EXPECT(marked == 2, "the game ends before the characters it saved are marked");
  return "";
}

// ---- kept copies ----
bool SaveAs(const char* build, const std::string& text) {
  runtime_save_builds_configure(nullptr);
  runtime_savedata_set_build(build);
  MountResult r{};
  if (Mount(kWrite, r)) return false;
  Put(HostOf(r), Bytes(text.begin(), text.end()));
  return g_umount(r.point) == 0;
}
std::string CopiesOfOtherBuilds() {
  for (const char* step : {"step-copy", "step-replace", "step-remove"}) {
    Profile p;
    const fs::path kept = p.dir.string() + ".from-CUSA00062-1.06.aln-kept", earlier = kept.string() + ".aln-old";
    EXPECT(SaveAs(kEur106, "one") && SaveAs(kEur100, "two") && SaveAs(kEur106, "three"), "it cannot be saved");
    EXPECT(Text(kept / "savedata.dat") == "one", "no copy is kept");
    g_failing_step = step;
    const bool saved = SaveAs(kEur100, "four");
    g_failing_step = nullptr;
    EXPECT(saved, std::string("it cannot be saved after a step failed: ") + step);
    const bool made = std::strcmp(step, "step-remove") == 0;
    EXPECT(Text(kept / "savedata.dat") == (made ? "three" : "one"), std::string("the earlier copy is gone although the new one failed: ") + step);
    EXPECT(SaveAs(kEur106, "five") && SaveAs(kEur100, "six") && Text(kept / "savedata.dat") == "five" && !fs::exists(earlier),
           std::string("the copy is not made again: ") + step);
  }
  return "";
}

std::string CopiesOfTheHistory() {
  const fs::path record = NewRecord(), history = HistoryOf(record), own = history.string() + ".not-readable-old.aln-kept";
  const auto kept = [&](int number) { return fs::path(history.string() + ".not-readable" + (number > 1 ? "-" + std::to_string(number) : "") + ".aln-kept"); };
  Write(own, "the player's");
  for (int time = 1; time <= 4; ++time) {
    Write(history, "{ damage " + std::to_string(time));
    IntegrityStore(record).mark_cheat("cheater" + std::to_string(time), "god mode");
  }
  Write(history, "{ damage 5");
  aln::unx::g_file_step = [&](const char* step, const fs::path& file) { return std::strcmp(step, "replace") != 0 || file != kept(5); };
  IntegrityStore(record).mark_cheat("eve", "god mode");
  aln::unx::g_file_step = nullptr;
  for (int number = 1; number <= 4; ++number) EXPECT(Text(kept(number)) == "{ damage " + std::to_string(number), "an old copy is gone although the new one failed");
  EXPECT(Text(history) == "{ damage 5" && PendingOf(record) == 1, "a history without a copy is written over, or the mark is lost");
  EXPECT(Cheater(IntegrityStore(record), "eve") && Text(kept(5)) == "{ damage 5" && !fs::exists(kept(2)) && fs::exists(kept(1)), "the wrong copies are kept");
  Write(history, "{ damage 5");
  EXPECT(Cheater(IntegrityStore(record), "eve") && !fs::exists(kept(6)) && fs::exists(kept(3)), "the same damage is kept twice");
  EXPECT(Text(own) == "the player's", "a file of the player is gone");
  return "";
}

struct Property { const char* name; std::string (*check)(); };
constexpr Property kProperties[] = {
    {"two games write one after the other", WritersTakeTurns},
    {"the first save of a profile", FirstSaveOfAProfile},
    {"a save does not change while another game reads it", ReadersKeepTheirSave},
    {"a deletion waits for the game that writes", DeletionTakesItsTurn},
    {"a game stopped in the middle of a save", StoppedGame},
    {"a save another game does not let go", LongUseIsRefused},
    {"the characters are marked before the next game writes", MarksBeforeTheNextGame},
    {"three games write and one reads", ManyGames},
    {"two games change the integrity record", RecordTakesTurns},
    {"four games change the integrity record", ManyGamesOneRecord},
    {"marks and causes of the other game", OtherGameKeepsUp},
    {"a recovery and the other game", RecoveryAndOtherGames},
    {"a record of a newer version", RecordOfANewerVersion},
    {"a damaged history and one of a newer version", DamagedHistory},
    {"a step of writing the record fails", FailedSteps},
    {"another game does not let the record go", LostTurn},
    {"games end while another has the record", EndedWithoutATurn},
    {"marks that wait in files of their own", PendingMarks},
    {"the last try of a game that ends", LastTry},
    {"a record in a folder without a lock", RecordWithoutALock},
    {"a save in a folder without a lock", SaveWithoutALock},
    {"two ways to one save", TwoWaysToOneSave},
    {"a program without the lock writes the save", AnotherProgramWrites},
    {"a finished save that waits", WaitingSave},
    {"the game ends while it saves", EndDuringASave},
    {"the copy kept for another build", CopiesOfOtherBuilds},
    {"the copies of a damaged history", CopiesOfTheHistory},
};
struct Proof { const char* mutant; std::string (*check)(); const char* symptom; };
constexpr Proof kProofs[] = {
    {"save-not-held", WritersTakeTurns, "two games lost progress"},
    {"first-save-not-held", FirstSaveOfAProfile, "the first saves of two games lost progress"},
    {"read-lets-go", ReadersKeepTheirSave, "the save changed while a game read it: CUSA00062-1.06"},
    {"view-lets-go", ReadersKeepTheirSave, "the save changed while a game read it: CUSA00062-1.00"},
    {"deleted-while-used", DeletionTakesItsTurn, "a deleted save is back"},
    {"let-go-before-the-marks", MarksBeforeTheNextGame, "another game can write before"},
    {"record-not-held", RecordTakesTurns, "a change of the record is lost"},
    {"stale-record-written", OtherGameKeepsUp, "the other game's mark is not seen"},
    {"recovery-not-taken-in", RecoveryAndOtherGames, "another game brings the recovered mark back"},
    {"old-record-wins", RecoveryAndOtherGames, "an old copy of the record brings the mark back"},
    {"newer-record-written-over", RecordOfANewerVersion, "the record of a newer version was written over"},
    {"damaged-history-written-over", DamagedHistory, "no copy is kept of the damaged history"},
    {"newer-history-written-over", DamagedHistory, "the history of a newer version was written over"},
    {"failed-write-ignored", FailedSteps, "although a step failed: write"},
    {"failed-flush-ignored", FailedSteps, "although a step failed: flush"},
    {"failed-replace-ignored", FailedSteps, "never written after a step failed: replace"},
    {"written-without-a-turn", LostTurn, "written while another game has it"},
    {"pending-mark-not-written", EndedWithoutATurn, "a mark is gone with the game that made it"},
    {"nothing-read-without-a-turn", EndedWithoutATurn, "called verified while the record is in use"},
    {"pending-mark-removed-unwritten", PendingMarks, "a pending mark is removed before it is written"},
    {"damaged-pending-mark-removed", PendingMarks, "a pending file nobody can read is removed"},
    {"no-last-try", LastTry, "the last try at the end is not made"},
    {"record-written-without-a-lock", RecordWithoutALock, "the record is written although its folder takes no lock"},
    {"written-without-a-lock", SaveWithoutALock, "a save is written although its folder takes no lock"},
    {"link-not-followed", TwoWaysToOneSave, "two ways to one save lost progress"},
    {"other-writer-lost", AnotherProgramWrites, "what the other program wrote is gone"},
    {"other-writer-written-over", AnotherProgramWrites, "is written over without a copy"},
    {"waiting-save-not-told", WaitingSave, "nobody is told"},
    {"end-does-not-wait", EndDuringASave, "the game ends before the characters"},
    {"kept-copy-removed-first", CopiesOfOtherBuilds, "although the new one failed: step-replace"},
    {"old-copies-removed-first", CopiesOfTheHistory, "an old copy is gone although the new one failed"},
};

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--child") return Child(std::vector<std::string>(argv + 2, argv + argc));
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::error_code ec;
  g_program = fs::absolute(argv[0], ec).string();
#ifdef _WIN32
  if (!g_program.ends_with(".exe")) g_program += ".exe";
#endif
  g_root = fs::temp_directory_path() / ("aln-shared-profile-" + std::to_string(std::random_device{}()));
  if (!fs::create_directory(g_root)) return std::puts("FAIL: no temporary folder"), 2;
  CHECK(StartLibrary());
  std::map<std::string (*)(), std::string> baselines;
  std::map<std::string (*)(), const char*> names;
  for (const Property& p : kProperties) baselines[p.check] = CheckProperty(p.name, p.check), names[p.check] = p.name;
  for (const Proof& proof : kProofs)
    CheckMutant({proof.mutant, names[proof.check], proof.symptom}, baselines[proof.check], [&] {
      ActiveMutant active(proof.mutant);
      return proof.check();
    });
  fs::remove_all(g_root, ec);
  std::printf("shared profile: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
